// par_273_coll.c - skips collision tests of the installed PhysX 2.7.3 core (Cryostasis) that cannot have an effect, with the original's exact result.
//
// The per-shape collision routine 0x28E5A0 handles one particle at a time; two of its lists are most of the collision time.
//
// Triangles. The call at 0x28EB83 runs 0x28F8C0 (thiscall: ecx = shape context; stack: particle state, triangle list {36-byte triangles: vertex, edge 1,
// edge 2; count}; ret 8), which calls the particle-triangle routine 0x28F080 (thiscall: ecx = context; stack: particle state, triangle; ret 8) for every
// triangle in order. 0x28F080 always does its full closest-point computation, and has an effect (contact calls, the state's flag word) only on a contact: the
// closest point within 2r (squared distance against 4 r^2, r = context +20) or the move of the particle (state +70 -> +7C) reaching the triangle. The call is
// redirected to a copy of that loop here, which calls 0x28F080 in the same order for every triangle except those whose bounding box is more than 3r from the
// box of the particle's move on some axis: those cannot come within 2r (a radius of margin; rounding errors are around 1e-6 of the coordinates). The box is
// recomputed after every call, as a contact can move the particle.
//
// Shapes (the list at 0x28E980: 0xC0-byte elements of small dynamic shapes; poses at +08 / +2C and +38 / +5C, local box +68..+7C). Per element the loop calls
// 0x28D310 (into the element's space, into a scratch buffer of the caller), 0x28FB10 (the test, on the buffer and element +A8) and 0x28E160 (the merge into the
// particle state). The three calls are redirected here; an element whose bounds (a sphere around each of its two positions, radius |centre| + |half size| of
// its local box, so the rotation is not needed) are more than 4r from the box of the particle's move skips all three. Measured: no element beyond 2r ever
// changed the state, and the scratch buffer carries nothing from one element to the next (every element test rerun on a copy of the state with the buffer
// filled with NaN, then zeros, gave the same state: 929 million tests, par_shapeshadow.txt), so skipping one changes nothing else.
//
// With NaN, or a radius that is not positive and finite, nothing is skipped; in mode Off every test runs. On with the hook (an empty par_notriskip.txt or
// PXPAR_NOTRISKIP=1 keeps every test; par_noshapeskip.txt / PXPAR_NOSHAPESKIP=1 skips triangles only). par_tricheck.txt (or PXPAR_TRICHECK=1): every test runs, and the ones that would be skipped are checked for any change
// of the particle state (and of the element, for shapes); logged, must stay 0. par_tristat.txt (or PXPAR_TRISTAT=1): every test runs, classified by distance.
//
// par_stillstat.txt (or PXPAR_STILLSTAT=1): a measurement for a possible Mode 3 settled-particle sleep (as Mafia II / Last Light), with any of the modes
// above and without changing the simulation. Every visit of the triangle loop is classified by the particle's move (state +70 -> +7C at the end of the
// loop) in radii, and whether any triangle call changed the state (a mesh contact); it counts the triangle tests the loop actually ran per class, so the
// share of the remaining mesh-collision work spent on particles in contact that hardly move can be read off. Logged every 5 s, for the last 5 s and in total.
//
// Mirror's Edge's bundled 2.8.0.7 core (par_280_coll_install, from par.c) has the same routines from the same source (docs/MIRRORS_EDGE_AUDIT.md): the
// per-shape routine 0x1B8830 (frame 0x158 + 4 registers, so its arguments sit at the same [esp+180h..] in its loops), the triangle loop 0x1B9970 (byte for
// byte 2.7.3.50's, call displacement included) -> 0x1B9130, transform 0x1B74E0, merge 0x1B83F0, tests 0x1BA480 / 0x1BA030 / 0x1B9BC0 for lists A / B / C,
// and the same element, particle-state and context offsets. It has three more shape lists, D / E / F (arguments +190h / +194h / +198h, tested before A / B / C
// with A's, B's and C's tests); they get the same skip.
#include <windows.h>
#include <string.h>
#include <stdlib.h>
#include <malloc.h>
#include <math.h>
#include <emmintrin.h>
#include <intrin.h>
#include "par_ctl.h"
#include "par_273.h"

extern void logf_(const char* fmt, ...);

#define TS_SITE  R273(0x28EB83)
#define TS_LOOP  R273(0x28F8C0)
#define TS_TRI   R273(0x28F080)
#define SH_XFORM_SITE R273(0x28E9AD)
#define SH_XFORM      R273(0x28D310)
#define SH_TEST_SITE  R273(0x28E9C3)
#define SH_TEST       R273(0x28FB10)
#define SH_MERGE_SITE R273(0x28E9D8)
#define SH_MERGE      R273(0x28E160)
// The two shape lists before it in 0x28E5A0 use the same 0xC0-byte elements, the same transform and merge, and their own tests (list A: 0x2903D0 on the
// element itself; list B: 0x28FF80 on element +A8). Same skip, same checks (2.7.3.50 / .28 only: the .57 sites are not mapped, so those lists stay as they are).
// The reach of a shape takes its motion in the step into account (shape_bounds): a shape that moves or turns can get a contact from its test far from
// where it is. Check mode in the demo, 2026-11-16: without that, lists A and B had 10-115 of 1.8 billion skipped tests per run that changed the state,
// all from shapes that moved 0.5 units or jumped; leaving out every shape that moved more than 0.1 units made it 0, but also slowed down scenes whose
// shapes all move (the simulator's falling boxes). With the motion in the reach all three lists are skipped in Exact too (list A was a Mode 3 only
// approximation before).
#define SA_XFORM_SITE R273(0x28E8C0)
#define SA_TEST_SITE  R273(0x28E8D0)
#define SA_TEST       R273(0x2903D0)
#define SA_MERGE_SITE R273(0x28E8E5)
#define SB_XFORM_SITE R273(0x28E930)
#define SB_TEST_SITE  R273(0x28E946)
#define SB_TEST       R273(0x28FF80)
#define SB_MERGE_SITE R273(0x28E95B)
#define SH_ELEM  0xC0
#define TS_STATE 0xA0                      // particle state bytes compared around a call
#define SH_STATE 0x200                     // particle state copied for the shadow experiment (the caller's locals from the state on)
#define SH_BUF   0x80                      // scratch buffer of the three shape calls
#define TS_NB    4                         // triangle gap classes: < 1.5 r, 1.5-2 r, 2-4 r, > 4 r
#define SH_NB    5                         // shape gap classes: < 2r, 2-3r, 3-4r, 4-8r, > 8r

typedef struct TriList { unsigned char* tri; unsigned count; } TriList;
typedef void (__fastcall *tri_fn)(void* ctx, void* edx, void* state, const void* tri);
typedef void (__fastcall *sh3_fn)(void* ctx, void* edx, void* a1, void* a2, void* a3);
typedef void (__fastcall *sh2_fn)(void* ctx, void* edx, void* a1, void* a2);
static tri_fn g_tri; static sh3_fn g_xform, g_merge; static sh2_fn g_test, g_testA, g_testB;
static volatile LONG g_bad_n;            // check mode: skipped elements that changed something (the first ones are logged in detail)
static volatile LONG g_bound_bad;          // check mode: cached shape reaches that differed from fresh ones (elem_bounds, list_box)
static int g_mode, g_shadow;               // mode 1 skip, 2 check, 3 statistics; g_shadow: the scratch-buffer experiment (with statistics)
static int g_bin_on;                       // triangle box cache (tb_for below): on once the per-record call is hooked
static volatile LONG g_bin_bad;            // check mode: triangles the loop tested that the box screen would have left out (must stay 0)

typedef struct Stat {
    unsigned long long calls, tris, max_tris, n[TS_NB], effect[TS_NB], skipped, bad;
    unsigned long long sh, sh_n[SH_NB], sh_effect[SH_NB], sh_skipped, sh_bad, shadow, shadow_bad[2];
    unsigned long long sl[6], sl_skipped[6], sl_bad[6];   // per shape list A, B, C (C = the list above); D, E, F in 2.8.0.7 only
    unsigned long long bin_calls, bin_builds, bin_visits; // triangle box cache (below): particle calls that used it, lists stored, triangles visited
    unsigned long long pad[6];                             // 448 bytes: whole cache lines, so threads never share one
} Stat;
static int g_nlists = 3;                                   // shape lists of the hooked core: 3 (2.7.3), 6 (2.8.0.7)
static const char* const list_name = "ABCDEF";
#define TS_SLOTS 64
static __declspec(align(64)) Stat g_stat[TS_SLOTS]; static volatile LONG g_nslot; static __declspec(thread) int t_slot = -1;
static volatile LONG g_log_lock; static DWORD g_last_log;
static Stat* my_stat(void) { if (t_slot < 0) { LONG i = InterlockedIncrement(&g_nslot) - 1; t_slot = i < TS_SLOTS ? (int)i : TS_SLOTS - 1; } return &g_stat[t_slot]; }

