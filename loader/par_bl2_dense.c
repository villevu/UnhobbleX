// par_bl2_dense.c - exact multi-threaded SPH pairs of one dense cell (Alice: Madness Returns and Arkham City cores, PhysX 2.8.4).
//
// The SPH pair function (Alice 0x0656E0, City 0x0A8E00; see par_bl2_sph.c) takes a separate path for a cell with more than 100 particles: it builds a
// spatial hash of the cell's particles and calls the own-block helper (Alice 0x064580 from 0x065DBB; City 0x0A7CA0 from 0x0A94DB: the same 1,133
// instructions apart from addresses)
//     stdcall(const float* params, unsigned pass, Particle* particles, Bucket* table, const u16* order, unsigned slots)
// For every hash slot in order: the bucket's own pairs (a < b), then 13 directed neighbour buckets (each particle of this bucket against each of the
// neighbour's). Per pair it computes one value (pass 0, density: w) or one vector (pass 1, force: F) from positions, velocities, densities and
// pressures, none of which the helper writes, and adds it to both particles (density: +w to both; force: +F/rho_b to the first, -F/rho_a to the second).
// In the Colossal Ruin fight one such cell holds ~3,800 particles and the helper alone takes ~36% of PhysX's simulation thread (2026-12-17 samples).
//
// Exact split: the pair values do not depend on the order, the additions do. So helper threads compute the pair values (distance, sqrt, kernels) for
// chunks of slots, each into its own record buffer, with every scalar SSE operation of the original, same operands in the same order; the calling
// thread then applies the chunks' records strictly in slot order, with the original's operand order for each add (the own-pair and neighbour loops
// differ there, which only shows with two NaNs, so a marker record switches between them). Every particle receives exactly the same additions in the
// same order: bit-identical. A chunk whose buffer fills up is computed and applied directly by the calling thread when its turn comes. The arithmetic,
// the visiting order and the 13 neighbour offsets come from the City probe (minisim/city_force_gather_probe.cpp, docs/ARKHAM_CITY_SPH_RESEARCH.md),
// which matched live captures byte for byte; the density pass is the same loops with the kernel below (Alice 0x064EE4 / 0x065203).
//
// ON by default in Alice from DENSE_MIN particles in one call (par_nodense.txt / PXPAR_NODENSE=1: off; PXPAR_DENSEMIN=n); in City opt-in (par_dense.txt /
// PXPAR_DENSE=1) until it is timed there. Check mode (par_densecheck.txt / PXPAR_DENSECHECK=1) runs the split version, keeps the cell's particle bytes,
// restores them, runs the original helper and compares every byte.
//
// Measured 2026-12-17 (docs/ALICE_MADNESS_RETURNS_AUDIT.md, minisim/results/alice-ruin-dense-20261217): simulator hashes identical to serial on both
// cores at 3/8/16 threads, check mode 0 mismatches; Colossal Ruin fight, Exact, 8 threads: 57,632 game calls compared with no difference, 0.263 ms
// split vs 0.752 ms original on the same calls; five runs each: SPH pass wall 2.98 -> 2.13 ms, FL_DYN 731 -> 544 ms/s, fps 26.4 -> 32.0 (noisy),
// Collision and PU time looked higher in most split runs, but those runs had reached the fight's later phase (5 fluids stepping instead of 3): matched
// by phase (minisim/results/alice-ruin-dense-tune-20261217), a substep takes 14.5 -> 9.7 ms with 3 fluids and 20.4 -> 12.6 ms with 5, collision unchanged.
// Tried there and dropped: letting the SPH pool's idle workers (par_bl2_sph.c) take the chunks instead of threads of our own: 13.5 ms with 5 fluids.
// Also dropped (exact, but no faster): applying per particle group in parallel, after a barrier (9.85 vs 9.87 ms with 3 fluids) or while chunks are
// still computing (11.8 vs 9.4 ms: eight threads writing particles the others read). Applying each chunk in order as soon as it is done already
// overlaps the computing (minisim/results/alice-ruin-dense-apply-20261217, alice-ruin-dense-pipe-20261217).
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <intrin.h>
#include <xmmintrin.h>

#include "par_ctl.h"

extern void logf_(const char* fmt, ...);

#define DENSE_MIN   512             // particles in one helper call below which the original runs
#define MAXW        31
#define MAXCH       512             // chunks per call
#define BUF_BYTES   (4u << 20)      // record buffer per thread

typedef struct DP { float pos[3], density, vel[3], pad1, force[3], pad2[3], pressure, pad3; } DP;   // 64-byte particle
typedef struct DB { unsigned short x, y, z, count, first; } DB;                                         // 10-byte bucket, count 0xFFFF = empty
typedef void (__stdcall *own_fn)(const float* params, unsigned pass, DP* particles, DB* table, const unsigned short* order, unsigned slots);
typedef struct RecD { unsigned short i, j; float w; } RecD;              // i == j: marker, switches between own-pair and neighbour adds
typedef struct RecF { unsigned short i, j; float f[3]; } RecF;

static own_fn g_orig;
static float g_one, g_pscale, g_excl;
static int g_on, g_check, g_min = DENSE_MIN;
static double g_freq_us = 1.0;
static volatile LONG g_busy;

// ---- exact scalar SSE: each is one addss / subss / mulss / divss / sqrtss with these operands in this order (NaN payloads included)
static __forceinline float add_(float a, float b) { return _mm_cvtss_f32(_mm_add_ss(_mm_set_ss(a), _mm_set_ss(b))); }
static __forceinline float sub_(float a, float b) { return _mm_cvtss_f32(_mm_sub_ss(_mm_set_ss(a), _mm_set_ss(b))); }
static __forceinline float mul_(float a, float b) { return _mm_cvtss_f32(_mm_mul_ss(_mm_set_ss(a), _mm_set_ss(b))); }
static __forceinline float div_(float a, float b) { return _mm_cvtss_f32(_mm_div_ss(_mm_set_ss(a), _mm_set_ss(b))); }
static __forceinline float sqrt_(float a) { return _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(a))); }
static __forceinline int gt_(float a, float b) { return _mm_comigt_ss(_mm_set_ss(a), _mm_set_ss(b)); }   // comiss a,b ; ja
static __forceinline int skip_eq(float a, float b) { return _mm_comieq_ss(_mm_set_ss(a), _mm_set_ss(b)) && a == a; } // ucomiss/lahf/test 44h/jnp: ordered equal

