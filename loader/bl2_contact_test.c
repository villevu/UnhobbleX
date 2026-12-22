// bl2_contact_test.c - compares par_bl2_contact.c with the original code of the PhysXCore.dll of The Bureau, Borderlands 2, Arkham City, Alice: Madness Returns or
// Borderlands: The Pre-Sequel, bit for bit, and times both.
// Not part of the loader.  Build (Linux, as build.sh): clang-cl ... bl2_contact_test.c ; run: bl2_contact_test.exe <PhysXCore.dll> [seconds] [sse] [seed]
// With "loader" instead of "sse", PhysXLoader.dll, PhysXCore.dll (with cudart32_41_22.dll) and a physx_par.txt saying 12 beside the test are used: the finished loader installs its hooks as in the game.
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <math.h>
#include "par_bl2_contact.c"
static const ContactBuild* g_b; static unsigned g_alloc;                                                         // which core, and its allocator pointer
static ParCtl g_c; ParCtl* g_ctl = &g_c;
void logf_(const char* f, ...) { va_list a; va_start(a, f); vprintf(f, a); va_end(a); puts(""); }
static unsigned g_seed = 12345;
static unsigned rnd(void) { g_seed ^= g_seed << 13; g_seed ^= g_seed >> 17; g_seed ^= g_seed << 5; return g_seed; }
static float rf(float a, float b) { return a + (b - a) * (float)(rnd() >> 8) / 16777216.0f; }
static double ms(void) { LARGE_INTEGER t, f; QueryPerformanceCounter(&t); QueryPerformanceFrequency(&f); return t.QuadPart * 1e3 / f.QuadPart; }
static void set_fpu(int c) { _mm_setcsr(0x1F80 | (c % 3 == 1 ? 0x8040 : 0) | (c % 19 == 0 ? (rnd() & 3) << 13 : 0)); }

enum { NV = 3000, NT = 6000, NP = 400 };
static float verts[NV * 3 + 1]; static unsigned tris[NT * 3]; static unsigned char pa[NP * 0x80], pb[NP * 0x80], pc[NP * 0x80];
static const float odd[] = { 0, -0.f, 1, -1, 1e-40f, 1e9f, -3e9f, 1e30f, .5f, 1e-20f };
static int nt_mesh;
static void make_mesh(int c)                                               // a bumpy sheet, like ground; some cases with triangles that share corners, have no area, or odd numbers
{
    int n = 8 + rnd() % 40; float s = rf(.05f, 3), h = c % 4 ? s * rf(0, 2) : 0, o = c % 5 == 0 ? rf(-500, 500) : 0; nt_mesh = 0;
    for (int y = 0; y < n; ++y) for (int x = 0; x < n; ++x) { float* v = verts + (y * n + x) * 3; v[0] = o + x * s; v[1] = rf(-h, h); v[2] = y * s - o; if (c % 11 == 0 && rnd() % 20 == 0) v[rnd() % 3] = odd[rnd() % 10]; }
    for (int y = 0; y + 1 < n; ++y) for (int x = 0; x + 1 < n; ++x) {
        unsigned a = y * n + x, q[6] = { a, a + n, a + 1, a + 1, a + n, a + n + 1 }; memcpy(tris + nt_mesh * 3, q, 24);
        if (c % 7 == 0 && rnd() % 8 == 0) tris[nt_mesh * 3 + rnd() % 3] = tris[nt_mesh * 3 + rnd() % 3];
        if (rnd() % 4 == 0) { unsigned t = tris[nt_mesh * 3 + 3]; tris[nt_mesh * 3 + 3] = tris[nt_mesh * 3 + 4]; tris[nt_mesh * 3 + 4] = t; }
        nt_mesh += 2;
    }
}

