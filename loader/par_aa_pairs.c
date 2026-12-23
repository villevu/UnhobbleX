// par_aa_pairs.c - exact hash lookup for a pair search of the 2.8.1.33 core Arkham Asylum brings along (PhysX 9.09.0814, 4,543,768 bytes).
// In the second Scarecrow nightmare the debris is pulled into Scarecrow: up to 28,000 elements against up to 4,500 pairs per call, about
// 1.9 million compares per call, the hottest code of the scene thread (36% of it in a profile) while the frame rate drops to 10.
//
// The code (core+0x0C3E53 .. core+0x0C3FFC, inside the function at core+0x0C33D0, called from the scene's broadphase update task):
//   M = core+0x1B9410(scene[+0x46C][+0x118])            a count of object pairs, kept at [ebp-10h]
//   buffer of M pairs {u32 a, u32 b} filled by core+0x1B9450 (ebx; on the stack or the heap, freed after the loop, read by nothing else)
//   for every element e of the list scene[+0x1D0][+0x74 .. +0x78]:
//       a = id of e[+0x0C], b = id of e[+0x10]          (edx, ecx: the object's [+0x11C], 0 when the object's [+0x08] is set)
//       core+0x0C3F58: esi = the lowest index with {a, b} or {b, a}, scanning from 0      <- the loop at core+0x0C3F60
//       found (core+0x0C3F81): flag e[+0x34][+0x14][+0x64] = 1, the last pair moves to index esi, M -= 1
//       not found: core+0x0C3FB7 with esi = M
//
// The rewrite gives the same index: a hash of the unordered pairs {min, max} with, for every key, the indices that hold it in ascending order.
// A pair found is taken off the front of its list; the last pair's index (the largest of all) leaves its list and the index it moves to goes
// into that list in order, as the game's own move does in the buffer. Same index, same buffer, same flags: nothing else changes.
//
// Two jumps, each over whole instructions:
//   core+0x0C3EBA  mov eax,[edi+1D0h] (6 bytes)                  before the element loop: ebx = buffer, [ebp-10h] = M -> the hash is built
//   core+0x0C3F58  xor esi,esi / cmp [ebp-10h],esi / jbe (7)     the search: the hash, or (Off, a buffer it did not see, too many pairs) the
//                                                                 replaced instructions and the game's own loop at core+0x0C3F60
// An empty par_pairscheck.txt next to the loader (or PXPAR_PAIRSCHECK) runs a plain scan in the order of the game's loop for every element as
// well, uses that one and counts every element where the hash gave something else; the counts go to the log every 5 s.
// Diagnostic build (/DPAR_AA_PAIRS, par_aa_pairs.c is in the normal build): every 5 s the sizes of the lists and the compares the game's loop
// would do.
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "par_ctl.h"

extern void logf_(const char* fmt, ...);

#define RVA_START  0x0C3EBA
#define RVA_SEARCH 0x0C3F58
#define RVA_LOOP   0x0C3F60
#define RVA_FOUND  0x0C3F81
#define RVA_NONE   0x0C3FB7
#define MAX_PAIRS  (1u << 20)

typedef struct Pair { unsigned a, b; } Pair;

static void* g_back_start; static void* g_at_loop; static void* g_at_found; static void* g_at_none;
static int g_check;
static volatile LONG g_n_calls, g_n_hashed, g_n_found, g_n_checked, g_n_bad;
static DWORD g_t0;

typedef struct Tab {
    unsigned cap, mask;                    // slots (power of 2, at least 2 x pairs)
    unsigned* lo; unsigned* hi; int* head; // per slot: key, first index (-1: none left)
    int* next; unsigned* slot;             // per index: next index with the same key (ascending), its slot
    unsigned room;                         // indices the per-index arrays hold
    const Pair* buf; unsigned m;           // the buffer and its count as the game has them now
    int on;                                // 1: this call's searches use the table
} Tab;
static __declspec(thread) Tab t_tab;

static unsigned hash2(unsigned lo, unsigned hi) { return (lo * 0x9E3779B1u) ^ (hi * 0x85EBCA77u) ^ (hi >> 15); }

