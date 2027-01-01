// me_cloth_probe.h - read-only probe of Mirror's Edge's cloth step (bundled 2.8.0.7 core, CRC32 BC1603A1). Included by par_280.c.
//
// Opt-in: PXPAR_ME_CLOTH_PROBE=1. It answers whether par_cloth.c's way of threading cloth (the cloths of a phase side by side) would help here:
// how many cloths the scene's cloth system holds, how many are awake, the time of each phase, how the work is spread over the cloths, and the
// best case with enough threads (per phase, the slowest single cloth). docs/MIRRORS_EDGE_AUDIT.md, "Plan: threading cloth on the 2.8.0.7 core".
//
// 0x0F9D50 is ClothSystem::simulate(dt) (thiscall, one float, ret 4; cloth pointers in a vector at this+0x1C..+0x20), called from the scene's
// substep loop 0x09B020 at two sites. Its five phases loop over the cloths, each calling one per-cloth function (thiscall; ecx = the cloth):
//   zone 0x17 UpdateCollision  0x0E22C0 (no stack argument)    site 0x0F9E52
//   zone 0x18 ComputeNewState  0x0F0CD0 (dt)                  site 0x0FA014
//   zone 0x19 GenerateContacts 0x0E2540 (no stack argument)    site 0x0FA1DC
//   zone 0x1A Solver           0x0E2570 (dt), iterations x cloths   site 0x0FA3B4
//   zone 0x1B IntegrateTimeStep 0x0F10B0 (dt)                 site 0x0FA574
// Each of those `call rel32` sites is pointed at a thunk that times the call and passes the same registers and arguments on; nothing else changes.
// One system step is measured at a time: a step another thread starts meanwhile passes through and is only counted.

enum { MCP_SYS, MCP_UPD, MCP_STATE, MCP_CONTACTS, MCP_SOLVER, MCP_INTEGRATE, MCP_N };
static void* mcp_orig[MCP_N];
static volatile LONG mcp_on;
static volatile LONG mcp_owner, mcp_other;              // thread id of the measured step; steps passed through
static __declspec(thread) int mcp_mine;                 // this thread runs the measured step
static LONGLONG mcp_freq, mcp_t0[MCP_N];
static void* mcp_cloth;                                     // cloth of the running phase call
typedef struct McpCloth { void* p; unsigned step; LONGLONG ph[MCP_N], total; } McpCloth;
#define MCP_SLOTS 512
static McpCloth mcp_tab[MCP_SLOTS];
static unsigned short mcp_touched[MCP_SLOTS]; static unsigned mcp_ntouched, mcp_step;
static struct { unsigned steps, max_cloths, cloths_sum, calls[MCP_N]; LONGLONG sys, sys_max, ph[MCP_N], crit, biggest; DWORD since; } mcp_w;

