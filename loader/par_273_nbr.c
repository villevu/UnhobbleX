// par_273_nbr.c - the SPH neighbour search of the installed PhysX 2.7.3 core (Cryostasis) on several threads, with the original's exact output.
//
// 0x285220 (thiscall: ecx = cell hash; stack: out {count bytes, capacity bytes, u16* data}, particles {+4 data, 0x6C stride}, radius; ret 0Ch) loops over
// the buckets of the cell hash, for every cell over its particles, and for every particle appends to `out` one count word followed by the absolute
// indices of the particles of its own cell and of 13 neighbour cells that pass the x87 distance test. The output is therefore the concatenation of what
// each bucket produces, in bucket order, and nothing in it depends on where in `out` it lands.
//
// So the original instructions are run on bucket ranges: a copy of the routine per worker whose loop start / end come from a per-worker slot (start:
// a jump to a stub at 0x28524F, end: `mov edx,[slot.end]` instead of the bucket count at 0x28583A), whose 13 lookups and 3 memcpy calls are relocated,
// and whose 6 allocator loads (`mov ecx,[1036FF10h]`) point at a malloc-based allocator, so worker threads never call the game's allocator. Each
// chunk of buckets writes into its own buffer; the buffers are then copied into `out` in chunk order on the calling thread (growing `out` through the
// game's allocator to the capacity the original would have reached). Workers run with the caller's x87 control word and MXCSR.
//
// The cell-hash build that precedes the search (0x285190) is threaded on the same pool, see the section below (par_nobuild.txt keeps it serial,
// par_buildcheck.txt verifies it; par_nonbr.txt keeps both serial). The same goes for the reorder to packets (0x284990): par_noreorder.txt /
// par_reordercheck.txt (par_nonbr.txt keeps it serial too).
//
// On by default with the hook (an empty par_nonbr.txt keeps it serial). Verification: with an empty par_nbrcheck.txt the original produces the real output
// and the threaded result is computed as well, compared byte for byte, and logged every few seconds (PXPAR_NBRBREAK breaks it on purpose to test the check).
//
// Growing a buffer changes the distance test. The routine keeps radius^2 on the x87 stack at the caller's precision and a float copy of it on its stack
// (fsts [esp+20h]); every path that grows `out` drops the x87 value (fstp st(0)) and reloads the float copy, so from the first growth on, a pair whose
// squared distance lies between the two values is decided the other way. A copy that grows its chunk buffer, or an original that would have grown
// `out` (total >= capacity: it grows when count + 2 >= capacity before an append, from count 0), can therefore give a different list. Such calls are
// left to the original: the threaded result is used only when no chunk grew and the total stays below the capacity of `out` (nb_exact). The chunk
// buffers keep what they grew to, and `out` keeps what the original grew it to, so this settles after the first calls.
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xmmintrin.h>
#include "par_ctl.h"
#include "par_273.h"

extern void logf_(const char* fmt, ...);

#define NB_FN      R273(0x285220)
#define NB_END     R273(0x285864)           // after `ret 0Ch`
#define NB_SITE    R273(0x26405E)           // call 0x285220 in the cell-hash stage (0x264010)
#define NB_LOOKUP  R273(0x284F70)
#define NB_MEMCPY  R273(0x290BA0)
#define NB_START   R273(0x28524F)           // mov [esp+30h],eax ; je exit   (10 bytes)
#define NB_EXIT    R273(0x285858)
#define NB_BODY    R273(0x285259)
#define NB_ENDCHK  R273(0x28583A)           // mov edx,[ecx+8] ; sub edx,[ecx+4] ; add eax,1 ; mov [esp+3Ch],eax   (13 bytes)
#define NB_SAR     R273(0x28584A)           // sar edx,2
#define NB_MAXW    32
#define NB_MAXCH   128

static const unsigned g_calls_lookup[] = { 0x2852C2, 0x2852E9, 0x28531F, 0x285346, 0x28536D, 0x285394, 0x2853C2, 0x2853EB, 0x285419, 0x28544A, 0x28547D, 0x2854AF, 0x2854D6 };
static const unsigned g_calls_memcpy[] = { 0x285547, 0x28563D, 0x28577A };
static const unsigned g_alloc_loads[]  = { 0x28552B, 0x285556, 0x285621, 0x28564C, 0x28575E, 0x285789 };

typedef struct Out { unsigned count, cap; unsigned short* data; } Out;            // count / cap in bytes
typedef void (__fastcall *nb_fn)(void* hash, void* edx, Out* out, void* parts, float r);
typedef struct Slot { unsigned start, end; } Slot;

static unsigned char* g_base;
static nb_fn g_orig;
static unsigned char* g_copy[NB_MAXW]; static Slot g_slot[NB_MAXW]; static int g_ncopies;
static int g_check, g_break, g_on;
static unsigned long g_par;
static unsigned g_force_chunks;
static volatile LONG g_busy;

// ---- malloc-based stand-in for the SDK allocator (thiscall malloc(size, type) at vtable +8, free(ptr) at +0x14)
static void* __fastcall fa_alloc(void* self, void* edx, size_t size, int type) { return malloc(size ? size : 1); }
static void  __fastcall fa_free(void* self, void* edx, void* p) { free(p); }
static void* g_fa_vtbl[8] = { 0, 0, (void*)fa_alloc, 0, 0, (void*)fa_free, 0, 0 };
static struct { void** vtbl; } g_fa = { g_fa_vtbl };

static int call_to(unsigned char* code, unsigned site, unsigned target) { return code[site] == 0xE8 && site + 5 + *(int*)(code + site + 1) == target; }

// one copy of 0x285220 that runs buckets [slot->start, slot->end)
static unsigned char* make_copy(Slot* slot)
{
    const unsigned size = NB_END - NB_FN;
    unsigned char* c = (unsigned char*)VirtualAlloc(NULL, size + 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!c) return NULL;
    memcpy(c, g_base + NB_FN, size);
#define AT(rva) ((rva) - NB_FN)
    for (int i = 0; i < 13; ++i) { unsigned o = AT(R273(g_calls_lookup[i])); *(int*)(c + o + 1) = (int)((g_base + NB_LOOKUP) - (c + o + 5)); }
    for (int i = 0; i < 3; ++i)  { unsigned o = AT(R273(g_calls_memcpy[i])); *(int*)(c + o + 1) = (int)((g_base + NB_MEMCPY) - (c + o + 5)); }
    for (int i = 0; i < 6; ++i)  { unsigned o = AT(R273(g_alloc_loads[i])); c[o] = 0xB9; *(void**)(c + o + 1) = &g_fa; c[o + 5] = 0x90; }   // mov ecx, &g_fa
    unsigned char* s = c + size; unsigned o = AT(NB_START);
    if (par_273_fp()) {
        // 2.7.3.57 (frame pointer; bucket index at [ebp-28h]): start: test edx,-4 ; je exit (12 bytes) -> jmp stub ; stub = the same test and je, then
        // mov eax,[slot.start] ; mov [ebp-28h],eax ; jmp body.  End: mov edx,[ecx+8] ; sub edx,[ecx+4] (6 bytes) -> mov edx,[slot.end] ; sar edx,2 -> nop
        c[o] = 0xE9; *(int*)(c + o + 1) = (int)(s - (c + o + 5)); memset(c + o + 5, 0x90, 7);
        s[0] = 0xF7; s[1] = 0xC2; *(unsigned*)(s + 2) = 0xFFFFFFFCu;
        s[6] = 0x0F; s[7] = 0x84; *(int*)(s + 8) = (int)((c + AT(NB_EXIT)) - (s + 12));
        s[12] = 0xA1; *(unsigned**)(s + 13) = &slot->start;
        s[17] = 0x89; s[18] = 0x45; s[19] = 0xD8;
        s[20] = 0xE9; *(int*)(s + 21) = (int)((c + AT(NB_BODY)) - (s + 25));
        o = AT(NB_ENDCHK); c[o] = 0x8B; c[o + 1] = 0x15; *(unsigned**)(c + o + 2) = &slot->end;
        o = AT(NB_SAR); c[o] = c[o + 1] = c[o + 2] = 0x90;
        FlushInstructionCache(GetCurrentProcess(), c, size + 64);
        return c;
    }
    // start: jmp stub ; stub = je exit ; mov eax,[slot.start] ; mov [esp+30h],eax ; jmp body
    c[o] = 0xE9; *(int*)(c + o + 1) = (int)(s - (c + o + 5)); memset(c + o + 5, 0x90, 5);
    s[0] = 0x0F; s[1] = 0x84; *(int*)(s + 2) = (int)((c + AT(NB_EXIT)) - (s + 6));
    s[6] = 0xA1; *(unsigned**)(s + 7) = &slot->start;
    s[11] = 0x89; s[12] = 0x44; s[13] = 0x24; s[14] = 0x30;
    s[15] = 0xE9; *(int*)(s + 16) = (int)((c + AT(NB_BODY)) - (s + 20));
    // end: mov edx,[slot.end] ; add eax,1 ; mov [esp+3Ch],eax ; (movzx eax,ax kept) ; sar edx,2 -> nop
    o = AT(NB_ENDCHK);
    c[o] = 0x8B; c[o + 1] = 0x15; *(unsigned**)(c + o + 2) = &slot->end;
    c[o + 6] = 0x83; c[o + 7] = 0xC0; c[o + 8] = 0x01; c[o + 9] = 0x89; c[o + 10] = 0x44; c[o + 11] = 0x24; c[o + 12] = 0x3C;
    o = AT(NB_SAR); c[o] = c[o + 1] = c[o + 2] = 0x90;
#undef AT
    FlushInstructionCache(GetCurrentProcess(), c, size + 64);
    return c;
}

// ---- small worker pool: chunks taken from a shared counter, each chunk into its own buffer
typedef struct Job { void* hash; void* parts; float r; unsigned n; const unsigned* bounds; Out* outs; volatile LONG next; unsigned short cw; unsigned csr;
                    void (*fn)(void* ctx, unsigned task); } Job;       // fn: other work on the same pool (tasks 0..n)
