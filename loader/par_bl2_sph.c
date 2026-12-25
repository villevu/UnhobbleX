// par_bl2_sph.c - multi-threaded SPH density / force passes for the Borderlands 2 PhysX core ("2.8.4.6", see par_bl2.c).
//
// RVAs inside that PhysXCore.dll (found by sampling the mini-sim and reading the code):
//   0B2D70  task execute() of the SPH fluid step; its `call 8FBB0` at 0B2E07 runs the particle-interaction passes
//   8FBB0   (eax = fluid state, edi = parameter block; stdcall 4 args: .., .., dt, flag); flag 0 = SPH:
//             pass 1 (8FAF0, "density"): per hash cell  201A50 (gathers the neighbour cell records into a 0x18A byte buffer B)
//                                                       then 8EE00(flag 0, obj, cell, A, B)  <- all the work
//             pass 2 (8F9E0, "force"):   zero + pressure per particle, per hash cell the same 201A50 + 8EE00(flag 1, ...), then the tail 8EB50
//   8EE00   stdcall(5 args), edi = parameter block: pair loops of ONE cell: its own particles, and its 26 sub-cell lists against neighbour
//           sub-cells (table at 2B8B88, 26 records of 0x50 bytes {count, 19 indices into B}); the sums are added to BOTH particles of a pair,
//           so a cell writes into its neighbours' particles too -> cells cannot simply run in parallel
//
// What makes it deterministic: every particle receives its additions in a fixed order (cells in hash-table order).  Two cells conflict if
// they touch a common sub-cell range of particles; a cell may start as soon as every EARLIER cell it conflicts with has finished (a dependency
// graph built in table order, executed by the thread pool with no barriers).  Cells that touch disjoint particles run at the same time.  Each
// particle therefore still receives exactly the same additions in exactly the same order -> bit-identical results.
//
// Mechanics: the call sites of 8EE00 in both passes are redirected into a queue (arguments + a copy of buffer B).  The queue is executed
//   - before pass 2 starts (call site of 8F9E0 inside 8FBB0), because pass 2 reads the densities pass 1 computes, and
//   - before the pass-2 tail 8EB50 (call site inside 8F9E0).
// The queue only exists on the thread that entered the pass through the redirected call at 0B2E07, and only while the hook is enabled.
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <intrin.h>
#include <xmmintrin.h>

#include "par_ctl.h"
#include "city_sph_capture.h"

extern void logf_(const char* fmt, ...);
extern int par_core_file_matches(HMODULE core, unsigned bytes, unsigned expected_crc);
// par_bl2_sph_pairs.c: the pair loops of one cell, several pairs at a time, with the same results
extern void par_sph_pairs_init(void);
extern int par_sph_pairs(unsigned flag, void* obj, const void* cell, const unsigned short* A, const unsigned short* B, const float* pb, const unsigned* table);
extern int par_sph_pairs_large(unsigned count, const unsigned short* B);       // large enough for other threads to help
extern void par_sph_pairs_help(void);

typedef struct SphBuild {
    unsigned site_pass, pass, site_p2, p2, site_cell1, site_cell2, cell, site_tail, tail, table;
    unsigned char frame;
} SphBuild;
static const SphBuild sph_bl2 = { 0x0B2E07, 0x08FBB0, 0x08FBDB, 0x08F9E0, 0x08FB79, 0x08FA8D, 0x08EE00, 0x08FAC2, 0x08EB50, 0x2B8B88, 0x74 };
static const SphBuild sph_city = { 0x0C21E7, 0x0A9BC0, 0x0A9BEB, 0x0A99F0, 0x0A9B89, 0x0A9A9D, 0x0A8E00, 0x0A9AD2, 0x0A8B60, 0x34B5D8, 0x6C };
// Alice: Madness Returns: City's RVAs moved by -0x43720 (each call site checked to reach its target; the 26 x 0x50-byte neighbour table is City's
// byte for byte).  docs/ALICE_MADNESS_RETURNS_AUDIT.md
static const SphBuild sph_alice = { 0x07EAC7, 0x0664A0, 0x0664CB, 0x0662D0, 0x066469, 0x06637D, 0x0656E0, 0x0663B2, 0x065440, 0x34BAC8, 0x6C };
// The Bureau: XCOM Declassified's 2.8.4.8 core, built with BL2's compiler: BL2's passes at other addresses.
static const SphBuild sph_bureau = { 0x0B0A17, 0x08D5E0, 0x08D60B, 0x08D410, 0x08D5A9, 0x08D4BD, 0x08C830, 0x08D4F2, 0x08C580, 0x2B3A80, 0x74 };
// Borderlands: The Pre-Sequel's core: BL2's passes again, close to The Bureau's addresses.
static const SphBuild sph_tps = { 0x0B0B27, 0x08D6D0, 0x08D6FB, 0x08D500, 0x08D699, 0x08D5AD, 0x08C920, 0x08D5E2, 0x08C670, 0x2B4A80, 0x74 };
#define NREC            26
#define BBYTES          0x18A
#define BSTRIDE         ((BBYTES + 15) & ~15)
#define MAXQ            1100
#define MAXW            31
#define ID_EXTRA        MAXQ            // ids >= MAXQ: particle ranges that belong to no queued cell, keyed by their first index
#define NIDS            65536
#define MAXT            16384           // tasks per flush (a cell becomes up to 27)
#define MIN_CELLS       24              // smaller queues run serially (waking the pool would cost more than it saves)

enum { TASK_CHUNK = -2, TASK_WHOLE = -1, TASK_OWN = 0 }; // 1+k: neighbour list k only
typedef struct QCell { void* obj; void* cell; void* A; unsigned char* B; unsigned flag; void* pb; int src, kind; } QCell;

static void *g_real_cell, *g_real_pass, *g_real_p2, *g_real_tail;
static const unsigned* g_tab;
static int g_on, g_stats, g_want;
static unsigned g_spin = 3000; static int g_yield = 0;   // a waiting thread's spins before it yields (PXPAR_SPHSPIN=n), and how (PXPAR_SPHYIELD=1: Sleep(0))
static double g_freq_us = 1.0;

static struct { int n; unsigned flag; QCell c[MAXQ]; unsigned char B[MAXQ][BSTRIDE]; } g_q;
static __declspec(thread) int t_active;
static volatile LONG g_busy;

