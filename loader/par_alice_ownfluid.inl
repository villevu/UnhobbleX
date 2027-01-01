// Alice: Madness Returns, included by par_bl2_ownfluid.cpp after Arkham City's adapter. Its 2.8.4.4 core keeps a fluid where
// City's 2.8.4.6 does and has the same scene slots. Measured with a probe program (2026-12-19): NpFluid+0x14 points at an
// object with the table at core+0x31d558, particle count +0x2c4, waiting adds +0x2cc/+0x2d0, id map +0x2f4, step in flight
// +0x30f (the offsets of core_fluid above), and 4,096 adds at most between two steps.
namespace alice {
bool eligible(const void* desc) {
    const uint32_t method=at<uint32_t>(desc,d_method),flags=at<uint32_t>(desc,d_flags);
    if (flags&(FF_HARDWARE|FF_TWOWAY|FF_PROJECT)) return false;
    if (method==SPH) return true;
    // The petals, sparks and debris do not act on each other and cost the core little: they keep its contacts and force fields.
    static const bool take_debris=env_is("PXPAR_ALICE_OWNFLUID_DEBRIS","1");
    return method==NO_INTERACTION && take_debris;
}
bool valid_store(void* n) {
    __try { return **(unsigned char***)((char*)n+0x14)==g_core+0x31d558; }
    __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
int busy(void* n) { return valid_store(n)?core_in_step(n):-1; }
int counts(void* n,uint32_t out[4]) { return valid_store(n)?core_counts(n,out):0; }

// For experiments: PXPAR_ALICE_OWNFLUID_NEIGHBOURS (4..4096), _HZ (15..240, the solver's tick), _DETAIL (256..32768, particles
// with pressure and viscosity per tick) and _FRICTION (0 once a tick, 1 once a step of the game, 2 slid step by step).
// PXPAR_ALICE_OWNFLUID_TICKS (1..8): the ticks a long frame is split into at most. PXPAR_ALICE_OWNFLUID_SLEEP: the speed in mm/s below which resting goo falls asleep.
unsigned g_neighbours=128,g_detail=16384,g_ticks=2; float g_hz=60,g_sleep=.03f; int g_friction=2;
void read_switches() {
    char v[16];
    if (env_get("PXPAR_ALICE_OWNFLUID_NEIGHBOURS",v,sizeof(v))>0) { const int n=atoi(v); if (n>=4 && n<=4096) g_neighbours=(unsigned)n; }
    if (env_get("PXPAR_ALICE_OWNFLUID_HZ",v,sizeof(v))>0) { const int n=atoi(v); if (n>=15 && n<=240) g_hz=(float)n; }
    if (env_get("PXPAR_ALICE_OWNFLUID_DETAIL",v,sizeof(v))>0) { const int n=atoi(v); if (n>=256 && n<=32768) g_detail=(unsigned)n; }
    if (env_get("PXPAR_ALICE_OWNFLUID_TICKS",v,sizeof(v))>0) { const int n=atoi(v); if (n>=1 && n<=8) g_ticks=(unsigned)n; }
    if (env_get("PXPAR_ALICE_OWNFLUID_SLEEP",v,sizeof(v))>0) { const int n=atoi(v); if (n>=0 && n<=1000) g_sleep=n*.001f; }
    if (env_get("PXPAR_ALICE_OWNFLUID_FRICTION",v,sizeof(v))>0) g_friction=atoi(v);
}
void tune(Config& c,const void*) {
    c.visual.limit_speed=true;
    c.visual.min_friction=0;
    c.visual.max_restitution=1;
    c.visual.strict_triangles=true;
    c.visual.friction_per_step=g_friction!=0; c.visual.sliding_steps=g_friction>=2; c.visual.sleep_speed=g_sleep;
    c.visual.neighbours=c.visual.min_neighbours=g_neighbours;
    c.visual.sph_limit=g_detail; c.visual.max_ticks=g_ticks;
    c.visual.hz=g_hz; c.visual.slow_hz=g_hz*.5f;
    c.add_cap=4096; c.recycle_births=true;
}
// The Colossal Ruin stands on a heightfield, which the other games' levels do not have.
scene_link::Slots link_slots() { scene_link::Slots s; s.hf_world=true; return s; }
const GameAdapter adapter={
    "par/alice/ownfluid","PXPAR_ALICE_OWNFLUID","PXPAR_ALICE_OWNFLUID_SNAPSHOT","PXPAR_ALICE_OWNFLUID_VISUAL",
    127,140,142,5,3,78,link_slots(),city::wanted,eligible,busy,counts,
    "PXPAR_ALICE_OWNFLUID_FAST",nullptr,tune,false,nullptr,city::sample,true,
    true     // core_clock: the game sets the scene's timing while it runs (10,025 changes in three minutes of the Ruin)
};
} // namespace alice
