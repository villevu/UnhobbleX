// mafia2de_cloth_test.c - proves that threaded cloth in loader/mafia2de.c gives the results of the game's own code.  Run by build_mafia2de_cloth_test.bat.
// Built as a version.dll for a COPY of the Definitive Edition's exe: the game itself never starts, WinMain is replaced by the test below.
// Two identical scenes step side by side with the PhysX inside the exe, one serial and one threaded, and every cloth particle is compared bit for bit
// after each step.  First both run serially: words that differ even then are addresses and are left out of the comparison.
#define DllMain module_main
#include "../loader/mafia2de.c"
#undef DllMain
#include <math.h>

#define WINMAIN 0x0AB4F0
#define CREATE_SDK 0x1349540
#define V(o, slot) ((*(void***)(o))[slot])
enum { SDK_CREATE_SCENE = 4, SDK_RELEASE_SCENE = 5, SDK_CREATE_TRIMESH = 8, SDK_CREATE_CLOTHMESH = 21,
       SCENE_CREATE_ACTOR = 7, SCENE_CREATE_CLOTH = 131, SCENE_SIMULATE = 140, SCENE_FETCH = 142,
       CLOTH_ATTACH_VERTEX = 34, CLOTH_CONSTRAIN_POS = 61 };
#define NCLOTH 14
#define RECORD 32                                                // dwords of a particle record

static void die(const char* what) { logf_("test: FAILED - %s", what); TerminateProcess(GetCurrentProcess(), 2); }
static LONG WINAPI crashed(EXCEPTION_POINTERS* e)
{
    CONTEXT c = *e->ContextRecord; char name[MAX_PATH];
    logf_("test: exception %08lX, call stack:", e->ExceptionRecord->ExceptionCode);
    for (int i = 0; i < 12 && c.Rip; ++i) {
        DWORD64 base = 0; HMODULE m = NULL; void* data; DWORD64 frame; RUNTIME_FUNCTION* f = RtlLookupFunctionEntry(c.Rip, &base, NULL);
        GetModuleHandleExA(6, (const char*)c.Rip, &m); name[0] = 0; if (m) GetModuleFileNameA(m, name, sizeof(name));
        logf_("test:   %s+%llX", strrchr(name, '\\') ? strrchr(name, '\\') + 1 : "?", c.Rip - (DWORD64)m);
        if (f) RtlVirtualUnwind(0, base, c.Rip, f, &c, &data, &frame, NULL); else { c.Rip = *(DWORD64*)c.Rsp; c.Rsp += 8; }
    }
    die("exception"); return 0;
}

// NxUserOutputStream and NxStream
static void report(void* self, int code, const char* msg, const char* file, int line) { (void)self; (void)file; logf_("physx: (%d) %s [%d]", code, msg, line); }
static void* g_out_vt[4] = { (void*)report, (void*)report, (void*)report, (void*)report }; static void* g_out = g_out_vt;
typedef struct Stream { void** vt; u8* buf; size_t at, cap; } Stream;
static void st_get(Stream* s, void* p, size_t n) { memcpy(p, s->buf + s->at, n); s->at += n; }
static void* st_put(Stream* s, const void* p, size_t n) { if (s->at + n > s->cap) die("stream too small"); memcpy(s->buf + s->at, p, n); s->at += n; return s; }
static u8 r8_(Stream* s) { u8 v; st_get(s, &v, 1); return v; }
static unsigned short r16_(Stream* s) { unsigned short v; st_get(s, &v, 2); return v; }
static unsigned r32_(Stream* s) { unsigned v; st_get(s, &v, 4); return v; }
static float rf_(Stream* s) { float v; st_get(s, &v, 4); return v; }
static double rd_(Stream* s) { double v; st_get(s, &v, 8); return v; }
static void rb_(Stream* s, void* p, unsigned n) { st_get(s, p, n); }
static void* w8_(Stream* s, u8 v) { return st_put(s, &v, 1); }
static void* w16_(Stream* s, unsigned short v) { return st_put(s, &v, 2); }
static void* w32_(Stream* s, unsigned v) { return st_put(s, &v, 4); }
static void* wf_(Stream* s, float v) { return st_put(s, &v, 4); }
static void* wd_(Stream* s, double v) { return st_put(s, &v, 8); }
static void* wb_(Stream* s, const void* p, unsigned n) { return st_put(s, p, n); }
static void* g_stream_vt[13] = { NULL, (void*)r8_, (void*)r16_, (void*)r32_, (void*)rf_, (void*)rd_, (void*)rb_, (void*)w8_, (void*)w16_, (void*)w32_, (void*)wf_, (void*)wd_, (void*)wb_ };

