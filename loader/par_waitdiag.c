// par_waitdiag.c - DIAGNOSTIC ONLY (not in the normal build): where the game's threads sleep or wait.
//
// Built with par_waitdiag.c in SRC and /DPAR_WAITDIAG. par.c then calls par_waitdiag_install() once the PhysX core is loaded and
// par_waitdiag_report() when the process ends. It changes no behaviour: the import table entries for Sleep, SleepEx, WaitForSingleObject(Ex),
// WaitForMultipleObjects(Ex), SignalObjectAndWait and SwitchToThread of the game's exe, the PhysX core and every other module loaded at that point
// (except the system's own and this loader) are pointed at wrappers that call the real function and time it (QueryPerformanceCounter). Each
// call is counted under (function, calling thread, return address, and the return address one frame further up, read through the frame pointer
// where there is one, checked against the thread's stack). The report lists the 40 largest by total time spent waiting, with module + offset.
#include <windows.h>
#include <intrin.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

extern void logf_(const char* fmt, ...);

enum { W_SLEEP, W_SLEEPEX, W_WFSO, W_WFSOEX, W_WFMO, W_WFMOEX, W_SOAW, W_SWITCH, W_N };
static const char* const k_names[W_N] = { "Sleep", "SleepEx", "WaitForSingleObject", "WaitForSingleObjectEx", "WaitForMultipleObjects",
                                          "WaitForMultipleObjectsEx", "SignalObjectAndWait", "SwitchToThread" };
static void* g_real[W_N];

#define WD_SLOTS 4096
typedef struct Slot { volatile LONG used; void* r1; void* r2; DWORD tid; int fn; volatile LONG n; volatile LONG64 ticks; volatile LONG zero_to; volatile LONG inf_to;
                      volatile LONG64 to_sum; } Slot;
static Slot g_slot[WD_SLOTS];
static volatile LONG g_lost;
static double g_qpf_ms;

static __forceinline void* caller2(void)          // inlined into each wrapper: the frame read is the wrapper's
{
    // the wrapper's frame: [ebp] = the caller's ebp, [ebp+4] = our return address. One more frame up, if that ebp lies in this thread's stack.
    void** fp = (void**)__builtin_frame_address(0);
    NT_TIB* tib = (NT_TIB*)NtCurrentTeb();
    void** cfp = (void**)fp[0];
    if ((char*)cfp < (char*)tib->StackLimit || (char*)cfp + 8 > (char*)tib->StackBase || ((size_t)cfp & 3)) return NULL;
    return cfp[1];
}
static void note(int fn, void* r1, void* r2, LONGLONG dt, DWORD timeout)
{
    const DWORD tid = GetCurrentThreadId();
    unsigned h = (unsigned)(((size_t)r1 >> 2) * 2654435761u ^ ((size_t)r2 >> 2) * 40503u ^ tid * 97u ^ (unsigned)fn) & (WD_SLOTS - 1);
    for (int probe = 0; probe < 64; ++probe, h = (h + 1) & (WD_SLOTS - 1)) {
        Slot* s = &g_slot[h];
        if (s->used == 2 && s->r1 == r1 && s->r2 == r2 && s->tid == tid && s->fn == fn) goto hit;
        if (s->used == 0 && InterlockedCompareExchange(&s->used, 1, 0) == 0) { s->r1 = r1; s->r2 = r2; s->tid = tid; s->fn = fn; _ReadWriteBarrier(); s->used = 2; goto hit; }
        while (s->used == 1) YieldProcessor();
        if (s->r1 == r1 && s->r2 == r2 && s->tid == tid && s->fn == fn) goto hit;
        continue;
    hit:
        InterlockedIncrement(&s->n); InterlockedExchangeAdd64(&s->ticks, dt);
        if (timeout == 0) InterlockedIncrement(&s->zero_to); else if (timeout == INFINITE) InterlockedIncrement(&s->inf_to); else InterlockedExchangeAdd64(&s->to_sum, timeout);
        return;
    }
    InterlockedIncrement(&g_lost);
}
#define T0 LARGE_INTEGER a_, b_; QueryPerformanceCounter(&a_)
#define T1(fn, to) QueryPerformanceCounter(&b_); note(fn, _ReturnAddress(), caller2(), b_.QuadPart - a_.QuadPart, (to))

