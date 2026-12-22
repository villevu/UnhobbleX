// sph_pairs_test.c - compares par_bl2_sph_pairs.c with the original code of the PhysXCore.dll of The Bureau, Borderlands 2, Arkham City, Alice: Madness Returns or
// Borderlands: The Pre-Sequel, bit for bit, and times both.
// Not part of the loader.  Build (Linux, as build.sh): clang-cl ... sph_pairs_test.c ; run: sph_pairs_test.exe <PhysXCore.dll> [seconds] [sse] [seed] [helping threads]
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <math.h>
#include "par_bl2_sph_pairs.c"
static ParCtl g_c; ParCtl* g_ctl = &g_c;
void logf_(const char* f, ...) { va_list a; va_start(a, f); vprintf(f, a); va_end(a); puts(""); }
static unsigned g_seed = 12345;
static unsigned rnd(void) { g_seed ^= g_seed << 13; g_seed ^= g_seed >> 17; g_seed ^= g_seed << 5; return g_seed; }
static float rf(float a, float b) { return a + (b - a) * (float)(rnd() >> 8) / 16777216.0f; }
static double ms(void) { LARGE_INTEGER t, f; QueryPerformanceCounter(&t); QueryPerformanceFrequency(&f); return t.QuadPart * 1e3 / f.QuadPart; }
static const struct { unsigned cell, alloc, free, table; } cores[] = { { 0x08EE00, 0x2C8F3C, 0x2C90DC, 0x2B8B88 }, { 0x0A8E00, 0x35D5F8, 0x35D5FC, 0x34B5D8 }, { 0x08C830, 0x2C3BD4, 0x2C3D74, 0x2B3A80 }, { 0x0656E0, 0x35E788, 0x35E78C, 0x34BAC8 }, { 0x08C920, 0x2C32D4, 0x2C3474, 0x2B4A80 } };
static void* g_fn;
static void rounding(unsigned csr) { unsigned short cw = (unsigned short)(0x7F | (csr >> 13 & 3) << 10); if (rnd() & 1) cw |= 0x200; _mm_setcsr(csr); __asm { fldcw cw } }       // the old unit too (two of the cores take square roots with it), with 24 or 53 bits
static void original(unsigned flag, void* obj, void* cell, const void* A, const void* B, const void* pb)
{
    unsigned a[5] = { flag, (unsigned)(size_t)obj, (unsigned)(size_t)cell, (unsigned)(size_t)A, (unsigned)(size_t)B }; void* fn = g_fn;
    __asm {
        mov edi, pb
        push dword ptr [a + 16]
        push dword ptr [a + 12]
        push dword ptr [a + 8]
        push dword ptr [a + 4]
        push dword ptr [a]
        call fn
        xor eax, eax
        xor ecx, ecx
        xor edx, edx
    }
}

enum { MAXP = 30000 };
static __declspec(align(64)) unsigned char pa[MAXP * 64 + 64], pb_[MAXP * 64 + 64], pc[MAXP * 64 + 64];
static float par[32]; static unsigned short cell[8], A[56], B[0xC8];
static const float odd[] = { 0, -0.f, 1e-40f, 1e9f, -3e30f, .5f, 1e-20f, -1 };

// The cell has 3 x 3 x 3 parts, the outer ones as wide as a bucket, and around it are 98 parts of its neighbours; where they are follows from the table of the core (5 x 5 x 5 places).
static const unsigned char part_at[27] = { 31,33,32,41,43,42,36,38,37,81,83,82,91,93,92,86,88,87,56,58,57,66,68,67,61,63,62 },
    near_at[98] = { 6,8,7,16,18,17,11,13,12,106,108,107,116,118,117,111,113,112,26,28,27,76,78,77,51,53,52,46,48,47,96,98,97,71,73,72,30,40,35,80,90,85,55,65,60,34,44,39,84,94,89,59,69,64,1,3,2,101,103,102,
                    21,23,22,121,123,122,5,15,10,105,115,110,9,19,14,109,119,114,25,75,50,45,95,70,29,79,54,49,99,74,0,4,20,24,100,104,120,124 };
