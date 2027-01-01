// par_prof.c - optional diagnostics: PhysX's own profiler.  When a file "par_prof.txt" exists next to the loader (or PXPAR_PROF=1) and the core is a
// PhysX 2.8.3 build, the fetchResults slot of the game's NxScene vtable is wrapped; every few seconds the wrapper reads NxScene::readProfileData() (on the
// game's own thread, between simulation steps - the documented place) and writes the most expensive profiler zones (cloth, fluid, broadphase, solver ...)
// to physx_loader.log.  Slots are the ones of the 2.8.x headers (verified against the 2.8.3 cores with minisim's MS_PROF=1); changes nothing in the simulation.
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "par_ctl.h"
#include "par_calls.h"

extern void logf_(const char* fmt, ...);
extern void* par_sdk(void);                                   // physx_loader.c: the NxPhysicsSDK the game created
extern void mafia_particle_inventory(void* scene, int index);

typedef struct ProfZone { const char* name; unsigned calls, hier, self, level; float pct; } ProfZone;          // NxProfileZone (2.8.x, no counter field)
typedef struct ProfData { void** vt; unsigned n; ProfZone* z; } ProfData;                                      // NxProfileData
typedef unsigned (__fastcall *u_fn)(void*, void*);
typedef void*    (__fastcall *getscene_fn)(void*, void*, unsigned);
typedef int      (__fastcall *fetch_fn)(void*, void*, int, int, unsigned*);
typedef void     (__fastcall *sim_fn)(void*, void*, float);
typedef int      (__fastcall *check_fn)(void*, void*, int, int);
typedef const ProfData* (__fastcall *readprof_fn)(void*, void*, int);

#define SDK_SLOT_NBSCENES 6
#define SDK_SLOT_GETSCENE 7
// 2.8.x slots; the 2.7.3 core (Cryostasis) has 18 + 4 fewer before them: simulate 122, checkResults 123, fetchResults 124, readProfileData 126 (no cloth hook)
static int SCENE_SLOT_SIM = 140, SCENE_SLOT_CHECK = 141, SCENE_SLOT_CLOTH = 131, SCENE_SLOT_FETCH = 142, SCENE_SLOT_PROF = 144;
#define MAX_SCENES 8

static int g_flag = -1, g_done, g_flag_prof, g_flag_slow;
static fetch_fn g_orig_fetch; static sim_fn g_orig_sim; static check_fn g_orig_check;
typedef void* (__fastcall *createcloth_fn)(void*, void*, const void*);
static createcloth_fn g_orig_cloth; static int g_cloth_dumps;
static void** g_scene_vt;
static struct { void* scene; DWORD last; unsigned fetches; int warm; } g_sc[MAX_SCENES];

static double g_dt_sum; static unsigned g_dt_n; static float g_dt_min = 1e9f, g_dt_max;
static int cmp_self(const void* a, const void* b) { const ProfZone *x = (const ProfZone*)a, *y = (const ProfZone*)b; return x->self < y->self ? 1 : x->self > y->self ? -1 : 0; }

static void dump(void* scene, unsigned fetches, double secs, int idx)
{
    if (g_ctl && g_ctl->game == PC_GAME_MAFIA) mafia_particle_inventory(scene, idx);
    readprof_fn rp = (readprof_fn)g_scene_vt[SCENE_SLOT_PROF];
    const ProfData* pd = rp(scene, NULL, 0);
    if (!pd || !pd->z || pd->n == 0 || pd->n > 3000) { rp(scene, NULL, 1); return; }
    ProfZone* z = (ProfZone*)malloc(sizeof(ProfZone) * pd->n); unsigned nz = 0;
    for (unsigned i = 0; i < pd->n; ++i) if (pd->z[i].calls && pd->z[i].name) z[nz++] = pd->z[i];
    rp(scene, NULL, 1);                                          // reset the counters for the next window
    qsort(z, nz, sizeof(ProfZone), cmp_self);
    logf_("prof: scene#%d %p: %u fetchResults in %.1f s (%.1f/s)  - top zones by self time (ms per second of wall time; hier = including children)", idx, scene, fetches, secs, fetches / secs);
    if (g_dt_n) { logf_("prof: simulate dt: %u calls, mean %.6f s, min %.6f, max %.6f", g_dt_n, g_dt_sum / g_dt_n, g_dt_min, g_dt_max); g_dt_sum = 0; g_dt_n = 0; g_dt_min = 1e9f; g_dt_max = 0; }

    for (unsigned i = 0; i < nz && i < 40; ++i)
        logf_("prof:   %-34s calls/s %8.1f  self %8.2f ms/s  hier %8.2f ms/s", z[i].name, z[i].calls / secs, z[i].self / 1000.0 / secs, z[i].hier / 1000.0 / secs);
    free(z);
}

