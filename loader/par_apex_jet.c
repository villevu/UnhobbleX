// par_apex_jet.c - multi-threaded, vectorised JetFS field sampler of NVIDIA APEX 1.2.3 (The Bureau: XCOM Declassified, the Elerium reactor).
//
// APEX_BasicFSCHECKED_x86.dll (823,808 bytes).  Its CPU "jet" pushes particles along a flow with turbulence noise on top:
//   00F410  JetFSActorCPU::executeFieldSampler(desc), thiscall, ret 4; the only reference is its vtable slot at 056A68.  For each particle:
//             two evaluations of the jet shape (012640), blended by the distance from the jet's centre, plus the curl of a noise field
//   011850  one octave of 4D simplex noise (gradient and value) for one seed; scalar, pure
// At the reactor that took 85% of the APEX worker threads' time, one particle after the other on one thread at a time: 8-9 fps.
//
// 1. The curl needs three noise values per octave at the SAME point that differ only in the seed: the geometry is computed once for all three, and
//    four particles at a time, or eight with AVX2; the jet shape the same way.  Every float operation of the original is kept, in its order.
//
// The jets are called from APEX_FieldSamplerCHECKED_x86.dll (410,624 bytes), for 256 particles at a time, hundreds of times per frame:
//   00ECC0  FieldSamplerQueryCPU::TaskExecute::run, in its vtable at 050938; jumps to 009D30 with the query from task+18
//   009D30  thiscall, no arguments: for each block of query+F4 (256) of the query+7C particles: clear the two accumulators (query+90, query+C0),
//           add every sampler of two lists (query+A8 / AC, query+B4 / B8) through 008F70, combine.  A block reads the query's lists and its own
//           particles and writes its own part of the accumulators; only two scratch buffers of one block (query+F8, query+104) are shared
// 2. So the blocks run on a pool.  Each thread has a copy of the query object with its own scratch, moved to its block, and runs the original 009D30 on
//    it.  Only when every sampler of the query is a JetFS or an AttractorFS (006870 of BasicFS: reads its actor and the positions, writes its output,
//    nothing else; the reactor has one); other samplers have not been checked for calls from several threads.
// 3. The same pool also runs the two steps after the jets, moving the particles and preparing them for drawing: par_apex_particles.c.
// All of it gives the same results bit for bit (checked against the DLLs by apex_jet_test.c).
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <float.h>
#include <math.h>
#include <intrin.h>
#include <immintrin.h>
#include "par_ctl.h"
#include "par_cpu.h"
#include "par_apex_jet.h"

extern void logf_(const char* fmt, ...);
extern int par_core_file_matches(HMODULE core, unsigned bytes, unsigned expected_crc);

#define RVA_SAMPLER 0x00F410
#define RVA_SLOT    0x056A68
#define MAXH        31
#define RVA_JETVT   0x056A64                  // JetFSActorCPU's vtable for samplers; RVA_SLOT is its second entry
#define RVA_ATTRVT  0x054264                  // AttractorFSActorCPU's vtable for samplers
#define FS_RUN      0x00ECC0                  // APEX_FieldSampler
#define FS_SLOT     0x050938
#define FS_EXECUTE  0x009D30
#define QBYTES      0x114                     // the query object, as far as 009D30 and 008F70 read it
#define MAXBLOCK    1024

typedef void (__fastcall *sampler_fn)(void* self, void* edx, const JetDesc* d);            // __thiscall, which MSVC has in C++ only: __fastcall with edx unused is the same call
typedef unsigned (__fastcall *time_fn)(void* scene);

static sampler_fn g_orig;

// ---- the arithmetic (par_apex_jet_math.h), for four particles at a time on any processor and for eight on one with AVX2
typedef struct JetCall { const float* e; const unsigned char* pos; unsigned stride; float* out; float time; } JetCall;
#define K_PINCH 0.5f                          // constants of 012640
#define K_AXIS  9.99999975e-06f
#define K_LEN   0.0f