static u8* g_sdk; static HMODULE g_cook;
#define F(b, o) (*(float*)((b) + (o)))
#define U(b, o) (*(unsigned*)((b) + (o)))
#define P(b, o) (*(void**)((b) + (o)))
static void pose(u8* m, float x, float y, float z) { F(m, 0) = F(m, 16) = F(m, 32) = 1; F(m, 36) = x; F(m, 40) = y; F(m, 44) = z; }

static void* cook(const char* fn, int slot, float* pts, unsigned np, unsigned* tri, unsigned nt)
{
    u8 d[0x100] = { 0 }; Stream s = { g_stream_vt, (u8*)malloc(32 << 20), 0, 32 << 20 };
    U(d, 0) = np; U(d, 4) = nt; U(d, 8) = 12; U(d, 12) = 12; P(d, 0x10) = pts; P(d, 0x18) = tri;
    if (slot == SDK_CREATE_TRIMESH) { U(d, 0x38) = 0xFF; F(d, 0x48) = 0.001f; }
    int (*c)(void*, void*) = (int (*)(void*, void*))GetProcAddress(g_cook, fn);
    if (!(c(d, &s) & 0xFF)) die(fn);
    s.at = 0; void* mesh = ((void* (*)(void*, void*))V(g_sdk, slot))(g_sdk, &s);
    if (!mesh) die("mesh not created");
    free(s.buf); return mesh;
}
static void* grid(int slot, const char* fn, int n, float cell, float bump)
{
    float* p = (float*)malloc(n * n * 12); unsigned *t = (unsigned*)malloc((n - 1) * (n - 1) * 24), k = 0;
    for (int i = 0; i < n * n; ++i) { p[i * 3] = (i % n) * cell; p[i * 3 + 1] = bump * sinf(i % n * 0.9f) * cosf(i / n * 0.7f); p[i * 3 + 2] = (i / n) * cell; }
    for (int y = 0; y < n - 1; ++y) for (int x = 0; x < n - 1; ++x) {
        unsigned a = y * n + x; unsigned q[6] = { a, a + n, a + 1, a + 1, a + n, a + n + 1 }; memcpy(t + k, q, 24); k += 6;
    }
    void* m = cook(fn, slot, p, n * n, t, k / 3); free(p); free(t); return m;
}

static int desc_valid(void* d) { (void)d; return 1; }
static void* g_shape_vt[4] = { (void*)desc_valid, (void*)desc_valid, (void*)desc_valid, (void*)desc_valid };
// type: 1 sphere, 2 box, 3 capsule, 6 triangle mesh; mass 0 = static
static void actor(u8* scene, int type, float x, float y, float z, float a, float b, float mass, void* mesh)
{
    u8 s[0x100] = { 0 }, body[0x90] = { 0 }, d[0xA0] = { 0 }; void* list[1] = { s };
    P(s, 0) = g_shape_vt; U(s, 8) = type; pose(s + 0xC, 0, 0, 0); U(s, 0x3C) = 8; F(s, 0x50) = 1; F(s, 0x54) = -1; F(s, 0x58) = -1;
    if (type == 6) P(s, 0x88) = mesh; else { F(s, 0x84) = a; F(s, 0x88) = b; F(s, 0x8C) = type == 2 ? a : 0; }
    pose(d, x, y, z); U(d, 0x68) = 1; P(d, 0x70) = list; P(d, 0x78) = P(d, 0x80) = list + 1;
    if (mass > 0) {
        pose(body, 0, 0, 0); F(body, 0x3C) = mass; F(body, 0x30) = F(body, 0x34) = F(body, 0x38) = mass * a * a; F(body, 0x58) = 0.4f; F(body, 0x60) = 0.05f; F(body, 0x64) = -1; F(body, 0x70) = F(body, 0x74) = -1;
        U(body, 0x78) = 4; F(body, 0x7C) = -1; P(d, 0x30) = body;
    }
    if (!((void* (*)(void*, void*))V(scene, SCENE_CREATE_ACTOR))(scene, d)) die("actor not created");
}