// ---- the job
typedef struct Chunk { volatile LONG state; unsigned s0, s1; unsigned char* rec; unsigned n; } Chunk;    // state 0 open, 1 taken, 2 done, 3 overflow
typedef struct DJob {
    const float* p; unsigned pass; DP* P; const DB* T; const unsigned short* order; unsigned slots, mask;
    int kind;                                       // 0: own-block pairs (records, applied in order); 1: block pairs (par_bl2_pair_*: chunks write disjoint particles)
    DP* PB; const DB* TB; const unsigned short* orderB;
    Chunk ch[MAXCH]; volatile int nch;
    unsigned short cw; unsigned csr;
} DJob;
static DJob g_job;
// A job is claimed through two (generation << 32 | count) words, changed only by compare-exchange, so a thread still busy with one job can never
// take a chunk or a buffer slot of the next: g_claim's count is the next chunk (>= MAXCH: no open job), g_join's the next buffer slot (0 = caller).
static volatile LONGLONG g_claim = 0x7FFFFFFF, g_join;
static unsigned g_gen;
static unsigned char* volatile g_buf[MAXW + 1];
static unsigned g_used[MAXW + 1];  // bytes used in each slot's buffer this job (reset by the caller before a job; written only by the slot's thread)
static float* g_recip;              // 1 / density per particle (pass 1), 65,536 entries; caller only
static unsigned short* g_idx;       // the call's particle indices (check mode), 65,536 entries
static DP *g_save, *g_mine;         // check mode copies

typedef struct DWorker { HANDLE th, go; volatile LONG sleeping; } DWorker;
static DWorker g_w[MAXW]; static int g_nw; static volatile LONG g_ticket;

static LONGLONG g_calls_split, g_calls_orig, g_parts_split, g_overflow, g_check_calls, g_check_bad, g_recs, g_chunks, g_chunks_caller;
static volatile LONGLONG g_joins;
static double g_wall_us, g_check_orig_us, g_check_split_us;

static int find_slot(const DB* T, unsigned mask, unsigned short x, unsigned short y, unsigned short z)
{
    unsigned s = ((unsigned)x + 0x65u * y + 0x1EEFu * z) & mask;
    for (;;) {
        const DB* b = &T[s];
        if (b->count == 0xFFFF) return -1;
        if (b->x == x && b->y == y && b->z == z) return (int)s;
        s = (s + 1) & mask;
    }
}

// The 13 directed neighbour offsets (dx, dy, dz) in the order of the helper's pointer array [esp+0xC8..0xF8].
static const signed char g_off[13][3] = {
    {-1,-1,-1}, {0,-1,-1}, {1,-1,-1}, {-1,0,-1}, {0,0,-1}, {1,0,-1},
    {-1,1,-1}, {0,1,-1}, {1,1,-1}, {1,0,0}, {-1,1,0}, {0,1,0}, {1,1,0}
};

// One pair (a = this bucket's particle, b = its partner). own: the own-pair loop (r2 = (x2 + z2) + y2), else the neighbour loop ((z2 + y2) + x2).
// Returns 0 if the pair adds nothing. p[] = the fluid parameters as floats (p[7] = +0x1C, ...).
static __forceinline int pair_density(const float* p, const DP* a, const DP* b, int own, float* w)
{
    float dx = sub_(a->pos[0], b->pos[0]), dy = sub_(a->pos[1], b->pos[1]), dz = sub_(a->pos[2], b->pos[2]);
    float x2 = mul_(dx, dx), y2 = mul_(dy, dy), z2 = mul_(dz, dz);
    float r2 = own ? add_(add_(x2, z2), y2) : add_(add_(z2, y2), x2);
    if (!gt_(p[7], r2)) return 0;
    float t = sub_(p[9], mul_(p[16], r2));
    *w = mul_(mul_(mul_(p[10], t), t), t);
    return 1;
}

static __forceinline int pair_force(const float* p, const DP* a, const DP* b, int own, float f[3])
{
    float dx = sub_(a->pos[0], b->pos[0]), dy = sub_(a->pos[1], b->pos[1]), dz = sub_(a->pos[2], b->pos[2]);
    float x2 = mul_(dx, dx), y2 = mul_(dy, dy), z2 = mul_(dz, dz);
    float r2 = own ? add_(add_(x2, z2), y2) : add_(add_(z2, y2), x2);
    if (!gt_(p[7], r2)) return 0;
    float s = mul_(p[16], r2);
    if (skip_eq(s, g_excl)) return 0;
    float r = sqrt_(s);
    float c3 = mul_(p[8], g_pscale);
    float visc = mul_(sub_(p[8], r), p[12]);
    float pr = add_(sub_(mul_(div_(g_one, r), p[9]), c3), r);
    pr = mul_(mul_(pr, add_(b->pressure, a->pressure)), p[11]);
    float p15 = p[15];
    f[0] = add_(mul_(mul_(sub_(b->vel[0], a->vel[0]), p15), visc), mul_(mul_(pr, dx), p15));
    f[1] = add_(mul_(mul_(sub_(b->vel[1], a->vel[1]), p15), visc), mul_(mul_(dy, pr), p15));
    f[2] = add_(mul_(mul_(sub_(b->vel[2], a->vel[2]), p15), visc), mul_(mul_(dz, pr), p15));
    return 1;
}

