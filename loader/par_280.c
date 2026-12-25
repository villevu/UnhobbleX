// par_280.c - multi-threaded particle collision for PhysX 2.8.0 (Mirror's Edge), 2.8.1 (Arkham Asylum) and 2.7.3 (Cryostasis).
//
// 2.8.0 does not use the packet loop that par.c hooks.  Its fluid step is a chain of stages on one thread (docs/MIRRORS_EDGE_AUDIT.md); the collision stage is
// (RVAs in the installed 2.8.0 runtime core, 3,933,536 bytes):
//   28E480 -> 2B4030(this, 14 stack args)      loops over the table of 1024 packets; for every used packet:
//               2B3F60(this, 13 stack args)    per packet: for each 10-byte (packet, shape) record -> 2BC450 = the packet's particles against one shape
// Same idea as par_bl2.c: the stage runs unchanged, but its call to the per-packet function is redirected into a queue (arguments + the 8-byte local the
// stage passes by pointer), and when the stage has returned the queued packets are executed on the worker pool.
// Mirror's Edge retains its explicit experimental opt-in in par.c. Arkham and Cryostasis use separately verified core identities.
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <intrin.h>
#include <xmmintrin.h>
#include "par_ctl.h"
#include "par_bench.h"
#include "par_batch.h"

extern void logf_(const char* fmt, ...);

// Stage, the call to it, per-packet function, the call to it. These builds share the stage/packet ABI and compact collision records.
typedef struct Core280 { const char* name; unsigned stage, stage_site, pkt, pkt_site; int fp; } Core280;   // fp: built with frame pointers (other entry bytes)
static const Core280 g_cores[] = {
    { "2.8.0 runtime (3,933,536 bytes)",                0x2B4030, 0x28E4DC, 0x2B3F60, 0x2B40EF },
    { "2.8.0.7 bundled with Mirror's Edge (2,976,848)", 0x1B7240, 0x1B306C, 0x1B7170, 0x1B72FF },
    { "2.8.1.51 (Arkham Asylum, 4,113,760 bytes)",      0x2CB8E0, 0x2A4B9C, 0x2CB810, 0x2CB99F },
    { "2.7.3 runtime (Cryostasis, 3,724,640 bytes)",    0x2865C0, 0x26412C, 0x2864F0, 0x28667F },   // same stage/packet code as 2.8.0 apart from call displacements
    { "2.7.3.28 runtime (Cryostasis, PhysX 8.11.18, 4,146,456 bytes)", 0x292BC0, 0x264FDC, 0x292AF0, 0x292C7F },   // the entry above moved (par_273.h, tools/map_273_28.py)
    // PhysX System Software 9.23.1019 (what current NVIDIA drivers install): the same source recompiled with frame pointers. Same arguments
    // (ret 38h / ret 34h), records and 0x6C particle stride; each function has one caller (docs/ARKHAM_ASYLUM_AUDIT.md, docs/CRYOSTASIS_AUDIT.md)
    { "2.8.1.58 (Arkham Asylum, PhysX 9.23.1019, 5,827,112 bytes)",    0x249EE0, 0x2463E8, 0x249E30, 0x249F8E, 1 },
    { "2.7.3.57 runtime (Cryostasis, PhysX 9.23.1019, 5,315,112 bytes)", 0x20B0F0, 0x207E28, 0x20B040, 0x20B19E, 1 },
    // PhysX System Software 9.09.0814, the one Arkham Asylum brings along: the 2.8.1.51 entry above moved (stage and everything under it identical)
    { "2.8.1.33 (Arkham Asylum, PhysX 9.09.0814, 4,543,768 bytes)",    0x2D9210, 0x2A6A0C, 0x2D9140, 0x2D92CF },
    // PhysX System Software 9.19.0218 (GOG's and Lutris' Darkest of Days set-ups): 2.8.1.58's code byte for byte at the same addresses; only
    // pointers into .rdata moved (16-144 bytes) and the build paths differ. The stage, the packet function and both call sites are identical.
    { "2.8.1.57 (PhysX 9.19.0218, 5,833,784 bytes)",                   0x249EE0, 0x2463E8, 0x249E30, 0x249F8E, 1 },
};
#define NARGS           13
#define MAX_WORKERS     31

