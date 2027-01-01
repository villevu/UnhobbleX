// par_bl2_live.c - BL2's Mode 3 bridge without the mod SDK, step 4a of docs/BL2_NATIVE_EFFECTS.md: the native port of LiveEffects and the bridge
// entry (the former tools/bl2_stress_scene.py and tools/bl2_normal_bridge.py).  The panel's requests arrive in the control block (enabled and effects_mode == 1,
// effects_promax for Pro Max); this answers with effects_status, the emission multiplier and the Mode 3 telemetry, as the Python bridge does.  Of
// the effect modules, liquids (par_bl2_live_liquid.c, step 4b), sparks (par_bl2_live_sparks.c, 4c), rocket embers (par_bl2_live_embers.c,
// 4d) and the Pro Max player controls (par_bl2_live_player.c, 4e) are ported.  On by default (PXPAR_BL2_NATIVE=0 turns it off, step 5) and
// yields to the Python bridge: when that is installed and the SDK is loaded it drives Mode 3, and the Python test scenes (UNHOBBLEX_BL2_RUN) own the block
// during their runs.  The native test scenes (UNHOBBLEX_BL2_SCENE, par_bl2_scene.c, step 6) run on its viewport tick and use it for Mode 3.
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include "par_ctl.h"
#include "par_bl2_ue3.h"
#include "par_bl2_live.h"

extern void logf_(const char* fmt, ...);

enum { ST_ABSENT, ST_READY, ST_ACTIVE, ST_FAILED };                 // effects_status, as the panel reads it (Modes.cs EffectsStatus)
enum { CAP_SPRITES = 1, CAP_GOO = 2, CAP_ADAPTIVE = 4, CAP_CPU_PHYSX = 8, PERF_CPU = 1, BACKEND_NONE = 0, BACKEND_CPU = 1 };

// The bridge's process-local profile for normal play (bl2_normal_bridge.py NORMAL_PROFILE): set only where not already set, as os.environ.setdefault.
static const char* const g_profile[][2] = {
    { "PXPAR_BL2_SETTLED", "1" }, { "PXPAR_BL2_RESERVE", "1" }, { "PXPAR_BL2_INTERACTIONS", "1" }, { "PXPAR_BL2_HYBRID", "1" },
    { "PXPAR_BL2_HYBRID_MOTION", "1" }, { "PXPAR_BL2_SIMPLE_BIRTHS", "1" }, { "PXPAR_BL2_GOO_INTERACTIONS", "1" }, { "PXPAR_BL2_ADAPTIVE_60", "1" },
    { "PXPAR_BL2_ACTIVE_MIN", "16383" }, { "PXPAR_BL2_ACTIVE_MAX", "20479" }, { "PXPAR_BL2_NATIVE_MAX", "4096" }, { "PXPAR_BL2_POOL_MAX", "32767" },
    { "PXPAR_BL2_SPARK_MULTIPLIER", "4" }, { "PXPAR_BL2_SPARK_SURFACES", "1" },
};

static int env_is(const char* name, const char* value) { char e[16]; return GetEnvironmentVariableA(name, e, sizeof(e)) && !strcmp(e, value); }

// Called from DllMain (par_bl2_ue3_start), Borderlands2.exe only.  The SDK has loaded by then: it detours the engine before BL2 loads this DLL.
int par_bl2_live_wanted(const char* dir)
{
    char marker[MAX_PATH * 2];
    if (env_is("PXPAR_BL2_NATIVE", "0")) { logf_("bl2/live: PXPAR_BL2_NATIVE=0; native bridge off"); return 0; }
    if (GetEnvironmentVariableA("UNHOBBLEX_BL2_RUN", marker, 4)) { logf_("bl2/live: a test scene owns Mode 3 in this run; native bridge off"); return 0; }
    // a native test scene (par_bl2_scene.c): the bridge serves its Mode 3; the runner sets the scene's own profile, so none is added here
    if (scene_wanted()) { logf_("bl2/live: a native test scene runs in this process"); return 1; }
    snprintf(marker, sizeof(marker), "%s..\\..\\sdk_mods\\unhobblex_effects\\unhobblex.install.json", dir);
    if (GetModuleHandleA("pyunrealsdk.dll") && GetFileAttributesA(marker) != INVALID_FILE_ATTRIBUTES) {
        logf_("bl2/live: the Python bridge is installed and the mod SDK is loaded; it drives Mode 3, native bridge off");
        return 0;
    }
    for (int i = 0; i < (int)(sizeof(g_profile) / sizeof(g_profile[0])); ++i)
        if (!GetEnvironmentVariableA(g_profile[i][0], marker, 4)) SetEnvironmentVariableA(g_profile[i][0], g_profile[i][1]);
    return 1;
}

