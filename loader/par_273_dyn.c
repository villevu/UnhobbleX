// par_273_dyn.c - the SPH density pass of the installed PhysX 2.7.3 core (Cryostasis) on several threads, with the original's exact result.
//
// 0x286010 (thiscall: ecx = fluid parameters; stack: particles {+2 u16 count, +4 data, 0x6C stride}, neighbour lists {+8 u16* data}; ret 8; ecx is
// preserved, the caller 0x286480 relies on it for the force pass that follows) is
//     c0 = [fl+5C] * [fl+44]                                   (x87, kept on the stack)
//     for every particle: dens(+1C) = 0
//     for every particle p, in index order, for every entry j of p's list (count word, then indices):
//         r2 = (dx*dx + dy*dy) + dz*dz  (d = pos p - pos j);  a = [fl+58] - r2 * [fl+64];  w = (a * (a * a)) * c0
//         dens p = float(dens p + w);  dens j = float(w + dens j)
//     for every particle: dens = float(s + dens), s = ([fl+58]^2 * c0) * [fl+58]
// Every w depends only on positions, which the pass does not write. So:
//   1. (parallel, by particle ranges) every entry's w is computed by the original's instruction sequence and stored as a double, and the entries are
//      counted per neighbour;
//   2. (parallel) a transposed index: for every particle the entries in which it is the neighbour, in entry order (per-range counts, prefix, fill);
//   3. (parallel, by particle ranges) every particle adds its values in the original order - the entries in which it is the neighbour of an earlier
//      particle, its own entries (an entry naming itself right after its own add), then those of later particles - and then the self term.
// Every addition is the original's operation on the same two values (commutative per operation). The sums are done in SSE double instead of x87: with
// the x87 precision at 24 or 53 bits every w and the self term fit a double exactly (checked for every value when it is stored; any inexact one sends the
// call to the original), and a double sum of a float and such a value, rounded to float, is the x87 sum (precision 24 / 53) rounded to float - so the
// result is the same bit for bit. Requires round to nearest on both units and no flush-to-zero / denormals-are-zero; otherwise, and with 64-bit x87
// precision, the original runs. Cryostasis runs with x87 027F and MXCSR 1F80. Workers use the caller's control word and MXCSR.
//
// On by default with the hook (an empty par_nodyn.txt or PXPAR_NODYN=1 keeps it serial). Verification: with an empty par_dyncheck.txt (or PXPAR_DYNCHECK=1)
// the original produces the real result, the threaded densities are computed into a separate array and compared bit for bit, and the counts are logged
// every few seconds (PXPAR_DYNBREAK leaves out the self term of one particle, to test the check). PXPAR_DYNCHECK=2 checks only the force pass, with the
// density pass threaded (so the force pass's first loop, done inside the density pass, is checked too).
//
// Scheduling (2026-10-19): the per-particle phases (density sums, force) run in about 4 chunks per thread sized by their real cost (own entries + entries
// naming the particle), the index phases in 1 per thread (each clears and scans a count row as long as the particle list); threads take chunks as they finish. Within a dynamics call the workers spin between phases
// instead of sleeping on an event, and go back to sleep after the force pass. The force pass's first loop (zero forces, pressure) runs per particle right
// after its density is stored, with the same instructions. None of this changes what is computed or in which order for any particle.
// The caller waits until the tasks of a phase are done, not until every worker has reported: a worker without a task may still be asleep, or have no CPU to
// run on (take_task). cryo_water_test.c compares the passes with the original DLL and tests the hand-over of the tasks.
#include <windows.h>
#include <intrin.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xmmintrin.h>
#include "par_ctl.h"
#include "par_273.h"

extern void logf_(const char* fmt, ...);

#define DY_FN     R273(0x286010)
#define DY_LEN    0xE1                     // to after `ret 8`
#define DY_SITE   R273(0x286496)           // call 0x286010 in the dynamics 0x286480
#define DY_MAXW   32
#define DY_MAXCH  64                       // index chunks (1 per thread)
#define DY_MAXF   128                      // per-particle chunks (4 per thread)
#define DY_SPIN   1000000ull               // TSC ticks (~0.3 ms) a worker spins for the next phase before it sleeps
#define DY_STRIDE 0x6C
#define WSZ       8                        // one double per entry

typedef struct Nbr { unsigned count, cap; unsigned short* data; } Nbr;               // the neighbour search's output (count / capacity in bytes)
typedef struct Parts { unsigned short pad, n; unsigned char* data; } Parts;
typedef void (__fastcall *dens_fn)(void* fl, void* edx, Parts* parts, Nbr* nbr);

static dens_fn g_orig;
static int g_on, g_check, g_break, g_time;            // g_time (PXPAR_DYNTIME): 1 = time the threaded pass, 2 = time the original,
                                                       // 3 = original and threaded on alternating dynamics steps (density + force), both timed
static int g_alt_thr; static unsigned long g_alt_flip; static double g_alt_d, g_alt_t[2], g_alt_n[2];
static double g_qpf, g_t_ph[7], g_t_calls, g_t_entries; static LARGE_INTEGER g_t0;
static int g_itime, g_ihooked;                                         // PXPAR_INTEGTIME; the integration pass is hooked (see di_hook)
static void tmark(int i) { if (g_time) { LARGE_INTEGER t; QueryPerformanceCounter(&t); g_t_ph[i] += (double)(t.QuadPart - g_t0.QuadPart) / g_qpf; g_t0 = t; } }
static volatile LONG g_busy;
static unsigned long g_par, g_ser, g_checked, g_mismatch, g_last_n; static DWORD g_last_log;

// ---- per call state (only the thread that holds g_busy and the workers it wakes touch it)
static const unsigned char* g_fl; static unsigned char* g_pdata; static const unsigned short* g_list;
static unsigned g_n, g_e, g_k, g_cap_e;
static unsigned* g_lo;                     // [n+1] word offset of particle p's count word (= its entries before it + p)
static unsigned* g_hist;                   // [k][n] per chunk: entries naming q as neighbour, then the fill positions
static unsigned* g_ts;                     // [n+1] start of q's transposed list
static unsigned* g_t;                      // [e] the transposed lists: entry numbers
static unsigned char* g_w;                 // [e] w per entry, as a double (exact: checked when stored)
static unsigned g_pb[DY_MAXCH + 1];        // chunk c = particles [pb[c], pb[c+1])
static unsigned g_rsum[DY_MAXCH];
static unsigned g_fb[DY_MAXF + 1], g_m;    // per-particle chunk c = particles [fb[c], fb[c+1]), cost-balanced
static int g_fused;                        // the force pass's first loop was done in the density pass for the current lists
static unsigned char g_c0[10]; static double g_sd;
static unsigned char* g_out; static unsigned g_out_stride;   // where the densities go (the particles, or the check array)
static float* g_dcheck;
static unsigned short* g_tp; static unsigned g_cap_tp;                 // [e] owner (particle i) of each entry of the transposed lists
static struct { const void* list; unsigned count; const void* pdata; unsigned n; } g_key; // the lists the index was last built for (the force pass uses it)
static volatile LONG g_bad;
static int g_57;                           // the 2.7.3.57 core (par_273.h): some x87 operations in another order, replayed in that order

// w for every entry of one particle: the original's instructions, with c0 one below on the x87 stack as in the original; w stored as 80 bits
static void w_row(const unsigned char* pp, const unsigned short* idx, unsigned cnt, unsigned char* w)
{
    const unsigned char* fl = g_fl; const unsigned char* data = g_pdata; const unsigned char* c0 = g_c0; int bad = 0;
    __asm {
        mov     esi, idx
        mov     edi, w
        mov     ecx, fl
        mov     edx, pp
        mov     ebx, cnt
        mov     eax, c0
        fld     tbyte ptr [eax]
    next:
        test    ebx, ebx
        jz      done
        movzx   eax, word ptr [esi]
        imul    eax, eax, 6Ch
        add     eax, data
        add     esi, 2
        fld     dword ptr [edx+4]
        fsub    dword ptr [eax+4]
        fld     dword ptr [edx+8]
        fsub    dword ptr [eax+8]
        fld     dword ptr [edx+0Ch]
        fsub    dword ptr [eax+0Ch]
        fld     st(1)
        fmulp   st(2), st
        fld     st(2)
        fmulp   st(3), st
        fxch    st(1)
        faddp   st(2), st
        fmul    st(0), st(0)
        faddp   st(1), st
        fmul    dword ptr [ecx+64h]
        fsubr   dword ptr [ecx+58h]
        fld     st(0)
        fmul    st, st(1)
        fmulp   st(1), st
        fmul    st, st(1)
        fst     qword ptr [edi]
        fld     qword ptr [edi]
        fucomip st, st(1)
        fstp    st(0)
        jp      inexact
        je      stored
    inexact:
        mov     bad, 1
    stored:
        add     edi, WSZ
        sub     ebx, 1
        jmp     next
    done:
        fstp    st(0)
    }
    if (bad) g_bad = 1;
}

// 2.7.3.57: w = a * ((a * c0) * a), the recompiled core's order (2.7.3.50: (a * (a * a)) * c0); with c0 one below on the x87 stack as in the original; w stored as 80 bits
static void w_row57(const unsigned char* pp, const unsigned short* idx, unsigned cnt, unsigned char* w)
{
    const unsigned char* fl = g_fl; const unsigned char* data = g_pdata; const unsigned char* c0 = g_c0; int bad = 0;
    __asm {
        mov     esi, idx
        mov     edi, w
        mov     ecx, fl
        mov     edx, pp
        mov     ebx, cnt
        mov     eax, c0
        fld     tbyte ptr [eax]
    next:
        test    ebx, ebx
        jz      done
        movzx   eax, word ptr [esi]
        imul    eax, eax, 6Ch
        add     eax, data
        add     esi, 2
        fld     dword ptr [edx+4]
        fsub    dword ptr [eax+4]
        fld     dword ptr [edx+8]
        fsub    dword ptr [eax+8]
        fld     dword ptr [edx+0Ch]
        fsub    dword ptr [eax+0Ch]
        fld     st(1)
        fmulp   st(2), st
        fld     st(2)
        fmulp   st(3), st
        fxch    st(1)
        faddp   st(2), st
        fmul    st(0), st(0)
        faddp   st(1), st
        fmul    dword ptr [ecx+64h]
        fsubr   dword ptr [ecx+58h]
        fld     st(0)
        fmul    st, st(2)
        fmul    st, st(1)
        fmulp   st(1), st
        fst     qword ptr [edi]
        fld     qword ptr [edi]
        fucomip st, st(1)
        fstp    st(0)
        jp      inexact
        je      stored
    inexact:
        mov     bad, 1
    stored:
        add     edi, WSZ
        sub     ebx, 1
        jmp     next
    done:
        fstp    st(0)
    }
    if (bad) g_bad = 1;
}