typedef void (__fastcall *pkt_fn)(void* self, void* edx, void* a1, void* a2, void* a3, void* a4, void* a5, void* a6, void* a7,
                                  void* a8, void* a9, void* a10, void* a11, void* a12, void* a13);
typedef struct Def { void* self; void* a[NARGS]; unsigned local[2]; unsigned weight; LONGLONG dt; } Def;
typedef struct Queue { Def* d; unsigned n, cap; int active, passthrough; void* ret; Def* t; unsigned tcap; unsigned char* arena; size_t acap;
                       int bench, reason, off; LARGE_INTEGER start; } Queue;
static __declspec(thread) Queue t_q;
static __declspec(thread) unsigned t_depth;
static BatchPool g_deferred;
static int g_batch_mode;
static volatile LONG g_helper_work;

// A failed growth leaves the old allocation and capacity intact.
#ifndef DEFER_REALLOC
#define DEFER_REALLOC realloc
#endif
static int reserve_defs(Def** data, unsigned* cap, unsigned count)
{
    if (count <= *cap) return 1;
    if (count > SIZE_MAX / sizeof(Def)) return 0;
    Def* next = (Def*)DEFER_REALLOC(*data, count * sizeof(Def));
    if (!next) return 0;
    *data = next;
    *cap = count;
    return 1;
}

static pkt_fn g_pkt;
void* g_280_stage;                       // the unpatched stage function (called from the thunk)
static double g_freq_us = 1.0;
static volatile LONG g_busy, g_quit;
static volatile LONG g_calls_par, g_calls_ser, g_calls_busy, g_calls_small;
static unsigned g_unit_override;         // PXPAR_280UNIT: force this piece size (testing)
// measured cost of one particle-shape test, per fluid (keyed by the stage's `this`): in Mirror's Edge a glass shard against the level costs ~60 us,
// so pieces have to be sized by time, not by a fixed number of tests.  Only read and written by the thread that holds g_busy.
typedef struct Cost { void* key; double us; unsigned stamp; } Cost;
static Cost g_cost[16]; static unsigned g_cost_stamp;
static Cost* cost_of(void* key)
{
    Cost* old = &g_cost[0];
    for (int i = 0; i < 16; ++i) { if (g_cost[i].key == key) { g_cost[i].stamp = ++g_cost_stamp; return &g_cost[i]; } if (g_cost[i].stamp < old->stamp) old = &g_cost[i]; }
    old->key = key; old->us = 20.0; old->stamp = ++g_cost_stamp; return old;
}

typedef struct Job { Def* d; unsigned n; volatile LONG next; unsigned short cw; unsigned csr; void (*fn)(void* ctx, unsigned task); void* ctx; } Job;   // fn: other work (par_280_for)
typedef struct Worker { HANDLE th, go, done; } Worker;
static Worker g_w[MAX_WORKERS]; static int g_nw; static Job* volatile g_job;
static int me_sleep_stage;
static void me_sleep_run(Def* d);

static void run_packet(Def* d, const void* records, const void* end)
{
    g_pkt(d->self, NULL, d->a[0], (void*)records, (void*)end, d->a[3], d->a[4], d->a[5], d->local, d->a[7], d->a[8], d->a[9], d->a[10], d->a[11], d->a[12]);
}

static void run_one(Def* d)
{
    LARGE_INTEGER a, b; QueryPerformanceCounter(&a);
    if (me_sleep_stage) me_sleep_run(d);
    else run_packet(d, d->a[1], d->a[2]);
    QueryPerformanceCounter(&b); d->dt = b.QuadPart - a.QuadPart;
}
extern void par_281_conv_piece(int on);     // par_281_conv.c: checks the SSE mode once per piece instead of on every particle-shape test
static void run_deferred(Batch* batch, unsigned slot, void* scratch, int first)
{
    Def* tasks = (Def*)batch->context;
    unsigned i = batch_claim(batch);
    if (i >= batch->count) return;
    if (slot && !g_helper_work) _InterlockedExchange(&g_helper_work, 1);
    par_281_conv_piece(1);
    do {
        run_one(&tasks[i]);
        i = batch_claim(batch);
    } while (i < batch->count);
    par_281_conv_piece(0);
}

