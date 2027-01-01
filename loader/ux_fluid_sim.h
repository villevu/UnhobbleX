// UnhobbleX own fluid, part 3 of 4: the simulation.
//
// The fluid (particles, ids, packets, what the game reads back) and its two solvers: the original one here
// and the visual one in ux_fluid_visual.inl. It shows the game a method table but never looks inside one: the table comes from
// an interface adapter (ux_fluid_nx284.h), given to create() or taken from default_table().
#pragma once
#include "ux_fluid_world.h"
#include "ux_fluid_pool.h"
#include <intrin.h>
#include <vector>
#include <algorithm>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <atomic>
#include <functional>
#include <memory>
#include <unordered_map>
#include <chrono>

namespace ux_fluid {


// The method table of a fluid that create() is given none for. Defined once per program by whoever includes an interface
// adapter (ux_fluid.h: the 2.8.4 table). A program with two adapters passes each fluid's table to create().
inline void** default_table();

// ---- the fluid -------------------------------------------------------------------------------------------------------------------
class Fluid {
public:
    void** vt;                                    // must stay the first member: the game calls through it
    void* user_data=nullptr;                      // NxFluid::userData, a public field at +4 that the game may use directly
    void* forward=nullptr;                        // +8: a native fluid that forwarding thunks hand every call to (see ux_fluid_host.inl)
    Config cfg; World* world; void* scene; const char* name=nullptr;
    uint32_t limit;                               // getCurrentParticleLimit
    // Experimental standalone solver only. Zero preserves the original, unbounded SPH path.
    // Counts other particles; a particle always contributes to its own density.
    uint32_t neighbour_limit=0;
    void set_render_ceiling(uint32_t ceiling) { render_ceiling_.store(std::min(ceiling,cfg.max_particles),std::memory_order_relaxed); }
    uint32_t render_ceiling() const { return render_ceiling_.load(std::memory_order_relaxed); }
    // Whether particles act on each other (pressure, viscosity, the visual solver's separation): the one test both solvers use.
    // cfg.method keeps the game's value (the getter and the handover report it); MIXED interacts only if cfg.mixed_interacts.
    bool interacting() const { return (cfg.method&SPH)!=0 || ((cfg.method&MIXED)!=0 && cfg.mixed_interacts); }
    // A mixed fluid that interacts on alternate steps only (Config::mixed_alternate); an SPH fluid always interacts on every one.
    bool alternating() const { return (cfg.method&SPH)==0 && (cfg.method&MIXED)!=0 && cfg.mixed_interacts && cfg.mixed_alternate; }

    // pool: shared by a scene's fluids, or nullptr for a pool of the fluid's own.
    static Fluid* create(const Config& c,World* w,void* scene,Pool* pool=nullptr,void** table=nullptr) {
        return new Fluid(c,w,scene,pool,table?table:default_table());
    }
    void destroy() { delete this; }
    // Every live particle leaves at once; the next publish reports all of them deleted and no rows (handing over to another fluid).
    void retire_all() {
        for (std::vector<P>* v:{&cur_,&born_}) for (const P& p:*v) { kill_[p.id]=0; deleted_.push_back(p.id); quarantine_.push_back(p.id); }
        cur_.clear(); born_.clear(); packets_.clear(); shown_.clear();
    }

