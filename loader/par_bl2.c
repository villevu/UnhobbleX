// par_bl2.c - multi-threaded fluid packet collision for the Borderlands 2 PhysX core ("2.8.4.6", special NVIDIA build
// PhysXSDK\2.8.4\Special\Borderlands2).  Same idea as par.c (Metro / 2.8.3), different code layout.  RVAs inside that PhysXCore.dll:
//
//   0B2F30  task execute() of the fluid collision task (profile zone + QPC around it)
//     -> 24FDE0(ctx, a2, a3, a4, a5, map, packets, count, dt)   stdcall, 9 args       <- "stage": loops over all fluid packets
//          per packet: builds the packet's shape transforms (vector at ctx+0x1F4, 56-byte elements), then calls
//          24F5B0 (fastcall: ecx=a3, edx=a4, stack: ctx, packet, a2, slot=ctx+0x58, a5, vec=ctx+0x1F4)  <- per packet: particles in
//          chunks of 300 against every shape of the packet's list  -> 24ED70 -> 262340 -> {1FBAC0 tree query, 260B10/260160 particle vs triangle}
//   386B0   constructor of the collision "slot" (0x19C bytes at ctx+0x58: lazily allocated scratch buffer, embedded collider)
//
// The stage uses ONE slot and ONE transform vector (ctx+0x58 / ctx+0x1F4) for all packets, one after the other.  Everything else a
// packet touches is private to the packet (its particles, 58 KB of stack).  So: hook 24FDE0, let it run unchanged but with its call
// to 24F5B0 redirected into a queue (the transform vector is snapshotted at that point), then run the queued packets on N threads,
// each worker with its own shadow ctx + slot (built with the core's own constructor), and wait.  Results do not depend on the order
// or the thread, so the simulation stays bit-identical.  Heavy packets are split into sub-ranges of their particles (clones of the
// packet object with a narrowed cell record), predicted costs come from the previous step (keyed by ctx + cell coordinates).
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>
#include <math.h>
#include <xmmintrin.h>
#include <intrin.h>

#include "par_ctl.h"

extern void logf_(const char* fmt, ...);

// The Borderlands 2 RVAs below; par_bl2_try_install also accepts Batman: Arkham City's core (g_builds): the same 2.8.4 source ("specialm2-pcpatch"),
// built with another compiler.  Its stage is BL2's instruction for instruction, the slot constructor writes the same 0x19C-byte layout and the packet
// function reads the packet and slot at the same offsets (docs/ARKHAM_CITY_AUDIT.md).  Alice: Madness Returns' core ("special\Alice2") is City's
// sibling: every hooked function matches City's apart from addresses (docs/ALICE_MADNESS_RETURNS_AUDIT.md).
// The Bureau: XCOM Declassified's core is a third build, 2.8.4.8, made with BL2's compiler: stage, packet function, slot constructor, SPH passes,
// createFluid and the emptied-fluid lookup are BL2's instruction for instruction, only addresses differ.
static unsigned RVA_STAGE = 0x24FDE0, RVA_SITE = 0x24FF92 /* call RVA_PKT inside the stage */, RVA_PKT = 0x24F5B0, RVA_CTOR = 0x0386B0;
#define STEAL           9               // sub esp,40h ; movss xmm0,[esp+64h]
#define HEAD_BYTES      0x58            // ctx parameter block
#define SLOT_OFF        0x58
#define VEC_OFF         0x1F4
#define SHADOW_BYTES    0x240
#define XF_BYTES        56
typedef struct Bl2Build {
    const char* name; unsigned bytes, crc, stage, site, pkt, ctor, pkt_frame, createfluid; int game, full;     // full: BL2's createFluid / own-fluid hooks too
    unsigned empty_jump, empty_yes, empty_no;   // the emptied-fluid crash (empty_fix_install): the packet-rows lookup's "no rows" jbe and its two exits
} Bl2Build;
static const Bl2Build g_builds[] = {
    { "2.8.4.6 (Borderlands 2, 4,318,208 bytes)", 4318208, 0x986310DDu, 0x24FDE0, 0x24FF92, 0x24F5B0, 0x0386B0, 0xE52C, 0x119EB0, PC_GAME_BL2, 1, 0x20CA9E, 0x20CBC0, 0x20CC23 },
    // Batman: Arkham City GOTY's own core (Binaries\Win32): collision, SPH and optional unified fluids.
    { "2.8.4.6 (Arkham City, 3,569,000 bytes)", 3569000, 0x0048B81Fu, 0x237070, 0x237222, 0x236850, 0x02AF60, 0xE524, 0x1012B0, PC_GAME_ARKHAM_CITY, 0, 0x21CE0E, 0x21CF30, 0x21CF93 },
    // Alice: Madness Returns' own core (Binaries\Win32): what City gets apart from City's extras (scene diagnostic, cloth budget, dense-SPH approximation).
    // Mapped from the files only; simulator hashes and an in-game run are pending.
    { "2.8.4.4 (Alice: Madness Returns, 3,567,104 bytes)", 3567104, 0xC5BC4653u, 0x235580, 0x235732, 0x234D60, 0x0377E0, 0xE524, 0x10D060, PC_GAME_ALICE, 0, 0x1FB7BE, 0x1FB8E0, 0x1FB943 },
    // The Bureau: XCOM Declassified's own core (Binaries\Win32): collision, SPH and read-only createFluid diagnostics.
    { "2.8.4.8 (The Bureau: XCOM Declassified, 4,029,440 bytes)", 4029440, 0xDD52B838u, 0x24DB00, 0x24DCB2, 0x24D2D0, 0x0379E0, 0xE52C, 0x117850, PC_GAME_BUREAU, 0, 0x20A7CE, 0x20A8F0, 0x20A953 },
    // Borderlands: The Pre-Sequel's own core (Binaries\Win32): BL2's 2.8.4.6 code built again (14 June 2012), within a few hundred bytes of The Bureau's
    // addresses and the same file size as its core, so it is told apart by the signatures at these addresses and then the CRC. Collision, SPH and
    // read-only createFluid diagnostics; BL2's own-fluid hooks are not ported (they need the game's exe).
    { "2.8.4.6 (Borderlands: The Pre-Sequel, 4,029,440 bytes)", 4029440, 0x721E6935u, 0x24DBE0, 0x24DD92, 0x24D3B0, 0x037960, 0xE52C, 0x117990, PC_GAME_TPS, 0, 0x20A8BE, 0x20A9E0, 0x20AA43 },
};
#define MAX_WORKERS     31
#define PKT_CELL        0x30            // packet+0x30 -> cell record {s16 x,y,z; u16 count @+6; u16 first @+8}
#define PKT_LIST        0x38            // intrusive list head {prev,next}; node = {prev,next,shape,...}
#define PKT_SIZE        0x44
#define CHUNK           300

