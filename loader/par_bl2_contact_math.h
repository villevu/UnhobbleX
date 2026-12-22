// par_bl2_contact_math.h - the arithmetic of par_bl2_contact.c, included by it twice: for four triangles at a time (SSE) and for eight (AVX2).
// Every float operation that decides something is the original's, in its order.  No fused multiply-add: it rounds differently.
// Comparisons: the original's `comiss a,b ; ja` is V_GT, `jae` skipped is V_NGE, `jb` skipped is V_GE, so NaNs take the same way too.

// ---- 1FAEC0: does a triangle touch the box?  Separating axes: 3 of the box, the triangle's plane, 9 edge pairs.  Returns the lanes that touch.
#define OUTSIDE(mn, mx, r) V_OR(V_GT(mn, r), V_GT(V_NEG(r), mx))
static __forceinline TGT VF NAME(edge)(VF p0, VF p1, VF r) { VF sw = V_GT(p0, p1); return OUTSIDE(V_SEL(sw, p1, p0), V_SEL(sw, p0, p1), r); }
static TGT unsigned NAME(box_touch)(const float* m, const float v[9][8], unsigned lanes)      // m: the collider at +58; v: x y z of the three corners
{
    const VF ex = V_SET(m[24]), ey = V_SET(m[25]), ez = V_SET(m[26]);      // +B8, the half extents
    VF t[3][3], out = V_ZERO, mx[3], e[3][3], r[3];
    for (int a = 0; a < 3; ++a) {                                          // into the box's frame: +58 rows, +A0 translation
        VF m0 = V_SET(m[a]), m1 = V_SET(m[3 + a]), m2 = V_SET(m[6 + a]), tr = V_SET(m[18 + a]);
        for (int c = 0; c < 3; ++c) {
            VF x = V_MUL(V_LOAD(v[c * 3]), m0), y = V_MUL(V_LOAD(v[c * 3 + 1]), m1), z = V_MUL(V_LOAD(v[c * 3 + 2]), m2);
            VF s = c < 2 ? (a == 0 ? V_ADD(V_ADD(y, z), x) : V_ADD(V_ADD(x, y), z)) : (a == 0 ? V_ADD(V_ADD(x, y), z) : V_ADD(V_ADD(y, z), x));
            t[c][a] = V_ADD(s, tr);
        }
        VF mn = V_MIN(t[2][a], V_MIN(t[1][a], t[0][a])); mx[a] = V_MAX(t[2][a], V_MAX(t[1][a], t[0][a]));
        out = V_OR(out, OUTSIDE(mn, mx[a], a == 0 ? ex : a == 1 ? ey : ez));
    }
    unsigned left = lanes & ~(unsigned)V_ANY(out); if (!left) { V_DONE; return 0; }
    for (int a = 0; a < 3; ++a) { e[0][a] = V_SUB(t[1][a], t[0][a]); e[1][a] = V_SUB(t[2][a], t[1][a]); e[2][a] = V_SUB(t[0][a], t[2][a]); }
    VF nx = V_SUB(V_MUL(e[0][1], e[1][2]), V_MUL(e[0][2], e[1][1])), ny = V_SUB(V_MUL(e[0][2], e[1][0]), V_MUL(e[0][0], e[1][2])), nz = V_SUB(V_MUL(e[0][0], e[1][1]), V_MUL(e[0][1], e[1][0]));
    VF d = V_ADD(V_ADD(V_MUL(t[0][2], V_NEG(nz)), V_MUL(t[0][1], V_NEG(ny))), V_MUL(t[0][0], V_NEG(nx)));
    VF sx = V_GT(nx, V_ZERO), sy = V_GT(ny, V_ZERO), sz = V_GT(nz, V_ZERO);
    VF lx = V_SEL(sx, V_NEG(ex), ex), ly = V_SEL(sy, V_NEG(ey), ey), lz = V_SEL(sz, V_NEG(ez), ez);
    VF lo = V_ADD(V_ADD(V_ADD(V_MUL(lz, nz), V_MUL(ly, ny)), V_MUL(lx, nx)), d), hi = V_ADD(V_ADD(V_ADD(V_MUL(V_NEG(lz), nz), V_MUL(V_NEG(ly), ny)), V_MUL(V_NEG(lx), nx)), d);
    out = V_OR(V_GT(lo, V_ZERO), V_NGE(hi, V_ZERO));
    left &= ~(unsigned)V_ANY(out); if (!left) { V_DONE; return 0; }
    for (int i = 0; i < 3; ++i) {                                          // edge i against the box's axes; the two corners that can differ
        VF X = e[i][0], Y = e[i][1], Z = e[i][2], *a = t[0], *b = i == 2 ? t[1] : t[2], *c = i == 1 ? t[0] : t[1], *f = i == 1 ? t[1] : t[2];
        r[0] = V_ABS(X); r[1] = V_ABS(Y); r[2] = V_ABS(Z);
        out = V_OR(V_OR(
            NAME(edge)(V_SUB(V_MUL(Z, a[1]), V_MUL(Y, a[2])), V_SUB(V_MUL(Z, b[1]), V_MUL(Y, b[2])), V_ADD(V_MUL(ez, r[1]), V_MUL(ey, r[2]))),
            NAME(edge)(V_SUB(V_MUL(X, a[2]), V_MUL(Z, a[0])), V_SUB(V_MUL(X, b[2]), V_MUL(Z, b[0])), V_ADD(V_MUL(ex, r[2]), V_MUL(ez, r[0])))),
            NAME(edge)(V_SUB(V_MUL(Y, c[0]), V_MUL(X, c[1])), V_SUB(V_MUL(Y, f[0]), V_MUL(X, f[1])), V_ADD(V_MUL(ex, r[1]), V_MUL(ey, r[0]))));
        left &= ~(unsigned)V_ANY(out); if (!left) break;
    }
    V_DONE;
    return left;
}
#undef OUTSIDE