    // Game-facing behaviour (the vtable slots call these; tests may call them directly). Matches the BL2 core as observed by
    // ux_fluid_test's contract probe: new particles are appended to the output rows at once, deletes wait for the next step.
    // While a step is in flight on other threads (begin_flight .. end_flight), new particles, deletes, forces and remove-all wait
    // in queues the step never touches; new particles still get their ids and output rows at once.
    // The game may call these from another thread than the one that fetches (Last Light: not known yet), so they, publish and
    // the flight's begin and end take the fluid's own lock (game_lock; recursive, uncontended when the game uses one thread).
    // The step itself does not: inside a flight it touches nothing the game's calls touch.
    uint32_t add(const ParticleData& in,bool append) {
        std::lock_guard<std::recursive_mutex> lock(game_lock_);
        if (on_game_call) on_game_call(this,0);
        if (experiment==2) { admissions.requested+=in.count?*in.count:0; if (cfg.creation.count && !append) *cfg.creation.count=0; return 0; }
        const auto add_t0=std::chrono::steady_clock::now();
        const uint32_t occupied=flying_?launch_count_+(uint32_t)flight_born_.size():(uint32_t)(cur_.size()+born_.size());
        uint32_t want=in.count?*in.count:0,room=capacity()-std::min(capacity(),occupied);
        uint32_t n=std::min(std::min(want,room),(uint32_t)free_ids_.size());   // ids still in quarantine are not free yet
        if (cfg.add_cap) n=std::min(n,cfg.add_cap-std::min(cfg.add_cap,adds_since_step_));   // the core's adds between two steps (Config::add_cap)
        adds_since_step_+=n;
        admissions.requested+=want; admissions.accepted+=n; admissions.zero_calls+=want && !n;
        if (cfg.creation.count && !append) *cfg.creation.count=0;
        for (uint32_t i=0;i<n;++i) {
            P p{}; p.x=read3(in.pos,in.pos_stride,i); p.v=in.vel?read3(in.vel,in.vel_stride,i):V3{0,0,0};
            p.life=in.life?read1(in.life,in.life_stride,i):0; p.death=p.life>0?add_clock_+p.life:0; p.density=cfg.rest_density; p.id=take_id();
            if (!field_acceleration.empty()) field_acceleration[p.id]={};
            p.from=p.x; p.shown_t=1; if (cfg.visual.enabled) visual_[p.id]=VisualState{};
            (flying_?flight_born_:born_).push_back(p);
            const uint32_t row=rows_written_++; write_row(row,p); if (cfg.write.count) *cfg.write.count=rows_written_;
            if (engine_live_[p.id]) note(audit.created_twice,p.id); engine_live_[p.id]=1;
            if (cfg.creation.count && cfg.creation.ids) {
                uint32_t& k=*cfg.creation.count; *(uint32_t*)((char*)cfg.creation.ids+k*cfg.creation.stride)=p.id; ++k;
            }
        }
        times.add+=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-add_t0).count();
        return n;
    }
    void remove_all() {
        std::lock_guard<std::recursive_mutex> lock(game_lock_);
        if (flying_) { flight_remove_all_=true; return; }
        for (const P& p:cur_) kill_[p.id]=1; for (const P& p:born_) kill_[p.id]=1;
    }
    void update(const UpdateData& u) {
        std::lock_guard<std::recursive_mutex> lock(game_lock_);
        if (on_game_call) on_game_call(this,1);
        ++update_calls_;
        // Without ids the entries are the rows as last written, all of them (NxParticleUpdateData: count is then ignored).
        const uint32_t count=u.ids?u.count:rows_written_;
        for (uint32_t i=0;i<count;++i) {
            const uint32_t id=u.ids?*(const uint32_t*)((const char*)u.ids+i*u.ids_stride):row_ids_[i]; if (id>=cfg.max_particles) continue;
            const bool del=u.flags && (*(const uint32_t*)((const char*)u.flags+i*u.flags_stride)&FP_DELETE);
            const V3 f=u.force?read3(u.force,u.force_stride,i):V3{0,0,0};
            // Mirror's Edge now and then pushes a shard with whatever its buffer held before (2026-12-19): no push at all then.
            const bool push=u.force && dot(f,f)<1e16f; if (u.force && !push) note_bad_push(u,i,id);
            if (flying_) { flight_updates_.push_back({id,del,push,u.force_mode,f}); continue; }
            apply_update(id,del,push,u.force_mode,f);
        }
    }
    // Pushes left out because they were not numbers or beyond 1e8, and the last call with one: how many of its entries, the first and the
    // last of them, their particle's row, the packets and rows last published. The host logs the first few calls.
    struct BadPush { uint64_t calls=0,pushes=0; uint32_t count,bad,first,last,id,row,rows,live,packets,packet_first,packet_rows,mode; bool flying,held; V3 before,force,after; uint32_t serial=0; } bad_push;
    void note_bad_push(const UpdateData& u,uint32_t i,uint32_t id) {
        BadPush& b=bad_push; ++b.pushes;
        if (b.count==u.count && b.serial==update_calls_ && b.calls) { ++b.bad; b.last=i; return; }
        ++b.calls; b.serial=update_calls_; b.count=u.count; b.bad=1; b.first=b.last=i; b.id=id; b.mode=u.force_mode; b.flying=flying_; b.held=id<engine_live_.size() && engine_live_[id];
        b.rows=rows_written_; b.live=(uint32_t)cur_.size(); b.packets=(uint32_t)packets_.size(); b.row=~0u; b.packet_first=b.packet_rows=0;
        for (uint32_t k=0;k<cur_.size();++k) if (cur_[k].id==id) { b.row=k; break; }
        for (const Packet& p:packets_) if (b.row>=p.first && b.row<p.first+p.count) { b.packet_first=p.first; b.packet_rows=p.count; break; }
        b.force=read3(u.force,u.force_stride,i); b.before=i?read3(u.force,u.force_stride,i-1):V3{0,0,0}; b.after=i+1<u.count?read3(u.force,u.force_stride,i+1):V3{0,0,0};
    }
    uint32_t update_calls_=0;
    void step(float dt);                          // NxScene::simulate (synchronously, or on another thread inside a flight)
    void step_prepared(float dt,WorkerGroup& group); // caller has synchronized the world before any parallel queries
    void publish();                               // NxScene::fetchResults
    void begin_flight() { std::lock_guard<std::recursive_mutex> lock(game_lock_); flying_=true; launch_count_=(uint32_t)(cur_.size()+born_.size()); adds_since_step_=0; }
    void end_flight() {
        std::lock_guard<std::recursive_mutex> lock(game_lock_);
        flying_=false; born_.insert(born_.end(),flight_born_.begin(),flight_born_.end()); flight_born_.clear();
        if (flight_remove_all_) { flight_remove_all_=false; remove_all(); }
        for (const Update& u:flight_updates_) apply_update(u.id,u.del,u.push,u.mode,u.force);
        flight_updates_.clear();
    }
    // Engine view, checked on every report: an id created while the game still holds it, a deletion of an id the game does not
    // hold, a published row the game does not hold, more rows than capacity, a packet id past the packet limit. Any of these
    // would be our bug and could corrupt the game's per-particle tables.
    struct Audit { uint32_t created_twice,deleted_unknown,row_unknown,rows_over,packet_id_over,first_kind,first_id; } audit{};
    const std::vector<uint8_t>& engine_view() const { return engine_live_; }   // 1 = the game holds this id through us
    uint32_t live_count() const { return (uint32_t)cur_.size(); }
    // Every particle the game holds through us: id, position, velocity, life left (0 = forever), and whether the game already
    // asked to delete it (an update not yet stepped). For handing the particles to another fluid with the same ids.
    template<class F> void each_held(F f) const {
        for (const std::vector<P>* v:{&cur_,&born_}) for (const P& p:*v) f(p.id,display_position(p),p.v,p.death>0?std::max(p.death-clock_,1e-3f):0.f,kill_[p.id]!=0);
    }
    // Those of them within radius of centre (below 0: all), in the same order: id, position, velocity. Right after publish, when the
    // packets and shown_ are the rows': a packet out of reach is passed over whole.
    template<class F> void each_near(V3 centre,float radius,F f) const {
        const uint32_t n=(uint32_t)cur_.size(); const bool shown=shown_.size()==n; uint32_t packed=0; for (const Packet& k:packets_) packed+=k.count;
        auto near_by=[&](V3 x) { return radius<0 || dot(x-centre,x-centre)<=radius*radius; };
        auto rows=[&](uint32_t b,uint32_t e) { for (uint32_t i=b;i<e;++i) { const V3 x=shown?shown_[i]:display_position(cur_[i]); if (near_by(x)) f(cur_[i].id,x,cur_[i].v); } };
        if (radius<0 || packed!=n) rows(0,n);
        else for (const Packet& k:packets_) if (near_by(vmax(k.minimum,vmin(centre,k.maximum)))) rows(k.first,k.first+k.count);
        for (const P& p:born_) { const V3 x=display_position(p); if (near_by(x)) f(p.id,x,p.v); }
    }
    template<class F> void each_particle(F f) const { for (const P& p:cur_) f(display_position(p),p.v,p.death>0?p.death-clock_:0.f); }
    // The other way: this fluid takes over particles the game already holds under these ids (another fluid simulated them
    // meanwhile; ux_fluid_host.inl's return from the core). Whatever it held before goes without a report, nothing is reported
    // created, and every other id is free again, lowest first as in a new fluid. Not inside a flight; the caller publishes next,
    // which writes the rows. An id past the capacity or given twice is not taken. Returns how many it holds.
    struct Adopted { uint32_t id; V3 x,v; float life; };          // life: seconds left, 0 = forever
    uint32_t adopt(const Adopted* a,uint32_t n) {
        std::lock_guard<std::recursive_mutex> lock(game_lock_);
        field_acceleration.clear(); field_tick=false;
        cur_.clear(); born_.clear(); flight_born_.clear(); flight_updates_.clear(); flight_remove_all_=false; flying_=false;
        deleted_.clear(); quarantine_.clear(); packets_.clear(); shown_.clear(); adds_since_step_=0;
        std::fill(kill_.begin(),kill_.end(),(uint8_t)0); std::fill(push_.begin(),push_.end(),(uint8_t)0); std::fill(engine_live_.begin(),engine_live_.end(),(uint8_t)0);
        for (uint32_t i=0;i<n;++i) {
            if (a[i].id>=cfg.max_particles || engine_live_[a[i].id]) continue;
            P p{}; p.x=p.from=a[i].x; p.v=a[i].v; p.life=a[i].life>0?a[i].life:0; p.death=p.life>0?clock_+p.life:0; p.density=cfg.rest_density;
            p.id=a[i].id; p.shown_t=1; p.age=1;                      // not fresh: old particles, free to settle and sleep
            if (cfg.visual.enabled) visual_[p.id]=VisualState{};
            cur_.push_back(p); engine_live_[p.id]=1;
        }
        free_ids_.clear(); for (uint32_t id=cfg.max_particles;id-->0;) if (!engine_live_[id]) free_ids_.push_back(id);
        add_clock_=clock_; rows_written_=(uint32_t)cur_.size();
        return (uint32_t)cur_.size();
    }
    // Indexed by particle ID so sorting and recycling never move a force to another particle.
    std::vector<V3> field_acceleration;
    float field_share=1;                                            // for after_visual_tick: the share of the time the core's fields push (SceneState::count_steps)
    // Set with it by GameAdapter::step_fields, whose way is the core's own (replays of Borderlands 2, 2026-12-19): as a step ends, the
    // core asks the fields what they do to each particle where it is now, and the particle gets that push in the next step, over the time
    // of one step (limit_step: a simulate the core cut into two steps pushes as one of them does, and once). It asks the fields that were there in the step before too, and where they were then. So a field that is there
    // for n steps pushes n-1 times, the last time in the first step it is gone, and a new particle gets its first push in its second
    // step. The particles pushed step at every fetch meanwhile: a 30 Hz tick would miss a burst of two frames, or stretch it.
    bool field_tick=false;
    bool field_had=false;                                           // it held particles at the last step_fields: the core's fields find a fluid a step late too
    struct VisualStats { uint32_t sleeping=0,active=0,sph=0,neighbour_cap=0; float hz=30; uint64_t ticks=0,skipped=0,cached_contacts=0,regrouped=0,lost=0; } visual_stats;   // lost: left the world (visual_step)
    // The last such particle, and the contact that sent it: 0 none, 1 static, 2 moving. was: its speed as the tick found it.
    struct Lost { V3 from,to,v,n; float depth,age; uint32_t contact; V3 was,aim; uint32_t index,count,id,flags; } last_lost{};
    double last_step_ms=0;
    double schedule_ms=0,schedule_weight=0;       // smoothed wall time and estimated work, private to the stepper
    struct Admissions { uint64_t requested=0,accepted=0,zero_calls=0,recycled=0; } admissions;
    struct Times { double density,forces,collide,sort,add,setup; } times{};  // cumulative ms per phase (add: inside add(), on the game's thread); readers reset it when they like
    // Timing experiments only, never set outside them. 1: the game is told that nothing was added (whoever sets it also gives
    // this fluid buffers of its own, so that the game sees no particle). 2: nothing is added at all.
    int experiment=0;
    // The host's first-run diagnostics (ux_fluid_host.inl): called at the start of add (0) and update (1), under game_lock.
    void (__cdecl* on_game_call)(Fluid*,int)=nullptr;
    void* host_data=nullptr;                      // the host's own record of this fluid (ux_fluid_host.inl: its Entry), or null
    std::recursive_mutex& game_lock() { return game_lock_; }

private:
    std::atomic<uint32_t> render_ceiling_{~0u}; // BL2's emitter ceiling can be lower than the fluid allocation
    struct P {
        V3 x,v; float life,density; uint32_t id,flags; V3 n; float age,death;   // death: clock_ time, 0 = never
        // Visual solver: shown on the way from `from` to x, shown_t of shown_T seconds along; pending: time since its last tick.
        // Here and not in VisualState so that the work of every fetch reads the particles in row order and nothing else.
        V3 from; float pending,shown_t,shown_T;
    };
    struct VisualState {
        V3 contact{0,0,0},normal{0,0,1};
        float idle=0,contact_age=1;
        uint64_t geometry=0,motion=0; bool sleeping=false,grounded=false;
        // VisualConfig::static_friction: the speed the particle presses on a static shape with (0: no contact last tick), and
        // whether static friction held it there
        bool stuck=false; float press=0;
        bool touched=false;                                          // VisualConfig::core_contacts: it touched a box as the last step began or ended
    };
    std::vector<VisualState> visual_; std::vector<uint32_t> visual_active_,visual_fill_;
    std::vector<uint8_t> visual_sph_,visual_update_,visual_lift_; std::vector<float> visual_dt_;   // visual_lift_: under pressure this tick
    std::vector<float> visual_gx_,visual_gy_,visual_gz_;   // the neighbour grid's positions, in grid order
    std::vector<uint32_t> visual_slot_,visual_near_,visual_key_; std::vector<uint16_t> visual_near_count_;   // each detailed particle's neighbours, found once a tick
    std::vector<V3> shown_; std::vector<uint64_t> lean_keys_,lean_packet_keys_,lean_cells_; std::vector<uint32_t> lean_packet_ids_,lean_starts_;   // lean: this fetch's display positions by row
    float visual_pending_=0,visual_cost_=0; uint32_t visual_tick_=0,visual_free_=0; bool visual_had_=false; uint32_t mixed_substep_=0;   // mixed_substep_: comparison substeps so far (alternating())
    V3 visual_acceleration_{0,0,0};
    V3 display_position(const P& p) const {
        if (!cfg.visual.enabled) return p.x;
        const float a=p.shown_T>0?clampf(p.shown_t/p.shown_T,0.f,1.f):1.f;
        return p.from+(p.x-p.from)*a;
    }
    uint32_t rows_written_=0; std::vector<uint32_t> row_ids_; float clock_=0,add_clock_=0;   // row_ids_: whose row each one is
    bool flying_=false,flight_remove_all_=false; uint32_t launch_count_=0; std::vector<P> flight_born_;
    uint32_t adds_since_step_=0;                // particles add() took since the last step started (begin_flight, or step() outside a flight)
    struct Update { uint32_t id; bool del,push; uint32_t mode; V3 force; }; std::vector<Update> flight_updates_;
    std::vector<uint8_t> engine_live_; V3 bounds_lo_{0,0,0},bounds_hi_{0,0,0};
    void apply_update(uint32_t id,bool del,bool push,uint32_t mode,V3 f) {
        if (del) kill_[id]=1;
        if (push) { push_[id]=1; push_mode_[id]=mode; push_force_[id]=f; }
    }
    void note(uint32_t& counter,uint32_t id) { if (!counter++ && !audit.first_kind) { audit.first_kind=(uint32_t)(&counter-&audit.created_twice)+1; audit.first_id=id; } } std::vector<P> cur_,next_,born_; std::vector<V3> target_; std::chrono::steady_clock::time_point lap_t_; std::vector<float> dens_; std::vector<uint32_t> free_ids_,quarantine_,deleted_;
    std::vector<uint8_t> kill_,push_; std::vector<uint32_t> push_mode_; std::vector<V3> push_force_;
    std::vector<uint32_t> bucket_start_,bucket_items_,order_; std::vector<uint64_t> keys_; std::vector<Packet> packets_;
    struct PacketSlot { uint32_t id; uint64_t epoch; };
    std::unordered_map<uint64_t,PacketSlot> packet_ids_; std::vector<uint32_t> free_packet_ids_; std::vector<uint64_t> packet_keys_; uint32_t next_packet_id_=0; uint64_t packet_epoch_=0;
    std::unique_ptr<Pool> own_pool_; Pool* pool_;
    std::recursive_mutex game_lock_;
    enum : uint32_t { kDrained=1u<<31 };          // internal flag: touched a drain this step, leaves with the expired particles

