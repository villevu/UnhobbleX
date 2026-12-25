// city_field_test.c - compares par_city_field.c with the original force field loops of the PhysXCore.dll of Batman: Arkham City or Alice: Madness Returns, bit for bit, and times both.
// Not part of the loader.  Build (Linux, as build.sh): clang-cl ... city_field_test.c ; run: city_field_test.exe <PhysXCore.dll> <a copy of it> [seconds] [sse] [seed]
// The loops are in the middle of 11B4F0, so the test makes the stack frame they expect, jumps in, and comes back where they end.  The first DLL keeps its own
// loops; the hooks go into the second one.
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <math.h>
#include "par_city_field.c"
static ParCtl g_c; ParCtl* g_ctl = &g_c;
void logf_(const char* f, ...) { va_list a; va_start(a, f); vprintf(f, a); va_end(a); puts(""); }
static unsigned g_seed = 12345, g_d;                                       // g_d: how far Alice: Madness Returns has the same code from Arkham City's place
static unsigned rnd(void) { g_seed ^= g_seed << 13; g_seed ^= g_seed >> 17; g_seed ^= g_seed << 5; return g_seed; }
static float rf(float a, float b) { return a + (b - a) * (float)(rnd() >> 8) / 16777216.0f; }
static double ms(void) { LARGE_INTEGER t, f; QueryPerformanceCounter(&t); QueryPerformanceFrequency(&f); return t.QuadPart * 1e3 / f.QuadPart; }
static void rounding(unsigned csr) { unsigned short cw = (unsigned short)(0x7F | (csr >> 13 & 3) << 10); _mm_setcsr(csr); __asm { fldcw cw } }

static unsigned g_esp, g_end[3];
static __declspec(naked) void __cdecl enter(void* target, void* frame, void* field, void* object, unsigned n)
{
    __asm {
        pushad
        mov g_esp, esp
        mov eax, [esp + 36]
        mov ebp, [esp + 40]
        mov ebx, [esp + 44]
        mov edi, [esp + 48]
        mov esi, [esp + 52]
        jmp eax
    }
}
static __declspec(naked) void leave_(void)
{
    __asm {
        mov g_end, ebx
        mov g_end + 4, edi
        mov g_end + 8, ebp
        mov esp, g_esp
        popad
        ret
    }
}

// A kernel with everything that can go wrong: a state that depends on the order, results that depend on every argument, forces it leaves alone, a zero answer.
typedef struct Kernel { void** vt; unsigned state, hash, calls; int kind; } Kernel;
static unsigned bits(float f) { return f != f ? 0x7FC00000 : *(unsigned*)&f; }
static char __fastcall kernel(Kernel* k, void* edx, float* f, float* t, const float* p, const float* v)
{
    ++k->calls; if (k->kind == 1) { float r = (float)(k->calls & 255); f[0] = p[0] * r - v[0]; f[1] = v[1] + r; f[2] = p[2] - v[2] * r; return 1; }      // a quick one for the timing
    for (int i = 0; i < 3; ++i) k->hash = ((((k->hash * 31 + bits(p[i])) * 31 + bits(v[i])) * 31 + bits(f[i])) * 31) + bits(t[i]);
    k->state = k->state * 0x7FF8A3ED + 0x2AA01D31; float r = (float)(k->state >> 16) / 65536.f;
    if (k->state >> 28 == 3) { f[1] = 5; return 0; }
    if (k->state >> 28 != 5) f[0] = p[0] * r - v[0] * .5f; f[1] = (p[1] - v[1]) * r; if (k->state >> 28 != 6) f[2] = v[2] * r + p[0]; t[0] = r; t[2] = v[0];
    if (k->state >> 24 == 9) f[0] = f[0] - f[0]; if (k->state >> 24 == 10) f[2] = -0.f;
    return (char)(1 + (k->state >> 20 & 0x7E));
}
static char __fastcall halfspace(void* s, void* edx, const float* p) { const float* c = (const float*)((char*)s + 0x54); return c[0] * p[0] + c[1] * p[1] + c[2] * p[2] < c[3] ? 2 : 0; }        // a shape the loader does not know

