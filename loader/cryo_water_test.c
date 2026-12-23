// cryo_water_test.c - runs par_273_dyn.c (density, force, integration) on made-up water, compares every particle with the original code of Cryostasis' PhysXCore.dll
// (2.7.3.28 or 2.7.3.50), bit for bit, and times both; "pool" tests only the hand-over of the tasks: each must run once, in its own phase, with the caller's control word.
// Not part of the loader.  Build (Linux, as build.sh): clang-cl ... cryo_water_test.c ; run: cryo_water_test.exe <PhysXCore.dll> <threads> <particles> <steps> [gap ms]
// [busy threads] [1: time the phases] or cryo_water_test.exe pool <helpers> <busy threads> <seconds> [1: spin with more threads than CPUs]
#include "par_273_dyn.c"
#include <stdarg.h>
#include <math.h>
static ParCtl g_c; ParCtl* g_ctl = &g_c;
void logf_(const char* f, ...) { va_list a; va_start(a, f); vprintf(f, a); va_end(a); puts(""); }
static int g_core; int par_273_build(void) { return g_core; }
unsigned par_273_rva(unsigned rva) { return rva + (g_core == PAR_273_28 ? 0xC600 : 0); }            // the SPH passes (g_28 in par_273.c)
static unsigned seed = 4711;
static unsigned rnd(void) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed; }
static float rf(float a, float b) { return a + (b - a) * (float)(rnd() >> 8) / 16777216.0f; }
static double us(void) { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart / g_qpf; }
static DWORD WINAPI busy(LPVOID p) { volatile double x = 1; for (;;) x = x * 1.0000001; }
static int cmpd(const void* a, const void* b) { double x = *(double*)a, y = *(double*)b; return x < y ? -1 : x > y; }
static volatile LONG ran[DY_MAXF], wrong, badcw; static volatile unsigned cur; static unsigned want[DY_MAXF];
static void job(unsigned c) { unsigned p = cur; unsigned short cw; __asm { fnstcw cw } if (cw != g_cw || (_mm_getcsr() & 0xFFC0) != (g_csr & 0xFFC0)) InterlockedIncrement(&badcw);
    for (volatile int i = 0; i < (int)((p * 7 + c * 13) % 60); ++i); if (want[c] != p || cur != p) InterlockedIncrement(&wrong); InterlockedIncrement(&ran[c]); }