// ------------------------------------------------------------------------------------------------ frame budget (EffectBudget)
// Frame-budget controller for new cosmetic emissions, never gameplay physics: 16x down to 1x above a 20 ms smoothed frame, back up after 2 s below 18 ms.
typedef struct { float multiplier, smoothed, recovery; int have_smoothed, floor_limited; } Budget;
static void budget_reset(Budget* b) { b->multiplier = 16.f; b->smoothed = 0; b->recovery = 0; b->have_smoothed = 0; b->floor_limited = 0; }
static float budget_update(Budget* b, const float* ms, int n, float dt)
{
    if (n <= 0 || !(dt > 0) || dt > .5f) { b->recovery = 0; return b->multiplier; }
    double sum = 0; for (int i = 0; i < n; ++i) sum += ms[i];
    float mean = (float)(sum / n);
    if (!(mean > 0) || !isfinite(mean)) return b->multiplier;
    float alpha = 1.f - expf(-dt / .4f);
    b->smoothed = b->have_smoothed ? b->smoothed + alpha * (mean - b->smoothed) : mean;
    b->have_smoothed = 1;
    if (b->smoothed > 20) { b->multiplier = fmaxf(1.f, b->multiplier * expf(-1.5f * dt)); b->recovery = 0; }
    else if (b->smoothed < 18) { b->recovery += dt; if (b->recovery >= 2) b->multiplier = fminf(16.f, b->multiplier + dt * .5f); }
    else b->recovery = 0;
    b->floor_limited = b->multiplier <= 1.001f && b->smoothed > 20;
    return b->multiplier;
}

// ------------------------------------------------------------------------------------------------ shared by the effect modules
LiveOffsets LO;
int live_error(LiveErr* e, const char* fmt, ...)
{
    va_list v; va_start(v, fmt); vsnprintf(e->text, e->cap, fmt, v); va_end(v);
    return 0;
}
int live_resolve(LiveErr* e)
{
    static int ok;
    if (ok) return 1;
    void *ps = ue_find_class("ParticleSystem"), *em = ue_find_class("ParticleEmitter"), *lod = ue_find_class("ParticleLODLevel");
    void *req = ue_find_class("ParticleModuleRequired"), *typ = ue_find_class("ParticleModuleTypeDataPhysX"), *sys = ue_find_class("PhysXParticleSystem");
    void *spawn = ue_find_class("ParticleModuleSpawn");
    if (!ps || !em || !lod || !req || !typ || !sys || !spawn) return live_error(e, "particle classes missing");
    void* f[12] = {
        ue_find_prop(ps, "Emitters"), ue_find_prop(em, "LODLevels"), ue_find_prop(lod, "bEnabled"), ue_find_prop(lod, "RequiredModule"),
        ue_find_prop(lod, "TypeDataModule"), ue_find_prop(lod, "SpawnModule"), ue_find_prop(lod, "Modules"), ue_find_prop(req, "Material"),
        ue_find_prop(typ, "PhysXParSys"), ue_find_prop(sys, "SimulationMethod"), ue_find_prop(spawn, "RateScale"), ue_find_prop(spawn, "BurstList"),
    };
    for (int i = 0; i < 12; ++i) if (!f[i]) return live_error(e, "particle property %d missing", i);
    void *burst = ue_prop_extra(ue_prop_extra(f[11])), *dist = ue_prop_extra(f[10]);    // BurstList's element struct; RawDistributionFloat
    void *count = ue_find_prop(burst, "Count"), *low = ue_find_prop(burst, "CountLow"), *bdist = ue_find_prop(burst, "CountDistribution");
    void *dptr = ue_find_prop(dist, "Distribution"), *op = ue_find_prop(dist, "Op"), *table = ue_find_prop(dist, "LookupTable");
    if (!count || !low || !bdist || !dptr || !op || !table) return live_error(e, "particle distribution layout missing");
    LO.ps_emitters = ue_prop_offset(f[0]); LO.em_lods = ue_prop_offset(f[1]);
    LO.lod_enabled = ue_prop_offset(f[2]); LO.lod_enabled_mask = (unsigned)(UINT_PTR)ue_prop_extra(f[2]);
    LO.lod_required = ue_prop_offset(f[3]); LO.lod_type = ue_prop_offset(f[4]); LO.lod_spawn = ue_prop_offset(f[5]); LO.lod_modules = ue_prop_offset(f[6]);
    LO.req_material = ue_prop_offset(f[7]); LO.typ_sys = ue_prop_offset(f[8]); LO.sys_method = ue_prop_offset(f[9]);
    LO.spawn_rate = ue_prop_offset(f[10]); LO.spawn_bursts = ue_prop_offset(f[11]); LO.burst_size = ue_prop_size(ue_prop_extra(f[11]));
    LO.burst_count = ue_prop_offset(count); LO.burst_low = ue_prop_offset(low); LO.burst_dist = ue_prop_offset(bdist);
    LO.dist_ptr = ue_prop_offset(dptr); LO.dist_op = ue_prop_offset(op); LO.dist_table = ue_prop_offset(table);
    return ok = 1;
}
UeArray* live_arr(void* obj, int offset) { return &UE_FIELD(obj, offset, UeArray); }
const char* live_lpath(void* obj, char* buf, int cap)
{
    buf[0] = 0;
    if (obj) ue_path(obj, buf, cap);
    for (char* c = buf; *c; ++c) *c = (char)tolower((unsigned char)*c);
    return buf;
}
int live_lod_enabled(void* lod) { return (UE_FIELD(lod, LO.lod_enabled, unsigned) & LO.lod_enabled_mask) != 0; }
void* live_lod_material(void* lod) { void* req = UE_FIELD(lod, LO.lod_required, void*); return req ? UE_FIELD(req, LO.req_material, void*) : NULL; }
void* live_physx_system(void* typ) { return typ && ue_is_a(typ, "ParticleModuleTypeDataPhysX") ? UE_FIELD(typ, LO.typ_sys, void*) : NULL; }