typedef struct Worker { HANDLE th, go, done; int id; } Worker;
static Worker g_w[NB_MAXW]; static int g_nw; static Job* volatile g_job;

static void run_chunks(Job* j, int id)
{
    if (j->fn) { for (;;) { LONG i = InterlockedIncrement(&j->next) - 1; if ((unsigned)i >= j->n) return; j->fn(NULL, (unsigned)i); } }
    Slot* sl = &g_slot[id]; nb_fn f = (nb_fn)g_copy[id];
    for (;;) {
        LONG i = InterlockedIncrement(&j->next) - 1; if ((unsigned)i >= j->n) break;
        sl->start = j->bounds[i]; sl->end = j->bounds[i + 1];
        j->outs[i].count = 0;
        f(j->hash, NULL, &j->outs[i], j->parts, j->r);
    }
}
static DWORD WINAPI worker_main(LPVOID p)
{
    Worker* w = (Worker*)p;
    for (;;) {
        WaitForSingleObject(w->go, INFINITE);
        Job* j = g_job;
        { unsigned short cw = j->cw; __asm { fldcw cw } _mm_setcsr(j->csr); }
        run_chunks(j, w->id);
        SetEvent(w->done);
    }
}
static void ensure_pool(int helpers)
{
    while (g_nw < helpers && g_nw + 1 < g_ncopies) {
        Worker* w = &g_w[g_nw]; w->id = g_nw + 1;
        w->go = CreateEventA(NULL, FALSE, FALSE, NULL); w->done = CreateEventA(NULL, FALSE, FALSE, NULL);
        w->th = CreateThread(NULL, 256 << 10, worker_main, w, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);   // reserved, not committed: was 1 MB committed per worker
        if (!w->th) break;
        ++g_nw;
    }
}

static Out g_chunk[NB_MAXCH];
static unsigned short* g_check_buf; static unsigned g_check_cap;
static unsigned long g_checked, g_mismatch, g_skipped, g_grew; static DWORD g_last_log;
static unsigned g_chunk_cap0[NB_MAXCH]; static int g_chunk_grew;

// Run the search on the workers; result in g_chunk[0..n). Returns the number of chunks, or 0 when not worth it.
static int g_nt_on; static LARGE_INTEGER g_nt_mid; static double g_nt_qpf, g_nt_t[3], g_nt_n, g_nt_bytes, g_nt_max; static DWORD g_nt_log;   // PXPAR_NBRTIME (nb_hook_inner)
static unsigned run_parallel(void* hash, void* parts, float r)
{
    unsigned char* h = (unsigned char*)hash;
    unsigned short* buckets = *(unsigned short**)(h + 4); unsigned nb = (unsigned)((*(unsigned char**)(h + 8) - (unsigned char*)buckets) / 4);
    unsigned char* cells = *(unsigned char**)(h + 0x18);
    if (nb == 0 || nb > 65535) return 0;
    // cost of a bucket = particles in its cells; chunk boundaries at equal shares of the total
    static unsigned cost[65536]; unsigned long long total = 0;
    for (unsigned b = 0; b < nb; ++b) {
        unsigned cnt = buckets[2 * b], first = buckets[2 * b + 1], c = 0;
        for (unsigned k = 0; k < cnt; ++k) c += *(unsigned short*)(cells + 10 * (first + k) + 6);
        cost[b] = c; total += c;
    }
    int threads = g_ctl->threads; if (threads > g_ncopies) threads = g_ncopies; if (threads < 2 || total < 256) return 0;
    unsigned n = g_force_chunks ? g_force_chunks : (unsigned)threads * 4; if (n > NB_MAXCH) n = NB_MAXCH;   // PXPAR_NBRCHUNKS: chunk count for tests
    static unsigned bounds[NB_MAXCH + 1]; unsigned k = 0; unsigned long long acc = 0;
    bounds[0] = 0;
    for (unsigned b = 0; b < nb && k + 1 < n; ++b) { acc += cost[b]; if (acc * n >= (unsigned long long)(k + 1) * total) bounds[++k] = b + 1; }
    if (bounds[k] < nb) bounds[++k] = nb;                              // the loop may already have ended the last chunk at nb: no empty chunk [nb, nb),
    if (g_break) bounds[k] = nb - 1;                                   // whose copy would read bucket nb before its end check
    n = k;                                                             // g_break: test of the check itself (PXPAR_NBRBREAK drops the last bucket)
    for (unsigned i = 0; i < n; ++i) { if (g_chunk[i].cap == 0) { g_chunk[i].cap = 1 << 16; g_chunk[i].data = (unsigned short*)malloc(g_chunk[i].cap); } g_chunk_cap0[i] = g_chunk[i].cap; }
    Job j; j.hash = hash; j.parts = parts; j.r = r; j.n = n; j.bounds = bounds; j.outs = g_chunk; j.next = 0; j.fn = NULL;
    { unsigned short cw; __asm { fnstcw cw } j.cw = cw; j.csr = _mm_getcsr(); }
    int helpers = threads - 1; ensure_pool(helpers); if (helpers > g_nw) helpers = g_nw;
    if (g_nt_on) QueryPerformanceCounter(&g_nt_mid);                    // PXPAR_NBRTIME: end of the serial setup (chunk costs and bounds)
    g_job = &j;
    for (int i = 0; i < helpers; ++i) SetEvent(g_w[i].go);
    run_chunks(&j, 0);
    HANDLE hs[NB_MAXW]; for (int i = 0; i < helpers; ++i) hs[i] = g_w[i].done;
    if (helpers) WaitForMultipleObjects((DWORD)helpers, hs, TRUE, INFINITE);
    g_chunk_grew = 0; for (unsigned i = 0; i < n; ++i) g_chunk_grew |= g_chunk[i].cap != g_chunk_cap0[i];
    return n;
}

// 1 when the n chunks of the last run_parallel are exactly what the original writes into a list of capacity `cap`: no chunk grew its buffer, and the
// original would not have grown its own (see the top of the file: a growth switches the distance test to the float radius^2).
static int nb_exact(unsigned n, unsigned cap)
{
    unsigned total = 0; for (unsigned i = 0; i < n; ++i) total += g_chunk[i].count;
    return !g_chunk_grew && total < cap;
}

// Copy the chunks into the game's `out`. It is grown through the game's allocator straight to the capacity the original reaches by doubling (it grows
// whenever count + 2 >= capacity before an append, so it ends at the first doubling above the total); the old contents need not be kept, the original
// starts `out` at count 0. (Only called after nb_exact, so `out` is already big enough; the growth is kept for safety.)
static void merge(Out* out, unsigned n)
{
    unsigned total = 0; for (unsigned i = 0; i < n; ++i) total += g_chunk[i].count;
    if (out->cap <= total) {
        unsigned cap = out->cap; while (cap <= total) cap *= 2;
        void** sdk_alloc = **(void****)(g_base + R273(g_alloc_loads[0]) + 2);   // the object the original's `mov ecx,[1036FF10h]` loads
        typedef void* (__fastcall *alloc_fn)(void*, void*, size_t, int); typedef void (__fastcall *free_fn)(void*, void*, void*);
        void* fresh = ((alloc_fn)(*(void***)sdk_alloc)[2])(sdk_alloc, NULL, cap, 0);
        if (out->data) ((free_fn)(*(void***)sdk_alloc)[5])(sdk_alloc, NULL, out->data);
        out->data = (unsigned short*)fresh; out->cap = cap;
    }
    unsigned pos = 0;
    for (unsigned i = 0; i < n; ++i) { memcpy((unsigned char*)out->data + pos, g_chunk[i].data, g_chunk[i].count); pos += g_chunk[i].count; }
    out->count = total;
}

// ---- the cell-hash build 0x285190 (thiscall: ecx = cell hash; stack: dst list, src list {+2 u16 count, +4 data, 0x6C stride}, radius; ret 0Ch), called
// at 0x26403C right before the search. It stores the radius at hash+0, then sorts the particles of src into dst by cell, all in integers:
//   0x2851B0: bucket of each particle = (u16)(z*0x1EEF + y*0x65 + x) mod (bucket count), written to particle +62;
//   0x284C90: per bucket {u16 count, u16 start}: start = running particle count over the non-empty buckets (0xFFFF when empty), hash+2C = the total;
//   0x284D50: counts back to 0; for each particle in order, its cell {u16 x,y,z, count, start} (10 bytes, at hash+18) is searched among the bucket's cells,
//             which sit at slots start.. of the bucket, or appended there (count 1); hash+2E counts the cells; then in bucket order each cell gets
//             start = running particle count, count = 0;
//   0x285020: dst count = src count; each particle in order is copied (0x263D60, field by field) to dst[cell start + cell count], count + 1.
// Every write lands in the bucket's own slots, the cells of the bucket, or the dst slots of those cells, and the running count at a bucket's first cell
// is the start 0x284C90 gave the bucket. So workers that own a range of buckets and walk all particles in order, taking only their own, write exactly
// what the original writes. The copy is mirrored field by field (padding bytes untouched); fld/fstp of a float only quiets a signalling NaN when the
// x87 exceptions are masked, which is checked.
#define BD_FN      R273(0x285190)
#define BD_SITE    R273(0x26403C)
#define BD_COPY    R273(0x263D60)
typedef void (__fastcall *bd_fn)(void* hash, void* edx, void* dst, void* src, float r);
static bd_fn g_bd_orig; static int g_bd_on, g_bd_check, g_bd_break, g_bd_time;
static double g_bd_t[2], g_bd_tn[2], g_bd_qpf; static unsigned long g_bd_flip;   // PXPAR_BUILDTIME: alternate original / threaded, time both
static unsigned long g_bd_par, g_bd_ser, g_bd_checked, g_bd_bad; static DWORD g_bd_log;
static unsigned short g_bd_bkt[65536], g_bd_cell[65536];
static unsigned g_bd_pc[65536];
static struct { unsigned char* h; unsigned short* bk; unsigned char* cells; unsigned nb; unsigned char* sp; unsigned char* dp; unsigned n, nch;
                unsigned bounds[NB_MAXCH + 1]; unsigned made[NB_MAXCH]; } g_bd;