// ---- statistics
static volatile LONG g_passes_busy, g_slowlogs;
static LONGLONG g_pass_t0;
#define SLOWLOG(...) do { if (_InterlockedIncrement(&g_slowlogs) <= 60) logf_(__VA_ARGS__); } while (0)
static LONGLONG g_flushes_par, g_flushes_ser, g_cells_par, g_levels_total, g_cells_ser, g_edges_total;
static double g_wall_us, g_build_us, g_work_us, g_ser_us, g_maxtask_us, g_cpw_us;
static int g_maxlev;

// ---- worker pool (workers spin ~300 us after a job, then sleep on an event)
typedef struct SJob {
    int n; QCell* q; volatile LONG* pred; const int* succ_start; const int* succ; volatile LONG* ready; unsigned short cw; unsigned csr;
    volatile LONG head, tail, completed, finished, large; volatile LONGLONG work, idle; LONGLONG* tt;
} SJob;
typedef struct SWorker { HANDLE th, go; SJob* volatile job; volatile LONG ticket, sleeping; } SWorker;
static SWorker g_w[MAXW]; static int g_nw; static volatile LONG g_quit;
static SJob g_job;

static int is_large(const QCell* c) { return par_sph_pairs_large(*(const unsigned short*)((const unsigned char*)c->cell + 6), (const unsigned short*)c->B); }
static volatile LONG g_large_cells, g_original_cells;

static void run_cell(const QCell* c)
{
    if (par_sph_pairs(c->flag, c->obj, c->cell, (const unsigned short*)c->A, (const unsigned short*)c->B, (const float*)c->pb, g_tab)) return;
    _InterlockedIncrement(&g_original_cells);
    unsigned a[5]; void* pb = c->pb; void* fn = g_real_cell;
    a[0] = c->flag; a[1] = (unsigned)(size_t)c->obj; a[2] = (unsigned)(size_t)c->cell; a[3] = (unsigned)(size_t)c->A; a[4] = (unsigned)(size_t)c->B;
    __asm {
        mov edi, pb
        push dword ptr [a + 16]
        push dword ptr [a + 12]
        push dword ptr [a + 8]
        push dword ptr [a + 4]
        push dword ptr [a]
        call fn
    }
}

static void run_tasks(SJob* j)
{
    unsigned spins = 0; LONGLONG work = 0, idle = 0; LARGE_INTEGER i0 = { 0 };
    for (;;) {
        LONG h = j->head;
        if (h >= j->n) { if (j->large <= 0) break; par_sph_pairs_help(); _mm_pause(); continue; }       // nothing left to start, but a large cell may still need help
        LONG t = j->ready[h];
        if (t < 0) { if (!i0.QuadPart) QueryPerformanceCounter(&i0); if (j->large > 0) par_sph_pairs_help(); _mm_pause(); if (++spins > g_spin) { if (g_yield) Sleep(0); else SwitchToThread(); spins = 0; } continue; }
        if (i0.QuadPart) { LARGE_INTEGER i1; QueryPerformanceCounter(&i1); idle += i1.QuadPart - i0.QuadPart; i0.QuadPart = 0; }       // nothing ready: a running cell has to finish first
        if (_InterlockedCompareExchange(&j->head, h + 1, h) != h) continue;
        LARGE_INTEGER a, b; QueryPerformanceCounter(&a);
        run_cell(&j->q[t]);
        if (is_large(&j->q[t])) { _InterlockedDecrement(&j->large); _InterlockedIncrement(&g_large_cells); }
        QueryPerformanceCounter(&b); work += b.QuadPart - a.QuadPart; j->tt[t] = b.QuadPart - a.QuadPart;
        if ((b.QuadPart - a.QuadPart) / g_freq_us > 3000.0) { const QCell* qc = &j->q[t]; SLOWLOG("par/sph: SLOW task %d: %.2f ms (pass %u, cell count %u, B188 %u, kind %d) on thread %lu", (int)t, (double)(b.QuadPart - a.QuadPart) / g_freq_us / 1000.0, qc->flag, (unsigned)*(const unsigned short*)((const unsigned char*)qc->cell + 6), (unsigned)*(const unsigned short*)(qc->B + 0x188), qc->kind, GetCurrentThreadId()); }
        for (int e = j->succ_start[t]; e < j->succ_start[t + 1]; ++e) {
            int s2 = j->succ[e];
            if (_InterlockedDecrement(&j->pred[s2]) == 0) { LONG pos = _InterlockedIncrement(&j->tail) - 1; _InterlockedExchange(&j->ready[pos], s2); }
        }
        _InterlockedIncrement(&j->completed); spins = 0;
    }
    for (;;) { LONGLONG old = j->work; if (_InterlockedCompareExchange64(&j->work, old + work, old) == old) break; }
    for (;;) { LONGLONG old = j->idle; if (_InterlockedCompareExchange64(&j->idle, old + idle, old) == old) break; }
}

static DWORD WINAPI sworker_main(LPVOID p)
{
    SWorker* w = (SWorker*)p; LONG seen = 0;
    while (!g_quit) {
        LARGE_INTEGER t0, t1; QueryPerformanceCounter(&t0);
        while (w->ticket == seen && !g_quit) {                        // spin ~300 us, then sleep
            _mm_pause(); QueryPerformanceCounter(&t1);
            if ((double)(t1.QuadPart - t0.QuadPart) / g_freq_us > 300.0) {
                w->sleeping = 1; MemoryBarrier();
                if (w->ticket == seen) WaitForSingleObject(w->go, INFINITE);
                w->sleeping = 0; break;
            }
        }
        if (g_quit) break;
        if (w->ticket == seen) continue;
        seen = w->ticket;
        SJob* j = w->job; if (!j) continue;
        { unsigned short cw = j->cw; __asm { fldcw cw } _mm_setcsr(j->csr); }
        run_tasks(j);
        _InterlockedIncrement(&j->finished);
    }
    return 0;
}

static void ensure_pool(int helpers)
{
    if (helpers > MAXW) helpers = MAXW;
    while (g_nw < helpers) {
        LARGE_INTEGER c0, c1; QueryPerformanceCounter(&c0);
        SWorker* w = &g_w[g_nw]; w->go = CreateEventA(NULL, FALSE, FALSE, NULL); w->ticket = 0; w->sleeping = 0; w->job = NULL;
        w->th = CreateThread(NULL, 256 * 1024, sworker_main, w, 0, NULL);
        if (!w->th) { CloseHandle(w->go); break; }
        ++g_nw;
        QueryPerformanceCounter(&c1);
        if ((c1.QuadPart - c0.QuadPart) / g_freq_us > 2000.0) logf_("par/sph: creating helper thread %d took %.1f ms", g_nw, (double)(c1.QuadPart - c0.QuadPart) / g_freq_us / 1000.0);
    }
}