static unsigned char* rate_dist(void* spawn) { return (unsigned char*)spawn + LO.spawn_rate; }
float* live_rate(void* spawn) { return (float*)((UeArray*)(rate_dist(spawn) + LO.dist_table))->data; }
int* live_burst(void* spawn, int b, int low)
{
    return (int*)((unsigned char*)live_arr(spawn, LO.spawn_bursts)->data + b * LO.burst_size + (low ? LO.burst_low : LO.burst_count));
}
// a fixed rate (no curve, Op 1, four equal entries) and bursts without distributions
int live_spawn_scalable(void* spawn)
{
    unsigned char* rate = rate_dist(spawn);
    UeArray* t = (UeArray*)(rate + LO.dist_table);
    if (*(void**)(rate + LO.dist_ptr) || rate[LO.dist_op] != 1 || t->count != 4) return 0;
    float* v = (float*)t->data;
    if (v[1] != v[0] || v[2] != v[0] || v[3] != v[0]) return 0;
    UeArray* bursts = live_arr(spawn, LO.spawn_bursts);
    if (bursts->count > LIVE_MAX_BURSTS) return 0;
    for (int b = 0; b < bursts->count; ++b) {
        unsigned char* d = (unsigned char*)bursts->data + b * LO.burst_size + LO.burst_dist;
        if (*(void**)(d + LO.dist_ptr) || ((UeArray*)(d + LO.dist_table))->count) return 0;
    }
    return 1;
}
void live_spawn_save(void* spawn, LiveSpawn* s)
{
    s->spawn = spawn;
    memcpy(s->table, live_rate(spawn), sizeof(s->table));
    s->nbursts = live_arr(spawn, LO.spawn_bursts)->count;
    for (int b = 0; b < s->nbursts; ++b) { s->count[b] = *live_burst(spawn, b, 0); s->low[b] = *live_burst(spawn, b, 1); }
}
void live_spawn_restore(const LiveSpawn* s)
{
    memcpy(live_rate(s->spawn), s->table, sizeof(s->table));
    for (int b = 0; b < s->nbursts; ++b) { *live_burst(s->spawn, b, 0) = s->count[b]; *live_burst(s->spawn, b, 1) = s->low[b]; }
}
int live_spawn_restored(const LiveSpawn* s)
{
    if(memcmp(live_rate(s->spawn),s->table,sizeof(s->table)) || live_arr(s->spawn,LO.spawn_bursts)->count!=s->nbursts) return 0;
    for(int b=0;b<s->nbursts;++b) if(*live_burst(s->spawn,b,0)!=s->count[b] || *live_burst(s->spawn,b,1)!=s->low[b]) return 0;
    return 1;
}

