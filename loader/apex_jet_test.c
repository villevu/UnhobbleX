// apex_jet_test.c - compares par_apex_jet.c with the original code of APEX_BasicFSCHECKED_x86.dll (jets) and APEX_FieldSamplerCHECKED_x86.dll (queries),
// bit for bit and through the hooks the loader installs, and times both.
// Not part of the loader.  Build (Linux, as build.sh): clang-cl ... apex_jet_test.c par_apex_jet.c par_apex_particles.c ; run: apex_jet_test.exe <APEX_BasicFS DLL> <APEX_FieldSampler DLL> [seconds]
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <xmmintrin.h>
#include "par_ctl.h"
#include "par_apex_jet.h"
static ParCtl g_c; ParCtl* g_ctl = &g_c;
void logf_(const char* f, ...) { va_list a; va_start(a, f); vprintf(f, a); va_end(a); puts(""); }
int par_core_file_matches(HMODULE m, unsigned b, unsigned c) { return 1; }
static unsigned g_seed = 12345, g_time;
static unsigned rnd(void) { g_seed ^= g_seed << 13; g_seed ^= g_seed >> 17; g_seed ^= g_seed << 5; return g_seed; }
static float rf(float a, float b) { return a + (b - a) * (float)(rnd() >> 8) / 16777216.0f; }
static unsigned __fastcall get_time(void* self, void* edx) { return g_time; }
static double ms(void) { LARGE_INTEGER t, f; QueryPerformanceCounter(&t); QueryPerformanceFrequency(&f); return t.QuadPart * 1e3 / f.QuadPart; }
typedef void (__fastcall *sampler_fn)(void*, void*, const JetDesc*);
static void pose(float* m)                                                 // a random rotation and translation
{
    float q[4], l = 0; for (int i = 0; i < 4; ++i) { q[i] = rf(-1, 1); l += q[i] * q[i]; } l = 1 / (float)sqrt(l + 1e-9f); for (int i = 0; i < 4; ++i) q[i] *= l;
    float x = q[0], y = q[1], z = q[2], w = q[3];
    float r[9] = { 1-2*(y*y+z*z), 2*(x*y-z*w), 2*(x*z+y*w), 2*(x*y+z*w), 1-2*(x*x+z*z), 2*(y*z-x*w), 2*(x*z-y*w), 2*(y*z+x*w), 1-2*(x*x+y*y) };
    memcpy(m, r, 36); for (int i = 9; i < 12; ++i) m[i] = rf(-30, 30);
}

