// par_281_conv.c - exact SSE2 rewrites of two particle-shape tests of the 2.8.1.57 / 2.8.1.58 PhysX cores, the hottest code of the fluid
// collision stage (par_280.c threads that stage):
//   core+0x24CA80  a particle against a convex shape (its planes), rewritten whole;
//   core+0x24BC20  a particle against one triangle of a mesh: the loop that calls it (core+0x24C350) is replaced, and an exact test skips the
//                  triangles where the original writes nothing (99% of them in Darkest of Days); a contact runs the original.
// Both are called tens of millions of times a second in Darkest of Days' benchmark. The originals are x87 code that reads the FPU status word
// after almost every comparison; this is the same computation in SSE2 doubles.
//
// Why it is exact: the game's threads run the x87 unit with 53-bit precision and round-to-nearest (control word 0x027F; checked on every call,
// as is MXCSR - no flush-to-zero, no denormals-are-zero, round-to-nearest - once per piece of threaded work, and anything else runs the
// original). Every input is a float, so
// every x87 intermediate here fits the double range and an SSE2 double operation gives the same bits as the x87 one. The operations are done in
// the original order (only a + b vs b + a differs, which IEEE makes equal), values the original stores in float locals are rounded to float at the
// same points, and the comparisons keep the original's handling of NaN (unordered) and equality. Where the original would write stack memory it
// never initialised (no plane ever updated that local - only with distances beyond +-FLT_MAX or no planes at all), the original runs instead.
//
// loader/par_281_conv_test.c compares both with the core's own functions: recorded game calls and generated ones (for the convex test every output
// byte; for the triangle test, that nothing is skipped that the original would write). Recordings come from the diagnostic build (par_281_rec.c).
//
// Convex test layout (from the core's code):  this+0x20 float R (particle radius).  r: +0x00 float out (time of impact), +0x04 u16 flags (in: bit 1 = skip the
// push-out; out: |= 4 hit or start inside, |= 0x10 / 8 end point pushed out), +0x08 A (start), +0x14 B (end), +0x20 out normal, +0x2C out position.
// Planes: { nx, ny, nz, d } x n.
#include <windows.h>
#include <float.h>
#include <emmintrin.h>
#include <immintrin.h>
#include <intrin.h>
#include <math.h>
#include <string.h>
#include <stdlib.h>
// a*b+c must stay two rounded operations, as on the x87 (no fused multiply-add, whatever the target)
#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(_MSC_VER)
#pragma fp_contract(off)
#endif

static __inline double F(const unsigned char* p, int o) { return (double)*(const float*)(p + o); }
// The outputs: a normal (copied from a plane) and a position. Which NaN comes out of an x87 and an SSE2 operation differs when NaNs meet (the
// comparisons do not), and the x87 copies a plane value through a float load and store (an SNaN comes out quiet): so when any of the six would be
// a NaN, the original runs instead.
typedef struct Out { float n[3], p[3]; } Out;
static __inline int isnanf_(float f) { return f != f; }
static __inline int out_ok(Out* o, const float* n, double x, double y, double z)
{
    o->n[0] = n[0]; o->n[1] = n[1]; o->n[2] = n[2]; o->p[0] = (float)x; o->p[1] = (float)y; o->p[2] = (float)z;
    return !(isnanf_(o->n[0]) | isnanf_(o->n[1]) | isnanf_(o->n[2]) | isnanf_(o->p[0]) | isnanf_(o->p[1]) | isnanf_(o->p[2]));
}
static __inline void put(unsigned char* r, const Out* o) { memcpy(r + 0x20, o->n, 12); memcpy(r + 0x2C, o->p, 12); }

// 1: done (r updated exactly as the original would); 0: run the original (r untouched)
static int conv_scalar(const unsigned char* self, unsigned char* r, unsigned n, const float* pl)
{
    const double Ax = F(r, 0x08), Ay = F(r, 0x0C), Az = F(r, 0x10), Bx = F(r, 0x14), By = F(r, 0x18), Bz = F(r, 0x1C);
    const float Rf = *(const float*)(self + 0x20); const double R = Rf;
    const double Dx = (float)(Bx - Ax), Dy = (float)(By - Ay), Dz = (float)(Bz - Az);       // float locals [ebp-34h] [ebp-30h] [ebp-2Ch]
    const double R2 = (float)(R + R);                                                          // [ebp-28h]
    const double K0 = -FLT_MAX, V = 0.0;
    float m4 = -FLT_MAX, m8 = FLT_MAX, m10 = -FLT_MAX, mC = -FLT_MAX;                          // [ebp-4] [ebp-8] [ebp-10h] [ebp-0Ch]
    double U = K0;                                                                              // kept in an x87 register: not rounded to float
    unsigned fl = 0;
    const float *n40 = 0, *n64 = 0, *n58 = 0, *n4c = 0;
    for (unsigned i = 0; i < n; ++i, pl += 4) {
        const double nx = pl[0], ny = pl[1], nz = pl[2], d = pl[3];
        const double dB = ((By * ny + nx * Bx) + Bz * nz) - d;
        const double nxAx = nx * Ax;
        const double s = (Ay * ny + nxAx) + Az * nz;
        const double dA = s - d;
        if (!(dA <= V)) fl |= 8;                                                                // start point outside this plane (or NaN)
        else if (m4 < dA) { m4 = (float)dA; n40 = pl; }
        if (!(R >= dB)) fl |= 1;
        else if (m10 < dB) { m10 = (float)dB; n64 = pl; }
        if (!(R2 >= dB)) fl |= 4;
        else if (dB > V) { if (!(K0 == (double)mC)) fl |= 4; else { mC = (float)dB; n58 = pl; } }
        const double e = (ny * Dy + nx * Dx) + Dz * nz;
        if (V == e) { if (dB > V) fl |= 2; }
        else {
            const double q = (d - s) / e;
            if (e < V) { if (q > U) { U = q; n4c = pl; } }
            else if ((double)m8 > q) m8 = (float)q;                                             // e > 0, or e NaN
        }
    }
    if (!(fl & 8)) {                                                                            // inside every plane at the start
        if (!n40) return 0;
        const double k = R - (double)m4;
        Out o; if (!out_ok(&o, n40, n40[0] * k + Ax, n40[1] * k + Ay, n40[2] * k + Az)) return 0;
        *(unsigned short*)(r + 4) |= 4; *(float*)r = 0.0f; put(r, &o);
        return 1;
    }
    if (V <= U && 1.0 > U && (double)m8 >= U && !(fl & 2)) {                                    // hits a plane at time U
        if (!n4c) return 0;
        const double xr = n4c[0] * R, yr = n4c[1] * R, zr = n4c[2] * R;
        Out o; if (!out_ok(&o, n4c, xr + (Dx * U + Ax), yr + (Dy * U + Ay), zr + (Dz * U + Az))) return 0;
        put(r, &o); *(unsigned short*)(r + 4) |= 4; *(float*)r = (float)U;
        return 1;
    }
    if (r[4] & 2) return 1;
    if ((!(fl & 4) && !n58) || (!(fl & 1) && !n64)) return 0;
    Out o1, o2;
    if (!(fl & 4)) { const double k = R - (double)mC;  if (!out_ok(&o1, n58, n58[0] * k + Bx, n58[1] * k + By, n58[2] * k + Bz)) return 0; }  // pushed out along the one plane it crossed
    if (!(fl & 1)) { const double k = R - (double)m10; if (!out_ok(&o2, n64, n64[0] * k + Bx, n64[1] * k + By, n64[2] * k + Bz)) return 0; } // within R of every plane: along the nearest
    if (!(fl & 4)) { put(r, &o1); *(unsigned short*)(r + 4) |= 0x10; }
    if (!(fl & 1)) { put(r, &o2); *(unsigned short*)(r + 4) |= 8; }
    return 1;
}