// ---- the box loop, entered in the middle of 1F95C0 with the frame it would have there
static void* g_enter; static int city;                                     // Arkham City has a larger frame
static __declspec(naked) void __cdecl run_box(void* collider, const unsigned* leaf, unsigned leaves, const unsigned* table)
{
    __asm {
        push ebp
        mov ebp, esp
        push 0
        push 0
        push 0
        call inner
        pop ebp
        ret
    inner:
        mov edx, ebp
        sub esp, 0xC0
        cmp city, 0
        je frame
        sub esp, 8
    frame:
        push ebx
        push ebp
        push esi
        push edi
        mov edi, [edx + 8]
        mov eax, [edx + 12]
        mov [esp + 0x38], eax
        mov [esp + 0x28], eax
        mov eax, [edx + 16]
        mov [esp + 0x2C], eax
        mov [esp + 0x24], eax
        mov eax, [edx + 20]
        mov [esp + 0x90], eax
        mov [esp + 0x80], eax
        xor ebp, ebp
        jmp dword ptr [g_enter]
    }
}
// the core's allocator
static void* __fastcall al(void* self, void* edx, unsigned n, unsigned t) { return malloc(n); }
static void __fastcall fr(void* self, void* edx, void* p) { free(p); }
static void* vt[8] = { (void*)al, (void*)fr, (void*)fr, (void*)fr, (void*)fr, (void*)fr, (void*)fr, (void*)fr }; static void* alloc_obj[1] = { vt };

// ---- several threads at once on the same mesh, each with its own particles, as in a packet stage
typedef struct Many { const Mesh* mesh; const unsigned char *in, *want; const unsigned short* ids; unsigned n; const unsigned* tl; unsigned nt; float r1, r2; void* f; volatile LONG bad, runs; } Many;
static DWORD WINAPI many(void* a)
{
    Many* q = (Many*)a; unsigned char* p = (unsigned char*)malloc(sizeof(pa));
    for (int i = 0; i < 300; ++i) {
        unsigned n = i % 3 ? q->n : 1 + i % q->n; memcpy(p, q->in, sizeof(pa));
        ((void (__cdecl*)(const Mesh*, unsigned char*, const unsigned short*, unsigned, const unsigned*, unsigned, float, float))q->f)(q->mesh, p, q->ids, n, q->tl, q->nt, q->r1, q->r2);
        for (unsigned k = 0; k < n; ++k) if (memcmp(p + q->ids[k] * 0x80, q->want + q->ids[k] * 0x80, 0x80)) _InterlockedIncrement(&q->bad);
        _InterlockedIncrement(&q->runs);
    }
    free(p); return 0;
}