// ---- the phases; each runs for chunk c on whichever thread takes it
static void ph_weights(unsigned c)                                     // w of every entry, and per-chunk neighbour counts
{
    unsigned* h = g_hist + (size_t)c * g_n; memset(h, 0, g_n * sizeof(unsigned));
    for (unsigned p = g_pb[c]; p < g_pb[c + 1]; ++p) {
        const unsigned short* L = g_list + g_lo[p]; unsigned cnt = L[0];
        for (unsigned k = 1; k <= cnt; ++k) { unsigned j = L[k]; if (j >= g_n) { g_bad = 1; return; } ++h[j]; }
        if (cnt) (g_57 ? w_row57 : w_row)(g_pdata + (size_t)p * DY_STRIDE, L + 1, cnt, g_w + (size_t)(g_lo[p] - p) * WSZ);
    }
}
static void ph_sums(unsigned c)                                        // entries naming a particle of this range
{
    unsigned s = 0;
    for (unsigned q = g_pb[c]; q < g_pb[c + 1]; ++q) for (unsigned k = 0; k < g_k; ++k) s += g_hist[(size_t)k * g_n + q];
    g_rsum[c] = s;
}
static void ph_starts(unsigned c)                                      // g_rsum[c] is now the range's first position
{
    unsigned pos = g_rsum[c];
    for (unsigned q = g_pb[c]; q < g_pb[c + 1]; ++q) {
        g_ts[q] = pos;
        for (unsigned k = 0; k < g_k; ++k) { unsigned* h = &g_hist[(size_t)k * g_n + q]; unsigned t = *h; *h = pos; pos += t; }
    }
}
static void ph_fill(unsigned c)                                        // entry numbers into the transposed lists, in entry order
{
    unsigned* h = g_hist + (size_t)c * g_n;
    for (unsigned p = g_pb[c]; p < g_pb[c + 1]; ++p) {
        const unsigned short* L = g_list + g_lo[p]; unsigned cnt = L[0], e = g_lo[p] - p;
        for (unsigned k = 1; k <= cnt; ++k) { unsigned pos = h[L[k]]++; g_t[pos] = e + k - 1; g_tp[pos] = (unsigned short)p; }
    }
}
// the force pass's first loop for one particle (see ph_fpre): zero forces, pressure = max(0, (dens - [fl+38]) * [fl+40]), the same instructions
static void fpre_one(unsigned char* q)
{
    const unsigned char* fl = g_fl;
    __asm {
        mov     edx, q
        mov     ecx, fl
        fldz
        fst     dword ptr [edx+2Ch]
        fst     dword ptr [edx+28h]
        fst     dword ptr [edx+24h]
        fst     dword ptr [edx+38h]
        fst     dword ptr [edx+34h]
        fst     dword ptr [edx+30h]
        fld     dword ptr [edx+1Ch]
        fsub    dword ptr [ecx+38h]
        fmul    dword ptr [ecx+40h]
        fst     dword ptr [edx+20h]
        fcomp   st(1)
        fnstsw  ax
        test    ah, 5
        jp      keep
        fst     dword ptr [edx+20h]
    keep:
        fstp    st(0)
    }
}
static void ph_sum_up(unsigned c)                                      // every particle's additions in the original order, then the self term
{
    const double* w = (const double*)g_w; const unsigned* t = g_t; double sd = g_sd; int fuse = g_fused;
    for (unsigned q = g_fb[c]; q < g_fb[c + 1]; ++q) {
        float d = 0.0f;
        unsigned a = g_lo[q] - q, ae = g_lo[q + 1] - q - 1, b = g_ts[q], be = g_ts[q + 1];
        for (; b < be && t[b] < a; ++b) d = (float)((double)d + w[t[b]]);           // as the neighbour of earlier particles
        for (; a < ae; ++a) {                                                       // its own entries (an entry naming itself: own add first)
            d = (float)((double)d + w[a]);
            for (; b < be && t[b] == a; ++b) d = (float)((double)d + w[a]);
        }
        for (; b < be; ++b) d = (float)((double)d + w[t[b]]);                    // as the neighbour of later particles
        if (!(g_break && q == 0)) d = (float)((double)d + sd);
        memcpy(g_out + (size_t)q * g_out_stride, &d, 4);
        if (fuse) fpre_one(g_out + (size_t)q * g_out_stride - 0x1C);
    }
}

// ---- a small pool: every phase is a job over the chunks, the caller takes part
typedef void (*phase_fn)(unsigned c);
typedef struct Worker { HANDLE th, go; int slot; LONG seen; volatile LONG sleeping; } Worker;
static Worker g_wk[DY_MAXW]; static int g_nw;
static phase_fn volatile g_phase; static volatile LONG g_gen, g_ndone, g_hold; static int volatile g_nhelp;
static volatile LONGLONG g_work;                                       // the current phase: its number << 32 | its tasks << 16 | the next task to take
static unsigned short g_cw; static unsigned g_csr;
static int g_ncpu = 64;                                                // logical processors (set at install)
// balance measurement (PXPAR_DYNTIME=1): per phase the wall time, the threads' mean and largest time inside tasks
#define DY_NPH 8
static const char* const g_phname[DY_NPH] = { "weights", "sums", "starts", "fill", "sum_up", "fpre", "force", "integ" };
static double g_busy_t[DY_MAXW], g_first_t[DY_MAXW], g_fin_t[DY_MAXW], g_ps_fin[DY_NPH], g_ps_cfin[DY_NPH], g_ps_wall[DY_NPH], g_ps_mean[DY_NPH], g_ps_max[DY_NPH], g_ps_n[DY_NPH], g_ps_late[DY_NPH];
static LARGE_INTEGER g_ph_t0;
// Takes one task of the current phase, or returns -1. The phase number, the task count and the next task are one 64-bit value, so a worker that comes late
// can only get a task of the phase that is running now, and each task goes to one thread. A phase ends when all its tasks are done, so while a thread holds
// a task, g_phase and the data of the call stay as they are. A worker without a task touches neither, and the caller doesn't wait for it.
static int take_task(unsigned* gen)
{
    LONGLONG s = InterlockedCompareExchange64(&g_work, 0, 0);
    for (;;) {
        unsigned lo = (unsigned)s, i = lo & 0xFFFF; if (i >= lo >> 16) return -1;
        LONGLONG was = InterlockedCompareExchange64(&g_work, s + 1, s);
        if (was == s) { *gen = (unsigned)((unsigned long long)s >> 32); return (int)i; }
        s = was;
    }
}
static void run_phase(int slot)
{
    unsigned gen, last = 0;                                             // phase numbers start at 1
    for (;;) {
        int i = take_task(&gen); if (i < 0) break;
        if (slot && gen != last) { unsigned short cw = g_cw; __asm { fldcw cw } _mm_setcsr(g_csr); last = gen; }   // the caller's, for this phase
        if (g_time == 1) { LARGE_INTEGER a, b; QueryPerformanceCounter(&a); if (g_first_t[slot] < 0) g_first_t[slot] = (double)(a.QuadPart - g_ph_t0.QuadPart) / g_qpf;
                           g_phase((unsigned)i); QueryPerformanceCounter(&b); g_busy_t[slot] += (double)(b.QuadPart - a.QuadPart) / g_qpf;
                           g_fin_t[slot] = (double)(b.QuadPart - g_ph_t0.QuadPart) / g_qpf; }
        else g_phase((unsigned)i);
        InterlockedIncrement(&g_ndone);
    }
}
// A phase starts when g_gen changes. While g_hold is set (inside a dynamics call) a worker spins for it, at most DY_SPIN ticks; otherwise it sleeps on its
// event. sleeping / g_gen are written with full barriers on both sides, so the caller sees a sleeping worker or the worker sees the new phase.
static DWORD WINAPI worker_main(LPVOID p)
{
    Worker* w = (Worker*)p; LONG seen = w->seen;
    for (;;) {
        unsigned long long t0 = __rdtsc();
        while (g_gen == seen) {
            if (!g_hold || __rdtsc() - t0 > DY_SPIN) {
                InterlockedExchange(&w->sleeping, 1);
                if (g_gen == seen) WaitForSingleObject(w->go, INFINITE);
                InterlockedExchange(&w->sleeping, 0);
                t0 = __rdtsc();
                continue;
            }
            _mm_pause();
        }
        seen = g_gen;
        if (w->slot > g_nhelp) continue;
        run_phase(w->slot);
    }
}
static void ensure_pool(int helpers)
{
    while (g_nw < helpers && g_nw < DY_MAXW - 1) {
        Worker* w = &g_wk[g_nw]; w->slot = g_nw + 1; w->seen = g_gen; w->sleeping = 0;
        w->go = CreateEventA(NULL, FALSE, FALSE, NULL);
        w->th = CreateThread(NULL, 1 << 16, worker_main, w, 0, NULL);
        if (!w->th) break;
        ++g_nw;
    }
}
static void phase(phase_fn f, int helpers, int id, unsigned ntask)
{
    LARGE_INTEGER a, b; if (g_time == 1) { for (int i = 0; i <= helpers; ++i) { g_busy_t[i] = 0; g_first_t[i] = -1; g_fin_t[i] = 0; } QueryPerformanceCounter(&a); g_ph_t0 = a; }
    g_phase = f; g_ndone = 0; g_nhelp = helpers; g_hold = helpers < g_ncpu;   // no spinning with more threads than CPUs
    { static unsigned num; if (!++num) ++num; InterlockedExchange64(&g_work, (LONGLONG)(((unsigned long long)num << 32) | (ntask << 16))); }
    InterlockedIncrement(&g_gen);
    for (int i = 0; i < helpers; ++i) if (g_wk[i].sleeping) SetEvent(g_wk[i].go);
    run_phase(0);
    for (unsigned spins = 0; (unsigned)g_ndone < ntask; ++spins) { _mm_pause(); if (spins > 20000) SwitchToThread(); }
    if (g_time == 1) {
        QueryPerformanceCounter(&b); double sum = 0, mx = 0; for (int i = 0; i <= helpers; ++i) { sum += g_busy_t[i]; if (g_busy_t[i] > mx) mx = g_busy_t[i]; }
        g_ps_wall[id] += (double)(b.QuadPart - a.QuadPart) / g_qpf; g_ps_mean[id] += sum / (helpers + 1); g_ps_max[id] += mx; g_ps_n[id] += 1;
        double late = 0; for (int i = 1; i <= helpers; ++i) if (g_first_t[i] > late) late = g_first_t[i]; g_ps_late[id] += late;   // latest first task of a worker
        double fin = 0; for (int i = 1; i <= helpers; ++i) if (g_fin_t[i] > fin) fin = g_fin_t[i]; g_ps_fin[id] += fin; g_ps_cfin[id] += g_fin_t[0];
    }
}
static void release_pool(void) { g_hold = 0; }                     // end of a dynamics call: spinning workers go to sleep
static void phase_report(void)
{
    char buf[1024]; int o = 0; double w = 0, m = 0;
    for (int i = 0; i < DY_NPH; ++i) if (g_ps_n[i]) {
        o += snprintf(buf + o, sizeof(buf) - o, " %s %.0f/%.0f/%.0f/%.0f/%.0f/%.0f", g_phname[i], g_ps_wall[i] / g_ps_n[i], g_ps_mean[i] / g_ps_n[i], g_ps_max[i] / g_ps_n[i], g_ps_late[i] / g_ps_n[i], g_ps_fin[i] / g_ps_n[i], g_ps_cfin[i] / g_ps_n[i]);
        w += g_ps_wall[i] / g_ps_n[i]; m += g_ps_mean[i] / g_ps_n[i];
    }
    logf_("par/dyn: balance (us per call, wall/mean thread/busiest thread/latest worker start/latest worker finish/caller finish):%s; total wall %.0f, mean work %.0f (%.0f%% lost to imbalance and wake-ups)", buf, w, m, w > 0 ? 100.0 * (w - m) / w : 0.0);
    memset(g_ps_wall, 0, sizeof(g_ps_wall)); memset(g_ps_mean, 0, sizeof(g_ps_mean)); memset(g_ps_max, 0, sizeof(g_ps_max)); memset(g_ps_n, 0, sizeof(g_ps_n)); memset(g_ps_late, 0, sizeof(g_ps_late)); memset(g_ps_fin, 0, sizeof(g_ps_fin)); memset(g_ps_cfin, 0, sizeof(g_ps_cfin));
}

static int grow(void** p, unsigned* cap, unsigned need, size_t elem)
{
    if (need <= *cap) return 1;
    unsigned c = need + need / 2 + 1024; void* q = realloc(*p, (size_t)c * elem);
    if (!q) return 0;
    *p = q; *cap = c; return 1;
}