static void run_loop(Job* j)
{
    if (j->fn) { for (;;) { LONG i = _InterlockedIncrement(&j->next) - 1; if ((unsigned)i >= j->n) return; j->fn(j->ctx, (unsigned)i); } }
    par_281_conv_piece(1);
    for (;;) { LONG i = _InterlockedIncrement(&j->next) - 1; if ((unsigned)i >= j->n) break; run_one(&j->d[i]); }
    par_281_conv_piece(0);
}
static DWORD WINAPI worker_main(LPVOID p)
{
    Worker* w = (Worker*)p;
    for (;;) {
        WaitForSingleObject(w->go, INFINITE);
        if (g_quit) break;
        Job* j = g_job;
        { unsigned short cw = j->cw; unsigned csr = j->csr; __asm { fldcw cw } _mm_setcsr(csr); }   // same x87 / SSE mode as the physics thread
        run_loop(j);
        SetEvent(w->done);
    }
    return 0;
}
// Worker stack reservation. 4 MB as in the BL2 pool; 1 MB on Cryostasis's 2.7.3 cores (par_280_install), where each worker uses 16 KB of it (measured
// 2026-12-16, Glacier) and the exe is not Large Address Aware: 11 workers x 4 MB were 44 MB of its 2 GB.
static unsigned g_stack_reserve = 4u << 20;
static void ensure_pool(int helpers)
{
    while (g_nw < helpers && g_nw < MAX_WORKERS) {
        int i = g_nw;
        g_w[i].go = CreateEventA(NULL, FALSE, FALSE, NULL); g_w[i].done = CreateEventA(NULL, FALSE, FALSE, NULL);
        g_w[i].th = CreateThread(NULL, g_stack_reserve, worker_main, &g_w[i], STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
        if (!g_w[i].th) { CloseHandle(g_w[i].go); CloseHandle(g_w[i].done); break; }
        ++g_nw;
    }
}

// A packet's work list = 10-byte records {u32 shape reference; u16; u16 count @6; u16 first particle @8}: `count` particles starting at `first` (0x6C-byte
// particle records) against one shape.  The per-shape routine writes nothing but the particle it is working on, so a packet can be cut into ranges of particle
// indices: every piece gets a private copy of the record list narrowed to its range, and each particle still meets its shapes in the original order.
#define REC 10
static unsigned rec_units(const unsigned char* b, const unsigned char* e, unsigned* lo, unsigned* hi)
{
    unsigned u = 0; *lo = 0xFFFFFFFFu; *hi = 0;
    for (; b < e; b += REC) {
        unsigned cnt = *(const unsigned short*)(b + 6), first = *(const unsigned short*)(b + 8);
        if (!cnt) continue;
        u += cnt; if (first < *lo) *lo = first; if (first + cnt > *hi) *hi = first + cnt;
    }
    return u;
}
// copy the records of [b,e) restricted to particles [s,t) to `out`; returns the end of the copy and the work units in it
static unsigned char* rec_narrow(const unsigned char* b, const unsigned char* e, unsigned s, unsigned t, unsigned char* out, unsigned* units)
{
    *units = 0;
    for (; b < e; b += REC) {
        unsigned cnt = *(const unsigned short*)(b + 6), first = *(const unsigned short*)(b + 8);
        unsigned f = first > s ? first : s, l = first + cnt < t ? first + cnt : t;
        if (!cnt || l <= f) continue;
        memcpy(out, b, REC); *(unsigned short*)(out + 6) = (unsigned short)(l - f); *(unsigned short*)(out + 8) = (unsigned short)f;
        out += REC; *units += l - f;
    }
    return out;
}

#include "me_shard_sleep.h"

// the redirected `call 2B3F60`
static void __fastcall hook_defer(void* self, void* edx, void* a1, void* a2, void* a3, void* a4, void* a5, void* a6, void* a7,
                                  void* a8, void* a9, void* a10, void* a11, void* a12, void* a13)
{
    Queue* q = &t_q;
    // A verified stage has at most 1024 packets. If capture ever exceeds
    // storage, drain the saved prefix once before forwarding the suffix.
    if (q->active && !q->passthrough && t_depth <= 1 && q->n == q->cap &&
        (g_batch_mode || !reserve_defs(&q->d, &q->cap, q->cap ? q->cap * 2 : 1024))) {
        logf_("par/280: capture exhausted, draining in order");
        for (unsigned i = 0; i < q->n; ++i) run_packet(&q->d[i], q->d[i].a[1], q->d[i].a[2]);
        q->n = 0;
        q->passthrough = 1;
    }
    if (!q->active || q->passthrough || t_depth > 1) { g_pkt(self, edx, a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12, a13); return; }
    Def* d = &q->d[q->n++];
    d->self = self;
    d->a[0] = a1; d->a[1] = a2; d->a[2] = a3; d->a[3] = a4; d->a[4] = a5; d->a[5] = a6; d->a[6] = a7; d->a[7] = a8; d->a[8] = a9; d->a[9] = a10; d->a[10] = a11; d->a[11] = a12; d->a[12] = a13;
    d->local[0] = ((unsigned*)a7)[0]; d->local[1] = ((unsigned*)a7)[1];            // the stage reuses this stack slot for the next packet
    unsigned lo, hi; d->weight = rec_units((const unsigned char*)a2, (const unsigned char*)a3, &lo, &hi);
}

static int cmp_def(const void* a, const void* b) { unsigned x = ((const Def*)a)->weight, y = ((const Def*)b)->weight; return x < y ? 1 : x > y ? -1 : 0; }

volatile LONG g_coll_epoch;          // advances once per collision stage call: par_273_coll.c caches per-shape bounds within one stage
static double g_st_work, g_st_max, g_st_pieces, g_st_units, g_st_helpers;   // stage statistics, logged with the serial / parallel split below
// called by the thunk before the stage: remember where to return to, decide whether this step is queued
void __cdecl par280_begin(void* ret)
{
    Queue* q = &t_q; ParCtl* ctl = g_ctl;
    q->ret = ret; q->passthrough = 0; q->n = 0; q->active = 0;
    q->bench = g_bench_on; q->reason = 0;
    q->off = !ctl->enabled;
    QueryPerformanceCounter(&q->start);  // Serial/Off stages need normal telemetry too.
    ctl->heartbeat++; _InterlockedIncrement(&g_coll_epoch);
    int want = ctl->enabled ? ctl->threads : 1;
    if (want < 2 && !me_sleep_requested()) { _InterlockedIncrement(&g_calls_ser); return; }
    if (_InterlockedCompareExchange(&g_busy, 1, 0) != 0) { q->reason = 2; _InterlockedIncrement(&g_calls_busy); ctl->calls_busy++; return; }   // another scene owns the pool
    if (g_batch_mode && (!reserve_defs(&q->d, &q->cap, 1024) || !batch_acquire(&g_deferred))) {
        _InterlockedExchange(&g_busy, 0);
        _InterlockedIncrement(&g_calls_ser);
        logf_("par/280: capture preparation failed, forwarding original calls");
        return;
    }
    q->active = 1;
}

// called by the thunk after the stage: run what was queued; returns the saved return address
void* __cdecl par280_flush(void)
{
    Queue* q = &t_q;
    if (!q->active) {
        LARGE_INTEGER end; QueryPerformanceCounter(&end);
        double us = (double)(end.QuadPart - q->start.QuadPart) / g_freq_us;
        if (par_slow_frame_ms()) { InterlockedExchangeAdd(&g_frm_coll_us, (LONG)us); InterlockedIncrement(&g_frm_coll_calls); }
        par_ctl_push(q->off ? PC_FLAG_OFF : PC_FLAG_SMALL, us / 1000.0);
        if (q->bench) par_bench_original(0, q->reason, us);
        return q->ret;
    }
    q->active = 0;
    ParCtl* ctl = g_ctl;
    int want = ctl->threads; if (want > MAX_WORKERS + 1) want = MAX_WORKERS + 1; if (want < 1) want = 1;
    LARGE_INTEGER t0, t1; QueryPerformanceCounter(&t0);
    me_sleep_stage = me_sleep_prepare(q);
    if (q->n) {
        // ---- plan: pieces of about 1/4 of a thread's fair share of the predicted time, not shorter than 100 us
        unsigned total = 0; for (unsigned i = 0; i < q->n; ++i) total += q->d[i].weight;
        Cost* cost = cost_of(q->d[0].self);
        double pred_us = total * cost->us, target_us = pred_us / (want * 4.0); if (target_us < 100.0) target_us = 100.0;
        unsigned unit = (unsigned)(target_us / cost->us); if (unit < 1) unit = 1; if (g_unit_override) unit = g_unit_override;
        unsigned nt = 0; size_t bytes = 0;
        Def* tasks;
        int helpers = 0;
        double wait_us = 0;
        for (unsigned i = 0; i < q->n; ++i) {
            Def* d = &q->d[i]; unsigned lo, hi, k = 1; rec_units((unsigned char*)d->a[1], (unsigned char*)d->a[2], &lo, &hi);
            if (d->weight > unit && hi > lo + 1) { k = (d->weight + unit - 1) / unit; if (k > hi - lo) k = hi - lo; if (k > 64) k = 64; }
            if (k > SIZE_MAX / sizeof(Def) - nt) goto drain;
            d->dt = k; nt += k;
            if (k > 1) {
                size_t span = (uintptr_t)d->a[2] - (uintptr_t)d->a[1];
                if (span > (SIZE_MAX - bytes) / k) goto drain;
                bytes += k * span;
            }
        }
        if (q->tcap < nt && !reserve_defs(&q->t, &q->tcap, nt + nt / 2 + 64)) goto drain;
        tasks = q->t;
        if (q->acap < bytes) {
            if (bytes > SIZE_MAX - bytes / 2 - 4096) goto drain;
            size_t cap = bytes + bytes / 2 + 4096;
            unsigned char* arena = (unsigned char*)DEFER_REALLOC(q->arena, cap);
            if (!arena) goto drain;
            q->arena = arena; q->acap = cap;
        }
        unsigned char* out = q->arena; nt = 0;
        for (unsigned i = 0; i < q->n; ++i) {
            Def* d = &q->d[i]; unsigned k = (unsigned)d->dt, lo, hi; d->dt = 0;
            if (k <= 1) { q->t[nt++] = *d; continue; }
            rec_units((unsigned char*)d->a[1], (unsigned char*)d->a[2], &lo, &hi);
            for (unsigned p = 0; p < k; ++p) {
                unsigned s = lo + (unsigned)((unsigned long long)(hi - lo) * p / k), e = lo + (unsigned)((unsigned long long)(hi - lo) * (p + 1) / k), units;
                unsigned char* end = rec_narrow((unsigned char*)d->a[1], (unsigned char*)d->a[2], s, e, out, &units);
                if (end == out) continue;
                Def* t = &q->t[nt++]; *t = *d; t->a[1] = out; t->a[2] = end; t->weight = units; out = end;
            }
        }
        Job j; j.d = q->t; j.n = nt; j.next = 0; j.fn = NULL; j.ctx = NULL;
        { unsigned short cw; __asm { fnstcw cw } j.cw = cw; j.csr = _mm_getcsr(); }
        helpers = nt ? (int)nt - 1 : 0; if (helpers > want - 1) helpers = want - 1;
        { double min_us = ctl->min_us < 0 ? 0 : ctl->min_us; if (pred_us < min_us && !g_unit_override) helpers = 0; }   // not worth waking anybody
        if (g_batch_mode) {
            BatchStats stats;
            if (g_batch_mode == 2 || !ctl->enabled) helpers = 0;
            if (!batch_prepare(&g_deferred, helpers, g_stack_reserve, 0)) goto drain;
            if (helpers) qsort(tasks, nt, sizeof(Def), cmp_def);
            if (!batch_execute(&g_deferred, helpers, nt, run_deferred, tasks, &stats)) goto drain;
            helpers = (int)stats.woke;
            wait_us = (double)stats.wait / g_freq_us;
            if (stats.signal_failures || stats.wait_failures)
                logf_("par/280: batch wake/join issue (%u/%u)", stats.signal_failures, stats.wait_failures);
            if (_InterlockedCompareExchange(&g_helper_work, 2, 1) == 1)
                logf_("par/280: batch helper performed collision work");
            goto joined;
        }
        if (helpers > 0) { ensure_pool(helpers); if (helpers > g_nw) helpers = g_nw; }
        if (helpers > 0) {
            qsort(q->t, nt, sizeof(Def), cmp_def);                                  // heaviest first
            g_job = &j;
            for (int i = 0; i < helpers; ++i) SetEvent(g_w[i].go);
            run_loop(&j);
            HANDLE h[MAX_WORKERS]; for (int i = 0; i < helpers; ++i) h[i] = g_w[i].done;
            LARGE_INTEGER wa, wb;
            if (q->bench) QueryPerformanceCounter(&wa);
            WaitForMultipleObjects((DWORD)helpers, h, TRUE, INFINITE);
            if (q->bench) { QueryPerformanceCounter(&wb); wait_us = (double)(wb.QuadPart - wa.QuadPart) / g_freq_us; }
        } else run_loop(&j);
        goto joined;

drain:
        // The stage already ran. Only the original unsplit packets are
        // replayable, and only before the first task has been dispatched.
        logf_("par/280: plan preparation failed, draining in order");
        tasks = q->d; nt = q->n; helpers = 0;
        for (unsigned i = 0; i < nt; ++i) run_one(&tasks[i]);
joined:
        if (me_sleep_stage) me_sleep_finish();
        QueryPerformanceCounter(&t1);
        double wall_ms = (double)(t1.QuadPart - t0.QuadPart) / g_freq_us / 1000.0, work = 0, mx = 0;
        for (unsigned i = 0; i < nt; ++i) { double ms = (double)tasks[i].dt / g_freq_us / 1000.0; work += ms; if (ms > mx) mx = ms; }
        if (total) cost->us = 0.7 * cost->us + 0.3 * (work * 1000.0 / total);
        g_st_work += work; g_st_max += mx; g_st_pieces += nt; g_st_units += total; g_st_helpers += helpers;
        if (q->bench) par_bench_phase(5, nt, (unsigned)helpers, (double)(t1.QuadPart - q->start.QuadPart) / g_freq_us,
                                     work * 1000.0, wait_us, mx * 1000.0);
        if (helpers > 0) {
            _InterlockedIncrement(&g_calls_par);
            par_ctl_push(PC_FLAG_PAR, wall_ms);
            par_ctl_last_parallel(q->n, total, nt, (unsigned)helpers, wall_ms, work, mx, pred_us / 1000.0, want);
        } else { _InterlockedIncrement(&g_calls_small); par_ctl_push(PC_FLAG_SMALL, wall_ms); }
    } else if (q->bench) { QueryPerformanceCounter(&t1); par_bench_original(0, 0, (double)(t1.QuadPart - q->start.QuadPart) / g_freq_us); }
    me_sleep_stage = 0;
    if (g_batch_mode) batch_release(&g_deferred);
    _InterlockedExchange(&g_busy, 0);
    {   // where the stage's wall time goes: the original stage itself (serial: it builds the packets' shape lists and queues them) and the parallel run
        static double s_ser, s_par; static unsigned s_n; static DWORD s_log;
        LARGE_INTEGER e; QueryPerformanceCounter(&e);
        s_ser += (double)(t0.QuadPart - q->start.QuadPart) / g_freq_us; s_par += (double)(e.QuadPart - t0.QuadPart) / g_freq_us; ++s_n;
        if (par_slow_frame_ms()) { InterlockedExchangeAdd(&g_frm_coll_us, (LONG)((double)(e.QuadPart - q->start.QuadPart) / g_freq_us)); InterlockedIncrement(&g_frm_coll_calls); }
        DWORD now = GetTickCount();
        if (now - s_log > 5000) { static unsigned s_fr; unsigned fr = g_ctl->frames_total; double secs = (now - s_log) / 1000.0;
            if (s_log) logf_("par/280: last %.1f s: %.1f fps, %.2f collision stage calls per frame", secs, (fr - s_fr) / secs, fr != s_fr ? (double)s_n / (fr - s_fr) : 0.0); s_fr = fr;
            s_log = now; logf_("par/280: last 5 s: %u stage calls, per call %.0f us serial (original stage, queueing) + %.0f us parallel; work %.0f us in %.0f pieces "
            "(%.0f particle-shape units, %.0f helpers), longest piece %.0f us", s_n, s_ser / s_n, s_par / s_n, g_st_work * 1000 / s_n, g_st_pieces / s_n, g_st_units / s_n, g_st_helpers / s_n, g_st_max * 1000 / s_n);
            s_ser = s_par = 0; s_n = 0; g_st_work = g_st_max = g_st_pieces = g_st_units = g_st_helpers = 0; }
    }
    return q->ret;
}

// Other work on the same pool, from the physics thread outside the collision stage (par_281_nbr.c): fn(ctx, 0..ntasks-1) on the helpers and the caller,
// with the caller's x87 control word and MXCSR. Returns 0 without running anything when the pool is in use (another scene's stage) or Off is selected.
int par_280_for(void (*fn)(void* ctx, unsigned task), void* ctx, unsigned ntasks)
{
    ParCtl* ctl = g_ctl;
    if (!ctl->enabled || _InterlockedCompareExchange(&g_busy, 1, 0) != 0) return 0;
    int want = ctl->threads; if (want > MAX_WORKERS + 1) want = MAX_WORKERS + 1;
    Job j; memset(&j, 0, sizeof(j)); j.fn = fn; j.ctx = ctx; j.n = ntasks;
    { unsigned short cw; __asm { fnstcw cw } j.cw = cw; j.csr = _mm_getcsr(); }
    int helpers = (int)ntasks - 1; if (helpers > want - 1) helpers = want - 1;
    if (helpers > 0) { ensure_pool(helpers); if (helpers > g_nw) helpers = g_nw; }
    if (helpers > 0) {
        g_job = &j;
        for (int i = 0; i < helpers; ++i) SetEvent(g_w[i].go);
        run_loop(&j);
        HANDLE h[MAX_WORKERS]; for (int i = 0; i < helpers; ++i) h[i] = g_w[i].done;
        WaitForMultipleObjects((DWORD)helpers, h, TRUE, INFINITE);
    } else run_loop(&j);
    _InterlockedExchange(&g_busy, 0);
    return 1;
}

// replaces `call 2B4030` in 28E480: [ret][14 args] on the stack, ecx = this; the stage pops its own arguments
static __declspec(naked) void thunk_stage(void)
{
    __asm {
        pop  eax
        push ecx
        push eax
        call par280_begin
        add  esp, 4
        pop  ecx
        call dword ptr [g_280_stage]
        call par280_flush
        jmp  eax
    }
}

// Same ECX and callee-popped 14 stack arguments as the stage. Keep the
// return address on the native stack. Recursive calls must never reset the
// outer TLS queue, even when entered during planning or the caller's drain.
typedef void (__fastcall *stage_fn)(void*, void*, void*, void*, void*, void*, void*, void*,
                                   void*, void*, void*, void*, void*, void*, void*, void*);
static void __fastcall batch_stage(void* self, void* edx, void* a1, void* a2, void* a3, void* a4, void* a5,
                                   void* a6, void* a7, void* a8, void* a9, void* a10, void* a11, void* a12, void* a13, void* a14)
{
    if (++t_depth == 1) par280_begin(NULL);
    else _InterlockedIncrement(&g_coll_epoch);
    ((stage_fn)g_280_stage)(self, edx, a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12, a13, a14);
    if (t_depth == 1) par280_flush();
    else _InterlockedIncrement(&g_coll_epoch);
    --t_depth;
}

void par_280_report(void)
{
    if (g_calls_par || g_calls_ser || g_calls_busy || g_calls_small)
        logf_("par/280: collision stage calls parallel %ld, small %ld, off %ld, busy-fallback %ld", g_calls_par, g_calls_small, g_calls_ser, g_calls_busy);
    me_sleep_report();
}

static int site_is(unsigned char* base, unsigned site, unsigned target)
{
    return base[site] == 0xE8 && site + 5 + *(int*)(base + site + 1) == target;
}
static void retarget(unsigned char* base, unsigned site, void* to)
{
    DWORD old; unsigned char* p = base + site;
    VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &old);
    *(int*)(p + 1) = (int)((unsigned char*)to - (p + 5));
    VirtualProtect(p, 5, old, &old); FlushInstructionCache(GetCurrentProcess(), p, 5);
}

