// par_281_nbr.c - the fluid's neighbour search of the 2.8.1.57 / 2.8.1.58 PhysX cores (PhysX 9.19.0218 / 9.23.1019) on several threads, with the
// original's output byte for byte.
//
// core+0x248C20 (thiscall: ecx = the cell hash; stack: out {count bytes, capacity bytes, u16* data}, particles {+4 data, 0x6C stride}, radius; ret 0Ch),
// called once per fluid step from core+0x24631E, loops over the buckets of the cell hash {u16 count, u16 start} (hash+4 .. hash+8), for every cell of
// a bucket (10 bytes at hash+18: u16 x, y, z, particle count, first particle) looks up 13 neighbour cells with core+0x248980 - (x-1..x+1, y-1..y+1,
// z-1), (x+1, y, z), (x-1..x+1, y+1, z) - and for every particle of the cell appends one count word followed by the absolute indices of the earlier
// particles of its own cell and of all particles of those 13 cells closer than the radius. It is the same routine as the 2.7.3 one par_273_nbr.c threads
// (Cryostasis); in Darkest of Days it and its lookups were about a fifth of the PhysX thread's time, on one thread, outside the threaded collision stage.
//
// The output is the concatenation of what each bucket produces, in bucket order, and nothing in it depends on where in `out` it lands. So workers run
// ranges of buckets into their own buffers (the same code in C, not the original instructions), and the buffers are copied into `out` in order.
//
// Why it is exact:
//  - indices, counts, lookups: integer arithmetic as the original (16-bit hash z*1EEFh + y*65h + x, mod the bucket count; 16-bit cell and particle
//    indices; the first matching cell of a bucket);
//  - the distance test: d = other - this per axis, d2 = (dx*dx + dy*dy) + dz*dz, kept if d2 < r2. The x87 code runs with 53-bit precision and round to
//    nearest (checked, as is MXCSR, on every call; anything else runs the original), every input is a float, so the SSE2 double operations give the
//    same bits. Its second, mirrored test (this - other) gives the same d2 and adds nothing;
//  - the threshold: r2 = radius*radius stays in an x87 register at 53 bits, but after the output buffer has grown the original reloads it from its float
//    copy. So the threads use the 53-bit value and note every pair whose d2 lies between the two. When the original would grow the buffer (this step
//    needs more than its capacity) and such a pair comes at or after the point where it grows, the original runs instead (after the first such steps the
//    buffer is big enough and does not grow again);
//  - `out` ends as the original leaves it: count, the data, and the capacity the original reaches by doubling (it doubles whenever count + 2 >= capacity
//    before an append, so it ends at the first doubling above the total), allocated through the game's allocator on the calling thread.
// Off (F5) runs the original. An empty par_nbrcheck.txt next to the loader runs the original for the game and the threaded search beside it, compares
// the two and logs the result; par_nonbr.txt leaves the search alone. loader/par_281_nbr_test.c compares it with the core's own code.
#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include <xmmintrin.h>
#include <emmintrin.h>
#ifndef PAR_281_NBR_TEST
#include <stdio.h>
#include "par_ctl.h"
extern void logf_(const char* fmt, ...);
extern int par_280_for(void (*fn)(void* ctx, unsigned task), void* ctx, unsigned ntasks);   // par_280.c: 0 = its pool is busy, nothing ran
#endif
#pragma clang fp contract(off)

#define NB_RVA     0x248C20
#define NB_SIZE    0x5C0
#define NB_SITE    0x24631E
#define NB_LOOK    0x248980
#define NB_LKSIZE  0xA0
#define NB_CRC     0xB4795F81u               // CRC-32 of the function with the six allocator loads' addresses zeroed (the same in .57 and .58)
#define NB_LKCRC   0x632323F6u
#define NB_MAXCH   256
#ifndef NB_IGNORE_AMB
#define NB_IGNORE_AMB 0                    // the test sets it to show that the threshold switch matters
#endif
static const unsigned short k_alloc_at[6] = { 0x2AA, 0x2D5, 0x3A5, 0x3D0, 0x4DC, 0x507 };   // `mov ecx,[allocator]` + 2 in the function