static __forceinline __m128i mul_lo(__m128i a, int k)                     // low 32 bits of a product, SSE2
{
    __m128i b = _mm_set1_epi32(k), e = _mm_mul_epu32(a, b), o = _mm_mul_epu32(_mm_srli_si128(a, 4), b);
    return _mm_unpacklo_epi32(_mm_shuffle_epi32(e, _MM_SHUFFLE(0, 0, 2, 0)), _mm_shuffle_epi32(o, _MM_SHUFFLE(0, 0, 2, 0)));
}
#define V_ZERO _mm_setzero_ps()
#define V_SET _mm_set1_ps
#define V_ADD _mm_add_ps
#define V_SUB _mm_sub_ps
#define V_MUL _mm_mul_ps
#define V_DIV _mm_div_ps
#define V_SQRT _mm_sqrt_ps
#define V_AND _mm_and_ps
#define V_LOAD _mm_load_ps
#define V_STORE _mm_store_ps
#define V_TRUNC _mm_cvttps_epi32
#define V_FROM_I _mm_cvtepi32_ps
#define V_OF_I _mm_castsi128_ps
#define V_ANY _mm_movemask_ps
#define I_OF_V _mm_castps_si128
#define I_SET _mm_set1_epi32
#define I_ADD _mm_add_epi32
#define I_SUB _mm_sub_epi32
#define I_AND _mm_and_si128
#define I_ANDNOT _mm_andnot_si128
#define I_OR _mm_or_si128
#define I_XOR _mm_xor_si128
#define I_EQ _mm_cmpeq_epi32
#define I_GT _mm_cmpgt_epi32
#define I_SRA _mm_srai_epi32
#define I_SRL _mm_srli_epi32
#define V_GT _mm_cmpgt_ps
#define V_GE _mm_cmpge_ps
#define V_NGE _mm_cmpnge_ps
#define V_SEL(m, a, b) _mm_or_ps(_mm_and_ps(m, a), _mm_andnot_ps(m, b))
#define V_DONE (void)0
#define I_MUL mul_lo
#define W 4
#define NAME(x) x##_sse2
#define TGT
#define VF __m128
#define VI __m128i
#include "par_apex_jet_math.h"
#undef V_ZERO
#undef V_SET
#undef V_ADD
#undef V_SUB
#undef V_MUL
#undef V_DIV
#undef V_SQRT
#undef V_AND
#undef V_LOAD
#undef V_STORE
#undef V_TRUNC
#undef V_FROM_I
#undef V_OF_I
#undef V_ANY
#undef I_OF_V
#undef I_SET
#undef I_ADD
#undef I_SUB
#undef I_AND
#undef I_ANDNOT
#undef I_OR
#undef I_XOR
#undef I_EQ
#undef I_GT
#undef I_SRA
#undef I_SRL
#undef V_GT
#undef V_GE
#undef V_NGE
#undef V_SEL
#undef V_DONE
#undef I_MUL

#define V_ZERO _mm256_setzero_ps()
#define V_SET _mm256_set1_ps
#define V_ADD _mm256_add_ps
#define V_SUB _mm256_sub_ps
#define V_MUL _mm256_mul_ps
#define V_DIV _mm256_div_ps
#define V_SQRT _mm256_sqrt_ps
#define V_AND _mm256_and_ps
#define V_LOAD _mm256_load_ps
#define V_STORE _mm256_store_ps
#define V_TRUNC _mm256_cvttps_epi32
#define V_FROM_I _mm256_cvtepi32_ps
#define V_OF_I _mm256_castsi256_ps
#define V_ANY _mm256_movemask_ps
#define I_OF_V _mm256_castps_si256
#define I_SET _mm256_set1_epi32
#define I_ADD _mm256_add_epi32
#define I_SUB _mm256_sub_epi32
#define I_AND _mm256_and_si256
#define I_ANDNOT _mm256_andnot_si256
#define I_OR _mm256_or_si256
#define I_XOR _mm256_xor_si256
#define I_EQ _mm256_cmpeq_epi32
#define I_GT _mm256_cmpgt_epi32
#define I_SRA _mm256_srai_epi32
#define I_SRL _mm256_srli_epi32
#define V_GT(a, b) _mm256_cmp_ps(a, b, _CMP_GT_OS)
#define V_GE(a, b) _mm256_cmp_ps(a, b, _CMP_GE_OS)
#define V_NGE(a, b) _mm256_cmp_ps(a, b, _CMP_NGE_US)
#define V_SEL(m, a, b) _mm256_blendv_ps(b, a, m)
#define V_DONE _mm256_zeroupper()
#define I_MUL(a, k) _mm256_mullo_epi32(a, _mm256_set1_epi32(k))
#define W 8
#define NAME(x) x##_avx2
#define TGT TARGET("avx2")
#define VF __m256
#define VI __m256i
#include "par_apex_jet_math.h"
#undef V_ZERO
#undef V_SET
#undef V_ADD
#undef V_SUB
#undef V_MUL
#undef V_DIV
#undef V_SQRT
#undef V_AND
#undef V_LOAD
#undef V_STORE
#undef V_TRUNC
#undef V_FROM_I
#undef V_OF_I
#undef V_ANY
#undef I_OF_V
#undef I_SET
#undef I_ADD
#undef I_SUB
#undef I_AND
#undef I_ANDNOT
#undef I_OR
#undef I_XOR
#undef I_EQ
#undef I_GT
#undef I_SRA
#undef I_SRL
#undef V_GT
#undef V_GE
#undef V_NGE
#undef V_SEL
#undef V_DONE
#undef I_MUL