typedef void (__stdcall *stage_fn)(void* ctx, void* a2, void* a3, void* a4, void* a5, void* map, void** pkts, unsigned count, float dt);
typedef void (__fastcall *pkt_fn)(void* ecx_, void* edx_, void* ctx, void* pkt, void* a3, void* slot, void* a5, void* vec);
typedef void* (__fastcall *ctor_fn)(void* slot);

static stage_fn g_stage;                 // trampoline to the original 24FDE0
static pkt_fn   g_pkt;                   // the original 24F5B0 (not patched)
static ctor_fn  g_ctor;
static unsigned char* g_base;
static int g_threads = 0, g_stats = 0, g_skip = 0, g_installed = 0;
static double g_freq_us = 1.0;
static double   g_min_us = 150.0, g_target_floor_us = 80.0, g_fix_target_us = 0;
static unsigned g_split_min = 600, g_max_k = 64, g_max_clones = 4096;

// ---- queue filled by the redirected call site
typedef struct Def { void *ecx_, *edx_, *ctx, *pkt, *a3, *slot, *a5; unsigned char* xf; unsigned nxf; } Def;
typedef struct Block { struct Block* next; size_t used, cap; unsigned pad; unsigned char data[1]; } Block;   // data at +16 (16-byte aligned)
typedef struct Col { Def* d; unsigned n, cap; Block* blocks; Block* cur; } Col;
static Col g_col;
static __declspec(thread) Col* t_col;

static unsigned char* arena_alloc(Col* c, size_t sz)
{
    sz = (sz + 15) & ~(size_t)15;
    if (!c->cur || c->cur->used + sz > c->cur->cap) {
        Block* b = c->cur ? c->cur->next : c->blocks;            // reuse blocks from earlier calls
        if (!b || b->cap < sz) {
            size_t cap = sz > 65536 ? sz : 65536;
            b = (Block*)_aligned_malloc(sizeof(Block) + cap, 16); b->cap = cap; b->next = NULL;
            if (c->cur) { b->next = c->cur->next; c->cur->next = b; } else { b->next = c->blocks; c->blocks = b; }
        }
        b->used = 0; c->cur = b;
    }
    unsigned char* p = c->cur->data + c->cur->used; c->cur->used += sz; return p;
}
static void col_reset(Col* c) { c->n = 0; c->cur = NULL; }

static void __fastcall hook_defer(void* ecx_, void* edx_, void* ctx, void* pkt, void* a3, void* slot, void* a5, void* vec)
{
    Col* c = t_col;
    if (!c) { g_pkt(ecx_, edx_, ctx, pkt, a3, slot, a5, vec); return; }
    if (c->n == c->cap) { c->cap = c->cap ? c->cap * 2 : 256; c->d = (Def*)realloc(c->d, sizeof(Def) * c->cap); }
    Def* d = &c->d[c->n++];
    unsigned char* v = (unsigned char*)vec;
    unsigned char* data = *(unsigned char**)v; unsigned size = *(unsigned*)(v + 8);
    d->ecx_ = ecx_; d->edx_ = edx_; d->ctx = ctx; d->pkt = pkt; d->a3 = a3; d->slot = slot; d->a5 = a5;
    d->nxf = size; d->xf = arena_alloc(c, (size_t)size * XF_BYTES + 16);
    if (size) memcpy(d->xf, data, (size_t)size * XF_BYTES);
}

// ---- tasks
typedef struct Task { Def* d; void* pkt; double pred; LONGLONG dt; unsigned n, pn, owner, k; } Task;
#define MAX_SHAPES 128
typedef struct Clone { unsigned char obj[PKT_SIZE + 4]; unsigned char cell[16]; unsigned char node[MAX_SHAPES][16]; } Clone;

typedef struct Job {
    unsigned char* live_ctx;
    Task* tasks; unsigned ntasks; volatile LONG next;
    unsigned short cw; unsigned csr;
    LONGLONG busy[MAX_WORKERS + 1];
} Job;
typedef struct Worker { HANDLE th, go, done; unsigned char* shadow; int slot; } Worker;
static Worker g_w[MAX_WORKERS];
static int g_nw = 0;
static Job* volatile g_job;
static volatile LONG g_busy = 0, g_quit = 0;
static volatile LONG g_calls_par = 0, g_calls_ser = 0, g_calls_busy = 0, g_calls_mismatch = 0;
static LONGLONG g_t_par = 0;

// ---- cost predictor (previous step's measured cost of the same cell)
typedef struct PredEnt { void* owner; short x, y, z; unsigned short n; float us; unsigned stamp; } PredEnt;
#define PRED_N 16384
static PredEnt g_pred[PRED_N];
static unsigned g_callno = 1;
static double g_avg_us_per_particle = 1.0;

static unsigned pred_hash(void* o, short x, short y, short z)
{
    unsigned h = (unsigned)(size_t)o * 2654435761u;
    h ^= (unsigned)(unsigned short)x * 0x9E3779B1u; h = (h << 13) | (h >> 19);
    h ^= (unsigned)(unsigned short)y * 0x85EBCA6Bu; h = (h << 13) | (h >> 19);
    h ^= (unsigned)(unsigned short)z * 0xC2B2AE35u; h ^= h >> 15;
    return h;
}
static PredEnt* pred_lookup(void* o, short x, short y, short z, int create)
{
    unsigned h = pred_hash(o, x, y, z); PredEnt* oldest = NULL;
    for (int p = 0; p < 8; ++p) {
        PredEnt* e = &g_pred[(h + p) & (PRED_N - 1)];
        if (e->stamp && e->owner == o && e->x == x && e->y == y && e->z == z) return e;
        if (!e->stamp) { oldest = e; break; }
        if (!oldest || e->stamp < oldest->stamp) oldest = e;
    }
    if (!create) return NULL;
    oldest->owner = o; oldest->x = x; oldest->y = y; oldest->z = z; oldest->n = 0; oldest->us = 0; oldest->stamp = 0;
    return oldest;
}

