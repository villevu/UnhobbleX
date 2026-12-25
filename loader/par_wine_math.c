// par_wine_math.c - fast exact square root and floor for the game and APEX under Wine (Darkest of Days).
//
// Under Wine the game's and APEX's msvcr80.dll is Wine's builtin one. Its _CIsqrt (the compiler's x87 entry point: argument and result in st0) stores
// the whole x87 register stack to memory one register at a time (fxam / fwait), calls a C sqrt that validates its argument in another function,
// which calls an x87 sqrt that reads and may set the control word around one fsqrt, and then loads the stack back. In Darkest of Days' benchmark
// that was about 18% of APEX's particle thread and 5% of the game's main thread, both links of the chain of threads a frame waits for. Microsoft's
// own msvcr80 does it with one fsqrt. floor is Wine's C code (another 3% of the APEX thread).
//
// Both are redirected, in the import tables of the game's exe and of its own DLLs (not the system's), to:
//   _CIsqrt: when the x87 control word is 53-bit precision, round to nearest, exceptions masked (the game's threads) and the argument, rounded to a
//            double as Wine rounds it, is positive, normal and finite: fsqrt of that double. Wine's path for such an argument computes exactly that
//            (its x87 sqrt forces round to nearest and keeps the precision; the result is stored as a double, which under 53-bit precision changes
//            nothing). Anything else - zero, negative, denormal, infinite, NaN, another control word - goes to Wine's own function. The other x87
//            registers stay as they are (as with Microsoft's msvcr80); Wine stores them as doubles and back, which changes none that fit a double.
//   floor:   for a finite argument, SSE4.1 roundsd toward minus infinity (floor is exact, so any correct implementation gives the same bits); infinite
//            and NaN go to Wine's function. Only on CPUs with SSE4.1.
// Only when the process runs under Wine and the imported functions are those of a Wine builtin msvcr80.dll. APEX loads its modules when a level
// starts, after the loader, so a thread rescans the loaded modules every second (only when their number changed) for the first ten minutes, then
// every ten seconds. Replacing an import entry is one aligned 4-byte write: a thread calling through it gets the old or the new function, both right.
// Off (F5) runs Wine's own functions, like everything else here; par_nowinemath.txt next to the loader leaves both alone.
#include <windows.h>
#include <string.h>
#include <stdio.h>
#include <intrin.h>
#ifndef PAR_WINE_MATH_TEST
#include "par_ctl.h"
extern void logf_(const char* fmt, ...);
#endif

void* g_wm_sqrt_orig;
void* g_wm_floor_orig;
static volatile int g_wm_always_on = 1;
volatile int* g_wm_on = &g_wm_always_on;      // the loader's on/off switch (g_ctl->enabled)

__declspec(naked) void wm_cisqrt(void)
{
    __asm {
        mov   eax, g_wm_on
        cmp   dword ptr [eax], 0
        je    off
        sub   esp, 8
        fnstcw word ptr [esp]
        movzx eax, word ptr [esp]
        and   eax, 0F3Fh
        cmp   eax, 023Fh                  ; 53-bit precision, round to nearest, all exceptions masked
        jne   slow
        fst   qword ptr [esp]             ; the argument as a double (as Wine stores it)
        mov   eax, dword ptr [esp + 4]
        sub   eax, 00100000h
        cmp   eax, 7FE00000h              ; high word in [00100000h, 7FEFFFFFh]: positive, normal, finite
        jae   slow
        fstp  st(0)
        fld   qword ptr [esp]
        fsqrt
        add   esp, 8
        ret
    slow:
        add   esp, 8
    off:
        jmp   dword ptr [g_wm_sqrt_orig]
    }
}

__declspec(naked) void wm_floor(void)
{
    __asm {
        mov   eax, g_wm_on
        cmp   dword ptr [eax], 0
        je    slow
        mov   eax, dword ptr [esp + 8]
        and   eax, 7FF00000h
        cmp   eax, 7FF00000h              ; infinite or NaN
        je    slow
        movsd xmm0, qword ptr [esp + 4]
        roundsd xmm0, xmm0, 9             ; toward minus infinity, no precision exception
        sub   esp, 8
        movsd qword ptr [esp], xmm0
        fld   qword ptr [esp]
        add   esp, 8
        ret
    slow:
        jmp   dword ptr [g_wm_floor_orig]
    }
}

static int wm_sse41(void) { int r[4]; __cpuid(r, 1); return (r[2] >> 19) & 1; }