static int grow(Tab* t, unsigned m)
{
    unsigned cap = 64; while (cap < 2 * m) cap <<= 1;
    if (cap > t->cap) {
        free(t->lo); free(t->hi); free(t->head);
        t->lo = (unsigned*)malloc(cap * sizeof(unsigned)); t->hi = (unsigned*)malloc(cap * sizeof(unsigned)); t->head = (int*)malloc(cap * sizeof(int));
        if (!t->lo || !t->hi || !t->head) { t->cap = 0; return 0; }
        t->cap = cap;
    }
    t->mask = cap - 1;
    if (m > t->room) {
        unsigned r = m < 1024 ? 1024 : m + m / 2;
        free(t->next); free(t->slot);
        t->next = (int*)malloc(r * sizeof(int)); t->slot = (unsigned*)malloc(r * sizeof(unsigned));
        if (!t->next || !t->slot) { t->room = 0; return 0; }
        t->room = r;
    }
    return 1;
}

static int find_slot(const Tab* t, unsigned lo, unsigned hi)    // the slot of the key, or -1
{
    unsigned s = hash2(lo, hi) & t->mask;
    for (;;) {
        if (t->head[s] == -2) return -1;                         // never used
        if (t->lo[s] == lo && t->hi[s] == hi) return (int)s;
        s = (s + 1) & t->mask;
    }
}

static void build(Tab* t, const Pair* buf, unsigned m)
{
    t->on = 0; t->buf = buf; t->m = m;
    if (!m || m > MAX_PAIRS || !grow(t, m)) return;
    for (unsigned s = 0; s <= t->mask; ++s) t->head[s] = -2;
    static __declspec(thread) int* tail; static __declspec(thread) unsigned tail_cap;   // per slot: last index (building only)
    if (tail_cap < t->cap) { free(tail); tail = (int*)malloc(t->cap * sizeof(int)); tail_cap = tail ? t->cap : 0; if (!tail) return; }
    for (unsigned i = 0; i < m; ++i) {
        unsigned a = buf[i].a, b = buf[i].b, lo = a < b ? a : b, hi = a < b ? b : a;
        unsigned s = hash2(lo, hi) & t->mask;
        while (t->head[s] != -2 && !(t->lo[s] == lo && t->hi[s] == hi)) s = (s + 1) & t->mask;
        t->next[i] = -1; t->slot[i] = s;
        if (t->head[s] == -2) { t->lo[s] = lo; t->hi[s] = hi; t->head[s] = (int)i; }
        else t->next[tail[s]] = (int)i;
        tail[s] = (int)i;
    }
    t->on = 1;
}

// The game's found path moves the last pair (index m-1) to idx and m becomes m-1: the same in the table.
static void take(Tab* t, int idx)
{
    unsigned s = t->slot[idx], last = t->m - 1;
    t->head[s] = t->next[idx];                                   // idx was the first of its list
    if ((unsigned)idx != last) {
        unsigned s2 = t->slot[last];
        int* p = &t->head[s2];                                   // last leaves its list (it is that list's largest, so its end)
        while (*p != (int)last) p = &t->next[*p];
        *p = -1;
        p = &t->head[s2];                                        // idx goes into it in order
        while (*p >= 0 && *p < idx) p = &t->next[*p];
        t->next[idx] = *p; *p = idx; t->slot[idx] = s2;
    }
    t->m = last;
}

static int scan(const Pair* buf, unsigned m, unsigned a, unsigned b)   // the game's loop: lowest index with {a, b} or {b, a}
{
    for (unsigned i = 0; i < m; ++i)
        if ((buf[i].a == a && buf[i].b == b) || (buf[i].b == a && buf[i].a == b)) return (int)i;
    return -1;
}

