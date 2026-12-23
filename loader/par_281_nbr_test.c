// par_281_nbr_test.c - compares par_281_nbr.c with the neighbour search of a 2.8.1.57 or 2.8.1.58 PhysXCore.dll (the core's own code, core+0x248C20)
// on generated fluids, byte for byte (count, capacity, data), and times both. Not part of the loader.
// Build (Linux, as build.sh, with -msse2): clang-cl ... par_281_nbr_test.c
//   par_281_nbr_test.exe <PhysXCore.dll> [cases] [seed]        compare
//   par_281_nbr_test.exe <PhysXCore.dll> time [particles]       time the original, the C version on one thread and on 12 threads
#define PAR_281_NBR_TEST
static int g_ignore_amb;
#define NB_IGNORE_AMB g_ignore_amb
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "par_281_nbr.c"

static unsigned g_seed = 4242;
static unsigned rnd(void) { g_seed ^= g_seed << 13; g_seed ^= g_seed >> 17; g_seed ^= g_seed << 5; return g_seed; }
static double ru(void) { return (rnd() >> 8) / 16777216.0; }
static double ms(void) { LARGE_INTEGER t, f; QueryPerformanceCounter(&t); QueryPerformanceFrequency(&f); return t.QuadPart * 1e3 / f.QuadPart; }

// the allocator the core reaches through its global (alloc at vtable +8, free at +14h, thiscall)
static unsigned long g_allocs, g_frees;
static void* __fastcall fa_alloc(void* self, void* edx, size_t size, int type) { ++g_allocs; void* p = malloc(size ? size : 1); memset(p, 0xCD, size); return p; }
static void  __fastcall fa_free(void* self, void* edx, void* p) { ++g_frees; free(p); }
static void* g_fa_vt[8] = { 0, 0, (void*)fa_alloc, 0, 0, (void*)fa_free, 0, 0 };
static struct { void** vt; } g_fa = { g_fa_vt };

static int run_serial(void (*fn)(void*, unsigned), void* ctx, unsigned n) { for (unsigned i = 0; i < n; ++i) fn(ctx, i); return 1; }
static struct { void (*fn)(void*, unsigned); void* ctx; unsigned n; volatile LONG next; unsigned short cw; unsigned csr; } g_job;
static DWORD WINAPI th_main(LPVOID p)
{
    { unsigned short cw = g_job.cw; __asm { fldcw cw } _mm_setcsr(g_job.csr); }
    for (;;) { LONG i = InterlockedIncrement(&g_job.next) - 1; if ((unsigned)i >= g_job.n) return 0; g_job.fn(g_job.ctx, (unsigned)i); }
}
static int g_nthreads = 12;
static int run_threads(void (*fn)(void*, unsigned), void* ctx, unsigned n)
{
    g_job.fn = fn; g_job.ctx = ctx; g_job.n = n; g_job.next = 0;
    { unsigned short cw; __asm { fnstcw cw } g_job.cw = cw; g_job.csr = _mm_getcsr(); }
    HANDLE h[64]; int k = g_nthreads - 1;
    for (int i = 0; i < k; ++i) h[i] = CreateThread(NULL, 1 << 20, th_main, NULL, 0, NULL);
    th_main(NULL);
    WaitForMultipleObjects((DWORD)k, h, TRUE, INFINITE); for (int i = 0; i < k; ++i) CloseHandle(h[i]);
    return 1;
}

// ---- a generated fluid, laid out as core+0x248BA0 lays it out: buckets {u16 count, u16 start}, cells grouped by bucket, particles by cell
typedef struct Fluid { unsigned char hash[0x40]; unsigned short* bk; unsigned short* cells; unsigned char* parts; unsigned char plist[8]; unsigned n, nb, nc; float r; } Fluid;
static void fluid_free(Fluid* f) { free(f->bk); free(f->cells); free(f->parts); }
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
    f->bk = (unsigned short*)malloc(nb * 4); f->cells = (unsigned short*)malloc((nc + extra) * 10 + 10); f->parts = (unsigned char*)malloc(n * 0x6C + 0x6C);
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

