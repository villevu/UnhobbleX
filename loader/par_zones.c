// par_zones.c - the profiler zone markers of PhysX 2.8.1 (PhysXCore.dll) and APEX (APEX_release.dll), returned from early when no profiler listens.
//
// Both modules mark the start and end of their internal steps with a pair of small functions (thiscall, 2 stack arguments, ret 8). Before they look at
// the global that says whether a profiler is attached, each call asks the kernel for the thread's information (NtQueryInformationThread through a
// pointer the module keeps), runs cpuid for the processor's APIC id and calls GetCurrentThreadId; with no profiler the results are thrown away and the
// function returns. In Darkest of Days these calls were about 9% of all busy samples of the game (2026-12-21): a system call and a cpuid, which a
// hypervisor (VBS) traps, thousands of times per frame on the physics and APEX threads.
//
// The patched entry checks the same global first. While it is 0 the function returns at once with eax = the current thread id, which is what the original
// returns on that path (it leaves GetCurrentThreadId's result in eax); ebx / esi / the stack are as the original leaves them, and nothing else is
// written. When a profiler is attached the original runs unchanged. The functions are found by their whole byte pattern (absolute addresses and the
// begin / end argument masked), so any other build is left alone.
#include <windows.h>
#include <string.h>
#include <stddef.h>
#include "par_ctl.h"

extern void logf_(const char* fmt, ...);

typedef struct ZoneForm { const char* name; const unsigned char* pat; const unsigned char* mask; unsigned len; unsigned steal; unsigned flag_at; } ZoneForm;

// PhysXCore.dll 2.8.1.58 (frame pointer): 0x1B0820 (begin) and 0x1B08B0 (end)
static const unsigned char p_core[] = {
    0x55,0x8B,0xEC,0x83,0xEC,0x24,0x53,0x56,0x8B,0xF1,0x33,0xDB,0xC7,0x45,0xFC,0x00,0x00,0x00,0x00,0x39,0x1E,0x74,0x1D,0x8D,0x45,0xF8,0x50,0x6A,0x1C,
    0x8D,0x4D,0xDC,0x51,0x53,0xFF,0x15,0,0,0,0,0x8B,0x16,0x50,0xFF,0xD2,0x85,0xC0,0x75,0x03,0x8B,0x5D,0xF0,0x88,0x5D,0xFC,0xC7,0x45,0xF8,0x00,0x00,
    0x00,0x00,0xB8,0x01,0x00,0x00,0x00,0x0F,0xA2,0x89,0x5D,0xF8,0x8B,0x45,0xF8,0x66,0x8B,0x4D,0x0C,0xC1,0xE8,0x18,0x88,0x45,0xFD,0x66,0x89,0x4D,0xFE,
    0xFF,0x15,0,0,0,0,0x83,0x3D,0,0,0,0,0x00,0x5E,0x5B,0x74,0x1B,0x8B,0x55,0xFC,0x8B,0x0D,0,0,0,0,0x6A,0,0x52,0x50,0x8B,0x45,0x08,0x50,0x51,0xFF,0x15,
    0,0,0,0,0x83,0xC4,0x14,0x8B,0xE5,0x5D,0xC2,0x08,0x00 };
// APEX_release.dll of Darkest of Days (no frame pointer): 0x71F0 (begin) and 0x7290 (end)
static const unsigned char p_apex[] = {
    0x83,0xEC,0x24,0x53,0x56,0x8B,0xF1,0x33,0xDB,0x39,0x5E,0x04,0xC7,0x44,0x24,0x08,0x00,0x00,0x00,0x00,0x74,0x21,0x8D,0x44,0x24,0x0C,0x50,0x6A,0x1C,
    0x8D,0x4C,0x24,0x18,0x51,0x53,0xFF,0x15,0,0,0,0,0x8B,0x56,0x04,0x50,0xFF,0xD2,0x85,0xC0,0x75,0x04,0x8B,0x5C,0x24,0x24,0x88,0x5C,0x24,0x08,0xC7,
    0x44,0x24,0x0C,0x00,0x00,0x00,0x00,0xB8,0x01,0x00,0x00,0x00,0x0F,0xA2,0x89,0x5C,0x24,0x0C,0x8B,0x44,0x24,0x0C,0x66,0x8B,0x4C,0x24,0x34,0xC1,0xE8,
    0x18,0x88,0x44,0x24,0x09,0x66,0x89,0x4C,0x24,0x0A,0xFF,0x15,0,0,0,0,0x83,0x3D,0,0,0,0,0x00,0x74,0x1A,0x8B,0x54,0x24,0x08,0x8B,0x4E,0x0C,0x6A,0,
    0x52,0x50,0x8B,0x44,0x24,0x3C,0x50,0x51,0xFF,0x15,0,0,0,0,0x83,0xC4,0x14,0x5E,0x5B,0x83,0xC4,0x24,0xC2,0x08,0x00 };
static unsigned char m_core[sizeof(p_core)], m_apex[sizeof(p_apex)];