static __forceinline unsigned bd_q(unsigned f) { return (f & 0x7FC00000u) == 0x7F800000u && (f & 0x003FFFFFu) ? f | 0x00400000u : f; }   // signalling NaN -> quiet
static __forceinline void bd_copy(unsigned char* d, const unsigned char* s)
{
#define W(o) (*(unsigned short*)(d + (o)) = *(const unsigned short*)(s + (o)))
#define F(o) (*(unsigned*)(d + (o)) = bd_q(*(const unsigned*)(s + (o))))
    W(0); for (unsigned o = 4; o <= 0x44; o += 4) F(o);
    W(0x48); F(0x4C); F(0x50); F(0x54); W(0x58); W(0x5A); W(0x5C); W(0x5E); W(0x60); W(0x62); F(0x64); W(0x68);
#undef W
#undef F
}
static void bd_hash(void* ctx, unsigned t)                              // task t: particles [t*n/T, (t+1)*n/T)
{
    unsigned a = (unsigned)((unsigned long long)g_bd.n * t / g_bd.nch), b = (unsigned)((unsigned long long)g_bd.n * (t + 1) / g_bd.nch);
    for (unsigned k = a; k < b; ++k) {
        unsigned char* p = g_bd.sp + k * 0x6C;
        unsigned short hv = (unsigned short)(*(unsigned short*)(p + 0x60) * 0x1EEF + *(unsigned short*)(p + 0x5E) * 0x65 + *(unsigned short*)(p + 0x5C));
        unsigned short bk = (unsigned short)(hv % g_bd.nb);
        *(unsigned short*)(p + 0x62) = bk; g_bd_bkt[k] = bk;
    }
}
static void bd_sort(void* ctx, unsigned t)                              // task t: buckets [bounds[t], bounds[t+1])
{
    const unsigned b0 = g_bd.bounds[t], b1 = g_bd.bounds[t + 1], n = g_bd.n; unsigned short* bk = g_bd.bk; unsigned char* cells = g_bd.cells;
    unsigned made = 0;
    for (unsigned k = 0; k < n; ++k) {
        unsigned b = g_bd_bkt[k]; if (b < b0 || b >= b1) continue;
        const unsigned char* p = g_bd.sp + k * 0x6C; unsigned short x = *(const unsigned short*)(p + 0x5C), y = *(const unsigned short*)(p + 0x5E), z = *(const unsigned short*)(p + 0x60);
        unsigned st = bk[2 * b + 1], cnt = bk[2 * b], q = 0;
        for (; q < cnt; ++q) { unsigned short* c = (unsigned short*)(cells + 10 * (st + q)); if (c[0] == x && c[1] == y && c[2] == z) { c[3]++; break; } }
        if (q == cnt) { unsigned short* c = (unsigned short*)(cells + 10 * (st + q)); c[0] = x; c[1] = y; c[2] = z; c[3] = 1; c[4] = 0; bk[2 * b] = (unsigned short)(cnt + 1); ++made; }
        g_bd_cell[k] = (unsigned short)(st + q);
    }
    for (unsigned b = b0; b < b1; ++b) {
        unsigned short run = bk[2 * b + 1];
        for (unsigned q = 0, cnt = bk[2 * b]; q < cnt; ++q) { unsigned short* c = (unsigned short*)(cells + 10 * (bk[2 * b + 1] + q)); c[4] = run; run = (unsigned short)(run + c[3]); c[3] = 0; }
    }
    for (unsigned k = 0; k < n; ++k) {
        unsigned b = g_bd_bkt[k]; if (b < b0 || b >= b1) continue;
        unsigned short* c = (unsigned short*)(cells + 10 * g_bd_cell[k]);
        bd_copy(g_bd.dp + (unsigned short)(c[4] + c[3]) * 0x6C, g_bd.sp + k * 0x6C); c[3]++;
    }
    g_bd.made[t] = made;
}
static void pool_run(void (*fn)(void*, unsigned), unsigned ntasks, int threads)
{
    Job j; memset(&j, 0, sizeof(j)); j.fn = fn; j.n = ntasks;
    { unsigned short cw; __asm { fnstcw cw } j.cw = cw; j.csr = _mm_getcsr(); }
    int helpers = threads - 1; ensure_pool(helpers); if (helpers > g_nw) helpers = g_nw;
    g_job = &j;
    for (int i = 0; i < helpers; ++i) SetEvent(g_w[i].go);
    run_chunks(&j, 0);
    HANDLE hs[NB_MAXW]; for (int i = 0; i < helpers; ++i) hs[i] = g_w[i].done;
    if (helpers) WaitForMultipleObjects((DWORD)helpers, hs, TRUE, INFINITE);
}
// threaded build; 0 when it is left to the original (small, odd sizes, unmasked x87 exceptions)
static int bd_parallel(void* hash, void* dst, void* src, float r)
{
    unsigned char* h = (unsigned char*)hash;
    unsigned short* bk = *(unsigned short**)(h + 4); unsigned nb = (unsigned)((*(unsigned char**)(h + 8) - (unsigned char*)bk) / 4);
    unsigned n = *(unsigned short*)((unsigned char*)src + 2);
    int threads = g_ctl->threads; if (threads > g_ncopies) threads = g_ncopies;
    unsigned short cw; __asm { fnstcw cw }
    if (nb == 0 || nb > 65535 || n < 1024 || threads < 2 || (cw & 0x3F) != 0x3F) return 0;
    { unsigned char* hp = h; __asm mov eax, hp __asm fld r __asm fstp dword ptr [eax] }   // hash+0 = radius, as the original stores it
    g_bd.h = h; g_bd.bk = bk; g_bd.cells = *(unsigned char**)(h + 0x18); g_bd.nb = nb; g_bd.n = n;
    g_bd.sp = *(unsigned char**)((unsigned char*)src + 4); g_bd.dp = *(unsigned char**)((unsigned char*)dst + 4);
    unsigned nch = (unsigned)threads; if (nch > NB_MAXCH) nch = NB_MAXCH; g_bd.nch = nch;
    pool_run(bd_hash, nch, threads);
    memset(g_bd_pc, 0, nb * sizeof(g_bd_pc[0]));
    for (unsigned k = 0; k < n; ++k) g_bd_pc[g_bd_bkt[k]]++;
    unsigned run = 0;
    for (unsigned b = 0; b < nb; ++b) { bk[2 * b] = 0; if (g_bd_pc[b]) { bk[2 * b + 1] = (unsigned short)run; run += g_bd_pc[b]; } else bk[2 * b + 1] = 0xFFFF; }
    *(unsigned short*)(h + 0x2C) = (unsigned short)run;
    unsigned k = 0; unsigned long long acc = 0; g_bd.bounds[0] = 0;          // bucket ranges with equal particle shares
    for (unsigned b = 0; b < nb && k + 1 < nch; ++b) { acc += g_bd_pc[b]; if (acc * nch >= (unsigned long long)(k + 1) * n) g_bd.bounds[++k] = b + 1; }
    g_bd.bounds[++k] = nb;
    pool_run(bd_sort, k, threads);
    unsigned made = 0; for (unsigned i = 0; i < k; ++i) made += g_bd.made[i];
    *(unsigned short*)(h + 0x2E) = (unsigned short)(made + (g_bd_break ? 1 : 0));   // PXPAR_BUILDBREAK: test of the check itself
    *(unsigned short*)((unsigned char*)dst + 2) = (unsigned short)n;
    return 1;
}

