// par_bl2_contact.c - vectorised particle-against-mesh contacts for the PhysX 2.8.4 cores of The Bureau: XCOM Declassified, Borderlands 2 and Arkham City.
//
// par_bl2.c already spreads the fluid packets over the threads; this makes the work itself cheaper.  Over the chasm 81% of the PhysX time went into two
// loops that take one triangle at a time (RVAs of The Bureau's PhysXCore.dll; g_contact has the others):
//   1FAE7D  inside 1F95C0 (box against a mesh, collecting triangles): every triangle of the tree leaves that were reached, 13 separating axes each
//   25DC60  each particle of a cell against each triangle collected for it, through 25D2B0
// Nearly all of those tests end in "nothing".  So:
// 1. The triangles are tested against the box four or eight at a time and added to the same list in the same order.
// 2. A filter does 25D2B0's deciding arithmetic for four or eight triangles at a time; only triangles for which it would do something go to the original
//    25DC60, in the original order.  25D2B0 returns 0, and 25DC60 then changes nothing, in all other cases; what decides it (p0, p1, the radii and the
//    triangle) does not change during the loop.
// Results are the same bit for bit (bl2_contact_test.c compares them with the DLL).
#include <windows.h>
#include <string.h>
#include <malloc.h>
#include "par_ctl.h"
#include "par_cpu.h"

extern void logf_(const char* fmt, ...);

// The sign bit, as a variable: a compiler that knows it is one turns a * -b into -(a * b), which differs in the directed rounding modes.
__declspec(align(32)) unsigned par_contact_sign[8] = { 0x80000000u, 0x80000000u, 0x80000000u, 0x80000000u, 0x80000000u, 0x80000000u, 0x80000000u, 0x80000000u };

typedef struct TriBlock { float v[3][8], e[3][8], f[3][8], n[3][8], ee[8], ff[8], ef[8], det[8]; } TriBlock;

#define V_ZERO _mm_setzero_ps()
#define V_SET _mm_set1_ps
#define V_ADD _mm_add_ps
#define V_SUB _mm_sub_ps
#define V_MUL _mm_mul_ps
#define V_DIV _mm_div_ps
#define V_MIN _mm_min_ps                                                   // a < b ? a : b, also for NaNs and zeros
#define V_MAX _mm_max_ps
#define V_AND _mm_and_ps
#define V_ANDNOT _mm_andnot_ps                                             // not a, and b
#define V_OR _mm_or_ps
#define V_XOR _mm_xor_ps
#define V_LOAD _mm_load_ps
#define V_STORE _mm_store_ps
#define V_ANY _mm_movemask_ps
#define V_GT _mm_cmpgt_ps
#define V_GE _mm_cmpge_ps
#define V_NGE _mm_cmpnge_ps
#define V_BITS(x) _mm_castsi128_ps(_mm_set1_epi32(x))
#define V_SEL(m, a, b) _mm_or_ps(_mm_and_ps(m, a), _mm_andnot_ps(m, b))
#define V_NEG(a) V_XOR(a, V_LOAD((const float*)par_contact_sign))
#define V_ABS(a) V_AND(a, V_BITS(0x7FFFFFFF))
#define V_NOT(a) V_XOR(a, V_BITS(-1))
#define V_DONE (void)0
#define W 4
#define NAME(x) x##_sse
#define TGT
#define VF __m128
#include "par_bl2_contact_math.h"
#undef V_ZERO
#undef V_SET
#undef V_ADD
#undef V_SUB
#undef V_MUL
#undef V_DIV
#undef V_MIN
#undef V_MAX
#undef V_AND
#undef V_ANDNOT
#undef V_OR
#undef V_XOR
#undef V_LOAD
#undef V_STORE
#undef V_ANY
#undef V_GT
#undef V_GE
#undef V_NGE
#undef V_BITS
#undef V_SEL
#undef V_DONE
#undef W
#undef NAME
#undef TGT
#undef VF
#define V_ZERO _mm256_setzero_ps()
#define V_SET _mm256_set1_ps
#define V_ADD _mm256_add_ps
#define V_SUB _mm256_sub_ps
#define V_MUL _mm256_mul_ps
#define V_DIV _mm256_div_ps
#define V_MIN _mm256_min_ps
#define V_MAX _mm256_max_ps
#define V_AND _mm256_and_ps
#define V_ANDNOT _mm256_andnot_ps
#define V_OR _mm256_or_ps
#define V_XOR _mm256_xor_ps
#define V_LOAD _mm256_load_ps
#define V_STORE _mm256_store_ps
#define V_ANY _mm256_movemask_ps
#define V_GT(a, b) _mm256_cmp_ps(a, b, _CMP_GT_OS)
#define V_GE(a, b) _mm256_cmp_ps(a, b, _CMP_GE_OS)
#define V_NGE(a, b) _mm256_cmp_ps(a, b, _CMP_NGE_US)
#define V_BITS(x) _mm256_castsi256_ps(_mm256_set1_epi32(x))
#define V_SEL(m, a, b) _mm256_blendv_ps(b, a, m)
#define V_DONE _mm256_zeroupper()
#define W 8
#define NAME(x) x##_avx2
#define TGT TARGET("avx2")
#define VF __m256
#include "par_bl2_contact_math.h"

