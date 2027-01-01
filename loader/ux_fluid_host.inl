// UnhobbleX own fluid: the host, shared by all games. It puts ux_fluid::Fluid objects into a running game in place of the
// core's NxFluid and hands them back to the core. What is true of one game or of one build of its PhysX core only (the scene's
// and the SDK's method numbers, the scene link's slot table, the probes into the core's fluid object, which fluids to take,
// the mode test, the switch names, the log prefix) comes through one GameAdapter (ux_fluid_game.h): g_game, set by host_install.
//
// While the game's mode is selected (Mode 3 today), a fluid the adapter takes reaches the game as a ux_fluid::Fluid instead of
// the core's NxFluid. The core also creates its own fluid from the same descriptor, without particles and writing into private
// counters: the standby. The scene's simulate/fetchResults/releaseFluid slots and the SDK's releaseScene slot are wrapped;
// simulate starts our workers and fetchResults waits/publishes, with collision geometry read from the scene by ux_scene_link.h.
//
// Leaving the mode copies each fluid into its standby under the same particle IDs over several fetches. The standby takes over
// the game's buffers and current settings, and the object the game holds switches to a vtable of thunks that pass each call
// straight to the standby. From then on that fluid is the core's own, so Exact never simulates with our code. Fluids created
// outside the mode are never ours. Any fault while stepping hands the fluid over the same way and switches the preview off.
//
// Coming back to the mode takes a fluid that was handed over for leaving it back from the core (begin_return): its particles
// come out of the core's rows under the same ids, the standby is emptied and parked again, and the game's object is ours again.
// So switching modes back and forth (the overlay's F5/F6, the panel, its checkbox) keeps working on the fluids of a level.
//
// Not a header: a game's .cpp includes it once, inside its anonymous namespace, so the state below (g_entries, g_scenes ...) is
// that game's own and a test that includes the .cpp can read it. Before the include that file needs NOMINMAX and windows.h,
// <cstdio> <condition_variable> <map> <mutex> <thread> <memory> <vector>, ux_fluid.h, ux_scene_link.h, ux_fluid_game.h,
// par_ctl.h (g_ctl), declarations of logf_ and NxGetPhysicsSDK, and inside the namespace "using namespace ux_fluid;" and
// "using scene_link::call;". The game's entry points then call host_install, host_create and host_owns (end of this file).
//
// Still tied to the PhysX 2.8 interface adapter (ux_fluid_nx284.h), not to a game: the NxFluid method numbers called on the
// standby (copy_settings, standby_to, the transfer, the audits), the descriptor offsets in host_create and the forwarding table.

const GameAdapter* g_game=nullptr;                                 // the game this host serves: set once by host_install, before it arms
typedef void* (__fastcall* CreateFn)(void*,void*,void*);
typedef void (__fastcall* ReleaseFn)(void*,void*,void*);
typedef void (__fastcall* SimulateFn)(void*,void*,float);
typedef bool (__fastcall* FetchFn)(void*,void*,unsigned,bool,unsigned*);

struct Entry {
    Fluid* ours; void* native; void* scene; scene_link::Link* link;
    uint32_t standby_count=0,standby_created=0,standby_deleted=0,standby_packets=0;   // where the standby writes while parked:
    V3 standby_row{}; uint32_t standby_ids[1]={}; Packet standby_packet{};               // it never holds particles, but the core
                                                                                      // rejects a counter without a buffer
    struct Hidden { std::vector<float> f; std::vector<uint32_t> u; std::vector<Packet> packets; uint32_t count=0,created=0,deleted=0,npackets=0; } hidden;   // timing experiment: see hide()
    bool forwarded=false,keep_ours=false; uint32_t audit_logged=0,diag_frames=0;   // keep_ours: a handover failed, ours simulates it to the end
    uint16_t link_group=0;                                          // the collision group its link was chosen for
    uint64_t sampled_tick=0,bad_push_calls=0,lost=0;                                 // lost: visual_stats.lost as last logged
    uint32_t shown=0; ULONGLONG shown_tick=0;                       // its particle count as the control panel is told (publish_who)
    // The game released it between its scene's simulate and fetchResults, when the core refuses to release a fluid (its write
    // lock is held) and the standby would go on writing into this Entry: forgotten and released at that scene's next fetch.
    bool release_pending=false;
    // After a handover the core's fluid is audited the same way: ids it creates, deletes and publishes against the ids the game
    // holds (ledger, starting from ours at the handover). Its deletion reports for our throwaway ids are expected. The audit is a
    // diagnostic: after kPostAuditFrames fetches without a new violation (post_clean) it stops and its tables are freed.
    std::vector<uint8_t> ledger,throwaway,post_seen; std::vector<uint32_t> pending_throwaways;   // deleted 128 per frame after a handover
    uint32_t post_created_held=0,post_deleted_unknown=0,post_row_unknown=0,post_throwaways=0,post_logged=0,post_first_kind=0,post_first_id=0,post_clean=0;
    uint32_t post_provisional=0,post_violation_logs=0;              // rows-only games: adds made between simulate and fetch (their ids are not final); violation lines written
    bool post_done=false;
    // Handing over (see begin_transfer): our particles go into the standby 4096 per frame, id by id, while the standby writes into
    // these scratch buffers and ours keeps showing the game its last state.
    struct Transfer {
        bool active=false,comes_back=false; uint32_t next=0,lost=0,saved_limit=0,waits=0;   // waits: fetches skipped, the standby's step in flight
        std::vector<V3> x,v,rows; std::vector<float> life; std::vector<uint8_t> keep; std::vector<uint32_t> created,deleted;
        std::vector<Packet> packets; uint32_t nrows=0,ncreated=0,ndeleted=0,npackets=0; const char* why="";
    } transfer;
    // Taking it back from the core (begin_return .. take_back). own_vt: ours' method table, which the game's object leaves while
    // it forwards. returnable: handed over because the mode was left (not for a fault, not because the preview went off).
    void** own_vt=nullptr; bool returnable=false;
    uint32_t kept_settings=0;                                       // which of kMaybeKept the standby kept at the last handover (copy_settings)
    struct Back {
        bool active=false,augmented=false,emptying=false; uint32_t waits=0,failed=0;
        ParticleData game{};                                        // the game's own row buffers, as the core held them when the return began
        std::vector<V3> vel; std::vector<float> life; std::vector<uint32_t> id;   // rows the game does not ask for but the return needs
        std::vector<uint8_t> kill;                                  // ids the game deleted since the return began (forward_update)
        // Where the standby writes afterwards: it holds the particles until its next step deletes them, so these are full size.
        std::vector<V3> rows; std::vector<uint32_t> created,deleted; std::vector<Packet> packets; uint32_t nrows=0,ncreated=0,ndeleted=0,npackets=0;
    } back;
};
const uint32_t kPostAuditFrames=300;
// One fluid's step in a flight (see Stepper): run between simulate and fetchResults, published at the fetch.
struct Job : FluidJob {
    Entry* e;
    explicit Job(Entry* entry) : FluidJob(entry->ours),e(entry) {}
};
// A scene's collision worlds outlive its fluids: a game creates and releases fluids in bursts, and reading a level again
// stops the frame (the Fridge: 0.8 s each time). stale: no fluid of ours was stepped at the last fetch, so the links were
// not updated and must read the actors afresh before they are used. A world unused for g_keep_world_ms is given back; so are
// the worlds of a scene where only fluids handed to the core remain (their audits go on without them).
// One link serves every fluid group whose row of the scene's group collision table (getGroupCollisionFlag(group, 0..31)) is
// the same: the link only asks the table which shape groups its group meets, so such groups read the very same world (Last
// Light's groups 15 and 16: one read and one grid instead of two of the same 75,000 triangles at each loop's start).
// landed: when another scene's simulate came before this scene's fetch, this scene's flight was landed early (one flight at a
// time); its jobs wait here and are published at this scene's next fetch. timing_read/limit_step: the scene's getTiming, read
// once when the first fluid that needs it is created (GameAdapter::tune asked for limit_speed; Borderlands 2's never is).
struct SceneState {
    std::vector<std::unique_ptr<scene_link::Link>> links; bool stale=false; ULONGLONG idle_since=0;
    std::vector<Job> landed; double landed_ms=0; bool timing_read=false; float limit_step=0; float since=0;   // since: seconds simulated since the last fetch
    // How much of the time the core steps its fluids through its force fields push (Fluid::field_share). The core asks the fields as a
    // frame with a step in it ends, and applies that push in the next frame, for one step's time, if that frame has a step too. So a
    // frame of two steps gets half the push, and a game faster than its fixed step next to none: at 1/60 s steps and 120 frames a
    // second, none at all. A simulate of no time is a frame without a step too: Alice makes one or more between its real ones (2 steps
    // of 1/60 s, 30 times a second), so most of her fields' pushes never come. (Measured on City's and Alice's cores.)
    float carried=0,pushed=0,through=0; bool had_step=false;
    void count_steps(float dt,bool fixed,float step,unsigned iter) {
        unsigned n=1;
        if (fixed) { carried+=dt; n=(unsigned)std::min((float)iter,std::floor(carried/step+1e-3f)); carried=std::max(0.f,carried-n*step); if (carried>=step) carried=0; } else { step=std::max(0.f,dt); n=dt>0; }
        pushed=pushed*.9f+(n && had_step?step:0.f); through=through*.9f+n*step; had_step=n!=0;
    }
    float share() const { return through>1e-6f?clampf(pushed/through,0,1):1.f; }
};
ULONGLONG g_keep_world_ms=60000;

bool g_launch_first=false;                    // our steps start before the core's simulate call, not after it (GameAdapter::core_steps_in_simulate)
bool g_adaptive=true;                        // share the existing pool between independent fluids
float g_scene_budget_ms=6.f;                 // replay can raise this to hold visual detail fixed across schedules
unsigned g_spin_us=0; bool g_spin_due=false;   // timing experiment: the game's thread is kept busy this long once per simulate
// Experiment (PXPAR_OWNFLUID_TIMESCALE=0.05..1): our fluids get this share of each simulate's time, to see in the game what a
// fluid that spreads more slowly would look like (Arkham Asylum's fog, 2026-12-18: at 0.42 it stays a bank where the core's does).
float g_time_scale=1;
bool g_armed=false,g_off=false,g_visual=true,g_fast=false; int g_hide=0; unsigned char* g_core=nullptr; size_t g_core_size=0;
void** g_scene_vt=nullptr; void** g_sdk_vt=nullptr; void** g_forward_vt=nullptr;
ReleaseFn real_release; SimulateFn real_simulate; FetchFn real_fetch; void (__fastcall* real_release_scene)(void*,void*,void*);
std::vector<std::unique_ptr<Entry>> g_entries; std::map<void*,SceneState> g_scenes;
// The workers live as long as the process, like the Stepper that drives them: never destroyed. A static Pool would be destroyed by the CRT after
// the loader's DllMain at process exit, when ExitProcess has terminated its workers wherever they were: ~Pool then waits for their std::mutex (an
// SRW lock), which a terminated worker can hold for good. Windows ends the process at such a wait on the spot, so the exit work of the DLLs
// still to detach would never run.
Pool* g_pool=nullptr;
// Entries whose scene the game released between simulate and fetchResults: whether the core released the scene then is not
// known, and if it did not, its standbys go on writing into these Entries. They are kept (never freed); ours are destroyed.
std::vector<std::unique_ptr<Entry>> g_graveyard;
CRITICAL_SECTION g_lock; unsigned g_created=0,g_handed=0,g_released=0,g_deferred=0,g_returned=0;
volatile LONG g_in_sim=0,g_adds_in_sim=0;                         // adds into core fluids between simulate and fetchResults
struct Lock { Lock() { EnterCriticalSection(&g_lock); } ~Lock() { LeaveCriticalSection(&g_lock); } };
typedef std::lock_guard<std::recursive_mutex> FluidLock;          // one fluid's lock against the game's calls (Fluid::game_lock)
std::vector<void*> g_simulating;                                   // scenes between simulate and fetchResults (under g_lock)
bool simulating(void* scene) { for (void* s:g_simulating) if (s==scene) return true; return false; }

// First-run diagnostics (armed only; log lines and counters, nothing changes what runs): the thread of the first call of each
// kind, and the game's addParticles/updateParticles on our fluids that come from a thread other than the one that made the last
// successful fetch, or while the host is in its after-fetch work on another thread. Those calls are safe either way (each
// fluid's lock, Fluid::game_lock); the counts in the 5 s timing line say whether the game does it.
enum { kTidCreate,kTidSimulate,kTidFetch,kTidAdd,kTidUpdate,kTidKinds };
volatile LONG g_tid_logged[kTidKinds]={}; volatile LONG g_fetch_tid=0,g_after_tid=0,g_cross_adds=0,g_cross_updates=0,g_calls_during_fetch=0;
void note_thread(int kind) {
    static const char* names[kTidKinds]={"createFluid (taken by the host)","simulate","successful fetchResults","addParticles on our fluid","updateParticles on our fluid"};
    if (!g_tid_logged[kind] && !InterlockedExchange(&g_tid_logged[kind],1))
        logf_("%s: first %s on thread %lu",g_game->log,names[kind],GetCurrentThreadId());
}
void __cdecl game_call(Fluid*,int kind) {                          // Fluid::on_game_call: 0 addParticles, 1 updateParticles (under the fluid's lock)
    note_thread(kind?kTidUpdate:kTidAdd);
    const LONG tid=(LONG)GetCurrentThreadId(),fetch=g_fetch_tid,after=g_after_tid;
    if (fetch && fetch!=tid) InterlockedIncrement(kind?&g_cross_updates:&g_cross_adds);
    if (after && after!=tid) InterlockedIncrement(&g_calls_during_fetch);
}

bool in_core(void* p) { return (unsigned char*)p>=g_core && (unsigned char*)p<g_core+g_core_size; }
Entry* find(void* fluid) { for (auto& e:g_entries) if (e->ours==fluid) return e.get(); return nullptr; }

// 81 thunks, one per NxFluid slot: this = Fluid::forward, then jump through the standby's own vtable. Arguments, the hidden
// return pointer of struct-returning methods and the callee's stack cleanup pass through untouched.
static_assert(sizeof(void*)==4,"x86 thunks");
void** make_forward_vt() {
    auto code=(unsigned char*)VirtualAlloc(nullptr,kSlots*16+kSlots*4,MEM_COMMIT|MEM_RESERVE,PAGE_EXECUTE_READWRITE);
    if (!code) return nullptr;
    void** vt=(void**)(code+kSlots*16);
    for (unsigned k=0;k<kSlots;++k) {
        unsigned char* t=code+k*16; const unsigned char head[]={0x8B,0x49,0x08,0x8B,0x01,0xFF,0xA0};   // mov ecx,[ecx+8]; mov eax,[ecx]; jmp [eax+k*4]
        memcpy(t,head,sizeof(head)); *(uint32_t*)(t+7)=k*4; vt[k]=t;
    }
    FlushInstructionCache(GetCurrentProcess(),code,kSlots*16);
    return vt;
}

