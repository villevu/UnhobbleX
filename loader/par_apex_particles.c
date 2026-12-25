// par_apex_particles.c - multi-threaded particle steps of NVIDIA APEX 1.2.3 (The Bureau: XCOM Declassified), after the jets of par_apex_jet.c.
//
// Both steps handle all particles one after the other on one worker thread, while the game's own threads wait for them.
// At the Elerium reactor, with 36,000 particles, they took 7.5 of the 11 ms of a frame.
//
// APEX_BasicIOSCHECKED_x86.dll (1,066,496 bytes) moves the particles:
//   015D50  the task's run, in its vtable at 063A84; jumps to 011B50 with the actor from task+18
//   011B50  decides which particles to drop, then for each of the actor+F0 slots: takes the slot's own particle, or, if that one is gone, the next live one
//           from behind the slots; 0159C0 moves it (collision in 013A00) and returns its benefit; then adds up counts, sum, least and greatest benefit
//   0159C0  reads the particle's old slot and writes its new one, nothing else.  Old slots are either the same or behind all new ones, so no two overlap
// 1. The whole function runs from a copy, with two jumps out of it.  Where it sorts the particles' benefits into 1024 bins (0119C0) to drop the least ones:
//    the same on the pool.  Where its main loop starts: the loop here first pairs slots and particles, as the original does, then runs the original 0159C0
//    for them on the pool, then adds up in the original order (a sum of floats depends on it).
//
// APEX_IOFXCHECKED_x86.dll (2,366,976 bytes) prepares them for drawing:
//   01AF60  the manager's task, in its vtable at 0949A0; jumps to 01A030 with the manager from task+18
//   01A030  finds the render volume of each particle, sorts the particles by volume and class (a counting sort), then starts an actor for each pair (from 01A36F)
//   00FDC0  an actor's task, in its vtable at 093374: the bounds of its particles (00FB10), then 00FC50: sorting by depth if wanted, then 010850 for sprites
//   010850  thiscall, ret 18: for each particle actor+138 .. +13C: a list of modifier functions (size, rotation, colour ...), a new particle's first ones too,
//           then writes its sprite.  Reads and writes that particle's own places only
// 2. Volumes and sort run on the pool here, with the same result; the rest of 01A030 is the original.
// 3. 010850 runs on the pool for blocks of particles, with copies of the actor object.  It starts from one random seed per call, and some modifiers draw
//    from it, one number each: so new particles run first, in order, each with the seed it would have had.
// All of it gives the same results bit for bit (checked against the DLLs by apex_particles_test.c).
#include <windows.h>
#include <string.h>
#include <emmintrin.h>
#include "par_ctl.h"
#include "par_apex_jet.h"

extern void logf_(const char* fmt, ...);
extern int par_core_file_matches(HMODULE core, unsigned bytes, unsigned expected_crc);

#define U(p, off) (*(unsigned*)((unsigned char*)(p) + (off)))
#define F(p, off) (*(float*)((unsigned char*)(p) + (off)))
#define B(p, off) (*((unsigned char*)(p) + (off)))
#define P(p, off) (*(unsigned char**)((unsigned char*)(p) + (off)))
#define ARR(p, off) (*(void**)P(p, off))                                   // APEX's buffers: a pointer to an object that starts with the address of the data
#define SLOTS 32

static struct { volatile LONG calls, par, particles, us; } g_stat[3][2];   // [move / sort / sprites][original / this file], since the last log line
static volatile LONG g_unit_ps[3] = { 60000, 20000, 140000 };              // running cost of one particle, picoseconds of one thread
static void* volatile g_unknown;                                           // a modifier that kept an actor on one thread, for the log
static unsigned char *g_ios, *g_iofx;

static void count_call(int what, int on, int par, unsigned n, double us)
{
    if (n && !par) par_ctl_push(on ? PC_FLAG_SMALL : PC_FLAG_OFF, us / 1000.0);
    _InterlockedIncrement(&g_stat[what][on].calls); _InterlockedExchangeAdd(&g_stat[what][on].par, par);
    _InterlockedExchangeAdd(&g_stat[what][on].particles, (LONG)n); _InterlockedExchangeAdd(&g_stat[what][on].us, (LONG)us);
}
static void learn(int what, double us, unsigned n) { g_unit_ps[what] = (LONG)(g_unit_ps[what] * 0.9 + 0.1 * us * 1e6 / n) + 1; }
static void report(int what, double t0, unsigned n, unsigned block, int helpers, double work, double longest, double pred)
{
    double wall = par_apex_now_us() - t0;
    learn(what, work, n);
    par_ctl_push(PC_FLAG_PAR, wall / 1000.0);
    par_ctl_last_parallel_kind(2, 1, n, (n + block - 1) / block, (unsigned)helpers, wall / 1000.0, work / 1000.0, longest / 1000.0, pred / 1000.0, helpers + 1);
}
static int grow(void** p, unsigned* have, unsigned want, unsigned item)    // only while holding the pool
{
    if (*have >= want) return 1;
    void* n = HeapAlloc(GetProcessHeap(), 0, (size_t)(want + want / 4) * item);
    if (!n) return 0;
    if (*p) HeapFree(GetProcessHeap(), 0, *p);
    *p = n; *have = want + want / 4; return 1;
}