#define NB 8
static const unsigned g_bucket_hi[NB] = { 1, 2, 4, 8, 16, 64, 300, 0xFFFFFFFFu };
static struct { unsigned long cnt, over1ms; double sum_us, max_us; } g_bk[NB];
static void bucket_add(unsigned n, double us)
{
    int b = 0; while (b < NB - 1 && n > g_bucket_hi[b]) ++b;
    g_bk[b].cnt++; g_bk[b].sum_us += us; if (us > g_bk[b].max_us) g_bk[b].max_us = us; if (us > 1000.0) g_bk[b].over1ms++;
}

// ---- worker pool
static void run_tasks(Job* j, unsigned char* shadow, int slot)
{
    for (;;) {
        LONG i = _InterlockedIncrement(&j->next) - 1;
        if ((unsigned)i >= j->ntasks) break;
        Task* t = &j->tasks[i]; Def* d = t->d;
        LARGE_INTEGER a, b; QueryPerformanceCounter(&a);
        if (!shadow) {                                          // calling thread: its own (live) ctx and slot, a private vector header
            unsigned hdr[3]; hdr[0] = (unsigned)(size_t)d->xf; hdr[1] = d->nxf; hdr[2] = d->nxf;
            g_pkt(d->ecx_, d->edx_, d->ctx, t->pkt, d->a3, d->slot, d->a5, hdr);
        } else {
            unsigned* hdr = (unsigned*)(shadow + VEC_OFF); hdr[0] = (unsigned)(size_t)d->xf; hdr[1] = d->nxf; hdr[2] = d->nxf;
            g_pkt(d->ecx_, d->edx_, shadow, t->pkt, d->a3, shadow + SLOT_OFF, d->a5, hdr);
        }
        QueryPerformanceCounter(&b);
        t->dt = b.QuadPart - a.QuadPart;
        j->busy[slot] += b.QuadPart - a.QuadPart;
    }
}

static void apply_fpu(const Job* j)
{
    unsigned short cw = j->cw; unsigned csr = j->csr;
    __asm { fldcw cw }
    _mm_setcsr(csr);
}

static DWORD WINAPI worker_main(LPVOID p)
{
    Worker* w = (Worker*)p;
    for (;;) {
        WaitForSingleObject(w->go, INFINITE);
        if (g_quit) break;
        Job* j = g_job;
        if (!w->shadow) {
            w->shadow = (unsigned char*)_aligned_malloc(SHADOW_BYTES, 64);
            memset(w->shadow, 0, SHADOW_BYTES);
            memcpy(w->shadow, j->live_ctx, HEAD_BYTES);
            g_ctor(w->shadow + SLOT_OFF);
        }
        memcpy(w->shadow, j->live_ctx, HEAD_BYTES);
        apply_fpu(j);
        run_tasks(j, w->shadow, w->slot);
        SetEvent(w->done);
    }
    return 0;
}