typedef struct NbOut { unsigned count, cap; unsigned short* data; } NbOut;    // count / cap in bytes
typedef void (__fastcall *nb_fn)(void* hash, void* edx, NbOut* out, void* parts, float r);
typedef void* (__fastcall *nb_alloc_fn)(void* self, void* edx, size_t size, int type);
typedef void (__fastcall *nb_free_fn)(void* self, void* edx, void* p);

typedef struct NbChunk { unsigned short* d; unsigned n, cap, b0, b1; int amb; } NbChunk;   // n entries (u16)
static NbChunk g_nch[NB_MAXCH];
static struct { const unsigned short* bk; const unsigned char* cells; const unsigned char* parts; unsigned nb; double r2, lo, hi; volatile LONG bad; } g_nbs;
static unsigned g_nb_cost[65536];

static __forceinline const unsigned short* nb_look(unsigned x, unsigned y, unsigned z)
{
    x &= 0xFFFF; y &= 0xFFFF; z &= 0xFFFF;
    const unsigned h = (z * 0x1EEFu + x + y * 0x65u) & 0xFFFF;
    const unsigned short* b = g_nbs.bk + 2 * (h % g_nbs.nb);
    const unsigned cnt = b[0], st = b[1];
    for (unsigned i = 0; i < cnt; ++i) {
        const unsigned short* c = (const unsigned short*)(g_nbs.cells + 10 * (st + i));
        if (c[0] == x && c[1] == y && c[2] == z) return c;
    }
    return NULL;
}

// task t: buckets [b0, b1) of chunk t into its own buffer
static void nb_task(void* ctx, unsigned t)
{
    NbChunk* ch = &g_nch[t];
    const unsigned short* bk = g_nbs.bk; const unsigned char* cells = g_nbs.cells; const unsigned char* parts = g_nbs.parts;
    const double r2 = g_nbs.r2, lo = g_nbs.lo, hi = g_nbs.hi;
    unsigned n = 0; int amb = 0;
    for (unsigned b = ch->b0; b < ch->b1; ++b) {
        const unsigned cnt = bk[2 * b], st = bk[2 * b + 1];
        for (unsigned k = 0; k < cnt; ++k) {
            const unsigned short* c = (const unsigned short*)(cells + 10 * (st + k));
            const unsigned x = c[0], y = c[1], z = c[2], np = c[3], first = c[4];
            if (!np) continue;
            const unsigned short* nc[13];
            nc[0] = nb_look(x - 1, y - 1, z - 1); nc[1] = nb_look(x, y - 1, z - 1); nc[2]  = nb_look(x + 1, y - 1, z - 1);
            nc[3] = nb_look(x - 1, y,     z - 1); nc[4] = nb_look(x, y,     z - 1); nc[5]  = nb_look(x + 1, y,     z - 1);
            nc[6] = nb_look(x - 1, y + 1, z - 1); nc[7] = nb_look(x, y + 1, z - 1); nc[8]  = nb_look(x + 1, y + 1, z - 1);
            nc[9] = nb_look(x + 1, y, z); nc[10] = nb_look(x - 1, y + 1, z); nc[11] = nb_look(x, y + 1, z); nc[12] = nb_look(x + 1, y + 1, z);
            unsigned long long most = np; for (int q = 0; q < 13; ++q) if (nc[q]) most += nc[q][3];
            most = (unsigned long long)np * (1 + most);
            if (n + most > (1u << 26)) { g_nbs.bad = 1; ch->n = 0; return; }
            if (n + most > ch->cap) {
                unsigned cap = ch->cap ? ch->cap : 4096; while (cap < n + most) cap *= 2;
                unsigned short* d = (unsigned short*)realloc(ch->d, (size_t)cap * 2);
                if (!d) { g_nbs.bad = 1; ch->n = 0; return; }
                ch->d = d; ch->cap = cap;
            }
            unsigned short* out = ch->d;
            for (unsigned i = 0; i < np; ++i) {
                const float* pi = (const float*)(parts + 0x6C * ((first + i) & 0xFFFF) + 4);
                const double px = pi[0], py = pi[1], pz = pi[2];
                const unsigned hdr = n++; unsigned m = 0;
#define NB_TEST(idx) { const float* pj = (const float*)(parts + 0x6C * (idx) + 4); \
                       const double dx = (double)pj[0] - px, dy = (double)pj[1] - py, dz = (double)pj[2] - pz; \
                       const double d2 = (dx * dx + dy * dy) + dz * dz; \
                       if (d2 >= lo && d2 < hi) amb = 1; \
                       if (d2 < r2) { out[n++] = (unsigned short)(idx); ++m; } }
                for (unsigned j = 0; j < i; ++j) { const unsigned idx = (first + j) & 0xFFFF; NB_TEST(idx) }
                for (int q = 0; q < 13; ++q) {
                    const unsigned short* o = nc[q]; if (!o) continue;
                    const unsigned on = o[3], of = o[4];
                    for (unsigned j = 0; j < on; ++j) { const unsigned idx = (of + j) & 0xFFFF; NB_TEST(idx) }
                }
#undef NB_TEST
                out[hdr] = (unsigned short)m;
            }
        }
    }
    ch->n = n; ch->amb = amb;
}

