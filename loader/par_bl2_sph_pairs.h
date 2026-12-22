// par_bl2_sph_pairs.h - the loops of par_bl2_sph_pairs.c, included twice: 8 lanes (AVX2) and 4 lanes (SSE2).
// W = lanes, FN(name) = the function name with its suffix, TGT = target attribute.

// Pairs of particle i of set I with particles j0..j1-1 of set J that are closer than the radius are appended to the work list, in order of j.
// first_x: the squared distance is (x*x + z*z) + y*y, otherwise (z*z + y*y) + x*x, as the original adds it up at this place.
static TGT __forceinline void FN(row)(Work* w, const float* pb, const Set* I, unsigned i, const Set* J, unsigned j0, unsigned j1, int first_x, int force)
{
    unsigned n = w->n; if (j0 >= j1) return;
#if W == 8
    const __m256 xi = _mm256_broadcast_ss(I->x + i), yi = _mm256_broadcast_ss(I->y + i), zi = _mm256_broadcast_ss(I->z + i), h2 = _mm256_broadcast_ss(pb + P_H2), s = _mm256_broadcast_ss(pb + P_SCALE);
    const __m256i step = _mm256_set1_epi32(8);
    __m256i vj = _mm256_add_epi32(_mm256_set1_epi32((int)j0), _mm256_setr_epi32(0, 1, 2, 3, 4, 5, 6, 7));
    for (unsigned j = j0; j < j1; j += 8, vj = _mm256_add_epi32(vj, step)) {
        __m256 dx = _mm256_sub_ps(xi, _mm256_loadu_ps(J->x + j)), dy = _mm256_sub_ps(yi, _mm256_loadu_ps(J->y + j)), dz = _mm256_sub_ps(zi, _mm256_loadu_ps(J->z + j));
        __m256 xx = _mm256_mul_ps(dx, dx), yy = _mm256_mul_ps(dy, dy), zz = _mm256_mul_ps(dz, dz);
        __m256 d2 = first_x ? _mm256_add_ps(_mm256_add_ps(xx, zz), yy) : _mm256_add_ps(_mm256_add_ps(zz, yy), xx);
        __m256 c = _mm256_cmp_ps(h2, d2, _CMP_GT_OQ);
        if (force) c = _mm256_andnot_ps(_mm256_cmp_ps(_mm256_mul_ps(s, d2), _mm256_setzero_ps(), _CMP_EQ_OQ), c);      // same place: no direction, the original skips the pair
        unsigned m = (unsigned)_mm256_movemask_ps(c); if (j1 - j < 8) m &= (1u << (j1 - j)) - 1;
        __m256i perm = _mm256_cvtepu8_epi32(_mm_loadl_epi64((const __m128i*)(g_pack + m)));                              // the hits to the front
        _mm256_storeu_ps(w->d2 + n, _mm256_permutevar8x32_ps(d2, perm)); _mm256_storeu_si256((__m256i*)(w->j + n), _mm256_permutevar8x32_epi32(vj, perm));
        n += g_bits[m];
    }
#else
    const __m128 xi = _mm_set1_ps(I->x[i]), yi = _mm_set1_ps(I->y[i]), zi = _mm_set1_ps(I->z[i]), h2 = _mm_set1_ps(pb[P_H2]), s = _mm_set1_ps(pb[P_SCALE]);
    for (unsigned j = j0; j < j1; j += 4) {
        __m128 dx = _mm_sub_ps(xi, _mm_loadu_ps(J->x + j)), dy = _mm_sub_ps(yi, _mm_loadu_ps(J->y + j)), dz = _mm_sub_ps(zi, _mm_loadu_ps(J->z + j));
        __m128 xx = _mm_mul_ps(dx, dx), yy = _mm_mul_ps(dy, dy), zz = _mm_mul_ps(dz, dz);
        __m128 d2 = first_x ? _mm_add_ps(_mm_add_ps(xx, zz), yy) : _mm_add_ps(_mm_add_ps(zz, yy), xx);
        __m128 c = _mm_cmpgt_ps(h2, d2);
        if (force) c = _mm_andnot_ps(_mm_cmpeq_ps(_mm_mul_ps(s, d2), _mm_setzero_ps()), c);
        unsigned m = (unsigned)_mm_movemask_ps(c); if (j1 - j < 4) m &= (1u << (j1 - j)) - 1;
        if (!m) continue;
        __declspec(align(16)) float t[4]; _mm_store_ps(t, d2);
        for (unsigned k = 0; k < 4; ++k) {                                 // each is written, the next one overwrites a miss
            w->d2[n] = t[k]; w->j[n] = j + k; n += m >> k & 1;
        }
    }
#endif
    w->n = n;
}