// Stillness statistics (par_stillstat.txt). Move classes in radii: < 0.02, 0.02-0.1, 0.1-0.5, 0.5-2, >= 2.
#define ST_NB 5
static int g_still;
typedef struct Still {
    unsigned long long visits[ST_NB], contact[ST_NB], tests[ST_NB], tests_contact[ST_NB], empty;
    unsigned long long axis_e6[ST_NB][3]; // contact visits: summed |move| per axis and class, in millionths of a radius (which axis gravity is on)
} Still;
static Still g_sst[TS_SLOTS], g_sst_prev;
static const char* const st_name[ST_NB] = { "< 0.02r", "0.02-0.1r", "0.1-0.5r", "0.5-2r", ">= 2r" };
static void still_sum(Still* s)
{
    memset(s, 0, sizeof(*s)); int n = g_nslot > TS_SLOTS ? TS_SLOTS : g_nslot;
    for (int i = 0; i < n; ++i) { const unsigned long long* a = (const unsigned long long*)&g_sst[i]; unsigned long long* b = (unsigned long long*)s;
        for (unsigned k = 0; k < sizeof(Still) / 8; ++k) b[k] += a[k]; }
}
static void still_line(const char* what, const Still* s)
{
    unsigned long long V = 0, T = 0; for (int c = 0; c < ST_NB; ++c) { V += s->visits[c]; T += s->tests[c]; }
    if (!V) { logf_("par/still: %s: no particle visits", what); return; }
    char buf[640], ax[400]; int p = 0, q = 0;
    double Vd = (double)V, Tt = T ? (double)T : 1;
    for (int c = 0; c < ST_NB; ++c) {
        p += _snprintf(buf + p, sizeof(buf) - p, "%s%s %.1f%% (contact %.1f%%)", c ? ", " : "", st_name[c], 100.0 * s->visits[c] / Vd, 100.0 * s->contact[c] / Vd);
        if (c < 3) { double n = s->contact[c] ? (double)s->contact[c] * 1e6 : 1;
            q += _snprintf(ax + q, sizeof(ax) - q, "%s%s x %.4f y %.4f z %.4f", c ? ", " : "", st_name[c], s->axis_e6[c][0] / n, s->axis_e6[c][1] / n, s->axis_e6[c][2] / n); }
    }
    logf_("par/still: %s: %llu visits (%llu with no candidate triangle); move %s", what, V, s->empty, buf);
    logf_("par/still: %s: %llu triangle tests run; resting candidates (contact, move < 0.02r): %.1f%% of visits, %.1f%% of tests; contact under 0.1r: %.1f%% of visits, "
          "%.1f%% of tests; mean |move| per axis in radii, contact visits: %s", what, T, 100.0 * s->contact[0] / Vd, 100.0 * s->tests_contact[0] / Tt,
          100.0 * (s->contact[0] + s->contact[1]) / Vd, 100.0 * (s->tests_contact[0] + s->tests_contact[1]) / Tt, ax);
}
static void still_report(void)          // under g_log_lock
{
    Still now, win; still_sum(&now);
    const unsigned long long* a = (const unsigned long long*)&now; const unsigned long long* b = (const unsigned long long*)&g_sst_prev; unsigned long long* w = (unsigned long long*)&win;
    for (unsigned k = 0; k < sizeof(Still) / 8; ++k) w[k] = a[k] - b[k];
    g_sst_prev = now;
    still_line("last 5 s", &win); still_line("total", &now);
}
static void still_count(const unsigned char* state, const unsigned char* before, float r, unsigned count, unsigned long long tests)
{
    Still* s = &g_sst[t_slot];                                             // tri_loop has called my_stat()
    const float* a = (const float*)(state + 0x70); const float* b = (const float*)(state + 0x7C);
    float d[3], m2 = 0; for (int k = 0; k < 3; ++k) { d[k] = b[k] - a[k]; m2 += d[k] * d[k]; }
    float m = r > 0 && r < 1e30f ? sqrtf(m2) / r : 1e30f;                  // NaN or no radius: the moving class
    int c = m < 0.02f ? 0 : m < 0.1f ? 1 : m < 0.5f ? 2 : m < 2 ? 3 : 4;
    int contact = count && memcmp(before, state, TS_STATE) != 0;
    s->visits[c]++; s->tests[c] += tests; if (!count) s->empty++;
    if (contact) {
        s->contact[c]++; s->tests_contact[c] += tests;
        if (c < 3) for (int k = 0; k < 3; ++k) s->axis_e6[c][k] += (unsigned long long)(fabsf(d[k]) / r * 1e6f);
    }
}

static void report(void)
{
    Stat s; memset(&s, 0, sizeof(s)); int n = g_nslot > TS_SLOTS ? TS_SLOTS : g_nslot;
    for (int i = 0; i < n; ++i) {
        const unsigned long long* a = (const unsigned long long*)&g_stat[i]; unsigned long long* b = (unsigned long long*)&s;
        for (unsigned k = 0; k < sizeof(Stat) / 8; ++k) b[k] += a[k];
    }
    s.max_tris = 0; for (int i = 0; i < n; ++i) if (g_stat[i].max_tris > s.max_tris) s.max_tris = g_stat[i].max_tris;
    double T = s.tris ? (double)s.tris : 1, H = s.sh ? (double)s.sh : 1;
    if (g_nlists == 6)
        logf_("par/shape: per list A / B / C / D / E / F: %llu / %llu / %llu / %llu / %llu / %llu tests, skipped %llu / %llu / %llu / %llu / %llu / %llu, of those changed "
              "something %llu / %llu / %llu / %llu / %llu / %llu", s.sl[0], s.sl[1], s.sl[2], s.sl[3], s.sl[4], s.sl[5], s.sl_skipped[0], s.sl_skipped[1], s.sl_skipped[2],
              s.sl_skipped[3], s.sl_skipped[4], s.sl_skipped[5], s.sl_bad[0], s.sl_bad[1], s.sl_bad[2], s.sl_bad[3], s.sl_bad[4], s.sl_bad[5]);
    else
        logf_("par/shape: per list A / B / C: %llu / %llu / %llu tests, skipped %llu / %llu / %llu, of those changed something %llu / %llu / %llu",
              s.sl[0], s.sl[1], s.sl[2], s.sl_skipped[0], s.sl_skipped[1], s.sl_skipped[2], s.sl_bad[0], s.sl_bad[1], s.sl_bad[2]);
    if (g_mode == 1) { extern volatile LONG g_jump_bad;
        logf_("par/tri: %llu triangle tests, %.1f%% skipped; %llu shape tests, %.1f%% skipped; element jumps that landed wrong: %ld", s.tris, 100.0 * s.skipped / T, s.sh, 100.0 * s.sh_skipped / H, g_jump_bad);
        if (g_bin_on) logf_("par/tri: box cache: %llu of %llu particle calls (%.1f%%), %.1f calls per stored list, %.1f of %.1f triangles visited per screened call",
                            s.bin_calls, s.calls, s.calls ? 100.0 * s.bin_calls / s.calls : 0, s.bin_builds ? (double)s.bin_calls / s.bin_builds : 0,
                            s.bin_calls ? (double)s.bin_visits / s.bin_calls : 0, s.calls ? T / s.calls : 0);
        return;
    }
    if (g_mode == 2) {
        logf_("par/tri: check: %llu triangle tests, %.1f%% would be skipped, %llu of those changed the particle state; %llu shape tests, %.1f%% would be skipped, "
              "%llu of those changed the state or the element; cached shape bounds or SSE triangle tests that differed: %ld; tested triangles the box screen left out: %ld "
              "(%llu particle calls checked against it)", s.tris, 100.0 * s.skipped / T, s.bad, s.sh, 100.0 * s.sh_skipped / H, s.sh_bad, g_bound_bad, g_bin_bad, s.bin_calls);
        return;
    }
    logf_("par/tri: %llu particle calls, %.1f triangles per call (max %llu); gap < 1.5r %.1f%% (%llu with an effect), 1.5-2r %.1f%% (%llu), 2-4r %.1f%% (%llu), > 4r %.1f%% (%llu)",
          s.calls, s.calls ? T / (double)s.calls : 0, s.max_tris, 100.0 * s.n[0] / T, s.effect[0], 100.0 * s.n[1] / T, s.effect[1], 100.0 * s.n[2] / T, s.effect[2],
          100.0 * s.n[3] / T, s.effect[3]);
    logf_("par/shape: %llu elements tested; gap < 2r %.1f%% (%llu with an effect), 2-3r %.1f%% (%llu), 3-4r %.1f%% (%llu), 4-8r %.1f%% (%llu), > 8r %.1f%% (%llu)",
          s.sh, 100.0 * s.sh_n[0] / H, s.sh_effect[0], 100.0 * s.sh_n[1] / H, s.sh_effect[1], 100.0 * s.sh_n[2] / H, s.sh_effect[2], 100.0 * s.sh_n[3] / H,
          s.sh_effect[3], 100.0 * s.sh_n[4] / H, s.sh_effect[4]);
    if (g_shadow) logf_("par/shape: shadow: %llu elements rerun with a poisoned scratch buffer; results differ: %llu (NaN), %llu (zeros)", s.shadow, s.shadow_bad[0], s.shadow_bad[1]);
}
static void maybe_report(void)
{
    DWORD now = GetTickCount(), every = g_mode == 1 && !g_still ? 30000u : 5000u;
    if (now - g_last_log > every && InterlockedCompareExchange(&g_log_lock, 1, 0) == 0) {
        if (now - g_last_log > every) { g_last_log = now; report(); if (g_still) still_report(); }
        InterlockedExchange(&g_log_lock, 0);
    }
}