    Fluid(const Config& c,World* w,void* s,Pool* pool,void** table);
    uint32_t capacity() const { return std::min(limit,cfg.max_particles); }
    uint32_t take_id() { uint32_t id=free_ids_.back(); free_ids_.pop_back(); kill_[id]=push_[id]=0; return id; }   // no stale marks
    float h() const { return cfg.kernel_mult/cfg.rest_ppm; }
    float spacing() const { return 1/cfg.rest_ppm; }
    float mass() const { return cfg.rest_density/(cfg.rest_ppm*cfg.rest_ppm*cfg.rest_ppm); }
    static V3 read3(const float* b,uint32_t stride,uint32_t i) { return *(const V3*)((const char*)b+i*stride); }
    static float read1(const float* b,uint32_t stride,uint32_t i) { return *(const float*)((const char*)b+i*stride); }
    uint32_t bucket(V3 x,float cell) const {
        uint32_t ix=(uint32_t)ifloor(x.x/cell),iy=(uint32_t)ifloor(x.y/cell),iz=(uint32_t)ifloor(x.z/cell);
        return (ix*73856093u^iy*19349663u^iz*83492791u)&(uint32_t)(bucket_start_.size()-2);
    }
    void substep(float dt,bool first,WorkerGroup& group);
    void visual_step(float dt,WorkerGroup& group);
    float field_dt_=0,field_share_=1;                               // how long field_tick's pushes last (field_tick), and that over this step's time
    double lap() { auto n=std::chrono::steady_clock::now(); double ms=std::chrono::duration<double,std::milli>(n-lap_t_).count(); lap_t_=n; return ms; }
    void write_row(uint32_t i,const P& p) { write_row(i,p,display_position(p)); }
    void write_row(uint32_t i,const P& p,const V3& x);
    void sort_into_packets();
    void lean_packets(float cell,uint32_t count);
    void name_packets();
    friend struct Slots;
};