static void ensure_pool(int helpers)                   // grows the pool to `helpers` threads (never shrinks; surplus threads just sleep)
{
    int before = g_nw;
    while (g_nw < helpers && g_nw < MAX_WORKERS) {
        int i = g_nw;
        g_w[i].slot = i + 1;
        g_w[i].go = CreateEventA(NULL, FALSE, FALSE, NULL);
        g_w[i].done = CreateEventA(NULL, FALSE, FALSE, NULL);
        g_w[i].th = CreateThread(NULL, 4 << 20, worker_main, &g_w[i], STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
        if (!g_w[i].th) { CloseHandle(g_w[i].go); CloseHandle(g_w[i].done); break; }   // no thread: stay with the helpers we have
        ++g_nw;
    }
    if (g_nw != before) logf_("par/bl2: %d helper threads running", g_nw);
}

// ---- packet cloning (sub-range of the particles of one packet)
static int make_clone(Clone* c, unsigned char* pkt, unsigned first, unsigned off, unsigned len)
{
    unsigned char* head = pkt + PKT_LIST;
    memcpy(c->obj, pkt, PKT_SIZE);
    unsigned char* cell = *(unsigned char**)(pkt + PKT_CELL);
    memcpy(c->cell, cell, 10);
    *(unsigned short*)(c->cell + 6) = (unsigned short)len;
    *(unsigned short*)(c->cell + 8) = (unsigned short)(first + off);
    *(void**)(c->obj + PKT_CELL) = c->cell;
    unsigned char* chead = c->obj + PKT_LIST;
    unsigned char* prev = chead; int k = 0;
    for (unsigned char* nd = *(unsigned char**)(head + 4); nd != head; nd = *(unsigned char**)(nd + 4)) {
        if (k >= MAX_SHAPES) return 0;
        memcpy(c->node[k], nd, 16);
        *(void**)(c->node[k] + 0) = prev;
        if (prev == chead) *(void**)(chead + 4) = c->node[k]; else *(void**)(prev + 4) = c->node[k];
        prev = c->node[k]; ++k;
    }
    *(void**)(prev + 4) = chead;
    *(void**)(chead + 0) = prev;
    return 1;
}
static int list_len(unsigned char* pkt)
{
    unsigned char* head = pkt + PKT_LIST; int k = 0;
    for (unsigned char* nd = *(unsigned char**)(head + 4); nd != head && k < 1000; nd = *(unsigned char**)(nd + 4)) ++k;
    return k;
}
static unsigned g_clone_limit_fallbacks;

static Task*  g_tasks;  static unsigned g_tasks_cap;
static Clone* g_clones; static unsigned g_clones_cap;
static double* g_own_cost; static unsigned* g_ks; static double* g_pred_pkt; static unsigned g_pk_cap;

static int cmp_task(const void* a, const void* b)
{
    double x = ((const Task*)a)->pred, y = ((const Task*)b)->pred;
    return x < y ? 1 : x > y ? -1 : 0;
}

static void __stdcall hook_stage(void* ctx, void* a2, void* a3, void* a4, void* a5, void* map, void** pkts, unsigned count, float dt)
{
    ParCtl* cc = g_ctl; cc->heartbeat++;                              // live settings from UnhobbleX.exe
    if (g_skip) return;
    // Observe the same packet metadata in both modes. last_particles describes
    // the last parallel job and cannot validate an OFF combat benchmark.
    if (count) {
        unsigned observed = 0;
        for (unsigned i = 0; i < count; ++i) {
            const unsigned char* pk = (const unsigned char*)pkts[i];
            const unsigned char* cell = *(const unsigned char* const*)(pk + PKT_CELL);
            if (cell) observed += *(const unsigned short*)(cell + 6);
        }
        if (observed > cc->fluid_peak_particles) cc->fluid_peak_particles = observed;
        cc->fluid_observations++;
    }
    g_min_us = cc->min_us < 0 ? 0 : cc->min_us; g_target_floor_us = cc->target_us < 10 ? 10 : cc->target_us;
    g_split_min = cc->split_min < 2 ? 2 : (unsigned)cc->split_min; g_max_k = cc->max_k < 1 ? 1 : (unsigned)cc->max_k; g_stats = cc->log_stats;
    int en = cc->enabled;                                             // read once: the UI may flip it while this step runs
    int want = en ? cc->threads : 1; if (want > MAX_WORKERS + 1) want = MAX_WORKERS + 1; if (want < 1) want = 1;
    if (count == 0 || want <= 1) {                                    // hook switched off (or nothing to do): the original code, timed for the UI
        LARGE_INTEGER s0, s1; QueryPerformanceCounter(&s0);
        g_stage(ctx, a2, a3, a4, a5, map, pkts, count, dt); _InterlockedIncrement(&g_calls_ser);
        QueryPerformanceCounter(&s1);
        if (count) par_ctl_push(en ? PC_FLAG_SMALL : PC_FLAG_OFF, (double)(s1.QuadPart - s0.QuadPart) / g_freq_us / 1000.0);
        return;
    }
    if (_InterlockedCompareExchange(&g_busy, 1, 0) != 0) {            // pool in use by another scene's thread: stay serial
        _InterlockedIncrement(&g_calls_busy); cc->calls_busy++;
        g_stage(ctx, a2, a3, a4, a5, map, pkts, count, dt); return;
    }
    LARGE_INTEGER t0, t1; QueryPerformanceCounter(&t0);
    unsigned callno = g_callno;

    // ---- per-packet prediction from the previous step
    if (g_pk_cap < count) {
        free(g_own_cost); free(g_ks); free(g_pred_pkt);
        g_pk_cap = count + count / 2 + 64;
        g_own_cost = (double*)malloc(sizeof(double) * g_pk_cap); g_ks = (unsigned*)malloc(sizeof(unsigned) * g_pk_cap); g_pred_pkt = (double*)malloc(sizeof(double) * g_pk_cap);
    }
    unsigned total = 0; double total_pred = 0;
    for (unsigned i = 0; i < count; ++i) {
        unsigned char* pk = (unsigned char*)pkts[i];
        unsigned char* cell = *(unsigned char**)(pk + PKT_CELL);
        unsigned n = cell ? *(unsigned short*)(cell + 6) : 0;
        double p = 0;
        if (n) {
            PredEnt* e = pred_lookup(ctx, *(short*)cell, *(short*)(cell + 2), *(short*)(cell + 4), 0);
            if (e && callno - e->stamp <= 40) {
                double r = (n + 2.0) / (e->n + 2.0); if (r < 0.5) r = 0.5; if (r > 2.0) r = 2.0;
                p = e->us * r;
            } else p = g_avg_us_per_particle * n + 1.0;
        }
        g_pred_pkt[i] = p; total += n; total_pred += p;
    }
    if (total_pred < g_min_us) {                                       // too small to be worth waking the pool
        _InterlockedExchange(&g_busy, 0);
        LARGE_INTEGER s0, s1; QueryPerformanceCounter(&s0);
        g_stage(ctx, a2, a3, a4, a5, map, pkts, count, dt); _InterlockedIncrement(&g_calls_ser);
        QueryPerformanceCounter(&s1);
        double us_ser = (double)(s1.QuadPart - s0.QuadPart) / g_freq_us;
        par_ctl_push(PC_FLAG_SMALL, us_ser / 1000.0);
        if (total) g_avg_us_per_particle = 0.8 * g_avg_us_per_particle + 0.2 * (us_ser / total);
        return;
    }
    ensure_pool(want - 1);
    int nth = want;

    // ---- split plan
    double target = total_pred / (nth * 2.0); if (target < g_target_floor_us) target = g_target_floor_us;
    if (g_fix_target_us > 0) target = g_fix_target_us;
    unsigned nsplit_clones = 0, extra = 0;
    for (int iter = 0; ; ++iter) {
        nsplit_clones = 0; extra = 0;
        for (unsigned i = 0; i < count; ++i) {
            unsigned char* cell = *(unsigned char**)((unsigned char*)pkts[i] + PKT_CELL);
            unsigned n = cell ? *(unsigned short*)(cell + 6) : 0, k = 1;
            if (n >= 2) {
                k = (unsigned)ceil(g_pred_pkt[i] / target);
                if (n > g_split_min) { unsigned kc = (n + CHUNK - 1) / CHUNK; if (kc > k) k = kc; }
                if (k > n) k = n; if (k > g_max_k && n <= g_split_min) k = g_max_k; if (k < 1) k = 1;
            }
            g_ks[i] = k; if (k > 1) { nsplit_clones += k; extra += k - 1; }
        }
        if (nsplit_clones <= g_max_clones) break;
        target *= 1.5;
    }

    // ---- run the original stage with the per-packet call redirected into the queue
    col_reset(&g_col); t_col = &g_col;
    g_stage(ctx, a2, a3, a4, a5, map, pkts, count, dt);
    t_col = NULL;
    if (g_col.n != count) {                                            // should never happen: the stage calls the packet function once per packet
        _InterlockedIncrement(&g_calls_mismatch);
        for (unsigned i = 0; i < g_col.n; ++i) {                        // just execute whatever was queued, in order
            Def* d = &g_col.d[i]; unsigned hdr[3] = { (unsigned)(size_t)d->xf, d->nxf, d->nxf };
            g_pkt(d->ecx_, d->edx_, d->ctx, d->pkt, d->a3, d->slot, d->a5, hdr);
        }
        _InterlockedExchange(&g_busy, 0); return;
    }

    unsigned maxtasks = count + extra + 8;
    if (g_tasks_cap < maxtasks) { free(g_tasks); g_tasks = (Task*)malloc(sizeof(Task) * maxtasks); g_tasks_cap = maxtasks; }
    if (g_clones_cap < nsplit_clones + 8) { _aligned_free(g_clones); g_clones_cap = nsplit_clones + 64; g_clones = (Clone*)_aligned_malloc(sizeof(Clone) * g_clones_cap, 16); }

    unsigned nt = 0, ncl = 0;
    for (unsigned i = 0; i < count; ++i) {
        Def* d = &g_col.d[i];
        unsigned char* pk = (unsigned char*)d->pkt;
        unsigned char* cell = *(unsigned char**)(pk + PKT_CELL);
        unsigned n = cell ? *(unsigned short*)(cell + 6) : 0, first = cell ? *(unsigned short*)(cell + 8) : 0, k = g_ks[i];
        g_own_cost[i] = 0;
        if (n == 0) continue;
        if (k > 1) {
            unsigned save = nt, savecl = ncl; int ok = 1, off = 0;
            for (unsigned q = 0; q < k; ++q) {
                unsigned len = n / k + (q < n % k ? 1 : 0);
                Clone* c = &g_clones[ncl];
                if (!make_clone(c, pk, first, (unsigned)off, len)) { ok = 0; break; }
                Task* t = &g_tasks[nt++]; t->d = d; t->pkt = c->obj; t->pred = g_pred_pkt[i] / k; t->dt = 0; t->n = len; t->pn = n; t->owner = i; t->k = k; ++ncl;
                off += len;
            }
            if (!ok) {
                if (g_stats && ++g_clone_limit_fallbacks % 100 == 1)
                    logf_("par/bl2: packet splitting exceeded %d shape nodes; %u fallbacks so far", MAX_SHAPES, g_clone_limit_fallbacks);
                nt = save; ncl = savecl; k = 1;
            }
        }
        if (k == 1) { Task* t = &g_tasks[nt++]; t->d = d; t->pkt = pk; t->pred = g_pred_pkt[i]; t->dt = 0; t->n = n; t->pn = n; t->owner = i; t->k = 1; }
    }
    qsort(g_tasks, nt, sizeof(Task), cmp_task);                        // heaviest (predicted) first

    Job j; j.live_ctx = (unsigned char*)ctx; j.tasks = g_tasks; j.ntasks = nt; j.next = 0; memset(j.busy, 0, sizeof(j.busy));
    { unsigned short cw; __asm { fnstcw cw } j.cw = cw; j.csr = _mm_getcsr(); }
    g_job = &j;
    int wake = (int)nt - 1; if (wake > want - 1) wake = want - 1; if (wake > g_nw) wake = g_nw;
    for (int i = 0; i < wake; ++i) SetEvent(g_w[i].go);
    run_tasks(&j, NULL, 0);
    if (wake > 0) {
        HANDLE h[MAX_WORKERS];
        for (int i = 0; i < wake; ++i) h[i] = g_w[i].done;
        WaitForMultipleObjects((DWORD)wake, h, TRUE, INFINITE);
    }
    QueryPerformanceCounter(&t1);

    // ---- learn
    double sum_us = 0, slow_us = 0; unsigned slow_i = 0;
    for (unsigned q = 0; q < nt; ++q) {
        double us = (double)g_tasks[q].dt / g_freq_us;
        g_own_cost[g_tasks[q].owner] += us; sum_us += us;
        if (us > slow_us) { slow_us = us; slow_i = q; }
        if (g_stats) bucket_add(g_tasks[q].n, us);
    }
    for (unsigned i = 0; i < count; ++i) {
        unsigned char* cell = *(unsigned char**)((unsigned char*)pkts[i] + PKT_CELL);
        unsigned n = cell ? *(unsigned short*)(cell + 6) : 0;
        if (!n) continue;
        PredEnt* e = pred_lookup(ctx, *(short*)cell, *(short*)(cell + 2), *(short*)(cell + 4), 1);
        e->n = (unsigned short)n; e->us = (float)g_own_cost[i]; e->stamp = callno;
    }
    if (total) g_avg_us_per_particle = 0.9 * g_avg_us_per_particle + 0.1 * (sum_us / total);
    ++g_callno;

    g_t_par += t1.QuadPart - t0.QuadPart;
    LONG nc = _InterlockedIncrement(&g_calls_par);
    {
        double wall_ms = (double)(t1.QuadPart - t0.QuadPart) / g_freq_us / 1000.0, mxb = 0;
        for (int q = 0; q <= g_nw; ++q) { double b = (double)j.busy[q] / g_freq_us / 1000.0; if (b > mxb) mxb = b; }
        par_ctl_push(PC_FLAG_PAR, wall_ms);
        par_ctl_last_parallel(count, total, nt, wake, wall_ms, sum_us / 1000.0, mxb, total_pred / 1000.0, nth);
    }
    if (g_stats && nc % 100 == 0) {
        LARGE_INTEGER f; QueryPerformanceFrequency(&f);
        double tot = 0, mx = 0; for (int q = 0; q <= g_nw; ++q) { double b = 1000.0 * (double)j.busy[q] / (double)f.QuadPart; tot += b; if (b > mx) mx = b; }
        double wall = 1000.0 * (double)(t1.QuadPart - t0.QuadPart) / (double)f.QuadPart;
        Task* st = &g_tasks[slow_i];
        logf_("par/bl2: %ld calls, avg %.3f ms | last: %u packets, %u particles, pred %.2f ms -> %u tasks, woke %d | wall %.2f, busy sum %.2f, max thread %.2f, eff %.0f%% | slowest task %.2f ms (n=%u of packet n=%u, k=%u, pred %.2f, shapes %d)",
              nc, 1000.0 * (double)g_t_par / (double)f.QuadPart / nc, count, total, total_pred / 1000.0, nt, wake, wall, tot, mx, 100.0 * tot / (wall * nth),
              slow_us / 1000.0, st->n, st->pn, st->k, st->pred / 1000.0, list_len((unsigned char*)st->d->pkt));
        if (nc % 300 == 0) {
            char line[512]; int o = 0;
            static const char* nm[NB] = { "1", "2", "3-4", "5-8", "9-16", "17-64", "65-300", ">300" };
            for (int b = 0; b < NB; ++b)
                if (g_bk[b].cnt) o += snprintf(line + o, sizeof(line) - o, " [%s: %lu tasks avg %.0f max %.0f us, %lu>1ms]", nm[b], g_bk[b].cnt, g_bk[b].sum_us / g_bk[b].cnt, g_bk[b].max_us, g_bk[b].over1ms);
            logf_("par/bl2: task cost by particles/task (last 300 calls):%s", line);
            memset(g_bk, 0, sizeof(g_bk));
        }
    }
    _InterlockedExchange(&g_busy, 0);
}

// ------------------------------------------------------------------------------------------------ diagnostics: log fluid creation
// NpScene::createFluid (BL2 119EB0, the other builds' in g_builds; thiscall, one stack arg = NxFluidDesc*).  Logs what the game asks for; with the
// opt-in own-fluid preview armed (Borderlands 2 or Arkham City) a fluid created in Mode 3 may be UnhobbleX's instead of the core's.
typedef void* (__fastcall *cf_fn)(void* scene, void* edx, void* desc);
static cf_fn g_cf;
static int g_cf_ownfluid;
extern int par_city_ownfluid_install(unsigned char* core);
extern int par_alice_ownfluid_install(unsigned char* core);
extern int par_bl2_ownfluid_install(unsigned char* core);
extern void* par_bl2_ownfluid_create(void* scene, void* desc, cf_fn native_create);
extern void par_bl2_ownfluid_core_made(void* scene, void* desc, void* fluid);   // a fluid the core made for the game: counted for the control panel
static void* __fastcall hook_createfluid(void* scene, void* edx, void* desc)
{
    const unsigned char* d = (const unsigned char*)desc;
    logf_("par/bl2: createFluid: maxParticles %u, method %u (1=SPH, 2=no interaction, 4=mixed), flags 0x%X (0x10=hardware, 0x4=twoway), restParticlesPerMeter %.2f, kernelRadiusMult %.2f, "
          "packetSizeMult %u, collisionMethod %u, stiffness %.1f, viscosity %.1f, motionLimitMult %.2f, collisionDistMult %.3f",
          *(const unsigned*)(d + 0x40), *(const unsigned*)(d + 0xB4), *(const unsigned*)(d + 0x13C), *(const float*)(d + 0x48), *(const float*)(d + 0x50),
          *(const unsigned*)(d + 0x5C), *(const unsigned*)(d + 0xB8), *(const float*)(d + 0x60), *(const float*)(d + 0x64), *(const float*)(d + 0x54), *(const float*)(d + 0x58));
    par_ctl_fluid(*(const unsigned*)(d + 0xB4), *(const unsigned*)(d + 0x13C));
    void* r = g_cf_ownfluid ? par_bl2_ownfluid_create(scene, desc, g_cf) : NULL;
    if (!r) { r = g_cf(scene, edx, desc); if (g_cf_ownfluid) par_bl2_ownfluid_core_made(scene, desc, r); }
    logf_("par/bl2: createFluid -> %p (%s)", r, r ? "ok" : "FAILED");
    return r;
}

// Opt-in observation of the verified City's SDK createScene descriptor. The
// game receives the original descriptor unchanged; this is not a scheduler hook.
typedef void* (__fastcall *cs_fn)(void* sdk, void* edx, const void* desc);
static cs_fn g_cs;
static void* __fastcall city_hook_createscene(void* sdk, void* edx, const void* desc)
{
    const unsigned char* d = (const unsigned char*)desc;
    logf_("par/city: createScene flags=0x%X customScheduler=%p internalThreadCount=%u",
          *(const unsigned*)(d + 0x4C), *(void* const*)(d + 0x50), *(const unsigned*)(d + 0x60));
    return g_cs(sdk, edx, desc);
}

static void city_install_scene_diagnostic(unsigned char* base)
{
    char p[MAX_PATH * 2];
    snprintf(p, sizeof(p), "%spar_cityscenelog.txt", g_ctl->dir);
    if (GetFileAttributesA(p) == INVALID_FILE_ATTRIBUTES) return;
    static const unsigned char sig[] = {0x55,0x8B,0xEC,0x83,0xE4,0xF8,0x81,0xEC,0xCC,0x00,0x00,0x00};
    unsigned char* entry = base + 0x10DC10; DWORD old;
    if (memcmp(entry, sig, sizeof(sig))) { logf_("par/city: createScene signature mismatch - scene logging off"); return; }
    unsigned char* tramp = (unsigned char*)VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!tramp) { logf_("par/city: createScene trampoline allocation failed"); return; }
    if (!VirtualProtect(entry, 8, PAGE_EXECUTE_READWRITE, &old)) {
        VirtualFree(tramp, 0, MEM_RELEASE); logf_("par/city: cannot protect createScene entry"); return;
    }
    memcpy(tramp, entry, 6);
    tramp[6] = 0xE9; *(int*)(tramp + 7) = (int)((entry + 6) - (tramp + 11));
    g_cs = (cs_fn)tramp;
    entry[0] = 0xE9; *(int*)(entry + 1) = (int)((unsigned char*)city_hook_createscene - (entry + 5)); entry[5] = 0x90;
    if (!VirtualProtect(entry, 8, old, &old)) logf_("par/city: cannot restore createScene entry protection");
    FlushInstructionCache(GetCurrentProcess(), entry, 8);
    logf_("par/city: opt-in scene descriptor logging installed");
}