static void WINAPI w_sleep(DWORD ms) { T0; ((void (WINAPI*)(DWORD))g_real[W_SLEEP])(ms); T1(W_SLEEP, ms); }
static DWORD WINAPI w_sleepex(DWORD ms, BOOL al) { T0; DWORD r = ((DWORD (WINAPI*)(DWORD, BOOL))g_real[W_SLEEPEX])(ms, al); T1(W_SLEEPEX, ms); return r; }
static DWORD WINAPI w_wfso(HANDLE h, DWORD ms) { T0; DWORD r = ((DWORD (WINAPI*)(HANDLE, DWORD))g_real[W_WFSO])(h, ms); T1(W_WFSO, ms); return r; }
static DWORD WINAPI w_wfsoex(HANDLE h, DWORD ms, BOOL al) { T0; DWORD r = ((DWORD (WINAPI*)(HANDLE, DWORD, BOOL))g_real[W_WFSOEX])(h, ms, al); T1(W_WFSOEX, ms); return r; }
static DWORD WINAPI w_wfmo(DWORD n, const HANDLE* h, BOOL all, DWORD ms) { T0; DWORD r = ((DWORD (WINAPI*)(DWORD, const HANDLE*, BOOL, DWORD))g_real[W_WFMO])(n, h, all, ms); T1(W_WFMO, ms); return r; }
static DWORD WINAPI w_wfmoex(DWORD n, const HANDLE* h, BOOL all, DWORD ms, BOOL al) { T0; DWORD r = ((DWORD (WINAPI*)(DWORD, const HANDLE*, BOOL, DWORD, BOOL))g_real[W_WFMOEX])(n, h, all, ms, al); T1(W_WFMOEX, ms); return r; }
static DWORD WINAPI w_soaw(HANDLE s, HANDLE h, DWORD ms, BOOL al) { T0; DWORD r = ((DWORD (WINAPI*)(HANDLE, HANDLE, DWORD, BOOL))g_real[W_SOAW])(s, h, ms, al); T1(W_SOAW, ms); return r; }
static BOOL WINAPI w_switch(void) { T0; BOOL r = ((BOOL (WINAPI*)(void))g_real[W_SWITCH])(); T1(W_SWITCH, 0); return r; }
static void* const k_wrap[W_N] = { (void*)w_sleep, (void*)w_sleepex, (void*)w_wfso, (void*)w_wfsoex, (void*)w_wfmo, (void*)w_wfmoex, (void*)w_soaw, (void*)w_switch };

static int patch_module(HMODULE m)
{
    unsigned char* b = (unsigned char*)m; int n = 0;
    IMAGE_DOS_HEADER* dh = (IMAGE_DOS_HEADER*)b; if (dh->e_magic != IMAGE_DOS_SIGNATURE) return 0;
    IMAGE_NT_HEADERS* nh = (IMAGE_NT_HEADERS*)(b + dh->e_lfanew);
    IMAGE_DATA_DIRECTORY* dd = &nh->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT]; if (!dd->VirtualAddress) return 0;
    for (IMAGE_IMPORT_DESCRIPTOR* d = (IMAGE_IMPORT_DESCRIPTOR*)(b + dd->VirtualAddress); d->Name; ++d) {
        IMAGE_THUNK_DATA* t = (IMAGE_THUNK_DATA*)(b + d->FirstThunk);
        for (; t->u1.Function; ++t) for (int f = 0; f < W_N; ++f) {
            if ((void*)t->u1.Function != g_real[f]) continue;
            DWORD old; VirtualProtect(&t->u1.Function, 4, PAGE_READWRITE, &old); t->u1.Function = (DWORD)(size_t)k_wrap[f]; VirtualProtect(&t->u1.Function, 4, old, &old);
            ++n;
        }
    }
    return n;
}

