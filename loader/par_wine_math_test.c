// par_wine_math_test.c - compares par_wine_math.c with Wine's msvcr80 _CIsqrt and floor, bit for bit (the result and the rest of the x87 stack), and
// times both. Not part of the loader. Run it with the Wine the game uses (Darkest of Days: Proton 7.0), in a prefix of its own:
//   par_wine_math_test.exe [millions of values]
#define PAR_WINE_MATH_TEST
#include <stdio.h>
#include <stdlib.h>
#include "par_wine_math.c"

static unsigned g_seed = 777;
static unsigned rnd(void) { g_seed ^= g_seed << 13; g_seed ^= g_seed >> 17; g_seed ^= g_seed << 5; return g_seed; }
static double ms(void) { LARGE_INTEGER t, f; QueryPerformanceCounter(&t); QueryPerformanceFrequency(&f); return t.QuadPart * 1e3 / f.QuadPart; }
static double bits(unsigned hi, unsigned lo) { unsigned long long v = (unsigned long long)hi << 32 | lo; double d; memcpy(&d, &v, 8); return d; }
static double value(void)
{
    switch (rnd() % 10) {
    case 0: return bits(rnd(), rnd());                                            // any bit pattern (NaNs, infinities, denormals, negatives)
    case 1: return bits(rnd() & 0x000FFFFF, rnd());                               // denormal or zero
    case 2: { double v[] = { 0.0, -0.0, 1.0, 4.0, 2.0, 0.5, 1e308, 1.7976931348623157e308, 2.2250738585072014e-308, -1.0 }; return v[rnd() % 10]; }
    case 3: return (double)(int)(rnd() % 2000001 - 1000000) + (rnd() % 4) * 0.25;  // near integers (floor)
    case 4: return -((double)(rnd() % 100000) / (1 + rnd() % 1000));
    default: return bits(0x3F000000 + rnd() % 0x02000000, rnd()) ;                // positive, around 1e-5 .. 1e5: what the game takes roots of
    }
}
// _CIsqrt with x in st0 and o1, o2 below it, under control word cw; out: st0, st1, st2 afterwards
static __declspec(noinline) void call_ci(void* fn, double x, double o1, double o2, unsigned short cw, double* out)
{
    unsigned short old;
    __asm {
        fnstcw old
        fninit
        fldcw  cw
        fld    o2
        fld    o1
        fld    x
        call   fn
        mov    eax, out
        fstp   qword ptr [eax]
        fstp   qword ptr [eax + 8]
        fstp   qword ptr [eax + 16]
        fnclex
        fldcw  old
    }
}
typedef double (__cdecl *floor_fn)(double);
// a bare call, for timing: x in st0, the result back (the game's control word must already be set)
static __declspec(noinline) double call_one(void* fn, double x)
{
    double r;
    __asm {
        fld   x
        call  fn
        fstp  r
    }
    return r;
}

int main(int argc, char** argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    const unsigned n = argc > 1 ? (unsigned)(atof(argv[1]) * 1e6) : 20000000u;
    HMODULE nt = GetModuleHandleA("ntdll.dll");
    const char* (__cdecl *ver)(void) = nt ? (const char* (__cdecl*)(void))GetProcAddress(nt, "wine_get_version") : NULL;
    HMODULE crt = LoadLibraryA("msvcr80.dll");
    if (!crt) { puts("msvcr80.dll not found"); return 2; }
    printf("Wine %s, msvcr80 %s\n", ver ? ver() : "(not Wine)", memcmp((char*)crt + 0x40, "Wine builtin DLL", 16) ? "not Wine's builtin" : "Wine builtin");
    g_wm_sqrt_orig = (void*)GetProcAddress(crt, "_CIsqrt"); g_wm_floor_orig = (void*)GetProcAddress(crt, "floor");
    const int sse41 = wm_sse41();
    unsigned short cws[] = { 0x027F, 0x027F, 0x027F, 0x027F, 0x037F, 0x067F, 0x0A7F, 0x0E7F, 0x007F, 0x027E };
    if (getenv("WM_CW")) for (int k = 0; k < 10; ++k) cws[k] = (unsigned short)strtoul(getenv("WM_CW"), 0, 16);
    unsigned long long bad_s = 0, bad_f = 0, fast_s = 0;
    for (unsigned i = 0; i < n; ++i) {
        const double x = value(), o1 = value(), o2 = rnd() & 1 ? value() : 1.0;
        const unsigned short cw = cws[rnd() % 10];
        if (cw == 0x027E) continue;                                               // an unmasked exception would trap in both; not tested
        double a[3], b[3];
        call_ci(g_wm_sqrt_orig, x, o1, o2, cw, a);
        call_ci((void*)wm_cisqrt, x, o1, o2, cw, b);
        // the other registers: Wine stores them as doubles and back; they are doubles here, so they must come back the same in both
        if (memcmp(a, b, sizeof a)) { if (bad_s++ < 8) { unsigned long long u[6]; memcpy(u, a, 24); memcpy(u + 3, b, 24);
            printf("sqrt differs: x %.17g cw %04X\n  Wine %016llX %016llX %016llX\n  here %016llX %016llX %016llX\n", x, cw, u[0], u[1], u[2], u[3], u[4], u[5]); } }
        { unsigned long long v; memcpy(&v, &x, 8); unsigned hi = (unsigned)(v >> 32); fast_s += cw == 0x027F && hi - 0x00100000u < 0x7FE00000u; }
        if (sse41) {
            const double fa = ((floor_fn)g_wm_floor_orig)(x), fb = ((floor_fn)(void*)wm_floor)(x);
            if (memcmp(&fa, &fb, 8)) { if (bad_f++ < 8) printf("floor differs: x %.17g -> %.17g / %.17g\n", x, fa, fb); }
        }
    }
    printf("_CIsqrt: %u values, %llu took the fast path, %llu differ (must be 0); floor%s: %llu differ (must be 0)\n", n, fast_s, bad_s,
           sse41 ? "" : " (no SSE4.1: not tested)", bad_f);
    puts("timing...");
    {   // timing, positive arguments, the game's control word
        double out[3]; const int N = 2000000; volatile double sink = 0;
        unsigned short old, cw = 0x027F; __asm { fnstcw old
                                                    fninit
                                                    fldcw cw }
        double t0 = ms(); for (int i = 0; i < N; ++i) sink += call_one(g_wm_sqrt_orig, 1.0 + i);
        double t1 = ms(); for (int i = 0; i < N; ++i) sink += call_one((void*)wm_cisqrt, 1.0 + i);
        __asm fldcw old
        (void)out;
        double t2 = ms(); for (int i = 0; i < N; ++i) sink += ((floor_fn)g_wm_floor_orig)(i * 0.37 - 5e5);
        double t3 = ms(); if (sse41) for (int i = 0; i < N; ++i) sink += ((floor_fn)(void*)wm_floor)(i * 0.37 - 5e5);
        double t4 = ms();
        printf("per call: _CIsqrt Wine %.1f ns, fast %.1f ns; floor Wine %.1f ns, fast %.1f ns\n", (t1 - t0) * 1e6 / N, (t2 - t1) * 1e6 / N, (t3 - t2) * 1e6 / N, (t4 - t3) * 1e6 / N);
    }
    return bad_s || bad_f;
}
