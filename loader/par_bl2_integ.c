// par_bl2_integ.c - threaded integration of fluids without particle interaction (Alice: Madness Returns and Arkham City cores, PhysX 2.8.4).
//
// The fluid step's dynamics task (profiler zone FL_DYN) calls the dispatcher (Alice 0x0664A0, City 0x0A9BC0). For a fluid without particle
// interaction (the Pepper Grinder's pepper, debris) it takes the branch that calls, at Alice 0x0664E2, the packet loop 0x065680:
//     for each of the 1,024 packet records (10 bytes: ..., u16 count @6, u16 first particle @8; count 0xFFFF = empty packet):
//         0x065440(params, particles + first * 64, count, dt, 1)            stdcall; eax = the packet table on entry to the loop
// 0x065440 integrates the particles of one packet: per particle it reads the fluid parameters, the time step and the particle's own 64-byte
// record and writes only that record (fields -4..+0x14 of its pointer; its only call is 0x001A30, an SSE square root). Packets hold disjoint
// particle ranges (their first indices come from the packet hash's prefix sum), so the packets can run on several threads in any order and every
// particle gets exactly the same instructions on the same inputs: bit-identical, given the calling thread's MXCSR and x87 control word (both are
// copied to the helpers). City's core is the same code 0x43720 higher (its integration 0x0A8B60 is the SPH hook's `tail`).
//
// The call site is redirected to thunk_integ. Under INTEG_MIN particles, with UnhobbleX off or one thread, or while another fluid's call holds the
// pool, the original loop runs. Check mode: par_integcheck.txt / PXPAR_INTEGCHECK=1 runs the threaded version, keeps its particle bytes, restores
// the originals, runs the original loop and compares every byte (the original's results are kept), and times both.
//
// OFF BY DEFAULT (opt in: par_integ.txt / PXPAR_INTEG=1, or check mode). Measured 2026-12-17 in Alice's Barrelbottom (vsync off, 8 threads): bit-exact
// (5,958 + 8,255 game calls compared, no difference; simulator hashes identical on both cores), but the work is too small to share: about 4,000
// particles a call take 0.040 ms in the original and 0.061 ms threaded (waking the helpers costs more), and the integration is only about 5 ms/s of
// FL_DYN's ~18. Kept for fluids with far more particles per call. See docs/ALICE_MADNESS_RETURNS_AUDIT.md.
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <intrin.h>
#include <xmmintrin.h>

#include "par_ctl.h"

extern void logf_(const char* fmt, ...);

#define INTEG_MIN   2048            // particles in one call below which the original loop runs (waking helpers costs more)
#define NPKT        1024
#define MAXW        31
#define CHUNKS_PER_THREAD 3

typedef void (__stdcall *integ_fn)(void* params, unsigned char* particles, unsigned count, float dt, unsigned flag);
static integ_fn g_integ;            // 0x065440 / 0x0A8B60
static void* g_loop;                // 0x065680 / 0x0A8DA0 (original; called with eax = packet table)
static int g_on, g_check;
static double g_freq_us = 1.0;
static volatile LONG g_busy;

typedef struct Item { unsigned char* p; unsigned count; } Item;
typedef struct IJob {
    Item items[NPKT]; int n; int chunk_start[MAXW * CHUNKS_PER_THREAD + 2]; int nchunks;
    void* params; float dt; unsigned short cw; unsigned csr;
    volatile LONG next, done;
} IJob;
static IJob g_job = { .next = 0x40000000 };

typedef struct IWorker { HANDLE th, go; volatile LONG ticket, sleeping; } IWorker;
static IWorker g_w[MAXW]; static int g_nw; static volatile LONG g_ticket;

static LONGLONG g_calls_par, g_calls_ser, g_parts_par, g_check_calls, g_check_bad;
static double g_wall_us, g_check_orig_us, g_check_thr_us;

static void run_chunks(IJob* j)
{
    for (;;) {
        LONG c = _InterlockedIncrement(&j->next) - 1;
        if (c >= j->nchunks) break;
        for (int i = j->chunk_start[c]; i < j->chunk_start[c + 1]; ++i) g_integ(j->params, j->items[i].p, j->items[i].count, j->dt, 1);
        _InterlockedIncrement(&j->done);
    }
}

static DWORD WINAPI iworker_main(LPVOID arg)
{
    IWorker* w = (IWorker*)arg; LONG seen = 0;
    for (;;) {
        LARGE_INTEGER t0, t1; QueryPerformanceCounter(&t0);
        while (g_ticket == seen) {                                          // spin ~300 us after a job, then sleep on the event
            _mm_pause(); QueryPerformanceCounter(&t1);
            if ((double)(t1.QuadPart - t0.QuadPart) / g_freq_us > 300.0) {
                w->sleeping = 1; MemoryBarrier();
                if (g_ticket == seen) WaitForSingleObject(w->go, INFINITE);
                w->sleeping = 0; QueryPerformanceCounter(&t0);
            }
        }
        seen = g_ticket;
        { unsigned short cw = g_job.cw; __asm { fldcw cw } _mm_setcsr(g_job.csr); }
        run_chunks(&g_job);
    }
}

