// par_bl2_sptab.c - exact reuse of the SPH dense path's spatial tables (Alice: Madness Returns' PhysX 2.8.4 core).
//
// The SPH cell function (Alice 0x0656E0, see par_bl2_sph.c) takes a blocked path for a cell with more than 100 particles. It builds a spatial
// hash table of a range of particles with 0x1DE4E0 and then runs the own-block helper (0x064580, par_bl2_dense.c) or the block-pair helper
// (0x063190) on it. The builder is called from four places (0x065D9A, 0x065DFE: the cell's own blocks; 0x0661CC, 0x066222: a block of the cell
// and a block of a big neighbour cell), so one range of particles is built again and again: the cell's own block once for each big neighbour
// list, a neighbour's block once for every cell next to it, and all of it in both passes (density, then force). In the Colossal Ruin fight the
// builder is about 14% of the physics thread with the dense split on (docs/ALICE_MADNESS_RETURNS_AUDIT.md, 2026-12-18).
//
//     0x1DE4E0: eax = table (10-byte buckets {u16 x, y, z, count, first}), cdecl (particles, count, order, slots, flag)
//
// It sets every bucket's count to 0xFFFF, hashes each particle's cell (u16 x, y, z at particle +0x30/+0x32/+0x34; 64-byte particles) with
// (x + 0x65 y + 0x1EEF z) & (slots - 1) and linear probing, fills a bucket's x, y, z on its first particle and counts, writes each non-empty
// bucket's first (a prefix sum in slot order), then (0x1DE3C0) writes order[first + k] = particle index, bucket by bucket in particle order.
// With flag set it also writes each particle's slot to +0x36. What it writes depends on the count, the slots and the particles' cells alone.
//
// So the hook keeps what a build wrote for a range of particles (key: its address, count and slots) and the cells it was built from: the used
// buckets, the order array and the cells, in 64 entries (16 sets of 4, a lock each; at most ST_BUDGET bytes in all). When the same range
// comes again with every particle's cell unchanged, it writes the same bytes the builder would: count 0xFFFF in every bucket (the builder
// leaves the rest of an empty bucket as it was), all ten bytes of a used one, the order array, and with flag the slots at +0x36. Otherwise it
// runs the builder and keeps the result. Check mode (par_sptabcheck.txt / PXPAR_SPTABCHECK=1) runs the builder after every reuse
// and compares those bytes. On by default in Alice (par_nosptab.txt / PXPAR_NOSPTAB=1: off; par_sptabsets<n>.txt / PXPAR_SPTABSETS=n sets,
// par_sptabmin<n>.txt / PXPAR_SPTABMIN=n smallest range). A replay of a recorded Colossal Ruin fight on Alice's core
// (docs/ALICE_MADNESS_RETURNS_AUDIT.md, 2026-12-18; every setting gives the stock core's rows hash) times 5-fluid steps at 11.01 ms without
// it, 10.86 with 64 entries, 10.86 with 2,048 and 10.87 from 8 particles: about 1.5%. The game A/Bs that had shown more were noise. The collision
// stage's call (0x234BD2) is left.
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "par_ctl.h"

extern void logf_(const char* fmt, ...);

#define ST_WAYS      4               // entries per set (least recently used one replaced)
#define ST_SETS      16              // default sets (PXPAR_SPTABSETS=n, a power of two): 64 ranges (2,048 timed no faster in the replay)
#define ST_MIN       32              // default: ranges below this many particles are built as usual (PXPAR_SPTABMIN=n)
#define ST_MAXSLOTS  65536
#define ST_BUDGET    (96u << 20)     // bytes the kept builds may hold in all (the game is a 32-bit process)

typedef struct StEntry {            // one block: cells (3 u16 a particle), order (count u16), used buckets (nused x {u16 slot, 10 bytes})
    const unsigned char* parts; unsigned count, slots, nused, cap, used;
    unsigned char* mem;
} StEntry;
#define ST_CELLS(e)  ((unsigned short*)(e)->mem)
#define ST_ORDER(e)  ((unsigned short*)(e)->mem + (size_t)(e)->count * 3)
#define ST_USED(e)   ((e)->mem + (size_t)(e)->count * 8)

static void* g_build;                // 0x1DE4E0
typedef struct StSet { SRWLOCK lock; unsigned tick; StEntry e[ST_WAYS]; } StSet;
static StSet* g_set;
static unsigned g_sets = ST_SETS, g_min = ST_MIN;
static int g_on, g_check;
static volatile LONG g_calls, g_small, g_hits, g_changed, g_new, g_check_n, g_check_bad, g_nomem, g_bytes;

