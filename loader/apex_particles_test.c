// apex_particles_test.c - compares par_apex_particles.c with the original code of APEX_BasicIOSCHECKED_x86.dll and APEX_IOFXCHECKED_x86.dll, through the hooks the
// loader installs: both run on the same memory, and every byte of it must be the same afterwards (a write to a wrong place shows as well).  Times both.
// Not part of the loader.  Build (Linux, as build.sh): clang-cl ... apex_particles_test.c par_apex_particles.c par_apex_jet.c ;
// run: apex_particles_test.exe <APEX_BasicIOS DLL> <APEX_IOFX DLL> [seconds]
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
static unsigned st_par, st_odd; static double st_wall;
void par_ctl_push(unsigned flags, double w) { st_wall += w; if (flags == PC_FLAG_PAR) ++st_par; }
void par_ctl_last_parallel_kind(unsigned kind, unsigned packets, unsigned particles, unsigned tasks, unsigned woken, double wall, double work, double longest, double pred, int threads)
{ if (longest > wall * 1.01 + .01 || work > wall * threads * 1.01 + .05 || woken + 1 != (unsigned)threads) ++st_odd; }
static unsigned g_seed = 12345;
static unsigned rnd(void) { g_seed ^= g_seed << 13; g_seed ^= g_seed >> 17; g_seed ^= g_seed << 5; return g_seed; }
static float rf(float a, float b) { return a + (b - a) * (float)(rnd() >> 8) / 16777216.0f; }
static double ms(void) { LARGE_INTEGER t, f; QueryPerformanceCounter(&t); QueryPerformanceFrequency(&f); return t.QuadPart * 1e3 / f.QuadPart; }
#define NONE (-3.40282347e+38f)

// ---- one block of memory that holds everything a case uses
enum { BYTES = 48 << 20 };
static unsigned char *mem, *first, *after; static unsigned used; static char* ios; static char* iofx;
static void* get(unsigned bytes) { void* p = mem + used; used += (bytes + 79) & ~15u; if (used > BYTES) { printf("memory\n"); exit(2); } return p; }
static void* zero(unsigned bytes) { void* p = get(bytes); memset(p, 0, bytes + 16); return p; }
static float* floats(unsigned n, float a, float b) { float* p = (float*)get(n * 4); for (unsigned i = 0; i < n; ++i) p[i] = rf(a, b); return p; }
static void** buf(void* data) { void** p = (void**)get(4); *p = data; return p; }
#define AT(p, off, t) (*(t*)((char*)(p) + (off)))
static long long g_bytes; static int g_said; static unsigned g_fixed;                                                   // argument 6: particles per case, for times
static double g_time[2][3]; static int g_cases[3]; static long long g_bad[3];
typedef void (__fastcall *run_fn)(void* task);
static void both(int what, int c, run_fn orig, run_fn hook, void* task)
{
    unsigned csr = _mm_getcsr(), mode = c % 3 == 1 ? csr | 0x8040 : c % 17 == 0 ? csr | 0x6000 : csr; double t;
    memcpy(first, mem, used);
    _mm_setcsr(mode); t = ms(); orig(task); g_time[0][what] += ms() - t; _mm_setcsr(csr);
    memcpy(after, mem, used); memcpy(mem, first, used);
    _mm_setcsr(mode); t = ms(); hook(task); g_time[1][what] += ms() - t; _mm_setcsr(csr);
    for (unsigned i = 0; i < used; i += 4) {
        if (*(int*)(mem + i) == *(int*)(after + i)) continue;
        float a = *(float*)(mem + i), b = *(float*)(after + i); if (a != a && b != b) continue;
        ++g_bad[what]; if (g_said++ < 6) printf("step %d case %d offset %X: %08X, original %08X\n", what, c, i, *(int*)(mem + i), *(int*)(after + i));
    }
    g_bytes += used; ++g_cases[what];
}