// verification: snapshot what the build writes, run the threaded build, keep its result, restore, run the original, compare
static unsigned char *g_bs_bk, *g_bs_cells, *g_bs_dst, *g_bs_r[3]; static unsigned short g_bs_62[65536]; static unsigned g_bs_cap;
static void __fastcall bd_hook(void* hash, void* edx, void* dst, void* src, float r)
{
    if (!g_ctl->enabled || (!g_bd_on && !g_bd_check) || InterlockedCompareExchange(&g_busy, 1, 0) != 0) { g_bd_orig(hash, NULL, dst, src, r); return; }
    if (g_bd_time) {                                                    // every other call original / threaded (the same result), timed
        LARGE_INTEGER a, b; int thr = (int)(g_bd_flip++ & 1); QueryPerformanceCounter(&a);
        int done = thr && bd_parallel(hash, dst, src, r); if (!done) g_bd_orig(hash, NULL, dst, src, r);
        QueryPerformanceCounter(&b);
        if ((done || !thr) && *(unsigned short*)((unsigned char*)src + 2) >= 1024) { g_bd_t[thr] += (double)(b.QuadPart - a.QuadPart) / g_bd_qpf; g_bd_tn[thr] += 1; }
        if (g_bd_tn[0] >= 500 && g_bd_tn[1] >= 500) {
            logf_("par/build: time: original %.1f us, threaded %.1f us per call (%.0f / %.0f calls of 1024+ particles, interleaved)", g_bd_t[0] / g_bd_tn[0], g_bd_t[1] / g_bd_tn[1], g_bd_tn[0], g_bd_tn[1]);
            g_bd_t[0] = g_bd_t[1] = g_bd_tn[0] = g_bd_tn[1] = 0;
        }
        InterlockedExchange(&g_busy, 0);
        return;
    }
    if (!g_bd_check) {
        if (bd_parallel(hash, dst, src, r)) ++g_bd_par; else { g_bd_orig(hash, NULL, dst, src, r); ++g_bd_ser; }
        DWORD now = GetTickCount();
        if (now - g_bd_log > 30000) { g_bd_log = now; logf_("par/build: %lu cell-hash builds threaded, %lu serial (small)", g_bd_par, g_bd_ser); }
        InterlockedExchange(&g_busy, 0);
        return;
    }
    unsigned char* h = (unsigned char*)hash;
    unsigned char* bk = *(unsigned char**)(h + 4); unsigned nb = (unsigned)((*(unsigned char**)(h + 8) - bk) / 4);
    unsigned char* cells = *(unsigned char**)(h + 0x18);
    unsigned n = *(unsigned short*)((unsigned char*)src + 2);
    unsigned char* sp = *(unsigned char**)((unsigned char*)src + 4); unsigned char* dp = *(unsigned char**)((unsigned char*)dst + 4);
    if (nb > 65535 || n < 1024) { g_bd_orig(hash, NULL, dst, src, r); ++g_bd_ser; InterlockedExchange(&g_busy, 0); return; }
    if (g_bs_cap < 65536) {
        g_bs_cap = 65536; g_bs_bk = (unsigned char*)malloc(65536 * 4); g_bs_cells = (unsigned char*)malloc(65536 * 10); g_bs_dst = (unsigned char*)malloc(65536 * 0x6C);
        g_bs_r[0] = (unsigned char*)malloc(65536 * 4); g_bs_r[1] = (unsigned char*)malloc(65536 * 10); g_bs_r[2] = (unsigned char*)malloc(65536 * 0x6C);
    }
    unsigned char hdr[0x30], hdr_r[0x30]; unsigned short dc = *(unsigned short*)((unsigned char*)dst + 2), dc_r;
    memcpy(hdr, h, 0x30); memcpy(g_bs_bk, bk, nb * 4); memcpy(g_bs_cells, cells, n * 10); memcpy(g_bs_dst, dp, n * 0x6C);
    for (unsigned k = 0; k < n; ++k) g_bs_62[k] = *(unsigned short*)(sp + k * 0x6C + 0x62);
    if (!bd_parallel(hash, dst, src, r)) { g_bd_orig(hash, NULL, dst, src, r); ++g_bd_ser; InterlockedExchange(&g_busy, 0); return; }
    memcpy(hdr_r, h, 0x30); memcpy(g_bs_r[0], bk, nb * 4); memcpy(g_bs_r[1], cells, n * 10); memcpy(g_bs_r[2], dp, n * 0x6C); dc_r = *(unsigned short*)((unsigned char*)dst + 2);
    memcpy(h, hdr, 0x30); memcpy(bk, g_bs_bk, nb * 4); memcpy(cells, g_bs_cells, n * 10); memcpy(dp, g_bs_dst, n * 0x6C); *(unsigned short*)((unsigned char*)dst + 2) = dc;
    unsigned bad62 = 0;
    for (unsigned k = 0; k < n; ++k) { unsigned short v = *(unsigned short*)(sp + k * 0x6C + 0x62); *(unsigned short*)(sp + k * 0x6C + 0x62) = g_bs_62[k]; g_bs_62[k] = v; }
    g_bd_orig(hash, NULL, dst, src, r);
    for (unsigned k = 0; k < n; ++k) bad62 += *(unsigned short*)(sp + k * 0x6C + 0x62) != g_bs_62[k];
    int same = !bad62 && !memcmp(hdr_r, h, 0x30) && !memcmp(g_bs_r[0], bk, nb * 4) && !memcmp(g_bs_r[1], cells, n * 10) && !memcmp(g_bs_r[2], dp, n * 0x6C)
               && dc_r == *(unsigned short*)((unsigned char*)dst + 2);
    ++g_bd_checked;
    if (!same && g_bd_bad++ < 5)
        logf_("par/build: MISMATCH (%u particles, %u buckets): header %d, buckets %d, cells %d, dst %d, bucket ids %u", n, nb, !!memcmp(hdr_r, h, 0x30),
              !!memcmp(g_bs_r[0], bk, nb * 4), !!memcmp(g_bs_r[1], cells, n * 10), !!memcmp(g_bs_r[2], dp, n * 0x6C), bad62);
    DWORD now = GetTickCount();
    if (now - g_bd_log > 5000) { g_bd_log = now; logf_("par/build: check: %lu builds compared, %lu mismatches, %lu too small", g_bd_checked, g_bd_bad, g_bd_ser); }
    InterlockedExchange(&g_busy, 0);
}
static void bd_install(unsigned char* base, const char* dir)
{
    static const unsigned char s_hash[] = { 0x66, 0x69, 0xC0, 0xEF, 0x1E, 0x66, 0x6B, 0xD2, 0x65 };   // imul ax,ax,1EEFh ; imul dx,dx,65h
    // 2.7.3.57 (at 0x209DD9): mov edx,1EEFh ; imul dx,[esi+60h] ; mov ax,[esi+5Eh] ; imul ax,ax,65h - the same z*1EEFh + y*65h (+ x)
    static const unsigned char s_hash57[] = { 0xBA, 0xEF, 0x1E, 0x00, 0x00, 0x66, 0x0F, 0xAF, 0x56, 0x60, 0x66, 0x8B, 0x46, 0x5E, 0x66, 0x6B, 0xC0, 0x65 };
    int hash_ok = par_273_fp() ? !memcmp(base + BD_FN + 0x29, s_hash57, sizeof(s_hash57)) : !memcmp(base + R273(0x2851C4), s_hash, sizeof(s_hash));
    int ok = call_to(base, BD_SITE, BD_FN) && call_to(base, R273(0x2851F4), R273(0x284C90)) && call_to(base, R273(0x2851FA), R273(0x284D50)) && call_to(base, R273(0x285207), R273(0x285020))
          && call_to(base, R273(0x285057), R273(0x284EF0)) && call_to(base, R273(0x285074), BD_COPY) && hash_ok
          && base[R273(0x28520F)] == 0xC2 && base[R273(0x28520F) + 1] == 0x0C && base[R273(0x263E2A)] == 0xC2 && base[R273(0x263E2A) + 1] == 0x04;
    if (!ok) { logf_("par/build: code signature mismatch - cell-hash build stays serial"); return; }
    char p[MAX_PATH * 2]; snprintf(p, sizeof(p), "%spar_buildcheck.txt", dir);
    g_bd_check = GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES || GetEnvironmentVariableA("PXPAR_BUILDCHECK", NULL, 0) > 0;
    g_bd_break = GetEnvironmentVariableA("PXPAR_BUILDBREAK", NULL, 0) > 0;
    g_bd_time = GetEnvironmentVariableA("PXPAR_BUILDTIME", NULL, 0) > 0;
    g_nt_on = GetEnvironmentVariableA("PXPAR_NBRTIME", NULL, 0) > 0; { LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_nt_qpf = (double)f.QuadPart / 1e6; }
    { LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_bd_qpf = (double)f.QuadPart / 1e6; }
    snprintf(p, sizeof(p), "%spar_nobuild.txt", dir);
    g_bd_on = GetFileAttributesA(p) == INVALID_FILE_ATTRIBUTES && GetEnvironmentVariableA("PXPAR_NOBUILD", NULL, 0) == 0;
    if (!g_bd_on && !g_bd_check) { logf_("par/build: par_nobuild.txt present - cell-hash build stays serial"); return; }
    g_bd_orig = (bd_fn)(base + BD_FN);
    DWORD old; unsigned char* site = base + BD_SITE;
    VirtualProtect(site, 5, PAGE_EXECUTE_READWRITE, &old);
    *(int*)(site + 1) = (int)((unsigned char*)bd_hook - (site + 5));
    VirtualProtect(site, 5, old, &old); FlushInstructionCache(GetCurrentProcess(), site, 5);
    logf_(g_bd_check ? "par/build: VERIFICATION mode: the original runs, the threaded cell-hash build is compared with it" : "par/build: cell-hash build threaded");
}

// ---- the reorder to packets 0x284990 (thiscall: ecx = cell hash; stack: dst list, src list; ret 8), called at 0x2640BB after the dynamics. A packet is a
// cell's coordinates shifted right by hash+30 (arithmetic, 16 bit); hash+34 is a 1024-entry open-addressing table {u16 idx, u16 x, y, z} of packets,
// looked up by 0x2847A0; per packet idx: A (hash+38, 8 bytes) {u16 particle start - set by the packet hash stage, u16 fill}, B (hash+3C, 8 bytes)
// {u16 count, u32 start}; hash+40 = the cells again (10 bytes), grouped by packet. In order:
//   1. for every table entry in use: A.fill = 0, B.count = 0;
//   2. every cell (buckets in order, the bucket's cells in order): B.count + 1 for its packet;
//   3. table entries in order: B.start = running cell count, B.count = 0;
//   4. every cell again in the same order: its particles copied (0x263D60) from src[cell start + k] to dst[A.start + A.fill + k], A.fill += count, and
//      the cell {x, y, z, count, start = its first dst slot} written to hash+40 at B.start + B.count, B.count + 1;
//   then dst count = src count.
// Step 4 writes only its packet's A / B, its packet's cell slots and dst range, and the packet's cells come in the same order on any thread that walks all
// cells in order and takes only its own packets. So: the lookups for all cells first (on the workers; read-only), then 1-3 as the original does them,
// then step 4 on workers that each own a set of packets (equal particle shares). Used only when the packets' dst ranges do not overlap, they fit in dst,
// and no packet idx is in the table twice; otherwise, and when a lookup finds nothing, the original runs.
#define RO_FN      R273(0x284990)
#define RO_SITE    R273(0x2640BB)
#define RO_LOOKUP  R273(0x2847A0)
typedef void (__fastcall *ro_fn)(void* hash, void* edx, void* dst, void* src);
typedef const unsigned short* (__fastcall *ro_look_fn)(void* hash, void* edx, const short* key);
static ro_fn g_ro_orig; static ro_look_fn g_ro_look; static int g_ro_on, g_ro_check, g_ro_break, g_ro_time;
static double g_ro_t[2], g_ro_tn[2], g_ro_qpf; static unsigned long g_ro_flip;   // PXPAR_REORDERTIME: alternate original / threaded, time both
static unsigned long g_ro_par, g_ro_ser, g_ro_checked, g_ro_bad; static DWORD g_ro_log;
static unsigned g_ro_cell[65536];                       // cell slots in the original's order
static unsigned short g_ro_pk[65536];                   // packet idx of each of them
static unsigned char g_ro_owner[65536]; static unsigned g_ro_pc[65536]; static unsigned char g_ro_seen[65536];
static struct { unsigned char* h; unsigned char *cells, *A, *B, *out, *sp, *dp; unsigned nc, nch, n; volatile LONG bad; } g_ro;

