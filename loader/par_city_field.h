// par_city_field.h - the arithmetic of par_city_field.c for W particles at a time; included twice (W = 8: AVX2, W = 4: SSE2).
// Every sum is added up in PhysX's own order, because floats give another result in another order.
#if W == 8
#define VF __m256
#define V_SET _mm256_set1_ps
#define V_ADD _mm256_add_ps
#define V_SUB _mm256_sub_ps
#define V_MUL _mm256_mul_ps
#define V_DIV _mm256_div_ps
#define V_AND _mm256_and_ps
#define V_SQRT _mm256_sqrt_ps
#define V_GT(a, b) _mm256_cmp_ps(a, b, _CMP_GT_OQ)                         // false for NaNs, like the jumps of the original
#define V_GE(a, b) _mm256_cmp_ps(a, b, _CMP_GE_OQ)
#define V_BITS _mm256_movemask_ps
#define V_LOAD _mm256_load_ps
#define V_STORE _mm256_store_ps
#define V_TAKE(p, s) _mm256_setr_ps(AT(p, s, 0), AT(p, s, 1), AT(p, s, 2), AT(p, s, 3), AT(p, s, 4), AT(p, s, 5), AT(p, s, 6), AT(p, s, 7))
#else
#define VF __m128
#define V_SET _mm_set1_ps
#define V_ADD _mm_add_ps
#define V_SUB _mm_sub_ps
#define V_MUL _mm_mul_ps
#define V_DIV _mm_div_ps
#define V_AND _mm_and_ps
#define V_SQRT _mm_sqrt_ps
#define V_GT _mm_cmpgt_ps
#define V_GE _mm_cmpge_ps
#define V_BITS _mm_movemask_ps
#define V_LOAD _mm_load_ps
#define V_STORE _mm_store_ps
#define V_TAKE(p, s) _mm_setr_ps(AT(p, s, 0), AT(p, s, 1), AT(p, s, 2), AT(p, s, 3))
#endif
#define SUM3(a, b, c, d, e, f) V_ADD(V_ADD(V_MUL(a, b), V_MUL(c, d)), V_MUL(e, f))       // (a * b + c * d) + e * f