typedef struct Mesh { unsigned r0, r4; const float* verts; const unsigned* tris; } Mesh;                 // what 25DC60 gets in eax
typedef struct List { unsigned cap, n, *data; float growth; } List;                                      // the core's array of triangle numbers

static int g_wide = 0, g_on = 0;                                          // 8 lanes; hooks installed
static void *g_orig_contact, *g_grow, *g_box_resume, *g_box_done;          // 25DC60, 07EC50, after the stolen bytes of 1FAE7D, 1FB9BA
static __declspec(thread) unsigned char* t_buf; static __declspec(thread) unsigned t_cap;
static volatile LONG g_tested, g_passed;                                  // triangle tests of the filter and those passed on, in thousands

static __declspec(naked) void __cdecl grow(List* l)                        // 07EC50: list in esi, how many more in edx
{
    __asm {
        push esi
        mov esi, [esp + 8]
        mov edx, 1
        call dword ptr [g_grow]
        pop esi
        ret
    }
}

static void box_group(unsigned char* c, float v[9][8], const unsigned* id, unsigned k)
{
    const unsigned w = g_wide ? 8 : 4;
    for (unsigned i = k; i < w; ++i) for (int j = 0; j < 9; ++j) v[j][i] = v[j][0];                       // an incomplete group
    unsigned m = g_wide ? box_touch_avx2((const float*)(c + 0x58), (const float(*)[8])v, (1u << k) - 1) : box_touch_sse((const float*)(c + 0x58), (const float(*)[8])v, (1u << k) - 1);
    for (; m; m &= m - 1) {
        unsigned long i; _BitScanForward(&i, m); List* o = *(List**)(c + 0x10); *(unsigned*)(c + 4) |= 4;
        if (o->n == o->cap) grow(o);
        o->data[o->n++] = id[i];
    }
}
// ---- 1FAE7D.  c: the collider (edi); leaf: the leaves that were reached; table: a leaf's first triangle << 4 | count - 1
static void __cdecl box_leaves(unsigned char* c, const unsigned* leaf, unsigned leaves, const unsigned* table)
{
    const unsigned char* mesh = *(const unsigned char* const*)(c + 0xC);
    const unsigned* tris = *(const unsigned* const*)(mesh + 0x10); const float* verts = *(const float* const*)(mesh + 0x14);
    const unsigned w = g_wide ? 8 : 4;
    __declspec(align(32)) float v[9][8]; unsigned id[8], k = 0, total = 0;
    for (unsigned l = 0; l < leaves; ++l) {
        unsigned e = table[leaf[l]], n = (e & 15) + 1, t = e >> 4; total += n;
        for (; n; --n, ++t) {
            const unsigned* q = tris + t * 3;
            for (int i = 0; i < 3; ++i) { const float* p = verts + q[i] * 3; v[i * 3][k] = p[0]; v[i * 3 + 1][k] = p[1]; v[i * 3 + 2][k] = p[2]; }
            id[k++] = t;
            if (k == w) { box_group(c, v, id, w); k = 0; }
        }
    }
    if (k) box_group(c, v, id, k);
    *(unsigned*)(c + 0x30) += total;
}
static int __cdecl wanted(void) { return g_ctl->enabled && g_ctl->threads > 1; }
static __declspec(naked) void hook_box(void)
{
    __asm {
        call wanted
        test eax, eax
        je original
        push dword ptr [esp + 0x90]
        push dword ptr [esp + 0x30]
        push dword ptr [esp + 0x40]
        push edi
        call box_leaves
        add esp, 16
        jmp dword ptr [g_box_done]
    original:
        mov ecx, [esp + 0x38]
        mov edx, [ecx]
        jmp dword ptr [g_box_resume]
    }
}
static __declspec(naked) void hook_box_city(void)                          // the same with Arkham City's stack frame
{
    __asm {
        call wanted
        test eax, eax
        je original
        push dword ptr [esp + 0x80]
        push dword ptr [esp + 0x28]
        push dword ptr [esp + 0x30]
        push edi
        call box_leaves
        add esp, 16
        jmp dword ptr [g_box_done]
    original:
        mov ecx, [esp + 0x28]
        mov edx, [ecx]
        jmp dword ptr [g_box_resume]
    }
}