// The loader's census and profiler wrap the scene's fetchResults from the fps thread's poll while the game's thread may be here:
// the slot is swapped only if it still holds the value whose chain was checked (into the core or this module), else the new
// value is checked again (3 tries). The census and the profiler swap the same way (par_census.cpp, par_prof.c).
bool in_self(void* p);
bool patch(void** slot,void* hook,void** original) {
    DWORD old; if (!VirtualProtect(slot,4,PAGE_READWRITE,&old)) return false;
    bool done=false;
    for (int tries=0;tries<3 && !done;++tries) {
        void* cur=*(void* volatile*)slot; if (!in_core(cur) && !in_self(cur)) break;
        *original=cur; done=InterlockedCompareExchangePointer(slot,hook,cur)==cur;   // *original first: the hook may run at once
    }
    VirtualProtect(slot,4,old,&old); return done;
}

const uint32_t kSettableFlags[]={1u,FF_DISABLE_GRAVITY,FF_TWOWAY,FF_ENABLED,FF_PRIORITY,FF_PROJECT};   // not FF_HARDWARE: fixed at creation
// Settings a core may take without keeping them. Last Light's 2.8.3.43 core stores the static frictions only for a fluid with a
// flag of its own (0x100 of the low-level fluid's flags), which the game's fluids do not have, and its getters then read a field
// nothing wrote: what the heap left there (seen: 0, 1, 1e22, 0x0DA00D9F, a pointer, NaN). Its attractions are stubs: 0, never
// stored. Read back when a fluid came back from the core, such a value went into ours, and at the next handover into the core's
// setter, which refuses a negative or NaN one with an SDK error (ux_ll_ownfluid_wiring_test handover failed so, 1 run in 40). So
// the handover reads each one back after setting it (copy_settings returns which the core kept, Entry::kept_settings), and the
// return takes from the core only those (read_settings); for the others ours keeps its own value. par_census.cpp filters the same.
struct MaybeKept { unsigned get,set; float Config::* field; const char* name; };
const MaybeKept kMaybeKept[]={{42,43,&Config::sfric_static,"static friction for static shapes"},{44,45,&Config::attr_static,"attraction for static shapes"},
                              {50,51,&Config::sfric_dyn,"static friction for dynamic shapes"},{52,53,&Config::attr_dyn,"attraction for dynamic shapes"}};
const unsigned kMaybeKeptCount=sizeof(kMaybeKept)/sizeof(kMaybeKept[0]);
uint32_t copy_settings(Fluid& f,void* n) {                          // what the game may have changed since creation; returns kMaybeKept's kept bits
    call<void>(n,14,f.cfg.reserve); call<void>(n,21,f.cfg.method);
    call<void>(n,23,f.cfg.stiffness); call<void>(n,25,f.cfg.viscosity); call<void>(n,27,f.cfg.surface); call<void>(n,29,f.cfg.damping);
    call<void>(n,31,f.cfg.fade_in); call<void>(n,33,&f.cfg.ext_acc); call<void>(n,35,&f.cfg.projection); call<void>(n,37,f.cfg.collision_method);
    call<void>(n,39,f.cfg.rest_static); call<void>(n,41,f.cfg.dfric_static); call<void>(n,43,f.cfg.sfric_static); call<void>(n,45,f.cfg.attr_static);
    call<void>(n,47,f.cfg.rest_dyn); call<void>(n,49,f.cfg.dfric_dyn); call<void>(n,51,f.cfg.sfric_dyn); call<void>(n,53,f.cfg.attr_dyn);
    call<void>(n,54,f.cfg.response); call<void>(n,80,f.cfg.ff_material);
    // Collision filtering should not change after creation (the core warns): touch it only if the game did change it.
    if (call<uint16_t>(n,69)!=f.cfg.group) call<void>(n,68,f.cfg.group);
    GroupsMask m; call<GroupsMask*>(n,71,&m); if (memcmp(&m,&f.cfg.groups,sizeof(m))) call<void>(n,70,&f.cfg.groups);
    for (uint32_t flag:kSettableFlags)
        if ((call<int>(n,57,flag)!=0)!=((f.cfg.flags&flag)!=0)) call<void>(n,56,flag,(f.cfg.flags&flag)!=0);
    if (f.name) call<void>(n,76,f.name);
    uint32_t kept=0;                                                 // the core's value of each now, against what it was just given
    for (unsigned i=0;i<kMaybeKeptCount;++i) {
        const MaybeKept& k=kMaybeKept[i]; const float want=f.cfg.*k.field,got=call<float>(n,k.get);
        if (got==want) { kept|=1u<<i; continue; }
        static volatile LONG logged[kMaybeKeptCount]={};
        if (!InterlockedExchange(&logged[i],1))
            logf_("%s: the core's fluid %p does not keep its %s (given %g, reads %g): a fluid that comes back from the core keeps ours' own (logged once)",
                  g_game->log,n,k.name,want,got);
    }
    return kept;
}
// The other way, for a fluid that comes back from the core: what the game set on the core's fluid while it forwarded there.
// kept: copy_settings' answer at the handover; a setting the core did not keep is not read (it would be whatever the core left there).
void read_settings(Fluid& f,void* n,uint32_t kept) {
    Config& c=f.cfg;
    c.reserve=call<uint32_t>(n,13); c.method=call<uint32_t>(n,20);
    c.stiffness=call<float>(n,22); c.viscosity=call<float>(n,24); c.surface=call<float>(n,26); c.damping=call<float>(n,28);
    c.fade_in=call<float>(n,30); call<V3*>(n,32,&c.ext_acc); call<Plane*>(n,34,&c.projection); c.collision_method=call<uint32_t>(n,36);
    c.rest_static=call<float>(n,38); c.dfric_static=call<float>(n,40); c.rest_dyn=call<float>(n,46); c.dfric_dyn=call<float>(n,48);
    for (unsigned i=0;i<kMaybeKeptCount;++i) if (kept>>i&1) c.*kMaybeKept[i].field=call<float>(n,kMaybeKept[i].get);
    c.response=call<float>(n,55); c.ff_material=call<uint16_t>(n,79);
    c.group=call<uint16_t>(n,69); call<GroupsMask*>(n,71,&c.groups);
    for (uint32_t flag:kSettableFlags) c.flags=call<int>(n,57,flag)?c.flags|flag:c.flags&~flag;
    f.name=call<const char*>(n,77);
}
void standby_to(void* n,Entry::Transfer& t) {                       // the standby's output goes to the transfer scratch buffers
    ParticleData rows{}; rows.count=&t.nrows; rows.pos=&t.rows[0].x; rows.pos_stride=12;
    IdData created{&t.ncreated,t.created.data(),4,nullptr},deleted{&t.ndeleted,t.deleted.data(),4,nullptr}; PacketData pk{t.packets.data(),&t.npackets};
    call<void>(n,7,&rows); call<void>(n,9,&deleted); call<void>(n,11,&created); call<void>(n,18,&pk);
}

// Handing a fluid of ours to its standby without the game noticing: the game's tables are indexed by particle id, so the standby
// must hold our particles under the same ids. A fresh core fluid hands out ids 0, 1, 2 ... in the order particles are added
// (ux_fluid_test's contract probe), but takes at most 4096 between two of its steps. So the particles go in by id, 4096 per
// frame, with throwaway particles for ids we do not hold. Meanwhile ours is not stepped, keeps publishing the state the game
// knows and takes no new particles; lifetimes below 1 s are raised to 1 s so nothing expires before the copy is complete. At the
// end the throwaways and the particles the game deleted meanwhile are deleted in the standby (the game tolerates those deletion
// reports like the late reports of particles it killed itself), the standby takes the game's buffers, and the game's object
// forwards to it. If the standby deletes anything itself or hands out other ids, the copy starts over (3 tries, then the
// particles are reported deleted instead).
void plan_transfer(Entry& e) {
    Fluid& f=*e.ours; Entry::Transfer& t=e.transfer;
    t.x.clear(); t.v.clear(); t.life.clear(); t.keep.clear(); V3 lo{0,0,0},hi{0,0,0}; bool any=false;
    f.each_held([&](uint32_t id,V3 x,V3 v,float life,bool) {
        if (id>=t.keep.size()) { t.x.resize(id+1,V3{0,0,0}); t.v.resize(id+1,V3{0,0,0}); t.life.resize(id+1,0.f); t.keep.resize(id+1,0); }
        t.x[id]=x; t.v[id]=v; t.life[id]=life>0?std::max(life,1.f):0.f; t.keep[id]=1;
        if (!any) { lo=hi=x; any=true; } else { lo=vmin(lo,x); hi=vmax(hi,x); }
    });
    // Throwaways (ids we do not hold; ids are sparse after a pool emptied) sit in a grid two kernel radii apart, 100 m above our
    // particles: no SPH neighbours, nothing to collide with, a few packets. Piled on one point they made the standby's SPH step
    // take ~900 ms in-game and flung the real particles nearby. No lifetime: they are deleted when the copy ends.
    // "Above" is against the scene's gravity, along its largest axis (+z when there is none): Last Light's world is Y-up. With
    // gravity down z the corner and the grid are the very floats they were before (Borderlands 2).
    const float gap=2*f.cfg.kernel_mult/f.cfg.rest_ppm; uint32_t holes=0; for (uint8_t k:t.keep) holes+=!k;
    const uint32_t side=std::max(1u,(uint32_t)std::ceil(std::cbrt((double)std::max(1u,holes))));
    const V3 g=e.link?e.link->gravity():V3{0,0,0}; const float ag[3]={std::fabs(g.x),std::fabs(g.y),std::fabs(g.z)};
    const int up=ag[2]>=ag[0] && ag[2]>=ag[1]?2:ag[1]>=ag[0]?1:0,a1=up==0?1:0,a2=up==2?1:2;   // up axis, the two across it in order
    const float sign=(&g.x)[up]>0?-1.f:1.f;                          // gravity along +axis: "above" is towards -axis
    V3 corner; float* c=&corner.x; const float* l=&lo.x; const float* h=&hi.x;
    c[a1]=(l[a1]+h[a1])/2-side*gap/2; c[a2]=(l[a2]+h[a2])/2-side*gap/2; c[up]=sign>0?h[up]+100:l[up]-100;
    for (uint32_t i=0,k=0;i<(uint32_t)t.keep.size();++i) if (!t.keep[i]) {
        V3 cell; float* o=&cell.x; o[a1]=(float)(k%side); o[a2]=(float)(k/side%side); o[up]=sign*(float)(k/(side*side));
        t.x[i]=corner+cell*gap; t.v[i]=V3{0,0,0}; t.life[i]=0; ++k;
    }
    t.next=0;
}
// The game's two probes into its core's fluid (GameAdapter). A game that has none gets the answer for a fluid that cannot be
// read: a handover is then cancelled at its first frame and the fluid stays ours, and the counters are logged as unreadable.
// Why the step state matters: a core's fluid step can run across several simulate/fetchResults calls, and particles added to
// an empty standby meanwhile crashed Borderlands 2's core (2026-10-14/15, see that game's core_fluid), so the copy adds only
// while the standby has no step in flight.
int native_in_step(void* n) { return g_game->core_in_step?g_game->core_in_step(n):-1; }               // 1 in flight, 0 not, -1 unreadable
int native_counts(void* n,uint32_t out[4]) { return g_game->core_counts?g_game->core_counts(n,out):0; }
void finish_transfer(Entry& e,bool copied);
// One frame of the copy. The standby should delete nothing meanwhile (its priority mode is off, nothing expires), but if it does,
// the ids it freed are the lowest free ones, so the next adds re-add exactly those particles (the game still holds them) before
// continuing in order. Never removeAllParticles: on a standby with particles in it that crashed the core's next step in-game.
void cancel_transfer(Entry& e,const char* what);
void transfer_chunk(Entry& e) {
    void* n=e.native; Entry::Transfer& t=e.transfer; const uint32_t count=(uint32_t)t.keep.size();
    if (!n) { cancel_transfer(e,"the game released the standby during the copy"); return; }   // hook_release cleared it
    if (const int busy=native_in_step(n)) {                          // see native_in_step: add only between the standby's steps
        if (busy<0) { cancel_transfer(e,"the standby's step state is unreadable"); return; }
        if (++t.waits>=600) cancel_transfer(e,"the standby's step stayed in flight for 600 fetches");
        return;
    }
    // After a return (take_back) the standby holds the particles it was told to delete until its next step. The copy starts
    // once it is empty: only an empty fluid hands out ids 0, 1, 2 ... Its reports of those deletions are not the copy's.
    if (e.back.emptying) {
        uint32_t c[4]; if (!native_counts(n,c)) { cancel_transfer(e,"the standby's counters are unreadable"); return; }
        t.ndeleted=0;
        if (c[0] || c[1] || c[3]) { if (++t.waits>=600) cancel_transfer(e,"the standby did not empty in 600 fetches"); return; }
        e.back.emptying=false;
    }
    // The core takes at most 4096 adds between two of its steps: they wait in its list until the next step starts. Under fixed
    // timing a simulate shorter than the step runs no step at all (Last Light's core, simulate(1/144) on a 1/60 s step: the
    // next 4096 came back 0 and the copy was cancelled), so the next chunk goes in only once the waiting list is empty. Only a
    // game whose probe reads the list; every chunk is 4096 ids, so with an add waiting the chunk would come up short anyway.
    { uint32_t c[4]; if (native_counts(n,c) && c[1]) { if (++t.waits>=600) cancel_transfer(e,"the standby's waiting adds stayed for 600 fetches"); return; } }
    std::vector<uint32_t> order;                                     // the ids the next adds must get, in the order they will get them
    if (t.ndeleted) {
        t.lost+=t.ndeleted; order.assign(t.deleted.begin(),t.deleted.begin()+t.ndeleted); std::sort(order.begin(),order.end());
        for (uint32_t id:order) if (id>=t.next) { cancel_transfer(e,"the standby deleted a particle it should not hold yet"); return; }
        t.ndeleted=0;
    }
    const uint32_t refill=(uint32_t)order.size();
    for (uint32_t id=t.next;id<count && order.size()<4096;++id) order.push_back(id);
    if (order.empty()) { finish_transfer(e,true); return; }
    if (order.size()>4096) order.resize(4096);
    std::vector<V3> x(order.size()),v(order.size()); std::vector<float> life(order.size());
    for (size_t i=0;i<order.size();++i) { x[i]=t.x[order[i]]; v[i]=t.v[order[i]]; life[i]=t.life[order[i]]; }
    uint32_t want=(uint32_t)order.size(); t.ncreated=0;
    ParticleData in{}; in.count=&want; in.pos=&x[0].x; in.pos_stride=12; in.vel=&v[0].x; in.vel_stride=12; in.life=life.data(); in.life_stride=4;
    if (g_in_sim) InterlockedIncrement(&g_adds_in_sim);
    const uint32_t got=call<uint32_t>(n,5,&in,false);
    bool same=got==want && t.ncreated==got; for (uint32_t i=0;same && i<got;++i) same=t.created[i]==order[i];
    if (!same) {
        uint32_t at=0; while (at<std::min(got,t.ncreated) && t.created[at]==order[at]) ++at;
        char what[200]; sprintf(what,"the standby took %u of %u, reported %u ids, first different at %u (got id %u, wanted %u)",got,want,t.ncreated,at,
                                at<t.ncreated?t.created[at]:~0u,at<want?order[at]:~0u);
        cancel_transfer(e,what); return;
    }
    if (refill) logf_("%s: fluid %p: the standby deleted %u particles during the copy; added them again under their ids",g_game->log,e.ours,refill);
    if (order.back()>=t.next) t.next=order.back()+1;
    // The last chunk and the finish share a fetch, so the game's adds right after it meet a core that still holds that chunk's
    // adds until its next step: they get what is left of the 4096 (none after a full chunk, 96 after 4000), one frame more of
    // what they got during the copy (nothing), and everything from the next step on (ux_ll_ownfluid_wiring_test handover d).
    if (t.next>=count) finish_transfer(e,true);
}
// The copy cannot go on: ours keeps simulating this fluid (in any mode) until the game releases it, and the standby, which may
// hold some of our ids, is switched off, so it neither steps nor reports anything. Exact is then not exact for this one fluid,
// but the game's tables stay consistent, which reporting the particles deleted would not achieve (see begin_transfer).
// The standby's outputs go back to the Entry's parked buffers (as host_create left them) before the scratch buffers they point
// into are freed with the transfer state below; before, the standby kept writing pointers into freed memory. (Whether a disabled
// core fluid writes at fetch at all is not known; the parked buffers hold one row, as for a standby that never held particles.)
void park_standby(Entry& e) {
    ParticleData quiet{}; quiet.count=&e.standby_count; quiet.pos=&e.standby_row.x; quiet.pos_stride=12;
    IdData created{&e.standby_created,e.standby_ids,4,nullptr},deleted{&e.standby_deleted,e.standby_ids,4,nullptr}; PacketData pk{&e.standby_packet,&e.standby_packets};
    call<void>(e.native,7,&quiet); call<void>(e.native,9,&deleted); call<void>(e.native,11,&created); call<void>(e.native,18,&pk);
}
void cancel_transfer(Entry& e,const char* what) {
    Fluid& f=*e.ours; Entry::Transfer& t=e.transfer; FluidLock fl(f.game_lock());   // f.limit: the game's adds read it
    if (e.native) { call<void>(e.native,56,(uint32_t)FF_ENABLED,false); park_standby(e); }   // none: the game released it (hook_release)
    f.limit=t.saved_limit; e.keep_ours=true;
    logf_("%s: fluid %p: handover cancelled (%s, at id %u of %u); UnhobbleX keeps simulating it until the game releases it",g_game->log,
          e.ours,what,t.next,(uint32_t)t.keep.size());
    t=Entry::Transfer{};
}
void finish_transfer(Entry& e,bool copied) {
    Fluid& f=*e.ours; void* n=e.native; Entry::Transfer& t=e.transfer;
    FluidLock fl(f.game_lock());                                     // a game call on another thread finishes before f.vt switches
    std::vector<uint32_t> drop; std::vector<uint8_t> killed(t.keep.size(),0);
    f.each_held([&](uint32_t id,V3,V3,float,bool k) { if (k && id<killed.size()) killed[id]=1; });
    // Particles the game deleted during the copy go at once; throwaways go 128 per frame afterwards (delete_throwaways): BL2
    // never sees thousands of deletions in one frame from the core, and its deletion buffer may not be meant for it.
    // A game that reads no deletion list (Last Light: rows of position, velocity and id only) has no such buffer, and every
    // throwaway still in the core's rows is a particle it never added, 100 m above the fluid (thousands, for many frames, in the
    // Last Light wiring test): there the throwaways go at once too, before the core's next step writes its first rows.
    const bool rows_only=!f.cfg.deletion.count || !f.cfg.deletion.ids;
    std::vector<uint32_t> later;
    for (uint32_t i=0;i<(uint32_t)t.keep.size();++i) { if (killed[i]) drop.push_back(i); else if (!t.keep[i]) (rows_only?drop:later).push_back(i); }
    if (!drop.empty()) {
        std::vector<uint32_t> flags(drop.size(),FP_DELETE);
        UpdateData u{}; u.count=(uint32_t)drop.size(); u.flags=flags.data(); u.ids=drop.data(); u.flags_stride=u.ids_stride=4;
        call<void>(n,17,&u);
    }
    // Both 2.8.0 cores reject setting the initial, full-capacity limit again.
    if (call<uint32_t>(n,15)!=t.saved_limit) call<void>(n,16,t.saved_limit);
    call<void>(n,7,&f.cfg.write); call<void>(n,9,&f.cfg.deletion); call<void>(n,11,&f.cfg.creation); call<void>(n,18,&f.cfg.packets);
    // Taking the buffers, the core writes 0 into the game's row count at once, and a count of 0 makes BL2 release the fluid. So
    // this frame shows the game our last state once more (the same particles under the same ids, nothing deleted); the core
    // writes its own from its next fetch on. Not after the fallback, whose deletion report must stay.
    if (copied) f.publish();
    if (copied) {
        e.ledger=f.engine_view(); e.throwaway.assign(e.ledger.size(),0);
        for (uint32_t id:later) if (id<e.ledger.size() && !e.ledger[id]) e.throwaway[id]=1;
        std::reverse(later.begin(),later.end()); e.pending_throwaways.swap(later);   // taken from the back: lowest ids first
    }
    f.forward=n; f.vt=g_forward_vt; e.forwarded=true; t.active=false; ++g_handed;
    e.returnable=copied && t.comes_back && e.own_vt!=nullptr; e.back.failed=0;
    e.shown=(uint32_t)(t.keep.size()-drop.size()-e.pending_throwaways.size()); e.shown_tick=0;
    logf_("%s: fluid %p handed to the core's own fluid %p: %u particles under their ids (%s; waited %u fetches for its steps)",g_game->log,e.ours,n,
          (uint32_t)(t.keep.size()-drop.size()-e.pending_throwaways.size()),t.why,t.waits);
    t=Entry::Transfer{};
}
void begin_transfer(Entry& e,const char* why,bool comes_back=false) {   // comes_back: the mode was left, and its return takes the fluid back
    Fluid& f=*e.ours; void* n=e.native; Entry::Transfer& t=e.transfer; FluidLock fl(f.game_lock());
    f.publish();                                                     // what our last step did reaches the game first
    if (!n) {                                                        // the game released the standby itself: nothing to hand to,
        f.retire_all(); f.publish(); f.limit=0; e.forwarded=true; ++g_handed;   // so ours empties and takes no more particles
        logf_("%s: fluid %p emptied and closed (%s; its standby was already released)",g_game->log,e.ours,why); return;
    }
    e.kept_settings=copy_settings(f,n);
    const uint32_t cap=f.cfg.max_particles;
    t.rows.assign(cap,V3{0,0,0}); t.created.assign(cap,0); t.deleted.assign(cap,0); t.packets.assign(std::max(1u,f.cfg.max_packets),Packet{});
    t.active=true; t.why=why; t.comes_back=comes_back; t.saved_limit=f.limit; f.limit=0;   // ours takes no new particles meanwhile
    // Priority mode stays as it is. Switching it off for the copy and on again left the core's priority heap without the copied
    // particles; in-game the standby then deleted and reused the wrong ids (rows and creations the game did not hold, then a crash
    // in BL2's lifetime queue). Whatever priority mode deletes during the copy is added again (transfer_chunk).
    standby_to(n,t); plan_transfer(e);
    logf_("%s: fluid %p: handing %u particles to the core's own fluid over %u frames (%s)",g_game->log,e.ours,f.live_count(),
          ((uint32_t)t.keep.size()+4095)/4096,why);
    transfer_chunk(e);
}
void transfer_frame(Entry& e) {                                     // each fetch while handing over
    e.ours->publish();                                               // the state the game knows, again: no deletions, same rows
    transfer_chunk(e);
}