// ---- simulation ------------------------------------------------------------------------------------------------------------------
inline Fluid::Fluid(const Config& c,World* w,void* s,Pool* pool,void** table)
    : vt(table),cfg(c),world(w),scene(s),limit(c.max_particles),
      own_pool_(pool?nullptr:new Pool(c.threads?c.threads:std::max(1u,std::min(8u,std::thread::hardware_concurrency()-1)))),
      pool_(pool?pool:own_pool_.get()) {
    free_ids_.resize(cfg.max_particles); for (uint32_t i=0;i<cfg.max_particles;++i) free_ids_[i]=cfg.max_particles-1-i;   // 0 first
    kill_.assign(cfg.max_particles,0); push_.assign(cfg.max_particles,0); engine_live_.assign(cfg.max_particles,0); push_mode_.assign(cfg.max_particles,0);
    push_force_.assign(cfg.max_particles,V3{0,0,0}); row_ids_.assign(cfg.max_particles,~0u);
    if (cfg.visual.enabled) visual_.resize(cfg.max_particles);
    if (cfg.initial.count && *cfg.initial.count) {                  // not the game's adds: Config::add_cap does not count them
        const uint32_t cap=cfg.add_cap; cfg.add_cap=0; add(cfg.initial,false); cfg.add_cap=cap; adds_since_step_=0; cur_.swap(born_);
    }
}