#include "me_cloth_probe.h"

// `base` = a core already identified by file size + CRC in par.c; `which` = index into g_cores
int par_280_install(unsigned char* base, int which)
{
    if (which < 0 || which >= (int)(sizeof(g_cores) / sizeof(g_cores[0]))) return 0;
    const int cryo = which == 3 || which == 4 || which == 6;  // .50, .28, .56/.57
    g_stack_reserve = cryo ? 1u << 20 : 4u << 20;
    const Core280* c = &g_cores[which];
    const unsigned RVA_STAGE = c->stage, RVA_STAGE_SITE = c->stage_site, RVA_PKT = c->pkt, RVA_PKT_SITE = c->pkt_site;
    static const unsigned char sig_stage[] = { 0x83, 0xEC, 0x14, 0x57, 0x33, 0xFF, 0x39, 0x7C, 0x24, 0x34, 0x89, 0x4C, 0x24, 0x08 };
    static const unsigned char sig_pkt[]   = { 0x83, 0xEC, 0x14, 0x56, 0x8B, 0x74, 0x24, 0x20, 0x3B, 0x74, 0x24, 0x24 };
    // frame-pointer builds: push ebp / mov ebp,esp / sub esp,14h / push edi / xor edi,edi / mov [ebp-8],ecx / cmp [ebp+20h],edi;  ... / mov esi,[ebp+0Ch] / cmp esi,[ebp+10h]
    static const unsigned char sig_stage_fp[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x14, 0x57, 0x33, 0xFF, 0x89, 0x4D, 0xF8, 0x39, 0x7D, 0x20 };
    static const unsigned char sig_pkt_fp[]   = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x14, 0x56, 0x8B, 0x75, 0x0C, 0x3B, 0x75, 0x10 };
    const unsigned char* ss = c->fp ? sig_stage_fp : sig_stage; size_t ns = c->fp ? sizeof(sig_stage_fp) : sizeof(sig_stage);
    const unsigned char* sp = c->fp ? sig_pkt_fp : sig_pkt;     size_t np = c->fp ? sizeof(sig_pkt_fp) : sizeof(sig_pkt);
    if (memcmp(base + RVA_STAGE, ss, ns) || memcmp(base + RVA_PKT, sp, np) ||
        !site_is(base, RVA_STAGE_SITE, RVA_STAGE) || !site_is(base, RVA_PKT_SITE, RVA_PKT)) {
        logf_("par/280: code signature mismatch - not hooked"); return 0;
    }
    LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_freq_us = (double)f.QuadPart / 1e6;
    g_pkt = (pkt_fn)(base + RVA_PKT); g_280_stage = base + RVA_STAGE;
    { char e[16]; if (GetEnvironmentVariableA("PXPAR_280UNIT", e, sizeof(e)) > 0) g_unit_override = (unsigned)atoi(e); }
    retarget(base, RVA_PKT_SITE, (void*)hook_defer);
    // This switch only selects the collision pool. Cryostasis keeps its own
    // filter hooks, neighbour and dynamics workers and per-build FP policy.
    g_batch_mode = 0;
    if (cryo || which == 0 || which == 1 || which == 2 || which == 5 || which == 7) {
        char mode[2];
        if (GetEnvironmentVariableA("PXPAR_BATCH", mode, sizeof mode) == 1 && (mode[0] == '1' || mode[0] == '2'))
            g_batch_mode = mode[0] - '0';
    }
    if (g_batch_mode) logf_("par/280: deferred batch executor %s, collision stack reserve %u bytes",
                             g_batch_mode == 2 ? "caller-only" : "parallel", g_stack_reserve);
    retarget(base, RVA_STAGE_SITE, g_batch_mode ? (void*)batch_stage : (void*)thunk_stage);
    if (which == 1) me_sleep_install(base);
    if (which == 1) me_cloth_probe_install(base);
    logf_("par/280: EXPERIMENTAL collision-stage hook installed in %s (stage core+0x%X, per packet core+0x%X)", c->name, RVA_STAGE, RVA_PKT);
    return 1;
}