// Threaded density pass into `out` (stride bytes apart). 0 = not done (too small, malformed lists, no memory): nothing has been written.
static int run_parallel(const unsigned char* fl, Parts* parts, Nbr* nbr, unsigned char* out, unsigned stride)
{
    unsigned n = parts->n, words = nbr->count / 2;
    // The sums are done in SSE double: the same bits as the x87 adds when w fits a double (x87 precision 24 or 53 bits, checked for every value), both round
    // to nearest and SSE does not flush denormals (a double sum of two such values, rounded to float, is the x87 sum rounded to float).
    { unsigned short cw; __asm { fnstcw cw } g_cw = cw; g_csr = _mm_getcsr();
      static int logged; if (!logged) { logged = 1; logf_("par/dyn: x87 control word %04X, MXCSR %04X at the density pass", cw, g_csr); }
      if ((cw & 0x0300) == 0x0300 || (cw & 0x0C00) || (g_csr & 0xE040)) return 0; }
    if (g_time) QueryPerformanceCounter(&g_t0);
    g_fused = 0;
    int threads = g_ctl->threads; if (threads > DY_MAXW) threads = DY_MAXW;
    if (threads < 2 || n < 256 || !nbr->data || !parts->data) return 0;
    static unsigned cap_lo, cap_ts, cap_h;
    if (!grow((void**)&g_lo, &cap_lo, n + 1, sizeof(unsigned)) || !grow((void**)&g_ts, &cap_ts, n + 1, sizeof(unsigned))) return 0;
    g_lo[0] = 0;
    for (unsigned p = 0; p < n; ++p) {                                  // where every particle's list starts
        if (g_lo[p] >= words) return 0;
        g_lo[p + 1] = g_lo[p] + 1 + nbr->data[g_lo[p]];
    }
    if (g_lo[n] > words) return 0;
    unsigned e = g_lo[n] - n; if (e < 2048) return 0;
    unsigned k = (unsigned)threads; if (k > DY_MAXCH) k = DY_MAXCH;    // index chunks: each clears / scans an n-sized count row, so one per thread
    if (!grow((void**)&g_hist, &cap_h, k * n, sizeof(unsigned)) || !grow((void**)&g_t, &g_cap_e, e, sizeof(unsigned))
        || !grow((void**)&g_tp, &g_cap_tp, e, sizeof(unsigned short))) return 0;
    { static unsigned cap_w; if (!grow((void**)&g_w, &cap_w, e, WSZ)) return 0; }
    // chunks of equal cost (entries + one per particle = the list words before a particle)
    unsigned c = 0; g_pb[0] = 0;
    for (unsigned p = 0; p < n && c + 1 < k; ++p) if ((unsigned long long)g_lo[p] * k >= (unsigned long long)(c + 1) * g_lo[n]) g_pb[++c] = p;
    g_pb[++c] = n; k = c;
    g_fl = fl; g_pdata = parts->data; g_list = nbr->data; g_n = n; g_e = e; g_k = k; g_out = out; g_out_stride = stride; g_bad = 0;
    { unsigned char* c0 = g_c0; double* sd = &g_sd; int sbad = 0;      // c0 and the self term, as the original computes them
      __asm { mov ecx, fl
              mov eax, c0
              mov edx, sd
              fld dword ptr [ecx+5Ch]
              fmul dword ptr [ecx+44h]
              fld st(0)
              fstp tbyte ptr [eax]
              cmp g_57, 0
              jne self57
              fld dword ptr [ecx+58h]
              fmul st(0), st(0)
              fmul st, st(1)
              fmul dword ptr [ecx+58h]
              jmp selfdone
        self57:                                                         ; 2.7.3.57: ((c0 * h) * h) * h
              fld st(0)
              fmul dword ptr [ecx+58h]
              fmul dword ptr [ecx+58h]
              fmul dword ptr [ecx+58h]
        selfdone:
              fst qword ptr [edx]
              fld qword ptr [edx]
              fucomip st, st(1)
              setne al
              setp ah
              or al, ah
              movzx eax, al
              mov sbad, eax
              fstp st(0)
              fstp st(0) }
      if (sbad) return 0; }
    int helpers = threads - 1; ensure_pool(helpers); if (helpers > g_nw) helpers = g_nw;
    tmark(0);
    phase(ph_weights, helpers, 0, k); tmark(1);
    if (g_bad) return 0;
    phase(ph_sums, helpers, 1, k); tmark(2);
    { unsigned pos = 0; for (unsigned i = 0; i < k; ++i) { unsigned t = g_rsum[i]; g_rsum[i] = pos; pos += t; } if (pos != e) return 0; }
    phase(ph_starts, helpers, 2, k); g_ts[n] = e; tmark(3);
    {   // per-particle chunks of equal cost: list words before p (own entries + 1 per particle) + entries naming particles before p
        unsigned m = 4 * (unsigned)threads; if (m > DY_MAXF) m = DY_MAXF;
        unsigned long long total = (unsigned long long)g_lo[n] + e; g_fb[0] = 0;
        for (unsigned c = 1; c < m; ++c) {
            unsigned long long target = total * c / m; unsigned lo = g_fb[c - 1], hi = n;
            while (lo < hi) { unsigned mid = (lo + hi) / 2; if ((unsigned long long)g_lo[mid] + g_ts[mid] < target) lo = mid + 1; else hi = mid; }
            g_fb[c] = lo;
        }
        g_fb[m] = n; g_m = m;
    }
    phase(ph_fill, helpers, 3, k); tmark(4);
    g_fused = out == parts->data + 0x1C && stride == DY_STRIDE;        // densities into the particles: do the force pass's first loop as well
    phase(ph_sum_up, helpers, 4, g_m); tmark(5);
    g_key.list = nbr->data; g_key.count = nbr->count; g_key.pdata = parts->data; g_key.n = n;   // the force pass that follows can use the index
    if (g_time) { g_t_calls += 1; g_t_entries += e; }
    return 1;
}

static void __cdecl dy_density(const unsigned char* fl, Parts* parts, Nbr* nbr)
{
    if (!g_ctl->enabled || InterlockedCompareExchange(&g_busy, 1, 0) != 0) { g_orig((void*)fl, NULL, parts, nbr); return; }
    if (g_check != 1) {
        if (g_time == 3) {                                              // alternating steps: this one original or threaded; the force pass follows the choice
            LARGE_INTEGER a, b; int thr = (int)(g_alt_flip++ & 1); QueryPerformanceCounter(&a);
            int done = thr && run_parallel(fl, parts, nbr, parts->data + 0x1C, DY_STRIDE);
            if (!done) { release_pool(); g_orig((void*)fl, NULL, parts, nbr); }
            QueryPerformanceCounter(&b); g_alt_d = (double)(b.QuadPart - a.QuadPart) / g_qpf;
            g_alt_thr = done ? 1 : thr ? -1 : (parts->n >= 1024 ? 0 : -1);   // -1: not counted (threaded refused, or a small fluid)
            if (done && parts->n < 1024) g_alt_thr = -1;
        } else if (g_time == 2) {                                       // timing of the original, on the calls the threaded pass would take
            LARGE_INTEGER a, b; QueryPerformanceCounter(&a); g_orig((void*)fl, NULL, parts, nbr); QueryPerformanceCounter(&b);
            g_t_ph[6] += (double)(b.QuadPart - a.QuadPart) / g_qpf; g_t_calls += 1; ++g_ser;
        } else if (run_parallel(fl, parts, nbr, parts->data + 0x1C, DY_STRIDE)) ++g_par; else { release_pool(); g_orig((void*)fl, NULL, parts, nbr); ++g_ser; }
        if ((g_time == 1 || g_time == 2) && g_t_calls >= 200) {
            if (g_time == 2) logf_("par/dyn: time: original density pass %.1f us per call (%.0f calls)", g_t_ph[6] / g_t_calls, g_t_calls);
            else logf_("par/dyn: time: threaded density pass %.1f us per call, %.0f entries: scan %.1f, weights %.1f, sums %.1f, starts %.1f, fill %.1f, sum-up %.1f us",
                       (g_t_ph[0] + g_t_ph[1] + g_t_ph[2] + g_t_ph[3] + g_t_ph[4] + g_t_ph[5]) / g_t_calls, g_t_entries / g_t_calls, g_t_ph[0] / g_t_calls,
                       g_t_ph[1] / g_t_calls, g_t_ph[2] / g_t_calls, g_t_ph[3] / g_t_calls, g_t_ph[4] / g_t_calls, g_t_ph[5] / g_t_calls);
            memset(g_t_ph, 0, sizeof(g_t_ph)); g_t_calls = g_t_entries = 0;
        }
        DWORD now = GetTickCount();
        if (now - g_last_log > 30000) { g_last_log = now; logf_("par/dyn: density pass %lu calls threaded, %lu serial (small)", g_par, g_ser); }
    } else {
        g_orig((void*)fl, NULL, parts, nbr);                            // the real result (verification mode)
        static unsigned cap_d;
        g_fused = 0;
        if (grow((void**)&g_dcheck, &cap_d, parts->n, sizeof(float)) && run_parallel(fl, parts, nbr, (unsigned char*)g_dcheck, 4)) {
            unsigned bad = 0, first = 0;
            for (unsigned q = 0; q < parts->n; ++q)
                if (memcmp(&g_dcheck[q], parts->data + (size_t)q * DY_STRIDE + 0x1C, 4)) { if (!bad++) first = q; }
            ++g_checked;
            if (bad && g_mismatch++ < 5) logf_("par/dyn: MISMATCH: %u of %u densities differ (first: particle %u), %u entries", bad, parts->n, first, g_e);
        } else ++g_ser;
        release_pool();
        DWORD now = GetTickCount();
        if (now - g_last_log > 5000 || (g_checked && g_checked % 50 == 0 && g_last_n != g_checked)) { g_last_log = now; g_last_n = g_checked; logf_("par/dyn: check: %lu density passes compared, %lu mismatches, %lu too small", g_checked, g_mismatch, g_ser); }
    }
    InterlockedExchange(&g_busy, 0);
}

// the replaced `call 0x286010`: thiscall with ecx preserved for the caller
static __declspec(naked) void dy_thunk(void)
{
    __asm {
        push    ecx
        push    dword ptr [esp+0Ch]
        push    dword ptr [esp+0Ch]
        push    ecx
        call    dy_density
        add     esp, 0Ch
        pop     ecx
        ret     8
    }
}

// ================================================================================================ force pass
// 0x286100 (thiscall like the density pass, ret 8) is, with K1 = float([fl+48] * [fl+5C]), K2 = float(([fl+4C] * [fl+3C]) * [fl+5C]):
//     for every particle: forces +24..+38 = 0; pressure +20 = (dens - [fl+38]) * [fl+40], and 0 if that is below 0
//     for every particle i, in index order, for every entry j of i's list:
//         d = pos i - pos j; r2k = ((dz*dz + dy*dy) + dx*dx) * [fl+64]; nothing if r2k == 0, else
//         r = sqrt(r2k); hm = [fl+54] - r; S = ((r + ((1/r) * [fl+58] - ([fl+54] + [fl+54]))) * (press j + press i)) * K1; F = (d * S) * [fl+60]
//         i +24/+28/+2C += F * (1 / dens j) (the y term rounded to float first);  j +24/+28/+2C -= F * (1 / dens i)
//         V = hm * K2; G = ((vel j - vel i) * [fl+60]) * V;  i +30..+38 += G * (1 / dens j);  j +30..+38 -= G * (1 / dens i)
//     for every particle: +24..+2C *= 1 / dens, +30..+38 *= 1 / dens
// Here every particle gathers its own additions, in the original order (the transposed index of the density pass: the same lists), recomputing each
// pair's F and G when it needs them, with the original's x87 operations on the same operands; the additions are the original's x87 additions and
// subtractions. A particle's force fields are written only by its own gather, so the particles are independent. Every pair is computed twice (once per
// side), each side with one of the original's two divisions by a density; nothing is stored per pair. The pressures (+20) are all written in a phase
// before. No condition on the precision control: every operation is the original's.
#define DF_FN     R273(0x286100)
#define DF_LEN    0x260
#define DF_SITE   R273(0x28649D)           // call 0x286100 in the dynamics 0x286480
static dens_fn g_forig;
static float g_K1, g_K2;
static unsigned long g_fpar, g_fser, g_fchecked, g_fmismatch, g_flast_n; static DWORD g_flast_log;
static double g_ft, g_ft_calls; static float* g_fcheck; static unsigned g_cap_fc;