static int pool(int argc, char** argv)
{
    int maxh = atoi(argv[2]), nb = atoi(argv[3]); DWORD t0 = GetTickCount(), lim = atoi(argv[4]) * 1000; unsigned n = 0; unsigned long long tasks = 0; unsigned long bad = 0; unsigned s = 99;
    { SYSTEM_INFO si; GetSystemInfo(&si); g_ncpu = argc > 5 ? 64 : si.dwNumberOfProcessors; }
    for (int i = 0; i < nb; ++i) CreateThread(NULL, 0, busy, NULL, 0, NULL);
    ensure_pool(maxh);
    while (GetTickCount() - t0 < lim) {
        s ^= s << 13; s ^= s >> 17; s ^= s << 5; unsigned k = 1 + s % DY_MAXF; if (s & 0x100000) k = 1 + s % 5; int h = 1 + (s >> 8) % maxh; if (h > g_nw) h = g_nw;
        if (n % 16 == 0) { unsigned short cw = (s >> 20) & 1 ? 0x027F : 0x007F; __asm { fldcw cw } g_cw = cw; g_csr = (s >> 21) & 1 ? 0x1F80 : 0x9F80; _mm_setcsr(g_csr); }
        ++n; for (unsigned c = 0; c < k; ++c) { want[c] = n; ran[c] = 0; } cur = n;
        phase(job, h, 0, k); for (unsigned c = 0; c < DY_MAXF; ++c) if (c < k ? ran[c] != 1 : ran[c] != 0) { ++bad; ran[c] = 0; } else ran[c] = 0;
        tasks += k; if (n % 8 == 0) release_pool(); if (n % 5000 == 0) Sleep(1);
    }
    printf("helpers up to %d, busy %d: %u phases, %llu tasks | not exactly once %lu | in another phase %ld | wrong control word %ld\n", maxh, nb, n, tasks, bad, wrong, badcw); fflush(stdout); ExitProcess(bad || wrong || badcw);
    return 0;
}
int main(int argc, char** argv)
{
    if (argc > 4 && !strcmp(argv[1], "pool")) return pool(argc, argv);
    if (argc < 5) { puts("see the top of cryo_water_test.c"); return 2; }
    int thr = atoi(argv[2]), n = atoi(argv[3]), steps = atoi(argv[4]); double gap = argc > 5 ? atof(argv[5]) : 0; int nb = argc > 6 ? atoi(argv[6]) : 0;
    setvbuf(stdout, NULL, _IONBF, 0);
    unsigned char* base = (unsigned char*)LoadLibraryExA(argv[1], NULL, DONT_RESOLVE_DLL_REFERENCES); if (!base) { puts("no core"); return 2; }
    LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_qpf = f.QuadPart / 1e6;
    { SYSTEM_INFO si; GetSystemInfo(&si); g_ncpu = si.dwNumberOfProcessors; }
    static const unsigned char sg[] = { 0x8B, 0x44, 0x24, 0x08, 0xD9, 0x41, 0x5C }, sf[] = { 0x83, 0xEC, 0x14, 0xD9, 0x41, 0x48 }, si_[] = { 0xD9, 0x41, 0x34, 0xD8, 0x49, 0x10 };
    unsigned size = ((IMAGE_NT_HEADERS*)(base + ((IMAGE_DOS_HEADER*)base)->e_lfanew))->OptionalHeader.SizeOfImage;
    for (g_core = PAR_273_50; g_core <= PAR_273_28; ++g_core) if (DI_FN + 6 <= size && !memcmp(base + DY_FN, sg, 7) && !memcmp(base + DF_FN, sf, 6) && !memcmp(base + DI_FN, si_, 6)) break;
    if (g_core > PAR_273_28) { puts("not a core this test knows"); return 2; }
    g_orig = (dens_fn)(base + DY_FN); g_forig = (dens_fn)(base + DF_FN); g_iorig = (integ_fn)(base + DI_FN); g_ion = 1; g_ihooked = 1;
    g_c.enabled = 1; g_c.threads = thr; g_time = argc > 7 ? atoi(argv[7]) : 0;
    { unsigned short cw = 0x027F; __asm { fldcw cw } _mm_setcsr(0x1F80); }
    float fl[32] = { 0 }; float h = 1.0f;
    fl[4] = 1 / 60.f; fl[8] = 0; fl[9] = -9.8f; fl[10] = 0; fl[13] = .5f; fl[14] = 1000; fl[15] = 2; fl[16] = 20; fl[17] = 1.5f; fl[18] = 1.2f; fl[19] = .8f; fl[20] = 2;
    fl[21] = h; fl[22] = h * h; fl[23] = 10; fl[24] = 1; fl[25] = 1; fl[26] = 1;
    unsigned char *st = malloc(n * DY_STRIDE), *ref = malloc(n * DY_STRIDE), *now = malloc(n * DY_STRIDE); double* t = malloc(sizeof(double) * steps), *to = malloc(sizeof(double) * steps);
    unsigned short* list = malloc(2 * (n + 1) * 200); float side = powf(n / 14.f, 1 / 3.f);
    for (int i = 0; i < nb; ++i) CreateThread(NULL, 0, busy, NULL, 0, NULL);
    unsigned long bad = 0; unsigned entries = 0; unsigned shot = 0;
    Parts p = { 0, (unsigned short)n, now }; Nbr nl = { 0, 0, list };
    for (int s = 0; s < steps; ++s) {
        if (s % 40 == 0) {                                              // new water: 14 particles per h^3, pairs once, by the lower index
            for (int i = 0; i < n; ++i) { float* q = (float*)(st + i * DY_STRIDE); for (int k = 0; k < 27; ++k) q[k] = rf(-2, 2); }
            for (int i = 0; i < n; ++i) { float* q = (float*)(st + i * DY_STRIDE); q[1] = rf(0, side); q[2] = rf(0, side); q[3] = side * (i + rf(0, 1)) / n; }
            unsigned w = 0; entries = 0;
            for (int i = 0; i < n; ++i) { float* a = (float*)(st + i * DY_STRIDE); unsigned at = w++, c = 0;
                for (int j = i + 1; j < n && c < 190; ++j) { float* b = (float*)(st + j * DY_STRIDE); if (b[3] - a[3] > h * 1.1f) break; float x = a[1] - b[1], y = a[2] - b[2], z = a[3] - b[3]; if (x * x + y * y + z * z < h * h) { list[w++] = (unsigned short)j; ++c; } }
                list[at] = (unsigned short)c; entries += c; }
            nl.count = nl.cap = w * 2;
            p.data = ref; memcpy(ref, st, n * DY_STRIDE);
        }
        memcpy(ref, st, n * DY_STRIDE); memcpy(now, st, n * DY_STRIDE);
        p.data = ref; double a = us(); g_orig(fl, NULL, &p, &nl); g_forig(fl, NULL, &p, &nl); g_iorig(fl, NULL, &p); to[s] = us() - a;
        if (gap > 0) { double g = us(); while (us() - g < gap * 1000) _mm_pause(); }
        p.data = now; a = us(); dy_density((unsigned char*)fl, &p, &nl); dy_force((unsigned char*)fl, &p, &nl); di_hook(fl, NULL, &p); t[s] = us() - a;
        if (memcmp(ref, now, n * DY_STRIDE)) ++bad;
        for (int i = 0; i < n; ++i) memcpy(st + i * DY_STRIDE + 0x10, now + i * DY_STRIDE + 0x10, 12);      // the new velocities are the next input
        for (int i = 0; i < n; ++i) { float* q = (float*)(st + i * DY_STRIDE); for (int k = 4; k < 7; ++k) if (!(q[k] > -50 && q[k] < 50)) q[k] = rf(-2, 2); }
        shot = s + 1;
    }
    double sum = 0, so = 0; for (int s = 0; s < steps; ++s) { sum += t[s]; so += to[s]; } qsort(t, steps, sizeof(double), cmpd);
    printf("threads %d particles %d entries %u busy %d steps %u | different steps %lu | threaded %lu serial %lu | us per step mean %.0f median %.0f p95 %.0f max %.0f | original %.0f\n", thr, n, entries, nb, shot, bad, g_par, g_ser, sum / steps, t[steps / 2], t[steps * 95 / 100], t[steps - 1], so / steps);
    ExitProcess(bad != 0);
}