static void move_box(const unsigned char* state, float* lo, float* hi)
{
    const float* a = (const float*)(state + 0x70); const float* b = (const float*)(state + 0x7C);
    for (int k = 0; k < 3; ++k) { lo[k] = a[k] < b[k] ? a[k] : b[k]; hi[k] = a[k] < b[k] ? b[k] : a[k]; }
}
static float box_box_gap(const float* alo, const float* ahi, const float* blo, const float* bhi)   // largest per-axis separation (0 with NaN)
{
    float gap = 0;
    for (int k = 0; k < 3; ++k) { float g = blo[k] > ahi[k] ? blo[k] - ahi[k] : (alo[k] > bhi[k] ? alo[k] - bhi[k] : 0); if (g > gap) gap = g; }
    return gap;
}
static float tri_gap(const float* t, const float* lo, const float* hi)
{
    float tlo[3], thi[3];
    for (int k = 0; k < 3; ++k) {
        float v0 = t[k], v1 = t[k] + t[3 + k], v2 = t[k] + t[6 + k];
        float l = v0 < v1 ? v0 : v1, h = v0 < v1 ? v1 : v0; if (v2 < l) l = v2; if (v2 > h) h = v2;
        tlo[k] = l; thi[k] = h;
    }
    return box_box_gap(lo, hi, tlo, thi);
}
// Reach of a shape element (0xC0 bytes: header, the shape's rotation and position at the start of the step at +08 / +2C and at its end at +38 / +5C,
// its local bounds at +68 / +74). The test sees the particle's move in the shape's own frame: from R1(p0 - t1) to R2(p1 - t2) (or the other pairing).
// Both ends are at least g from the shape's origin, where g is the gap between the particle's move box and the box of t1, t2; the segment between them
// is no longer than |dp| + |dt| + k d with k = |R2 - R1| (Frobenius, at least the largest stretch) and d the distance of one end. So every point of the
// segment is at least ((2 - k) g - |dp| - |dt|) / 2 from the origin, and at least that minus rad from the shape (rad: the farthest point of the local
// bounds from the origin). The element is skipped when that is more than 4r, the reach found for still shapes (the earlier rule was this one with no
// motion at all). Check mode in the demo, 2026-11-16, before the motion terms: a shape that jumped about 200 units (and turned) gave contacts 25-36
// radii away, and shapes that moved 0.498 units gave contacts 5-20 radii away.
typedef struct EB { float lo[3], hi[3]; float rad, need, c; } EB;   // need = 2 rad + |dt|; c = 2 - k (no skip when k >= 1)
static void shape_bounds(const unsigned char* elem, EB* b)
{
    const float* e = (const float*)elem; const float* r1 = e + 0x08 / 4; const float* t1 = e + 0x2C / 4; const float* r2 = e + 0x38 / 4; const float* t2 = e + 0x5C / 4;
    const float* bmin = e + 0x68 / 4; const float* bmax = e + 0x74 / 4;
    float c2 = 0, h2 = 0, dt2 = 0, k2 = 0;
    for (int k = 0; k < 3; ++k) { float c = 0.5f * (bmin[k] + bmax[k]), h = 0.5f * (bmax[k] - bmin[k]); c2 += c * c; h2 += h * h; }
    for (int k = 0; k < 3; ++k) { float a = t1[k] < t2[k] ? t1[k] : t2[k], z = t1[k] < t2[k] ? t2[k] : t1[k]; b->lo[k] = a; b->hi[k] = z; dt2 += (z - a) * (z - a); }
    for (int k = 0; k < 9; ++k) { float d = r2[k] - r1[k]; k2 += d * d; }
    float kk = sqrtf(k2);
    b->rad = sqrtf(c2) + sqrtf(h2); b->need = 2 * b->rad + sqrtf(dt2); b->c = kk < 1 ? 2 - kk : 0;   // NaN anywhere: no skip (the comparison fails)
}
static __inline float move_len(const unsigned char* state)   // |dp| or more (sum of the axes), for the reach above
{
    const float* a = (const float*)(state + 0x70); const float* b = (const float*)(state + 0x7C);
    return fabsf(b[0] - a[0]) + fabsf(b[1] - a[1]) + fabsf(b[2] - a[2]);
}
static __inline int eb_far(const EB* b, const float* lo, const float* hi, float base) { return box_box_gap(lo, hi, b->lo, b->hi) * b->c > b->need + base; }
// An element's bounds depend only on the element, and the shapes do not move during one collision stage (par_280.c g_coll_epoch advances once per
// stage call), so each worker keeps the bounds of the elements it met in a small cache instead of recomputing them for every particle: the bounds
// (square roots) were the largest single cost of the collision stage in the demo (instruction samples, 2026-11-16). In check mode every cached
// bound is compared with a fresh one (g_bound_bad, logged; must stay 0).
extern volatile LONG g_coll_epoch;
#define BC_N 4096                          // Darkest of Days: lists of hundreds of elements per packet; 512 slots thrashed (shape_bounds 27% of all samples)
typedef struct BCache { const unsigned char* elem; LONG epoch; EB b; } BCache;
static __declspec(thread) BCache t_bc[BC_N];
static const EB* elem_bounds(const unsigned char* elem)
{
    BCache* c = &t_bc[(((unsigned)(size_t)elem / SH_ELEM) * 2654435761u >> 20) & (BC_N - 1)]; LONG ep = g_coll_epoch;
    if (c->elem != elem || c->epoch != ep) { shape_bounds(elem, &c->b); c->elem = elem; c->epoch = ep; }
    else if (g_mode == 2) { EB f; shape_bounds(elem, &f); if (memcmp(&f, &c->b, sizeof(f))) _InterlockedIncrement(&g_bound_bad); }
    return &c->b;
}
static int radius_ok(const void* ctx, float* r) { *r = *(const float*)((const unsigned char*)ctx + 0x20); return g_ctl->enabled && *r > 0 && *r < 1e30f; }

// The same test as tri_gap in SSE for the normal path (8% + 6% of the collision stage in instruction samples): the same float additions and the same
// comparisons, so it skips exactly what tri_gap skips. Lane 3 is masked; the third vertex is loaded from t+5 (t[5..8]) so nothing past the triangle is read.
static __inline int tri_far(const float* t, __m128 plo, __m128 phi, float lim)
{
    __m128 a = _mm_loadu_ps(t), b = _mm_loadu_ps(t + 3), c = _mm_loadu_ps(t + 5);
    c = _mm_shuffle_ps(c, c, _MM_SHUFFLE(3, 3, 2, 1));
    __m128 v1 = _mm_add_ps(a, b), v2 = _mm_add_ps(a, c);
    __m128 tlo = _mm_min_ps(_mm_min_ps(a, v1), v2), thi = _mm_max_ps(_mm_max_ps(a, v1), v2);
    __m128 g = _mm_max_ps(_mm_max_ps(_mm_sub_ps(tlo, phi), _mm_sub_ps(plo, thi)), _mm_setzero_ps());
    g = _mm_and_ps(g, _mm_castsi128_ps(_mm_set_epi32(0, -1, -1, -1)));
    g = _mm_max_ps(g, _mm_shuffle_ps(g, g, _MM_SHUFFLE(2, 3, 0, 1))); g = _mm_max_ps(g, _mm_shuffle_ps(g, g, _MM_SHUFFLE(1, 0, 3, 2)));
    return _mm_cvtss_f32(g) > lim;
}

// ---------------------------------------------------------------- triangle box cache
// The core gathers one triangle list per (packet, shape) record (0x26A590 in 2.7.3.57, called by the per-packet function) and hands it to the per-shape
// routine, which runs every particle of the record against it: in the full game's water (Chapter 9, 2026-12-17) about 800 triangles per particle, of
// which tri_far skips 98%, so the visits were the cost. The per-packet function's call of the per-shape routine (its only caller) is redirected to
// shape_rec, which advances a per-thread record number. Within one record the list does not change, so on the record's first particle call the boxes
// of its triangles (the same float operations as tri_far) are stored once, in column order (x, y, z lows, then highs, four triangles to a vector).
// Each particle call of the record then screens four triangles at a time against its reach and runs tri_far only on those that pass, in list order.
//
// Exact: tri_far keeps a triangle only when, on every axis, fl(tlo - phi) <= lim and fl(plo - thi) <= lim, so tlo <= phi + lim (1 + 2^-24) and
// thi >= plo - lim (1 + 2^-24). The screen keeps every triangle with tlo <= phi + m and thi >= plo - m on all axes, m = lim * 1.001 plus a millionth of
// the coordinate (for the rounding of the addition), so it keeps a superset, and tri_far still decides each one. A triangle whose box is not finite
// is stored as the whole space (always screened in); a particle whose box is not finite takes the plain loop. When a test changes the particle's box
// (a contact moves it), the screen is redone with the new box for the triangles after the current one. The first try binned the triangles into
// slabs per axis (2026-12-17): exact and 19 times fewer visits, but a record has only about 4.7 particle calls in the game, and building the bins
// cost more than the visits saved (Chapter 9: 62 -> 34-49 fps). Check mode (par_tricheck.txt) stores the boxes too and counts tested triangles the
// screen would have left out: must be 0. par_notribox.txt / PXPAR_NOTRIBOX=1 turns the cache off.
#define TB_MIN   16                        // fewer triangles than this: the plain loop (PXPAR_TRIBOX_MIN sets another, for tests)
#define TB_MAXN  16384                     // more: the plain loop
typedef struct TriBoxes {
    unsigned rec;                          // record number the boxes were stored for (0: none)
    const unsigned char* tri; unsigned n, n4;   // the list, its size, rounded up to 4 (the padding boxes are empty: never screened in)
    float* b;                              // [6][cap]: low x, y, z, high x, y, z
    unsigned cap;
} TriBoxes;
static __declspec(thread) TriBoxes t_tb;
static unsigned g_tb_min = TB_MIN;
static __declspec(thread) unsigned t_rec = 1;   // advanced by shape_rec once per record