// ------------------------------------------------------------------------------------------------ install
static int env_int(const char* name, int def)
{
    char b[32]; DWORD n = GetEnvironmentVariableA(name, b, sizeof(b));
    return (n > 0 && n < sizeof(b)) ? atoi(b) : def;
}

static unsigned crc32_file(const char* path)
{
    HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    static unsigned tab[256]; static int have;
    if (!have) { for (unsigned i = 0; i < 256; ++i) { unsigned c = i; for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1; tab[i] = c; } have = 1; }
    unsigned crc = 0xFFFFFFFFu; static unsigned char buf[1 << 16]; DWORD got;
    while (ReadFile(h, buf, sizeof(buf), &got, NULL) && got) for (DWORD i = 0; i < got; ++i) crc = tab[(crc ^ buf[i]) & 0xFF] ^ (crc >> 8);
    CloseHandle(h);
    return ~crc;
}

extern void par_bl2_sph_install(unsigned char* base, int stats, int game);
extern void par_bl2_sph_report(void);
extern void par_bl2_integ_install(unsigned char* base, int game);
extern void par_bl2_integ_report(void);
extern void par_bl2_dense_install(unsigned char* base, int game);
extern void par_bl2_dense_report(void);
extern void par_bl2_pair_install(unsigned char* base, int game);
extern void par_bl2_sptab_install(unsigned char* base, int game);
extern void par_bl2_sptab_report(void);
extern void par_city_cloth_budget_install(unsigned char* base);
extern void par_bl2_contact_install(unsigned char* base, int game);
extern void par_bl2_contact_report(void);
extern void par_city_field_install(unsigned char* base);
extern void par_city_field_report(void);