static void ro_look(void* ctx, unsigned t)                              // task t: cells [t*nc/T, (t+1)*nc/T)
{
    unsigned a = (unsigned)((unsigned long long)g_ro.nc * t / g_ro.nch), b = (unsigned)((unsigned long long)g_ro.nc * (t + 1) / g_ro.nch);
    unsigned char sh = *(unsigned char*)(g_ro.h + 0x30);
    for (unsigned i = a; i < b; ++i) {
        const short* c = (const short*)(g_ro.cells + 10 * g_ro_cell[i]);
        short key[3] = { (short)(c[0] >> sh), (short)(c[1] >> sh), (short)(c[2] >> sh) };
        const unsigned short* e = g_ro_look(g_ro.h, NULL, key);
        if (!e) { g_ro.bad = 1; return; }
        g_ro_pk[i] = e[0];
    }
}
static void ro_move(void* ctx, unsigned t)                              // task t: the cells of the packets it owns, in order
{
    const unsigned nc = g_ro.nc; unsigned char *cells = g_ro.cells, *A = g_ro.A, *B = g_ro.B, *out = g_ro.out, *sp = g_ro.sp, *dp = g_ro.dp;
    for (unsigned i = 0; i < nc; ++i) {
        unsigned idx = g_ro_pk[i]; if (g_ro_owner[idx] != t) continue;
        const unsigned short* c = (const unsigned short*)(cells + 10 * g_ro_cell[i]);
        unsigned short* a = (unsigned short*)(A + 8 * idx); unsigned char* bq = B + 8 * idx;
        unsigned short base = (unsigned short)(a[0] + a[1]), cnt = c[3];
        for (unsigned k = 0; k < cnt; ++k) bd_copy(dp + (unsigned short)(base + k) * 0x6C, sp + (unsigned short)(c[4] + k) * 0x6C);
        a[1] = (unsigned short)(a[1] + cnt);
        unsigned short* o = (unsigned short*)(out + 10 * (*(unsigned short*)bq + *(unsigned*)(bq + 4)));
        o[0] = c[0]; o[1] = c[1]; o[2] = c[2]; o[3] = cnt; o[4] = base;
        *(unsigned short*)bq = (unsigned short)(*(unsigned short*)bq + 1);
    }
}
// threaded reorder; 0 when it is left to the original (nothing has been written then)
static int ro_parallel(void* hash, void* dst, void* src)
{
    unsigned char* h = (unsigned char*)hash;
    unsigned short* bk = *(unsigned short**)(h + 4); unsigned nb = (unsigned)((*(unsigned char**)(h + 8) - (unsigned char*)bk) / 4);
    unsigned n = *(unsigned short*)((unsigned char*)src + 2);
    int threads = g_ctl->threads; if (threads > g_ncopies) threads = g_ncopies;
    unsigned short cw; __asm { fnstcw cw }
    if (nb == 0 || nb > 65535 || n < 1024 || threads < 2 || (cw & 0x3F) != 0x3F || *(unsigned char*)(h + 0x30) >= 16) return 0;   // shift >= 16: leave it to the original
    const unsigned short* tab = *(const unsigned short**)(h + 0x34);
    g_ro.h = h; g_ro.cells = *(unsigned char**)(h + 0x18); g_ro.A = *(unsigned char**)(h + 0x38); g_ro.B = *(unsigned char**)(h + 0x3C); g_ro.out = *(unsigned char**)(h + 0x40);
    g_ro.sp = *(unsigned char**)((unsigned char*)src + 4); g_ro.dp = *(unsigned char**)((unsigned char*)dst + 4); g_ro.n = n;
    unsigned nc = 0;                                                    // the cells in the original's order
    for (unsigned b = 0; b < nb; ++b) for (unsigned q = 0, cnt = bk[2 * b]; q < cnt; ++q) { if (nc >= 65536) return 0; g_ro_cell[nc++] = (unsigned)bk[2 * b + 1] + q; }
    if (nc < 64) return 0;
    g_ro.nc = nc; g_ro.nch = (unsigned)threads; g_ro.bad = 0;
    pool_run(ro_look, (unsigned)threads, threads);
    if (g_ro.bad) return 0;
    // packets: each idx once in the table, particles per packet, dst ranges disjoint and inside [0, n)
    memset(g_ro_seen, 0, sizeof(g_ro_seen));
    for (unsigned e = 0; e < 0x400; ++e) { unsigned idx = tab[4 * e]; if (idx == 0xFFFF) continue; if (g_ro_seen[idx]) return 0; g_ro_seen[idx] = 1; g_ro_pc[idx] = 0; }
    for (unsigned i = 0; i < nc; ++i) { unsigned idx = g_ro_pk[i]; if (!g_ro_seen[idx]) return 0; g_ro_pc[idx] += *(unsigned short*)(g_ro.cells + 10 * g_ro_cell[i] + 6); }
    { static unsigned st[0x400], en[0x400]; unsigned np = 0, tot = 0;
      for (unsigned e = 0; e < 0x400; ++e) { unsigned idx = tab[4 * e]; if (idx == 0xFFFF || !g_ro_pc[idx]) continue;
          unsigned s0 = *(unsigned short*)(g_ro.A + 8 * idx); st[np] = s0; en[np] = s0 + g_ro_pc[idx]; tot += g_ro_pc[idx]; if (en[np] > n) return 0; ++np; }
      for (unsigned i = 1; i < np; ++i) { unsigned s0 = st[i], e0 = en[i], j = i; while (j && st[j - 1] > s0) { st[j] = st[j - 1]; en[j] = en[j - 1]; --j; } st[j] = s0; en[j] = e0; }
      for (unsigned i = 1; i < np; ++i) if (st[i] < en[i - 1]) return 0;
      if (tot > n) return 0; }
    // 1-3 as the original
    for (unsigned e = 0; e < 0x400; ++e) { unsigned idx = tab[4 * e]; if (idx == 0xFFFF) continue; *(unsigned short*)(g_ro.A + 8 * idx + 2) = 0; *(unsigned short*)(g_ro.B + 8 * idx) = 0; }
    for (unsigned i = 0; i < nc; ++i) { unsigned short* c = (unsigned short*)(g_ro.B + 8 * g_ro_pk[i]); *c = (unsigned short)(*c + 1); }
    { unsigned short run = 0;
      for (unsigned e = 0; e < 0x400; ++e) { unsigned idx = tab[4 * e]; if (idx == 0xFFFF) continue; unsigned char* bq = g_ro.B + 8 * idx;
          *(unsigned*)(bq + 4) = run; run = (unsigned short)(run + *(unsigned short*)bq); *(unsigned short*)bq = 0; } }
    // owners: packets in table order, cut at equal particle shares
    { unsigned T = (unsigned)threads, acc = 0, k = 0;
      for (unsigned e = 0; e < 0x400; ++e) { unsigned idx = tab[4 * e]; if (idx == 0xFFFF) continue;
          g_ro_owner[idx] = (unsigned char)k; acc += g_ro_pc[idx]; if (k + 1 < T && (unsigned long long)acc * T >= (unsigned long long)(k + 1) * n) ++k; } }
    pool_run(ro_move, (unsigned)threads, threads);
    *(unsigned short*)((unsigned char*)dst + 2) = (unsigned short)(n + (g_ro_break ? 1 : 0));   // PXPAR_REORDERBREAK: test of the check itself
    return 1;
}