// i's side of entry (i, j): i is the particle gathering
static void ev_i(unsigned char* pi, const unsigned char* pj)
{
    const unsigned char* fl = g_fl; float tmp;
    __asm {
        mov     esi, pi
        mov     edx, pj
        mov     ecx, fl
        fld     dword ptr [esi+4]
        fsub    dword ptr [edx+4]
        fld     dword ptr [esi+8]
        fsub    dword ptr [edx+8]
        fld     dword ptr [esi+0Ch]
        fsub    dword ptr [edx+0Ch]          ; dz dy dx
        fld     st(0)
        fmul    st, st(1)                    ; dz*dz
        fld     st(2)
        fmul    st, st(3)                    ; dy*dy
        faddp   st(1), st                    ; dz*dz + dy*dy
        fld     st(3)
        fmul    st, st(4)
        faddp   st(1), st                    ; r2
        fmul    dword ptr [ecx+64h]          ; r2k  dz dy dx
        fldz
        fucomip st, st(1)
        jp      go
        je      skip
    go:
        fsqrt                                ; r  dz dy dx
        fld     dword ptr [ecx+54h]
        fsub    st, st(1)                    ; hm = h - r
        fld1
        fdiv    st, st(2)                    ; 1/r
        fmul    dword ptr [ecx+58h]          ; A
        fld     dword ptr [ecx+54h]
        fadd    st(0), st(0)                 ; h + h
        fsubp   st(1), st                    ; B = A - 2h   (DE E9, as the original)
        faddp   st(2), st                    ; hm  r+B  dz dy dx
        fld     dword ptr [edx+20h]
        fadd    dword ptr [esi+20h]          ; press j + press i
        fmulp   st(2), st                    ; hm  (r+B)*P  dz dy dx
        fxch    st(1)
        fmul    g_K1                         ; S  hm  dz dy dx
        fmul    st(4), st                    ; dx*S
        fmul    st(3), st                    ; dy*S
        fmulp   st(2), st                    ; hm  dzS dyS dxS
        fld     dword ptr [ecx+60h]
        fmul    st(4), st                    ; Fx
        fmul    st(3), st                    ; Fy
        fmulp   st(2), st                    ; hm  Fz Fy Fx
        fld1
        fdiv    dword ptr [edx+1Ch]          ; 1 / dens j   hm Fz Fy Fx
        fxch    st(4)                        ; Fx hm Fz Fy q
        fmul    st, st(4)
        fadd    dword ptr [esi+24h]
        fstp    dword ptr [esi+24h]          ; hm Fz Fy q
        fxch    st(2)                        ; Fy Fz hm q
        fmul    st, st(3)
        fstp    tmp                          ; the original rounds this one to float before adding it
        fld     dword ptr [esi+28h]
        fadd    tmp
        fstp    dword ptr [esi+28h]          ; Fz hm q
        fmul    st, st(2)
        fadd    dword ptr [esi+2Ch]
        fstp    dword ptr [esi+2Ch]          ; hm q
        fmul    g_K2                         ; V q
        fld     dword ptr [edx+10h]
        fsub    dword ptr [esi+10h]
        fld     dword ptr [edx+14h]
        fsub    dword ptr [esi+14h]
        fld     dword ptr [edx+18h]
        fsub    dword ptr [esi+18h]          ; dvz dvy dvx V q
        fld     dword ptr [ecx+60h]
        fmul    st(3), st
        fmul    st(2), st
        fmulp   st(1), st                    ; dvz' dvy' dvx' V q
        fxch    st(2)                        ; dvx' dvy' dvz' V q
        fmul    st, st(3)                    ; gx
        fmul    st, st(4)
        fadd    dword ptr [esi+30h]
        fstp    dword ptr [esi+30h]          ; dvy' dvz' V q
        fmul    st, st(2)                    ; gy
        fmul    st, st(3)
        fadd    dword ptr [esi+34h]
        fstp    dword ptr [esi+34h]          ; dvz' V q
        fmulp   st(1), st                    ; gz = V * dvz'
        fmulp   st(1), st
        fadd    dword ptr [esi+38h]
        fstp    dword ptr [esi+38h]
        jmp     finish
    skip:
        fstp    st(0)
        fstp    st(0)
        fstp    st(0)
        fstp    st(0)
    finish:
    }
}

// j's side of entry (i, j): j is the particle gathering
static void ev_j(const unsigned char* pi, unsigned char* pj)
{
    const unsigned char* fl = g_fl;
    __asm {
        mov     esi, pi
        mov     edx, pj
        mov     ecx, fl
        fld     dword ptr [esi+4]
        fsub    dword ptr [edx+4]
        fld     dword ptr [esi+8]
        fsub    dword ptr [edx+8]
        fld     dword ptr [esi+0Ch]
        fsub    dword ptr [edx+0Ch]
        fld     st(0)
        fmul    st, st(1)
        fld     st(2)
        fmul    st, st(3)
        faddp   st(1), st
        fld     st(3)
        fmul    st, st(4)
        faddp   st(1), st
        fmul    dword ptr [ecx+64h]
        fldz
        fucomip st, st(1)
        jp      go
        je      skip
    go:
        fsqrt
        fld     dword ptr [ecx+54h]
        fsub    st, st(1)
        fld1
        fdiv    st, st(2)
        fmul    dword ptr [ecx+58h]
        fld     dword ptr [ecx+54h]
        fadd    st(0), st(0)
        fsubp   st(1), st
        faddp   st(2), st
        fld     dword ptr [edx+20h]
        fadd    dword ptr [esi+20h]
        fmulp   st(2), st
        fxch    st(1)
        fmul    g_K1
        fmul    st(4), st
        fmul    st(3), st
        fmulp   st(2), st
        fld     dword ptr [ecx+60h]
        fmul    st(4), st
        fmul    st(3), st
        fmulp   st(2), st                    ; hm Fz Fy Fx
        fld1
        fdiv    dword ptr [esi+1Ch]          ; 1 / dens i
        fxch    st(4)
        fmul    st, st(4)
        fsubr   dword ptr [edx+24h]          ; f - b, as the original's fsubrp
        fstp    dword ptr [edx+24h]
        fxch    st(2)
        fmul    st, st(3)
        fsubr   dword ptr [edx+28h]
        fstp    dword ptr [edx+28h]
        fmul    st, st(2)
        fsubr   dword ptr [edx+2Ch]
        fstp    dword ptr [edx+2Ch]          ; hm q
        fmul    g_K2
        fld     dword ptr [edx+10h]
        fsub    dword ptr [esi+10h]
        fld     dword ptr [edx+14h]
        fsub    dword ptr [esi+14h]
        fld     dword ptr [edx+18h]
        fsub    dword ptr [esi+18h]
        fld     dword ptr [ecx+60h]
        fmul    st(3), st
        fmul    st(2), st
        fmulp   st(1), st
        fxch    st(2)
        fmul    st, st(3)
        fmul    st, st(4)
        fsubr   dword ptr [edx+30h]
        fstp    dword ptr [edx+30h]
        fmul    st, st(2)
        fmul    st, st(3)
        fsubr   dword ptr [edx+34h]
        fstp    dword ptr [edx+34h]
        fmulp   st(1), st
        fmulp   st(1), st
        fsubr   dword ptr [edx+38h]
        fstp    dword ptr [edx+38h]
        jmp     finish
    skip:
        fstp    st(0)
        fstp    st(0)
        fstp    st(0)
        fstp    st(0)
    finish:
    }
}

// ev_i in the 2.7.3.57 order: r2 = (dy*dy + dx*dx) + dz*dz, S = ((r + B) * K1) * P
static void ev_i57(unsigned char* pi, const unsigned char* pj)
{
    const unsigned char* fl = g_fl; float tmp;
    __asm {
        mov     esi, pi
        mov     edx, pj
        mov     ecx, fl
        fld     dword ptr [esi+4]
        fsub    dword ptr [edx+4]
        fld     dword ptr [esi+8]
        fsub    dword ptr [edx+8]
        fld     dword ptr [esi+0Ch]
        fsub    dword ptr [edx+0Ch]          ; dz dy dx
        fld     st(1)
        fmul    st, st(2)                    ; dy*dy
        fld     st(3)
        fmul    st, st(4)                    ; dx*dx
        faddp   st(1), st
        fld     st(1)
        fmul    st, st(2)                    ; dz*dz
        faddp   st(1), st                    ; r2 = (dy*dy + dx*dx) + dz*dz (2.7.3.57)
        fmul    dword ptr [ecx+64h]          ; r2k  dz dy dx
        fldz
        fucomip st, st(1)
        jp      go
        je      skip
    go:
        fsqrt                                ; r  dz dy dx
        fld     dword ptr [ecx+54h]
        fsub    st, st(1)                    ; hm = h - r
        fld1
        fdiv    st, st(2)                    ; 1/r
        fmul    dword ptr [ecx+58h]          ; A
        fld     dword ptr [ecx+54h]
        fadd    st(0), st(0)                 ; h + h
        fsubp   st(1), st                    ; B = A - 2h   (DE E9, as the original)
        faddp   st(2), st                    ; hm  r+B  dz dy dx
        fxch    st(1)                        ; r+B  hm  dz dy dx
        fmul    g_K1
        fld     dword ptr [edx+20h]
        fadd    dword ptr [esi+20h]          ; press j + press i
        fmulp   st(1), st                    ; S = ((r+B) * K1) * P (2.7.3.57)  hm  dz dy dx
        fmul    st(4), st                    ; dx*S
        fmul    st(3), st                    ; dy*S
        fmulp   st(2), st                    ; hm  dzS dyS dxS
        fld     dword ptr [ecx+60h]
        fmul    st(4), st                    ; Fx
        fmul    st(3), st                    ; Fy
        fmulp   st(2), st                    ; hm  Fz Fy Fx
        fld1
        fdiv    dword ptr [edx+1Ch]          ; 1 / dens j   hm Fz Fy Fx
        fxch    st(4)                        ; Fx hm Fz Fy q
        fmul    st, st(4)
        fadd    dword ptr [esi+24h]
        fstp    dword ptr [esi+24h]          ; hm Fz Fy q
        fxch    st(2)                        ; Fy Fz hm q
        fmul    st, st(3)
        fstp    tmp                          ; the original rounds this one to float before adding it
        fld     dword ptr [esi+28h]
        fadd    tmp
        fstp    dword ptr [esi+28h]          ; Fz hm q
        fmul    st, st(2)
        fadd    dword ptr [esi+2Ch]
        fstp    dword ptr [esi+2Ch]          ; hm q
        fmul    g_K2                         ; V q
        fld     dword ptr [edx+10h]
        fsub    dword ptr [esi+10h]
        fld     dword ptr [edx+14h]
        fsub    dword ptr [esi+14h]
        fld     dword ptr [edx+18h]
        fsub    dword ptr [esi+18h]          ; dvz dvy dvx V q
        fld     dword ptr [ecx+60h]
        fmul    st(3), st
        fmul    st(2), st
        fmulp   st(1), st                    ; dvz' dvy' dvx' V q
        fxch    st(2)                        ; dvx' dvy' dvz' V q
        fmul    st, st(3)                    ; gx
        fmul    st, st(4)
        fadd    dword ptr [esi+30h]
        fstp    dword ptr [esi+30h]          ; dvy' dvz' V q
        fmul    st, st(2)                    ; gy
        fmul    st, st(3)
        fadd    dword ptr [esi+34h]
        fstp    dword ptr [esi+34h]          ; dvz' V q
        fmulp   st(1), st                    ; gz = V * dvz'
        fmulp   st(1), st
        fadd    dword ptr [esi+38h]
        fstp    dword ptr [esi+38h]
        jmp     finish
    skip:
        fstp    st(0)
        fstp    st(0)
        fstp    st(0)
        fstp    st(0)
    finish:
    }
}

// ev_j in the 2.7.3.57 order
static void ev_j57(const unsigned char* pi, unsigned char* pj)
{
    const unsigned char* fl = g_fl;
    __asm {
        mov     esi, pi
        mov     edx, pj
        mov     ecx, fl
        fld     dword ptr [esi+4]
        fsub    dword ptr [edx+4]
        fld     dword ptr [esi+8]
        fsub    dword ptr [edx+8]
        fld     dword ptr [esi+0Ch]
        fsub    dword ptr [edx+0Ch]
        fld     st(1)
        fmul    st, st(2)                    ; dy*dy
        fld     st(3)
        fmul    st, st(4)                    ; dx*dx
        faddp   st(1), st
        fld     st(1)
        fmul    st, st(2)                    ; dz*dz
        faddp   st(1), st                    ; r2 = (dy*dy + dx*dx) + dz*dz (2.7.3.57)
        fmul    dword ptr [ecx+64h]
        fldz
        fucomip st, st(1)
        jp      go
        je      skip
    go:
        fsqrt
        fld     dword ptr [ecx+54h]
        fsub    st, st(1)
        fld1
        fdiv    st, st(2)
        fmul    dword ptr [ecx+58h]
        fld     dword ptr [ecx+54h]
        fadd    st(0), st(0)
        fsubp   st(1), st
        faddp   st(2), st
        fxch    st(1)                        ; r+B  hm  dz dy dx
        fmul    g_K1
        fld     dword ptr [edx+20h]
        fadd    dword ptr [esi+20h]          ; press j + press i
        fmulp   st(1), st                    ; S = ((r+B) * K1) * P (2.7.3.57)  hm  dz dy dx
        fmul    st(4), st
        fmul    st(3), st
        fmulp   st(2), st
        fld     dword ptr [ecx+60h]
        fmul    st(4), st
        fmul    st(3), st
        fmulp   st(2), st                    ; hm Fz Fy Fx
        fld1
        fdiv    dword ptr [esi+1Ch]          ; 1 / dens i
        fxch    st(4)
        fmul    st, st(4)
        fsubr   dword ptr [edx+24h]          ; f - b, as the original's fsubrp
        fstp    dword ptr [edx+24h]
        fxch    st(2)
        fmul    st, st(3)
        fsubr   dword ptr [edx+28h]
        fstp    dword ptr [edx+28h]
        fmul    st, st(2)
        fsubr   dword ptr [edx+2Ch]
        fstp    dword ptr [edx+2Ch]          ; hm q
        fmul    g_K2
        fld     dword ptr [edx+10h]
        fsub    dword ptr [esi+10h]
        fld     dword ptr [edx+14h]
        fsub    dword ptr [esi+14h]
        fld     dword ptr [edx+18h]
        fsub    dword ptr [esi+18h]
        fld     dword ptr [ecx+60h]
        fmul    st(3), st
        fmul    st(2), st
        fmulp   st(1), st
        fxch    st(2)
        fmul    st, st(3)
        fmul    st, st(4)
        fsubr   dword ptr [edx+30h]
        fstp    dword ptr [edx+30h]
        fmul    st, st(2)
        fmul    st, st(3)
        fsubr   dword ptr [edx+34h]
        fstp    dword ptr [edx+34h]
        fmulp   st(1), st
        fmulp   st(1), st
        fsubr   dword ptr [edx+38h]
        fstp    dword ptr [edx+38h]
        jmp     finish
    skip:
        fstp    st(0)
        fstp    st(0)
        fstp    st(0)
        fstp    st(0)
    finish:
    }
}