inline void Fluid::step(float dt) {
    if (world) world->sync();
    step_prepared(dt,pool_->all());
}

inline void Fluid::step_prepared(float dt,WorkerGroup& group) {
    auto t0=std::chrono::steady_clock::now();
    if (!flying_) { std::lock_guard<std::recursive_mutex> lock(game_lock_); adds_since_step_=0; }   // in a flight begin_flight did it
    dt=std::min(dt,cfg.visual.enabled?.1f:cfg.max_step);
    if (cfg.flags&FF_ENABLED && dt>0) {
        // Deletions requested since the last step leave first; their ids are reported at the next publish and reused after it,
        // so the engine never sees a deleted id come back before it has processed the deletion.
        auto drop=[&](std::vector<P>& v) {
            size_t o=0; for (const P& p:v) { if (kill_[p.id]) { kill_[p.id]=0; deleted_.push_back(p.id); quarantine_.push_back(p.id); } else v[o++]=p; }
            v.resize(o);
        };
        drop(cur_); drop(born_); shown_.clear();
        cur_.insert(cur_.end(),born_.begin(),born_.end()); born_.clear();
        if (cfg.visual.enabled) {                                    // VisualConfig::max_ticks: a long frame in several ticks
            const unsigned n=std::max(1u,std::min(cfg.visual.max_ticks,(unsigned)std::ceil(dt*cfg.visual.hz-.1f)));
            field_share_=field_dt_/dt; field_dt_=cfg.visual.limit_step>0?std::min(dt,cfg.visual.limit_step):dt;
            for (unsigned i=0;i<n;++i) visual_step(dt/n,group);
        }
        else {
            const float fixed=1/60.f; int n=std::min(8,std::max(1,(int)std::ceil(dt/fixed-1e-4f)));
            for (int i=0;i<n;++i) substep(dt/n,i==0,group);
        }
        // Lifetimes, then the priority mode's oldest-first cull below the current limit, with room for new particles. BL2 can
        // lower that limit far below maxParticles; reserving against maxParticles alone starves births at the lowered limit.
        // Like the native core, a particle stores
        // its death time on a float clock that advances by each step's dt and leaves once the clock is past it; this reproduces
        // the native particle count at every step of ux_fluid_test's diff scenes, including where rounding moves an expiry.
        clock_+=dt; size_t o=0;
        for (P& p:cur_) {
            if ((p.flags&kDrained) || (p.death>0 && clock_>p.death)) { deleted_.push_back(p.id); quarantine_.push_back(p.id); continue; }
            if (p.death>0) p.life=p.death-clock_;
            cur_[o++]=p;
        }
        cur_.resize(o);
        const uint32_t cap=std::min(capacity(),render_ceiling()); uint32_t keep=cap-std::min(cfg.reserve,cap);
        if ((cfg.flags&FF_PRIORITY) && cur_.size()>keep) {
            std::nth_element(cur_.begin(),cur_.begin()+keep,cur_.end(),[](const P& a,const P& b) { return a.age!=b.age?a.age<b.age:a.id<b.id; });
            if (cfg.recycle_births) {                                // Config::recycle_births: whole births leave
                const float cut=cur_[keep].age; bool older=false; for (size_t i=keep;i<cur_.size();++i) older|=cur_[i].age>cut;
                keep=(uint32_t)(std::partition(cur_.begin(),cur_.end(),[&](const P& p) { return older?p.age<=cut:p.age<cut; })-cur_.begin());
            }
            admissions.recycled+=cur_.size()-keep;
            for (size_t i=keep;i<cur_.size();++i) { deleted_.push_back(cur_[i].id); quarantine_.push_back(cur_[i].id); }
            cur_.resize(keep);
        }
        lap(); sort_into_packets(); times.sort+=lap();
    }
    last_step_ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-t0).count();
}