// density of each pair: ((c * t) * t) * t, t = a - scale * d2; written over d2
static TGT void FN(density)(Work* w, const float* pb)
{
#if W == 8
    const __m256 a = _mm256_set1_ps(pb[P_A]), c = _mm256_set1_ps(pb[P_B]), s = _mm256_set1_ps(pb[P_SCALE]);
    for (unsigned k = 0; k < w->n; k += 8) { __m256 t = _mm256_sub_ps(a, _mm256_mul_ps(s, _mm256_loadu_ps(w->d2 + k))); _mm256_storeu_ps(w->d2 + k, _mm256_mul_ps(_mm256_mul_ps(_mm256_mul_ps(c, t), t), t)); }
#else
    const __m128 a = _mm_set1_ps(pb[P_A]), c = _mm_set1_ps(pb[P_B]), s = _mm_set1_ps(pb[P_SCALE]);
    for (unsigned k = 0; k < w->n; k += 4) { __m128 t = _mm_sub_ps(a, _mm_mul_ps(s, _mm_loadu_ps(w->d2 + k))); _mm_storeu_ps(w->d2 + k, _mm_mul_ps(_mm_mul_ps(_mm_mul_ps(c, t), t), t)); }
#endif
}

// force of each pair, before it is divided by the density of the other particle; w->f gets x, y, z, 0 of each pair
static TGT void FN(force)(Work* w, const float* pb, const Set* I, const Set* J)
{
#if W == 8
#define V __m256
#define OP(x) _mm256_##x
#define PAIR(m, a, k) _mm256_insertf128_ps(_mm256_castps128_ps256(_mm_load_ps((m) + 4 * (a)[k])), _mm_load_ps((m) + 4 * (a)[(k) + 4]), 1)
#else
#define V __m128
#define OP(x) _mm_##x
#define PAIR(m, a, k) _mm_load_ps((m) + 4 * (a)[k])
#endif
    const V one = OP(set1_ps)(1.0f), p20 = OP(set1_ps)(pb[P_H]), p20x2 = OP(set1_ps)(pb[P_H] * 2.0f), p24 = OP(set1_ps)(pb[P_A]), p2c = OP(set1_ps)(pb[P_PRESS]), p30 = OP(set1_ps)(pb[P_VISC]), p3c = OP(set1_ps)(pb[P_MASS]), scale = OP(set1_ps)(pb[P_SCALE]);
    for (unsigned q = 0, k = 0; q < w->rows; ++q) { __m128i v = _mm_set1_epi32((int)w->row[q].i); unsigned e = w->row[q].end; for (; k < e; k += 4) _mm_storeu_si128((__m128i*)(w->i + k), v); k = e; }
    for (unsigned k = w->n; k & (W - 1); ++k) w->i[k] = w->j[k] = 0;       // unused lanes: any valid particle
    for (unsigned k = 0; k < w->n; k += W) {
        V r = OP(sqrt_ps)(OP(mul_ps)(scale, OP(loadu_ps)(w->d2 + k)));
        V a = OP(add_ps)(OP(sub_ps)(OP(mul_ps)(OP(div_ps)(one, r), p24), p20x2), r), visc = OP(mul_ps)(OP(sub_ps)(p20, r), p30);
        V i0 = PAIR(I->vp, w->i + k, 0), i1 = PAIR(I->vp, w->i + k, 1), i2 = PAIR(I->vp, w->i + k, 2), i3 = PAIR(I->vp, w->i + k, 3);
        V j0 = PAIR(J->vp, w->j + k, 0), j1 = PAIR(J->vp, w->j + k, 1), j2 = PAIR(J->vp, w->j + k, 2), j3 = PAIR(J->vp, w->j + k, 3);
        V ph = OP(shuffle_ps)(OP(unpackhi_ps)(OP(add_ps)(j0, i0), OP(add_ps)(j1, i1)), OP(unpackhi_ps)(OP(add_ps)(j2, i2), OP(add_ps)(j3, i3)), _MM_SHUFFLE(3, 2, 3, 2));      // the pressure sums
        V vx, vy, vz, dx, dy, dz;
#define COLUMNS(x, y, z, d0, d1, d2, d3) { V e0 = d0, e1 = d1, e2 = d2, e3 = d3, t0 = OP(unpacklo_ps)(e0, e1), t1 = OP(unpacklo_ps)(e2, e3); \
        z = OP(shuffle_ps)(OP(unpackhi_ps)(e0, e1), OP(unpackhi_ps)(e2, e3), _MM_SHUFFLE(1, 0, 1, 0)); x = OP(shuffle_ps)(t0, t1, _MM_SHUFFLE(1, 0, 1, 0)); y = OP(shuffle_ps)(t0, t1, _MM_SHUFFLE(3, 2, 3, 2)); }
        COLUMNS(vx, vy, vz, OP(sub_ps)(j0, i0), OP(sub_ps)(j1, i1), OP(sub_ps)(j2, i2), OP(sub_ps)(j3, i3))
#define APART(q) OP(sub_ps)(PAIR(I->pos, w->i + k, q), PAIR(J->pos, w->j + k, q))
        COLUMNS(dx, dy, dz, APART(0), APART(1), APART(2), APART(3))
#undef APART
#undef COLUMNS
        a = OP(mul_ps)(OP(mul_ps)(a, ph), p2c);
#define AXIS(v, d) OP(add_ps)(OP(mul_ps)(OP(mul_ps)(v, p3c), visc), OP(mul_ps)(OP(mul_ps)(d, a), p3c))
        V fx = AXIS(vx, dx), fy = AXIS(vy, dy), fz = AXIS(vz, dz), zero = OP(setzero_ps)();
#undef AXIS
        V a0 = OP(unpacklo_ps)(fx, fy), a1 = OP(unpackhi_ps)(fx, fy), b0 = OP(unpacklo_ps)(fz, zero), b1 = OP(unpackhi_ps)(fz, zero);
        V f0 = OP(shuffle_ps)(a0, b0, _MM_SHUFFLE(1, 0, 1, 0)), f1 = OP(shuffle_ps)(a0, b0, _MM_SHUFFLE(3, 2, 3, 2)), f2 = OP(shuffle_ps)(a1, b1, _MM_SHUFFLE(1, 0, 1, 0)), f3 = OP(shuffle_ps)(a1, b1, _MM_SHUFFLE(3, 2, 3, 2));
        float* f = w->f + 4 * k;
#if W == 8
        _mm256_storeu_ps(f, _mm256_permute2f128_ps(f0, f1, 0x20)); _mm256_storeu_ps(f + 8, _mm256_permute2f128_ps(f2, f3, 0x20));
        _mm256_storeu_ps(f + 16, _mm256_permute2f128_ps(f0, f1, 0x31)); _mm256_storeu_ps(f + 24, _mm256_permute2f128_ps(f2, f3, 0x31));
#else
        _mm_storeu_ps(f, f0); _mm_storeu_ps(f + 4, f1); _mm_storeu_ps(f + 8, f2); _mm_storeu_ps(f + 12, f3);
#endif
    }