void par_bl2_report(void)
{
    if (!g_installed) return;
    par_bl2_sph_report();
    par_bl2_integ_report();
    par_bl2_dense_report();
    par_bl2_sptab_report();
    par_bl2_contact_report();
    par_city_field_report();
    LARGE_INTEGER f; QueryPerformanceFrequency(&f);
    if (g_calls_par || g_calls_ser || g_calls_busy)
        logf_("par/bl2: calls parallel %ld, serial %ld, busy-fallback %ld, queue mismatches %ld, avg parallel call %.3f ms", g_calls_par, g_calls_ser, g_calls_busy, g_calls_mismatch,
              g_calls_par ? 1000.0 * (double)g_t_par / (double)f.QuadPart / g_calls_par : 0.0);
}

// Bug fix, on in Exact and Relaxed (Off keeps the game's behaviour): the crash after a fluid near a force field is emptied with removeAllParticles.
// At the end of the next step the core still has that (field, particle packet) pair and asks a lookup for the packet's rows. The packet has none
// now, and the lookup's "no rows" branch returns true without writing the first row or the count, so the caller loops over stack garbage
// (a write to null+8, reads past the particles or heap corruption). Only with one substep in the frame: a second substep renews the pairs first,
// which is why the games are safe at 30 fps and crash more often above it. Reproduced on the stock cores with minisim/empty_fluid_test.cpp;
// docs/ALICE_MADNESS_RETURNS_AUDIT.md. Credit: Wemino's MadnessPatch (github.com/Wemino/MadnessPatch, GPL-2.0) found this crash in Alice and
// avoids it in the game's code; it pointed us here. This fix is our own, in the core, and contains none of its code. The fix sends that branch to the lookup's own "nothing here" exit (count 0, returns false). Every
// particle is the same as stock wherever stock does not crash. The jump goes to a stub that reads the live mode, so Off stays stock.
// PXPAR_EMPTYFIX=0 or par_noemptyfix.txt next to the loader leaves it out.
static void empty_fix_install(unsigned char* base, const Bl2Build* bd)
{
    unsigned char* j = base + bd->empty_jump;
    char p[MAX_PATH * 2]; snprintf(p, sizeof(p), "%spar_noemptyfix.txt", g_ctl->dir);
    if (!env_int("PXPAR_EMPTYFIX", 1) || GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES) { logf_("par/bl2: emptied-fluid crash fix off (PXPAR_EMPTYFIX=0 / par_noemptyfix.txt)"); return; }
    static const unsigned char no_exit[] = { 0xC7, 0x46, 0x18, 0, 0, 0, 0, 0xC7, 0x46, 0x1C, 0, 0, 0, 0, 0x32, 0xC0 };   // [esi+18h]=0, [esi+1Ch]=0, al=0
    if (j[0] != 0x0F || j[1] != 0x86 || j + 6 + *(int*)(j + 2) != base + bd->empty_yes || base[bd->empty_yes] != 0xB0 || base[bd->empty_yes + 1] != 0x01 ||
        memcmp(base + bd->empty_no, no_exit, sizeof(no_exit))) { logf_("par/bl2: emptied-fluid crash fix: code not as expected - off"); return; }
    unsigned char* st = (unsigned char*)VirtualAlloc(NULL, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!st) { logf_("par/bl2: emptied-fluid crash fix: no stub memory - off"); return; }
    unsigned char* q = st;                                                  // eax (the zero row count) and the flags are dead on both exits
    *q++ = 0xA1; *(volatile int**)q = &g_ctl->enabled; q += 4;              // mov eax,[&g_ctl->enabled]
    *q++ = 0x85; *q++ = 0xC0;                                               // test eax,eax
    *q++ = 0x0F; *q++ = 0x84; *(int*)q = (int)((base + bd->empty_yes) - (q + 4)); q += 4;   // jz: Off, the stock branch
    *q++ = 0xE9; *(int*)q = (int)((base + bd->empty_no) - (q + 4)); q += 4;                // jmp: the "nothing here" exit
    FlushInstructionCache(GetCurrentProcess(), st, 32);
    DWORD old;
    if (!VirtualProtect(j, 8, PAGE_EXECUTE_READWRITE, &old)) { VirtualFree(st, 0, MEM_RELEASE); logf_("par/bl2: emptied-fluid crash fix: cannot protect the lookup - off"); return; }
    *(volatile int*)(j + 2) = (int)(st - (j + 6));                         // the rel32 is 4-byte aligned on all three cores: one store
    VirtualProtect(j, 8, old, &old);
    FlushInstructionCache(GetCurrentProcess(), j, 8);
    logf_("par/bl2: emptied-fluid crash fix installed (core+0x%X; follows the mode, Off = stock)", bd->empty_jump);
}