static void width(int at, float size, float h, float* lo, float* hi) { float q[6] = { -h, 0, h, size - h, size, size + h }; *lo = q[at]; *hi = q[at + 1]; }
static int real_counts(int own, int near_, float size, float h)           // evenly filled
{
    float v[125], lo, hi, so = 0, sn = 0; for (int i = 0; i < 125; ++i) { v[i] = 1; for (int d = 25; d; d /= 5) { width(i / d % 5, size, h, &lo, &hi); v[i] *= hi - lo; } }
    for (int k = 0; k < 27; ++k) so += v[part_at[k]]; for (int e = 0; e < 98; ++e) sn += v[near_at[e]];
    int n = cell[4], left = own, total = 0; for (int k = 0; k < 27; ++k) { int m = k == 26 ? left : (int)(own * v[part_at[k]] / so); left -= m; A[k] = (unsigned short)m; A[27 + k] = (unsigned short)n; n += m; }
    for (int e = 0; e < 98; ++e) { int m = (int)(near_ * v[near_at[e]] / sn + .5f); B[e] = (unsigned short)m; B[0x62 + e] = (unsigned short)n; n += m; total = m > total ? m : total; } B[0xC4] = (unsigned short)total; return n;
}

// One cell with its parts, and the parts of its neighbours; real: where they would be in the game, otherwise anywhere.
static int make(int c, int own, int near_, float size, float h, int real)
{
    int n = 0; memset(A, 0, sizeof(A)); memset(B, 0, sizeof(B)); float o = c % 4 ? rf(-40, 40) : 0;
    cell[3] = (unsigned short)own; cell[4] = (unsigned short)(c % 5 ? 0 : rnd() % 50); n = cell[4];
    for (int k = 0; k < 27; ++k) { int left = own, m; for (int q = 0; q < k; ++q) left -= A[q]; m = k == 26 ? left : c % 3 == 0 ? (int)(rnd() % (left + 1)) : own / 27; if (c % 7 == 0 && k < 26 && rnd() % 2) m = 0; A[k] = (unsigned short)m; A[27 + k] = (unsigned short)n; n += m; }
    int total = 0; for (int e = 0; e < 98; ++e) { int m = near_ ? (int)(rnd() % (2 * near_ / 98 + 2)) : 0; if (c % 6 == 0 && rnd() % 2) m = 0; if (c % 10 == 0 && e % 30 == 0 && near_) m = 130; if (n + m > MAXP) m = 0; B[e] = (unsigned short)m; B[0x62 + e] = (unsigned short)n; n += m; total = m > total ? m : total; } B[0xC4] = (unsigned short)total;
    if (real) n = real_counts(own, near_, size, h);
    float big = c % 8 == 0 ? h * .3f : size;
    for (int i = 0; i < n; ++i) {
        float* f = (float*)(pa + i * 64); unsigned short* b = (unsigned short*)(pa + i * 64 + 0x30); int out = i >= cell[4] + own;
        for (int k = 0; k < 3; ++k) { f[k] = o + rf(out ? -h : 0, out ? big + h : big); b[k] = (unsigned short)(int)floorf(f[k] / h); f[4 + k] = rf(-5, 5); f[8 + k] = rf(-1, 1); }
        if (real) { int at = 0; for (int k = 0; k < 27; ++k) if (i >= A[27 + k] && i < A[27 + k] + A[k]) at = part_at[k]; for (int e = 0; e < 98; ++e) if (i >= B[0x62 + e] && i < B[0x62 + e] + B[e]) at = near_at[e];
            float lo, hi; int d = 25; for (int k = 0; k < 3; ++k, d /= 5) { width(at / d % 5, size, h, &lo, &hi); f[k] = o + rf(lo, hi); b[k] = (unsigned short)(int)floorf(f[k] / h); } }
        f[3] = rf(.5f, 900); f[7] = rf(0, 1); f[14] = rf(-30, 200); f[11] = 7; b[3] = (unsigned short)rnd(); f[15] = 3;
        if (c % 9 == 0 && i && rnd() % 8 == 0) memcpy(f, pa + (rnd() % i) * 64, 12);                                   // the same place as another one
        if (c % 11 == 0 && rnd() % 30 == 0) { float v = rnd() % 5 ? odd[rnd() % 8] : (float)sqrt(-1.0); int at[] = { 0, 1, 2, 3, 4, 5, 6, 8, 9, 10, 14 }; f[at[rnd() % 11]] = v; }
        if (c % 13 == 0 && rnd() % 5 == 0) b[rnd() % 3] = (unsigned short)rnd();
    }
    float s = c % 3 ? 1.f : rf(.001f, 1000); memset(par, 0, sizeof(par));
    par[P_H2] = h * h; par[P_SCALE] = s; par[P_H] = h * sqrtf(s); par[P_A] = h * h * s; par[P_B] = rf(.1f, 30); par[P_PRESS] = rf(-2, 2); par[P_VISC] = rf(0, 3); par[P_MASS] = rf(.001f, 2);
    if (c % 17 == 0) par[P_H2] *= 4;
    return n;
}
static int same(const float* a, const float* b, int n) { for (int i = 0; i < n; ++i) if (memcmp(a + i, b + i, 4) && !(a[i] != a[i] && b[i] != b[i])) return 0; return 1; }
static const unsigned* g_table; static void* g_obj_b[2] = { 0, pb_ };

