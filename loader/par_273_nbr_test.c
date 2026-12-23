// par_273_nbr_test.c - compares par_273_nbr.c's threaded neighbour search (run_parallel, then merge when nb_exact allows it, else the original, as
// nb_hook_inner does) with the neighbour search of a PhysX 2.7.3 core (2.7.3.50, .28 or .57: the core's own code, 0x285220 in 2.7.3.50) on generated
// fluids, byte for byte (count, capacity, data). The bucket array ends right before a no-access page, so a chunk that reads a bucket past the end
// faults (reported, then the test stops) instead of reading whatever lies there. Not part of the loader.
// Build (Linux, as build.sh, with -msse2): clang-cl ... par_273_nbr_test.c par_273.c (par_273.c gives the address table of each build)
//   par_273_nbr_test.exe <PhysXCore.dll> [cases] [seed]
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
// par_273.c (address table per build) is compiled alongside
#include "par_273_nbr.c"
void logf_(const char* fmt, ...) { (void)fmt; }


static ParCtl g_ctl_s; ParCtl* g_ctl = &g_ctl_s;

static unsigned g_seed = 4242;
static unsigned rnd(void) { g_seed ^= g_seed << 13; g_seed ^= g_seed >> 17; g_seed ^= g_seed << 5; return g_seed; }
static double ru(void) { return (rnd() >> 8) / 16777216.0; }