static __forceinline void apply_d(DP* P, unsigned i, unsigned j, float w, int own)
{
    if (own) { P[i].density = add_(P[i].density, w); P[j].density = add_(P[j].density, w); }
    else     { P[i].density = add_(w, P[i].density); P[j].density = add_(w, P[j].density); }
}
static __forceinline void apply_f(DP* P, const float* rc, unsigned i, unsigned j, const float f[3], int own)
{
    float rb = rc[j], ra = rc[i];
    P[i].force[1] = add_(mul_(f[1], rb), P[i].force[1]);
    P[i].force[2] = add_(mul_(f[2], rb), P[i].force[2]);
    P[i].force[0] = own ? add_(P[i].force[0], mul_(f[0], rb)) : add_(mul_(f[0], rb), P[i].force[0]);
    P[j].force[0] = sub_(P[j].force[0], mul_(ra, f[0]));
    P[j].force[1] = sub_(P[j].force[1], mul_(f[1], ra));
    P[j].force[2] = sub_(P[j].force[2], mul_(f[2], ra));
}

// Visits the pairs of slots [s0, s1) in the helper's order. direct: apply at once (the calling thread, in turn); else record into buf (0 on overflow).
static int run_slots(const DJob* j, unsigned s0, unsigned s1, int direct, unsigned char* buf, unsigned cap, unsigned* nrec)
{
    const float* p = j->p; DP* P = j->P; const DB* T = j->T; const unsigned short* order = j->order; const float* rc = g_recip;
    unsigned n = 0; const int force = j->pass != 0; int mode = 1; float f[3], w;
    RecD* rd = (RecD*)buf; RecF* rf = (RecF*)buf;
#define EMIT(I, J, OWN) do { \
        unsigned i_ = (I), j_ = (J); \
        if (force) { if (pair_force(p, &P[i_], &P[j_], OWN, f)) { \
            if (direct) apply_f(P, rc, i_, j_, f, OWN); \
            else { if (mode != (OWN)) { if (n >= cap) return 0; rf[n].i = rf[n].j = 0; ++n; mode = (OWN); } \
                   if (n >= cap) return 0; rf[n].i = (unsigned short)i_; rf[n].j = (unsigned short)j_; rf[n].f[0] = f[0]; rf[n].f[1] = f[1]; rf[n].f[2] = f[2]; ++n; } } } \
        else { if (pair_density(p, &P[i_], &P[j_], OWN, &w)) { \
            if (direct) apply_d(P, i_, j_, w, OWN); \
            else { if (mode != (OWN)) { if (n >= cap) return 0; rd[n].i = rd[n].j = 0; ++n; mode = (OWN); } \
                   if (n >= cap) return 0; rd[n].i = (unsigned short)i_; rd[n].j = (unsigned short)j_; rd[n].w = w; ++n; } } } \
    } while (0)
    for (unsigned s = s0; s < s1; ++s) {
        const DB* b = &T[s];
        if (b->count == 0xFFFF) continue;
        unsigned cnt = b->count; const unsigned short* ord = order + b->first;
        const DB* nb[13];
        for (int k = 0; k < 13; ++k) {
            int q = find_slot(T, j->mask, (unsigned short)(b->x + g_off[k][0]), (unsigned short)(b->y + g_off[k][1]), (unsigned short)(b->z + g_off[k][2]));
            nb[k] = q < 0 ? NULL : &T[q];
        }
        if (cnt > 1)
            for (unsigned a = 0; a + 1 < cnt; ++a) { unsigned ia = ord[a]; for (unsigned c = a + 1; c < cnt; ++c) EMIT(ia, ord[c], 1); }
        if (!cnt) continue;
        for (int k = 0; k < 13; ++k) {
            if (!nb[k] || !nb[k]->count) continue;
            unsigned m = nb[k]->count; const unsigned short* ord2 = order + nb[k]->first;
            for (unsigned a = 0; a < cnt; ++a) { unsigned ia = ord[a]; for (unsigned c = 0; c < m; ++c) EMIT(ia, ord2[c], 0); }
        }
    }
#undef EMIT
    *nrec = n;
    return 1;
}

static unsigned apply_chunk(const DJob* j, const Chunk* c)
{
    DP* P = j->P; int mode = 1; unsigned pairs = 0;
    if (j->pass) {
        const RecF* r = (const RecF*)c->rec; const float* rc = g_recip;
        for (unsigned k = 0; k < c->n; ++k) { if (r[k].i == r[k].j) { mode ^= 1; continue; } apply_f(P, rc, r[k].i, r[k].j, r[k].f, mode); ++pairs; }
    } else {
        const RecD* r = (const RecD*)c->rec;
        for (unsigned k = 0; k < c->n; ++k) { if (r[k].i == r[k].j) { mode ^= 1; continue; } apply_d(P, r[k].i, r[k].j, r[k].w, mode); ++pairs; }
    }
    return pairs;
}

static __forceinline LONGLONG read64(volatile LONGLONG* v) { return _InterlockedCompareExchange64(v, 0, 0); }
static void set64(volatile LONGLONG* v, LONGLONG x) { LONGLONG o = read64(v); for (;;) { LONGLONG r = _InterlockedCompareExchange64(v, x, o); if (r == o) return; o = r; } }

static void pair_chunk(const DJob* j, const Chunk* ch, int tid);
static DB* mask_table(int slot);

// Takes open chunks of job generation gen and computes them into slot tid's buffer. Returns the number computed: when none is left, or, for the
// calling thread (stop_at >= 0), as soon as chunk stop_at has been taken by anyone (so it can go back to applying in order).
static int take_chunks(DJob* j, unsigned gen, int tid, int stop_at)
{
    const unsigned rs = j->pass ? sizeof(RecF) : sizeof(RecD);
    int done = 0;
    for (;;) {
        if (stop_at >= 0 && j->ch[stop_at].state != 0) return done;
        LONGLONG v = read64(&g_claim); LONG c;
        for (;;) {                                                          // nch is this generation's while the compare-exchange succeeds
            if ((unsigned)(v >> 32) != gen) return done;
            c = (LONG)v; if (c >= j->nch) return done;
            LONGLONG r = _InterlockedCompareExchange64(&g_claim, v + 1, v);
            if (r == v) break;
            v = r;
        }
        Chunk* ch = &j->ch[c];
        _InterlockedExchange(&ch->state, 1);
        if (tid) { unsigned short cw = j->cw; __asm { fldcw cw } _mm_setcsr(j->csr); }
        if (j->kind) { pair_chunk(j, ch, tid); ch->n = 0; _InterlockedExchange(&ch->state, 2); ++done; continue; }
        unsigned used = g_used[tid], cap = (BUF_BYTES - used) / rs, n = 0;
        ch->rec = g_buf[tid] + used;
        if (run_slots(j, ch->s0, ch->s1, 0, ch->rec, cap, &n)) { ch->n = n; g_used[tid] = used + n * rs; _InterlockedExchange(&ch->state, 2); }
        else _InterlockedExchange(&ch->state, 3);
        ++done;
    }
}

