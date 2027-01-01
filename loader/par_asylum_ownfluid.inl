// Batman: Arkham Asylum, included by par_me_ownfluid.cpp. Its three PhysX 2.8.1 cores keep the fluid behind an NpFluid as
// Mirror's Edge's 2.8.0 cores do, so the probe, the createFluid wrapper and the panel handling are that file's.
//
// Measured on each core with one probe program (2026-12-18; SPH, mixed and no-interaction fluids gave the same rows): the scene
// table and its slot 126, and the vtable of the object NpFluid+0x14 points at. In that object +0x3c is the count of ids in use:
// an add shows there at once, between simulate and fetchResults too, and a deletion after the next step. +0x24 keeps a deleted
// particle until the next add. One add of 1,800 into a fluid of 2,000 was taken whole.
namespace asylum {
const Layout v51={0x30F4AC,0x16B010,0x31CE04},v33={0x320864,0x16A570,0x32E5A4},v58={0x306C3C,0x165300,0x30E32C};

// The benchmark's four fluid types (census of 2026-12-12, SHARED_EFFECTS_BASELINES.md): SPH with limits of 2,000 and 32,767 and
// one mixed fluid of 6,800, the one with the most particles. All are slow, damped smoke or steam with collision distances of
// 0.5 to 1.1 m, scene gravity off and an acceleration of their own; none is two-way or in priority mode.
bool takes(const void* desc) {
    const uint32_t method=at<uint32_t>(desc,d_method),flags=at<uint32_t>(desc,d_flags);
    return (method==SPH || method==NO_INTERACTION || method==MIXED) && !(flags&(FF_HARDWARE|FF_TWOWAY|FF_PROJECT));
}

// PXPAR_ARKHAM_OWNFLUID_MIXED, read at install: how the mixed fluid steps. 0 without particle forces, 1 with them on every
// step, 2 on alternate steps (the default, what Last Light's 2.8.3 core does: ux_fluid_ll_tune.h; not measured on 2.8.1).
unsigned g_mixed=2;
// The fog (the two fluids with a limit of 32,767) rests four layers deep at 1.5 to 1.9 times its rest density, 60 to 90
// neighbours for a particle, and more where it is added. With the solver's 24 the pressure pointed one way
// (ux_fluid_contract.h, min_neighbours): in the benchmark the fog slid along the floor and left through the walls.
// Two tests on the 2.8.1.33 core with the census's fog settings (2026-12-18), 4,800 particles each:
// - a 12 m room, from a resting lattice. From 64 neighbours up the layer stands as the core's (top at 1.4 m against 1.3 to
//   1.4; the lighter fog needs 96: 2.9 m against 2.8).
// - a corridor 4 m wide with 13 particles a step added at its closed end, the core on fixed 8 ms steps. After 2,000 steps
//   the core's fog has its middle 4.0 m and its front 13.7 m down the corridor and stands 2.4 m high. 96 neighbours at the
//   solver's 30 Hz: 7.9 m, 20.6 m and 1.9 m, a thinner fog that runs twice as far (the 33 ms tick overshoots the pressure).
//   128 at 60 Hz: 5.6 m, 14.0 m and 2.4 m. 192 at 125 Hz is closer still (4.9 m, 12.8 m, 2.5 m) at twice the time.
// - the same corridor stepped as the game steps it (one step of the frame's length, see core_clock below), 1,625 particles a
//   second, after 16 s at 144 frames a second: the core 4.3 m, 14.2 m, 2.4 m; ours 5.8 m, 14.3 m, 2.4 m. At 57 frames a
//   second: the core 5.1 m, 15.7 m, 2.3 m; ours 6.6 m, 18.1 m, 2.1 m. The lighter fog at 144: 7.6 m, 26.9 m, 4.5 m against
//   our 11.1 m, 27.6 m, 3.8 m. Ours runs a little further and lower in every case.
// A step of the corridor costs 1.1 ms at 128 / 60 Hz (0.8 at 96 / 30 Hz, 2.0 at 192 / 125 Hz); the core takes 16.8 ms.
// In the game the fog still spread faster and thinner than the core's. A trace of the benchmark (docs/TRACE_REPLAY.md,
// ux_trace_replay_asylum.exe; 2026-12-18) showed why, each cause checked on the 2.8.1.33 core with a small SDK program:
// - The game adds the heavy fog 1,024 and 1,400 particles at a time into a slab of 2 x 2 x 0.4 m, forty times the rest density:
//   340 to 620 neighbours each. With 128 the pressure pointed one way again and threw the slab apart at the motion limit.
//   With all of them a block at half the rest spacing expands as on the core to four digits (density 5,955 on both; 4,846
//   with 128). So the limit is 1,024: the lists take 16 MB for a fluid while its particles are that close, and the step
//   in which the second batch lands took 37 ms in the replay against 12.
// - Triangles: with the default test a particle near a sloped mesh floor was lifted 2 to 5 m along the slope's normal, fell
//   back through the fog and was lifted again (250 of 2,048 were in the air at any time). strict_triangles ends it.
//   one_sided_triangles is not for Asylum: the light fog fell through its floor.
// - friction_per_step: the settled fog crept at twice the core's speed (VisualConfig::friction_per_step).
// - static_friction: both fogs have a static friction of 0.05. The core holds the light fog's first batch still (91% of it,
//   under the sideways push of 0.5 m/s2 the game gives every particle every frame) until the second batch lands in it; ours
//   slid at 0.1 m/s from the start (VisualConfig::static_friction).
// With all four, on the trace, the heavy fog's particles are as far from where they were added as the core's for the 29 s
// the benchmark shows it: after 4.3 s the median 2.44 m and the furthest tenth beyond 3.90 m (the core 2.36 and 3.83; before
// 3.93 and 6.72), after 29 s 5.25 and 11.32 m (5.11 and 11.17; before 7.29 and 17.16). The light fog: 85% of the first batch
// held (91%), after 29 s 4.79 and 11.03 m (4.06 and 9.12; before 4.10 and 9.82 with the fog sliding from the start). Still
// different: the core keeps a second layer of the light fog (a tenth of it 0.5 m up) where ours lies flat, and it holds 6%
// of the light fog still where ours holds 12%.
// For experiments: PXPAR_ARKHAM_OWNFLUID_NEIGHBOURS (4..4096), PXPAR_ARKHAM_OWNFLUID_HZ (15..240, the solver's tick),
// PXPAR_ARKHAM_OWNFLUID_TRIANGLES (0 the default test, 1 strict, 2 strict and one-sided) and PXPAR_ARKHAM_OWNFLUID_FRICTION
// (0 once a tick and no static friction, 1 once a step of the game, 2 with static friction).
unsigned g_neighbours=1024; float g_hz=60; int g_tris=1,g_friction=2;
// As Arkham City's: the game's own friction and restitution, and its motion limit as a speed. The large collision distances
// need the collision cell cache (a query read 1,085 grid cells without it), so the fast paths are on by default.
void tune(Config& c,const void*) {
    if (c.method==MIXED) { c.mixed_interacts=g_mixed!=0; c.mixed_alternate=g_mixed==2; }
    c.visual.limit_speed=true;
    c.visual.friction_per_step=g_friction!=0; c.visual.static_friction=g_friction>=2;
    c.visual.min_friction=0;
    c.visual.max_restitution=1;
    c.visual.neighbours=c.visual.min_neighbours=g_neighbours;
    c.visual.strict_triangles=g_tris>=1; c.visual.one_sided_triangles=g_tris>=2;
    if (g_hz>0) { c.visual.hz=g_hz; c.visual.slow_hz=g_hz*.5f; }
}
// The 2.8.4 slots of getNbForceFields and getForceFields, which the three cores have (two field reads each). Force fields are
// not sampled for our fluids on 2.8.1 yet: the log says how many a scene holds when a fluid is created, at most ten times.
void note_fields(void* scene) {
    static LONG said=0; static unsigned most=0;
    unsigned n=0;
    __try { n=call<unsigned>(scene,16); } __except(EXCEPTION_EXECUTE_HANDLER) { return; }
    if (n<=most || n>4096 || InterlockedIncrement(&said)>10) return;
    most=n;
    logf_("par/arkham/ownfluid: the scene %p holds %u force fields; the unified core does not apply them to its fluids on 2.8.1",scene,n);
}
// The stock 2.8.x slots; a shape with NX_SF_DISABLE_RESPONSE lets the fog through, as on these cores (Slots::no_response_passes).
scene_link::Slots link_slots() { scene_link::Slots s; s.no_response_passes=true; return s; }
const GameAdapter adapter={
    "par/arkham/ownfluid","PXPAR_ARKHAM_OWNFLUID","PXPAR_ARKHAM_OWNFLUID_SNAPSHOT","PXPAR_ARKHAM_OWNFLUID_VISUAL",
    127,140,142,5,3,78,link_slots(),requested,takes,after_step,counts,
    "PXPAR_ARKHAM_OWNFLUID_FAST",nullptr,tune,false,nullptr,nullptr,true,
    true     // core_clock: the game sets the scene's maxTimestep before each simulate, with maxIter 1
};
} // namespace asylum