// Splits the buckets into chunks of equal particle counts and runs them (run(): on the pool, or serially in the test). Returns the chunk count, 0 when
// it is left to the original (nothing written anywhere but the chunk buffers).
static unsigned nb_search(void* hash, void* parts, float r, unsigned want, int (*run)(void (*)(void*, unsigned), void*, unsigned))
{
    const unsigned char* h = (const unsigned char*)hash;
    const unsigned short* bk = *(const unsigned short* const*)(h + 4);
    const int bytes = (int)(*(const unsigned char* const*)(h + 8) - (const unsigned char*)bk);
    if (bytes < 4 || bytes / 4 > 65535) return 0;
    const unsigned nb = (unsigned)bytes / 4; const unsigned char* cells = *(const unsigned char* const*)(h + 0x18);
    unsigned long long total = 0;
    for (unsigned b = 0; b < nb; ++b) {
        unsigned cnt = bk[2 * b], st = bk[2 * b + 1], c = 0;
        for (unsigned k = 0; k < cnt; ++k) c += *(const unsigned short*)(cells + 10 * (st + k) + 6);
        g_nb_cost[b] = c; total += c;
    }
    if (!total) return 0;
    if (want > NB_MAXCH) want = NB_MAXCH; if (want < 1) want = 1;
    unsigned k = 0; unsigned long long acc = 0; g_nch[0].b0 = 0;
    for (unsigned b = 0; b < nb && k + 1 < want; ++b) { acc += g_nb_cost[b]; if (acc * want >= (unsigned long long)(k + 1) * total) { g_nch[k].b1 = b + 1; g_nch[++k].b0 = b + 1; } }
    g_nch[k].b1 = nb; const unsigned n = k + 1;
    g_nbs.bk = bk; g_nbs.cells = cells; g_nbs.parts = *(const unsigned char* const*)((const unsigned char*)parts + 4); g_nbs.nb = nb; g_nbs.bad = 0;
    const double r2 = (double)r * (double)r, r2f = (double)(float)r2;
    g_nbs.r2 = r2; g_nbs.lo = r2 < r2f ? r2 : r2f; g_nbs.hi = r2 < r2f ? r2f : r2;
    if (!run(nb_task, NULL, n) || g_nbs.bad) return 0;
    return n;
}