// ---- 1. moving (BasicIOS)
#define IOS_RUN     0x015D50
#define IOS_SLOT    0x063A84
#define IOS_SIM     0x011B50
#define IOS_SIM_END 0x012012
#define IOS_DROP    0x011CA5                                               // before the call of 0119C0
#define IOS_DROP2   0x011CAC
#define IOS_KEPT    0x011D37                                               // the least ones are gone
#define IOS_LOOP    0x011D6A
#define IOS_NEXT    0x011D90                                               // the loop, where it loads its registers from the frame
#define IOS_DONE    0x011FB5
#define IOS_PART    0x0159C0
#define NONE        (-3.40282347e+38f)                                     // benefit of an empty slot

typedef struct V3 { float x, y, z; } V3;
typedef float (__cdecl *move_fn)(const void* collision, const void* injectors, float dt, V3 gravity, V3 eye, unsigned fresh, unsigned from, unsigned to, void* pos, void* vel, void* ids,
                                 void* life, void* left, void* inj, void* normals, void* user, const void** field, unsigned* injector);
typedef void (__fastcall *self_fn)(void* self);
typedef struct Move { move_fn fn; const unsigned char* a; const void *coll, *inj, *field; float dt; V3 grav, eye; unsigned old; } Move;
static unsigned *g_from, *g_inj; static float* g_ben; static unsigned g_nfrom, g_ninj, g_nben;
static self_fn g_sim;                                                      // the copy of 011B50
static void *g_ios_next, *g_ios_done;
static void *g_ios_next, *g_ios_done, *g_ios_drop, *g_ios_kept;
static struct { DWORD owner; int helpers, done; double work, longest; } g_move;                                          // of the call that has the pool
static unsigned g_bins[SLOTS][1024]; static short* g_bin; static unsigned g_nbin; static volatile LONG g_strange;

// Dropping: bin = (benefit - least) * 1024 / (most - least), in double as the original's x87 code does with its usual precision
typedef struct Drop { const float* b; float lo, hi; } Drop;
static void bin_block(void* arg, unsigned slot, unsigned first, unsigned n)
{
    const Drop* d = (const Drop*)arg; const double lo = d->lo, range = (double)d->hi - d->lo; unsigned* bins = g_bins[slot];
    const __m128d l = _mm_set1_pd(lo), r = _mm_set1_pd(range), k = _mm_set1_pd(1024.0);
    for (unsigned i = first; i < first + n; i += 2) {
        float x = d->b[i], y = i + 1 < first + n ? d->b[i + 1] : NONE;
        __m128i v = _mm_cvttpd_epi32(_mm_div_pd(_mm_mul_pd(_mm_sub_pd(_mm_set_pd(y, x), l), k), r));
        int p = _mm_cvtsi128_si32(v), q = _mm_cvtsi128_si32(_mm_srli_si128(v, 4));
        if (x == NONE) p = -1; else if (!(x >= d->lo && x <= d->hi) || (unsigned)p > 1023) { g_strange = 1; return; } else ++bins[p];
        g_bin[i] = (short)p;
        if (i + 1 == first + n) break;
        if (y == NONE) q = -1; else if (!(y >= d->lo && y <= d->hi) || (unsigned)q > 1023) { g_strange = 1; return; } else ++bins[q];
        g_bin[i + 1] = (short)q;
    }
}
static int __cdecl move_drop(unsigned char* a, unsigned char* frame, unsigned n)                                         // 0 = let the original do it
{
    unsigned excess = U(frame, -0x10), sum = 0, t = 0; unsigned short cw; Drop d = { (float*)P(a, 0x1B0), F(frame, -0x04), F(frame, -0x1C) };
    if (g_move.owner != GetCurrentThreadId()) return 0;
    if (!excess) return 1;                                                 // all of them have room
    __asm { fnstcw cw }
    if ((cw & 0xF00) != 0x200 || (_mm_getcsr() & 0x6000) || !(d.hi > d.lo) || !n || !grow((void**)&g_bin, &g_nbin, n + 1, 2)) return 0;
    memset(g_bins, 0, (g_move.helpers + 1) * sizeof(g_bins[0])); g_strange = 0;
    par_apex_pool_run(bin_block, &d, n, 1024, g_move.helpers, &g_move.work, &g_move.longest);
    if (g_strange) return 0;                                               // a benefit outside the range, or not a number
    for (int k = 1; k <= g_move.helpers; ++k) for (int i = 0; i < 1024; ++i) g_bins[0][i] += g_bins[k][i];
    for (; t < 1024 && sum + g_bins[0][t] < excess; ++t) sum += g_bins[0][t];
    excess -= sum;                                                         // so many of bin t, the first ones
    float* b = (float*)P(a, 0x1B0);
    for (unsigned i = 0; i < n; ++i) {
        int v = g_bin[i];
        if (v > (int)t || v < 0) continue;
        if (v == (int)t) { if (!excess) continue; --excess; }
        b[i] = NONE;
    }
    return 1;
}
static __declspec(naked) void drop_entry(void)                             // jumped to from the copy: edi = old and new particles, xmm0 = most * 1.00001
{
    __asm {
        movss dword ptr [ebp - 0x1C], xmm0
        push edi
        push ebp
        push esi
        call move_drop
        add esp, 12
        test eax, eax
        jz original
        mov eax, 0xFF7FFFFF
        movd xmm6, eax
        jmp dword ptr [g_ios_kept]
    original:
        mov eax, 0xFF7FFFFF
        movd xmm6, eax
        movss xmm0, dword ptr [ebp - 0x1C]
        movss xmm2, dword ptr [ebp - 0x04]
        lea eax, [ebp - 0x10]
        push eax
        sub esp, 8
        jmp dword ptr [g_ios_drop]
    }
}

