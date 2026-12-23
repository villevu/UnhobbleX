// par_aa_fast.c - Arkham Asylum (its own PhysX 2.8.1.33 core): "fast debris", an OPT-IN, NOT bit-exact option that splits two serial
// passes of the debris scene over threads: the main contact generation (narrowphase) and the contact-force report pass after it.
// Off unless par_aafast.txt is in the loader's folder (or PXPAR_AAFAST=1).
// Measured in the second Scarecrow nightmare (AMD 5800X3D, 8 cores, Proton): the building tear-down 32-48 -> 60-62 fps; the debris
// compression at its end about 13 -> 16-28 fps (that part stays heavy: one huge contact group, a single-island solver step and more
// serial work remain; splitting the force-report item's own contact solve was tried and cost more in sync than it saved).
//
// Why: in the Scarecrow nightmares the game simulates thousands of bricks in one rigid-body scene. The scene's narrowphase,
// core+0x1E61B0, then takes up to half of all wall time on one core (up to ~11,000 touching pairs per step) and the frame rate drops.
//
// What the game does (serial branch from core+0x1E6254, taken with the default scheduler, [ctx+3Ch] == core+0x1E3AC0):
//     T = a thread context from the pool ([ctx+54h], core+0x1E5860), core+0x1E4670(T);
//     for each set bit idx of the active-pair bitmap ([ctx+114Ch], [ctx+1150h] words), lowest first:
//         pair = block [idx >> [ctx+1130h]] of [ctx+113Ch] + (idx & ([ctx+1124h] - 1)) * 60h
//         remember touching (bit 10h of [pair+4Ch]) as bit 20h;
//         if either shape changed since the pair's stamps: touching = [pair+40h]->update([pair+3Ch], T, pair+50h)  (slot 4, ret 0Ch)
//                                                          stamps = [ctx+11D0h], [ctx+11D4h]
//         else [pair+40h]->keep()  (slot 3)
//         touching -> bit 10h; if it changed: bit idx in [ctx+1154h] (grown by core+0x2332B0), [ctx+115Ch] or [ctx+1160h] += 1
//     T back to the pool (core+0x1E52A0, at core+0x1E6449).
// PhysX 2.8.1 has a parallel form of this loop (core+0x1E58D0, tasks core+0x251430), used only with a custom scheduler: the same
// per-pair code, one pool context per task, the changed bits and counts merged afterwards (OR and sums: the same in any order).
// An audit of 2.68 million pair updates in the Scarecrow tear-down found no change to the core's global data or to the scene context:
// an update writes its own pair and its thread context only.
//
// What this file does: the active pairs are cut, in order, into fixed chunks; chunk k is run with its own pool context T_k (taken and
// set up by the scene thread, in order, so chunk k always gets the same context) by whichever thread is free; the changed bits and
// counts are merged afterwards on the scene thread. The contexts go back in reverse order, so the game's own context stays at the head
// of the pool and every chunk gets the same context again in the next step.
// Why it is NOT bit-exact: each context carries a 64 KB ring of per-pair hints (PxcGenericCache: the separating axis found in the last
// step, tried first). A pair finds its hint only in the context that wrote it and only while the ring has not wrapped over it, so
// with several contexts the hints are found in other cases than with one. A missing hint means the full test: the same physics, but the
// last bits of some contacts can differ from the original, and tumbling debris then lands differently. Gravity, friction, shapes,
// solver and the number of bodies are untouched. Results are repeatable for the same thread count.
// Below 1,024 active pairs, with UnhobbleX Off, or when the switch file is absent, the serial branch runs exactly as the game's.
#include <windows.h>
#include <emmintrin.h>
#include <intrin.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "par_ctl.h"

extern void logf_(const char* fmt, ...);

#define RVA_NP        0x1E6254
#define RVA_NP_AFTER  0x1E6449
#define RVA_TAKE_CTX  0x1E5860
#define RVA_INIT_CTX  0x1E4670
#define RVA_GROW      0x2332B0
#define MIN_PAIRS     1024
#define MIN_CHUNK     128
#define MAX_HELPERS   31
#define MAX_CHUNKS    64

typedef unsigned char* (__fastcall *take_fn)(void* pool, void* edx);
typedef void (__fastcall *init_fn)(void* t, void* edx);
typedef void (__fastcall *grow_fn)(void* bitmap, void* edx, unsigned idx);
typedef unsigned char (__fastcall *update_fn)(void* obj, void* edx, void* method, void* t, void* out);
typedef void (__fastcall *keep_fn)(void* obj, void* edx);
static take_fn g_take; static init_fn g_init; static grow_fn g_grow;
static void* g_np_after;
static int g_on;