typedef struct Many { int n; volatile LONG bad, runs; } Many;
static DWORD WINAPI many(void* a)                                          // several threads at once, each with its own particles
{
    Many* q = (Many*)a; unsigned char* m = (unsigned char*)malloc(q->n * 64 + 64); unsigned char* p = (unsigned char*)(((size_t)m + 63) & ~(size_t)63); void* obj[2] = { 0, p };
    for (int i = 0; i < 6; ++i) { memcpy(p, pa, q->n * 64); if (!par_sph_pairs(1, obj, cell, A, B, par, g_table) || !same((float*)p, (float*)pb_, q->n * 16)) _InterlockedIncrement(&q->bad); _InterlockedIncrement(&q->runs); }
    free(m); return 0;
}

static volatile LONG g_stop, g_helpers; static volatile unsigned g_csr = 0x1F80; void par_sph_pairs_help(void);
static DWORD WINAPI helper(void* a) { _InterlockedIncrement(&g_helpers); while (!g_stop) { _mm_setcsr(g_csr); for (int i = 0; i < 50; ++i) { par_sph_pairs_help(); _mm_pause(); } } _InterlockedDecrement(&g_helpers); return 0; }

int main(int argc, char** argv)
{
    HMODULE o = argc > 1 ? LoadLibraryExA(argv[1], NULL, DONT_RESOLVE_DLL_REFERENCES) : NULL; if (!o) { printf("cannot load the DLL\n"); return 2; }
    static const unsigned char sig[] = { 0x8B, 0x54, 0x24, 0x0C, 0x0F, 0xB7, 0x42, 0x06, 0x8B, 0x4C, 0x24, 0x14, 0x83, 0xEC }; int w = 0;
    const int ncores = (int)(sizeof(cores) / sizeof(cores[0]));
    while (w < ncores && memcmp((char*)o + cores[w].cell, sig, sizeof(sig))) ++w; if (w == ncores) { printf("unknown core\n"); return 2; }
    g_fn = (char*)o + cores[w].cell; *(void**)((char*)o + cores[w].alloc) = (void*)malloc; *(void**)((char*)o + cores[w].free) = (void*)free; g_table = (const unsigned*)((char*)o + cores[w].table);
    double secs = argc > 2 ? atof(argv[2]) : 20; if (argc > 4) g_seed = atoi(argv[4]) | 1;
    par_sph_pairs_init(); if (argc > 3 && !strcmp(argv[3], "sse")) g_lanes = 4; int hn = argc > 5 ? atoi(argv[5]) : 0; for (int i = 0; i < hn; ++i) CloseHandle(CreateThread(NULL, 0, helper, NULL, 0, NULL)); printf("core %d, %d lanes, %d helpers\n", w, g_lanes, hn);
    void* objc[2] = { 0, pc }; long long around = 0, cases = 0, bad = 0, dense = 0, moved = 0, refused = 0; int said = 0;
    for (double end = ms() + secs * 1000; ms() < end; ++cases) {
        int c = (int)cases, own = c % 4 == 0 ? rnd() % 100 : c % 4 == 1 ? rnd() % 3000 : c % 4 == 2 ? 0 : rnd() % 600, nr = c % 5 == 0 ? 0 : c % 5 < 3 ? rnd() % 95 : rnd() % 4000; float h = rf(.05f, 2); unsigned flag = rnd() & 1;
        if (c % 4 == 2) own = 27 + rnd() % 70;
        int n = make(c, own, nr, h * rf(2.2f, 6), h, rnd() & 1); memcpy(pb_, pa, n * 64); memcpy(pc, pa, n * 64);
        rounding(hn ? 0x1F80 : 0x1F80 | (c % 3 == 1 ? 0x8040 : 0) | (c % 19 == 0 ? (rnd() & 3) << 13 : 0));       // helpers use the normal rounding
        original(flag, g_obj_b, cell, A, B, par); int did = par_sph_pairs(flag, objc, cell, A, B, par, g_table); rounding(0x1F80);
        if (!did) { ++refused; continue; }
        dense += own > 100 || B[0xC4] > 100; { unsigned q = 0; for (int e = 0; e < 98; ++e) q += B[e]; around += (own > 100 || B[0xC4] > 100) && (int)q > own; }
        for (int i = 0; i < n; ++i) { moved += memcmp(pa + i * 64, pb_ + i * 64, 64) != 0; if (!same((float*)(pb_ + i * 64), (float*)(pc + i * 64), 16)) { ++bad; if (said++ < 4) for (int k = 0; k < 16; ++k) if (!same((float*)(pb_ + i * 64) + k, (float*)(pc + i * 64) + k, 1))
            printf("case %d (pass %u, own %d, neighbours %d) particle %d +%02X: %08X %08X\n", c, flag, own, B[0xC4], i, k * 4, ((unsigned*)(pb_ + i * 64))[k], ((unsigned*)(pc + i * 64))[k]); } }
    }
    printf("%lld cells (%lld dense, %lld of them with more neighbours than particles, %lld left to the original), %lld particles changed, %lld differ\n", cases, dense, around, refused, moved, bad);
    Many q = { make(1, 1500, 2000, 4, 1, 1) }; memcpy(pb_, pa, q.n * 64); original(1, g_obj_b, cell, A, B, par); HANDLE h[12];
    for (int i = 0; i < 12; ++i) h[i] = CreateThread(NULL, 0, many, &q, 0, NULL); WaitForMultipleObjects(12, h, TRUE, INFINITE); printf("12 threads at once: %ld cells, %ld differ\n", q.runs, q.bad); bad += q.bad;
    static const struct { int own, near_; float size; } t[] = { { 2950, 0, 4 }, { 2950, 0, 6 }, { 2950, 0, 9 }, { 2950, 0, 14 }, { 2950, 900, 6 }, { 500, 3000, 6 }, { 90, 90, 3 }, { 20, 60, 3 } };
    for (int k = 0; k < 8; ++k) for (unsigned flag = 0; flag < 2; ++flag) {       // always another cell: the processor would learn the branches of a small one by heart
        double a, to = 0, tn = 0; unsigned long long close_ = 0; int runs = 0;
        for (double end = ms() + 300; ms() < end || runs < 5; ++runs) {
            int n = make(1, t[k].own, t[k].near_, t[k].size, 1, 1); memcpy(pb_, pa, n * 64); memcpy(pc, pa, n * 64);
            if (runs < 3) for (int i = 0; i < t[k].own; ++i) for (int j = i + 1; j < t[k].own; ++j) { float *x = (float*)(pa + i * 64), *y = (float*)(pa + j * 64), d = (x[0]-y[0])*(x[0]-y[0]) + (x[1]-y[1])*(x[1]-y[1]) + (x[2]-y[2])*(x[2]-y[2]); close_ += d < 1; }
            a = ms(); original(flag, g_obj_b, cell, A, B, par); to += ms() - a; a = ms(); par_sph_pairs(flag, objc, cell, A, B, par, g_table); tn += ms() - a;
        }
        printf("%4d particles, %4d neighbours, pass %u, %5.1f close ones for each: original %7.2f us, new %7.2f us, %.2f times as fast\n", t[k].own, t[k].near_, flag, 2.0 * close_ / 3 / t[k].own, to / runs * 1000, tn / runs * 1000, to / tn);
    }
    g_stop = 1; while (g_helpers) Sleep(1);
    return bad || !moved || !dense || !around || refused;
}
