// par_aa_profev.c - exact: PhysX's profiler events in the 2.8.1.33 core Arkham Asylum brings along (PhysX 9.09.0814, 4,543,768 bytes).
// The core marks the start and end of its work with two small functions (core+0x1B7970 event start, core+0x1B7A10 event end, thiscall,
// ret 8; 135 and 138 callers). Each one first asks NtQueryInformationThread(GetCurrentThread(), ThreadBasicInformation, ...) through a
// pointer in the profiler object, runs cpuid (the APIC id) and GetCurrentThreadId, and only then looks whether anybody listens: the
// callback at core+0x435958, zero unless a profiler was registered. On Windows the query is a cheap system call; under Wine/Proton it is a
// round trip to the wineserver, about 12 us. Arkham Asylum has about 35,000 event pairs per 5 s at 60 fps, mostly on its physics thread:
// some 2.7 ms per frame, and 3.5 ms of the 31 ms physics step in the second Scarecrow nightmare (stage timing, 2026-12-23).
//
// Without a callback the two functions write only their own stack, and the query, cpuid and GetCurrentThreadId change nothing. So each
// gets a stub: callback zero -> return at once (ret 8, the same stack as the original return); otherwise the original code runs unchanged.
// Nothing in the simulation changes either way. An empty par_noprofev.txt next to the loader (or PXPAR_NOPROFEV=1) leaves them alone.
#include <windows.h>
#include <stdio.h>
#include <string.h>

extern void logf_(const char* fmt, ...);

#define RVA_EV_START 0x1B7970
#define RVA_EV_END   0x1B7A10
#define RVA_EV_CB    0x435958

static int check(const unsigned char* base, unsigned rva, unsigned cb_test)
{
    static const unsigned char head[] = { 0x83, 0xEC, 0x24, 0x53, 0x56, 0x8B, 0xF1, 0x33, 0xDB, 0x39, 0x1E };   // sub esp,24h / push ebx / push esi / mov esi,ecx / xor ebx,ebx / cmp [esi],ebx
    const unsigned char* f = base + rva;
    const unsigned char* t = base + cb_test;                                    // cmp dword ptr [core+0x435958], 0
    return !memcmp(f, head, sizeof head) && t[0] == 0x83 && t[1] == 0x3D && *(const unsigned*)(t + 2) == (unsigned)(base + RVA_EV_CB) && t[6] == 0x00
        && f[0x91] == 0xC2 && f[0x92] == 0x08 && f[0x93] == 0x00;               // ret 8
}

void par_aa_profev_install(unsigned char* base, const char* dir)
{
    char p[MAX_PATH * 2], env[8] = { 0 };
    snprintf(p, sizeof p, "%spar_noprofev.txt", dir);
    if (GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES || (GetEnvironmentVariableA("PXPAR_NOPROFEV", env, sizeof env) > 0 && env[0] == '1')) {
        logf_("par/aaprofev: off (par_noprofev.txt): the profiler events ask the wineserver every time");
        return;
    }
    if (!check(base, RVA_EV_START, 0x1B79D7) || !check(base, RVA_EV_END, 0x1B7A77)) {
        logf_("par/aaprofev: code at core+0x1B7970 / core+0x1B7A10 does not match - profiler events unchanged");
        return;
    }
    unsigned char* mem = (unsigned char*)VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!mem) return;
    const unsigned rvas[2] = { RVA_EV_START, RVA_EV_END };
    unsigned char* stub[2];
    for (int k = 0; k < 2; ++k) {
        unsigned char* f = base + rvas[k];
        unsigned char* s = stub[k] = mem + 32 * k;
        s[0] = 0x83; s[1] = 0x3D; *(unsigned*)(s + 2) = (unsigned)(base + RVA_EV_CB); s[6] = 0x00;   // cmp dword ptr [callback], 0
        s[7] = 0x75; s[8] = 0x03;                                                                   // jne the original
        s[9] = 0xC2; s[10] = 0x08; s[11] = 0x00;                                                    // ret 8
        memcpy(s + 12, f, 5);                                                                       // sub esp,24h / push ebx / push esi
        s[17] = 0xE9; *(int*)(s + 18) = (int)((f + 5) - (s + 22));                                  // jmp back behind them
    }
    FlushInstructionCache(GetCurrentProcess(), mem, 64);
    for (int k = 0; k < 2; ++k) {
        unsigned char* f = base + rvas[k]; DWORD old;
        if (!VirtualProtect(f, 5, PAGE_EXECUTE_READWRITE, &old)) { logf_("par/aaprofev: could not patch the core"); return; }
        f[0] = 0xE9; *(int*)(f + 1) = (int)(stub[k] - (f + 5));
        VirtualProtect(f, 5, old, &old); FlushInstructionCache(GetCurrentProcess(), f, 5);
    }
    logf_("par/aaprofev: profiler events (core+0x1B7970 / core+0x1B7A10) return at once while no profiler callback is registered "
          "(callback now %s; exact: nothing in the simulation changes)", *(void**)(base + RVA_EV_CB) ? "set" : "not set");
}