// ---- moving
static float g_dt; static float g_eye[3];
static float __fastcall get_dt(void* s, void* edx) { return g_dt; }
static void __fastcall get_eye(void* s, void* edx, float* out, unsigned k) { memcpy(out, g_eye, 12); }
static void __fastcall moved(unsigned* s, void* edx, float dt, unsigned n, unsigned n2, unsigned count) { s[1] = *(unsigned*)&dt; s[2] = n; s[3] = n2; s[4] = count; }
static void move_case(int c)
{
    static void *vt_scene[64], *vt_iofx[4]; vt_scene[0xB8 / 4] = (void*)get_dt; vt_scene[0x68 / 4] = (void*)get_eye; vt_iofx[2] = (void*)moved;
    unsigned n = c % 4 == 0 ? rnd() % 500 : 500 + rnd() % 30000, old = c % 5 == 0 ? n : rnd() % (n + 1), inj = n - old + (c % 3 ? rnd() % 2000 : 0); if (g_fixed) { n = g_fixed; old = n - 800; inj = 1000; } unsigned all = 2 * (n + old + inj) + 4096, k = 1 + rnd() % 6;
    used = 0; memset(mem, 0, 4096); g_dt = rf(.001f, .05f); for (int i = 0; i < 3; ++i) g_eye[i] = rf(-50, 50);
    unsigned char *a = (unsigned char*)zero(0x400), *task = (unsigned char*)zero(0x20), *sc = (unsigned char*)zero(0x80); void** scene = (void**)get(8); *scene = vt_scene; void** done = (void**)zero(32); *done = vt_iofx;
    AT(task, 0x18, void*) = a; AT(a, 0x78, void*) = sc; AT(sc, 0x48, void*) = scene; AT(a, 0x7C, void*) = done;
    float* params = floats(k * 6, 0, 2); AT(sc, 0x78, void*) = params;
    for (unsigned i = 0; i < k; ++i) { params[i * 6] = rf(1, 100); params[i * 6 + 4] = rnd() % 7 == 0 ? 3.40282347e+38f : rf(-1, 1); ((unsigned*)params)[i * 6 + 5] = rnd() % 9; }
    AT(a, 0xA4, unsigned) = k; AT(a, 0x2E8, void*) = zero(64); AT(a, 0x318, unsigned) = 1 + rnd() % 9;
    AT(a, 0xEC, unsigned) = old; AT(a, 0xF0, unsigned) = c % 50 == 1 ? 0 : n; AT(a, 0xF4, unsigned) = inj;
    for (int i = 0xD0; i <= 0xE0; i += 4) AT(a, i, float) = rf(-10, 10);
    float* ben = floats(all, 0, 5); int dead = rnd() % 4; unsigned lost = 0; for (unsigned i = 0; i < old + inj; ++i) if (rnd() % 100 < (unsigned)dead * 4) { ben[i] = NONE; ++lost; }
    float lo = 1e30f, hi = -1e30f; unsigned live = 0; for (unsigned i = 0; i < old + inj; ++i) if (ben[i] != NONE) { if (ben[i] < lo) lo = ben[i]; if (ben[i] > hi) hi = ben[i]; ++live; }
    AT(a, 0x1B0, void*) = ben; AT(a, 0xFC, float) = lo; AT(a, 0x100, float) = hi; AT(a, 0x10C, float) = lo; AT(a, 0x110, float) = hi; AT(a, 0x104, unsigned) = live > inj ? live - inj : 0;
    AT(a, 0x39C, void*) = zero((old + 4) * 4); AT(a, 0x80, void*) = buf(floats(all * 4, -30, 30)); AT(a, 0x84, void*) = buf(floats(all * 4, -9, 9)); AT(a, 0x88, void*) = buf(floats(all * 4, 0, 1));
    unsigned *id = (unsigned*)get(all * 4), *in = (unsigned*)get(all * 4), *map = (unsigned*)get((old + 4) * 4); for (unsigned i = 0; i < all; ++i) { id[i] = rnd() % 30 ? (rnd() % 3) << 16 | rnd() % 4 : 0xFFFFFFFF; in[i] = rnd() % k; } for (unsigned i = 0; i < old; ++i) map[i] = rnd() % old;
    AT(a, 0x90, void*) = buf(id); AT(a, 0x17C, void*) = in; AT(a, 0x98, void*) = buf(map); AT(a, 0x94, void*) = buf(zero((old + n + 4) * 4)); AT(a, 0x9C, void*) = buf(floats(all, 0, 1));
    float *life = floats(all, .5f, 8), *left = floats(all, 0, 1); for (unsigned i = 0; i < all; ++i) left[i] = rnd() % 20 ? left[i] * life[i] : 0; AT(a, 0x114, void*) = life; AT(a, 0x148, void*) = left;
    AT(a, 0x320, int) = c % 3 != 0; AT(a, 0x324, void*) = floats(all * 4, -5, 5); 
    {                                                                      // collision: spheres, capsules, boxes, planes with random places, and triangle meshes
        unsigned char* e = (unsigned char*)zero(64 * 28); float* s = floats(0x2400 / 4, -9, 9); unsigned which = rnd() % 5; AT(a, 0x394, unsigned) = which; AT(a, 0x3DC, void*) = e; AT(e, which * 28 + 8, unsigned) = (unsigned)s - 4096; AT(a, 0x3C8, unsigned) = 4096;
        s[0] = rf(0, .3f); s[1] = rf(0, .5f); for (int i = 2; i < 8; ++i) ((int*)s)[i] = 0; for (int i = 2; i < 6; ++i) ((int*)s)[i] = rnd() % 4;
        unsigned tris = 60, verts = 40; float* v = floats(verts * 4, -25, 25); unsigned* t = (unsigned*)get(tris * 12); for (unsigned i = 0; i < tris * 3; ++i) t[i] = rnd() % verts;
        for (int i = 0x23E8; i <= 0x23F8; i += 4) AT(s, i, void*) = NULL; AT(s, 0x23F4, void*) = v; AT(s, 0x23F8, void*) = t; ((int*)s)[7] = c % 2 ? 1 + rnd() % 2 : 0;
        for (int i = 0; i < 2; ++i) {
            unsigned char* m = (unsigned char*)s + 0x1D30 + i * 0xAC; float* f = (float*)m;                                                   // inverse pose, pose: near the identity; bounds
            for (int z = 0; z < 0xA0 / 4; ++z) f[z] = rf(-.2f, .2f); for (int z = 0; z < 3; ++z) { f[0x28 / 4 + z] = -rf(10, 40); f[0x34 / 4 + z] = rf(10, 40); f[0x40 / 4 + z * 4] = f[0x70 / 4 + z * 4] = 1; }
            AT(m, 0xA0, unsigned) = 1 + rnd() % 8; AT(m, 0xA4, unsigned) = 3 * (rnd() % 40); AT(m, 0xA8, unsigned) = 0;
        }
    }
    both(0, c, (run_fn)(ios + 0x15D50), *(run_fn*)(ios + 0x63A84), task);
}