static void move_block(void* arg, unsigned slot, unsigned first, unsigned n)
{
    const Move* m = (const Move*)arg; const unsigned char* a = m->a;
    for (unsigned i = first; i < first + n; ++i) {
        const void* field = m->field; unsigned injector = 0;
        g_ben[i] = m->fn(m->coll, m->inj, m->dt, m->grav, m->eye, g_from[i] >= m->old, g_from[i], i, ARR(a, 0x80), ARR(a, 0x84), ARR(a, 0x90),
                         P(a, 0x114), P(a, 0x148), P(a, 0x17C), ARR(a, 0x88), ARR(a, 0x9C), &field, &injector);
        g_inj[i] = injector;
    }
}
static int __cdecl move_loop(unsigned char* a, unsigned char* frame)       // from inside 011B50; 0 = let the original loop run
{
    unsigned n = U(a, 0xF0);
    if (g_move.owner != GetCurrentThreadId()) return 0;
    if (!grow((void**)&g_from, &g_nfrom, n, 4) || !grow((void**)&g_inj, &g_ninj, n, 4) || !grow((void**)&g_ben, &g_nben, n, 4)) return 0;
    float* benefit = (float*)P(a, 0x1B0); unsigned next = n, count = U(frame, -0x0C);
    for (unsigned i = 0; i < n; ++i) {
        if (benefit[i] != NONE) { g_from[i] = i; continue; }
        while (benefit[next] == NONE) ++next;
        g_from[i] = next++;
    }
    Move m = { (move_fn)(g_ios + IOS_PART), a, NULL, P(U(a, 0x78), 0x78), U(a, 0x320) ? P(a, 0x324) : NULL, F(frame, -0x18), *(V3*)(frame - 0x30), *(V3*)(frame - 0x50), U(a, 0xEC) };
    if (U(a, 0x394) != 0xFFFFFFFFu) { B(a, 0x3CC) = 1; m.coll = (void*)(U(P(a, 0x3DC), U(a, 0x394) * 28 + 8) + U(a, 0x3C8)); }
    g_move.helpers = par_apex_pool_run(move_block, &m, n, 128, g_move.helpers, &g_move.work, &g_move.longest);
    unsigned *per = (unsigned*)P(a, 0x2E8), injectors = U(a, 0x318), *to = (unsigned*)P(a, 0x39C), *out = (unsigned*)ARR(a, 0x94), live = U(a, 0x104);
    float sum = F(a, 0x108), least = F(a, 0x10C), most = F(a, 0x110);
    for (unsigned i = 0; i < n; ++i) {
        float b = g_ben[i];
        if (g_inj[i] < injectors) ++per[g_inj[i]];
        if (g_from[i] < m.old) to[g_from[i]] = i; else out[count++] = i | 0x80000000u;
        benefit[i] = b;
        if (b == NONE) continue;
        sum += b; least = b > least ? least : b; most = most > b ? most : b; ++live;
    }
    F(a, 0x108) = sum; F(a, 0x10C) = least; F(a, 0x110) = most; U(a, 0x104) = live; U(frame, -0x0C) = count;
    g_move.done = 1;
    return 1;
}
static __declspec(naked) void move_entry(void)                             // jumped to from the copy: esi = actor, ebx = slots, edi = 0, ebp = its frame
{
    __asm {
        mov ecx, ebx
        mov dword ptr [ebp - 0x1C], edi
        mov dword ptr [ebp - 0x14], ecx
        push ebp
        push esi
        call move_loop
        add esp, 8
        test eax, eax
        jz original
        jmp dword ptr [g_ios_done]
    original:
        mov eax, 0xFF7FFFFF
        movd xmm6, eax
        jmp dword ptr [g_ios_next]
    }
}
static void __fastcall hook_move(unsigned char* task)
{
    unsigned char* a = P(task, 0x18); double t0 = par_apex_now_us(); int on = g_ctl->enabled != 0, helpers = 0, par = 0; unsigned n = U(a, 0xF0);
    double pred = (double)n * g_unit_ps[0] * 1e-6;
    if (on && (helpers = par_apex_pool_helpers(pred, n, 128)) != 0 && par_apex_pool_take()) { g_move.helpers = helpers; g_move.done = 0; g_move.work = g_move.longest = 0; g_move.owner = GetCurrentThreadId(); } else helpers = 0;
    g_sim(a);
    if (helpers) {
        if (g_move.done) { par = 1; report(0, t0, n, 128, g_move.helpers, g_move.work, g_move.longest, pred); }
        g_move.owner = 0; par_apex_pool_give();
    }
    double us = par_apex_now_us() - t0;
    if (!par && on && n > 256) learn(0, us, n);
    count_call(0, on, par, n, us);
}
static int copy_move(void)                                                 // 011B50 with its two calls pointing back and jumps to drop_entry and move_entry
{
    static const unsigned calls[2] = { 0x011CBF, 0x011EEE }; unsigned size = IOS_SIM_END - IOS_SIM; DWORD old;
    unsigned char* c = (unsigned char*)VirtualAlloc(NULL, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!c) return 0;
    memcpy(c, g_ios + IOS_SIM, size);
    for (int i = 0; i < 2; ++i) { unsigned char* at = c + calls[i] - IOS_SIM; if (*at != 0xE8) return 0; U(at, 1) += (unsigned)(g_ios + IOS_SIM) - (unsigned)c; }
    unsigned char* at = c + IOS_LOOP - IOS_SIM;
    if (memcmp(at, "\x8B\xCB\x89\x7D\xE4\x89\x4D\xEC", 8)) return 0;
    *at = 0xE9; U(at, 1) = (unsigned)move_entry - (unsigned)(at + 5);
    at = c + IOS_DROP - IOS_SIM;
    if (memcmp(at, "\x8D\x45\xF0\x50\x83\xEC\x08", 7)) return 0;
    *at = 0xE9; U(at, 1) = (unsigned)drop_entry - (unsigned)(at + 5);
    g_ios_drop = c + IOS_DROP2 - IOS_SIM; g_ios_kept = c + IOS_KEPT - IOS_SIM;
    g_ios_next = c + IOS_NEXT - IOS_SIM; g_ios_done = c + IOS_DONE - IOS_SIM; g_sim = (self_fn)c;
    if (!VirtualProtect(c, size, PAGE_EXECUTE_READ, &old)) return 0;
    FlushInstructionCache(GetCurrentProcess(), c, size);
    return 1;
}