enum { RF_ROOTSET = 0x4000 };
int live_pin(LivePins* p, void* obj)
{
    for (int i = 0; i < p->n; ++i) if (p->v[i].obj == obj) return 1;
    if (p->n >= p->cap) return 0;
    p->v[p->n].obj = obj; p->v[p->n].was_rooted = (*ue_flags(obj) & RF_ROOTSET) != 0; ++p->n;
    *ue_flags(obj) |= RF_ROOTSET;
    return 1;
}
void live_unpin_all(LivePins* p)
{
    for (int i = p->n - 1; i >= 0; --i) if (!p->v[i].was_rooted) *ue_flags(p->v[i].obj) &= ~(unsigned long long)RF_ROOTSET;
    p->n = 0;
}
double live_now(void) { static LARGE_INTEGER f; LARGE_INTEGER n; if (!f.QuadPart) QueryPerformanceFrequency(&f); QueryPerformanceCounter(&n); return (double)n.QuadPart / f.QuadPart; }

// ------------------------------------------------------------------------------------------------ the bridge
static struct {
    void *engine, *viewport_tick, *is_paused;
    int off_players, off_actor, off_pawn, off_world;
    int created;
    char map[128];
    unsigned last_frame;
    double last_tick;
    float rows[PARCTL_FRAMES];
    // the effects while Mode 3 runs (EnhancedEffects): created on a request, dropped on release, a map change or a failure
    int effects, promax, scanned, applied, batch_emitters, parameter_writes;
    unsigned caps;
    float last_applied, apply_ms, discover_ms;
    double effects_last;
    Budget budget;
} L;
#define now_s live_now

// publish_metrics: the versioned telemetry block (0xD8..0x110).  Active only while effects run; the CPU PhysX bit when the hook runs BL2's fluids on the CPU.
static void publish(int active, unsigned caps, float controller_ms)
{
    ParCtl* c = g_ctl;
    if (active && c->hook_ok && c->enabled && !c->fluids_hw) caps |= CAP_CPU_PHYSX;
    c->effects_schema = PC_EFFECTS_SCHEMA;
    c->effects_backend = active ? BACKEND_CPU : BACKEND_NONE;
    c->effects_caps = caps; c->effects_active_caps = active ? caps : 0; c->effects_perf_flags = active ? PERF_CPU : 0;
    c->effects_controller_ms = active ? controller_ms : 0;
    c->effects_apply_ms = active ? L.apply_ms : 0; c->effects_discover_ms = active ? L.discover_ms : 0;
    c->effects_gpu_sim_ms = 0; c->effects_gpu_render_ms = 0;
    c->effects_sprite_modules = active ? (unsigned)sparks_records() : 0;
    c->effects_goo_lods = active ? (unsigned)liquid_links() : 0;
    c->effects_batch_emitters = active ? (unsigned)L.batch_emitters : 0; c->effects_parameter_writes = active ? (unsigned)L.parameter_writes : 0;
    c->effects_smoothed_frame_ms = active && L.budget.have_smoothed ? L.budget.smoothed : 0;
}
// the original effects back (EnhancedEffects.restore)
static void restore_effects(void)
{
    char why[160]; LiveErr err = { why, sizeof(why) };
    if (!L.effects) return;
    L.effects = 0;
    embers_close();
    if (!sparks_restore(&err)) logf_("bl2/live: restoring the original effects failed: %s", why);   // the reverse of discovery: sparks pin after goo
    if (!liquid_restore(&err)) logf_("bl2/live: restoring the original effects failed: %s", why);
    logf_("bl2/live: Mode 3 released; original effects");
}
static void effects_start(int promax)
{
    L.effects = 1; L.scanned = L.applied = 0; L.effects_last = 0;
    L.promax = promax;
    L.apply_ms = L.discover_ms = 0; L.batch_emitters = L.parameter_writes = 0; L.caps = 0;
    budget_reset(&L.budget);
    if (!promax) L.budget.multiplier = 1.f;
}
// the loaded ParticleSystems (exact class), for one discovery
static int collect_systems(LiveSystems* out)
{
    void* cls = ue_find_class("ParticleSystem");
    UeArray* objs = ue_objects();
    out->n = 0; out->v = (void**)malloc(sizeof(void*) * (objs->count + 1));
    if (!out->v || !cls) return 0;
    for (int i = 0; i < objs->count; ++i) if (objs->data[i] && ue_class(objs->data[i]) == cls) out->v[out->n++] = objs->data[i];
    return 1;
}
// EnhancedEffects.update: the loaded effects are inspected once per activation (a full object walk stalls the game thread), the tables
// rewritten only when the budget's multiplier moves or the overlay recorded a late impact.
static int effects_update(void* world, const float* rows, int n, double now, int measuring, LiveErr* err)
{
    if (!L.promax) {
        if (!liquid_stock_update(err)) return 0;
        L.caps = liquid_available() ? CAP_GOO : 0;
        return 1;
    }
    if (!L.scanned) {
        double t = now_s();
        LiveSystems systems;
        int ok = collect_systems(&systems) ? liquid_discover(&systems, err) && (embers_install(&systems), 1) && sparks_discover(&systems, world, err) : live_error(err, "out of memory");
        free(systems.v);
        if (!ok) return 0;
        L.discover_ms = (float)((now_s() - t) * 1000.0);
        L.scanned = 1;
    }
    sparks_update(now);
    embers_update(now);
    float dt = L.effects_last > 0 ? (float)(now - L.effects_last) : .1f;
    L.effects_last = now;
    if (measuring) budget_update(&L.budget, rows, n, dt);
    if (sparks_take_dirty()) L.applied = 0;
    if (!L.applied || L.last_applied != L.budget.multiplier) {
        double t = now_s();
        int emitters, writes;
        liquid_apply(L.budget.multiplier, &L.batch_emitters, &L.parameter_writes);
        sparks_apply(L.budget.multiplier, &emitters, &writes);
        L.batch_emitters += emitters; L.parameter_writes += writes;
        L.apply_ms = (float)((now_s() - t) * 1000.0);
        L.last_applied = L.budget.multiplier; L.applied = 1;
    }
    liquid_status();
    L.caps = (sparks_records() ? CAP_SPRITES : 0) | (liquid_links() ? CAP_GOO : 0) | (L.budget.have_smoothed ? CAP_ADAPTIVE : 0);
    return 1;
}
static void fail(const char* why)
{
    __try { player_close(); } __except (EXCEPTION_EXECUTE_HANDLER) { }
    __try { restore_effects(); } __except (EXCEPTION_EXECUTE_HANDLER) { }
    g_ctl->effects_mode = 0;
    g_ctl->effects_multiplier = 1.f;
    publish(0, 0, 0);
    g_ctl->effects_status = ST_FAILED;
    L.created = 0;                                          // as the Python bridge: the next tick starts over
    logf_("bl2/live: Mode 3 failed (%s); original effects back", why);
}