// the import entries of module m that hold `from` -> `to`; returns how many
static int wm_patch(HMODULE m, void* from, void* to)
{
    unsigned char* b = (unsigned char*)m; int n = 0;
    IMAGE_DOS_HEADER* dh = (IMAGE_DOS_HEADER*)b; if (dh->e_magic != IMAGE_DOS_SIGNATURE) return 0;
    IMAGE_NT_HEADERS* nh = (IMAGE_NT_HEADERS*)(b + dh->e_lfanew);
    IMAGE_DATA_DIRECTORY* dd = &nh->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT]; if (!dd->VirtualAddress) return 0;
    for (IMAGE_IMPORT_DESCRIPTOR* d = (IMAGE_IMPORT_DESCRIPTOR*)(b + dd->VirtualAddress); d->Name; ++d)
        for (IMAGE_THUNK_DATA* t = (IMAGE_THUNK_DATA*)(b + d->FirstThunk); t->u1.Function; ++t) {
            if ((void*)t->u1.Function != from) continue;
            DWORD old; VirtualProtect(&t->u1.Function, 4, PAGE_READWRITE, &old);
            InterlockedExchange((volatile LONG*)&t->u1.Function, (LONG)(size_t)to);
            VirtualProtect(&t->u1.Function, 4, old, &old);
            ++n;
        }
    return n;
}

#ifndef PAR_WINE_MATH_TEST
static int g_wm_floor_on;
typedef BOOL (WINAPI *wm_enum_fn)(HANDLE, HMODULE*, DWORD, LPDWORD);
static wm_enum_fn g_wm_enum;
static int wm_scan(void)                     // every module but the system's and this loader; returns import entries replaced
{
    extern IMAGE_DOS_HEADER __ImageBase;
    static HMODULE mods[1024]; DWORD need = 0; int total = 0;
    if (!g_wm_enum(GetCurrentProcess(), mods, sizeof mods, &need)) return 0;
    char sys[MAX_PATH]; GetSystemWindowsDirectoryA(sys, MAX_PATH); size_t sl = strlen(sys);
    for (DWORD i = 0; i < need / sizeof(HMODULE) && i < 1024; ++i) {
        char p[MAX_PATH]; if (!GetModuleFileNameA(mods[i], p, MAX_PATH)) continue;
        if (mods[i] == (HMODULE)&__ImageBase || !_strnicmp(p, sys, sl)) continue;
        int n = wm_patch(mods[i], g_wm_sqrt_orig, (void*)wm_cisqrt);
        if (g_wm_floor_on) n += wm_patch(mods[i], g_wm_floor_orig, (void*)wm_floor);
        if (n) { const char* s = strrchr(p, '\\'); logf_("par/winemath: %s: %d import entries", s ? s + 1 : p, n); }
        total += n;
    }
    return total;
}
static DWORD WINAPI wm_thread(LPVOID unused)
{
    DWORD last = 0, start = GetTickCount();
    for (;;) {
        HMODULE probe[1]; DWORD need = 0;
        if (g_wm_enum(GetCurrentProcess(), probe, sizeof probe, &need) && need != last) { last = need; wm_scan(); }
        Sleep(GetTickCount() - start < 600000 ? 1000 : 10000);
    }
}

void par_wine_math_install(const char* dir)
{
    HMODULE nt = GetModuleHandleA("ntdll.dll");
    if (!nt || !GetProcAddress(nt, "wine_get_version")) return;                 // not under Wine: Microsoft's msvcr80 is fast already
    char p[MAX_PATH * 2]; snprintf(p, sizeof(p), "%spar_nowinemath.txt", dir);
    if (GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES) { logf_("par/winemath: par_nowinemath.txt present - square root and floor left as they are"); return; }
    HMODULE crt = GetModuleHandleA("msvcr80.dll");
    if (!crt) { logf_("par/winemath: msvcr80.dll not loaded - nothing to do"); return; }
    // a Wine builtin DLL carries "Wine builtin DLL" right after its DOS header
    if (memcmp((const char*)crt + sizeof(IMAGE_DOS_HEADER), "Wine builtin DLL", 16)) { logf_("par/winemath: msvcr80.dll is not Wine's builtin one - left as it is"); return; }
    g_wm_sqrt_orig = (void*)GetProcAddress(crt, "_CIsqrt"); g_wm_floor_orig = (void*)GetProcAddress(crt, "floor");
    g_wm_enum = (wm_enum_fn)GetProcAddress(GetModuleHandleA("kernel32.dll"), "K32EnumProcessModules");
    if (!g_wm_sqrt_orig || !g_wm_floor_orig || !g_wm_enum) { logf_("par/winemath: msvcr80 exports not found - left as they are"); return; }
    g_wm_on = (volatile int*)&g_ctl->enabled;
    g_wm_floor_on = wm_sse41();
    HANDLE th = CreateThread(NULL, 64 << 10, wm_thread, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (th) { SetThreadPriority(th, THREAD_PRIORITY_BELOW_NORMAL); CloseHandle(th); }
    logf_("par/winemath: Wine's msvcr80 _CIsqrt%s replaced in the game's modules by exact fast versions (and in APEX's modules as they load)",
          g_wm_floor_on ? " and floor" : " (floor too needs SSE4.1)");
}
#endif
