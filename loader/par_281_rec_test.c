// par_281_rec_test.c - checks the diagnostic recorder (par_281_rec.c) and replays a recording against a 2.8.1.57/58 PhysXCore.dll.  Not part of the loader.
//   par_281_rec_test.exe <PhysXCore.dll> selftest [calls]   drive the recorder with made-up calls far past its buffers, then replay what it wrote
//   par_281_rec_test.exe <PhysXCore.dll> replay <file.bin>  run every recorded call through the core again and compare all outputs bit for bit
#define PAR_281_REC
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <math.h>
#include "par_281_rec.c"
void logf_(const char* f, ...) { va_list a; va_start(a, f); vprintf(f, a); va_end(a); puts(""); }
static unsigned g_seed = 777;
static unsigned rnd(void) { g_seed ^= g_seed << 13; g_seed ^= g_seed >> 17; g_seed ^= g_seed << 5; return g_seed; }
static float rf(float a, float b) { return a + (b - a) * (float)(rnd() >> 8) / 16777216.0f; }

// replays: returns the number of records whose outputs differ
static unsigned replay(tri_fn fn, const unsigned char* p, size_t len, unsigned* count, unsigned* cws, unsigned* kinds)
{
    unsigned bad = 0; *count = 0; kinds[0] = kinds[1] = 0;
    if (len % REC_BYTES) { printf("file is not whole records (%zu bytes)\n", len); return 1; }
    for (size_t at = 0; at < len; at += REC_BYTES) {
        const unsigned char* o = p + at;
        if (*(const unsigned*)o != 0x32383252u) { printf("bad magic at %zu\n", at); return bad + 1; }
        unsigned short cw = *(const unsigned short*)(o + 4); unsigned kind = *(const unsigned short*)(o + 6) & 1;
        unsigned char self[0x40] = { 0 }; memcpy(self + 0x20, o + 16, 4);
        unsigned char q[P_BYTES]; memcpy(q, o + 20 + TRI_BYTES, P_BYTES);
        unsigned short old; __asm { fnstcw old }
        __asm { fldcw cw }
        fn(self, NULL, q, o + 20);
        __asm { fldcw old }
        // +0x4E and +0x6E: the helper core+0x24AED0 fills these two padding bytes of a contact slot from a stack word it never sets, so they hold
        // whatever was on the stack (different in the game and here); they are left out of the comparison
        { const unsigned char* w = o + 20 + TRI_BYTES + P_BYTES; for (int k = 0x4E; k <= 0x6E; k += 0x20) memcpy(q + k, w + k, 2); }
        if (memcmp(q, o + 20 + TRI_BYTES + P_BYTES, P_BYTES) && ++bad <= 5) {
            const unsigned char* b = o + 20 + TRI_BYTES, *w = b + P_BYTES;
            printf("record %u (kind %u): outputs differ:", *count, kind);
            for (int k = 0; k < P_BYTES; k += 4) if (memcmp(q + k, w + k, 4)) printf(" +%02X before %08X recorded %08X replay %08X;", k, *(const unsigned*)(b + k), *(const unsigned*)(w + k), *(const unsigned*)(q + k));
            puts("");
        }
        *cws |= 1u << ((cw >> 8) & 3);                                        // precision control bits seen
        ++kinds[kind]; ++*count;
    }
    return bad;
}