// Copies the chunks into `out` as the original would have left it; 0 (and `out` untouched) when the original has to run. alloc_obj: the allocator the
// original uses (thiscall alloc(size, 0) at vtable +8, free(p) at +14h).
static int nb_merge(NbOut* out, unsigned n, void* alloc_obj)
{
    unsigned long long total = 0; for (unsigned i = 0; i < n; ++i) total += 2ull * g_nch[i].n;
    if (total >= 0x80000000ull || out->cap == 0 || out->cap >= 0x80000000u) return 0;
    const unsigned T = (unsigned)total;
    if (T >= out->cap) {                                    // the original grows the buffer: at the append at byte cg, and reloads r2 as a float there
        unsigned cg = out->cap >= 2 ? out->cap - 2 : 0; cg = (cg + 1) & ~1u;
        unsigned pos = 0;
        for (unsigned i = 0; i < n; ++i) { const unsigned len = 2 * g_nch[i].n; if (g_nch[i].amb && pos + len > cg && !NB_IGNORE_AMB) return 0; pos += len; }
        unsigned cap = out->cap; while (cap <= T) cap *= 2;
        void** vt = *(void***)alloc_obj;
        void* fresh = ((nb_alloc_fn)vt[2])(alloc_obj, NULL, cap, 0);
        if (!fresh) return 0;
        if (out->data) ((nb_free_fn)vt[5])(alloc_obj, NULL, out->data);
        out->data = (unsigned short*)fresh; out->cap = cap;
    }
    unsigned char* d = (unsigned char*)out->data;
    for (unsigned i = 0; i < n; ++i) { memcpy(d, g_nch[i].d, 2 * (size_t)g_nch[i].n); d += 2 * (size_t)g_nch[i].n; }
    out->count = T;
    return 1;
}

static unsigned nb_crc(const unsigned char* p, unsigned n, const unsigned short* zero, unsigned nz)
{
    unsigned c = 0xFFFFFFFFu;
    for (unsigned i = 0; i < n; ++i) {
        unsigned char v = p[i];
        for (unsigned z = 0; z < nz; ++z) if (i >= zero[z] && i < zero[z] + 4u) v = 0;
        c ^= v; for (int k = 0; k < 8; ++k) c = c & 1 ? (c >> 1) ^ 0xEDB88320u : c >> 1;
    }
    return ~c;
}
// the function, its lookup, and the call to it are the ones this was written for
static int nb_code_ok(const unsigned char* base)
{
    const unsigned char* s = base + NB_SITE;
    return s[0] == 0xE8 && NB_SITE + 5 + *(const int*)(s + 1) == NB_RVA && nb_crc(base + NB_RVA, NB_SIZE, k_alloc_at, 6) == NB_CRC &&
           nb_crc(base + NB_LOOK, NB_LKSIZE, NULL, 0) == NB_LKCRC;
}
static __inline int nb_modes_ok(void)
{
    unsigned short cw; __asm { fnstcw cw }
    return (cw & 0x0F3F) == 0x023F && (_mm_getcsr() & 0xFFC0) == 0x1F80;     // x87: 53-bit, nearest, exceptions masked; SSE: nearest, no FTZ / DAZ
}

#ifndef PAR_281_NBR_TEST
// ---- in the game
static nb_fn g_nb_orig; static void** g_nb_alloc_var; static int g_nb_on, g_nb_check;
static unsigned long g_nb_par, g_nb_ser, g_nb_checked, g_nb_bad; static DWORD g_nb_log;
static void* __fastcall nb_malloc(void* self, void* edx, size_t size, int type) { return malloc(size ? size : 1); }
static void  __fastcall nb_mfree(void* self, void* edx, void* p) { free(p); }
static void* g_nb_mvt[8] = { 0, 0, (void*)nb_malloc, 0, 0, (void*)nb_mfree, 0, 0 };
static struct { void** vt; } g_nb_malloc = { g_nb_mvt };
static volatile LONG g_nb_busy;