// ---- 2. volumes and sort (IOFX manager)
#define IOFX_RUN    0x01AF60
#define IOFX_SLOT   0x0949A0
#define IOFX_REST   0x01A36F
#define IOFX_RESIZE 0x01FA40
#define MAXCELLS    255
#define MAXPARTS    64
typedef void (__fastcall *resize_fn)(void* array, void* edx, unsigned n, const unsigned* fill);
typedef struct Sort { const unsigned char *m, *od; unsigned cells; unsigned (*part)[MAXCELLS + 1]; unsigned block; } Sort;
static unsigned g_part[MAXPARTS][MAXCELLS + 1];                            // counts of each block of particles, then where its next one goes; the last: without a volume
static self_fn g_iofx_run; static void* g_iofx_rest;

static void volume_block(void* arg, unsigned slot, unsigned first, unsigned n)
{
    const Sort* s = (const Sort*)arg; const unsigned char *m = s->m, *vols = P(m, 0x48); unsigned nc = U(m, 0x40), nv = U(m, 0x4C), *part = s->part[first / s->block];
    unsigned* id = (unsigned*)ARR(s->od, 0x28) + first; const float* p = (const float*)ARR(s->od, 0x18) + first * 4;
    for (unsigned i = 0; i < n; ++i, ++id, p += 4) {
        unsigned c = *id & 0xFFFF, best = 0xFFFF, prio = 0;
        if (c == 0xFFFF || c >= nc) { *id = 0xFFFFFFFFu; continue; }
        for (unsigned v = 0; v < nv; ++v) {
            const unsigned char* o = vols + v * 0x30; const float* f = (const float*)o;
            if (!U(o, 0) || f[1] > p[0] || p[0] > f[4] || f[2] > p[1] || p[1] > f[5] || f[3] > p[2] || p[2] > f[6] || !((unsigned*)P(o, 0x24))[c]) continue;
            unsigned q = U(o, 0x1C);
            if (best == 0xFFFF || q > prio || (q == prio && *id >> 16 == v)) { best = v; prio = q; }
        }
        *id = best << 16 | c;
        if (best != 0xFFFF) ++part[best * nc + c];
    }
}
static __forceinline unsigned cell_of(const Sort* s, unsigned id) { return id >> 16 == 0xFFFF ? MAXCELLS : (id >> 16) * U(s->m, 0x40) + (id & 0xFFFF); }
static void tally_block(void* arg, unsigned slot, unsigned first, unsigned n)
{
    const Sort* s = (const Sort*)arg; const unsigned *in = (const unsigned*)ARR(s->od, 0x2C), *id = (const unsigned*)ARR(s->od, 0x28); unsigned* part = s->part[first / s->block];
    for (unsigned i = first; i < first + n; ++i) if (in[i] != 0xFFFFFFFFu) ++part[cell_of(s, id[in[i] & 0x7FFFFFFF])];
}
static void place_block(void* arg, unsigned slot, unsigned first, unsigned n)
{
    const Sort* s = (const Sort*)arg; const unsigned *in = (const unsigned*)ARR(s->od, 0x2C), *id = (const unsigned*)ARR(s->od, 0x28); unsigned* part = s->part[first / s->block];
    unsigned *sorted = (unsigned*)P(s->od, 0x118), *rest = (unsigned*)ARR(s->od, 0x30);
    for (unsigned i = first; i < first + n; ++i) {
        if (in[i] == 0xFFFFFFFFu) continue;
        unsigned k = in[i] & 0x7FFFFFFF, c = cell_of(s, id[k]);
        if (c == MAXCELLS) rest[part[c]++] = k; else sorted[part[c]++] = i;
    }
}
static __declspec(naked) void __fastcall sort_rest(void* m)                // the rest of 01A030, in a frame like its own
{
    __asm {
        push ebp
        mov ebp, esp
        sub esp, 0x30
        push ebx
        push esi
        mov esi, ecx
        push edi
        jmp dword ptr [g_iofx_rest]
    }
}
static int sort_particles(unsigned char* m, double t0)                     // 0 = not done, nothing changed
{
    unsigned char* od = P(m, 0xD8); unsigned ids = U(od, 0x90), in = U(od, 0x8C), cells = U(m, 0x4C) * U(m, 0x40), n = ids > in ? ids : in, zero = 0, flag = B(m, 0x2E8) != 0;
    if (U(m, 0x40) > MAXCELLS || U(m, 0x4C) > MAXCELLS || cells > MAXCELLS || !n) return 0;
    double pred = (double)n * g_unit_ps[1] * 1e-6, work = 0, longest = 0; unsigned block = n / MAXPARTS + 1; if (block < 512) block = 512;
    int helpers = par_apex_pool_helpers(pred, n, block);
    if (!helpers || !par_apex_pool_take()) return 0;
    U(od, 0x100) = U(m, flag ? 0x2A4 : 0x2B0); U(od, 0x104) = U(m, flag ? 0x2B0 : 0x2A4);                                // last frame's buffers and this one's change places
    U(od, 0x10C) = U(m, flag ? 0x2C8 : 0x2D4); U(od, 0x110) = U(m, flag ? 0x2D4 : 0x2C8);
    B(m, 0x2E8) = !flag; { unsigned t = U(m, 0x2E0); U(m, 0x2E0) = U(m, 0x2E4); U(m, 0x2E4) = t; }
    if (!B(m, 0x2F0)) U(od, 0x11C) = B(m, 0x2F1) ? U(m, 0x88) : 0;
    resize_fn resize = (resize_fn)(g_iofx + IOFX_RESIZE); Sort s = { m, od, cells, g_part, block };
    U(m, 0x58) = 0; resize(m + 0x54, NULL, cells, &zero);
    unsigned parts = (n + block - 1) / block, *count = (unsigned*)P(m, 0x54), *start, *filled, sum = 0;
    memset(g_part, 0, parts * sizeof(g_part[0]));
    if (ids) par_apex_pool_run(volume_block, &s, ids, block, helpers, &work, &longest);
    for (unsigned p = 0; p < parts; ++p) for (unsigned c = 0; c < cells; ++c) count[c] += g_part[p][c];
    U(m, 0x64) = 0; resize(m + 0x60, NULL, cells, &zero); start = (unsigned*)P(m, 0x60);
    for (unsigned c = 0; c < cells; ++c) { start[c] = sum; sum += count[c]; }
    U(od, 0x118) = U(m, 0x78);
    U(m, 0x70) = 0; resize(m + 0x6C, NULL, cells, &zero); filled = (unsigned*)P(m, 0x6C);
    if (in) {
        memset(g_part, 0, parts * sizeof(g_part[0]));
        par_apex_pool_run(tally_block, &s, in, block, helpers, &work, &longest);
        for (unsigned p = 0; p < parts; ++p) {
            for (unsigned c = 0; c < cells; ++c) { unsigned k = g_part[p][c]; g_part[p][c] = start[c] + filled[c]; filled[c] += k; }
            unsigned k = g_part[p][MAXCELLS]; g_part[p][MAXCELLS] = sum; sum += k;
        }
        par_apex_pool_run(place_block, &s, in, block, helpers, &work, &longest);
    }
    report(1, t0, n, block, helpers, work, longest, pred);
    par_apex_pool_give();
    return 1;
}
static void __fastcall hook_sort(unsigned char* task)
{
    unsigned char *m = P(task, 0x18), *od = P(m, 0xD8); double t0 = par_apex_now_us(); int on = g_ctl->enabled != 0, par = 0; unsigned n = U(od, 0x90) > U(od, 0x8C) ? U(od, 0x90) : U(od, 0x8C);
    if (on) par = sort_particles(m, t0);
    if (par) { *(unsigned short*)(task + 6) = *(unsigned short*)(od + 0x94); count_call(1, on, 1, n, par_apex_now_us() - t0); sort_rest(m); return; }
    g_iofx_run(task);
    double us = par_apex_now_us() - t0; if (on && n > 1024) learn(1, us, n);
    count_call(1, on, 0, n, us);
}

