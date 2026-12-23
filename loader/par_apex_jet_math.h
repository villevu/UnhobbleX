// par_apex_jet_math.h - the arithmetic of par_apex_jet.c, included by it twice: for four particles at a time (SSE2) and for eight (AVX2).
// The includer defines W, NAME(), TGT and the operations (V_* on floats, I_* on 32-bit integers).  No fused multiply-add: it rounds differently.

static __forceinline TGT VI NAME(floor)(VF v)                             // 011830: truncation, one less for everything below zero
{
    return V_TRUNC(V_SUB(v, V_AND(V_NGE(v, V_ZERO), V_SET(1.0f))));
}
static __forceinline TGT VF NAME(unit)(VI h, VI bit, VI zero)             // 0 where `zero`, else -1 or +1 by a bit of the hash
{
    VI set = I_EQ(I_AND(h, bit), bit);
    return V_OF_I(I_ANDNOT(zero, I_OR(I_OF_V(V_SET(1.0f)), I_AND(set, I_SET((int)0x80000000)))));
}

typedef struct NAME(Noise3) { VF ay, az, bx, bz, cx, cy; } NAME(Noise3);   // the components the curl uses, of seeds s, s+1, s+2

static __forceinline TGT void NAME(noise3)(NAME(Noise3)* r, VF x, VF y, VF z, VF w, int seed, VF F, VF G)
{
    const VF zero = V_ZERO;
    const VI one = I_SET(1);
    VF s = V_MUL(V_ADD(V_ADD(V_ADD(x, y), z), w), F);
    VI i = NAME(floor)(V_ADD(s, x)), j = NAME(floor)(V_ADD(s, y)), k = NAME(floor)(V_ADD(s, z)), l = NAME(floor)(V_ADD(s, w));
    VF t = V_MUL(V_FROM_I(I_ADD(I_ADD(I_ADD(l, k), j), i)), G);
    VF x0 = V_SUB(x, V_SUB(V_FROM_I(i), t)), y0 = V_SUB(y, V_SUB(V_FROM_I(j), t));
    VF z0 = V_SUB(z, V_SUB(V_FROM_I(k), t)), w0 = V_SUB(w, V_SUB(V_FROM_I(l), t));
    // rank of each coordinate = how many of the others it beats; the second of a pair wins ties (and anything unordered)
    VI xy = I_OF_V(V_GT(x0, y0)), xz = I_OF_V(V_GT(x0, z0)), xw = I_OF_V(V_GT(x0, w0)), yz = I_OF_V(V_GT(y0, z0)), yw = I_OF_V(V_GT(y0, w0)), zw = I_OF_V(V_GT(z0, w0));
    VI rx = I_SUB(I_SET(0), I_ADD(I_ADD(xy, xz), xw));
    VI ry = I_SUB(I_ADD(one, xy), I_ADD(yz, yw));
    VI rz = I_SUB(I_ADD(I_SET(2), I_ADD(xz, yz)), zw);
    VI rw = I_ADD(I_SET(3), I_ADD(I_ADD(xw, yw), zw));
    const VI Ki = I_SET(0x653), Kj = I_SET(0x7A69), Kk = I_SET(0x1B3B), Kl = I_SET(0x7CF);
    VI h0 = I_ADD(I_ADD(I_ADD(I_MUL(i, 0x653), I_MUL(j, 0x7A69)), I_ADD(I_MUL(k, 0x1B3B), I_MUL(l, 0x7CF))), I_SET((int)((unsigned)seed * 0x3F5u)));
    VF sum[3][3];
    for (int a = 0; a < 3; ++a) for (int b = 0; b < 3; ++b) sum[a][b] = zero;
    for (int n = 0; n < 5; ++n) {
        VI thr = I_SET(3 - n);                                             // a coordinate steps to the next cell when its rank >= 4 - n
        VI ox = I_GT(rx, thr), oy = I_GT(ry, thr), oz = I_GT(rz, thr), ow = I_GT(rw, thr);
        VF nG = V_MUL(V_SET((float)n), G), u = V_SET(1.0f);
        VF dx = V_ADD(V_SUB(x0, V_AND(V_OF_I(ox), u)), nG), dy = V_ADD(V_SUB(y0, V_AND(V_OF_I(oy), u)), nG);
        VF dz = V_ADD(V_SUB(z0, V_AND(V_OF_I(oz), u)), nG), dw = V_ADD(V_SUB(w0, V_AND(V_OF_I(ow), u)), nG);
        VF q = V_SUB(V_SUB(V_SUB(V_SUB(V_SET(0.6f), V_MUL(dx, dx)), V_MUL(dy, dy)), V_MUL(dz, dz)), V_MUL(dw, dw));
        VF in = V_GT(q, zero);
        if (!V_ANY(in)) continue;
        VF q3 = V_MUL(V_MUL(q, q), q), q4 = V_MUL(q3, q), q38 = V_MUL(q3, V_SET(8.0f));
        VI hc = I_ADD(h0, I_ADD(I_ADD(I_AND(ox, Ki), I_AND(oy, Kj)), I_ADD(I_AND(oz, Kk), I_AND(ow, Kl))));
        for (int v = 0; v < 3; ++v) {
            VI h = I_AND(I_XOR(I_SRA(hc, 8), hc), I_SET(31));
            VI a = I_SRL(h, 3), b2 = I_SUB(I_SET(2), I_SRL(h, 4));         // bit for z (1 or 2); twice that for y
            VF gx = NAME(unit)(h, I_SET(4), I_EQ(a, I_SET(0))), gy = NAME(unit)(h, I_ADD(b2, b2), I_EQ(a, one));
            VF gz = NAME(unit)(h, b2, I_EQ(a, I_SET(2))), gw = NAME(unit)(h, one, I_EQ(a, I_SET(3)));
            VF dot = V_ADD(V_ADD(V_ADD(V_MUL(gy, dy), V_MUL(gx, dx)), V_MUL(gz, dz)), V_MUL(gw, dw));
            VF m = V_MUL(q38, dot);
            // a corner out of reach adds nothing; adding +0 is the same, the sums start at +0 and so are never -0
            if (v != 0) sum[v][0] = V_ADD(V_AND(in, V_SUB(V_MUL(q4, gx), V_MUL(m, dx))), sum[v][0]);
            if (v != 1) sum[v][1] = V_ADD(V_AND(in, V_SUB(V_MUL(q4, gy), V_MUL(m, dy))), sum[v][1]);
            if (v != 2) sum[v][2] = V_ADD(V_AND(in, V_SUB(V_MUL(q4, gz), V_MUL(m, dz))), sum[v][2]);
            hc = I_ADD(hc, I_SET(0x3F5));
        }
    }
    const VF k27 = V_SET(27.0f);
    r->ay = V_MUL(sum[0][1], k27); r->az = V_MUL(sum[0][2], k27);
    r->bx = V_MUL(sum[1][0], k27); r->bz = V_MUL(sum[1][2], k27);
    r->cx = V_MUL(sum[2][0], k27); r->cy = V_MUL(sum[2][1], k27);
}