// ------------------------------------------------------------------------------------------------ one pair, as the game does it
// Returns 0 if touching did not change, else 1 + (touching now).
static int run_pair(unsigned char* pair, unsigned char* t, unsigned stamp0, unsigned stamp1, int* updated)
{
    unsigned f = *(unsigned*)(pair + 0x4C);
    int prev = (f & 0x10) != 0;
    *(unsigned*)(pair + 0x4C) = prev ? (f | 0x20) : (f & ~0x20u);
    unsigned char *s0 = *(unsigned char**)(pair + 0xC), *s1 = *(unsigned char**)(pair + 0x10);
    unsigned st0 = *(unsigned*)(pair + 0x14), st1 = *(unsigned*)(pair + 0x18);
    unsigned char *b0 = *(unsigned char**)(s0 + 0xC), *b1 = *(unsigned char**)(s1 + 0xC);
    int stale = (b0 && st1 < *(unsigned*)(b0 + 0xA4)) || (b1 && st1 < *(unsigned*)(b1 + 0xA4))
             || st0 < *(unsigned*)(s0 + 0x18) || st0 < *(unsigned*)(s1 + 0x18)
             || st0 < *(unsigned*)(*(unsigned char**)(s0 + 0x10) + 0xC) || st0 < *(unsigned*)(*(unsigned char**)(s1 + 0x10) + 0xC);
    void** obj = *(void***)(pair + 0x40);
    int now;
    if (stale) {
        now = ((update_fn)(*(void***)obj)[4])(obj, 0, *(void**)(pair + 0x3C), t, pair + 0x50) != 0;
        *(unsigned*)(pair + 0x14) = stamp0;
        *(unsigned*)(pair + 0x18) = stamp1;
        ++*updated;
    } else {
        ((keep_fn)(*(void***)obj)[3])(obj, 0);
        now = prev;
    }
    if (now) *(unsigned*)(pair + 0x4C) |= 0x10; else *(unsigned*)(pair + 0x4C) &= ~0x10u;
    return now != prev ? 1 + now : 0;
}

static unsigned char* pair_at(unsigned char* ctx, unsigned idx)
{
    return (*(unsigned char***)(ctx + 0x113C))[idx >> *(unsigned char*)(ctx + 0x1130)] + (idx & (*(unsigned*)(ctx + 0x1124) - 1)) * 0x60;
}

static void mark_changed(unsigned char* ctx, unsigned idx, int now)
{
    g_grow(ctx + 0x1154, 0, idx);
    (*(unsigned**)(ctx + 0x1154))[idx >> 5] |= 1u << (idx & 31);
    if (now) ++*(unsigned*)(ctx + 0x115C); else ++*(unsigned*)(ctx + 0x1160);
}

// ------------------------------------------------------------------------------------------------ the parallel job
typedef struct Chunk { unsigned from, to; unsigned char* t; unsigned nchg, nupd; } Chunk;
typedef struct Job {
    unsigned char* ctx; unsigned* idx; unsigned* chg; unsigned stamp0, stamp1;
    Chunk c[MAX_CHUNKS]; int nc; volatile LONG next;
} Job;

static void run_chunks(void* arg)
{
    Job* j = (Job*)arg;
    for (;;) {
        LONG k = InterlockedIncrement(&j->next) - 1;
        if (k >= j->nc) break;
        Chunk* c = &j->c[k];
        int upd = 0; unsigned n = 0;
        for (unsigned i = c->from; i < c->to; ++i) {
            int r = run_pair(pair_at(j->ctx, j->idx[i]), c->t, j->stamp0, j->stamp1, &upd);
            if (r) j->chg[c->from + n++] = (j->idx[i] << 1) | (unsigned)(r - 1);   // the changes of chunk k, kept in its own part of chg[]
        }
        c->nchg = n; c->nupd = (unsigned)upd;
    }
}

typedef struct Helper { HANDLE th, go, done; } Helper;
static Helper g_h[MAX_HELPERS];
static int g_nh;
static void (*volatile g_run)(void*);
static void* volatile g_arg;
static unsigned short g_cw; static unsigned g_csr;
static volatile LONG g_quit;