static void (*run_range)(const JetCall* c, unsigned from, unsigned to) = run_range_sse2;
static int use_avx2(void)
{
    char v[4]; if (GetEnvironmentVariableA("PXPAR_JETSSE2", v, sizeof(v)) == 1 && v[0] == '1') return 0;                         // a test of the other version
    return have_avx2();
}

// ---- pool: the blocks of one query
typedef void (__fastcall *query_fn)(void* query);
static query_fn g_execute;
static unsigned char *g_jetvt, *g_attrvt;                                  // NULL until the jets are hooked
static void* volatile g_unknown;                                           // vtable of a sampler that kept a query on one thread, for the log
typedef struct Shadow { __declspec(align(16)) unsigned char q[(QBYTES + 15) & ~15]; float out[MAXBLOCK * 3 + 4], weight[MAXBLOCK + 4]; } Shadow;
static Shadow g_shadow[MAXH + 1];
static struct { apex_fn run; void* arg; unsigned count, block, csr; unsigned short cw; volatile LONG next, left, slot; double us[MAXH + 1]; } g_job;
static HANDLE g_go, g_done; static int g_helpers;
static volatile LONG g_busy;
static double g_us = 1;                                                    // timer ticks per microsecond
static volatile LONG g_unit_ps = 150000;                                   // running cost of one particle and sampler, picoseconds of one thread
static struct { volatile LONG calls, particles, us, par; } g_stat[2][2];   // [jets / queries][original / this file], since the last log line
static int g_check;
static volatile LONG g_chk_n, g_chk_bad;

double par_apex_now_us(void) { LARGE_INTEGER t; QueryPerformanceCounter(&t); return (double)t.QuadPart / g_us; }
#define QU(q, off) (*(unsigned*)((unsigned char*)(q) + (off)))

