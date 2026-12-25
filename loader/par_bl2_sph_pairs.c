// par_bl2_sph_pairs.c - faster pair loops of one cell of the SPH fluids (smoke, liquids) of the PhysX cores of Borderlands 2, The Bureau and Arkham City (see par_bl2_sph.c).
//
// The original (0A8E00 in Arkham City) goes through the pairs one at a time. Dense cells (more than 100 particles) are sorted into buckets of the size of the interaction radius first
// (1E9BE0), and every particle is paired with its own bucket and 13 neighbours (0A7CA0), or with 27 of a neighbouring cell (0A68B0). All of a burst of smoke can be in one such cell,
// and nothing can run beside it.
// Here the distances are calculated 4 or 8 at a time, the close pairs are collected, their forces are calculated 4 or 8 at a time, and the results are added up one after the other in the
// order of the original. All calculations are the same, in the same order (no fused multiply-add), so the results are the same, bit for bit (sph_pairs_test.c compares them).
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <intrin.h>

#include "par_cpu.h"
#include "par_ctl.h"

extern void logf_(const char* fmt, ...);

enum { P_H2 = 0x1C / 4, P_H = 0x20 / 4, P_A = 0x24 / 4, P_B = 0x28 / 4, P_PRESS = 0x2C / 4, P_VISC = 0x30 / 4, P_MASS = 0x3C / 4, P_SCALE = 0x40 / 4 };       // the parameter block
enum { BATCH = 2048, ROWS = 2048, NEARS = 99, RING = 16, PIECE_PAIRS = 8192, PIECES = 256, SHARE_MIN = 700 };
// a particle (0x40 bytes): +00 position, +0C density, +10 velocity, +20 force, +30 bucket coordinates (3 x 16 bits), +36 its bucket in the table, +38 pressure

typedef struct Set { float *x, *y, *z, *pos, *vp, *ir, *acc; unsigned n; } Set;       // pos: x, y, z again, 4 each; vp: velocity and pressure; ir: 1 / density; acc: density (1 each) or force (4 each)
typedef struct Bucket { unsigned xy; unsigned short z, count; unsigned start; } Bucket;
typedef struct Grid { Bucket* b; unsigned size; } Grid;
typedef struct Near { Grid g; unsigned sorted; unsigned short x, y, z, dx, dy, dz; } Near;       // a neighbouring part sorted into buckets: its place in the set, and the buckets within reach
typedef struct Work { unsigned n, rows; float *d2, *f; unsigned *i, *j; struct { unsigned i, end; } row[ROWS]; } Work;       // pairs; row = those of one particle
typedef struct Cell { unsigned char* p; const float* pb; const unsigned* table; const unsigned short *A, *B; unsigned count, first, size, near_count, most; int dense; } Cell;
typedef struct Scratch {
    Work w; Bucket *own, *near_b; unsigned short *order, *place; float *own_mem, *near_mem; unsigned char* block; unsigned room, near_room, size;
    Set near_set; unsigned near_n, near_bn, plain[NEARS]; Near near_[NEARS]; unsigned short* near_order;       // the neighbouring cells, loaded when first needed
} Scratch;

// A large cell whose pairs other threads help with (par_sph_pairs_help). One at a time; the others are done by their own thread alone.
// What different threads write is kept 64 bytes apart (a cache line), or they would slow each other down.
typedef struct Piece { Work w; unsigned slot, at; int full; char apart[64]; volatile LONG done; char apart2[64]; } Piece;
typedef struct Share {
    volatile LONG owned; char a0[64]; volatile LONG users; char a1[64]; volatile LONG active, phase;       // phase 1: pairs inside the cell, 2: its 26 lists
    const Cell* c; int force; Set S; Grid g; Piece* ring; unsigned room, pieces, from[PIECES + 1];
    char a2[64]; volatile LONG next; char a3[64]; volatile unsigned added; char a4[64]; volatile LONG next_list; char a5[64]; volatile LONG lists_done; char a6[64];
} Share;
static Share g_share;