int main(int argc, char** argv)
{
    HMODULE m = argc > 1 ? LoadLibraryExA(argv[1], NULL, DONT_RESOLVE_DLL_REFERENCES) : NULL; if (!m) { printf("cannot load the DLL\n"); return 2; }
    HMODULE o = NULL; { char tmp[MAX_PATH]; strcpy(tmp, "orig_core.dll"); CopyFileA(argv[1], tmp, FALSE); o = LoadLibraryExA(tmp, NULL, DONT_RESOLVE_DLL_REFERENCES); }       // a second copy that stays unpatched
    if (!o || o == m) { printf("no second copy\n"); return 2; }
    static const struct { int game; unsigned alloc; } allocs[] = { { PC_GAME_BUREAU, 0x2C4D34 }, { PC_GAME_BL2, 0x2CA0BC }, { PC_GAME_ARKHAM_CITY, 0x35DD04 }, { PC_GAME_ALICE, 0x35E7C4 }, { PC_GAME_TPS, 0x2C4434 } };
    for (int i = 0; i < (int)(sizeof(g_contact) / sizeof(g_contact[0])); ++i) { const ContactBuild* b = &g_contact[i]; const unsigned char* q = (unsigned char*)o + b->site; if (q[0] == 0xE8 && *(int*)(q + 1) == (int)(b->contact - b->site - 5)) g_b = b; }
    for (int i = 0; g_b && i < (int)(sizeof(allocs) / sizeof(allocs[0])); ++i) if (allocs[i].game == g_b->game) g_alloc = allocs[i].alloc;
    if (g_b && !g_alloc) { printf("no allocator pointer for core %d\n", g_b->game); return 2; }
    if (!g_b) { printf("unknown core\n"); return 2; } printf("core %d\n", g_b->game); city = g_b->game == PC_GAME_ARKHAM_CITY || g_b->game == PC_GAME_ALICE;
    double secs = argc > 2 ? atof(argv[2]) : 20; if (argc > 4) g_seed = atoi(argv[4]) | 1;
    g_ctl->enabled = 1; g_ctl->threads = 12; g_ctl->log_stats = 1;
    void* fresh = NULL;
    if (argc > 3 && !strcmp(argv[3], "loader")) {
        HMODULE l = LoadLibraryA(".\\PhysXLoader.dll"); void* (__cdecl *create)(unsigned, void*, void*, const void*, int*) = l ? (void*)GetProcAddress(l, "NxCreatePhysicsSDK") : NULL; int err = -1;
        if (!create) { printf("no loader\n"); return 2; }
        static const unsigned desc[16] = { 0x10000, 0x100, 0x800, 0, 2, 0x40, 8, 0 }; void* sdk = create(0x02080400, NULL, NULL, desc, &err); m = GetModuleHandleA("PhysXCore.dll"); printf("SDK %s, error %d\n", sdk ? "created" : "missing", err); if (!m || !sdk) return 2;
        unsigned char* site = (unsigned char*)m + g_b->site; fresh = site + 5 + *(int*)(site + 1); if (((unsigned char*)m)[g_b->box] != 0xE9 || fresh == (char*)m + g_b->contact) { printf("not hooked\n"); return 2; }
    } else par_bl2_contact_install((unsigned char*)m, g_b->game);
    if (!g_on && !fresh) return 2; if (argc > 3 && !strcmp(argv[3], "sse")) g_wide = 0;
    DWORD old; if (!fresh) *(void**)((char*)m + g_alloc) = alloc_obj; *(void**)((char*)o + g_alloc) = alloc_obj;
    void* orig = g_orig_contact; (void)old; printf("%d lanes\n", g_wide ? 8 : 4);
    long long cases = 0, bad = 0, pairs = 0, hits = 0, flags2 = 0; double to = 0, tn = 0;
    static unsigned tl[NT]; static unsigned short ids[NP]; static struct { unsigned r0, r4; const float* v; const unsigned* t; } mesh = { 0, 0, verts, tris };
    int said = 0;
    for (double end = ms() + secs * 500; ms() < end; ++cases) {            // ---- particles against triangles
        int c = (int)cases; make_mesh(c); unsigned nt = c % 6 == 0 ? rnd() % 12 : 1 + rnd() % 200, n = rnd() % 60; float r1 = rf(.001f, .6f), r2 = r1 * rf(.5f, 2);
        if (nt > (unsigned)nt_mesh) nt = nt_mesh; unsigned t0 = rnd() % (nt_mesh - nt + 1);
        for (unsigned i = 0; i < nt; ++i) tl[i] = c % 3 ? t0 + i : rnd() % nt_mesh;
        for (unsigned i = 0; i < sizeof(pa); ++i) pa[i] = (unsigned char)rnd();
        for (int i = 0; i < NP; ++i) {
            float* p = (float*)(pa + i * 0x80); const float* q = verts + tris[tl[nt ? rnd() % nt : 0] * 3 + rnd() % 3] * 3; float d = r1 * rf(0, 4), h = rnd() % 4 ? r1 * 2 : 6;
            for (int k = 0; k < 3; ++k) { p[k] = q[k] + rf(-d, d); p[4 + k] = p[k] + rf(-h, h); }
            if (c % 13 == 0) p[(rnd() % 2) * 4 + rnd() % 3] = rnd() % 5 ? odd[rnd() % 10] : (float)sqrt(-1.0);
            if (c % 9 == 0) for (int k = 0; k < 3; ++k) p[4 + k] = p[k];
            p[3] = rf(0, 2); *(unsigned*)(p + 7) = rnd() & 0x1F;
        }
        for (unsigned i = 0; i < n; ++i) ids[i] = (unsigned short)((i * 7 + c) % NP);
        memcpy(pb, pa, sizeof(pa)); memcpy(pc, pa, sizeof(pa)); set_fpu(c);
        g_orig_contact = (char*)o + g_b->contact; double t = ms(); contact_original((const Mesh*)&mesh, pb, ids, n, tl, nt, r1, r2); to += ms() - t;
        g_orig_contact = fresh ? fresh : orig; t = ms(); if (fresh) contact_original((const Mesh*)&mesh, pc, ids, n, tl, nt, r1, r2); else contact((const Mesh*)&mesh, pc, ids, n, tl, nt, r1, r2); tn += ms() - t; _mm_setcsr(0x1F80);
        for (unsigned i = 0; i < n; ++i) { unsigned f = *(unsigned*)(pb + ids[i] * 0x80 + 0x1C) ; hits += f != *(unsigned*)(pa + ids[i] * 0x80 + 0x1C) || *(unsigned*)(pb + ids[i] * 0x80 + 0x4C); flags2 += *(unsigned*)(pb + ids[i] * 0x80 + 0x5C) != 0; }
        for (int i = 0; i < NP; ++i) if (memcmp(pb + i * 0x80, pc + i * 0x80, 0x80)) { ++bad; if (said++ < 3) for (int k = 0; k < 32; ++k) if (memcmp(pb + i * 0x80 + k * 4, pc + i * 0x80 + k * 4, 4)) printf("case %d particle %d +%02X: %08X %08X\n", c, i, k * 4, ((unsigned*)(pb + i * 0x80))[k], ((unsigned*)(pc + i * 0x80))[k]); }
        pairs += (long long)n * nt;
    }
    printf("contacts: %lld cases, %lld particle-triangle pairs, %lld particles touched (%lld in the second way), %lld particles differ; original %.1f ms, new %.1f ms: %.2f times as fast\n", cases, pairs, hits, flags2, bad, to, tn, to / tn);
    long mruns = 0, mbad = 0;
    for (int c = 1; c < 60; ++c) {
        make_mesh(c); unsigned nt = 1 + rnd() % 200, n = 50; if (nt > (unsigned)nt_mesh) nt = nt_mesh; float r1 = rf(.05f, .6f), r2 = r1 * 1.5f;
        for (unsigned i = 0; i < nt; ++i) tl[i] = rnd() % nt_mesh;
        memset(pa, 0, sizeof(pa)); for (int i = 0; i < NP; ++i) { float* p = (float*)(pa + i * 0x80); const float* q = verts + tris[tl[rnd() % nt] * 3] * 3; for (int k = 0; k < 3; ++k) { p[k] = q[k] + rf(-r1, r1); p[4 + k] = p[k] + rf(-r1, r1); } }
        for (unsigned i = 0; i < n; ++i) ids[i] = (unsigned short)(i * 7);
        memcpy(pb, pa, sizeof(pa)); g_orig_contact = (char*)o + g_b->contact; contact_original((const Mesh*)&mesh, pb, ids, n, tl, nt, r1, r2); g_orig_contact = fresh ? fresh : orig;
        Many q = { (const Mesh*)&mesh, pa, pb, ids, n, tl, nt, r1, r2, fresh ? (void*)contact_original : (void*)contact }; HANDLE h[12];
        for (int i = 0; i < 12; ++i) h[i] = CreateThread(NULL, 0, many, &q, 0, NULL); WaitForMultipleObjects(12, h, TRUE, INFINITE); for (int i = 0; i < 12; ++i) CloseHandle(h[i]);
        mruns += q.runs; mbad += q.bad;
    }
    printf("12 threads at once: %ld calls, %ld particles differ\n", mruns, mbad); bad += mbad;
    long long bbad = 0, btris = 0, found = 0, grown = 0; cases = 0; to = tn = 0;
    static unsigned table[NT], leaf[NT]; static unsigned char ca[0x140], cb[0x140], cc[0x140];
    for (double end = ms() + secs * 500; ms() < end; ++cases) {            // ---- a box against the leaves of a mesh
        int c = (int)cases; make_mesh(c); int nl = 0; for (int t = 0; t < nt_mesh; ) { int k = 1 + rnd() % 16; if (k > nt_mesh - t) k = nt_mesh - t; table[nl++] = t << 4 | (k - 1); t += k; }
        unsigned ll = 1 + rnd() % (nl < 60 ? nl : 60), first = rnd() % (nl - ll + 1); for (unsigned i = 0; i < ll; ++i) leaf[i] = c % 3 ? first + i : rnd() % nl;
        for (int i = 0; i < 0x140; ++i) ca[i] = (unsigned char)rnd(); float* f = (float*)ca;
        float q[4], l = 0; for (int i = 0; i < 4; ++i) { q[i] = rf(-1, 1); l += q[i] * q[i]; } l = 1 / (float)sqrt(l + 1e-9f); for (int i = 0; i < 4; ++i) q[i] *= l; if (c % 4 == 0) { q[0] = q[1] = q[2] = 0; q[3] = 1; }
        float x = q[0], y = q[1], z = q[2], w = q[3], r[9] = { 1-2*(y*y+z*z), 2*(x*y-z*w), 2*(x*z+y*w), 2*(x*y+z*w), 1-2*(x*x+z*z), 2*(y*z-x*w), 2*(x*z-y*w), 2*(y*z+x*w), 1-2*(x*x+y*y) };
        memcpy(f + 0x58/4, r, 36); const float* near_ = verts + tris[(table[leaf[rnd() % ll]] >> 4) * 3] * 3; float e = rf(.01f, 2);
        for (int k = 0; k < 3; ++k) { f[0xA0/4 + k] = -(near_[0] * r[k] + near_[1] * r[3 + k] + near_[2] * r[6 + k]) + rf(-e, e); f[0xB8/4 + k] = e * rf(.1f, 2); }
        static unsigned char fake[0x20]; *(unsigned**)(fake + 0x10) = tris; *(float**)(fake + 0x14) = verts; *(void**)(ca + 0xC) = fake; *(unsigned*)(ca + 4) &= ~4u;
        memcpy(cb, ca, 0x140); memcpy(cc, ca, 0x140); unsigned room = fresh ? 65536 : 4; List lb = { room, 0, malloc(room * 4), 2.f }, lc = { room, 0, malloc(room * 4), 2.f }; void *plb = &lb, *plc = &lc; *(void**)(cb + 0x10) = plb; *(void**)(cc + 0x10) = plc;
        set_fpu(c); g_enter = (char*)o + g_b->box; double t = ms(); run_box(cb, leaf, ll, table); to += ms() - t;
        g_enter = (char*)m + g_b->box; t = ms(); run_box(cc, leaf, ll, table); tn += ms() - t; _mm_setcsr(0x1F80);
        btris += *(unsigned*)(cb + 0x30) - *(unsigned*)(ca + 0x30); found += lb.n; grown += lb.cap > room || fresh;
        *(void**)(cc + 0x10) = *(void**)(cb + 0x10);
        if (memcmp(cb, cc, 0x140) || lb.n != lc.n || lb.cap != lc.cap || memcmp(lb.data, lc.data, lb.n * 4)) { if (bbad++ < 3) printf("box case %d: %u and %u triangles, flags %X %X, counted %X %X\n", c, lb.n, lc.n, *(unsigned*)(cb + 4), *(unsigned*)(cc + 4), *(unsigned*)(cb + 0x30), *(unsigned*)(cc + 0x30)); }
        free(lb.data); free(lc.data);
    }
    printf("boxes: %lld cases, %lld triangles, %lld found, %lld lists grown, %lld cases differ; original %.1f ms, new %.1f ms: %.2f times as fast\n", cases, btris, found, grown, bbad, to, tn, to / tn);
    if (fresh) return bad || bbad || !hits || !found;
    g_ctl->enabled = 0; memcpy(cb, ca, 0x140); memcpy(cc, ca, 0x140); List lb = { 4096, 0, malloc(16384), 2.f }, lc = { 4096, 0, malloc(16384), 2.f }; *(void**)(cb + 0x10) = &lb; *(void**)(cc + 0x10) = &lc;       // switched off: the original
    g_enter = (char*)o + g_b->box; run_box(cb, leaf, 1, table); g_enter = (char*)m + g_b->box; run_box(cc, leaf, 1, table); int off = lb.n == lc.n && !memcmp(lb.data, lc.data, lb.n * 4); printf("switched off: %s\n", off ? "same" : "DIFFERENT");
    par_bl2_contact_report(); return bad || bbad || !off || !hits || !found || !grown;
}