// bucket array {u16 count, u16 start} x nb, ending at a no-access page
static unsigned short* guard_alloc(unsigned nb, void** blk)
{
    unsigned bytes = nb * 4, pages = (bytes + 4095) / 4096 + 1;
    unsigned char* p = (unsigned char*)VirtualAlloc(NULL, pages * 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    DWORD old; VirtualProtect(p + (pages - 1) * 4096, 4096, PAGE_NOACCESS, &old);
    *blk = p; return (unsigned short*)(p + (pages - 1) * 4096 - bytes);
}
// ---- a generated fluid, laid out as core+0x248BA0 lays it out: buckets {u16 count, u16 start}, cells grouped by bucket, particles by cell
typedef struct Fluid { unsigned char hash[0x40]; unsigned short* bk; unsigned short* cells; unsigned char* parts; unsigned char plist[8]; unsigned n, nb, nc; float r; void* blk; } Fluid;
static void fluid_free(Fluid* f) { VirtualFree(f->blk, 0, MEM_RELEASE); free(f->cells); free(f->parts); }
static unsigned short hash16(unsigned x, unsigned y, unsigned z) { return (unsigned short)(z * 0x1EEFu + x + y * 0x65u); }

static void fluid_make(Fluid* f, unsigned n, unsigned nb, int wild)
{
    memset(f, 0, sizeof(*f));
    f->n = n; f->nb = nb;
    f->r = (float)(0.05 + 2.0 * ru());
    const double h = f->r * (rnd() % 4 == 0 ? 0.5 + ru() : 1.0);                // cell size; mostly the radius
    const int org[4] = { 0, -3, 32760, (int)(rnd() % 65536) - 32768 };
    const int ox = org[rnd() % 4], oy = org[rnd() % 4], oz = org[rnd() % 4];   // origins near 0 / 65535 test the 16-bit wrap of x-1, y+1, ...
    const int ex = 1 + rnd() % 14, ey = 1 + rnd() % 14, ez = 1 + rnd() % 14;
    float* pos = (float*)malloc(n * 12); int* cc = (int*)malloc(n * 12);
    for (unsigned i = 0; i < n; ++i) {
        float* p = pos + 3 * i; unsigned w = rnd() % 100;
        if (i && w < 12) {                                                    // at the radius from an earlier particle, to within a few ulps
            const float* q = pos + 3 * (rnd() % i); double a = ru() * 6.283185307179586, c = ru() * 2 - 1, s = sqrt(1 - c * c);
            double d = f->r * (1 + (ru() * 2 - 1) * (rnd() & 1 ? 1e-7 : 1e-15));
            p[0] = (float)(q[0] + d * s * cos(a)); p[1] = (float)(q[1] + d * s * sin(a)); p[2] = (float)(q[2] + d * c);
        } else if (i && w < 15) { memcpy(p, pos + 3 * (rnd() % i), 12); }      // the same place as another
        else { p[0] = (float)((ox + ru() * ex) * h); p[1] = (float)((oy + ru() * ey) * h); p[2] = (float)((oz + ru() * ez) * h); }
        if (wild && rnd() % 300 == 0) p[rnd() % 3] = rnd() & 1 ? NAN : INFINITY;
        for (int k = 0; k < 3; ++k) { double v = p[k] / h; cc[3 * i + k] = isfinite(v) && fabs(v) < 1e6 ? (int)floor(v) : 0; }
    }
    // cells in order of first appearance, then grouped by bucket (bucket order, first appearance within the bucket)
    unsigned* cell_of = (unsigned*)malloc(n * 4); unsigned* ckey = (unsigned*)malloc(n * 12 + 12); unsigned* ccount = (unsigned*)calloc(n + 1, 4); unsigned nc = 0;
    for (unsigned i = 0; i < n; ++i) {
        unsigned x = cc[3 * i] & 0xFFFF, y = cc[3 * i + 1] & 0xFFFF, z = cc[3 * i + 2] & 0xFFFF, c = 0;
        for (c = 0; c < nc; ++c) if (ckey[3 * c] == x && ckey[3 * c + 1] == y && ckey[3 * c + 2] == z) break;   // small n: linear is fine
        if (c == nc) { ckey[3 * c] = x; ckey[3 * c + 1] = y; ckey[3 * c + 2] = z; ++nc; }
        cell_of[i] = c; ccount[c]++;
    }
    // a few cells twice in their bucket (the same coordinates in two records): only the first is ever found by a lookup
    unsigned* split = (unsigned*)calloc(nc, 4); unsigned extra = 0;
    if (wild) for (unsigned c = 0; c < nc; ++c) if (ccount[c] >= 2 && rnd() % 40 == 0) { split[c] = 1 + rnd() % (ccount[c] - 1); ++extra; }
    f->nc = nc + extra;
    f->bk = guard_alloc(nb, &f->blk); f->cells = (unsigned short*)malloc((nc + extra) * 10 + 10); f->parts = (unsigned char*)malloc(n * 0x6C + 0x6C);
    memset(f->parts, 0x5A, n * 0x6C);
    unsigned* bcount = (unsigned*)calloc(nb, 4);
    for (unsigned c = 0; c < nc; ++c) bcount[hash16(ckey[3 * c], ckey[3 * c + 1], ckey[3 * c + 2]) % nb] += split[c] ? 2 : 1;
    unsigned run = 0; for (unsigned b = 0; b < nb; ++b) { f->bk[2 * b] = 0; f->bk[2 * b + 1] = bcount[b] ? (unsigned short)run : 0xFFFF; run += bcount[b]; }
    // place the cells and their particles: bucket order, cells by first appearance; a split cell is two records, the first with split[c] particles
    unsigned pn = 0;
    unsigned short* cfill = (unsigned short*)calloc(nb, 2);
    unsigned* list = (unsigned*)malloc(n * 4 + 4);
    for (unsigned b = 0; b < nb; ++b) {
        if (!bcount[b]) continue;
        for (unsigned c = 0; c < nc; ++c) {
            if (hash16(ckey[3 * c], ckey[3 * c + 1], ckey[3 * c + 2]) % nb != b) continue;
            unsigned m = 0; for (unsigned i = 0; i < n; ++i) if (cell_of[i] == c) list[m++] = i;
            unsigned cut[3] = { 0, split[c] ? split[c] : m, m }, pieces = split[c] ? 2 : 1;
            for (unsigned piece = 0; piece < pieces; ++piece) {
                unsigned from = cut[piece], to = pieces == 1 ? m : cut[piece + 1];
                unsigned short* cell = f->cells + 5 * (f->bk[2 * b + 1] + cfill[b]++); f->bk[2 * b]++;
                cell[0] = (unsigned short)ckey[3 * c]; cell[1] = (unsigned short)ckey[3 * c + 1]; cell[2] = (unsigned short)ckey[3 * c + 2];
                cell[3] = (unsigned short)(to - from); cell[4] = (unsigned short)pn;
                for (unsigned q = from; q < to; ++q) { memcpy(f->parts + 0x6C * pn + 4, pos + 3 * list[q], 12); ++pn; }
            }
        }
    }
    free(list);
    *(unsigned short**)(f->hash + 4) = f->bk; *(unsigned short**)(f->hash + 8) = f->bk + 2 * nb; *(unsigned short**)(f->hash + 0x18) = f->cells;
    *(unsigned short*)(f->plist + 2) = (unsigned short)n; *(unsigned char**)(f->plist + 4) = f->parts;
    free(pos); free(cc); free(cell_of); free(ckey); free(ccount); free(split); free(bcount); free(cfill);
}

// statistics only: would the split, as run_parallel did it before the fix, end in an empty chunk [nb, nb)?
static int old_split_has_empty_tail(const Fluid* f, unsigned threads)
{
    unsigned nb = f->nb; unsigned long long total = 0; static unsigned cost[65536];
    for (unsigned b = 0; b < nb; ++b) { unsigned c = 0; for (unsigned q = 0; q < f->bk[2 * b]; ++q) c += f->cells[5 * (f->bk[2 * b + 1] + q) + 3]; cost[b] = c; total += c; }
    unsigned n = g_force_chunks ? g_force_chunks : threads * 4; if (n > NB_MAXCH) n = NB_MAXCH;
    unsigned k = 0, last = 0; unsigned long long acc = 0;
    for (unsigned b = 0; b < nb && k + 1 < n; ++b) { acc += cost[b]; if (acc * n >= (unsigned long long)(k + 1) * total) { ++k; last = b + 1; } }
    return k > 0 && last == nb;
}

// a fault on any thread (the workers too): report where and in which case, then stop
static volatile unsigned g_case, g_case_nb; static unsigned char* volatile g_guard;
static LONG WINAPI on_fault(EXCEPTION_POINTERS* e)
{
    ULONG_PTR at = e->ExceptionRecord->NumberParameters > 1 ? e->ExceptionRecord->ExceptionInformation[1] : 0;
    printf("case %u: FAULT %08lX reading %08lX%s (nb %u)\n", g_case, e->ExceptionRecord->ExceptionCode, (unsigned long)at,
           (unsigned char*)at >= g_guard && (unsigned char*)at < g_guard + 4096 ? " = the first bytes past the bucket array" : "", g_case_nb);
    fflush(stdout); ExitProcess(3);
}

int main(int argc, char** argv)
{
    SetUnhandledExceptionFilter(on_fault);
    if (argc < 2) { puts("usage: par_273_nbr_test <PhysXCore.dll> [cases] [seed]"); return 2; }
    HMODULE m = LoadLibraryExA(argv[1], NULL, DONT_RESOLVE_DLL_REFERENCES);
    if (!m) { printf("cannot load %s\n", argv[1]); return 2; }
    unsigned char* base = (unsigned char*)m;
    { HANDLE fh = CreateFileA(argv[1], GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL); DWORD sz = GetFileSize(fh, NULL); CloseHandle(fh);
      par_273_set_build(sz == 3724640 ? PAR_273_50 : sz == 4146456 ? PAR_273_28 : sz == 5315112 ? PAR_273_57 : -1);
      if (par_273_build() < 0) { printf("not a 2.7.3 core this loader knows (%lu bytes)\n", sz); return 2; }
      printf("core %lu bytes, build %d\n", sz, par_273_build()); }
    g_base = base;
    void** alloc_var = *(void***)(base + R273(g_alloc_loads[0]) + 2);
    { DWORD old; VirtualProtect(alloc_var, 4, PAGE_READWRITE, &old); *alloc_var = &g_fa; }
    for (g_ncopies = 0; g_ncopies < NB_MAXW; ++g_ncopies) if (!(g_copy[g_ncopies] = make_copy(&g_slot[g_ncopies]))) break;
    g_orig = (nb_fn)(base + NB_FN);
    const unsigned cases = argc > 2 ? (unsigned)atoi(argv[2]) : 2000; if (argc > 3) g_seed = (unsigned)atoi(argv[3]) * 2654435761u + 1;
    unsigned long bad = 0, used = 0, grew = 0, skipped = 0, tail_empty = 0, entries = 0;
    for (unsigned t = 0; t < cases; ++t) {
        const unsigned nbs[] = { 1, 2, 7, 64, 1024, 1024, 4093, 65535 };
        unsigned nb = rnd() % 5 == 0 ? 1 + rnd() % 3000 : nbs[rnd() % 8];
        unsigned n = 1 + (rnd() % 4 == 0 ? rnd() % 6000 : rnd() % 700);
        Fluid f; fluid_make(&f, n, nb, 0);
        g_case = t; g_case_nb = nb; g_guard = (unsigned char*)(f.bk + 2 * nb);
        g_ctl->threads = 2 + rnd() % 11;
        g_force_chunks = rnd() % 3 == 0 ? 0 : 1 + rnd() % NB_MAXCH;
        // the game's list: a capacity it may have grown to in earlier steps (small ones make the original grow during the call)
        const unsigned caps[] = { 2, 64, 1 << 12, 1 << 16, 1 << 20, 1 << 22 };
        unsigned cap0 = caps[rnd() % 6];
        Out a = { 0, cap0, (unsigned short*)malloc(cap0) }, b = { 0, cap0, (unsigned short*)malloc(cap0) };
        tail_empty += old_split_has_empty_tail(&f, (unsigned)g_ctl->threads);
        g_orig(f.hash, NULL, &a, f.plist, f.r);
        unsigned k = run_parallel(f.hash, f.plist, f.r);                 // what nb_hook_inner does in normal mode
        if (k && nb_exact(k, b.cap)) { merge(&b, k); ++used; } else { g_orig(f.hash, NULL, &b, f.plist, f.r); if (k) ++grew; else ++skipped; }
        entries += a.count / 2;
        if (a.count != b.count || a.cap != b.cap || memcmp(a.data, b.data, a.count)) {
            if (bad++ < 5) printf("case %u: DIFFER n %u nb %u count %u / %u cap %u / %u chunks %u\n", t, n, nb, b.count, a.count, b.cap, a.cap, k);
        }
        free(a.data); free(b.data); fluid_free(&f);
    }
    printf("%u cases, %lu neighbour entries: %lu differ; threaded result used %lu, left to the original %lu (a buffer grew) and %lu (small); "
           "%lu would have ended in an empty chunk before the bounds fix\n", cases, entries, bad, used, grew, skipped, tail_empty);
    return bad ? 1 : 0;
}

// what par_273.c needs from the rest of the loader (its install path is never called here)
void par_273_dyn_install(unsigned char* base, const char* dir) { (void)base; (void)dir; }
void par_273_coll_install(unsigned char* base, const char* dir) { (void)base; (void)dir; }
void* par_sdk(void) { return NULL; }