// ---- 3. modifiers and sprites (IOFX actor)
#define ACT_RUN     0x00FDC0
#define ACT_SLOT    0x093374
#define ACT_BOUNDS  0x00FB10
#define ACT_SPRITES 0x010850
#define ABYTES      0x148                                                  // the actor object, as far as 010850 reads it
#define MAXBLOCKS   512
typedef void (__fastcall *sprites_fn)(void* actor, void* edx, void* od, unsigned in_pub, unsigned in_priv, unsigned out_pub, unsigned out_priv, unsigned buffer);
typedef struct Seed { void** vt; unsigned seed; } Seed;                    // stands in for the scene, of which 010850 asks only the seed
typedef struct Actor { __declspec(align(16)) unsigned char a[ABYTES]; unsigned char holder[0x48]; Seed seed; } Actor;
typedef struct Bounds { float v[6]; int odd; } Bounds;
typedef struct Sprites { const unsigned char *a, *od; const unsigned *list, *in; const float* pos; int draws; unsigned block; } Sprites;
static Actor g_actor[SLOTS]; static Bounds g_bounds[MAXBLOCKS];
static self_fn g_act_run; static void* g_seed_vt[0x100 / 4];
static unsigned __fastcall get_seed(Seed* s) { return s->seed; }

// The modifier functions (sprite and mesh form) that use no random numbers, and those that draw exactly one
static const unsigned short g_plain[] = { 0x7350, 0x7390, 0x74D0, 0x7510, 0x7580, 0x75E0, 0x7670, 0x76D0, 0x7760, 0x7790, 0x7990, 0x79C0, 0x7A20, 0x7A50, 0x7AB0, 0x7B20, 0x7BC0, 0x7BD0,
    0x7C10, 0x7C50, 0x7CC0, 0x7D10, 0x7D90, 0x7DA0, 0x7DE0, 0x7E80, 0x7F50, 0x7F90, 0x80F0, 0x8130, 0x81A0, 0x8200, 0x8290, 0x82F0, 0x8380, 0x8390, 0x83D0, 0x8400, 0x8460, 0x8490,
    0x84F0, 0x8560, 0x8600, 0x86A0, 0x8770, 0x8780, 0x87C0, 0x87D0 };      // + 030000
