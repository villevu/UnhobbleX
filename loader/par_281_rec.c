// par_281_rec.c - DIAGNOSTIC ONLY, not in the normal build (compiled only with /DPAR_281_REC): records a sample of the calls to the 2.8.1.57/58 core's
// particle-against-triangle test (core+0x24BC20) with everything it reads and writes, and the x87 / SSE modes of the threads that call it, so that
// loader/par_281_rec_test.c can replay them against the core's own code and against a rewrite.
//
// core+0x24BC20: __thiscall(this, P* p, const float tri[9]), ret 8, called once per candidate triangle from core+0x24C372 (the loop at core+0x24C350).
// Reads this+0x20 (the particle radius, a float), tri (vertex, two edges), p+0x00 (flags) and p+0x70..0x87 (old and new position) and four
// constants of its own; on a contact its helpers (core+0x24A000, +0x24A070, +0x24AED0) write into p: everything stays inside p's 0xB8 bytes (a local
// of core+0x24B530, at its ebp-0xB8).
//
// File next to the loader: unhobblex_rec_24bc20.bin, records { u32 'R282', u16 fpu cw, u16 kind (0 nothing written, 1 written), u32 mxcsr,
// f32 this20, u8 tri[0x24], u8 before[0xB8], u8 after[0xB8] }. Every 8192nd call that writes nothing and every 8th that writes, up to 24 MiB each;
// written when the game ends. Counters are per thread (a shared counter bumped by every helper thread on every call slows the game down).
// To build it: add par_281_rec.c to SRC in build.sh (or the cl line of build.bat) and /DPAR_281_REC to the compiler switches; par.c then installs
// it after par_281_conv.c and writes the file from par_report. The recording costs the game some speed; it is for test runs only.
#ifdef PAR_281_REC
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <emmintrin.h>

extern void logf_(const char* fmt, ...);

#define RVA_FN    0x24BC20
#define RVA_SITE  0x24C372
#define P_BYTES   0xB8
#define TRI_BYTES 0x24
#define REC_BYTES (20 + TRI_BYTES + 2 * P_BYTES)
#define CAP       (24u << 20)

typedef void (__fastcall *tri_fn)(void* self, void* edx, unsigned char* p, const unsigned char* tri);
static tri_fn g_fn;
typedef struct Area { unsigned char* buf; volatile LONG used, kept, dropped; } Area;
static Area g_area[2];
typedef struct Count { unsigned calls, writes, pad[14]; } Count;          // one cache line per thread
static Count g_count[64]; static volatile LONG g_threads;
static __declspec(thread) Count* t_count;
static volatile LONG g_cw_seen[4];

static void keep(int kind, unsigned short cw, unsigned csr, const void* self, const unsigned char* tri, const unsigned char* before, const unsigned char* after)
{
    Area* a = &g_area[kind];
    if (a->used >= (LONG)CAP) { _InterlockedIncrement(&a->dropped); return; }
    LONG at = _InterlockedExchangeAdd(&a->used, REC_BYTES);
    // used stops growing once full (above), so it cannot wrap
    if ((unsigned)at >= CAP || REC_BYTES > CAP - (unsigned)at) { _InterlockedIncrement(&a->dropped); return; }
    unsigned char* o = a->buf + at;
    *(unsigned short*)(o + 4) = cw; *(unsigned short*)(o + 6) = (unsigned short)kind; *(unsigned*)(o + 8) = csr; *(unsigned*)(o + 12) = 0;
    memcpy(o + 16, (const unsigned char*)self + 0x20, 4);
    memcpy(o + 20, tri, TRI_BYTES);
    memcpy(o + 20 + TRI_BYTES, before, P_BYTES);
    memcpy(o + 20 + TRI_BYTES + P_BYTES, after, P_BYTES);
    *(volatile unsigned*)o = 0x32383252u;                                     // last: marks the record complete
    _InterlockedIncrement(&a->kept);
}