static void ph_fpre(unsigned c)                                        // the original's first loop on a range: zero forces, pressure
{
    const unsigned char* fl = g_fl; unsigned char* p0 = g_pdata + (size_t)g_fb[c] * DY_STRIDE; unsigned cnt = g_fb[c + 1] - g_fb[c];
    if (!cnt) return;
    __asm {
        mov     edx, p0
        mov     ecx, fl
        mov     ebx, cnt
        fldz
    next:
        fst     dword ptr [edx+2Ch]
        fst     dword ptr [edx+28h]
        fst     dword ptr [edx+24h]
        fst     dword ptr [edx+38h]
        fst     dword ptr [edx+34h]
        fst     dword ptr [edx+30h]
        fld     dword ptr [edx+1Ch]
        fsub    dword ptr [ecx+38h]
        fmul    dword ptr [ecx+40h]
        fst     dword ptr [edx+20h]
        fcomp   st(1)
        fnstsw  ax
        test    ah, 5
        jp      keep
        fst     dword ptr [edx+20h]
    keep:
        add     edx, 6Ch
        sub     ebx, 1
        jnz     next
        fstp    st(0)
    }
}
static void scale(unsigned char* q)                                    // the original's last loop for one particle
{
    __asm {
        mov     eax, q
        fld1
        fld     st(0)
        fdiv    dword ptr [eax+1Ch]
        fld     st(0)
        fmul    dword ptr [eax+24h]
        fstp    dword ptr [eax+24h]
        fld     dword ptr [eax+28h]
        fmul    st, st(1)
        fstp    dword ptr [eax+28h]
        fmul    dword ptr [eax+2Ch]
        fstp    dword ptr [eax+2Ch]
        fld     st(0)
        fdiv    dword ptr [eax+1Ch]
        fld     st(0)
        fmul    dword ptr [eax+30h]
        fstp    dword ptr [eax+30h]
        fld     dword ptr [eax+34h]
        fmul    st, st(1)
        fstp    dword ptr [eax+34h]
        fmul    dword ptr [eax+38h]
        fstp    dword ptr [eax+38h]
        fstp    st(0)
    }
}
static void ph_force(unsigned c)                                       // every particle's additions in the original order, then the scaling
{
    unsigned char* data = g_pdata; const unsigned* t = g_t; const unsigned short* tp = g_tp;
    void (*evi)(unsigned char*, const unsigned char*) = g_57 ? ev_i57 : ev_i; void (*evj)(const unsigned char*, unsigned char*) = g_57 ? ev_j57 : ev_j;
    for (unsigned q = g_fb[c]; q < g_fb[c + 1]; ++q) {
        unsigned char* Q = data + (size_t)q * DY_STRIDE;
        const unsigned short* L = g_list + g_lo[q] + 1;
        unsigned a = g_lo[q] - q, cnt = g_lo[q + 1] - g_lo[q] - 1, b = g_ts[q], be = g_ts[q + 1];
        for (; b < be && t[b] < a; ++b) evj(data + (size_t)tp[b] * DY_STRIDE, Q);        // as the neighbour of earlier particles
        for (unsigned k = 0; k < cnt; ++k) {                                            // its own entries
            evi(Q, data + (size_t)L[k] * DY_STRIDE);
            for (; b < be && t[b] == a + k; ++b) evj(Q, Q);                            // an entry naming itself: its j side right after
        }
        for (; b < be; ++b) evj(data + (size_t)tp[b] * DY_STRIDE, Q);                  // as the neighbour of later particles
        if (!(g_break && q == 0)) scale(Q);
    }
}

static int run_force(const unsigned char* fl, Parts* parts, Nbr* nbr)
{
    if (g_key.list != nbr->data || g_key.count != nbr->count || g_key.pdata != parts->data || g_key.n != parts->n) return 0;   // no index for these lists
    g_key.list = NULL;                                                  // used once
    int fused = g_fused; g_fused = 0;
    { unsigned short cw; __asm { fnstcw cw } if (cw != g_cw) return 0; }  // the workers run with the density pass's control word
    int threads = g_ctl->threads; if (threads > DY_MAXW) threads = DY_MAXW;
    int helpers = threads - 1; ensure_pool(helpers); if (helpers > g_nw) helpers = g_nw;
    g_fl = fl; g_pdata = parts->data;
    { float fk1, fk2;                                        // not k1/k2: clang reads those as AVX-512 mask registers inside __asm
      __asm { mov ecx, fl
              fld dword ptr [ecx+48h]
              fmul dword ptr [ecx+5Ch]
              fstp fk1
              cmp g_57, 0
              jne k2_57
              fld dword ptr [ecx+4Ch]
              fmul dword ptr [ecx+3Ch]
              fmul dword ptr [ecx+5Ch]
              jmp k2done
        k2_57:                                                          ; 2.7.3.57: ([fl+3C] * [fl+5C]) * [fl+4C]
              fld dword ptr [ecx+3Ch]
              fmul dword ptr [ecx+5Ch]
              fmul dword ptr [ecx+4Ch]
        k2done:
              fstp fk2 }
      g_K1 = fk1; g_K2 = fk2; }
    if (!fused) phase(ph_fpre, helpers, 5, g_m);
    phase(ph_force, helpers, 6, g_m);
    return 1;
}

static void __cdecl dy_force(const unsigned char* fl, Parts* parts, Nbr* nbr)
{
    if (!g_ctl->enabled || InterlockedCompareExchange(&g_busy, 1, 0) != 0) { g_forig((void*)fl, NULL, parts, nbr); return; }
    LARGE_INTEGER a, b; if (g_time) QueryPerformanceCounter(&a);
    if (!g_check) {
        if (g_time == 3) {
            int done = g_alt_thr == 1 && run_force(fl, parts, nbr); if (!done) g_forig((void*)fl, NULL, parts, nbr);
            QueryPerformanceCounter(&b);
            if (g_alt_thr >= 0 && done == g_alt_thr) { g_alt_t[g_alt_thr] += g_alt_d + (double)(b.QuadPart - a.QuadPart) / g_qpf; g_alt_n[g_alt_thr] += 1; }
            g_alt_thr = -1;
            if (g_alt_n[0] >= 500 && g_alt_n[1] >= 500) {
                logf_("par/dyn: time: dynamics step (density + force) original %.1f us, threaded %.1f us (%.0f / %.0f steps of 1024+ particles, interleaved)",
                      g_alt_t[0] / g_alt_n[0], g_alt_t[1] / g_alt_n[1], g_alt_n[0], g_alt_n[1]);
                g_alt_t[0] = g_alt_t[1] = g_alt_n[0] = g_alt_n[1] = 0;
            }
        } else if (g_time == 2) { g_forig((void*)fl, NULL, parts, nbr); ++g_fser; }
        else if (run_force(fl, parts, nbr)) ++g_fpar; else { g_forig((void*)fl, NULL, parts, nbr); ++g_fser; }
        DWORD now = GetTickCount();
        if (now - g_flast_log > 30000) { g_flast_log = now; logf_("par/dyn: force pass %lu calls threaded, %lu serial", g_fpar, g_fser); }
    } else {
        unsigned n = parts->n; int ran = 0;
        if (grow((void**)&g_fcheck, &g_cap_fc, n * 7, sizeof(float)) && run_force(fl, parts, nbr)) {
            for (unsigned q = 0; q < n; ++q) memcpy(&g_fcheck[q * 7], parts->data + (size_t)q * DY_STRIDE + 0x20, 28);   // ours: pressure and forces
            ran = 1;
        }
        g_forig((void*)fl, NULL, parts, nbr);                           // the real result (verification mode)
        if (ran) {
            unsigned bad = 0, first = 0;
            for (unsigned q = 0; q < n; ++q) if (memcmp(&g_fcheck[q * 7], parts->data + (size_t)q * DY_STRIDE + 0x20, 28)) { if (!bad++) first = q; }
            ++g_fchecked;
            if (bad && g_fmismatch++ < 5) logf_("par/dyn: FORCE MISMATCH: %u of %u particles differ (first: particle %u)", bad, n, first);
        } else ++g_fser;
        DWORD now = GetTickCount();
        if (now - g_flast_log > 5000 || (g_fchecked && g_fchecked % 50 == 0 && g_flast_n != g_fchecked)) {
            g_flast_log = now; g_flast_n = g_fchecked;
            logf_("par/dyn: check: %lu force passes compared, %lu mismatches, %lu not threaded", g_fchecked, g_fmismatch, g_fser);
        }
    }
    if (g_time == 1 || g_time == 2) {
        QueryPerformanceCounter(&b); g_ft += (double)(b.QuadPart - a.QuadPart) / g_qpf; g_ft_calls += 1;
        if (g_ft_calls >= 200) { logf_("par/dyn: time: %s force pass %.1f us per call (%.0f calls)", g_time == 2 ? "original" : "threaded", g_ft / g_ft_calls, g_ft_calls); g_ft = g_ft_calls = 0; if (g_time == 1) phase_report(); }
    }
    if (!g_ihooked) release_pool();                                     // otherwise the integration pass that follows releases it
    InterlockedExchange(&g_busy, 0);
}
static __declspec(naked) void df_thunk(void)
{
    __asm {
        push    ecx
        push    dword ptr [esp+0Ch]
        push    dword ptr [esp+0Ch]
        push    ecx
        call    dy_force
        add     esp, 0Ch
        pop     ecx
        ret     8
    }
}

// ---- the integration pass 0x286360 (thiscall: ecx = fluid parameters; stack: particles; ret 4), called at 0x2864A6 after the density and force passes.
// Per particle, independently: the forces (+24..+2C, +30..+38) times [fl+68] added to [fl+20..28], the old velocity (+10..+18) saved to +3C..+44, the
// velocity += that * [fl+10] and multiplied by f = max(0, 1 - [fl+34] * [fl+10]) (when 1 > that product), then limited to the speed [fl+50] / [fl+10].
// Every particle reads only the parameters and its own fields and writes only its own fields, so the original's instructions run on particle ranges on
// the dynamics pool, in a phase after the force pass (it cannot share the force phase: the force pass reads the neighbours' velocities). Workers use the
// caller's x87 control word. Under 1,024 particles the original runs. par_nointeg.txt / PXPAR_NOINTEG=1 keeps it serial (par_nodyn.txt too).
// par_integcheck.txt / PXPAR_INTEGCHECK=1: threaded into the particles, result kept, restored, original, compared byte for byte (PXPAR_INTEGBREAK leaves
// out particle 0, to test the check). PXPAR_INTEGTIME=1: original and threaded on alternating calls, both timed.
#define DI_FN     R273(0x286360)
#define DI_SITE   R273(0x2864A6)
typedef void (__fastcall *integ_fn)(void* fl, void* edx, Parts* parts);
static integ_fn g_iorig; static int g_ion, g_icheck, g_ibreak;
static double g_it_t[2], g_it_n[2]; static unsigned long g_it_flip, g_ipar, g_iser, g_ichecked, g_ibad; static DWORD g_ilog;
static const unsigned char* g_ifl; static unsigned char* g_ipd; static unsigned g_in, g_im;
static unsigned char* g_isnap; static unsigned char* g_iref; static unsigned g_icap;