static const unsigned short g_random[] = { 0x7400, 0x7450, 0x77F0, 0x7840, 0x78C0, 0x7910, 0x8000, 0x8060 };
static int draws_of(const unsigned char* a, unsigned list)                 // random numbers per particle of a list of modifiers, -1 if one is not known
{
    int draws = 0; const unsigned* l = (const unsigned*)P(a, list);
    for (unsigned i = 0; i < U(a, list + 4); ++i) {
        unsigned rva = l[i * 2] - (unsigned)g_iofx, k;
        for (k = 0; k < sizeof(g_plain) / 2; ++k) if (rva == 0x30000u + g_plain[k]) break;
        if (k < sizeof(g_plain) / 2) continue;
        for (k = 0; k < sizeof(g_random) / 2; ++k) if (rva == 0x30000u + g_random[k]) break;
        if (k == sizeof(g_random) / 2) { g_unknown = (void*)l[i * 2]; return -1; }
        ++draws;
    }
    return draws;
}
static void run_sprites(const Sprites* s, unsigned slot, unsigned first, unsigned n, unsigned seed)
{
    unsigned char* c = g_actor[slot].a; const unsigned char* od = s->od;
    U(c, 0x138) = U(s->a, 0x138) + first; U(c, 0x13C) = n; g_actor[slot].seed.seed = seed;
    ((sprites_fn)(g_iofx + ACT_SPRITES))(c, NULL, (void*)od, U(od, 0x100), U(od, 0x10C), U(od, 0x104), U(od, 0x110), U(P(od, 0xA4), 0x10));
}
static void sprite_block(void* arg, unsigned slot, unsigned first, unsigned n)
{
    const Sprites* s = (const Sprites*)arg; Bounds* b = &g_bounds[first / s->block]; const unsigned* l = s->list + first; float lo[3], hi[3]; int odd = 0;
    for (unsigned i = 0; i < n; ++i) {
        const float* p = s->pos + (s->in[l[i]] & 0x7FFFFFFF) * 4;
        for (int k = 0; k < 3; ++k) {
            float v = p[k]; odd |= v != v;
            if (!i) lo[k] = hi[k] = v; else { lo[k] = v > lo[k] ? lo[k] : v; hi[k] = hi[k] > v ? hi[k] : v; }
        }
    }
    memcpy(b->v, lo, 12); memcpy(b->v + 3, hi, 12); b->odd = odd;
    if (!s->draws) { run_sprites(s, slot, first, n, 0); return; }
    for (unsigned i = 0; i < n;) {                                         // the new ones have been done already
        unsigned from = i; while (i < n && !(s->in[l[i]] >> 31)) ++i;
        if (i > from) run_sprites(s, slot, first + from, i - from, 0);
        while (i < n && s->in[l[i]] >> 31) ++i;
    }
}
static int sprites(unsigned char* task, double t0)                         // 0 = not done, nothing changed
{
    unsigned char *a = P(task, 0x14), *m = P(a, 0x7C), *od = P(m, 0xD8); unsigned n = U(a, 0x13C), block = n / MAXBLOCKS + 1; if (block < 256) block = 256;
    if (B(m, 0x2F0) || B(a, 0xE0) || n <= block) return 0;                 // meshes, sorted by depth, or few
    double pred = (double)n * g_unit_ps[2] * 1e-6, work = 0, longest = 0; int helpers = par_apex_pool_helpers(pred, n, block), draws;
    if (!helpers || (draws = draws_of(a, 0xE4)) < 0 || draws_of(a, 0xF0) != 0 || !par_apex_pool_take()) return 0;
    unsigned char* scene = P(U(a, 0x78), 0x44); Sprites s = { a, od, (const unsigned*)P(od, 0x118) + U(a, 0x138), (const unsigned*)ARR(od, 0x2C), (const float*)ARR(od, 0x18), draws, block };
    *(unsigned short*)(task + 6) = *(unsigned short*)(a + 0x13C);
    g_seed_vt[0xC4 / 4] = (void*)get_seed;
    for (int i = 0; i < SLOTS && i <= helpers; ++i) {
        Actor* c = &g_actor[i]; memcpy(c->a, a, 0x140); c->seed.vt = g_seed_vt; *(void**)(c->holder + 0x44) = &c->seed; *(void**)(c->a + 0x78) = c->holder;
    }
    unsigned seed = ((unsigned (__fastcall*)(void*))(*(void***)scene)[0xC4 / 4])(scene);
    if (draws) for (unsigned i = 0; i < n;) {                              // new particles, in order; they draw from the seed one after the other
        unsigned from = i; while (i < n && s.in[s.list[i]] >> 31) ++i;
        if (i > from) { run_sprites(&s, 0, from, i - from, seed); for (unsigned k = (i - from) * draws; k; --k) seed = seed * 0x41C64E6Du + 0x3039; }
        while (i < n && !(s.in[s.list[i]] >> 31)) ++i;
    }
    helpers = par_apex_pool_run(sprite_block, &s, n, block, helpers, &work, &longest);
    float v[6] = { F(g_iofx, 0x90870), F(g_iofx, 0x90870), F(g_iofx, 0x90870), F(g_iofx, 0x9086C), F(g_iofx, 0x9086C), F(g_iofx, 0x9086C) }; int odd = 0;
    for (unsigned b = 0; b < (n + block - 1) / block; ++b) {
        const float* w = g_bounds[b].v; odd |= g_bounds[b].odd;
        for (int k = 0; k < 3; ++k) { v[k] = w[k] > v[k] ? v[k] : w[k]; v[k + 3] = v[k + 3] > w[k + 3] ? v[k + 3] : w[k + 3]; }
    }
    if (odd) ((self_fn)(g_iofx + ACT_BOUNDS))(a); else memcpy(a + 0x120, v, 24);                                         // (a position that is no number: the order matters)
    report(2, t0, n, block, helpers, work, longest, pred);
    par_apex_pool_give();
    return 1;
}
static void __fastcall hook_sprites(unsigned char* task)
{
    double t0 = par_apex_now_us(); int on = g_ctl->enabled != 0, par = 0; unsigned n = U(P(task, 0x14), 0x13C);
    if (on) par = sprites(task, t0);
    if (!par) g_act_run(task);
    double us = par_apex_now_us() - t0; if (on && !par && n > 256) learn(2, us, n);
    count_call(2, on, par, n, us);
}