void par_waitdiag_install(void)
{
    LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_qpf_ms = 1000.0 / (double)f.QuadPart;
    HMODULE k32 = GetModuleHandleA("kernel32.dll");
    for (int i = 0; i < W_N; ++i) g_real[i] = (void*)GetProcAddress(k32, k_names[i]);
    // every module loaded now except system DLLs (C:\windows\...) and this loader
    extern IMAGE_DOS_HEADER __ImageBase;
    HMODULE mods[512]; DWORD need = 0;
    typedef BOOL (WINAPI *enum_fn)(HANDLE, HMODULE*, DWORD, LPDWORD);
    enum_fn en = (enum_fn)GetProcAddress(k32, "K32EnumProcessModules");
    if (!en) { logf_("waitdiag: no K32EnumProcessModules"); return; }
    if (!en(GetCurrentProcess(), mods, sizeof mods, &need)) { logf_("waitdiag: module list failed (%lu)", GetLastError()); return; }
    logf_("waitdiag: %lu modules", need / (DWORD)sizeof(HMODULE));
    char sys[MAX_PATH]; GetSystemWindowsDirectoryA(sys, MAX_PATH); size_t sl = strlen(sys);
    for (DWORD i = 0; i < need / sizeof(HMODULE) && i < 512; ++i) {
        char p[MAX_PATH]; if (!GetModuleFileNameA(mods[i], p, MAX_PATH)) continue;
        const IMAGE_NT_HEADERS* nh = (const IMAGE_NT_HEADERS*)((const char*)mods[i] + ((const IMAGE_DOS_HEADER*)mods[i])->e_lfanew);
        if ((mods[i] == (HMODULE)&__ImageBase && (nh->FileHeader.Characteristics & IMAGE_FILE_DLL)) || !_strnicmp(p, sys, sl)) continue;   // the loader itself
        int n = patch_module(mods[i]);
        logf_("waitdiag: %s: %d import entries timed", p, n);
    }
}

static int cmp_slot(const void* a, const void* b)
{
    const Slot* x = *(const Slot* const*)a; const Slot* y = *(const Slot* const*)b; return x->ticks < y->ticks ? 1 : x->ticks > y->ticks ? -1 : 0;
}
static void where(void* a, char* out, size_t n)
{
    HMODULE m = NULL; char p[MAX_PATH] = "?";
    if (a && GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)a, &m) && m) {
        GetModuleFileNameA(m, p, MAX_PATH); const char* s = strrchr(p, '\\');
        _snprintf(out, n, "%s+%X", s ? s + 1 : p, (unsigned)((char*)a - (char*)m));
    } else _snprintf(out, n, "%p", a);
    out[n - 1] = 0;
}
void par_waitdiag_report(void)
{
    static Slot* v[WD_SLOTS]; int k = 0;
    for (int i = 0; i < WD_SLOTS; ++i) if (g_slot[i].used == 2) v[k++] = &g_slot[i];
    qsort(v, k, sizeof v[0], cmp_slot);
    logf_("waitdiag: %d call sites (lost %ld); by total time waiting:", k, g_lost);
    for (int i = 0; i < k && i < 40; ++i) {
        const Slot* s = v[i]; char a[96], b[96]; where(s->r1, a, sizeof a); where(s->r2, b, sizeof b);
        const LONG timed = s->n - s->zero_to - s->inf_to;
        logf_("waitdiag: %8.0f ms in %7ld calls (%.3f ms each) %-24s thread %5lu from %s <- %s; timeout 0: %ld, INFINITE: %ld, other: %ld (mean %.1f ms)",
              s->ticks * g_qpf_ms, s->n, s->n ? s->ticks * g_qpf_ms / s->n : 0.0, k_names[s->fn], s->tid, a, b, s->zero_to, s->inf_to, timed,
              timed ? (double)s->to_sum / timed : 0.0);
    }
    // the same, summed per (function, thread, return address)
    static struct { void* r1; DWORD tid; int fn; LONG n; LONG64 ticks; } g[WD_SLOTS]; int m = 0;
    for (int i = 0; i < k; ++i) {
        int j = 0; while (j < m && !(g[j].r1 == v[i]->r1 && g[j].tid == v[i]->tid && g[j].fn == v[i]->fn)) ++j;
        if (j == m) { g[m].r1 = v[i]->r1; g[m].tid = v[i]->tid; g[m].fn = v[i]->fn; g[m].n = 0; g[m].ticks = 0; ++m; }
        g[j].n += v[i]->n; g[j].ticks += v[i]->ticks;
    }
    for (int pass = 0; pass < 25 && pass < m; ++pass) {
        int b = -1; for (int j = 0; j < m; ++j) if (g[j].n >= 0 && (b < 0 || g[j].ticks > g[b].ticks)) b = j;
        if (b < 0) break;
        char a[96]; where(g[b].r1, a, sizeof a);
        logf_("waitdiag: per site: %8.0f ms in %7ld calls (%.3f ms each) %-24s thread %5lu from %s", g[b].ticks * g_qpf_ms, g[b].n, g[b].n ? g[b].ticks * g_qpf_ms / g[b].n : 0.0,
              k_names[g[b].fn], g[b].tid, a);
        g[b].n = -1;
    }
}