// the original's loop for cnt particles from p0 (its prologue first: f on the x87 stack below the loop's values, as in the original)
static void integ_range(const unsigned char* fl, unsigned char* p0, unsigned cnt)
{
    if (!cnt) return;
    __asm {
        mov     ecx, fl
        mov     edx, p0
        mov     ebx, cnt
        fld     dword ptr [ecx+34h]
        fmul    dword ptr [ecx+10h]
        fld1
        fcom    st(1)
        fnstsw  ax
        test    ah, 41h
        jne     zero
        fsubrp  st(1), st
        jmp     next
    zero:
        fstp    st(1)
        fstp    st(0)
        fldz
    next:
        fld     dword ptr [ecx+20h]
        fld     dword ptr [ecx+24h]
        fld     dword ptr [ecx+28h]
        fld     dword ptr [ecx+68h]
        fld     dword ptr [edx+24h]
        fmul    st, st(1)
        fld     dword ptr [edx+28h]
        fmul    st, st(2)
        fld     dword ptr [edx+2Ch]
        fmulp   st(3), st
        fxch    st(1)
        faddp   st(5), st
        faddp   st(3), st
        faddp   st(1), st
        fld     dword ptr [ecx+68h]
        fld     dword ptr [edx+30h]
        fmul    st, st(1)
        fld     dword ptr [edx+34h]
        fmul    st, st(2)
        fld     dword ptr [edx+38h]
        fmulp   st(3), st
        fxch    st(1)
        faddp   st(5), st
        faddp   st(3), st
        faddp   st(1), st
        fld     dword ptr [edx+10h]
        fstp    dword ptr [edx+3Ch]
        fld     dword ptr [edx+14h]
        fstp    dword ptr [edx+40h]
        fld     dword ptr [edx+18h]
        fstp    dword ptr [edx+44h]
        fld     dword ptr [ecx+10h]
        fld     st(0)
        fmulp   st(4), st
        fmul    st(2), st
        fmulp   st(1), st
        fld     dword ptr [edx+10h]
        faddp   st(3), st
        fxch    st(2)
        fstp    dword ptr [edx+10h]
        fadd    dword ptr [edx+14h]
        fstp    dword ptr [edx+14h]
        fadd    dword ptr [edx+18h]
        fstp    dword ptr [edx+18h]
        fld     dword ptr [edx+10h]
        fmul    st, st(1)
        fstp    dword ptr [edx+10h]
        fld     dword ptr [edx+14h]
        fmul    st, st(1)
        fstp    dword ptr [edx+14h]
        fld     dword ptr [edx+18h]
        fmul    st, st(1)
        fstp    dword ptr [edx+18h]
        fld     dword ptr [ecx+50h]
        fld     dword ptr [ecx+10h]
        fld     dword ptr [edx+18h]
        fld     dword ptr [edx+14h]
        fld     dword ptr [edx+10h]
        fmul    st, st(0)
        fld     st(1)
        fmulp   st(2), st
        faddp   st(1), st
        fld     st(1)
        fmulp   st(2), st
        faddp   st(1), st
        fsqrt
        fmulp   st(1), st
        fcom    st(1)
        fnstsw  ax
        test    ah, 41h
        jne     nolimit
        fdivp   st(1), st
        fld     dword ptr [edx+10h]
        fmul    st, st(1)
        fstp    dword ptr [edx+10h]
        fld     dword ptr [edx+14h]
        fmul    st, st(1)
        fstp    dword ptr [edx+14h]
        fmul    dword ptr [edx+18h]
        fstp    dword ptr [edx+18h]
        jmp     step
    nolimit:
        fstp    st(0)
        fstp    st(0)
    step:
        add     edx, 6Ch
        sub     ebx, 1
        jnz     next
        fstp    st(0)
    }
}
static void ph_integ(unsigned c)
{
    unsigned a = (unsigned)((unsigned long long)g_in * c / g_im), b = (unsigned)((unsigned long long)g_in * (c + 1) / g_im);
    if (g_ibreak && a == 0 && b > 0) a = 1;                             // PXPAR_INTEGBREAK: particle 0 left out
    integ_range(g_ifl, g_ipd + (size_t)a * DY_STRIDE, b - a);
}
static int run_integ(const unsigned char* fl, Parts* parts)
{
    unsigned n = parts->n;
    int threads = g_ctl->threads; if (threads > DY_MAXW) threads = DY_MAXW;
    if (threads < 2 || n < 1024 || !parts->data) return 0;
    { unsigned short cw; __asm { fnstcw cw } g_cw = cw; g_csr = _mm_getcsr(); }
    int helpers = threads - 1; ensure_pool(helpers); if (helpers > g_nw) helpers = g_nw;
    unsigned m = 2 * (unsigned)threads; if (m > DY_MAXF) m = DY_MAXF;
    g_ifl = fl; g_ipd = parts->data; g_in = n; g_im = m;
    phase(ph_integ, helpers, 7, m);
    return 1;
}
static void __fastcall di_hook(void* fl, void* edx, Parts* parts)
{
    if (!g_ctl->enabled || InterlockedCompareExchange(&g_busy, 1, 0) != 0) { g_iorig(fl, NULL, parts); return; }
    if (g_itime) {                                                      // alternating calls original / threaded (the same result), timed
        LARGE_INTEGER a, b; int thr = (int)(g_it_flip++ & 1); QueryPerformanceCounter(&a);
        int done = thr && run_integ((const unsigned char*)fl, parts); if (!done) g_iorig(fl, NULL, parts);
        QueryPerformanceCounter(&b);
        if ((done || !thr) && parts->n >= 1024) { g_it_t[thr] += (double)(b.QuadPart - a.QuadPart) / g_qpf; g_it_n[thr] += 1; }
        if (g_it_n[0] >= 500 && g_it_n[1] >= 500) {
            logf_("par/integ: time: original %.1f us, threaded %.1f us per call (%.0f / %.0f calls of 1024+ particles, interleaved)", g_it_t[0] / g_it_n[0], g_it_t[1] / g_it_n[1], g_it_n[0], g_it_n[1]);
            g_it_t[0] = g_it_t[1] = g_it_n[0] = g_it_n[1] = 0;
        }
    } else if (g_icheck) {
        unsigned n = parts->n, bytes = n * DY_STRIDE; int ran = 0;
        if (n >= 1024 && grow((void**)&g_isnap, &g_icap, bytes, 1)) {
            static unsigned cap_r; if (grow((void**)&g_iref, &cap_r, bytes, 1)) {
                memcpy(g_isnap, parts->data, bytes);
                if (run_integ((const unsigned char*)fl, parts)) { memcpy(g_iref, parts->data, bytes); memcpy(parts->data, g_isnap, bytes); ran = 1; }
            }
        }
        g_iorig(fl, NULL, parts);                                       // the real result
        if (ran) {
            unsigned bad = 0, first = 0;
            for (unsigned q = 0; q < n; ++q) if (memcmp(g_iref + (size_t)q * DY_STRIDE, parts->data + (size_t)q * DY_STRIDE, DY_STRIDE)) { if (!bad++) first = q; }
            ++g_ichecked; if (bad && g_ibad++ < 5) logf_("par/integ: MISMATCH: %u of %u particles differ (first: particle %u)", bad, n, first);
        } else ++g_iser;
        DWORD now = GetTickCount();
        if (now - g_ilog > 5000) { g_ilog = now; logf_("par/integ: check: %lu integration passes compared, %lu mismatches, %lu too small", g_ichecked, g_ibad, g_iser); }
    } else {
        if (g_ion && run_integ((const unsigned char*)fl, parts)) ++g_ipar; else { g_iorig(fl, NULL, parts); ++g_iser; }
        DWORD now = GetTickCount();
        if (now - g_ilog > 30000) { g_ilog = now; logf_("par/integ: integration pass %lu calls threaded, %lu serial (small)", g_ipar, g_iser); }
    }
    release_pool();                                                     // end of the dynamics step
    InterlockedExchange(&g_busy, 0);
}
static void di_install(unsigned char* base, const char* dir)
{
    unsigned char* site = base + DI_SITE;
    static const unsigned char s_fn[] = { 0xD9, 0x41, 0x34, 0xD8, 0x49, 0x10, 0xD9, 0xE8 };   // fld [ecx+34h] ; fmul [ecx+10h] ; fld1
    static const unsigned char s_loop[] = { 0xD9, 0x41, 0x20, 0x0F, 0xB7, 0xD6, 0xD9, 0x41, 0x24 };   // 0x28638D: fld [ecx+20h] ; movzx edx,si ; fld [ecx+24h]
    // 2.7.3.57 (frame pointer: everything 3 bytes later at the start): the same operations; its speed is |v|^2 = (vy^2 + vx^2) + vz^2 where 2.7.3.50 has
    // (vx^2 + vy^2) + vz^2, the same value (an add of two values is exact under exchange), so integ_range serves both
    int b57 = par_273_fp();
    unsigned o_fn = b57 ? 3 : 0, o_loop = b57 ? 0x31 : 0x2D, o_sqrt = b57 ? 0xE1 : 0xDB, o_ret = b57 ? 0x11C : 0x117;
    if (site[0] != 0xE8 || DI_SITE + 5 + *(int*)(site + 1) != DI_FN || memcmp(base + DI_FN + o_fn, s_fn, sizeof(s_fn)) || memcmp(base + DI_FN + o_loop, s_loop, sizeof(s_loop))
        || base[DI_FN + o_sqrt] != 0xD9 || base[DI_FN + o_sqrt + 1] != 0xFA || base[DI_FN + o_ret] != 0xC2 || base[DI_FN + o_ret + 1] != 0x04) {     // fsqrt ; ret 4
        logf_("par/integ: code signature mismatch - integration pass stays serial"); return;
    }
    char p[MAX_PATH * 2]; snprintf(p, sizeof(p), "%spar_integcheck.txt", dir);
    g_icheck = GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES || GetEnvironmentVariableA("PXPAR_INTEGCHECK", NULL, 0) > 0;
    g_ibreak = GetEnvironmentVariableA("PXPAR_INTEGBREAK", NULL, 0) > 0;
    snprintf(p, sizeof(p), "%spar_nointeg.txt", dir);
    g_ion = GetFileAttributesA(p) == INVALID_FILE_ATTRIBUTES && GetEnvironmentVariableA("PXPAR_NOINTEG", NULL, 0) == 0;
    if (!g_ion && !g_icheck && !g_itime) { logf_("par/integ: par_nointeg.txt present - integration pass stays serial"); return; }
    g_iorig = (integ_fn)(base + DI_FN);
    DWORD old; VirtualProtect(site, 5, PAGE_EXECUTE_READWRITE, &old);
    *(int*)(site + 1) = (int)((unsigned char*)di_hook - (site + 5));
    VirtualProtect(site, 5, old, &old); FlushInstructionCache(GetCurrentProcess(), site, 5);
    g_ihooked = 1;
    logf_(g_icheck ? "par/integ: VERIFICATION mode: the original integration pass runs, the threaded one is compared with it" : "par/integ: integration pass threaded");
}

