// Opt-in BL2 Mode 3 preview: UnhobbleX's own fluid (ux_fluid.h) simulates the fluids the game creates while Mode 3 is selected.
//
// PXPAR_BL2_OWNFLUID=1 arms it. par_bl2.c's createFluid hook then asks par_bl2_ownfluid_create() first: in Mode 3, for SPH and
// no-interaction fluids, the game gets a ux_fluid::Fluid instead of the core's NxFluid. Leaving Mode 3 hands each fluid back to
// the core's own fluid, so Exact never simulates with our code. Fluids created outside Mode 3 are never ours.
//
// How that is done (the standby fluid, the wrapped scene methods, the stepper, the handover, the audits) is the same for every
// game and is in ux_fluid_host.inl, included below. This file holds what is true of Borderlands 2 and its PhysXCore build
// only, handed to the host as one GameAdapter (ux_fluid_game.h), and the entry points par_bl2.c and par_bl2_liquid.cpp call.
#define NOMINMAX
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <cstdio>
#include <condition_variable>
#include <map>
#include <mutex>
#include <thread>
#include <memory>
#include <vector>
#include "ux_fluid.h"
#include "ux_scene_link.h"
#include "ux_fluid_game.h"
extern "C" {
#include "par_ctl.h"
void logf_(const char*, ...);
void* __cdecl NxGetPhysicsSDK(void);
}