#ifdef PAR_AA_PAIRS
static unsigned g_d_calls, g_d_maxn, g_d_maxm, g_d_found, g_d_cur_left, g_d_cur_n, g_d_cur_found;
static unsigned long long g_d_sumn, g_d_summ, g_d_cmp;
static void d_close(void) { if (g_d_cur_n) g_d_cmp += (unsigned long long)(g_d_cur_n - g_d_cur_found) * g_d_cur_left; g_d_cur_n = 0; }
static void d_start(unsigned m, unsigned scene)
{
    d_close();
    unsigned lst = *(unsigned*)(size_t)(scene + 0x1D0), b = *(unsigned*)(size_t)(lst + 0x74), e = *(unsigned*)(size_t)(lst + 0x78);
    unsigned n = (e >= b) ? (e - b) / 4 : 0;
    ++g_d_calls; g_d_sumn += n; g_d_summ += m; if (n > g_d_maxn) g_d_maxn = n; if (m > g_d_maxm) g_d_maxm = m;
    g_d_cur_n = n; g_d_cur_left = m; g_d_cur_found = 0;
}
static void d_found(int idx) { ++g_d_found; ++g_d_cur_found; g_d_cmp += (unsigned)idx + 1; if (g_d_cur_left) --g_d_cur_left; }
static void d_report(double secs)
{
    if (g_d_calls) logf_("par/aapairs: diag %.1f s: elements %.0f avg / %u max, pairs %.0f avg / %u max, found %u, the game's loop would compare %.0f times",
                         secs, (double)g_d_sumn / g_d_calls, g_d_maxn, (double)g_d_summ / g_d_calls, g_d_maxm, g_d_found, (double)g_d_cmp);
    g_d_calls = g_d_maxn = g_d_maxm = g_d_found = 0; g_d_sumn = g_d_summ = g_d_cmp = 0;
}
#endif

static void report(DWORD now)
{
    LONG c = InterlockedExchange(&g_n_calls, 0), h = InterlockedExchange(&g_n_hashed, 0), f = InterlockedExchange(&g_n_found, 0);
    LONG k = InterlockedExchange(&g_n_checked, 0), bad = InterlockedExchange(&g_n_bad, 0);
    if (h || k) {
        if (g_check) logf_("par/aapairs: last %.1f s: %ld calls, %ld with pairs, %ld found, CHECK %ld elements compared, %ld differ", (now - g_t0) / 1000.0, c, h, f, k, bad);
        else logf_("par/aapairs: last %.1f s: %ld calls, %ld searched by hash, %ld found", (now - g_t0) / 1000.0, c, h, f);
    }
#ifdef PAR_AA_PAIRS
    d_report((now - g_t0) / 1000.0);
#endif
    g_t0 = now;
}

static void __cdecl on_start(unsigned m, unsigned scene, const Pair* buf)
{
    Tab* t = &t_tab;
    InterlockedIncrement(&g_n_calls);
#ifdef PAR_AA_PAIRS
    d_start(m, scene);
#endif
    t->on = 0; t->buf = buf; t->m = m;
    if (m && (g_ctl->enabled || g_check)) { build(t, buf, m); if (t->on) InterlockedIncrement(&g_n_hashed); }
    DWORD now = GetTickCount();
    if (now - g_t0 >= 5000) report(now);
}

// Returns the index for esi (-1: not found), or -2: run the game's own loop.
static int __cdecl on_search(unsigned m, const Pair* buf, unsigned a, unsigned b)
{
    Tab* t = &t_tab;
    if (!t->on || buf != t->buf || m != t->m) { t->on = 0; return -2; }   // Off, a buffer it did not see: the game's loop
    unsigned lo = a < b ? a : b, hi = a < b ? b : a;
    int s = find_slot(t, lo, hi), idx = s < 0 ? -1 : t->head[s];
    if (g_check) {
        int ref = scan(buf, m, a, b);
        InterlockedIncrement(&g_n_checked);
        if (ref != idx) { InterlockedIncrement(&g_n_bad); t->on = 0; idx = ref; if (ref < 0) return -1; InterlockedIncrement(&g_n_found);
#ifdef PAR_AA_PAIRS
                          d_found(ref);
#endif
                          return ref; }
    }
    if (idx >= 0) { take(t, idx); InterlockedIncrement(&g_n_found);
#ifdef PAR_AA_PAIRS
                    d_found(idx);
#endif
    }
    return idx;
}

__declspec(naked) static void stub_start(void)
{
    __asm {
        pushfd
        pushad
        push ebx
        push edi
        push dword ptr [ebp - 10h]
        call on_start
        add esp, 12
        popad
        popfd
        mov eax, dword ptr [edi + 1D0h]
        jmp dword ptr [g_back_start]
    }
}