// ---- 25DC60.  ps: particles of 0x80 bytes; ids: which of them; tri: the triangles of this cell; r1, r2: the two contact distances
static __declspec(naked) void __cdecl contact_original(const Mesh* mesh, unsigned char* ps, const unsigned short* ids, unsigned n, const unsigned* tri, unsigned nt, float r1, float r2)
{
    __asm {
        push ebp
        mov ebp, esp
        push dword ptr [ebp + 36]
        push dword ptr [ebp + 32]
        push dword ptr [ebp + 28]
        push dword ptr [ebp + 24]
        push dword ptr [ebp + 20]
        push dword ptr [ebp + 16]
        push dword ptr [ebp + 12]
        mov eax, [ebp + 8]
        call dword ptr [g_orig_contact]
        mov esp, ebp
        pop ebp
        ret
    }
}
static void __cdecl contact(const Mesh* mesh, unsigned char* ps, const unsigned short* ids, unsigned n, const unsigned* tri, unsigned nt, float r1, float r2)
{
    const unsigned w = g_wide ? 8 : 4, blocks = (nt + w - 1) / w;
    if (nt && n && nt > t_cap) {
        unsigned cap = nt + nt / 2 + 256; unsigned char* b = (unsigned char*)_aligned_malloc((cap / 4 + 1) * sizeof(TriBlock) + cap * 4, 32);
        if (b) { _aligned_free(t_buf); t_buf = b; t_cap = cap; }
    }
    if (!wanted() || !nt || !n || nt > t_cap) { contact_original(mesh, ps, ids, n, tri, nt, r1, r2); return; }
    TriBlock* tb = (TriBlock*)t_buf; unsigned* keep = (unsigned*)(t_buf + (t_cap / 4 + 1) * sizeof(TriBlock)); unsigned passed = 0;
    for (unsigned b = 0; b < blocks; ++b) {
        for (unsigned i = 0; i < w; ++i) {
            unsigned at = b * w + i; const unsigned* q = mesh->tris + tri[at < nt ? at : nt - 1] * 3;
            const float *v = mesh->verts + q[0] * 3, *e = mesh->verts + q[2] * 3, *f = mesh->verts + q[1] * 3;
            for (int a = 0; a < 3; ++a) { tb[b].v[a][i] = v[a]; tb[b].e[a][i] = e[a]; tb[b].f[a][i] = f[a]; }
        }
        if (g_wide) tri_prepare_avx2(tb + b); else tri_prepare_sse(tb + b);
    }
    for (unsigned i = 0; i < n; ++i) {
        unsigned char* p = ps + ids[i] * 0x80;
        unsigned k = g_wide ? tri_filter_avx2(tb, nt, (float*)p, (float*)(p + 0x10), r1, r2, tri, keep) : tri_filter_sse(tb, nt, (float*)p, (float*)(p + 0x10), r1, r2, tri, keep);
        passed += k;
        if (k) contact_original(mesh, ps, ids + i, 1, keep, k, r1, r2);
        else { *(unsigned*)(p + 0x4C) = *(unsigned*)(p + 0x5C) = 0; memset(p + 0x20, 0, 12); memset(p + 0x30, 0, 12); }     // what 25DC60 does before its loop
    }
    if (g_ctl->log_stats) { _InterlockedExchangeAdd(&g_tested, (LONG)((n * nt + 512) / 1024)); _InterlockedExchangeAdd(&g_passed, (LONG)passed); }
}
static __declspec(naked) void hook_contact(void)                           // eax: the mesh; the caller removes the arguments
{
    __asm {
        push ebp
        mov ebp, esp
        push dword ptr [ebp + 32]
        push dword ptr [ebp + 28]
        push dword ptr [ebp + 24]
        push dword ptr [ebp + 20]
        push dword ptr [ebp + 16]
        push dword ptr [ebp + 12]
        push dword ptr [ebp + 8]
        push eax
        call contact
        mov esp, ebp
        pop ebp
        ret
    }
}