// mask: every byte compared except the 4-byte absolute addresses (and the zone kind pushed before the callback)
static void make_mask(const unsigned char* p, unsigned char* m, unsigned len, const unsigned* wild, unsigned nw)
{
    memset(m, 1, len);
    for (unsigned i = 0; i < nw; ++i) memset(m + wild[i], 0, p[wild[i] - 1] == 0x6A ? 1 : 4);
}
static int match(const unsigned char* c, const ZoneForm* f)
{
    for (unsigned i = 0; i < f->len; ++i) if (f->mask[i] && c[i] != f->pat[i]) return 0;
    return 1;
}

// stub: mov edx,[g_ctl] / cmp [edx+enabled],0 / je original / cmp dword ptr [flag],0 / jne original / mov eax,fs:[24h] / ret 8 / original: <stolen> /
// jmp fn+steal. With the hook switched off (Original PhysX in the panel) the original runs. edx is free at the entry of these thiscall functions.
static int patch(unsigned char* fn, const ZoneForm* f)
{
    unsigned char* s = (unsigned char*)VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!s) return 0;
    unsigned char* q = s;
    *q++ = 0x8B; *q++ = 0x15; *(ParCtl***)q = &g_ctl; q += 4;                               // mov edx,[g_ctl]
    *q++ = 0x83; *q++ = 0x7A; *q++ = (unsigned char)offsetof(ParCtl, enabled); *q++ = 0x00;  // cmp dword ptr [edx+enabled],0
    *q++ = 0x74; *q++ = 0x12;                                                               // je the original
    *q++ = 0x83; *q++ = 0x3D; memcpy(q, fn + f->flag_at + 2, 4); q += 4; *q++ = 0x00;     // cmp dword ptr [flag],0 (the module's own operand)
    *q++ = 0x75; *q++ = 0x09;                                                               // jne the original
    *q++ = 0x64; *q++ = 0xA1; *q++ = 0x24; *q++ = 0; *q++ = 0; *q++ = 0;                     // mov eax,fs:[24h] = GetCurrentThreadId()
    *q++ = 0xC2; *q++ = 0x08; *q++ = 0x00;                                                  // ret 8
    memcpy(q, fn, f->steal); q += f->steal;
    *q = 0xE9; *(int*)(q + 1) = (int)((fn + f->steal) - (q + 5)); q += 5;
    FlushInstructionCache(GetCurrentProcess(), s, (SIZE_T)(q - s));
    DWORD old;
    if (!VirtualProtect(fn, f->steal, PAGE_EXECUTE_READWRITE, &old)) { VirtualFree(s, 0, MEM_RELEASE); return 0; }
    unsigned char b[8]; b[0] = 0xE9; *(int*)(b + 1) = (int)(s - (fn + 5)); for (unsigned i = 5; i < f->steal; ++i) b[i] = 0x90;
    memcpy(fn, b, f->steal);
    VirtualProtect(fn, f->steal, old, &old); FlushInstructionCache(GetCurrentProcess(), fn, f->steal);
    return 1;
}

// Patch every zone function of `mod` that matches one of the forms; returns how many.
int par_zones_install(HMODULE mod, const char* what)
{
    static int init;
    static ZoneForm forms[2];
    if (!init) {
        static const unsigned wc[] = { 36, 91, 97, 111, 116, 126 }, wa[] = { 37, 101, 107, 122, 133 };   // operand offsets (tools: capstone over both builds)
        make_mask(p_core, m_core, sizeof(p_core), wc, sizeof(wc) / sizeof(wc[0]));
        make_mask(p_apex, m_apex, sizeof(p_apex), wa, sizeof(wa) / sizeof(wa[0]));
        forms[0] = (ZoneForm){ "frame pointer", p_core, m_core, sizeof(p_core), 6, 95 };   // steal: push ebp / mov ebp,esp / sub esp,24h; flag: cmp at +95
        forms[1] = (ZoneForm){ "esp frame", p_apex, m_apex, sizeof(p_apex), 5, 105 };     // steal: sub esp,24h / push ebx / push esi; flag: cmp at +105
        init = 1;
    }
    if (!mod) return 0;
    unsigned char* base = (unsigned char*)mod; int n = 0;
    const IMAGE_NT_HEADERS* nt = (const IMAGE_NT_HEADERS*)(base + ((const IMAGE_DOS_HEADER*)base)->e_lfanew);
    const IMAGE_SECTION_HEADER* sh = IMAGE_FIRST_SECTION(nt);
    for (unsigned k = 0; k < nt->FileHeader.NumberOfSections; ++k, ++sh) {
        if (!(sh->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        unsigned char* c = base + sh->VirtualAddress; unsigned size = sh->Misc.VirtualSize;
        for (unsigned o = 0; o + 0x40 < size; ++o) {
            if (c[o + 0] != 0x55 && c[o + 0] != 0x83) continue;
            for (int f = 0; f < 2; ++f)
                if (o + forms[f].len <= size && match(c + o, &forms[f])) { n += patch(c + o, &forms[f]); o += forms[f].len - 1; break; }
        }
    }
    logf_("par/zones: %s: %d profiler zone markers return early while no profiler is attached", what, n);
    return n;
}