static void ensure_pool(int helpers)
{
    if (helpers > MAXW) helpers = MAXW;
    while (g_nw < helpers) {
        IWorker* w = &g_w[g_nw]; w->go = CreateEventA(NULL, FALSE, FALSE, NULL); w->sleeping = 0;
        w->th = CreateThread(NULL, 64 * 1024, iworker_main, w, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
        if (!w->th) { CloseHandle(w->go); break; }
        ++g_nw;
    }
}

static void call_original(void* params, void* fluid, float dt, unsigned char* table)
{
    void* fn = g_loop;
    __asm {
        push dt
        push fluid
        push params
        mov eax, table
        call fn
    }
}

static void run_threaded(int threads)
{
    IJob* j = &g_job;
    unsigned total = 0; for (int i = 0; i < j->n; ++i) total += j->items[i].count;
    int want = threads * CHUNKS_PER_THREAD; if (want > MAXW * CHUNKS_PER_THREAD) want = MAXW * CHUNKS_PER_THREAD;
    j->nchunks = 0; j->chunk_start[0] = 0;                                  // contiguous chunks of about total / want particles
    { unsigned acc = 0, per = total / want + 1;
      for (int i = 0; i < j->n; ++i) { acc += j->items[i].count; if (acc >= per && j->nchunks < want - 1) { j->chunk_start[++j->nchunks] = i + 1; acc = 0; } }
      if (j->chunk_start[j->nchunks] < j->n || j->nchunks == 0) j->chunk_start[++j->nchunks] = j->n; }
    j->done = 0; MemoryBarrier(); j->next = 0;                              // next stays huge between jobs: a late helper finds nothing to take
    { unsigned short cw; __asm { fnstcw cw } j->cw = cw; j->csr = _mm_getcsr(); }
    int helpers = threads - 1; ensure_pool(helpers); if (helpers > g_nw) helpers = g_nw;
    MemoryBarrier(); _InterlockedIncrement(&g_ticket);
    for (int k = 0; k < helpers; ++k) if (g_w[k].sleeping) SetEvent(g_w[k].go);
    run_chunks(j);
    while (j->done < j->nchunks) _mm_pause();
    j->next = 0x40000000;
}

static void __stdcall integ_run(void* params, void* fluid, float dt, unsigned char* table)
{
    ParCtl* cc = g_ctl;
    if (!cc->enabled || cc->threads < 2 || _InterlockedCompareExchange(&g_busy, 1, 0) != 0) { g_calls_ser++; call_original(params, fluid, dt, table); return; }
    IJob* j = &g_job; unsigned char* particles = *(unsigned char**)((unsigned char*)fluid + 4);
    unsigned total = 0; unsigned char *lo = NULL, *hi = NULL; j->n = 0;
    for (int k = 0; k < NPKT; ++k) {                                         // the original loop's order and arguments
        const unsigned char* rec = table + k * 10;
        unsigned short count = *(const unsigned short*)(rec + 6);
        if (count == 0xFFFF) continue;
        unsigned char* p = particles + ((unsigned)*(const unsigned short*)(rec + 8) << 6);
        j->items[j->n].p = p; j->items[j->n].count = count; j->n++; total += count;
        if (count) { if (!lo || p < lo) lo = p; if (!hi || p + (count << 6) > hi) hi = p + (count << 6); }
    }
    if (total < INTEG_MIN) { g_busy = 0; g_calls_ser++; call_original(params, fluid, dt, table); return; }
    j->params = params; j->dt = dt;
    int threads = cc->threads; if (threads > MAXW + 1) threads = MAXW + 1;
    LARGE_INTEGER a, b; QueryPerformanceCounter(&a);
    if (g_check && lo) {
        size_t bytes = (size_t)(hi - lo);                                    // the packets' whole 64-byte records
        unsigned char* before = (unsigned char*)malloc(bytes); unsigned char* mine = (unsigned char*)malloc(bytes);
        if (before && mine) {
            memcpy(before, lo, bytes); LARGE_INTEGER c0, c1; QueryPerformanceCounter(&c0); run_threaded(threads); QueryPerformanceCounter(&c1);
            g_check_thr_us += (double)(c1.QuadPart - c0.QuadPart) / g_freq_us; memcpy(mine, lo, bytes); memcpy(lo, before, bytes);
            LARGE_INTEGER d0, d1; QueryPerformanceCounter(&d0); call_original(params, fluid, dt, table); QueryPerformanceCounter(&d1);
            g_check_orig_us += (double)(d1.QuadPart - d0.QuadPart) / g_freq_us;
            if (memcmp(mine, lo, bytes)) { if (++g_check_bad <= 20) logf_("par/integ: CHECK MISMATCH in a call of %u particles", total); }
            if (++g_check_calls % 200 == 0) logf_("par/integ: check mode: %lld calls compared, %lld mismatches; original %.3f ms, threaded %.3f ms per call", g_check_calls, g_check_bad,
                                                   g_check_orig_us / g_check_calls / 1000.0, g_check_thr_us / g_check_calls / 1000.0);
        } else call_original(params, fluid, dt, table);
        free(before); free(mine);
    } else run_threaded(threads);
    QueryPerformanceCounter(&b);
    if (!g_calls_par) logf_("par/integ: first threaded call: %u particles in %d packets, %d threads, %d chunks, %.3f ms", total, j->n, threads, j->nchunks, (double)(b.QuadPart - a.QuadPart) / g_freq_us / 1000.0);
    g_calls_par++; g_parts_par += total; g_wall_us += (double)(b.QuadPart - a.QuadPart) / g_freq_us;
    g_busy = 0;
}

static __declspec(naked) void thunk_integ(void)                         // replaces `call loop` (eax = packet table, 3 stack args, callee cleans)
{
    __asm {
        push eax
        push dword ptr [esp + 16]
        push dword ptr [esp + 16]
        push dword ptr [esp + 16]
        call integ_run
        ret 0x0C
    }
}

void par_bl2_integ_install(unsigned char* base, int game)
{
    unsigned site, loop, integ;
    if (game == PC_GAME_ALICE) { site = 0x0664E2; loop = 0x065680; integ = 0x065440; }
    else if (game == PC_GAME_ARKHAM_CITY) { site = 0x0664E2 + 0x43720; loop = 0x065680 + 0x43720; integ = 0x065440 + 0x43720; }
    else return;
    char p[MAX_PATH * 2], e[4];
    snprintf(p, sizeof p, "%spar_integcheck.txt", g_ctl->dir);
    g_check = GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES || (GetEnvironmentVariableA("PXPAR_INTEGCHECK", e, sizeof e) && e[0] == '1');
    snprintf(p, sizeof p, "%spar_integ.txt", g_ctl->dir);
    if (!g_check && GetFileAttributesA(p) == INVALID_FILE_ATTRIBUTES && !(GetEnvironmentVariableA("PXPAR_INTEG", e, sizeof e) && e[0] == '1')) return;   // off by default (see the header)
    static const unsigned char sig_loop[] = { 0x53, 0x8B, 0x5C, 0x24, 0x0C, 0x55, 0x8B, 0x6C, 0x24, 0x0C, 0x56, 0x8B, 0xF0, 0x57, 0x83, 0xC6, 0x06, 0xBF, 0x00, 0x04, 0x00, 0x00 };
    static const unsigned char sig_integ[] = { 0xF3, 0x0F, 0x10, 0x74, 0x24, 0x10, 0xF3, 0x0F, 0x10, 0x1D };
    unsigned char* s = base + site;
    if (memcmp(base + loop, sig_loop, sizeof sig_loop) || memcmp(base + integ, sig_integ, sizeof sig_integ) ||
        s[0] != 0xE8 || s + 5 + *(int*)(s + 1) != base + loop) { logf_("par/integ: code does not match - not installed"); return; }
    // the loop's call to the integration must be the one at loop+0x47 with the arguments described above
    if (base[loop + 0x47] != 0xE8 || base + loop + 0x4C + *(int*)(base + loop + 0x48) != base + integ) { logf_("par/integ: packet loop call mismatch - not installed"); return; }
    LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_freq_us = (double)f.QuadPart / 1e6;
    g_integ = (integ_fn)(base + integ); g_loop = base + loop;
    DWORD old;
    if (!VirtualProtect(s, 5, PAGE_EXECUTE_READWRITE, &old)) { logf_("par/integ: cannot patch the call site - not installed"); return; }
    *(int*)(s + 1) = (int)((unsigned char*)thunk_integ - (s + 5));
    VirtualProtect(s, 5, old, &old); FlushInstructionCache(GetCurrentProcess(), s, 5);
    g_on = 1;
    logf_("par/integ: integration of non-interacting fluids threaded by packet (core+0x%X -> 0x%X, from %d particles)%s", site, loop, INTEG_MIN, g_check ? "; CHECK MODE: every threaded call compared with the original" : "");
}

void par_bl2_integ_report(void)
{
    if (!g_on) return;
    logf_("par/integ: %lld threaded calls (avg %.0f particles, %.3f ms each), %lld original", g_calls_par,
          g_calls_par ? (double)g_parts_par / g_calls_par : 0.0, g_calls_par ? g_wall_us / g_calls_par / 1000.0 : 0.0, g_calls_ser);
    if (g_check) logf_("par/integ: check mode: %lld calls compared, %lld mismatches; same calls: original %.3f ms, threaded %.3f ms each", g_check_calls, g_check_bad,
                       g_check_calls ? g_check_orig_us / g_check_calls / 1000.0 : 0.0, g_check_calls ? g_check_thr_us / g_check_calls / 1000.0 : 0.0);
}