// ---- volumes and sorting
static void* __fastcall get_tasks(void* s) { return s; }
static void* __fastcall get_task(void* s, void* edx, unsigned id) { return NULL; }
static void __fastcall act(void* s) { ++((unsigned*)s)[16]; }
static void array(void* at, unsigned cap) { AT(at, 0, void*) = zero(cap * 4 + 16); AT(at, 4, unsigned) = rnd() % 3; AT(at, 8, unsigned) = cap; }
static void sort_case(int c)
{
    static void *vt[64], *vt_act[8]; vt[0x70 / 4] = (void*)get_tasks; vt[0x38 / 4] = (void*)get_task; vt_act[4] = (void*)act;
    unsigned nc = 1 + rnd() % 6, nv = c % 11 == 0 ? 0 : 1 + rnd() % 5, ids = c % 4 == 0 ? rnd() % 3000 : 3000 + rnd() % 60000, in = c % 4 == 0 ? rnd() % (ids + 1) : ids - rnd() % 3000; if (g_fixed) { ids = g_fixed + 1000; in = g_fixed; nv = 1; nc = 1; }
    used = 0; unsigned char *m = (unsigned char*)zero(0x300), *od = (unsigned char*)zero(0x140), *task = (unsigned char*)zero(0x20), *vols = (unsigned char*)zero(nv * 0x30 + 16), *sc = (unsigned char*)zero(0x60); void** scene = (void**)get(8); *scene = vt;
    for (int i = 0x270; i < 0x2F0; i += 4) AT(m, i, unsigned) = rnd(); AT(m, 0x2E8, char) = rnd() & 1; AT(m, 0x2F0, char) = rnd() % 3 == 0; AT(m, 0x2F1, char) = rnd() & 1; AT(m, 0x88, unsigned) = rnd(); AT(m, 0x84, unsigned) = 7;
    AT(task, 0x18, void*) = m; AT(m, 0xD8, void*) = od; AT(m, 0x94, void*) = sc; AT(sc, 0x44, void*) = scene; AT(sc, 0x40, void*) = zero(0x100); AT(od, 0x94, short) = (short)rnd();
    AT(m, 0x40, unsigned) = nc; AT(m, 0x4C, unsigned) = nv; AT(m, 0x48, void*) = vols; array(m + 0x54, 64); array(m + 0x60, 64); array(m + 0x6C, 64);
    for (unsigned v = 0; v < nv; ++v) {
        unsigned char* o = vols + v * 0x30; float* f = (float*)o; unsigned* t = (unsigned*)zero(nc * 4); AT(o, 0, int) = rnd() % 6 != 0; AT(o, 0x1C, unsigned) = rnd() % 3; AT(o, 0x24, void*) = t;
        for (int k = 1; k < 4; ++k) { f[k] = rf(-40, 5); f[k + 3] = rf(0, 40); if (c % 3 == 0) { f[k] = -100; f[k + 3] = 100; } }
        for (unsigned k = 0; k < nc; ++k) if (rnd() % 6) { unsigned char* a = (unsigned char*)zero(0x148); AT(a, 0x108, void*) = vt_act; t[k] = (unsigned)a; }
    }
    AT(od, 0x90, unsigned) = ids; AT(od, 0x8C, unsigned) = in; float* pos = floats(ids * 4 + 4, -42, 42); if (c % 9 == 0 && ids) for (int i = 0; i < 20; ++i) ((unsigned*)pos)[rnd() % (ids * 4)] = 0x7FC00000;
    unsigned *id = (unsigned*)get(ids * 4 + 4), *st = (unsigned*)get(in * 4 + 4); for (unsigned i = 0; i < ids; ++i) id[i] = rnd() % 15 ? (rnd() % (nv + 1)) << 16 | rnd() % (nc + (rnd() % 20 == 0)) : 0xFFFFFFFF;
    for (unsigned i = 0; i < in; ++i) st[i] = i; for (unsigned i = in; i > 1; --i) { unsigned j = rnd() % i, t = st[j]; st[j] = st[i - 1]; st[i - 1] = t; } for (unsigned i = 0; i < in; ++i) st[i] = rnd() % 25 ? st[i] | (rnd() % 9 == 0 ? 0x80000000u : 0) : 0xFFFFFFFF;
    AT(od, 0x18, void*) = buf(pos); AT(od, 0x28, void*) = buf(id); AT(od, 0x2C, void*) = buf(st); AT(od, 0x30, void*) = buf(zero((ids + in + 4) * 4)); AT(m, 0x78, void*) = zero((ids + in + 4) * 4);
    both(1, c, (run_fn)(iofx + 0x1AF60), *(run_fn*)(iofx + 0x949A0), task);
}

