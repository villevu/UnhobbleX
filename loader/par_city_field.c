// par_city_field.c - faster force fields (NxForceField) on fluids and cloth for Batman: Arkham City's PhysXCore.dll.
//
// In Mr Freeze's part of the benchmark thousands of ice splinters lie in force fields.  One thread evaluates them, one particle at a time, and that was most
// of what the frame waited for.  For each particle (RVAs of PhysXCore.dll) 11B4F0 asks whether it is inside the field (1D8F0: groups of shapes, 113CF0),
// turns its position and velocity into the coordinates of the field, asks the kernel for the force and turns that back (11AAC0 spherical, 11AEF0 cartesian).
//
// Here the two loops of 11B4F0 (fluid packets 11BEF0, cloth 11C326) do everything but the kernel for four or eight particles at a time.  The kernel is the
// game's own code or PhysX's linear kernel, which draws random numbers: it is still called once for each particle, in the original order, with the same
// arguments.  Results are the same bit for bit (city_field_test.c compares them with the DLL).
#include <windows.h>
#include <string.h>
#include <stdio.h>
#include "par_ctl.h"
#include "par_cpu.h"

extern void logf_(const char* fmt, ...);

// __thiscall, which MSVC has in C++ only: __fastcall with edx unused is the same call (par_apex_jet.c does the same)
typedef char (__fastcall *contains_fn)(void* shape, void* edx, const float* pos);
typedef char (__fastcall *kernel_fn)(void* kernel, void* edx, float* force, float* torque, const float* pos, const float* vel);
typedef void (__fastcall *frame_fn)(void* self, void* edx, float* force, float* torque, const float* frame, const float* pos, const float* vel, void* kernel);
enum { CARTESIAN, SPHERICAL, OTHER };
typedef struct Work {
    const unsigned char *field, *pos, *vel; unsigned index, ps, vs, n; int all, kind;                     // ps, vs: bytes from one particle to the next; all: the packet is inside as a whole
    const float* frame; void *kernel, *frame_this; frame_fn frame_fn; float scale; float* out;
} Work;

static void* g_sphere; static float g_tiny; static int g_wide, g_on;        // 114C00; the smallest squared distance that has a direction
static volatile float g_zero = 0;                                          // unknown to the compiler, so that it keeps 0 * x
static void *g_cartesian, *g_spherical, *g_fluid_resume, *g_fluid_done, *g_cloth_resume, *g_cloth_done;
static volatile LONG g_asked, g_inside;                                    // particles, in thousands (g_ctl->log_stats)

#define AT(p, s, i) (*(const float*)((p) + (s) * (i)))
#define W 4
#define FN(x) x##_sse
#define TGT
#include "par_city_field.h"
#undef W
#undef FN
#undef TGT
#define W 8
#define FN(x) x##_avx2
#define TGT TARGET("avx2")
#include "par_city_field.h"

static void count(unsigned char* at, unsigned n) { int* c = (int*)at; c[0] += n; if (c[0] > c[1]) c[1] = c[0]; }                                // a statistic of the scene and its maximum
// f: 11B4F0's stack frame (ebp), field: ebx.  Returns 0 if the original loop has to run.
static int __cdecl field_loop(unsigned char* f, unsigned char* field, int cloth)
{
    #define L(type, at) (*(type*)(f - (at)))
    if (!g_ctl->enabled || g_ctl->threads < 2) return 0;
    Work w; w.field = field; w.index = L(unsigned, 0x24); w.pos = L(unsigned char*, 0x0C); w.out = L(float*, 0x14); w.frame = (const float*)(f - 0x140);
    w.kernel = *(void**)(field + 0xC8); w.frame_fn = L(frame_fn, 0x58); w.frame_this = field + L(int, 0x54);
    w.kind = L(void*, 0x58) == g_cartesian ? CARTESIAN : L(void*, 0x58) == g_spherical ? SPHERICAL : OTHER;
    if (cloth) { w.vel = L(unsigned char*, 0x18); w.ps = L(unsigned, 0xA8); w.vs = L(unsigned, 0xB0); w.n = L(unsigned, 0x20); w.all = 0; w.scale = L(float, 0x4C); }
    else { w.vel = w.pos + 0x10; w.ps = w.vs = 0x40; w.n = L(unsigned, 0xB8); w.all = L(unsigned char, 0x05) != 0; w.scale = L(float, 0x44); }
    unsigned in = g_wide ? run_avx2(&w) : run_sse(&w);
    if (in) {
        unsigned char* stats = *(unsigned char**)(*(unsigned char**)(field + 0x14) + 0x44);
        count(stats + 0x1190, in); count(stats + (cloth ? L(unsigned, 0x80) << 4 : 0x11B0), in);
        if (cloth) L(unsigned char, 0x05) = 1;
    }
    if (g_ctl->log_stats) { static __declspec(thread) unsigned a, b; a += w.n; b += in; if (a >= 65536) { _InterlockedExchangeAdd(&g_asked, (LONG)(a >> 10)); _InterlockedExchangeAdd(&g_inside, (LONG)(b >> 10)); a &= 1023; b &= 1023; } }
    return 1;
    #undef L
}
static __declspec(naked) void hook_fluid(void)
{
    __asm {
        push 0
        push ebx
        push ebp
        call field_loop
        add esp, 12
        test eax, eax
        jz original
        jmp dword ptr [g_fluid_done]
    original:
        mov esi, [ebp - 0x14]
        xorps xmm0, xmm0
        jmp dword ptr [g_fluid_resume]
    }
}
static __declspec(naked) void hook_cloth(void)
{
    __asm {
        push 1
        push ebx
        push ebp
        call field_loop
        add esp, 12
        test eax, eax
        jz original
        jmp dword ptr [g_cloth_done]
    original:
        mov esi, [ebp - 0x14]
        mov eax, [ebp - 0x20]
        jmp dword ptr [g_cloth_resume]
    }
}