static void __fastcall hook(void* self, void* edx, unsigned char* p, const unsigned char* tri)
{
    Count* c = t_count;
    if (!c) { LONG i = _InterlockedIncrement(&g_threads) - 1; c = t_count = &g_count[i < 64 ? i : 63]; }
    unsigned char before[P_BYTES]; memcpy(before, p, P_BYTES);
    g_fn(self, edx, p, tri);
    int wrote = memcmp(before, p, P_BYTES) != 0;
    unsigned k = ++c->calls; if (wrote) ++c->writes;
    if (wrote ? (c->writes & 7) == 0 : (k & 8191) == 0) {
        unsigned short cw; __asm { fnstcw cw }
        unsigned csr = _mm_getcsr();
        for (int i = 0; i < 4; ++i) { LONG v = g_cw_seen[i]; if (v == (LONG)(cw | 0x10000)) break; if (!v && _InterlockedCompareExchange(&g_cw_seen[i], cw | 0x10000, 0) == 0) break; }
        keep(wrote, cw, csr, self, tri, before, p);
    }
}

static int site_is(const unsigned char* base, unsigned site, unsigned target)
{
    return base[site] == 0xE8 && site + 5 + *(const int*)(base + site + 1) == target;
}
static void retarget(unsigned char* base, unsigned site, void* to)
{
    DWORD old; unsigned char* p = base + site;
    VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &old);
    *(int*)(p + 1) = (int)((unsigned char*)to - (p + 5));
    VirtualProtect(p, 5, old, &old); FlushInstructionCache(GetCurrentProcess(), p, 5);
}

void par_281_rec_install(unsigned char* base)
{
    if (!site_is(base, RVA_SITE, RVA_FN)) { logf_("par/281rec: call site not found - not recording"); return; }
    for (int i = 0; i < 2; ++i) {
        g_area[i].buf = (unsigned char*)VirtualAlloc(NULL, CAP, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!g_area[i].buf) { logf_("par/281rec: no memory - not recording"); return; }
    }
    g_fn = (tri_fn)(base + RVA_FN);
    retarget(base, RVA_SITE, (void*)hook);
    logf_("par/281rec: DIAGNOSTIC build - recording calls of core+0x%X (particle vs triangle) into unhobblex_rec_24bc20.bin", RVA_FN);
}

void par_281_rec_flush(void)
{
    if (!g_fn) return;
    char path[MAX_PATH]; HMODULE self;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)&par_281_rec_flush, &self);
    DWORD n = GetModuleFileNameA(self, path, MAX_PATH); char* s = n ? strrchr(path, '\\') : NULL;
    if (!s) return;
    strcpy(s + 1, "unhobblex_rec_24bc20.bin");
    FILE* f = fopen(path, "wb"); unsigned bytes = 0;
    for (int i = 0; i < 2; ++i) {
        unsigned used = (unsigned)g_area[i].used; if (used > CAP) used = CAP;
        for (unsigned at = 0; at + REC_BYTES <= used; at += REC_BYTES)      // only complete records
            if (*(unsigned*)(g_area[i].buf + at) == 0x32383252u && f) { fwrite(g_area[i].buf + at, 1, REC_BYTES, f); bytes += REC_BYTES; }
    }
    if (f) fclose(f);
    unsigned long long calls = 0, writes = 0; LONG nt = g_threads; if (nt > 64) nt = 64;
    for (LONG i = 0; i < nt; ++i) { calls += g_count[i].calls; writes += g_count[i].writes; }
    logf_("par/281rec: %llu calls on %ld threads, %llu wrote into the particle; kept %ld + %ld (dropped %ld + %ld), %u bytes; x87 control words seen: %04X %04X %04X %04X",
          calls, nt, writes, g_area[0].kept, g_area[1].kept, g_area[0].dropped, g_area[1].dropped, bytes,
          g_cw_seen[0] & 0xFFFF, g_cw_seen[1] & 0xFFFF, g_cw_seen[2] & 0xFFFF, g_cw_seen[3] & 0xFFFF);
}
#endif
