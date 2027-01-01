// Opt-in BL2 Mode 3 preview. PhysX public ABI; normal builds need no SDK.
#define NOMINMAX
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <memory>
#include "bl2_liquid_renderer.h"
#include "bl2_liquid_w1.h"
#include "bl2_liquid_reserve.h"
#include "bl2_liquid_pressure.h"
#include "bl2_simple_liquid.h"
#include "bl2_adaptive_goo.h"
#include <cstdlib>
extern "C" {
#include "par_ctl.h"
void logf_(const char*, ...);
void* __cdecl NxGetPhysicsSDK(void);
unsigned par_bl2_ownfluid_render_limit(void*,unsigned);
}
namespace {
using namespace bl2_liquid_renderer;
struct PD {
    uint32_t* count; void *pos,*vel,*life,*density,*id,*flags,*normal;
    uint32_t ps,vs,ls,ds,is,fs,ns; const char* name;
};
struct IDD { uint32_t* count; uint32_t* ids; uint32_t stride; const char* name; };
struct PKD { Packet* packets; uint32_t* count; };
struct UD { uint32_t mode,count; void* force; uint32_t *flags,*ids; uint32_t fs,flag_stride,id_stride; };
static_assert(sizeof(PD)==64 && sizeof(IDD)==16 && sizeof(PKD)==8 && sizeof(UD)==32,"32-bit PhysX ABI");
template<class T> T& field(void* f,unsigned off) { return *(T*)((char*)f+off); }
void* slot(void* f,unsigned i) { return (*(void***)f)[i]; }
typedef unsigned (__thiscall* Add)(void*,const PD&,bool);
typedef void (__thiscall* Update)(void*,const UD&);
typedef void (__thiscall* Plain)(void*);
typedef void (__thiscall* Advance)(void*,float);
// ---- W1 counters -------------------------------------------------------------------------------------------
// Bookkeeping only (bl2_liquid_w1.h): nothing in this file reads a counter to make a decision. One counter
// block per particle system lives in a fixed table so that demand seen before the node attaches, and counts
// across drain/re-attach cycles, are not lost. A block is released only when the system is destroyed.
namespace w1 = bl2_liquid_w1;
struct W1Slot { void* psys=nullptr; w1::Counters c; };
const unsigned kW1Slots=8;
W1Slot w1_slots[kW1Slots];
w1::Counters w1_sink;                // absorbs counts if more than kW1Slots systems are tracked
bool g_w1=false;                     // PXPAR_BL2_W1=1: transfer/budget observation, timing, extra engine reads, W1 log lines
bool g_no_interactions=true;          // Mode 3 goo defaults to collision-only motion; PXPAR_BL2_INTERACTIONS=1 restores SPH
bool g_hybrid=false;                 // original native solver for fresh goo, permanent cheap renderer particles after settling
bool g_hybrid_motion=false;          // move converted goo in a separate native noninteracting pool
bool g_simple_births=false;          // Mode 3 births go straight to that pool; no fresh SPH residence
bool g_goo_interactions=true;        // bounded low-rate cosmetic neighbor corrections, Mode 3 simple births only
unsigned g_stock_ceiling=0;           // the stock goo system's native ceiling (owner+0x44, as attach reads it); 0 while unknown
void* g_stock_psys=nullptr;           // that system, reported by the live bridge
unsigned g_hybrid_native_max=4096;    // admission budget only; never changes the native solver or retires airborne particles
float g_sph_age=.35f,g_sph_dwell=.1f;
bool g_goo_separation=true;           // PXPAR_BL2_GOO_SEPARATION=0: no spacing pass (goo stacks at its contact points)
float g_goo_pressure=0;               // PXPAR_BL2_GOO_PRESSURE: density pressure in the goo pass at standard quality (0 = off)
float g_goo_sleep=1; unsigned g_goo_doze=8,g_goo_sentinel=8,g_goo_kill_defer=4;   // sleep LOD defaults; each =0 turns it off   // PXPAR_BL2_GOO_KILL_DEFER: syncs pool deletions may wait for births (0 = off)    // PXPAR_BL2_GOO_DOZE=<n>: still goo stays in the pool, refreshed every n-th sync, instead of sleeping                  // PXPAR_BL2_GOO_SLEEP: seconds still before NPI goo sleeps as a frozen visual (default 1, 0 = never)  // hybrid: minimum real-SPH residence and settled dwell before a particle moves to the NPI pool
unsigned g_profile_nopi_after=0;      // diagnostic only: disable interactions once, after N seconds of attachment
bl2_adaptive::Controller adaptive;
uint32_t adaptive_frames=0; bool adaptive_running=false;
bool adaptive_foreground() { DWORD pid=0; GetWindowThreadProcessId(GetForegroundWindow(),&pid); return pid==GetCurrentProcessId(); }
bool (*adaptive_focus)()=adaptive_foreground;
bl2_liquid_reserve::Config g_reserve; // PXPAR_BL2_RESERVE=1: sync-time reserve maintenance (default off); read once by install()
unsigned char* g_exe=nullptr;        // game image base, set by install()
uint64_t qpc_hz=0;
W1Slot* w1_find(void* psys) { if (!psys) return nullptr; for (auto& s:w1_slots) if (s.psys==psys) return &s; return nullptr; }
w1::Counters& w1_counters(void* psys) {
    if (W1Slot* s=w1_find(psys)) return s->c;
    for (auto& s:w1_slots) if (!s.psys) { s.psys=psys; s.c=w1::Counters(); return s.c; }
    return w1_sink;
}
void w1_release(void* psys) { if (W1Slot* s=w1_find(psys)) s->psys=nullptr; }
uint64_t ticks() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return (uint64_t)t.QuadPart; }
uint64_t to_us(uint64_t t) { return qpc_hz?t*1000000ull/qpc_hz:0; }
// Adds the elapsed microseconds to a total/maximum pair (and a histogram) when the scope ends; inert unless g_w1.
struct W1Timer {
    w1::Counters& c; w1::Field total,peak; w1::HistBase hist; uint64_t t0;
    W1Timer(w1::Counters& counters,w1::Field t,w1::Field m,w1::HistBase h) : c(counters),total(t),peak(m),hist(h),t0(g_w1?ticks():0) {}
    ~W1Timer() { if (t0) { uint64_t us=to_us(ticks()-t0); c.add(total,us); c.raise(peak,us); if (hist!=w1::hb_count) c.sample(hist,us); } }
};
typedef int (__fastcall* CountFn)(void*);                    // 0x8478b0: registered count of one particle system
typedef void (__thiscall* TransferFn)(void*,unsigned,int);    // 0x84f490 sprite / 0x84f8a0 mesh: (emitter, dt bits, first newborn)
typedef void (__thiscall* BudgetFn)(void*,unsigned);          // 0x84d880: (manager, budget)
CountFn real_registered_count=nullptr; TransferFn real_sprite_transfer=nullptr,real_mesh_transfer=nullptr;
BudgetFn real_budget_cull=nullptr; bool g_upstream_hooks=false,g_budget_hook=false;
int w1_registered(void* psys) {   // read-only call into the game; -1 on any fault
    if (!real_registered_count || !psys) return -1;
    __try { return real_registered_count(psys); } __except(EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
struct Node {
    void *f,*fluid; unsigned cap,packet_cap; void** original_vt; void* vt[81];
    PD original_pd; IDD original_create,original_delete; PKD original_packets;
    std::vector<Particle> particles; std::vector<Vec3> normals;
    std::vector<float> life; std::vector<uint32_t> flags,created,deleted;
    std::vector<Packet> packets;
    Output render_output; // reusable publication storage, distinct from native write buffers
    uint32_t count=0,ncreated=0,ndeleted=0,npackets=0;
    Bridge bridge; settled_liquid::Store policy;
    std::unique_ptr<settled_liquid::DenseStore> hybrid_policy;
    std::unique_ptr<bl2_simple_liquid::Pool> simple;
    float dt=0; bool broken=false,priority=false;
    uint64_t steps=0,retired=0; unsigned resting=0;
    unsigned adaptive_limit=0,adaptive_frame=UINT32_MAX; uint64_t adaptive_removed=0;
    uint64_t handed_back=0,handback_faded=0;   // Mode 3/4 -> Exact/Off: goo returned to the native solver / faded out past the stock size
    unsigned exact_owed=0;                     // Exact/Off: oldest natives to retire for births (exact_recycle)
    unsigned stock_add_demand=0,stock_transfer_demand=0;
    uint64_t exact_recycled=0;
    unsigned handback_waits=0;                 // syncs the hand-back has waited for the native step to finish
    uint64_t liquid_ticks=0;      // this node's sync work since adaptive last read it (QPC ticks, always measured)
    w1::Counters& wc; uint64_t step_added=0,demand_seen=0;
    bl2_liquid_reserve::Config reserve;   // g_reserve fitted to this pool (disabled when the pool is too small)
    bl2_liquid_pressure::Controller ctl;  // slot-supply controller; used only when reserve.enabled
    unsigned ceiling=0;                   // companion-emitter ceiling (authored owner[0x44]); set by attach()
    uint64_t profile_started=0; unsigned original_method=0; bool profile_nopi=false;
    float visual_rest_density=0; std::vector<float> visual_density;
    uint64_t births_since=0,clipped_since=0,pressure_demand_seen=0,flushes=0;   // since the previous sync / total update_hook calls
    uint64_t simple_us=0;                 // W1: cumulative NPI pool sync time (includes goo interactions)
    Node(void* sys,unsigned c,unsigned pc,float cell) : f(sys),fluid(field<void*>(sys,0)),cap(c),packet_cap(pc),
        particles(c),normals(c),life(c),flags(c),created(c),deleted(c),packets(pc),bridge(c,pc,cell,g_simple_births),policy(config(c)),
        wc(w1_counters(sys)),reserve(fit_reserve(c)),ctl(reserve),visual_density(c,0) {
        if (g_hybrid) hybrid_policy.reset(new settled_liquid::DenseStore(config(c),c,.15f));
    }
    static bl2_liquid_reserve::Config fit_reserve(unsigned c) {
        auto r=g_reserve;
        if (g_hybrid) { r.enabled=true; r.active_min=r.active_max=0; r.native_fallback=false; }
        r.spread_seconds=2;   // like the other gradual removals (hand_back, exact_recycle): no puddle vanishes in one frame
        bl2_liquid_reserve::normalize(r,c); return r;
    }
    static settled_liquid::Config config(unsigned c) {
        settled_liquid::Config q; q.up={0,0,1}; q.resting_capacity=c;
        if (g_hybrid) { q.min_age=g_sph_age; q.dwell=g_sph_dwell; q.speed=1.f; q.drift=.12f; }
        // With reserve maintenance the bridge is the only owner of resting state: the Store's own list would go stale
        // as soon as blobs are evicted and would stop retirement (FINDINGS.md 3.6). Off by default: behaviour unchanged.
        q.track_resting=!fit_reserve(c).enabled;
        return q;
    }
};
std::map<void*,std::unique_ptr<Node>> nodes;
std::set<void*> rejected;
// Systems waiting for their first particles to attach: the enhanced clone and, adopted in Mode 3, the stock goo system.
std::set<void*> pending;
bool installed=false;
Plain original_sync,original_packets_sync,original_destroy;
Advance original_advance;
void *sprite_capacity_resume,*mesh_capacity_resume;
typedef void (__thiscall* HeapResize)(void*,unsigned);
HeapResize original_heap_resize;
// This queue stores its allocation size in uint16_t. Doubling 32768 wraps
// to zero in the original allocator before it copies the existing entries.
// Saturate only the overflowing growth request; ordinary queues are unchanged.
void __fastcall heap_growth_hook(void* heap,void*,unsigned desired) {
    original_heap_resize(heap,desired>65535?65535:desired);
}
bool requested() { return g_ctl && g_ctl->enabled && g_ctl->effects_mode==1; }
bool stock_population(const Node& n) { return requested() && !g_ctl->effects_promax && n.f==g_stock_psys; }
// A native setter can be deferred while BL2's fluid step is in flight. Keep
// restoration pending until the original method is actually observable.
bool restore_native_method(Node& n) {
    if(!n.profile_nopi) return true;
    if(requested() || bl2_simple_liquid::in_step(n.fluid)!=0) return false;
    ((void(__thiscall*)(void*,unsigned))n.original_vt[21])(n.fluid,n.original_method);
    const unsigned actual=((unsigned(__thiscall*)(void*))n.original_vt[20])(n.fluid);
    if(actual!=n.original_method) return false;
    n.profile_nopi=false;
    logf_("par/bl2/liquid: mode transition %p: original solver method %u restored (readback %u)",n.f,n.original_method,actual);
    return true;
}
// Only the two verified PhysX emitter transfer paths use these thunks. Their
// payload/index allocator stores 16-bit particle indices, supporting this
// clone's 60000 visible limit. Beam/trail packed 14-bit links are untouched.
int __cdecl renderer_capacity(int desired,void* f) {
    int limit=0x3fff;
    if (f && requested()) {
        void* owner=field<void*>(f,0x4c);
        unsigned authored=owner?field<unsigned>(owner,0x44):0;
        if (authored && authored<=60000) {
            const unsigned own=par_bl2_ownfluid_render_limit(field<void*>(f,0),authored);
            if (nodes.count(f) || pending.count(f) || own) limit=(int)(own?own:authored);
        }
    }
    return desired>limit?limit:desired;
}
// Preserve all live registers except EAX (the original clamped result).
// Even XMM registers are live across this mid-function interception.
#define CAPACITY_THUNK(name,resume) \
__declspec(naked) void name() { \
    __asm push ecx \
    __asm push edx \
    __asm sub esp,128 \
    __asm movups [esp],xmm0 \
    __asm movups [esp+16],xmm1 \
    __asm movups [esp+32],xmm2 \
    __asm movups [esp+48],xmm3 \
    __asm movups [esp+64],xmm4 \
    __asm movups [esp+80],xmm5 \
    __asm movups [esp+96],xmm6 \
    __asm movups [esp+112],xmm7 \
    __asm push dword ptr [ebp-0x14] \
    __asm push eax \
    __asm call renderer_capacity \
    __asm add esp,8 \
    __asm movups xmm0,[esp] \
    __asm movups xmm1,[esp+16] \
    __asm movups xmm2,[esp+32] \
    __asm movups xmm3,[esp+48] \
    __asm movups xmm4,[esp+64] \
    __asm movups xmm5,[esp+80] \
    __asm movups xmm6,[esp+96] \
    __asm movups xmm7,[esp+112] \
    __asm add esp,128 \
    __asm pop edx \
    __asm pop ecx \
    __asm jmp dword ptr [resume] \
}
CAPACITY_THUNK(sprite_capacity_hook,sprite_capacity_resume)
CAPACITY_THUNK(mesh_capacity_hook,mesh_capacity_resume)
#undef CAPACITY_THUNK
Node* find_fluid(void* fluid) {
    for (auto& p:nodes) if (p.second->fluid==fluid) return p.second.get();
    return nullptr;
}
void fail(Node& n,const char* why) {
    if (!n.broken) logf_("par/bl2/liquid: recovery requested: %s",why);
    n.broken=true; n.wc.set(w1::f_broken,1);
}
void deletions(Node& n) {
    if (n.ndeleted>n.cap) throw std::runtime_error("Native deletion overflow");
    n.wc.add(w1::f_native_deletions,n.ndeleted);
    for (unsigned i=0;i<n.ndeleted;++i) {
        n.bridge.deleted(n.deleted[i]);
        if (n.hybrid_policy) n.hybrid_policy->acknowledge_deleted(n.deleted[i]); else n.policy.acknowledge_deleted(n.deleted[i]);
    }
    n.ndeleted=0;
}
void publish(Node& n) {
    if (n.count>n.cap || n.npackets>n.packet_cap) throw std::runtime_error("Native output overflow");
    auto& out=n.render_output;
    n.bridge.compose_into(n.particles.data(),n.normals.data(),n.count,n.packets.data(),n.npackets,out);
    memcpy(field<void*>(n.f,8),out.particles.data(),out.particles.size()*sizeof(Particle));
    memcpy(field<void*>(n.f,0x18),out.normals.data(),out.normals.size()*sizeof(Vec3));
    memcpy(field<void*>(n.f,0x24),out.packets.data(),out.packets.size()*sizeof(Packet));
    field<uint32_t>(n.f,0x28)=(uint32_t)out.particles.size();
    field<uint32_t>(n.f,0x34)=(uint32_t)out.packets.size();
    const auto& ids=n.bridge.deletion_events();
    if (ids.size()>n.cap) throw std::runtime_error("Engine deletion overflow");
    memcpy(field<void*>(n.f,0x20),ids.data(),ids.size()*4);
    field<uint32_t>(n.f,0x30)=(uint32_t)ids.size();
    // Preserve the engine's inactive/empty state. Forcing this forever lets
    // cleanup dereference a fluid BL2 already released after the pool drained.
    if (!out.particles.empty() || !ids.empty()) field<uint32_t>(n.f,0x60)=1;
}
// Births straight into the cheap pool: input rows [first, first+amount) become renderer rows after the `out` rows
// already written this call. Returns nothing; the caller sets the engine's created/visible counts.
void birth_simple(Node& n,const PD& input,unsigned first,unsigned amount,unsigned out) {
    const unsigned before=field<uint32_t>(n.f,0x28);
    if (before+out+amount>n.cap || (amount && !input.pos)) throw std::runtime_error("Invalid direct birth input");
    auto dst=field<Particle*>(n.f,8); auto normal=field<Vec3*>(n.f,0x18); auto ids=field<uint32_t*>(n.f,0x1c);
    for (unsigned k=0;k<amount;++k) {
        const unsigned i=first+k; Particle p={}; memcpy(&p.position,(char*)input.pos+i*input.ps,sizeof(Vec3));
        if (input.vel) memcpy(&p.velocity,(char*)input.vel+i*input.vs,sizeof(Vec3));
        float life=0; if (input.life) memcpy(&life,(char*)input.life+i*input.ls,4);
        if (!std::isfinite(life) || life<0) throw std::runtime_error("Invalid direct particle lifetime");
        if (!life) life=std::numeric_limits<float>::max(); // native zero lifetime means immortal
        p.density=n.visual_rest_density;
        unsigned rid=n.bridge.birth_resting(p,{},life);
        p.id=rid; dst[before+out+k]=p; normal[before+out+k]={}; ids[out+k]=rid;
    }
    n.retired+=amount;
}
bool g_hybrid_overflow=false;   // PXPAR_BL2_SPH_OVERFLOW=1: births over the fresh-SPH admission cap go to the cheap pool instead of being dropped
unsigned exact_budget(const Node& n);
unsigned __fastcall add_hook(void* fluid,void*,const PD& input,bool append) {
    Node* np=find_fluid(fluid); if (!np) return 0;
    Node& n=*np; w1::Counters& wc=n.wc; W1Timer timer(wc,w1::f_add_us_total,w1::f_add_us_max,w1::hb_count);
    wc.add(w1::f_add_calls);
    if (n.broken) { wc.add(w1::f_add_broken_calls); field<uint32_t>(n.f,0x2c)=0; return 0; }
    try {
        deletions(n);
        const unsigned requested=*input.count,free_slots=n.bridge.free_count();
        PD data=input; unsigned limit=std::min(requested,free_slots); data.count=&limit;
        wc.add(w1::f_add_requested,requested);
        if (limit<requested) wc.add(w1::f_add_clipped_free,requested-limit);
        if (requested && !free_slots) wc.add(w1::f_add_zero_free_calls);
        if (append) throw std::runtime_error("Unsupported append creation request");
        if (g_simple_births && g_ctl && g_ctl->enabled && g_ctl->effects_mode==1) {
            if (stock_population(n)) {
                n.stock_add_demand+=std::min(requested,4096u-n.stock_add_demand);
                const unsigned occupied=n.bridge.live_count()+n.bridge.frozen_count();
                limit=std::min(limit,occupied<n.ceiling?n.ceiling-occupied:0u);
            } else if(n.adaptive_limit) {
                unsigned occupied=n.bridge.live_count()+n.bridge.frozen_count();
                limit=std::min(limit,occupied<n.adaptive_limit?n.adaptive_limit-occupied:0u);
            }
            const unsigned before=field<uint32_t>(n.f,0x28);
            birth_simple(n,input,0,limit,0);
            field<uint32_t>(n.f,0x2c)=limit; field<uint32_t>(n.f,0x28)=before+limit;
            wc.add(w1::f_add_admitted,limit); n.step_added+=limit; n.births_since+=limit;
            n.clipped_since+=requested-limit; return limit;
        }
        unsigned overflow=0;
        if (g_hybrid && g_ctl && g_ctl->enabled && g_ctl->effects_mode==1) {
            const unsigned room=n.count<g_hybrid_native_max?g_hybrid_native_max-n.count:0;
            const unsigned before=limit; limit=std::min(limit,room);
            if (g_hybrid_overflow && n.simple) overflow=before-limit; else wc.add(w1::f_add_clipped_native,before-limit);
            if (!limit && overflow) {
                const unsigned visible=field<uint32_t>(n.f,0x28); birth_simple(n,input,0,overflow,0);
                field<uint32_t>(n.f,0x2c)=overflow; field<uint32_t>(n.f,0x28)=visible+overflow;
                wc.add(w1::f_add_admitted,overflow); n.step_added+=overflow; n.births_since+=overflow; n.clipped_since+=requested-overflow;
                return overflow;
            }
            if (!limit) { field<uint32_t>(n.f,0x2c)=0; n.clipped_since+=requested; return 0; }
        }
        unsigned added=((Add)n.original_vt[5])(fluid,data,false);
        if (n.ncreated!=added || added>limit || n.count>n.cap) throw std::runtime_error("Native birth contract changed");
        unsigned before=field<uint32_t>(n.f,0x28);
        if (before+added>n.cap) throw std::runtime_error("Unbudgeted visible birth");
        auto dst=field<Particle*>(n.f,8); auto normal=field<Vec3*>(n.f,0x18); auto ids=field<uint32_t*>(n.f,0x1c);
        std::vector<unsigned> indices(n.cap,absent);
        for (unsigned j=0;j<n.count;++j) if(n.particles[j].id<n.cap) indices[n.particles[j].id]=j;
        // BL2 assigns newborn owners to [old visible count + i]. Keep old
        // frozen rows in place until completed-step packet sync relocates them.
        for (unsigned i=0;i<added;++i) {
            unsigned id=n.created[i],rid=n.bridge.birth(id),j=indices.at(id);
            if (j==absent) throw std::runtime_error("Newborn output missing");
            // No-interaction simulation need not refresh density. Never inherit the old occupant's render density.
            n.visual_density[id]=n.visual_rest_density;
            if (n.profile_nopi) n.particles[j].density=n.visual_density[id];
            dst[before+i]=n.particles[j]; dst[before+i].id=rid;
            normal[before+i]=n.normals[j]; ids[i]=rid;
        }
        n.ncreated=0;
        if (limit>added) wc.add(w1::f_add_clipped_native,limit-added);
        if (!(g_ctl && g_ctl->enabled && g_ctl->effects_mode==1)) {
            // Exact/Off with goo left from Mode 3: new goo spawns as usual, and each birth that grows the system past the
            // stock goo size, or that found it full, retires one of its oldest particles next sync (exact_recycle), as the
            // stock system's priority mode would.
            const unsigned budget=exact_budget(n);
            unsigned owed=requested-added; if (n.count>budget) owed+=std::min(added,n.count-budget);
            n.exact_owed=std::min(n.cap,n.exact_owed+owed);
        }
        // Rows past the native admission continue in the cheap pool, after the native newborns.
        if (overflow && added==limit) { birth_simple(n,input,limit,overflow,added); added+=overflow; }
        field<uint32_t>(n.f,0x2c)=added; field<uint32_t>(n.f,0x28)=before+added;
        wc.add(w1::f_add_admitted,added); n.step_added+=added; n.births_since+=added; n.clipped_since+=requested-added;
        return added;
    } catch(const std::exception& e) { wc.add(w1::f_add_errors); fail(n,e.what()); field<uint32_t>(n.f,0x2c)=0; return 0; }
}
void __fastcall update_hook(void* fluid,void*,const UD& input) {
    Node* np=find_fluid(fluid); if (!np || np->broken) return;
    Node& n=*np; n.wc.add(w1::f_upd_calls); n.wc.add(w1::f_upd_ids,input.count);
    ++n.flushes; n.wc.add(w1::f_flushes);   // a flush delivers every kill notification queued so far (see release_held)
    try {
        if (!input.ids || input.count>n.cap) throw std::runtime_error("Unsupported particle-order update");
        std::vector<uint32_t> ids,flags; std::vector<Vec3> forces;
        for (unsigned i=0;i<input.count;++i) {
            uint32_t rid=*(uint32_t*)((char*)input.ids+i*input.id_stride);
            uint32_t flag=input.flags?*(uint32_t*)((char*)input.flags+i*input.flag_stride):0;
            unsigned native=n.bridge.native_id(rid);
            if (native==absent) {
                if (rid<n.cap && (flag&1) && (n.bridge.state(rid)==Resting || n.bridge.state(rid)==Retiring)) { n.bridge.dismiss(rid); n.wc.add(w1::f_upd_dismissed); }
                else if (rid<n.cap && (flag&1) && n.bridge.state(rid)==Free) n.wc.add(w1::f_upd_stale_kill);   // late kill of a released (possibly held) slot: ignored
                if(n.simple && input.force && !(flag&1) && rid<n.cap)
                    n.simple->force(n.bridge,rid,*(Vec3*)((char*)input.force+i*input.fs),input.mode);
                continue;
            }
            ids.push_back(native); flags.push_back(flag);
            if (input.force) forces.push_back(*(Vec3*)((char*)input.force+i*input.fs));
        }
        n.wc.add(w1::f_upd_forwarded,ids.size());
        if (!ids.empty()) {
            UD u={input.mode,(uint32_t)ids.size(),forces.empty()?nullptr:forces.data(),input.flags?flags.data():nullptr,
                ids.data(),12,4,4}; ((Update)n.original_vt[17])(fluid,u);
        }
    } catch(const std::exception& e) { fail(n,e.what()); }
}
void __fastcall remove_hook(void* fluid,void*) {
    Node* n=find_fluid(fluid); if (!n) return;
    n->wc.add(w1::f_remove_calls);
    try {
        for (unsigned id=0;id<n->cap;++id) if (n->bridge.state(id)==Resting || n->bridge.state(id)==Retiring) n->bridge.dismiss(id);
        ((Plain)n->original_vt[6])(fluid);
    } catch(const std::exception& e) { fail(*n,e.what()); }
}
void detach(Node& n) {
    n.simple.reset();
    if (n.profile_nopi) ((void(__thiscall*)(void*,unsigned))n.original_vt[21])(n.fluid,n.original_method);
    ((void(__thiscall*)(void*,const PD&))n.original_vt[7])(n.fluid,n.original_pd);
    ((void(__thiscall*)(void*,const IDD&))n.original_vt[9])(n.fluid,n.original_delete);
    ((void(__thiscall*)(void*,const IDD&))n.original_vt[11])(n.fluid,n.original_create);
    ((void(__thiscall*)(void*,const PKD&))n.original_vt[18])(n.fluid,n.original_packets);
    ((void(__thiscall*)(void*,unsigned,bool))n.original_vt[56])(n.fluid,32,n.priority);
    *(void***)n.fluid=n.original_vt;
    n.wc.set(w1::f_attached,0);
}
void recover(Node& n) {
    // Completed-step fallback: ordinary owner deletion clears all cosmetic
    // metadata before returning to native IDs. Stock fluid assets are untouched.
    ((Plain)n.original_vt[6])(n.fluid);
    auto ids=field<uint32_t*>(n.f,0x20); auto owners=field<Ownership*>(n.f,0xc); unsigned count=0;
    for (unsigned id=0;id<n.cap;++id) if (owners[id].emitter) ids[count++]=id;
    field<uint32_t>(n.f,0x30)=count; field<uint32_t>(n.f,0x60)=1;
    original_sync(n.f); detach(n);
    field<uint32_t>(n.f,0x28)=field<uint32_t>(n.f,0x2c)=field<uint32_t>(n.f,0x30)=field<uint32_t>(n.f,0x34)=0;
    logf_("par/bl2/liquid: recovered enhanced pool; retirement disabled for this instance");
}
void attach(void* f) {
    void* fluid=field<void*>(f,0); void* owner=field<void*>(f,0x4c);
    if (!fluid || !owner || field<void*>(owner,0xa4)!=f) throw std::runtime_error("Fluid owner backlink mismatch");
    auto core=(char*)GetModuleHandleA("PhysXCore.dll");
    if (!core || *(void***)fluid!=(void**)(core+0x2a82a8)) throw std::runtime_error("Unsupported native fluid vtable");
    unsigned cap=field<unsigned>(owner,0x44)+field<unsigned>(owner,0x48);
    void* sdk=NxGetPhysicsSDK(); if (!sdk) throw std::runtime_error("Missing native SDK");
    float pc=((float(__thiscall*)(void*,unsigned))slot(sdk,3))(sdk,78);
    if (!cap || cap>65535 || !std::isfinite(pc) || pc<1 || pc>65535 || field<unsigned>(f,0x28)>cap)
        throw std::runtime_error("Unsupported renderer allocation");
    float cell=((float(__thiscall*)(void*))slot(fluid,60))(fluid)*
        ((unsigned(__thiscall*)(void*))slot(fluid,63))(fluid)/((float(__thiscall*)(void*))slot(fluid,64))(fluid);
    auto n=std::unique_ptr<Node>(new Node(f,cap,(unsigned)pc,cell));
    n->original_vt=*(void***)fluid; memcpy(n->vt,n->original_vt,sizeof(n->vt));
    n->original_method=((unsigned(__thiscall*)(void*))slot(fluid,20))(fluid);
    n->visual_rest_density=((float(__thiscall*)(void*))slot(fluid,65))(fluid);
    if (!std::isfinite(n->visual_rest_density) || n->visual_rest_density<=0) throw std::runtime_error("Invalid authored rest density");
    if (g_profile_nopi_after) n->profile_started=ticks();
    // Nx descriptors have non-trivial SDK destructors, so even the 8-byte
    // packet descriptor uses a hidden return pointer (not EDX:EAX).
    ((void*(__thiscall*)(void*,PD*))slot(fluid,8))(fluid,&n->original_pd);
    ((void*(__thiscall*)(void*,IDD*))slot(fluid,10))(fluid,&n->original_delete);
    ((void*(__thiscall*)(void*,IDD*))slot(fluid,12))(fluid,&n->original_create);
    ((void*(__thiscall*)(void*,PKD*))slot(fluid,19))(fluid,&n->original_packets);
    if (n->original_pd.count!=(uint32_t*)((char*)f+0x28) || n->original_pd.ps!=36 || n->original_pd.is!=36 ||
        n->original_pd.id!=(char*)field<void*>(f,8)+28 || !n->original_pd.normal || n->original_pd.life || n->original_pd.flags)
        throw std::runtime_error("Unsupported particle output descriptor");
    n->count=field<unsigned>(f,0x28); n->npackets=field<unsigned>(f,0x34);
    if (n->npackets>n->packet_cap) throw std::runtime_error("Packet allocation overflow");
    memcpy(n->particles.data(),field<void*>(f,8),n->count*36);
    memcpy(n->normals.data(),field<void*>(f,0x18),n->count*12);
    memcpy(n->packets.data(),field<void*>(f,0x24),n->npackets*36);
    std::vector<uint32_t> initial; for (unsigned i=0;i<n->count;++i) {
        const auto& p=n->particles[i]; initial.push_back(p.id);
        n->visual_density.at(p.id)=std::isfinite(p.density)&&p.density>0?p.density:n->visual_rest_density;
    }
    n->bridge.adopt_existing(initial);
    n->bridge.compose({n->particles.begin(),n->particles.begin()+n->count},
        {n->normals.begin(),n->normals.begin()+n->count},{n->packets.begin(),n->packets.begin()+n->npackets});
    PD pd={&n->count,n->particles.data(),(char*)n->particles.data()+12,n->life.data(),(char*)n->particles.data()+24,
        (char*)n->particles.data()+28,n->flags.data(),n->normals.data(),36,36,4,36,36,4,12,nullptr};
    IDD created={&n->ncreated,n->created.data(),4,nullptr},deleted={&n->ndeleted,n->deleted.data(),4,nullptr};
    PKD packets={n->packets.data(),&n->npackets};
    n->priority=((bool(__thiscall*)(void*,unsigned))slot(fluid,57))(fluid,32);
    n->ceiling=field<unsigned>(owner,0x44); if (!n->ceiling || n->ceiling>cap) n->ceiling=cap;
    n->wc.set(w1::f_priority_flag_attach,n->priority?1:0);
    // Finish all allocating operations before native descriptors can point
    // into this storage. A failed map allocation must not free live buffers.
    if(g_hybrid_motion) { n->simple.reset(new bl2_simple_liquid::Pool(fluid,cap,(unsigned)pc)); n->simple->sleep_after=g_goo_sleep; n->simple->doze_every=g_goo_doze; n->simple->sentinel_every=g_goo_sentinel; n->simple->kill_defer_max=g_goo_kill_defer; n->simple->base_pressure=g_goo_pressure; n->simple->set_separation(g_goo_separation); }
    Node* bound=n.get(); nodes.emplace(f,std::move(n));
    ((void(__thiscall*)(void*,const PD&))slot(fluid,7))(fluid,pd);
    ((void(__thiscall*)(void*,const IDD&))slot(fluid,9))(fluid,deleted);
    ((void(__thiscall*)(void*,const IDD&))slot(fluid,11))(fluid,created);
    ((void(__thiscall*)(void*,const PKD&))slot(fluid,18))(fluid,packets);
    // Budget births against visible slots instead of priority-recycling a
    // native ID whose frozen renderer payload is still owned.
    ((void(__thiscall*)(void*,unsigned,bool))slot(fluid,56))(fluid,32,false);
    // W1: did the Np-level setFlag take effect? (read-only query; see FINDINGS.md Appendix C item 1)
    bound->wc.set(w1::f_priority_flag_after,((bool(__thiscall*)(void*,unsigned))slot(fluid,57))(fluid,32)?1:0);
    bound->wc.set(w1::f_cap,cap); bound->wc.set(w1::f_owner_max,field<unsigned>(owner,0x44));
    bound->wc.set(w1::f_owner_reserve,field<unsigned>(owner,0x48)); bound->wc.set(w1::f_packet_cap,(unsigned)pc);
    bound->wc.set(w1::f_track_resting,bound->reserve.enabled?0:1); bound->wc.set(w1::f_broken,0); bound->wc.set(w1::f_attached,1);
    bound->wc.set(w1::f_reserve_enabled,bound->reserve.enabled?1:0); bound->wc.set(w1::f_reserve_low,bound->reserve.low);
    bound->wc.set(w1::f_reserve_high,bound->reserve.high); bound->wc.set(w1::f_reserve_max_evict,bound->reserve.max_evict);
    bound->wc.set(w1::f_ceiling,bound->ceiling); bound->wc.set(w1::f_retire_max,bound->reserve.retire_max); bound->wc.set(w1::f_burst_max,bound->reserve.burst_max);
    bound->wc.set(w1::f_native_fallback,bound->reserve.native_fallback?1:0);
    bound->vt[5]=(void*)add_hook; bound->vt[6]=(void*)remove_hook; bound->vt[17]=(void*)update_hook;
    *(void***)fluid=bound->vt;
    if (g_simple_births && requested()) {
        ((void(__thiscall*)(void*,unsigned))bound->original_vt[21])(fluid,2);
        bound->profile_nopi=true;
    }
    logf_("par/bl2/liquid: attached enhanced goo %p capacity %u packets %u",f,cap,(unsigned)pc);
    if(bound->simple) {
        logf_("par/bl2/liquid: moving hybrid ON: settled goo transfers to a private native NPI pool; original renderer/material and lifetime retained");
        if(g_goo_sleep>0 && g_goo_doze) logf_("par/bl2/liquid: goo doze LOD ON: NPI goo still for %.2f s (speed below %.2f, in contact) stays simulated but refreshes every %u syncs, drawn motionless; speed above %.2f returns it to full rate; sentinels 1 in %u (others sleep outside the pool, woken within %.2f of a pushed sentinel)",
            g_goo_sleep,bound->simple->sleep_speed,g_goo_doze,bound->simple->wake_speed,g_goo_sentinel>1?g_goo_sentinel:1,4*bound->simple->interaction_radius());
        else if(g_goo_sleep>0) logf_("par/bl2/liquid: goo sleep LOD ON: NPI goo still for %.2f s (speed below %.2f, in contact) becomes a frozen visual until a force wakes it",
            g_goo_sleep,bound->simple->sleep_speed);
        if(g_goo_interactions) logf_("par/bl2/liquid: cohesion v8 ON: birth pull 5x -> 0.1x over 6s; original v6 spacing; detail radius %.3f, broad reach %.3f, spacing %.3f, group quiet radius %.3f; correction cap 0.20",
            bound->simple->interaction_radius(),4*bound->simple->interaction_radius(),
            .6f*bound->simple->interaction_radius(),1.2f*bound->simple->interaction_radius());
        if(g_goo_interactions) logf_("par/bl2/liquid: goo separation %s: every pass pushes apart all goo closer than %.3f (rest spacing); still goo is an obstacle",
            bound->simple->separation_spacing()>0?"ON":"OFF",bound->simple->separation_spacing());
    }
    if (g_simple_births) logf_("par/bl2/liquid: simple births ON: Mode 3 goo enters native NPI directly; no fresh SPH budget; bootstrap particles transfer in batches of 4096; original method restored for new Exact/Off births");
    else if (g_hybrid) logf_("par/bl2/liquid: hybrid ON: fresh particles retain native method %u and authored collision; settled particles become permanent cheap visuals (%.2f s minimum age, %.2f s dwell, 0.15 s contact grace); fresh admission cap %u (overflow %s); native fallback culling OFF",
                        bound->original_method,g_sph_age,g_sph_dwell,g_hybrid_native_max,g_hybrid_overflow?"to the cheap pool":"dropped");
    if (g_reserve.enabled) {
        if (bound->reserve.enabled) logf_("par/bl2/liquid: reserve maintenance ON for %p: usable room under the %u-particle ceiling, evict oldest resting below %u, refill to %u (at most %u per step, targets adapt up to %u); retire up to %u per step; native fallback %s (max %u per step, min age %u ms)",
                                         f,bound->ceiling,bound->reserve.low,bound->reserve.high,bound->reserve.max_evict,bound->reserve.burst_max,bound->reserve.retire_max,
                                         bound->reserve.native_fallback?"ON":"off",bound->reserve.native_max,bound->reserve.native_min_age_ms);
        else logf_("par/bl2/liquid: reserve maintenance requested but off for %p: pool of %u slots is too small",f,cap);
    }
}
#define U64(x) ((unsigned long long)(x))
// W1 log lines, two per sample so each stays well inside logf_'s 1024-byte buffer. Cumulative values; diff two lines for a rate.
void w1_log(Node& n) {
    const w1::Counters& c=n.wc;
    logf_("par/bl2/liquid: W1 step %I64u pool free %u (min %u) resting %u frozen %u live %u visible %u registered %u events %u cap %u",
          U64(n.steps),(unsigned)c.get(w1::f_free_now),(unsigned)c.get(w1::f_free_min),(unsigned)c.get(w1::f_resting_now),
          (unsigned)c.get(w1::f_frozen_now),(unsigned)c.get(w1::f_native_live_now),(unsigned)c.get(w1::f_visible_now),
          (unsigned)c.get(w1::f_registered_now),(unsigned)c.get(w1::f_events_last_sync),(unsigned)c.get(w1::f_cap));
    logf_("par/bl2/liquid: W1 upstream demand %I64u kept %I64u removed %I64u full_calls %I64u g1_floor %I64u | adapter requested %I64u admitted %I64u clip_free %I64u clip_native %I64u zero_free %I64u | bridge evicted %I64u expired %I64u dismissed %I64u | budget value %u total %u culled_ours %I64u",
          U64(c.get(w1::f_xfer_demand)),U64(c.get(w1::f_xfer_kept)),U64(c.get(w1::f_xfer_removed)),U64(c.get(w1::f_xfer_full_calls)),
          U64(c.get(w1::f_xfer_g1_floor)),U64(c.get(w1::f_add_requested)),U64(c.get(w1::f_add_admitted)),U64(c.get(w1::f_add_clipped_free)),
          U64(c.get(w1::f_add_clipped_native)),U64(c.get(w1::f_add_zero_free_calls)),U64(c.get(w1::f_br_evicted)),U64(c.get(w1::f_br_expired)),
          U64(c.get(w1::f_br_dismissed)),(unsigned)c.get(w1::f_budget_value),(unsigned)c.get(w1::f_budget_total_last),U64(c.get(w1::f_budget_culled_ours)));
    logf_("par/bl2/liquid: W1 stage_us sync %I64u osync %I64u add %I64u simple %I64u goo %I64u samples %I64u pressure %I64u publish %I64u ack %I64u update %I64u",
          U64(c.get(w1::f_sync_us_total)),U64(c.get(w1::f_osync_us_total)),U64(c.get(w1::f_add_us_total)),U64(n.simple_us),
          U64(c.get(w1::f_goo_us_total)),U64(c.get(w1::f_samples_us_total)),U64(c.get(w1::f_pressure_us_total)),
          U64(c.get(w1::f_publish_us_total)),U64(c.get(w1::f_ack_scan_us_total)),U64(c.get(w1::f_native_update_us_total)));
    if (n.reserve.enabled)
        logf_("par/bl2/liquid: W1 reserve low %u high %u max %u | checked %I64u runs %I64u evicted %I64u short %I64u capped %I64u work_max %I64u soon_free_min %u | maint_us max %I64u",
              n.reserve.low,n.reserve.high,n.reserve.max_evict,U64(c.get(w1::f_reserve_checked_steps)),U64(c.get(w1::f_reserve_runs)),
              U64(c.get(w1::f_reserve_evicted)),U64(c.get(w1::f_reserve_short_steps)),U64(c.get(w1::f_reserve_capped_steps)),
              U64(c.get(w1::f_reserve_work_max)),(unsigned)c.get(w1::f_reserve_soon_free_min),U64(c.get(w1::f_maint_us_max)));
}
// Kill notifications the engine has queued for the next flush (PSys+0x14, count at +0x40, 8-byte {id, flag} entries; the
// producer is the owner callback 0x83d5a0 with notify=1). SEH-guarded, bounded, read-only. Returns false if unreadable.
bool read_pending_kills(void* psys,unsigned cap,std::vector<uint32_t>& out,unsigned& count) {
    count=0;
    __try {
        const unsigned total=*(unsigned*)((unsigned char*)psys+0x40);
        const uint32_t* queue=*(uint32_t**)((unsigned char*)psys+0x14);
        if (total>cap*2u+4096u || (total && !queue)) return false;
        count=total;
        for (unsigned i=0;i<total;++i) if ((queue[i*2+1]&1) && queue[i*2]<cap) out.push_back(queue[i*2]);
        return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// One sync of slot supply under the pressure controller (bl2_liquid_pressure.h): evict settled blobs, retire within the
// budget, and delete the oldest native particles when nothing settled can arrive in time. Appends the natives whose
// NX_FP_DELETE the caller must queue to `doomed`. Mode 3 only.
void pressure_step(Node& n,const std::vector<settled_liquid::Sample>& samples,const std::vector<unsigned>& indices,std::vector<uint32_t>& doomed) {
    w1::Counters& c=n.wc; bl2_liquid_pressure::Inputs in;
    in.capacity=n.cap; in.ceiling=n.ceiling; in.births=n.births_since; in.clipped=n.clipped_since; in.dt=n.dt>0?n.dt:1.0/60;
    const uint64_t demand=c.get(w1::f_xfer_demand); in.demand=demand-n.pressure_demand_seen; n.pressure_demand_seen=demand;   // 0 without PXPAR_BL2_W1=1
    n.births_since=n.clipped_since=0;
    n.ctl.begin(n.bridge,in);
    auto run=[&](auto& policy) {
        return bl2_liquid_pressure::step(n.bridge,policy,n.ctl,samples,n.dt,true,[&](uint32_t id) {
            unsigned i=indices.at(id); Particle p=n.particles[i]; if (g_hybrid && !n.simple) p.velocity={0,0,0};
            n.bridge.retire(p,n.normals[i],n.life[i]); policy.retire(id); ++n.retired;
        },[]() -> uint64_t { return g_w1?ticks():0; });
    };
    const auto r=n.hybrid_policy?run(*n.hybrid_policy):run(n.policy);
    c.add(w1::f_pressure_steps); c.add(w1::f_reserve_checked_steps); c.lower(w1::f_reserve_soon_free_min,r.evict.soon_free);
    if (r.evict.ran) {
        c.add(w1::f_reserve_runs); c.add(w1::f_reserve_evicted,r.evict.evicted); c.raise(w1::f_reserve_work_max,r.evict.evicted);
        if (r.evict.short_of_target) c.add(w1::f_reserve_short_steps);
        if (r.evict.capped) c.add(w1::f_reserve_capped_steps);
        if (g_w1) { const uint64_t us=to_us(r.evict_ticks); c.add(w1::f_maint_us_total,us); c.raise(w1::f_maint_us_max,us); c.sample(w1::hb_h_maint_us,us); }
    }
    const uint64_t room=n.ctl.room()>0?(uint64_t)n.ctl.room():0;
    c.set(w1::f_target_low_last,n.ctl.low_target()); c.set(w1::f_target_high_last,n.ctl.high_target()); c.raise(w1::f_target_high_max,n.ctl.high_target());
    c.set(w1::f_room_after_last,room); c.lower(w1::f_room_after_min,room);
    c.add(w1::f_retire_candidates,r.eligible); c.set(w1::f_retire_budget_last,r.budget); c.raise(w1::f_retire_budget_max,r.budget); c.raise(w1::f_retire_eligible_max,r.eligible);
    if (r.eligible>r.retired) { c.add(w1::f_retire_clipped,r.eligible-r.retired); c.add(w1::f_retire_limited_steps); }
    if (r.cull_wanted) { c.add(w1::f_cull_wanted_steps); c.add(w1::f_cull_selected,r.culled); if (r.culled<r.cull_wanted) c.add(w1::f_cull_short_steps); }
    doomed.insert(doomed.end(),r.retire_natives.begin(),r.retire_natives.end());
    doomed.insert(doomed.end(),r.cull_natives.begin(),r.cull_natives.end());
}
// Start of a sync: close the births / upstream-demand window that ran since the previous sync.
void w1_step_begin(Node& n) {
    w1::Counters& c=n.wc;
    if (n.step_added) { c.sample(w1::hb_h_births,n.step_added); c.raise(w1::f_sync_births_max,n.step_added); n.step_added=0; }
    const uint64_t demand=c.get(w1::f_xfer_demand),window=demand-n.demand_seen; n.demand_seen=demand;
    if (window) c.sample(w1::hb_h_demand,window);
}
// End of a sync: pool state, bridge transition counts, optional engine reads and log lines. Reads only.
void w1_step_end(Node& n,unsigned events) {
    w1::Counters& c=n.wc; const BridgeStats& b=n.bridge.stats(); const unsigned free_now=n.bridge.free_count();
    c.add(w1::f_sync_steps); if (!free_now) c.add(w1::f_sync_free_zero_steps);
    c.set(w1::f_upstream_hooks,g_upstream_hooks?1:0); c.set(w1::f_budget_hook,g_budget_hook?1:0);
    c.set(w1::f_attached,1); c.set(w1::f_free_now,free_now); c.lower(w1::f_free_min,free_now); c.set(w1::f_events_last_sync,events);
    c.set(w1::f_frozen_now,n.bridge.frozen_count()); c.set(w1::f_resting_now,n.bridge.resting_count());
    c.set(w1::f_native_live_now,n.count); c.set(w1::f_visible_now,field<uint32_t>(n.f,0x28)); c.set(w1::f_retired,n.retired);
    if (n.resting!=n.bridge.frozen_count()) c.add(w1::f_frozen_mismatch);   // cross-check of the O(1) count against the full scan
    c.set(w1::f_br_births,b.births); c.set(w1::f_br_retired,b.retired); c.set(w1::f_br_confirmed,b.confirmed);
    c.set(w1::f_br_native_deaths,b.native_deaths); c.set(w1::f_br_expired,b.expired); c.set(w1::f_br_dismissed,b.dismissed);
    c.set(w1::f_br_dismiss_deferred,b.dismiss_deferred); c.set(w1::f_br_evicted,b.evicted); c.set(w1::f_br_woken,b.woken);
    c.set(w1::f_br_acknowledged,b.acknowledged);
    c.set(w1::f_br_culled,b.culled); c.set(w1::f_br_cull_confirmed,b.cull_confirmed); c.set(w1::f_br_held,b.held); c.set(w1::f_br_released,b.released);
    c.set(w1::f_br_release_timeouts,b.release_timeouts); c.set(w1::f_held_now,n.bridge.held_count());
    if (g_w1) {
        const int registered=w1_registered(n.f); if (registered>=0) c.set(w1::f_registered_now,(uint64_t)registered);
        if (n.steps%60==0) w1_log(n);
        if(g_simple_births && g_ctl && g_ctl->bl2_adaptive_mode==1 && !g_ctl->budget_bench && n.steps%120==0)
            logf_("par/bl2/liquid: Adaptive %u FPS %p quality %.2f frame %.2f ms liquid %.2f ms%s limit %u removed %I64u",par_budget_fps(g_ctl),n.f,
                  adaptive.quality,adaptive.frame_ms,adaptive.liquid_ms,adaptive.game_bound()?" (game-bound, holding)":"",
                  n.adaptive_limit,U64(n.adaptive_removed));
    }
}
// Mode 3/4 -> Exact/Off. Goo the cheap pool or the frozen store still owns otherwise keeps its Mode 3 motion until its
// lifetime ends (never, for immortal goo). Hand it back to the original solver instead, with its position, velocity and
// remaining life, as much as the stock goo system could hold (exact_budget). Nothing vanishes at the switch: the rest
// stays drawn in the cheap pool and fades out oldest first over about 2 s of game time, so the stock solver never
// carries more than its usual load (31k handed-back particles made 0.5 s frames). Bounded per sync. addParticles writes
// the newborn rows into the output at once, so this sync's publication already shows them as native particles.
void hand_back(Node& n) {
    if (requested() || !n.bridge.resting_count()) { n.handback_waits=0; return; }
    if(n.profile_nopi) return; // never hand particles back to an unconfirmed Mode 3 method
    // The core's fluid step often stays in flight across several of BL2's simulate/fetch calls, and particles added
    // meanwhile corrupt its id map (see par_bl2_ownfluid.cpp core_fluid, used by ux_fluid_host.inl). Retry at every sync until it is between steps.
    if (const int busy=bl2_simple_liquid::in_step(n.fluid)) {
        if (++n.handback_waits%120==1) logf_("par/bl2/liquid: Exact/Off: %u Mode 3 goo waiting for the native step to finish (%s, %u syncs)",
                                              n.bridge.resting_count(),busy<0?"state unreadable":"in flight",n.handback_waits);
        return;
    }
    n.handback_waits=0;
    const unsigned budget=exact_budget(n),room=n.count<budget?budget-n.count:0,resting=n.bridge.resting_count();
    if (resting>room) {
        const float dt=n.dt>0?n.dt:1.f/60;
        n.handback_faded+=n.bridge.evict_oldest_resting(std::min(4096u,std::max(64u,unsigned((resting-room)*std::min(1.f,dt/2)))));
    }
    std::vector<uint32_t> renderers; std::vector<Vec3> positions,velocities; std::vector<float> lives;
    for (uint32_t rid=n.bridge.oldest_resting();rid!=absent && renderers.size()<std::min(4096u,room);rid=n.bridge.next_resting(rid)) {
        const Slot& s=n.bridge.resting(rid);
        if (s.life<=0) continue;
        renderers.push_back(rid); positions.push_back(s.frozen.position); velocities.push_back(s.frozen.velocity);
        lives.push_back(s.life==std::numeric_limits<float>::max()?0.f:s.life); // native zero lifetime means immortal
    }
    if (renderers.empty()) {
        if (n.steps%120==0 && n.bridge.resting_count()) logf_("par/bl2/liquid: Exact/Off: %u Mode 3 goo fading out past the stock size %u (%I64u faded)",
                                                              n.bridge.resting_count(),budget,U64(n.handback_faded));
        return;
    }
    unsigned amount=(unsigned)renderers.size();
    PD input={&amount,positions.data(),velocities.data(),lives.data(),nullptr,nullptr,nullptr,nullptr,12,12,4,0,0,0,0,nullptr};
    n.ncreated=0; const unsigned added=((Add)n.original_vt[5])(n.fluid,input,false);
    if (added>amount || n.ncreated!=added || n.count>n.cap) throw std::runtime_error("Hand-back birth contract changed");
    for (unsigned i=0;i<added;++i) { n.bridge.wake(renderers[i],n.created[i]); n.visual_density.at(n.created[i])=n.visual_rest_density; }
    n.ncreated=0; n.handed_back+=added;
    if (added>=1024 || !n.bridge.resting_count())   // small refills follow every recycled native; not each one
        logf_("par/bl2/liquid: Exact/Off: handed %u Mode 3 goo back to the native solver (%u still resting, %I64u total, %I64u faded)",
              added,n.bridge.resting_count(),U64(n.handed_back),U64(n.handback_faded));
}
// What a goo system may hold in Exact/Off: a Mode 3 clone the stock goo system's size, any other system its own.
unsigned exact_budget(const Node& n) { return g_stock_ceiling && n.f!=g_stock_psys && n.ceiling>g_stock_ceiling?g_stock_ceiling:n.cap; }
// Exact/Off: retire the oldest native goo, for the births that asked for room (add_hook) and, while the system is above
// the stock goo size, a share of the surplus that clears it in about 2 s of game time (also at Off's low frame rates),
// so goo left from Mode 3 fades out instead of keeping the Mode 3 size. Through the ordinary native-death path.
void exact_recycle(Node& n) {
    if (requested()) return;
    const unsigned budget=exact_budget(n),excess=n.count>budget?n.count-budget:0;
    const float dt=n.dt>0?n.dt:1.f/60;
    const unsigned want=std::min(4096u,n.exact_owed+(excess?std::max(16u,unsigned(excess*std::min(1.f,dt/2))):0));
    if (!want) return;
    std::vector<uint32_t> natives; n.bridge.select_oldest_live(want,0,natives);
    const unsigned got=(unsigned)natives.size();
    n.exact_owed=!got?0:n.exact_owed>got?n.exact_owed-got:0;
    if (natives.empty()) return;
    std::vector<uint32_t> flags(natives.size(),1);
    UD u={0,(uint32_t)natives.size(),nullptr,flags.data(),natives.data(),0,4,4};
    ((Update)n.original_vt[17])(n.fluid,u);
    n.exact_recycled+=natives.size();
    if (n.steps%120==0) logf_("par/bl2/liquid: Exact/Off: recycled %I64u old goo for new births (native %u, stock size %u)",U64(n.exact_recycled),n.count,exact_budget(n));
}
// The goo pool's population control in Mode 3/4. With the 60 FPS target (Mode 3) the limit follows the frame time;
// without it (Pro Max: as much goo as the engine allows) the limit is the system's whole room, with the same headroom
// for new shots and the same gradual removal of the oldest goo.
bool pool_control() { return g_simple_births && requested(); }
// W1: how tightly the visible goo (native and resting) is packed, the same measure in every mode: a poly6 sum within the
// authored SPH kernel (2/restParticlesPerMeter), relative to a cubic lattice at the rest spacing. Sampled, at most 4096.
void goo_spacing_log(Node& n) {
    const float h=n.simple->interaction_radius()/1.5f;
    if(!(h>0)) return;
    std::vector<Vec3> pts; pts.reserve(n.count+n.resting);
    for(unsigned i=0;i<n.count;++i) pts.push_back(n.particles[i].position);
    for(uint32_t rid=0;rid<n.cap;++rid) if(n.bridge.state(rid)==Resting) pts.push_back(n.bridge.resting(rid).frozen.position);
    if(pts.size()<2) return;
    static float rest=0;
    if(!rest) for(int x=-2;x<=2;++x) for(int y=-2;y<=2;++y) for(int z=-2;z<=2;++z) { float q=(x*x+y*y+z*z)/4.f; if(q<1) rest+=(1-q)*(1-q)*(1-q); }
    auto cell=[&](float v){ return (int)std::floor(v/h); };
    auto key=[](int x,int y,int z){ return (uint64_t(uint32_t(x)&0x1fffff)<<42)|(uint64_t(uint32_t(y)&0x1fffff)<<21)|uint64_t(uint32_t(z)&0x1fffff); };
    std::unordered_map<uint64_t,std::vector<unsigned>> grid; grid.reserve(pts.size());
    for(unsigned i=0;i<pts.size();++i) grid[key(cell(pts[i].x),cell(pts[i].y),cell(pts[i].z))].push_back(i);
    unsigned hist[8]={}; double sum=0; unsigned m=0;
    const unsigned step=std::max<unsigned>(1,(unsigned)pts.size()/4096);
    for(unsigned i=0;i<pts.size();i+=step) {
        const Vec3 p=pts[i]; const int cx=cell(p.x),cy=cell(p.y),cz=cell(p.z); float d=0;
        for(int dx=-1;dx<=1;++dx) for(int dy=-1;dy<=1;++dy) for(int dz=-1;dz<=1;++dz) {
            auto it=grid.find(key(cx+dx,cy+dy,cz+dz)); if(it==grid.end()) continue;
            for(unsigned j:it->second) { const Vec3 q=pts[j]; const float r2=((q.x-p.x)*(q.x-p.x)+(q.y-p.y)*(q.y-p.y)+(q.z-p.z)*(q.z-p.z))/(h*h);
                if(r2<1) d+=(1-r2)*(1-r2)*(1-r2); }
        }
        d/=rest; sum+=d; ++m; hist[std::min(7,(int)(d*4))]++;
    }
    logf_("par/bl2/liquid: W1 goo packing (%s, kernel %.2f, %u goo) mean %.2fx | <.25 %u <.5 %u <.75 %u <1 %u <1.25 %u <1.5 %u <1.75 %u more %u",
          requested()?"Mode 3/4":"Exact/Off",h,(unsigned)pts.size(),sum/m,hist[0],hist[1],hist[2],hist[3],hist[4],hist[5],hist[6],hist[7]);
}
float adaptive_step(Node& n) {
    // A benchmark holds simulation detail fixed. Mode 3 keeps the authored stock pool even with adaptive detail on.
    const bool stock=stock_population(n);
    bool on=pool_control() && g_ctl && g_ctl->bl2_adaptive_mode==1 && !g_ctl->budget_bench;
    if(g_ctl) adaptive.target_ms=1000.f/par_budget_fps(g_ctl);
    { static unsigned logged_bench=0; unsigned bench=g_ctl?g_ctl->budget_bench:0;
      if(pool_control() && bench!=logged_bench) { logged_bench=bench; logf_("par/bl2/liquid: %s",bench?"benchmark lock: standard simulation detail, no adaptation":"benchmark lock released"); } }
    if(pool_control() && !on) {
        adaptive.reset(); adaptive_running=false;
        if(g_ctl) { adaptive_frames=g_ctl->frames_total; g_ctl->bl2_adaptive_quality=1; g_ctl->bl2_adaptive_frame_ms=0; }
        n.adaptive_limit=std::min(n.cap,n.ceiling?n.ceiling:n.cap);
        if(g_ctl) g_ctl->bl2_adaptive_limit=n.adaptive_limit;
    }
    else if(!on) {
        adaptive.reset(); adaptive_running=false;
        if(g_ctl) { adaptive_frames=g_ctl->frames_total; g_ctl->bl2_adaptive_quality=1;
            g_ctl->bl2_adaptive_frame_ms=0; g_ctl->bl2_adaptive_limit=0; }
        n.adaptive_limit=0; return 1;
    }
    unsigned total=g_ctl->frames_total;
    if(on) {
        const unsigned delta=total-adaptive_frames;
        if(!adaptive_focus()) {
            adaptive_frames=total; adaptive.discard_timing();
            g_ctl->bl2_adaptive_frame_ms=0; return adaptive.quality;
        }
        if(!adaptive_running) { adaptive.reset(); adaptive_frames=total; adaptive_running=true; n.liquid_ticks=0; }
        else if(delta && delta<=PARCTL_FRAMES) {
            unsigned first=delta>64?total-64:adaptive_frames;
            const float liquid=qpc_hz?float(to_us(n.liquid_ticks))/1000.f/delta:-1; n.liquid_ticks=0;
            for(unsigned i=first;i!=total;++i) adaptive.observe(g_ctl->frames[i%PARCTL_FRAMES].ms,liquid);
            adaptive_frames=total;
        } else if(delta) { adaptive_frames=total; adaptive.reset(); }
        unsigned ceiling=std::min(n.cap,n.ceiling?n.ceiling:n.cap);
        n.adaptive_limit=adaptive.limit(ceiling);
        g_ctl->bl2_adaptive_quality=adaptive.quality; g_ctl->bl2_adaptive_frame_ms=adaptive.frame_ms;
        g_ctl->bl2_adaptive_limit=n.adaptive_limit;
    }
    if(stock) {
        n.adaptive_limit=0;  // Births use the original buffer's free slots. Keep the authored lifetime and population.
        g_ctl->bl2_adaptive_limit=std::min(n.cap,n.ceiling);
        return adaptive.quality;
    }
    // A Pro Max buffer can still contain live particles after its emitters return to the stock buffer.
    if(!g_ctl->effects_promax && g_stock_ceiling && n.adaptive_limit>g_stock_ceiling)
        n.adaptive_limit=g_stock_ceiling;
    // One bounded deletion batch per presented frame, through the ordinary
    // owner acknowledgement path. Leave room under the logical budget for new
    // shots, otherwise a full adaptive pool could permanently suppress births.
    if(n.adaptive_frame!=total) {
        n.adaptive_frame=total;
        unsigned occupied=n.bridge.live_count()+n.bridge.frozen_count();
        unsigned goal=n.adaptive_limit-bl2_adaptive::headroom(n.adaptive_limit);
        if(occupied>goal) {
            // The excess spread over about 4 s of frames, not removed in blocks: large removals are visible.
            const float frame_s=adaptive.frame_ms>0?adaptive.frame_ms/1000:1.f/60;
            const unsigned share=std::min(256u,std::max(64u,unsigned((occupied-goal)*frame_s/4)));
            unsigned removed=n.bridge.evict_oldest_resting(share,bl2_adaptive::minimum_lifetime);
            n.adaptive_removed+=removed; g_ctl->bl2_adaptive_removed+=removed;
        }
    }
    return adaptive.quality;
}
// Goo tuner (local\GooTuner.bat): %LOCALAPPDATA%\UnhobbleX\goo-tuning.txt, key=value lines, read again when it changes
// (checked twice a second). Missing keys keep the defaults. Pool sleep/doze settings are restored when a key is removed.
struct GooTuner {
    bl2_goo::Tuning goo; float sleep_after=NAN,sleep_speed=NAN,wake_speed=NAN,doze_every=NAN,sentinel_every=NAN;
    FILETIME stamp={}; ULONGLONG next=0; bool present=false; unsigned generation=0;
} g_tuner;
void tuner_poll() {
    const ULONGLONG now=GetTickCount64(); if(now<g_tuner.next) return; g_tuner.next=now+500;
    char path[MAX_PATH]; if(!GetEnvironmentVariableA("LOCALAPPDATA",path,MAX_PATH-40)) return;
    strcat(path,"\\UnhobbleX\\goo-tuning.txt");
    WIN32_FILE_ATTRIBUTE_DATA a; const bool present=GetFileAttributesExA(path,GetFileExInfoStandard,&a)!=0;
    if(present==g_tuner.present && (!present || CompareFileTime(&a.ftLastWriteTime,&g_tuner.stamp)==0)) return;
    GooTuner t; t.next=g_tuner.next; t.present=present; t.generation=g_tuner.generation+1; unsigned values=0;
    if(present) {
        t.stamp=a.ftLastWriteTime;
        FILE* file=fopen(path,"r"); char line[160];
        if(!file) { g_tuner.next=now+100; return; }   // the tuner is writing it: try again shortly
        struct Key { const char* name; float* value; } keys[]={
            {"separation_distance",&t.goo.separation_distance},{"separation_speed",&t.goo.separation_speed},{"pass_rate",&t.goo.hz},
            {"particles_per_pass",&t.goo.particles},{"checks_per_pass",&t.goo.checks},{"neighbors",&t.goo.neighbors},
            {"pass_budget_us",&t.goo.budget_us},{"cohesion",&t.goo.cohesion},{"repulsion",&t.goo.separation},{"viscosity",&t.goo.viscosity},
            {"gathering",&t.goo.gathering},{"group_cohesion",&t.goo.group_cohesion},{"pressure",&t.goo.pressure},{"max_correction",&t.goo.max_delta},
            {"sleep_after",&t.sleep_after},{"sleep_speed",&t.sleep_speed},{"wake_speed",&t.wake_speed},{"doze_every",&t.doze_every},
            {"sentinel_every",&t.sentinel_every}};
        while(fgets(line,sizeof(line),file)) {
            char* eq=strchr(line,'='); if(!eq || line[0]=='#') continue; *eq=0;
            for(auto& k:keys) if(!strcmp(line,k.name)) { char* end=nullptr; const float v=strtof(eq+1,&end); if(end!=eq+1 && std::isfinite(v)) { *k.value=v; ++values; } }
        }
        fclose(file);
    }
    g_tuner=t;
    logf_("par/bl2/liquid: goo tuner: %u values from %s%s",values,path,present?"":" (file removed: defaults)");
}
void tuner_apply(Node& n) {
    if(!n.simple) return;
    bl2_simple_liquid::Pool& p=*n.simple; p.tuning=g_tuner.goo;
    auto pick=[](float v,float fallback,float lo,float hi){ return std::isfinite(v)?std::max(lo,std::min(hi,v)):fallback; };
    p.sleep_after=pick(g_tuner.sleep_after,g_goo_sleep,0,60); p.sleep_speed=pick(g_tuner.sleep_speed,.05f,0,10);
    p.wake_speed=pick(g_tuner.wake_speed,.25f,0,10);
    p.doze_every=(unsigned)pick(g_tuner.doze_every,(float)g_goo_doze,0,64); p.sentinel_every=(unsigned)pick(g_tuner.sentinel_every,(float)g_goo_sentinel,0,64);
}
void __fastcall sync_hook(void* f,void*) {
    auto it=nodes.find(f); if (it==nodes.end()) { original_sync(f); return; }
    Node& n=*it->second;
    tuner_poll(); tuner_apply(n);
    if (field<void*>(f,0)!=n.fluid) {
        // A native instance can be released/recreated without destroying PSys.
        // Never call a descriptor setter through the old, freed NxFluid.
        logf_("par/bl2/liquid: native instance changed; waiting to reattach %p",f);
        n.wc.set(w1::f_attached,0);
        nodes.erase(it); pending.insert(f);
        if (!field<void*>(f,0)) field<unsigned>(f,0x60)=0;
        original_sync(f); return;
    }
    W1Timer timer(n.wc,w1::f_sync_us_total,w1::f_sync_us_max,w1::hb_h_sync_us);
    const uint64_t work_started=ticks();
    if (!n.broken) try {
        if (requested() && !n.profile_nopi && (g_simple_births || (!g_hybrid && (g_no_interactions || (g_profile_nopi_after && to_us(ticks()-n.profile_started)>=uint64_t(g_profile_nopi_after)*1000000))))) {
            // The completed step is available here; setSimulationMethod is verified from the SDK vtable slots 20/21.
            ((void(__thiscall*)(void*,unsigned))n.original_vt[21])(n.fluid,2);
            if (((unsigned(__thiscall*)(void*))n.original_vt[20])(n.fluid)!=2) throw std::runtime_error("Mode 3 simulation-method switch failed");
            n.profile_nopi=true;
            logf_("par/bl2/liquid: Mode 3 interactions OFF, step %I64u, native %u visible %u; authored density retained",U64(n.steps),n.count,field<unsigned>(f,0x28));
        }
        if (!requested()) restore_native_method(n);
        w1_step_begin(n);
        { W1Timer t(n.wc,w1::f_deletions_us_total,w1::f_deletions_us_max,w1::hb_count); deletions(n); }
        { W1Timer t(n.wc,w1::f_advance_us_total,w1::f_advance_us_max,w1::hb_count); n.bridge.advance_resting(n.dt,requested()); }
        if (g_simple_births && stock_population(n)) {
            // Transfers can be clipped before they reach add_hook. Both
            // observations can describe the same births.
            const unsigned demand=std::max(n.stock_add_demand,n.stock_transfer_demand);
            // Let older native particles finish moving into the cheap pool
            // before selecting victims from it during a mode change.
            if (!n.bridge.live_count() && !n.bridge.retiring_count()) {
                if (demand) n.bridge.recycle_for_births(n.ceiling,demand);
                n.stock_add_demand=n.stock_transfer_demand=0;
            }
        } else {
            n.stock_add_demand=n.stock_transfer_demand=0;
        }
        float quality;
        { W1Timer t(n.wc,w1::f_adaptive_us_total,w1::f_adaptive_us_max,w1::hb_count); quality=adaptive_step(n); }
        if(n.simple) {
            const bool was_active=n.simple->enabled();
            const uint64_t before[]={n.simple->goo_passes,n.simple->goo_checks,n.simple->goo_corrected,n.simple->goo_limited,n.simple->goo_us,n.simple->move_us,n.simple->scan_us};
            const uint64_t t0=g_w1?ticks():0;
            n.simple->sync(n.bridge,n.dt,g_goo_interactions && requested(),quality,requested());
            if(was_active!=n.simple->enabled()) logf_("par/bl2/liquid: mode transition %p: private Mode 3 simulation %s",f,requested()?"enabled":"disabled");
            if(t0) n.simple_us+=to_us(ticks()-t0);
            if(g_w1) {
                n.wc.add(w1::f_goo_passes,n.simple->goo_passes-before[0]); n.wc.add(w1::f_goo_checks,n.simple->goo_checks-before[1]);
                n.wc.add(w1::f_goo_corrected,n.simple->goo_corrected-before[2]); n.wc.add(w1::f_goo_limited,n.simple->goo_limited-before[3]);
                n.wc.add(w1::f_goo_us_total,n.simple->goo_us-before[4]); n.wc.raise(w1::f_goo_us_max,n.simple->goo_max_us);
                n.wc.add(w1::f_simple_move_us_total,n.simple->move_us-before[5]); n.wc.raise(w1::f_simple_move_us_max,n.simple->move_max_us);
                n.wc.add(w1::f_simple_scan_us_total,n.simple->scan_us-before[6]); n.wc.raise(w1::f_simple_scan_us_max,n.simple->scan_max_us);
            }
        }
        hand_back(n); exact_recycle(n);
        // Adaptive owns the population reserve while selected. The ordinary
        // burst-demand reserve can exceed the smaller adaptive ceiling and
        // otherwise repeatedly evict the same pool down to zero.
        const bool adaptive_on=pool_control();
        const bool pressure=n.reserve.enabled && requested() && !adaptive_on;
        if(adaptive_on) {
            n.births_since=n.clipped_since=0;
            n.pressure_demand_seen=n.wc.get(w1::f_xfer_demand);
        }
        if (n.reserve.enabled) n.bridge.release_held(n.flushes,8);     // slots held for a delayed kill whose flush has now happened
        std::vector<settled_liquid::Sample> samples;
        std::vector<unsigned> indices(n.cap,absent);
        {
        W1Timer t(n.wc,w1::f_samples_us_total,w1::f_samples_us_max,w1::hb_count);
        if(n.count>n.cap) throw std::runtime_error("Particle allocation overflow");
        for (unsigned i=0;i<n.count;++i) {
            auto& p=n.particles[i]; unsigned rid=n.bridge.renderer_id(p.id); indices.at(p.id)=i;
            if (n.profile_nopi) p.density=n.visual_density.at(p.id);
            else if (std::isfinite(p.density) && p.density>0) n.visual_density.at(p.id)=p.density;
            if (n.bridge.state(rid)==Live && !n.bridge.culling(rid)) samples.push_back({p.id,n.flags[i],p.position,p.velocity,n.normals[i],p.density,n.life[i]});
        }
        }
        std::vector<uint32_t> doomed;      // natives to delete this sync: retired blobs and, under pressure, the oldest-native fallback
        {
        W1Timer t(n.wc,w1::f_pressure_us_total,w1::f_pressure_us_max,w1::hb_count);
        if (g_simple_births && requested()) {
            // Bootstrap particles / particles born in Exact can already exist
            // on attachment. Move them out in bounded batches, retaining motion.
            n.hybrid_policy->observe(samples,n.dt,true);
            for (const auto& s:samples) {
                if (doomed.size()>=4096) break;
                if (!std::isfinite(s.life) || s.life<0) continue;
                unsigned i=indices.at(s.id);
                const float life=s.life==0?std::numeric_limits<float>::max():s.life;
                n.bridge.retire(n.particles[i],n.normals[i],life);
                n.hybrid_policy->retire(s.id,true); doomed.push_back(s.id); ++n.retired;
            }
            // Direct births still need ordinary pressure recycling.
            if (pressure && samples.empty()) pressure_step(n,samples,indices,doomed);
        }
        else if (pressure) pressure_step(n,samples,indices,doomed);
        else {
            auto candidates=n.hybrid_policy?n.hybrid_policy->observe(samples,n.dt,requested()):n.policy.observe(samples,n.dt,requested());
            n.wc.add(w1::f_retire_candidates,candidates.size());
            if (candidates.size()>256) { n.wc.add(w1::f_retire_clipped,candidates.size()-256); candidates.resize(256); }
            const unsigned live=n.bridge.live_count()-n.bridge.culling_count();
            if(n.reserve.active_min && candidates.size()>(live>n.reserve.active_min?live-n.reserve.active_min:0))
                candidates.resize(live>n.reserve.active_min?live-n.reserve.active_min:0);
            for (unsigned id:candidates) {
                unsigned i=indices.at(id);
                Particle p=n.particles[i]; if (g_hybrid && !n.simple) p.velocity={0,0,0};
                n.bridge.retire(p,n.normals[i],n.life[i]);
                if(n.hybrid_policy) n.hybrid_policy->retire(id); else n.policy.retire(id);
                ++n.retired;
            }
            doomed=candidates;
        }
        }
        if (!doomed.empty()) {
            W1Timer t(n.wc,w1::f_native_update_us_total,w1::f_native_update_us_max,w1::hb_count);
            std::vector<uint32_t> flags(doomed.size(),1);
            UD u={0,(uint32_t)doomed.size(),nullptr,flags.data(),doomed.data(),0,4,4};
            ((Update)n.original_vt[17])(n.fluid,u);
        }
        { W1Timer t(n.wc,w1::f_publish_us_total,w1::f_publish_us_max,w1::hb_count); publish(n); }
        const unsigned events=(unsigned)n.bridge.deletion_events().size();
        // Kill notifications queued but not yet flushed belong to blobs the engine still thinks it owns. A slot released now
        // must not be reborn before they are delivered, or the kill would hit the newborn (WINDOWS_ROUND2_REVIEW.md).
        std::vector<uint32_t> queued_kills; unsigned queued=0; bool queue_ok=true;
        if (n.reserve.enabled) {
            queue_ok=read_pending_kills(f,n.cap,queued_kills,queued);
            n.wc.raise(w1::f_kill_queue_max,queued); if (!queue_ok) { n.wc.add(w1::f_kill_queue_errors); n.wc.add(w1::f_kill_hold_all_steps); }
        }
        n.liquid_ticks+=ticks()-work_started;
        { W1Timer ot(n.wc,w1::f_osync_us_total,w1::f_osync_us_max,w1::hb_h_osync_us); original_sync(f); }
        {
        W1Timer t(n.wc,w1::f_ack_scan_us_total,w1::f_ack_scan_us_max,w1::hb_count);
        if (n.reserve.enabled) { bl2_liquid_renderer::Hold hold; hold.ids=&queued_kills; hold.all=!queue_ok; hold.epoch=n.flushes; n.bridge.acknowledge_engine_deletes(hold); }
        else n.bridge.acknowledge_engine_deletes();
        n.resting=0; for (unsigned id=0;id<n.cap;++id) if (n.bridge.state(id)==Resting || n.bridge.state(id)==Retiring) ++n.resting;
        }
        if (++n.steps%120==0) logf_("par/bl2/liquid: native %u visible %u resting %u retired %I64u",n.count,field<unsigned>(f,0x28),n.resting,n.retired);
        if (g_w1 && n.steps%60==0 && n.simple) goo_spacing_log(n);
        if (g_w1 && n.steps%60==0 && !n.profile_nopi && n.count) {
            // Density the original solver produced, relative to the authored rest density (the renderer sizes sprites by it).
            unsigned hist[8]={}; double sum=0; unsigned m=0;
            for (unsigned i=0;i<n.count;++i) { float d=n.particles[i].density/n.visual_rest_density; if (!std::isfinite(d)) continue;
                sum+=d; ++m; hist[std::min(7,(int)(d*4))]++; }
            if (m) logf_("par/bl2/liquid: W1 sph density rest %.1f mean %.2fx | <.25 %u <.5 %u <.75 %u <1 %u <1.25 %u <1.5 %u <1.75 %u more %u",n.visual_rest_density,sum/m,
                         hist[0],hist[1],hist[2],hist[3],hist[4],hist[5],hist[6],hist[7]);
        }
        if(n.simple && n.steps%120==0) logf_("par/bl2/liquid: NPI live %u transferred %I64u removed %I64u drained %I64u updates %I64u waits %I64u pending %u slept %I64u woken %I64u | dozing %u dozed %I64u doze_woken %I64u skipped %I64u sentinel_wakes %I64u kill_deferred %I64u | birth admission mean %.1f ms max %.1f ms (%I64u)",
            n.simple->live(),n.simple->admitted,n.simple->removed,n.simple->drained,n.simple->updates,n.simple->waits,n.simple->last_pending,n.simple->slept,n.simple->woken,
            n.simple->dozers,n.simple->dozed,n.simple->doze_woken,n.simple->doze_skipped,n.simple->sentinel_wakes,n.simple->deferred_kill_syncs,
            n.simple->admit_young?1000*n.simple->admit_age_sum/n.simple->admit_young:0.0,1000*n.simple->admit_age_max,n.simple->admit_young);
        if(n.simple && n.steps%120==0 && g_goo_interactions) logf_("par/bl2/liquid: goo interactions passes %I64u corrected %I64u checks %I64u limited %I64u game_us %I64u max_us %I64u worker_us %I64u max_us %I64u | separation overlaps %I64u pushed %I64u us %I64u",
            n.simple->goo_passes,n.simple->goo_corrected,n.simple->goo_checks,n.simple->goo_limited,n.simple->goo_us,n.simple->goo_max_us,
            n.simple->goo_worker_us,n.simple->goo_worker_max_us,n.simple->goo_overlaps,n.simple->goo_separated,n.simple->goo_separation_us);
        w1_step_end(n,events);
        n.dt=0;
        if (!n.count && !field<unsigned>(f,0x28)) {
            // Hand the empty fluid back BEFORE BL2's normal cleanup releases
            // it. PSys survives and may later create a different NxFluid.
            detach(n); nodes.erase(it); pending.insert(f);
            logf_("par/bl2/liquid: drained enhanced pool; detached before native release %p",f);
            return;
        }
    } catch(const std::exception& e) { fail(n,e.what()); }
    if (n.broken) { recover(n); rejected.insert(f); nodes.erase(it); }
}
void __fastcall packets_hook(void* f,void*) {
    original_packets_sync(f);
    // BL2 allocates PSys before its first emission creates NxFluid. This is a
    // normal waiting state, not an unsupported renderer contract.
    if (pending.count(f) && requested() && field<void*>(f,0) && field<unsigned>(f,0x28)) {
        pending.erase(f);
        try { attach(f); } catch(const std::exception& e) { rejected.insert(f); logf_("par/bl2/liquid: attach rejected: %s",e.what()); }
    }
}
void __fastcall advance_hook(void* f,void*,float dt) {
    auto it=nodes.find(f); if (it!=nodes.end()) {
        Node& n=*it->second; n.dt=std::isfinite(dt)&&dt>=0?std::min(dt,0.25f):0;
        if (n.profile_nopi && !requested() && field<void*>(f,0)==n.fluid) {
            restore_native_method(n);
        }
    }
    original_advance(f,dt);
}
void __fastcall destroy_hook(void* f,void*) {
    if (f==g_stock_psys) g_stock_psys=nullptr;
    pending.erase(f);
    rejected.erase(f);
    auto it=nodes.find(f);
    if (it!=nodes.end()) {
        logf_("par/bl2/liquid: detaching destroyed goo %p",f);
        if (field<void*>(f,0)==it->second->fluid) detach(*it->second);
        nodes.erase(it);
    }
    w1_release(f);
    original_destroy(f);
}
// CRC-32 of a whole file, table-driven: the game's 27 MB executable took ~390 ms bit by bit, a hitch on the game thread at the first goo.
unsigned crc_file(const char* path) {
    static unsigned table[256]; static bool made=false;
    if (!made) { for (unsigned i=0;i<256;++i) { unsigned c=i; for(int k=0;k<8;++k)c=(c>>1)^((c&1)?0xedb88320u:0u); table[i]=c; } made=true; }
    FILE* f=fopen(path,"rb"); if (!f) return 0;
    unsigned c=~0u; static thread_local unsigned char b[65536]; size_t n;
    while ((n=fread(b,1,sizeof(b),f))) for(size_t i=0;i<n;++i) c=table[(c^b[i])&255]^(c>>8);
    fclose(f); return ~c;
}
// The two checksums install() checks, computed ahead of time by PhysXParLiquidPrewarm (the bridge's start thread); 0 until known.
volatile LONG g_crc_exe=0,g_crc_core=0;
// module nullptr: the game's executable (GetModuleFileName's meaning); a DLL not loaded yet is skipped by the caller.
unsigned module_crc(HMODULE module,volatile LONG* cache) {
    if (*cache) return (unsigned)*cache;
    char path[MAX_PATH]; if (!GetModuleFileNameA(module,path,sizeof(path))) return 0;
    unsigned c=crc_file(path); InterlockedExchange(cache,(LONG)c); return c;
}
void patch(void* p,void* target,bool call) {
    DWORD old; VirtualProtect(p,5,PAGE_EXECUTE_READWRITE,&old);
    auto b=(unsigned char*)p; b[0]=call?0xe8:0xe9; *(int*)(b+1)=(int)((char*)target-(char*)p-5);
    VirtualProtect(p,5,old,&old); FlushInstructionCache(GetCurrentProcess(),p,5);
}
// ---- W1 upstream observation (PXPAR_BL2_W1=1) ------------------------------------------------------------------
// Pass-through wrappers on the DIRECT call sites of the two emitter transfer functions and of the global particle
// budget cull (the only call sites that exist; no indirect or tail-jump references were found in the image).
// Each wrapper reads state, makes the one original call with unchanged arguments, then reads again. A faulting read
// is caught and counted; it never prevents or alters the original call. Offsets are specific to the CRC-checked
// executable and are derived in FINDINGS.md section 2.2 (emitter +0xac count, +0xa8 stride; sprite system chain
// +0x154 -> +0x5c -> +0xa4, mesh +0x134 -> +0x44 -> +0xa4; manager +0x14 list, +0x18 count, +0x30 budget, +4 skip flag).
struct XferProbe { bool ok; void* psys; int count; unsigned stride; bool mirror; int committed; int cap;
    void* destination; int pending, destination_count; unsigned pending_offset; };
bool xfer_before(void* self,bool mesh,XferProbe& p) {
    p.ok=false; p.psys=nullptr; p.count=0; p.stride=0; p.mirror=false; p.committed=0; p.cap=0;
    p.destination=self; p.pending=0; p.destination_count=0; p.pending_offset=mesh?0x138:0x158;
    __try {
        unsigned char* e=(unsigned char*)self;
        unsigned char* chain=*(unsigned char**)(e+(mesh?0x134:0x154));
        void* owner=*(void**)(chain+(mesh?0x44:0x5c));
        p.psys=*(void**)((unsigned char*)owner+0xa4);
        if (!g_w1 && p.psys!=g_stock_psys) return false;
        p.count=*(int*)(e+0xac); p.stride=*(unsigned*)(e+0xa8);
        if (!g_w1) return true;
        p.mirror=*(void**)(e+(mesh?0x168:0x184))!=nullptr;    // companion emitter component; successful transfers remove source rows too
        if (p.mirror) {
            auto component=*(unsigned char**)(e+(mesh?0x168:0x184));
            auto emitter_template=*(unsigned char**)(component+0x210);
            auto templates=*(void***)(emitter_template+0x50);
            int total=*(int*)(emitter_template+0x54), index=-1;
            if (total<0 || total>4096) return false;
            for (int i=0;i<total;++i) if (templates[i]==*(void**)(e+4)) { index=i; break; }
            if (index<0 || index>=*(int*)(component+0x224)) return false;
            p.destination=(*(void***)(component+0x220))[index];
            if (!p.destination) return false;
        }
        p.pending=field<int>(p.destination,p.pending_offset);
        p.destination_count=field<int>(p.destination,0xac);
        if (g_w1 && w1_find(p.psys)) {                        // the room estimate is diagnostic only
            unsigned char* authored=*(unsigned char**)((unsigned char*)p.psys+0x4c);
            p.cap=*(int*)(authored+0x44)+*(int*)(authored+0x48);
            p.committed=real_registered_count?real_registered_count(p.psys):0;
        }
        p.ok=true;
    } __except(EXCEPTION_EXECUTE_HANDLER) { p.ok=false; }
    return p.ok;
}
bool read_int(const void* address,int& value) {
    __try { value=*(const int*)address; return true; } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void xfer_observe(void* self,unsigned dt_bits,int first,bool mesh) {
    auto transfer=mesh?real_mesh_transfer:real_sprite_transfer;
    if (!g_w1 && (!g_stock_psys || !requested() || g_ctl->effects_promax)) {
        transfer(self,dt_bits,first);
        return;
    }
    XferProbe p; const bool probed=xfer_before(self,mesh,p);
    const uint64_t t0=g_w1?ticks():0;
    transfer(self,dt_bits,first);   // the one original call, arguments untouched
    if (!probed) { if (g_w1) for (auto& s:w1_slots) if (s.psys) s.c.add(w1::f_xfer_probe_errors); return; }
    const unsigned demand=p.count>first?(unsigned)(p.count-first):0;
    if (demand && g_simple_births && p.psys==g_stock_psys) {
        const auto it=nodes.find(p.psys);
        if (it!=nodes.end() && stock_population(*it->second)) {
            Node& n=*it->second;
            n.stock_transfer_demand+=std::min(demand,4096u-n.stock_transfer_demand);
        }
    }
    if (!g_w1) return;
    W1Slot* slot=w1_find(p.psys); if (!slot) return;
    w1::Counters& c=slot->c; int pending_after=0,capacity_after=0;
    if (t0) { const uint64_t us=to_us(ticks()-t0); c.add(w1::f_xfer_us_total,us); c.raise(w1::f_xfer_us_max,us); }
    c.add(mesh?w1::f_xfer_mesh_calls:w1::f_xfer_sprite_calls);
    if (!read_int((unsigned char*)p.destination+p.pending_offset,pending_after) || pending_after<p.pending ||
        !read_int((unsigned char*)p.destination+0xb0,capacity_after)) { c.add(w1::f_xfer_probe_errors); return; }
    // Successful companion handoffs remove source rows too. Count the destination's newly queued native births.
    const uint64_t kept=w1::transfer_kept(demand,p.pending,pending_after),removed=demand-kept;
    if (p.mirror) {
        const uint64_t room=capacity_after>p.destination_count?(uint64_t)(capacity_after-p.destination_count):0;
        c.set(w1::f_xfer_companion_room_last,room);
        if (demand>room) {
            c.add(w1::f_xfer_companion_clipped,std::min(removed,uint64_t(demand)-room));
            if (!room) c.add(w1::f_xfer_companion_full_calls);
        }
    }
    const int room=p.cap-p.committed; const uint64_t room_pos=room>0?(uint64_t)room:0;
    c.add(w1::f_xfer_demand,demand); c.add(w1::f_xfer_removed,removed); c.add(w1::f_xfer_kept,demand-removed);
    if (demand>room_pos) c.add(w1::f_xfer_g1_floor,demand-room_pos);        // removals the capacity gate alone implies
    if (demand) {
        if (room<=0) { c.add(w1::f_xfer_full_calls); c.add(w1::f_xfer_full_demand,demand); }
        if (room<0) c.add(w1::f_xfer_overcommit_calls);
        c.lower(w1::f_xfer_room_min,room_pos);
    }
    if (p.mirror) c.add(w1::f_xfer_mirror_calls);
    c.set(w1::f_xfer_room_last,room_pos); c.set(w1::f_xfer_committed_last,p.committed>0?(uint64_t)p.committed:0);
    c.set(w1::f_xfer_cap_last,p.cap>0?(uint64_t)p.cap:0); c.set(w1::f_xfer_stride_last,p.stride);
}
void __fastcall sprite_transfer_hook(void* self,void*,unsigned dt_bits,int first) { xfer_observe(self,dt_bits,first,false); }
void __fastcall mesh_transfer_hook(void* self,void*,unsigned dt_bits,int first) { xfer_observe(self,dt_bits,first,true); }

struct BudgetProbe { bool ok; uint64_t total; uint64_t ours[kW1Slots]; int flag4; };
bool budget_probe(void* manager,BudgetProbe& p) {
    p.ok=false; p.total=0; p.flag4=0; for (unsigned k=0;k<kW1Slots;++k) p.ours[k]=0;
    __try {
        unsigned char* m=(unsigned char*)manager;
        const int count=*(int*)(m+0x18); void** list=*(void***)(m+0x14);
        if (count<0 || count>4096 || (count && !list)) return false;
        for (int i=0;i<count;++i) {
            void* owner=list[i]; if (!owner) continue;
            void* psys=*(void**)((unsigned char*)owner+0xa4); if (!psys) continue;
            const int registered=real_registered_count(psys); if (registered<0) continue;
            p.total+=(unsigned)registered;
            for (unsigned k=0;k<kW1Slots;++k) if (w1_slots[k].psys==psys) p.ours[k]+=(unsigned)registered;
        }
        p.flag4=*(int*)(m+4); p.ok=true;
    } __except(EXCEPTION_EXECUTE_HANDLER) { p.ok=false; }
    return p.ok;
}
void __fastcall budget_hook(void* manager,void*,unsigned budget) {
    BudgetProbe before,after; const bool ok=budget_probe(manager,before);
    int ga=0,gb=0,resize=0,object=0;
    read_int(g_exe+0x15e7fe8,ga); read_int(g_exe+0x15f28b0,gb);                     // the cull is skipped when ga==1 && gb==0, or flag4 != 0
    if (read_int(g_exe+0x16aa844,object) && object) read_int((unsigned char*)(size_t)(unsigned)object+0x54c,resize);   // emitter resize limit
    real_budget_cull(manager,budget);                                              // the one original call, arguments untouched
    const bool ok_after=ok && budget_probe(manager,after);
    for (unsigned k=0;k<kW1Slots;++k) {
        if (!w1_slots[k].psys) continue;
        w1::Counters& c=w1_slots[k].c; c.add(w1::f_budget_calls);
        if (!ok) { c.add(w1::f_budget_probe_errors); continue; }
        if ((ga==1 && gb==0) || before.flag4) c.add(w1::f_budget_skipped_calls);
        if (before.total>budget) c.add(w1::f_budget_over_calls);
        c.set(w1::f_budget_value,budget); c.set(w1::f_budget_total_last,before.total); c.raise(w1::f_budget_total_max,before.total);
        c.set(w1::f_budget_flag4,(unsigned)before.flag4); c.set(w1::f_budget_global_a,(unsigned)ga); c.set(w1::f_budget_global_b,(unsigned)gb);
        c.set(w1::f_resize_limit,(unsigned)resize);
        if (ok_after) {
            if (after.total<before.total) { c.add(w1::f_budget_cull_events); c.add(w1::f_budget_culled_total,before.total-after.total); }
            if (after.ours[k]<before.ours[k]) c.add(w1::f_budget_culled_ours,before.ours[k]-after.ours[k]);
        } else c.add(w1::f_budget_probe_errors);
    }
}
// Environment value for bl2_liquid_reserve::parse(): nullptr when unset, "?" (rejected by the parser) when too long.
const char* env_lookup(const char* name) {
    static char values[4][32]; static unsigned next=0;
    char* value=values[next++%4]; const DWORD length=GetEnvironmentVariableA(name,value,sizeof(values[0]));
    return length==0?nullptr:(length<sizeof(values[0])?value:"?");
}
bool site_is_call(const unsigned char* exe,unsigned site,unsigned target) {
    const unsigned char* p=exe+site; return p[0]==0xe8 && p+5+*(const int*)(p+1)==exe+target;
}
void install_transfer_hooks(unsigned char* exe) {
    static const unsigned char frame[]={0x55,0x8b,0xec,0x83,0xec,0x34};   // transfers and budget cull: push ebp; mov ebp,esp; sub esp,0x34
    static const unsigned char count[]={0x53,0x56,0x57,0x8b,0xf9,0x33,0xdb,0x33,0xf6,0x39,0x5f,0x70};   // registered count: edi=ecx; cmp [edi+0x70],ebx
    struct Site { unsigned site,target; void* hook; };
    const Site sites[]={
        {0x84f81f,0x84f490,(void*)sprite_transfer_hook},{0x84f885,0x84f490,(void*)sprite_transfer_hook},{0x85be99,0x84f490,(void*)sprite_transfer_hook},
        {0x84fc2f,0x84f8a0,(void*)mesh_transfer_hook},{0x84fc95,0x84f8a0,(void*)mesh_transfer_hook},{0x85c2d9,0x84f8a0,(void*)mesh_transfer_hook}};
    // Verify the identity of every function we call and every call site before patching any of them.
    if (memcmp(exe+0x84f490,frame,sizeof(frame)) || memcmp(exe+0x84f8a0,frame,sizeof(frame))) {
        logf_("par/bl2/liquid: emitter transfer observation unavailable: function prologue mismatch"); return;
    }
    for (const Site& s:sites) if (!site_is_call(exe,s.site,s.target)) {
        logf_("par/bl2/liquid: emitter transfer observation unavailable: 0x%x is not a call to 0x%x",s.site,s.target); return;
    }
    real_sprite_transfer=(TransferFn)(exe+0x84f490); real_mesh_transfer=(TransferFn)(exe+0x84f8a0);
    for (const Site& s:sites) patch(exe+s.site,s.hook,true);
    g_upstream_hooks=true;
    if (g_w1 && !memcmp(exe+0x8478b0,count,sizeof(count))) real_registered_count=(CountFn)(exe+0x8478b0);
    if (real_registered_count && !memcmp(exe+0x84d880,frame,sizeof(frame)) && site_is_call(exe,0x85ac2d,0x84d880)) {
        real_budget_cull=(BudgetFn)(exe+0x84d880);
        patch(exe+0x85ac2d,(void*)budget_hook,true);
        g_budget_hook=true;
    }
    logf_("par/bl2/liquid: emitter transfer observation installed (budget-cull observation %s)",g_budget_hook?"on":"off");
}
bool install() {
    if (installed) return true;
    char enabled[8]; if (!GetEnvironmentVariableA("PXPAR_BL2_SETTLED",enabled,sizeof(enabled)) || strcmp(enabled,"1")) return false;
    static bool attempted=false;
    if (attempted) return false; attempted=true;
    auto exe=(unsigned char*)GetModuleHandleA(nullptr); auto core=GetModuleHandleA("PhysXCore.dll"); char path[MAX_PATH];
    (void)path;
    if (module_crc(nullptr,&g_crc_exe)!=0x01bc6a14u || !core) return false;
    if (module_crc(core,&g_crc_core)!=0x986310ddu) return false;
    g_exe=exe; { LARGE_INTEGER hz; QueryPerformanceFrequency(&hz); qpc_hz=(uint64_t)hz.QuadPart; }
    { char w[8]; g_w1=GetEnvironmentVariableA("PXPAR_BL2_W1",w,sizeof(w)) && !strcmp(w,"1"); }
    { char w[8]; g_no_interactions=!(GetEnvironmentVariableA("PXPAR_BL2_INTERACTIONS",w,sizeof(w)) && !strcmp(w,"1")); }
    { char w[8]; g_hybrid=GetEnvironmentVariableA("PXPAR_BL2_HYBRID",w,sizeof(w)) && !strcmp(w,"1"); }
    { char w[8]; g_hybrid_motion=g_hybrid && GetEnvironmentVariableA("PXPAR_BL2_HYBRID_MOTION",w,sizeof(w)) && !strcmp(w,"1"); }
    { char w[8]; g_simple_births=g_hybrid_motion && (!GetEnvironmentVariableA("PXPAR_BL2_SIMPLE_BIRTHS",w,sizeof(w)) || strcmp(w,"0")); }
    { char w[8]; g_goo_interactions=!GetEnvironmentVariableA("PXPAR_BL2_GOO_INTERACTIONS",w,sizeof(w)) || strcmp(w,"0"); }
    if (g_hybrid) { g_no_interactions=false; g_profile_nopi_after=0; }
    if (g_hybrid) { char w[16]; if (GetEnvironmentVariableA("PXPAR_BL2_NATIVE_MAX",w,sizeof(w))) {
        const unsigned maximum=(unsigned)strtoul(w,nullptr,10); if(maximum>=1 && maximum<=65535) g_hybrid_native_max=maximum;
    } }
    if (g_hybrid) { char w[16];
        if (GetEnvironmentVariableA("PXPAR_BL2_SPH_AGE",w,sizeof(w))) { float v=(float)atof(w); if (v>=0 && v<=10) g_sph_age=v; }
        if (GetEnvironmentVariableA("PXPAR_BL2_SPH_DWELL",w,sizeof(w))) { float v=(float)atof(w); if (v>=.02f && v<=5) g_sph_dwell=v; }
    }
    { char w[8]; g_hybrid_overflow=g_hybrid_motion && GetEnvironmentVariableA("PXPAR_BL2_SPH_OVERFLOW",w,sizeof(w)) && !strcmp(w,"1"); }
    { char w[8]; g_goo_separation=!GetEnvironmentVariableA("PXPAR_BL2_GOO_SEPARATION",w,sizeof(w)) || strcmp(w,"0"); }
    { char w[16]; if (GetEnvironmentVariableA("PXPAR_BL2_GOO_PRESSURE",w,sizeof(w))) { float v=(float)atof(w); if (v>=0 && v<=64) g_goo_pressure=v; } }
    { char w[16]; if (GetEnvironmentVariableA("PXPAR_BL2_GOO_SLEEP",w,sizeof(w))) { float v=(float)atof(w); if (v>=0 && v<=60) g_goo_sleep=v; } }
    { char w[16]; if (GetEnvironmentVariableA("PXPAR_BL2_GOO_DOZE",w,sizeof(w))) { unsigned v=(unsigned)strtoul(w,nullptr,10); if (v<=120) g_goo_doze=v; } }
    { char w[16]; if (GetEnvironmentVariableA("PXPAR_BL2_GOO_SENTINEL",w,sizeof(w))) { unsigned v=(unsigned)strtoul(w,nullptr,10); if (v<=64) g_goo_sentinel=v; } }
    { char w[16]; if (GetEnvironmentVariableA("PXPAR_BL2_GOO_KILL_DEFER",w,sizeof(w))) { unsigned v=(unsigned)strtoul(w,nullptr,10); if (v<=30) g_goo_kill_defer=v; } }
    if (g_w1) { char w[16]; if (GetEnvironmentVariableA("PXPAR_BL2_PROFILE_NOPI_AFTER",w,sizeof(w))) { unsigned s=(unsigned)atoi(w); if (s>=30 && s<=180) g_profile_nopi_after=s; } }
    {
        auto parsed=bl2_liquid_reserve::parse(env_lookup); g_reserve=parsed.config;
        if (!parsed.warnings.empty()) logf_("par/bl2/liquid: reserve settings: %s",parsed.warnings.c_str());
    }
    const unsigned char ds[]={0xe8,0xc0,0xca,0xff,0xff},ps[]={0xe8,0x99,0x70,0xff,0xff};
    const unsigned char av[]={0x55,0x8b,0xec,0x56,0x57},de[]={0x55,0x8b,0xec,0x6a,0xff};
    const unsigned char capacity[]={0x3d,0xff,0x3f,0,0,0x7c,5,0xb8,0xff,0x3f,0,0};
    const unsigned char heap_growth[]={0xe8,0x7a,0xc7,0xff,0xff};
    if (memcmp(exe+0x85046b,ds,5)||memcmp(exe+0x850472,ps,5)||memcmp(exe+0x847750,av,5)||memcmp(exe+0x852050,de,5)) return false;
    if (memcmp(exe+0x84f5c1,capacity,12)||memcmp(exe+0x84f9d1,capacity,12)) return false;
    if (memcmp(exe+0x8378a1,heap_growth,5)) return false;
    // Allocate both return paths before installing either hook. Low address
    // space must leave an unsupported preview, not a half-installed detour.
    auto tramp=(unsigned char*)VirtualAlloc(nullptr,20,MEM_COMMIT|MEM_RESERVE,PAGE_EXECUTE_READWRITE);
    if (!tramp) return false;
    memcpy(tramp,exe+0x847750,5); patch(tramp+5,exe+0x847755,false);
    memcpy(tramp+10,exe+0x852050,5); patch(tramp+15,exe+0x852055,false);
    original_sync=(Plain)(exe+0x84cf30); original_packets_sync=(Plain)(exe+0x847510);
    original_advance=(Advance)tramp; original_destroy=(Plain)(tramp+10);
    patch(exe+0x847750,(void*)advance_hook,false); patch(exe+0x852050,(void*)destroy_hook,false);
    patch(exe+0x85046b,(void*)sync_hook,true); patch(exe+0x850472,(void*)packets_hook,true);
    sprite_capacity_resume=exe+0x84f5cd; mesh_capacity_resume=exe+0x84f9dd;
    patch(exe+0x84f5c1,(void*)sprite_capacity_hook,false); patch(exe+0x84f9d1,(void*)mesh_capacity_hook,false);
    original_heap_resize=(HeapResize)(exe+0x834020);
    patch(exe+0x8378a1,(void*)heap_growth_hook,true);
    installed=true; logf_("par/bl2/liquid: opt-in native retirement preview installed");
    if(g_ctl && g_simple_births) g_ctl->bl2_adaptive_schema=1;
    if (g_w1) logf_("par/bl2/liquid: W1 counters, timing and log lines enabled (PXPAR_BL2_W1=1)");
    if (g_simple_births || g_w1) install_transfer_hooks(exe);
    return true;
}
}
// Off the game thread, before any goo: the checksums install() needs (a few tens of ms of file reading).
extern "C" __declspec(dllexport) void __cdecl PhysXParLiquidPrewarm(void) {
    char enabled[8]; if (!GetEnvironmentVariableA("PXPAR_BL2_SETTLED",enabled,sizeof(enabled)) || strcmp(enabled,"1")) return;
    module_crc(nullptr,&g_crc_exe);
    if (HMODULE core=GetModuleHandleA("PhysXCore.dll")) module_crc(core,&g_crc_core);
}
extern "C" __declspec(dllexport) unsigned __cdecl PhysXParLiquidAttach(void* f) {
    if (!requested() || !f || !install()) return 0;
    if (rejected.count(f)) return 3;
    if (nodes.count(f)) return 2;
    w1_counters(f);   // counters exist from the first request, so spawn demand before the node attaches is kept
    pending.insert(f); return 1;
}
// The live bridge reports the stock goo buffer and, once it exists, its system (see exact_budget). The size is what the
// native fluid is set up to hold: the buffer's +0x44, the ceiling attach() reads through PSys+0x4c.
// The fallback is used to drain old Pro Max buffers before the stock system exists.
extern "C" __declspec(dllexport) void __cdecl PhysXParLiquidStockSystem(void* buffer,void* psys) {
    if (psys) g_stock_psys=psys;
    const unsigned ceiling=buffer && psys?field<unsigned>(buffer,0x44):10000;
    if (ceiling && ceiling<=65535 && ceiling!=g_stock_ceiling) {
        g_stock_ceiling=ceiling; logf_("par/bl2/liquid: stock goo size %u",ceiling);
    }
}
extern "C" __declspec(dllexport) unsigned __cdecl PhysXParLiquidStats(void* f,unsigned* out,unsigned size) {
    if (!out || size<6) return 0;
    memset(out,0,6*4); auto it=nodes.find(f);
    if (it==nodes.end()) { out[0]=rejected.count(f)?3:pending.count(f)?1:0; return 1; }
    Node& n=*it->second; out[0]=n.broken?3:2; out[1]=n.count; out[2]=field<unsigned>(f,0x28);
    out[3]=n.resting; out[4]=(unsigned)n.retired; out[5]=(unsigned)n.steps; return 1;
}
// W1 acceptance counters (bl2_liquid_w1.h). Same thread as the hooks: call from the game thread, like the stats above.
// out[0] = layout version, out[1] = field count, out[2..] = fields in the order PhysXParLiquidCounterNames lists.
// Returns the number of values written, or 0 if the system is unknown or the buffer is too small.
extern "C" __declspec(dllexport) unsigned __cdecl PhysXParLiquidCounters(void* f,unsigned long long* out,unsigned size) {
    W1Slot* slot=w1_find(f); return slot?w1::pack_export(slot->c,(uint64_t*)out,size):0;
}
// Writes "name:kind,..." (kind c = counter, g = gauge, h = histogram bucket); returns its length, or 0 if size is too small.
extern "C" __declspec(dllexport) unsigned __cdecl PhysXParLiquidCounterNames(char* out,unsigned size) {
    const std::string names=w1::names_csv(); if (!out || size<=names.size()) return 0;
    memcpy(out,names.c_str(),names.size()+1); return (unsigned)names.size();
}