// ---- modifiers and sprites
static unsigned g_scene_seed; static unsigned __fastcall get_seed(void* s) { return g_scene_seed; }
static void sprite_case(int c)
{
    static void* vt[64]; vt[0xC4 / 4] = (void*)get_seed; g_scene_seed = rnd(); used = 0;
    static const struct { unsigned short f; char kind; } mods[] = { { 0x7350, 0 }, { 0x74D0, 0 }, { 0x7580, 1 }, { 0x75E0, 1 }, { 0x7670, 1 }, { 0x76D0, 1 }, { 0x7760, 2 }, { 0x7990, 1 }, { 0x7A20, 1 }, { 0x7AB0, 1 }, { 0x7BC0, 0 }, { 0x7C10, 0 }, { 0x7CC0, 2 }, { 0x7D90, 0 }, { 0x7DE0, 3 }, { 0x7400, 0 }, { 0x77F0, 0 }, { 0x78C0, 0 } };
    unsigned n = g_fixed ? g_fixed : c % 4 == 0 ? rnd() % 700 : 700 + rnd() % 30000, at = rnd() % 100, ids = n + at + 50 + rnd() % 500, fresh = c % 5 == 0 ? 0 : c % 5 == 1 ? 100 : 1 + rnd() % 10, stride = 0x60;
    unsigned char *a = (unsigned char*)zero(0x148), *m = (unsigned char*)zero(0x300), *od = (unsigned char*)floats(0x140 / 4, -2, 2), *sc = (unsigned char*)zero(0x60); void** scene = (void**)get(8); *scene = vt;
    AT(a, 0x7C, void*) = m; AT(a, 0x78, void*) = sc; AT(sc, 0x44, void*) = scene; AT(m, 0xD8, void*) = od; AT(a, 0x11C, void*) = a; AT(a, 0x138, unsigned) = at; AT(a, 0x13C, unsigned) = n; AT(a, 0xE0, char) = c % 23 == 1;
    unsigned char* par = (unsigned char*)get(32 * 40); AT(a, 0xFC, void*) = par; int used_random = c % 3 ? 1 : 0;
    for (int l = 0; l < 2; ++l) {
        unsigned cnt = rnd() % 6, *list = (unsigned*)zero(8 * 8); AT(a, l ? 0xF0 : 0xE4, void*) = list; AT(a, l ? 0xF4 : 0xE8, unsigned) = cnt;
        for (unsigned i = 0; i < cnt; ++i) {
            int k = rnd() % (l ? c % 19 == 2 ? 18 : 15 : used_random ? 18 : 15); unsigned off = (l * 8 + i) * 32; float* p = (float*)(par + off); for (int z = 0; z < 8; ++z) p[z] = rf(.1f, 2); if (k == 14) p[1] = p[0] + rf(.1f, 9);
            if (mods[k].kind) {
                unsigned pts = rnd() % 7; float* q = floats(pts * 2 + 2, 0, 1); float x = rf(-.2f, .3f); for (unsigned z = 0; z < pts; ++z) { q[z * 2] = x; x += rnd() % 5 ? rf(0, .4f) : 0; }
                unsigned* cv = (unsigned*)zero(16); cv[0] = (unsigned)iofx + 0x93840; cv[1] = (unsigned)q; cv[2] = pts; cv[3] = pts;
                int w = mods[k].kind == 2 ? 0 : mods[k].kind == 1 ? 1 : 3; ((unsigned*)p)[w] = (unsigned)cv; if (w) ((unsigned*)p)[w - 1] = rnd() % 3;
            }
            list[i * 2] = (unsigned)iofx + 0x30000 + mods[k].f; list[i * 2 + 1] = off;
        }
    }
    unsigned *st = (unsigned*)get(ids * 4), *list = (unsigned*)get((at + n + 4) * 4); for (unsigned i = 0; i < ids; ++i) st[i] = i | (rnd() % 100 < fresh ? 0x80000000u : 0); for (unsigned i = 0; i < at + n; ++i) list[i] = (i * 7 + 3) % ids;
    for (unsigned i = ids; i > 1; --i) { unsigned j = rnd() % i, t = st[j]; st[j] = st[i - 1]; st[i - 1] = t; }
    float* pos = floats(ids * 4, -30, 30); if (c % 9 == 3) for (int i = 0; i < 3; ++i) ((unsigned*)pos)[rnd() % (ids * 4)] = 0x7FC00000; if (c % 7 == 0) for (int i = 0; i < 99; ++i) pos[rnd() % (ids * 4)] = rnd() & 1 ? -0.f : 0.f;
    AT(od, 0x18, void*) = buf(pos); AT(od, 0x1C, void*) = buf(floats(ids * 4, -3, 3)); AT(od, 0x24, void*) = c % 2 ? buf(floats(ids, 0, 2)) : NULL; AT(od, 0x2C, void*) = buf(st); AT(od, 0x30, void*) = buf(zero((at + n) * 4)); AT(od, 0x34, void*) = buf(floats(ids, 0, 2));
    AT(od, 0x118, void*) = list; AT(od, 0x11C, void*) = get((at + n) * 4);
    for (int l = 0; l < 2; ++l) { unsigned** t = (unsigned**)get(16); for (int k = 0; k < 3; ++k) t[k] = (unsigned*)floats(ids * 4, .1f, 2); AT(od, l ? 0x104 : 0x100, void*) = t; AT(od, l ? 0x110 : 0x10C, void*) = buf(floats(ids * 4, -3, 3)); }
    static const int place[10] = { 0, 0x50, 0x10, 0x20, 0x2C, 0x1C, 0xC, 0x38, 0x3C, 0x40 }; for (int k = 0; k < 10; ++k) { AT(od, 0xB0 + k * 4, int) = rnd() % 5 ? place[k] : -1; AT(od, 0xD8 + k * 4, int) = stride; }
    unsigned char* rb = (unsigned char*)zero(0x20); AT(od, 0xA4, void*) = rb; AT(rb, 0x10, void*) = zero((at + n + 1) * stride);
    both(2, c, (run_fn)(iofx + 0xFDC0), *(run_fn*)(iofx + 0x93374), a + 0x108);
}