#define AX3(a, p, b, q, c, r) V_ADD(V_ADD(V_MUL(a, p), V_MUL(b, q)), V_MUL(c, r))      // (a*p + b*q) + c*r

// 012640: the flow of the jet (a ring of radius e[2D], e[2F] its height, e[32] the pinch) at a point, in the pose m and back
static __forceinline TGT void NAME(shape)(VF out[3], const float* e, const VF p[3], const float* m, float strength)
{
    const VF one = V_SET(1.0f), ring = V_SET(e[0xB4 / 4]), height = V_SET(e[0xBC / 4]), pinch = V_SET(e[0xC8 / 4]);
    VF X = V_ADD(V_SET(m[9]), AX3(V_SET(m[0]), p[0], V_SET(m[1]), p[1], V_SET(m[2]), p[2]));
    VF Y = V_ADD(V_SET(m[10]), AX3(V_SET(m[3]), p[0], V_SET(m[4]), p[1], V_SET(m[5]), p[2]));
    VF Z = V_ADD(V_SET(m[11]), AX3(V_SET(m[6]), p[0], V_SET(m[7]), p[1], V_SET(m[8]), p[2]));
    VF r = V_SQRT(V_ADD(V_MUL(Z, Z), V_MUL(X, X))), y = V_DIV(Y, height), yy = V_MUL(y, y), d = V_SUB(r, ring);
    VF k = V_MUL(V_SUB(pinch, one), d);
    VF R = V_DIV(V_SUB(V_SQRT(V_ADD(V_MUL(V_ADD(V_MUL(d, d), yy), V_MUL(pinch, V_SET(4.0f))), V_MUL(k, k))), k), V_MUL(pinch, V_SET(2.0f)));
    VF s = V_SUB(V_ADD(V_MUL(V_MUL(V_SUB(pinch, one), V_SET(K_PINCH)), R), ring), r);
    VF h = V_MUL(V_ADD(V_DIV(s, V_SQRT(V_ADD(V_MUL(s, s), yy))), one), V_SET(K_PINCH));
    VF away = V_GE(r, V_SET(K_AXIS)), ir = V_DIV(one, r);                  // on the axis there is no direction outwards
    VF v0 = V_MUL(V_AND(away, V_MUL(ir, X)), y), v2 = V_MUL(V_AND(away, V_MUL(ir, Z)), y), v1 = V_MUL(height, s);
    VF len = V_SQRT(V_ADD(V_ADD(V_MUL(v1, v1), V_MUL(v0, v0)), V_MUL(v2, v2))), lg = V_GT(len, V_SET(K_LEN)), il = V_DIV(one, len);
    v0 = V_SEL(lg, V_MUL(v0, il), v0); v1 = V_SEL(lg, V_MUL(v1, il), v1); v2 = V_SEL(lg, V_MUL(v2, il), v2);
    VF w = V_SUB(ring, V_SET(e[0xB0 / 4])), t = V_DIV(V_SEL(V_GT(w, R), R, w), w);
    VF g = V_MUL(V_MUL(V_MUL(V_SUB(V_SET(3.0f), V_MUL(t, V_SET(2.0f))), V_MUL(t, t)), V_SET(strength)), V_DIV(V_SUB(ring, R), r));
    g = V_DIV(V_AND(V_GE(ring, R), g), V_ADD(V_MUL(V_SUB(one, h), pinch), h));
    for (int a = 0; a < 3; ++a) out[a] = V_MUL(AX3(V_SET(m[3 + a]), v1, V_SET(m[a]), v0, V_SET(m[6 + a]), v2), g);
}