static void* player_controller(void)
{
    UeArray* players = &UE_FIELD(L.engine, L.off_players, UeArray);
    return players->count > 0 && players->data[0] ? UE_FIELD(players->data[0], L.off_actor, void*) : NULL;
}
static const char* map_name(void* world, char* out, int cap)
{
    unsigned char parms[32] = { 0 };
    void* f = world ? ue_find_func(ue_class(world), "GetMapName") : NULL;
    snprintf(out, cap, "(unknown)");
    if (!f || ue_params_size(f) > (int)sizeof(parms)) return out;
    ue_set_bool_param(f, parms, "bIncludePrefix", 1);
    ue_call(world, f, parms);
    UeArray* s = (UeArray*)ue_return_value(f, parms);
    if (s->data && s->count > 0) WideCharToMultiByte(CP_UTF8, 0, (wchar_t*)s->data, -1, out, cap, NULL, NULL);
    ue_free(s->data);                                       // the engine's allocation, ours once returned
    return out;
}
static int paused(void* pc);
void* live_player_controller(void) { return L.engine ? player_controller() : NULL; }
void* live_pawn(void* pc) { return pc ? UE_FIELD(pc, L.off_pawn, void*) : NULL; }
void* live_player(void) { return L.engine ? player_controller() : NULL; }
int live_paused(void* pc) { return paused(pc); }
static int paused(void* pc)
{
    unsigned char parms[16] = { 0 };
    if (!L.is_paused) L.is_paused = ue_find_func(ue_class(pc), "IsPaused");
    if (!L.is_paused || ue_params_size(L.is_paused) > (int)sizeof(parms)) return 0;
    ue_call(pc, L.is_paused, parms);
    return *(unsigned*)ue_return_value(L.is_paused, parms) & 1;
}