// diagnostics: the first few NxClothDesc the game passes to NxScene::createCloth (2.8.3 layout), dumped as dwords
static void* __fastcall hook_createcloth(void* scene, void* edx, const void* desc)
{
    if (g_cloth_dumps < 4 && desc && !IsBadReadPtr(desc, 0x2a0)) {
        ++g_cloth_dumps; const unsigned* w = (const unsigned*)desc;
        logf_("cloth-desc #%d (scene %p, desc %p):", g_cloth_dumps, scene, desc);
        for (int i = 0; i < 0x2a0 / 4; i += 8) logf_("cloth-desc  +%03x: %08x %08x %08x %08x %08x %08x %08x %08x", i * 4, w[i], w[i+1], w[i+2], w[i+3], w[i+4], w[i+5], w[i+6], w[i+7]);
    }
    return g_orig_cloth(scene, edx, desc);
}

static int scene_idx(void* scene)
{
    for (int i = 0; i < MAX_SCENES; ++i) {
        if (g_sc[i].scene == scene) return i;
        if (!g_sc[i].scene) {                                  // first time we see this scene: the profiler only starts collecting after its first read
            g_sc[i].scene = scene; g_sc[i].last = GetTickCount();
            if (g_scene_vt && g_flag_prof) __try { ((readprof_fn)g_scene_vt[SCENE_SLOT_PROF])(scene, NULL, 1); } __except (EXCEPTION_EXECUTE_HANDLER) { logf_("prof: exception %08lX on the first profiler read", GetExceptionCode()); }
            return i;
        }
    }
    return -1;
}

static void __fastcall hook_sim(void* scene, void* edx, float dt)
{
    g_dt_sum += dt; ++g_dt_n; if (dt < g_dt_min) g_dt_min = dt; if (dt > g_dt_max) g_dt_max = dt;
    int idx = g_trace_on ? scene_idx(scene) : -1;
    if (idx >= 0) par_trace(TR_SCENE_SIM, (unsigned)idx, *(unsigned*)&dt);
    LONGLONG call_start=par_call_begin();
    g_orig_sim(scene, edx, dt);
    par_call_end(call_start,PCALL_SIM,scene,0,0,0);
    if (idx >= 0) par_trace(TR_SCENE_SIM_RET, (unsigned)idx, 0);
}

static int __fastcall hook_check(void* scene, void* edx, int status, int block)
{
    int idx = g_trace_on ? scene_idx(scene) : -1;
    LONGLONG call_start=par_call_begin();
    int r = g_orig_check(scene, edx, status, block);
    par_call_end(call_start,PCALL_CHECK,scene,(unsigned)status,(unsigned)block,(unsigned)r);
    if (idx >= 0 && (block || (r & 0xFF))) par_trace(TR_SCENE_CHECK, (unsigned)idx, (unsigned)(status & 0xFF) | ((unsigned)(block & 1) << 8) | ((unsigned)(r & 1) << 16));
    return r;
}