enum { MAXP = 4096, GROUPS = 6, SHAPES = 4 };
typedef struct Side {                                                      // everything one DLL works on
    unsigned char* base; void *sphere_vt[8], *half_vt[8], *kernel_vt[4]; Kernel kernel;
    unsigned char field[0x100], scene[0x100], stats[0x1400], group[GROUPS][0x60], shape[GROUPS][SHAPES][0x80], frame[0x400]; unsigned char *groups[GROUPS], *shapes[GROUPS][SHAPES];
    unsigned char *not_[GROUPS][GROUPS], **lists[GROUPS][2], ***listp[GROUPS]; float out[MAXP * 3 + 8];
} Side;
static Side g_s[2]; static __declspec(align(64)) unsigned char g_p[MAXP * 0x40 + 64], g_v[MAXP * 0x40 + 64];
static const float odd[] = { 0, -0.f, 1e-40f, 1e9f, -3e30f, 1e-20f, -1, 3e38f };
static float weird(void) { unsigned r = rnd() % 11; return r < 8 ? odd[r] : r == 8 ? (float)sqrt(-1.0) : r == 9 ? (float)HUGE_VAL : -(float)HUGE_VAL; }
#define F(s, at) (*(float*)((s)->frame + 0x300 - (at)))
#define U(s, at) (*(unsigned*)((s)->frame + 0x300 - (at)))

static void build(Side* s, int c, int cloth, unsigned n, unsigned ps, unsigned vs, unsigned seed, int timing)
{
    g_seed = seed; memset(s->field, 0, sizeof(s->field)); memset(s->scene, 0, sizeof(s->scene)); memset(s->stats, 0, sizeof(s->stats)); memset(s->frame, 0x55, sizeof(s->frame)); memset(s->group, 0, sizeof(s->group));
    for (int i = 0; i < MAXP * 3 + 8; ++i) s->out[i] = 12345.f;
    int groups = timing ? 2 : 1 + rnd() % GROUPS, own = timing ? 0 : rnd() % groups;
    for (int g = 0; g < groups; ++g) {
        unsigned char* b = s->group[g]; s->groups[g] = b; b[0x14] = (unsigned char)(timing ? 0 : (rnd() & 0xFE) | (g > own ? 1 : rnd() % 5 == 0)); b[0x5C] = (unsigned char)(timing || rnd() % 8 != 0);
        float* box = (float*)(b + 0x28); for (int a = 0; a < 3; ++a) { float m = rf(-2, 2), w = g == own ? rf(6, 12) : rf(.5f, 5); box[a] = m - w; box[a + 3] = m + w; if (!timing && c % 13 == 0 && rnd() % 8 == 0) box[a + rnd() % 2 * 3] = weird(); }
        int shapes = timing ? 1 : rnd() % (SHAPES + 1); if (g == own && !shapes) shapes = 1;
        for (int i = 0; i < shapes; ++i) {
            unsigned char* q = s->shape[g][i]; s->shapes[g][i] = q; float* f = (float*)(q + 0x54); int known = timing || rnd() % 4; *(void***)q = known ? s->sphere_vt : s->half_vt;
            for (int a = 0; a < 3; ++a) f[a] = rf(-2, 2); f[3] = known ? g == own ? rf(16, 150) : rf(.5f, 25) : rf(-3, 3); if (!timing && c % 13 == 1 && rnd() % 8 == 0) f[rnd() % 4] = weird();
        }
        *(unsigned char***)(b + 0x18) = s->shapes[g]; *(unsigned char***)(b + 0x1C) = s->shapes[g] + shapes;
        int k = timing || rnd() % 2 ? 0 : rnd() % 3; for (int i = 0; i < k; ++i) s->not_[g][i] = s->group[rnd() % groups];
        s->lists[g][0] = s->not_[g]; s->lists[g][1] = s->not_[g] + k; s->listp[g] = s->lists[g];
    }
    for (int g = 0; g < groups; ++g) for (unsigned char** e = s->lists[g][0]; e < s->lists[g][1]; ++e) if (*e == s->group[own]) *e = s->group[(own + 1) % groups];
    *(void**)(s->field + 0x14) = s->scene; *(void**)(s->scene + 0x44) = s->stats; *(unsigned char***)(s->field + 0xA4) = s->groups; *(unsigned char***)(s->field + 0xA8) = s->groups + groups; *(void**)(s->field + 0xB0) = s->listp; *(void**)(s->field + 0xC8) = &s->kernel;
    s->kernel.vt = s->kernel_vt; s->kernel.state = rnd(); s->kernel.hash = s->kernel.calls = 0; s->kernel.kind = timing;
    unsigned kinds[4] = { 0x11AEF0 + g_d, 0x11AAC0 + g_d, 0x11A6E0 + g_d, 0x11A4C0 + g_d }, kind = timing ? timing == 1 ? 1 : 0 : rnd() % 8 == 0 ? 2 + rnd() % 2 : rnd() % 2; float R[9], a = rf(0, 6.3f), b = rf(0, 6.3f), ca = cosf(a), sa = sinf(a), cb = cosf(b), sb = sinf(b);
    R[0] = ca * cb; R[1] = -sa; R[2] = ca * sb; R[3] = sa * cb; R[4] = ca; R[5] = sa * sb; R[6] = -sb; R[7] = 0; R[8] = cb; if (c % 6 == 0) { memset(R, 0, sizeof(R)); R[0] = R[4] = R[8] = 1; } if (!timing && c % 29 == 0) R[rnd() % 9] = weird();
    memcpy(&F(s, 0x140), R, 36); for (int i = 0; i < 3; ++i) F(s, 0x11C - i * 4) = c % 4 ? rf(-2, 2) : 0;
    U(s, 0x58) = (unsigned)(size_t)s->base + kinds[kind]; U(s, 0x54) = 0; U(s, 0x24) = own; U(s, 0x0C) = (unsigned)(size_t)g_p; U(s, 0x14) = (unsigned)(size_t)s->out;
    float scale = c % 17 == 0 ? weird() : rf(.001f, 2); s->frame[0x300 - 5] = (unsigned char)(!cloth && !timing && rnd() % 4 == 0);
    if (cloth) { U(s, 0x18) = (unsigned)(size_t)g_v; U(s, 0xA8) = ps; U(s, 0xB0) = vs; U(s, 0x20) = n; F(s, 0x4C) = scale; U(s, 0x80) = 0x11C + rnd() % 2; U(s, 0x88) = 0x1234; } else { U(s, 0xB8) = n; F(s, 0x44) = scale; }
    *(int*)(s->stats + 0x1190) = rnd() % 5000; *(int*)(s->stats + 0x1194) = rnd() % 5000;
}
static void particles(int c, unsigned n, unsigned ps, unsigned vs, int cloth)
{
    if (!cloth) { ps = vs = 0x40; } float far_ = c % 3 == 0 ? 25.f : 8.f;
    for (unsigned i = 0; i < n; ++i) {
        float *p = (float*)(g_p + i * ps), *v = cloth ? (float*)(g_v + i * vs) : p + 4; for (int a = 0; a < 3; ++a) { p[a] = rf(-far_, far_); v[a] = rf(-20, 20); }
        if (c % 5 == 0 && rnd() % 8 == 0) p[0] = p[1] = p[2] = 0; if (c % 7 == 0 && rnd() % 8 == 0) for (int a = 0; a < 3; ++a) p[a] = rf(-2e-4f, 2e-4f);      // in the centre, where there is no direction
        if (c % 11 == 0 && rnd() % 10 == 0) (rnd() & 1 ? p : v)[rnd() % 3] = weird();
    }
}
static void run(Side* s, int cloth, unsigned n) { enter(s->base + (cloth ? 0x11C31A : 0x11BEDC) + g_d, s->frame + 0x300, s->field, (void*)0x1234, n); }
static int same(const float* a, const float* b, int n) { for (int i = 0; i < n; ++i) if (bits(a[i]) != bits(b[i])) return 0; return 1; }

