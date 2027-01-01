// par_census.cpp - opt-in, read-only census of how a game uses PhysX fluids (phase 0 of docs/SHARED_EFFECTS_BACKEND.md).
//
// par_census.txt next to the loader, or PXPAR_CENSUS=1, turns it on (the file may hold "snapshot <particles>", see below); an empty
// par_censustrace.txt turns it on recording a trace. It then
//   * wraps NxScene::fetchResults and, after each completed fetch and on the game's own thread, lists the scene's fluids;
//   * reads each new fluid's settings through its NxFluid getters and groups fluids with equal settings into types;
//   * tracks particle counts, which output buffers the game asked for, and how many particles are still or in contact;
//   * routes every NxFluid method of the core through a counting jump, so the report says which methods the game calls;
//   * counts the scene's actors and shapes by kind, and the triangles of its meshes (timed, and held to 1% of the run; the line
//     "noshapes" in the file or PXPAR_CENSUS_NOSHAPES=1 leaves the count out altogether, for a frame-rate run);
//   * with PXPAR_CENSUS_SNAPSHOT=<particles> (or that line in the file), writes a replay snapshot (ux_fluid_test replay) of the scene's heaviest moment
//     so far, unhobblex_census_snapshot.bin, once the scene holds that many particles;
//   * with PXPAR_CENSUS_TRACE=1 (or the line "trace" in the file), records a fluid trace, every fluid call in order, to unhobblex_fluid_trace.uxt
//     for minisim\ux_trace_replay.exe (par_trace.inl, ux_trace_format.h, docs/TRACE_REPLAY.md).
// Nothing is written into the simulation: getters only, and the counting jumps pass every call on unchanged.
// The report is unhobblex_census.txt next to the loader, rewritten every few seconds (a game closed by force still leaves one).
//
// Method numbers differ between PhysX versions. Each part runs only on the versions where minisim\census_check.ps1 has compared
// its output with a scene of known contents (the flags in layout() below; docs/SHARED_EFFECTS_BASELINES.md lists the results).
// PXPAR_CENSUS_UNCHECKED=1 runs the unchecked parts too: for the simulator only, a wrong method number can crash a game.
#define NOMINMAX
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <map>
#include <memory>
#include <vector>
#include "ux_fluid.h"
#include "ux_scene_link.h"
#include "ux_trace_format.h"
extern "C" {
#include "par_ctl.h"
void logf_(const char*, ...);
int par_log_exiting(void);
void* par_sdk(void);
unsigned par_sdk_version(void);
void par_census_poll(const char* dir);
void par_census_report(void);
}