// ---- the sampler for particles [from, to)
static TGT void NAME(run_range)(const JetCall* c, unsigned from, unsigned to)
{
    const float* e = c->e; const float* M = e + 2;                         // e: the actor's parameter block (actor + E8); M: pose, three columns and the translation
    const VF nearr = V_SET(e[0xC0 / 4]), farr = V_SET(e[0xC4 / 4]), strength = V_SET(e[0xCC / 4]), space = V_SET(e[0xD0 / 4]), two = V_SET(2.0f);
    const int octaves = ((const int*)e)[0xD8 / 4];
    const float tau0 = e[0xD4 / 4] * 0.001f * c->time;
    static volatile double five = 5.0;                                     // computed here, not by the compiler: the original's rounding mode applies
    const float s5 = (float)_mm_cvtsd_f64(_mm_sqrt_sd(_mm_setzero_pd(), _mm_set_sd(five)));
    const VF F = V_SET((s5 - 1.0f) * 0.25f), G = V_SET((5.0f - s5) * 0.05f);
    for (unsigned b = from; b < to; b += W) {
        unsigned n = to - b < W ? to - b : W;
        __declspec(align(32)) float P[3][W]; VF p[3], v1[3], v2[3], q[3];
        for (unsigned i = 0; i < W; ++i) {
            const float* at = (const float*)(c->pos + (size_t)(b + (i < n ? i : 0)) * c->stride);
            P[0][i] = at[0]; P[1][i] = at[1]; P[2][i] = at[2];
        }
        for (int a = 0; a < 3; ++a) p[a] = V_LOAD(P[a]);
        NAME(shape)(v1, e, p, M, e[0]);
        NAME(shape)(v2, e, p, e + 0x38 / 4, e[1]);
        VF rx = V_SUB(p[0], V_SET(e[0x2C / 4])), ry = V_SUB(p[1], V_SET(e[0x30 / 4])), rz = V_SUB(p[2], V_SET(e[0x34 / 4]));
        VF r = V_SQRT(AX3(rx, rx, ry, ry, rz, rz));
        r = V_SEL(V_GT(nearr, r), nearr, r); r = V_SEL(V_GT(r, farr), farr, r);
        VF t = V_DIV(V_SUB(r, nearr), V_SUB(farr, nearr)), w0 = V_MUL(V_SUB(V_SET(3.0f), V_MUL(t, two)), V_MUL(t, t)), w1 = V_SUB(V_SET(1.0f), w0);
        for (int a = 0; a < 3; ++a) q[a] = V_MUL(V_ADD(V_SET(M[9 + a]), AX3(p[1], V_SET(M[3 * a + 1]), p[0], V_SET(M[3 * a]), p[2], V_SET(M[3 * a + 2]))), space);
        VF x = q[0], y = q[1], z = q[2], tau = V_SET(tau0), amp = V_SET(1.0f), ay = V_ZERO, az = ay, bx = ay, bz = ay, cx = ay, cy = ay;
        int seed = 1;
        for (int o = octaves; o; --o, seed += 3) {
            NAME(Noise3) s; NAME(noise3)(&s, x, y, z, tau, seed, F, G);
            ay = V_ADD(V_MUL(s.ay, amp), ay); az = V_ADD(V_MUL(s.az, amp), az);
            bx = V_ADD(V_MUL(s.bx, amp), bx); bz = V_ADD(V_MUL(s.bz, amp), bz);
            cx = V_ADD(V_MUL(s.cx, amp), cx); cy = V_ADD(V_MUL(s.cy, amp), cy);
            x = V_MUL(x, two); y = V_MUL(y, two); z = V_MUL(z, two); tau = V_MUL(tau, two); amp = V_MUL(amp, V_SET(0.5f));
        }
        VF cu = V_SUB(cy, bz), cv = V_SUB(az, cx), cw = V_SUB(bx, ay);     // curl
        for (int a = 0; a < 3; ++a)
            V_STORE(P[a], V_ADD(V_MUL(AX3(cv, V_SET(M[3 + a]), cu, V_SET(M[a]), cw, V_SET(M[6 + a])), strength), V_ADD(V_MUL(v1[a], w0), V_MUL(v2[a], w1))));
        for (unsigned i = 0; i < n; ++i) { float* o = c->out + (size_t)(b + i) * 3; o[0] = P[0][i]; o[1] = P[1][i]; o[2] = P[2][i]; }
    }
    V_DONE;
}
#undef AX3
#undef W
#undef NAME
#undef TGT
#undef VF
#undef VI