inline void Fluid::substep(float dt,bool first,WorkerGroup& group) {
    lap();
    // Config::mixed_alternate: the 2.8.3.43 core's mixed fluid gets particle forces on every other step. The count goes on with
    // or without particles, as the core's steps do; the first substep ever gets them.
    const bool off_beat=alternating() && (mixed_substep_++&1)!=0;
    const uint32_t count=(uint32_t)cur_.size(); if (!count) return;
    const float H=h(),H2=H*H,m=mass(),pi=3.14159265f;
    const float poly6=315/(64*pi*std::pow(H,9.f)),spiky=-45/(pi*std::pow(H,6.f)),visc=45/(pi*std::pow(H,6.f));
    const bool sph=interacting() && !off_beat;
    dens_.resize(count);
    if (sph) {                                    // neighbour grid: counting sort of particle indices into hashed cells of size h
        uint32_t size=1; while (size<count*2) size<<=1;
        bucket_start_.assign(size+1,0); bucket_items_.resize(count); keys_.resize(count);
        for (uint32_t i=0;i<count;++i) { keys_[i]=bucket(cur_[i].x,H); ++bucket_start_[(uint32_t)keys_[i]+1]; }
        for (uint32_t b=0;b<size;++b) bucket_start_[b+1]+=bucket_start_[b];
        std::vector<uint32_t> fill(bucket_start_.begin(),bucket_start_.end()-1);
        for (uint32_t i=0;i<count;++i) bucket_items_[fill[(uint32_t)keys_[i]]++]=i;
    }
    auto neighbours=[&](uint32_t i,auto&& f) {
        V3 x=cur_[i].x; uint32_t seen[27],found=0; int ns=0;
        for (int dx=-1;dx<=1;++dx) for (int dy=-1;dy<=1;++dy) for (int dz=-1;dz<=1;++dz) {
            uint32_t b=bucket(V3{x.x+dx*H,x.y+dy*H,x.z+dz*H},H); bool dup=false;
            for (int k=0;k<ns;++k) dup|=seen[k]==b; if (dup) continue; seen[ns++]=b;   // hash collisions can repeat a bucket
            for (uint32_t k=bucket_start_[b];k<bucket_start_[b+1];++k) {
                uint32_t j=bucket_items_[k]; V3 d=x-cur_[j].x; float r2=dot(d,d);
                if (r2<H2) {
                    if (neighbour_limit && j==i) continue;
                    f(j,d,r2);
                    if (neighbour_limit && ++found>=neighbour_limit) return;
                }
            }
        }
    };
    group.run(count,256,[&](uint32_t b,uint32_t e) {
        for (uint32_t i=b;i<e;++i) {
            if (!sph) { dens_[i]=cfg.rest_density; continue; }
            float sum=neighbour_limit?H2*H2*H2:0; neighbours(i,[&](uint32_t,V3,float r2) { float w=H2-r2; sum+=w*w*w; }); dens_[i]=m*poly6*sum;
        }
    });
    times.density+=lap();
    next_.resize(count); target_.resize(count);
    const V3 g=(cfg.flags&FF_DISABLE_GRAVITY)?V3{0,0,0}:cfg.gravity; const float limit_d=cfg.motion_mult*spacing(),rc=cfg.coll_dist_mult*spacing();
    group.run(count,256,[&](uint32_t b,uint32_t e) {
        for (uint32_t i=b;i<e;++i) {
            P p=cur_[i]; V3 acc=g+cfg.ext_acc; p.flags=0; p.n={0,0,0}; p.density=dens_[i]; p.age+=dt;
            if (sph) {
                // Negative pressure is ignored, as in the native core. The native pressure and viscosity accelerations are these
                // Mueller-style terms times 100/restParticlesPerMeter^2 (ux_fluid_test's cluster probe: same ratio for every
                // spacing, kernel radius and rest density tried); density needs no correction.
                const float native_scale=100/(cfg.rest_ppm*cfg.rest_ppm);
                float pi_=std::max(0.f,cfg.stiffness*(dens_[i]-cfg.rest_density)); V3 f{0,0,0};
                neighbours(i,[&](uint32_t j,V3 d,float r2) {
                    if (j==i || r2<1e-12f) return; float r=std::sqrt(r2),pj=std::max(0.f,cfg.stiffness*(dens_[j]-cfg.rest_density));
                    float k=(H-r); f=f-d*(m*(pi_+pj)/(2*dens_[i]*dens_[j])*spiky*k*k/r);
                    f=f+(cur_[j].v-p.v)*(cfg.viscosity*m/(dens_[i]*dens_[j])*visc*k);
                });
                acc=acc+f*native_scale;
            }
            V3 dv=acc*dt;
            if (first && push_[p.id]) {               // updateParticles forces act on the next step
                V3 f=push_force_[p.id]; uint32_t mode=push_mode_[p.id];
                dv=dv+(mode==ACCELERATION?f*dt:mode==FORCE?f*(dt/mass()):mode==IMPULSE||mode==SMOOTH_IMPULSE?f*(1/mass()):f);
            }
            p.v=(p.v+dv)*std::max(0.f,1-cfg.damping*dt);
            V3 move=p.v*dt; float ml=len(move);
            if (ml>limit_d) { move=move*(limit_d/ml); p.v=move*(1/dt); p.flags|=FP_MOTION_LIMIT; }
            next_[i]=p; target_[i]=p.x+move;
        }
    });
    times.forces+=lap();
    group.run(count,256,[&](uint32_t b,uint32_t e) {               // collision: its own pass, so its cost shows separately
        for (uint32_t i=b;i<e;++i) {
            P p=next_[i]; V3 x1=target_[i]; Contact c;
            for (int it=0;it<3 && world && world->deepest(p.x,x1,rc,cfg.collision_method,c);++it) {
                x1=x1+c.n*c.depth; float vn=dot(p.v,c.n);
                float rest=c.dynamic?cfg.rest_dyn:cfg.rest_static,fric=c.dynamic?cfg.dfric_dyn:cfg.dfric_static;
                V3 vt=p.v-c.n*vn; if (vn<0) vn=-vn*rest; vt=vt*std::max(0.f,1-fric);
                p.v=vt+c.n*vn; p.n=c.n; p.flags|=c.dynamic?FP_DYNAMIC:FP_STATIC;
                if (c.drain) { p.flags|=kDrained; break; }
            }
            if (cfg.flags&FF_PROJECT) { V3 pn=cfg.projection.n; float s=dot(pn,x1)+cfg.projection.d; x1=x1-pn*s; p.v=p.v-pn*dot(p.v,pn); }
            p.x=x1; next_[i]=p;
        }
    });
    times.collide+=lap();
    cur_.swap(next_);
    if (first) for (const P& p:cur_) push_[p.id]=0;
}