static LONG WINAPI crashed(EXCEPTION_POINTERS* x)
{
    char *at = (char*)x->ExceptionRecord->ExceptionAddress; HMODULE m = NULL; GetModuleHandleExA(6, at, &m); CONTEXT* r = x->ContextRecord;
    printf("crash %lX at %s+%X, address %p; eax %lX ebx %lX ecx %lX edx %lX esi %lX edi %lX; mem %p used %X\n", x->ExceptionRecord->ExceptionCode, m == (HMODULE)ios ? "BasicIOS" : m == (HMODULE)iofx ? "IOFX" : m ? "test" : "?", (unsigned)(at - (char*)m), (void*)x->ExceptionRecord->ExceptionInformation[1], r->Eax, r->Ebx, r->Ecx, r->Edx, r->Esi, r->Edi, mem, used);
    fflush(stdout); ExitProcess(3);
}
int main(int argc, char** argv)
{
    SetUnhandledExceptionFilter(crashed);
    ios = argc > 2 ? (char*)LoadLibraryExA(argv[1], NULL, DONT_RESOLVE_DLL_REFERENCES) : NULL; iofx = ios ? (char*)LoadLibraryExA(argv[2], NULL, DONT_RESOLVE_DLL_REFERENCES) : NULL;
    if (!iofx) { printf("cannot load the DLLs\n"); return 2; }
    double secs = argc > 3 ? atof(argv[3]) : 20; if (argc > 4) g_seed = atoi(argv[4]); if (argc > 6) g_fixed = atoi(argv[6]);
    mem = VirtualAlloc(NULL, BYTES, MEM_COMMIT, PAGE_READWRITE); first = VirtualAlloc(NULL, BYTES, MEM_COMMIT, PAGE_READWRITE); after = VirtualAlloc(NULL, BYTES, MEM_COMMIT, PAGE_READWRITE);
    g_ctl->enabled = 1; g_ctl->min_us = 0; g_ctl->target_us = 1; par_apex_jet_poll();
    if (*(char**)(ios + 0x63A84) == ios + 0x15D50 || *(char**)(iofx + 0x949A0) == iofx + 0x1AF60 || *(char**)(iofx + 0x93374) == iofx + 0xFDC0) { printf("not hooked\n"); return 2; }
    static void (*const step[3])(int) = { move_case, sort_case, sprite_case }; static const char* const name[3] = { "moving", "sorting", "sprites" }; int bad = 0;
    for (int w = 0; w < 3; ++w) {
        if (argc > 5 && atoi(argv[5]) != w) continue;
        int c = 0; unsigned p0 = st_par; g_bytes = 0;
        for (double end = ms() + secs * 333; ms() < end; ++c) { g_ctl->threads = c % 4 == 1 ? 2 + rnd() % 15 : 12; step[w](c); }
        printf("%s: %d cases (%u on the pool), %lld MB compared, %lld values differ; original %.2f ms, hooked %.2f ms on average\n", name[w], g_cases[w], st_par - p0, g_bytes >> 20, g_bad[w], g_time[0][w] / c, g_time[1][w] / c); fflush(stdout);
        bad |= g_bad[w] != 0 || st_par - p0 < (unsigned)c / 3;
    }
    printf("statistics: %u odd reports, %.1f ms reported of %.1f measured\n", st_odd, st_wall, g_time[1][0] + g_time[1][1] + g_time[1][2]);
    return bad || st_odd;
}