// Six planes (every call in Darkest of Days' benchmark: boxes), two planes per SSE2 operation, the same operations in the same order per plane
// as above, so the same values. It only decides whether the call ends without writing anything - the case of nearly every call - and leaves
// everything else to conv_scalar. The running maximum and minimum of the loop above do not depend on the order of the planes here: U is a plain
// maximum (never rounded) and the [ebp-8] minimum always ends as the float rounding of the smallest crossing time (rounding is monotonic), and the
// flag 4 rule "a second plane crossed within 2R" is a count. Returns 1 when nothing would be written, 0 when conv_scalar has to decide.
static __inline __m128d pair(const float* pl, int c) { return _mm_set_pd((double)pl[4 + c], (double)pl[c]); }
static int conv6_no_write(const unsigned char* self, const unsigned char* r, const float* pl)
{
    const double ax = F(r, 0x08), ay = F(r, 0x0C), az = F(r, 0x10), bx = F(r, 0x14), by = F(r, 0x18), bz = F(r, 0x1C);
    const double R = *(const float*)(self + 0x20);
    const __m128d Ax = _mm_set1_pd(ax), Ay = _mm_set1_pd(ay), Az = _mm_set1_pd(az), Bx = _mm_set1_pd(bx), By = _mm_set1_pd(by), Bz = _mm_set1_pd(bz);
    const __m128d Dx = _mm_set1_pd((float)(bx - ax)), Dy = _mm_set1_pd((float)(by - ay)), Dz = _mm_set1_pd((float)(bz - az));
    const __m128d Rv = _mm_set1_pd(R), R2 = _mm_set1_pd((float)(R + R)), zero = _mm_setzero_pd();
    const __m128d K0 = _mm_set1_pd(-FLT_MAX), inf = _mm_set1_pd(HUGE_VAL);
    __m128d out8 = zero, f1 = zero, f4 = zero, f2 = zero, umax = K0, qmin = inf; int cand4 = 0;
    for (int k = 0; k < 3; ++k, pl += 8) {
        const __m128d nx = pair(pl, 0), ny = pair(pl, 1), nz = pair(pl, 2), d = pair(pl, 3);
        const __m128d dB = _mm_sub_pd(_mm_add_pd(_mm_add_pd(_mm_mul_pd(By, ny), _mm_mul_pd(nx, Bx)), _mm_mul_pd(Bz, nz)), d);
        const __m128d s = _mm_add_pd(_mm_add_pd(_mm_mul_pd(Ay, ny), _mm_mul_pd(nx, Ax)), _mm_mul_pd(Az, nz));
        const __m128d dA = _mm_sub_pd(s, d);
        const __m128d e = _mm_add_pd(_mm_add_pd(_mm_mul_pd(ny, Dy), _mm_mul_pd(nx, Dx)), _mm_mul_pd(Dz, nz));
        const __m128d q = _mm_div_pd(_mm_sub_pd(d, s), e);
        out8 = _mm_or_pd(out8, _mm_cmpnle_pd(dA, zero));                                        // !(dA <= 0)
        f1 = _mm_or_pd(f1, _mm_cmpnge_pd(Rv, dB));                                              // !(R >= dB)
        f4 = _mm_or_pd(f4, _mm_cmpnge_pd(R2, dB));                                              // !(2R >= dB)
        { const int m = _mm_movemask_pd(_mm_and_pd(_mm_cmpge_pd(R2, dB), _mm_cmpgt_pd(dB, zero))); cand4 += (m & 1) + (m >> 1); }
        const __m128d e0 = _mm_cmpeq_pd(e, zero), eneg = _mm_cmplt_pd(e, zero), qok = _mm_cmpord_pd(q, q);
        f2 = _mm_or_pd(f2, _mm_and_pd(e0, _mm_cmpgt_pd(dB, zero)));
        const __m128d ua = _mm_and_pd(eneg, qok), mb = _mm_andnot_pd(_mm_or_pd(eneg, e0), qok);   // e < 0: entry time; e > 0 or NaN: exit time
        umax = _mm_max_pd(umax, _mm_or_pd(_mm_and_pd(ua, q), _mm_andnot_pd(ua, K0)));
        qmin = _mm_min_pd(qmin, _mm_or_pd(_mm_and_pd(mb, q), _mm_andnot_pd(mb, inf)));
    }
    if (!_mm_movemask_pd(out8)) return 0;                                                        // starts inside: writes
    const double U = _mm_cvtsd_f64(_mm_max_sd(umax, _mm_unpackhi_pd(umax, umax)));
    const double qm = _mm_cvtsd_f64(_mm_min_sd(qmin, _mm_unpackhi_pd(qmin, qmin)));
    const double m8 = qm < FLT_MAX ? (double)(float)qm : FLT_MAX;
    if (0.0 <= U && 1.0 > U && m8 >= U && !_mm_movemask_pd(f2)) return 0;                        // hits: writes
    if (r[4] & 2) return 1;
    return _mm_movemask_pd(f4) || cand4 >= 2 ? (_mm_movemask_pd(f1) ? 1 : 0) : 0;              // both push-outs ruled out: nothing written
}

// 1: done (r updated exactly as the original would); 0: run the original (r untouched)
int par_281_conv_exact(const unsigned char* self, unsigned char* r, unsigned n, const float* pl)
{
    if (n == 6 && conv6_no_write(self, r, pl)) return 1;
    return conv_scalar(self, r, n, pl);
}

// core+0x24BC20, __thiscall(this, P* p, const float tri[9]), ret 8: a particle against one triangle (vertex v0, edges e1, e2). this+0x20 = the
// particle radius R; p+0x00 flags (bit 1: skip the contact), p+0x70 A (old position), p+0x7C B (new position). It finds the point of the triangle
// nearest B (with the clamped barycentric s, t of the original) and the plane crossing of the path A->B, and only when one of them makes a contact do
// its helpers (core+0x24A000, +0x24A070, +0x24AED0) write into p. In Darkest of Days' benchmark 99.2% of the calls write nothing.
// tri_no_write follows the original's arithmetic step by step up to each of its exits (operands in the same order, every value it keeps in a float
// local rounded to float at the same point, the FLT_MIN floors it puts on a denominator, and its NaN handling in every comparison), and answers 1 only
// where the original returns without calling a helper; everything else (a contact) runs the original. With only a decision to make, which NaN a
// sum produces never matters: every comparison treats them all the same.
static int tri_full(const unsigned char* self, const unsigned char* p, const float* T)
{
    const double r = *(const float*)(self + 0x20);
    const float L1c = (float)(r * r), L18 = (float)((r * r) * 4.0);
    const double Ax = F(p, 0x70), Ay = F(p, 0x74), Az = F(p, 0x78), Bx = F(p, 0x7C), By = F(p, 0x80), Bz = F(p, 0x84);
    const float Dx = (float)(Bx - Ax), Dy = (float)(By - Ay), Dz = (float)(Bz - Az);
    const double v0x = T[0], v0y = T[1], v0z = T[2], e1x = T[3], e1y = T[4], e1z = T[5], e2x = T[6], e2y = T[7], e2z = T[8];
    const double dx = v0x - Bx, dy = v0y - By, dz = v0z - Bz;
    const double a = (e1x * e1x + e1y * e1y) + e1z * e1z;
    const double b = (e1x * e2x + e1y * e2y) + e1z * e2z;
    const double c = (e2x * e2x + e2y * e2y) + e2z * e2z;
    const double d = (e1y * dy + e1x * dx) + e1z * dz;
    const double e = (dy * e2y + dx * e2x) + dz * e2z;
    float L14 = (float)a, L10 = (float)c;
    const float Pc = (float)d, P8 = (float)e;
    const double sn = e * b - d * c;
    const float L54 = (float)(d * b - e * a), L50 = (float)(c * a - b * b);
    const double fmin = FLT_MIN;
    int dl = 0; double s, t;
    if (sn <= 0.0) {                                                  // nearest point on the edge s = 0
        double cc = c; if (fmin > cc) { cc = fmin; L10 = FLT_MIN; }
        s = 0.0; t = -((double)P8 / cc);
    } else {
        const double tn = L54;
        if (tn <= 0.0) {                                              // on the edge t = 0
            double aa = a; if (fmin > aa) { aa = fmin; L14 = FLT_MIN; }
            s = -((double)Pc / aa); t = 0.0;
        } else if ((double)L50 < tn + sn) {                           // on the edge s + t = 1
            double den = ((a + c) - b) - b; if (fmin > den) den = fmin;
            s = (((c + (double)P8) - b) - (double)Pc) / den; t = 1.0 - s;
        } else {                                                      // inside
            double D = L50; if (fmin > D) D = fmin;
            const double inv = 1.0 / D;
            s = sn * inv; t = inv * (double)L54; dl = 1;
        }
    }
    if (s < 0.0) s = 0.0;
    if (t < 0.0) t = 0.0;
    if (!(s < 1.0)) s = 1.0;
    if (!(t < 1.0)) t = 1.0;
    const float L6c = (float)(e1y * s);
    const double X1 = e1x * s + v0x, Z1 = s * e1z + v0z;
    const float Y1 = (float)((double)L6c + v0y);
    const double Xc = t * e2x + X1, Yc = t * e2y + (double)Y1, Zc = t * e2z + Z1;
    const double ux = Bx - Xc, uy = By - Yc, uz = Bz - Zc;
    const float uyF = (float)uy, uzF = (float)uz;
    const float d2 = (float)((ux * ux + uy * uy) + uz * uz);
    const double nx = e1y * e2z - e1z * e2y, ny = e1z * e2x - e1x * e2z, nz = e1x * e2y - e1y * e2x;
    int Fl = ((ux * nx + ny * (double)uyF) + nz * (double)uzF) >= 0.0;  // B on the front side
    int G = dl && (double)d2 < (double)L18 && Fl;
    Fl = Fl && (double)L1c > (double)d2;                              // and within R of the triangle
    if (Fl || G) return (p[0] & 2) ? 1 : 0;                           // a contact, unless bit 1 says skip (then the original returns)
    // the path A->B against the triangle's plane
    const float numF = (float)(((v0y - Ay) * ny + (v0x - Ax) * nx) + (v0z - Az) * nz);
    const double den = (nx * (double)Dx + ny * (double)Dy) + nz * (double)Dz, nf = numF;
    if (!(nf < 0.0 || nf != nf)) return 1;
    if (!(nf > den || nf != nf || den != den)) return 1;
    const double q = nf / den;
    const double Ix = (double)Dx * q + Ax;
    const float IyF = (float)((double)(float)((double)Dy * q) + Ay), IzF = (float)(q * (double)Dz + Az);
    const double hx = v0x - Ix;
    const float hxF = (float)hx, hyF = (float)(v0y - (double)IyF), hzF = (float)(v0z - (double)IzF);
    const double u2 = ((double)hyF * e2y + (double)hxF * e2x) + (double)hzF * e2z;
    const float u1F = (float)((hx * e1x + e1y * (double)hyF) + e1z * (double)hzF), u2F = (float)u2;
    const double sn2 = u2 * b - (double)u1F * (double)L10;
    const float tn2F = (float)(b * (double)u1F - (double)u2F * (double)L14);
    const double eps = (double)L50 * (double)1e-4f;
    if (!(-eps <= sn2)) return 1;
    if (!((double)tn2F >= -eps)) return 1;
    if (!(eps + (double)L50 >= sn2 + (double)tn2F)) return 1;
    return 0;                                                         // the crossing is inside the triangle: a contact
}