// ------------------------------------------------------------------------------------------------ spawning effects at will
// Any loaded ParticleSystem can be spawned where we like, the way the game spawns impacts and explosions: WorldInfo.MyEmitterPool.SpawnEmitter
// (EmitterTemplate, SpawnLocation, SpawnRotation, ...) returns the ParticleSystemComponent.  A PhysX fluid emitter in the template (the goo
// impacts) creates its fluid particles in that template's PhysXParticleSystem buffer, so the enhanced goo path runs as for gunfire.  Game
// thread only (from a hook callback).  docs/BL2_NATIVE_EFFECTS.md, "Spawning effects".
void* live_find_effect(const char* path) { return ue_find_object("ParticleSystem", path); }

// A point `distance` units along the player's view (controller rotation) from the pawn's eyes, `height` units higher, and the view rotation
// (UE rotator units: 65536 per turn).  0 without a pawn.
int live_in_front(void* pc, float distance, float height, float location[3], int rotation[3])
{
    static void *p_location, *p_rotation, *p_eye;
    void* pawn = pc ? UE_FIELD(pc, L.off_pawn, void*) : NULL;
    if (!pawn) return 0;
    if (!p_location) {
        p_location = ue_find_prop(ue_find_class("Actor"), "Location"); p_rotation = ue_find_prop(ue_find_class("Actor"), "Rotation");
        p_eye = ue_find_prop(ue_find_class("Pawn"), "BaseEyeHeight");
        if (!p_location || !p_rotation) { p_location = NULL; return 0; }
    }
    const float* at = &UE_FIELD(pawn, ue_prop_offset(p_location), float);
    const int* view = &UE_FIELD(pc, ue_prop_offset(p_rotation), int);           // Pitch, Yaw, Roll
    double pitch = view[0] * (6.283185307179586 / 65536), yaw = view[1] * (6.283185307179586 / 65536);
    float eye = p_eye ? UE_FIELD(pawn, ue_prop_offset(p_eye), float) : 0;
    location[0] = at[0] + (float)(cos(pitch) * cos(yaw) * distance);
    location[1] = at[1] + (float)(cos(pitch) * sin(yaw) * distance);
    location[2] = at[2] + eye + (float)(sin(pitch) * distance) + height;
    memcpy(rotation, view, 12);
    return 1;
}

// Spawns `effect` through the player's world emitter pool and returns the component (NULL on failure).  hooked: through ProcessEvent's entry,
// so hooks see the spawn as they see the game's own (the spark overlay adds its burst, as for an impact); otherwise unseen by any hook.
void* live_spawn_effect(void* pc, void* effect, const float location[3], const int rotation[3], int hooked)
{
    static void* pool_prop;
    unsigned char parms[64] = { 0 };
    if (!pc || !effect) return NULL;
    if (!pool_prop) pool_prop = ue_find_prop(ue_find_class("WorldInfo"), "MyEmitterPool");
    void* world = UE_FIELD(pc, L.off_world, void*);
    void* pool = pool_prop && world ? UE_FIELD(world, ue_prop_offset(pool_prop), void*) : NULL;
    void* f = pool ? ue_find_func(ue_class(pool), "SpawnEmitter") : NULL;
    if (!f || ue_params_size(f) > (int)sizeof(parms)) return NULL;
    *(void**)ue_param(f, parms, "EmitterTemplate", NULL) = effect;
    memcpy(ue_param(f, parms, "SpawnLocation", NULL), location, 12);
    memcpy(ue_param(f, parms, "SpawnRotation", NULL), rotation, 12);
    if (hooked) ue_call_hooked(pool, f, parms); else ue_call(pool, f, parms);
    void** component = (void**)ue_return_value(f, parms);
    return component ? *component : NULL;
}