static int __fastcall hook_fetch(void* scene, void* edx, int status, int block, unsigned* err)
{
    int tidx = g_trace_on ? scene_idx(scene) : -1;
    if (tidx >= 0) par_trace(TR_SCENE_FETCH, (unsigned)tidx, (unsigned)(status & 0xFFFF) | ((unsigned)(block & 1) << 16));
    LONGLONG call_start=par_call_begin();
    LARGE_INTEGER fa; if (g_flag_slow) QueryPerformanceCounter(&fa);
    int r = g_orig_fetch(scene, edx, status, block, err);
    if (g_flag_slow) {                                          // slow-frame log: the game's time in fetchResults (par_ctl.h)
        static LONGLONG freq; LARGE_INTEGER fb; QueryPerformanceCounter(&fb);
        if (!freq) { LARGE_INTEGER f; QueryPerformanceFrequency(&f); freq = f.QuadPart; }
        InterlockedExchangeAdd(&g_frm_fetch_us, (LONG)((fb.QuadPart - fa.QuadPart) * 1000000 / freq));
        if (block) InterlockedIncrement(&g_frm_fetches);
    }
    par_call_end(call_start,PCALL_FETCH,scene,(unsigned)status,(unsigned)block,(unsigned)r);
    if (tidx >= 0) par_trace(TR_SCENE_FETCH_RET, (unsigned)tidx, (unsigned)(r & 1));
    // A nonblocking poll can return while the scene still owns its buffers.
    if (g_ctl && g_ctl->game == PC_GAME_MAFIA && !(r & 0xFF)) return r;
    int idx = -1;
    idx = scene_idx(scene);
    if (idx >= 0 && g_flag_prof) {
        g_sc[idx].fetches++;
        DWORD now = GetTickCount();
        if (now - g_sc[idx].last >= 3000) {
            if (!g_sc[idx].warm) {                              // first window: the profiler was only just switched on, its data is incomplete
                g_sc[idx].warm = 1; g_sc[idx].last = now; g_sc[idx].fetches = 0;
                __try { ((readprof_fn)g_scene_vt[SCENE_SLOT_PROF])(scene, NULL, 1); } __except (EXCEPTION_EXECUTE_HANDLER) { }
                return r;
            }
            __try { dump(scene, g_sc[idx].fetches, (now - g_sc[idx].last) / 1000.0, idx); }
            // The slot goes back to the core only if it still holds this hook: the own fluid's host may have wrapped it since (it
            // chains to this hook), and writing the core's function over the host's would unhook it. Otherwise this hook stays in the
            // chain and, with g_flag_prof 0, only passes calls on.
            __except (EXCEPTION_EXECUTE_HANDLER) { logf_("prof: exception %08lX while reading the profiler - disabled", GetExceptionCode()); DWORD o; if (VirtualProtect(&g_scene_vt[SCENE_SLOT_FETCH], 4, PAGE_READWRITE, &o)) { InterlockedCompareExchangePointer(&g_scene_vt[SCENE_SLOT_FETCH], (void*)g_orig_fetch, (void*)hook_fetch); VirtualProtect(&g_scene_vt[SCENE_SLOT_FETCH], 4, o, &o); } g_flag_prof = 0; }
            g_sc[idx].last = now; g_sc[idx].fetches = 0;
        }
    }
    return r;
}

static int in_physxcore(void* p)
{
    HMODULE m = NULL; char path[MAX_PATH];
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)p, &m) || !m) return 0;
    if (!GetModuleFileNameA(m, path, MAX_PATH)) return 0;
    size_t n = strlen(path); return n >= 13 && !_stricmp(path + n - 13, "PhysXCore.dll");
}