// The fast path, for the ~99% of candidate triangles that are not near the particle at all.
// (1) The nearest point C the original computes is v0 + s*e1 + t*e2 with s and t clamped to [0, 1] (a NaN s or t becomes 1), so in exact arithmetic it
// lies in the box of the parallelogram v0, v0+e1, v0+e2, v0+e1+e2; the original's roundings (two to float on the y axis, the rest in double) move it
// by less than 3 * 2^-24 * (|v0| + |e1| + |e2|) on an axis. If on some axis B is further than 2R from that box by more than a margin m of 1e-6 times
// the size of the values on that axis (a hundred times that error), the original's squared distance d2 (rounded to float last) is >= float(4 R^2),
// which is its L18, and >= its L1c = float(R^2): neither contact on the nearest point can happen (both need d2 below one of them), whatever the
// flags. (2) The original then goes on to the plane crossing of A->B; its first two tests (no division) are computed here exactly as in tri_full, and
// only when the path does cross the plane does tri_full decide. All inputs must be finite and below 1e30 (so no product or sum overflows or makes a
// NaN), and R in [0, 1e30); anything else goes to tri_full.
#ifdef PAR_281_CONV_TEST
static unsigned long long g_tri_fast;
#endif
static __inline int fin(double x) { return x > -1e30 && x < 1e30; }
static int tri_no_write(const unsigned char* self, const unsigned char* p, const float* T)
{
    const double R = *(const float*)(self + 0x20);
    const double A[3] = { F(p, 0x70), F(p, 0x74), F(p, 0x78) }, B[3] = { F(p, 0x7C), F(p, 0x80), F(p, 0x84) };
    if (!(R >= 0.0 && R < 1e30)) return tri_full(self, p, T);
    int ok = 1, away = 0;
    for (int k = 0; k < 3; ++k) {
        const double v = T[k], e = T[3 + k], f = T[6 + k];
        ok &= fin(v) & fin(e) & fin(f) & fin(A[k]) & fin(B[k]);
        const double c1 = v + e, c2 = v + f, c3 = c1 + f;
        const double l1 = v < c1 ? v : c1, l2 = c2 < c3 ? c2 : c3, h1 = v > c1 ? v : c1, h2 = c2 > c3 ? c2 : c3;
        const double lo = l1 < l2 ? l1 : l2, hi = h1 > h2 ? h1 : h2;           // (a NaN input is caught by ok)
        const double m = 1e-6 * (fabs(v) + fabs(e) + fabs(f) + fabs(B[k])) + 1e-37, w = 2.0 * R * (1.0 + 1e-6);
        away |= (B[k] - w > hi + m) | (B[k] + w < lo - m);
    }
    if (!ok || !away) return tri_full(self, p, T);
#ifdef PAR_281_CONV_TEST
    ++g_tri_fast;
#endif
    // the original's plane-crossing tests, as in tri_full
    const double e1x = T[3], e1y = T[4], e1z = T[5], e2x = T[6], e2y = T[7], e2z = T[8];
    const double nx = e1y * e2z - e1z * e2y, ny = e1z * e2x - e1x * e2z, nz = e1x * e2y - e1y * e2x;
    const float Dx = (float)(B[0] - A[0]), Dy = (float)(B[1] - A[1]), Dz = (float)(B[2] - A[2]);
    const float numF = (float)((((double)T[1] - A[1]) * ny + ((double)T[0] - A[0]) * nx) + ((double)T[2] - A[2]) * nz);
    const double den = (nx * (double)Dx + ny * (double)Dy) + nz * (double)Dz, nf = numF;
    if (!(nf < 0.0 || nf != nf)) return 1;
    if (!(nf > den || nf != nf || den != den)) return 1;
    return tri_full(self, p, T);
}

// ---- the triangle list, two triangles at a time ----
// Everything in the fast path above that depends only on the triangle (the box of its parallelogram, the triangle's share of the margin, the normal
// e1 x e2, which the original computes the same way) is computed once per list (the list is the packet's: core+0x2AD6E0 fills it once per packet,
// and every particle of the packet runs it). Per particle and triangle there remain the "away" test and the two plane-crossing tests, here with SSE2
// for two triangles at once (kept side by side, 208 bytes a pair) and the same operations in the same order, so the same values; the margin is the fast path's own (any margin at least a
// hundred times the rounding error will do: here the margins are folded into the cached box, lo - 1e-6 (|v|+|e|+|f|) and hi + the same, and into the
// particle's B -/+ (2R (1 + 1e-6) + 1e-6 |B| + 1e-37); the roundings of those sums, below 2^-52 of the values, change the margin by nothing that
// matters). A triangle that is not decided here goes through tri_no_write and, on a contact, the original; the
// original can move the particle (A, B), so after every call of the original the particle is read again and the next triangle decided anew.
typedef struct TriPair { __m128d lo[3], hi[3], n[3], v[3], ok; } TriPair;            // two triangles, lane 0 and lane 1
typedef struct TriCache { const unsigned char* tri; unsigned n, serial, cap; TriPair* d; void* mem; int wide; } TriCache;   // cap in bytes; wide: TriQuads
static int g_tri_avx;                                   // the four-at-a-time AVX path (tri_avx_init: CPU and OS support it, PXPAR_NOAVX not set)
static void tri_fill_quads(TriCache* c, const unsigned char* list, unsigned n);
static int tri_cache_fill(TriCache* c, const unsigned char* list, unsigned n)
{
    const unsigned bytes = ((n + 3) / 4) * 4 * 104u;   // 104 bytes a triangle either way (TriPair: 2, TriQuad: 4)
    if (c->cap < bytes) {
        const unsigned cap = (bytes + 0x7FFF) & ~0x7FFFu; void* m = malloc(cap + 32);
        if (!m) return 0;
        free(c->mem); c->mem = m; c->d = (TriPair*)(((size_t)m + 31) & ~(size_t)31); c->cap = cap;
    }
    c->wide = g_tri_avx;
    if (c->wide) { tri_fill_quads(c, list, n); c->tri = list; c->n = n; return 1; }
    const unsigned pairs = (n + 1) / 2;
    // two triangles a step. The box of the parallelogram: lo = v + min(e, 0) + min(f, 0), hi = v + max(e, 0) + max(f, 0) (in exact arithmetic the
    // smallest and largest of the four corners; these two roundings are below 2^-52 of the values, nothing against the margin). The normal as in
    // tri_no_write (the same products and differences, so the same values).
    const __m128d zero = _mm_setzero_pd(), one = _mm_set1_pd(1.0), k6 = _mm_set1_pd(1e-6);
    const __m128d absmask = _mm_castsi128_pd(_mm_set_epi32(0x7FFFFFFF, -1, 0x7FFFFFFF, -1));
    const __m128 absf = _mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF)), bigf = _mm_set1_ps(1e30f);
    for (unsigned q = 0; q < pairs; ++q) {
        const unsigned i = 2 * q; TriPair* o = &c->d[q];
        const float* T0 = (const float*)(list + 0x24 * i);
        const float* T1 = i + 1 < n ? (const float*)(list + 0x24 * (i + 1)) : T0;
        // the nine floats of each: [0..3], [4..7] and [8] (no read past the triangle's 36 bytes), paired up lane by lane
        const __m128 a0 = _mm_loadu_ps(T0), a1 = _mm_loadu_ps(T1), b0 = _mm_loadu_ps(T0 + 4), b1 = _mm_loadu_ps(T1 + 4);
        const __m128 c01 = _mm_unpacklo_ps(_mm_load_ss(T0 + 8), _mm_load_ss(T1 + 8));
        const __m128 al = _mm_unpacklo_ps(a0, a1), ah = _mm_unpackhi_ps(a0, a1), bl = _mm_unpacklo_ps(b0, b1), bh = _mm_unpackhi_ps(b0, b1);
        __m128d x[9];
        x[0] = _mm_cvtps_pd(al); x[1] = _mm_cvtps_pd(_mm_movehl_ps(al, al)); x[2] = _mm_cvtps_pd(ah); x[3] = _mm_cvtps_pd(_mm_movehl_ps(ah, ah));
        x[4] = _mm_cvtps_pd(bl); x[5] = _mm_cvtps_pd(_mm_movehl_ps(bl, bl)); x[6] = _mm_cvtps_pd(bh); x[7] = _mm_cvtps_pd(_mm_movehl_ps(bh, bh));
        x[8] = _mm_cvtps_pd(c01);
        // finite and below 1e30 (a NaN fails), on the floats: lanes 0, 2 hold T0's values, 1, 3 T1's
        const __m128 okf = _mm_and_ps(_mm_and_ps(_mm_cmplt_ps(_mm_and_ps(al, absf), bigf), _mm_cmplt_ps(_mm_and_ps(ah, absf), bigf)),
                                      _mm_and_ps(_mm_cmplt_ps(_mm_and_ps(bl, absf), bigf), _mm_cmplt_ps(_mm_and_ps(bh, absf), bigf)));
        const int mf = _mm_movemask_ps(okf), mc = _mm_movemask_ps(_mm_cmplt_ps(_mm_and_ps(c01, absf), bigf));
        const int ok0 = (mf & 5) == 5 && (mc & 1), ok1 = i + 1 < n && (mf & 10) == 10 && (mc & 2);       // a missing second triangle: never decided
        for (int k = 0; k < 3; ++k) {
            const __m128d v = x[k], e = x[3 + k], f = x[6 + k];
            const __m128d mt = _mm_mul_pd(k6, _mm_add_pd(_mm_add_pd(_mm_and_pd(v, absmask), _mm_and_pd(e, absmask)), _mm_and_pd(f, absmask)));
            o->lo[k] = _mm_sub_pd(_mm_add_pd(_mm_add_pd(v, _mm_min_pd(e, zero)), _mm_min_pd(f, zero)), mt);
            o->hi[k] = _mm_add_pd(_mm_add_pd(_mm_add_pd(v, _mm_max_pd(e, zero)), _mm_max_pd(f, zero)), mt);
            o->v[k] = v;
        }
        const __m128d e1x = x[3], e1y = x[4], e1z = x[5], e2x = x[6], e2y = x[7], e2z = x[8];
        o->n[0] = _mm_sub_pd(_mm_mul_pd(e1y, e2z), _mm_mul_pd(e1z, e2y));
        o->n[1] = _mm_sub_pd(_mm_mul_pd(e1z, e2x), _mm_mul_pd(e1x, e2z));
        o->n[2] = _mm_sub_pd(_mm_mul_pd(e1x, e2y), _mm_mul_pd(e1y, e2x));
        o->ok = _mm_and_pd(_mm_castsi128_pd(_mm_set_epi32(ok1 ? -1 : 0, ok1 ? -1 : 0, ok0 ? -1 : 0, ok0 ? -1 : 0)), one);
    }
    c->tri = list; c->n = n;
    return 1;
}
typedef void (*tri_orig_fn)(void* ctx, const unsigned char* self, unsigned char* p, const float* tri);
// bit i of the result (i = 0, 1): triangle 2q + i writes nothing (decided with the particle as it is now)
static __inline int tri_pair(const TriPair* t, const __m128d Bh[3], const __m128d A[3], const __m128d D[3], const __m128d Bl[3])
{
    __m128d away = _mm_or_pd(_mm_or_pd(_mm_cmpgt_pd(Bh[0], t->hi[0]), _mm_cmplt_pd(Bl[0], t->lo[0])),
                             _mm_or_pd(_mm_or_pd(_mm_cmpgt_pd(Bh[1], t->hi[1]), _mm_cmplt_pd(Bl[1], t->lo[1])),
                                       _mm_or_pd(_mm_cmpgt_pd(Bh[2], t->hi[2]), _mm_cmplt_pd(Bl[2], t->lo[2]))));
    away = _mm_and_pd(away, _mm_cmpeq_pd(t->ok, _mm_set1_pd(1.0)));
    if (!_mm_movemask_pd(away)) return 0;
    const __m128d nx = t->n[0], ny = t->n[1], nz = t->n[2];
    const __m128d num = _mm_add_pd(_mm_add_pd(_mm_mul_pd(_mm_sub_pd(t->v[1], A[1]), ny), _mm_mul_pd(_mm_sub_pd(t->v[0], A[0]), nx)), _mm_mul_pd(_mm_sub_pd(t->v[2], A[2]), nz));
    const __m128d nf = _mm_cvtps_pd(_mm_cvtpd_ps(num));                             // rounded to float, as numF
    const __m128d den = _mm_add_pd(_mm_add_pd(_mm_mul_pd(nx, D[0]), _mm_mul_pd(ny, D[1])), _mm_mul_pd(nz, D[2]));
    const __m128d nan_nf = _mm_cmpunord_pd(nf, nf), nan_d = _mm_cmpunord_pd(den, den);
    const __m128d cross1 = _mm_or_pd(_mm_cmplt_pd(nf, _mm_setzero_pd()), nan_nf);                 // nf < 0 || NaN: may cross
    const __m128d cross2 = _mm_or_pd(_mm_or_pd(_mm_cmpgt_pd(nf, den), nan_nf), nan_d);           // nf > den || NaN: may cross
    return _mm_movemask_pd(_mm_andnot_pd(_mm_and_pd(cross1, cross2), away));
}
static void tri_particle(const unsigned char* p, double R, __m128d Bh[3], __m128d A[3], __m128d D[3], __m128d Bl[3], int* pok)
{
    const double a[3] = { F(p, 0x70), F(p, 0x74), F(p, 0x78) }, b[3] = { F(p, 0x7C), F(p, 0x80), F(p, 0x84) }, w = 2.0 * R * (1.0 + 1e-6);
    int ok = 1;
    for (int k = 0; k < 3; ++k) {
        ok &= fin(a[k]) & fin(b[k]);
        const double m = w + 1e-6 * fabs(b[k]) + 1e-37;
        A[k] = _mm_set1_pd(a[k]); D[k] = _mm_set1_pd((double)(float)(b[k] - a[k])); Bh[k] = _mm_set1_pd(b[k] - m); Bl[k] = _mm_set1_pd(b[k] + m);
    }
    *pok = ok;
}
// Runs the list for one particle exactly as the original loop does; orig(ctx, ...) is called for every triangle that may make a contact.
static void tri_list_run_avx(TriCache* c, const unsigned char* self, unsigned char* p, const unsigned char* list, unsigned n, tri_orig_fn orig, void* ctx);
static void tri_list_run(TriCache* c, const unsigned char* self, unsigned char* p, const unsigned char* list, unsigned n, tri_orig_fn orig, void* ctx)
{
    if (c->wide && c->tri == list && c->n == n) { tri_list_run_avx(c, self, p, list, n, orig, ctx); return; }
    const double R = *(const float*)(self + 0x20);
    __m128d Bh[3], A[3], D[3], Bl[3]; int pok = 0;
    const int fast = R >= 0.0 && R < 1e30 && c->tri == list && c->n == n;
    if (fast) tri_particle(p, R, Bh, A, D, Bl, &pok);
    unsigned pq = ~0u; int mask = 0;
    for (unsigned j = 0; j < n; ++j) {
        if ((j >> 1) != pq) { pq = j >> 1; mask = (fast && pok) ? tri_pair(&c->d[pq], Bh, A, D, Bl) : 0; }
        if ((mask >> (j & 1)) & 1) continue;
        const float* T = (const float*)(list + 0x24 * j);
        if (!tri_no_write(self, p, T)) {
            orig(ctx, self, p, T);
            if (fast) { tri_particle(p, R, Bh, A, D, Bl, &pok); pq = ~0u; }      // the original may have moved the particle: decide anew
        }
    }
}