// 113CF0: which of the particles in `ask` are in one of the group's shapes
TGT static unsigned FN(in_group)(const unsigned char* g, const unsigned char* pos, unsigned stride, VF x, VF y, VF z, unsigned ask)
{
    const float* b = (const float*)(g + 0x28);
    unsigned out = V_BITS(V_GT(V_SET(b[0]), x)) | V_BITS(V_GT(x, V_SET(b[3]))) | V_BITS(V_GT(V_SET(b[1]), y)) | V_BITS(V_GT(y, V_SET(b[4]))) | V_BITS(V_GT(V_SET(b[2]), z)) | V_BITS(V_GT(z, V_SET(b[5])));
    unsigned left = ask & ~out, found = 0; unsigned char** s = *(unsigned char***)(g + 0x18); int n = (int)(*(unsigned char***)(g + 0x1C) - s);
    for (int i = 0; i < n && left; ++i) {
        void* contains = (*(void***)s[i])[3]; unsigned in = 0;
        if (contains == g_sphere) {                                        // 114C00
            const float* c = (const float*)(s[i] + 0x54); VF dx = V_SUB(V_SET(c[0]), x), dy = V_SUB(V_SET(c[1]), y), dz = V_SUB(V_SET(c[2]), z);
            in = V_BITS(V_GE(V_SET(c[3]), SUM3(dz, dz, dy, dy, dx, dx))) & left;
        } else for (unsigned m = left; m; m &= m - 1) { unsigned long k; _BitScanForward(&k, m); if (((contains_fn)contains)(s[i], NULL, (const float*)(pos + k * stride))) in |= 1u << k; }
        found |= in; left &= ~in;
    }
    return found;
}
// 1D8F0: which ones the field acts on: in no excluding group, in this one, and in none of those it leaves out
TGT static unsigned FN(inside)(const unsigned char* field, unsigned index, const unsigned char* pos, unsigned stride, VF x, VF y, VF z, unsigned ask)
{
    unsigned char **first = *(unsigned char***)(field + 0xA4), **g = *(unsigned char***)(field + 0xA8);
    while (ask && g != first && ((*--g)[0x14] & 1)) if ((*g)[0x5C]) ask &= ~FN(in_group)(*g, pos, stride, x, y, z, ask);
    if (!ask || !first[index][0x5C]) return 0;
    ask = FN(in_group)(first[index], pos, stride, x, y, z, ask);
    unsigned char*** list = (*(unsigned char*****)(field + 0xB0))[index];
    for (unsigned char **e = list[0], **end = list[1]; ask && e < end; ++e) ask &= ~FN(in_group)(*e, pos, stride, x, y, z, ask);
    return ask;
}
TGT static unsigned FN(run)(const Work* w)                                 // returns how many particles were inside
{
    const float *R = w->frame, *T = R + 9; void* kernel = w->kernel; kernel_fn force = (kernel_fn)(*(void***)kernel)[2]; unsigned total = 0;
    VF r0 = V_SET(R[0]), r1 = V_SET(R[1]), r2 = V_SET(R[2]), r3 = V_SET(R[3]), r4 = V_SET(R[4]), r5 = V_SET(R[5]), r6 = V_SET(R[6]), r7 = V_SET(R[7]), r8 = V_SET(R[8]);
    VF nul = V_SET(g_zero), scale = V_SET(w->scale);
    for (unsigned at = 0; at < w->n; at += W) {
        unsigned k = w->n - at < W ? w->n - at : W, all = (1u << k) - 1; float* out = w->out + at * 3;
        const unsigned char *p = w->pos + at * w->ps, *v = w->vel + at * w->vs; __declspec(align(32)) float tail[6][W], lp[3][W], lv[3][W];
        VF x, y, z, vx, vy, vz;
        if (k == W) { x = V_TAKE(p, w->ps); y = V_TAKE(p + 4, w->ps); z = V_TAKE(p + 8, w->ps); }
        else { for (unsigned i = 0; i < W; ++i) for (int a = 0; a < 3; ++a) { unsigned q = i < k ? i : 0; tail[a][i] = *(const float*)(p + q * w->ps + a * 4); tail[a + 3][i] = *(const float*)(v + q * w->vs + a * 4); } x = V_LOAD(tail[0]); y = V_LOAD(tail[1]); z = V_LOAD(tail[2]); }
        unsigned in = w->all ? all : FN(inside)(w->field, w->index, p, w->ps, x, y, z, all);
        for (unsigned i = 0; i < k; ++i) out[i * 3] = out[i * 3 + 1] = out[i * 3 + 2] = 0;
        if (!in) continue;
        for (unsigned m = in; m; m &= m - 1) ++total;
        if (w->kind == OTHER) {
            for (unsigned m = in; m; m &= m - 1) {
                unsigned long i; _BitScanForward(&i, m); float* f = out + i * 3; float torque[3] = { 0, 0, 0 };
                w->frame_fn(w->frame_this, NULL, f, torque, R, (const float*)(p + i * w->ps), (const float*)(v + i * w->vs), kernel);
                f[0] *= w->scale; f[1] *= w->scale; f[2] *= w->scale;
            }
            continue;
        }
        if (k == W) { vx = V_TAKE(v, w->vs); vy = V_TAKE(v + 4, w->vs); vz = V_TAKE(v + 8, w->vs); } else { vx = V_LOAD(tail[3]); vy = V_LOAD(tail[4]); vz = V_LOAD(tail[5]); }
        VF nx = nul, ny = nul, nz = nul;
        x = V_SUB(x, V_SET(T[0])); y = V_SUB(y, V_SET(T[1])); z = V_SUB(z, V_SET(T[2]));
        VF ux = SUM3(vx, r0, vz, r6, vy, r3), uy = SUM3(vz, r7, vy, r4, vx, r1), uz = SUM3(vz, r8, vy, r5, vx, r2);
        if (w->kind == CARTESIAN) {                                        // 11AEF0
            V_STORE(lp[0], SUM3(r0, x, r6, z, r3, y)); V_STORE(lp[1], SUM3(r1, x, r7, z, r4, y)); V_STORE(lp[2], SUM3(r2, x, r8, z, r5, y));
            V_STORE(lv[0], ux); V_STORE(lv[1], uy); V_STORE(lv[2], uz);
        } else {                                                           // 11AAC0: the first axis points away from the centre, the other two are zero
            VF lx = SUM3(r0, x, r3, y, r6, z), ly = SUM3(r4, y, r1, x, r7, z), lz = SUM3(r5, y, r2, x, r8, z), d2 = SUM3(lz, lz, ly, ly, lx, lx), far_ = V_GT(d2, V_SET(g_tiny));
            VF r = V_SQRT(d2), inv = V_DIV(V_SET(1.f), r);
            nx = V_AND(far_, V_MUL(lx, inv)); ny = V_AND(far_, V_MUL(ly, inv)); nz = V_AND(far_, V_MUL(lz, inv));
            V_STORE(lp[0], V_AND(far_, r)); V_STORE(lp[1], nul); V_STORE(lp[2], nul);
            VF rest = V_MUL(V_ADD(V_ADD(uz, ux), uy), nul);
            V_STORE(lv[0], SUM3(nz, uz, ny, uy, ux, nx)); V_STORE(lv[1], rest); V_STORE(lv[2], rest);
        }
        // The force itself comes from the game, one particle after the other in the original order: it may use random numbers.
        unsigned none = 0;
        for (unsigned m = in; m; m &= m - 1) {
            unsigned long i; _BitScanForward(&i, m); float torque[3] = { 0, 0, 0 }, a[3] = { lp[0][i], lp[1][i], lp[2][i] }, b[3] = { lv[0][i], lv[1][i], lv[2][i] };
            if (!force(kernel, NULL, out + i * 3, torque, a, b)) none |= 1u << i;
        }
        __declspec(align(32)) float g[3][W]; for (unsigned i = 0; i < W; ++i) for (int a = 0; a < 3; ++a) g[a][i] = i < k ? out[i * 3 + a] : 0;
        VF f0 = V_LOAD(g[0]), f1 = V_LOAD(g[1]), f2 = V_LOAD(g[2]), gx, gy, gz;
        if (w->kind == CARTESIAN) {
            gx = SUM3(f1, r1, f2, r2, f0, r0); gy = SUM3(f1, r4, f2, r5, f0, r3); gz = SUM3(f0, r6, f2, r8, f1, r7);
        } else {                                                           // 1D20: the frame times the matrix with only the first axis set
            VF oa = SUM3(r0, nul, nul, r1, r2, nul), ob = SUM3(r3, nul, r4, nul, r5, nul), oc = SUM3(r6, nul, r7, nul, r8, nul);
            gx = SUM3(f1, oa, f2, oa, f0, SUM3(nx, r0, ny, r1, nz, r2)); gy = SUM3(f0, SUM3(nx, r3, ny, r4, nz, r5), f1, ob, f2, ob); gz = SUM3(f0, SUM3(r6, nx, r7, ny, r8, nz), f1, oc, f2, oc);
        }
        V_STORE(g[0], V_MUL(gx, scale)); V_STORE(g[1], V_MUL(gy, scale)); V_STORE(g[2], V_MUL(gz, scale));
        for (unsigned m = in; m; m &= m - 1) {
            unsigned long i; _BitScanForward(&i, m); float* f = out + i * 3;
            if (none >> i & 1) f[0] = f[1] = f[2] = g_zero * w->scale; else { f[0] = g[0][i]; f[1] = g[1][i]; f[2] = g[2][i]; }
        }
    }
    return total;
}
#undef VF
#undef V_SET
#undef V_ADD
#undef V_SUB
#undef V_MUL
#undef V_DIV
#undef V_AND
#undef V_SQRT
#undef V_GT
#undef V_GE
#undef V_BITS
#undef V_LOAD
#undef V_STORE
#undef V_TAKE
#undef SUM3