namespace {
using namespace ux_fluid;
using scene_link::call;
#include "ux_fluid_host.inl"                                       // the shared host: it sees this game only through the adapter below

// Borderlands 2's 2.8.4.6 core: NxScene slots from createFluid on are one later than in the 2.8.4.4 headers (minisim.cpp,
// ux_fluid_test.cpp); everything the scene link uses sits below the extra slot (ux_scene_link_test.cpp).
const unsigned kSceneRelease=128,kSceneSimulate=141,kSceneFetch=143,kSdkReleaseScene=5,kSdkParameter=3,kMaxPackets=78;

bool requested() { return g_ctl && g_ctl->enabled && g_ctl->effects_mode==1 && host_wanted(); }   // Mode 3, and the panel's checkbox when this run follows it
bool takes(const void* desc) {                                      // asked in Mode 3 only: the host tests requested() first
    const uint32_t method=at<uint32_t>(desc,d_method);
    if (method!=SPH && method!=NO_INTERACTION) return false;        // mixed mode stays with the core
    return true;
}

// The core fluid behind an NpFluid: NpFluid+0x14 points at Fluid+0x58. Fluid: +0x2c4 particle count, +0x2cc/+0x2d0 adds waiting for
// the next step start (32 bytes each), +0x2f4 id map {u16* index, u16 count}, +0x58 low-level interface (slot 0x16c: its count),
// +0x30f set by the step start (0x163d50) and cleared when that step's results are written out (0x15f460). A fluid step can run
// across several of BL2's simulate/fetchResults calls; particles added meanwhile are counted by the step end's id map rebuild
// (0x1629c0) but were never taken in by its start. Into an empty standby that read a null id buffer and crashed the core
// (PhysXCore+0x162c95, 2026-10-14/15), so the copy adds only while the standby has no step in flight.
char* core_fluid(void* n) { char* p=*(char**)((char*)n+0x14); return p?p-0x58:nullptr; }
int core_in_step(void* n) {                                         // 1 in flight, 0 not, -1 unreadable
  __try { char* F=core_fluid(n); return F?*(uint8_t*)(F+0x30f)!=0:-1; } __except(EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
int core_counts(void* n,uint32_t out[4]) {
  __try {
    char* F=core_fluid(n); if (!F) return 0;
    out[0]=*(uint32_t*)(F+0x2c4); out[1]=(uint32_t)((*(char**)(F+0x2d0)-*(char**)(F+0x2cc))>>5);
    char* map=*(char**)(F+0x2f4); out[2]=map?*(uint16_t*)(map+4):~0u;
    void* ll=F+0x58; typedef uint32_t (__fastcall* GetFn)(void*,void*); out[3]=((GetFn)(*(void***)ll)[0x16c/4])(ll,nullptr)&0xffff;
    return 1;
  } __except(EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

// Borderlands 2's levels are triangle meshes too: with the default test, 72% of the goo particles on the ground in the Fridge
// snapshot sat far from any surface (5347 of 7453), lifted by a neighbouring triangle's plane; with the strict test, 1 of 8350
// (2026-12-13; World::deepest).
// limit_speed: the game's motion limit is 0.64 m per step of its own, which follows the frame rate. Taken per 30 Hz tick it held
// everything at 19 m/s, where the game's goo flies at 39 in the Fridge snapshot.
// The chips, sparks and shells do not act on each other: single_pieces, with the friction and the bounce the game gives them.
void tune(Config& c,const void*) {
    c.visual.strict_triangles=true; c.visual.limit_speed=true; c.visual.pass_from_inside=true;
    if (c.method==NO_INTERACTION) single_pieces(c.visual);
}

// ---- force fields (the singularity grenade, explosions, vortexes) --------------------------------------------------------------
// The core's own fluids feel them inside its step; ours ask each field what it does at their particles, after every step, on the
// scene's thread, and get the push in the next one, as the core's do (Fluid::field_tick). NxForceField::samplePoints answers for
// the field's shapes and its kernel; what it does to a fluid on top (its type, the scene's scale for the fluid's material) is as
// ux_ownfluid_wiring_test.cpp has it from this core. Only particles within reach of a field's shapes are asked about.
namespace bl2_fields {
using scene_link::Pose;
std::vector<V3> g_sum,g_p,g_v,g_force,g_torque; std::vector<uint32_t> g_id,g_touched; std::vector<uint8_t> g_mark;
// g_sum, g_mark: by particle id, all zero between fluids. g_touched: the ids with something in them.
// The fields of a scene as its last step found them, and where: the core asks those still there, where they were then. The game
// often makes a new field in the frame it releases one, at the same address, so a released one is taken out here (hook_release_field).
typedef std::map<void*,Pose> Seen; std::map<void*,Seen> g_seen; Seen g_now;
void (__thiscall* real_release_field)(void*,void*)=nullptr; void** g_field_vt=nullptr; const unsigned kReleaseForceField=15;
void __fastcall hook_release_field(void* scene,void*,void* field) {
    { Lock lock; auto it=g_seen.find(scene); if (it!=g_seen.end()) it->second.erase(field); }
    real_release_field(scene,field);
}
// The sphere around a field's include shapes with the field at fp, or false where that is not known (no limit then). Slots: par_trace.inl's.
bool reach(void* field,const Pose& fp,V3& centre,float& radius) {
    if (call<unsigned>(field,11)) return false;                      // further shape groups: not looked at
    void* group=&call<char&>(field,8); const unsigned n=call<unsigned>(group,3); if (!n || n>16) return false;
    V3 c[16]; float r[16]; call<void>(group,4);
    for (unsigned i=0;i<n;++i) {
        void* s=call<void*>(group,5); if (!s) return false;
        const unsigned type=call<unsigned>(s,7); Pose sp; call<Pose*>(s,1,&sp); c[i]=scene_link::apply(fp,sp.t);
        if (type==scene_link::SHAPE_SPHERE) r[i]=call<float>(s,9);
        else if (type==scene_link::SHAPE_BOX) { V3 h; call<V3*>(s,9,&h); r[i]=len(h); }
        else if (type==scene_link::SHAPE_CAPSULE) r[i]=call<float>(s,10)+call<float>(s,12)*.5f;
        else return false;
    }
    centre={0,0,0}; for (unsigned i=0;i<n;++i) centre=centre+c[i]*(1.f/n);
    radius=0; for (unsigned i=0;i<n;++i) radius=std::max(radius,len(c[i]-centre)+r[i]);
    radius=radius*1.01f+.05f; return std::isfinite(radius) && std::isfinite(dot(centre,centre));
}
V3 turn(const Pose& to,const Pose& from,V3 v) {                        // a direction of the field's space at from, the same one at to
    const V3 l{dot(scene_link::column(from,0),v),dot(scene_link::column(from,1),v),dot(scene_link::column(from,2),v)};
    return scene_link::column(to,0)*l.x+scene_link::column(to,1)*l.y+scene_link::column(to,2)*l.z;
}
// Adds up the accelerations of the fields at[0..nf) in g_sum, each as if it were where was[i] says (null: it was not there). Returns
// the fields that act on this fluid, -1 if reading them faulted.
int evaluate(void* scene,const Fluid& f,void* const* at,const Pose* const* was,const Pose* now,unsigned nf,unsigned& asked,uint32_t& touched) {
    __try {
        const Config& c=f.cfg;
        const float volume=1.f/(c.rest_ppm*c.rest_ppm*c.rest_ppm); int used=0;
        scene_link::Filter filter; const bool masks=scene_link::Filter::read(scene,scene_link::Slots(),filter);
        for (unsigned i=0;i<nf;++i) {
            void* field=at[i]; if (!was[i]) continue;
            const unsigned type=call<unsigned>(field,22);
            if (type!=2 && type!=3) continue;                        // gravitational, or other: the rest leave fluids alone
            if (!call<bool>(scene,48,c.group,call<uint16_t>(field,14))) continue;
            if (masks && !scene_link::field_meets(filter,field,c.groups)) continue;   // its groups mask too has to let it reach this fluid
            float scale=call<float>(scene,34,call<uint16_t>(field,34),c.ff_material); if (!scale) continue;
            // Gravitational (2, what the game's fields are): an acceleration as it is, the volume flag means nothing to it (checked against
            // this core: test_fields). Other (3): a force on the particle, with the flag a force per volume.
            if (type==3) scale/=call<unsigned>(field,30)&32?c.rest_density:volume*c.rest_density;
            V3 centre{0,0,0}; float radius=0; if (!reach(field,*was[i],centre,radius)) radius=-1;
            uint32_t k=0; f.each_near(centre,radius,[&](uint32_t id,V3 p,V3 v) { if (k<c.max_particles) { g_id[k]=id; g_p[k]=p; g_v[k++]=v; } });
            if (!k) continue;
            const bool moved=memcmp(was[i],&now[i],sizeof(Pose))!=0;   // then the particles are moved with it, and its answer turned back
            if (moved) for (uint32_t j=0;j<k;++j) { g_p[j]=now[i].t+turn(now[i],*was[i],g_p[j]-was[i]->t); g_v[j]=turn(now[i],*was[i],g_v[j]); }
            call<void>(field,32,k,g_p.data(),g_v.data(),g_force.data(),g_torque.data()); asked+=k; ++used;
            for (uint32_t j=0;j<k;++j) {
                const uint32_t id=g_id[j]; if (!g_mark[id]) { g_mark[id]=1; g_touched[touched++]=id; }
                g_sum[id]=g_sum[id]+(moved?turn(*was[i],now[i],g_force[j]):g_force[j])*scale;
            }
        }
        return used;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
unsigned count(void* scene) { __try { return call<unsigned>(scene,16); } __except(EXCEPTION_EXECUTE_HANDLER) { return ~0u; } }
bool list(void* scene,void** at,Pose* now,unsigned n) {
    __try { void** f=call<void**>(scene,17); for (unsigned i=0;i<n;++i) { at[i]=f[i]; call<Pose*>(f[i],2,&now[i]); } return true; } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void sample(void* scene,Fluid& f,void* const* at,const Pose* const* was,const Pose* now,unsigned nf) {
    // The core pairs a field with what a fluid had in the step before: the first particles of an empty one get their first push a step
    // later than others. (It does so by packet, so a particle that flies into an empty 5 m cell misses one step's push; ours does not.)
    const bool had=f.field_had; f.field_had=f.live_count()!=0;
    f.field_acceleration.clear(); f.field_tick=false; if (!nf || !had) return;
    const uint32_t most_held=f.cfg.max_particles;
    if (g_id.size()<most_held) { for (auto* v:{&g_sum,&g_p,&g_v,&g_force,&g_torque}) v->resize(most_held,V3{0,0,0}); g_id.resize(most_held); g_touched.resize(most_held); g_mark.resize(most_held,0); }
    unsigned asked=0; uint32_t touched=0; const int used=evaluate(scene,f,at,was,now,nf,asked,touched);
    if (used<0) { g_id.clear(); g_sum.clear(); g_mark.clear(); switch_off("force field sampling failed"); return; }
    if (!used) return;
    uint32_t moved=0; float most=0;
    for (uint32_t j=0;j<touched;++j) {
        const uint32_t id=g_touched[j]; const V3 push=g_sum[id]; g_sum[id]=V3{0,0,0}; g_mark[id]=0;
        const float a=dot(push,push); if (!(a>1e-6f) || !std::isfinite(a)) continue;
        if (!moved++) f.field_acceleration.resize(most_held);
        f.field_acceleration[id]=push; most=std::max(most,a);
    }
    f.field_tick=moved!=0;
    static unsigned told=0; static ULONGLONG last=0; const ULONGLONG t=GetTickCount64();   // the first pushes, then one line in 5 s
    if (moved && (told<5 || t-last>5000)) {
        ++told; last=t;
        logf_("%s: force fields: %u in the scene, %d near fluid %p, %u of its %u particles asked about, %u pushed, up to %.0f m/s2",g_game->log,nf,used,(void*)&f,asked,f.live_count(),moved,std::sqrt(most));
    }
}
void step_fields(void* scene,Fluid* const* fluids,unsigned n) {      // the caller holds the lock
    if (!g_field_vt) {
        g_field_vt=*(void***)scene; if (!patch(&g_field_vt[kReleaseForceField],(void*)hook_release_field,(void**)&real_release_field)) { switch_off("cannot wrap releaseForceField"); return; }
    }
    static std::vector<void*> at; static std::vector<Pose> now; static std::vector<const Pose*> was;
    const unsigned nf=count(scene); Seen& seen=g_seen[scene]; if (nf>4096) { switch_off("force field sampling failed"); return; }
    at.resize(nf); now.resize(nf); was.resize(nf); if (nf && !list(scene,at.data(),now.data(),nf)) { switch_off("force field sampling failed"); return; }
    bool any=false; for (unsigned i=0;i<nf;++i) { auto it=seen.find(at[i]); was[i]=it==seen.end()?nullptr:&it->second; any|=was[i]!=nullptr; }
    for (unsigned i=0;i<n;++i) { std::lock_guard<std::recursive_mutex> guard(fluids[i]->game_lock()); sample(scene,*fluids[i],at.data(),was.data(),now.data(),any?nf:0); }
    g_now.clear(); for (unsigned i=0;i<nf;++i) g_now[at[i]]=now[i];
    seen.swap(g_now);
}
} // namespace bl2_fields

// Borderlands 2's game adapter: all the host knows of this game, in the order of GameAdapter's fields (ux_fluid_game.h).
const GameAdapter kBl2={
    "par/bl2/ownfluid","PXPAR_BL2_OWNFLUID","PXPAR_BL2_OWNFLUID_SNAPSHOT","PXPAR_BL2_OWNFLUID_VISUAL",   // log, env_arm, env_snapshot, env_visual
    kSceneRelease,kSceneSimulate,kSceneFetch,kSdkReleaseScene,kSdkParameter,kMaxPackets,
    scene_link::Slots(),                                           // link: the 2.8.4.4 headers' numbers, which this core has (ux_scene_link_test.cpp)
    requested,takes,core_in_step,core_counts,
    "PXPAR_BL2_OWNFLUID_FAST","PXPAR_BL2_OWNFLUID_HIDE",           // env_fast, env_hide
    tune,false,nullptr,nullptr,true,                              // tune, core_steps_in_simulate, env_launch_late, after_visual_tick, fast_by_default
    true,bl2_fields::step_fields};                                    // core_clock (the game's step follows the frame rate), step_fields

#include "par_city_ownfluid.inl"
#include "par_alice_ownfluid.inl"
} // namespace

// Shared createFluid hook. When the panel starts with the checkbox off, arm the
// adapter for this core on the first createFluid after the box is ticked.
namespace { unsigned char* g_late_core=nullptr; const GameAdapter* late_adapter=&kBl2; }
static int install_late(const GameAdapter* a,unsigned char* core) {
    late_adapter=a;
    const bool panel=host_panel_follow(late_adapter,nullptr);
    if (panel) g_late_core=core;
    int armed=panel && !panel_now()?0:host_install(late_adapter,core,panel);
    if (!armed) host_offered();
    return armed;
}
extern "C" int par_city_ownfluid_install(unsigned char* core) { return install_late(&city::adapter,core); }
extern "C" int par_alice_ownfluid_install(unsigned char* core) {
    alice::read_switches();
    if (g_ctl) g_ctl->effects_status=1;                             // UnhobbleX+ can be selected: this adapter is all it does in Alice
    const int armed=install_late(&alice::adapter,core);
    // par_enhanced.txt next to the loader starts the game in UnhobbleX+, as for Cryostasis (a test scene's -StartMode enhanced).
    char p[MAX_PATH*2]; snprintf(p,sizeof(p),"%spar_enhanced.txt",g_ctl?g_ctl->dir:"");
    if (g_ctl && g_ctl->enabled && GetFileAttributesA(p)!=INVALID_FILE_ATTRIBUTES) {
        g_ctl->effects_mode=1; logf_("%s: starting in UnhobbleX+ (par_enhanced.txt)",alice::adapter.log);
    }
    return armed;
}
extern "C" int par_bl2_ownfluid_install(unsigned char* core) {
    char hybrid[8]; if (GetEnvironmentVariableA("PXPAR_BL2_HYBRID",hybrid,sizeof(hybrid)) && !strcmp(hybrid,"1")) return 0;
    int armed;
    if (host_panel_follow(&kBl2,nullptr)) {                         // no PXPAR_BL2_OWNFLUID: the panel's checkbox, followed while the game runs
        g_late_core=core; armed=panel_now()?host_install(&kBl2,core,true):0;   // off now: armed by par_bl2_ownfluid_create once it is on
    } else armed=host_install(&kBl2,core);
    if (!armed) host_offered();                                     // the panel can say "off" for this game
    return armed;
}

// Called by the createFluid hook before the core's own createFluid. Returns the fluid to give the game, or NULL for "use the core".
extern "C" void* par_bl2_ownfluid_create(void* scene,void* desc,CreateFn native_create) {
    if (!g_armed && g_late_core && panel_now()) host_install(late_adapter,g_late_core,true);   // the checkbox was ticked while the game runs
    return host_create(scene,desc,native_create);
}

// Called by the createFluid hook with a fluid the core made for the game (par_bl2_ownfluid_create returned NULL): counted for the panel.
extern "C" void par_bl2_ownfluid_core_made(void* scene,void* desc,void* fluid) { host_core_made(scene,desc,fluid); }

// 1 if the game's fluid object is one of ours that UnhobbleX still simulates.
extern "C" int par_bl2_ownfluid_owns(void* fluid) { return host_owns(fluid); }

// Called by the two verified emitter-capacity hooks. Publish the actual renderer ceiling to the worker with an atomic store;
// the step's priority recycling must leave birth room below this ceiling, even when the fluid allocation is larger.
extern "C" unsigned par_bl2_ownfluid_render_limit(void* fluid,unsigned authored) {
    if (!g_armed || !authored || authored>60000) return 0;
    Lock lock; Entry* e=find(fluid);
    if (!e || e->forwarded) return 0;
    const unsigned ceiling=std::min(authored,e->ours->cfg.max_particles);
    e->ours->set_render_ceiling(ceiling); return ceiling;
}