static StSet* set_of(const unsigned char* parts, unsigned count, unsigned slots)
{
    unsigned h = ((unsigned)(size_t)parts >> 6) * 0x9E3779B1u ^ count * 0x85EBCA6Bu ^ slots;
    return &g_set[(h ^ h >> 15) & (g_sets - 1)];
}
static double g_freq_us = 1.0;

static void build_orig(void* table, const unsigned char* parts, unsigned count, void* order, unsigned slots, unsigned flag)
{
    void* fn = g_build;
    __asm {
        push flag
        push slots
        push order
        push count
        push parts
        mov eax, table
        call fn
        add esp, 20
    }
}

static int cells_equal(const StEntry* e, const unsigned char* parts, unsigned count)
{
    const unsigned short* c = ST_CELLS(e);
    for (unsigned i = 0; i < count; ++i, c += 3) {
        const unsigned short* p = (const unsigned short*)(parts + (size_t)i * 64 + 0x30);
        if (p[0] != c[0] || p[1] != c[1] || p[2] != c[2]) return 0;
    }
    return 1;
}

// Writes what the builder writes: count 0xFFFF in every bucket (then all ten bytes of the used ones), the order, and with flag the slots.
static void write_result(const StEntry* e, unsigned char* table, unsigned char* parts, unsigned short* order, unsigned flag)
{
    for (unsigned s = 0; s < e->slots; ++s) *(unsigned short*)(table + (size_t)s * 10 + 6) = 0xFFFF;
    const unsigned char* u = ST_USED(e);
    for (unsigned k = 0; k < e->nused; ++k, u += 12) memcpy(table + (size_t)*(const unsigned short*)u * 10, u + 2, 10);
    memcpy(order, ST_ORDER(e), e->count * sizeof(unsigned short));
    if (flag) {
        u = ST_USED(e);
        for (unsigned k = 0; k < e->nused; ++k, u += 12) {
            unsigned short s = *(const unsigned short*)u; unsigned n = *(const unsigned short*)(u + 8), f = *(const unsigned short*)(u + 10);
            for (unsigned m = 0; m < n; ++m) *(unsigned short*)(parts + (size_t)order[f + m] * 64 + 0x36) = s;
        }
    }
}

// Room for a build of count particles and nused buckets; the memory is counted against ST_BUDGET and given back when an entry cannot grow.
static int grow(StEntry* e, unsigned bytes)
{
    if (bytes <= e->cap) return 1;
    unsigned n = bytes + bytes / 4;
    if ((unsigned)_InterlockedExchangeAdd(&g_bytes, (LONG)(n - e->cap)) + (n - e->cap) > ST_BUDGET) {
        _InterlockedExchangeAdd(&g_bytes, -(LONG)(n - e->cap) - (LONG)e->cap); free(e->mem); e->mem = NULL; e->cap = 0; return 0;
    }
    unsigned char* m = (unsigned char*)realloc(e->mem, n);
    if (!m) { _InterlockedExchangeAdd(&g_bytes, -(LONG)n); free(e->mem); e->mem = NULL; e->cap = 0; return 0; }
    e->mem = m; e->cap = n;
    return 1;
}

// Keeps the build just made in its set, in place of the entry of the same range or the set's least recently used one.
static void keep(const unsigned char* table, const unsigned char* parts, unsigned count, const unsigned short* order, unsigned slots)
{
    StSet* st = set_of(parts, count, slots);
    AcquireSRWLockExclusive(&st->lock);
    StEntry* e = NULL;
    for (int k = 0; k < ST_WAYS; ++k) if (st->e[k].parts == parts && st->e[k].count == count && st->e[k].slots == slots) { e = &st->e[k]; break; }
    if (!e) { e = &st->e[0]; for (int k = 1; k < ST_WAYS; ++k) if ((int)(st->e[k].used - e->used) < 0) e = &st->e[k]; }
    e->parts = NULL;                                                         // invalid while it is rewritten
    unsigned nused = 0;
    for (unsigned s = 0; s < slots; ++s) nused += *(const unsigned short*)(table + (size_t)s * 10 + 6) != 0xFFFF;
    if (!grow(e, count * 8 + nused * 12)) { _InterlockedIncrement(&g_nomem); ReleaseSRWLockExclusive(&st->lock); return; }
    e->count = count; e->slots = slots; e->nused = nused;
    unsigned short* c = ST_CELLS(e);
    for (unsigned i = 0; i < count; ++i, c += 3) memcpy(c, parts + (size_t)i * 64 + 0x30, 6);
    memcpy(ST_ORDER(e), order, count * sizeof(unsigned short));
    unsigned char* u = ST_USED(e);
    for (unsigned s = 0; s < slots; ++s) {
        const unsigned char* b = table + (size_t)s * 10;
        if (*(const unsigned short*)(b + 6) == 0xFFFF) continue;
        *(unsigned short*)u = (unsigned short)s; memcpy(u + 2, b, 10); u += 12;
    }
    e->used = ++st->tick; e->parts = parts;
    ReleaseSRWLockExclusive(&st->lock);
}