// ---- the same, four triangles at a time (AVX) ----
// TriQuad holds what TriPair holds, for four triangles (lanes 0..3), filled and tested with the same operations in the same order on 256-bit vectors, so
// every value and every decision is the same as on the two-lane path (IEEE double arithmetic, conversions and comparisons do not depend on the vector
// width; the comparisons are the same ordered / unordered, quiet predicates). Used when the CPU and the OS support AVX; PXPAR_NOAVX keeps the
// two-lane path. Wherever the code leaves the 256-bit part (the scalar test, the original, the return) the upper halves are cleared first.
#if defined(__clang__)
#define TRI_AVX __attribute__((target("avx")))
#else
#define TRI_AVX
#endif
typedef struct TriQuad { __m256d lo[3], hi[3], n[3], v[3], ok; } TriQuad;               // 416 bytes, 32-byte aligned
static void tri_avx_init(void)
{
    int r[4]; __cpuid(r, 1);
    unsigned xcr0 = 0;
    if ((r[2] & (1 << 27)) && (r[2] & (1 << 28))) { __asm { xor ecx, ecx } __asm { _emit 0x0F } __asm { _emit 0x01 } __asm { _emit 0xD0 } __asm { mov xcr0, eax } }   // xgetbv(0)
    g_tri_avx = (r[2] & (1 << 27)) && (r[2] & (1 << 28)) && (xcr0 & 6) == 6 && GetEnvironmentVariableA("PXPAR_NOAVX", NULL, 0) == 0;
}
TRI_AVX static void tri_fill_quads(TriCache* c, const unsigned char* list, unsigned n)
{
    TriQuad* Q = (TriQuad*)c->d; const unsigned quads = (n + 3) / 4;
    const __m256d zero = _mm256_setzero_pd(), one = _mm256_set1_pd(1.0), k6 = _mm256_set1_pd(1e-6);
    const __m256d absmask = _mm256_castsi256_pd(_mm256_set1_epi64x(0x7FFFFFFFFFFFFFFFll));
    const __m128 absf = _mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF)), bigf = _mm_set1_ps(1e30f);
    for (unsigned q = 0; q < quads; ++q) {
        const unsigned i = 4 * q; TriQuad* o = &Q[q]; const float* T[4];
        for (int l = 0; l < 4; ++l) T[l] = (const float*)(list + 0x24 * (i + l < n ? i + l : i));
        __m128 r0 = _mm_loadu_ps(T[0]), r1 = _mm_loadu_ps(T[1]), r2 = _mm_loadu_ps(T[2]), r3 = _mm_loadu_ps(T[3]);
        __m128 s0 = _mm_loadu_ps(T[0] + 4), s1 = _mm_loadu_ps(T[1] + 4), s2 = _mm_loadu_ps(T[2] + 4), s3 = _mm_loadu_ps(T[3] + 4);
        _MM_TRANSPOSE4_PS(r0, r1, r2, r3); _MM_TRANSPOSE4_PS(s0, s1, s2, s3);                  // row k = float k of the four triangles
        const __m128 c8 = _mm_set_ps(T[3][8], T[2][8], T[1][8], T[0][8]);
        const __m128 rows[9] = { r0, r1, r2, r3, s0, s1, s2, s3, c8 };
        __m128 okf = _mm_cmplt_ps(_mm_and_ps(r0, absf), bigf);
        for (int k = 1; k < 9; ++k) okf = _mm_and_ps(okf, _mm_cmplt_ps(_mm_and_ps(rows[k], absf), bigf));
        int okm = _mm_movemask_ps(okf);
        for (int l = 0; l < 4; ++l) if (i + l >= n) okm &= ~(1 << l);                        // a missing triangle: never decided
        __m256d x[9]; for (int k = 0; k < 9; ++k) x[k] = _mm256_cvtps_pd(rows[k]);
        for (int k = 0; k < 3; ++k) {
            const __m256d v = x[k], e = x[3 + k], f = x[6 + k];
            const __m256d mt = _mm256_mul_pd(k6, _mm256_add_pd(_mm256_add_pd(_mm256_and_pd(v, absmask), _mm256_and_pd(e, absmask)), _mm256_and_pd(f, absmask)));
            o->lo[k] = _mm256_sub_pd(_mm256_add_pd(_mm256_add_pd(v, _mm256_min_pd(e, zero)), _mm256_min_pd(f, zero)), mt);
            o->hi[k] = _mm256_add_pd(_mm256_add_pd(_mm256_add_pd(v, _mm256_max_pd(e, zero)), _mm256_max_pd(f, zero)), mt);
            o->v[k] = v;
        }
        const __m256d e1x = x[3], e1y = x[4], e1z = x[5], e2x = x[6], e2y = x[7], e2z = x[8];
        o->n[0] = _mm256_sub_pd(_mm256_mul_pd(e1y, e2z), _mm256_mul_pd(e1z, e2y));
        o->n[1] = _mm256_sub_pd(_mm256_mul_pd(e1z, e2x), _mm256_mul_pd(e1x, e2z));
        o->n[2] = _mm256_sub_pd(_mm256_mul_pd(e1x, e2y), _mm256_mul_pd(e1y, e2x));
        o->ok = _mm256_and_pd(_mm256_castsi256_pd(_mm256_set_epi64x(okm & 8 ? -1 : 0, okm & 4 ? -1 : 0, okm & 2 ? -1 : 0, okm & 1 ? -1 : 0)), one);
    }
    _mm256_zeroupper();
}
// bit i of the result (i = 0..3): triangle 4q + i writes nothing - tri_pair on four lanes
TRI_AVX static __forceinline int tri_quad(const TriQuad* t, const __m256d Bh[3], const __m256d A[3], const __m256d D[3], const __m256d Bl[3])
{
    __m256d away = _mm256_or_pd(_mm256_or_pd(_mm256_cmp_pd(Bh[0], t->hi[0], _CMP_GT_OQ), _mm256_cmp_pd(Bl[0], t->lo[0], _CMP_LT_OQ)),
                                _mm256_or_pd(_mm256_or_pd(_mm256_cmp_pd(Bh[1], t->hi[1], _CMP_GT_OQ), _mm256_cmp_pd(Bl[1], t->lo[1], _CMP_LT_OQ)),
                                             _mm256_or_pd(_mm256_cmp_pd(Bh[2], t->hi[2], _CMP_GT_OQ), _mm256_cmp_pd(Bl[2], t->lo[2], _CMP_LT_OQ))));
    away = _mm256_and_pd(away, _mm256_cmp_pd(t->ok, _mm256_set1_pd(1.0), _CMP_EQ_OQ));
    if (!_mm256_movemask_pd(away)) return 0;
    const __m256d nx = t->n[0], ny = t->n[1], nz = t->n[2];
    const __m256d num = _mm256_add_pd(_mm256_add_pd(_mm256_mul_pd(_mm256_sub_pd(t->v[1], A[1]), ny), _mm256_mul_pd(_mm256_sub_pd(t->v[0], A[0]), nx)),
                                      _mm256_mul_pd(_mm256_sub_pd(t->v[2], A[2]), nz));
    const __m256d nf = _mm256_cvtps_pd(_mm256_cvtpd_ps(num));                       // rounded to float, as numF
    const __m256d den = _mm256_add_pd(_mm256_add_pd(_mm256_mul_pd(nx, D[0]), _mm256_mul_pd(ny, D[1])), _mm256_mul_pd(nz, D[2]));
    const __m256d nan_nf = _mm256_cmp_pd(nf, nf, _CMP_UNORD_Q), nan_d = _mm256_cmp_pd(den, den, _CMP_UNORD_Q);
    const __m256d cross1 = _mm256_or_pd(_mm256_cmp_pd(nf, _mm256_setzero_pd(), _CMP_LT_OQ), nan_nf);
    const __m256d cross2 = _mm256_or_pd(_mm256_or_pd(_mm256_cmp_pd(nf, den, _CMP_GT_OQ), nan_nf), nan_d);
    return _mm256_movemask_pd(_mm256_andnot_pd(_mm256_and_pd(cross1, cross2), away));
}
TRI_AVX static void tri_particle4(const unsigned char* p, double R, __m256d Bh[3], __m256d A[3], __m256d D[3], __m256d Bl[3], int* pok)
{
    const double a[3] = { F(p, 0x70), F(p, 0x74), F(p, 0x78) }, b[3] = { F(p, 0x7C), F(p, 0x80), F(p, 0x84) }, w = 2.0 * R * (1.0 + 1e-6);
    int ok = 1;
    for (int k = 0; k < 3; ++k) {
        ok &= fin(a[k]) & fin(b[k]);
        const double m = w + 1e-6 * fabs(b[k]) + 1e-37;
        A[k] = _mm256_set1_pd(a[k]); D[k] = _mm256_set1_pd((double)(float)(b[k] - a[k])); Bh[k] = _mm256_set1_pd(b[k] - m); Bl[k] = _mm256_set1_pd(b[k] + m);
    }
    *pok = ok;
}
// tri_list_run with c->wide (the cache is this list's)
TRI_AVX static void tri_list_run_avx(TriCache* c, const unsigned char* self, unsigned char* p, const unsigned char* list, unsigned n, tri_orig_fn orig, void* ctx)
{
    const double R = *(const float*)(self + 0x20);
    __m256d Bh[3], A[3], D[3], Bl[3]; int pok = 0;
    const int fast = R >= 0.0 && R < 1e30;
    const TriQuad* Q = (const TriQuad*)c->d;
    if (fast) tri_particle4(p, R, Bh, A, D, Bl, &pok);
    unsigned pq = ~0u; int mask = 0;
    for (unsigned j = 0; j < n; ++j) {
        if ((j >> 2) != pq) { pq = j >> 2; mask = (fast && pok) ? tri_quad(&Q[pq], Bh, A, D, Bl) : 0; }
        if ((mask >> (j & 3)) & 1) continue;
        const float* T = (const float*)(list + 0x24 * j);
        _mm256_zeroupper();
        if (!tri_no_write(self, p, T)) {
            orig(ctx, self, p, T);
            if (fast) { tri_particle4(p, R, Bh, A, D, Bl, &pok); pq = ~0u; }      // the original may have moved the particle: decide anew
        }
    }
    _mm256_zeroupper();
}