static LONGLONG mcp_now(void) { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }
static McpCloth* mcp_entry(void* p)
{
    unsigned h = (unsigned)(((uintptr_t)p >> 4) * 2654435761u) % MCP_SLOTS;
    for (unsigned i = 0; i < MCP_SLOTS; ++i, h = (h + 1) % MCP_SLOTS) {
        McpCloth* e = &mcp_tab[h];
        if (e->p == p) return e;
        if (!e->p) { e->p = p; return e; }
    }
    return NULL;                                            // table full: not counted
}
static int mcp_cmp(const void* a, const void* b) { LONGLONG x = *(const LONGLONG*)a, y = *(const LONGLONG*)b; return x < y ? 1 : x > y ? -1 : 0; }
static void mcp_log(DWORD now)                              // called at the start of a system step: no float lives on the x87 stack there
{
    double ms = 1000.0 / (double)mcp_freq, n = mcp_w.steps ? (double)mcp_w.steps : 1.0, secs = (now - mcp_w.since) / 1000.0;
    static LONGLONG tot[MCP_SLOTS]; unsigned k = 0; LONGLONG all = 0;
    for (unsigned i = 0; i < MCP_SLOTS; ++i) if (mcp_tab[i].p && mcp_tab[i].total) { tot[k++] = mcp_tab[i].total; all += mcp_tab[i].total; }
    qsort(tot, k, sizeof(LONGLONG), mcp_cmp);
    LONGLONG acc = 0; unsigned n80 = 0; while (n80 < k && acc < all * 8 / 10) acc += tot[n80++];
    double phases = 0; for (int p = MCP_UPD; p < MCP_N; ++p) phases += (double)mcp_w.ph[p];
    LONG other = InterlockedExchange(&mcp_other, 0);
    logf_("par/me-cloth: last %.1f s: %u steps (%ld passed through, not measured); cloth step %.2f ms (max %.2f), cloths in the system %.1f (max %u); "
          "calls per step: update %.1f, state %.1f, contacts %.1f, solver %.1f, integrate %.1f", secs, mcp_w.steps, other,
          mcp_w.sys * ms / n, mcp_w.sys_max * ms, mcp_w.cloths_sum / n, mcp_w.max_cloths,
          mcp_w.calls[MCP_UPD] / n, mcp_w.calls[MCP_STATE] / n, mcp_w.calls[MCP_CONTACTS] / n, mcp_w.calls[MCP_SOLVER] / n, mcp_w.calls[MCP_INTEGRATE] / n);
    logf_("par/me-cloth: ms per step: update %.3f, state %.3f, contacts %.3f, solver %.3f, integrate %.3f, outside the per-cloth calls %.3f; "
          "%u cloths did work, the largest %.0f%%, the top 3 %.0f%%, 80%% of the work in %u; best case with enough threads (per phase the slowest cloth) %.3f ms "
          "(%.1fx), the largest cloth alone %.3f ms", mcp_w.ph[MCP_UPD] * ms / n, mcp_w.ph[MCP_STATE] * ms / n, mcp_w.ph[MCP_CONTACTS] * ms / n,
          mcp_w.ph[MCP_SOLVER] * ms / n, mcp_w.ph[MCP_INTEGRATE] * ms / n, ((double)mcp_w.sys - phases) * ms / n, k,
          all ? 100.0 * tot[0] / all : 0.0, all ? 100.0 * (tot[0] + (k > 1 ? tot[1] : 0) + (k > 2 ? tot[2] : 0)) / all : 0.0, n80,
          mcp_w.crit * ms / n, mcp_w.crit ? (double)mcp_w.sys / (double)mcp_w.crit : 0.0, mcp_w.biggest * ms / n);
    memset(&mcp_w, 0, sizeof(mcp_w)); mcp_w.since = now;
    for (unsigned i = 0; i < MCP_SLOTS; ++i) { mcp_tab[i].p = NULL; mcp_tab[i].total = 0; mcp_tab[i].step = 0; }
}
static void __cdecl mcp_begin(int k, void* obj)
{
    if (k == MCP_SYS) {
        if (InterlockedCompareExchange(&mcp_owner, (LONG)GetCurrentThreadId(), 0) != 0) { InterlockedIncrement(&mcp_other); return; }
        mcp_mine = 1;
        DWORD now = GetTickCount();
        if (!mcp_w.since) mcp_w.since = now;
        if (now - mcp_w.since >= 5000 && mcp_w.steps) mcp_log(now);
        unsigned n = 0;
        __try { n = (unsigned)((*(char**)((char*)obj + 0x20) - *(char**)((char*)obj + 0x1C)) / 4); } __except (EXCEPTION_EXECUTE_HANDLER) { n = 0; }
        if (n > mcp_w.max_cloths) mcp_w.max_cloths = n;
        mcp_w.cloths_sum += n; ++mcp_step; mcp_ntouched = 0;
    } else {
        if (!mcp_mine) return;
        mcp_cloth = obj;
    }
    mcp_t0[k] = mcp_now();
}
static void __cdecl mcp_end(int k)
{
    if (!mcp_mine) return;
    LONGLONG d = mcp_now() - mcp_t0[k]; mcp_t0[k] = 0;
    if (k == MCP_SYS) {
        mcp_w.steps++; mcp_w.sys += d; if (d > mcp_w.sys_max) mcp_w.sys_max = d;
        LONGLONG mx[MCP_N] = { 0 }, big = 0;
        for (unsigned i = 0; i < mcp_ntouched; ++i) {
            McpCloth* e = &mcp_tab[mcp_touched[i]]; LONGLONG t = 0;
            for (int p = MCP_UPD; p < MCP_N; ++p) { if (e->ph[p] > mx[p]) mx[p] = e->ph[p]; t += e->ph[p]; }
            if (t > big) big = t;
        }
        for (int p = MCP_UPD; p < MCP_N; ++p) mcp_w.crit += mx[p];
        mcp_w.biggest += big;
        mcp_mine = 0; InterlockedExchange(&mcp_owner, 0);
        return;
    }
    mcp_w.ph[k] += d; mcp_w.calls[k]++;
    McpCloth* e = mcp_entry(mcp_cloth);
    if (!e) return;
    if (e->step != mcp_step) { e->step = mcp_step; memset(e->ph, 0, sizeof(e->ph)); if (mcp_ntouched < MCP_SLOTS) mcp_touched[mcp_ntouched++] = (unsigned short)(e - mcp_tab); }
    e->ph[k] += d; e->total += d;
}
// thiscall, no stack argument
#define MCP_THUNK0(name, k) static __declspec(naked) void name(void) { __asm push ecx __asm push ecx __asm push k __asm call mcp_begin __asm add esp, 8 \
    __asm pop ecx __asm call dword ptr [mcp_orig + 4 * k] __asm push eax __asm push k __asm call mcp_end __asm add esp, 4 __asm pop eax __asm ret }