typedef struct World { u8 *scene, *sys, *cloth[NCLOTH]; double us; } World;
static World g_w[2]; static World* g_now; static void* g_mesh[NCLOTH]; static void* g_ground; static int g_n[NCLOTH];
static void cloth_probe(u8* sys, float dt)
{
    if (*(u8**)(sys + 0x40) != *(u8**)(sys + 0x38)) g_now->sys = sys;
    LONGLONG t = now(); cloth_hook(sys, dt); g_now->us += to_us(now() - t);
}

// flags: 8 self-collision, 32 gravity, 64 bending, 128 orthogonal bending, 256 damping, 512 two-way collision, 2048 triangle collision, 16384 centre-of-mass damping
static const unsigned g_flags[7] = { 32 | 64, 32 | 64 | 256 | 512, 32 | 8, 32 | 64 | 128 | 512, 32 | 256 | 2048 | 512, 32 | 64 | 16384 | 256, 32 | 64 | 8 | 512 };
static void build(World* w)
{
    u8 d[0x100] = { 0 };
    F(d, 4) = -9.81f; F(d, 0x50) = 1 / 60.f; U(d, 0x54) = 8; U(d, 0x58) = 1; U(d, 0x74) = 1; U(d, 0x7C) = 4;
    U(d, 0xB4) = 5; U(d, 0xB8) = 4; U(d, 0xC0) = 100; U(d, 0xDC) = 32;
    w->sys = NULL; w->us = 0;
    if (!(w->scene = ((u8* (*)(void*, void*))V(g_sdk, SDK_CREATE_SCENE))(g_sdk, d))) die("scene not created");
    actor(w->scene, 6, -4, 0.3f, -4, 0, 0, 0, g_ground);
    for (int i = 0; i < NCLOTH / 2; ++i) {                       // two overlapping cloths share each group of bodies
        float x = i * 3.0f;
        actor(w->scene, 3, x + 0.6f, 1.6f, 0.6f, 0.35f, 0.9f, 0, NULL); actor(w->scene, 1, x + 1.2f, 1.2f, 1.2f, 0.4f, 0, 0, NULL);
        actor(w->scene, 2, x + 0.9f, 2.6f, 0.7f, 0.15f, 0.15f, 5, NULL); actor(w->scene, 1, x + 0.7f, 4.2f, 0.9f, 0.2f, 0, 20, NULL);
    }
    for (int i = 0; i < NCLOTH; ++i) {
        u8 c[0x180] = { 0 }; int n = g_n[i];
        P(c, 0) = g_mesh[i]; pose(c + 8, i / 2 * 3.0f + (i & 1) * 0.3f, 3.0f + (i & 1) * 0.4f, (i & 1) * 0.2f);
        F(c, 0x38) = 0.03f; F(c, 0x3C) = 0.02f; F(c, 0x40) = 1; F(c, 0x44) = 0.5f; F(c, 0x48) = 0.9f; F(c, 0x4C) = 1; F(c, 0x50) = 0.3f; F(c, 0x54) = 0.4f; F(c, 0x58) = 1;
        F(c, 0x5C) = 1.5f; F(c, 0x60) = 0.3f; F(c, 0x64) = 0.2f; F(c, 0x68) = 1.5f; F(c, 0x6C) = F(c, 0x70) = F(c, 0x74) = 1; U(c, 0x78) = 4 + i; U(c, 0x7C) = 2;
        if (i % 3 == 0) F(c, 0x8C) = 3;                          // wind
        F(c, 0x98) = 0.4f; F(c, 0x9C) = -1; F(c, 0x160) = 0.25f; U(c, 0x164) = g_flags[i % 7];
        if (!(w->cloth[i] = ((u8* (*)(void*, void*))V(w->scene, SCENE_CREATE_CLOTH))(w->scene, c))) die("cloth not created");
        if (i % 4 == 1) for (int k = 0; k < n; k += 4) {
            float p[3] = { i / 2 * 3.0f + 0.3f + k * 1.8f / (n - 1), 3.4f, 0.2f };
            ((void (*)(void*, unsigned, float*))V(w->cloth[i], CLOTH_ATTACH_VERTEX))(w->cloth[i], k, p);
        }
    }

}