// Output order is packet order: particles of one packet are contiguous, as the renderer's packet sync expects.
// Packet ids: a cell keeps its id while it holds particles, and a newly occupied cell takes the lowest free id, which gives the
// small reused ids the native core reports (0,1,2 for three packets; ids a little above the packet count once cells come and go).
#include "ux_fluid_visual.inl"

inline void Fluid::sort_into_packets() {
    const float cell=cfg.packet_mult*h(); const uint32_t count=(uint32_t)cur_.size();
    if (cfg.visual.enabled && cfg.visual.lean) { lean_packets(cell,count); return; }
    keys_.resize(count); order_.resize(count);
    for (uint32_t i=0;i<count;++i) {
        V3 x=display_position(cur_[i]); uint64_t k=((uint64_t)(uint32_t)(ifloor(x.x/cell)+(1<<20))<<42)|((uint64_t)(uint32_t)(ifloor(x.y/cell)+(1<<20))<<21)|
            (uint32_t)(ifloor(x.z/cell)+(1<<20));
        keys_[i]=k; order_[i]=i;
    }
    std::sort(order_.begin(),order_.end(),[&](uint32_t a,uint32_t b) { return keys_[a]!=keys_[b]?keys_[a]<keys_[b]:cur_[a].id<cur_[b].id; });
    next_.resize(count); for (uint32_t i=0;i<count;++i) next_[i]=cur_[order_[i]]; cur_.swap(next_);
    // The row order above stays even without a packet buffer: it is the order the game reads its rows in, and the next step's
    // neighbour grid, SPH slots and neighbour caps go by it. Only the packets themselves are skipped; publish then takes the
    // world bounds from the particles, the same values (a min and max over the same positions).
    if (!cfg.packets.count) { packets_.clear(); packet_keys_.clear(); return; }
    // Ids stay below max_packets, like the native core's: only published packets hold one (cells past the limit are merged into
    // the last packet), and the ids of cells no longer published are freed before new cells take the lowest free ones.
    packets_.clear(); packet_keys_.clear();
    for (uint32_t i=0;i<count;) {
        uint64_t k=keys_[order_[i]]; const V3 x=display_position(cur_[i]); Packet pk{x,x,i,0,0};
        while (i<count && keys_[order_[i]]==k) { const V3 p=display_position(cur_[i]); pk.minimum=vmin(pk.minimum,p); pk.maximum=vmax(pk.maximum,p); ++pk.count; ++i; }
        if (packets_.size()<cfg.max_packets) { packets_.push_back(pk); packet_keys_.push_back(k); }
        else { Packet& l=packets_.back(); l.minimum=vmin(l.minimum,pk.minimum); l.maximum=vmax(l.maximum,pk.maximum); l.count+=pk.count; }
    }
    name_packets();
}

// The lean form (VisualConfig::lean): the same cells and packets, found in one pass. A fetch in which no particle changed cell
// moves no particle and looks nothing up; otherwise the rows are dealt to their cells in one pass, the order inside each cell
// kept. The display positions worked out here are the ones publish() writes.
inline void Fluid::lean_packets(float cell,uint32_t count) {
    keys_.resize(count); shown_.resize(count); bool grouped=true;
    for (uint32_t i=0;i<count;++i) {
        const V3 x=display_position(cur_[i]); shown_[i]=x;
        keys_[i]=((uint64_t)(uint32_t)(ifloor(x.x/cell)+(1<<20))<<42)|((uint64_t)(uint32_t)(ifloor(x.y/cell)+(1<<20))<<21)|
            (uint32_t)(ifloor(x.z/cell)+(1<<20));
        grouped&=!i || keys_[i-1]<=keys_[i];
    }
    if (!grouped) {
        // Rows of one cell together, the cells in key order, the order inside a cell kept. No comparison sort of the rows: the
        // distinct cells are the few places where the key changes from one row to the next, and each row is then dealt to its cell.
        ++visual_stats.regrouped; lean_cells_.clear();
        for (uint32_t i=0;i<count;++i) if (!i || keys_[i]!=keys_[i-1]) lean_cells_.push_back(keys_[i]);
        std::sort(lean_cells_.begin(),lean_cells_.end()); lean_cells_.erase(std::unique(lean_cells_.begin(),lean_cells_.end()),lean_cells_.end());
        lean_starts_.assign(lean_cells_.size()+1,0); order_.resize(count);
        for (uint32_t i=0;i<count;++i) {
            order_[i]=i && keys_[i]==keys_[i-1]?order_[i-1]:(uint32_t)(std::lower_bound(lean_cells_.begin(),lean_cells_.end(),keys_[i])-lean_cells_.begin());
            ++lean_starts_[order_[i]+1];
        }
        for (size_t c=1;c<lean_starts_.size();++c) lean_starts_[c]+=lean_starts_[c-1];
        next_.resize(count); target_.resize(count); lean_keys_.resize(count);
        for (uint32_t i=0;i<count;++i) { const uint32_t to=lean_starts_[order_[i]]++; next_[to]=cur_[i]; target_[to]=shown_[i]; lean_keys_[to]=keys_[i]; }
        cur_.swap(next_); shown_.swap(target_); keys_.swap(lean_keys_);
    }
    packets_.clear(); packet_keys_.clear();
    if (!cfg.packets.count) return;                                  // no packet buffer: rows and shown_ as above, no packets (see sort_into_packets)
    for (uint32_t i=0;i<count;) {
        const uint64_t k=keys_[i]; Packet pk{shown_[i],shown_[i],i,0,0};
        for (;i<count && keys_[i]==k;++i) { pk.minimum=vmin(pk.minimum,shown_[i]); pk.maximum=vmax(pk.maximum,shown_[i]); ++pk.count; }
        if (packets_.size()<cfg.max_packets) { packets_.push_back(pk); packet_keys_.push_back(k); }
        else { Packet& l=packets_.back(); l.minimum=vmin(l.minimum,pk.minimum); l.maximum=vmax(l.maximum,pk.maximum); l.count+=pk.count; }
    }
    if (packet_keys_==lean_packet_keys_) { for (size_t p=0;p<packets_.size();++p) packets_[p].id=lean_packet_ids_[p]; return; }   // the same cells: the same ids
    name_packets();
    lean_packet_keys_=packet_keys_; lean_packet_ids_.resize(packets_.size()); for (size_t p=0;p<packets_.size();++p) lean_packet_ids_[p]=packets_[p].id;
}