// the x87 and SSE modes the rewrite is exact for: 53-bit precision, round to nearest, all exceptions masked; MXCSR round to nearest, no FTZ/DAZ,
// all exceptions masked (the sticky flags do not matter). Reading MXCSR waits for every SSE operation in flight - about 10 ns a call in the game,
// as much as a third of the rewrite itself - so inside a piece of par_280's threaded collision work it is read once, when the piece starts
// (par_281_conv_piece): nothing the core runs there leaves MXCSR changed (its only ldmxcsr are in the C runtime's floating-point control
// functions, which restore it). The x87 control word is cheap to read and is still checked on every call.
static __inline int cw_ok(void)  { unsigned short cw; __asm { fnstcw cw } return (cw & 0x0F3F) == 0x023F; }
static __inline int csr_ok(void) { return (_mm_getcsr() & 0xFFC0) == 0x1F80; }
static __inline int modes_ok(void) { return cw_ok() && csr_ok(); }

// ---- boxes that cannot reach a particle --------------------------------------------------------------------------------------------------------------
// The per-packet dispatcher (core+0x24B530) runs, for every particle, every box of the fluid's two box lists: core+0x24A0F0 (the particle's start A =
// state+70h and end B = state+7Ch into the box's frame: A with the pose at the start of the step, matrix element+08h, position +2Ch, B with the pose
// at its end, +38h / +5Ch; into a scratch record r), core+0x24C9E0 (the box test: six planes x <= ex, -x <= ex, ... from the half sizes at element+A8h,
// then core+0x24CA80 on r) and core+0x24B100 (merges r into the particle state; it returns at once, writing nothing, when the test set none of the
// flags 4, 8, 10h in r+4). In Darkest of Days the lists hold every box of the scene, and nearly all are far from any one particle (in a recording,
// 99.9% of the tests had both points more than 20 particle radii outside one face). Such a box is skipped here, all three calls: the original
// would have left the state as it was, and the scratch record is written in full by the next element's transform before anything reads it.
//
// Why a skipped box writes nothing. Let A', B' be the points in the box's frame (exact values), b = |B'|, D = |A' - B'|, rb = |half sizes|, R the
// particle radius (this+20h). The box lies within rb of its centre, so B' is at least b - rb from the box, and on some axis k (the largest of the
// three outside distances) at least (b - rb) / sqrt 3 outside the face on B's side; A' is within D of B', so outside that same face by at least
// (b - rb) / sqrt 3 - D. If that is more than 2R plus the rounding of the original's own frame change (a few float steps, under 1e-6 of the
// coordinates), then in the test: the start is outside a plane (no "start inside"), the end is more than 2R outside a plane (neither push-out), and
// with both ends outside one plane the move cannot enter the box (its time on that plane is below 0 or past 1, or it runs parallel to it: no hit).
// b and D are bounded from the world points without the frame change: with M1, M2 the two matrices, every singular value of Mi lies within
// sqrt(1 +- |Mi^T Mi - I|) (Frobenius norm), so b >= smin2 |B - t2| and D <= smax1 (|A - B| + |t1 - t2|) + |M1 - M2| |B - t2|. All margins below are
// at least ten times what they cover. Boxes with a NaN, an infinity, a value beyond 1e15, a negative half size or a matrix that is no rotation (error
// over 1/4) are never skipped; neither is anything with a radius that is not finite and >= 0, nor a particle with a point beyond 1e15.
typedef struct BoxReach { double tx, ty, tz, c2, P, Q; } BoxReach;     // skip if c2 |B - t|^2 > (P + Rk + Q |A - B|)^2; c2 = 0: never
static __inline int fin15(double v) { return v > -1e15 && v < 1e15; }
static double orth_err(const float* m)
{
    double e = 0;
    for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) {
        const double d = (double)m[i] * m[j] + (double)m[3 + i] * m[3 + j] + (double)m[6 + i] * m[6 + j] - (i == j ? 1.0 : 0.0);
        e += d * d;
    }
    return sqrt(e);
}
static void box_reach(const unsigned char* el, BoxReach* o)
{
    const float* M1 = (const float*)(el + 0x08); const float* t1 = (const float*)(el + 0x2C);
    const float* M2 = (const float*)(el + 0x38); const float* t2 = (const float*)(el + 0x5C); const float* h = (const float*)(el + 0xA8);
    o->c2 = 0; o->tx = t2[0]; o->ty = t2[1]; o->tz = t2[2]; o->P = o->Q = 0;
    for (int i = 0; i < 9; ++i) if (!fin15(M1[i]) || !fin15(M2[i])) return;
    for (int i = 0; i < 3; ++i) if (!fin15(t1[i]) || !fin15(t2[i]) || !(h[i] >= 0.0f && h[i] < 1e15f)) return;
    const double e1 = orth_err(M1), e2 = orth_err(M2);
    if (!(e1 < 0.25 && e2 < 0.25)) return;
    double dm = 0; for (int i = 0; i < 9; ++i) { const double d = (double)M1[i] - M2[i]; dm += d * d; } dm = sqrt(dm);
    const double dtx = (double)t1[0] - t2[0], dty = (double)t1[1] - t2[1], dtz = (double)t1[2] - t2[2], dt = sqrt(dtx * dtx + dty * dty + dtz * dtz);
    const double rb = sqrt((double)h[0] * h[0] + (double)h[1] * h[1] + (double)h[2] * h[2]);
    const double S3 = 1.7320508075688772, smax1 = sqrt(1 + e1), smin2 = sqrt(1 - e2);
    const double c = smin2 - S3 * (dm + 1e-4);                      // b's share: smin2 b - sqrt3 (|M1 - M2| b + rounding of b)
    if (!(c > 0)) return;
    o->Q = S3 * (smax1 + 1e-4);                                      // sqrt3 smax1 (|A - B| + |t1 - t2|), plus rounding
    o->P = rb * (1 + 1e-4) + o->Q * dt + 1e-25;
    o->c2 = c * c;
}
// Rk = box_rk(R) per call; dp = |A - B| per particle (box_dp); B = state+7Ch
static __inline double box_rk(double R) { return 1.7320508075688772 * (2 + 1e-4) * R; }
static __inline int box_far(const BoxReach* e, const float* B, double rk, double dp)
{
    const double x = (double)B[0] - e->tx, y = (double)B[1] - e->ty, z = (double)B[2] - e->tz, b2 = x * x + y * y + z * z, k = e->P + rk + e->Q * dp;
    return e->c2 * b2 > k * k;
}
// -1: no box may be skipped for this particle (NaN, infinity or beyond 1e15 in its points)
static __inline double box_dp(const unsigned char* st)
{
    const float* A = (const float*)(st + 0x70); const float* B = (const float*)(st + 0x7C);
    for (int i = 0; i < 3; ++i) if (!fin15(A[i]) || !fin15(B[i])) return -1;
    const double x = (double)A[0] - B[0], y = (double)A[1] - B[1], z = (double)A[2] - B[2];
    return sqrt(x * x + y * y + z * z);
}
static __inline int box_radius_ok(double R) { return R >= 0 && R < 1e15; }