// Test aid (PXPAR_BL2_LIVE_TEST=1): while Mode 3 runs, a corrosive impact and (when one is loaded) a concrete bullet impact 300 units in front
// of the player every half second, alternating and swept across the view, spawned through the hooked ProcessEvent the way the game spawns
// impacts, so goo and the spark overlay run without input.
static void test_impacts(void* pc, double now)
{
    static double last; static int tries, phase; static void* effects[2];
    if (!L.effects || now - last < .25 || !env_is("PXPAR_BL2_LIVE_TEST", "1")) return;
    last = now;
    if (!tries++) {
        char lp[256];
        void* cls = ue_find_class("ParticleSystem");
        UeArray* objs = ue_objects();
        effects[0] = live_find_effect("FX_Bullet_Impacts_Elem_Fld_Px.Particles.corrosive.Part_Corrosive_ImpactFX");
        for (int i = 0; i < objs->count && !effects[1]; ++i)
            if (objs->data[i] && ue_class(objs->data[i]) == cls && !strncmp(live_lpath(objs->data[i], lp, sizeof(lp)), "fx_bulletimpacts_", 17) && strstr(lp, "concrete"))
                effects[1] = objs->data[i];
        logf_("bl2/live: test: impacts %s and %s", effects[0] ? "corrosive" : "(no corrosive)", effects[1] ? ue_path(effects[1], lp, sizeof(lp)) : "(no concrete)");
    }
    float at[3]; int rotation[3];
    if ((phase & 3) == 3 && embers_template() && live_in_front(pc, 250.f, 60.f, at, rotation)) { ++phase; embers_spawn(pc, at, rotation); return; }   // the rocket ember burst
    void* effect = effects[phase++ & 1];
    if (!effect || !live_in_front(pc, 300.f, 0.f, at, rotation)) return;
    double side = 80.0 * sin(now * 1.7), yaw = rotation[1] * (6.283185307179586 / 65536);      // swept left and right of the view line
    at[0] += (float)(-sin(yaw) * side); at[1] += (float)(cos(yaw) * side);
    live_spawn_effect(pc, effect, at, rotation, 1);
}

static void update(double now)
{
    double started = now_s();
    void* pc = player_controller();
    if (!pc || !UE_FIELD(pc, L.off_pawn, void*)) return;    // menus and loading: nothing to do until the player has a pawn
    ParCtl* c = g_ctl;
    if (!L.created) {
        publish(0, 0, 0);
        c->effects_status = ST_READY;
        L.created = 1; L.last_frame = c->frames_total;
        player_open();
        logf_("bl2/live: native Mode 3 bridge ready");
    }
    // The map, as the Python bridge compares WorldInfo.GetMapName every update: BL2 keeps "Loader" as the persistent level and streams the map
    // in under the same controller and pawn, so neither those pointers nor any object's package mark the change.
    void* world = UE_FIELD(pc, L.off_world, void*);
    char map[128];
    if (strcmp(map_name(world, map, sizeof(map)), L.map)) {
        player_restore();
        restore_effects();
        logf_("bl2/live: map %s", map);
        strncpy(L.map, map, sizeof(L.map) - 1);
    }
    int is_paused = paused(pc);
    int hook_on = c->enabled != 0;
    unsigned mode = c->effects_mode;
    int requested = hook_on && mode == 1;
    // the frames since the last update; the budget skips hitches (250 ms and over)
    unsigned total = c->frames_total, delta = total - L.last_frame;
    int n = 0;
    if (delta <= PARCTL_FRAMES && !is_paused)
        for (unsigned i = 0; i < delta; ++i) {
            float ms = c->frames[(L.last_frame + i) % PARCTL_FRAMES].ms;
            if (isfinite(ms) && ms > 0 && ms < 250) L.rows[n++] = ms;
        }
    L.last_frame = total;
    test_impacts(pc, now);
    if (requested) {
        char why[160]; LiveErr err = { why, sizeof(why) };
        int promax = c->effects_promax == 1;
        if (L.effects && L.promax != promax) restore_effects();
        if (!L.effects) {
            effects_start(promax);
            logf_("bl2/live: %s requested", promax ? "Mode 4 (Pro Max)" : "Mode 3 (stock emissions and lifetimes)");
            if (!effects_update(world, NULL, 0, now, 0, &err)) { fail(why); return; }
            if (promax && !sparks_records() && !liquid_links()) { fail("No supported sprite or goo effects are loaded in this map."); return; }
        } else if (!effects_update(world, L.rows, n, now, !is_paused, &err)) { fail(why); return; }
        publish(1, L.caps, (float)((now_s() - started) * 1000.0));
        c->effects_multiplier = L.budget.multiplier;
        c->effects_status = ST_ACTIVE;
    } else {
        player_restore();
        restore_effects();
        c->effects_multiplier = 1.f;
        // Only a request left behind by a switched-off hook is stale (the panel and the in-game keys clear effects_mode themselves); with the hook
        // on, a request arriving while this runs is for the next update.
        if (mode == 1 && !hook_on && !(c->enabled != 0 && c->effects_mode == 1)) c->effects_mode = 0;
        publish(0, 0, 0);
        c->effects_status = ST_READY;
    }
}