// ---- dependency graph
// A cell's call 8EE00 = [own pairs (the whole packet)] then 26 neighbour lists k = 0..25 in this order (a list is skipped when A word k, its sub-cell count, is 0).
// Each list only touches its own sub-cell k and the B sub-cells named by table record k, so the lists of one cell can be separate tasks: a task calls the same
// function with a copy of A where only that list's count is non-zero (own pairs: all 26 counts zero) and, to skip the own pairs, a copy of the cell record with
// count 0.  That is only done where it provably selects the same code path and block size as the original call (checked per cell, see make_tasks).
// A task touches (writes) sub-cell ranges, identified by their first particle index; a task may start when every EARLIER task touching one of the same
// sub-cells has finished -> each particle still sees the same additions in the same order.
#define MAXE 400000
static unsigned g_gen, g_stampn, g_pst;
static unsigned g_last_gen[NIDS]; static int g_last[NIDS]; static unsigned g_stamp[NIDS];
static unsigned g_pstamp[MAXT];
static LONGLONG g_tt[MAXT]; static double g_cp[MAXT];
static volatile LONG g_pred[MAXT], g_ready[MAXT + 2];
static int g_efrom[MAXE], g_eto[MAXE], g_sstart[MAXT + 2], g_succ[MAXE], g_depth[MAXT];
static int g_exact_fail, g_edge_fail, g_nosplit;
// City Mode 3 approximation: omit interactions across bounded dense-cell chunks.
// It is deliberately non-exact and can change physical as well as visual behavior.
static unsigned g_city_approx_chunk;
static unsigned g_city_approx_cells;
static int g_city_approx_fixture, g_city_approx_active;
static int g_city_chunk_ranges, g_city_trace;
static unsigned g_city_range_plans;
static int g_city_approx_last = -1;
static const unsigned char* g_city_wait_core;
static DWORD (WINAPI *g_city_wait_original)(HANDLE, DWORD);

typedef void (__stdcall *CityOwnForce)(const float*, unsigned, void*, const uint16_t*, const uint16_t*, unsigned);
static CityOwnForce g_city_own_force;
static char g_city_capture_file[MAX_PATH * 2];
static volatile LONG g_city_capture_busy;
static unsigned g_city_capture_count, g_city_capture_frame;

static int city_write_capture(HANDLE file, const void* data, DWORD bytes)
{
    DWORD written;
    return WriteFile(file, data, bytes, &written, NULL) && written == bytes;
}