static __inline int box_finite(const float* lo, const float* hi)
{
    for (int k = 0; k < 3; ++k) if (!(lo[k] > -1e30f && lo[k] < 1e30f && hi[k] > -1e30f && hi[k] < 1e30f)) return 0;
    return 1;
}
static void tb_fill(TriBoxes* b)
{
    const __m128 ninf = _mm_set1_ps(-INFINITY), pinf = _mm_set1_ps(INFINITY), zero = _mm_setzero_ps();
    float* c = b->b; unsigned cap = b->cap;
    for (unsigned i = 0; i < b->n4; i += 4) {
        __m128 lo[4], hi[4];
        for (int j = 0; j < 4; ++j) {
            if (i + j >= b->n) { lo[j] = pinf; hi[j] = ninf; continue; }           // padding: an empty box
            const float* t = (const float*)(b->tri + 36 * (i + j));
            __m128 a = _mm_loadu_ps(t), bb = _mm_loadu_ps(t + 3), cc = _mm_loadu_ps(t + 5);   // the same operations as tri_far
            cc = _mm_shuffle_ps(cc, cc, _MM_SHUFFLE(3, 3, 2, 1));
            __m128 v1 = _mm_add_ps(a, bb), v2 = _mm_add_ps(a, cc);
            __m128 l = _mm_min_ps(_mm_min_ps(a, v1), v2), h = _mm_max_ps(_mm_max_ps(a, v1), v2);
            int fin = (_mm_movemask_ps(_mm_and_ps(_mm_cmpeq_ps(_mm_sub_ps(l, l), zero), _mm_cmpeq_ps(_mm_sub_ps(h, h), zero))) & 7) == 7;
            lo[j] = fin ? l : ninf; hi[j] = fin ? h : pinf;                        // not finite: the whole space
        }
        _MM_TRANSPOSE4_PS(lo[0], lo[1], lo[2], lo[3]); _MM_TRANSPOSE4_PS(hi[0], hi[1], hi[2], hi[3]);
        _mm_store_ps(c + i, lo[0]); _mm_store_ps(c + cap + i, lo[1]); _mm_store_ps(c + 2 * cap + i, lo[2]);
        _mm_store_ps(c + 3 * cap + i, hi[0]); _mm_store_ps(c + 4 * cap + i, hi[1]); _mm_store_ps(c + 5 * cap + i, hi[2]);
    }
}
// the boxes of this record's list, stored on its first particle call; NULL = the plain loop
static TriBoxes* tb_for(const TriList* list, int skip_ok, Stat* st)
{
    TriBoxes* b = &t_tb; unsigned n = list->count;
    if (!g_bin_on || !skip_ok || n < g_tb_min || n > TB_MAXN) return NULL;
    if (b->rec == t_rec && b->tri == list->tri && b->n == n) return b;
    unsigned n4 = (n + 3) & ~3u;
    if (n4 > b->cap) {
        if (b->b) _aligned_free(b->b);
        unsigned cap = n4 < 1024 ? 1024 : n4;
        b->b = (float*)_aligned_malloc((size_t)cap * 6 * sizeof(float), 64); b->cap = b->b ? cap : 0; b->rec = 0;
        if (!b->b) return NULL;
    }
    b->rec = t_rec; b->tri = list->tri; b->n = n; b->n4 = n4;
    tb_fill(b); st->bin_builds++;
    return b;
}
typedef struct Screen { __m128 lx, ly, lz, hx, hy, hz; } Screen;   // the reach, widened: low and high per axis, broadcast
static __inline void screen_for(Screen* q, const float* lo, const float* hi, float lim)
{
    float l[3], h[3];
    for (int k = 0; k < 3; ++k) { float m = lim * 1.001f + 1e-6f * (fabsf(lo[k]) > fabsf(hi[k]) ? fabsf(lo[k]) : fabsf(hi[k])); l[k] = lo[k] - m; h[k] = hi[k] + m; }
    q->lx = _mm_set1_ps(l[0]); q->ly = _mm_set1_ps(l[1]); q->lz = _mm_set1_ps(l[2]); q->hx = _mm_set1_ps(h[0]); q->hy = _mm_set1_ps(h[1]); q->hz = _mm_set1_ps(h[2]);
}
static __forceinline unsigned screen4(const TriBoxes* b, const Screen* q, unsigned i)   // bit j: triangle i + j is screened in
{
    const float* c = b->b + i; unsigned cap = b->cap;
    __m128 m = _mm_and_ps(_mm_cmple_ps(_mm_load_ps(c), q->hx), _mm_cmpge_ps(_mm_load_ps(c + 3 * cap), q->lx));
    m = _mm_and_ps(m, _mm_and_ps(_mm_cmple_ps(_mm_load_ps(c + cap), q->hy), _mm_cmpge_ps(_mm_load_ps(c + 4 * cap), q->ly)));
    m = _mm_and_ps(m, _mm_and_ps(_mm_cmple_ps(_mm_load_ps(c + 2 * cap), q->hz), _mm_cmpge_ps(_mm_load_ps(c + 5 * cap), q->lz)));
    return (unsigned)_mm_movemask_ps(m);
}
static __inline int same_box(const float* a, const float* b) { return a[0] == b[0] && a[1] == b[1] && a[2] == b[2] && a[3] == b[3] && a[4] == b[4] && a[5] == b[5]; }

// ---------------------------------------------------------------- triangles
static void __fastcall tri_loop(void* ctx, void* edx, unsigned char* state, TriList* list)
{
    Stat* st = my_stat();
    float r, lo[3], hi[3]; int skip_ok = radius_ok(ctx, &r); float lim = 3 * r;
    move_box(state, lo, hi);
    st->calls++; st->tris += list->count; if (list->count > st->max_tris) st->max_tris = list->count;
    unsigned char entry[TS_STATE]; if (g_still) memcpy(entry, state, TS_STATE);
    TriBoxes* b = g_mode <= 2 && box_finite(lo, hi) ? tb_for(list, skip_ok, st) : NULL;
    if (g_mode == 1 && b) {                                             // screened: tri_far only on the triangles that pass, in list order
        unsigned long long tested = 0, visits = 0; unsigned n = list->count;
        __m128 plo = _mm_setr_ps(lo[0], lo[1], lo[2], 0), phi = _mm_setr_ps(hi[0], hi[1], hi[2], 0);
        Screen q; screen_for(&q, lo, hi, lim); float qb[6] = { lo[0], lo[1], lo[2], hi[0], hi[1], hi[2] };
        for (unsigned i4 = 0; i4 < b->n4; i4 += 4) {
            unsigned mk = screen4(b, &q, i4);
            while (mk) {
                unsigned long j; _BitScanForward(&j, mk); mk &= mk - 1;
                unsigned i = i4 + j;
                const float* t = (const float*)(list->tri + 36 * i);
                ++visits;
                if (tri_far(t, plo, phi, lim)) continue;
                g_tri(ctx, NULL, state, t); ++tested;
                move_box(state, lo, hi);
                float nb[6] = { lo[0], lo[1], lo[2], hi[0], hi[1], hi[2] };
                if (same_box(nb, qb)) continue;
                plo = _mm_setr_ps(lo[0], lo[1], lo[2], 0); phi = _mm_setr_ps(hi[0], hi[1], hi[2], 0);
                if (!box_finite(lo, hi)) {                              // finish with the plain loop
                    for (unsigned u = i + 1; u < n; ++u) {
                        const float* v = (const float*)(list->tri + 36 * u); ++visits;
                        if (tri_far(v, plo, phi, lim)) continue;
                        g_tri(ctx, NULL, state, v); ++tested;
                        move_box(state, lo, hi); plo = _mm_setr_ps(lo[0], lo[1], lo[2], 0); phi = _mm_setr_ps(hi[0], hi[1], hi[2], 0);
                    }
                    i4 = b->n4; break;
                }
                screen_for(&q, lo, hi, lim); memcpy(qb, nb, sizeof(qb));   // the particle moved: screen the rest of this group again
                mk = screen4(b, &q, i4) & (j == 31 ? 0 : ~0u << (j + 1));
            }
        }
        st->skipped += n - tested; st->bin_calls++; st->bin_visits += visits;
        if (g_still) still_count(state, entry, r, n, tested);
    } else if (g_mode == 1) {                                           // normal: skip the tests that cannot reach
        unsigned long long skipped = 0;
        __m128 plo = _mm_setr_ps(lo[0], lo[1], lo[2], 0), phi = _mm_setr_ps(hi[0], hi[1], hi[2], 0);
        for (unsigned i = 0; i < list->count; ++i) {
            const float* t = (const float*)(list->tri + 36 * i);
            if (skip_ok && tri_far(t, plo, phi, lim)) { ++skipped; continue; }
            g_tri(ctx, NULL, state, t);
            move_box(state, lo, hi); plo = _mm_setr_ps(lo[0], lo[1], lo[2], 0); phi = _mm_setr_ps(hi[0], hi[1], hi[2], 0);
        }
        st->skipped += skipped;
        if (g_still) still_count(state, entry, r, list->count, list->count - skipped);
    } else {                                                            // check / statistics: every test runs
        unsigned char before[TS_STATE];
        Screen q; if (b) { screen_for(&q, lo, hi, lim); st->bin_calls++; }
        for (unsigned i = 0; i < list->count; ++i) {
            const float* t = (const float*)(list->tri + 36 * i);
            float gap = tri_gap(t, lo, hi);
            int would_skip = skip_ok && gap > lim;
            if (skip_ok && would_skip != tri_far(t, _mm_setr_ps(lo[0], lo[1], lo[2], 0), _mm_setr_ps(hi[0], hi[1], hi[2], 0), lim)) _InterlockedIncrement(&g_bound_bad);
            if (b && !would_skip) {                                     // the screen must pass every triangle that is tested
                if (!box_finite(lo, hi)) b = NULL;
                else { screen_for(&q, lo, hi, lim); if (!(screen4(b, &q, i & ~3u) & (1u << (i & 3)))) _InterlockedIncrement(&g_bin_bad); }
            }
            int cls = r > 0 ? (gap < 1.5f * r ? 0 : gap < 2 * r ? 1 : gap < 4 * r ? 2 : 3) : 0;
            memcpy(before, state, TS_STATE);
            g_tri(ctx, NULL, state, t);
            int changed = memcmp(before, state, TS_STATE) != 0;
            st->n[cls]++; if (changed) st->effect[cls]++;
            if (would_skip) { st->skipped++; if (changed) st->bad++; }
            move_box(state, lo, hi);
        }
        if (g_still) still_count(state, entry, r, list->count, list->count);
    }
    maybe_report();
}