void par_city_field_report(void)
{
    if (g_on && g_asked) logf_("par/city: force fields: %ld k particles in groups of %d, %ld k of them inside", g_asked, g_wide ? 8 : 4, g_inside);
}
// The caller has checked the core's size and CRC32.  Alice: Madness Returns has the same code at other addresses, all of it ALICE_FIELD further on.
#define ALICE_FIELD 0xBDA0
void par_city_field_install(unsigned char* base, int game)
{
    const int alice = game == PC_GAME_ALICE; const unsigned helper = alice ? 0x1BFA0 : 0x1D8F0, tiny = alice ? 0x334C90 : 0x333C70, d = alice ? ALICE_FIELD : 0;
    const struct { unsigned at, n; unsigned char sig[12]; } s[] = {
        { 0x11BEF0 + d, 9, { 0x8B, 0x75, 0xEC, 0x0F, 0x57, 0xC0, 0x83, 0xC6, 0x08 } }, { 0x11C01A + d, 8, { 0x8B, 0x4D, 0xEC, 0x8B, 0x55, 0x98, 0x33, 0xC0 } },
        { 0x11C326 + d, 9, { 0x8B, 0x75, 0xEC, 0x8B, 0x45, 0xE0, 0x0F, 0x57, 0xC0 } }, { 0x11C44C + d, 7, { 0x80, 0x7D, 0xFB, 0x00, 0x8B, 0x55, 0xF0 } },
        { 0x11AAC0 + d, 6, { 0x81, 0xEC, 0x80, 0x00, 0x00, 0x00 } }, { 0x11AEF0 + d, 6, { 0x83, 0xEC, 0x18, 0x53, 0x56, 0x57 } }, { 0x114C00 + d, 9, { 0x8B, 0x44, 0x24, 0x04, 0xF3, 0x0F, 0x10, 0x51, 0x5C } },
        { helper, 6, { 0x53, 0x8B, 0x5C, 0x24, 0x10, 0x55 } }, { tiny, 4, { 0x76, 0xCC, 0x2B, 0x32 } } };
    for (int i = 0; i < (int)(sizeof(s) / sizeof(s[0])); ++i) if (memcmp(base + s[i].at, s[i].sig, s[i].n)) { logf_("par/city: force field code not recognised at %X - it stays as it is", s[i].at); return; }
    char p[MAX_PATH * 2]; snprintf(p, sizeof(p), "%spar_nofield.txt", g_ctl->dir);
    if (GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES) { logf_("par/city: original force fields (par_nofield.txt)"); return; }
    g_sphere = base + 0x114C00 + d; g_spherical = base + 0x11AAC0 + d; g_cartesian = base + 0x11AEF0 + d; memcpy(&g_tiny, base + tiny, 4); g_wide = have_avx2();
    unsigned char *a = base + 0x11BEF0 + d, *b = base + 0x11C326 + d; DWORD old;
    g_fluid_resume = a + 6; g_fluid_done = base + 0x11C01A + d; g_cloth_resume = b + 6; g_cloth_done = base + 0x11C44C + d;
    if (!VirtualProtect(a, b + 6 - a, PAGE_EXECUTE_READWRITE, &old)) { logf_("par/city: force field code could not be changed"); return; }
    a[0] = 0xE9; *(int*)(a + 1) = (int)((unsigned char*)hook_fluid - (a + 5)); a[5] = 0x90;
    b[0] = 0xE9; *(int*)(b + 1) = (int)((unsigned char*)hook_cloth - (b + 5)); b[5] = 0x90;
    VirtualProtect(a, b + 6 - a, old, &old); FlushInstructionCache(GetCurrentProcess(), a, b + 6 - a);
    g_on = 1; logf_("par/city: faster force fields on particles and cloth, %d at a time", g_wide ? 8 : 4);
}