inline void Fluid::name_packets() {
    ++packet_epoch_;
    for (uint64_t k:packet_keys_) { auto it=packet_ids_.find(k); if (it!=packet_ids_.end()) it->second.epoch=packet_epoch_; }
    for (auto it=packet_ids_.begin();it!=packet_ids_.end();) {
        if (it->second.epoch==packet_epoch_) { ++it; continue; }
        free_packet_ids_.push_back(it->second.id); std::push_heap(free_packet_ids_.begin(),free_packet_ids_.end(),std::greater<uint32_t>());
        it=packet_ids_.erase(it);
    }
    for (size_t p=0;p<packets_.size();++p) {
        auto it=packet_ids_.find(packet_keys_[p]);
        if (it==packet_ids_.end()) {
            uint32_t id; if (!free_packet_ids_.empty()) { std::pop_heap(free_packet_ids_.begin(),free_packet_ids_.end(),std::greater<uint32_t>()); id=free_packet_ids_.back(); free_packet_ids_.pop_back(); }
            else id=next_packet_id_++;
            it=packet_ids_.emplace(packet_keys_[p],PacketSlot{id,packet_epoch_}).first;
        }
        packets_[p].id=it->second.id;
    }
}

inline void Fluid::write_row(uint32_t i,const P& p,const V3& x) {
    if (i<row_ids_.size()) row_ids_[i]=p.id;
    const ParticleData& w=cfg.write;
    if (w.pos) memcpy((char*)w.pos+i*w.pos_stride,&x,12);
    if (w.vel) memcpy((char*)w.vel+i*w.vel_stride,&p.v,12);
    if (w.life) memcpy((char*)w.life+i*w.life_stride,&p.life,4);
    if (w.density) memcpy((char*)w.density+i*w.density_stride,&p.density,4);   // the native core leaves this unwritten without SPH
    if (w.id) memcpy((char*)w.id+i*w.id_stride,&p.id,4);
    if (w.flags) memcpy((char*)w.flags+i*w.flags_stride,&p.flags,4);
    if (w.normal) memcpy((char*)w.normal+i*w.normal_stride,&p.n,12);
}

// fetchResults: rows in packet order, the deletions since the last fetch, packets. The creation-id count restarts at every fetch.
inline void Fluid::publish() {
    std::lock_guard<std::recursive_mutex> lock(game_lock_);
    const uint32_t stepped=(uint32_t)cur_.size(),n=stepped+(uint32_t)born_.size();   // born_: added during the flight, not stepped yet
    const bool shown=stepped && shown_.size()==stepped;              // lean: the step left this fetch's display positions, row by row
    if (shown) for (uint32_t i=0;i<stepped;++i) write_row(i,cur_[i],shown_[i]);
    else for (uint32_t i=0;i<stepped;++i) write_row(i,cur_[i]);
    for (uint32_t i=stepped;i<n;++i) write_row(i,born_[i-stepped]);
    rows_written_=n; add_clock_=clock_; if (cfg.write.count) *cfg.write.count=n;
    bounds_lo_=bounds_hi_=V3{0,0,0};                                 // for getWorldBounds, which may come while a step is in flight
    if (shown && !packets_.empty()) { bounds_lo_=packets_[0].minimum; bounds_hi_=packets_[0].maximum; for (const Packet& pk:packets_) { bounds_lo_=vmin(bounds_lo_,pk.minimum); bounds_hi_=vmax(bounds_hi_,pk.maximum); } }
    else if (stepped) { bounds_lo_=bounds_hi_=display_position(cur_[0]); for (const P& p:cur_) { const V3 x=display_position(p); bounds_lo_=vmin(bounds_lo_,x); bounds_hi_=vmax(bounds_hi_,x); } }
    if (cfg.creation.count) *cfg.creation.count=0;
    for (uint32_t id:deleted_) { if (!engine_live_[id]) note(audit.deleted_unknown,id); engine_live_[id]=0; }
    for (uint32_t i=0;i<stepped;++i) if (!engine_live_[cur_[i].id]) note(audit.row_unknown,cur_[i].id);
    if (n>cfg.max_particles) note(audit.rows_over,n);
    for (const Packet& pk:packets_) if (pk.id>=cfg.max_packets) note(audit.packet_id_over,pk.id);
    if (cfg.deletion.count) {
        if (cfg.deletion.ids) for (uint32_t i=0;i<deleted_.size();++i) *(uint32_t*)((char*)cfg.deletion.ids+i*cfg.deletion.stride)=deleted_[i];
        *cfg.deletion.count=(uint32_t)deleted_.size();
    }
    deleted_.clear();
    free_ids_.insert(free_ids_.end(),quarantine_.rbegin(),quarantine_.rend()); quarantine_.clear();
    if (cfg.packets.count) {
        if (cfg.packets.packets) memcpy(cfg.packets.packets,packets_.data(),packets_.size()*sizeof(Packet));
        *cfg.packets.count=(uint32_t)packets_.size();
    }
}

} // namespace ux_fluid