// verification: snapshot what the reorder writes, threaded, keep its result, restore, original, compare
static unsigned char *g_rs_A, *g_rs_B, *g_rs_out, *g_rs_dst, *g_rs_r[4];
static void __fastcall ro_hook(void* hash, void* edx, void* dst, void* src)
{
    if (!g_ctl->enabled || (!g_ro_on && !g_ro_check) || InterlockedCompareExchange(&g_busy, 1, 0) != 0) { g_ro_orig(hash, NULL, dst, src); return; }
    if (g_ro_time) {                                                    // every other call original / threaded (the same result), timed
        LARGE_INTEGER a, b; int thr = (int)(g_ro_flip++ & 1); QueryPerformanceCounter(&a);
        int done = thr && ro_parallel(hash, dst, src); if (!done) g_ro_orig(hash, NULL, dst, src);
        QueryPerformanceCounter(&b);
        if ((done || !thr) && *(unsigned short*)((unsigned char*)src + 2) >= 1024) { g_ro_t[thr] += (double)(b.QuadPart - a.QuadPart) / g_ro_qpf; g_ro_tn[thr] += 1; }
        if (g_ro_tn[0] >= 500 && g_ro_tn[1] >= 500) {
            logf_("par/reorder: time: original %.1f us, threaded %.1f us per call (%.0f / %.0f calls of 1024+ particles, interleaved)", g_ro_t[0] / g_ro_tn[0], g_ro_t[1] / g_ro_tn[1], g_ro_tn[0], g_ro_tn[1]);
            g_ro_t[0] = g_ro_t[1] = g_ro_tn[0] = g_ro_tn[1] = 0;
        }
        InterlockedExchange(&g_busy, 0);
        return;
    }
    if (!g_ro_check) {
        if (ro_parallel(hash, dst, src)) ++g_ro_par; else { g_ro_orig(hash, NULL, dst, src); ++g_ro_ser; }
        DWORD now = GetTickCount();
        if (now - g_ro_log > 30000) { g_ro_log = now; logf_("par/reorder: %lu reorders threaded, %lu serial (small)", g_ro_par, g_ro_ser); }
        InterlockedExchange(&g_busy, 0);
        return;
    }
    unsigned char* h = (unsigned char*)hash; const unsigned short* tab = *(const unsigned short**)(h + 0x34);
    unsigned n = *(unsigned short*)((unsigned char*)src + 2), maxidx = 0, cells = 0;
    unsigned short* bk = *(unsigned short**)(h + 4); unsigned nb = (unsigned)((*(unsigned char**)(h + 8) - (unsigned char*)bk) / 4);
    for (unsigned e = 0; e < 0x400; ++e) if (tab[4 * e] != 0xFFFF && tab[4 * e] + 1u > maxidx) maxidx = tab[4 * e] + 1u;
    for (unsigned b = 0; b < nb && nb <= 65535; ++b) cells += bk[2 * b];
    unsigned char *A = *(unsigned char**)(h + 0x38), *B = *(unsigned char**)(h + 0x3C), *out = *(unsigned char**)(h + 0x40), *dp = *(unsigned char**)((unsigned char*)dst + 4);
    if (!g_rs_A) { g_rs_A = (unsigned char*)malloc(65536 * 8); g_rs_B = (unsigned char*)malloc(65536 * 8); g_rs_out = (unsigned char*)malloc(65536 * 10); g_rs_dst = (unsigned char*)malloc(65536 * 0x6C);
                   g_rs_r[0] = (unsigned char*)malloc(65536 * 8); g_rs_r[1] = (unsigned char*)malloc(65536 * 8); g_rs_r[2] = (unsigned char*)malloc(65536 * 10); g_rs_r[3] = (unsigned char*)malloc(65536 * 0x6C); }
    if (nb > 65535 || cells > 65536 || !g_rs_r[3]) { g_ro_orig(hash, NULL, dst, src); ++g_ro_ser; InterlockedExchange(&g_busy, 0); return; }
    unsigned short dc = *(unsigned short*)((unsigned char*)dst + 2), dc_r;
    memcpy(g_rs_A, A, maxidx * 8); memcpy(g_rs_B, B, maxidx * 8); memcpy(g_rs_out, out, cells * 10); memcpy(g_rs_dst, dp, n * 0x6C);
    if (!ro_parallel(hash, dst, src)) { g_ro_orig(hash, NULL, dst, src); ++g_ro_ser; InterlockedExchange(&g_busy, 0); return; }
    memcpy(g_rs_r[0], A, maxidx * 8); memcpy(g_rs_r[1], B, maxidx * 8); memcpy(g_rs_r[2], out, cells * 10); memcpy(g_rs_r[3], dp, n * 0x6C); dc_r = *(unsigned short*)((unsigned char*)dst + 2);
    memcpy(A, g_rs_A, maxidx * 8); memcpy(B, g_rs_B, maxidx * 8); memcpy(out, g_rs_out, cells * 10); memcpy(dp, g_rs_dst, n * 0x6C); *(unsigned short*)((unsigned char*)dst + 2) = dc;
    g_ro_orig(hash, NULL, dst, src);
    int dA = !!memcmp(g_rs_r[0], A, maxidx * 8), dB = !!memcmp(g_rs_r[1], B, maxidx * 8), dO = !!memcmp(g_rs_r[2], out, cells * 10), dD = !!memcmp(g_rs_r[3], dp, n * 0x6C);
    int dC = dc_r != *(unsigned short*)((unsigned char*)dst + 2);
    ++g_ro_checked;
    if ((dA | dB | dO | dD | dC) && g_ro_bad++ < 5)
        logf_("par/reorder: MISMATCH (%u particles, %u cells): packet fills %d, packet cell lists %d, cells %d, particles %d, count %d", n, cells, dA, dB, dO, dD, dC);
    DWORD now = GetTickCount();
    if (now - g_ro_log > 5000) { g_ro_log = now; logf_("par/reorder: check: %lu reorders compared, %lu mismatches, %lu too small", g_ro_checked, g_ro_bad, g_ro_ser); }
    InterlockedExchange(&g_busy, 0);
}
static void ro_install(unsigned char* base, const char* dir)
{
    static const unsigned char s_tab[] = { 0xBE, 0x00, 0x04, 0x00, 0x00 };                     // mov esi,400h
    // 2.7.3.57: the first table loop counts in [ebp-10h] (mov dword ptr [ebp-10h],400h), the lookup masks with mov ecx,3FFh ; and ax,cx
    static const unsigned char s_tab57[] = { 0xC7, 0x45, 0xF0, 0x00, 0x04, 0x00, 0x00 }, s_mask57[] = { 0xB9, 0xFF, 0x03, 0x00, 0x00, 0x66, 0x23, 0xC1 };
    int tab_ok = par_273_fp()
        ? !memcmp(base + RO_FN + 0x0D, s_tab57, sizeof(s_tab57)) && !memcmp(base + RO_FN + 0x124, s_tab, 5) && !memcmp(base + RO_LOOKUP + 0x2D, s_mask57, sizeof(s_mask57))
        : !memcmp(base + R273(0x28499D), s_tab, 5) && !memcmp(base + R273(0x284ABC), s_tab, 5) && base[R273(0x2847CD)] == 0x66 && *(unsigned short*)(base + R273(0x2847CF)) == 0x3FF;   // and ax,3FFh
    int ok = call_to(base, RO_SITE, RO_FN) && call_to(base, R273(0x284A72), RO_LOOKUP) && call_to(base, R273(0x284B7A), RO_LOOKUP) && call_to(base, R273(0x284BCB), BD_COPY)
          && tab_ok && base[R273(0x284C82)] == 0xC2 && base[R273(0x284C82) + 1] == 0x08 && base[R273(0x284813)] == 0xC2 && base[R273(0x284813) + 1] == 0x04;
    if (!ok) { logf_("par/reorder: code signature mismatch - reorder stays serial"); return; }
    char p[MAX_PATH * 2]; snprintf(p, sizeof(p), "%spar_reordercheck.txt", dir);
    g_ro_check = GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES || GetEnvironmentVariableA("PXPAR_REORDERCHECK", NULL, 0) > 0;
    g_ro_break = GetEnvironmentVariableA("PXPAR_REORDERBREAK", NULL, 0) > 0;
    g_ro_time = GetEnvironmentVariableA("PXPAR_REORDERTIME", NULL, 0) > 0;
    { LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_ro_qpf = (double)f.QuadPart / 1e6; }
    snprintf(p, sizeof(p), "%spar_noreorder.txt", dir);
    g_ro_on = GetFileAttributesA(p) == INVALID_FILE_ATTRIBUTES && GetEnvironmentVariableA("PXPAR_NOREORDER", NULL, 0) == 0;
    if (!g_ro_on && !g_ro_check) { logf_("par/reorder: par_noreorder.txt present - reorder stays serial"); return; }
    g_ro_orig = (ro_fn)(base + RO_FN); g_ro_look = (ro_look_fn)(base + RO_LOOKUP);
    DWORD old; unsigned char* site = base + RO_SITE;
    VirtualProtect(site, 5, PAGE_EXECUTE_READWRITE, &old);
    *(int*)(site + 1) = (int)((unsigned char*)ro_hook - (site + 5));
    VirtualProtect(site, 5, old, &old); FlushInstructionCache(GetCurrentProcess(), site, 5);
    logf_(g_ro_check ? "par/reorder: VERIFICATION mode: the original runs, the threaded reorder is compared with it" : "par/reorder: reorder to packets threaded");
}