static void st_check(unsigned char* table, unsigned char* parts, unsigned count, unsigned short* order, unsigned slots, unsigned flag)
{
    unsigned char* t0 = (unsigned char*)malloc((size_t)slots * 10); unsigned short* o0 = (unsigned short*)malloc(count * 2); unsigned short* s0 = (unsigned short*)malloc(count * 2);
    if (!t0 || !o0 || !s0) { free(t0); free(o0); free(s0); return; }
    memcpy(t0, table, (size_t)slots * 10); memcpy(o0, order, count * 2);
    for (unsigned i = 0; i < count; ++i) s0[i] = *(unsigned short*)(parts + (size_t)i * 64 + 0x36);
    build_orig(table, parts, count, order, slots, flag);
    unsigned bad = 0;
    for (unsigned s = 0; s < slots && !bad; ++s) {
        const unsigned char *a = t0 + (size_t)s * 10, *b = table + (size_t)s * 10;
        if (*(const unsigned short*)(a + 6) != *(const unsigned short*)(b + 6)) bad = 1;
        else if (*(const unsigned short*)(b + 6) != 0xFFFF && memcmp(a, b, 10)) bad = 2;
    }
    if (!bad && memcmp(o0, order, count * 2)) bad = 3;
    if (!bad && flag) for (unsigned i = 0; i < count; ++i) if (s0[i] != *(unsigned short*)(parts + (size_t)i * 64 + 0x36)) { bad = 4; break; }
    _InterlockedIncrement(&g_check_n);
    if (bad && _InterlockedIncrement(&g_check_bad) <= 20)
        logf_("par/sptab: CHECK MISMATCH (%s) for %u particles, %u slots, flag %u", bad == 1 || bad == 2 ? "table" : bad == 3 ? "order" : "slots at +0x36", count, slots, flag);
    if (_InterlockedCompareExchange(&g_check_n, 0, 0) % 2000 == 0)
        logf_("par/sptab: check mode: %ld reuses compared, %ld mismatches", g_check_n, g_check_bad);
    free(t0); free(o0); free(s0);
}

static void __cdecl st_build(unsigned char* table, unsigned char* parts, unsigned count, unsigned short* order, unsigned slots, unsigned flag)
{
    flag &= 0xFF;                                                           // the builder tests the byte
    _InterlockedIncrement(&g_calls);
    if (count < g_min || !slots || slots > ST_MAXSLOTS || (slots & (slots - 1)) || count > 0xFFFF) {
        _InterlockedIncrement(&g_small); build_orig(table, parts, count, order, slots, flag); return;
    }
    int hit = 0, seen = 0;
    StSet* st = set_of(parts, count, slots);
    AcquireSRWLockShared(&st->lock);
    for (int k = 0; k < ST_WAYS; ++k) {
        StEntry* e = &st->e[k];
        if (e->parts != parts || e->count != count || e->slots != slots) continue;
        seen = 1;
        if (cells_equal(e, parts, count)) { write_result(e, table, parts, order, flag); e->used = ++st->tick; hit = 1; }   // tick: a hint only, races are harmless
        break;
    }
    ReleaseSRWLockShared(&st->lock);
    if (hit) {
        _InterlockedIncrement(&g_hits);
        if (g_check) st_check(table, parts, count, order, slots, flag);
        return;
    }
    _InterlockedIncrement(seen ? &g_changed : &g_new);
    build_orig(table, parts, count, order, slots, flag);
    keep(table, parts, count, order, slots);
}

