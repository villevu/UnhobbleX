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
#include <windows.h>
#include <string.h>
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

typedef struct Stat {
    unsigned long long calls, tris, max_tris, n[TS_NB], effect[TS_NB], skipped, bad;
    unsigned long long sh, sh_n[SH_NB], sh_effect[SH_NB], sh_skipped, sh_bad, shadow, shadow_bad[2];
    unsigned long long sl[3], sl_skipped[3], sl_bad[3];   // per shape list A, B, C (C = the list above)
    unsigned long long pad[2];                             // 320 bytes: whole cache lines, so threads never share one
} Stat;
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
    logf_("par/shape: per list A / B / C: %llu / %llu / %llu tests, skipped %llu / %llu / %llu, of those changed something %llu / %llu / %llu",
          s.sl[0], s.sl[1], s.sl[2], s.sl_skipped[0], s.sl_skipped[1], s.sl_skipped[2], s.sl_bad[0], s.sl_bad[1], s.sl_bad[2]);
    if (g_mode == 1) { extern volatile LONG g_jump_bad;
        logf_("par/tri: %llu triangle tests, %.1f%% skipped; %llu shape tests, %.1f%% skipped; element jumps that landed wrong: %ld", s.tris, 100.0 * s.skipped / T, s.sh, 100.0 * s.sh_skipped / H, g_jump_bad); return; }
    if (g_mode == 2) {
        logf_("par/tri: check: %llu triangle tests, %.1f%% would be skipped, %llu of those changed the particle state; %llu shape tests, %.1f%% would be skipped, "
              "%llu of those changed the state or the element; cached shape bounds or SSE triangle tests that differed: %ld", s.tris, 100.0 * s.skipped / T, s.bad, s.sh, 100.0 * s.sh_skipped / H, s.sh_bad, g_bound_bad);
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

// ---------------------------------------------------------------- triangles
static void __fastcall tri_loop(void* ctx, void* edx, unsigned char* state, TriList* list)
{
    Stat* st = my_stat();
    float r, lo[3], hi[3]; int skip_ok = radius_ok(ctx, &r); float lim = 3 * r;
    move_box(state, lo, hi);
    st->calls++; st->tris += list->count; if (list->count > st->max_tris) st->max_tris = list->count;
    unsigned char entry[TS_STATE]; if (g_still) memcpy(entry, state, TS_STATE);
    if (g_mode == 1) {                                                  // normal: skip the tests that cannot reach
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
        for (unsigned i = 0; i < list->count; ++i) {
            const float* t = (const float*)(list->tri + 36 * i);
            float gap = tri_gap(t, lo, hi);
            int would_skip = skip_ok && gap > lim;
            if (skip_ok && would_skip != tri_far(t, _mm_setr_ps(lo[0], lo[1], lo[2], 0), _mm_setr_ps(hi[0], hi[1], hi[2], 0), lim)) _InterlockedIncrement(&g_bound_bad);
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

// ---------------------------------------------------------------- shapes: transform, test, merge of one element
static __declspec(thread) int t_watch, t_cls, t_list; static __declspec(thread) float t_gapr;
static __declspec(thread) unsigned char t_before[TS_STATE], t_elem[SH_ELEM], t_state0[SH_STATE];
static void shadow(Stat* st, void* ctx, const unsigned char* state_after, const unsigned char* elem)   // the scratch-buffer experiment
{
    unsigned char sv[SH_STATE], buf[SH_BUF];
    for (int v = 0; v < 2; ++v) {
        memcpy(sv, t_state0, SH_STATE); memset(buf, v ? 0x00 : 0xFF, SH_BUF);                  // 0xFF..: NaN in every float field; then zeros
        g_xform(ctx, NULL, buf, sv, (void*)elem);
        if (t_list == 0) g_testA(ctx, NULL, buf, (void*)elem); else (t_list == 1 ? g_testB : g_test)(ctx, NULL, buf, (void*)(elem + 0xA8));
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
                logf_("par/shape: check: list %c element at gap %.2fr changed %s; element type %08X, moved %.3f this step; state words:%s", 'A' + t_list, t_gapr,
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
void par_273_coll_install(unsigned char* base, const char* dir)
{
    char p[MAX_PATH * 2];
    wsprintfA(p, "%spar_shapeshadow.txt", dir);
    if (GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES) { g_mode = 3; g_shadow = 1; }   // experiment: reruns every shape test (perturbs contacts)
    wsprintfA(p, "%spar_tristat.txt", dir);
    if (!g_mode && (GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES || GetEnvironmentVariableA("PXPAR_TRISTAT", NULL, 0) > 0)) g_mode = 3;
    wsprintfA(p, "%spar_tricheck.txt", dir);
    if (!g_mode && (GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES || GetEnvironmentVariableA("PXPAR_TRICHECK", NULL, 0) > 0)) g_mode = 2;
    wsprintfA(p, "%spar_notriskip.txt", dir);
    if (!g_mode && GetFileAttributesA(p) == INVALID_FILE_ATTRIBUTES && GetEnvironmentVariableA("PXPAR_NOTRISKIP", NULL, 0) == 0) g_mode = 1;
    wsprintfA(p, "%spar_stillstat.txt", dir);
    g_still = GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES || GetEnvironmentVariableA("PXPAR_STILLSTAT", NULL, 0) > 0;
    if (!g_mode) { logf_("par/tri: par_notriskip.txt present - every collision test runs%s", g_still ? " (par_stillstat.txt needs the hook: no statistics)" : ""); return; }
    wsprintfA(p, "%spar_noshapeskip.txt", dir);
    int no_shapes = g_mode == 1 && (GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES || GetEnvironmentVariableA("PXPAR_NOSHAPESKIP", NULL, 0) > 0);   // triangles only
    static const unsigned char loop_sig[] = { 0x55, 0x56, 0x57, 0x8B, 0x7C, 0x24, 0x14, 0x33, 0xF6, 0x39, 0x77, 0x04, 0x8B, 0xE9, 0x76, 0x20, 0x53, 0x33, 0xDB,
        0x8B, 0x07, 0x8B, 0x4C, 0x24, 0x14, 0x03, 0xC3, 0x50, 0x51, 0x8B, 0xCD, 0xE8, 0x9C, 0xF7, 0xFF, 0xFF, 0x83, 0xC6, 0x01, 0x83, 0xC3, 0x24, 0x3B, 0x77,
        0x04, 0x72, 0xE4, 0x5B, 0x5F, 0x5E, 0x5D, 0xC2, 0x08, 0x00 };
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
    logf_("par/tri: shape lists A / B (the two before it): %s / %s; whole-list skip %s", sa_ok ? "on" : "off", sb_ok ? "on" : "off", g_listlevel ? "on" : "off");
    if (g_still) logf_("par/still: stillness statistics on (par_stillstat.txt)%s", tri_ok ? "" : " - but the triangle loop is not hooked, so nothing is counted");
}