static void step(World* w, int parallel, int frame)
{
    static float pos[64 * 64 * 3], nrm[64 * 64 * 3], coeff[64 * 64 * 3];
    for (int i = 2; i < NCLOTH; i += 4) {                        // what APEX does for a character's coat: a moving skinned pose limits every vertex (positions, normals, coefficients: slots 61-63)
        int n = g_n[i]; float cell = 1.8f / (n - 1);
        for (int k = 0; k < n * n; ++k) {
            pos[k * 3] = i / 2 * 3.0f + k % n * cell + 0.3f * sinf(frame * 0.08f); pos[k * 3 + 1] = 3 - 0.4f * (k / n) * cell; pos[k * 3 + 2] = k / n * cell;
            nrm[k * 3] = nrm[k * 3 + 2] = 0; nrm[k * 3 + 1] = 1; coeff[k * 3] = k / n * 0.03f; coeff[k * 3 + 1] = 0.5f; coeff[k * 3 + 2] = 0.05f;
        }
        for (int s = 0; s < 3; ++s) ((void (*)(void*, void*, unsigned))V(w->cloth[i], CLOTH_CONSTRAIN_POS + s))(w->cloth[i], s == 0 ? pos : s == 1 ? nrm : coeff, 12);
    }
    unsigned err = 0; g_now = w; g_ctl->enabled = parallel;
    ((void (*)(void*, float))V(w->scene, SCENE_SIMULATE))(w->scene, 1 / 60.f);
    if (!(((int (*)(void*, unsigned, int, unsigned*))V(w->scene, SCENE_FETCH))(w->scene, 1, 1, &err) & 0xFF)) die("fetchResults");
}

static unsigned g_mask;
// Returns the number of differing dwords; learn: only collect which dwords of the record are addresses.
static unsigned compare(int learn_mask, unsigned* particles)
{
    unsigned diff = 0; *particles = 0;
    if (!g_w[0].sys || !g_w[1].sys) die("ClothSystem::simulate was never called");
    u8 **a = *(u8***)(g_w[0].sys + 0x38), **b = *(u8***)(g_w[1].sys + 0x38); size_t n = *(u8***)(g_w[0].sys + 0x40) - a;
    if (n != NCLOTH) die("wrong number of cloths in the system");
    for (size_t i = 0; i < n; ++i) {
        unsigned np = cloth_particles(a[i]), *p = *(unsigned**)(a[i] + 0x21738), *q = *(unsigned**)(b[i] + 0x21738);
        if (np != cloth_particles(b[i])) return ~0u;
        *particles += np;
        for (unsigned k = 0; k < np * RECORD; ++k) if (p[k] != q[k]) { if (learn_mask) g_mask |= 1u << (k % RECORD); else if (!(g_mask >> (k % RECORD) & 1)) ++diff; }
    }
    return diff;
}