#undef V
#undef OP
#undef PAIR
}

static TGT __forceinline void FN(calculate)(Work* w, const float* pb, const Set* I, const Set* J, int force) { if (w->n) { if (force) FN(force)(w, pb, I, J); else FN(density)(w, pb); } }

// Adds up the calculated pairs, one after the other, in the order of the list. both: the other particle gets its share too (pairs inside one cell).
static TGT void FN(add_up)(Work* w, const Set* I, const Set* J, int both, int force)
{
    if (!force) for (unsigned r = 0, k = 0; r < w->rows; ++r) {
        unsigned i = w->row[r].i, e = w->row[r].end; __m128 a = _mm_load_ss(I->acc + i);
        for (; k < e; ++k) { __m128 d = _mm_load_ss(w->d2 + k); a = _mm_add_ss(a, d); if (both) { float* q = J->acc + w->j[k]; _mm_store_ss(q, _mm_add_ss(_mm_load_ss(q), d)); } }
        _mm_store_ss(I->acc + i, a);
    }
    else for (unsigned r = 0, k = 0; r < w->rows; ++r) {
        unsigned i = w->row[r].i, e = w->row[r].end; __m128 a = _mm_load_ps(I->acc + 4 * i), ri = _mm_set1_ps(I->ir[i]);
        for (; k < e; ++k) {
            unsigned j = w->j[k]; __m128 f = _mm_loadu_ps(w->f + 4 * k);
            a = _mm_add_ps(a, _mm_mul_ps(f, _mm_set1_ps(J->ir[j])));
            if (both) { float* q = J->acc + 4 * j; _mm_store_ps(q, _mm_sub_ps(_mm_load_ps(q), _mm_mul_ps(f, ri))); }
        }
        _mm_store_ps(I->acc + 4 * i, a);
    }
    w->n = w->rows = 0;
}
static TGT void FN(finish)(Work* w, const float* pb, const Set* I, const Set* J, int both, int force) { FN(calculate)(w, pb, I, J, force); FN(add_up)(w, I, J, both, force); }

