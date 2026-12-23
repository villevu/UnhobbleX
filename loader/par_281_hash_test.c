// par_281_hash_test.c - compares par_281_hash.c with the grid-cell hash of a 2.8.1.57 or 2.8.1.58 PhysXCore.dll (the core's own code), bit for bit, and
// times both.  Not part of the loader.  Build (Linux, as build.sh): clang-cl ... par_281_hash_test.c ; run: par_281_hash_test.exe <PhysXCore.dll> [millions of keys]
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include "par_281_hash.c"
static ParCtl g_c; ParCtl* g_ctl = &g_c;
void logf_(const char* f, ...) { va_list a; va_start(a, f); vprintf(f, a); va_end(a); puts(""); }
static unsigned g_seed = 12345;
static unsigned rnd(void) { g_seed ^= g_seed << 13; g_seed ^= g_seed >> 17; g_seed ^= g_seed << 5; return g_seed; }
static double ms(void) { LARGE_INTEGER t, f; QueryPerformanceCounter(&t); QueryPerformanceFrequency(&f); return t.QuadPart * 1e3 / f.QuadPart; }

// calls fn (core+0x2AD5C0 or the thunk) with its register convention: eax = &state, ecx = byte (upper bits garbage); returns eax, ecx, edx after
static void call_step(void* fn, unsigned* state, unsigned ecx_in, unsigned out[3])
{
    unsigned a, c, d;
    __asm {
        mov  eax, state
        mov  ecx, ecx_in
        mov  edx, 0x5A5A5A5A
        call fn
        mov  a, eax
        mov  c, ecx
        mov  d, edx
    }
    out[0] = a; out[1] = c; out[2] = d;
}
static int step_test(unsigned char* base)
{
    if (!par_281_step_check(base)) { puts("byte step: code check FAILED"); return 1; }
    g_281_step_orig = base + RVA_STEP;
    unsigned long long cases = 0, bad = 0;
    for (unsigned rep = 0; rep < 3; ++rep)
        for (unsigned s0 = 0; s0 < 65536; ++s0)
            for (unsigned b = 0; b < 256; ++b) {
                const unsigned hi = rep == 0 ? 0 : rnd() & 0xFFFF0000u, s = s0 | hi, ecx = b | (rep ? rnd() & 0xFFFFFF00u : 0);
                unsigned st1 = s, st2 = s, o1[3], o2[3];
                g_c.enabled = 0; call_step(base + RVA_STEP, &st1, ecx, o1);
                g_c.enabled = 1; call_step((void*)thunk_step, &st2, ecx, o2);
                ++cases;
                if (st1 != st2 || o1[1] != o2[1] || o1[2] != o2[2] || o1[0] != (unsigned)&st1 || o2[0] != (unsigned)&st2) {
                    if (bad++ < 8) printf("byte step differs: state %08X byte %02X -> %08X / %08X, ecx %08X / %08X, edx %08X / %08X, eax %08X / %08X (&state %08X / %08X)\n", s, b, st1, st2, o1[1], o2[1], o1[2], o2[2], o1[0], o2[0], (unsigned)&st1, (unsigned)&st2);
                }
            }
    {   // Off: the thunk must run the original
        unsigned st1 = 0x1234, st2 = 0x1234, o1[3], o2[3]; g_c.enabled = 0;
        call_step(base + RVA_STEP, &st1, 0x77, o1); call_step((void*)thunk_step, &st2, 0x77, o2);
        if (st1 != st2 || o1[1] != o2[1] || o1[2] != o2[2]) { ++bad; puts("byte step: Off path differs"); }
    }
    // timing: eight steps (one 32-bit word), as the hash does
    const unsigned N = 4000000; volatile unsigned sink = 0; unsigned o[3];
    double t0 = ms(); for (unsigned i = 0; i < N; ++i) { unsigned st = 0; for (int k = 0; k < 8; ++k) call_step(base + RVA_STEP, &st, i >> ((k & 3) * 8), o); sink += st; }
    g_c.enabled = 1;
    double t1 = ms(); for (unsigned i = 0; i < N; ++i) { unsigned st = 0; for (int k = 0; k < 8; ++k) call_step((void*)thunk_step, &st, i >> ((k & 3) * 8), o); sink += st; }
    double t2 = ms();
    printf("byte step: %llu cases (every 16-bit state x every byte, three times, with random upper bits): %llu differ (must be 0); "
           "per step: core %.1f ns, table %.1f ns\n", cases, bad, (t1 - t0) * 1e6 / (N * 8.0), (t2 - t1) * 1e6 / (N * 8.0));
    return bad != 0;
}

int main(int argc, char** argv)
{
    if (argc < 2) { puts("usage: par_281_hash_test <PhysXCore.dll> [millions of keys]"); return 2; }
    unsigned n = (argc > 2 ? (unsigned)atoi(argv[2]) : 20) * 1000000u;
    HMODULE m = LoadLibraryExA(argv[1], NULL, DONT_RESOLVE_DLL_REFERENCES);     // the hash needs no imports and no DllMain
    if (!m) { printf("cannot load %s (%lu)\n", argv[1], GetLastError()); return 2; }
    unsigned char* base = (unsigned char*)m;
    if (!par_281_hash_check(base)) { puts("code check FAILED: not the 2.8.1.57/58 hash"); return 1; }
    puts("code check passed (both functions, polynomial, both call sites)");
    build_table();
    if (step_test(base)) return 1;
    hash_fn orig = (hash_fn)(base + RVA_HASH);
    unsigned bad = 0, i;
    // 1: what the core hashes - three 16-bit cell coordinates, x | y << 16 and z, small and negative ones included; 2: any 32-bit words
    for (i = 0; i < n; ++i) {
        unsigned a, b;
        if (i & 1) { a = rnd(); b = rnd(); }
        else { int s = 1 + (int)(rnd() % 12); short x = (short)((int)(rnd() % 4096) - 2048 >> (s % 4)), y = (short)((int)(rnd() % 4096) - 2048), z = (short)((int)(rnd() % 4096) - 2048);
               a = (unsigned short)x | (unsigned)(unsigned short)y << 16; b = (unsigned short)z; if (i % 7 == 0) b |= rnd() & 0xFFFF0000u; }
        if (i < 256 * 256) { a = i; b = i * 2654435761u; }                      // every low 16-bit pattern once
        unsigned r0 = orig(a, b) & 0xFFFF, r1 = par_281_cell_hash_table(a, b);
        if (r0 != r1 && ++bad <= 10) printf("MISMATCH a=%08X b=%08X core %04X table %04X\n", a, b, r0, r1);
    }
    printf("%u keys compared, %u mismatches\n", n, bad);
    // timing: the same keys through both
    volatile unsigned sink = 0; unsigned k = 4000000; double t0 = ms();
    for (i = 0; i < k; ++i) sink += orig(i * 2654435761u, i);
    double t1 = ms();
    for (i = 0; i < k; ++i) sink += par_281_cell_hash_table(i * 2654435761u, i);
    double t2 = ms();
    printf("per key: core %.1f ns, table %.1f ns (%.1fx)\n", (t1 - t0) * 1e6 / k, (t2 - t1) * 1e6 / k, (t1 - t0) / (t2 - t1));
    return bad ? 1 : 0;
}
