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
typedef struct Queue { Def* d; unsigned n, cap; int active; void* ret; Def* t; unsigned tcap; unsigned char* arena; size_t acap;
                       int bench, reason, off; LARGE_INTEGER start; } Queue;
static __declspec(thread) Queue t_q;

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
static void ensure_pool(int helpers)
{
    while (g_nw < helpers && g_nw < MAX_WORKERS) {
        int i = g_nw;
        g_w[i].go = CreateEventA(NULL, FALSE, FALSE, NULL); g_w[i].done = CreateEventA(NULL, FALSE, FALSE, NULL);
        g_w[i].th = CreateThread(NULL, 4 << 20, worker_main, &g_w[i], STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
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
    if (!q->active) { g_pkt(self, edx, a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12, a13); return; }
    if (q->n == q->cap) { q->cap = q->cap ? q->cap * 2 : 1024; q->d = (Def*)realloc(q->d, sizeof(Def) * q->cap); }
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
    q->ret = ret; q->n = 0; q->active = 0;
    q->bench = g_bench_on; q->reason = 0;
    q->off = !ctl->enabled;
    QueryPerformanceCounter(&q->start);  // Serial/Off stages need normal telemetry too.
    ctl->heartbeat++; ++g_coll_epoch;
    int want = ctl->enabled ? ctl->threads : 1;
    if (want < 2 && !me_sleep_requested()) { _InterlockedIncrement(&g_calls_ser); return; }
    if (_InterlockedCompareExchange(&g_busy, 1, 0) != 0) { q->reason = 2; _InterlockedIncrement(&g_calls_busy); ctl->calls_busy++; return; }   // another scene owns the pool
    q->active = 1;
}

// called by the thunk after the stage: run what was queued; returns the saved return address
void* __cdecl par280_flush(void)
{
    Queue* q = &t_q;
    if (!q->active) {
        LARGE_INTEGER end; QueryPerformanceCounter(&end);
        double us = (double)(end.QuadPart - q->start.QuadPart) / g_freq_us;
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
        for (unsigned i = 0; i < q->n; ++i) {
            Def* d = &q->d[i]; unsigned lo, hi, k = 1; rec_units((unsigned char*)d->a[1], (unsigned char*)d->a[2], &lo, &hi);
            if (d->weight > unit && hi > lo + 1) { k = (d->weight + unit - 1) / unit; if (k > hi - lo) k = hi - lo; if (k > 64) k = 64; }
            d->dt = k; nt += k; if (k > 1) bytes += (size_t)k * (size_t)((char*)d->a[2] - (char*)d->a[1]);
        }
        if (q->tcap < nt) { free(q->t); q->tcap = nt + nt / 2 + 64; q->t = (Def*)malloc(sizeof(Def) * q->tcap); }
        if (q->acap < bytes) { free(q->arena); q->acap = bytes + bytes / 2 + 4096; q->arena = (unsigned char*)malloc(q->acap); }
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
        int helpers = (int)nt - 1; if (helpers > want - 1) helpers = want - 1;
        { double min_us = ctl->min_us < 0 ? 0 : ctl->min_us; if (pred_us < min_us && !g_unit_override) helpers = 0; }   // not worth waking anybody
        if (helpers > 0) { ensure_pool(helpers); if (helpers > g_nw) helpers = g_nw; }
        double wait_us = 0;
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
        if (me_sleep_stage) me_sleep_finish();
        QueryPerformanceCounter(&t1);
        double wall_ms = (double)(t1.QuadPart - t0.QuadPart) / g_freq_us / 1000.0, work = 0, mx = 0;
        for (unsigned i = 0; i < nt; ++i) { double ms = (double)q->t[i].dt / g_freq_us / 1000.0; work += ms; if (ms > mx) mx = ms; }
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
    _InterlockedExchange(&g_busy, 0);
    {   // where the stage's wall time goes: the original stage itself (serial: it builds the packets' shape lists and queues them) and the parallel run
        static double s_ser, s_par; static unsigned s_n; static DWORD s_log;
        LARGE_INTEGER e; QueryPerformanceCounter(&e);
        s_ser += (double)(t0.QuadPart - q->start.QuadPart) / g_freq_us; s_par += (double)(e.QuadPart - t0.QuadPart) / g_freq_us; ++s_n;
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

// `base` = a core already identified by file size + CRC in par.c; `which` = index into g_cores
int par_280_install(unsigned char* base, int which)
{
    if (which < 0 || which >= (int)(sizeof(g_cores) / sizeof(g_cores[0]))) return 0;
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
    retarget(base, RVA_STAGE_SITE, (void*)thunk_stage);
    if (which == 1) me_sleep_install(base);
    logf_("par/280: EXPERIMENTAL collision-stage hook installed in %s (stage core+0x%X, per packet core+0x%X)", c->name, RVA_STAGE, RVA_PKT);
    return 1;
}