static unsigned char g_pack[256][8], g_bits[256];
static const signed char own_near[13][3] = { {-1,-1,-1}, {0,-1,-1}, {1,-1,-1}, {-1,0,-1}, {0,0,-1}, {1,0,-1}, {-1,1,-1}, {0,1,-1}, {1,1,-1}, {1,0,0}, {-1,1,0}, {0,1,0}, {1,1,0} };
static const signed char all_near[27][3] = { {-1,-1,-1}, {0,-1,-1}, {1,-1,-1}, {-1,0,-1}, {0,0,-1}, {1,0,-1}, {-1,1,-1}, {0,1,-1}, {1,1,-1}, {-1,-1,0}, {0,-1,0}, {1,-1,0}, {-1,0,0}, {0,0,0}, {1,0,0},
                                             {-1,1,0}, {0,1,0}, {1,1,0}, {-1,-1,1}, {0,-1,1}, {1,-1,1}, {-1,0,1}, {0,0,1}, {1,0,1}, {-1,1,1}, {0,1,1}, {1,1,1} };
static unsigned g_tls = TLS_OUT_OF_INDEXES; static int g_lanes;

static __forceinline unsigned find(const Grid* g, unsigned x, unsigned y, unsigned z)       // the bucket, or the empty place for it
{
    unsigned s = (x + y * 0x65 + z * 0x1EEF) & (g->size - 1), xy = x | y << 16;
    while (g->b[s].count && (g->b[s].xy != xy || g->b[s].z != z)) s = (s + 1) & (g->size - 1);
    return s;
}

// The table of the original (a cell's buckets are visited in table order, so it has to be the same one). order = the particles sorted by bucket.
static void build_grid(const Grid* g, unsigned char* p, unsigned n, unsigned short* order, unsigned short* place, int keep)
{
    unsigned sum = 0;
    memset(g->b, 0, g->size * sizeof(Bucket));
    for (unsigned i = 0; i < n; ++i) {
        const unsigned short* c = (const unsigned short*)(p + i * 64 + 0x30); unsigned s = find(g, c[0], c[1], c[2]); Bucket* b = g->b + s;
        if (!b->count) { b->xy = c[0] | (unsigned)c[1] << 16; b->z = c[2]; }
        ++b->count; place[i] = (unsigned short)s; if (keep) *(unsigned short*)(p + i * 64 + 0x36) = (unsigned short)s;
    }
    for (unsigned s = 0; s < g->size; ++s) { g->b[s].start = sum; sum += g->b[s].count; }
    for (unsigned i = 0; i < n; ++i) order[g->b[place[i]].start++] = (unsigned short)i;
    for (unsigned s = 0; s < g->size; ++s) g->b[s].start -= g->b[s].count;
}

// The particles of the neighbouring buckets, in their order. Buckets that differ only in x mostly follow each other in the table, so they become one run.
static __forceinline unsigned neighbours(const Grid* g, const Bucket* b, const signed char (*near_)[3], unsigned n, unsigned* lo, unsigned* hi)
{
    unsigned runs = 0, x = b->xy & 0xFFFF, y = b->xy >> 16, z = b->z;
    for (unsigned k = 0; k < n; ++k) {
        const Bucket* q = g->b + find(g, (x + near_[k][0]) & 0xFFFF, (y + near_[k][1]) & 0xFFFF, (z + near_[k][2]) & 0xFFFF); if (!q->count) continue;
        if (runs && hi[runs - 1] == q->start) hi[runs - 1] += q->count; else { lo[runs] = q->start; hi[runs++] = q->start + q->count; }
    }
    return runs;
}