static void params(float* e, int odd)                                      // the jet actor's parameter block
{
    memset(e, 0, 0x100); e[0] = rf(-20, 20); e[1] = rf(-20, 20); pose(e + 2); pose(e + 14); if (odd % 3) for (int i = 0; i < 3; ++i) e[14 + 9 + i] = e[2 + 9 + i] + rf(-1, 1);
    e[0xB0/4] = rf(0, 3); e[0xB4/4] = rf(.2f, 6); e[0xB8/4] = rf(.1f, 5); e[0xBC/4] = rf(.2f, 5); e[0xC0/4] = rf(0, 5); e[0xC4/4] = e[0xC0/4] + rf(.01f, 9); e[0xC8/4] = rf(.05f, .95f);
    e[0xCC/4] = rf(-5, 5); e[0xD0/4] = rf(.01f, 4); e[0xD4/4] = rf(0, 10); ((int*)e)[0xD8/4] = odd % 11 == 0 ? 0 : 1 + rnd() % 5;
}
static int setcsr(int c)                                                   // denormals flushed, as APEX's workers may run; now and then another rounding mode
{
    if (c % 17 == 0) { g_time &= 0xFFFFFF; _mm_setcsr(_mm_getcsr() | 0x6000); } else if (c % 2) _mm_setcsr(_mm_getcsr() | 0x8040);
    return 0;
}
static long long compare(const float* a, const float* b, unsigned n, const char* what, int c)
{
    static int said; long long bad = 0;
    for (unsigned i = 0; i < n; ++i) if (memcmp(a + i, b + i, 4) && !(a[i] != a[i] && b[i] != b[i])) { ++bad; if (said++ < 2) printf("%s: case %d value %u of %u: %.9g %.9g\n", what, c, i, n, a[i], b[i]); }
    return bad;
}
static const float odd[] = { 0, -0.f, 1, -1, 1e-40f, 1e9f, -3e9f, 1e30f, .5f, -2 };
enum { MAX = 20000, NJ = 24 };
static unsigned char self[NJ][0x400], wrap[NJ][0xA0], shape[NJ][3][0x44], sref[NJ][0x30], list[4][0x20], query[0x200];
static void *wp[NJ], *lp[4], *shp[NJ], *vtref[2];
static unsigned st_calls[4], st_kind, st_particles; static double st_wall, st_work;      // what reaches the panel's statistics (par_ctl.c in the loader)
void par_ctl_push(unsigned flags, double w) { st_calls[flags & 3]++; st_wall += w; if (flags != PC_FLAG_PAR) st_work += w; }
void par_ctl_last_parallel_kind(unsigned kind, unsigned packets, unsigned particles, unsigned tasks, unsigned woken, double wall, double work, double longest, double pred, int threads)
{ st_kind = kind; st_particles += particles; st_work += work; if (longest > wall * 1.01 + .01 || work > wall * threads * 1.01 + .05 || woken + 1 != (unsigned)threads || tasks != (particles + 255) / 256) st_calls[0]++; }
int main(int argc, char** argv)
{
    HMODULE m = argc > 2 ? LoadLibraryExA(argv[1], NULL, DONT_RESOLVE_DLL_REFERENCES) : NULL, q = m ? LoadLibraryExA(argv[2], NULL, DONT_RESOLVE_DLL_REFERENCES) : NULL;
    if (!m || !q) { printf("cannot load the DLLs\n"); return 2; }
    double secs = argc > 3 ? atof(argv[3]) : 20;
    g_ctl->enabled = 1; g_ctl->threads = 12; g_ctl->min_us = 0; g_ctl->target_us = 1;
    sampler_fn orig = (sampler_fn)((char*)m + 0xF410); par_apex_jet_poll();
    sampler_fn jet = *(sampler_fn*)((char*)m + 0x56A68); void(__fastcall *oexec)(void*) = (void*)((char*)q + 0x9D30); void(__fastcall *run)(void*) = *(void**)((char*)q + 0x50938);
    if (jet == orig || (char*)run == (char*)q + 0xECC0) { printf("not hooked\n"); return 2; }
    static void* vt[64]; vt[0xAC / 4] = (void*)get_time; void* scene[1] = { vt }; unsigned char holder[0x60] = { 0 }; *(void**)(holder + 0x40) = scene;
    for (int i = 0; i < NJ; ++i) *(void**)(self[i] + 4) = holder;
    vtref[1] = (void*)orig;
    unsigned char *pos = malloc(MAX * 64 + 64), *vel = malloc(MAX * 64 + 64), *mass = malloc(MAX * 64 + 64); float *a = malloc(MAX * 32 + 64), *b = malloc(MAX * 32 + 64), *scr = malloc(1024 * 16);
    long long vals = 0, bad = 0; int c = 0, csr = _mm_getcsr();
    for (double end = ms() + secs * 400; ms() < end; ++c) {                // ---- single jets
        unsigned n = c % 5 == 0 ? rnd() % 9 : c % 5 == 1 ? rnd() % 4000 : rnd() % 300, stride = (3 + rnd() % 14) * 4; params((float*)(self[0] + 0xE8), c);
        g_time = c % 7 == 0 ? rnd() : rnd() % 4000000; float range = c % 4 == 0 ? 1.f : 60.f;
        for (unsigned i = 0; i < n; ++i) { float* p = (float*)(pos + i * stride); for (int k = 0; k < 3; ++k) p[k] = rf(-range, range); if (c % 13 == 0) p[rnd() % 3] = odd[rnd() % 10]; }   // cell corners, ties, overflow
        JetDesc d = { n, stride, 0, pos, 0, 0, a }; memset(a, 0x55, n * 12 + 12); memset(b, 0x55, n * 12 + 12);
        setcsr(c); orig(self[0], NULL, &d); d.out = b; jet(self[0], NULL, &d); _mm_setcsr(csr);
        bad += compare(a, b, n * 3 + 3, "jet", c); vals += n * 3;
    }
    printf("jets: %d cases, %lld values, %lld differ\n", c, vals, bad);
    long long qbad = 0, ran = 0, na = 0; vals = 0; c = 0;
    double to = 0, tn = 0;
    for (double end = ms() + secs * 600; ms() < end; ++c) {                // ---- whole queries: two lists of samplers, include shapes, all four ways to combine
        unsigned n = c % 4 == 0 ? rnd() % 600 : 200 + rnd() % 9000, st = (3 + rnd() % 6) * 4, sm = (1 + rnd() % 4) * 4; int nj = 1 + rnd() % NJ, l1 = rnd() % 3, l2 = c % 3 ? 1 + rnd() % 2 : 0, k = 0;
        if (!l1 && !l2) l1 = 1;
        memset(wrap, 0, sizeof(wrap)); memset(query, 0, sizeof(query)); g_time = rnd() % 4000000;
        for (int i = 0; i < nj; ++i) {
            params((float*)(self[i] + 0xE8), 1 + rnd() % 100); unsigned char* w = wrap[i]; float* f = (float*)w; wp[i] = w;
            *(void**)(w + 0x14) = self[i]; *(int*)(w + 0x18) = rnd() % 5; w[0x99] = rnd() % 8 != 0; f[0x30/4] = rf(0, 1); f[0x34/4] = rf(.1f, 2); *(int*)(w + 0x3C) = rnd() % 5;
            pose(f + 0x40/4); for (int j = 0; j < 4; ++j) f[0x70/4 + j] = rf(1, 60); f[0x7C/4] = rf(.2f, 1);
            int ns = rnd() % 4; *(int*)(w + 0x90) = ns ? 1 : 0; shp[i] = sref[i]; *(void**)(w + 0x8C) = &shp[i]; static unsigned char sb[NJ][0x40]; *(void**)(sref[i] + 0x10) = sb[i]; *(void**)(sb[i] + 0x20) = shape[i]; *(int*)(sb[i] + 0x24) = ns;
            for (int j = 0; j < ns; ++j) { float* h = (float*)shape[i][j]; *(int*)h = rnd() % 4; pose(h + 1); for (int z = 0; z < 4; ++z) h[0x34/4 + z] = rf(1, 40); }
        }
        for (int i = 0; i < l1 + l2; ++i) { int cnt = i == l1 + l2 - 1 ? nj - k : (nj - k) / 2; *(void***)(list[i] + 0x18) = wp + k; *(int*)(list[i] + 0x1C) = cnt; lp[i] = list[i]; k += cnt; }
        for (unsigned i = 0; i < n; ++i) { for (int z = 0; z < 3; ++z) { ((float*)(pos + i * st))[z] = rf(-40, 40); ((float*)(vel + i * st))[z] = rf(-9, 9); } *(float*)(mass + i * sm) = rf(.1f, 4); }
        unsigned* Q = (unsigned*)query; Q[0x7C/4] = n; ((float*)Q)[0x78/4] = .016f; Q[0x84/4] = st; Q[0x88/4] = (unsigned)pos; Q[0x8C/4] = (unsigned)vel; Q[0x94/4] = sm; Q[0x98/4] = (unsigned)mass;
        Q[0xA8/4] = (unsigned)lp; Q[0xAC/4] = l1; Q[0xB4/4] = (unsigned)(lp + l1); Q[0xB8/4] = l2; Q[0xF4/4] = 256; Q[0xF8/4] = (unsigned)scr; Q[0x104/4] = (unsigned)(scr + 1024);
        static unsigned char attr[NJ][0x200];                              // some samplers are attractors
        for (int i = 0; i < nj; ++i) if (rnd() % 4 == 0) { float* f = (float*)attr[i]; *(void**)f = (char*)m + 0x54264; for (int z = 0; z < 3; ++z) f[0xA4/4 + z] = rf(-30, 30); f[0xB0/4] = rf(1, 40); f[0xB4/4] = rf(-9, 9); f[0xB8/4] = rf(-9, 9); *(void**)(wrap[i] + 0x14) = attr[i]; ++na; }
        memset(a, 0x55, n * 32 + 32); memset(b, 0x55, n * 32 + 32); unsigned char task[0x20]; *(void**)(task + 0x18) = query; double t;
        setcsr(c);
        for (int i = 0; i < nj; ++i) *(void**)self[i] = vtref;
        Q[0x90/4] = (unsigned)a; Q[0xC0/4] = (unsigned)(a + n * 4 + 4); t = ms(); oexec(query); to += ms() - t;
        for (int i = 0; i < nj; ++i) *(void**)self[i] = (char*)m + 0x56A64;
        g_ctl->threads = 1 + rnd() % 16; if (c % 5 == 0) *(void**)self[rnd() % nj] = vtref;                                        // one that is not a known jet: must stay on this thread
        Q[0x90/4] = (unsigned)b; Q[0xC0/4] = (unsigned)(b + n * 4 + 4); t = ms(); run(task); tn += ms() - t;
        _mm_setcsr(csr); qbad += compare(a, b, n * 8 + 8, "query", c); vals += n * 8; ran += n > 256;
    }
    printf("queries: %d cases (%lld of more than one block), %lld values, %lld differ; original %.2f ms, hooked %.2f ms on average\n", c, ran, vals, qbad, to / c, tn / c);
    printf("%lld attractors among the samplers\n", na); par_apex_jet_poll();   // (logs how many ran on the pool)
    double off = 0; { g_ctl->enabled = 0; unsigned char task[0x20]; *(void**)(task + 0x18) = query; double t = ms(); for (int i = 0; i < 5; ++i) run(task); off = ms() - t; }
    printf("statistics: %u parallel, %u serial, %u with the hook off, %u odd; kind %u, %u particles; %.1f ms reported of %.1f measured, %.1f ms of work\n", st_calls[1], st_calls[2], st_calls[3], st_calls[0], st_kind, st_particles, st_wall, tn + off, st_work);
    return bad || qbad || st_calls[0] || st_calls[3] != 5 || st_wall > (tn + off) * 1.001 || st_wall < (tn + off) * .97;
}