// ---- counting jumps: one per NxFluid slot. "lock inc counter; jmp original" leaves the registers and the stack as the caller
// set them, so every calling convention and argument list passes through. -------------------------------------------------
enum { kMaxSlots = 128 };
extern "C" { volatile LONG ux_census_calls[kMaxSlots]; void* ux_census_orig[kMaxSlots]; }
#define UX_THUNK(k) static __declspec(naked) void census_thunk_##k() { __asm lock inc dword ptr ux_census_calls[4*k] __asm jmp dword ptr ux_census_orig[4*k] }
#define UX_NAME(k) (void*)census_thunk_##k,
#define UX_ROW(X,h) X(0x##h##0) X(0x##h##1) X(0x##h##2) X(0x##h##3) X(0x##h##4) X(0x##h##5) X(0x##h##6) X(0x##h##7) \
                    X(0x##h##8) X(0x##h##9) X(0x##h##a) X(0x##h##b) X(0x##h##c) X(0x##h##d) X(0x##h##e) X(0x##h##f)
#define UX_ALL(X) UX_ROW(X,0) UX_ROW(X,1) UX_ROW(X,2) UX_ROW(X,3) UX_ROW(X,4) UX_ROW(X,5) UX_ROW(X,6) UX_ROW(X,7)
UX_ALL(UX_THUNK)
static void* const kThunks[kMaxSlots] = { UX_ALL(UX_NAME) };

// ---- the no-particles experiment: PXPAR_NO_PARTICLES=1, or the line "noparticles" in par_census.txt. For timing only, and
// the one thing in this file that changes what the game gets: addParticles is passed a copy of the game's NxParticleData
// whose count pointer leads to a zero, so the core adds nothing and every fluid stays empty. Arguments, the return value and
// the stack are the core's own business, which keeps this independent of the version's signature. It gives the frame rate
// of a scene without any particle simulated or drawn: the ceiling for a faster particle backend. Particles from emitters
// (none of the games here uses one) are not affected, and neither are the few a fluid receives before its first
// fetchResults. Refused in Mafia II: APEX faults when the particles it added are not there.
static unsigned g_np_zero; static char g_np_copy[64][64]; static volatile LONG g_np_next;   // 64 bytes: sizeof(NxParticleData) in 2.8.4, the largest
extern "C" const void* __stdcall ux_census_empty_copy(const void* data) {
    char* c=g_np_copy[(unsigned)InterlockedIncrement(&g_np_next)&63];                     // the core reads it during the call only
    __try { memcpy(c,data,64); } __except (EXCEPTION_EXECUTE_HANDLER) { memset(c,0,64); }   // an older, shorter structure at the end of a page
    *(unsigned**)c=&g_np_zero; return c;                                                  // numParticlesPtr is the first member in every version
}
#define UX_DROP(k) static __declspec(naked) void census_drop_##k() { __asm lock inc dword ptr ux_census_calls[4*k] __asm push ecx __asm push dword ptr [esp+8] __asm call ux_census_empty_copy __asm pop ecx __asm mov dword ptr [esp+4],eax __asm jmp dword ptr ux_census_orig[4*k] }
UX_DROP(5) UX_DROP(9)                                               // addParticles: slot 5 in 2.8.0 to 2.8.4, slot 9 in 2.7.3

namespace {
using scene_link::call;
using ux_fluid::V3;
typedef ux_fluid::ParticleData PD;
typedef ux_fluid::IdData IDD;
typedef ux_fluid::PacketData PKD;

// NxFluid of the 2.8.4.4 headers, in declaration order (the destructor is slot 0).
const char* const kFluidNames[81] = {
    "~NxFluid","createEmitter","releaseEmitter","getNbEmitters","getEmitters","addParticles","removeAllParticles",
    "setParticlesWriteData","getParticlesWriteData","setParticleDeletionIdWriteData","getParticleDeletionIdWriteData",
    "setParticleCreationIdWriteData","getParticleCreationIdWriteData","getNumReserveParticles","setNumReserveParticles",
    "getCurrentParticleLimit","setCurrentParticleLimit","updateParticles","setFluidPacketData","getFluidPacketData",
    "getSimulationMethod","setSimulationMethod","getStiffness","setStiffness","getViscosity","setViscosity",
    "getSurfaceTension","setSurfaceTension","getDamping","setDamping","getFadeInTime","setFadeInTime",
    "getExternalAcceleration","setExternalAcceleration","getProjectionPlane","setProjectionPlane",
    "getCollisionMethod","setCollisionMethod","getRestitutionForStaticShapes","setRestitutionForStaticShapes",
    "getDynamicFrictionForStaticShapes","setDynamicFrictionForStaticShapes","getStaticFrictionForStaticShapes",
    "setStaticFrictionForStaticShapes","getAttractionForStaticShapes","setAttractionForStaticShapes",
    "getRestitutionForDynamicShapes","setRestitutionForDynamicShapes","getDynamicFrictionForDynamicShapes",
    "setDynamicFrictionForDynamicShapes","getStaticFrictionForDynamicShapes","setStaticFrictionForDynamicShapes",
    "getAttractionForDynamicShapes","setAttractionForDynamicShapes","setCollisionResponseCoefficient",
    "getCollisionResponseCoefficient","setFlag","getFlag","getScene","getMaxParticles","getKernelRadiusMultiplier",
    "getMotionLimitMultiplier","getCollisionDistanceMultiplier","getPacketSizeMultiplier","getRestParticlesPerMeter",
    "getRestDensity","getRestParticleDistance","getParticleMass","setGroup","getGroup","setGroupsMask","getGroupsMask",
    "getWorldBounds","loadFromDesc","saveToDesc","getPPUTime","setName","getName","getCompartment","getForceFieldMaterial",
    "setForceFieldMaterial" };
enum : unsigned { NONE=0xFFFF };                                 // a method this version does not have
struct FluidSlots {
    unsigned nb_emitters,write,deleted,created,reserve,limit,packets,method,stiffness,viscosity,surface,damping,fade_in,ext_acc,projection,collision,
             rest_static,dfric_static,sfric_static,attr_static,rest_dyn,dfric_dyn,sfric_dyn,attr_dyn,response,flag,max,kernel,motion,coll_dist,packet_mult,
             rest_ppm,rest_density,group,groups_mask,name,ff_material,count;
    const char* const* names;
};
// 2.8.0 to 2.8.4: the header order above. census_check.ps1 finds 81 entries and the same getters in every 2.8 core it has.
const FluidSlots kF28 = {3,8,10,12,13,15,19,20,22,24,26,28,30,32,34,36,38,40,42,44,46,48,50,52,55,57,59,60,61,62,63,64,65,69,71,77,79,81,kFluidNames};
// 2.7.3: 72 entries. Four implicit-screen-mesh methods follow getEmitters; absent are the current particle limit pair, surface
// tension, projection plane, static friction, getPPUTime and the force-field material. Read from the core with
// ux_census_test -probemap 72 -ver 0x02070300: each getter returns the value the test gave that setting, and no other does.
const char* g_names273[72];
const FluidSlots kF273 = {3,12,14,16,17,NONE,21,22,24,26,NONE,28,30,32,NONE,34,36,38,NONE,40,42,44,NONE,46,49,51,53,54,55,56,57,58,59,63,65,70,NONE,72,g_names273};
void names273() {
    static const char* const screen[4]={"createScreenSurfaceMesh","releaseScreenSurfaceMesh","getNbScreenSurfaceMeshes","getScreenSurfaceMeshes"};
    unsigned n=0;
    for (unsigned k=0;k<81;++k) {
        if (k==15 || k==16 || k==26 || k==27 || k==34 || k==35 || k==42 || k==43 || k==50 || k==51 || k==75 || k==79 || k==80) continue;
        g_names273[n++]=kFluidNames[k]; if (k==4) for (const char* e:screen) g_names273[n++]=e;
    }
}
enum : unsigned { SDK_NB_SCENES=6, SDK_GET_SCENE=7 };            // as par_prof.c: the same in every core the games use

// fetch / nb_fluids / fluids: NxScene slots. f: the NxFluid slots. sl: the scene, actor and shape slots (ux_scene_link.h).
// What census_check.ps1 has confirmed on this version: list (the fluid list), getters (the NxFluid slots), shapes (actors and
// shape kinds), meshes and convexes (their triangle counts), snapshot (every getter the scene link calls), forces
// (NxScene::getNbForceFields, slot 16).
struct Layout { const char* name; unsigned fetch,nb_fluids,fluids; const FluidSlots* f; scene_link::Slots sl; bool list,getters,shapes,meshes,convexes,snapshot,forces,trace; };
// trace: the trace recorder's scene slots (simulate = fetch - 2, createFluid = getNbFluids - 2, releaseFluid = getNbFluids - 1) and its
// NxFluid slots are checked on this version (ux_trace_replay.exe selftest).
enum : unsigned { SCENE_NB_FORCE_FIELDS=16 };

struct Key {                                                      // fluids with equal keys are one type (compared bytewise: 4-byte fields only)
    unsigned max_particles,method,collision,flags,packet_mult,group,outputs,reserve;
    float rest_ppm,rest_density,kernel,motion,coll_dist,stiffness,viscosity,damping,surface,fade_in,ext[3],rest_static,dfric_static,rest_dyn,dfric_dyn;
};
struct Type {
    Key key; char name[40]; unsigned instances,live,peak_live,peak_particles,peak_emitters,limit_min,strides[7]; bool packets,created,deleted;
    unsigned long long particle_sum,samples,sampled,still,slow,contact,still_contact;
};
struct Live { void* fluid; unsigned type,scene,last_fetch,peak; };
struct Shapes {
    unsigned done,actors,dynamic_actors,shapes,kind[2][8],unknown_kind,triggers,no_collision,no_fluid,drains;
    unsigned long long mesh_tris[2],convex_tris[2];
};
struct SceneRec {
    void* scene; unsigned fetches,fluids_now,fluids_peak,particles_now,particles_peak; DWORD last_fetch;
    unsigned long long particle_sum,busy_fetches; DWORD last_shapes; unsigned actors_counted,force_fields,force_fields_most; Shapes shapes,most;
    unsigned shape_counts; double shape_ms,shape_ms_longest,shape_ms_last;   // what counting the shapes cost the game's own thread
};
enum { kTypes=256, kLive=1024, kScenes=16 };

Layout g_layout; const Layout* L; const FluidSlots* F; char g_dir[MAX_PATH]; volatile LONG g_state;   // 0 waiting for a scene, 1 running, 2 off
bool g_unchecked,g_no_particles,g_no_shapes,g_trace; unsigned g_snapshot_min,g_trace_observe=60; const char* g_where="";
void trace_wrap(void** vt);   // par_trace.inl: the recorded NxFluid slots
unsigned g_snap_particles,g_snaps;                              // of the whole run, not of one scene: a benchmark that loops makes a new scene per loop,
                                                               // and a later loop must not replace the snapshot of a heavier one
CRITICAL_SECTION g_lock;
typedef int (__fastcall *FetchFn)(void*,void*,int,int,unsigned*);
FetchFn g_orig_fetch;
HMODULE g_core;                                                   // the PhysX core: the module holding the scene's method table
void** g_fluid_vt; unsigned g_fluid_slots,g_other_vtables,g_types_n,g_scenes_n,g_dropped; DWORD g_last_write,g_started;
Type g_types[kTypes]; Live g_live[kLive]; SceneRec g_scenes[kScenes];
// One row a second since the census started: frames presented so far (par_fps.c counts them), particles alive in all scenes,
// addParticles calls so far. Two runs of one benchmark can then be laid side by side, with and without particles.
enum : unsigned { kSeconds=1800 };
struct Second { unsigned frames,particles,adds; } g_seconds[kSeconds]; unsigned g_seconds_n;

bool list_ok() { return L->list || g_unchecked; }
bool getters_ok() { return L->getters || g_unchecked; }
bool shapes_ok() { return (L->shapes || g_unchecked) && !g_no_shapes; }
bool meshes_ok(unsigned type) { return (type==scene_link::SHAPE_MESH?L->meshes:L->convexes) || g_unchecked; }
bool forces_ok() { return L->forces || g_unchecked; }
bool snapshot_ok() { return (L->list && L->getters && L->snapshot) || g_unchecked; }

// The census's own calls go to the original methods, so the counts are the game's alone.
void* fslot(void* fluid,unsigned slot) { void** vt=*(void***)fluid; return vt==g_fluid_vt && slot<g_fluid_slots?ux_census_orig[slot]:vt[slot]; }
template<class R,class... A> R fcall(void* fluid,unsigned slot,A... a) { return ((R(__thiscall*)(void*,A...))fslot(fluid,slot))(fluid,a...); }
// 0 where the version has no such setting, or where the core keeps none and returns whatever is in the register (seen: static
// friction on 2.8.3.37 gives 3e-29).
float ffloat(void* fluid,unsigned slot) { if (slot==NONE) return 0; const float v=fcall<float>(fluid,slot); return v>1e-6f && v<1e6f?v:0; }

bool core_code(void* p,HMODULE core) {
    MEMORY_BASIC_INFORMATION mi;
    if (!p || !VirtualQuery(p,&mi,sizeof(mi)) || mi.AllocationBase!=(void*)core) return false;
    return mi.State==MEM_COMMIT && (mi.Protect&(PAGE_EXECUTE|PAGE_EXECUTE_READ|PAGE_EXECUTE_READWRITE|PAGE_EXECUTE_WRITECOPY))!=0;
}
HMODULE module_of(void* p) {
    HMODULE m=nullptr;
    return GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,(LPCSTR)p,&m)?m:nullptr;
}

// The core's NxFluid method table, changed in place once: every fluid of the core shares it. Each write is one pointer.
void install_thunks(void* fluid) {
    void** vt=*(void***)fluid; HMODULE core=g_core;
    if (g_fluid_vt) { if (vt!=g_fluid_vt) ++g_other_vtables; return; }
    if (!core || module_of(vt)!=core || !core_code(vt[0],core)) { ++g_other_vtables; return; }   // a fluid of ours, or one an adapter wrapped
    unsigned n=0; while (n<F->count && core_code(vt[n],core)) ++n;
    if (n!=F->count) { logf_("census: the fluid method table has %u code entries, %u expected - calls are not counted",n,F->count); g_fluid_vt=vt; g_fluid_slots=0; return; }
    DWORD old; if (!VirtualProtect(vt,n*sizeof(void*),PAGE_READWRITE,&old)) { logf_("census: cannot change the fluid method table - calls are not counted"); g_fluid_vt=vt; g_fluid_slots=0; return; }
    for (unsigned k=0;k<n;++k) ux_census_orig[k]=vt[k];
    g_fluid_vt=vt; g_fluid_slots=n;                               // from here our own calls skip the counters
    for (unsigned k=0;k<n;++k) vt[k]=kThunks[k];
    if (g_trace) trace_wrap(vt);
    if (g_no_particles) { if (F==&kF273) vt[9]=(void*)census_drop_9; else vt[5]=(void*)census_drop_5; logf_("census: *** NO-PARTICLES EXPERIMENT: addParticles adds nothing (timing only) ***"); }
    VirtualProtect(vt,n*sizeof(void*),old,&old);
    logf_("census: counting calls of %u NxFluid methods (table at core+0x%X)",n,(unsigned)((char*)vt-(char*)core));
}

unsigned read_flags(void* f) { unsigned v=0; for (unsigned b=0;b<7;++b) if (fcall<int>(f,F->flag,1u<<b)!=0) v|=1u<<b; return v; }
unsigned outputs_of(const PD& d) { return (d.pos?1u:0)|(d.vel?2u:0)|(d.life?4u:0)|(d.density?8u:0)|(d.id?16u:0)|(d.flags?32u:0)|(d.normal?64u:0); }

unsigned type_of(void* f) {
    Key k; memset(&k,0,sizeof(k)); PD pd{}; char name[40]={0}; unsigned limit=0; bool packets=false,created=false,deleted=false;
    if (getters_ok()) {
        g_where="reading a fluid's settings";
        fcall<PD*>(f,F->write,&pd);
        k.max_particles=fcall<unsigned>(f,F->max); k.method=fcall<unsigned>(f,F->method); k.collision=fcall<unsigned>(f,F->collision); k.flags=read_flags(f);
        k.packet_mult=fcall<unsigned>(f,F->packet_mult); k.group=fcall<unsigned>(f,F->group)&0xFFFF; k.outputs=outputs_of(pd); k.reserve=fcall<unsigned>(f,F->reserve);
        k.rest_ppm=fcall<float>(f,F->rest_ppm); k.rest_density=fcall<float>(f,F->rest_density); k.kernel=fcall<float>(f,F->kernel); k.motion=fcall<float>(f,F->motion);
        k.coll_dist=fcall<float>(f,F->coll_dist); k.stiffness=fcall<float>(f,F->stiffness); k.viscosity=fcall<float>(f,F->viscosity); k.damping=fcall<float>(f,F->damping);
        k.surface=ffloat(f,F->surface); k.fade_in=fcall<float>(f,F->fade_in);
        V3 e{0,0,0}; fcall<V3*>(f,F->ext_acc,&e); k.ext[0]=e.x; k.ext[1]=e.y; k.ext[2]=e.z;
        k.rest_static=fcall<float>(f,F->rest_static); k.dfric_static=fcall<float>(f,F->dfric_static); k.rest_dyn=fcall<float>(f,F->rest_dyn); k.dfric_dyn=fcall<float>(f,F->dfric_dyn);
        limit=F->limit==NONE?k.max_particles:fcall<unsigned>(f,F->limit);
        PKD pk{}; fcall<PKD*>(f,F->packets,&pk); packets=pk.packets!=nullptr;
        IDD ids{}; fcall<IDD*>(f,F->created,&ids); created=ids.ids!=nullptr; IDD del{}; fcall<IDD*>(f,F->deleted,&del); deleted=del.ids!=nullptr;
        const char* nm=fcall<const char*>(f,F->name); if (nm && !IsBadStringPtrA(nm,sizeof(name)-1)) strncpy(name,nm,sizeof(name)-1);
        g_where="";
    }
    for (unsigned i=0;i<g_types_n;++i) if (!memcmp(&g_types[i].key,&k,sizeof(k))) { if (limit<g_types[i].limit_min) g_types[i].limit_min=limit; return i; }
    if (g_types_n==kTypes) { ++g_dropped; return kTypes-1; }
    Type& t=g_types[g_types_n]; memset(&t,0,sizeof(t)); t.key=k; memcpy(t.name,name,sizeof(name)); t.limit_min=limit; t.packets=packets; t.created=created; t.deleted=deleted;
    t.strides[0]=pd.pos_stride; t.strides[1]=pd.vel_stride; t.strides[2]=pd.life_stride; t.strides[3]=pd.density_stride; t.strides[4]=pd.id_stride; t.strides[5]=pd.flags_stride; t.strides[6]=pd.normal_stride;
    return g_types_n++;
}

// Still: slower than one rest spacing a second (at 60 steps a second, under 0.02 spacings a step). Slow: under ten.
void sample_motion(Type& t,const PD& d,unsigned n) {
    if (!d.vel || d.vel_stride<12 || !n || !(t.key.rest_ppm>0)) return;
    const float s1=1/(t.key.rest_ppm*t.key.rest_ppm),s10=100*s1; const unsigned step=n>256?n/256:1;
    for (unsigned i=0;i<n;i+=step) {
        const float* v=(const float*)((const char*)d.vel+(size_t)i*d.vel_stride); const float v2=v[0]*v[0]+v[1]*v[1]+v[2]*v[2];
        const unsigned fl=d.flags && d.flags_stride>=4?*(const unsigned*)((const char*)d.flags+(size_t)i*d.flags_stride):0;
        const bool hit=(fl&3)!=0,still=v2<s1;
        ++t.sampled; if (still) ++t.still; if (v2<s10) ++t.slow; if (hit) ++t.contact; if (hit && still) ++t.still_contact;
    }
}

void count_shapes(void* scene,SceneRec& s) {
    const scene_link::Slots& k=L->sl; Shapes c; memset(&c,0,sizeof(c)); g_where="counting shapes";
    const unsigned n=call<unsigned>(scene,k.scene_nb_actors); if (n>500000) { g_where=""; return; }
    void** actors=n?call<void**>(scene,k.scene_actors):nullptr; c.actors=n;
    for (unsigned a=0;a<n && actors;++a) {
        void* actor=actors[a]; const unsigned dyn=call<bool>(actor,k.actor_dynamic)?1u:0u; c.dynamic_actors+=dyn;
        const unsigned ns=call<unsigned>(actor,k.actor_nb_shapes); if (ns>65536) continue;
        void* const* shapes=ns?call<void* const*>(actor,k.actor_shapes):nullptr;
        for (unsigned i=0;i<ns && shapes;++i) {
            void* sh=shapes[i]; ++c.shapes; const unsigned type=call<unsigned>(sh,k.shape_type);
            if (type>7) { ++c.unknown_kind; continue; }
            ++c.kind[dyn][type];
            if (call<int>(sh,k.shape_flag,(unsigned)(scene_link::SF_TRIGGER_ON_ENTER|scene_link::SF_TRIGGER_ON_LEAVE|scene_link::SF_TRIGGER_ON_STAY))) ++c.triggers;
            if (call<int>(sh,k.shape_flag,(unsigned)scene_link::SF_DISABLE_COLLISION)) ++c.no_collision;
            if (call<int>(sh,k.shape_flag,(unsigned)scene_link::SF_FLUID_DISABLE_COLLISION)) ++c.no_fluid;
            if (call<int>(sh,k.shape_flag,(unsigned)scene_link::SF_FLUID_DRAIN)) ++c.drains;
            if ((type==scene_link::SHAPE_MESH || type==scene_link::SHAPE_CONVEX) && meshes_ok(type)) {
                void* mesh=call<void*>(sh,type==scene_link::SHAPE_MESH?k.mesh:k.convex);
                const unsigned tris=mesh?call<unsigned>(mesh,k.mesh_count,0u,(unsigned)scene_link::ARRAY_TRIANGLES):0;
                (type==scene_link::SHAPE_MESH?c.mesh_tris:c.convex_tris)[dyn]+=tris;
            }
        }
    }
    c.done=1; s.shapes=c; s.actors_counted=n; if (c.shapes>=s.most.shapes) s.most=c; g_where="";
}

ux_fluid::Config read_config(void* f,V3 gravity) {
    ux_fluid::Config c; c.gravity=gravity; if (g_ctl->game==PC_GAME_BL2) c.max_packets=78;
    c.max_particles=fcall<unsigned>(f,F->max); c.reserve=fcall<unsigned>(f,F->reserve); c.packet_mult=fcall<unsigned>(f,F->packet_mult);
    c.method=fcall<unsigned>(f,F->method); c.collision_method=fcall<unsigned>(f,F->collision); c.flags=read_flags(f);
    c.rest_ppm=fcall<float>(f,F->rest_ppm); c.rest_density=fcall<float>(f,F->rest_density); c.kernel_mult=fcall<float>(f,F->kernel); c.motion_mult=fcall<float>(f,F->motion);
    c.coll_dist_mult=fcall<float>(f,F->coll_dist); c.stiffness=fcall<float>(f,F->stiffness); c.viscosity=fcall<float>(f,F->viscosity); c.surface=ffloat(f,F->surface);
    c.damping=fcall<float>(f,F->damping); c.fade_in=fcall<float>(f,F->fade_in); fcall<V3*>(f,F->ext_acc,&c.ext_acc); if (F->projection!=NONE) fcall<ux_fluid::Plane*>(f,F->projection,&c.projection);
    c.rest_static=fcall<float>(f,F->rest_static); c.dfric_static=fcall<float>(f,F->dfric_static); c.sfric_static=ffloat(f,F->sfric_static); c.attr_static=fcall<float>(f,F->attr_static);
    c.rest_dyn=fcall<float>(f,F->rest_dyn); c.dfric_dyn=fcall<float>(f,F->dfric_dyn); c.sfric_dyn=ffloat(f,F->sfric_dyn); c.attr_dyn=fcall<float>(f,F->attr_dyn);
    c.response=fcall<float>(f,F->response); c.group=(uint16_t)fcall<unsigned>(f,F->group); fcall<ux_fluid::GroupsMask*>(f,F->groups_mask,&c.groups);
    if (F->ff_material!=NONE) c.ff_material=(uint16_t)fcall<unsigned>(f,F->ff_material);
    return c;                                                     // the buffer pointers stay empty: a replay brings its own
}

// The scene's level geometry and its fluids' particles, in the format ux_fluid_test replay reads (ux_fluid_host.inl writes
// the same for our own fluids). Fluids of the two collision groups holding the most particles are kept: each group is one
// copy of the level.
void snapshot(void* scene,SceneRec& s,unsigned total) {
    g_where="writing a snapshot";
    try {
        struct Item { ux_fluid::Config cfg; uint32_t limit,n; PD pd; };
        std::vector<Item> items; std::map<uint16_t,unsigned> load;
        const unsigned nf=call<unsigned>(scene,L->nb_fluids); void** list=nf?call<void**>(scene,L->fluids):nullptr;
        V3 g{0,0,0}; call<void>(scene,L->sl.scene_gravity,&g);
        for (unsigned i=0;i<nf && list;++i) {
            Item it; fcall<PD*>(list[i],F->write,&it.pd); it.n=it.pd.count?*it.pd.count:0; if (!it.n || !it.pd.pos) continue;
            it.cfg=read_config(list[i],g); it.limit=F->limit==NONE?it.cfg.max_particles:fcall<unsigned>(list[i],F->limit); if (it.n>it.cfg.max_particles) continue;
            load[it.cfg.group]+=it.n; items.push_back(it);
        }
        if (items.empty()) { g_where=""; return; }
        std::vector<uint16_t> groups;
        for (int pick=0;pick<2 && !load.empty();++pick) {
            auto best=load.begin(); for (auto it=load.begin();it!=load.end();++it) if (it->second>best->second) best=it;
            groups.push_back(best->first); load.erase(best);
        }
        char path[MAX_PATH*2]; snprintf(path,sizeof(path),"%sunhobblex_census_snapshot.bin",g_dir);
        FILE* f=fopen(path,"wb"); if (!f) { logf_("census: cannot write the snapshot %s",path); g_where=""; return; }
        auto put=[&](const void* p,size_t bytes) { if (bytes) fwrite(p,1,bytes,f); };
        auto u32=[&](uint32_t v) { put(&v,4); };
        put("UXR2",4); u32((uint32_t)groups.size()); unsigned tris=0,shapes=0;
        for (uint16_t group:groups) {
            scene_link::Link link(scene,L->sl,group); link.rebuild();
            const ux_fluid::World& w=link.world; u32(group);
            u32((uint32_t)w.verts.size()); put(w.verts.data(),w.verts.size()*sizeof(V3));
            u32((uint32_t)w.tris.size()); put(w.tris.data(),w.tris.size()*4);
            u32((uint32_t)w.shapes.size()); put(w.shapes.data(),w.shapes.size()*sizeof(ux_fluid::Shape));
            tris+=(unsigned)(w.tris.size()/3); shapes+=(unsigned)w.shapes.size();
        }
        uint32_t kept=0,particles=0;
        for (const Item& it:items) for (uint16_t group:groups) if (it.cfg.group==group) ++kept;
        u32(kept);
        for (const Item& it:items) {
            bool in=false; for (uint16_t group:groups) in|=it.cfg.group==group; if (!in) continue;
            u32(it.cfg.group); put(&it.cfg,ux_fluid::kSnapshotConfigBytes); u32(it.limit); u32(it.n); particles+=it.n;   // UXR2: the Config bytes it always held
            for (uint32_t k=0;k<it.n;++k) {
                V3 x=*(const V3*)((const char*)it.pd.pos+(size_t)k*it.pd.pos_stride),v{0,0,0}; float life=0;
                if (it.pd.vel) v=*(const V3*)((const char*)it.pd.vel+(size_t)k*it.pd.vel_stride);
                if (it.pd.life) life=*(const float*)((const char*)it.pd.life+(size_t)k*it.pd.life_stride);
                put(&x,12); put(&v,12); put(&life,4);
            }
        }
        const long size=ftell(f); fclose(f); g_snap_particles=total; ++g_snaps;
        logf_("census: snapshot %s (%.1f MB): %u fluids, %u particles, %u triangles, %u shapes",path,size/1048576.0,kept,particles,tris,shapes);
    } catch (const std::exception& e) { logf_("census: snapshot failed: %s",e.what()); g_snaps=99; }
    g_where="";
}

#include "par_trace.inl"
void trace_wrap(void** vt) { trace::wrap_fluid_slots(vt); }
void trace_finish(void*) { trace::finish(); }

void write_report(bool last) {
    char path[MAX_PATH*2],exe[MAX_PATH]; snprintf(path,sizeof(path),"%sunhobblex_census.txt",g_dir);
    FILE* f=fopen(path,"w"); if (!f) return;
    GetModuleFileNameA(nullptr,exe,MAX_PATH); const char* base=strrchr(exe,'\\'); base=base?base+1:exe;
    fprintf(f,"UnhobbleX fluid census 1%s\n",last?" (final)":"");
    fprintf(f,"game %u, %s, PhysX SDK 0x%08X, interface %s\n",g_ctl->game,base,par_sdk_version(),L->name);
    fprintf(f,"parts: fluid list %s, fluid settings %s, shapes %s, mesh triangles %s, convex triangles %s, snapshot %s%s; running %.0f s\n",list_ok()?"on":"off",
            getters_ok()?"on":"off",g_no_shapes?"switched off for this run":shapes_ok()?"on":"off",meshes_ok(scene_link::SHAPE_MESH)?"on":"off",meshes_ok(scene_link::SHAPE_CONVEX)?"on":"off",
            !g_snapshot_min?"not asked for":snapshot_ok()?"on":"off",g_unchecked?" (unchecked parts forced on)":"",(GetTickCount()-g_started)/1000.0);
    if (g_trace || trace::records) fprintf(f,"fluid trace: %s, %u records, %.1f MB written, %u fluids, %u notes, %u faults (unhobblex_fluid_trace.uxt)\n",trace::on?"recording":"stopped",
            trace::records,(trace::written+trace::buf.size())/1048576.0,trace::fluids_seen,trace::notes,trace::faults);
    if (g_no_particles) fprintf(f,"NO-PARTICLES EXPERIMENT: addParticles added nothing. The fluids below are empty by our doing, not the game's.\n");
    for (unsigned i=0;i<g_scenes_n;++i) {
        const SceneRec& s=g_scenes[i];
        fprintf(f,"\nscene %u: %u fetches; fluids now %u, most %u; particles now %u, most %u, mean %.0f over the %llu fetches that had any\n",i,s.fetches,s.fluids_now,
                s.fluids_peak,s.particles_now,s.particles_peak,s.busy_fetches?(double)s.particle_sum/s.busy_fetches:0.0,s.busy_fetches);
        const Shapes& c=s.most;
        if (c.done) {
            static const char* const kind[8]={"plane","sphere","box","capsule","wheel","convex","mesh","heightfield"};
            fprintf(f,"  actors %u (%u dynamic), shapes %u (most seen)\n",c.actors,c.dynamic_actors,c.shapes);
            for (int d=0;d<2;++d) { fprintf(f,"  %s shapes:",d?"dynamic":"static"); for (int k=0;k<8;++k) if (c.kind[d][k]) fprintf(f," %s %u",kind[k],c.kind[d][k]); fprintf(f,"\n"); }
            fprintf(f,"  mesh triangles: static %llu, dynamic %llu; convex triangles: static %llu, dynamic %llu\n",c.mesh_tris[0],c.mesh_tris[1],c.convex_tris[0],c.convex_tris[1]);
            fprintf(f,"  triggers %u, collision off %u, fluid collision off %u, drains %u, unknown kind %u\n",c.triggers,c.no_collision,c.no_fluid,c.drains,c.unknown_kind);
            fprintf(f,"  counted %u times: %.1f ms of the game's thread in all, longest %.1f ms\n",s.shape_counts,s.shape_ms,s.shape_ms_longest);
        }
        if (g_no_shapes) fprintf(f,"  shapes and force fields: not counted in this run\n");
        else if (forces_ok()) fprintf(f,"  force fields now %u, most %u\n",s.force_fields,s.force_fields_most); else fprintf(f,"  force fields: not read on this version\n");
    }
    fprintf(f,"\nfluid types: %u%s\n",g_types_n,g_dropped?" (table full: later types were merged into the last)":"");
    for (unsigned i=0;i<g_types_n;++i) {
        const Type& t=g_types[i]; const Key& k=t.key;
        fprintf(f,"type %u \"%s\": %u created, most alive %u; particles most %u, mean %.0f; emitters most %u\n",i,t.name,t.instances,t.peak_live,t.peak_particles,
                t.samples?(double)t.particle_sum/t.samples:0.0,t.peak_emitters);
        if (!getters_ok()) continue;
        fprintf(f,"  maxParticles %u (lowest current limit %u, reserve %u), method %u (1 SPH, 2 no interaction, 4 mixed), collision %u (1 static, 2 dynamic), flags 0x%X (4 two-way, 8 enabled, 16 hardware, 32 priority, 64 projected), group %u\n",
                k.max_particles,t.limit_min,k.reserve,k.method,k.collision,k.flags,k.group);
        fprintf(f,"  per metre %.3f, density %.1f, kernel %.2f, motion limit %.2f, collision distance %.3f, packet size %u, stiffness %.2f, viscosity %.2f, damping %.3f, surface tension %.2f, fade-in %.2f\n",
                k.rest_ppm,k.rest_density,k.kernel,k.motion,k.coll_dist,k.packet_mult,k.stiffness,k.viscosity,k.damping,k.surface,k.fade_in);
        fprintf(f,"  acceleration (%.2f, %.2f, %.2f); static shapes: restitution %.2f, friction %.2f; dynamic shapes: restitution %.2f, friction %.2f\n",
                k.ext[0],k.ext[1],k.ext[2],k.rest_static,k.dfric_static,k.rest_dyn,k.dfric_dyn);
        static const char* const out[7]={"position","velocity","lifetime","density","id","flags","normal"};
        fprintf(f,"  buffers the game reads:"); for (int b=0;b<7;++b) if (k.outputs>>b&1) fprintf(f," %s/%u",out[b],t.strides[b]);
        fprintf(f,"%s%s%s\n",t.packets?"; packets":"",t.created?"; created ids":"",t.deleted?"; deleted ids":"");
        if (t.sampled) {
            fprintf(f,"  of %llu sampled particles: still %.1f%%, slow %.1f%%",t.sampled,100.0*t.still/t.sampled,100.0*t.slow/t.sampled);
            if (k.outputs>>5&1) fprintf(f,", in contact %.1f%%, still and in contact %.1f%%\n",100.0*t.contact/t.sampled,100.0*t.still_contact/t.sampled);
            else fprintf(f,"; the game asks for no particle flags, so contact is not known\n");
        }
    }
    fprintf(f,"\nIn contact: flagged by PhysX as colliding with a static or dynamic shape in that step.\n");
    fprintf(f,"Kernel, motion limit and collision distance are multiples of the rest spacing (1 / per metre).\n");
    fprintf(f,"\nNxFluid calls (%u methods counted%s). The game's, plus the core's own through the same table\n(seen: one getNbEmitters and one getEmitters for each fluid it releases):\n",
            g_fluid_slots,g_other_vtables?"; fluids of another class were seen and not counted":"");
    for (unsigned k=0;k<g_fluid_slots;++k) if (ux_census_calls[k]) fprintf(f,"  %3u %-38s %ld\n",k,F->names[k],(long)ux_census_calls[k]);
    const unsigned secs=g_seconds_n;
    if (secs>1) {
        fprintf(f,"\nEach second since the census started: frames presented / particles alive / addParticles calls (ten seconds a row)\n");
        for (unsigned i=1;i<secs;++i) {
            if (i%10==1) fprintf(f,"%5u s:",i-1);
            fprintf(f," %u/%u/%u",g_seconds[i].frames-g_seconds[i-1].frames,g_seconds[i].particles,g_seconds[i].adds-g_seconds[i-1].adds);
            if (i%10==0 || i+1==secs) fprintf(f,"\n");
        }
    }
    fclose(f);
}

void after_fetch(void* scene) {
    SceneRec* s=nullptr;
    for (unsigned i=0;i<g_scenes_n;++i) if (g_scenes[i].scene==scene) s=&g_scenes[i];
    if (!s) { if (g_scenes_n==kScenes) return; s=&g_scenes[g_scenes_n++]; memset(s,0,sizeof(*s)); s->scene=scene; }
    const unsigned fetch=++s->fetches,index=(unsigned)(s-g_scenes); unsigned total=0,nf=0;
    if (list_ok()) {
        g_where="listing the scene's fluids";
        nf=call<unsigned>(scene,L->nb_fluids);
        if (nf>4096) { logf_("census: getNbFluids returned %u - census off",nf); g_state=2; return; }
        void** list=nf?call<void**>(scene,L->fluids):nullptr;
        for (unsigned i=0;i<nf && list;++i) {
            void* f=list[i]; if (!f) continue;
            install_thunks(f);
            Live* l=nullptr,*spare=nullptr;
            for (Live& c:g_live) { if (c.fluid==f && c.scene==index) { l=&c; break; } if (!c.fluid && !spare) spare=&c; }
            if (!l) {                                              // a fluid not there at the last fetch: new, even at an address used before
                if (!spare) { ++g_dropped; continue; }
                const unsigned t=type_of(f); l=spare; l->fluid=f; l->scene=index; l->type=t; l->peak=0;
                Type& ty=g_types[t]; ++ty.instances; if (++ty.live>ty.peak_live) ty.peak_live=ty.live;
            }
            l->last_fetch=fetch;
            if (!getters_ok()) continue;
            g_where="reading a fluid's particle count";
            Type& ty=g_types[l->type]; PD pd{}; fcall<PD*>(f,F->write,&pd);
            const unsigned n=pd.count?*pd.count:0; if (n>ty.key.max_particles) continue;
            total+=n; if (n>l->peak) l->peak=n; if (n>ty.peak_particles) ty.peak_particles=n; ty.particle_sum+=n; ++ty.samples;
            if (fetch%16==(unsigned)(l-g_live)%16) {
                const unsigned e=fcall<unsigned>(f,F->nb_emitters); if (e>ty.peak_emitters && e<100000) ty.peak_emitters=e;
                g_where="sampling particle velocities"; sample_motion(ty,pd,n);
            }
        }
        for (Live& c:g_live) if (c.fluid && c.scene==index && c.last_fetch!=fetch) { --g_types[c.type].live; c.fluid=nullptr; }
        g_where="";
    }
    s->fluids_now=nf; if (nf>s->fluids_peak) s->fluids_peak=nf;
    s->particles_now=total; s->last_fetch=GetTickCount(); if (total>s->particles_peak) s->particles_peak=total;
    if (total) { s->particle_sum+=total; ++s->busy_fetches; }
    const DWORD now=GetTickCount();
    if (shapes_ok()) {                                              // levels stream in: count again when the number of actors has changed
        // A count runs on the game's own thread, so it is timed and the report says what it cost. Measured 2026-12-12 in Borderlands 2's
        // Fridge (4,845 shapes): 0.4 to 0.5 ms a count. The next count waits 100 times as long as the last one took, and at least a
        // second, so counting costs at most 1% of the run whatever a level holds.
        const DWORD wait=(DWORD)(s->shape_ms_last*100);
        bool due=!s->last_shapes || now-s->last_shapes>(wait>30000?wait:30000);
        if (!due && now-s->last_shapes>(wait>1000?wait:1000)) { g_where="counting actors"; due=call<unsigned>(scene,L->sl.scene_nb_actors)!=s->actors_counted; g_where=""; }
        if (due) {
            LARGE_INTEGER t0,t1,hz; QueryPerformanceCounter(&t0);
            count_shapes(scene,*s); s->last_shapes=now|1;
            QueryPerformanceCounter(&t1); QueryPerformanceFrequency(&hz);
            s->shape_ms_last=1000.0*(double)(t1.QuadPart-t0.QuadPart)/(double)hz.QuadPart; s->shape_ms+=s->shape_ms_last; ++s->shape_counts;
            if (s->shape_ms_last>s->shape_ms_longest) s->shape_ms_longest=s->shape_ms_last;
            if (forces_ok()) { g_where="counting force fields"; const unsigned n=call<unsigned>(scene,(unsigned)SCENE_NB_FORCE_FIELDS); g_where=""; if (n<100000) { s->force_fields=n; if (n>s->force_fields_most) s->force_fields_most=n; } }
        }
    }
    if (g_snapshot_min && snapshot_ok() && total>=g_snapshot_min && g_snaps<6 && total>=g_snap_particles+g_snap_particles/2)
        snapshot(scene,*s,total);
    if (now-g_last_write>5000) { g_last_write=now; write_report(false); }
}

void guarded(void* scene) {                                        // structured exceptions only: no C++ objects in this function
    EnterCriticalSection(&g_lock);
    __try { if (g_state==1) after_fetch(scene); }
    __except (EXCEPTION_EXECUTE_HANDLER) { g_state=2; logf_("census: exception %08lX while %s - census off",GetExceptionCode(),g_where[0]?g_where:"reading the scene"); }
    LeaveCriticalSection(&g_lock);
}

int __fastcall hook_fetch(void* scene,void* edx,int status,int block,unsigned* err) {
    const bool rec=trace::on; if (rec) EnterCriticalSection(&g_lock);   // recording: nothing reaches the core while it fetches (par_trace.inl)
    const int r=g_orig_fetch(scene,edx,status,block,err);
    if ((r&0xFF) && g_state==1) guarded(scene);                    // a poll that returned false left the scene simulating: nothing may be read
    if (rec) { if (r&0xFF) trace::after_fetch(scene); LeaveCriticalSection(&g_lock); }
    return r;
}

// Which interface this game's core has. Checked on (census_check.ps1, 2026-12-12): Borderlands 2's core; Arkham City's; 2.8.3 as
// shipped with Mafia II (2.8.3.37), Metro 2033 (2.8.3.31) and Metro Last Light (2.8.3.43), and the 2024 runtime; 2.8.1.33 (Arkham
// Asylum) and 2.8.1.51; 2.8.0.7 (Mirror's Edge) and the 2.8.0 runtime; 2.7.3 (Cryostasis).
bool layout(unsigned ver,unsigned game) {
    Layout& l=g_layout; l=Layout{}; l.fetch=142; l.nb_fluids=128; l.fluids=129; l.f=&kF28;
    const bool v28=ver>>16==0x0208;
    if (v28 && game==PC_GAME_BL2) { l.name="2.8.4.6, Borderlands 2 (one more NxScene method before createFluid)"; l.fetch=143; l.nb_fluids=129; l.fluids=130; }
    else if (ver>>8==0x020804) {                                  // another 2.8.4 build: NxScene not known
        if (game==PC_GAME_ARKHAM_CITY) l.name="2.8.4, Arkham City (the 2.8.4.4 headers)";
        else if (game==PC_GAME_ALICE) l.name="2.8.4.4, Alice: Madness Returns (the 2.8.4.4 headers, as Arkham City)";
        else return false;
    }
    else if (ver>>8==0x020803) l.name="2.8.3";
    else if (ver>>8==0x020801) l.name="2.8.1";
    else if (ver>>8==0x020800) l.name="2.8.0";
    else if (ver>>8==0x020703) {
        // NxScene: 18 force-field methods fewer before createMaterial, 22 fewer before createFluid (minisim.cpp). NxShape: no
        // nonInteractingCompartmentTypes pair, so each shape class's own methods sit two lower.
        l.name="2.7.3"; l.fetch=124; l.nb_fluids=106; l.fluids=107; l.f=&kF273; names273();
        l.sl.masks=false; l.sl.scene_group_flag=30; l.sl.scene_nb_actors=45; l.sl.scene_actors=46;
        l.sl.sphere_radius=38; l.sl.box_dims=38; l.sl.plane=39; l.sl.capsule_radius=39; l.sl.capsule_height=41; l.sl.mesh=39; l.sl.convex=39;
        // The simulator cannot build a capsule or a convex on 2.7.3 yet, so their getters (two lower by the same rule) are not
        // confirmed: no convex triangle counts and no snapshot there.
        l.list=l.getters=l.shapes=l.meshes=true;
        return true;
    }
    else return false;
    l.list=l.getters=l.shapes=l.meshes=l.convexes=l.snapshot=true;
    l.forces=ver>=0x02080400;                                     // the test can build a force field only where the 2.8.4 headers' descriptors fit: not on 2.8.3 or older
    // 2.8.4: Alice and Borderlands 2, 2.8.0: Mirror's Edge's two cores (their trace selftests, 2026-12-19)
    l.trace=ver>>8==0x020803 || ver>>8==0x020801 || ver>>8==0x020800 || (ver>>8==0x020804 && (game==PC_GAME_ALICE || game==PC_GAME_BL2));   // 2.8.1: Arkham Asylum's three cores (ux_trace_replay selftest, 2026-12-18)
    l.sl.hf_on=l.trace;                                            // static heightfields in the trace's level: checked where the trace is (its selftest has one)   // checked on Last Light's 2.8.3.43, Alice's 2.8.4.4 and Arkham Asylum's 2.8.1.33, .51 and .58 (ux_trace_replay selftest); the slot rule fits every 2.8 layout above
    return true;
}

bool install(void* sdk) {                                          // false: no scene yet, ask again
    void** svt=*(void***)sdk;
    const unsigned n=((unsigned(__fastcall*)(void*,void*))svt[SDK_NB_SCENES])(sdk,nullptr); if (n==0 || n>64) return false;
    void* scene=((void*(__fastcall*)(void*,void*,unsigned))svt[SDK_GET_SCENE])(sdk,nullptr,0); if (!scene) return false;
    void** vt=*(void***)scene; void* cur=vt[L->fetch]; HMODULE core=module_of(vt);
    if (!core || !module_of(cur)) { logf_("census: the scene's fetchResults slot points nowhere - off"); g_state=2; return true; }
    DWORD old; if (!VirtualProtect(&vt[L->fetch],sizeof(void*),PAGE_READWRITE,&old)) { logf_("census: cannot wrap fetchResults - off"); g_state=2; return true; }
    // Swapped only if the slot still holds the value read above: the own fluid's host may patch it from the game's thread
    // meanwhile (ux_fluid_host.inl, patch). On a change, nothing is written and the next poll looks again.
    g_orig_fetch=(FetchFn)cur; g_core=core;
    if (InterlockedCompareExchangePointer(&vt[L->fetch],(void*)hook_fetch,cur)!=cur) { VirtualProtect(&vt[L->fetch],sizeof(void*),old,&old); return false; }
    g_started=g_last_write=GetTickCount(); g_state=1;
    VirtualProtect(&vt[L->fetch],sizeof(void*),old,&old);
    if (g_trace) {
        if (!(L->trace || g_unchecked) || !list_ok() || !getters_ok() || L->f!=&kF28) { logf_("census: trace: not checked on this PhysX version - not recording"); g_trace=false; }
        else { trace::observe_every=g_trace_observe?g_trace_observe:1; trace::start(sdk,vt,g_dir); g_trace=trace::on; }
    }
    logf_("census: on, interface %s%s; fetchResults wrapped%s; report %sunhobblex_census.txt",L->name,g_unchecked?" (unchecked parts forced on)":"",
          core_code(cur,core)?"":" behind another wrapper",g_dir);
    if (!list_ok()) logf_("census: the fluid list of this PhysX version is not checked yet: only scenes and fetches are counted");
    return true;
}
} // namespace

