// par_aa_pairs_test.c - checks par_aa_pairs.c's hash against the plain scan of the game's loop (core+0x0C3F60 of Arkham Asylum's 2.8.1.33),
// with the game's own move after every pair found (the last pair to the index found, one pair less).
// Random buffers with repeated pairs, pairs the other way round and id 0, elements that find nothing; every element's index must be the same.
//   clang-cl --target=i686-pc-windows-msvc /O2 par_aa_pairs_test.c /Fe:par_aa_pairs_test.exe /link user32.lib advapi32.lib, run under Wine.
#include "par_aa_pairs.c"

ParCtl* g_ctl;
void logf_(const char* fmt, ...) { (void)fmt; }

static unsigned rnd_state = 12345;
static unsigned rnd(void) { rnd_state = rnd_state * 1103515245u + 12345u; return rnd_state >> 8; }

int main(void)
{
    static Pair buf[20000];
    unsigned long long elements = 0, found = 0, bad = 0;
    for (int round = 0; round < 3000; ++round) {
        unsigned m = (round % 10 == 0) ? rnd() % 4600 : rnd() % 300, ids = 1 + rnd() % (round % 3 == 0 ? 8 : 4000);
        for (unsigned i = 0; i < m; ++i) {
            unsigned a = rnd() % ids, b = rnd() % ids;
            if (rnd() % 5 == 0 && i) { buf[i] = buf[rnd() % i]; if (rnd() & 1) { unsigned x = buf[i].a; buf[i].a = buf[i].b; buf[i].b = x; } }   // repeats
            else { buf[i].a = a; buf[i].b = b; }
        }
        Tab* t = &t_tab; build(t, buf, m);
        if (m && !t->on) { printf("build failed at m=%u\n", m); return 1; }
        unsigned n = rnd() % (3 * m + 10);
        for (unsigned e = 0; e < n; ++e) {
            unsigned a, b;
            if (m && rnd() % 3) { const Pair* q = &buf[rnd() % m]; a = q->a; b = q->b; if (rnd() & 1) { unsigned x = a; a = b; b = x; } }
            else { a = rnd() % ids; b = rnd() % ids; }
            int ref = scan(buf, m, a, b), idx = -1;
            if (m) {
                unsigned lo = a < b ? a : b, hi = a < b ? b : a; int s = find_slot(t, lo, hi); idx = s < 0 ? -1 : t->head[s];
                if (idx >= 0) take(t, idx);
            }
            ++elements;
            if (idx != ref) { if (++bad < 5) printf("round %d element %u: hash %d, scan %d (m %u)\n", round, e, idx, ref, m); break; }
            if (ref >= 0) { buf[ref] = buf[m - 1]; --m; ++found; }               // the game's move
            if (m != t->m) { printf("count differs\n"); return 1; }
        }
    }
    printf("%llu elements, %llu found, %llu differ\n", elements, found, bad);
    return bad ? 1 : 0;
}