// Taking a fluid back from the core when its mode is selected again. After a fetch, with no step of the core's fluid in flight
// and no add waiting in it, the rows it wrote are its whole state: position, velocity, lifetime and id of every particle the
// game holds. A game seldom asks for all four (Last Light: no lifetimes), so the return first adds rows of our own for the
// missing ones to the core's write data (begin_return) and waits for the core's next step to fill them (return_frame). Then
// (take_back) ours adopts the rows under their ids, the standby is told to delete them and parks on buffers of ours again, the
// game's settings and buffers are read back from the core, and the game's object gets our method table again. The game's
// buffers are not written: this frame it reads the core's last rows, reports and packets, which are what ours now holds.
// Meanwhile the game goes on calling the core through the forwarding table. Its adds and updates take the fluid's lock there
// (forward_add, forward_update), as take_back does, so none is in the core while the particles change hands; a deletion the
// game asks for meanwhile is remembered (Back::kill) and repeated on ours, since the core may not have carried it out yet.
// Anything unreadable or busy for 600 fetches cancels the return: the fluid stays the core's (three tries per handover).
const uint32_t kUnsetRow=0x7FC0BEEF;                                // a NaN no step writes: the first row of a channel of ours until the core fills it
int seh_row_count(const ParticleData& w,uint32_t& n) { __try { n=*w.count; return 1; } __except(EXCEPTION_EXECUTE_HANDLER) { return 0; } }
int seh_read_rows(const ParticleData& w,uint32_t n,Fluid::Adopted* out) {   // no C++ objects here: a fault is caught
  __try {
    for (uint32_t i=0;i<n;++i) {
        out[i].id=*(const uint32_t*)((const char*)w.id+i*w.id_stride); out[i].x=*(const V3*)((const char*)w.pos+i*w.pos_stride);
        out[i].v=*(const V3*)((const char*)w.vel+i*w.vel_stride); out[i].life=*(const float*)((const char*)w.life+i*w.life_stride);
    }
    return 1;
  } __except(EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
int seh_note_kills(const UpdateData& u,uint8_t* kill,uint32_t cap) {
  __try {
    for (uint32_t i=0;i<u.count;++i) {
        const uint32_t id=*(const uint32_t*)((const char*)u.ids+i*u.ids_stride);
        if (id<cap && (*(const uint32_t*)((const char*)u.flags+i*u.flags_stride)&FP_DELETE)) kill[id]=1;
    }
    return 1;
  } __except(EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
// The core's write data without the rows of ours: what the game itself gave. False if none of ours is in it.
bool strip_rows(const Entry::Back& b,ParticleData& w) {
    bool any=false;
    if (!b.vel.empty() && w.vel==&b.vel[0].x) { w.vel=b.game.vel; w.vel_stride=b.game.vel_stride; any=true; }
    if (!b.life.empty() && w.life==b.life.data()) { w.life=b.game.life; w.life_stride=b.game.life_stride; any=true; }
    if (!b.id.empty() && w.id==b.id.data()) { w.id=b.game.id; w.id_stride=b.game.id_stride; any=true; }
    return any;
}
void end_return(Entry& e) {                                         // the rows of ours are no longer in the core's write data
    Entry::Back& b=e.back; b.active=b.augmented=false; b.waits=0;
    std::vector<V3>().swap(b.vel); std::vector<float>().swap(b.life); std::vector<uint32_t>().swap(b.id); std::vector<uint8_t>().swap(b.kill);
}
void cancel_return(Entry& e,const char* what,bool failed=true) {
    Entry::Back& b=e.back; void* n=e.native;
    if (n && b.augmented) {
        FluidLock fl(e.ours->game_lock()); ParticleData w{}; call<ParticleData*>(n,8,&w);
        if (strip_rows(b,w)) { uint32_t rows=0; const int ok=w.count?seh_row_count(w,rows):0; call<void>(n,7,&w); if (ok) *w.count=rows; }   // (the core zeroes the count)
    }
    if (failed) ++b.failed;
    logf_("%s: fluid %p stays the core's own fluid %p for now (%s)%s",g_game->log,e.ours,n,what,
          failed && b.failed>=3?"; three tries, no more until it is handed over again":"");
    end_return(e);
}
void begin_return(Entry& e) {
    Fluid& f=*e.ours; void* n=e.native; Entry::Back& b=e.back;
    if (!n || !e.own_vt || b.failed>=3) return;
    FluidLock fl(f.game_lock());
    ParticleData w{}; call<ParticleData*>(n,8,&w);
    if (!w.count || !w.pos) { b.failed=3; logf_("%s: fluid %p stays the core's own fluid %p (the game reads no rows from it)",g_game->log,e.ours,n); return; }
    const uint32_t cap=f.cfg.max_particles; uint32_t rows=0; if (!seh_row_count(w,rows)) { b.failed=3; return; }
    b.game=w; b.augmented=false; ParticleData aug=w; V3 unset; memcpy(&unset.x,&kUnsetRow,4); unset.y=unset.z=unset.x;
    if (!aug.vel) { b.vel.assign(cap,unset); aug.vel=&b.vel[0].x; aug.vel_stride=12; b.augmented=true; }
    if (!aug.life) { b.life.assign(cap,unset.x); aug.life=b.life.data(); aug.life_stride=4; b.augmented=true; }
    if (!aug.id) { b.id.assign(cap,kUnsetRow); aug.id=b.id.data(); aug.id_stride=4; b.augmented=true; }
    b.kill.assign(cap,0); b.active=true; b.waits=0;
    if (b.augmented) { call<void>(n,7,&aug); *w.count=rows; }      // the core zeroes the count when it is given buffers: the game's rows stay
    logf_("%s: fluid %p: taking it back from the core's own fluid %p (back in Mode 3)%s",g_game->log,e.ours,n,
          b.augmented?"; the core's next step writes the rows the game does not ask for":"");
}
scene_link::Link* link_for(void* scene,uint16_t group,const GroupsMask& mask);
static_assert(sizeof(scene_link::Mask)==sizeof(GroupsMask),"NxGroupsMask");
const scene_link::Mask& link_mask(const GroupsMask& m) { return *reinterpret_cast<const scene_link::Mask*>(&m); }
void take_back(Entry& e,const ParticleData& w,uint32_t rows) {      // caller holds the fluid's lock
    Fluid& f=*e.ours; void* n=e.native; Entry::Back& b=e.back; const uint32_t cap=f.cfg.max_particles;
    std::vector<Fluid::Adopted> a(std::max(1u,rows));
    if (rows && !seh_read_rows(w,rows,a.data())) { cancel_return(e,"reading the core's rows faulted"); return; }
    std::vector<uint32_t> ids(rows); for (uint32_t i=0;i<rows;++i) ids[i]=a[i].id;   // every row the core holds, for its deletion below
    read_settings(f,n,e.kept_settings);
    if (!e.link) {                                                   // its collision world was given back while the core had the fluid
        e.link=link_for(e.scene,f.cfg.group,f.cfg.groups); e.link_group=f.cfg.group; if (!e.link) { cancel_return(e,"the scene could not be read"); return; }
    }
    f.world=&e.link->world;
    // Rows the game does not hold are not taken: the copy's throwaways that are still in the core (BL2: they leave 128 a frame;
    // the return does not wait for them, the standby is emptied below anyway and the game is never told of them).
    std::vector<uint8_t> skip(cap,0); for (uint32_t id:e.pending_throwaways) if (id<cap) skip[id]=1;
    for (uint32_t id=0;id<cap && id<(uint32_t)e.throwaway.size();++id) if (e.throwaway[id]) skip[id]=1;
    uint32_t taken=0; for (uint32_t i=0;i<rows;++i) if (a[i].id<cap && !skip[a[i].id]) a[taken++]=a[i];
    ParticleData game=w; strip_rows(b,game); f.cfg.write=game;
    call<IdData*>(n,10,&f.cfg.deletion); call<IdData*>(n,12,&f.cfg.creation); call<PacketData*>(n,19,&f.cfg.packets);
    f.limit=std::min(call<uint32_t>(n,15),cap);
    // The standby: every particle it holds is to be deleted, and it writes into buffers of ours again.
    b.rows.assign(cap,V3{0,0,0}); b.created.assign(cap,0); b.deleted.assign(cap,0); b.packets.assign(std::max(1u,f.cfg.max_packets),Packet{});
    ParticleData quiet{}; quiet.count=&b.nrows; quiet.pos=&b.rows[0].x; quiet.pos_stride=12;
    IdData created{&b.ncreated,b.created.data(),4,nullptr},deleted{&b.ndeleted,b.deleted.data(),4,nullptr}; PacketData pk{b.packets.data(),&b.npackets};
    uint32_t reports[2]={0,0};                                       // the core's last reports to the game stay as they are
    if (f.cfg.deletion.count) reports[0]=*f.cfg.deletion.count; if (f.cfg.creation.count) reports[1]=*f.cfg.creation.count;
    call<void>(n,7,&quiet); call<void>(n,9,&deleted); call<void>(n,11,&created); call<void>(n,18,&pk);
    *game.count=rows; if (f.cfg.deletion.count) *f.cfg.deletion.count=reports[0]; if (f.cfg.creation.count) *f.cfg.creation.count=reports[1];
    if (rows) {
        std::vector<uint32_t> flags(rows,FP_DELETE);
        UpdateData u{}; u.count=rows; u.flags=flags.data(); u.ids=ids.data(); u.flags_stride=u.ids_stride=4;
        call<void>(n,17,&u);
    }
    const uint32_t held=f.adopt(a.data(),taken);
    std::vector<uint32_t> kills; for (uint32_t id=0;id<(uint32_t)b.kill.size();++id) if (b.kill[id]) kills.push_back(id);
    if (!kills.empty()) {                                            // what the game deleted meanwhile leaves at our next step
        std::vector<uint32_t> flags(kills.size(),FP_DELETE);
        UpdateData u{}; u.count=(uint32_t)kills.size(); u.flags=flags.data(); u.ids=kills.data(); u.flags_stride=u.ids_stride=4;
        auto seen=f.on_game_call; f.on_game_call=nullptr; f.update(u); f.on_game_call=seen;   // not a call of the game's: the thread diagnostics do not count it
    }
    if (held!=rows) {                                                // rows not taken: the game is shown ours at once (no packets this frame)
        f.publish(); if (f.cfg.deletion.count) *f.cfg.deletion.count=reports[0]; if (f.cfg.creation.count) *f.cfg.creation.count=reports[1];
    }
    f.forward=nullptr; f.vt=e.own_vt; e.forwarded=false; e.returnable=false; ++g_returned; e.shown=held;
    std::vector<uint8_t>().swap(e.ledger); std::vector<uint8_t>().swap(e.throwaway); std::vector<uint8_t>().swap(e.post_seen); e.pending_throwaways.clear();
    e.post_done=false; e.post_clean=e.post_provisional=0;
    logf_("%s: fluid %p taken back from the core's own fluid %p: %u particles under their ids (back in Mode 3; waited %u fetches%s%s)",g_game->log,
          e.ours,n,held,b.waits,held!=rows?"; rows the game did not hold left out":"",kills.empty()?"":"; deletions the game asked for meanwhile repeated");
    end_return(e); b.emptying=rows!=0;
}
void return_frame(Entry& e) {                                       // each fetch while taking back
    Fluid& f=*e.ours; void* n=e.native; Entry::Back& b=e.back;
    if (!n) { end_return(e); e.returnable=false; return; }           // the game released the standby itself
    if (g_off || !g_game->requested()) { cancel_return(e,"the mode was left again",false); return; }
    uint32_t c[4]; const int busy=native_in_step(n);
    if (busy<0 || !native_counts(n,c)) { cancel_return(e,"the core's fluid cannot be read"); return; }
    if (busy || c[1]) { if (++b.waits>=600) cancel_return(e,"its step or its waiting adds stayed for 600 fetches"); return; }
    FluidLock fl(f.game_lock());
    ParticleData w{}; call<ParticleData*>(n,8,&w);
    const bool moved=!w.count || !w.pos || !w.vel || !w.life || !w.id || (!b.vel.empty() && w.vel!=&b.vel[0].x) ||
                     (!b.life.empty() && w.life!=b.life.data()) || (!b.id.empty() && w.id!=b.id.data());
    if (moved) { cancel_return(e,"the game moved its buffers meanwhile: starting over",false); return; }
    uint32_t rows=0; if (!seh_row_count(w,rows) || rows>f.cfg.max_particles) { cancel_return(e,"the core's row count cannot be read or is above capacity"); return; }
    const bool filled=(b.vel.empty() || memcmp(&b.vel[0].x,&kUnsetRow,4)) && (b.life.empty() || memcmp(&b.life[0],&kUnsetRow,4)) &&
                      (b.id.empty() || b.id[0]!=kUnsetRow);
    if (rows?!filled:c[0]!=0) { if (++b.waits>=600) cancel_return(e,"the core wrote no rows for 600 fetches"); return; }
    take_back(e,w,rows);
}

bool seh_step(Fluid* f,float dt) { __try { f->step(dt); f->publish(); return true; } __except(EXCEPTION_EXECUTE_HANDLER) { return false; } }
int seh_update(scene_link::Link* l,float seconds) { __try { return (int)l->update(seconds); } __except(EXCEPTION_EXECUTE_HANDLER) { return -1; } }
int seh_resync(scene_link::Link* l) { __try { return (int)l->resync(); } __except(EXCEPTION_EXECUTE_HANDLER) { return -1; } }
bool seh_rebuild(scene_link::Link* l) { __try { l->rebuild(); return true; } __except(EXCEPTION_EXECUTE_HANDLER) { return false; } }

// Where the time goes, logged every 5 s while a fluid is ours; steps run on workers, fetchResults waits and publishes.
struct Timing {
    unsigned split_steps=0; double job_ms=0;
    LARGE_INTEGER start{}; unsigned fetches=0,dynamic_rereads=0,static_rereads=0,fluids=0,peak=0,peak_all=0,landed_particles=0; uint64_t particles=0;
    double core_ms=0,core_max=0,scene_ms=0,scene_max=0,step_ms=0,step_max=0,wait_ms=0,wait_max=0; Fluid::Times phases{};
    double visual_hook_ms=0;
    double sim_ms=0,after_ms=0,publish_ms=0;                        // our code on the game's thread: in simulate, after fetchResults, publishing
    // The game's thread around each flight: one simulate call to the next (cycle), inside the simulate call, from its return to
    // the fetch that lands the flight (gap: the game's own work meanwhile), and inside that fetch call.
    unsigned launches=0,landings=0,cycles=0,late=0,polls=0,status[4]={},status_n[4]={}; double dt_sum=0,cycle_ms=0,in_sim_ms=0,gap_ms=0,gap_max=0,land_ms=0;
    // GameAdapter::core_clock: the scene's maxTimestep as read at each simulate, and how often and by how much a simulate's time was cut to maxIter steps
    unsigned clock_reads=0,clock_cuts=0,clock_iter=0; float clock_min=0,clock_max=0; double clock_sum=0,clock_lost=0;
    uint64_t sleeping=0,active=0,sph=0; double visual_hz=0; unsigned visual_fluids=0;
};
Timing g_time; double g_ms_per_tick=0;
struct Timeline { LARGE_INTEGER sim_begin{},sim_end{}; bool open=false; } g_line;   // see Timing: the last launch
double ms_between(const LARGE_INTEGER& a,const LARGE_INTEGER& b) { return (b.QuadPart-a.QuadPart)*g_ms_per_tick; }
double ms_since(const LARGE_INTEGER& t0) { LARGE_INTEGER t; QueryPerformanceCounter(&t); return (t.QuadPart-t0.QuadPart)*g_ms_per_tick; }
void report_timing() {
    Timing& t=g_time; if (!t.start.QuadPart) { QueryPerformanceCounter(&t.start); return; }
    const double window=ms_since(t.start); if (window<5000 || !t.fetches) return;
    // A step is one flight: every fluid of the scene, from one simulate to the fetch that lands it. A game may fetch more than
    // once per simulate (Borderlands 2: twice, the rigid bodies and then everything), so "per step" is not "per fetch".
    const double steps=std::max(1u,t.landings);
    logf_("%s: %.1f s: %u fetches, %u steps | core fetch avg %.2f max %.1f ms | scene read avg %.2f max %.1f ms per fetch (%u dynamic, %u static re-reads) | "
          "our steps avg %.2f ms per step, max %.1f for one fluid (density %.2f, forces %.2f, collision %.2f, packets %.2f), the fetch waited for them avg %.2f max %.1f ms, "
          "%.1f fluids, %.0f particles avg per step, most %u in one fluid and %u in all | on the game's thread per step: %.3f ms in simulate, %.3f after the fetches (publishing %.3f), %.3f in addParticles | "
          "pool %u threads | so far from a thread other than the last fetch's: %ld addParticles, %ld updateParticles; %ld during the host's fetch work",g_game->log,
          window/1000,t.fetches,t.landings,t.core_ms/t.fetches,t.core_max,t.scene_ms/t.fetches,t.scene_max,t.dynamic_rereads,t.static_rereads,t.step_ms/steps,t.step_max,
          t.phases.density/steps,t.phases.forces/steps,t.phases.collide/steps,t.phases.sort/steps,t.wait_ms/steps,t.wait_max,
          t.fluids/steps,t.particles/steps,t.peak,t.peak_all,t.sim_ms/steps,t.after_ms/steps,t.publish_ms/steps,t.phases.add/steps,
          g_pool?g_pool->threads():0u,g_cross_adds,g_cross_updates,g_calls_during_fetch);
    if (t.landings) logf_("%s: scheduling: %u of %u steps split, fluid times summed %.3f ms per step, elapsed %.3f ms",
                          g_game->log,t.split_steps,t.landings,t.job_ms/steps,t.step_ms/steps);
    if (t.launches && t.landings && t.cycles)
        logf_("%s: the game's thread per step: %u launches, %u landings, dt %.3f ms, simulate to simulate %.3f ms: in simulate %.3f, then the game %.3f (max %.1f), the landing fetch %.3f (%u waited); "
              "fetch statuses %x:%u %x:%u %x:%u %x:%u, %u unfinished fetches",g_game->log,t.launches,t.landings,t.dt_sum/t.launches,t.cycle_ms/t.cycles,t.in_sim_ms/t.launches,
              t.gap_ms/t.landings,t.gap_max,t.land_ms/t.landings,t.late,t.status[0],t.status_n[0],t.status[1],t.status_n[1],t.status[2],t.status_n[2],t.status[3],t.status_n[3],t.polls);
    if (t.clock_reads) logf_("%s: the core's clock: maxTimestep %.2f to %.2f ms (avg %.2f) at %u simulates, maxIter %u; %u simulates gave more time than that and were cut, %.1f ms dropped in all",
                             g_game->log,t.clock_min*1000,t.clock_max*1000,t.clock_sum*1000/t.clock_reads,t.clock_reads,t.clock_iter,t.clock_cuts,t.clock_lost*1000);
    if (g_game->after_visual_tick || g_game->step_fields) logf_("%s: visual tick callback on scene thread: %.3f ms per step",g_game->log,t.visual_hook_ms/steps);
    if (t.visual_fluids) logf_("%s: visual quality: %.0f sleeping, %.0f active, %.0f detailed SPH particles avg per step, %.1f Hz avg, %.2f ms of setup per step",g_game->log,
                               t.sleeping/steps,t.active/steps,t.sph/steps,t.visual_hz/t.visual_fluids,t.phases.setup/steps);
    for (const auto& e:g_entries) if (!e->forwarded && (e->ours->cfg.method&SPH)) {
        const Fluid& f=*e->ours; const Fluid::Admissions& a=f.admissions;
        logf_("%s: births %p: max %u, current limit %u, render ceiling %u, reserve %u, live %u | requested %I64u, accepted %I64u, zero calls %I64u, recycled %I64u",g_game->log,
              e->ours,f.cfg.max_particles,f.limit,std::min(f.cfg.max_particles,f.render_ceiling()),f.cfg.reserve,f.live_count(),a.requested,a.accepted,a.zero_calls,a.recycled);
    }
    t=Timing{}; QueryPerformanceCounter(&t.start);
}

void switch_off(const char* why) {
    if (!g_off) logf_("%s: preview switched off (%s); fluids already ours go back to the core",g_game->log,why);
    g_off=true;
}

// Replay snapshot for minisim (ux_fluid_test replay): the collision world of the scene and every fluid of ours in it, particles
// included. unhobblex_ownfluid_replay.bin in the temp folder, written once per session; level geometry and particles only.
bool g_dumped=false,g_snapshot=false;                              // development only: the game's snapshot switch set to 1 writes it; players get no file
void dump(void* scene) {
    char path[MAX_PATH]; DWORD n=GetTempPathA(MAX_PATH,path); if (!n || n>MAX_PATH-40) return;
    strcat(path,"unhobblex_ownfluid_replay.bin");
    FILE* f=fopen(path,"wb"); if (!f) { logf_("%s: cannot write the replay snapshot %s",g_game->log,path); return; }
    auto put=[&](const void* p,size_t bytes) { fwrite(p,1,bytes,f); };
    auto u32=[&](uint32_t v) { put(&v,4); };
    put("UXR2",4);                                              // Config now includes Mode 3 visual quality settings
    const SceneState& st=g_scenes.at(scene); u32((uint32_t)st.links.size());
    for (auto& l:st.links) {
        const World& w=l->world; u32(l->group());
        u32((uint32_t)w.verts.size()); put(w.verts.data(),w.verts.size()*sizeof(V3));
        u32((uint32_t)w.tris.size()); put(w.tris.data(),w.tris.size()*4);
        u32((uint32_t)w.shapes.size()); put(w.shapes.data(),w.shapes.size()*sizeof(Shape));
    }
    uint32_t fluids=0; for (auto& e:g_entries) fluids+=e->scene==scene && !e->forwarded; u32(fluids);
    for (auto& e:g_entries) if (e->scene==scene && !e->forwarded) {
        u32(e->link->group()); put(&e->ours->cfg,kSnapshotConfigBytes); u32(e->ours->limit); u32(e->ours->live_count());
        e->ours->each_particle([&](V3 x,V3 v,float life) { put(&x,12); put(&v,12); put(&life,4); });
    }
    const long size=ftell(f); fclose(f);
    logf_("%s: replay snapshot written to %s (%.1f MB, %u fluids)",g_game->log,path,size/1048576.0,fluids);
}

// The steps run between simulate and fetchResults on a thread of their own (plus the shared pool), like the core's own fluid
// simulation, so they overlap the game's frame. fetchResults waits for them, then publishes or hands over (Job: above).
bool seh_sync_world(World* w) { __try { w->sync(); return true; } __except(EXCEPTION_EXECUTE_HANDLER) { return false; } }
bool seh_step_only(Fluid* f,float dt,WorkerGroup* group) {
    __try { if (group) f->step_prepared(dt,*group); else f->step(dt); return true; }
    __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
class Stepper {
public:
    Stepper() : thread_([this] { loop(); }) { thread_.detach(); }   // lives as long as the process
    void launch(float dt) { { std::lock_guard<std::mutex> l(m_); dt_=dt; pending_=true; } cv_.notify_one(); }
    void join() { std::unique_lock<std::mutex> l(m_); done_.wait(l,[this] { return !pending_; }); }
    std::vector<Job> jobs;                                         // written before launch, read after join (game thread)
    double elapsed=0; unsigned second=0;
private:
    FluidSchedule schedule_;
    float dt_=0;
    void loop() {
        for (;;) {
            { std::unique_lock<std::mutex> l(m_); cv_.wait(l,[this] { return pending_; }); }
            LARGE_INTEGER t0; QueryPerformanceCounter(&t0);
            second=schedule_.run(*g_pool,jobs,dt_,g_adaptive,seh_sync_world,seh_step_only);
            elapsed=ms_since(t0);
            { std::lock_guard<std::mutex> l(m_); pending_=false; } done_.notify_all();
        }
    }
    std::mutex m_; std::condition_variable cv_,done_; bool pending_=false; std::thread thread_;
};
Stepper* g_stepper=nullptr; void* g_flight_scene=nullptr;          // the scene whose steps are in flight, if any

void land(Timing& t) {                                             // caller holds the lock: wait for the flight, close its queues
    LARGE_INTEGER t0; QueryPerformanceCounter(&t0); g_stepper->join(); const double waited=ms_since(t0);
    t.wait_ms+=waited; t.wait_max=std::max(t.wait_max,waited); t.late+=waited>0.05;
    ++t.landings; t.step_ms+=g_stepper->elapsed; t.split_steps+=g_stepper->second!=0;
    static bool logged_split=false;
    if (g_stepper->second && !logged_split) {
        logged_split=true;
        logf_("%s: first adaptive split: %u+%u threads for %u fluids",g_game->log,
              g_pool->threads()-g_stepper->second,g_stepper->second,(unsigned)g_stepper->jobs.size());
    }
    for (Job& j:g_stepper->jobs) if (j.e) {
        t.job_ms+=j.ms; t.step_max=std::max(t.step_max,j.ms);
        j.e->ours->end_flight();
    }
    g_flight_scene=nullptr;
}
void drop_job(Entry* e) {                                          // after land: the entry is going away
    for (Job& j:g_stepper->jobs) if (j.e==e) { j.e=nullptr; j.fluid=nullptr; }
    for (auto& s:g_scenes) for (Job& j:s.second.landed) if (j.e==e) { j.e=nullptr; j.fluid=nullptr; }
}

void log_core_counts(Entry& e,const char* when) {
    if (e.diag_frames>=90 || !e.native) return; ++e.diag_frames;
    uint32_t c[4]; if (!native_counts(e.native,c)) { logf_("%s: diag %p (%s): counters unreadable",g_game->log,e.native,when); return; }
    if (e.diag_frames<=3 || e.diag_frames%30==0)                   // low-level differs from the map while a step is in flight
        logf_("%s: core fluid %p (%s, frame %u): count %u, waiting adds %u, id map %u, low-level %u, step in flight %d; "
              "adds between simulate and fetch so far %ld",g_game->log,e.native,when,e.diag_frames,c[0],c[1],c[2],c[3],native_in_step(e.native),g_adds_in_sim);
}
void post_note(Entry& e,uint32_t& counter,uint32_t kind,uint32_t id) { if (!counter++ && !e.post_first_kind) { e.post_first_kind=kind; e.post_first_id=id; } }
// The game's view after a handover: called from the forward vtable's addParticles and after each fetch of a handed-over fluid.
// The game may move its buffers after the handover (its setters then go straight to the core's fluid), so the audit asks the
// core's fluid where they are now instead of trusting what ours recorded.
void post_created(Entry& e,uint32_t from,uint32_t count) {
    if (e.ledger.empty() || !e.native) return;
    IdData c; call<IdData*>(e.native,12,&c); if (!c.ids) return;
    for (uint32_t i=from;i<from+count;++i) {
        const uint32_t id=*(const uint32_t*)((const char*)c.ids+i*c.stride); if (id>=e.ledger.size()) continue;
        if (e.ledger[id]) post_note(e,e.post_created_held,1,id); e.ledger[id]=1; e.throwaway[id]=0;
    }
}
// The reads, separately so a fault is caught (no C++ objects here). Counts above the fluid's capacity are reported, not walked.
// seen (a game without a deletion list): marks the ids of the rows.
int post_reads(Entry& e,const IdData& d,const ParticleData& w,uint32_t cap,uint8_t* seen) {
  __try {
    const uint32_t deletions=d.count && *d.count!=~0u?*d.count:0;   // BL2 writes 0xFFFFFFFF there for "none"
    if (deletions>cap) return 1;
    if (w.count && *w.count>cap) return 2;
    if (d.ids) for (uint32_t i=0;i<deletions;++i) {
        const uint32_t id=*(const uint32_t*)((const char*)d.ids+i*d.stride); if (id>=e.ledger.size()) continue;
        if (e.ledger[id]) e.ledger[id]=0; else if (e.throwaway[id]) { e.throwaway[id]=0; ++e.post_throwaways; } else post_note(e,e.post_deleted_unknown,2,id);
    }
    if (w.count && w.id) for (uint32_t i=0;i<*w.count;++i) {
        const uint32_t id=*(const uint32_t*)((const char*)w.id+i*w.id_stride);
        if (id>=e.ledger.size() || (!e.ledger[id] && !e.throwaway[id])) {
            // An add made between simulate and fetch shows rows at once under ids that do not stay; the particles come out of a
            // later fetch under other ids (measured on 2.8.3.43). That many new rows are the game's own adds, not a violation.
            if (seen && id<e.ledger.size() && e.post_provisional) { --e.post_provisional; e.ledger[id]=1; }
            else post_note(e,e.post_row_unknown,3,id);
        }
        if (seen && id<cap) seen[id]=1;
    }
    return 0;
  } __except(EXCEPTION_EXECUTE_HANDLER) { return 3; }
}
void delete_throwaways(Entry& e) {
    if (e.pending_throwaways.empty() || !e.native) return;
    const size_t n=std::min<size_t>(128,e.pending_throwaways.size());
    std::vector<uint32_t> ids(e.pending_throwaways.end()-n,e.pending_throwaways.end()),flags(n,FP_DELETE);
    e.pending_throwaways.resize(e.pending_throwaways.size()-n);
    UpdateData u{}; u.count=(uint32_t)n; u.flags=flags.data(); u.ids=ids.data(); u.flags_stride=u.ids_stride=4;
    call<void>(e.native,17,&u);
}
// A game without a deletion list (Last Light) tells the core of its deletions through updateParticles, which after the handover
// go straight to the core's fluid, and particles also leave by lifetime and drains: nothing reports those ids. For such a game
// the rows after a fetch are the whole live set, so once the rows are checked, every id held in the ledger but not in the rows
// is no longer held. (Before, it stayed held, and when the core gave it out again - lowest free id first - the audit reported
// "created while held".) The adds between two fetches are recorded by forward_add as before. Borderlands 2 has a deletion list.
void post_fetch(Entry& e) {
    if (e.ledger.empty() || !e.native) return;
    IdData d; call<IdData*>(e.native,10,&d); ParticleData w; call<ParticleData*>(e.native,8,&w);
    const uint32_t cap=(uint32_t)e.ledger.size();
    const bool rows_only=(!e.ours->cfg.deletion.count || !e.ours->cfg.deletion.ids) && w.count && w.id;   // as finish_transfer
    if (rows_only) e.post_seen.assign(cap,0);
    if (const int bad=post_reads(e,d,w,cap,rows_only?e.post_seen.data():nullptr)) {
        static const char* why[]={"","deletion count above capacity","row count above capacity","read fault"};
        logf_("%s: AUDIT STOPPED for fluid %p (%s): deletions %u at %p stride %u, rows %u at %p stride %u, capacity %u; "
              "game buffers when handed over: deletions at %p, rows at %p",g_game->log,e.ours,why[bad],d.count?*d.count:0,d.ids,d.stride,
              w.count?*w.count:0,w.id,w.id_stride,cap,e.ours->cfg.deletion.ids,e.ours->cfg.write.id);
        e.ledger.clear(); return;
    }
    const uint32_t total=e.post_created_held+e.post_deleted_unknown+e.post_row_unknown;
    if (total!=e.post_logged) {
      if (++e.post_violation_logs<=20 || e.post_violation_logs%1000==0) {   // a diagnostic must not flood the log: the first 20, then every 1000th
        static const char* kinds[]={"","the core created an id the game still held","the core deleted an id the game did not hold",
                                    "the core published a row the game did not hold"};
        logf_("%s: CONTRACT VIOLATION after handover, fluid %p: %u created while held, %u unknown deletions, %u unknown rows "
              "(%u throwaway deletions as expected); first: %s (id %u)",g_game->log,e.ours,e.post_created_held,e.post_deleted_unknown,e.post_row_unknown,
              e.post_throwaways,kinds[e.post_first_kind<4?e.post_first_kind:0],e.post_first_id);
      }
        e.post_logged=total; e.post_clean=0;
    }
    if (rows_only) for (uint32_t id=0;id<cap;++id) if (!e.post_seen[id]) { e.ledger[id]=0; e.throwaway[id]=0; }
    if (++e.post_clean>=kPostAuditFrames) {                         // a diagnostic: enough clean fetches, its tables go
        logf_("%s: audit of fluid %p after the handover finished: %u fetches without a new violation (%u created while held, %u unknown deletions, "
              "%u unknown rows in all)",g_game->log,e.ours,e.post_clean,e.post_created_held,e.post_deleted_unknown,e.post_row_unknown);
        e.post_done=true; std::vector<uint8_t>().swap(e.ledger); std::vector<uint8_t>().swap(e.throwaway); std::vector<uint8_t>().swap(e.post_seen);
    }
}
// A game without a creation-id list (Last Light) learns its new ids from the rows: the core appends an add's particles to the
// rows at once, from the row count the game holds (measured on 2.8.3.43 and 2.8.4.6). So does the audit.
int read_row_ids(const ParticleData& w,uint32_t from,uint32_t count,std::vector<uint32_t>& ids) {
  __try { for (uint32_t i=from;i<from+count;++i) ids.push_back(*(const uint32_t*)((const char*)w.id+i*w.id_stride)); return 1; } __except(EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
void post_created_rows(Entry& e,const ParticleData& w,uint32_t from,uint32_t count) {
    if (e.ledger.empty() || !w.id || !count) return;
    std::vector<uint32_t> ids; ids.reserve(count); if (!read_row_ids(w,from,count,ids)) return;
    for (uint32_t id:ids) { if (id>=e.ledger.size()) continue; if (e.ledger[id]) post_note(e,e.post_created_held,1,id); e.ledger[id]=1; e.throwaway[id]=0; }
}
// Both take the fluid's lock for the call into the core, as take_back does: no add or update is inside the core while the fluid
// returns to us, and one that waited for the lock meanwhile finds our own method table on the object and goes there.
uint32_t __fastcall forward_add(Fluid* f,void*,const ParticleData& in,bool append) {   // slot 5 of the forward vtable
    IdData c{}; ParticleData w{}; uint32_t before=0,row0=0,added=0; bool mid=false;
    {
        FluidLock fl(f->game_lock());
        if (f->vt!=g_forward_vt) return call<uint32_t>((void*)f,5,&in,append);
        call<IdData*>(f->forward,12,&c); before=append && c.count?*c.count:0;
        if (!c.ids) call<ParticleData*>(f->forward,8,&w);            // no creation list: the rows tell
        row0=!c.ids && w.count?*w.count:0;
        mid=g_in_sim!=0; if (mid) InterlockedIncrement(&g_adds_in_sim);
        added=call<uint32_t>(f->forward,5,&in,append);
        // During a return: an id the core hands out was free, so a deletion of it the game asked for earlier is done.
        Entry* e=(Entry*)f->host_data;
        if (e && e->back.active && added && (c.ids || !mid)) {
            std::vector<uint32_t> ids; ids.reserve(added);
            if (c.ids) { ParticleData cr{}; cr.id=c.ids; cr.id_stride=c.stride; read_row_ids(cr,before,added,ids); } else if (w.id) read_row_ids(w,row0,added,ids);
            for (uint32_t id:ids) if (id<e->back.kill.size()) e->back.kill[id]=0;
        }
    }
    Lock lock;
    if (Entry* e=find(f)) {
        if (c.ids) post_created(*e,before,added);
        else if (mid) { if (!e->ledger.empty()) e->post_provisional+=added; }   // ids not final yet: post_reads takes that many new rows as the game's
        else post_created_rows(*e,w,row0,added);
    }
    return added;
}
void __fastcall forward_update(Fluid* f,void*,const UpdateData& u) {   // slot 17 of the forward vtable
    FluidLock fl(f->game_lock());
    if (f->vt!=g_forward_vt) { call<void>((void*)f,17,&u); return; }
    Entry* e=(Entry*)f->host_data;
    if (e && e->back.active && u.count && u.flags && u.ids) seh_note_kills(u,e->back.kill.data(),(uint32_t)e->back.kill.size());
    call<void>(f->forward,17,&u);
}

void report_audit(Entry& e) {
    const Fluid::Audit& a=e.ours->audit; const uint32_t total=a.created_twice+a.deleted_unknown+a.row_unknown+a.rows_over+a.packet_id_over;
    if (total==e.audit_logged) return;
    static const char* kinds[]={"","an id created while the game still held it","a deletion of an id the game did not hold",
                                "a row the game did not hold","more rows than capacity","a packet id past the limit"};
    logf_("%s: CONTRACT VIOLATION in fluid %p: %u created twice, %u unknown deletions, %u unknown rows, %u over capacity, "
          "%u packet ids over; first: %s (id %u)",g_game->log,e.ours,a.created_twice,a.deleted_unknown,a.row_unknown,a.rows_over,a.packet_id_over,
          kinds[a.first_kind<6?a.first_kind:0],a.first_id);
    e.audit_logged=total;
}

// Who simulates the game's fluids, for the control panel (ParCtl.ownfx_*, par_ctl.h): the fluids of ours, those handed to the
// core that return with the mode, and the core's own. Of the last kind the host knows the fluids handed over for good and those
// the core made for the game while the host was armed (g_foreign, host_core_made): created outside the mode, or of a kind the
// game's adapter leaves to the core. A core fluid's particle count is asked from the core at the fetch of that fluid's own
// scene only (nothing of that scene is in flight then), at most five times a second; ours is what its last landed step held.
struct Foreign { void* scene; void* fluid; bool takes; uint32_t shown; ULONGLONG tick; };
std::vector<Foreign> g_foreign;
double g_who_thread_ms=0,g_who_work_ms=0;                         // running totals for the overlay (ParCtl.ownfx_thread_us / ownfx_work_us)
// One bar of the overlay's step chart measures a landed flight once, including any overlap. Caller holds the lock.
void push_own_step(double ms) {
    ParCtl& c=*g_ctl; ParOwnStep& s=c.ownfx_steps[c.ownfx_steps_total%PARCTL_OWNFX_STEPS];
    s.ms=(float)ms; s.at=c.hist_total; ++c.ownfx_steps_total;
}
bool host_wanted();
void publish_who(void* fetched=nullptr) {                          // caller holds the lock (host_install: nothing else runs yet)
    if (!g_ctl) return;
    const ULONGLONG now=GetTickCount64();
    auto ask=[&](void* scene,void* native,uint32_t& shown,ULONGLONG& tick) {
        if (scene!=fetched || !native || (tick && now-tick<200)) return;
        tick=now; uint32_t c[4]; if (native_counts(native,c)) shown=c[0];
    };
    unsigned ours=0,ours_p=0,handed=0,handed_p=0,outside=0,outside_p=0,always=0,moving=0;
    for (auto& e:g_entries) {
        if (e->release_pending) continue;
        if (!e->forwarded) { ++ours; ours_p+=e->shown; moving+=e->transfer.active; continue; }
        if (!e->native) continue;                                   // emptied and closed: the game released its standby
        ask(e->scene,e->native,e->shown,e->shown_tick);
        if (e->returnable || e->back.active) { ++handed; handed_p+=e->shown; moving+=e->back.active; } else { ++outside; outside_p+=e->shown; }
    }
    for (Foreign& f:g_foreign) {
        if (!f.takes) { ++always; continue; }
        ask(f.scene,f.fluid,f.shown,f.tick); ++outside; outside_p+=f.shown;
    }
    ParCtl& c=*g_ctl;
    c.ownfx_ours=ours; c.ownfx_ours_particles=ours_p; c.ownfx_handed=handed; c.ownfx_handed_particles=handed_p;
    c.ownfx_outside=outside; c.ownfx_outside_particles=outside_p; c.ownfx_always=always; c.ownfx_moving=moving;
    c.ownfx_thread_us=(unsigned)(unsigned long long)(g_who_thread_ms*1000.0); c.ownfx_work_us=(unsigned)(unsigned long long)(g_who_work_ms*1000.0);
    c.ownfx_state=PC_OWNFX_ARMED|(g_off?PC_OWNFX_STOPPED:0u)|(host_wanted()?PC_OWNFX_WANTED:0u)|(!g_off && g_game->requested()?PC_OWNFX_ACTIVE:0u);
    c.ownfx_schema=1;
}
void drop_foreign(void* fluid) { for (size_t i=g_foreign.size();i-->0;) if (g_foreign[i].fluid==fluid) g_foreign.erase(g_foreign.begin()+i); }

void forget(Entry* e,bool keep_entry=false);
void after_fetch(void* scene,double core_ms,unsigned status,LARGE_INTEGER fetch_begin) {
    LARGE_INTEGER a0; QueryPerformanceCounter(&a0);
    Lock lock;
    struct Who {                                                    // on every way out, before the lock goes
        void* scene; LARGE_INTEGER t0; double step_ms; bool stepped;
        ~Who() { if (stepped) push_own_step(step_ms); g_who_thread_ms+=ms_since(t0); publish_who(scene); }
    } who{scene,a0,0.0,false};
    bool first=false;                                              // the first fetch since the simulate: a game may fetch twice (Borderlands 2)
    for (size_t i=0;i<g_simulating.size();++i) if (g_simulating[i]==scene) { g_simulating.erase(g_simulating.begin()+i); first=true; break; }
    auto it=g_scenes.find(scene); if (it==g_scenes.end()) return;
    struct AfterMark { AfterMark() { InterlockedExchange(&g_after_tid,(LONG)GetCurrentThreadId()); } ~AfterMark() { InterlockedExchange(&g_after_tid,0); } } mark;
    Timing& t=g_time; const bool flew=g_flight_scene==scene;
    if (flew) { const double gap=ms_between(g_line.sim_end,fetch_begin); t.gap_ms+=gap; t.gap_max=std::max(t.gap_max,gap); land(t); } t.landed_particles=0;
    // The fluids the game released since this scene's simulate (Entry::release_pending): the core accepts it now, after the fetch.
    for (size_t i=g_entries.size();i-->0;) {
        Entry* e=g_entries[i].get(); if (e->scene!=scene || !e->release_pending) continue;
        void* native=e->native; forget(e); if (native) real_release(scene,nullptr,native);
    }
    // Landed early by another scene's simulate (SceneState::landed): published now as if this fetch had landed them.
    std::vector<Job> landed; if (!flew) landed.swap(it->second.landed); else it->second.landed.clear();
    const std::vector<Job>* jobs=flew?&g_stepper->jobs:landed.empty()?nullptr:&landed;
    bool own=false; std::vector<Fluid*> stepped_fluids;
    for (size_t i=0;i<g_entries.size();++i) {                     // (finishing a transfer does not add or remove entries)
        Entry* e=g_entries[i].get(); if (e->scene!=scene || e->release_pending) continue;
        if (e->forwarded) {
            log_core_counts(*e,"forwarded"); post_fetch(*e); delete_throwaways(*e);
            if (!e->back.active && e->returnable && !g_off && g_game->requested()) begin_return(*e);   // the mode is back
            if (e->back.active) return_frame(*e);
            if (!e->forwarded) own=true;                             // ours again: stepped from the next simulate on
            continue;
        }
        if (e->transfer.active) { log_core_counts(*e,"copying"); transfer_frame(*e); continue; }
        const Job* job=nullptr; if (jobs) for (const Job& j:*jobs) if (j.e==e) job=&j;
        if (job && !job->ok) { switch_off("a fluid step faulted"); begin_transfer(*e,"step fault"); continue; }
        if (!e->keep_ours) {
            if (g_off) { begin_transfer(*e,"preview off"); continue; }
            if (!g_game->requested()) { begin_transfer(*e,"left Mode 3",true); continue; }
        }
        own=true;
        if (!job) continue;                                        // created during the flight: stepped from the next simulate on
        { LARGE_INTEGER p0; QueryPerformanceCounter(&p0); e->ours->publish(); report_audit(*e); t.publish_ms+=ms_since(p0); }
        if (g_game->after_visual_tick && e->sampled_tick!=e->ours->visual_stats.ticks) {
            e->sampled_tick=e->ours->visual_stats.ticks;
            std::lock_guard<std::recursive_mutex> guard(e->ours->game_lock());
            LARGE_INTEGER tick; QueryPerformanceCounter(&tick);
            e->ours->field_share=it->second.share(); g_game->after_visual_tick(*e->ours);
            t.visual_hook_ms+=ms_since(tick);
        }
        if (g_game->step_fields) stepped_fluids.push_back(e->ours);
        const unsigned n=e->ours->live_count(); e->shown=n; ++t.fluids; t.particles+=n; t.peak=std::max(t.peak,n); t.landed_particles+=n; t.peak_all=std::max(t.peak_all,t.landed_particles);
        if (!who.stepped) {
            who.step_ms=flew?g_stepper->elapsed:it->second.landed_ms;
            g_who_work_ms+=who.step_ms; who.stepped=true;
        }
        if (e->ours->cfg.visual.enabled) {
            const Fluid::VisualStats& v=e->ours->visual_stats; t.sleeping+=v.sleeping; t.active+=v.active; t.sph+=v.sph;
            t.visual_hz+=v.hz; ++t.visual_fluids;
        }
        if (e->ours->bad_push.calls!=e->bad_push_calls) {
            static unsigned told=0; const Fluid::BadPush& b=e->ours->bad_push; uint32_t v[9]; memcpy(v,&b.before,12); memcpy(v+3,&b.force,12); memcpy(v+6,&b.after,12);
            if (told++<20) logf_("%s: fluid %p: the game's push was no number for %u of %u particles (entries %u to %u, mode %u, %s a step): id %u, %s, row %u of %u (%u written), packet of rows %u to %u of %u packets; force bits %08x %08x %08x, the entry before %08x %08x %08x, after %08x %08x %08x; left out",
                g_game->log,(void*)e->ours,b.bad,b.count,b.first,b.last,b.mode,b.flying?"during":"between",b.id,b.held?"held by the game":"not held by the game",b.row,b.live,b.rows,b.packet_first,b.packet_first+b.packet_rows,b.packets,
                v[3],v[4],v[5],v[0],v[1],v[2],v[6],v[7],v[8]);
            e->bad_push_calls=b.calls;
        }
        if (e->ours->visual_stats.lost!=e->lost) {                   // the first twenty: what throws a particle out of the level
            static unsigned told=0; const Fluid::Lost& l=e->ours->last_lost;
            if (told++<20) logf_("%s: fluid %p: %llu particles left the world and were removed; the last was %.2f s old, at (%.2f, %.2f, %.2f) with (%.3g, %.3g, %.3g) m/s, sent to (%.3g, %.3g, %.3g) by %s, depth %.3g along (%.3f, %.3f, %.3f)",
                g_game->log,(void*)e->ours,(unsigned long long)(e->ours->visual_stats.lost-e->lost),l.age,l.from.x,l.from.y,l.from.z,l.v.x,l.v.y,l.v.z,l.to.x,l.to.y,l.to.z,
                l.contact==2?"a moving shape":l.contact?"the level":"its own motion",l.depth,l.n.x,l.n.y,l.n.z);
            if (told<=20 && !(ux_fluid::dot(l.v,l.v)<1e12f)) {       // not a number: which bits, and were they there before the tick
                uint32_t v[3],w[3]; memcpy(v,&l.v,12); memcpy(w,&l.was,12);
                logf_("%s:   its speed's bits %08x %08x %08x, before the tick %08x %08x %08x; row %u of %u, id %u, flags %x, aimed at (%.3g, %.3g, %.3g)",g_game->log,v[0],v[1],v[2],w[0],w[1],w[2],l.index,l.count,l.id,l.flags,l.aim.x,l.aim.y,l.aim.z);
            }
            e->lost=e->ours->visual_stats.lost;
        }
        Fluid::Times& ph=e->ours->times;
#ifdef UX_NOTE_TIMES
        UX_NOTE_TIMES(*e->ours);                                     // tests: what each fluid's step cost, before it is added up
#endif
        t.phases.density+=ph.density; t.phases.forces+=ph.forces; t.phases.collide+=ph.collide; t.phases.sort+=ph.sort; t.phases.add+=ph.add; t.phases.setup+=ph.setup; ph=Fluid::Times{};
    }
    if (g_game->step_fields && first) {
        LARGE_INTEGER f0; QueryPerformanceCounter(&f0);
        g_game->step_fields(scene,stepped_fluids.data(),(unsigned)stepped_fluids.size()); t.visual_hook_ms+=ms_since(f0);
    }
    SceneState& st=it->second;
    if (!own) {                                                     // nothing of ours to step: the worlds wait, for a while
        const ULONGLONG now=GetTickCount64();
        if (!st.stale) { st.stale=true; st.idle_since=now; return; }
        // Fluids handed to the core never use the worlds again (their audits read the core's fluid), so they do not keep them.
        bool any=false,forwarded=false; for (auto& e:g_entries) if (e->scene==scene) (e->forwarded?forwarded:any)=true;
        if (!any && now-st.idle_since>g_keep_world_ms) {
            if (!forwarded) {
                logf_("%s: scene %p had no fluid of ours for %u s: its collision world is given back",g_game->log,scene,(unsigned)((now-st.idle_since)/1000));
                g_scenes.erase(it);
            } else if (!st.links.empty()) {                         // the scene state stays: the forwarded fluids' audits run from here
                logf_("%s: scene %p had no fluid of ours for %u s, only fluids handed to the core: its collision world is given back",g_game->log,scene,
                      (unsigned)((now-st.idle_since)/1000));
                for (auto& e:g_entries) if (e->scene==scene) e->link=nullptr;
                st.links.clear();
            }
        }
        return;
    }
    LARGE_INTEGER t0; QueryPerformanceCounter(&t0);                 // the collision world for the next step
    const bool stale=st.stale; st.stale=false; const float stepped=st.since; st.since=0;
    for (auto& l:st.links) {
        const int change=stale?seh_resync(l.get()):seh_update(l.get(),stepped);
        if (change<0) { switch_off("reading the scene failed"); break; }
        t.dynamic_rereads+=change==scene_link::Link::dynamic_reread; t.static_rereads+=change==scene_link::Link::static_reread;
    }
    // A fluid whose group or groups mask no longer picks the shapes its world holds (the game changed one of them, or a shape with a
    // mask of a new kind came that tells two fluids of one world apart) gets another world.
    for (auto& e:g_entries) if (e->scene==scene && e->link && !e->forwarded && !g_off &&
                                (e->ours->cfg.group!=e->link_group || !e->link->serves(link_mask(e->ours->cfg.groups)))) {
        scene_link::Link* l=link_for(scene,e->ours->cfg.group,e->ours->cfg.groups); if (!l) break;
        e->link=l; e->link_group=e->ours->cfg.group; e->ours->world=&l->world;
    }
    const double scene_ms=ms_since(t0);
    ++t.fetches; t.core_ms+=core_ms; t.core_max=std::max(t.core_max,core_ms); t.scene_ms+=scene_ms; t.scene_max=std::max(t.scene_max,scene_ms);
    t.after_ms+=ms_since(a0); if (flew) t.land_ms+=ms_since(fetch_begin);
    for (int i=0;i<4;++i) if (!t.status_n[i] || t.status[i]==status) { t.status[i]=status; ++t.status_n[i]; break; }
    report_timing();
    if (!g_dumped && g_snapshot) {                                  // one replay snapshot per session, once the scene holds real work
        unsigned total=0; for (auto& e:g_entries) if (e->scene==scene && !e->forwarded) total+=e->ours->live_count();
        if (total>=5000) { g_dumped=true; dump(scene); }
    }
}

// Starts this scene's steps on the stepper's thread. False: nothing of ours to step there. Takes the lock itself.
bool seh_timing(const scene_link::Link& l,float& step,unsigned& iter,unsigned& method);
bool launch_flight(void* scene,float dt) {
    LARGE_INTEGER s0; QueryPerformanceCounter(&s0);
    Lock lock; if (g_flight_scene==scene || !g_scenes.count(scene)) return false;
    // GameAdapter::core_clock: the time this simulate gives the core under fixed timing, read now because a game may set the
    // scene's timing before every simulate (Arkham Asylum sets maxTimestep from the frame time: 7.7 to 8.8 ms was read at the
    // first fluid of nine benchmark runs). Our fluids get no more, and their motion limit is per this step, as the core's is.
    if (g_game->core_clock || g_game->after_visual_tick) {
        scene_link::Link* l=nullptr; for (auto& e:g_entries) if (e->scene==scene && e->link) { l=e->link; break; }
        float step=0; unsigned iter=0,method=~0u;
        const bool fixed=l && seh_timing(*l,step,iter,method) && method==scene_link::TIMESTEP_FIXED && step>=.001f && step<=1 && iter>=1 && iter<=64;
        g_scenes[scene].count_steps(dt,fixed,step,iter);
        if (fixed && g_game->core_clock) {
            Timing& t=g_time; t.clock_min=t.clock_reads?std::min(t.clock_min,step):step; t.clock_max=std::max(t.clock_max,step); t.clock_sum+=step; t.clock_iter=iter; ++t.clock_reads;
            if (dt>step*iter*1.001f) { ++t.clock_cuts; t.clock_lost+=dt-step*iter; dt=step*iter; }
            for (auto& e:g_entries) if (e->scene==scene && !e->forwarded && e->ours->cfg.visual.limit_speed) e->ours->cfg.visual.limit_step=step;
        }
    }
    dt*=g_time_scale;
    { bool any=false; for (auto& e:g_entries) any|=e->scene==scene; if (!any) return false; }   // only its collision world is kept
    note_thread(kTidSimulate);
    if (g_flight_scene) {                                           // another scene's flight is not fetched yet: one flight at a time
        void* other=g_flight_scene; land(g_time);                   // so it lands now, and that scene's next fetch publishes it
        auto o=g_scenes.find(other); if (o!=g_scenes.end()) { o->second.landed=g_stepper->jobs; o->second.landed_ms=g_stepper->elapsed; }
        static unsigned early=0; ++early;
        if (early<=3 || early%1000==0) logf_("%s: simulate of scene %p came before the fetch of scene %p (%u times): that scene's steps landed early, published at its fetch",g_game->log,scene,other,early);
    }
    g_stepper->jobs.clear(); g_scenes[scene].landed.clear();      // a simulate again before this scene's fetch: its old steps go
    for (auto& e:g_entries) if (e->scene==scene && !e->forwarded && !e->release_pending && !e->transfer.active && (e->keep_ours || (!g_off && g_game->requested()))) {
        e->ours->begin_flight(); g_stepper->jobs.emplace_back(e.get());
    }
    if (g_stepper->jobs.empty()) return false;
    const float budget=g_scene_budget_ms/(float)g_stepper->jobs.size(); // share the soft scene budget across fluids
    for (Job& j:g_stepper->jobs) j.e->ours->cfg.visual.budget_ms=budget;
    g_flight_scene=scene; g_stepper->launch(dt); { const double ours=ms_since(s0); g_time.sim_ms+=ours; g_who_thread_ms+=ours; }
    return true;
}
void __fastcall hook_simulate(void* scene,void*,float dt) {
    LARGE_INTEGER e0; QueryPerformanceCounter(&e0); g_spin_due=true;
    { Lock lock; if (!simulating(scene)) g_simulating.push_back(scene); auto it=g_scenes.find(scene); if (it!=g_scenes.end()) it->second.since+=dt; }   // from here the core refuses to release its fluids
    g_in_sim=1;
    // The core's own simulation starts first where simulate only starts it (Borderlands 2). Where the core does its whole step in
    // this call (GameAdapter::core_steps_in_simulate), ours start first and run beside it: neither reads what the other writes (our
    // steps use the host's copy of the level, refreshed at the fetch), and particles the game adds meanwhile wait as in any flight.
    bool launched=g_launch_first && launch_flight(scene,dt);
    real_simulate(scene,nullptr,dt);
    if (!g_launch_first) launched=launch_flight(scene,dt);
    if (!launched) return;
    Lock lock; Timing& t=g_time; LARGE_INTEGER now; QueryPerformanceCounter(&now);
    if (g_line.open) { const double cycle=ms_between(g_line.sim_begin,e0); if (cycle<250) { t.cycle_ms+=cycle; ++t.cycles; } }
    g_line.sim_begin=e0; g_line.sim_end=now; g_line.open=true; ++t.launches; t.dt_sum+=dt*1000.0; t.in_sim_ms+=ms_between(e0,now);
}
bool __fastcall hook_fetch(void* scene,void*,unsigned status,bool block,unsigned* error) {
    LARGE_INTEGER t0; QueryPerformanceCounter(&t0);
    const bool done=real_fetch(scene,nullptr,status,block,error);
    if (done) {
        InterlockedExchange(&g_fetch_tid,(LONG)GetCurrentThreadId()); note_thread(kTidFetch); g_in_sim=0;
        after_fetch(scene,ms_since(t0),status,t0);
    } else ++g_time.polls;
    if (done && g_spin_us && g_spin_due) { g_spin_due=false; LARGE_INTEGER b; QueryPerformanceCounter(&b); while (ms_since(b)*1000.0<g_spin_us) {} }
    return done;
}
// Caller holds the lock; the standby is the core's to release. keep_entry: the Entry goes to g_graveyard instead of being freed.
void forget(Entry* e,bool keep_entry) {
    if (g_flight_scene==e->scene) land(g_time);
    drop_job(e);
    e->ours->destroy(); e->ours=nullptr; ++g_released;
    void* scene=e->scene;
    for (size_t i=0;i<g_entries.size();++i) if (g_entries[i].get()==e) {
        if (keep_entry) g_graveyard.push_back(std::move(g_entries[i]));
        g_entries.erase(g_entries.begin()+i); break;
    }
    bool left=false; for (auto& x:g_entries) left|=x->scene==scene;
    auto it=g_scenes.find(scene);                                  // the scene's collision world stays (see SceneState), unwatched from now
    if (!left && it!=g_scenes.end() && !it->second.stale) { it->second.stale=true; it->second.idle_since=GetTickCount64(); }
}
void __fastcall hook_release(void* scene,void*,void* fluid) {
    void* native=nullptr; bool ours=false,deferred=false;
    {
        Lock lock;
        if (Entry* e=find(fluid)) {
            ours=true;
            if (e->release_pending) deferred=true;                  // released twice: the first one stands
            else if (simulating(e->scene)) {                        // the core would refuse the standby's release now: at the fetch
                e->release_pending=deferred=true; ++g_deferred;
                if (g_deferred<=3 || g_deferred%50==0)
                    logf_("%s: fluid %p released between simulate and fetchResults (%u so far): forgotten and its core fluid released at the scene's fetch",
                          g_game->log,fluid,g_deferred);
            } else { native=e->native; forget(e); }
        }
        else {
            for (auto& e:g_entries) if (e->native==fluid) {         // the game found a standby through NxScene::getFluids
                e->native=nullptr; logf_("%s: the game released the standby of fluid %p directly",g_game->log,e->ours);
            }
            if (!simulating(scene)) drop_foreign(fluid);            // (between simulate and fetch the core refuses, and the fluid stays)
        }
        publish_who();
    }
    if (deferred) return;
    if (!ours) real_release(scene,nullptr,fluid);                   // not ours (Exact, the core's own): untouched, refusal included
    else if (native) real_release(scene,nullptr,native);
    if (ours && (g_released<=3 || g_released%50==0)) {
        char census[512]; int n=0; volatile long* c=slot_calls();
        for (unsigned k=0;k<kSlots && n<(int)sizeof(census)-24;++k) if (c[k]) n+=sprintf(census+n," %u:%ld",k,c[k]);
        logf_("%s: released fluid %p (%u created, %u handed over, %u released); NxFluid slot calls:%s",g_game->log,fluid,g_created,g_handed,g_released,census);
        if (g_returned) logf_("%s: %u taken back from the core so far",g_game->log,g_returned);
    }
}
// Between simulate and fetchResults the core may not release the scene either; if it does not, its fluids go on writing into
// our Entries (the standbys' parked counters, a copy's scratch rows). Then the Entries are kept for good (g_graveyard).
void __fastcall hook_release_scene(void* sdk,void*,void* scene) {
    {
        Lock lock;
        const bool mid=simulating(scene); unsigned kept=0;
        for (size_t i=g_entries.size();i-->0;) if (g_entries[i]->scene==scene) { kept+=mid; forget(g_entries[i].get(),mid); }
        if (kept) logf_("%s: scene %p released between simulate and fetchResults with %u fluids of ours: their standby buffers are kept, never freed",g_game->log,scene,kept);
        if (g_flight_scene==scene) land(g_time);
        for (size_t i=0;i<g_simulating.size();++i) if (g_simulating[i]==scene) { g_simulating.erase(g_simulating.begin()+i); break; }
        g_scenes.erase(scene);                                      // its collision worlds go with it
        for (size_t i=g_foreign.size();i-->0;) if (g_foreign[i].scene==scene) g_foreign.erase(g_foreign.begin()+i);
        publish_who();
    }
    real_release_scene(sdk,nullptr,scene);
}

// The module this host is linked into (the loader; a test's .exe): its census and profiler may have wrapped a scene slot first.
bool in_self(void* p) {
    static unsigned char* base=nullptr; static size_t size=0;
    if (!base) {
        HMODULE m=nullptr; if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,(LPCSTR)&in_self,&m) || !m) return false;
        base=(unsigned char*)m; size=((IMAGE_NT_HEADERS32*)(base+((IMAGE_DOS_HEADER*)base)->e_lfanew))->OptionalHeader.SizeOfImage;
    }
    return (unsigned char*)p>=base && (unsigned char*)p<base+size;
}
bool hook_scene(void* scene) {                                       // once: the scene class's vtable (and the SDK's) in the core
    void** vt=*(void***)scene;
    if (g_scene_vt) return vt==g_scene_vt;
    void* sdk=NxGetPhysicsSDK(); void** svt=sdk?*(void***)sdk:nullptr; const GameAdapter& g=*g_game;
    if (!in_core(vt) || !svt || !in_core(svt)) { switch_off("scene or SDK vtable is not the core's"); return false; }
    // Each wrapped slot must lead into the core, or into this module, where the loader's own census or profiler wrapper sits
    // and chains on to the core: ours then wraps theirs. Anything else (another module's hook) switches the preview off.
    struct { void* target; const char* name; } slots[]={{vt[g.scene_release_fluid],"releaseFluid"},{vt[g.scene_simulate],"simulate"},
                                                        {vt[g.scene_fetch],"fetchResults"},{svt[g.sdk_release_scene],"releaseScene"}};
    char chained[160]=""; char why[96];
    for (const auto& s:slots) {
        if (in_core(s.target)) continue;
        if (!in_self(s.target)) { sprintf(why,"the scene or SDK slot %s leads to neither the core nor UnhobbleX",s.name); switch_off(why); return false; }
        strcat(chained,chained[0]?", ":" ("); strcat(chained,s.name);
    }
    if (chained[0]) strcat(chained," already wrapped by UnhobbleX itself: chained)");
    if (!patch(&vt[g.scene_release_fluid],(void*)hook_release,(void**)&real_release) ||
        !patch(&vt[g.scene_simulate],(void*)hook_simulate,(void**)&real_simulate) || !patch(&vt[g.scene_fetch],(void*)hook_fetch,(void**)&real_fetch) ||
        !patch(&svt[g.sdk_release_scene],(void*)hook_release_scene,(void**)&real_release_scene)) {
        switch_off("cannot patch the scene vtable"); return false;
    }
    g_scene_vt=vt; g_sdk_vt=svt;
    logf_("%s: scene simulate/fetchResults/releaseFluid and SDK releaseScene wrapped%s",g_game->log,chained[0]?chained:" (all four led into the core)");
    return true;
}

bool seh_group_row(void* scene,uint16_t group,uint32_t& row) {
    __try { row=scene_link::Link::group_row(scene,g_game->link,group); return true; } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// The link for a fluid group and groups mask: the scene's link whose fluid meets the same shapes (SceneState), else a new one.
scene_link::Link* link_for(void* scene,uint16_t group,const GroupsMask& groups) {
    const scene_link::Mask& mask=link_mask(groups);
    SceneState& st=g_scenes[scene];
    if (st.stale) {                                                 // kept from earlier fluids: up to date before a new one uses it
        for (auto& l:st.links) if (seh_resync(l.get())<0) { switch_off("reading the scene failed"); return nullptr; }
        st.stale=false;
    }
    uint32_t row=0; if (!seh_group_row(scene,group,row)) { switch_off("reading the scene's group collision table failed"); return nullptr; }
    for (auto& l:st.links) if ((l->group()==group || l->row==row) && l->serves(mask)) {
        if (l->group()!=group && !(l->sharers>>(group&31)&1) && (l->sharers|=1u<<(group&31)))
            logf_("%s: scene %p group %u: shares group %u's collision world (the same group collision row, 0x%08X)",g_game->log,scene,group,l->group(),row);
        return l.get();
    }
    st.links.emplace_back(new scene_link::Link(scene,g_game->link,group,mask)); st.links.back()->world.set_cell_cache(g_fast);
    scene_link::Link* l=st.links.back().get(); l->build_threads=(unsigned)std::max(1,std::min(32,g_ctl->threads)); l->row=row;
    if (!seh_rebuild(l)) { switch_off("reading the scene failed"); st.links.pop_back(); return nullptr; }
    const auto& s=l->stats;
    logf_("%s: scene %p group %u: %u actors, %u shapes -> %u planes, %u spheres, %u boxes, %u capsules, %u triangles "
          "(%u meshes, %u convexes, %u cells, %u huge), %u dynamic, %u drains; left out %u by flags, %u by group, %u by groups mask, %u heightfield/wheel; %u kinematic meshes fixed; "
          "read in %.0f ms, grid built in %.0f ms on %u threads",
          g_game->log,scene,group,s.actors,s.shapes,s.planes,s.spheres,s.boxes,s.capsules,s.triangles,s.meshes,s.convexes,(unsigned)l->world.cells(),
          (unsigned)l->world.huge_triangles(),s.dynamic,s.drains,s.skipped_flags,s.skipped_group,s.skipped_mask,s.skipped_type,s.dynamic_meshes,
          l->read_ms,l->build_ms,l->build_threads>1 && s.triangles>=50000?l->build_threads:1u);
    { const scene_link::Filter& f=l->filter(); logf_("%s: scene %p groups mask filter: ops %u %u %u, bool %d; fluid mask %08X %08X %08X %08X; %u kinds of shape mask; world %u of this scene",
          g_game->log,scene,f.op[0],f.op[1],f.op[2],(int)f.want,mask.b[0],mask.b[1],mask.b[2],mask.b[3],(unsigned)l->mask_classes(),(unsigned)st.links.size()); }
    return l;
}

// An environment switch. GetEnvironmentVariableA returns the size it needs and writes nothing when the value does not fit, so a
// buffer it was given must not be read then: such a value is "too long" and never a switch value. env_get: 1 set (buf holds it),
// 0 unset or empty (buf ""), -1 too long (buf "(too long)", given 11 bytes or more). Shared by the game adapters' own switches.
int env_get(const char* name,char* buf,DWORD size) {
    if (!size) return 0;
    buf[0]=0; const DWORD n=GetEnvironmentVariableA(name,buf,size);
    if (!n) { buf[0]=0; return 0; }
    if (n>=size) { snprintf(buf,size,"%s","(too long)"); return -1; }
    return 1;
}
bool env_is(const char* name,const char* value) { char b[16]; return env_get(name,b,sizeof(b))==1 && !strcmp(b,value); }

// The control panel's "Experimental: unified physics core" checkbox (tools/UnhobbleX, OwnEffectsSwitch): while it is on, the panel
// keeps a file unhobblex_own_effects.txt next to the loader of every game it has set up. No file is off, the default. It counts
// only when the environment does not have the game's own switch at all (set to anything, the environment decides, for the whole
// run). The file is followed while the game runs, looked at at most twice a second: on, fluids created from then on in Mode 3
// are UnhobbleX's (the adapter arms the host then, if it had not yet); off, requested() turns false and the host hands every
// fluid back to the core at the next fetch, as when Mode 3 is left. dir: the loader's folder with a trailing backslash; null:
// this module's folder.
bool g_follow_panel=false; char g_panel_path[MAX_PATH*2]=""; volatile LONG g_panel_on=0,g_panel_seen=0; volatile ULONGLONG g_panel_tick=0;
const GameAdapter* g_panel_game=nullptr;
bool panel_now() {
    if (!g_follow_panel) return false;
    const ULONGLONG now=GetTickCount64();
    if (!g_panel_seen || now-g_panel_tick>=500) {
        g_panel_tick=now;
        const LONG on=GetFileAttributesA(g_panel_path)!=INVALID_FILE_ATTRIBUTES;
        const LONG seen=InterlockedExchange(&g_panel_seen,1);
        if (InterlockedExchange(&g_panel_on,on)!=on || (!seen && on))
            logf_("%s: switched %s in the control panel (unhobblex_own_effects.txt next to the loader)",g_panel_game->log,on?"on":"off");
    }
    return g_panel_on!=0;
}
// True when this run follows the panel's checkbox (the environment has no switch for the game); panel_now() then says on or off.
bool host_panel_follow(const GameAdapter* game,const char* dir) {
    g_follow_panel=false;
    char v[16]; if (env_get(game->env_arm,v,sizeof(v))) return false;
    if (dir) snprintf(g_panel_path,sizeof(g_panel_path),"%sunhobblex_own_effects.txt",dir);
    else {
        static const char anchor=0; HMODULE m=nullptr; char self[MAX_PATH];
        if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,&anchor,&m)) return false;
        const DWORD n=GetModuleFileNameA(m,self,sizeof(self)); if (!n || n>=sizeof(self)) return false;
        char* slash=strrchr(self,'\\'); if (!slash) return false; slash[1]=0;
        snprintf(g_panel_path,sizeof(g_panel_path),"%sunhobblex_own_effects.txt",self);
    }
    g_panel_game=game; g_follow_panel=true; return true;
}
// What an adapter's requested() adds to "Mode 3 is selected": a run that follows the panel wants our fluids only while the box is ticked.
bool host_wanted() { return !g_follow_panel || panel_now(); }

// Arms the host for one game if that game's switch asks for it; 1 when armed. The game's install entry point calls it with its core loaded.
volatile LONG g_installing=0;
int host_install(const GameAdapter* game,unsigned char* core,bool by_panel=false) {   // by_panel: the checkbox is on (panel_now()), no environment switch
    if (!by_panel && !env_is(game->env_arm,"1")) return 0;
    if (g_armed) return 1;
    if (InterlockedExchange(&g_installing,1)) return 0;             // a late install (the checkbox, while the game runs) from two threads at once: one does it
    g_game=game;
    InitializeCriticalSection(&g_lock);
    { LARGE_INTEGER hz; QueryPerformanceFrequency(&hz); g_ms_per_tick=1000.0/hz.QuadPart; }
    g_core=core; g_core_size=((IMAGE_NT_HEADERS32*)(core+((IMAGE_DOS_HEADER*)core)->e_lfanew))->OptionalHeader.SizeOfImage;
    if (!(g_forward_vt=make_forward_vt())) { logf_("%s: no memory for the forwarding thunks - preview off",g_game->log); InterlockedExchange(&g_installing,0); return 0; }
    g_adaptive=!env_is("PXPAR_OWNFLUID_ADAPTIVE","0");
    g_stepper=new Stepper;
    logf_("%s: fluid scheduling: %s (PXPAR_OWNFLUID_ADAPTIVE=0 keeps one fluid at a time)",g_game->log,g_adaptive?"adaptive":"serial");
    g_forward_vt[5]=(void*)forward_add;                              // the handed-over fluid's creations go through the audit
    g_forward_vt[17]=(void*)forward_update;                          // and, with the adds, wait while the fluid returns to us (take_back)
    g_snapshot=env_is(g_game->env_snapshot,"1"); g_visual=!env_is(g_game->env_visual,"0");
    { char v[16]; if (env_get("PXPAR_OWNFLUID_TIMESCALE",v,sizeof(v))>0) { const float s=(float)atof(v); if (s>=.05f && s<1) { g_time_scale=s; logf_("%s: experiment: our fluids run at %.2f of real time (PXPAR_OWNFLUID_TIMESCALE)",g_game->log,s); } } }
    g_fast=g_game->env_fast && (g_game->fast_by_default?!env_is(g_game->env_fast,"0"):env_is(g_game->env_fast,"1"));
    if (g_fast) logf_("%s: fast paths on (%s): collision through the cell cache, lean packets",g_game->log,
                      g_game->fast_by_default?"adapter default":g_game->env_fast);
    g_hide=g_game->env_hide && env_is(g_game->env_hide,"1")?1:g_game->env_hide && env_is(g_game->env_hide,"2")?2:0;
    g_launch_first=g_game->core_steps_in_simulate && !(g_game->env_launch_late && env_is(g_game->env_launch_late,"1"));
    if (g_game->core_steps_in_simulate) logf_("%s: our steps start %s the core's simulate call%s",g_game->log,g_launch_first?"before":"after",
        g_launch_first?" and run beside it":" (timing experiment: the fetch waits for all of them)");
    { char w[16]; if (env_get("UX_OWNFLUID_SPIN_US",w,sizeof(w))==1) g_spin_us=(unsigned)std::max(0,std::min(20000,atoi(w))); }
    if (g_spin_us) logf_("%s: *** TIMING EXPERIMENT (UX_OWNFLUID_SPIN_US=%u): the game's thread is kept busy that long after the first fetch of every simulate. Not a way to play.",g_game->log,g_spin_us);
    if (g_hide) logf_("%s: *** TIMING EXPERIMENT (%s=%d): %s. Not a way to play.",g_game->log,g_game->env_hide,g_hide,
                      g_hide==1?"our fluids are simulated but the game is shown none of their particles":"our fluids take no particles at all");
    if (by_panel) logf_("%s: own Mode 3 fluid preview armed (the control panel's switch): fluids created in Mode 3 while it is on are simulated by UnhobbleX",g_game->log);
    else logf_("%s: own Mode 3 fluid preview armed (%s=1): fluids created in Mode 3 are simulated by UnhobbleX",g_game->log,g_game->env_arm);
    g_armed=true; publish_who(); InterlockedExchange(&g_installing,0);
    return 1;
}
// The game has an adapter here but its switch is off: the control panel is told so. Nothing else runs, and the core is not touched.
void host_offered() { if (g_ctl && !g_armed) { g_ctl->ownfx_state=0; g_ctl->ownfx_schema=1; } }

// Called by the game's createFluid hook before the core's own createFluid. Returns the fluid to give the game, or NULL for "use the core".
// Timing experiment 1 (see GameAdapter::env_hide): the fluid writes into buffers of its own and the game's counters stay at
// zero, so the game is shown nothing while everything is simulated as usual.
void hide(Entry& e,Config& c) {
    Entry::Hidden& h=e.hidden; const size_t n=(size_t)c.max_particles+1;
    for (uint32_t* count:{c.write.count,c.creation.count,c.deletion.count,c.packets.count}) if (count) *count=0;
    h.f.assign(n*11,0); h.u.assign(n*4,0); h.packets.assign((size_t)c.max_packets*2+64,Packet{});
    float* f=h.f.data(); uint32_t* u=h.u.data(); ParticleData& w=c.write;
    if (w.pos) { w.pos=f; w.pos_stride=12; }
    if (w.vel) { w.vel=f+n*3; w.vel_stride=12; }
    if (w.normal) { w.normal=f+n*6; w.normal_stride=12; }
    if (w.life) { w.life=f+n*9; w.life_stride=4; }
    if (w.density) { w.density=f+n*10; w.density_stride=4; }
    if (w.id) { w.id=u; w.id_stride=4; }
    if (w.flags) { w.flags=u+n; w.flags_stride=4; }
    if (w.count) w.count=&h.count;
    if (c.creation.count) { c.creation.count=&h.created; if (c.creation.ids) { c.creation.ids=u+n*2; c.creation.stride=4; } }
    if (c.deletion.count) { c.deletion.count=&h.deleted; if (c.deletion.ids) { c.deletion.ids=u+n*3; c.deletion.stride=4; } }
    if (c.packets.count) { c.packets.count=&h.npackets; if (c.packets.packets) c.packets.packets=h.packets.data(); }
}

// The step VisualConfig::limit_speed's motion limit is per, from the scene's timing (NxScene::getTiming, read and logged once per
// scene, when its first fluid that asks is created): under fixed timing the core runs maxTimestep steps whatever the elapsed time simulate is given, so
// its top speed is the limit over maxTimestep; under variable timing it runs one step of the elapsed time (0: the visual solver
// takes the simulate dt). Unreadable, or a step outside 1 ms .. 1 s: 1/60, the step of every census game.
bool seh_timing(const scene_link::Link& l,float& step,unsigned& iter,unsigned& method) {
    __try { l.timing(step,iter,method); return true; } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
float scene_step(const scene_link::Link& l) {
    float step=0; unsigned iter=0,method=~0u; const bool read=seh_timing(l,step,iter,method);
    float use=1/60.f; const char* how="unreadable: 1/60 s assumed";
    if (read && method==scene_link::TIMESTEP_VARIABLE) { use=0; how="variable: the motion limit is per simulate's elapsed time"; }
    else if (read && method==scene_link::TIMESTEP_FIXED && step>=.001f && step<=1) { use=step; how="fixed: the motion limit is per maxTimestep"; }
    else if (read) how="neither fixed nor variable with a sane step: 1/60 s assumed";
    logf_("%s: scene %p timing: method %u, maxTimestep %.5f s, maxIter %u (%s)",g_game->log,l.scene(),method,step,iter,how);
    return use;
}

void* host_create(void* scene,void* desc,CreateFn native_create) {
    if (!g_armed || g_off || !g_game->requested() || !scene || !desc) return nullptr;
    if (!g_game->takes(desc)) return nullptr;                       // which of its fluids become ours is the game's choice
    note_thread(kTidCreate);
    Lock lock;
    if (!hook_scene(scene)) return nullptr;
    void* sdk=NxGetPhysicsSDK(); float packets=call<float>(sdk,g_game->sdk_get_parameter,g_game->param_max_packets);
    if (!(packets>=1 && packets<=65536)) {                          // a wrong slot or parameter: 0 left the packet loops nothing to merge into
        logf_("%s: the SDK's packet limit read %g (method %u, parameter %u); using 925, what the 2.8.3 and 2.8.4 cores give",g_game->log,
              packets,g_game->sdk_get_parameter,g_game->param_max_packets);
        packets=925;
    }
    scene_link::Link* link=link_for(scene,at<uint16_t>(desc,d_group),at<GroupsMask>(desc,d_groups_mask)); if (!link) return nullptr;

    // The standby: the core's fluid from the same descriptor, but without its initial particles and writing into our counters.
    std::unique_ptr<Entry> e(new Entry);
    unsigned char saved_initial[64],saved_out[d_flags-d_write]; unsigned char* d=(unsigned char*)desc;
    memcpy(saved_initial,d+d_initial,sizeof(saved_initial)); memcpy(saved_out,d+d_write,sizeof(saved_out));
    ParticleData quiet{}; quiet.count=&e->standby_count; quiet.pos=&e->standby_row.x; quiet.pos_stride=12; const ParticleData no_initial{};
    IdData created{&e->standby_created,e->standby_ids,4,nullptr},deleted{&e->standby_deleted,e->standby_ids,4,nullptr};
    PacketData pk{&e->standby_packet,&e->standby_packets};
    memcpy(d+d_initial,&no_initial,sizeof(no_initial)); memcpy(d+d_write,&quiet,sizeof(quiet));
    memcpy(d+d_deletion,&deleted,sizeof(deleted)); memcpy(d+d_creation,&created,sizeof(created)); memcpy(d+d_packets,&pk,sizeof(pk));
    void* native=native_create(scene,nullptr,desc);
    memcpy(d+d_initial,saved_initial,sizeof(saved_initial)); memcpy(d+d_write,saved_out,sizeof(saved_out));
    if (!native) { logf_("%s: the core refused the standby fluid - this one stays the core's",g_game->log); return nullptr; }

    Config c=from_desc(desc,link->gravity(),(uint32_t)packets);
    c.visual.enabled=g_visual; c.visual.lean=g_fast;
    if (g_game->tune) g_game->tune(c,desc);                         // the game's own adjustments (GameAdapter::tune)
    if (c.visual.limit_speed) {                                     // only a game that asks for its top speed: the scene is not asked otherwise
        SceneState& st=g_scenes[scene]; if (!st.timing_read) { st.limit_step=scene_step(*link); st.timing_read=true; }   // once per scene
        c.visual.limit_step=st.limit_step;
    }
    if (g_hide) { if (g_hide==1) hide(*e,c); else c.initial=ParticleData{}; e->keep_ours=true; }   // an experiment's fluid is never handed to the core
    if (!g_pool) g_pool=new Pool((unsigned)std::max(1,std::min(32,g_ctl->threads)));
    e->ours=Fluid::create(c,&link->world,scene,g_pool); e->native=native; e->scene=scene; e->link=link; e->link_group=c.group; e->ours->experiment=g_hide;
    e->ours->on_game_call=game_call;                                 // first-run diagnostics: which threads add and update
    e->own_vt=e->ours->vt; e->ours->host_data=e.get(); e->shown=e->ours->live_count();
    drop_foreign(native);                                            // (an address the core used before, for a fluid whose release was not seen)
    Fluid* ours=e->ours; g_entries.push_back(std::move(e)); ++g_created; publish_who();
    logf_("%s: fluid %p (max %u, %s, kernel %.2f, %.2f per m) simulated by UnhobbleX; standby %p, %u threads",g_game->log,
          ours,c.max_particles,c.method==SPH?"SPH":c.method==MIXED?(!c.mixed_interacts?"mixed, stepped as no interaction":c.mixed_alternate?"mixed, stepped as SPH on alternate steps":"mixed, stepped as SPH"):"no interaction",
          c.kernel_mult,c.rest_ppm,native,g_pool->threads());
    if (c.visual.enabled) logf_("%s: visual solver: %.0f Hz active / %.0f Hz slow, sleeping puddles, at most %u SPH particles and %u neighbours, %.0f ms soft scene budget",
                               g_game->log,c.visual.hz,c.visual.slow_hz,c.visual.sph_limit,c.visual.neighbours,c.visual.budget_ms);
    return ours;
}

// Called by the game's createFluid hook for a fluid the core made for the game after host_create declined it: never ours. It is
// counted for the control panel until the game releases it, so the scene's release hooks go in now if they were not in yet
// (they pass every call through; the same hooks a fluid of ours brings). Nothing while PhysX runs on the graphics card.
void host_core_made(void* scene,void* desc,void* fluid) {
    if (!g_armed || !scene || !desc || !fluid || (g_ctl && par_ctl_on_gpu(g_ctl))) return;
    Lock lock;
    if (!g_scene_vt && (g_off || !hook_scene(scene))) return;
    if (*(void***)scene!=g_scene_vt) return;                         // another scene class: its releases would not be seen
    drop_foreign(fluid); g_foreign.push_back({scene,fluid,g_game->takes(desc),0,0});
    publish_who();
}

// 1 if the game's fluid object is one of ours that UnhobbleX still simulates.
int host_owns(void* fluid) {
    if (!g_armed) return 0;
    Lock lock; Entry* e=find(fluid); return e && !e->forwarded && !e->release_pending;
}