// called every 100 ms from the fps thread (par_fps.c); installs the wrapper as soon as the game has created its first scene
void par_prof_poll(const char* dir, int core_kind)          // core_kind: 0 not supported, 1 the 2.8.3 / 2.8.4 slots, 2 the 2.7.3 slots
{
    if (g_done) return;
    if (g_flag < 0) {
        char p[MAX_PATH * 2]; snprintf(p, sizeof(p), "%spar_prof.txt", dir); char e[8];
        g_flag_prof = (GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES) || (GetEnvironmentVariableA("PXPAR_PROF", e, sizeof(e)) > 0 && e[0] == '1');
        g_flag_slow = par_slow_frame_ms() != 0;
        g_flag = g_flag_prof || g_trace_on || g_call_trace_on || g_flag_slow;
        if (!g_flag) { g_done = 1; return; }
        logf_("prof: scene hooks requested (profiler log: %s, event trace: %s, slow-frame timing: %s)", g_flag_prof ? "on" : "off", g_trace_on ? "on" : "off", g_flag_slow ? "on" : "off");
    }
    void* sdk = par_sdk(); if (!sdk) return;                    // the SDK only exists once par_install has identified the core
    // Mirror's Edge's 2.8.0.7 core keeps the 2.8.x scene slots: minisim steps it through the 2.8.4 headers (simulate 140, fetchResults 142) with
    // state hashes equal to its serial runs. Only the slow-frame timing is meant for it; the profiler dump is untested there.
    if (!core_kind && g_ctl->game == PC_GAME_MIRRORS) core_kind = 1;
    if (!core_kind) { logf_("prof: only implemented for the PhysX 2.8.3 cores, Arkham City's 2.8.4 and Cryostasis's 2.7.3 - off"); g_done = 1; return; }
    if (core_kind == 2) { SCENE_SLOT_SIM = 122; SCENE_SLOT_CHECK = 123; SCENE_SLOT_FETCH = 124; SCENE_SLOT_PROF = 126; SCENE_SLOT_CLOTH = -1; }
    void** svt = *(void***)sdk;
    __try {
        unsigned n = ((u_fn)svt[SDK_SLOT_NBSCENES])(sdk, NULL);
        if (n == 0 || n > 64) return;
        void* sc = ((getscene_fn)svt[SDK_SLOT_GETSCENE])(sdk, NULL, 0);
        if (!sc) return;
        void** vt = *(void***)sc;
        if (!in_physxcore(vt[SCENE_SLOT_FETCH]) || !in_physxcore(vt[SCENE_SLOT_PROF])) { logf_("prof: scene vtable slots are not inside PhysXCore - off"); g_done = 1; return; }
        DWORD old; if (!VirtualProtect(&vt[SCENE_SLOT_FETCH], 4, PAGE_READWRITE, &old)) { logf_("prof: cannot patch the scene vtable - off"); g_done = 1; return; }
        // Swapped only if the slot still holds what was checked: the own fluid's host may patch it from the game's thread meanwhile.
        { void* cur = vt[SCENE_SLOT_FETCH];
          g_orig_fetch = (fetch_fn)cur; g_orig_sim = (sim_fn)vt[SCENE_SLOT_SIM]; g_orig_check = (check_fn)vt[SCENE_SLOT_CHECK]; g_scene_vt = vt;
          if (!in_physxcore(cur) || InterlockedCompareExchangePointer(&vt[SCENE_SLOT_FETCH], (void*)hook_fetch, cur) != cur) {
              VirtualProtect(&vt[SCENE_SLOT_FETCH], 4, old, &old); g_scene_vt = NULL; return;   // changed under us: look again at the next poll
          } }
        if ((g_trace_on||g_call_trace_on||(g_flag_prof && core_kind == 2)) && in_physxcore(vt[SCENE_SLOT_SIM]) && in_physxcore(vt[SCENE_SLOT_CHECK])) {
            DWORD o2; VirtualProtect(&vt[SCENE_SLOT_SIM], 8, PAGE_READWRITE, &o2);           // simulate (140) and checkResults (141) are adjacent
            par_calls_register(PCALL_SCENE_HOOKS);
            vt[SCENE_SLOT_SIM] = (void*)hook_sim; vt[SCENE_SLOT_CHECK] = (void*)hook_check;
            VirtualProtect(&vt[SCENE_SLOT_SIM], 8, o2, &o2);
        }
        if (g_trace_on && SCENE_SLOT_CLOTH >= 0 && in_physxcore(vt[SCENE_SLOT_CLOTH])) {
            DWORD o3; VirtualProtect(&vt[SCENE_SLOT_CLOTH], 4, PAGE_READWRITE, &o3);
            g_orig_cloth = (createcloth_fn)vt[SCENE_SLOT_CLOTH]; vt[SCENE_SLOT_CLOTH] = (void*)hook_createcloth;
            VirtualProtect(&vt[SCENE_SLOT_CLOTH], 4, o3, &o3);
        }
        VirtualProtect(&vt[SCENE_SLOT_FETCH], 4, old, &old);
        g_done = 1;
        logf_("prof: NxScene::fetchResults wrapped (%u scene%s at install time), profiler zones will be logged every 3 s", n, n == 1 ? "" : "s");
    } __except (EXCEPTION_EXECUTE_HANDLER) { logf_("prof: exception %08lX while locating the scene - off", GetExceptionCode()); g_done = 1; }
}