static DWORD WINAPI helper_main(LPVOID p)
{
    Helper* h = (Helper*)p;
    for (;;) {
        WaitForSingleObject(h->go, INFINITE);
        if (g_quit) break;
        unsigned short cw = g_cw;
        __asm { fldcw cw }
        _mm_setcsr(g_csr);
        g_run(g_arg);
        SetEvent(h->done);
    }
    return 0;
}

static void ensure_helpers(int n)
{
    while (g_nh < n && g_nh < MAX_HELPERS) {
        Helper* h = &g_h[g_nh];
        h->go = CreateEventA(NULL, FALSE, FALSE, NULL); h->done = CreateEventA(NULL, FALSE, FALSE, NULL);
        h->th = CreateThread(NULL, 4 << 20, helper_main, h, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
        if (!h->th) { CloseHandle(h->go); CloseHandle(h->done); break; }
        ++g_nh;
    }
}

// Runs run(arg) on this thread and up to `helpers` helper threads (with this thread's x87 control word and MXCSR) and waits for all.
// Returns the number of threads used.
static int run_parallel(void (*run)(void*), void* arg, int helpers)
{
    ensure_helpers(helpers);
    if (helpers > g_nh) helpers = g_nh;
    unsigned short cw; __asm { fnstcw cw }
    g_cw = cw; g_csr = _mm_getcsr(); g_run = run; g_arg = arg;
    for (int h = 0; h < helpers; ++h) SetEvent(g_h[h].go);
    run(arg);
    for (int h = 0; h < helpers; ++h) WaitForSingleObject(g_h[h].done, INFINITE);
    return helpers + 1;
}

// Pool contexts back, last first (the pool is {head, lock}; lock -1 = free, as core+0x1E5860 and core+0x1E52A0 use it).
static void give_back(unsigned char* scene, unsigned char** t, int n)
{
    unsigned char* pool = *(unsigned char**)(scene + 0x54);
    for (int c = n - 1; c >= 0; --c) {
        while (InterlockedCompareExchange((volatile LONG*)(pool + 4), 0, -1) != -1) {}
        *(unsigned char**)t[c] = *(unsigned char**)pool;
        *(unsigned char**)pool = t[c];
        InterlockedExchange((volatile LONG*)(pool + 4), -1);
    }
}

// ------------------------------------------------------------------------------------------------ statistics
static volatile LONG g_busy;
static unsigned g_n_par, g_n_ser, g_n_pairs_par, g_n_pairs_ser, g_n_chunks, g_n_upd;
static LONGLONG g_qpc_par, g_qpc_ser, g_qpf;
static DWORD g_t0;
static int g_logged_first;

static unsigned g_r_par, g_r_ser, g_r_items_par, g_r_items_ser, g_r_chunks, g_r_entries;
static LONGLONG g_r_qpc_par, g_r_qpc_ser;



static void report(void)
{
    DWORD now = GetTickCount();
    if (now - g_t0 < 5000) return;
    if (g_n_par || g_n_ser)
        logf_("par/aafast: last %.1f s: %u steps split (%u pairs, %u updated, %.1f chunks per step, %.1f ms), %u serial (%u pairs, %.1f ms)",
              (now - g_t0) / 1000.0, g_n_par, g_n_pairs_par, g_n_upd, g_n_par ? (double)g_n_chunks / g_n_par : 0.0, g_qpc_par * 1000.0 / g_qpf,
              g_n_ser, g_n_pairs_ser, g_qpc_ser * 1000.0 / g_qpf);
    if (g_r_par || g_r_ser)
        logf_("par/aafast: last %.1f s: force reports: %u passes split (%u items, %.1f chunks per pass, %u entries, %.1f ms), %u serial (%u items, %.1f ms)",
              (now - g_t0) / 1000.0, g_r_par, g_r_items_par, g_r_par ? (double)g_r_chunks / g_r_par : 0.0, g_r_entries, g_r_qpc_par * 1000.0 / g_qpf,
              g_r_ser, g_r_items_ser, g_r_qpc_ser * 1000.0 / g_qpf);
    g_n_par = g_n_ser = g_n_pairs_par = g_n_pairs_ser = g_n_chunks = g_n_upd = 0; g_qpc_par = g_qpc_ser = 0;
    g_r_par = g_r_ser = g_r_items_par = g_r_items_ser = g_r_chunks = g_r_entries = 0; g_r_qpc_par = g_r_qpc_ser = 0;
    g_t0 = now;
}

// ------------------------------------------------------------------------------------------------ the branch
static __declspec(thread) unsigned* t_idx; static __declspec(thread) unsigned* t_chg; static __declspec(thread) unsigned t_cap;

static void serial(unsigned char* ctx, unsigned char* t)
{
    int upd = 0;
    for (unsigned w = 0; w < *(unsigned*)(ctx + 0x1150); ++w) {          // the game reads the word count again for each word
        unsigned bits = (*(unsigned**)(ctx + 0x114C))[w];
        while (bits) {
            unsigned b = 0;
            while (!((bits >> b) & 1)) ++b;
            bits &= bits - 1;
            unsigned idx = w * 32 + b;
            unsigned stamp0 = *(unsigned*)(ctx + 0x11D0), stamp1 = *(unsigned*)(ctx + 0x11D4);
            int r = run_pair(pair_at(ctx, idx), t, stamp0, stamp1, &upd);
            if (r) mark_changed(ctx, idx, r - 1);
        }
    }
}

static void __cdecl on_np(unsigned char* ctx, unsigned char* frame)
{
    unsigned char* t0 = g_take(ctx + 0x54, 0);
    *(unsigned char**)(frame + 0x18) = t0;                                // read back at core+0x1E6449 (the game gives it back)
    g_init(t0, 0);
    LARGE_INTEGER q0, q1;
    QueryPerformanceCounter(&q0);
    int threads = g_ctl->threads;
    int mine = g_on && g_ctl->enabled && threads > 1 && InterlockedCompareExchange(&g_busy, 1, 0) == 0;
    unsigned n = 0;
    if (mine) {
        // the active pairs, in the game's order
        unsigned words = *(unsigned*)(ctx + 0x1150);
        const unsigned* bm = *(unsigned**)(ctx + 0x114C);
        for (unsigned w = 0; w < words; ++w) n += (unsigned)__popcnt(bm[w]);
        if (n >= MIN_PAIRS) {
            if (n > t_cap) {
                unsigned cap = n + n / 2;
                unsigned* a = (unsigned*)realloc(t_idx, cap * sizeof *a); unsigned* b = (unsigned*)realloc(t_chg, cap * sizeof *b);
                if (a) t_idx = a; if (b) t_chg = b;
                if (a && b) t_cap = cap;
            }
            if (n <= t_cap) {
                unsigned k = 0;
                for (unsigned w = 0; w < words; ++w) for (unsigned bits = bm[w]; bits; bits &= bits - 1) {
                    unsigned b = 0; while (!((bits >> b) & 1)) ++b;
                    t_idx[k++] = w * 32 + b;
                }
                static Job job;                                            // one at a time (g_busy)
                Job* j = &job;
                j->ctx = ctx; j->idx = t_idx; j->chg = t_chg;
                j->stamp0 = *(unsigned*)(ctx + 0x11D0); j->stamp1 = *(unsigned*)(ctx + 0x11D4);
                int nc = threads * 2; if (nc > MAX_CHUNKS) nc = MAX_CHUNKS;
                if ((unsigned)nc > n / MIN_CHUNK) nc = (int)(n / MIN_CHUNK);
                j->nc = nc; j->next = 0;
                for (int c = 0; c < nc; ++c) {
                    j->c[c].from = (unsigned)((unsigned long long)n * c / nc); j->c[c].to = (unsigned)((unsigned long long)n * (c + 1) / nc);
                    j->c[c].nchg = j->c[c].nupd = 0;
                    if (c == 0) j->c[c].t = t0;
                    else { j->c[c].t = g_take(ctx + 0x54, 0); g_init(j->c[c].t, 0); }   // in order: chunk c gets the same context every step
                }
                int helpers = threads - 1; if (helpers > nc - 1) helpers = nc - 1;
                int used = run_parallel(run_chunks, j, helpers);
                // merge, on this thread: the changed bits (OR) and the counts (sums)
                unsigned upd = 0;
                for (int c = 0; c < nc; ++c) {
                    for (unsigned i = 0; i < j->c[c].nchg; ++i) { unsigned v = j->chg[j->c[c].from + i]; mark_changed(ctx, v >> 1, (int)(v & 1)); }
                    upd += j->c[c].nupd;
                }
                // the extra contexts back, last first: the game's own (chunk 0) goes back last at core+0x1E6449 and stays at the head
                { unsigned char* ts[MAX_CHUNKS]; for (int c = 1; c < nc; ++c) ts[c - 1] = j->c[c].t; give_back(ctx, ts, nc - 1); }
                QueryPerformanceCounter(&q1);
                ++g_n_par; g_n_pairs_par += n; g_n_chunks += (unsigned)nc; g_n_upd += upd; g_qpc_par += q1.QuadPart - q0.QuadPart;
                if (!g_logged_first) { g_logged_first = 1; logf_("par/aafast: first split step: %u pairs in %d chunks on %d threads", n, nc, used); }
                report();
                InterlockedExchange(&g_busy, 0);
                return;
            }
        }
    }
    serial(ctx, t0);
    if (mine) {
        QueryPerformanceCounter(&q1);
        ++g_n_ser; g_n_pairs_ser += n; g_qpc_ser += q1.QuadPart - q0.QuadPart;
        report();
        InterlockedExchange(&g_busy, 0);
    }
}

// ------------------------------------------------------------------------------------------------ the force-report pass
// Serial branch of core+0x24B900 from core+0x24BF0F (mgr = ebx, scene = [mgr]; the items at [esp+28h], their number at [esp+30h]):
//     T = a pool context (not set up again); out = scene+11C4h {entries, capacity, count} with count = 0;
//     per item: core+0x24B490(mgr, item, T, scene+11BCh) then core+0x24B410(T+444h, out); T back to the pool; on at core+0x24C100.
// core+0x24B490 resets T's result table (T+444h) at the start of every item, writes the item, T and the bitmap it is given, and
// core+0x24B410 appends the item's 8-byte entries to `out`. (An audit of about 13,000 items in the Scarecrow compression found no
// change to the core's global data, the scene context or the manager.) Split: the items are cut, in order, into chunks; chunk k has its
// own pool context, its own bitmap (T+490h, as NVIDIA's parallel branch core+0x251610 uses it) and its own entry list; afterwards
// the bitmaps are ORed into scene+11BCh (core+0x2333F0) and the lists are appended to `out` in chunk order, so `out` gets the same
// entries in the same order as the game's loop gives them for the same per-item results.
#define RVA_REP       0x24BF0F
#define RVA_REP_AFTER 0x24C100
#define RVA_ITEM      0x24B490
#define RVA_FLUSH     0x24B410
#define RVA_BCLEAR    0x26A740
#define RVA_BOR       0x2333F0
#define RVA_LGROW     0x1C15D0
#define RVA_ALLOCP    0x435934
#define MIN_ITEMS     256
#define MIN_RCHUNK    64
typedef void (__fastcall *item_fn)(void* mgr, void* edx, void* item, void* t, void* bitmap);
typedef void (__fastcall *flush_fn)(void* table, void* edx, void* out);
typedef void (__fastcall *bclear_fn)(void* bitmap, void* edx);
typedef void (__fastcall *bor_fn)(void* dst, void* edx, void* src);
typedef void (__fastcall *lgrow_fn)(void* list, void* edx, unsigned cap);
typedef void* (__cdecl *alloc_fn)(unsigned bytes);
static item_fn g_item; static flush_fn g_flush; static bclear_fn g_bclear; static bor_fn g_bor; static lgrow_fn g_lgrow;
static alloc_fn* g_allocp;
static void* g_rep_after;

typedef struct List { unsigned* e; unsigned cap, count; } List;     // as scene+11C4h: 8-byte entries
typedef struct RChunk { unsigned from, to; unsigned char* t; } RChunk;
typedef struct RJob { unsigned char* mgr; void** items; RChunk c[MAX_CHUNKS]; int nc; volatile LONG next; } RJob;
static List g_rlist[MAX_CHUNKS];                                       // buffers from the core's allocator (its grow function frees them)

static void run_rchunks(void* arg)
{
    RJob* j = (RJob*)arg;
    for (;;) {
        LONG k = InterlockedIncrement(&j->next) - 1;
        if (k >= j->nc) break;
        RChunk* c = &j->c[k];
        g_bclear(c->t + 0x490, 0);
        g_rlist[k].count = 0;
        for (unsigned i = c->from; i < c->to; ++i) {
            g_item(j->mgr, 0, j->items[i], c->t, c->t + 0x490);
            g_flush(c->t + 0x444, 0, &g_rlist[k]);
        }
    }
}

static void __cdecl on_rep(unsigned char* mgr, unsigned char* frame)
{
    unsigned char* scene = *(unsigned char**)mgr;
    void** items = *(void***)(frame + 0x28);
    unsigned n = *(unsigned*)(frame + 0x30);
    unsigned char* t0 = g_take(scene + 0x54, 0);
    List* out = (List*)(scene + 0x11C4);
    LARGE_INTEGER q0, q1;
    QueryPerformanceCounter(&q0);
    out->count = 0;
    int threads = g_ctl->threads;
    int mine = g_on && g_ctl->enabled && threads > 1 && n >= MIN_ITEMS && InterlockedCompareExchange(&g_busy, 1, 0) == 0;
    if (mine) {
        static RJob job;                                                // one at a time (g_busy)
        RJob* j = &job;
        int nc = threads * 2; if (nc > MAX_CHUNKS) nc = MAX_CHUNKS;
        if ((unsigned)nc > n / MIN_RCHUNK) nc = (int)(n / MIN_RCHUNK);
        int ok = 1;
        for (int c = 0; c < nc && ok; ++c) if (!g_rlist[c].e) {
            g_rlist[c].e = (unsigned*)(*g_allocp)(256 * 8);
            if (g_rlist[c].e) g_rlist[c].cap = 256; else ok = 0;
        }
        if (ok) {
            j->mgr = mgr; j->items = items; j->nc = nc; j->next = 0;
            for (int c = 0; c < nc; ++c) {
                j->c[c].from = (unsigned)((unsigned long long)n * c / nc); j->c[c].to = (unsigned)((unsigned long long)n * (c + 1) / nc);
                j->c[c].t = c == 0 ? t0 : g_take(scene + 0x54, 0);     // in order, as in the narrowphase split
            }
            int helpers = threads - 1; if (helpers > nc - 1) helpers = nc - 1;
            run_parallel(run_rchunks, j, helpers);
            unsigned total = 0;
            for (int c = 0; c < nc; ++c) { g_bor(scene + 0x11BC, 0, j->c[c].t + 0x490); total += g_rlist[c].count; }
            if (total > out->cap) g_lgrow(out, 0, total);
            for (int c = 0; c < nc; ++c) {
                memcpy(out->e + 2 * out->count, g_rlist[c].e, g_rlist[c].count * 8u);
                out->count += g_rlist[c].count;
            }
            unsigned char* ts[MAX_CHUNKS]; for (int c = 0; c < nc; ++c) ts[c] = j->c[c].t;
            give_back(scene, ts, nc);                                   // chunk 0's context (the game's) goes back last: it stays at the head
            QueryPerformanceCounter(&q1);
            ++g_r_par; g_r_items_par += n; g_r_chunks += (unsigned)nc; g_r_entries += total; g_r_qpc_par += q1.QuadPart - q0.QuadPart;
            report();
            InterlockedExchange(&g_busy, 0);
            return;
        }
    }
    for (unsigned i = 0; i < n; ++i) {
        g_item(mgr, 0, items[i], t0, scene + 0x11BC);
        g_flush(t0 + 0x444, 0, out);
    }
    give_back(scene, &t0, 1);
    if (mine) {
        QueryPerformanceCounter(&q1);
        ++g_r_ser; g_r_items_ser += n; g_r_qpc_ser += q1.QuadPart - q0.QuadPart;
        report();
        InterlockedExchange(&g_busy, 0);
    }
}

__declspec(naked) static void stub_rep(void)
{
    __asm {
        mov eax, esp
        push eax
        push ebx
        call on_rep
        add esp, 8
        jmp dword ptr [g_rep_after]
    }
}

__declspec(naked) static void stub_np(void)
{
    __asm {
        mov eax, esp
        push eax
        push edi
        call on_np
        add esp, 8
        mov ebx, dword ptr [esp + 0x14]
        mov esi, dword ptr [esp + 0x10]
        jmp dword ptr [g_np_after]
    }
}

// the expected bytes, with absolute addresses (given for the preferred base 0x10000000) moved to where the core is loaded
static int match(const unsigned char* base, unsigned rva, const unsigned char* want, unsigned len, int abs_at)
{
    unsigned char w[32];
    if (len > sizeof w) return 0;
    memcpy(w, want, len);
    if (abs_at >= 0) { unsigned v; memcpy(&v, w + abs_at, 4); v = v - 0x10000000u + (unsigned)base; memcpy(w + abs_at, &v, 4); }
    return memcmp(base + rva, w, len) == 0;
}

static int match_abs(const unsigned char* base, unsigned rva, const unsigned char* want, unsigned len, const unsigned char* abs_at, int nabs)
{
    unsigned char w[160];
    if (len > sizeof w) return 0;
    memcpy(w, want, len);
    for (int i = 0; i < nabs; ++i) { unsigned v; memcpy(&v, w + abs_at[i], 4); v = v - 0x10000000u + (unsigned)base; memcpy(w + abs_at[i], &v, 4); }
    return memcmp(base + rva, w, len) == 0;
}



static void install_rep(unsigned char* base)
{
    static const unsigned char k_rep[] = {   // core+0x24BF0F .. the jmp to core+0x24C100: the serial branch, as on_rep copies it
        0x8D, 0x48, 0x54, 0xE8, 0x49, 0x99, 0xF9, 0xFF, 0x8B, 0x3B, 0x33, 0xF6, 0x81, 0xC7, 0xC4, 0x11, 0x00, 0x00, 0x39, 0x74, 0x24, 0x30,
        0x8B, 0xE8, 0x89, 0x77, 0x08, 0x76, 0x32, 0x8D, 0x64, 0x24, 0x00, 0x8B, 0x0B, 0x8B, 0x54, 0x24, 0x28, 0x8B, 0x04, 0xB2, 0x81, 0xC1,
        0xBC, 0x11, 0x00, 0x00, 0x51, 0x55, 0x50, 0x8B, 0xCB, 0xE8, 0x47, 0xF5, 0xFF, 0xFF, 0x57, 0x8D, 0x8D, 0x44, 0x04, 0x00, 0x00, 0xE8,
        0xBB, 0xF4, 0xFF, 0xFF, 0x83, 0xC6, 0x01, 0x3B, 0x74, 0x24, 0x30, 0x72, 0xD2, 0x8B, 0x0B, 0x8B, 0x79, 0x54, 0x8B, 0x1D, 0x3C, 0x90,
        0x30, 0x10, 0x8D, 0x77, 0x04, 0x8D, 0x64, 0x24, 0x00, 0x6A, 0xFF, 0x6A, 0x00, 0x56, 0xFF, 0xD3, 0x83, 0xF8, 0xFF, 0x75, 0xF4, 0x8B,
        0x17, 0x50, 0x89, 0x55, 0x00, 0x56, 0x89, 0x2F, 0xFF, 0x15, 0x24, 0x90, 0x30, 0x10, 0xE9, 0x70, 0x01, 0x00, 0x00 }, k_rep_abs[] = { 86, 120 };
    static const unsigned char k_rep_test[] = { 0x8B, 0x03, 0x81, 0x78, 0x3C, 0xC0, 0x3A, 0x1E, 0x10 }, k_rep_test_abs[] = { 5 };   // default scheduler
    static const unsigned char k_item[] = { 0x83, 0xEC, 0x28, 0x53, 0x8B, 0x5C, 0x24, 0x30, 0x55, 0x56 };
    static const unsigned char k_flush[] = { 0x56, 0x57, 0x8B, 0xF1, 0x33, 0xFF, 0x39, 0x7E };
    static const unsigned char k_bclear[] = { 0x8B, 0x41, 0x04, 0x8B, 0x09, 0x03, 0xC0, 0x03, 0xC0, 0x50 };
    static const unsigned char k_bor[] = { 0x51, 0x55, 0x8B, 0x6C, 0x24, 0x0C, 0x56, 0x57, 0x8B };
    static const unsigned char k_lgrow[] = { 0x53, 0x8B, 0x5C, 0x24, 0x08, 0x56, 0x8B, 0xF1, 0x39 };
    if (!match_abs(base, RVA_REP, k_rep, sizeof k_rep, k_rep_abs, 2) || !match_abs(base, 0x24BF00, k_rep_test, sizeof k_rep_test, k_rep_test_abs, 1)
        || !match(base, RVA_ITEM, k_item, sizeof k_item, -1) || !match(base, RVA_FLUSH, k_flush, sizeof k_flush, -1)
        || !match(base, RVA_BCLEAR, k_bclear, sizeof k_bclear, -1) || !match(base, RVA_BOR, k_bor, sizeof k_bor, -1)
        || !match(base, RVA_LGROW, k_lgrow, sizeof k_lgrow, -1)) {
        logf_("par/aafast: code at core+0x24BF0F does not match - the force-report pass stays as the game's"); return;
    }
    g_item = (item_fn)(base + RVA_ITEM); g_flush = (flush_fn)(base + RVA_FLUSH); g_bclear = (bclear_fn)(base + RVA_BCLEAR);
    g_bor = (bor_fn)(base + RVA_BOR); g_lgrow = (lgrow_fn)(base + RVA_LGROW); g_allocp = (alloc_fn*)(base + RVA_ALLOCP);
    g_rep_after = base + RVA_REP_AFTER;
    unsigned char* at = base + RVA_REP; DWORD old;
    if (!VirtualProtect(at, 8, PAGE_EXECUTE_READWRITE, &old)) { logf_("par/aafast: could not patch the force-report pass"); return; }
    at[0] = 0xE9; *(int*)(at + 1) = (int)((unsigned char*)stub_rep - (at + 5)); at[5] = at[6] = at[7] = 0x90;
    VirtualProtect(at, 8, old, &old); FlushInstructionCache(GetCurrentProcess(), at, 8);
    logf_("par/aafast: the force-report pass at core+0x24BF0F is split over threads when it has %d+ items (entries kept in the game's order)", MIN_ITEMS);
}

// The caller has matched the core (2.8.1.33, Arkham Asylum's own).
void par_aa_fast_install(unsigned char* base, const char* dir)
{
    static const unsigned char k_test[] = { 0x81, 0x7F, 0x3C, 0xC0, 0x3A, 0x1E, 0x10 };                 // cmp [edi+3Ch], core+0x1E3AC0
    static const unsigned char k_np[] = { 0x33, 0xED, 0x39, 0x87, 0x50, 0x11, 0x00, 0x00 };             // xor ebp,ebp / cmp [edi+1150h],eax
    static const unsigned char k_after[] = { 0x8B, 0x54, 0x24, 0x18, 0x52, 0x8B, 0xCF, 0xE8 };          // mov edx,[esp+18h] / push edx / mov ecx,edi / call
    static const unsigned char k_upd[] = { 0x8B, 0x4E, 0x40, 0x8B, 0x11, 0x8B, 0x52, 0x10, 0x8D, 0x46, 0x50, 0x50, 0x8B, 0x44, 0x24, 0x1C,
                                           0x50, 0x8B, 0x46, 0x3C, 0x50, 0xFF, 0xD2 };                    // core+0x1E63A8: the update call
    static const unsigned char k_take[] = { 0x53, 0x8B, 0x19, 0x56, 0x8B, 0x35 };                       // core+0x1E5860
    static const unsigned char k_init[] = { 0x56, 0x8B, 0xF1, 0xBA, 0x01, 0x00, 0x00, 0x00 };           // core+0x1E4670
    static const unsigned char k_grow[] = { 0x8B, 0x44, 0x24, 0x04, 0x56, 0x8B, 0xF1, 0xC1, 0xE8, 0x05 }; // core+0x2332B0
    char p[MAX_PATH * 2];
    snprintf(p, sizeof p, "%spar_aafast.txt", dir);
    char env[8] = { 0 };
    g_on = GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES || (GetEnvironmentVariableA("PXPAR_AAFAST", env, sizeof env) > 0 && env[0] == '1');
    if (!g_on) return;                                                    // nothing patched: the game's own code runs
    if (!match(base, 0x1E623B, k_test, sizeof k_test, 3) || !match(base, RVA_NP, k_np, sizeof k_np, -1) || !match(base, RVA_NP_AFTER, k_after, sizeof k_after, -1)
        || !match(base, 0x1E63A8, k_upd, sizeof k_upd, -1) || !match(base, RVA_TAKE_CTX, k_take, sizeof k_take, -1)
        || !match(base, RVA_INIT_CTX, k_init, sizeof k_init, -1) || !match(base, RVA_GROW, k_grow, sizeof k_grow, -1)) {
        logf_("par/aafast: code at core+0x1E6254 does not match - fast debris not available"); g_on = 0; return;
    }
    g_take = (take_fn)(base + RVA_TAKE_CTX); g_init = (init_fn)(base + RVA_INIT_CTX); g_grow = (grow_fn)(base + RVA_GROW);
    g_np_after = base + RVA_NP_AFTER;
    LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_qpf = f.QuadPart;
    g_t0 = GetTickCount();
    DWORD old;
    unsigned char* at = base + RVA_NP;
    if (!VirtualProtect(at, 8, PAGE_EXECUTE_READWRITE, &old)) { logf_("par/aafast: could not patch the core"); g_on = 0; return; }
    at[0] = 0xE9; *(int*)(at + 1) = (int)((unsigned char*)stub_np - (at + 5)); at[5] = at[6] = at[7] = 0x90;
    VirtualProtect(at, 8, old, &old); FlushInstructionCache(GetCurrentProcess(), at, 8);
    logf_("par/aafast: FAST DEBRIS on (par_aafast.txt): the narrowphase at core+0x1E6254 is split over threads when it has %d+ pairs. "
          "NOT bit-exact: per-pair hints are kept per thread context, so some contacts can differ in the last bits from the original", MIN_PAIRS);
    install_rep(base);
}