static int WINAPI test_main(HINSTANCE a, HINSTANCE b, LPSTR c, int d)
{
    (void)a; (void)b; (void)c; (void)d; int err = 0, bad = 0; char p[MAX_PATH + 64]; unsigned np = 0;
    SetUnhandledExceptionFilter(crashed);
    unsigned sd[7] = { 0x10000, 256, 2048, 0, 1, 32, 0xFFFFFFFF };
    g_sdk = ((u8* (*)(unsigned, void*, void*, void*, int*))(g_exe + CREATE_SDK))(0x2080300, NULL, &g_out, sd, &err);
    if (!g_sdk) die("no PhysX SDK");
    snprintf(p, sizeof(p), "%sPhysXCooking64.dll", g_dir); g_cook = LoadLibraryA(p); if (!g_cook) die("PhysXCooking64.dll");
    ((int (*)(void*, void*))GetProcAddress(g_cook, "NxInitCooking"))(NULL, &g_out);
    g_ground = grid(SDK_CREATE_TRIMESH, "NxCookTriangleMesh", 40, 0.8f, 0.3f);
    for (int i = 0; i < NCLOTH; ++i) { g_n[i] = 16 + (i * 5) % 32; g_mesh[i] = grid(SDK_CREATE_CLOTHMESH, "NxCookClothMesh", g_n[i], 1.8f / (g_n[i] - 1), 0); }
    void* probe = (void*)cloth_probe; DWORD old; u8* at = g_exe + g_sig[CLOTH_SYSTEM].rva;
    if (!cloth_original) die("cloth is not hooked");
    VirtualProtect(at, 16, PAGE_EXECUTE_READWRITE, &old); memcpy(at + 6, &probe, 8);
    g_ctl->min_us = 0;

    static const int threads[] = { 0, 2, 4, 8, 12 };
    for (int r = 0; r < 5; ++r) {
        int steps = 300, first = -1; unsigned par0 = g_ctl->calls_par, total = 0;
        g_ctl->threads = threads[r] ? threads[r] : 8;
        build(&g_w[0]); build(&g_w[1]);
        for (int f = 0; f < steps; ++f) {
            step(&g_w[0], 0, f); step(&g_w[1], r > 0, f);
            unsigned x = compare(r == 0, &np); if (x && first < 0) first = f; total += x != 0;
        }
        float lo = 1e9f, hi = -1e9f; u8** cl = *(u8***)(g_w[1].sys + 0x38);
        for (int i = 0; i < NCLOTH; ++i) for (unsigned k = 0; k < cloth_particles(cl[i]); ++k) { float y = ((float*)*(u8**)(cl[i] + 0x21738))[k * RECORD + 1]; lo = min(lo, y); hi = max(hi, y); }
        if (!r) {
            logf_("test: serial against serial, %d steps, %u particles: address dwords %08X", steps, np, g_mask);
            unsigned bits = 0; for (int i = 0; i < 32; ++i) bits += g_mask >> i & 1; if (bits > 8) die("two serial runs differ in more than addresses");
        } else {
            unsigned par = g_ctl->calls_par - par0;
            logf_("test: %d threads, %d steps (%u threaded), %u particles: %u steps differ (first %d); cloth %.0f us serial, %.0f us threaded; dword 1 in [%.2f, %.2f]", threads[r], steps, par, np, total, first,
                  g_w[0].us / steps, g_w[1].us / steps, lo, hi);
            if (total || par < (unsigned)steps - 5) bad = 1;
        }
        ((unsigned*)*(u8**)(cl[NCLOTH - 1] + 0x21738))[RECORD] ^= 1;   // the comparison must notice a single wrong bit
        if (r && !compare(0, &np)) die("the comparison is blind");
        for (int i = 0; i < 2; ++i) ((void (*)(void*, void*))V(g_sdk, SDK_RELEASE_SCENE))(g_sdk, g_w[i].scene);
    }
    logf_("test: %s", bad ? "FAILED" : "passed");
    TerminateProcess(GetCurrentProcess(), bad);
    return 0;
}
BOOL WINAPI DllMain(HINSTANCE dll, DWORD reason, LPVOID reserved)
{
    if (reason != DLL_PROCESS_ATTACH) return TRUE;
    module_main(dll, reason, reserved);
    static const u8 jmp[6] = { 0xFF, 0x25 }; u8* at = g_exe + WINMAIN; void* to = (void*)test_main; DWORD old;
    if (!fluid_original || !VirtualProtect(at, 14, PAGE_EXECUTE_READWRITE, &old)) die("not the supported exe");
    memcpy(at, jmp, 6); memcpy(at + 6, &to, 8);
    return TRUE;
}