// The per-packet function's call of the per-shape routine (thiscall, 12 stack arguments, ret 30h): one call per record.
typedef void (__fastcall *rec_fn)(void* ctx, void* edx, void* a0, void* a1, void* a2, void* a3, void* a4, void* a5, void* a6, void* a7, void* a8, void* a9, void* a10, void* a11);
static rec_fn g_rec;
static void __fastcall shape_rec(void* ctx, void* edx, void* a0, void* a1, void* a2, void* a3, void* a4, void* a5, void* a6, void* a7, void* a8, void* a9, void* a10, void* a11)
{
    ++t_rec; if (!t_rec) t_rec = 1;
    g_rec(ctx, NULL, a0, a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11);
}

// ---------------------------------------------------------------- shapes: transform, test, merge of one element
static __declspec(thread) int t_watch, t_cls, t_list; static __declspec(thread) float t_gapr;
static __declspec(thread) unsigned char t_before[TS_STATE], t_elem[SH_ELEM], t_state0[SH_STATE];
static void shadow(Stat* st, void* ctx, const unsigned char* state_after, const unsigned char* elem)   // the scratch-buffer experiment
{
    unsigned char sv[SH_STATE], buf[SH_BUF];
    for (int v = 0; v < 2; ++v) {
        memcpy(sv, t_state0, SH_STATE); memset(buf, v ? 0x00 : 0xFF, SH_BUF);                  // 0xFF..: NaN in every float field; then zeros
        g_xform(ctx, NULL, buf, sv, (void*)elem);
        int type = t_list % 3;                                                                  // D / E / F test as A / B / C
        if (type == 0) g_testA(ctx, NULL, buf, (void*)elem); else (type == 1 ? g_testB : g_test)(ctx, NULL, buf, (void*)(elem + 0xA8));
        g_merge(ctx, NULL, sv, buf, (void*)elem);
        if (memcmp(sv, state_after, TS_STATE)) st->shadow_bad[v]++;
    }
    st->shadow++;
}
// List level (normal mode, 2.7.3.50 / .28): all particles of a packet call of 0x28E5A0 get the same three lists (its arguments at [esp+184h] /
// [esp+188h] / [esp+18Ch] in the loops, {data, count}), and the shapes do not move during a collision stage. So the box around every element's
// reach (EB) is combined once per list and stage (g_coll_epoch: the box around all their t1 / t2 boxes, the largest need, the smallest c), and when a
// particle meets the first element of a list, a particle out of that combined reach skips the whole list: it is out of the reach of each element
// too, so this is what the element-by-element rule would skip, without its work per element (which was about half of the collision stage in the
// demo). par_nolistskip.txt keeps the element-by-element path; check mode compares a cached list reach with a fresh one.
typedef struct ShList { const unsigned char* data; unsigned count; } ShList;
typedef struct UCache { const unsigned char* data; unsigned count; LONG epoch; EB b; } UCache;
#define UC_N 256                           // one slot per list met in a stage; 16 slots thrashed in Darkest of Days (list_box rebuilt per particle)
static __declspec(thread) UCache t_uc[UC_N];
static int g_listlevel;
static const UCache* list_box(const ShList* L)
{
    UCache* u = &t_uc[(((unsigned)(size_t)L->data >> 4) * 2654435761u >> 24) & (UC_N - 1)]; LONG ep = g_coll_epoch;
    int fresh = u->data != L->data || u->count != L->count || u->epoch != ep;
    if (fresh || g_mode == 2) {
        EB a = { { 3e38f, 3e38f, 3e38f }, { -3e38f, -3e38f, -3e38f }, 0, 0, 2 }, e;
        for (unsigned i = 0; i < L->count; ++i) {
            shape_bounds(L->data + SH_ELEM * i, &e);
            int ok = e.need == e.need; for (int k = 0; k < 3; ++k) ok &= e.lo[k] == e.lo[k] && e.hi[k] == e.hi[k];   // a NaN anywhere: no whole-list skip
            if (!ok) { a.c = 0; continue; }                                // (e.c itself is never NaN)
            for (int k = 0; k < 3; ++k) { if (e.lo[k] < a.lo[k]) a.lo[k] = e.lo[k]; if (e.hi[k] > a.hi[k]) a.hi[k] = e.hi[k]; }
            if (e.need > a.need) a.need = e.need; if (e.c < a.c) a.c = e.c;
        }
        if (!fresh && memcmp(&a, &u->b, sizeof(a))) _InterlockedIncrement(&g_bound_bad);
        u->b = a; u->data = L->data; u->count = L->count; u->epoch = ep;
    }
    return u;
}
// Normal mode (Exact and Mode 3): the hot path. One thread-local block, the statistics slot cached in it, and no periodic-report check per element
// (tri_loop runs it once per particle; it was a tick read on every shape element). These three wrappers ran for every particle and element and were
// about a quarter of the collision stage in instruction samples (2026-11-16).
typedef struct Fast { int skip; const unsigned char *far_lo, *far_hi; Stat* st; } Fast;
static __declspec(thread) Fast t_f;
static __forceinline void fast_xform(void* ctx, void* buf, unsigned char* state, const unsigned char* elem, const ShList* L, int list)
{
    Fast* f = &t_f; f->skip = 0;
    float r, lo[3], hi[3]; int r_ok = radius_ok(ctx, &r);
    if (L) {
        if (elem == L->data) {                                             // the first element of this list for this particle: decide for the whole list
            f->far_lo = f->far_hi = NULL;
            if (r_ok) { move_box(state, lo, hi); const UCache* u = list_box(L);
                if (eb_far(&u->b, lo, hi, 8 * r + move_len(state))) { f->far_lo = L->data; f->far_hi = L->data + (size_t)SH_ELEM * L->count; } }
        }
        if (elem >= f->far_lo && elem < f->far_hi) { f->skip = 1; return; }
    }
    Stat* st = f->st; if (!st) st = f->st = my_stat();
    st->sh++; st->sl[list]++;
    if (r_ok) { move_box(state, lo, hi); if (eb_far(elem_bounds(elem), lo, hi, 8 * r + move_len(state))) { st->sh_skipped++; st->sl_skipped[list]++; f->skip = 1; return; } }
    g_xform(ctx, NULL, buf, state, (void*)elem);
}
// Check and statistics modes: every element runs, the ones that would be skipped are watched.
static void sh_xform_slow(void* ctx, void* buf, unsigned char* state, const unsigned char* elem, const ShList* L)
{
    t_f.skip = 0; t_watch = 0;
    Stat* st = my_stat(); st->sh++; st->sl[t_list]++;
    float r, lo[3], hi[3]; int skip_ok = radius_ok(ctx, &r);
    move_box(state, lo, hi);
    const EB* b = elem_bounds(elem);
    float gap = box_box_gap(lo, hi, b->lo, b->hi) - b->rad;                // the earlier rule's gap, for the classes
    int would_skip = skip_ok && eb_far(b, lo, hi, 8 * r + move_len(state));
    if (L && elem == L->data) list_box(L);                                 // check mode: verifies the cached list box against a fresh one
    t_gapr = r > 0 ? gap / r : -1;
    t_cls = !(r > 0) ? 0 : gap < 2 * r ? 0 : gap < 3 * r ? 1 : gap < 4 * r ? 2 : gap < 8 * r ? 3 : 4;
    memcpy(t_before, state, TS_STATE); memcpy(t_elem, elem, SH_ELEM); if (g_shadow) memcpy(t_state0, state, SH_STATE);
    t_watch = would_skip ? 2 : 1;
    if (would_skip) { st->sh_skipped++; st->sl_skipped[t_list]++; }
    g_xform(ctx, NULL, buf, state, (void*)elem);
}
// the caller's esp before it pushed the three arguments = the return address slot + 16; its list argument is at +184h / +188h / +18Ch from there
#define CALLER_LIST(off) (g_listlevel ? *(const ShList**)((unsigned char*)_AddressOfReturnAddress() + 16 + (off)) : NULL)
#define SH_XFORM_FN(name, list, off) \
static void __fastcall name(void* ctx, void* edx, void* buf, unsigned char* state, const unsigned char* elem) \
{ if (g_mode == 1) fast_xform(ctx, buf, state, elem, CALLER_LIST(off), list); else { t_list = list; sh_xform_slow(ctx, buf, state, elem, CALLER_LIST(off)); } }
SH_XFORM_FN(sh_xformA, 0, 0x184)
SH_XFORM_FN(sh_xformB, 1, 0x188)
SH_XFORM_FN(sh_xformC, 2, 0x18C)
SH_XFORM_FN(sh_xformD, 3, 0x190)                                           // 2.8.0.7's second set
SH_XFORM_FN(sh_xformE, 4, 0x194)
SH_XFORM_FN(sh_xformF, 5, 0x198)
// 2.8.1.58 (Darkest of Days): the per-shape routine 0x24B530 (frame pointer: push ebp / sub esp,154h / push ebx, esi, edi) runs the three shape loops
// twice, on the lists at [ebp+20h/24h/28h] and then at [ebp+2Ch/30h/34h] (the second set is the one 2.7.3.50 hooks as A / B / C above). In this game
// list B of the second set was 70% of all collision samples (2026-12-21). Both list-B loops (boxes) are replaced by par_281_conv.c when it is installed
// (its skip rests on a proof); these hooks then cover the other four. The caller's esp before it pushes the three arguments is ebp - 160h, so
// [ebp+x] is at +160h + x from there.
//
// In normal mode these loops do not visit the elements one by one: each list's element bounds are kept per stage in an array (run_bounds), and when the
// loop reaches an element out of the particle's reach, the next element in reach is searched in that array and the loop's own counters ([ebp+8] =
// index, [ebp+14h] = byte offset; both checked at install) are moved to just before it, or to the end of the list. The particle state only changes in a
// merge, which a skipped element never reaches, so every element still gets the decision the element rule above gives it, in the same order.
typedef struct RCache { const unsigned char* data; unsigned count; LONG epoch; unsigned cap; EB* eb; } RCache;
#define RC_N 256
static __declspec(thread) RCache t_rc[RC_N];
static const EB* run_bounds(const ShList* L)
{
    RCache* u = &t_rc[(((unsigned)(size_t)L->data >> 4) * 2654435761u >> 24) & (RC_N - 1)]; LONG ep = g_coll_epoch;
    if (u->data != L->data || u->count != L->count || u->epoch != ep) {
        if (u->cap < L->count) { EB* n = (EB*)realloc(u->eb, sizeof(EB) * L->count); if (!n) return NULL; u->eb = n; u->cap = L->count; }
        for (unsigned i = 0; i < L->count; ++i) shape_bounds(L->data + SH_ELEM * i, &u->eb[i]);
        u->data = L->data; u->count = L->count; u->epoch = ep;
    }
    return u->eb;
}
static __declspec(thread) const unsigned char* t_expect;   // where the loop must come back after a jump within the list (checked: g_jump_bad must stay 0)
static __declspec(thread) unsigned t_reports;              // these loops have no slow path that reports: every 16384th call looks at the clock
volatile LONG g_jump_bad;
static __forceinline void fast_xform281(void* ctx, void* buf, unsigned char* state, const unsigned char* elem, unsigned char* frame, unsigned off, int list)
{
    Fast* f = &t_f; f->skip = 0;
    const ShList* L = *(const ShList**)(frame + off);
    if (t_expect) { if (elem != t_expect && elem > L->data && elem < L->data + (size_t)SH_ELEM * L->count) _InterlockedIncrement(&g_jump_bad); t_expect = NULL; }
    Stat* st = f->st; if (!st) st = f->st = my_stat();
    if ((++t_reports & 0x3FFF) == 0) maybe_report();                       // the 30 s report, with the element-jump check
    float r, lo[3], hi[3]; const EB* eb;
    if (!radius_ok(ctx, &r) || !(eb = run_bounds(L))) { st->sh++; st->sl[list]++; g_xform(ctx, NULL, buf, state, (void*)elem); return; }
    unsigned idx = (unsigned)(elem - L->data) / SH_ELEM, k = idx, n = L->count;
    move_box(state, lo, hi); float reach = 8 * r + move_len(state);
    while (k < n && eb_far(&eb[k], lo, hi, reach)) ++k;
    st->sh += k - idx + (k < n); st->sl[list] += k - idx + (k < n); st->sh_skipped += k - idx; st->sl_skipped[list] += k - idx;
    if (k == idx) { g_xform(ctx, NULL, buf, state, (void*)elem); return; }
    f->skip = 1;                                                           // this element's test and merge do nothing; the loop goes on at element k
    *(unsigned*)(frame + 8) = k - 1; *(unsigned*)(frame + 0x14) = (k - 1) * SH_ELEM;
    if (k < n) t_expect = L->data + (size_t)SH_ELEM * k;
}
#define CALLER_FRAME281 ((unsigned char*)_AddressOfReturnAddress() + 16 + 0x160)   // the caller's ebp
#define SH_XFORM_FN281(name, list, ebpoff) \
static void __fastcall name(void* ctx, void* edx, void* buf, unsigned char* state, const unsigned char* elem) \
{ if (g_mode == 1) fast_xform281(ctx, buf, state, elem, CALLER_FRAME281, ebpoff, list); \
  else { t_list = list; sh_xform_slow(ctx, buf, state, elem, *(const ShList**)(CALLER_FRAME281 + (ebpoff))); } }
