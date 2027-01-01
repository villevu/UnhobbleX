// Private native NPI pool for particles that have permanently left SPH.
// BL2 2.8.4.6 ABI, exercised with the original core in bl2_liquid_adapter_test.
// The bridge owns renderer IDs, lifetime, recycling and engine kill notifications.
// This pool owns only motion/collision; it never gives a particle back to SPH.
#pragma once
#include "bl2_liquid_renderer.h"
#include "bl2_goo_interactions.h"
#include <condition_variable>
#include <deque>
#include <unordered_map>
#include <memory>
#include <mutex>
#include <thread>

// ntdll: TRUE once the process is ending (ExitProcess) and DLL_PROCESS_DETACH has begun; FALSE in FreeLibrary and in an exe's own static
// destructors, which run before ExitProcess. Imported directly: nothing to initialise (or lock) when it is first asked at exit.
#pragma comment(lib, "ntdll.lib")
extern "C" __declspec(dllimport) unsigned char __stdcall RtlDllShutdownInProgress(void);

namespace bl2_simple_liquid {
using namespace bl2_liquid_renderer;
// In the loader, a Pool still alive at process exit is destroyed by the CRT after the loader's DllMain (static `nodes` in par_bl2_liquid.cpp).
// By then ExitProcess has terminated every other thread wherever it was and PhysXCore, loaded after the loader, has had its own
// DLL_PROCESS_DETACH. See ~Pool.
inline bool process_ending() { return RtlDllShutdownInProgress()!=0; }
template<class R,class... A> R call(void* object,unsigned index,A... args) {
    return ((R(__thiscall*)(void*,A...))(*(void***)object)[index])(object,args...);
}
inline int in_step(void* fluid) {
    __try { char* low=*(char**)((char*)fluid+0x14); return low?*(uint8_t*)(low-0x58+0x30f)!=0:-1; }
    __except(EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
struct Data {
    uint32_t* count; void *pos,*vel,*life,*density,*id,*flags,*normal;
    uint32_t ps,vs,ls,ds,is,fs,ns; const char* name;
};
struct Ids { uint32_t* count; uint32_t* ids; uint32_t stride; const char* name; };
struct Packets { Packet* packets; uint32_t* count; };
struct Update { uint32_t mode,count; void* force; uint32_t *flags,*ids; uint32_t fs,flag_stride,id_stride; };
class Pool {
    void* scene=nullptr;
    unsigned capacity;
    std::vector<Particle> rows;
    std::vector<Vec3> normals;
    std::vector<uint32_t> created,deleted,to_renderer,to_native;
    std::vector<uint64_t> generations;
    std::vector<uint8_t> killing;
    // Sleep LOD: still goo leaves the native pool and stays a frozen visual (no simulation, no copy) until a force wakes it.
    std::vector<float> still;                       // by native ID: seconds below the sleep speed while in contact
    std::vector<uint64_t> asleep;                   // by renderer ID: generation + 1 of the sleeping blob, 0 = awake
    struct Wake { Vec3 value; uint32_t mode; uint64_t generation; };
    std::vector<Wake> wake_force;                   // by renderer ID: force to apply once a woken blob is back in the pool
    std::vector<uint8_t> wake_pending;
    // Doze LOD (doze_every>0): still goo stays in the native pool, so explosions and other SDK-side forces still move it,
    // but its renderer copy refreshes only every doze_every-th sync, drawn motionless. A dozer whose own native velocity
    // rises above wake_speed returns to a full-rate refresh at once.
    std::vector<uint8_t> dozing;                    // by native ID
    uint32_t doze_phase=0;
    unsigned pending_kills=0;
    std::vector<Packet> packets;
    uint32_t count=0,ncreated=0,ndeleted=0,npackets=0;
    // The goo pass runs on a worker thread: the game thread gathers its input, and the first sync after it finishes
    // applies its velocity changes. While goo_pending the worker owns goo, goo_points and goo_deltas.
    bl2_goo::Solver goo;
    bl2_goo::Config goo_config;      // the game thread's copy, handed to the solver with each pass
    float goo_elapsed=0;
    std::vector<bl2_goo::Point> goo_points; std::vector<Vec3> goo_obstacles;
    std::vector<uint8_t> crowd;           // native ID -> overlapped another goo in the last separation pass: may not sleep or doze
    std::vector<bl2_goo::Delta> goo_deltas;
    std::vector<uint64_t> goo_generation; // native ID -> its generation when gathered; a reused ID drops a late delta
    std::thread goo_worker;
    std::mutex goo_lock; std::condition_variable goo_wake;
    bool goo_pending=false,goo_done=false,goo_stop=false;
    bool active=true,discard_goo=false;
    uint64_t goo_pass_us=0;
    void goo_run() {
        std::unique_lock<std::mutex> lock(goo_lock);
        for(;;) {
            goo_wake.wait(lock,[&]{ return goo_stop || goo_pending; });
            if(goo_stop) return;
            lock.unlock();
            const auto started=std::chrono::steady_clock::now();
            goo.step(goo_points,1.f/goo.config.hz,goo_deltas,goo_obstacles);
            const uint64_t us=(uint64_t)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-started).count();
            lock.lock();
            goo_pass_us=us; goo_pending=false; goo_done=true;
        }
    }
    struct ForceBatch { std::vector<uint32_t> ids; std::vector<Vec3> values; Update update{}; };
    // Keep SDK input storage stable across subsequent native steps. At most
    // eight bounded batches live here; no pointers into scratch/stack storage.
    std::deque<std::unique_ptr<ForceBatch>> goo_batches;
    std::unique_ptr<ForceBatch> take_batch() {
        std::unique_ptr<ForceBatch> batch;
        if(goo_batches.size()>=8) { batch=std::move(goo_batches.front()); goo_batches.pop_front(); batch->ids.clear(); batch->values.clear(); }
        else batch.reset(new ForceBatch);
        return batch;
    }
    // Game-thread side of the goo pass: applies a finished pass, then hands the worker a new one when it is due.
    void interact(Bridge& bridge) {
        auto started=std::chrono::steady_clock::now();
        {
            std::lock_guard<std::mutex> lock(goo_lock);
            if(goo_pending) return;
            if(goo_done) { goo_worker_us+=goo_pass_us; goo_worker_max_us=std::max(goo_worker_max_us,goo_pass_us); }
        }
        if(goo_done && !discard_goo) {
            goo_done=false;
            std::unique_ptr<ForceBatch> batch=take_batch();
            batch->ids.reserve(goo_deltas.size()); batch->values.reserve(goo_deltas.size());
            for(const auto& d:goo_deltas) if(matches(bridge,d.id) && generations[d.id]==goo_generation[d.id]) {
                batch->ids.push_back(d.id); batch->values.push_back(d.velocity);
            }
            if(!batch->ids.empty()) {
                batch->update={2,(uint32_t)batch->ids.size(),batch->values.data(),nullptr,batch->ids.data(),12,0,4};
                call<void>(fluid,17,&batch->update); // NX_VELOCITY_CHANGE, ID based
                goo_batches.push_back(std::move(batch));
            }
            ++goo_passes; goo_checks+=goo.last.checks; goo_corrected+=goo_deltas.size();
            goo_limited+=goo.last.limited?1:0;
            if(goo.crowded.size()==goo_points.size()) for(size_t k=0;k<goo_points.size();++k) {
                const uint32_t id=goo_points[k].id; if(generations[id]==goo_generation[id]) crowd[id]=goo.crowded[k]; }
            goo_overlaps+=goo.last.overlaps; goo_separated+=goo.last.separated; goo_separation_us+=goo.last.separation_us;
        }
        goo_done=false; discard_goo=false;
        if(goo_elapsed>=1.f/goo_config.hz) {
            goo_elapsed=0; goo_points.clear(); goo_obstacles.clear();
            for(unsigned i=0;i<count;++i) if(!dozing[rows[i].id] && matches(bridge,rows[i].id)) {
                const uint32_t id=rows[i].id; goo_generation[id]=generations[id];
                goo_points.push_back({id,rows[i].position,rows[i].velocity,normals[i],bl2_goo::attraction_scale(bridge.age(to_renderer[id]))});
            }
            if(goo_config.spacing>0) {   // still goo pushes moving goo off it: dozing rows and sleepers outside the pool
                for(unsigned i=0;i<count;++i) if(dozing[rows[i].id] && matches(bridge,rows[i].id)) goo_obstacles.push_back(rows[i].position);
                for(unsigned rid=0;rid<capacity;++rid) if(is_asleep(bridge,rid)) goo_obstacles.push_back(bridge.resting(rid).frozen.position);
            }
            if(goo_points.size()>=2) {
                goo.config=goo_config;
                if(!goo_worker.joinable()) goo_worker=std::thread(&Pool::goo_run,this);
                { std::lock_guard<std::mutex> lock(goo_lock); goo_pending=true; }
                goo_wake.notify_one();
            }
        }
        uint64_t us=(uint64_t)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-started).count();
        goo_us+=us; goo_max_us=std::max(goo_max_us,us);
    }
    bool matches(Bridge& bridge,uint32_t native) const {
        const unsigned rid=to_renderer.at(native);
        return rid!=absent && bridge.state(rid)==Resting && bridge.resting(rid).generation==generations[native];
    }
    void forget(unsigned id) {
        const unsigned rid=to_renderer.at(id);
        if(rid!=absent && to_native[rid]==id) to_native[rid]=absent;
        to_renderer[id]=absent; crowd[id]=0;
    }
    void kill(const std::vector<uint32_t>& kills) {
        if(kills.empty()) return;
        std::vector<uint32_t> flags(kills.size(),1);
        Update update={0,(uint32_t)kills.size(),nullptr,flags.data(),const_cast<uint32_t*>(kills.data()),0,4,4};
        call<void>(fluid,17,&update); removed+=kills.size();
        // Keep the mapping until deletion is acknowledged. Mark it invalid now to prevent stale output/forces.
        for(unsigned id:kills) { killing[id]=1; still[id]=0; dozing[id]=0; ++pending_kills; forget(id); }
    }
public:
    void* fluid=nullptr;
    uint64_t admitted=0,removed=0,drained=0,waits=0,updates=0;
    uint64_t goo_passes=0,goo_checks=0,goo_corrected=0,goo_limited=0,goo_us=0,goo_max_us=0; // goo_us: the game-thread part only
    uint64_t goo_worker_us=0,goo_worker_max_us=0;
    uint64_t goo_overlaps=0,goo_separated=0,goo_separation_us=0;   // separation pass (worker), totals
    void set_separation(bool on) { if(!on) rest_spacing=0; }
    bl2_goo::Tuning tuning;                         // goo tuner overrides (see bl2_goo::apply)
    float separation_spacing() const { return goo_config.spacing; }
    uint64_t move_us=0,move_max_us=0,scan_us=0,scan_max_us=0; // diagnostic: output copy-back, and the kill/admission scans
    uint64_t slept=0,woken=0,deferred_kill_syncs=0;
    uint64_t births_seen=0; unsigned kill_deferrals=0,kill_defer_max=4;
    double admit_age_sum=0; float admit_age_max=0; uint64_t admit_young=0;   // age (bridge clock) of goo at pool admission
    unsigned last_pending=0;
    float sleep_after=0,sleep_speed=.05f;          // 0 disables the sleep LOD
    unsigned doze_every=0; float wake_speed=.25f;   // doze instead of leaving the pool (see dozing)
    // Sentinels (sentinel_every>1, with doze): only one in sentinel_every still particles dozes in the pool; the rest sleep
    // outside it. A sentinel pushed above wake_speed wakes every sleeper within wake_radius with its velocity.
    unsigned sentinel_every=0; float wake_radius=0;
    uint64_t sentinel_wakes=0;
    uint64_t dozed=0,doze_woken=0,doze_skipped=0;
    unsigned dozers=0;                              // dozing particles seen in the last sync
    float rest_spacing=0;                           // separation distance before tuning; 0 = separation off
    float base_pressure=0;                          // goo pressure at standard quality (adaptive raises it above 1)
    Pool(void* source,unsigned cap,unsigned packet_cap) : capacity(cap),rows(cap),normals(cap),created(cap),deleted(cap),
        to_renderer(cap,absent),to_native(cap,absent),generations(cap),killing(cap,0),still(cap,0),asleep(cap,0),
        wake_force(cap),wake_pending(cap,0),dozing(cap,0),packets(packet_cap),goo_generation(cap) {
        scene=call<void*>(source,58);
        // saveToDesc writes the public base; the zero tail is an empty NxFluidDesc emitter array.
        alignas(16) unsigned char descriptor[0x200]={};
        if(!call<bool>(source,74,descriptor)) throw std::runtime_error("Cannot copy native fluid settings for simple pool");
        auto set=[&](unsigned offset,uint32_t value){memcpy(descriptor+offset,&value,4);};
        memset(descriptor,0,64); set(0x40,cap); set(0x44,0); set(0xb4,2); // NPI, no reserve/initial births
        uint32_t flags; memcpy(&flags,descriptor+0x13c,4); flags=(flags&~(16u|32u))|8u; set(0x13c,flags);
        float ppm; memcpy(&ppm,descriptor+0x48,4);
        if(std::isfinite(ppm) && ppm>0) goo_config.radius=1.5f*std::max(.04f,std::min(1.f,2.f/ppm));
        rest_spacing=goo_config.radius/3; goo_config.spacing=rest_spacing; // the authored rest spacing, 1/restParticlesPerMeter
        goo_points.reserve(cap); goo_deltas.reserve(goo_config.particles); crowd.assign(cap,0);
        memset(descriptor+0x140,0,12); // userData, name and compartment do not belong to the child pool
        Data output={&count,&rows[0].position,&rows[0].velocity,nullptr,nullptr,&rows[0].id,nullptr,normals.data(),36,36,0,0,36,0,12,nullptr};
        Ids births={&ncreated,created.data(),4,nullptr},deaths={&ndeleted,deleted.data(),4,nullptr};
        Packets pk={packets.data(),&npackets};
        memcpy(descriptor+0xd4,&output,sizeof(output)); memcpy(descriptor+0x114,&deaths,sizeof(deaths));
        memcpy(descriptor+0x124,&births,sizeof(births)); memcpy(descriptor+0x134,&pk,sizeof(pk));
        fluid=call<void*>(scene,127,descriptor);
        if(!fluid) throw std::runtime_error("Native noninteracting particle pool creation failed");
        if(call<unsigned>(fluid,20)!=2) throw std::runtime_error("Simple pool is not using native NPI");
    }
    ~Pool() {
        // Process exit: releaseFluid would run in a PhysXCore that has already had its DLL_PROCESS_DETACH, and the goo worker may have
        // been terminated holding goo_lock: Windows ends the process at that wait on the spot, so the DLLs still to detach (and the
        // loader's own exit work) never run. So neither is touched: the OS takes back the thread, the fluid and the memory with the
        // process. (minisim/exit_teardown.cpp)
        if(process_ending()) { if(goo_worker.joinable()) goo_worker.detach(); return; }
        if(goo_worker.joinable()) {
            { std::lock_guard<std::mutex> lock(goo_lock); goo_stop=true; }
            goo_wake.notify_one(); goo_worker.join();
        }
        if(fluid) call<void>(scene,128,fluid);
    }
    Pool(const Pool&)=delete; Pool& operator=(const Pool&)=delete;
    unsigned live() const { return count; }
    bool enabled() const { return call<bool>(fluid,57,8u); } // NX_FF_ENABLED
    bool set_active(bool wanted) {
        if(active==wanted) return true;
        // BL2 can fetch one part of the scene while this fluid is still in
        // flight. Its settings cannot be changed until its own step completes.
        if(in_step(fluid)!=0) return false;
        // Keep renderer ownership for bounded hand-back, but stop the Mode 3
        // fluid itself. Surplus visuals must not keep simulating in Exact/Off.
        call<void>(fluid,56,8u,wanted);
        if(enabled()!=wanted) throw std::runtime_error("Private goo simulation flag did not switch");
        active=wanted;
        if(!wanted) { goo_elapsed=0; discard_goo=true; }
        return true;
    }
    float interaction_radius() const { return goo_config.radius*goo_config.spacing_scale; }
    // Wakes every sleeper within wake_radius of a pushed sentinel. It re-enters the pool at the next admission, moving with
    // the nearest alarm's velocity. Bounded by one scan of the renderer slots, only on syncs where a sentinel woke.
    template<class A> void wake_near(Bridge& bridge,const std::vector<A>& alarms) {
        const float r=wake_radius>0?wake_radius:4*goo_config.radius,r2=r*r;
        std::unordered_multimap<uint64_t,unsigned> grid; grid.reserve(alarms.size()*2);
        auto key=[&](int x,int y,int z){ return (uint64_t(uint32_t(x)&0x1fffff)<<42)|(uint64_t(uint32_t(y)&0x1fffff)<<21)|uint64_t(uint32_t(z)&0x1fffff); };
        auto cell=[&](float v){ float c=std::floor(v/r); return std::fabs(c)<1e6f?int(c):0; };
        for(unsigned k=0;k<alarms.size();++k) grid.emplace(key(cell(alarms[k].position.x),cell(alarms[k].position.y),cell(alarms[k].position.z)),k);
        for(unsigned rid=0;rid<capacity;++rid) {
            if(!asleep[rid] || !is_asleep(bridge,rid)) continue;
            const Slot& s=bridge.resting(rid); const Vec3 p=s.frozen.position;
            const int x=cell(p.x),y=cell(p.y),z=cell(p.z); float best=r2; int hit=-1;
            for(int dx=-1;dx<=1;++dx) for(int dy=-1;dy<=1;++dy) for(int dz=-1;dz<=1;++dz) {
                auto range=grid.equal_range(key(x+dx,y+dy,z+dz));
                for(auto it=range.first;it!=range.second;++it) {
                    const Vec3 q=alarms[it->second].position; const float d=(q.x-p.x)*(q.x-p.x)+(q.y-p.y)*(q.y-p.y)+(q.z-p.z)*(q.z-p.z);
                    if(d<best) { best=d; hit=(int)it->second; }
                }
            }
            if(hit<0) continue;
            asleep[rid]=0; ++woken; ++sentinel_wakes;
            bridge.move_resting(rid,p,alarms[hit].velocity,s.normal);
        }
    }
    bool is_asleep(Bridge& bridge,uint32_t renderer) const {
        return asleep[renderer] && bridge.state(renderer)==Resting && asleep[renderer]==bridge.resting(renderer).generation+1;
    }
    void force(Bridge& bridge,uint32_t renderer,const Vec3& value,uint32_t mode) {
        unsigned native=to_native.at(renderer);
        if(native==absent && renderer<capacity && is_asleep(bridge,renderer)) {
            // Wake: the blob re-enters the pool at its next admission; the same force is applied once it has a native ID.
            wake_force[renderer]={value,mode,bridge.resting(renderer).generation}; asleep[renderer]=0; ++woken; wake_pending[renderer]=1; return;
        }
        if(native==absent || !matches(bridge,native)) return;
        Update update={mode,1,(void*)&value,nullptr,&native,12,0,4}; call<void>(fluid,17,&update);
    }
    bool draining() const { return count || pending_kills; }
    void sync(Bridge& bridge,float dt=0,bool interactions=false,float quality=1,bool wanted=true) {
        bl2_goo::quality(goo_config,quality); goo_config.pressure=std::max(goo_config.pressure,base_pressure);
        bl2_goo::apply(goo_config,tuning,rest_spacing);
        if(interactions && std::isfinite(dt) && dt>0 && dt<=.25f) goo_elapsed=std::min(.25f,goo_elapsed+dt);
        else if(!interactions) goo_elapsed=0;
        if(count>capacity || ndeleted>capacity || npackets>packets.size()) throw std::runtime_error("Simple pool output overflow");
        for(unsigned i=0;i<ndeleted;++i) {
            unsigned id=deleted[i];
            if(killing.at(id)) { killing[id]=0; --pending_kills; }
            if(matches(bridge,id)) { bridge.dismiss(to_renderer[id]); ++drained; }
            forget(id);
        }
        ndeleted=0;
        // Exact/Off: the fluid keeps stepping until it has let go of its goo (handed back or faded), as a stopped fluid
        // neither moves that goo nor acknowledges its deletions: stopped at once, it held ~25k dead rows for the whole phase.
        set_active(wanted || draining());
        // Consume only published outputs. Density/opaque payload stay from the original fluid.
        auto started=std::chrono::steady_clock::now();
        auto lap=[&](uint64_t& total,uint64_t& peak) {
            const auto now=std::chrono::steady_clock::now();
            const uint64_t us=(uint64_t)std::chrono::duration_cast<std::chrono::microseconds>(now-started).count();
            total+=us; peak=std::max(peak,us); started=now;
        };
        std::vector<uint32_t> sleepers;
        const bool lod=wanted && sleep_after>0 && std::isfinite(dt) && dt>0;
        const bool doze=lod && doze_every>0;
        ++doze_phase; dozers=0;
        struct Alarm { Vec3 position,velocity; }; std::vector<Alarm> alarms;
        for(unsigned i=0;i<count;++i) {
            unsigned id=rows[i].id;
            if(doze && id<capacity && dozing[id]) {
                const Vec3 v=rows[i].velocity;
                if(v.x*v.x+v.y*v.y+v.z*v.z>wake_speed*wake_speed) {   // acted upon: full rate from now
                    dozing[id]=0; still[id]=0; ++doze_woken;
                    if(sentinel_every>1) alarms.push_back({rows[i].position,v});
                }
                else {
                    ++dozers;
                    if((id+doze_phase)%doze_every) { ++doze_skipped; continue; }
                    if(matches(bridge,id)) { bridge.move_resting(to_renderer[id],rows[i].position,Vec3{},normals[i]); ++updates; }
                    continue;
                }
            }
            if(matches(bridge,id)) {
                bridge.move_resting(to_renderer[id],rows[i].position,rows[i].velocity,normals[i]); ++updates;
                if(lod) {
                    const Vec3 v=rows[i].velocity,nm=normals[i];
                    // Goo still overlapping its neighbours keeps moving: frozen there, it would stay packed for good.
                    const bool resting=v.x*v.x+v.y*v.y+v.z*v.z<sleep_speed*sleep_speed && nm.x*nm.x+nm.y*nm.y+nm.z*nm.z>0 && !crowd[id];
                    still[id]=resting?still[id]+dt:0;
                    if(still[id]>=sleep_after && !wake_pending[to_renderer[id]]) {
                        const bool sentinel=sentinel_every<=1 || (to_renderer[id]*2654435761u>>16)%sentinel_every==0;
                        if(doze && sentinel) { dozing[id]=1; ++dozed; bridge.move_resting(to_renderer[id],rows[i].position,Vec3{},normals[i]); }
                        else sleepers.push_back(id);
                    }
                }
            }
        }
        lap(move_us,move_max_us);
        // Adds and deletions must wait for this particular fluid's step, which can span several scene fetches.
        if(!wanted) { // no new Mode 3 work: only release the goo the renderer no longer rests
            if(in_step(fluid)!=0) { ++waits; return; }
            std::vector<uint32_t> kills;
            for(unsigned id=0;id<capacity;++id) if(to_renderer[id]!=absent && !matches(bridge,id) && !killing[id]) kills.push_back(id);
            kill(kills); lap(scan_us,scan_max_us);
            return;
        }
        if(!alarms.empty()) wake_near(bridge,alarms);
        if(in_step(fluid)!=0) { ++waits; return; }
        // New goo (births, woken sleepers) can only enter the pool once no deletion is pending, and deletions (sleep LOD,
        // adaptive eviction, dismissals) arrive nearly every sync: newborns then hung at their spawn point for several
        // frames. While goo waits for admission, put deletions off (at most kill_defer_max syncs, so a pool full of dead
        // rows can never block births for good).
        const bool waiting=bridge.stats().births!=births_seen || last_pending>0 || !alarms.empty();
        if(waiting && count<capacity && !pending_kills && kill_deferrals<kill_defer_max) { ++kill_deferrals; ++deferred_kill_syncs; sleepers.clear(); }
        else {
        kill_deferrals=0;
        std::vector<uint32_t> kills;
        for(unsigned id=0;id<capacity;++id) if(to_renderer[id]!=absent && !matches(bridge,id) && !killing[id]) kills.push_back(id);
        for(uint32_t id:sleepers) {
            const unsigned rid=to_renderer[id];
            Vec3 zero{}; bridge.move_resting(rid,bridge.resting(rid).frozen.position,zero,bridge.resting(rid).normal);
            asleep[rid]=bridge.resting(rid).generation+1; ++slept; kills.push_back(id);
        }
        kill(kills);
        }
        if(pending_kills) { lap(scan_us,scan_max_us); return; } // no ID reuse until every requested native deletion has been acknowledged
        lap(scan_us,scan_max_us);
        if(interactions) interact(bridge);
        started=std::chrono::steady_clock::now();
        std::vector<Vec3> positions,velocities,wake_values; std::vector<uint32_t> renderers,wakes,wake_modes;
        for(unsigned rid=0;rid<capacity && renderers.size()<4096;++rid)
            if(bridge.state(rid)==Resting && to_native[rid]==absent && !(asleep[rid] && is_asleep(bridge,rid))) {
                const auto& s=bridge.resting(rid); renderers.push_back(rid);
                positions.push_back(s.frozen.position); velocities.push_back(s.frozen.velocity);
            }
        last_pending=(unsigned)renderers.size(); births_seen=bridge.stats().births;
        lap(scan_us,scan_max_us);
        if(renderers.empty()) return;
        unsigned amount=(unsigned)renderers.size();
        Data input={&amount,positions.data(),velocities.data(),nullptr,nullptr,nullptr,nullptr,nullptr,12,12,0,0,0,0,0,nullptr};
        ncreated=0; unsigned added=call<unsigned>(fluid,5,&input,false);
        if(added>amount || ncreated!=added) throw std::runtime_error("Simple particle birth contract changed");
        for(unsigned i=0;i<added;++i) {
            unsigned id=created[i],rid=renderers[i];
            if(id>=capacity || to_renderer[id]!=absent) throw std::runtime_error("Simple particle ID reused without deletion");
            to_renderer[id]=rid; to_native[rid]=id; generations[id]=bridge.resting(rid).generation; still[id]=0; dozing[id]=0;
            { const float a=bridge.age(rid); if(a<1) { admit_age_sum+=a; admit_age_max=std::max(admit_age_max,a); ++admit_young; } }   // new births, not wakes
            if(asleep[rid]) asleep[rid]=0;    // a stale mark from an earlier occupant of this renderer slot
            if(wake_pending[rid]) {
                wake_pending[rid]=0;
                if(wake_force[rid].generation==generations[id]) { wakes.push_back(id); wake_values.push_back(wake_force[rid].value); wake_modes.push_back(wake_force[rid].mode); }
            }
        }
        admitted+=added; last_pending-=added;
        // One stable batch per force mode (SDK input storage must outlive the call, as for goo batches).
        for(uint32_t mode:{0u,1u,2u,3u,4u,5u}) {
            std::unique_ptr<ForceBatch> batch;
            for(size_t k=0;k<wakes.size();++k) if(wake_modes[k]==mode) {
                if(!batch) batch=take_batch();
                batch->ids.push_back(wakes[k]); batch->values.push_back(wake_values[k]);
            }
            if(!batch) continue;
            batch->update={mode,(uint32_t)batch->ids.size(),batch->values.data(),nullptr,batch->ids.data(),12,0,4};
            call<void>(fluid,17,&batch->update); goo_batches.push_back(std::move(batch));
        }
    }
};
}