static unsigned char* slot_buf(int slot)
{
    unsigned char* b = g_buf[slot];
    if (b) return b;
    b = (unsigned char*)VirtualAlloc(NULL, BUF_BYTES, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!b) return NULL;
    unsigned char* had = (unsigned char*)_InterlockedCompareExchangePointer((void* volatile*)&g_buf[slot], b, NULL);
    if (had) { VirtualFree(b, 0, MEM_RELEASE); return had; }
    return b;
}

// Joins the open job, if any, with a buffer slot of its own and computes chunks until none is left. Restores the thread's FPU state.
static int help_job(void)
{
    if (((volatile LONG*)&g_claim)[0] >= MAXCH) return 0;                 // low word only: no open job (a torn read is caught below)
    LONGLONG v = read64(&g_claim);
    if ((LONG)v >= MAXCH) return 0;
    unsigned gen = (unsigned)(v >> 32);
    LONGLONG s = read64(&g_join); int slot;
    for (;;) {
        if ((unsigned)(s >> 32) != gen || (LONG)s > MAXW) return 0;
        LONGLONG r = _InterlockedCompareExchange64(&g_join, s + 1, s);
        if (r == s) { slot = (int)(LONG)s; break; }
        s = r;
    }
    if (!slot_buf(slot)) return 0;
    if (g_job.kind && !mask_table(slot)) return 0;                          // a block-pair job (the generation check above keeps g_job this job's)
    unsigned short cw0; __asm { fnstcw cw0 } unsigned csr0 = _mm_getcsr();
    int n = take_chunks(&g_job, gen, slot, -1);
    __asm { fldcw cw0 } _mm_setcsr(csr0);
    if (n) { LONGLONG o = read64(&g_joins); while (_InterlockedCompareExchange64(&g_joins, o + 1, o) != o) o = read64(&g_joins); }
    return n;
}

static DWORD WINAPI dworker_main(LPVOID arg)
{
    DWorker* w = (DWorker*)arg; LONG seen = 0;
    for (;;) {
        LARGE_INTEGER t0, t1; QueryPerformanceCounter(&t0);
        while (g_ticket == seen) {                                          // spin a little after a job (the passes come in quick succession), then sleep
            _mm_pause(); QueryPerformanceCounter(&t1);
            if ((double)(t1.QuadPart - t0.QuadPart) / g_freq_us > 200.0) {
                w->sleeping = 1; MemoryBarrier();
                if (g_ticket == seen) WaitForSingleObject(w->go, INFINITE);
                w->sleeping = 0; QueryPerformanceCounter(&t0);
            }
        }
        seen = g_ticket;
        help_job();
    }
}