#ifndef PAR_281_CONV_TEST
#include "par_ctl.h"
extern void logf_(const char* fmt, ...);
#define RVA_CONV   0x24CA80
#define RVA_CSITE1 0x24CA5F
#define RVA_CSITE2 0x24CF45
typedef void (__fastcall *conv_fn)(void* self, void* edx, unsigned char* r, unsigned n, const float* plane);
static conv_fn g_conv;
static volatile LONG g_conv_fallback;
static __declspec(thread) int t_piece_ok;     // inside a par_280 piece, with MXCSR checked and the rewrite enabled when it started

// par_280.c, around each piece of the threaded collision stage: on = 1 before it, 0 after
void par_281_conv_piece(int on)
{
    t_piece_ok = on && g_conv && g_ctl->enabled && csr_ok();     // the triangle loop is only installed with the convex test
}

// core+0x24C350, __thiscall(this, P* p, List* l), ret 8: { const float* tri; unsigned n; } -> core+0x24BC20 for each of the n triangles (0x24 bytes
// apart) in order. Called from core+0x24BA5C. Replaced as a whole, so that the FPU mode is checked once per particle and mesh, not per triangle; a
// triangle that makes a contact runs the original, which writes into p before the next triangle is looked at, exactly as in the original loop.
#define RVA_TRILOOP 0x24C350
#define RVA_TRI     0x24BC20
#define RVA_TSITE   0x24BA5C
typedef void (__fastcall *tri_fn)(void* self, void* edx, unsigned char* p, const float* tri);
typedef struct TriList { const unsigned char* tri; unsigned n; } TriList;
static tri_fn g_tri;
static volatile LONG g_tri_fallback;
static __declspec(thread) TriCache t_tc;
static __declspec(thread) unsigned t_pkt;                // packets started on this thread (the dispatcher wrapper below)
static void tri_orig(void* ctx, const unsigned char* self, unsigned char* p, const float* tri) { (void)ctx; g_tri((void*)self, NULL, p, tri); }
static void __fastcall hook_triloop(void* self, void* edx, unsigned char* p, const TriList* l)
{
    const int ok = t_piece_ok ? cw_ok() : g_ctl->enabled && modes_ok();
    if (!ok) {
        InterlockedIncrement(&g_tri_fallback);
        for (unsigned i = 0; i < l->n; ++i) g_tri(self, edx, p, (const float*)(l->tri + 0x24 * i));
        return;
    }
    TriCache* c = &t_tc;
    if (c->tri != l->tri || c->n != l->n || c->serial != t_pkt) { c->tri = NULL; if (l->n >= 4 && tri_cache_fill(c, l->tri, l->n)) c->serial = t_pkt; }
    tri_list_run(c, (const unsigned char*)self, p, l->tri, l->n, tri_orig, NULL);
}
// core+0x249EBC: the one call of the per-packet dispatcher core+0x24B530 (__thiscall, 12 stack arguments, ret 30h); counted so that a triangle list
// cached for one packet is never used for another (the list's memory is reused)
#define RVA_DISP      0x24B530
#define RVA_DSITE     0x249EBC
typedef void (__fastcall *disp_fn)(void* self, void* edx, void* a1, void* a2, void* a3, void* a4, void* a5, void* a6, void* a7, void* a8, void* a9,
                                   void* a10, void* a11, void* a12);
static disp_fn g_disp;
static volatile LONG g_pkts_64k;                         // packets, in units of 65536
static void __fastcall hook_disp(void* self, void* edx, void* a1, void* a2, void* a3, void* a4, void* a5, void* a6, void* a7, void* a8, void* a9,
                                 void* a10, void* a11, void* a12)
{
    ++t_pkt;
    if ((t_pkt & 0xFFFF) == 0) InterlockedIncrement(&g_pkts_64k);
    g_disp(self, edx, a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12);
}

static void __fastcall hook_conv(void* self, void* edx, unsigned char* r, unsigned n, const float* plane)
{
    if ((t_piece_ok ? cw_ok() : g_ctl->enabled && modes_ok()) && par_281_conv_exact((const unsigned char*)self, r, n, plane)) return;
    InterlockedIncrement(&g_conv_fallback);
    g_conv(self, edx, r, n, plane);
}