static TGT __forceinline int FN(note_row)(Work* w, unsigned i, unsigned limit)       // the pairs of particle i are complete; returns 1 when the list is full
{
    if (w->n == (w->rows ? w->row[w->rows - 1].end : 0)) return 0;
    w->row[w->rows].i = i; w->row[w->rows].end = w->n;
    return ++w->rows == ROWS || w->n >= limit;
}
static TGT __forceinline void FN(end_row)(Work* w, const float* pb, const Set* I, unsigned i, const Set* J, int both, int force) { if (FN(note_row)(w, i, BATCH)) FN(finish)(w, pb, I, J, both, force); }

// all pairs inside a small cell
static TGT __forceinline void FN(own_small)(Work* w, const float* pb, const Set* S, int force)
{
    for (unsigned i = 0; i + 1 < S->n; ++i) { FN(row)(w, pb, S, i, S, i + 1, S->n, 0, force); FN(end_row)(w, pb, S, i, S, 1, force); }
    FN(finish)(w, pb, S, S, 1, force);
}

// All pairs inside a dense cell. The original goes through the buckets in table order; for each: the pairs inside the bucket, then for each of 13 neighbour buckets all i, for each all j.
// Going through all neighbours for one i before the next i gives every particle its additions in the same order: i gets the neighbours in order, a neighbour's particle gets the i in order.
// Collects from particle `at` (in bucket *slot) to the end of bucket `end` - 1 or until the list is full; returns 1 if it was full, with the place to go on from.
static TGT __forceinline int FN(own_collect)(Work* w, const float* pb, const Set* S, const Grid* g, unsigned* slot, unsigned* at, unsigned end, unsigned limit, int force)
{
    for (unsigned s = *slot, i = *at; s < end; ++s, i = 0) {
        const Bucket* b = g->b + s; if (!b->count) continue;
        unsigned lo[13], hi[13], runs = neighbours(g, b, own_near, 13, lo, hi), last = b->start + b->count; if (!i) i = b->start;
        for (; i < last; ++i) {
            if (i + 1 < last) FN(row)(w, pb, S, i, S, i + 1, last, 1, force);
            for (unsigned k = 0; k < runs; ++k) FN(row)(w, pb, S, i, S, lo[k], hi[k], 0, force);
            if (FN(note_row)(w, i, limit)) { if (i + 1 < last) { *slot = s; *at = i + 1; } else { *slot = s + 1; *at = 0; } return 1; }
        }
    }
    return 0;
}
static TGT __forceinline void FN(own_rest)(Work* w, const float* pb, const Set* S, const Grid* g, unsigned slot, unsigned at, unsigned end, int force)
{
    while (FN(own_collect)(w, pb, S, g, &slot, &at, end, BATCH, force)) FN(finish)(w, pb, S, S, 1, force);
    FN(finish)(w, pb, S, S, 1, force);
}