void par_273_dyn_install(unsigned char* base, const char* dir)
{
    static const unsigned char sig[DY_LEN] = {
        0x8B, 0x44, 0x24, 0x08, 0xD9, 0x41, 0x5C, 0xD8, 0x49, 0x44, 0x53, 0x55, 0x56, 0x8B, 0x74, 0x24, 0x10, 0x57, 0x8B, 0x78, 0x08, 0x33, 0xC0, 0x66, 0x39,
        0x46, 0x02, 0x76, 0x1A, 0xD9, 0xEE, 0x8B, 0x5E, 0x04, 0x0F, 0xB7, 0xD0, 0x6B, 0xD2, 0x6C, 0x83, 0xC0, 0x01, 0xD9, 0x54, 0x1A, 0x1C, 0x66, 0x3B, 0x46,
        0x02, 0x72, 0xEA, 0xDD, 0xD8, 0x33, 0xED, 0x66, 0x39, 0x6E, 0x02, 0x76, 0x6F, 0x0F, 0xB7, 0x07, 0x0F, 0xB7, 0xD5, 0x6B, 0xD2, 0x6C, 0x03, 0x56, 0x04,
        0x83, 0xC7, 0x02, 0x66, 0x85, 0xC0, 0x74, 0x52, 0x0F, 0xB7, 0xD8, 0x0F, 0xB7, 0x07, 0xD9, 0x42, 0x04, 0x6B, 0xC0, 0x6C, 0x03, 0x46, 0x04, 0x83, 0xC7,
        0x02, 0x83, 0xEB, 0x01, 0xD8, 0x60, 0x04, 0xD9, 0x42, 0x08, 0xD8, 0x60, 0x08, 0xD9, 0x42, 0x0C, 0xD8, 0x60, 0x0C, 0xD9, 0xC1, 0xDE, 0xCA, 0xD9, 0xC2,
        0xDE, 0xCB, 0xD9, 0xC9, 0xDE, 0xC2, 0xDC, 0xC8, 0xDE, 0xC1, 0xD8, 0x49, 0x64, 0xD8, 0x69, 0x58, 0xD9, 0xC0, 0xD8, 0xC9, 0xDE, 0xC9, 0xD8, 0xC9, 0xD9,
        0x42, 0x1C, 0xD8, 0xC1, 0xD9, 0x5A, 0x1C, 0xD8, 0x40, 0x1C, 0xD9, 0x58, 0x1C, 0x75, 0xB1, 0x83, 0xC5, 0x01, 0x66, 0x3B, 0x6E, 0x02, 0x72, 0x91, 0x33,
        0xD2, 0x66, 0x39, 0x56, 0x02, 0x76, 0x22, 0xD9, 0x41, 0x58, 0x0F, 0xB7, 0xC2, 0x6B, 0xC0, 0x6C, 0xDC, 0xC8, 0xD8, 0xC9, 0xD8, 0x49, 0x58, 0x03, 0x46,
        0x04, 0x83, 0xC2, 0x01, 0xD8, 0x40, 0x1C, 0xD9, 0x58, 0x1C, 0x66, 0x3B, 0x56, 0x02, 0x72, 0xDE, 0x5F, 0xDD, 0xD8, 0x5E, 0x5D, 0x5B, 0xC2, 0x08, 0x00 };
    static const unsigned char fsig[DF_LEN] = {
        0x83, 0xEC, 0x14, 0xD9, 0x41, 0x48, 0x8B, 0x44, 0x24, 0x1C, 0xD8, 0x49, 0x5C, 0x53, 0x8B, 0x58, 0x08, 0x55, 0xD9, 0x5C, 0x24, 0x08, 0x56, 0xD9, 0x41,
        0x4C, 0x57, 0xD8, 0x49, 0x3C, 0x8B, 0x7C, 0x24, 0x28, 0x33, 0xF6, 0x66, 0x39, 0x77, 0x02, 0xD8, 0x49, 0x5C, 0xD9, 0x5C, 0x24, 0x14, 0xD9, 0xEE, 0x76,
        0x3C, 0x0F, 0xB7, 0xD6, 0x6B, 0xD2, 0x6C, 0x03, 0x57, 0x04, 0xD9, 0x52, 0x2C, 0xD9, 0x52, 0x28, 0xD9, 0x52, 0x24, 0xD9, 0x52, 0x38, 0xD9, 0x52, 0x34,
        0xD9, 0x52, 0x30, 0xD9, 0x42, 0x1C, 0xD8, 0x61, 0x38, 0xD8, 0x49, 0x40, 0xD9, 0x52, 0x20, 0xD8, 0xD9, 0xDF, 0xE0, 0xF6, 0xC4, 0x05, 0x7A, 0x03, 0xD9,
        0x52, 0x20, 0x83, 0xC6, 0x01, 0x66, 0x3B, 0x77, 0x02, 0x72, 0xC4, 0xD9, 0xE8, 0x33, 0xED, 0x66, 0x39, 0x6F, 0x02, 0x0F, 0x86, 0x78, 0x01, 0x00, 0x00,
        0x0F, 0xB7, 0x03, 0x0F, 0xB7, 0xF5, 0x6B, 0xF6, 0x6C, 0x03, 0x77, 0x04, 0x83, 0xC3, 0x02, 0x66, 0x85, 0xC0, 0x0F, 0x84, 0x53, 0x01, 0x00, 0x00, 0x0F,
        0xB7, 0xD0, 0x89, 0x54, 0x24, 0x2C, 0x0F, 0xB7, 0x13, 0xD9, 0x46, 0x04, 0x6B, 0xD2, 0x6C, 0x03, 0x57, 0x04, 0x83, 0xC3, 0x02, 0xD8, 0x62, 0x04, 0xD9,
        0x46, 0x08, 0xD8, 0x62, 0x08, 0xD9, 0x46, 0x0C, 0xD8, 0x62, 0x0C, 0xD9, 0xC0, 0xD8, 0xC9, 0xD9, 0xC2, 0xD8, 0xCB, 0xDE, 0xC1, 0xD9, 0xC3, 0xD8, 0xCC,
        0xDE, 0xC1, 0xD8, 0x49, 0x64, 0xD9, 0xC5, 0xDD, 0xE9, 0xDF, 0xE0, 0xF6, 0xC4, 0x44, 0x0F, 0x8B, 0x77, 0x01, 0x00, 0x00, 0xDD, 0xDD, 0xD9, 0xCC, 0xD9,
        0xFA, 0xD9, 0x41, 0x54, 0xD8, 0xE1, 0xD9, 0xC4, 0xD8, 0xF2, 0xD8, 0x49, 0x58, 0xD9, 0x41, 0x54, 0xDC, 0xC0, 0xDE, 0xE9, 0xDE, 0xC2, 0xD9, 0x42, 0x20,
        0xD8, 0x46, 0x20, 0xDE, 0xCA, 0xD9, 0xC9, 0xD8, 0x4C, 0x24, 0x10, 0xDC, 0xCB, 0xDC, 0xCA, 0xDE, 0xCD, 0xD9, 0x41, 0x60, 0xDC, 0xCB, 0xDC, 0xCA, 0xDE,
        0xCD, 0xD9, 0xC3, 0xD8, 0x72, 0x1C, 0xD9, 0xC3, 0xD8, 0xC9, 0xD9, 0xC3, 0xD8, 0xCA, 0xD9, 0x5C, 0x24, 0x1C, 0xD9, 0xC6, 0xDE, 0xCA, 0xD8, 0x46, 0x24,
        0xD9, 0x5E, 0x24, 0xD9, 0x46, 0x28, 0xD8, 0x44, 0x24, 0x1C, 0xD9, 0x5E, 0x28, 0xD8, 0x46, 0x2C, 0xD9, 0x5E, 0x2C, 0xD9, 0xC3, 0xD8, 0x76, 0x1C, 0xD9,
        0xC0, 0xDE, 0xCC, 0xDC, 0xCA, 0xDE, 0xCD, 0xD9, 0x42, 0x24, 0xDE, 0xE3, 0xD9, 0xCA, 0xD9, 0x5A, 0x24, 0xD8, 0x6A, 0x28, 0xD9, 0x5A, 0x28, 0xD9, 0x42,
        0x2C, 0xDE, 0xE3, 0xD9, 0xCA, 0xD9, 0x5A, 0x2C, 0xD9, 0xC9, 0xD8, 0x4C, 0x24, 0x14, 0xD9, 0x42, 0x10, 0xD8, 0x66, 0x10, 0xD9, 0x42, 0x14, 0xD8, 0x66,
        0x14, 0xD9, 0x42, 0x18, 0xD8, 0x66, 0x18, 0xD9, 0x41, 0x60, 0xDC, 0xCB, 0xDC, 0xCA, 0xDE, 0xC9, 0xD9, 0xCA, 0xD8, 0xCB, 0xD9, 0xC9, 0xD8, 0xCB, 0xD9,
        0xCA, 0xDE, 0xCB, 0xD9, 0xC3, 0xD8, 0x72, 0x1C, 0xD9, 0xC1, 0xD8, 0xC9, 0xD9, 0xC3, 0xD8, 0xCA, 0xD9, 0xC5, 0xDE, 0xCB, 0xD9, 0x46, 0x30, 0xDE, 0xC2,
        0xD9, 0xC9, 0xD9, 0x5E, 0x30, 0xD8, 0x46, 0x34, 0xD9, 0x5E, 0x34, 0xD8, 0x46, 0x38, 0xD9, 0x5E, 0x38, 0xD9, 0xC3, 0xD8, 0x76, 0x1C, 0xD9, 0xC0, 0xDE,
        0xCA, 0xDC, 0xCA, 0xDE, 0xCB, 0xD8, 0x6A, 0x30, 0xD9, 0x5A, 0x30, 0xD8, 0x6A, 0x34, 0xD9, 0x5A, 0x34, 0xD8, 0x6A, 0x38, 0xD9, 0x5A, 0x38, 0xD9, 0xEE,
        0xD9, 0xC9, 0x83, 0x6C, 0x24, 0x2C, 0x01, 0x0F, 0x85, 0xB4, 0xFE, 0xFF, 0xFF, 0x83, 0xC5, 0x01, 0x66, 0x3B, 0x6F, 0x02, 0x0F, 0x82, 0x88, 0xFE, 0xFF,
        0xFF, 0x33, 0xC9, 0xDD, 0xD9, 0x66, 0x39, 0x4F, 0x02, 0x76, 0x48, 0xD9, 0xC0, 0x0F, 0xB7, 0xC1, 0x6B, 0xC0, 0x6C, 0x03, 0x47, 0x04, 0x83, 0xC1, 0x01,
        0xD8, 0x70, 0x1C, 0xD9, 0xC0, 0xD8, 0x48, 0x24, 0xD9, 0x58, 0x24, 0xD9, 0x40, 0x28, 0xD8, 0xC9, 0xD9, 0x58, 0x28, 0xD8, 0x48, 0x2C, 0xD9, 0x58, 0x2C,
        0xD9, 0xC0, 0xD8, 0x70, 0x1C, 0xD9, 0xC0, 0xD8, 0x48, 0x30, 0xD9, 0x58, 0x30, 0xD9, 0x40, 0x34, 0xD8, 0xC9, 0xD9, 0x58, 0x34, 0xD8, 0x48, 0x38, 0xD9,
        0x58, 0x38, 0x66, 0x3B, 0x4F, 0x02, 0x72, 0xB8, 0x5F, 0xDD, 0xD8, 0x5E, 0x5D, 0x5B, 0x83, 0xC4, 0x14, 0xC2, 0x08, 0x00, 0xDD, 0xD8, 0xDD, 0xDA, 0xDD,
        0xD8, 0xDD, 0xD8, 0xEB, 0x80, 0xCC, 0xCC, 0xCC
    };
    // 2.7.3.57: the density pass 0x20AB40 and the force pass 0x20AC30 with its skip path (no relocated dwords inside, so the bytes do not depend on where
    // the core is loaded). Their operations were compared one by one with 2.7.3.50: w, the self term, K2, r2 and S are associated differently (g_57).
    static const unsigned char sig57[] = {
    0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x0C, 0xD9, 0x41, 0x5C, 0xD8, 0x49, 0x44, 0x53, 0x56, 0x8B, 0x75, 0x08, 0x57, 0x8B, 0x78, 0x08, 0x33, 0xD2, 0x33, 0xC0,
    0x66, 0x3B, 0x56, 0x02, 0x73, 0x18, 0xD9, 0xEE, 0x8B, 0x5E, 0x04, 0x0F, 0xB7, 0xD0, 0x6B, 0xD2, 0x6C, 0x40, 0xD9, 0x54, 0x1A, 0x1C, 0x66, 0x3B, 0x46,
    0x02, 0x72, 0xEC, 0xDD, 0xD8, 0x33, 0xC0, 0x33, 0xD2, 0x89, 0x45, 0x08, 0x66, 0x3B, 0x56, 0x02, 0x73, 0x78, 0x0F, 0xB7, 0x1F, 0x0F, 0xB7, 0xD0, 0x6B,
    0xD2, 0x6C, 0x03, 0x56, 0x04, 0x89, 0x5D, 0x0C, 0x33, 0xDB, 0x83, 0xC7, 0x02, 0x66, 0x3B, 0x5D, 0x0C, 0x74, 0x54, 0x0F, 0xB7, 0x5D, 0x0C, 0x0F, 0xB7,
    0x07, 0xD9, 0x42, 0x04, 0x6B, 0xC0, 0x6C, 0x03, 0x46, 0x04, 0x83, 0xC7, 0x02, 0x4B, 0xD8, 0x60, 0x04, 0xD9, 0x42, 0x08, 0xD8, 0x60, 0x08, 0xD9, 0x42,
    0x0C, 0xD8, 0x60, 0x0C, 0xD9, 0xC1, 0xDE, 0xCA, 0xD9, 0xC2, 0xDE, 0xCB, 0xD9, 0xC9, 0xDE, 0xC2, 0xDC, 0xC8, 0xDE, 0xC1, 0xD8, 0x49, 0x64, 0xD8, 0x69,
    0x58, 0xD9, 0xC0, 0xD8, 0xCA, 0xD8, 0xC9, 0xDE, 0xC9, 0xD9, 0x42, 0x1C, 0xD8, 0xC1, 0xD9, 0x5A, 0x1C, 0xD8, 0x40, 0x1C, 0xD9, 0x58, 0x1C, 0x75, 0xB3,
    0x8B, 0x45, 0x08, 0x40, 0x89, 0x45, 0x08, 0x66, 0x3B, 0x46, 0x02, 0x72, 0x88, 0x33, 0xC0, 0x33, 0xD2, 0x66, 0x3B, 0x46, 0x02, 0x73, 0x21, 0x0F, 0xB7,
    0xC2, 0xD9, 0xC0, 0xD8, 0x49, 0x58, 0x6B, 0xC0, 0x6C, 0xD8, 0x49, 0x58, 0xD8, 0x49, 0x58, 0x03, 0x46, 0x04, 0x42, 0xD8, 0x40, 0x1C, 0xD9, 0x58, 0x1C,
    0x66, 0x3B, 0x56, 0x02, 0x72, 0xDF, 0x5F, 0xDD, 0xD8, 0x5E, 0x5B, 0x5D, 0xC2, 0x08, 0x00
    };
    static const unsigned char fsig57[] = {
    0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x14, 0xD9, 0x41, 0x48, 0x8B, 0x45, 0x0C, 0xD8, 0x49, 0x5C, 0x53, 0x8B, 0x58, 0x08, 0x56, 0xD9, 0x5D, 0xFC, 0x57, 0xD9,
    0x41, 0x3C, 0x8B, 0x7D, 0x08, 0xD8, 0x49, 0x5C, 0x33, 0xD2, 0x33, 0xF6, 0xD8, 0x49, 0x4C, 0xD9, 0x5D, 0xF8, 0xD9, 0xEE, 0x66, 0x3B, 0x57, 0x02, 0x73,
    0x3A, 0x0F, 0xB7, 0xD6, 0x6B, 0xD2, 0x6C, 0x03, 0x57, 0x04, 0xD9, 0x52, 0x2C, 0xD9, 0x52, 0x28, 0xD9, 0x52, 0x24, 0xD9, 0x52, 0x38, 0xD9, 0x52, 0x34,
    0xD9, 0x52, 0x30, 0xD9, 0x42, 0x1C, 0xD8, 0x61, 0x38, 0xD8, 0x49, 0x40, 0xD9, 0x52, 0x20, 0xD8, 0xD9, 0xDF, 0xE0, 0xF6, 0xC4, 0x05, 0x7A, 0x03, 0xD9,
    0x52, 0x20, 0x46, 0x66, 0x3B, 0x77, 0x02, 0x72, 0xC6, 0xD9, 0xE8, 0x33, 0xC0, 0xC7, 0x45, 0x0C, 0x00, 0x00, 0x00, 0x00, 0x66, 0x3B, 0x47, 0x02, 0x0F,
    0x83, 0x77, 0x01, 0x00, 0x00, 0x0F, 0xB7, 0x75, 0x0C, 0x0F, 0xB7, 0x03, 0x6B, 0xF6, 0x6C, 0x03, 0x77, 0x04, 0x33, 0xD2, 0x83, 0xC3, 0x02, 0x66, 0x3B,
    0xD0, 0x0F, 0x84, 0x4B, 0x01, 0x00, 0x00, 0x89, 0x45, 0x08, 0x0F, 0xB7, 0x13, 0xD9, 0x46, 0x04, 0x6B, 0xD2, 0x6C, 0x03, 0x57, 0x04, 0x83, 0xC3, 0x02,
    0xD8, 0x62, 0x04, 0xD9, 0x46, 0x08, 0xD8, 0x62, 0x08, 0xD9, 0x46, 0x0C, 0xD8, 0x62, 0x0C, 0xD9, 0xC1, 0xD8, 0xCA, 0xD9, 0xC3, 0xD8, 0xCC, 0xDE, 0xC1,
    0xD9, 0xC1, 0xD8, 0xCA, 0xDE, 0xC1, 0xD8, 0x49, 0x64, 0xD9, 0xC0, 0xD9, 0xC6, 0xDA, 0xE9, 0xDF, 0xE0, 0xF6, 0xC4, 0x44, 0x0F, 0x8B, 0x74, 0x01, 0x00,
    0x00, 0xDD, 0xDD, 0xD9, 0xCC, 0xD9, 0xFA, 0xD9, 0x41, 0x54, 0xD8, 0xE1, 0xD9, 0xC4, 0xD8, 0xF2, 0xD8, 0x49, 0x58, 0xD9, 0x41, 0x54, 0xDC, 0xC0, 0xDE,
    0xE9, 0xDE, 0xC2, 0xD9, 0xC9, 0xD8, 0x4D, 0xFC, 0xD9, 0x42, 0x20, 0xD8, 0x46, 0x20, 0xDE, 0xC9, 0xDC, 0xCB, 0xDC, 0xCA, 0xDE, 0xCD, 0xD9, 0x41, 0x60,
    0xDC, 0xCB, 0xDC, 0xCA, 0xDE, 0xCD, 0xD9, 0xC3, 0xD8, 0x72, 0x1C, 0xD9, 0xC3, 0xD8, 0xC9, 0xD9, 0xC3, 0xD8, 0xCA, 0xD9, 0x5D, 0xF0, 0xD9, 0xC6, 0xDE,
    0xCA, 0xD8, 0x46, 0x24, 0xD9, 0x5E, 0x24, 0xD9, 0x46, 0x28, 0xD8, 0x45, 0xF0, 0xD9, 0x5E, 0x28, 0xD8, 0x46, 0x2C, 0xD9, 0x5E, 0x2C, 0xD9, 0xC3, 0xD8,
    0x76, 0x1C, 0xD9, 0xC0, 0xDE, 0xCC, 0xDC, 0xCA, 0xDE, 0xCD, 0xD9, 0x42, 0x24, 0xDE, 0xE3, 0xD9, 0xCA, 0xD9, 0x5A, 0x24, 0xD8, 0x6A, 0x28, 0xD9, 0x5A,
    0x28, 0xD9, 0x42, 0x2C, 0xDE, 0xE3, 0xD9, 0xCA, 0xD9, 0x5A, 0x2C, 0xD9, 0xC9, 0xD8, 0x4D, 0xF8, 0xD9, 0x42, 0x10, 0xD8, 0x66, 0x10, 0xD9, 0x42, 0x14,
    0xD8, 0x66, 0x14, 0xD9, 0x42, 0x18, 0xD8, 0x66, 0x18, 0xD9, 0x41, 0x60, 0xDC, 0xCB, 0xDC, 0xCA, 0xDE, 0xC9, 0xD9, 0xCA, 0xD8, 0xCB, 0xD9, 0xC9, 0xD8,
    0xCB, 0xD9, 0xCA, 0xDE, 0xCB, 0xD9, 0xC3, 0xD8, 0x72, 0x1C, 0xD9, 0xC1, 0xD8, 0xC9, 0xD9, 0xC3, 0xD8, 0xCA, 0xD9, 0xC5, 0xDE, 0xCB, 0xD9, 0x46, 0x30,
    0xDE, 0xC2, 0xD9, 0xC9, 0xD9, 0x5E, 0x30, 0xD8, 0x46, 0x34, 0xD9, 0x5E, 0x34, 0xD8, 0x46, 0x38, 0xD9, 0x5E, 0x38, 0xD9, 0xC3, 0xD8, 0x76, 0x1C, 0xD9,
    0xC0, 0xDE, 0xCA, 0xDC, 0xCA, 0xDE, 0xCB, 0xD8, 0x6A, 0x30, 0xD9, 0x5A, 0x30, 0xD8, 0x6A, 0x34, 0xD9, 0x5A, 0x34, 0xD8, 0x6A, 0x38, 0xD9, 0x5A, 0x38,
    0xD9, 0xEE, 0xD9, 0xC9, 0xFF, 0x4D, 0x08, 0x0F, 0x85, 0xB8, 0xFE, 0xFF, 0xFF, 0x8B, 0x45, 0x0C, 0x40, 0x89, 0x45, 0x0C, 0x66, 0x3B, 0x47, 0x02, 0x0F,
    0x82, 0x89, 0xFE, 0xFF, 0xFF, 0x33, 0xD2, 0xDD, 0xD9, 0x33, 0xC9, 0x66, 0x3B, 0x57, 0x02, 0x73, 0x46, 0xD9, 0xC0, 0x0F, 0xB7, 0xC1, 0x6B, 0xC0, 0x6C,
    0x03, 0x47, 0x04, 0x41, 0xD8, 0x70, 0x1C, 0xD9, 0xC0, 0xD8, 0x48, 0x24, 0xD9, 0x58, 0x24, 0xD9, 0x40, 0x28, 0xD8, 0xC9, 0xD9, 0x58, 0x28, 0xD8, 0x48,
    0x2C, 0xD9, 0x58, 0x2C, 0xD9, 0xC0, 0xD8, 0x70, 0x1C, 0xD9, 0xC0, 0xD8, 0x48, 0x30, 0xD9, 0x58, 0x30, 0xD9, 0x40, 0x34, 0xD8, 0xC9, 0xD9, 0x58, 0x34,
    0xD8, 0x48, 0x38, 0xD9, 0x58, 0x38, 0x66, 0x3B, 0x4F, 0x02, 0x72, 0xBA, 0x5F, 0xDD, 0xD8, 0x5E, 0x5B, 0x8B, 0xE5, 0x5D, 0xC2, 0x08, 0x00, 0xDD, 0xD8,
    0xDD, 0xDA, 0xDD, 0xD8, 0xDD, 0xD8, 0xE9, 0x7C, 0xFF, 0xFF, 0xFF
    };
    unsigned char* site = base + DY_SITE; unsigned char* fsite = base + DF_SITE;
    g_57 = par_273_fp();
    const unsigned char* ds = g_57 ? sig57 : sig; size_t dn = g_57 ? sizeof(sig57) : sizeof(sig);
    const unsigned char* fs = g_57 ? fsig57 : fsig; size_t fn = g_57 ? sizeof(fsig57) : sizeof(fsig);
    if (memcmp(base + DY_FN, ds, dn) || site[0] != 0xE8 || DY_SITE + 5 + *(int*)(site + 1) != DY_FN
        || memcmp(base + DF_FN, fs, fn) || fsite[0] != 0xE8 || DF_SITE + 5 + *(int*)(fsite + 1) != DF_FN) {
        logf_("par/dyn: code signature mismatch - density and force passes stay serial"); return;
    }
    char p[MAX_PATH * 2];
    snprintf(p, sizeof(p), "%spar_dyncheck.txt", dir);
    g_check = GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES || GetEnvironmentVariableA("PXPAR_DYNCHECK", NULL, 0) > 0;
    { char v[8]; if (GetEnvironmentVariableA("PXPAR_DYNCHECK", v, sizeof(v)) > 0 && atoi(v) == 2) g_check = 2; }   // 2: the force pass only
    { SYSTEM_INFO si; GetSystemInfo(&si); g_ncpu = (int)si.dwNumberOfProcessors; }
    g_break = GetEnvironmentVariableA("PXPAR_DYNBREAK", NULL, 0) > 0;
    { char v[8]; if (GetEnvironmentVariableA("PXPAR_DYNTIME", v, sizeof(v)) > 0) g_time = atoi(v); LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_qpf = (double)f.QuadPart / 1e6; }
    g_itime = GetEnvironmentVariableA("PXPAR_INTEGTIME", NULL, 0) > 0;
    snprintf(p, sizeof(p), "%spar_nodyn.txt", dir);
    g_on = GetFileAttributesA(p) == INVALID_FILE_ATTRIBUTES && GetEnvironmentVariableA("PXPAR_NODYN", NULL, 0) == 0;
    if (!g_on && !g_check) { logf_("par/dyn: par_nodyn.txt present - density and force passes stay serial"); return; }
    g_orig = (dens_fn)(base + DY_FN);
    DWORD old;
    VirtualProtect(site, 5, PAGE_EXECUTE_READWRITE, &old);
    *(int*)(site + 1) = (int)((unsigned char*)dy_thunk - (site + 5));
    VirtualProtect(site, 5, old, &old); FlushInstructionCache(GetCurrentProcess(), site, 5);
    g_forig = (dens_fn)(base + DF_FN);
    VirtualProtect(fsite, 5, PAGE_EXECUTE_READWRITE, &old);
    *(int*)(fsite + 1) = (int)((unsigned char*)df_thunk - (fsite + 5));
    VirtualProtect(fsite, 5, old, &old); FlushInstructionCache(GetCurrentProcess(), fsite, 5);
    logf_(g_check ? "par/dyn: VERIFICATION mode: the original density and force passes run, the threaded ones are compared with them" : "par/dyn: density and force passes threaded");
    di_install(base, dir);                                              // the integration pass that follows, on the same pool
}