static void __fastcall nb_hook(void* hash, void* edx, NbOut* out, void* parts, float r)
{
    if (!g_ctl->enabled || !nb_modes_ok() || g_ctl->threads < 2 || InterlockedCompareExchange(&g_nb_busy, 1, 0) != 0) { g_nb_orig(hash, NULL, out, parts, r); return; }
    const unsigned want = (unsigned)g_ctl->threads * 4;
    if (!g_nb_check) {
        unsigned n = nb_search(hash, parts, r, want, par_280_for);
        if (n && nb_merge(out, n, *g_nb_alloc_var)) ++g_nb_par; else { g_nb_orig(hash, NULL, out, parts, r); ++g_nb_ser; }
        DWORD now = GetTickCount();
        if (now - g_nb_log > 30000) { g_nb_log = now; logf_("par/281nbr: %lu neighbour searches threaded, %lu by the original (pool busy, small, or the buffer grew)", g_nb_par, g_nb_ser); }
    } else {
        // the original for the game; the threaded search into a copy of `out` (its own malloc buffer), compared
        static NbOut s_mine; static unsigned s_cap;
        const unsigned cap0 = out->cap;
        unsigned n = nb_search(hash, parts, r, want, par_280_for);
        g_nb_orig(hash, NULL, out, parts, r);
        if (n) {
            if (s_cap < cap0 || !s_mine.data) { free(s_mine.data); s_cap = cap0 ? cap0 : 2; s_mine.data = (unsigned short*)malloc(s_cap); }
            s_mine.cap = cap0; s_mine.count = 0;
            unsigned short* own = s_mine.data;
            if (nb_merge(&s_mine, n, &g_nb_malloc)) {
                int same = s_mine.count == out->count && s_mine.cap == out->cap && !memcmp(s_mine.data, out->data, out->count);
                ++g_nb_checked;
                if (!same && g_nb_bad++ < 5) logf_("par/281nbr: MISMATCH: count %u / %u, capacity %u / %u (threaded / original)", s_mine.count, out->count, s_mine.cap, out->cap);
            } else ++g_nb_ser;
            if (s_mine.data != own) { s_cap = s_mine.cap; }          // grew: keep the bigger buffer
        } else ++g_nb_ser;
        DWORD now = GetTickCount();
        if (now - g_nb_log > 5000) { g_nb_log = now; logf_("par/281nbr: check: %lu searches compared, %lu mismatches, %lu not threaded", g_nb_checked, g_nb_bad, g_nb_ser); }
    }
    InterlockedExchange(&g_nb_busy, 0);
}

int par_281_nbr_install(unsigned char* base, const char* dir)
{
    if (!nb_code_ok(base)) { logf_("par/281nbr: code signature mismatch - neighbour search left as it is"); return 0; }
    char p[MAX_PATH * 2];
    snprintf(p, sizeof(p), "%spar_nonbr.txt", dir);
    if (GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES) { logf_("par/281nbr: par_nonbr.txt present - neighbour search left as it is"); return 0; }
    snprintf(p, sizeof(p), "%spar_nbrcheck.txt", dir);
    g_nb_check = GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES || GetEnvironmentVariableA("PXPAR_NBRCHECK", NULL, 0) > 0;
    g_nb_alloc_var = *(void***)(base + NB_RVA + k_alloc_at[0]);
    g_nb_orig = (nb_fn)(base + NB_RVA);
    DWORD old; unsigned char* site = base + NB_SITE;
    VirtualProtect(site, 5, PAGE_EXECUTE_READWRITE, &old);
    *(int*)(site + 1) = (int)((unsigned char*)nb_hook - (site + 5));
    VirtualProtect(site, 5, old, &old); FlushInstructionCache(GetCurrentProcess(), site, 5);
    logf_(g_nb_check ? "par/281nbr: VERIFICATION mode: the original neighbour search (core+0x%X) runs, the threaded one is compared with it"
                     : "par/281nbr: neighbour search at core+0x%X threaded (exact); Off uses the original", NB_RVA);
    return 1;
}
#endif
