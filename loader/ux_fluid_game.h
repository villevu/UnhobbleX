// UnhobbleX own fluid: the game adapter, what one game supplies to the shared host (ux_fluid_host.inl).
//
// The host puts our fluids into a running game and hands them back to its PhysX core, with the same code for every game.
// Whatever is true of one game or of one build of its core only reaches the host through this table: where the scene's and
// the SDK's methods sit, how to look inside the core's own fluid object, which fluids to take and when, and the names the
// game's switches and log lines carry. A game's .cpp fills one GameAdapter, includes the host and passes the table to
// host_install; Borderlands 2's is the first.
#pragma once
#include "ux_scene_link.h"                     // and through it ux_fluid_contract.h (Config)

namespace ux_fluid {

class Fluid;
struct GameAdapter {
    const char* log;                          // what every log line of the host starts with, before ": "
    const char* env_arm;                      // environment switch that arms the host when it is 1
    const char* env_snapshot;                 // environment switch: 1 writes the replay snapshot (development only)
    const char* env_visual;                   // environment switch: 0 gives new fluids the comparison solver, not the visual one
    unsigned scene_release_fluid;             // method number of NxScene::releaseFluid in this game's core
    unsigned scene_simulate;                  // method number of NxScene::simulate
    unsigned scene_fetch;                     // method number of NxScene::fetchResults
    unsigned sdk_release_scene;               // method number of NxPhysicsSDK::releaseScene
    unsigned sdk_get_parameter;               // method number of NxPhysicsSDK::getParameter
    unsigned param_max_packets;               // the parameter to ask it for the packet limit (NX_CONSTANT_FLUID_MAX_PACKETS)
    scene_link::Slots link;                   // the scene, actor and shape method numbers the scene link reads the level with
    bool (*requested)();                      // true while the mode that runs our fluids is selected
    bool (*takes)(const void* desc);          // true if a fluid created from this descriptor in that mode becomes ours
    int (*core_in_step)(void* native);        // probe of the core's fluid: 1 a step is in flight, 0 none, -1 unreadable; null: no probe, as -1
    int (*core_counts)(void* native,uint32_t out[4]);   // probe: particles, waiting adds, id map, low-level; 0 unreadable; null: no probe, as 0
    const char* env_fast;                     // environment switch, or null: 1 turns on the collision cell cache and lean packets
    const char* env_hide;                     // environment switch, or null, for timing only: 1 simulates but shows the game nothing, 2 adds nothing
    // Or null: called by host_create for each fluid it takes, after from_desc and after visual.enabled/lean are set, with the
    // game's own descriptor, so the game can adjust that fluid's Config (mixed_interacts, the visual solver's tunables ...).
    void (*tune)(Config& c,const void* desc);
    // True for a game whose core runs its whole step inside NxScene::simulate, on the calling thread, and which fetches right after
    // (Last Light: 1.4 to 3.7 ms in the call): our steps are launched before the core's call, to run beside it, where a launch after
    // it has the fetch wait for all of them. False (Borderlands 2, whose simulate only starts the core's thread): the core goes first.
    bool core_steps_in_simulate;
    const char* env_launch_late;              // environment switch, or null, for timing only: 1 launches after the core's call all the same
    void (*after_visual_tick)(Fluid&);          // optional, scene thread after a completed fetch, before the next flight
    bool fast_by_default;                      // enable both fast paths unless env_fast is explicitly set to 0
    // True: the scene's timing is read at every simulate. Under fixed timing our fluids then get at most maxIter x maxTimestep of
    // time from that simulate, as the core's do, and VisualConfig::limit_speed's motion limit is per that maxTimestep. For a
    // game that sets the timing before each simulate (Arkham Asylum). False or left out: the simulate's own time, and the
    // maxTimestep read when the scene's first fluid was created.
    bool core_clock;
    // Optional: called once for every simulate of a scene, at its first fetch, on its thread, with our fluids that stepped (none: n is
    // 0), each with its Fluid::field_acceleration to fill (empty when called) for the next step. For a game whose force fields last a
    // few frames (Borderlands 2's explosions): they act on our particles when and as long as they do on the core's (Fluid::field_tick).
    void (*step_fields)(void* scene,Fluid* const* fluids,unsigned n);
};

} // namespace ux_fluid