// The same with help from other threads: each takes a few buckets at a time, collects the pairs and calculates them. Only the thread the cell belongs to adds them up, in the order of the buckets.
static TGT __forceinline void FN(own_piece)(Share* q, unsigned c, int force)
{
    Piece* r = q->ring + c % RING; r->slot = q->from[c]; r->at = 0;
    r->full = FN(own_collect)(&r->w, q->c->pb, &q->S, &q->g, &r->slot, &r->at, q->from[c + 1], PIECE_PAIRS, force);
    FN(calculate)(&r->w, q->c->pb, &q->S, &q->S, force); _ReadWriteBarrier(); r->done = (LONG)c + 1;
}
static TGT void FN(own_shared)(Share* q, Work* w, int force)
{
    for (unsigned a = 0; a < q->pieces; ) {
        Piece* r = q->ring + a % RING;
        if (r->done == (LONG)a + 1) {
            FN(add_up)(&r->w, &q->S, &q->S, 1, force);
            if (r->full) FN(own_rest)(w, q->c->pb, &q->S, &q->g, r->slot, r->at, q->from[a + 1], force);
            q->added = ++a; continue;
        }
        unsigned c; if (take_piece(q, &c)) FN(own_piece)(q, c, force); else _mm_pause();
    }
}

// The particles of one part of the cell with those of neighbouring parts; only the first get anything. The original does one neighbour after the other, here one i after the other: the same order for each i.
static TGT __forceinline void FN(list_few)(Work* w, const float* pb, const Set* I, const Set* J, const unsigned* lo, const unsigned* hi, unsigned runs, int first_x, int force)
{
    for (unsigned i = 0; i < I->n; ++i) { for (unsigned k = 0; k < runs; ++k) FN(row)(w, pb, I, i, J, lo[k], hi[k], first_x, force); FN(end_row)(w, pb, I, i, J, 0, force); }
}
static TGT __forceinline void FN(list_dense)(Work* w, const float* pb, const Set* I, const Bucket* b, unsigned buckets, const Set* J, const Near* e, int force)
{
    for (const Bucket* end = b + buckets; b < end; ++b) {
        if ((unsigned short)((b->xy & 0xFFFF) - e->x) > e->dx || (unsigned short)((b->xy >> 16) - e->y) > e->dy || (unsigned short)(b->z - e->z) > e->dz) continue;       // too far from all of them
        unsigned lo[27], hi[27], runs = neighbours(&e->g, b, all_near, 27, lo, hi);
        if (runs) for (unsigned i = b->start; i < b->start + b->count; ++i) {
            for (unsigned k = 0; k < runs; ++k) FN(row)(w, pb, I, i, J, e->sorted + lo[k], e->sorted + hi[k], 0, force);
            FN(end_row)(w, pb, I, i, J, 0, force);
        }
    }
}