int live_effects_requested(void) { return g_ctl && g_ctl->enabled && g_ctl->effects_mode==1; }
// Restore assets before the engine advances emitters, without waiting for the
// 100 ms discovery/telemetry cadence. Existing particle ownership stays intact.
static int release_pre(void* obj, void* func, void* parms, void* result, void* ctx)
{
    if(L.effects && (!live_effects_requested() || L.promax != (g_ctl->effects_promax == 1))) {
        __try { update(now_s()); }
        __except(EXCEPTION_EXECUTE_HANDLER) { fail("fault restoring effects on mode switch"); }
    }
    return 0;
}
static void update_smoothing(void)
{
    static ParSmoothing state;
    static void* prop;
    static int failed;
    if (failed || (!state.field && !par_rate_request(g_ctl))) return;
    __try {
        if (!prop) {
            prop=ue_find_prop(ue_class(L.engine),"bSmoothFrameRate");
            if (!prop || !ue_is_a(prop,"BoolProperty") || ue_prop_size(prop)!=4 || ue_prop_dim(prop)!=1 ||
                ue_prop_offset(prop)<0x3c || ue_prop_offset(prop)>=0x8000 || (ue_prop_offset(prop)&3)) failed=1;
        }
        if (!failed && ue_alive(L.engine))
            par_smoothing_set(g_ctl,&state,&UE_FIELD(L.engine,ue_prop_offset(prop),unsigned),(unsigned)(size_t)ue_prop_extra(prop));
    } __except(EXCEPTION_EXECUTE_HANDLER) { failed=1; }
    if (failed) g_ctl->rate_engine=2;
}
static void tick(void* obj, void* func, void* parms, void* result, void* ctx)
{
    double now = now_s();
    if (g_ctl->magic != PARCTL_MAGIC || (now - L.last_tick < .1 && live_effects_requested()==L.effects &&
        (!L.effects || L.promax == (g_ctl->effects_promax == 1)))) return;
    L.last_tick = now;
    update_smoothing();
    __try { update(now); }
    __except (EXCEPTION_EXECUTE_HANDLER) { fail("fault in the bridge update"); }
    scene_tick(now);
}
void live_budget(LiveBudget* out)
{
    out->active = L.effects; out->multiplier = L.budget.multiplier; out->smoothed_ms = L.budget.have_smoothed ? L.budget.smoothed : 0;
    out->apply_ms = L.apply_ms; out->discover_ms = L.discover_ms;
}

// Once the engine exists: the objects and offsets the bridge reads every update, then the viewport tick (as bl2_normal_bridge.py) drives it.
void __cdecl PhysXParLiquidPrewarm(void);                            // par_bl2_liquid.cpp
static DWORD WINAPI start_thread(void* unused)
{
    for (int tries = 0; tries < 720; ++tries) {
        Sleep(250);
        __try {
            L.engine = ue_find_object("WillowGameEngine", "Transient.WillowGameEngine_0");
            if (!L.engine) continue;
            void *players = ue_find_prop(ue_find_class("GameEngine"), "GamePlayers"), *actor = ue_find_prop(ue_find_class("Player"), "Actor");
            void *pawn = ue_find_prop(ue_find_class("Controller"), "Pawn"), *world = ue_find_prop(ue_find_class("Actor"), "WorldInfo");
            L.viewport_tick = ue_find_object("Function", "WillowGame.WillowGameViewportClient:Tick");
            if (!players || !actor || !pawn || !world || !L.viewport_tick) { logf_("bl2/live: engine objects missing; native bridge off"); return 0; }
            L.off_players = ue_prop_offset(players); L.off_actor = ue_prop_offset(actor); L.off_pawn = ue_prop_offset(pawn); L.off_world = ue_prop_offset(world);
            ue_add_hook(L.viewport_tick, UE_PROCESS_EVENT, release_pre, tick, NULL, "live.ViewportTick");
            if (scene_wanted()) scene_start();
            logf_("bl2/live: native bridge started (waits for a player pawn)");
            PhysXParLiquidPrewarm();                                    // the liquid preview's file checks, here instead of at the first goo
            return 0;
        } __except (EXCEPTION_EXECUTE_HANDLER) { }
    }
    logf_("bl2/live: the engine never appeared; native bridge off");
    return 0;
}
void par_bl2_live_start(void)
{
    HANDLE t = CreateThread(NULL, 0, start_thread, NULL, 0, NULL);
    if (t) CloseHandle(t);
}