void par_bl2_contact_report(void)
{
    if (g_on && g_tested) logf_("par/bl2: contacts: %ld k particle-triangle tests in groups of %d, %ld passed on to the original", g_tested, g_wide ? 8 : 4, g_passed);
}

typedef struct ContactBuild { int game; unsigned box, done, grow, contact, site; unsigned char frame; void (*hook)(void); } ContactBuild;
static const ContactBuild g_contact[] = {                                  // frame: where the loop keeps its list of leaves
    { PC_GAME_BUREAU,      0x1FAE7D, 0x1FB9BA, 0x07EC50, 0x25DC60, 0x25F819, 0x38, hook_box },
    { PC_GAME_BL2,         0x1FD37D, 0x1FDEBA, 0x080B70, 0x260B10, 0x2626C9, 0x38, hook_box },
    { PC_GAME_TPS,         0x1FAF6D, 0x1FBAAA, 0x07EC50, 0x25DD20, 0x25F8D9, 0x38, hook_box },
    { PC_GAME_ARKHAM_CITY, 0x1FD9AD, 0x1FE4AD, 0x0E94E0, 0x252A90, 0x2546C3, 0x28, hook_box_city },
    { PC_GAME_ALICE,       0x1F7B5D, 0x1F865D, 0x0E9A40, 0x251590, 0x2531C3, 0x28, hook_box_city },
};

// The caller has checked the core's size and CRC32.
void par_bl2_contact_install(unsigned char* base, int game)
{
    static const unsigned char sig_done[2] = { 0xB0, 0x01 }, sig_grow[8] = { 0x83, 0xEC, 0x0C, 0xF3, 0x0F, 0x10, 0x46, 0x0C }, sig_contact[6] = { 0x83, 0xEC, 0x60, 0x8B, 0x48, 0x0C };
    const ContactBuild* b = NULL; for (int i = 0; i < (int)(sizeof(g_contact) / sizeof(g_contact[0])); ++i) if (g_contact[i].game == game) b = &g_contact[i];
    if (!b) return;
    unsigned char *box = base + b->box, *site = base + b->site, sig_site[5] = { 0xE8 }; *(int*)(sig_site + 1) = (int)(b->contact - (b->site + 5));
    const unsigned char sig_box[6] = { 0x8B, 0x4C, 0x24, b->frame, 0x8B, 0x11 };
    if (memcmp(box, sig_box, 6) || memcmp(base + b->done, sig_done, 2) || memcmp(base + b->grow, sig_grow, 8) || memcmp(base + b->contact, sig_contact, 6) || memcmp(site, sig_site, 5)) {
        logf_("par/bl2: contact code not recognised - it stays as it is"); return;
    }
    g_orig_contact = base + b->contact; g_grow = base + b->grow; g_box_resume = box + 6; g_box_done = base + b->done; g_wide = have_avx2();
    DWORD o1, o2;
    if (!VirtualProtect(box, 6, PAGE_EXECUTE_READWRITE, &o1)) { logf_("par/bl2: contact code could not be changed"); return; }
    if (!VirtualProtect(site, 5, PAGE_EXECUTE_READWRITE, &o2)) { VirtualProtect(box, 6, o1, &o1); logf_("par/bl2: contact code could not be changed"); return; }
    box[0] = 0xE9; *(int*)(box + 1) = (int)((unsigned char*)b->hook - (box + 5)); box[5] = 0x90;
    *(int*)(site + 1) = (int)((unsigned char*)hook_contact - (site + 5));
    VirtualProtect(box, 6, o1, &o1); VirtualProtect(site, 5, o2, &o2);
    FlushInstructionCache(GetCurrentProcess(), box, 6); FlushInstructionCache(GetCurrentProcess(), site, 5);
    g_on = 1; logf_("par/bl2: particle contacts with meshes vectorised (%s)", g_wide ? "AVX2" : "SSE");
}