static int site_ok(const unsigned char* base, unsigned site, unsigned target);
// ---- the dispatcher's two box loops (see box_reach above) ----
// core+0x24B80B .. 0x24B881 runs the list at [ebp+30h] (the shapes of the first group), core+0x24B96B .. 0x24B9E1 the one at [ebp+24h] (second group),
// each: for every 0xC0-byte element in order, transform (ecx = this = ebx; r = ebp-154h, state = ebp-0B8h, element), test (r, element+A8h), merge
// (state, r, element). The first six bytes of each (mov eax,[ebp+xx] / mov [ebp+8],esi) become a jump to a thunk here, which runs the same loop
// in C and continues after it with esi = 0 and [ebp+8] = 0, as the original leaves them; ebx, edi and ebp are kept (the C code saves them).
#define RVA_BOXL1     0x24B80B
#define RVA_BOXL1_END 0x24B881
#define RVA_BOXL2     0x24B96B
#define RVA_BOXL2_END 0x24B9E1
#define RVA_XFORM     0x24A0F0
#define RVA_BOX       0x24C9E0
#define RVA_MERGE     0x24B100
typedef void (__fastcall *xf_fn)(void* self, void* edx, void* r, void* st, void* el);
typedef void (__fastcall *box_fn)(void* self, void* edx, void* r, const void* half);
typedef void (__fastcall *merge_fn)(void* self, void* edx, void* st, void* r, void* el);
typedef struct ShapeList { unsigned char* el; unsigned n; } ShapeList;
static xf_fn g_xf; static box_fn g_box; static merge_fn g_merge;
static void* g_boxl1_ret; static void* g_boxl2_ret;
extern volatile LONG g_coll_epoch;                // par_280.c: advances once per collision stage call; the shapes do not change during one
#define BC_CAP 4096
typedef struct BoxCache { const unsigned char* el; unsigned n; LONG epoch; BoxReach* e; } BoxCache;
static __declspec(thread) BoxCache t_bc[4];
static __declspec(thread) unsigned t_bc_next;
// per-thread counts, added to the totals every 2^20 box tests (a shared counter bumped on every test would slow the helpers down)
static __declspec(thread) unsigned t_n_box, t_n_skip, t_n_visits, t_n_other[6];
static volatile LONG g_n_box_m, g_n_skip_m, g_n_visits_m, g_n_other_m[6];     // in units of 2^20
static const BoxReach* box_cache(const ShapeList* L)
{
    const LONG ep = g_coll_epoch;
    for (int i = 0; i < 4; ++i) if (t_bc[i].el == L->el && t_bc[i].n == L->n && t_bc[i].epoch == ep && t_bc[i].e) return t_bc[i].e;
    if (L->n > BC_CAP) return NULL;
    BoxCache* c = &t_bc[t_bc_next++ & 3];
    if (!c->e) { c->e = (BoxReach*)malloc(sizeof(BoxReach) * BC_CAP); if (!c->e) return NULL; }
    for (unsigned i = 0; i < L->n; ++i) box_reach(L->el + 0xC0 * i, &c->e[i]);
    c->el = L->el; c->n = L->n; c->epoch = ep;
    return c->e;
}
static void box_count(unsigned tests, unsigned skips, const unsigned char* fp)
{
    t_n_box += tests; t_n_skip += skips; ++t_n_visits;
    static const int off[6] = { 0x2C, 0x34, 0x20, 0x28, 0x1C, 0x30 };          // the other lists' sizes (0x1C: the packet's triangles), once per particle
    if (fp) for (int i = 0; i < 6; ++i) t_n_other[i] += (*(ShapeList* const*)(fp + off[i]))->n;
    if (t_n_box >= (1u << 20) || t_n_visits >= (1u << 20)) {
        InterlockedExchangeAdd(&g_n_box_m, (LONG)(t_n_box >> 20)); InterlockedExchangeAdd(&g_n_skip_m, (LONG)(t_n_skip >> 20));
        InterlockedExchangeAdd(&g_n_visits_m, (LONG)(t_n_visits >> 20));
        t_n_box &= 0xFFFFF; t_n_skip &= 0xFFFFF; t_n_visits &= 0xFFFFF;
        for (int i = 0; i < 6; ++i) { InterlockedExchangeAdd(&g_n_other_m[i], (LONG)(t_n_other[i] >> 20)); t_n_other[i] &= 0xFFFFF; }
    }
}
// check mode (par_boxcheck.txt next to the loader, or PXPAR_BOXCHECK=1): nothing is skipped; every box the rule would skip runs as in the original and
// must leave the particle state as it was (counted and logged; must stay 0)
static int g_boxcheck;
static volatile LONG g_chk_bad, g_chk_m;
static __declspec(thread) unsigned t_chk;
static void box_loop_check(void* self, const ShapeList* L, unsigned char* st, unsigned char* r, const BoxReach* e, double rk)
{
    unsigned char before[0xB8];
    for (unsigned i = 0; i < L->n; ++i) {
        unsigned char* el = L->el + 0xC0 * i;
        const double dp = e ? box_dp(st) : -1;
        const int skip = dp >= 0 && box_far(&e[i], (const float*)(st + 0x7C), rk, dp);
        if (skip) memcpy(before, st, sizeof before);
        g_xf(self, NULL, r, st, el);
        g_box(self, NULL, r, el + 0xA8);
        g_merge(self, NULL, st, r, el);
        if (skip) {
            if (memcmp(before, st, sizeof before)) InterlockedIncrement(&g_chk_bad);
            if (++t_chk >= (1u << 20)) { InterlockedIncrement(&g_chk_m); t_chk = 0; }
        }
    }
}
static void __cdecl box_loop(void* self, unsigned char* fp, int second)
{
    const ShapeList* L = *(ShapeList* const*)(fp + (second ? 0x24 : 0x30));
    unsigned char* st = fp - 0xB8; unsigned char* r = fp - 0x154;
    const double R = *(const float*)((const unsigned char*)self + 0x20);
    const BoxReach* e = (g_ctl->enabled && box_radius_ok(R)) ? box_cache(L) : NULL;
    const double rk = box_rk(R);
    if (g_boxcheck) { box_loop_check(self, L, st, r, e, rk); box_count(L->n, 0, second ? NULL : fp); return; }
    unsigned skips = 0;
    double dp = e ? box_dp(st) : -1;                     // the particle's points change only in a merge: read again after every box that runs
    for (unsigned i = 0; i < L->n; ++i) {
        unsigned char* el = L->el + 0xC0 * i;
        if (dp >= 0 && box_far(&e[i], (const float*)(st + 0x7C), rk, dp)) { ++skips; continue; }
        g_xf(self, NULL, r, st, el);
        g_box(self, NULL, r, el + 0xA8);
        g_merge(self, NULL, st, r, el);
        if (e) dp = box_dp(st);
    }
    box_count(L->n, skips, second ? NULL : fp);
}
static __declspec(naked) void thunk_boxl1(void)
{
    __asm {
        push 0
        push ebp
        push ebx
        call box_loop
        add  esp, 12
        xor  esi, esi
        mov  dword ptr [ebp + 8], esi
        jmp  dword ptr [g_boxl1_ret]
    }
}
static __declspec(naked) void thunk_boxl2(void)
{
    __asm {
        push 1
        push ebp
        push ebx
        call box_loop
        add  esp, 12
        xor  esi, esi
        mov  dword ptr [ebp + 8], esi
        jmp  dword ptr [g_boxl2_ret]
    }
}
// both loops in full (they hold no absolute addresses: calls are relative, the rest ebp-relative), the box wrapper's opening and its -1.0 (through
// the instruction's own pointer)
static const unsigned char k_boxl1[] = {
    0x8b,0x45,0x30,0x89,0x75,0x08,0x39,0x70,0x04,0x76,0x6b,0x89,0x75,0x14,0x8d,0xa4,0x24,0x00,0x00,0x00,0x00,0x8b,0x4d,0x30,0x8b,0x31,0x03,0x75,0x14,
    0x8d,0x95,0x48,0xff,0xff,0xff,0x56,0x52,0x8d,0x85,0xac,0xfe,0xff,0xff,0x50,0x8b,0xcb,0xe8,0xb2,0xe8,0xff,0xff,0x8d,0x8e,0xa8,0x00,0x00,0x00,0x51,
    0x8d,0x95,0xac,0xfe,0xff,0xff,0x52,0x8b,0xcb,0xe8,0x8d,0x11,0x00,0x00,0x56,0x8d,0x85,0xac,0xfe,0xff,0xff,0x50,0x8d,0x8d,0x48,0xff,0xff,0xff,0x51,
    0x8b,0xcb,0xe8,0x97,0xf8,0xff,0xff,0x8b,0x45,0x08,0x8b,0x55,0x30,0x81,0x45,0x14,0xc0,0x00,0x00,0x00,0x40,0x89,0x45,0x08,0x3b,0x42,0x04,0x72,0xa1,
    0x33,0xf6 };
static const unsigned char k_boxl2[] = {
    0x8b,0x45,0x24,0x89,0x75,0x08,0x39,0x70,0x04,0x76,0x6b,0x89,0x75,0x14,0x8d,0xa4,0x24,0x00,0x00,0x00,0x00,0x8b,0x4d,0x24,0x8b,0x31,0x03,0x75,0x14,
    0x8d,0x95,0x48,0xff,0xff,0xff,0x56,0x52,0x8d,0x85,0xac,0xfe,0xff,0xff,0x50,0x8b,0xcb,0xe8,0x52,0xe7,0xff,0xff,0x8d,0x8e,0xa8,0x00,0x00,0x00,0x51,
    0x8d,0x95,0xac,0xfe,0xff,0xff,0x52,0x8b,0xcb,0xe8,0x2d,0x10,0x00,0x00,0x56,0x8d,0x85,0xac,0xfe,0xff,0xff,0x50,0x8d,0x8d,0x48,0xff,0xff,0xff,0x51,
    0x8b,0xcb,0xe8,0x37,0xf7,0xff,0xff,0x8b,0x45,0x08,0x8b,0x55,0x24,0x81,0x45,0x14,0xc0,0x00,0x00,0x00,0x40,0x89,0x45,0x08,0x3b,0x42,0x04,0x72,0xa1,
    0x33,0xf6 };
static int boxl_check(const unsigned char* base)
{
    static const unsigned char wrap[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x64 };
    if (sizeof k_boxl1 != RVA_BOXL1_END - RVA_BOXL1 || sizeof k_boxl2 != RVA_BOXL2_END - RVA_BOXL2) return 0;
    if (memcmp(base + RVA_BOXL1, k_boxl1, sizeof k_boxl1) || memcmp(base + RVA_BOXL2, k_boxl2, sizeof k_boxl2) || memcmp(base + RVA_BOX, wrap, sizeof wrap)) return 0;
    const unsigned char* in = base + RVA_BOX + 0x37;                                // fld DWORD PTR [-1.0]
    if (in[0] != 0xD9 || in[1] != 0x05 || *(const float* const*)(in + 2) == NULL || **(const float* const*)(in + 2) != -1.0f) return 0;
    return site_ok(base, RVA_BOXL1 + 0x2E, RVA_XFORM) && site_ok(base, RVA_BOXL1 + 0x43, RVA_BOX) && site_ok(base, RVA_BOXL1 + 0x59, RVA_MERGE) &&
           site_ok(base, RVA_BOXL2 + 0x2E, RVA_XFORM) && site_ok(base, RVA_BOXL2 + 0x43, RVA_BOX) && site_ok(base, RVA_BOXL2 + 0x59, RVA_MERGE);
}
static void jump_from(unsigned char* base, unsigned at, void* to)
{
    DWORD old; unsigned char* p = base + at;
    VirtualProtect(p, 6, PAGE_EXECUTE_READWRITE, &old);
    p[0] = 0xE9; *(int*)(p + 1) = (int)((unsigned char*)to - (p + 5)); p[5] = 0x90;
    VirtualProtect(p, 6, old, &old); FlushInstructionCache(GetCurrentProcess(), p, 6);
}