// ---- from par_apex_jet_poll, ten times a second
void par_apex_particles_poll(void)
{
    static int ios, iofx; static DWORD last; HMODULE m;                    // 0 not loaded yet, 1 hooked, 2 left alone
    if (!ios && (m = GetModuleHandleA("APEX_BasicIOSCHECKED_x86.dll")) != NULL) {
        ios = 2; g_ios = (unsigned char*)m;
        if (!par_core_file_matches(m, 1066496, 0x3085128Cu)) logf_("par/apex: APEX_BasicIOS is not the 1.2.3 build this loader knows - moving particles stays on one thread");
        else if (!copy_move() || !par_apex_swap_slot((void**)(g_ios + IOS_SLOT), g_ios + IOS_RUN, (void*)hook_move)) logf_("par/apex: BasicIOS could not be hooked - moving particles stays on one thread");
        else { ios = 1; logf_("par/apex: moving particles hooked (APEX 1.2.3 BasicIOS+%X)", IOS_RUN); }
    }
    if (!iofx && (m = GetModuleHandleA("APEX_IOFXCHECKED_x86.dll")) != NULL) {
        iofx = 2; g_iofx = (unsigned char*)m; g_iofx_run = (self_fn)(g_iofx + IOFX_RUN); g_iofx_rest = g_iofx + IOFX_REST; g_act_run = (self_fn)(g_iofx + ACT_RUN);
        if (!par_core_file_matches(m, 2366976, 0xA060CD19u)) logf_("par/apex: APEX_IOFX is not the 1.2.3 build this loader knows - preparing particles stays on one thread");
        else if (!par_apex_swap_slot((void**)(g_iofx + IOFX_SLOT), g_iofx + IOFX_RUN, (void*)hook_sort) || !par_apex_swap_slot((void**)(g_iofx + ACT_SLOT), g_iofx + ACT_RUN, (void*)hook_sprites)) logf_("par/apex: an IOFX vtable could not be changed - that step stays on one thread");
        else { iofx = 1; logf_("par/apex: preparing particles hooked (APEX 1.2.3 IOFX+%X, +%X)", IOFX_RUN, ACT_RUN); }
    }
    if (g_unknown) { static void* said; void* f = g_unknown; if (f != said) logf_("par/apex: an effect stays on one thread: modifier IOFX+%X is not one this loader knows", (unsigned)f - (unsigned)g_iofx); said = f; g_unknown = NULL; }
    if ((ios != 1 && iofx != 1) || GetTickCount() - last < 10000) return;
    last = GetTickCount();
    static const char* const name[3] = { "moving", "sorting", "sprites" };
    for (int w = 0; w < 3; ++w) for (int i = 0; i < 2; ++i) {
        LONG calls = InterlockedExchange(&g_stat[w][i].calls, 0), par = InterlockedExchange(&g_stat[w][i].par, 0), n = InterlockedExchange(&g_stat[w][i].particles, 0), us = InterlockedExchange(&g_stat[w][i].us, 0);
        if (calls) logf_("par/apex: %s, %s: %ld calls (%ld on the pool), %ld particles, %.2f ms of the caller's time", name[w], i ? "UnhobbleX" : "Original", calls, par, n, us / 1e3);
    }
}