int main(int argc, char** argv)
{
    if (argc < 3) { puts("usage: par_281_rec_test <PhysXCore.dll> selftest [calls] | replay <file.bin>"); return 2; }
    HMODULE m = LoadLibraryExA(argv[1], NULL, DONT_RESOLVE_DLL_REFERENCES);
    if (!m) { printf("cannot load %s\n", argv[1]); return 2; }
    tri_fn fn = (tri_fn)((unsigned char*)m + RVA_FN);
    unsigned count, cws = 0, kinds[2], bad;
    if (!strcmp(argv[2], "replay") && argc > 3) {
        FILE* f = fopen(argv[3], "rb"); if (!f) { puts("no file"); return 2; }
        fseek(f, 0, SEEK_END); long len = ftell(f); fseek(f, 0, SEEK_SET);
        unsigned char* p = (unsigned char*)malloc(len); fread(p, 1, len, f); fclose(f);
        bad = replay(fn, p, (size_t)len, &count, &cws, kinds);
        printf("%u records replayed (%u wrote nothing, %u wrote), %u differ; precision control seen: %s%s%s%s\n", count, kinds[0], kinds[1], bad,
               cws & 1 ? "24-bit " : "", cws & 4 ? "53-bit " : "", cws & 8 ? "64-bit " : "", cws & 2 ? "reserved " : "");
        return bad ? 1 : 0;
    }
    // selftest: the recorder around the real function, made-up particles near made-up triangles, enough calls to fill both buffers
    for (int i = 0; i < 2; ++i) g_area[i].buf = (unsigned char*)VirtualAlloc(NULL, CAP, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    g_fn = fn;
    unsigned char self[0x40] = { 0 }; *(float*)(self + 0x20) = 0.1f;
    unsigned calls = argc > 3 ? (unsigned)atoi(argv[3]) : 2000000;
    for (unsigned i = 0; i < calls; ++i) {
        float tri[9]; for (int k = 0; k < 9; ++k) tri[k] = k < 3 ? rf(-2, 2) : rf(-1, 1);
        unsigned char q[P_BYTES] = { 0 }; float* v = (float*)(q + 0x70);
        float s = rf(0, 1), t = rf(0, 1 - s), h = rf(-0.3f, 0.3f);
        float nx = tri[4] * tri[8] - tri[5] * tri[7], ny = tri[5] * tri[6] - tri[3] * tri[8], nz = tri[3] * tri[7] - tri[4] * tri[6];
        float l = sqrtf(nx * nx + ny * ny + nz * nz) + 1e-9f; nx /= l; ny /= l; nz /= l;
        for (int k = 0; k < 3; ++k) v[3 + k] = tri[k] + s * tri[3 + k] + t * tri[6 + k] + h * (k == 0 ? nx : k == 1 ? ny : nz);
        for (int k = 0; k < 3; ++k) v[k] = v[3 + k] + rf(-0.2f, 0.2f);
        *(unsigned short*)q = (unsigned short)(rnd() & 3);
        hook(self, NULL, q, (const unsigned char*)tri);
    }
    printf("selftest: %u calls; areas used %ld / %ld (cap %u), kept %ld / %ld, dropped %ld / %ld\n", calls, g_area[0].used, g_area[1].used, CAP,
           g_area[0].kept, g_area[1].kept, g_area[0].dropped, g_area[1].dropped);
    for (int i = 0; i < 2; ++i) if ((unsigned)g_area[i].used > CAP + 64u * REC_BYTES) { puts("FAIL: a counter grew past the cap"); return 1; }
    par_281_rec_flush();
    char path[MAX_PATH]; DWORD pn = GetModuleFileNameA(NULL, path, MAX_PATH); char* slash = pn ? strrchr(path, '\\') : NULL;   // written next to the module
    if (!slash) { puts("FAIL: no module path"); return 1; }
    strcpy(slash + 1, "unhobblex_rec_24bc20.bin");
    FILE* f = fopen(path, "rb"); if (!f) { puts("FAIL: no file written"); return 1; }
    fseek(f, 0, SEEK_END); long len = ftell(f); fseek(f, 0, SEEK_SET);
    unsigned char* p = (unsigned char*)malloc(len); fread(p, 1, len, f); fclose(f);
    bad = replay(fn, p, (size_t)len, &count, &cws, kinds);
    printf("file %ld bytes, %u records replayed (%u / %u), %u differ\n", len, count, kinds[0], kinds[1], bad);
    return bad || count != (unsigned)(g_area[0].kept + g_area[1].kept) ? 1 : 0;
}