SH_XFORM_FN281(sh_xformA1_281, 0, 0x20)
SH_XFORM_FN281(sh_xformB1_281, 1, 0x24)
SH_XFORM_FN281(sh_xformC1_281, 2, 0x28)
SH_XFORM_FN281(sh_xformA2_281, 0, 0x2C)
SH_XFORM_FN281(sh_xformB2_281, 1, 0x30)
SH_XFORM_FN281(sh_xformC2_281, 2, 0x34)
static void __fastcall sh_test(void* ctx, void* edx, void* buf, void* params) { if (!t_f.skip) g_test(ctx, NULL, buf, params); }
static void __fastcall sh_testA(void* ctx, void* edx, void* buf, void* params) { if (!t_f.skip) g_testA(ctx, NULL, buf, params); }
static void __fastcall sh_testB(void* ctx, void* edx, void* buf, void* params) { if (!t_f.skip) g_testB(ctx, NULL, buf, params); }
static void __fastcall sh_merge(void* ctx, void* edx, unsigned char* state, void* buf, unsigned char* elem)
{
    if (t_f.skip) return;                                                  // the next transform clears it
    g_merge(ctx, NULL, state, buf, elem);
    if (t_watch) {
        Stat* st = my_stat();
        int changed = memcmp(t_before, state, TS_STATE) != 0, elem_changed = memcmp(t_elem, elem, SH_ELEM) != 0;
        st->sh_n[t_cls]++; if (changed) st->sh_effect[t_cls]++;
        if (t_watch == 2 && (changed || elem_changed)) { st->sh_bad++; st->sl_bad[t_list]++;
            if (InterlockedIncrement(&g_bad_n) <= 8) {                     // the first few, for a closer look: which state words, and how far the shape moved
                char h[900]; int q = 0; const unsigned* A = (const unsigned*)t_before; const unsigned* B = (const unsigned*)state; const float* e = (const float*)elem; float sw2 = 0;
                for (int i = 0; i < TS_STATE / 4 && q < 700; ++i) if (A[i] != B[i]) q += _snprintf(h + q, sizeof(h) - q, " +%X %08X->%08X", i * 4, A[i], B[i]);
                for (int k = 0; k < 3; ++k) { float d = e[0x5C/4 + k] - e[0x2C/4 + k]; sw2 += d * d; }
                logf_("par/shape: check: list %c element at gap %.2fr changed %s; element type %08X, moved %.3f this step; state words:%s", list_name[t_list], t_gapr,
                      elem_changed ? "the element" : "the particle", *(const unsigned*)elem, sqrtf(sw2), q ? h : " none");
            } }
        if (g_shadow) shadow(st, ctx, state, elem);
        t_watch = 0;
        maybe_report();
    }
}

static int call_to(const unsigned char* base, unsigned site, unsigned target) { return base[site] == 0xE8 && site + 5 + *(const int*)(base + site + 1) == target; }
static void retarget(unsigned char* base, unsigned site, void* to)
{
    unsigned char* s = base + site; DWORD old;
    VirtualProtect(s, 5, PAGE_EXECUTE_READWRITE, &old); *(int*)(s + 1) = (int)((unsigned char*)to - (s + 5)); VirtualProtect(s, 5, old, &old);
}
static int file_or_env(const char* dir, const char* file, const char* env)
{
    char p[MAX_PATH * 2]; wsprintfA(p, "%s%s", dir, file);
    return GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES || (env && GetEnvironmentVariableA(env, NULL, 0) > 0);
}
// The mode switches (shared by both cores): sets g_mode / g_shadow / g_still; returns 0 when every test is to run (nothing hooked), and in *no_shapes
// whether the shape skip is off (triangles only).
static int coll_modes(const char* dir, int* no_shapes)
{
    if (file_or_env(dir, "par_shapeshadow.txt", NULL)) { g_mode = 3; g_shadow = 1; }   // experiment: reruns every shape test (perturbs contacts)
    if (!g_mode && file_or_env(dir, "par_tristat.txt", "PXPAR_TRISTAT")) g_mode = 3;
    if (!g_mode && file_or_env(dir, "par_tricheck.txt", "PXPAR_TRICHECK")) g_mode = 2;
    if (!g_mode && !file_or_env(dir, "par_notriskip.txt", "PXPAR_NOTRISKIP")) g_mode = 1;
    g_still = file_or_env(dir, "par_stillstat.txt", "PXPAR_STILLSTAT");
    if (!g_mode) { logf_("par/tri: par_notriskip.txt present - every collision test runs%s", g_still ? " (par_stillstat.txt needs the hook: no statistics)" : ""); return 0; }
    *no_shapes = g_mode == 1 && file_or_env(dir, "par_noshapeskip.txt", "PXPAR_NOSHAPESKIP");
    return 1;
}
// The triangle loop of 2.7.3.50 / .28 and 2.8.0.7 (the call displacement to the triangle routine is relative, so the bytes do not depend on the load address)
static const unsigned char loop_sig[] = { 0x55, 0x56, 0x57, 0x8B, 0x7C, 0x24, 0x14, 0x33, 0xF6, 0x39, 0x77, 0x04, 0x8B, 0xE9, 0x76, 0x20, 0x53, 0x33, 0xDB,
    0x8B, 0x07, 0x8B, 0x4C, 0x24, 0x14, 0x03, 0xC3, 0x50, 0x51, 0x8B, 0xCD, 0xE8, 0x9C, 0xF7, 0xFF, 0xFF, 0x83, 0xC6, 0x01, 0x83, 0xC3, 0x24, 0x3B, 0x77,
    0x04, 0x72, 0xE4, 0x5B, 0x5F, 0x5E, 0x5D, 0xC2, 0x08, 0x00 };