static void place_set(Set* s, float* m, unsigned n)                         // 16 floats for each; 8 can be read from any valid place
{
    unsigned r = (n + 15) & ~7u; s->vp = m; s->acc = m + 4 * r; s->x = m + 8 * r; s->y = m + 9 * r; s->z = m + 10 * r; s->ir = m + 11 * r; s->pos = m + 12 * r; s->n = n;
}
static void load_into(const Set* s, unsigned at, const unsigned char* p, const unsigned short* order, unsigned n, int force, int acc)
{
    for (unsigned k = 0; k < n; ++k) {
        const float* q = (const float*)(p + (order ? order[k] : k) * 64); unsigned i = at + k; s->x[i] = q[0]; s->y[i] = q[1]; s->z[i] = q[2];
        if (force) {
            _mm_store_ss(s->ir + i, _mm_div_ss(_mm_set_ss(1.0f), _mm_load_ss(q + 3)));
            _mm_store_ps(s->vp + 4 * i, _mm_movelh_ps(_mm_loadl_pi(_mm_setzero_ps(), (const __m64*)(q + 4)), _mm_unpacklo_ps(_mm_load_ss(q + 6), _mm_load_ss(q + 14))));
            _mm_store_ps(s->pos + 4 * i, _mm_setr_ps(q[0], q[1], q[2], 0));
            if (acc) _mm_store_ps(s->acc + 4 * i, _mm_movelh_ps(_mm_loadl_pi(_mm_setzero_ps(), (const __m64*)(q + 8)), _mm_load_ss(q + 10)));
        } else if (acc) s->acc[i] = q[3];
    }
}
static void load_set(Set* s, float* m, const unsigned char* p, const unsigned short* order, unsigned n, int force) { place_set(s, m, n); load_into(s, 0, p, order, n, force, 1); }
static void store_set(const Set* s, unsigned char* p, const unsigned short* order, int force)
{
    for (unsigned k = 0; k < s->n; ++k) {
        float* q = (float*)(p + (order ? order[k] : k) * 64);
        if (force) { __m128 a = _mm_load_ps(s->acc + 4 * k); _mm_storel_pi((__m64*)(q + 8), a); _mm_store_ss(q + 10, _mm_movehl_ps(a, a)); } else q[3] = s->acc[k];
    }
}

static void near_reset(Scratch* t)
{
    place_set(&t->near_set, t->near_mem, 2 * t->near_room + 32); t->near_n = t->near_bn = 0; memset(t->plain, 0xFF, sizeof(t->plain)); for (int e = 0; e < NEARS; ++e) t->near_[e].g.b = NULL;
}
static unsigned near_plain(Scratch* t, const Cell* c, unsigned e, int force)
{
    if (t->plain[e] == ~0u) { t->plain[e] = t->near_n; load_into(&t->near_set, t->near_n, c->p + c->B[0x62 + e] * 64, NULL, c->B[e], force, 0); t->near_n += c->B[e]; }
    return t->plain[e];
}
static const Near* near_sorted(Scratch* t, const Cell* c, unsigned e, int force)
{
    Near* q = t->near_ + e;
    if (!q->g.b) {                                                         // only looked up in, so a smaller table than the original's does
        unsigned n = c->B[e], size = 16; unsigned char* p = c->p + c->B[0x62 + e] * 64; while (size < 2 * n) size *= 2;
        q->g.b = t->near_b + t->near_bn; q->g.size = size; t->near_bn += size; build_grid(&q->g, p, n, t->near_order, t->place, 0);
        q->sorted = t->near_n; load_into(&t->near_set, t->near_n, p, t->near_order, n, force, 0); t->near_n += n;
        unsigned lo[3] = { 65535, 65535, 65535 }, hi[3] = { 0, 0, 0 };
        for (unsigned s = 0; s < size; ++s) if (q->g.b[s].count) { const Bucket* b = q->g.b + s; unsigned v[3] = { b->xy & 0xFFFF, b->xy >> 16, b->z }; for (int k = 0; k < 3; ++k) { if (v[k] < lo[k]) lo[k] = v[k]; if (v[k] > hi[k]) hi[k] = v[k]; } }
        unsigned short* o = &q->x; for (int k = 0; k < 3; ++k) { unsigned d = hi[k] - lo[k] + 2; o[k] = (unsigned short)(lo[k] - 1); o[3 + k] = (unsigned short)(d > 65535 ? 65535 : d); }       // the coordinates go around at 65536
    }
    return q;
}