int main(int argc, char** argv)
{
    if (argc < 2) { puts("usage: par_281_nbr_test <PhysXCore.dll> [cases] [seed] | time [particles]"); return 2; }
    HMODULE m = LoadLibraryExA(argv[1], NULL, DONT_RESOLVE_DLL_REFERENCES);
    if (!m) { printf("cannot load %s\n", argv[1]); return 2; }
    unsigned char* base = (unsigned char*)m;
    if (!nb_code_ok(base)) { puts("code signature mismatch: not the neighbour search this was written for"); return 2; }
    void** alloc_var = *(void***)(base + NB_RVA + k_alloc_at[0]);
    { DWORD old; VirtualProtect(alloc_var, 4, PAGE_READWRITE, &old); *alloc_var = &g_fa; }
    const nb_fn orig = (nb_fn)(base + NB_RVA);
    { unsigned short cw; __asm { fnstcw cw } printf("x87 control word %04X, MXCSR %08X, modes ok %d\n", cw, _mm_getcsr(), nb_modes_ok()); }

    if (argc > 2 && !strcmp(argv[2], "time")) {
        unsigned n = argc > 3 ? (unsigned)atoi(argv[3]) : 8000; Fluid f; fluid_make(&f, n, 1024, 0);
        NbOut a = { 0, 1 << 22, (unsigned short*)fa_alloc(NULL, NULL, 1 << 22, 0) }, b = a; b.data = (unsigned short*)fa_alloc(NULL, NULL, 1 << 22, 0);
        double t0 = ms(); int reps = 0; while (ms() - t0 < 2000) { orig(f.hash, NULL, &a, f.plist, f.r); ++reps; }
        double to = (ms() - t0) / reps;
        t0 = ms(); int r1 = 0; while (ms() - t0 < 2000) { unsigned k = nb_search(f.hash, f.plist, f.r, 1, run_serial); nb_merge(&b, k, &g_fa); ++r1; }
        double t1 = (ms() - t0) / r1;
        t0 = ms(); int r2 = 0; while (ms() - t0 < 2000) { unsigned k = nb_search(f.hash, f.plist, f.r, 48, run_threads); nb_merge(&b, k, &g_fa); ++r2; }
        double t2 = (ms() - t0) / r2;
        printf("%u particles, %u cells, %u neighbour entries: original %.3f ms, C one thread %.3f ms, 12 threads %.3f ms (with thread start-up), same %d\n",
               n, f.nc, a.count / 2, to, t1, t2, a.count == b.count && !memcmp(a.data, b.data, a.count));
        return 0;
    }

    g_ignore_amb = GetEnvironmentVariableA("NBR_IGNORE_AMB", NULL, 0) > 0;
    const unsigned cases = argc > 2 ? (unsigned)atoi(argv[2]) : 2000; if (argc > 3) g_seed = (unsigned)atoi(argv[3]) * 2654435761u + 1;
    unsigned long bad = 0, fell = 0, grew = 0, amb = 0, entries = 0;
    for (unsigned t = 0; t < cases; ++t) {
        const unsigned nbs[] = { 1, 2, 7, 64, 1024, 1024, 4093, 65535 };
        unsigned nb = rnd() % 5 == 0 ? 1 + rnd() % 3000 : nbs[rnd() % 8];
        unsigned n = 1 + (rnd() % 4 == 0 ? rnd() % 6000 : rnd() % 700);
        Fluid f; fluid_make(&f, n, nb, 1);
        const unsigned caps[] = { 2, 4, 6, 64, 1000, 1 << 12, 1 << 16, 1 << 20 };
        unsigned cap0 = rnd() % 3 == 0 ? 2 + 2 * (rnd() % 4000) : caps[rnd() % 8];
        NbOut a = { 12345, cap0, (unsigned short*)fa_alloc(NULL, NULL, cap0, 0) }, b = { 777, cap0, (unsigned short*)fa_alloc(NULL, NULL, cap0, 0) };
        const unsigned want = 1 + rnd() % 64;
        orig(f.hash, NULL, &a, f.plist, f.r);
        unsigned k = nb_search(f.hash, f.plist, f.r, want, t & 1 ? run_threads : run_serial);
        int any_amb = 0; for (unsigned i = 0; i < k; ++i) any_amb |= g_nch[i].amb;
        amb += any_amb; grew += a.cap != cap0; entries += a.count / 2;
        if (!k || !nb_merge(&b, k, &g_fa)) { ++fell; if (k) { /* left to the original: nothing written */ if (b.count != 777 || b.cap != cap0) { ++bad; printf("case %u: fallback wrote out\n", t); } } }
        else if (a.count != b.count || a.cap != b.cap || memcmp(a.data, b.data, a.count)) {
            if (bad++ < 10) printf("case %u: DIFFER n %u nb %u cap0 %u: count %u / %u cap %u / %u chunks %u\n", t, n, nb, cap0, b.count, a.count, b.cap, a.cap, k);
        }
        fa_free(NULL, NULL, a.data); fa_free(NULL, NULL, b.data); fluid_free(&f);
    }
    printf("%u cases, %lu neighbour entries: %lu differ, %lu left to the original (empty, or grew with a pair between the two thresholds), "
           "%lu grew the buffer, %lu had pairs between the 53-bit and the float threshold\n", cases, entries, bad, fell, grew, amb);
    return bad ? 1 : 0;
}
