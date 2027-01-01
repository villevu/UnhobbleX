// par_rigid.c - faster rigid-body bookkeeping for PhysX 2.8.1 (Batman: Arkham Asylum), with the original's exact result.
//
// The second Scarecrow nightmare (issue 49) pulls thousands of convex bricks into a ball. Late in every step the scene takes an array of actor pairs from
// the low-level context (core+0x1B9450 fills it; two actor pointers per entry), walks its list of interactions, and looks each one's two actors up in that array:
//   C3F60  for (i = 0; i < count; ++i) if (pair[i] == (a, b) || pair[i] == (b, a)) break;
//   C3F81  hit: mark the interaction, then pair[i] = pair[--count]
// Interactions times pairs: a few comparisons in normal play, millions per step while the debris is pressed together.
// The hook answers the same question from a hash table and returns the same index, so the array goes through the same states and the same
// interactions are marked in the same order. A pair that occurs twice in the array would make "the first index" ambiguous for the table: such a step, a
// small one, one without memory for the table, and every step while UnhobbleX is off go back to the original loop itself.
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "par_ctl.h"

extern void logf_(const char* fmt, ...);

typedef struct Pair { unsigned a, b; } Pair;
typedef struct Slot { unsigned a, b, index, stamp; } Slot;                 // a <= b; used when stamp is the table's
typedef struct Table { Slot* s; unsigned cap, stamp, on, looks; const Pair* pairs; const void* frame; } Table;
static __declspec(thread) Table t_tab;                                      // several scenes can step at the same time
static void *g_hit, *g_miss, *g_loop;
static int g_check; static volatile LONG g_mismatch, g_lists, g_dups, g_looks, g_longest;
#define MIN_PAIRS 24u                                                       // below this the loop is as quick as the table

static __forceinline unsigned pair_hash(unsigned a, unsigned b)
{
    unsigned h = (a >> 2) * 0x9E3779B1u ^ (b >> 2) * 0x85EBCA77u;
    return h ^ (h >> 15);
}
static __forceinline void sort_pair(unsigned* a, unsigned* b) { if (*a > *b) { unsigned t = *a; *a = *b; *b = t; } }

static Slot* find(Table* t, unsigned a, unsigned b)                         // the pair's slot, or the free slot that ends its chain
{
    const unsigned mask = t->cap - 1; unsigned h = pair_hash(a, b) & mask;
    while (t->s[h].stamp == t->stamp && (t->s[h].a != a || t->s[h].b != b)) h = (h + 1) & mask;
    return &t->s[h];
}

static int build(Table* t, const Pair* p, unsigned n)
{
    unsigned cap = 256; if (n > 1u << 24) return 0;
    while (cap < n * 2) cap <<= 1;
    if (cap > t->cap) {
        Slot* s = (Slot*)calloc(cap, sizeof(Slot)); if (!s) return 0;
        free(t->s); t->s = s; t->cap = cap; t->stamp = 0;
    }
    if (!++t->stamp) { memset(t->s, 0, t->cap * sizeof(Slot)); t->stamp = 1; }
    for (unsigned i = 0; i < n; ++i) {
        unsigned a = p[i].a, b = p[i].b; sort_pair(&a, &b);
        Slot* s = find(t, a, b);
        if (s->stamp == t->stamp) { InterlockedIncrement(&g_dups); return 0; }
        s->a = a; s->b = b; s->index = i; s->stamp = t->stamp;
    }
    return 1;
}

static int linear(const Pair* p, unsigned n, unsigned a, unsigned b)
{
    for (unsigned i = 0; i < n; ++i) if ((p[i].a == a && p[i].b == b) || (p[i].b == a && p[i].a == b)) return (int)i;
    return -1;
}

static void log_lists(LONG n)                                               // one line about every 5 s while there are long lists
{
    static volatile LONG s_since, s_steps, s_max, s_looks; DWORD now = GetTickCount() | 1; LONG since = s_since;
    InterlockedIncrement(&s_steps); if (n > s_max) s_max = n;
    if (since && now - (DWORD)since < 5000) return;
    if (InterlockedCompareExchange(&s_since, (LONG)now, since) != since) return;
    if (since) logf_("par/rigid: last %.1f s: %ld steps with a long pair list, longest %ld, %ld searches by table", (now - (DWORD)since) / 1000.0, s_steps, s_max, g_looks - s_looks);
    s_steps = s_max = 0; s_looks = g_looks;
}