static int ensure_pool(int helpers)                                         // returns the usable helper count
{
    if (helpers > MAXW) helpers = MAXW;
    while (g_nw < helpers) {
        int t = g_nw + 1;
        DWorker* w = &g_w[g_nw]; w->go = CreateEventA(NULL, FALSE, FALSE, NULL); w->sleeping = 0;
        w->th = CreateThread(NULL, 64 * 1024, dworker_main, w, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
        if (!w->th) { CloseHandle(w->go); break; }
        ++g_nw;
    }
    return helpers < g_nw ? helpers : g_nw;
}

static void run_split(DJob* j, int threads, unsigned* npairs)
{
    *npairs = 0;
    if (!slot_buf(0)) { g_orig(j->p, j->pass, j->P, (DB*)j->T, j->order, j->slots); return; }
    int helpers = threads - 1; if (helpers > MAXW) helpers = MAXW;
    int nch = (helpers + 1) * 8; if (nch > MAXCH) nch = MAXCH; if ((unsigned)nch > j->slots) nch = (int)j->slots;
    j->nch = nch;
    for (int c = 0; c < nch; ++c) { j->ch[c].state = 0; j->ch[c].s0 = (unsigned)((unsigned long long)j->slots * c / nch); j->ch[c].s1 = (unsigned)((unsigned long long)j->slots * (c + 1) / nch); j->ch[c].n = 0; }
    for (int t = 0; t <= MAXW; ++t) g_used[t] = 0;                          // the previous job is complete: no thread still writes these
    { unsigned short cw; __asm { fnstcw cw } j->cw = cw; j->csr = _mm_getcsr(); }
    unsigned gen = ++g_gen;
    set64(&g_join, ((LONGLONG)gen << 32) | 1);            // slot 0 is the caller's
    set64(&g_claim, (LONGLONG)gen << 32);                 // open: chunk 0 of generation gen
    {
        int own = ensure_pool(helpers);
        _InterlockedIncrement(&g_ticket);
        for (int k = 0; k < own; ++k) if (g_w[k].sleeping) SetEvent(g_w[k].go);
    }
    if (j->pass) {                                                          // 1 / density of every particle of the call (the original divides per pair: same value)
        for (unsigned s = 0; s < j->slots; ++s) {
            const DB* b = &j->T[s]; if (b->count == 0xFFFF) continue;
            for (unsigned k = 0; k < b->count; ++k) { unsigned i = j->order[b->first + k]; g_recip[i] = div_(g_one, j->P[i].density); }
        }
    }
    unsigned pairs = 0;
    for (int c = 0; c < nch; ++c) {                                         // apply in slot order; compute open chunks while waiting
        Chunk* ch = &j->ch[c];
        while (ch->state < 2) { if (ch->state == 0) g_chunks_caller += take_chunks(j, gen, 0, c); else _mm_pause(); }
        if (ch->state == 2) pairs += apply_chunk(j, ch);
        else { unsigned dummy; run_slots(j, ch->s0, ch->s1, 1, NULL, 0, &dummy); g_overflow++; }   // buffer was full: compute and apply now, in turn
    }
    set64(&g_claim, ((LONGLONG)gen << 32) | 0x7FFFFFFF);  // closed (every chunk was taken and is done)
    g_chunks += nch;
    *npairs = pairs;
}

static void __stdcall dense_own(const float* params, unsigned pass, DP* P, DB* T, const unsigned short* order, unsigned slots)
{
    ParCtl* cc = g_ctl;
    if (!cc->enabled || cc->threads < 2 || pass > 1 || !slots || (slots & (slots - 1)) || slots > 0x10000 || _InterlockedCompareExchange(&g_busy, 1, 0) != 0) {
        g_calls_orig++; g_orig(params, pass, P, T, order, slots); return;
    }
    unsigned total = 0;
    for (unsigned s = 0; s < slots; ++s) if (T[s].count != 0xFFFF) total += T[s].count;
    if ((int)total < g_min || total > 0xFFFF) { g_busy = 0; g_calls_orig++; g_orig(params, pass, P, T, order, slots); return; }
    DJob* j = &g_job; j->p = params; j->pass = pass; j->P = P; j->T = T; j->order = order; j->slots = slots; j->mask = slots - 1;
    int threads = cc->threads; if (threads > MAXW + 1) threads = MAXW + 1;
    unsigned npairs = 0;
    LARGE_INTEGER a, b; QueryPerformanceCounter(&a);
    if (g_check) {                                                          // only this call's particles: other SPH calls may write others meanwhile
        unsigned n = 0;
        for (unsigned s = 0; s < slots; ++s) { const DB* bk = &T[s]; if (bk->count == 0xFFFF) continue; for (unsigned k = 0; k < bk->count; ++k) g_idx[n++] = order[bk->first + k]; }
        for (unsigned k = 0; k < n; ++k) g_save[k] = P[g_idx[k]];
        LARGE_INTEGER c0, c1; QueryPerformanceCounter(&c0); run_split(j, threads, &npairs); QueryPerformanceCounter(&c1);
        g_check_split_us += (double)(c1.QuadPart - c0.QuadPart) / g_freq_us;
        for (unsigned k = 0; k < n; ++k) { g_mine[k] = P[g_idx[k]]; P[g_idx[k]] = g_save[k]; }
        LARGE_INTEGER d0, d1; QueryPerformanceCounter(&d0); g_orig(params, pass, P, T, order, slots); QueryPerformanceCounter(&d1);
        g_check_orig_us += (double)(d1.QuadPart - d0.QuadPart) / g_freq_us;
        unsigned bad = 0, first = 0, firstk = 0;
        for (unsigned k = 0; k < n; ++k) if (memcmp(&g_mine[k], &P[g_idx[k]], sizeof(DP))) { if (!bad++) { first = g_idx[k]; firstk = k; } }
        if (bad && ++g_check_bad <= 20) {
            const DP *m = &g_mine[firstk], *o = &P[first];
            logf_("par/dense: CHECK MISMATCH in a pass-%u call of %u particles (%u slots): %u particles differ, first %u: density %.9g/%.9g force %.9g,%.9g,%.9g / %.9g,%.9g,%.9g",
                  pass, total, slots, bad, first, m->density, o->density, m->force[0], m->force[1], m->force[2], o->force[0], o->force[1], o->force[2]);
        }
        if (++g_check_calls % 200 == 0) logf_("par/dense: check mode: %lld calls compared, %lld mismatches; original %.3f ms, split %.3f ms per call", g_check_calls, g_check_bad,
                                               g_check_orig_us / g_check_calls / 1000.0, g_check_split_us / g_check_calls / 1000.0);
    } else run_split(j, threads, &npairs);
    QueryPerformanceCounter(&b);
    double us = (double)(b.QuadPart - a.QuadPart) / g_freq_us;
    if (!g_calls_split) logf_("par/dense: first split call: pass %u, %u particles, %u slots, %d threads, %u pairs, %.3f ms", pass, total, slots, threads, npairs, us / 1000.0);
    g_calls_split++; g_parts_split += total; g_wall_us += us; g_recs += npairs;
    g_busy = 0;
}

void par_bl2_dense_install(unsigned char* base, int game)
{
    unsigned site, helper;
    if (game == PC_GAME_ALICE) { site = 0x065DBB; helper = 0x064580; }
    else if (game == PC_GAME_ARKHAM_CITY) { site = 0x065DBB + 0x43720; helper = 0x064580 + 0x43720; }
    else return;
    char p[MAX_PATH * 2], e[16];
    snprintf(p, sizeof p, "%spar_nodense.txt", g_ctl->dir);
    if (GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES || (GetEnvironmentVariableA("PXPAR_NODENSE", e, sizeof e) && e[0] == '1')) { logf_("par/dense: off (par_nodense.txt / PXPAR_NODENSE)"); return; }
    snprintf(p, sizeof p, "%spar_densecheck.txt", g_ctl->dir);
    g_check = GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES || (GetEnvironmentVariableA("PXPAR_DENSECHECK", e, sizeof e) && e[0] == '1');
    if (game == PC_GAME_ARKHAM_CITY && !g_check) {                          // exact on City's core in the simulator, but not yet timed in City: opt-in there
        snprintf(p, sizeof p, "%spar_dense.txt", g_ctl->dir);
        if (GetFileAttributesA(p) == INVALID_FILE_ATTRIBUTES && !(GetEnvironmentVariableA("PXPAR_DENSE", e, sizeof e) && e[0] == '1')) return;
    }
    if (GetEnvironmentVariableA("PXPAR_DENSEMIN", e, sizeof e)) { int v = atoi(e); if (v >= 2 && v <= 65535) g_min = v; }
    unsigned char* s = base + site; unsigned char* h = base + helper;
    // the call, the helper's prologue and return, and the instructions whose operands are the three constants (ucomiss +0x9B1, movss +0x9DB, mulss +0x9FD)
    static const unsigned char sig_head[] = { 0x81, 0xEC, 0x04, 0x01, 0x00, 0x00, 0x53, 0x55, 0x8B, 0xAC, 0x24, 0x1C, 0x01, 0x00, 0x00 };
    if (s[0] != 0xE8 || s + 5 + *(int*)(s + 1) != h || memcmp(h, sig_head, sizeof sig_head) ||
        memcmp(h + 0x9B1, "\x0F\x2E\x0D", 3) || memcmp(h + 0x9DB, "\xF3\x0F\x10\x3D", 4) || memcmp(h + 0x9FD, "\xF3\x0F\x59\x1D", 4) ||
        memcmp(h + 0xEAE, "\xC2\x18\x00", 3)) {
        logf_("par/dense: own-block helper or its call does not match - not installed"); return;
    }
    g_excl = **(float**)(h + 0x9B4); g_one = **(float**)(h + 0x9DF); g_pscale = **(float**)(h + 0xA01);
    if (g_one != 1.0f) { logf_("par/dense: unexpected constant (one = %g) - not installed", g_one); return; }
    g_recip = (float*)VirtualAlloc(NULL, 65536 * sizeof(float), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (g_check) {
        g_idx = (unsigned short*)VirtualAlloc(NULL, 65536 * sizeof(unsigned short), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        g_save = (DP*)VirtualAlloc(NULL, 65536 * sizeof(DP), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        g_mine = (DP*)VirtualAlloc(NULL, 65536 * sizeof(DP), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!g_idx || !g_save || !g_mine) g_check = 0;
    }
    if (!g_recip) return;
    LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_freq_us = (double)f.QuadPart / 1e6;
    g_orig = (own_fn)h;
    DWORD old;
    if (!VirtualProtect(s, 5, PAGE_EXECUTE_READWRITE, &old)) { logf_("par/dense: cannot patch the call site - not installed"); return; }
    *(int*)(s + 1) = (int)((unsigned char*)dense_own - (s + 5));
    VirtualProtect(s, 5, old, &old); FlushInstructionCache(GetCurrentProcess(), s, 5);
    g_on = 1;
    logf_("par/dense: dense-cell SPH pairs split (core+0x%X -> 0x%X, from %d particles; constants one %g, pressure scale %.9g, excluded %.9g)%s", site, helper, g_min, g_one, g_pscale, g_excl,
          g_check ? "; CHECK MODE: every split call compared with the original" : "");
}

static void pair_report(void);
void par_bl2_dense_report(void)
{
    pair_report();
    if (!g_on) return;
    logf_("par/dense: %lld split calls (avg %.0f particles, %.0f pairs, %.3f ms each), %lld original, %lld overflowed chunks; %.0f%% of chunks by the caller, %.1f helper joins per call, %d helper threads", g_calls_split,
          g_calls_split ? (double)g_parts_split / g_calls_split : 0.0, g_calls_split ? (double)g_recs / g_calls_split : 0.0, g_calls_split ? g_wall_us / g_calls_split / 1000.0 : 0.0, g_calls_orig, g_overflow,
          g_chunks ? 100.0 * g_chunks_caller / g_chunks : 0.0, g_calls_split ? (double)g_joins / g_calls_split : 0.0, g_nw);
    if (g_check) logf_("par/dense: check mode: %lld calls compared, %lld mismatches; same calls: original %.3f ms, split %.3f ms each", g_check_calls, g_check_bad,
                       g_check_calls ? g_check_orig_us / g_check_calls / 1000.0 : 0.0, g_check_calls ? g_check_split_us / g_check_calls / 1000.0 : 0.0);
}

// ---- The block-pair helper (Alice 0x063190), called at 0x066253 from the SPH cell function's blocked path: a block of the cell (table A, in ecx;
// particles A) against a block of a big neighbour cell (table B, particles B). For each bucket of A in slot order it finds the 27 buckets of B
// around it, then for each of them, each particle a of the bucket and each particle b of B's bucket, it computes the pair and adds it to a
// (density: +w; force: F / rho_b). With its last argument 0, as at this call site, it writes nothing else: B's particles are only read, and
// each particle of A is written only while its own bucket is visited. So buckets can run on several threads in any order and every particle
// still gets the same additions in the same order: bit-identical. Each chunk runs the core's own helper on a copy of table A in which only the
// chunk's buckets are used (count 0xFFFF elsewhere: the helper skips them), so the arithmetic is the core's. The other call site (0x065E2B,
// two blocks of one cell) passes 1 and also writes B: left alone. OFF BY DEFAULT (opt in: par_pair.txt / PXPAR_PAIR=1; PXPAR_PAIRMIN=n particles
// of A; PXPAR_PAIRCH=n chunks per thread); check mode par_paircheck.txt / PXPAR_PAIRCHECK=1.
// Measured 2026-12-18 on the recorded Colossal Ruin fight (minisim/results/alice-ruin-pair-20261218, docs/ALICE_MADNESS_RETURNS_AUDIT.md): exact
// (97,543 calls compared, 0 mismatches; every run the stock rows hash) but slower: of ~990,000 calls only ~97,000 reach 256 particles of A (avg
// 570, none 1,024), 0.031 ms each in the original and 0.023 split, and the hook's own cost on every call (counting A's particles) outweighs that:
// 3-fluid step 10.71-10.74 ms without the hook, 11.24-11.34 with it, 11.16-11.21 with it but no call split.
#define PAIR_MIN    256
#define PAIR_SITE   0x066253
#define PAIR_FN     0x063190
#define PAIR_MAXSLOTS 65536
static void* g_pfn;
static int g_pon, g_pcheck, g_pmin = PAIR_MIN, g_pch = 2;
static DB* volatile g_mt[MAXW + 1];                                         // per slot: a table A with every bucket empty but the chunk's
static LONGLONG g_pcalls, g_porig, g_pparts, g_pcheck_calls, g_pcheck_bad, g_pchunks, g_pchunks_caller;
static double g_pwall_us, g_pcheck_orig_us, g_pcheck_split_us;
static DP *g_psave, *g_pmine; static unsigned short* g_pidx;

static void call_pair(void* fn, const float* params, unsigned pass, DP* PA, DP* PB, const DB* TB, const unsigned short* oa, const unsigned short* ob, unsigned slots, const DB* TA)
{
    __asm {
        push 0
        push slots
        push ob
        push oa
        push TB
        push PB
        push PA
        push pass
        push params
        mov ecx, TA
        call fn
    }
}

static DB* mask_table(int slot)
{
    DB* t = g_mt[slot];
    if (t) return t;
    t = (DB*)VirtualAlloc(NULL, PAIR_MAXSLOTS * sizeof(DB), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!t) return NULL;
    memset(t, 0xFF, PAIR_MAXSLOTS * sizeof(DB));
    DB* had = (DB*)_InterlockedCompareExchangePointer((void* volatile*)&g_mt[slot], t, NULL);
    if (had) { VirtualFree(t, 0, MEM_RELEASE); return had; }
    return t;
}

static void pair_chunk(const DJob* j, const Chunk* ch, int tid)
{
    DB* t = g_mt[tid];                                                      // made before the thread took a chunk (help_job, pair_hook)
    memcpy(t + ch->s0, j->T + ch->s0, (ch->s1 - ch->s0) * sizeof(DB));
    call_pair(g_pfn, j->p, j->pass, j->P, j->PB, j->TB, j->order, j->orderB, j->slots, t);
    for (unsigned s = ch->s0; s < ch->s1; ++s) t[s].count = 0xFFFF;
}

static void run_pair(DJob* j, int threads, unsigned total)
{
    int helpers = threads - 1; if (helpers > MAXW) helpers = MAXW;
    int nch = (helpers + 1) * g_pch; if (nch > MAXCH) nch = MAXCH;
    unsigned want = (total + nch - 1) / nch, acc = 0, s0 = 0; int c = 0;   // chunks of about equal particle counts
    for (unsigned s = 0; s < j->slots && c < nch - 1; ++s) {
        if (j->T[s].count != 0xFFFF) acc += j->T[s].count;
        if (acc >= want) { j->ch[c].state = 0; j->ch[c].s0 = s0; j->ch[c].s1 = s + 1; j->ch[c].n = 0; ++c; s0 = s + 1; acc = 0; }
    }
    j->ch[c].state = 0; j->ch[c].s0 = s0; j->ch[c].s1 = j->slots; j->ch[c].n = 0; ++c;
    nch = c; j->nch = nch;
    { unsigned short cw; __asm { fnstcw cw } j->cw = cw; j->csr = _mm_getcsr(); }
    unsigned gen = ++g_gen;
    set64(&g_join, ((LONGLONG)gen << 32) | 1);
    set64(&g_claim, (LONGLONG)gen << 32);
    {
        int own = ensure_pool(helpers);
        _InterlockedIncrement(&g_ticket);
        for (int k = 0; k < own; ++k) if (g_w[k].sleeping) SetEvent(g_w[k].go);
    }
    for (int k = 0; k < nch; ++k) {                                         // the caller computes open chunks too, then waits for every one
        Chunk* ch = &j->ch[k];
        while (ch->state < 2) { if (ch->state == 0) g_pchunks_caller += take_chunks(j, gen, 0, k); else _mm_pause(); }
    }
    set64(&g_claim, ((LONGLONG)gen << 32) | 0x7FFFFFFF);
    g_pchunks += nch;
}

static void __stdcall pair_hook(const DB* TA, const float* params, unsigned pass, DP* PA, DP* PB, const DB* TB, const unsigned short* oa, const unsigned short* ob, unsigned slots, unsigned flag)
{
    ParCtl* cc = g_ctl;
    if (flag || !cc->enabled || cc->threads < 2 || pass > 1 || !slots || (slots & (slots - 1)) || slots > PAIR_MAXSLOTS || !mask_table(0) ||
        _InterlockedCompareExchange(&g_busy, 1, 0) != 0) {
        g_porig++; call_pair(g_pfn, params, pass, PA, PB, TB, oa, ob, slots, TA); return;
    }
    unsigned total = 0;
    for (unsigned s = 0; s < slots; ++s) if (TA[s].count != 0xFFFF) total += TA[s].count;
    if ((int)total < g_pmin) { g_busy = 0; g_porig++; call_pair(g_pfn, params, pass, PA, PB, TB, oa, ob, slots, TA); return; }
    DJob* j = &g_job; j->kind = 1; j->p = params; j->pass = pass; j->P = PA; j->T = TA; j->order = oa; j->slots = slots; j->mask = slots - 1;
    j->PB = PB; j->TB = TB; j->orderB = ob;
    int threads = cc->threads; if (threads > MAXW + 1) threads = MAXW + 1;
    LARGE_INTEGER a, b; QueryPerformanceCounter(&a);
    if (g_pcheck && total <= 65536) {                                       // A's particles before, after the split, restored, after the original
        unsigned n = 0;
        for (unsigned s = 0; s < slots; ++s) { const DB* bk = &TA[s]; if (bk->count == 0xFFFF) continue; for (unsigned k = 0; k < bk->count; ++k) g_pidx[n++] = oa[bk->first + k]; }
        for (unsigned k = 0; k < n; ++k) g_psave[k] = PA[g_pidx[k]];
        LARGE_INTEGER c0, c1; QueryPerformanceCounter(&c0); run_pair(j, threads, total); QueryPerformanceCounter(&c1);
        g_pcheck_split_us += (double)(c1.QuadPart - c0.QuadPart) / g_freq_us;
        for (unsigned k = 0; k < n; ++k) { g_pmine[k] = PA[g_pidx[k]]; PA[g_pidx[k]] = g_psave[k]; }
        LARGE_INTEGER d0, d1; QueryPerformanceCounter(&d0); call_pair(g_pfn, params, pass, PA, PB, TB, oa, ob, slots, TA); QueryPerformanceCounter(&d1);
        g_pcheck_orig_us += (double)(d1.QuadPart - d0.QuadPart) / g_freq_us;
        unsigned bad = 0, first = 0;
        for (unsigned k = 0; k < n; ++k) if (memcmp(&g_pmine[k], &PA[g_pidx[k]], sizeof(DP))) { if (!bad++) first = g_pidx[k]; }
        if (bad && ++g_pcheck_bad <= 20) logf_("par/pair: CHECK MISMATCH in a pass-%u call of %u particles (%u slots): %u particles differ, first %u", pass, total, slots, bad, first);
        ++g_pcheck_calls;
    } else run_pair(j, threads, total);
    j->kind = 0;
    QueryPerformanceCounter(&b);
    double us = (double)(b.QuadPart - a.QuadPart) / g_freq_us;
    if (!g_pcalls) logf_("par/pair: first split call: pass %u, %u particles of A, %u slots, %d threads, %.3f ms", pass, total, slots, threads, us / 1000.0);
    g_pcalls++; g_pparts += total; g_pwall_us += us;
    g_busy = 0;
}

static __declspec(naked) void pair_thunk(void)                             // ecx = table A, 9 stack arguments: pair_hook gets ecx as a 10th, first one
{
    __asm {
        pop eax
        push ecx
        push eax
        jmp pair_hook
    }
}

void par_bl2_pair_install(unsigned char* base, int game)
{
    if (game != PC_GAME_ALICE) return;
    char p[MAX_PATH * 2], e[16];
    snprintf(p, sizeof p, "%spar_paircheck.txt", g_ctl->dir);
    g_pcheck = GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES || (GetEnvironmentVariableA("PXPAR_PAIRCHECK", e, sizeof e) && e[0] == '1');
    snprintf(p, sizeof p, "%spar_pair.txt", g_ctl->dir);
    if (!g_pcheck && GetFileAttributesA(p) == INVALID_FILE_ATTRIBUTES && !(GetEnvironmentVariableA("PXPAR_PAIR", e, sizeof e) && e[0] == '1')) return;   // opt-in: slower in the Ruin replay
    if (GetEnvironmentVariableA("PXPAR_PAIRMIN", e, sizeof e)) { int v = atoi(e); if (v >= 1 && v <= 65535) g_pmin = v; }
    if (GetEnvironmentVariableA("PXPAR_PAIRCH", e, sizeof e)) { int v = atoi(e); if (v >= 1 && v <= 16) g_pch = v; }
    unsigned char* s = base + PAIR_SITE; unsigned char* h = base + PAIR_FN;
    // the call (its last argument pushed as 0), the helper's prologue, its return (ret 0x24) and the call of the square root
    static const unsigned char sig_head[] = { 0x81, 0xEC, 0x90, 0x01, 0x00, 0x00, 0x8B, 0x84, 0x24, 0xB0, 0x01, 0x00, 0x00, 0x53, 0x55 };
    if (s[0] != 0xE8 || s + 5 + *(int*)(s + 1) != h || memcmp(base + 0x066236, "\x6A\x00", 2) || memcmp(h, sig_head, sizeof sig_head) ||
        memcmp(h + 0x13E5, "\xC2\x24\x00", 3) || memcmp(base + 0x0643AB, "\xE8", 1)) {
        logf_("par/pair: block-pair helper or its call does not match - not installed"); return;
    }
    if (g_pcheck) {
        g_pidx = (unsigned short*)VirtualAlloc(NULL, 65536 * sizeof(unsigned short), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        g_psave = (DP*)VirtualAlloc(NULL, 65536 * sizeof(DP), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        g_pmine = (DP*)VirtualAlloc(NULL, 65536 * sizeof(DP), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!g_pidx || !g_psave || !g_pmine) g_pcheck = 0;
    }
    LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_freq_us = (double)f.QuadPart / 1e6;
    g_pfn = h;
    DWORD old;
    if (!VirtualProtect(s, 5, PAGE_EXECUTE_READWRITE, &old)) { logf_("par/pair: cannot patch the call site - not installed"); return; }
    *(int*)(s + 1) = (int)((unsigned char*)pair_thunk - (s + 5));
    VirtualProtect(s, 5, old, &old); FlushInstructionCache(GetCurrentProcess(), s, 5);
    g_pon = 1;
    logf_("par/pair: block pairs split by bucket (core+0x%X -> 0x%X, from %d particles of A, %d chunks per thread)%s", PAIR_SITE, PAIR_FN, g_pmin, g_pch,
          g_pcheck ? "; CHECK MODE: every split call compared with the original" : "");
}

static void pair_report(void)
{
    if (!g_pon) return;
    logf_("par/pair: %lld split calls (avg %.0f particles of A, %.3f ms each), %lld original; %.0f%% of chunks by the caller", g_pcalls,
          g_pcalls ? (double)g_pparts / g_pcalls : 0.0, g_pcalls ? g_pwall_us / g_pcalls / 1000.0 : 0.0, g_porig, g_pchunks ? 100.0 * g_pchunks_caller / g_pchunks : 0.0);
    if (g_pcheck) logf_("par/pair: check mode: %lld calls compared, %lld mismatches; same calls: original %.3f ms, split %.3f ms each", g_pcheck_calls, g_pcheck_bad,
                        g_pcheck_calls ? g_pcheck_orig_us / g_pcheck_calls / 1000.0 : 0.0, g_pcheck_calls ? g_pcheck_split_us / g_pcheck_calls / 1000.0 : 0.0);
}