// ---- measurement for the dynamics port (PXPAR_DYNSTAT=1 or par_dynstat.txt): the cell DAG the SPH density / force pair loops would need.
// Task = one cell (its particles are a contiguous index range and a contiguous piece of the list); it touches its own cell and the cells of all its
// neighbours; it has to wait for the latest earlier task that touched any of those cells. Work = list entries. Logged as averages every 5 s.
static int g_dynstat;
#define DS_NG 4
static const unsigned g_ds_g[DS_NG] = { 1, 8, 32, 128 };
static struct { unsigned long calls, bad_order; double tasks, work, crit[DS_NG], par_sum[DS_NG], pmax; } g_ds;
static DWORD g_ds_log;
static void dyn_stat(void* hash, Out* out, void* parts)
{
    unsigned char* h = (unsigned char*)hash;
    unsigned short* buckets = *(unsigned short**)(h + 4); unsigned nb = (unsigned)((*(unsigned char**)(h + 8) - (unsigned char*)buckets) / 4);
    unsigned char* cells = *(unsigned char**)(h + 0x18);
    unsigned np = *(unsigned short*)((unsigned char*)parts + 2);
    if (!np || !out->count) return;
    static unsigned cell_of[65536], start_of[65536], cnt_of[65536]; static unsigned last[65536]; static double depth[65536];
    unsigned nt = 0, next = 0; int ordered = 1;
    for (unsigned b = 0; b < nb; ++b) {
        unsigned cnt = buckets[2 * b], first = buckets[2 * b + 1];
        for (unsigned k = 0; k < cnt; ++k) {
            unsigned char* c = cells + 10 * (first + k); unsigned pc = *(unsigned short*)(c + 6), pf = *(unsigned short*)(c + 8);
            if (!pc) continue;
            if (pf != next || nt >= 65536) ordered = 0;
            for (unsigned q = pf; q < pf + pc && q < 65536; ++q) cell_of[q] = nt;
            start_of[nt] = pf; cnt_of[nt] = pc; ++nt; next = pf + pc;
        }
    }
    if (!ordered || next != np) { ++g_ds.bad_order; return; }
    static unsigned list_at[65536];                                       // list position of each cell's first header word
    { const unsigned short* L = out->data; unsigned pos = 0, words = out->count / 2;
      for (unsigned t = 0; t < nt; ++t) { list_at[t] = pos; for (unsigned q = 0; q < cnt_of[t] && pos < words; ++q) pos += 1 + L[pos]; } }
    const unsigned short* L = out->data; unsigned words = out->count / 2; double total = 0;
    static unsigned touched[16384];
    ++g_ds.calls; g_ds.tasks += nt;
    for (int gi = 0; gi < DS_NG; ++gi) {
        unsigned G = g_ds_g[gi]; double crit = 0; total = 0;
        for (unsigned t = 0; t < nt; ++t) last[t] = 0xFFFFFFFFu;
        for (unsigned t0 = 0, task = 0; t0 < nt; t0 += G, ++task) {
            unsigned nto = 0; double w = 0, d = 0;
            for (unsigned t = t0; t < t0 + G && t < nt; ++t) {
                int seen = 0; for (unsigned z = 0; z < nto; ++z) if (touched[z] == t) { seen = 1; break; }
                if (!seen && nto < 16384) touched[nto++] = t;
                unsigned pos = list_at[t];
                for (unsigned q = 0; q < cnt_of[t] && pos < words; ++q) {
                    unsigned n = L[pos++];
                    for (unsigned e = 0; e < n && pos < words; ++e) {
                        unsigned j = L[pos++], cj = j < np ? cell_of[j] : t; w += 1;
                        seen = 0; for (unsigned z = 0; z < nto; ++z) if (touched[z] == cj) { seen = 1; break; }
                        if (!seen && nto < 16384) touched[nto++] = cj;
                    }
                }
            }
            for (unsigned z = 0; z < nto; ++z) { unsigned l = last[touched[z]]; if (l != 0xFFFFFFFFu && depth[l] > d) d = depth[l]; }
            depth[task] = d + w; if (depth[task] > crit) crit = depth[task];
            for (unsigned z = 0; z < nto; ++z) last[touched[z]] = task;
            total += w;
        }
        g_ds.crit[gi] += crit; g_ds.par_sum[gi] += crit > 0 ? total / crit : 0;
    }
    g_ds.work += total;
    DWORD now = GetTickCount();
    if (now - g_ds_log > 5000 && g_ds.calls) {
        g_ds_log = now;
        logf_("par/dynstat: %lu steps: avg %.0f cells, %.0f pair entries; parallelism by task size (cells per task): 1: %.1f, 8: %.1f, 32: %.1f, 128: %.1f; %lu steps not in cell order",
              g_ds.calls, g_ds.tasks / g_ds.calls, g_ds.work / g_ds.calls, g_ds.par_sum[0] / g_ds.calls, g_ds.par_sum[1] / g_ds.calls, g_ds.par_sum[2] / g_ds.calls, g_ds.par_sum[3] / g_ds.calls, g_ds.bad_order);
    }
}

// Mode 3 (par_273.c par_273_mode3): the search keeps only pairs closer than g_m3_nbr times the kernel radius. The cells and the 13 lookups are unchanged
// (they come from the cell hash, built with the full radius), so the list is the exact one with the farthest pairs left out. Those pairs carry little
// weight in the SPH kernels (density about 2%, pressure about 5%, viscosity about 19% at 0.8) but are about half of all pairs, so the search, the density
// pass and the force pass get cheaper. par_cryo3_nbr.txt (a number, 0.5..1) or PXPAR_CRYO3_NBR sets the factor; 1 turns it off.
extern int par_273_mode3(void);
extern void par_273_mode3_status(void);
static float g_m3_nbr = 0.8f;
int par_273_nbr_mode3_ok(void) { return g_orig != NULL && g_on; }

// Mode 3 without SPH (par_cryo3_npi.txt or PXPAR_CRYO3_NPI=1; off by default): the fluid steps as the core's own "no particle interaction" fluids do.
// The dynamics 0x286480 (thiscall: ecx = fluid parameters; particles, neighbour lists, flag; ret 0Ch) has two branches: flag 0 runs the density pass
// 0x286010 and the force pass 0x286100 and then the integration 0x286360; flag 1 sets every particle's forces (+24..+38) to 0 and runs the same
// integration. With the switch on, a Mode 3 step skips the neighbour search and calls the dynamics with flag 1: gravity, collisions, damping and
// the rest stay, pressure and viscosity go. Density (+1C) and pressure (+20) keep their last values. The cell hash and the reorder still run (the
// hash build copies the particles into the other buffer, which the next stages use). The skip is remembered per neighbour list (the search's output
// is the dynamics' list argument, [fluid+2Ch]), so a mode switch between the two calls can never send the density pass to a list that was not built.
// A file containing 2 (or PXPAR_CRYO3_NPI=2): every other step of each fluid (SPH on even steps, none on odd ones).
static int g_m3_npi;
typedef void (__fastcall *dyn_fn)(void* fl, void* edx, void* parts, void* lists, unsigned flag);
typedef void (__fastcall *integ_fn)(void* fl, void* edx, void* parts);
static dyn_fn g_dyn_orig;
#define NPI_N 16
static struct { Out* out; int skipped; unsigned steps; } g_npi[NPI_N];   // per neighbour list
static unsigned long g_npi_steps, g_sph_steps; static DWORD g_npi_log;
static int npi_slot(Out* out)
{
    for (int i = 0; i < NPI_N; ++i) if (g_npi[i].out == out) return i;
    for (int i = 0; i < NPI_N; ++i) if (!g_npi[i].out) { g_npi[i].out = out; return i; }
    return -1;
}
static void __fastcall dyn_hook(void* fl, void* edx, void* parts, void* lists, unsigned flag)
{
    if (!(flag & 0xFF)) for (int i = 0; i < NPI_N; ++i) if (g_npi[i].out == (Out*)lists) { if (g_npi[i].skipped) flag = 1; break; }
    if (flag & 0xFF) ++g_npi_steps; else ++g_sph_steps;
    DWORD now = GetTickCount();
    if (now - g_npi_log > 30000) { g_npi_log = now; logf_("par/nbr: Mode 3 without SPH: %lu fluid steps without SPH, %lu with", g_npi_steps, g_sph_steps); }
    if (!(flag & 0xFF)) { g_dyn_orig(fl, NULL, parts, lists, flag); return; }
    // the flag-1 branch, but through the call at 0x2864A6 (the threaded integration of par_273_dyn.c when it is in, else the original): the same zeros
    // (+0.0, as fldz / fst) and the same integration call
    unsigned short n = *(unsigned short*)((unsigned char*)parts + 2); unsigned char* d = *(unsigned char**)((unsigned char*)parts + 4);
    for (unsigned i = 0; i < n; ++i) memset(d + 0x6C * i + 0x24, 0, 0x18);
    const unsigned char* cs = g_base + R273(0x2864A6);
    ((integ_fn)(cs + 5 + *(const int*)(cs + 1)))(fl, NULL, parts);
}

static void __fastcall nb_hook_inner(void* hash, void* edx, Out* out, void* parts, float r);
// PXPAR_NBRTIME: per threaded search, the serial setup (bucket costs, chunk bounds), the parallel search and the serial merge into `out`, in us;
// logged every 5 s with the output size (a measurement: the search itself is unchanged)
static void __fastcall nb_hook(void* hash, void* edx, Out* out, void* parts, float r)
{
    par_273_mode3_status();
    if (g_dyn_orig) {
        int i = npi_slot(out);
        if (i >= 0) {
            int skip = !g_check && par_273_mode3() && (g_m3_npi != 2 || (g_npi[i].steps & 1));
            ++g_npi[i].steps; g_npi[i].skipped = skip;
            if (skip) return;
        }
    }
    if (!g_check && par_273_mode3() && g_m3_nbr < 1) r *= g_m3_nbr;
    nb_hook_inner(hash, edx, out, parts, r);
    if (g_dynstat) dyn_stat(hash, out, parts);
}

static void __fastcall nb_hook_inner(void* hash, void* edx, Out* out, void* parts, float r)
{
    if (!g_ctl->enabled || (!g_on && !g_check) || InterlockedCompareExchange(&g_busy, 1, 0) != 0) { g_orig(hash, NULL, out, parts, r); return; }
    if (!g_check) {                                                     // normal mode: the threaded result is the result
        LARGE_INTEGER t0, t2; if (g_nt_on) QueryPerformanceCounter(&t0);
        unsigned n = out->cap ? run_parallel(hash, parts, r) : 0;        // capacity 0: the original never grows it - leave that case to the original
        if (n && g_nt_on) QueryPerformanceCounter(&t2);
        if (n && nb_exact(n, out->cap)) { merge(out, n); ++g_par; }
        else { g_orig(hash, NULL, out, parts, r); if (n) ++g_grew; else ++g_skipped; }
        if (n && g_nt_on) {
            LARGE_INTEGER t3; QueryPerformanceCounter(&t3);
            double a = (g_nt_mid.QuadPart - t0.QuadPart) / g_nt_qpf, b = (t2.QuadPart - g_nt_mid.QuadPart) / g_nt_qpf, c = (t3.QuadPart - t2.QuadPart) / g_nt_qpf;
            g_nt_t[0] += a; g_nt_t[1] += b; g_nt_t[2] += c; g_nt_n += 1; g_nt_bytes += out->count; if (a + b + c > g_nt_max) g_nt_max = a + b + c;
            DWORD now2 = GetTickCount();
            if (now2 - g_nt_log > 5000) { g_nt_log = now2;
                logf_("par/nbr: time: %.0f calls, per call %.0f us = setup %.0f (serial) + search %.0f (%d threads) + merge %.0f (serial), longest %.0f us; output %.0f KB per call",
                      g_nt_n, (g_nt_t[0] + g_nt_t[1] + g_nt_t[2]) / g_nt_n, g_nt_t[0] / g_nt_n, g_nt_t[1] / g_nt_n, g_ctl->threads, g_nt_t[2] / g_nt_n, g_nt_max, g_nt_bytes / g_nt_n / 1024);
                g_nt_t[0] = g_nt_t[1] = g_nt_t[2] = g_nt_n = g_nt_bytes = g_nt_max = 0; }
        }
        DWORD now = GetTickCount();
        if (now - g_last_log > 30000) { g_last_log = now; logf_("par/nbr: %lu calls threaded, %lu serial (small or no capacity), %lu serial (a buffer grew)", g_par, g_skipped, g_grew); }
        InterlockedExchange(&g_busy, 0);
        return;
    }
    unsigned cap0 = out->cap;
    g_orig(hash, NULL, out, parts, r);                                  // the real result (verification mode)
    unsigned n = run_parallel(hash, parts, r);
    if (n && !nb_exact(n, cap0)) { ++g_grew; n = 0; }                   // normal mode leaves these to the original: nothing to compare
    else if (n) {
        unsigned total = 0; for (unsigned i = 0; i < n; ++i) total += g_chunk[i].count;
        int same = total == out->count;
        if (same) { unsigned pos = 0; for (unsigned i = 0; i < n && same; ++i) { same = !memcmp((unsigned char*)out->data + pos, g_chunk[i].data, g_chunk[i].count); pos += g_chunk[i].count; } }
        ++g_checked; if (!same) { if (g_mismatch++ < 5) logf_("par/nbr: MISMATCH: original %u bytes, threaded %u bytes in %u chunks", out->count, total, n); }
    } else if (!n) ++g_skipped;
    DWORD now = GetTickCount();
    if (now - g_last_log > 5000) { g_last_log = now; logf_("par/nbr: check: %lu calls compared, %lu mismatches, %lu too small, %lu with a buffer that grew", g_checked, g_mismatch, g_skipped, g_grew); }
    InterlockedExchange(&g_busy, 0);
}