// ---- 25D2B0: one particle (moving from p0 to p1) against a triangle.  Only what decides whether the original would do anything at all.
static TGT void NAME(tri_prepare)(TriBlock* b)                             // what depends on the triangle alone
{
    VF E[3], F[3];
    for (int a = 0; a < 3; ++a) { VF v = V_LOAD(b->v[a]); E[a] = V_SUB(V_LOAD(b->e[a]), v); F[a] = V_SUB(V_LOAD(b->f[a]), v); V_STORE(b->e[a], E[a]); V_STORE(b->f[a], F[a]); }
    VF ee = V_ADD(V_ADD(V_MUL(E[0], E[0]), V_MUL(E[1], E[1])), V_MUL(E[2], E[2])), ff = V_ADD(V_ADD(V_MUL(F[0], F[0]), V_MUL(F[1], F[1])), V_MUL(F[2], F[2]));
    VF ef = V_ADD(V_ADD(V_MUL(E[0], F[0]), V_MUL(E[1], F[1])), V_MUL(E[2], F[2]));
    V_STORE(b->ee, ee); V_STORE(b->ff, ff); V_STORE(b->ef, ef); V_STORE(b->det, V_SUB(V_MUL(ee, ff), V_MUL(ef, ef)));
    V_STORE(b->n[0], V_SUB(V_MUL(F[1], E[2]), V_MUL(F[2], E[1]))); V_STORE(b->n[1], V_SUB(V_MUL(F[2], E[0]), V_MUL(F[0], E[2]))); V_STORE(b->n[2], V_SUB(V_MUL(E[1], F[0]), V_MUL(F[1], E[0])));
    V_DONE;
}
static TGT unsigned NAME(tri_filter)(const TriBlock* b, unsigned count, const float* p0, const float* p1, float r1, float r2, const unsigned* ids, unsigned* keep)
{
    const VF zero = V_ZERO, one = V_SET(1.0f), tiny = V_SET(1.17549435e-38f), R1 = V_SET(r1 * r1), R2 = V_SET(r2 * r2);
    const VF Px = V_SET(p1[0]), Py = V_SET(p1[1]), Pz = V_SET(p1[2]), Ox = V_SET(p0[0]), Oy = V_SET(p0[1]), Oz = V_SET(p0[2]);
    const VF Dx = V_SUB(Px, Ox), Dy = V_SUB(Py, Oy), Dz = V_SUB(Pz, Oz);
    unsigned kept = 0;
    for (unsigned at = 0; at < count; at += W, ++b) {
        VF Vx = V_LOAD(b->v[0]), Vy = V_LOAD(b->v[1]), Vz = V_LOAD(b->v[2]), Ex = V_LOAD(b->e[0]), Ey = V_LOAD(b->e[1]), Ez = V_LOAD(b->e[2]);
        VF Fx = V_LOAD(b->f[0]), Fy = V_LOAD(b->f[1]), Fz = V_LOAD(b->f[2]), ee = V_LOAD(b->ee), ff = V_LOAD(b->ff), ef = V_LOAD(b->ef), det = V_LOAD(b->det);
        VF nx = V_LOAD(b->n[0]), ny = V_LOAD(b->n[1]), nz = V_LOAD(b->n[2]);
        VF Wx = V_SUB(Vx, Px), Wy = V_SUB(Vy, Py), Wz = V_SUB(Vz, Pz);
        VF fw = V_ADD(V_ADD(V_MUL(Fz, Wz), V_MUL(Fy, Wy)), V_MUL(Fx, Wx)), ew = V_ADD(V_ADD(V_MUL(Ez, Wz), V_MUL(Ey, Wy)), V_MUL(Ex, Wx));
        VF tn = V_SUB(V_MUL(ew, ef), V_MUL(fw, ee)), sn = V_SUB(V_MUL(fw, ef), V_MUL(ew, ff));
        // the closest point of the triangle's plane, V + s*E + t*F, by the original's four cases
        VF tp = V_NGE(zero, tn), sp = V_NGE(zero, sn), c1 = V_NOT(tp), c2 = V_ANDNOT(sp, tp), slope = V_GT(V_ADD(sn, tn), det);
        VF in = V_ANDNOT(slope, V_AND(tp, sp));
        ee = V_SEL(c1, V_MAX(tiny, ee), ee); ff = V_SEL(c2, V_MAX(tiny, ff), ff);
        VF den = V_MAX(tiny, V_SUB(V_SUB(V_ADD(ee, ff), ef), ef)), ts = V_DIV(V_SUB(V_SUB(V_ADD(ew, ee), ef), fw), den), inv = V_DIV(one, V_MAX(tiny, det));
        VF s = V_SEL(in, V_MUL(inv, sn), V_SUB(one, ts)), t = V_SEL(in, V_MUL(inv, tn), ts);
        s = V_SEL(c1, V_NEG(V_DIV(ew, ee)), V_ANDNOT(c2, s)); t = V_SEL(c2, V_NEG(V_DIV(fw, ff)), V_ANDNOT(c1, t));
        s = V_MIN(one, V_MAX(zero, s)); t = V_MIN(one, V_MAX(zero, t));
        VF Gx = V_SUB(Px, V_ADD(V_ADD(Vx, V_MUL(Fx, t)), V_MUL(Ex, s))), Gy = V_SUB(Py, V_ADD(V_ADD(Vy, V_MUL(Fy, t)), V_MUL(Ey, s))), Gz = V_SUB(Pz, V_ADD(V_ADD(Vz, V_MUL(Fz, t)), V_MUL(Ez, s)));
        VF d2 = V_ADD(V_ADD(V_MUL(Gx, Gx), V_MUL(Gz, Gz)), V_MUL(Gy, Gy));
        VF front = V_GT(V_ADD(V_ADD(V_MUL(nx, Gx), V_MUL(nz, Gz)), V_MUL(ny, Gy)), zero);
        VF act = V_AND(front, V_OR(V_GT(R1, d2), V_AND(in, V_GT(R2, d2))));
        // else: does the path from p0 to p1 cross the triangle from its front?
        VF num = V_ADD(V_ADD(V_MUL(V_SUB(Vx, Ox), nx), V_MUL(V_SUB(Vz, Oz), nz)), V_MUL(V_SUB(Vy, Oy), ny)), dn = V_ADD(V_ADD(V_MUL(ny, Dy), V_MUL(nz, Dz)), V_MUL(nx, Dx));
        VF cross = V_AND(V_NGE(num, zero), V_NGE(dn, num));
        if (V_ANY(cross)) {
            VF u = V_DIV(num, dn);
            VF Hx = V_SUB(Vx, V_ADD(Ox, V_MUL(Dx, u))), Hy = V_SUB(Vy, V_ADD(Oy, V_MUL(Dy, u))), Hz = V_SUB(Vz, V_ADD(Oz, V_MUL(Dz, u)));
            VF eh = V_ADD(V_ADD(V_MUL(Hz, Ez), V_MUL(Hy, Ey)), V_MUL(Ex, Hx)), fh = V_ADD(V_ADD(V_MUL(Hz, Fz), V_MUL(Hy, Fy)), V_MUL(Fx, Hx));
            VF a = V_SUB(V_MUL(fh, ef), V_MUL(eh, ff)), c = V_SUB(V_MUL(eh, ef), V_MUL(fh, ee)), eps = V_MUL(det, V_SET(9.99999975e-05f)), neg = V_NEG(eps);
            act = V_OR(act, V_AND(V_AND(cross, V_GE(c, neg)), V_AND(V_GE(a, neg), V_GE(V_ADD(eps, det), V_ADD(a, c)))));
        }
        unsigned m = (unsigned)V_ANY(act); if (count - at < W) m &= (1u << (count - at)) - 1;
        for (; m; m &= m - 1) { unsigned long i; _BitScanForward(&i, m); keep[kept++] = ids[at + i]; }
    }
    V_DONE;
    return kept;
}