// parts first..end-1 of the cell with the neighbouring cells
static TGT __forceinline void FN(lists)(Scratch* t, const Cell* c, unsigned first, unsigned end, int force)
{
    Work* w = &t->w; const float* pb = c->pb; Set S; Grid g = { t->own, c->size };
    near_reset(t);
    for (unsigned k = first; k < end; ++k) {
        unsigned n = c->A[k]; if (!n) continue;
        const unsigned* rec = c->table + 20 * k; unsigned char* p = c->p + c->A[27 + k] * 64; unsigned lo[19], hi[19], runs = 0, buckets = 0; int loaded = 0;
        for (unsigned q = 0; q < rec[0]; ++q) {
            unsigned e = rec[1 + q], m = c->B[e]; if (!m) continue;
            if (!c->dense || (n <= 100 && m <= 100)) {
                if (!loaded) { load_set(&S, t->own_mem, p, NULL, n, force); loaded = 1; }
                unsigned j0 = near_plain(t, c, e, force);
                if (runs && hi[runs - 1] == j0) hi[runs - 1] += m; else { lo[runs] = j0; hi[runs++] = j0 + m; }
                continue;
            }
            if (runs) { FN(list_few)(w, pb, &S, &t->near_set, lo, hi, runs, 0, force); runs = 0; }
            if (loaded < 2) {                                               // the order of the particles changes, so finish and bring back what was added so far
                if (loaded) { FN(finish)(w, pb, &S, &t->near_set, 0, force); store_set(&S, p, NULL, force); }
                build_grid(&g, p, n, t->order, t->place, 1); load_set(&S, t->own_mem, p, t->order, n, force); loaded = 2;
                for (unsigned s = 0; s < g.size; ++s) if (g.b[s].count) g.b[buckets++] = g.b[s];       // only the used ones are needed from here
            }
            FN(list_dense)(w, pb, &S, g.b, buckets, &t->near_set, near_sorted(t, c, e, force), force);
        }
        if (runs) FN(list_few)(w, pb, &S, &t->near_set, lo, hi, runs, !c->dense, force);
        if (loaded) { FN(finish)(w, pb, &S, &t->near_set, 0, force); store_set(&S, p, loaded == 2 ? t->order : NULL, force); }
    }
}

static TGT __forceinline void FN(cell_any)(Scratch* t, const Cell* c, int force)
{
    Work* w = &t->w; const float* pb = c->pb; Set S; Grid g = { t->own, c->size }; Share* q = c->dense ? share_begin(c) : NULL;
    if (c->count) {
        unsigned char* p = c->p + c->first * 64; const unsigned short* order = c->dense ? t->order : NULL;
        if (c->dense) build_grid(&g, p, c->count, t->order, t->place, 1);
        load_set(&S, t->own_mem, p, order, c->count, force);
        if (q && share_own(q, &S, &g, force)) FN(own_shared)(q, w, force); else if (c->dense) FN(own_rest)(w, pb, &S, &g, 0, 0, g.size, force); else FN(own_small)(w, pb, &S, force);
        store_set(&S, p, order, force);
    }
    if (c->near_count) {
        if (!q) FN(lists)(t, c, 0, 26, force);
        else { unsigned k; share_lists(q, force); while (take_list(q, &k)) { FN(lists)(t, c, k, k + 1, force); _InterlockedIncrement(&q->lists_done); } while (q->lists_done < 26) _mm_pause(); }
    }
    if (q) share_end(q);
}
static TGT void FN(cell)(Scratch* t, const Cell* c, int force) { if (force) FN(cell_any)(t, c, 1); else FN(cell_any)(t, c, 0); }
static TGT void FN(piece)(Share* q, unsigned c) { if (q->force) FN(own_piece)(q, c, 1); else FN(own_piece)(q, c, 0); }
static TGT void FN(list)(Scratch* t, const Cell* c, unsigned k, int force) { if (force) FN(lists)(t, c, k, k + 1, 1); else FN(lists)(t, c, k, k + 1, 0); }
#undef W
#undef FN
#undef TGT