static void tick() {                                             // the fps thread; g_scenes only grows, and a count read mid-update is good enough
    const unsigned sec=(GetTickCount()-g_started)/1000; if (sec<g_seconds_n || sec>=kSeconds || !g_ctl) return;
    unsigned alive=0; const DWORD t=GetTickCount();
    for (unsigned i=0;i<g_scenes_n;++i) if (t-g_scenes[i].last_fetch<2000) alive+=g_scenes[i].particles_now;   // a scene the game released keeps its last count
    const Second now={g_ctl->frames_total,alive,(unsigned)ux_census_calls[F==&kF273?9:5]};
    while (g_seconds_n<=sec) g_seconds[g_seconds_n++]=now;
}

// Every 100 ms from the fps thread (par_fps.c): until the game has a scene it looks for one, after that it keeps the
// per-second record.
extern "C" void par_census_poll(const char* dir) {
    static int asked=-1;
    if (g_state==1) { tick(); return; }
    if (g_state) return;
    if (asked<0) {
        char p[MAX_PATH*2],e[16]; snprintf(p,sizeof(p),"%spar_censustrace.txt",dir);
        const bool trace_file=GetFileAttributesA(p)!=INVALID_FILE_ATTRIBUTES;   // an empty flag file (the Alice scene runs' -LoaderFlags) asking for a trace
        snprintf(p,sizeof(p),"%spar_census.txt",dir);
        asked=trace_file || GetFileAttributesA(p)!=INVALID_FILE_ATTRIBUTES || (GetEnvironmentVariableA("PXPAR_CENSUS",e,sizeof(e))>0 && e[0]=='1');
        if (!asked) { g_state=2; return; }
        InitializeCriticalSection(&g_lock); strncpy(g_dir,dir,sizeof(g_dir)-1);
        g_unchecked=GetEnvironmentVariableA("PXPAR_CENSUS_UNCHECKED",e,sizeof(e))>0 && e[0]=='1';
        if (GetEnvironmentVariableA("PXPAR_CENSUS_SNAPSHOT",e,sizeof(e))>0) g_snapshot_min=(unsigned)atoi(e);
        g_no_particles=GetEnvironmentVariableA("PXPAR_NO_PARTICLES",e,sizeof(e))>0 && e[0]=='1';
        g_no_shapes=GetEnvironmentVariableA("PXPAR_CENSUS_NOSHAPES",e,sizeof(e))>0 && e[0]=='1';
        g_trace=trace_file || (GetEnvironmentVariableA("PXPAR_CENSUS_TRACE",e,sizeof(e))>0 && e[0]=='1');
        if (FILE* f=fopen(p,"r")) {                                // the file carries the options too: a game Steam starts again loses the environment
            char line[64]; unsigned v;
            while (fgets(line,sizeof(line),f)) {
                if (sscanf(line,"snapshot %u",&v)==1) { if (!g_snapshot_min) g_snapshot_min=v; }
                else if (!strncmp(line,"noparticles",11)) g_no_particles=true;
                else if (!strncmp(line,"noshapes",8)) g_no_shapes=true;   // a frame-rate run: the shapes are not counted, so the count costs nothing
                else if (sscanf(line,"trace observe %u",&v)==1) { g_trace=true; g_trace_observe=v; }   // rows observed every v fetches (default 60)
                else if (!strncmp(line,"trace",5)) g_trace=true;            // record a fluid trace (par_trace.inl)
            }
            fclose(f);
        }
        if (g_trace && g_no_particles) { g_trace=false; logf_("census: trace: not with the no-particles experiment - not recording"); }
        logf_(g_no_particles?"census: requested, with the no-particles experiment (not read-only: addParticles will add nothing)":g_trace?"census: requested, recording a fluid trace":"census: requested (read-only)");
    }
    void* sdk=par_sdk(); if (!sdk || !g_ctl || !(g_ctl->physx_processor&PC_PROC_KNOWN)) return;
    if (par_ctl_on_gpu(g_ctl)) { logf_("census: PhysX runs on the graphics card - off"); g_state=2; return; }
    if (!L) {
        if (!layout(par_sdk_version(),g_ctl->game)) { logf_("census: no interface layout for SDK 0x%08X in game %u - off",par_sdk_version(),g_ctl->game); g_state=2; return; }
        L=&g_layout; F=L->f;
        if (g_no_particles && g_ctl->game==PC_GAME_MAFIA) {      // seen 2026-12-12 in the Public Demo: access violation in APEX_IOFX.dll three seconds in
            g_no_particles=false; logf_("census: the no-particles experiment is refused in Mafia II (APEX faults when particles it added are missing) - plain census");
        }
    }
    __try { install(sdk); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf_("census: exception %08lX while locating the scene - off",GetExceptionCode()); g_state=2; }
}

extern "C" void par_census_report(void) {
    if (!L || !g_started) return;
    // At process exit the thread that held g_lock (the game's physics thread in fetchResults, or the poll thread) may have been terminated with it:
    // waiting would end the process before the rest of the exit report (physx_loader.c logf_). Then the periodic write stands.
    if (par_log_exiting()) { if (!TryEnterCriticalSection(&g_lock)) { logf_("census: its lock was held by a thread the process exit ended; unhobblex_census.txt keeps its last periodic write"); return; } }
    else EnterCriticalSection(&g_lock);
    __try { write_report(true); } __except (EXCEPTION_EXECUTE_HANDLER) { }
    if (trace::file) { trace::on=false; if (!trace::safe(trace_finish,nullptr)) logf_("census: trace: a fault while closing the file"); }
    LeaveCriticalSection(&g_lock);
    unsigned most=0; for (unsigned i=0;i<g_scenes_n;++i) if (g_scenes[i].particles_peak>most) most=g_scenes[i].particles_peak;
    logf_("census: %u scenes, %u fluid types, most particles in one scene %u; report in unhobblex_census.txt",g_scenes_n,g_types_n,most);
}