static void __stdcall city_capture_force(const float* params, unsigned pass, void* particles,
                                         const uint16_t* table, const uint16_t* indices, unsigned slots)
{
    HANDLE file = INVALID_HANDLE_VALUE;
    unsigned count = 0;
    if (pass == 1 && slots >= 2048 && slots <= CITY_FORCE_MAX_SLOTS &&
        !InterlockedCompareExchange(&g_city_capture_busy, 1, 0)) {
        unsigned frame = g_ctl->frames_total;
        if (g_city_capture_count < 8 && (!g_city_capture_count || frame - g_city_capture_frame >= 30)) {
            for (unsigned slot = 0; slot < slots; ++slot) {
                unsigned n = table[slot * 5 + 3];
                if (n != 0xffff) count += n;
            }
            if (count >= 1024 && count <= CITY_FORCE_MAX_PARTICLES) {
                file = CreateFileA(g_city_capture_file, FILE_APPEND_DATA, FILE_SHARE_READ, NULL,
                                   OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
                if (file != INVALID_HANDLE_VALUE) {
                    unsigned short cw;
                    __asm fnstcw cw
                    CityForceCapture header = { CITY_FORCE_MAGIC, count, slots, frame, _mm_getcsr(), cw };
                    memcpy(header.params, params, sizeof header.params);
                    uint16_t* buckets = (uint16_t*)calloc(slots * 5, sizeof(uint16_t));
                    int wrote = 0;
                    if (buckets) {
                        for (unsigned slot = 0; slot < slots; ++slot) {
                            const uint16_t* src = table + slot * 5;
                            uint16_t* dst = buckets + slot * 5;
                            if (src[3] == 0xffff) dst[3] = 0xffff;
                            else memcpy(dst, src, 10);
                        }
                        wrote = city_write_capture(file, &header, sizeof header) &&
                                city_write_capture(file, buckets, slots * 10) &&
                                city_write_capture(file, indices, count * 2) &&
                                city_write_capture(file, particles, count * 64);
                        free(buckets);
                    }
                    if (!wrote) {
                        CloseHandle(file);
                        file = INVALID_HANDLE_VALUE;
                        g_city_capture_count = 8;
                        logf_("par/sph: City force capture write failed");
                    }
                }
            }
        }
        if (file == INVALID_HANDLE_VALUE) InterlockedExchange(&g_city_capture_busy, 0);
    }

    g_city_own_force(params, pass, particles, table, indices, slots);
    if (file != INVALID_HANDLE_VALUE) {
        if (city_write_capture(file, particles, count * 64)) {
            g_city_capture_frame = g_ctl->frames_total;
            ++g_city_capture_count;
            logf_("par/sph: City force capture %u: %u particles, %u slots", g_city_capture_count, count, slots);
        } else {
            g_city_capture_count = 8;
            logf_("par/sph: City force capture output write failed");
        }
        CloseHandle(file);
        InterlockedExchange(&g_city_capture_busy, 0);
    }
}

static void city_install_force_capture(unsigned char* base)
{
    unsigned char* site = base + 0x0A94DB;
    if (site[0] != 0xE8 || site + 5 + *(int*)(site + 1) != base + 0x0A7CA0 ||
        memcmp(site + 5, "\x8B\x84\x24\x84\x00\x00\x00", 7)) return;
    DWORD old, ignored;
    if (!VirtualProtect(site, 5, PAGE_EXECUTE_READWRITE, &old)) return;
    snprintf(g_city_capture_file, sizeof g_city_capture_file, "%s%s", g_ctl->dir, CITY_FORCE_FILE);
    g_city_own_force = (CityOwnForce)(base + 0x0A7CA0);
    *(int*)(site + 1) = (int)((unsigned char*)city_capture_force - (site + 5));
    VirtualProtect(site, 5, old, &ignored);
    FlushInstructionCache(GetCurrentProcess(), site, 5);
    logf_("par/sph: City force capture ready");
}

static DWORD WINAPI city_result_wait(HANDLE event, DWORD timeout)
{
    ULONG_PTR caller = (ULONG_PTR)_ReturnAddress() - (ULONG_PTR)g_city_wait_core;
    if (timeout != INFINITE || (caller != 0x10045F && caller != 0x100480))
        return g_city_wait_original(event, timeout);

    DWORD last_error = GetLastError();
    LARGE_INTEGER start, end;
    QueryPerformanceCounter(&start);
    SetLastError(last_error);
    DWORD result = g_city_wait_original(event, timeout);
    last_error = GetLastError();
    QueryPerformanceCounter(&end);
    logf_("par/sph: City result wait site=%06X frame=%lu result=%lu wall_us=%.0f", (unsigned)caller,
          (unsigned long)g_ctl->frames_total, result, (end.QuadPart - start.QuadPart) / g_freq_us);
    SetLastError(last_error);
    return result;
}

static void city_install_wait_trace(unsigned char* base)
{
    // NpScene::checkResults loads WaitForSingleObject into edi and calls it
    // with INFINITE at these two sites. Other callers use the original import.
    static const unsigned char load_wait[] = { 0x8B, 0x3D };
    void** slot = (void**)(base + 0x2780B4);
    if (memcmp(base + 0x10042F, load_wait, sizeof load_wait) ||
        *(void***)(base + 0x100431) != slot ||
        memcmp(base + 0x10045D, "\xFF\xD7", 2) || memcmp(base + 0x10047E, "\xFF\xD7", 2) ||
        *slot != (void*)GetProcAddress(GetModuleHandleA("kernel32.dll"), "WaitForSingleObject")) {
        logf_("par/sph: City result wait signatures did not match");
        return;
    }
    DWORD old, ignored;
    if (!VirtualProtect(slot, sizeof *slot, PAGE_READWRITE, &old)) {
        logf_("par/sph: cannot protect City result wait import");
        return;
    }
    g_city_wait_core = base;
    g_city_wait_original = (DWORD (WINAPI *)(HANDLE, DWORD))*slot;
    InterlockedExchangePointer(slot, (void*)city_result_wait);
    VirtualProtect(slot, sizeof *slot, old, &ignored);
    logf_("par/sph: City result wait trace ready");
}

static QCell g_t[MAXT];
static unsigned short g_Acopy[MAXT][56]; static unsigned char g_cellcopy[MAXT][16];
static LONGLONG g_tasks_total;
static unsigned long g_range_cuts[NIDS / 32];
static unsigned short g_next_cut[NIDS];

// Splits the queued cells into tasks (returns the task count, or 0 if some cell does not look the way this code expects: the caller then runs serially).
static int make_tasks(int n, int* ranges_enabled)
{
    int nt = 0;
    for (int i = 0; i < n; ++i) {
        const QCell* c = &g_q.c[i];
        const unsigned short* A = (const unsigned short*)c->A; const unsigned char* cell = (const unsigned char*)c->cell;
        unsigned cnt = *(const unsigned short*)(cell + 6), b188 = *(const unsigned short*)(c->B + 0x188);
        unsigned sum = 0; for (int k = 0; k < 27; ++k) sum += A[k];
        if (sum != cnt || (sum && A[27] != *(const unsigned short*)(cell + 8))) { g_exact_fail++; return 0; }   // own range = union of the 27 sub-cells, in order
        if (g_city_approx_active && cnt > g_city_approx_chunk) {
            unsigned pieces = (cnt + g_city_approx_chunk - 1) / g_city_approx_chunk;
            if ((unsigned)*(const unsigned short*)(cell + 8) + cnt > NIDS) return 0;
            if (nt + pieces > MAXT) return 0; // original serial queue on overflow
            *ranges_enabled = g_city_chunk_ranges;
            if (++g_city_approx_cells == 1) logf_("par/sph: City approximate dense SPH exercised: %u particles -> %u chunks", cnt, pieces);
            for (unsigned start = 0; start < cnt; start += g_city_approx_chunk) {
                unsigned count = cnt - start; if (count > g_city_approx_chunk) count = g_city_approx_chunk;
                memcpy(g_Acopy[nt], A, 108);
                for (int k = 0; k < NREC; ++k) g_Acopy[nt][k] = 0;
                memcpy(g_cellcopy[nt], cell, 16);
                *(unsigned short*)(g_cellcopy[nt] + 6) = (unsigned short)count;
                *(unsigned short*)(g_cellcopy[nt] + 8) = (unsigned short)(*(const unsigned short*)(cell + 8) + start);
                g_t[nt] = *c; g_t[nt].A = g_Acopy[nt]; g_t[nt].cell = g_cellcopy[nt];
                g_t[nt].src = i; g_t[nt].kind = g_city_chunk_ranges ? TASK_CHUNK : TASK_OWN; ++nt;
            }
            continue;
        }
        int nk = 0; for (int k = 0; k < NREC; ++k) if (A[k]) ++nk;
        int dense = cnt > 100 || b188 > 100;
        int split = !g_nosplit && nk >= 2 && (!dense || b188 >= cnt) && nt + nk + 1 <= MAXT;
        if (!split) { if (nt >= MAXT) return 0; g_t[nt] = *c; g_t[nt].src = i; g_t[nt].kind = TASK_WHOLE; ++nt; continue; }
        if (cnt) {                                                            // own pairs: real cell record, no neighbour lists
            memcpy(g_Acopy[nt], A, 108); for (int k = 0; k < NREC; ++k) g_Acopy[nt][k] = 0;
            g_t[nt] = *c; g_t[nt].A = g_Acopy[nt]; g_t[nt].src = i; g_t[nt].kind = TASK_OWN; ++nt;
        }
        for (int k = 0; k < NREC; ++k) {
            if (!A[k]) continue;
            memcpy(g_Acopy[nt], A, 108); for (int q = 0; q < NREC; ++q) if (q != k) g_Acopy[nt][q] = 0;
            memcpy(g_cellcopy[nt], cell, 16); *(unsigned short*)(g_cellcopy[nt] + 6) = 0;
            g_t[nt] = *c; g_t[nt].A = g_Acopy[nt]; g_t[nt].cell = g_cellcopy[nt]; g_t[nt].src = i; g_t[nt].kind = 1 + k; ++nt;
        }
    }
    return nt;
}

typedef struct ParticleRange { unsigned short start, count; } ParticleRange;
#define MAX_RANGES (27 + NREC * 20)

// A [0..26] = counts, A [27..53] = first indices. B [e] = count, B [0x62+e] = first index.
static int task_ranges(const QCell* c, ParticleRange* ranges)
{
    if (c->kind == TASK_CHUNK) {
        const unsigned short* cell = (const unsigned short*)c->cell;
        // The City own-block path builds its spatial table from this slice.
        // Native block pairs stay within the slice; zero A counts skip neighbour cells.
        ranges[0] = (ParticleRange){ cell[4], cell[3] };
        return 1;
    }
    const unsigned short* A = (const unsigned short*)g_q.c[c->src].A;
    const unsigned short* B = (const unsigned short*)c->B;
    int n = 0;
    if (c->kind <= TASK_OWN) {
        for (int k = 0; k < 27; ++k) if (A[k]) ranges[n++] = (ParticleRange){ A[27 + k], A[k] };
    }
    if (c->kind == TASK_OWN) return n;
    for (int k = 0; k < NREC; ++k) {
        if ((c->kind > 0 && k != c->kind - 1) || !A[k]) continue;
        ranges[n++] = (ParticleRange){ A[27 + k], A[k] };
        const unsigned* rec = g_tab + 20 * k; // table bounds checked at install
        for (unsigned t = 0; t < rec[0]; ++t) {
            unsigned e = rec[1 + t];
            if (B[e]) ranges[n++] = (ParticleRange){ B[0x62 + e], B[e] };
        }
    }
    return n;
}

// Split overlapping intervals at every endpoint so that tasks sharing even part of a
// sub-cell name the same dependency. Zero denotes no next endpoint below NIDS.
static int build_range_cuts(int nt)
{
    memset(g_range_cuts, 0, sizeof(g_range_cuts));
    for (int i = 0; i < nt; ++i) {
        ParticleRange ranges[MAX_RANGES];
        int n = task_ranges(&g_t[i], ranges);
        for (int j = 0; j < n; ++j) {
            unsigned start = ranges[j].start, end = start + ranges[j].count;
            if (end > NIDS) return 0;
            g_range_cuts[start / 32] |= 1ul << (start % 32);
            if (end < NIDS) g_range_cuts[end / 32] |= 1ul << (end % 32);
        }
    }
    unsigned short next = 0;
    for (int i = NIDS / 32 - 1; i >= 0; --i) {
        unsigned long bits = g_range_cuts[i], bit;
        while (_BitScanReverse(&bit, bits)) {
            unsigned id = (unsigned)i * 32 + bit;
            g_next_cut[id] = next;
            next = (unsigned short)id;
            bits &= ~(1ul << bit);
        }
    }
    return 1;
}

// Returns the critical path length (>= 1), or 0 if the plan cannot be built (the caller then runs the queue serially).
static int build_plan(int nt, int* nedges, int ranges_enabled)
{
    ++g_gen; int ne = 0, depth = 0;
    for (int i = 0; i < nt; ++i) {
        ParticleRange ranges[MAX_RANGES];
        int n = task_ranges(&g_t[i], ranges);
        ++g_stampn;
        ++g_pst; int d = 0; g_pred[i] = 0;
        for (int t = 0; t < n; ++t) {
            unsigned id = ranges[t].start, end = id + ranges[t].count;
            do {
                if (g_stamp[id] != g_stampn) {
                    g_stamp[id] = g_stampn;
                    if (g_last_gen[id] == g_gen) {
                        int p = g_last[id];
                        if (g_pstamp[p] != g_pst) {
                            g_pstamp[p] = g_pst;
                            if (ne >= MAXE) { g_edge_fail++; return 0; }
                            g_efrom[ne] = p; g_eto[ne] = i; ++ne; g_pred[i]++;
                            if (g_depth[p] > d) d = g_depth[p];
                        }
                    }
                    g_last_gen[id] = g_gen; g_last[id] = i;
                }
                id = ranges_enabled ? g_next_cut[id] : 0;
            } while (id && id < end);
        }
        g_depth[i] = d + 1; if (d + 1 > depth) depth = d + 1;
    }
    memset(g_sstart, 0, sizeof(int) * (nt + 2));                            // CSR successor lists
    for (int e = 0; e < ne; ++e) g_sstart[g_efrom[e] + 1]++;
    for (int i = 0; i < nt; ++i) g_sstart[i + 1] += g_sstart[i];
    { static int fill[MAXT + 2]; memcpy(fill, g_sstart, sizeof(int) * (nt + 1));
      for (int e = 0; e < ne; ++e) g_succ[fill[g_efrom[e]]++] = g_eto[e]; }
    *nedges = ne;
    return depth;
}

static void run_serial(int n, LARGE_INTEGER t0)
{
    LARGE_INTEGER t1;
    for (int i = 0; i < n; ++i) run_cell(&g_q.c[i]);
    QueryPerformanceCounter(&t1); g_flushes_ser++; g_cells_ser += n; g_ser_us += (double)(t1.QuadPart - t0.QuadPart) / g_freq_us;
}

static void sph_flush(void)
{
    int n = g_q.n; if (!n) return;
    g_q.n = 0;
    LARGE_INTEGER t0, t1, t2; QueryPerformanceCounter(&t0);
    int helpers = g_want - 1; if (helpers > MAXW) helpers = MAXW;
    // City Mode 3: a pass with a few cells can still hold one of several thousand particles (12 ms serially in the benchmark's smoke). The cell-count
    // threshold would run it with the original interactions and on one thread, so dense cells always go through the chunk plan.
    int city_dense = 0;
    if (g_city_approx_active && helpers >= 1)
        for (int i = 0; i < n && !city_dense; ++i) city_dense = *(const unsigned short*)((const unsigned char*)g_q.c[i].cell + 6) > g_city_approx_chunk;
    int large = 0; for (int i = 0; i < n; ++i) large += is_large(&g_q.c[i]);
    if ((n < MIN_CELLS && !city_dense && !large) || helpers < 1) { run_serial(n, t0); return; }
    int ranges_enabled = 0;
    int nt = make_tasks(n, &ranges_enabled);
    int ne = 0, nlev = 0;
    if (nt && (!ranges_enabled || build_range_cuts(nt))) nlev = build_plan(nt, &ne, ranges_enabled);
    if (nt && !nlev && ranges_enabled) {
        for (int i = 0; i < nt; ++i) if (g_t[i].kind == TASK_CHUNK) g_t[i].kind = TASK_OWN;
        ranges_enabled = 0;
        nlev = build_plan(nt, &ne, 0);
    }
    if (nlev <= 0) { run_serial(n, t0); return; }                           // unexpected data: stay exact, run serially
    if (ranges_enabled && ++g_city_range_plans == 1) logf_("par/sph: City chunk range plan exercised");
    SJob* j = &g_job;
    j->n = nt; j->q = g_t; j->pred = g_pred; j->succ_start = g_sstart; j->succ = g_succ; j->ready = g_ready;
    for (int i = 0; i < nt + 1; ++i) g_ready[i] = -1;
    int nr = 0;
    for (int i = 0; i < nt; ++i) if (g_pred[i] == 0) g_ready[nr++] = i;
    j->tail = nr;
    j->large = 0; for (int i = 0; i < nt; ++i) j->large += is_large(&g_t[i]);
    j->head = 0; j->completed = 0; j->finished = 0; j->work = 0; j->idle = 0; j->tt = g_tt;
    { unsigned short cw; __asm { fnstcw cw } j->cw = cw; j->csr = _mm_getcsr(); }
    int h = helpers; if (city_dense) { if (h > nt - 1) h = nt - 1; } else if (h > nt / 8) h = nt / 8;    // chunk tasks are few and large: one thread each
    if (h > MAXW) h = MAXW;
    { int width = nt / nlev; if (h > width) h = width; }                 // the graph cannot keep more threads busy than tasks / critical path
    if (j->large && h < 5) h = helpers < 5 ? helpers : 5;                   // they share the pairs of a large cell; more than 5 add little
    if (h < 1) h = 1;
    if (g_nw < helpers) ensure_pool(helpers);                             // the whole pool at once, the first time SPH work shows up (not one thread at a time during play)
    if (h > g_nw) h = g_nw;
    QueryPerformanceCounter(&t1);
    for (int i = 0; i < h; ++i) { g_w[i].job = j; _InterlockedIncrement(&g_w[i].ticket); if (g_w[i].sleeping) SetEvent(g_w[i].go); }
    run_tasks(j);
    LARGE_INTEGER tm; QueryPerformanceCounter(&tm);
    { unsigned s = 0; while (j->finished < h) { _mm_pause(); if (++s > 20000) { SwitchToThread(); s = 0; } } }
    QueryPerformanceCounter(&t2);
    { double wall = (double)(t2.QuadPart - t0.QuadPart) / g_freq_us;
      if (wall > 8000.0) SLOWLOG("par/sph: SLOW flush %.2f ms: %d cells -> %d tasks, %d edges, critical path %d, %d helpers; setup %.2f ms, main busy %.2f ms, main waited for helpers %.2f ms, work %.2f ms, idle (waiting for ready tasks) %.2f ms",
              wall / 1000.0, n, nt, ne, nlev, h, (double)(t1.QuadPart - t0.QuadPart) / g_freq_us / 1000.0, (double)(tm.QuadPart - t1.QuadPart) / g_freq_us / 1000.0, (double)(t2.QuadPart - tm.QuadPart) / g_freq_us / 1000.0, (double)j->work / g_freq_us / 1000.0, (double)j->idle / g_freq_us / 1000.0); }
    g_flushes_par++; g_cells_par += n; g_tasks_total += nt; g_levels_total += nlev; g_edges_total += ne; if (nlev > g_maxlev) g_maxlev = nlev;
    g_build_us += (double)(t1.QuadPart - t0.QuadPart) / g_freq_us; g_wall_us += (double)(t2.QuadPart - t0.QuadPart) / g_freq_us;
    g_work_us += (double)j->work / g_freq_us;
    {   // longest single task, and the critical path weighted with the measured task times (a lower bound for the wall time with unlimited threads)
        double mx = 0, cpmax = 0;
        for (int i = 0; i < nt; ++i) g_cp[i] = (double)g_tt[i] / g_freq_us;
        for (int e = 0; e < ne; ++e) { int f = g_efrom[e], tt2 = g_eto[e]; double c = g_cp[f] + (double)g_tt[tt2] / g_freq_us; if (c > g_cp[tt2]) g_cp[tt2] = c; }
        for (int i = 0; i < nt; ++i) { double t3 = (double)g_tt[i] / g_freq_us; if (t3 > mx) mx = t3; if (g_cp[i] > cpmax) cpmax = g_cp[i]; }
        g_maxtask_us += mx; g_cpw_us += cpmax;
        if (g_city_trace)
            logf_("par/sph: City flush pass=%u cells=%d tasks=%d edges=%d ranges=%d helpers=%d ready_initial=%d wall_us=%.0f setup_us=%.0f work_us=%.0f idle_us=%.0f main_tail_us=%.0f longest_us=%.0f path_us=%.0f",
                  g_q.flag, n, nt, ne, ranges_enabled, h, nr, (t2.QuadPart - t0.QuadPart) / g_freq_us,
                  (t1.QuadPart - t0.QuadPart) / g_freq_us, j->work / g_freq_us, j->idle / g_freq_us,
                  (t2.QuadPart - tm.QuadPart) / g_freq_us, mx, cpmax);
    }
    if (g_stats && (g_flushes_par % 400) == 0)
        logf_("par/sph: %lld parallel flushes (avg %.0f cells -> %.0f tasks, critical path %.1f tasks, wall %.2f ms incl. %.2f ms setup, work %.2f ms = x%.1f; longest task %.2f ms, weighted critical path %.2f ms), %lld serial (%.0f cells, %.2f ms) | max path %d",
              g_flushes_par, (double)g_cells_par / g_flushes_par, (double)g_tasks_total / g_flushes_par, (double)g_levels_total / g_flushes_par, g_wall_us / g_flushes_par / 1000.0, g_build_us / g_flushes_par / 1000.0,
              g_work_us / g_flushes_par / 1000.0, g_work_us / g_wall_us, g_maxtask_us / g_flushes_par / 1000.0, g_cpw_us / g_flushes_par / 1000.0, g_flushes_ser, g_flushes_ser ? (double)g_cells_ser / g_flushes_ser : 0.0, g_flushes_ser ? g_ser_us / g_flushes_ser / 1000.0 : 0.0, g_maxlev);
}

// ---- called from the thunks (all registers are saved there)
static void __cdecl sph_begin(const unsigned* args)                   // args = a1..a4 of 8FBB0 (a4 = flag: 0 = SPH)
{
    if (!g_on || args[3] != 0) return;
    ParCtl* cc = g_ctl;
    if (!cc->enabled || cc->threads < 2) return;
    if (_InterlockedCompareExchange(&g_busy, 1, 0) != 0) { g_passes_busy++; return; }
    g_city_approx_active = g_city_approx_chunk && (g_city_approx_fixture || cc->effects_mode == 1);
    if (g_city_approx_chunk && g_city_approx_last != g_city_approx_active) {
        g_city_approx_last = g_city_approx_active;
        logf_("par/sph: City approximate dense SPH %s", g_city_approx_active ? "active" : "off");
    }
    g_want = cc->threads; g_q.n = 0; g_q.flag = 0; t_active = 1;
    { LARGE_INTEGER q; QueryPerformanceCounter(&q); g_pass_t0 = q.QuadPart; }
}

static void __cdecl sph_end(void)
{
    if (!t_active) return;
    if (g_q.n) { logf_("par/sph: %d cells still queued at the end of the pass - running them now", g_q.n); sph_flush(); }
    { LARGE_INTEGER q; QueryPerformanceCounter(&q); double us = (double)(q.QuadPart - g_pass_t0) / g_freq_us;
      if (g_city_trace) logf_("par/sph: City pass total_us=%.0f approx=%d", us, g_city_approx_active);
      if (us > 20000.0) SLOWLOG("par/sph: SLOW SPH pass %.2f ms (whole 8FBB0 call incl. the serial init loops)", us / 1000.0); }
    t_active = 0; g_busy = 0;
}

static int __cdecl sph_enqueue(const unsigned* a, void* pb)           // a = the 5 stack arguments of 8EE00; returns 1 if queued
{
    if (!t_active) return 0;
    if (g_q.n && g_q.flag != a[0]) sph_flush();
    if (g_q.n >= MAXQ) { sph_flush(); return 0; }                     // the original call then runs inline, after everything queued before it
    QCell* c = &g_q.c[g_q.n]; unsigned char* B = g_q.B[g_q.n];
    memcpy(B, (void*)(size_t)a[4], BBYTES);
    c->flag = a[0]; c->obj = (void*)(size_t)a[1]; c->cell = (void*)(size_t)a[2]; c->A = (void*)(size_t)a[3]; c->B = B; c->pb = pb; c->src = g_q.n; c->kind = -1;
    g_q.flag = a[0]; g_q.n++;
    return 1;
}

static void __cdecl sph_flush_c(void) { if (t_active) sph_flush(); }

// ---- thunks (the call sites are patched to call these; they preserve every register the original code relies on)
static __declspec(naked) void thunk_pass(void)                        // replaces `call 8FBB0` (eax = state, edi = parameters, 4 stack args, callee cleans)
{
    __asm {
        push eax
        push ecx
        push edx
        lea eax, [esp + 16]
        push eax
        call sph_begin
        add esp, 4
        pop edx
        pop ecx
        pop eax
        push dword ptr [esp + 16]
        push dword ptr [esp + 16]
        push dword ptr [esp + 16]
        push dword ptr [esp + 16]
        call dword ptr [g_real_pass]
        push eax
        push ecx
        push edx
        call sph_end
        pop edx
        pop ecx
        pop eax
        ret 0x10
    }
}

static __declspec(naked) void thunk_p2(void)                          // replaces `call 8F9E0`: finish pass 1 first
{
    __asm {
        push eax
        push ecx
        push edx
        call sph_flush_c
        pop edx
        pop ecx
        pop eax
        jmp dword ptr [g_real_p2]
    }
}

static __declspec(naked) void thunk_tail(void)                        // replaces `call 8EB50` at the end of pass 2: finish pass 2 first
{
    __asm {
        push eax
        push ecx
        push edx
        call sph_flush_c
        pop edx
        pop ecx
        pop eax
        jmp dword ptr [g_real_tail]
    }
}

static __declspec(naked) void thunk_cell(void)                        // replaces `call 8EE00` (edi = parameters, 5 stack args, callee cleans)
{
    __asm {
        push eax
        push ecx
        push edx
        push edi
        lea eax, [esp + 20]
        push eax
        call sph_enqueue
        add esp, 8
        test eax, eax
        pop edx
        pop ecx
        pop eax
        jz not_queued
        ret 0x14
    not_queued:
        jmp dword ptr [g_real_cell]
    }
}

// ---- install
void par_bl2_sph_install(unsigned char* base, int stats, int game)
{
    const SphBuild* b = game == PC_GAME_ARKHAM_CITY ? &sph_city : game == PC_GAME_ALICE ? &sph_alice : game == PC_GAME_BUREAU ? &sph_bureau :
                         game == PC_GAME_TPS ? &sph_tps : &sph_bl2;
    char p[MAX_PATH * 2]; snprintf(p, sizeof(p), "%spar_nosph.txt", g_ctl->dir);
    if (GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES || (GetEnvironmentVariableA("PXPAR_NOSPH", p, 4) && p[0] == '1')) { logf_("par/sph: disabled (par_nosph.txt / PXPAR_NOSPH)"); return; }
    g_stats = stats; g_nosplit = 1;                                          // splitting a cell into per-list tasks is correct (hash-verified) but gained almost nothing: opt-in with PXPAR_SPHSPLIT=1
    if (game == PC_GAME_ARKHAM_CITY) {
        char exe[MAX_PATH], test[16]; GetModuleFileNameA(NULL, exe, sizeof exe);
        const char* name = strrchr(exe, '\\'); name = name ? name + 1 : exe;
        if (!_stricmp(name, "minisim.exe") && GetEnvironmentVariableA("PXPAR_CITY_APPROX_TEST", test, sizeof test)) {
            unsigned chunk = (unsigned)atoi(test);
            if (chunk >= 128 && chunk <= 2048) { g_city_approx_chunk = chunk; g_city_approx_fixture = 1; logf_("par/sph: SIMULATOR-ONLY approximate chunks %u; cross interactions omitted", chunk); }
        }
        if (!_stricmp(name, "BatmanAC.exe") && par_core_file_matches(GetModuleHandleA(NULL), 21135688, 0xA559ADA8u)) {
            char path[MAX_PATH * 2]; snprintf(path, sizeof path, "%spar_nocitysphapprox.txt", g_ctl->dir);
            if (GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES) {
                g_city_approx_chunk = 512; logf_("par/sph: City experimental approximate dense SPH ready (512 particles; Mode 3 only)");
            }
            snprintf(path, sizeof path, "%spar_citysphcapture.txt", g_ctl->dir);
            if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES) city_install_force_capture(base);
        }
        // Chunks of one dense cell write disjoint particle ranges, so the range plan lets them run side by side (same interactions and result as the
        // chained plan; fixture hashes match). On since 2026-11-12; par_citynosphranges.txt restores the chained plan for comparison.
        snprintf(p, sizeof(p), "%spar_citynosphranges.txt", g_ctl->dir);
        g_city_chunk_ranges = g_city_approx_chunk && GetFileAttributesA(p) == INVALID_FILE_ATTRIBUTES;
        snprintf(p, sizeof(p), "%spar_citysphtrace.txt", g_ctl->dir);
        g_city_trace = GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES;
    }
    { char e[16]; if (GetEnvironmentVariableA("PXPAR_SPHSPIN", e, sizeof e)) g_spin = (unsigned)atoi(e); if (GetEnvironmentVariableA("PXPAR_SPHYIELD", e, sizeof e)) g_yield = atoi(e);
      if (g_spin != 3000 || g_yield) logf_("par/sph: waiting threads yield after %u spins (%s)", g_spin, g_yield ? "Sleep(0)" : "SwitchToThread"); }
    { char e[4]; if (GetEnvironmentVariableA("PXPAR_SPHSPLIT", e, 4) && e[0] == '1') { g_nosplit = 0; logf_("par/sph: task splitting ON (PXPAR_SPHSPLIT)"); } }
    { char marker[MAX_PATH * 2]; snprintf(marker, sizeof marker, "%spar_sphsplit.txt", g_ctl->dir);
      if (GetFileAttributesA(marker) != INVALID_FILE_ATTRIBUTES) { g_nosplit = 0; logf_("par/sph: task splitting ON (par_sphsplit.txt)"); } }
    LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_freq_us = (double)f.QuadPart / 1e6;
    g_real_cell = base + b->cell; g_real_pass = base + b->pass; g_real_p2 = base + b->p2; g_real_tail = base + b->tail;
    g_tab = (const unsigned*)(base + b->table);
    for (int k = 0; k < NREC; ++k) {                                          // sanity: 26 records {count <= 19, indices <= 98}
        const unsigned* rec = g_tab + 20 * k;
        if (rec[0] > 19) { logf_("par/sph: neighbour table record %d has %u entries - not installed", k, rec[0]); return; }
        for (unsigned t = 0; t < rec[0]; ++t) if (rec[1 + t] > 98) { logf_("par/sph: neighbour table record %d entry %u = %u - not installed", k, t, rec[1 + t]); return; }
    }
    static const unsigned char sig_cell[] = { 0x8B, 0x54, 0x24, 0x0C, 0x0F, 0xB7, 0x42, 0x06, 0x8B, 0x4C, 0x24, 0x14, 0x83, 0xEC };
    if (memcmp(base + b->cell, sig_cell, sizeof(sig_cell)) || base[b->cell + sizeof(sig_cell)] != b->frame) { logf_("par/sph: pair function signature mismatch - not installed"); return; }
    { const unsigned sites[] = { b->site_cell1, b->site_cell2, b->site_tail, b->site_p2, b->site_pass };
      const unsigned targets[] = { b->cell, b->cell, b->tail, b->p2, b->pass };
      void* thunks[] = { (void*)thunk_cell, (void*)thunk_cell, (void*)thunk_tail, (void*)thunk_p2, (void*)thunk_pass };
      unsigned lo = sites[0], hi = sites[0] + 5; DWORD old, ignored;
      for (unsigned i = 0; i < 5; ++i) { unsigned char* p = base + sites[i];
          if (p[0] != 0xE8 || p + 5 + *(int*)(p + 1) != base + targets[i]) { logf_("par/sph: call site mismatch at core+0x%X - not installed", sites[i]); return; }
          if (sites[i] < lo) lo = sites[i]; if (sites[i] + 5 > hi) hi = sites[i] + 5;
      }
      // Acquire write access for the whole code range before changing any call. This avoids
      // a partially patched dispatcher if protection of a later call site fails.
      if (!VirtualProtect(base + lo, hi - lo, PAGE_EXECUTE_READWRITE, &old)) { logf_("par/sph: cannot make call sites writable - not installed"); return; }
      for (unsigned i = 0; i < 5; ++i) { unsigned char* p = base + sites[i]; *(int*)(p + 1) = (int)((unsigned char*)thunks[i] - (p + 5)); }
      VirtualProtect(base + lo, hi - lo, old, &ignored);
      FlushInstructionCache(GetCurrentProcess(), base + lo, hi - lo);
    }
    snprintf(p, sizeof(p), "%spar_nosphpairs.txt", g_ctl->dir);
    if (game == PC_GAME_ALICE) logf_("par/sph: original pair loops (the faster ones are checked on the cores of Borderlands 2, the Pre-Sequel, The Bureau and Arkham City only)");
    else if (GetFileAttributesA(p) == INVALID_FILE_ATTRIBUTES) par_sph_pairs_init(); else logf_("par/sph: original pair loops (par_nosphpairs.txt)");
    g_on = 1;
    if (g_city_trace) city_install_wait_trace(base);
    logf_("par/sph: SPH passes hooked (cells of a pass are queued, ordered into conflict levels and run on the thread pool)");
}

void par_bl2_sph_report(void)
{
    if (!g_on) return;
    if (g_flushes_par || g_flushes_ser || g_passes_busy)
        logf_("par/sph: %lld parallel flushes (avg %.0f cells, critical path %.1f, wall %.2f ms incl. %.2f ms setup, work %.2f ms = x%.1f), %lld serial flushes, %ld busy passes, max levels %d, plan mismatches %d, %ld large cells, %ld cells by the original code",
              g_flushes_par, g_flushes_par ? (double)g_cells_par / g_flushes_par : 0.0, g_flushes_par ? (double)g_levels_total / g_flushes_par : 0.0,
              g_flushes_par ? g_wall_us / g_flushes_par / 1000.0 : 0.0, g_flushes_par ? g_build_us / g_flushes_par / 1000.0 : 0.0,
              g_flushes_par ? g_work_us / g_flushes_par / 1000.0 : 0.0, g_wall_us > 0 ? g_work_us / g_wall_us : 0.0, g_flushes_ser, (long)g_passes_busy, g_maxlev, g_exact_fail, (long)g_large_cells, (long)g_original_cells);
}