static void run_block(Shadow* s, const unsigned char* q, unsigned first, unsigned n)
{
    memcpy(s->q, q, QBYTES);
    QU(s->q, 0x7C) = n;
    QU(s->q, 0x88) += first * (QU(q, 0x84) & ~3u); QU(s->q, 0x8C) += first * (QU(q, 0x84) & ~3u);      // positions, velocities
    QU(s->q, 0x98) += first * (QU(q, 0x94) & ~3u);                                                     // masses
    QU(s->q, 0x90) += first * 16; QU(s->q, 0xC0) += first * 16;                                        // accumulators
    *(float**)(s->q + 0xF8) = s->out; *(float**)(s->q + 0x104) = s->weight;
    g_execute(s->q);
}
static void run_query_block(void* q, unsigned slot, unsigned first, unsigned n) { run_block(&g_shadow[slot], (const unsigned char*)q, first, n); }
static void run_job(void)
{
    LONG slot = _InterlockedExchangeAdd(&g_job.slot, 1); double t0 = par_apex_now_us();
    for (;;) {
        unsigned a = (unsigned)_InterlockedExchangeAdd(&g_job.next, (LONG)g_job.block);
        if (a >= g_job.count) { g_job.us[slot] = par_apex_now_us() - t0; return; }
        g_job.run(g_job.arg, (unsigned)slot, a, g_job.count - a < g_job.block ? g_job.count - a : g_job.block);
    }
}
static unsigned short get_cw(void) { unsigned short w; __asm { fnstcw w } return w; }
static void set_cw(unsigned short w) { __asm { fldcw w } }
static DWORD WINAPI helper_main(LPVOID unused)
{
    for (;;) {
        WaitForSingleObject(g_go, INFINITE);
        unsigned own = _mm_getcsr(); unsigned short cw = get_cw(); _mm_setcsr(g_job.csr); set_cw(g_job.cw);               // the caller's rounding, precision and denormal mode
        run_job();
        _mm_setcsr(own); set_cw(cw);
        if (_InterlockedDecrement(&g_job.left) == 0) SetEvent(g_done);
    }
}
static int ensure_helpers(int want)                                        // only under g_busy
{
    if (want > MAXH) want = MAXH;
    if (!g_go) { g_go = CreateSemaphoreA(NULL, 0, MAXH, NULL); g_done = CreateEventA(NULL, FALSE, FALSE, NULL); }
    if (!g_go || !g_done) return 0;
    while (g_helpers < want) {
        HANDLE t = CreateThread(NULL, 256 * 1024, helper_main, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
        if (!t) break;
        CloseHandle(t); ++g_helpers;
    }
    return g_helpers < want ? g_helpers : want;
}
int par_apex_pool_take(void) { return _InterlockedCompareExchange(&g_busy, 1, 0) == 0; }
void par_apex_pool_give(void) { _InterlockedExchange(&g_busy, 0); }
int par_apex_pool_helpers(double pred_us, unsigned count, unsigned block)  // how many threads besides the caller a job of this predicted length is worth; 0 = leave it alone
{
    int helpers = g_ctl->threads - 1, blocks = (int)((count + block - 1) / block), most = g_ctl->target_us > 0 ? (int)(pred_us / g_ctl->target_us) : helpers;
    if (helpers > blocks - 1) helpers = blocks - 1;
    if (helpers > most) helpers = most;
    return pred_us < g_ctl->min_us || helpers < 1 ? 0 : helpers;
}
int par_apex_pool_run(apex_fn run, void* arg, unsigned count, unsigned block, int helpers, double* work, double* longest)                            // adds to work, raises longest
{
    helpers = ensure_helpers(helpers);
    g_job.run = run; g_job.arg = arg; g_job.count = count; g_job.block = block; g_job.csr = _mm_getcsr(); g_job.cw = get_cw(); g_job.next = 0; g_job.slot = 0; g_job.left = helpers;
    if (helpers) ReleaseSemaphore(g_go, helpers, NULL);
    run_job();
    if (helpers) WaitForSingleObject(g_done, INFINITE);                    // every helper is out of the job before the next one may change it
    double top = 0;
    for (int i = 0; i < g_job.slot; ++i) { *work += g_job.us[i]; if (g_job.us[i] > top) top = g_job.us[i]; }
    *longest += top;
    return helpers;
}
static int known_samplers(const unsigned char* q)                          // number of active samplers, -1 if one of them is neither a jet nor an attractor
{
    int n = 0;
    for (int l = 0; l < 2; ++l) {
        unsigned char** list = *(unsigned char***)(q + (l ? 0xB4 : 0xA8));
        for (unsigned i = 0; i < QU(q, l ? 0xB8 : 0xAC); ++i) {
            unsigned char** w = *(unsigned char***)(list[i] + 0x18);
            for (unsigned k = 0; k < QU(list[i], 0x1C); ++k) {
                if (!w[k][0x99]) continue;                                 // switched off: 008F70 passes over it
                unsigned char* vt = **(unsigned char***)(w[k] + 0x14);
                if (vt != g_jetvt && vt != g_attrvt) { g_unknown = vt; return -1; }
                ++n;
            }
        }
    }
    return n;
}
static int run_query(unsigned char* q, int on, double t0)                  // 1 = ran on the pool (and is in the panel's statistics)
{
    unsigned n = QU(q, 0x7C), block = QU(q, 0xF4);
    int jets, helpers;
    if (!on || !g_jetvt || g_ctl->threads < 2 || !block || block > MAXBLOCK || n <= block || (jets = known_samplers(q)) < 1) { g_execute(q); return 0; }
    double pred = (double)n * jets * g_unit_ps * 1e-6, work = 0, longest = 0;
    if (!(helpers = par_apex_pool_helpers(pred, n, block)) || !par_apex_pool_take()) {
        g_execute(q);
        g_unit_ps = (LONG)(g_unit_ps * 0.9 + 0.1 * (par_apex_now_us() - t0) * 1e6 / ((double)n * jets)) + 1;
        return 0;
    }
    helpers = par_apex_pool_run(run_query_block, q, n, block, helpers, &work, &longest);
    double wall = par_apex_now_us() - t0;
    g_unit_ps = (LONG)(g_unit_ps * 0.9 + 0.1 * work * 1e6 / ((double)n * jets)) + 1;                                  // decides how many threads the next one gets
    par_ctl_push(PC_FLAG_PAR, wall / 1000.0);
    par_ctl_last_parallel_kind(2, (unsigned)jets, n, (n + block - 1) / block, (unsigned)helpers, wall / 1000.0, work / 1000.0, longest / 1000.0, pred / 1000.0, helpers + 1);
    par_apex_pool_give();
    return 1;
}

// ---- hooks
static void count_call(int what, int on, size_t n, double us, int par)
{
    _InterlockedIncrement(&g_stat[what][on].calls); _InterlockedExchangeAdd(&g_stat[what][on].particles, (LONG)n);
    _InterlockedExchangeAdd(&g_stat[what][on].us, (LONG)us); _InterlockedExchangeAdd(&g_stat[what][on].par, par);
}
static void differ(const void* a, const void* b, size_t words)
{
    LONG bad = 0; for (size_t i = 0; i < words; ++i) bad += ((const int*)a)[i] != ((const int*)b)[i];
    _InterlockedExchangeAdd(&g_chk_n, (LONG)words); if (bad) _InterlockedExchangeAdd(&g_chk_bad, bad);
}

static void __fastcall hook_sampler(unsigned char* self, void* edx, const JetDesc* d)
{
    const float* e = (const float*)(self + 0xE8); size_t n = d->count;
    const unsigned char *o0 = (const unsigned char*)d->out, *o1 = o0 + n * 12, *p0 = d->pos, *p1 = p0 + n * d->stride + 12;
    int on = g_ctl->enabled && n && (o1 <= p0 || p1 <= o0);                // (output over the positions: the order would matter)
    double t0 = par_apex_now_us();
    if (!on) g_orig(self, NULL, d);
    else {
        void* scene = *(void**)(*(unsigned char**)(self + 4) + 0x40);
        JetCall c = { e, d->pos, d->stride, d->out, (float)((time_fn)(*(void***)scene)[0xAC / 4])(scene) };
        run_range(&c, 0, d->count);
    }
    count_call(0, on, n, par_apex_now_us() - t0, 0);
    if (on && g_check) {                                                   // PXPAR_JETCHECK=1: the original again, into its own buffer
        JetDesc r = *d; r.out = (float*)HeapAlloc(GetProcessHeap(), 0, n * 12);
        if (r.out) { g_orig(self, NULL, &r); differ(r.out, d->out, n * 3); HeapFree(GetProcessHeap(), 0, r.out); }
    }
}

static void __fastcall hook_run(unsigned char* task)
{
    unsigned char* q = *(unsigned char**)(task + 0x18); unsigned n = QU(q, 0x7C);
    double t0 = par_apex_now_us(); int on = g_ctl->enabled != 0, par = run_query(q, on, t0); double us = par_apex_now_us() - t0;
    if (n && !par) par_ctl_push(on ? PC_FLAG_SMALL : PC_FLAG_OFF, us / 1000.0);
    count_call(1, on, n, us, par);
    if (par && g_check) {                                                  // the same query on this thread alone, into its own accumulators
        unsigned char c[QBYTES], *m = (unsigned char*)HeapAlloc(GetProcessHeap(), 0, n * 32);
        if (m) {
            memcpy(c, q, QBYTES); *(unsigned char**)(c + 0x90) = m; *(unsigned char**)(c + 0xC0) = m + n * 16;
            g_execute(c); differ(m, *(void**)(q + 0x90), n * 4); differ(m + n * 16, *(void**)(q + 0xC0), n * 4);
            HeapFree(GetProcessHeap(), 0, m);
        }
    }
}

int par_apex_swap_slot(void** slot, void* from, void* to)
{
    DWORD old;
    if (*slot != from || !VirtualProtect(slot, 4, PAGE_READWRITE, &old)) return 0;
    InterlockedExchangePointer(slot, to);                                  // an aligned pointer: a call in flight sees the old or the new one
    VirtualProtect(slot, 4, old, &old);
    return 1;
}

// From the loader's own timer thread, ten times a second: APEX loads its modules some time after the PhysX core.
void par_apex_jet_poll(void)
{
    static int jets, queries; static DWORD last;                           // 0 not loaded yet, 1 hooked, 2 left alone
    HMODULE m;
    if (g_us == 1) { LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_us = (double)f.QuadPart / 1e6; }
    par_apex_particles_poll();
    if (!jets && (m = GetModuleHandleA("APEX_BasicFSCHECKED_x86.dll")) != NULL) {
        unsigned char* base = (unsigned char*)m; char v[8];
        g_check = GetEnvironmentVariableA("PXPAR_JETCHECK", v, sizeof(v)) == 1 && v[0] == '1';
        g_orig = (sampler_fn)(base + RVA_SAMPLER); if (use_avx2()) run_range = run_range_avx2; last = GetTickCount(); jets = 2;
        if (!par_core_file_matches(m, 823808, 0x82F82DF4u)) logf_("par/apex: APEX_BasicFS is not the 1.2.3 build this loader knows - jets stay original");
        else if (!par_apex_swap_slot((void**)(base + RVA_SLOT), base + RVA_SAMPLER, (void*)hook_sampler)) logf_("par/apex: the JetFS vtable could not be changed - jets stay original");
        else { jets = 1; g_attrvt = base + RVA_ATTRVT; g_jetvt = base + RVA_JETVT; logf_("par/apex: jet field sampler hooked (APEX 1.2.3 BasicFS+%X, %s)%s", RVA_SAMPLER, run_range == run_range_avx2 ? "AVX2" : "SSE2", g_check ? ", CHECK MODE: the original runs too" : ""); }
    }
    if (jets == 1 && !queries && (m = GetModuleHandleA("APEX_FieldSamplerCHECKED_x86.dll")) != NULL) {
        unsigned char* base = (unsigned char*)m; queries = 2; g_execute = (query_fn)(base + FS_EXECUTE);
        if (!par_core_file_matches(m, 410624, 0xDA8FD0D5u)) logf_("par/apex: APEX_FieldSampler is not the 1.2.3 build this loader knows - its queries stay on one thread");
        else if (!par_apex_swap_slot((void**)(base + FS_SLOT), base + FS_RUN, (void*)hook_run)) logf_("par/apex: the query task's vtable could not be changed - queries stay on one thread");
        else { queries = 1; logf_("par/apex: field sampler queries hooked (APEX 1.2.3 FieldSampler+%X), blocks of particles run on the pool", FS_RUN); }
    }
    if (g_unknown) {
        static void* said; void* vt = g_unknown; HMODULE o = NULL; char path[MAX_PATH] = "?";
        if (vt != said && GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)vt, &o)) {
            GetModuleFileNameA(o, path, sizeof(path)); char* n = strrchr(path, '\\');
            logf_("par/apex: a query stays on one thread: sampler with vtable %s+%X is not one this loader knows", n ? n + 1 : path, (unsigned)((char*)vt - (char*)o));
        }
        said = vt; g_unknown = NULL;
    }
    if (jets != 1 || GetTickCount() - last < 10000) return;
    last = GetTickCount();
    for (int w = 0; w < 2; ++w) for (int i = 0; i < 2; ++i) {
        LONG calls = InterlockedExchange(&g_stat[w][i].calls, 0), n = InterlockedExchange(&g_stat[w][i].particles, 0), us = InterlockedExchange(&g_stat[w][i].us, 0), par = InterlockedExchange(&g_stat[w][i].par, 0);
        if (!calls) continue;
        if (w) logf_("par/apex: queries, %s: %ld calls (%ld on the pool), %ld particles, %.2f ms of the caller's time", i ? "UnhobbleX" : "Original", calls, par, n, us / 1e3);
        else logf_("par/apex: jets, %s: %ld calls, %ld particles, %.2f ms of all threads, %.0f ns per particle", i ? "UnhobbleX" : "Original", calls, n, us / 1e3, n ? us * 1e3 / n : 0.0);
    }
    if (g_check && g_chk_n) logf_("par/apex: check: %ld of %ld values differ", g_chk_bad, g_chk_n);
}