void par_273_coll_install(unsigned char* base, const char* dir)
{
    int no_shapes = 0;
    if (!coll_modes(dir, &no_shapes)) return;
    // 2.7.3.57: the same loop with a frame pointer (0x20D2C0; the call displacement to 0x20CB90 is relative, so the bytes do not depend on the load address)
    static const unsigned char loop_sig57[] = {
    0x55, 0x8B, 0xEC, 0x51, 0x56, 0x57, 0x8B, 0x7D, 0x0C, 0x33, 0xF6, 0x89, 0x4D, 0xFC, 0x39, 0x77, 0x04, 0x76, 0x1E, 0x53, 0x33, 0xDB, 0x8B, 0x07, 0x8B,
    0x4D, 0x08, 0x03, 0xC3, 0x50, 0x51, 0x8B, 0x4D, 0xFC, 0xE8, 0xA9, 0xF8, 0xFF, 0xFF, 0x46, 0x83, 0xC3, 0x24, 0x3B, 0x77, 0x04, 0x72, 0xE6, 0x5B, 0x5F,
    0x5E, 0x8B, 0xE5, 0x5D, 0xC2, 0x08, 0x00
    };
    int b57 = par_273_fp();
    int b281 = par_273_build() == PAR_273_281;                             // its own list offsets below: the whole-list skip works there too
    { char q[MAX_PATH * 2]; wsprintfA(q, "%spar_nolistskip.txt", dir); g_listlevel = (!b57 || b281) && GetFileAttributesA(q) == INVALID_FILE_ATTRIBUTES && GetEnvironmentVariableA("PXPAR_NOLISTSKIP", NULL, 0) == 0; }
    g_tri = (tri_fn)(base + TS_TRI); g_xform = (sh3_fn)(base + SH_XFORM); g_test = (sh2_fn)(base + SH_TEST); g_merge = (sh3_fn)(base + SH_MERGE);
    int tri_ok = !b281 && (b57 ? !memcmp(base + TS_LOOP, loop_sig57, sizeof(loop_sig57)) && call_to(base, TS_LOOP + 0x22, TS_TRI) : !memcmp(base + TS_LOOP, loop_sig, sizeof(loop_sig)))
              && call_to(base, TS_SITE, TS_LOOP);         // 2.8.1: the triangle loop is par_281_conv.c's (an exact test instead of a bounding box)
    // the shape loop: the test's argument `lea eax,[esi+0A8h]` after the transform, the element stride `add [esp+10h],0C0h`, and the three calls
    // (2.7.3.57: lea ecx,[esi+0A8h] right after the transform call, and add [ebp+14h],0C0h after the two loads that follow the merge call)
    int sh_ok = (b57 ? base[SH_XFORM_SITE + 5] == 0x8D && base[SH_XFORM_SITE + 6] == 0x8E && *(unsigned*)(base + SH_XFORM_SITE + 7) == 0xA8
                       && base[SH_MERGE_SITE + 11] == 0x81 && base[SH_MERGE_SITE + 12] == 0x45 && *(unsigned*)(base + SH_MERGE_SITE + 14) == SH_ELEM
                     : base[R273(0x28E9B2)] == 0x8D && base[R273(0x28E9B3)] == 0x86 && *(unsigned*)(base + R273(0x28E9B4)) == 0xA8
                       && base[R273(0x28E9E4)] == 0x81 && *(unsigned*)(base + R273(0x28E9E8)) == SH_ELEM)
             && call_to(base, SH_XFORM_SITE, SH_XFORM) && call_to(base, SH_TEST_SITE, SH_TEST) && call_to(base, SH_MERGE_SITE, SH_MERGE);
    if (tri_ok) retarget(base, TS_SITE, (void*)tri_loop);
    // triangle box cache: the per-packet function's one call of the per-shape routine (2.7.3.50 0x2864F0 -> 0x28E5A0, .28 0x292AF0 -> 0x29D000,
    // .57 0x20B040 -> 0x20C540; each routine's only caller; ret 30h), found in the first 0xD0 bytes and required to be the only such call there
    int bins = 0; const char* bins_why = "off (par_notribox.txt)";
    // Not on 2.7.3.28 (the Tech Demo's core): its lists are short (25-34 triangles per unit, about 2 particle calls per list), and the cache cost the
    // demo 13-25% more collision work (docs/CRYOSTASIS_AUDIT.md, Triangle box cache).
    if (par_273_build() == PAR_273_28) bins_why = "off on 2.7.3.28 (the demo's short lists)";
    else if (b281) bins_why = "not used on 2.8.1 (its triangle loop is par_281_conv.c's)";
    else if (tri_ok && g_mode <= 2 && !file_or_env(dir, "par_notribox.txt", "PXPAR_NOTRIBOX")) {
        unsigned pkt = b57 ? 0x20B040 : R273(0x2864F0), rec = b57 ? 0x20C540 : R273(0x28E5A0), site = 0, found = 0;
        if (pkt && rec) for (unsigned i = pkt; i < pkt + 0xD0; ++i) if (call_to(base, i, rec)) { site = i; ++found; }
        { char e[16]; if (GetEnvironmentVariableA("PXPAR_TRIBOX_MIN", e, sizeof(e)) > 0 && atoi(e) > 0) g_tb_min = (unsigned)atoi(e); }
        // its entry: push ebp in .57 (frame pointers); .50 and .28 have none and open with mov ax,[esp+10h] / add dword ptr [counter],1
        static const unsigned char rec_entry[] = { 0x66, 0x8B, 0x44, 0x24, 0x10, 0x83, 0x05 };
        int entry_ok = b57 ? base[rec] == 0x55 : !memcmp(base + rec, rec_entry, sizeof(rec_entry));
        if (found == 1 && entry_ok) { g_rec = (rec_fn)(base + rec); retarget(base, site, (void*)shape_rec); g_bin_on = bins = 1; bins_why = "on"; }
        else bins_why = "per-record call not found - off";
    }
    if (no_shapes) sh_ok = 0;
    if (sh_ok && !b281) { retarget(base, SH_XFORM_SITE, (void*)sh_xformC); retarget(base, SH_TEST_SITE, (void*)sh_test); retarget(base, SH_MERGE_SITE, (void*)sh_merge); }
    // lists A and B: the three calls each, and the element stride `add [esp+10h],0C0h` right after the merge call's `mov ecx,[esp+18xh]`
    int sa_ok = 0, sb_ok = 0;
    if (sh_ok && !b57 && !no_shapes) {
        sa_ok = call_to(base, SA_XFORM_SITE, SH_XFORM) && call_to(base, SA_TEST_SITE, SA_TEST) && call_to(base, SA_MERGE_SITE, SH_MERGE)
             && base[SA_MERGE_SITE + 12] == 0x81 && base[SA_MERGE_SITE + 13] == 0x44 && *(unsigned*)(base + SA_MERGE_SITE + 16) == SH_ELEM;
        sb_ok = call_to(base, SB_XFORM_SITE, SH_XFORM) && call_to(base, SB_TEST_SITE, SB_TEST) && call_to(base, SB_MERGE_SITE, SH_MERGE)
             && base[SB_XFORM_SITE + 5] == 0x8D && base[SB_XFORM_SITE + 6] == 0x86 && *(unsigned*)(base + SB_XFORM_SITE + 7) == 0xA8
             && base[SB_MERGE_SITE + 12] == 0x81 && base[SB_MERGE_SITE + 13] == 0x44 && *(unsigned*)(base + SB_MERGE_SITE + 16) == SH_ELEM;
        g_testA = (sh2_fn)(base + SA_TEST); g_testB = (sh2_fn)(base + SB_TEST);
        char q[MAX_PATH * 2]; wsprintfA(q, "%spar_noshapeskipab.txt", dir);
        if (GetFileAttributesA(q) != INVALID_FILE_ATTRIBUTES || GetEnvironmentVariableA("PXPAR_NOSHAPESKIPAB", NULL, 0) > 0) sa_ok = sb_ok = 0;
        if (sa_ok) { retarget(base, SA_XFORM_SITE, (void*)sh_xformA); retarget(base, SA_TEST_SITE, (void*)sh_testA); retarget(base, SA_MERGE_SITE, (void*)sh_merge); }
        if (sb_ok) { retarget(base, SB_XFORM_SITE, (void*)sh_xformB); retarget(base, SB_TEST_SITE, (void*)sh_testB); retarget(base, SB_MERGE_SITE, (void*)sh_merge); }
    }
    if (b281 && sh_ok) {                                                   // the six loops of 0x24B530 (see sh_xformA1_281), the list C one above included
        static const struct { unsigned xs, ts, tf, ms; unsigned char off; int list; void* xf; } L[] = {
            { 0x24B929, 0x24B938, 0x24CE00, 0x24B94E, 0x20, 0, (void*)sh_xformA1_281 }, { 0x24B999, 0x24B9AE, 0x24C9E0, 0x24B9C4, 0x24, 1, (void*)sh_xformB1_281 },
            { 0x24BA09, 0x24BA1E, 0x24C590, 0x24BA34, 0x28, 2, (void*)sh_xformC1_281 }, { 0x24B7C9, 0x24B7D8, 0x24CE00, 0x24B7EE, 0x2C, 0, (void*)sh_xformA2_281 },
            { 0x24B839, 0x24B84E, 0x24C9E0, 0x24B864, 0x30, 1, (void*)sh_xformB2_281 }, { 0x24B8A9, 0x24B8BE, 0x24C590, 0x24B8D4, 0x34, 2, (void*)sh_xformC2_281 } };
        static const unsigned char pro[] = { 0x55, 0x8B, 0xEC, 0x66, 0x8B, 0x45, 0x14, 0xFF, 0x05 }, frame[] = { 0x81, 0xEC, 0x54, 0x01, 0x00, 0x00, 0x53 };
        int ok = !memcmp(base + 0x24B530, pro, sizeof(pro)) && !memcmp(base + 0x24B53D, frame, sizeof(frame)) && base[0x24B555] == 0x56 && base[0x24B556] == 0x57;
        // the two list-B loops (boxes) are par_281_conv.c's when it has replaced them: its skip has a proof that needs no measured margin
        extern int par_281_conv_boxes(void); const int boxes = par_281_conv_boxes();
        for (int i = 0; ok && i < 6; ++i) {
            if (boxes && L[i].list == 1) continue;
            const unsigned char* x = base + L[i].xs; const unsigned char* m = base + L[i].ms;
            ok = call_to(base, L[i].xs, SH_XFORM) && call_to(base, L[i].ts, L[i].tf) && call_to(base, L[i].ms, SH_MERGE)
              && x[-0x19] == 0x8B && (x[-0x18] == 0x55 || x[-0x18] == 0x4D) && x[-0x17] == L[i].off                  // mov reg,[ebp+list]
              && (L[i].list == 0 ? x[5] == 0x56 : x[5] == 0x8D && x[6] == 0x8E && *(const unsigned*)(x + 7) == 0xA8)     // push esi / lea ecx,[esi+0A8h]
              && m[5] == 0x8B && m[6] == 0x45 && m[7] == 0x08                                                         // mov eax,[ebp+8] (the index)
              && m[11] == 0x81 && m[12] == 0x45 && *(const unsigned*)(m + 14) == SH_ELEM                              // add [ebp+14h],0C0h (the offset)
              && m[18] == 0x40 && m[19] == 0x89 && m[20] == 0x45 && m[21] == 0x08                                     // inc eax / mov [ebp+8],eax
              && m[22] == 0x3B && m[23] == 0x42 && m[24] == 0x04;                                                     // cmp eax,[edx+4] (the count)
        }
        if (no_shapes) ok = 0;
        if (ok) {
            g_testA = (sh2_fn)(base + 0x24CE00); g_testB = (sh2_fn)(base + 0x24C9E0);
            for (int i = 0; i < 6; ++i) { if (boxes && L[i].list == 1) continue;
                                          retarget(base, L[i].xs, L[i].xf); retarget(base, L[i].ts, L[i].list == 0 ? (void*)sh_testA : L[i].list == 1 ? (void*)sh_testB : (void*)sh_test);
                                          retarget(base, L[i].ms, (void*)sh_merge); }
            sa_ok = 1; sb_ok = !boxes;
            if (boxes) logf_("par/tri: 2.8.1 box lists left to par_281_conv.c; the other four shape loops skip elements that cannot reach");
        }
        else {                                                             // only the one list C loop, element by element, as on 2.7.3.57
            g_listlevel = 0; logf_("par/tri: 2.8.1.58 shape loops do not match - lists A and B unchanged");
            retarget(base, SH_XFORM_SITE, (void*)sh_xformC); retarget(base, SH_TEST_SITE, (void*)sh_test); retarget(base, SH_MERGE_SITE, (void*)sh_merge);
        }
    }
    FlushInstructionCache(GetCurrentProcess(), NULL, 0);
    logf_("par/tri: %s; triangles %s, shapes %s", g_mode == 1 ? "collision tests that cannot reach are skipped" : g_mode == 2 ? "CHECK mode: every test runs, "
          "the ones that would be skipped are checked for any effect" : g_shadow ? "statistics and the scratch-buffer experiment" : "statistics (par_tristat.txt)",
          tri_ok ? "on" : b281 ? "par_281_conv.c's" : "signature mismatch - unchanged", sh_ok ? "on" : no_shapes ? "off (par_noshapeskip.txt)" : "signature mismatch - unchanged");
    logf_("par/tri: shape lists A / B (the two before it): %s / %s; whole-list skip %s; triangle box cache %s", sa_ok ? "on" : "off", sb_ok ? "on" : "off",
          g_listlevel ? "on" : "off", bins ? "on" : bins_why);
    if (bins && g_tb_min != TB_MIN) logf_("par/tri: triangle box cache from %u triangles (PXPAR_TRIBOX_MIN)", g_tb_min);
    if (g_still) logf_("par/still: stillness statistics on (par_stillstat.txt)%s", tri_ok ? "" : " - but the triangle loop is not hooked, so nothing is counted");
}
// ---------------------------------------------------------------- Mirror's Edge: the bundled 2.8.0.7 core (2,976,848 bytes, CRC32 BC1603A1; par.c identifies it)
// Its six shape loops in the per-shape routine 0x1B8830, in code order: D, E, F (arguments +190h / +194h / +198h), then a call 0x1B7E50 on the particle state,
// then A, B, C (+184h / +188h / +18Ch), then the triangle loop. Per list: where the loop loads the list (`mov reg,[esp+off]` at the loop head), the three
// calls, and the element stride `add [esp+10h],0C0h` after the merge call's `mov ecx,[esp+off]`.
typedef struct MeList { unsigned head, off, xform_site, test_site, test, merge_site; void* xf; void* tw; } MeList;
#define ME_TS_SITE 0x1B8E13
#define ME_TS_LOOP 0x1B9970
#define ME_TS_TRI  0x1B9130
#define ME_XFORM   0x1B74E0
#define ME_MERGE   0x1B83F0
#define ME_TEST_A  0x1BA480                // on the element itself
#define ME_TEST_B  0x1BA030                // on element +A8
#define ME_TEST_C  0x1B9BC0                // on element +A8
void par_280_coll_install(unsigned char* base, const char* dir)
{
    int no_shapes = 0;
    if (!coll_modes(dir, &no_shapes)) return;
    g_nlists = 6;
    g_listlevel = !file_or_env(dir, "par_nolistskip.txt", "PXPAR_NOLISTSKIP");
    g_tri = (tri_fn)(base + ME_TS_TRI); g_xform = (sh3_fn)(base + ME_XFORM); g_merge = (sh3_fn)(base + ME_MERGE);
    g_testA = (sh2_fn)(base + ME_TEST_A); g_testB = (sh2_fn)(base + ME_TEST_B); g_test = (sh2_fn)(base + ME_TEST_C);
    // The triangle call: redirected here, or, when the Mode 3 shard-sleep prototype (me_shard_sleep.h, PXPAR_ME_SHARD_SLEEP) has redirected it already, its
    // pointer to the native loop is pointed at tri_loop instead.
    int tri_ok = !memcmp(base + ME_TS_LOOP, loop_sig, sizeof(loop_sig)) && call_to(base, ME_TS_LOOP + 0x1F, ME_TS_TRI), tri_behind = 0;
    if (tri_ok && !call_to(base, ME_TS_SITE, ME_TS_LOOP)) { extern int par_280_me_triangles_via(void* loop); tri_ok = tri_behind = par_280_me_triangles_via((void*)tri_loop); }
    MeList L[6] = {
        { 0x1B8CB0, 0x184, 0x1B8CCD, 0x1B8CDD, ME_TEST_A, 0x1B8CF2, (void*)sh_xformA, (void*)sh_testA },
        { 0x1B8D20, 0x188, 0x1B8D3D, 0x1B8D53, ME_TEST_B, 0x1B8D68, (void*)sh_xformB, (void*)sh_testB },
        { 0x1B8DA0, 0x18C, 0x1B8DBD, 0x1B8DD3, ME_TEST_C, 0x1B8DE8, (void*)sh_xformC, (void*)sh_test },
        { 0x1B8B33, 0x190, 0x1B8B50, 0x1B8B60, ME_TEST_A, 0x1B8B75, (void*)sh_xformD, (void*)sh_testA },
        { 0x1B8BA3, 0x194, 0x1B8BC0, 0x1B8BD6, ME_TEST_B, 0x1B8BEB, (void*)sh_xformE, (void*)sh_testB },
        { 0x1B8C20, 0x198, 0x1B8C3D, 0x1B8C53, ME_TEST_C, 0x1B8C68, (void*)sh_xformF, (void*)sh_test },
    };
    int ok[6], n_ok = 0;
    for (int i = 0; i < 6; ++i) {
        const MeList* l = &L[i]; const unsigned char* m = base + l->merge_site;
        ok[i] = !no_shapes && base[l->head] == 0x8B && base[l->head + 2] == 0x24 && *(const unsigned*)(base + l->head + 3) == l->off
             && call_to(base, l->xform_site, ME_XFORM) && call_to(base, l->test_site, l->test) && call_to(base, l->merge_site, ME_MERGE)
             && (l->test == ME_TEST_A ? base[l->xform_site + 5] == 0x56                                                     // push esi: the element itself
                                      : base[l->xform_site + 5] == 0x8D && base[l->xform_site + 6] == 0x86 && *(const unsigned*)(base + l->xform_site + 7) == 0xA8)
             && m[5] == 0x8B && m[7] == 0x24 && *(const unsigned*)(m + 8) == l->off                                          // mov ecx,[esp+off]
             && m[12] == 0x81 && m[13] == 0x44 && m[14] == 0x24 && m[15] == 0x10 && *(const unsigned*)(m + 16) == SH_ELEM;    // add [esp+10h],0C0h
    }
    for (int i = 0; i < 6; ++i) n_ok += ok[i];
    if (n_ok != 6) n_ok = 0;                                                  // all six or none: they are one routine
    if (tri_ok && !tri_behind) retarget(base, ME_TS_SITE, (void*)tri_loop);
    if (n_ok) for (int i = 0; i < 6; ++i) { retarget(base, L[i].xform_site, L[i].xf); retarget(base, L[i].test_site, L[i].tw); retarget(base, L[i].merge_site, (void*)sh_merge); }
    FlushInstructionCache(GetCurrentProcess(), NULL, 0);
    logf_("par/tri: 2.8.0.7: %s; triangles %s, shapes (six lists) %s; whole-list skip %s", g_mode == 1 ? "collision tests that cannot reach are skipped"
          : g_mode == 2 ? "CHECK mode: every test runs, the ones that would be skipped are checked for any effect" : g_shadow ? "statistics and the scratch-buffer experiment"
          : "statistics (par_tristat.txt)", tri_behind ? "on (behind the shard sleep)" : tri_ok ? "on" : "signature mismatch - unchanged",
          n_ok ? "on" : no_shapes ? "off (par_noshapeskip.txt)" : "signature mismatch - unchanged", g_listlevel ? "on" : "off");
    if (!n_ok && !no_shapes) logf_("par/tri: 2.8.0.7 shape lists matched: A %d B %d C %d D %d E %d F %d", ok[0], ok[1], ok[2], ok[3], ok[4], ok[5]);
    if (g_still) logf_("par/still: stillness statistics on (par_stillstat.txt)%s", tri_ok ? "" : " - but the triangle loop is not hooked, so nothing is counted");
}