static int site_ok(const unsigned char* base, unsigned site, unsigned target)
{
    return base[site] == 0xE8 && site + 5 + *(const int*)(base + site + 1) == target;
}
static void retarget_site(unsigned char* base, unsigned site, void* to)
{
    DWORD old; unsigned char* p = base + site;
    VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &old);
    *(int*)(p + 1) = (int)((unsigned char*)to - (p + 5));
    VirtualProtect(p, 5, old, &old); FlushInstructionCache(GetCurrentProcess(), p, 5);
}

// The caller has checked the core's size and CRC32 (2.8.1.57 or 2.8.1.58). Checked again here: the function's opening (with the two constants it
// loads, -FLT_MAX and FLT_MAX), its loop step and end, and both call sites.
int par_281_conv_check(const unsigned char* base)
{
    static const unsigned char head[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x64, 0xD9, 0x05 };                     // push ebp / mov ebp,esp / sub esp,64h / fld [K0]
    static const unsigned char loop[] = { 0x83, 0xC6, 0x10, 0x49, 0x0F, 0x85, 0x9B, 0xFE, 0xFF, 0xFF };         // add esi,10h / dec ecx / jne loop
    static const unsigned char tail[] = { 0x66, 0x83, 0x4A, 0x04, 0x08, 0x5F, 0x5B, 0x8B, 0xE5, 0x5D, 0xC2, 0x0C, 0x00 };  // or [edx+4],8 / pop / ret 0Ch
    if (memcmp(base + RVA_CONV, head, sizeof head) || memcmp(base + RVA_CONV + 0x1F3, loop, sizeof loop) || memcmp(base + RVA_CONV + 0x373, tail, sizeof tail)) return 0;
    const float* k0 = *(const float* const*)(base + RVA_CONV + 8); const float* k1 = *(const float* const*)(base + RVA_CONV + 0x1A);
    if ((const unsigned char*)k0 != base + 0x2F0610 || (const unsigned char*)k1 != base + 0x2F0614 || *k0 != -FLT_MAX || *k1 != FLT_MAX) return 0;
    return site_ok(base, RVA_CSITE1, RVA_CONV) && site_ok(base, RVA_CSITE2, RVA_CONV);
}

void par_281_conv_report(void)
{
    if (g_conv) logf_("par/281conv: %ld calls ran the original (other FPU modes, Off, or a case the original fills from uninitialised memory)", g_conv_fallback);
    if (g_tri) logf_("par/281conv: triangle lists checked by the original alone: %ld (other FPU modes or Off)", g_tri_fallback);
    if (g_xf && g_boxcheck) logf_("par/281conv: box check mode: %.0f million boxes the rule would skip were run: %ld changed the particle (must be 0)", (double)g_chk_m * 1.048576, g_chk_bad);
    if (g_xf && g_n_box_m) {
        const double v = (double)g_n_visits_m;
        logf_("par/281conv: box lists: %.0f million box tests, %.2f%% skipped (cannot reach the particle); per particle: %.1f boxes, other lists %.1f / %.1f / %.1f / %.1f "
              "(convex, third kind, both groups), %.1f triangles, %.1f boxes of the first list", (double)g_n_box_m * 1.048576, 100.0 * g_n_skip_m / g_n_box_m,
              (double)g_n_box_m / v, g_n_other_m[0] / v, g_n_other_m[1] / v, g_n_other_m[2] / v, g_n_other_m[3] / v, g_n_other_m[4] / v, g_n_other_m[5] / v);
        if (g_pkts_64k) logf_("par/281conv: %.1f particles per packet (%.0f thousand packets)", v * 1048576.0 / (g_pkts_64k * 65536.0), g_pkts_64k * 65.536);
    }
}

// core+0x24C350 (the loop, all of it) and the opening of core+0x24BC20, the constants it loads (through the instructions' own pointers, the read-only
// data sits elsewhere in 2.8.1.58) and the one caller of the loop
static int tri_check(const unsigned char* base)
{
    static const unsigned char loop[] = { 0x55, 0x8B, 0xEC, 0x51, 0x56, 0x57, 0x8B, 0x7D, 0x0C, 0x33, 0xF6, 0x89, 0x4D, 0xFC, 0x39, 0x77, 0x04, 0x76, 0x1E,
        0x53, 0x33, 0xDB, 0x8B, 0x07, 0x8B, 0x4D, 0x08, 0x03, 0xC3, 0x50, 0x51, 0x8B, 0x4D, 0xFC, 0xE8, 0xA9, 0xF8, 0xFF, 0xFF, 0x46, 0x83, 0xC3, 0x24,
        0x3B, 0x77, 0x04, 0x72, 0xE6, 0x5B, 0x5F, 0x5E, 0x8B, 0xE5, 0x5D, 0xC2, 0x08, 0x00 };
    static const unsigned char head[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x70, 0xD9, 0x41, 0x20, 0x53, 0xDC, 0xC8, 0x56, 0x8B, 0x75, 0x0C };
    static const struct { unsigned at; float v; } k[] = { { 0x24BC37, 4.0f }, { 0x24BD3D, FLT_MIN }, { 0x24BD89, FLT_MIN }, { 0x24BDDF, FLT_MIN },
        { 0x24BE0E, FLT_MIN }, { 0x24C21A, 1e-4f } };
    if (memcmp(base + RVA_TRILOOP, loop, sizeof loop) || memcmp(base + RVA_TRI, head, sizeof head)) return 0;
    for (int i = 0; i < 6; ++i) {
        const unsigned char* in = base + k[i].at;
        if (!((in[0] == 0xD8 && in[1] == 0x0D) || (in[0] == 0xD9 && in[1] == 0x05))) return 0;          // fmul / fld DWORD PTR [abs]
        if (*(const float* const*)(in + 2) == NULL || **(const float* const*)(in + 2) != k[i].v) return 0;
    }
    return site_ok(base, RVA_TSITE, RVA_TRILOOP);
}

int par_281_conv_install(unsigned char* base)
{
    if (!par_281_conv_check(base)) { logf_("par/281conv: code signature mismatch - particle-convex test left as it is"); return 0; }
    g_conv = (conv_fn)(base + RVA_CONV);
    retarget_site(base, RVA_CSITE1, (void*)hook_conv);
    retarget_site(base, RVA_CSITE2, (void*)hook_conv);
    logf_("par/281conv: particle-convex test at core+0x%X replaced by an exact SSE2 version (callers core+0x%X and +0x%X); Off uses the original",
          RVA_CONV, RVA_CSITE1, RVA_CSITE2);
    if (tri_check(base) && site_ok(base, RVA_DSITE, RVA_DISP)) {
        tri_avx_init();
        g_tri = (tri_fn)(base + RVA_TRI); g_disp = (disp_fn)(base + RVA_DISP);
        retarget_site(base, RVA_DSITE, (void*)hook_disp);                     // first, so that no list is cached before packets are counted
        retarget_site(base, RVA_TSITE, (void*)hook_triloop);
        logf_("par/281conv: particle-triangle loop at core+0x%X: an exact SSE2 test skips the triangles where the original writes nothing (%s); contacts and Off use the original", RVA_TRILOOP,
              g_tri_avx ? "four at a time, AVX" : "two at a time");
    } else logf_("par/281conv: code signature mismatch at core+0x%X - particle-triangle test left as it is", RVA_TRILOOP);
    if (boxl_check(base)) {
        g_xf = (xf_fn)(base + RVA_XFORM); g_box = (box_fn)(base + RVA_BOX); g_merge = (merge_fn)(base + RVA_MERGE);
        g_boxl1_ret = base + RVA_BOXL1_END; g_boxl2_ret = base + RVA_BOXL2_END;
        {   extern IMAGE_DOS_HEADER __ImageBase; char path[MAX_PATH], v[8];
            DWORD n = GetModuleFileNameA((HMODULE)&__ImageBase, path, MAX_PATH); char* sl = n ? strrchr(path, '\\') : NULL;
            if (sl) { strcpy(sl + 1, "par_boxcheck.txt"); g_boxcheck = GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES; }
            if (GetEnvironmentVariableA("PXPAR_BOXCHECK", v, sizeof v) && v[0] == '1') g_boxcheck = 1; }
        jump_from(base, RVA_BOXL1, (void*)thunk_boxl1);
        jump_from(base, RVA_BOXL2, (void*)thunk_boxl2);
        logf_("par/281conv: box lists at core+0x%X and +0x%X: boxes that provably cannot reach a particle are skipped (transform, test and merge); Off runs them all",
              RVA_BOXL1, RVA_BOXL2);
        if (g_boxcheck) logf_("par/281conv: box CHECK MODE (par_boxcheck.txt / PXPAR_BOXCHECK=1): nothing is skipped, the boxes the rule would skip are checked");
    } else logf_("par/281conv: code signature mismatch at core+0x%X - box lists left as they are", RVA_BOXL1);
    return 1;
}
// par_273_coll.c (Darkest of Days): 1 when the two box loops above are replaced, so that it leaves them alone and skips in the dispatcher's other loops
int par_281_conv_boxes(void) { return g_xf != NULL; }
#endif