static void set_work(Work* w, float* m, unsigned pairs) { w->d2 = m; w->i = (unsigned*)m + pairs; w->j = (unsigned*)m + 2 * pairs; w->f = m + 3 * pairs; }
static Scratch* scratch(unsigned n, unsigned near_n, unsigned size)        // of this thread; grows when needed and is kept
{
    Scratch* t = (Scratch*)TlsGetValue(g_tls);
    if (t && n <= t->room && near_n <= t->near_room && size <= t->size) return t;
    unsigned pn = t ? t->near_room : 1024, ps = t ? t->size : 1024, pr = t ? t->room : 1024; while (pr < n) pr *= 2; while (pn < near_n) pn *= 2; while (ps < size) ps *= 2;
    unsigned pairs = BATCH + (pr > pn ? pr : pn) + 32, nn = 2 * pn + 32, nb = 4 * pn + 16 * NEARS;        // neighbours: once as they are, once sorted
    size_t bytes[] = { pairs * 4 * 7, ps * sizeof(Bucket), nb * sizeof(Bucket), pr * 2, pn * 2, (pr > pn ? pr : pn) * 2, (pr + 16) * 4 * 16, (nn + 16) * 4 * 16 }, sum = sizeof(Scratch) + 64; for (int i = 0; i < 8; ++i) sum += bytes[i] + 64;
    void* block = VirtualAlloc(NULL, sum, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE); if (!block) return NULL;
    Scratch* s = (Scratch*)block; unsigned char *m = (unsigned char*)(((size_t)block + sizeof(Scratch) + 63) & ~(size_t)63), *at[8]; for (int i = 0; i < 8; ++i) { at[i] = m; m += (bytes[i] + 63) & ~(size_t)63; }
    float* w = (float*)at[0]; set_work(&s->w, w, pairs);
    s->own = (Bucket*)at[1]; s->near_b = (Bucket*)at[2]; s->order = (unsigned short*)at[3]; s->near_order = (unsigned short*)at[4]; s->place = (unsigned short*)at[5]; s->own_mem = (float*)at[6]; s->near_mem = (float*)at[7];
    s->room = pr; s->near_room = pn; s->size = ps; if (t) VirtualFree(t, 0, MEM_RELEASE); TlsSetValue(g_tls, s); return s;
}


static Share* share_begin(const Cell* c)
{
    Share* q = &g_share;
    if ((c->count < SHARE_MIN && c->near_count < SHARE_MIN) || q->owned || _InterlockedCompareExchange(&q->owned, 1, 0)) return NULL;
    q->c = c; q->phase = 0; _ReadWriteBarrier(); q->active = 1; return q;
}
static int share_own(Share* q, const Set* S, const Grid* g, int force)
{
    unsigned n = S->n, step = n / (PIECES - 1) + 1, have = 0, pairs; if (n < SHARE_MIN) return 0; if (step < 48) step = 48;
    if (n > q->room) {
        unsigned room = 4096; while (room < n) room *= 2; pairs = (PIECE_PAIRS + room + 32 + 15) & ~15u; size_t head = (sizeof(Piece) * RING + 63) & ~(size_t)63;
        unsigned char* m = (unsigned char*)VirtualAlloc(NULL, head + (size_t)RING * pairs * 28, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE); if (!m) return 0;
        if (q->ring) VirtualFree(q->ring, 0, MEM_RELEASE); q->ring = (Piece*)m; q->room = room; for (int i = 0; i < RING; ++i) set_work(&q->ring[i].w, (float*)(m + head) + (size_t)i * pairs * 7, pairs);
    }
    q->S = *S; q->g = *g; q->force = force; q->pieces = 0; q->from[0] = 0;
    for (unsigned s = 0; s < g->size; ++s) { have += g->b[s].count; if (have >= step) { q->from[++q->pieces] = s + 1; have = 0; } }
    if (have) q->from[++q->pieces] = g->size;
    for (int i = 0; i < RING; ++i) { q->ring[i].done = 0; q->ring[i].w.n = q->ring[i].w.rows = 0; }
    q->added = 0; q->next = 0; _ReadWriteBarrier(); q->phase = 1; return 1;
}
static void share_lists(Share* q, int force) { q->force = force; q->next_list = 0; q->lists_done = 0; _ReadWriteBarrier(); q->phase = 2; }
static void share_end(Share* q) { _InterlockedExchange(&q->active, 0); while (q->users) _mm_pause(); q->phase = 0; _InterlockedExchange(&q->owned, 0); }
static int take_piece(Share* q, unsigned* c)
{
    for (;;) { LONG n = q->next; if ((unsigned)n >= q->pieces || (unsigned)n >= q->added + RING) return 0; if (_InterlockedCompareExchange(&q->next, n + 1, n) == n) { *c = (unsigned)n; return 1; } }
}
static int take_list(Share* q, unsigned* k) { if (q->next_list >= 26) return 0; LONG n = _InterlockedIncrement(&q->next_list) - 1; *k = (unsigned)n; return n < 26; }