// first = this is the list's first interaction, so the array is freshly filled. Returns the index the original loop would stop at, -1 when it would find
// nothing, or ORIGINAL to run that loop.
// Entries stay in the table when their pair leaves the array: index 0xFFFFFFFF marks them (a chain must not get a hole).
#define ORIGINAL (-2)
static int __cdecl rigid_find(const void* frame, const Pair* p, unsigned n, unsigned a, unsigned b, unsigned first)
{
    Table* t = &t_tab;
    if (first) {
        if (t->looks) { InterlockedExchangeAdd(&g_looks, (LONG)t->looks); t->looks = 0; }
        t->on = 0; t->pairs = p; t->frame = frame;
        if ((LONG)n > g_longest) g_longest = (LONG)n;
        if (n >= MIN_PAIRS) log_lists((LONG)n);
        if (n >= MIN_PAIRS && g_ctl->enabled && build(t, p, n)) { t->on = 1; InterlockedIncrement(&g_lists); }
    }
    if (!t->on || t->pairs != p || t->frame != frame) return ORIGINAL;
    ++t->looks;
    unsigned x = a, y = b; sort_pair(&x, &y);
    Slot* s = n ? find(t, x, y) : NULL;
    int r = s && s->stamp == t->stamp ? (int)s->index : -1;
    if (g_check && r != linear(p, n, a, b)) {
        if (InterlockedIncrement(&g_mismatch) <= 5) logf_("par/rigid: MISMATCH table %d, original %d of %u", r, linear(p, n, a, b), n);
        t->on = 0; return ORIGINAL;
    }
    if (r >= 0) {                                                           // the original now moves the last entry into the gap
        s->index = 0xFFFFFFFFu;
        if ((unsigned)r != n - 1) { x = p[n - 1].a; y = p[n - 1].b; sort_pair(&x, &y); find(t, x, y)->index = (unsigned)r; }
    }
    return r;
}

// Replaces `xor esi,esi / cmp [ebp-10h],esi / jbe miss / nop` in front of the loop. ebx = array, [ebp-10h] = entries left, [ebp-1Ch] = interaction number,
// edx / ecx = its actors. The hit and miss paths reload eax, ecx and edx; the hit path expects the index in esi, the loop both actors and esi = 0.
static __declspec(naked) void thunk_find(void)
{
    __asm {
        push ecx
        push edx
        xor  eax, eax
        cmp  dword ptr [ebp - 0x1C], eax
        sete al
        push eax
        push ecx
        push edx
        push dword ptr [ebp - 0x10]
        push ebx
        push ebp
        call rigid_find
        add  esp, 24
        pop  edx
        pop  ecx
        mov  esi, eax
        test eax, eax
        js   not_found
        jmp  dword ptr [g_hit]
    not_found:
        cmp  eax, ORIGINAL
        je   original
    miss:
        jmp  dword ptr [g_miss]
    original:
        xor  esi, esi
        cmp  dword ptr [ebp - 0x10], esi
        jbe  miss
        jmp  dword ptr [g_loop]
    }
}

void par_rigid_report(void)
{
    if (g_longest) logf_("par/rigid: longest pair list %ld; %ld lists (%ld searches) by table, %ld with a repeated pair left to the original%s", g_longest, g_lists,
        g_looks, g_dups, g_check ? g_mismatch ? "; CHECK FAILED" : "; check: every answer matched the original loop" : "");
}

// `base` = a core already identified by file size + CRC in par.c; `site` = the bytes the thunk replaces (2.8.1.33: 0xC3F58)
int par_rigid_install(unsigned char* base, unsigned site)
{
    static const unsigned char sig[] = {
        0x33, 0xF6, 0x39, 0x75, 0xF0, 0x76, 0x58, 0x90, 0x8B, 0x04, 0xF3, 0x3B, 0xD0, 0x75, 0x06, 0x3B, 0x4C, 0xF3, 0x04, 0x74, 0x14, 0x3B, 0x54, 0xF3, 0x04, 0x75, 0x04,
        0x3B, 0xC8, 0x74, 0x0A, 0x83, 0xC6, 0x01, 0x3B, 0x75, 0xF0, 0x72, 0xE1, 0xEB, 0x36, 0x8B, 0x45, 0xE0, 0x8B, 0x78, 0x34 };
    unsigned char* p = base + site; DWORD old; char e[4];
    if (GetEnvironmentVariableA("PXPAR_NORIGID", e, sizeof e) > 0) { logf_("par/rigid: off (PXPAR_NORIGID)"); return 0; }
    if (memcmp(p, sig, sizeof sig)) { logf_("par/rigid: code signature mismatch - not hooked"); return 0; }
    g_check = GetEnvironmentVariableA("PXPAR_RIGIDCHECK", e, sizeof e) > 0;
    g_loop = p + 8; g_hit = p + 0x29; g_miss = p + 0x5F;                    // C3F60, C3F81, C3FB7
    if (!VirtualProtect(p, 8, PAGE_EXECUTE_READWRITE, &old)) return 0;
    p[0] = 0xE9; *(int*)(p + 1) = (int)((unsigned char*)thunk_find - (p + 5)); p[5] = p[6] = p[7] = 0x90;
    VirtualProtect(p, 8, old, &old); FlushInstructionCache(GetCurrentProcess(), p, 8);
    logf_("par/rigid: pair search hook installed at core+0x%X%s", site, g_check ? ", checking every answer against the original loop" : "");
    return 1;
}