int main(int argc, char** argv)
{
    for (int i = 0; i < 2; ++i) {
        unsigned char* b = argc > 2 ? (unsigned char*)LoadLibraryExA(argv[1 + i], NULL, DONT_RESOLVE_DLL_REFERENCES) : NULL; DWORD old; if (!b) { printf("cannot load the DLLs\n"); return 2; }
        g_d = memcmp(b + 0x11C01A + ALICE_FIELD, "\x8B\x4D\xEC\x8B\x55\x98\x33\xC0", 8) ? 0 : ALICE_FIELD; g_s[i].base = b; g_s[i].sphere_vt[3] = b + 0x114C00 + g_d; g_s[i].half_vt[3] = (void*)halfspace; g_s[i].kernel_vt[2] = (void*)kernel;
        if (i) { g_c.enabled = 1; g_c.threads = 16; g_c.log_stats = 1; strcpy(g_c.dir, "Z:\\nowhere\\"); par_city_field_install(b, g_d ? PC_GAME_ALICE : PC_GAME_ARKHAM_CITY); if (!g_on) return 2; }
        for (int k = 0; k < 2; ++k) { unsigned char* at = b + (k ? 0x11C44C : 0x11C01A) + g_d; VirtualProtect(at, 5, PAGE_EXECUTE_READWRITE, &old); at[0] = 0xE9; *(int*)(at + 1) = (int)((unsigned char*)leave_ - (at + 5)); }
    }
    if (g_s[0].base == g_s[1].base) { printf("the second DLL has to be another file\n"); return 2; }
    double secs = argc > 3 ? atof(argv[3]) : 20; if (argc > 4 && !strcmp(argv[4], "sse")) g_wide = 0; unsigned seed = argc > 5 ? atoi(argv[5]) | 1 : 12345; printf("%d lanes\n", g_wide ? 8 : 4);
    long long cases = 0, bad = 0, calls = 0, points = 0, off = 0, hash = 0; int said = 0;
    for (double end = ms() + secs * 1000; ms() < end; ++cases) {
        int c = (int)cases, cloth = c & 1; g_seed = seed = seed * 1664525 + 1013904224 | 1; rnd(); unsigned n = c % 4 < 2 ? rnd() % 40 : rnd() % 1200, ps = 12 + rnd() % 6 * 4, vs = 12 + rnd() % 6 * 4, build_seed = rnd() | 1;
        particles(c, n, ps, vs, cloth); unsigned csr = 0x1F80 | (c % 3 == 1 ? 0x8040 : 0) | (c % 19 == 0 ? (rnd() & 3) << 13 : 0); g_c.enabled = c % 23 != 0; off += !g_c.enabled;
        for (int i = 0; i < 2; ++i) { build(&g_s[i], c, cloth, n, ps, vs, build_seed, 0); rounding(csr); run(&g_s[i], cloth, n); rounding(0x1F80); if (g_end[0] != (unsigned)(size_t)g_s[i].field || cloth && g_end[1] != 0x1234 || g_end[2] != (unsigned)(size_t)(g_s[i].frame + 0x300)) { ++bad; if (said++ < 5) printf("case %d: registers changed\n", c); } }
        Side *a = &g_s[0], *b = &g_s[1]; points += n; calls += a->kernel.calls; hash += a->kernel.calls != b->kernel.calls || a->kernel.hash != b->kernel.hash || a->kernel.state != b->kernel.state;
        if (!same(a->out, b->out, MAXP * 3 + 8) || memcmp(a->stats, b->stats, sizeof(a->stats)) || a->frame[0x300 - 5] != b->frame[0x300 - 5] || a->kernel.calls != b->kernel.calls || a->kernel.hash != b->kernel.hash || a->kernel.state != b->kernel.state) {
            ++bad; if (said++ < 5) { printf("case %d (%s, %u particles) differs: kernel calls %u %u\n", c, cloth ? "cloth" : "fluid", n, a->kernel.calls, b->kernel.calls); for (unsigned i = 0, m = 0; i < n * 3 && m < 4; ++i) if (!same(a->out + i, b->out + i, 1)) { ++m; printf("   particle %u.%u: %08X %08X\n", i / 3, i % 3, *(unsigned*)&a->out[i], *(unsigned*)&b->out[i]); } }
        }
    }
    printf("%lld cases (%lld with the loader switched off), %lld particles, %lld kernel calls, %lld cases differ (%lld in what the kernel saw)\n", cases, off, points, calls, bad, hash); g_c.enabled = 1;
    for (int kind = 1; kind < 3; ++kind) for (int cloth = 0; cloth < 2; ++cloth) for (unsigned n = 25; n <= 400; n *= 4) {
        double t[2] = { 0, 0 }; unsigned in = 0, runs = 0; for (double end = ms() + 250; ms() < end; ++runs) {
            g_seed = seed = seed * 1664525 + 1013904224 | 1; particles(1, n, 16, 16, cloth); unsigned q = rnd() | 1;
            for (int i = 0; i < 2; ++i) { build(&g_s[i], 1, cloth, n, 16, 16, q, kind); g_s[i].kernel.kind = 1; LARGE_INTEGER a, b, f; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&a); run(&g_s[i], cloth, n); QueryPerformanceCounter(&b); t[i] += (b.QuadPart - a.QuadPart) * 1e9 / f.QuadPart; } in += g_s[0].kernel.calls;
        }
        printf("%-9s %s, %3u particles, %2.0f%% inside: original %5.1f ns each, new %5.1f ns, %.1f times as fast\n", kind == 1 ? "spherical" : "cartesian", cloth ? "cloth" : "fluid", n, 100.0 * in / runs / n, t[0] / runs / n, t[1] / runs / n, t[0] / t[1]);
    }
    par_city_field_report(); return bad || !calls || !off;
}