__declspec(naked) static void stub_search(void)
{
    __asm {
        pushad
        push ecx
        push edx
        push ebx
        push dword ptr [ebp - 10h]
        call on_search
        add esp, 16
        mov dword ptr [esp + 4], eax         // the saved esi
        popad
        cmp esi, -2
        je game_loop
        cmp esi, -1
        je not_found
        jmp dword ptr [g_at_found]
    not_found:
        mov esi, dword ptr [ebp - 10h]       // as the game's loop leaves it: esi = M
        jmp dword ptr [g_at_none]
    game_loop:
        xor esi, esi                         // the replaced instructions
        cmp dword ptr [ebp - 10h], esi
        jbe none_left
        jmp dword ptr [g_at_loop]
    none_left:
        jmp dword ptr [g_at_none]
    }
}

static int patch(unsigned char* at, int len, void* to)
{
    DWORD old;
    if (!VirtualProtect(at, len, PAGE_EXECUTE_READWRITE, &old)) return 0;
    at[0] = 0xE9; *(int*)(at + 1) = (int)((unsigned char*)to - (at + 5)); for (int k = 5; k < len; ++k) at[k] = 0x90;
    VirtualProtect(at, len, old, &old); FlushInstructionCache(GetCurrentProcess(), at, len);
    return 1;
}

// The caller has matched the core (2.8.1.33, Arkham Asylum's own). The code is checked again here, byte for byte.
void par_aa_pairs_install(unsigned char* base, const char* dir)
{
    static const unsigned char k_start[]  = { 0x8B, 0x87, 0xD0, 0x01, 0x00, 0x00, 0x8B, 0x48, 0x74 };         // mov eax,[edi+1D0h] / mov ecx,[eax+74h]
    static const unsigned char k_search[] = { 0x33, 0xF6, 0x39, 0x75, 0xF0, 0x76, 0x58, 0x90,                 // xor esi,esi / cmp [ebp-10h],esi / jbe +58h / nop
                                              0x8B, 0x04, 0xF3, 0x3B, 0xD0, 0x75, 0x06, 0x3B, 0x4C, 0xF3, 0x04, // the loop at core+0x0C3F60
                                              0x74, 0x14, 0x3B, 0x54, 0xF3, 0x04, 0x75, 0x04, 0x3B, 0xC8, 0x74, 0x0A,
                                              0x83, 0xC6, 0x01, 0x3B, 0x75, 0xF0, 0x72, 0xE1, 0xEB, 0x36 };
    static const unsigned char k_found[]  = { 0x8B, 0x45, 0xE0, 0x8B, 0x78, 0x34, 0x83, 0x7F, 0x14, 0x00 };   // mov eax,[ebp-20h] / mov edi,[eax+34h] / cmp
    char p[MAX_PATH * 2];
    if (memcmp(base + RVA_START, k_start, sizeof k_start) || memcmp(base + RVA_SEARCH, k_search, sizeof k_search) || memcmp(base + RVA_FOUND, k_found, sizeof k_found)) {
        logf_("par/aapairs: code at core+0x0C3EBA / +0x0C3F58 / +0x0C3F81 does not match - pair search left as it is"); return;
    }
    snprintf(p, sizeof(p), "%spar_nopairs.txt", dir);
    if (GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES) { logf_("par/aapairs: par_nopairs.txt present - pair search left as it is"); return; }
    snprintf(p, sizeof(p), "%spar_pairscheck.txt", dir);
    g_check = GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES || GetEnvironmentVariableA("PXPAR_PAIRSCHECK", NULL, 0) > 0;
    g_back_start = base + RVA_START + 6; g_at_loop = base + RVA_LOOP; g_at_found = base + RVA_FOUND; g_at_none = base + RVA_NONE;
    g_t0 = GetTickCount();
    if (!patch(base + RVA_START, 6, (void*)stub_start) || !patch(base + RVA_SEARCH, 7, (void*)stub_search)) { logf_("par/aapairs: could not patch the core"); return; }
    logf_(g_check ? "par/aapairs: CHECK mode: the pair search at core+0x0C3F58 runs a plain scan beside the hash and uses the scan"
                  : "par/aapairs: pair search at core+0x0C3F58 uses a hash (exact, the same index as the game's loop); Off uses the game's loop");
}

void par_aa_pairs_report(void)
{
#ifdef PAR_AA_PAIRS
    d_close();
#endif
    report(GetTickCount());
}