void par_273_nbr_install(unsigned char* base, const char* dir)
{
    g_base = base;
    // 2.8.1 (Darkest of Days): the search itself is par_281_nbr.c's (installed first; its call site points there). Here only the cell-hash build before
    // it and the reorder after the dynamics, on this file's pool (no code copies are needed for those).
    const int b281 = par_273_build() == PAR_273_281;
    int ok = b281 || call_to(base, NB_SITE, NB_FN);
    for (int i = 0; ok && i < 13; ++i) ok = call_to(base, R273(g_calls_lookup[i]), NB_LOOKUP);
    for (int i = 0; ok && i < 3; ++i) ok = call_to(base, R273(g_calls_memcpy[i]), NB_MEMCPY);
    for (int i = 0; ok && i < 6; ++i) ok = base[R273(g_alloc_loads[i])] == 0x8B && base[R273(g_alloc_loads[i]) + 1] == 0x0D && *(unsigned*)(base + R273(g_alloc_loads[i]) + 2) == *(unsigned*)(base + R273(g_alloc_loads[0]) + 2);
    static const unsigned char s_start[] = { 0x89, 0x44, 0x24, 0x30, 0x0F, 0x84 }, s_end[] = { 0x8B, 0x51, 0x08, 0x2B, 0x51, 0x04, 0x83, 0xC0, 0x01, 0x89, 0x44, 0x24, 0x3C, 0x0F, 0xB7, 0xC0, 0xC1, 0xFA, 0x02, 0x3B, 0xC2, 0x0F, 0x85 };
    if (par_273_fp()) {   // the frame-pointer form of the same loop control: bucket index [ebp-28h], loop back to the body after push ebx/edi
        static const unsigned char s_start57[] = { 0x89, 0x45, 0xD8, 0xF7, 0xC2, 0xFC, 0xFF, 0xFF, 0xFF, 0x0F, 0x84 },
            s_end57[] = { 0x8B, 0x45, 0xD8, 0x8B, 0x51, 0x08, 0x2B, 0x51, 0x04, 0x40, 0x89, 0x45, 0xD8, 0x0F, 0xB7, 0xC0, 0xC1, 0xFA, 0x02, 0x3B, 0xC2, 0x0F, 0x85 };
        ok = ok && !memcmp(base + NB_START - 3, s_start57, sizeof(s_start57)) && NB_START + 12 + *(int*)(base + NB_START + 8) == NB_EXIT
                && !memcmp(base + NB_ENDCHK - 3, s_end57, sizeof(s_end57)) && NB_ENDCHK + 24 + *(int*)(base + NB_ENDCHK + 20) == NB_BODY + 2
                && base[NB_BODY] == 0x53 && base[NB_BODY + 1] == 0x57 && base[NB_SAR] == 0xC1 && base[NB_EXIT] == 0xDD
                && base[NB_END - 3] == 0xC2 && base[NB_END - 2] == 0x0C && base[NB_END - 1] == 0x00;
    } else
    ok = ok && !memcmp(base + NB_START, s_start, sizeof(s_start)) && NB_START + 10 + *(int*)(base + NB_START + 6) == NB_EXIT && !memcmp(base + NB_ENDCHK, s_end, sizeof(s_end))
            && base[NB_END - 3] == 0xC2 && base[NB_END - 2] == 0x0C && base[NB_END - 1] == 0x00;
    if (!ok) { logf_("par/nbr: code signature mismatch - neighbour search stays serial"); return; }
    if (b281) {
        g_ncopies = NB_MAXW;                                            // the pool's size limit; run_chunks only runs the copies for the search
        bd_install(base, dir); ro_install(base, dir);
        return;
    }
    char p[MAX_PATH * 2]; snprintf(p, sizeof(p), "%spar_nbrcheck.txt", dir);
    g_check = GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES || GetEnvironmentVariableA("PXPAR_NBRCHECK", NULL, 0) > 0;
    g_break = GetEnvironmentVariableA("PXPAR_NBRBREAK", NULL, 0) > 0;
    snprintf(p, sizeof(p), "%spar_dynstat.txt", dir);
    g_dynstat = GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES || GetEnvironmentVariableA("PXPAR_DYNSTAT", NULL, 0) > 0;
    { char e[16]; if (GetEnvironmentVariableA("PXPAR_NBRCHUNKS", e, sizeof(e)) > 0) g_force_chunks = (unsigned)atoi(e); }
    { char e[32] = ""; snprintf(p, sizeof(p), "%spar_cryo3_nbr.txt", dir); FILE* f = fopen(p, "r");
      if (f) { if (!fgets(e, sizeof(e), f)) e[0] = 0; fclose(f); } else GetEnvironmentVariableA("PXPAR_CRYO3_NBR", e, sizeof(e));
      if (e[0]) { float v = (float)atof(e); if (v >= 0.5f && v <= 1.0f) g_m3_nbr = v; }
      logf_("par/nbr: Mode 3 neighbour radius %.2f of the kernel radius%s", g_m3_nbr, g_m3_nbr >= 1 ? " (off)" : ""); }
    snprintf(p, sizeof(p), "%spar_nonbr.txt", dir);
    g_on = GetFileAttributesA(p) == INVALID_FILE_ATTRIBUTES && GetEnvironmentVariableA("PXPAR_NONBR", NULL, 0) == 0;
    if (!g_on && !g_check) { logf_("par/nbr: par_nonbr.txt present - neighbour search stays serial"); return; }
    for (g_ncopies = 0; g_ncopies < NB_MAXW; ++g_ncopies) if (!(g_copy[g_ncopies] = make_copy(&g_slot[g_ncopies]))) break;
    bd_install(base, dir);                                              // the cell-hash build before the search, on the same pool
    ro_install(base, dir);                                              // the reorder to packets after the dynamics, on the same pool
    g_orig = (nb_fn)(base + NB_FN);
    DWORD old; unsigned char* site = base + NB_SITE;
    VirtualProtect(site, 5, PAGE_EXECUTE_READWRITE, &old);
    *(int*)(site + 1) = (int)((unsigned char*)nb_hook - (site + 5));
    VirtualProtect(site, 5, old, &old); FlushInstructionCache(GetCurrentProcess(), site, 5);
    { char e[16] = ""; snprintf(p, sizeof(p), "%spar_cryo3_npi.txt", dir);
      if (GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES) { FILE* f = fopen(p, "r"); if (f) { if (!fgets(e, sizeof(e), f)) e[0] = 0; fclose(f); } g_m3_npi = atoi(e) == 2 ? 2 : 1; }
      else if (GetEnvironmentVariableA("PXPAR_CRYO3_NPI", e, sizeof(e)) > 0) g_m3_npi = atoi(e) == 2 ? 2 : atoi(e) ? 1 : 0;
      unsigned dsite = R273(0x26408E), dfn = R273(0x286480);
      // the call in 0x264070 and the start of the dynamics: cmp byte [esp+0Ch],0 / push ebx / push esi / mov esi,[esp+0Ch] / mov ebx,ecx / jne +21
      static const unsigned char dsig[] = { 0x80, 0x7C, 0x24, 0x0C, 0x00, 0x53, 0x56, 0x8B, 0x74, 0x24, 0x0C, 0x8B, 0xD9, 0x75, 0x21 };
      if (g_m3_npi && !par_273_fp() && call_to(base, dsite, dfn) && !memcmp(base + dfn, dsig, sizeof(dsig)) && base[R273(0x2864A6)] == 0xE8
          && call_to(base, R273(0x2864E5), R273(0x286360))) {
          g_dyn_orig = (dyn_fn)(base + dfn); unsigned char* ds = base + dsite;
          VirtualProtect(ds, 5, PAGE_EXECUTE_READWRITE, &old); *(int*)(ds + 1) = (int)((unsigned char*)dyn_hook - (ds + 5)); VirtualProtect(ds, 5, old, &old);
          FlushInstructionCache(GetCurrentProcess(), ds, 5);
      }
      logf_("par/nbr: Mode 3 without SPH: %s", !g_m3_npi ? "off" : !g_dyn_orig ? "wanted, but the dynamics call does not match - off" : g_m3_npi == 2 ? "every other step" : "on"); }
    if (g_check) logf_("par/nbr: VERIFICATION mode: the original runs, the threaded neighbour search is compared with it (%d code copies)", g_ncopies);
    else logf_("par/nbr: neighbour search threaded (%d code copies)", g_ncopies);
}