static __declspec(naked) void st_thunk(void)
{
    __asm {
        push ebp
        mov ebp, esp
        push dword ptr [ebp + 24]
        push dword ptr [ebp + 20]
        push dword ptr [ebp + 16]
        push dword ptr [ebp + 12]
        push dword ptr [ebp + 8]
        push eax
        call st_build
        add esp, 24
        pop ebp
        ret
    }
}

void par_bl2_sptab_install(unsigned char* base, int game)
{
    if (game != PC_GAME_ALICE) return;
    char p[MAX_PATH * 2], e[16];
    snprintf(p, sizeof p, "%spar_sptabcheck.txt", g_ctl->dir);
    g_check = GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES || (GetEnvironmentVariableA("PXPAR_SPTABCHECK", e, sizeof e) && e[0] == '1');
    snprintf(p, sizeof p, "%spar_nosptab.txt", g_ctl->dir);
    if (!g_check && (GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES || (GetEnvironmentVariableA("PXPAR_NOSPTAB", e, sizeof e) && e[0] == '1'))) {
        logf_("par/sptab: off (par_nosptab.txt / PXPAR_NOSPTAB)"); return;
    }
    static const unsigned sites[] = { 0x065D9A, 0x065DFE, 0x0661CC, 0x066222 };
    const unsigned builder = 0x1DE4E0;
    static const unsigned char head[] = { 0x51, 0x53, 0x55, 0x8B, 0x6C, 0x24, 0x1C, 0x56, 0x57, 0x8B, 0xF8 };
    if (memcmp(base + builder, head, sizeof head)) { logf_("par/sptab: spatial-table builder does not match - not installed"); return; }
    for (int k = 0; k < 4; ++k) {
        unsigned char* s = base + sites[k];
        if (s[0] != 0xE8 || s + 5 + *(int*)(s + 1) != base + builder) { logf_("par/sptab: call site core+0x%X does not match - not installed", sites[k]); return; }
    }
    LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_freq_us = (double)f.QuadPart / 1e6;
    if (GetEnvironmentVariableA("PXPAR_SPTABSETS", e, sizeof e)) { unsigned n = (unsigned)atoi(e); if (n >= 1 && n <= 65536 && !(n & (n - 1))) g_sets = n; }
    if (GetEnvironmentVariableA("PXPAR_SPTABMIN", e, sizeof e)) { int n = atoi(e); if (n >= 2 && n <= 0xFFFF) g_min = (unsigned)n; }
    for (unsigned n = 1; n <= 65536; n <<= 1) { snprintf(p, sizeof p, "%spar_sptabsets%u.txt", g_ctl->dir, n); if (GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES) g_sets = n; }   // flag-file forms
    for (unsigned n = 2; n <= 128; n <<= 1) { snprintf(p, sizeof p, "%spar_sptabmin%u.txt", g_ctl->dir, n); if (GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES) g_min = n; }
    g_set = (StSet*)calloc(g_sets, sizeof(StSet));
    if (!g_set) { logf_("par/sptab: no memory for the cache - not installed"); return; }
    for (unsigned k = 0; k < g_sets; ++k) InitializeSRWLock(&g_set[k].lock);
    g_build = base + builder;
    for (int k = 0; k < 4; ++k) {
        unsigned char* s = base + sites[k]; DWORD old;
        if (!VirtualProtect(s, 5, PAGE_EXECUTE_READWRITE, &old)) { logf_("par/sptab: cannot patch core+0x%X", sites[k]); continue; }
        *(int*)(s + 1) = (int)((unsigned char*)st_thunk - (s + 5));
        VirtualProtect(s, 5, old, &old); FlushInstructionCache(GetCurrentProcess(), s, 5);
    }
    g_on = 1;
    logf_("par/sptab: spatial tables of the SPH dense path reused when a range's cells are unchanged (4 call sites of core+0x%X, from %u particles, %u ranges kept)%s",
          builder, g_min, g_sets * ST_WAYS, g_check ? "; CHECK MODE: every reuse compared with a fresh build" : "");
}

void par_bl2_sptab_report(void)
{
    if (!g_on) return;
    logf_("par/sptab: %ld builds asked: %ld reused, %ld rebuilt (cells changed), %ld new ranges, %ld small (built as usual); %u ranges kept, %.1f MB, %ld not kept (memory budget)",
          g_calls, g_hits, g_changed, g_new, g_small, g_sets * ST_WAYS, g_bytes / 1048576.0, g_nomem);
    if (g_check) logf_("par/sptab: check mode: %ld reuses compared, %ld mismatches", g_check_n, g_check_bad);
}