#define W 8
#define FN(name) name##_8
#define TGT TARGET("avx2")
#include "par_bl2_sph_pairs.h"
#define W 4
#define FN(name) name##_4
#define TGT
#include "par_bl2_sph_pairs.h"

// Called by threads that have nothing else to do while a cell is calculated; same rounding settings as the thread it belongs to.
void par_sph_pairs_help(void)
{
    Share* q = &g_share; unsigned k; if (!q->active || !q->phase) return;
    if (q->phase == 1 ? (unsigned)q->next >= q->pieces || (unsigned)q->next >= q->added + RING : q->next_list >= 26) return;       // only look while there is nothing to do
    _InterlockedIncrement(&q->users);
    if (q->active) {
        if (q->phase == 1) while (take_piece(q, &k)) { if (g_lanes == 8) piece_8(q, k); else piece_4(q, k); }
        if (q->phase == 2) { Scratch* t = scratch(q->c->most, q->c->near_count, q->c->size); if (t) while (take_list(q, &k)) { if (g_lanes == 8) list_8(t, q->c, k, q->force); else list_4(t, q->c, k, q->force); _InterlockedIncrement(&q->lists_done); } }
    }
    _InterlockedDecrement(&q->users);
}
int par_sph_pairs_large(unsigned count, const unsigned short* B)         // large enough for other threads to help
{
    unsigned n = 0; if (!g_lanes) return 0; if (count >= SHARE_MIN) return 1; if (count <= 100 && B[0xC4] <= 100) return 0;
    for (unsigned e = 0; e < 98; ++e) n += B[e]; return n >= SHARE_MIN;
}

// The pairs of one cell, as the original function; returns 0 if it has to do it (nothing has been changed then).
// obj+4 = particles; cell+6 = count, +8 = first; A: counts of its 27 parts, then their first particles; B: counts of 98 neighbouring parts, then the first ones, then the largest count.
int par_sph_pairs(unsigned flag, void* obj, const void* cell, const unsigned short* A, const unsigned short* B, const float* pb, const unsigned* table)
{
    if (!g_lanes) return 0;
    Cell c = { *(unsigned char**)((char*)obj + 4), pb, table, A, B, ((const unsigned short*)cell)[3], ((const unsigned short*)cell)[4] };
    unsigned largest = B[0xC4], block = c.count > largest ? c.count : largest, parts = 0, need = 0, most = c.count;
    c.dense = c.count > 100 || largest > 100; c.size = 1; while (c.size <= block + 1) c.size *= 2;
    if (block > 32000) return 0;                                           // the original would go through more than one block
    for (unsigned k = 0; k < 26; ++k) { if (A[k] > most) most = A[k]; parts += A[k]; }
    if (c.dense && most > block) return 0;
    if (parts) for (unsigned e = 0; e < 98; ++e) { need += B[e]; if (c.dense && B[e] > block) return 0; }
    if (need > 65000) return 0;
    c.near_count = need; c.most = most;
    Scratch* t = scratch(most, need, c.size); if (!t) return 0;
    if (g_lanes == 8) cell_8(t, &c, flag != 0); else cell_4(t, &c, flag != 0);
    return 1;
}

void par_sph_pairs_init(void)
{
    for (int m = 0; m < 256; ++m) { int n = 0; for (int k = 0; k < 8; ++k) if (m >> k & 1) g_pack[m][n++] = (unsigned char)k; g_bits[m] = (unsigned char)n; }
    g_tls = TlsAlloc(); if (g_tls == TLS_OUT_OF_INDEXES) return;
    g_lanes = have_avx2() ? 8 : 4; logf_("par/sph: faster pair loops, %d at a time", g_lanes);
}