// thiscall, one float on the stack, callee pops it
#define MCP_THUNK1(name, k) static __declspec(naked) void name(void) { __asm push ecx __asm push ecx __asm push k __asm call mcp_begin __asm add esp, 8 \
    __asm pop ecx __asm push dword ptr [esp + 4] __asm call dword ptr [mcp_orig + 4 * k] __asm push eax __asm push k __asm call mcp_end __asm add esp, 4 \
    __asm pop eax __asm ret 4 }
MCP_THUNK1(mcp_th_sys, 0)
MCP_THUNK0(mcp_th_upd, 1)
MCP_THUNK1(mcp_th_state, 2)
MCP_THUNK0(mcp_th_contacts, 3)
MCP_THUNK1(mcp_th_solver, 4)
MCP_THUNK1(mcp_th_integrate, 5)

static void me_cloth_probe_install(unsigned char* base)
{
    char e[8];
    if (!(GetEnvironmentVariableA("PXPAR_ME_CLOTH_PROBE", e, sizeof(e)) > 0 && e[0] == '1')) return;
    static const struct { unsigned site, target; int k; void (*thunk)(void); } s[] = {
        { 0x09B304, 0x0F9D50, MCP_SYS, mcp_th_sys }, { 0x09B3EA, 0x0F9D50, MCP_SYS, mcp_th_sys },
        { 0x0F9E52, 0x0E22C0, MCP_UPD, mcp_th_upd }, { 0x0FA014, 0x0F0CD0, MCP_STATE, mcp_th_state }, { 0x0FA1DC, 0x0E2540, MCP_CONTACTS, mcp_th_contacts },
        { 0x0FA3B4, 0x0E2570, MCP_SOLVER, mcp_th_solver }, { 0x0FA574, 0x0F10B0, MCP_INTEGRATE, mcp_th_integrate } };
    for (int i = 0; i < (int)(sizeof(s) / sizeof(s[0])); ++i)
        if (!site_is(base, s[i].site, s[i].target)) { logf_("par/me-cloth: probe NOT installed: call site %06X does not call %06X", s[i].site, s[i].target); return; }
    LARGE_INTEGER f; QueryPerformanceFrequency(&f); mcp_freq = f.QuadPart;
    for (int i = 0; i < (int)(sizeof(s) / sizeof(s[0])); ++i) { mcp_orig[s[i].k] = base + s[i].target; retarget(base, s[i].site, (void*)s[i].thunk); }
    mcp_on = 1;
    logf_("par/me-cloth: probe on (PXPAR_ME_CLOTH_PROBE): ClothSystem::simulate 0x0F9D50 and its five per-cloth phase calls are timed; one line pair every 5 s");
}