// Returns 1 if `core` is the Borderlands 2 PhysXCore (hook installed or not), 0 if it is something else.
int par_bl2_try_install(HMODULE core, int stats, int skip)
{
    unsigned char* base = (unsigned char*)core;
    if (((IMAGE_NT_HEADERS32*)(base + ((IMAGE_DOS_HEADER*)base)->e_lfanew))->OptionalHeader.SizeOfImage < 0x300000) return 0;   // too small to be one of the 2.8.4 cores below
    static const unsigned char sig_stage[] = { 0x83, 0xEC, 0x40, 0xF3, 0x0F, 0x10, 0x44, 0x24, 0x64 };
    static const unsigned char sig_ctor[]  = { 0x8B, 0xC1, 0xF3, 0x0F, 0x10, 0x0D };
    const Bl2Build* bd = NULL;
    unsigned image = ((IMAGE_NT_HEADERS32*)(base + ((IMAGE_DOS_HEADER*)base)->e_lfanew))->OptionalHeader.SizeOfImage;
    for (int i = 0; i < (int)(sizeof(g_builds) / sizeof(g_builds[0])) && !bd; ++i) {
        const Bl2Build* b = &g_builds[i];
        if (b->stage + 16 > image || b->site + 5 > image || b->pkt + 8 > image || b->ctor + 8 > image) continue;
        unsigned char sig_site[5] = { 0xE8 }; *(int*)(sig_site + 1) = (int)(b->pkt - (b->site + 5));      // call RVA_PKT
        unsigned char sig_pkt[6] = { 0xB8 }; *(unsigned*)(sig_pkt + 1) = b->pkt_frame; sig_pkt[5] = 0xE8;  // mov eax,<frame> ; call _chkstk
        if (!memcmp(base + b->stage, sig_stage, sizeof(sig_stage)) && !memcmp(base + b->site, sig_site, sizeof(sig_site)) &&
            !memcmp(base + b->pkt, sig_pkt, sizeof(sig_pkt)) && !memcmp(base + b->ctor, sig_ctor, sizeof(sig_ctor))) bd = b;
    }
    if (!bd) return 0;
    char path[MAX_PATH * 2]; GetModuleFileNameA(core, path, sizeof(path));
    unsigned crc = crc32_file(path);
    if (crc != bd->crc) { logf_("par/bl2: core looks like %s but its CRC32 is %08X (expected %08X) - hook NOT installed", bd->name, crc, bd->crc); return 1; }
    RVA_STAGE = bd->stage; RVA_SITE = bd->site; RVA_PKT = bd->pkt; RVA_CTOR = bd->ctor;
    g_fix_target_us = (double)env_int("PXPAR_FIXTARGET", 0);          // tuning knobs live in the control block (par.c filled the initial values)
    g_stats = stats; g_skip = skip;
    if (g_skip) logf_("par/bl2: *** SKIP MODE: fluid collision is NOT executed (timing experiment) ***");
    LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_freq_us = (double)f.QuadPart / 1e6;
    g_base = base;
    g_pkt = (pkt_fn)(base + RVA_PKT);
    g_ctor = (ctor_fn)(base + RVA_CTOR);
    empty_fix_install(base, bd);

    unsigned char* tramp = (unsigned char*)VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    memcpy(tramp, base + RVA_STAGE, STEAL);
    tramp[STEAL] = 0xE9; *(int*)(tramp + STEAL + 1) = (int)((base + RVA_STAGE + STEAL) - (tramp + STEAL + 5));
    g_stage = (stage_fn)tramp;

    DWORD old;
    unsigned char* site = base + RVA_SITE;                                  // redirect the per-packet call
    VirtualProtect(site, 8, PAGE_EXECUTE_READWRITE, &old);
    *(int*)(site + 1) = (int)((unsigned char*)hook_defer - (site + 5));
    VirtualProtect(site, 8, old, &old);
    FlushInstructionCache(GetCurrentProcess(), site, 8);

    unsigned char* tgt = base + RVA_STAGE;                                  // redirect the stage
    VirtualProtect(tgt, 16, PAGE_EXECUTE_READWRITE, &old);
    tgt[0] = 0xE9; *(int*)(tgt + 1) = (int)((unsigned char*)hook_stage - (tgt + 5)); memset(tgt + 5, 0x90, STEAL - 5);
    VirtualProtect(tgt, 16, old, &old);
    FlushInstructionCache(GetCurrentProcess(), tgt, 16);

    {                                                                       // Shared createFluid entry for BL2, City, Alice, The Bureau and the Pre-Sequel.
        static const unsigned char sig_bl2[] = { 0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF8, 0x81, 0xEC, 0x84, 0x01, 0x00, 0x00 };
        static const unsigned char sig_city[] = { 0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF8, 0x81, 0xEC, 0x4C, 0x01, 0x00, 0x00 };   // City and Alice
        unsigned cf_rva = bd->createfluid;
        const unsigned char* sig_cf = bd->full || bd->game == PC_GAME_BUREAU || bd->game == PC_GAME_TPS ? sig_bl2 : sig_city;   // The Bureau and the Pre-Sequel: BL2's frame
        if (memcmp(base + cf_rva, sig_cf, sizeof(sig_bl2))) logf_("par/bl2: createFluid signature mismatch - fluid logging off");
        else {
            unsigned char* ct = (unsigned char*)VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
            unsigned char* cg = base + cf_rva;
            if (!ct) logf_("par/bl2: cannot allocate createFluid trampoline - fluid logging off");
            else if (!VirtualProtect(cg, 8, PAGE_EXECUTE_READWRITE, &old)) {
                VirtualFree(ct, 0, MEM_RELEASE);
                logf_("par/bl2: cannot protect createFluid entry - fluid logging off");
            } else {
                memcpy(ct, cg, 6);                                          // push ebp ; mov ebp,esp ; and esp,-8
                ct[6] = 0xE9; *(int*)(ct + 7) = (int)((cg + 6) - (ct + 11));
                g_cf = (cf_fn)ct;
                g_cf_ownfluid = bd->full || bd->game == PC_GAME_ARKHAM_CITY || bd->game == PC_GAME_ALICE;
                cg[0] = 0xE9; *(int*)(cg + 1) = (int)((unsigned char*)hook_createfluid - (cg + 5)); cg[5] = 0x90;
                if (!VirtualProtect(cg, 8, old, &old)) logf_("par/bl2: could not restore createFluid entry protection");
                FlushInstructionCache(GetCurrentProcess(), cg, 8);
                if (bd->full) par_bl2_ownfluid_install(base);
                else if (bd->game == PC_GAME_ARKHAM_CITY) par_city_ownfluid_install(base);
                else if (bd->game == PC_GAME_ALICE) par_alice_ownfluid_install(base);
            }
        }
    }

    if (bd->game == PC_GAME_ARKHAM_CITY) city_install_scene_diagnostic(base);
    g_installed = 1; par_ctl_set_game(bd->game);
    g_ctl->workload_stats_version = 1;
    par_bl2_sph_install(base, stats, bd->game);                             // SPH density/force passes (par_bl2_sph.c)
    par_bl2_integ_install(base, bd->game);                                  // threaded integration of non-interacting fluids, Alice and City: opt-in, measured slower (par_bl2_integ.c)
    par_bl2_pair_install(base, bd->game);                                   // exact split of the block-pair helper's buckets, Alice (par_bl2_dense.c)
    par_bl2_dense_install(base, bd->game);                                  // exact split of a dense SPH cell's pairs, Alice and City (par_bl2_dense.c)
    par_bl2_sptab_install(base, bd->game);                                  // exact reuse of the dense path's spatial tables, Alice (par_bl2_sptab.c)
    if (bd->game == PC_GAME_ARKHAM_CITY) par_city_cloth_budget_install(base);
    par_bl2_contact_install(base, bd->game);                                     // contacts with meshes, vectorised (par_bl2_contact.c)
    if (bd->game == PC_GAME_ARKHAM_CITY) par_city_field_install(base);           // force fields on particles and cloth (par_city_field.c)
    logf_("par/bl2: hook installed in core %s (stage core+0x%X, packet core+0x%X), %s, %d threads total, serial below %d us predicted, task floor %d us, forced split above %d particles",
          bd->name, RVA_STAGE, RVA_PKT, g_ctl->enabled ? "ENABLED" : "dormant", g_ctl->threads, g_ctl->min_us, g_ctl->target_us, g_ctl->split_min);
    return 1;
}
