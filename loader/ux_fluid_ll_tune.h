// UnhobbleX own fluid: Metro: Last Light's adjustments to each fluid's Config (GameAdapter::tune in par_ll_ownfluid.cpp), here
// so that a replay of a Last Light snapshot (minisim/ux_fluid_test.cpp replay --game ll) steps what the game will run.
#pragma once
#include "ux_fluid_contract.h"

namespace ux_fluid {

// mixed: PXPAR_LL_OWNFLUID_MIXED, 0 none, 1 every step, 2 alternate steps. After from_desc; limit_speed's step (limit_step) is the
// host's to fill from the scene's timing, a replay's from its own.
// - Mixed: the core runs NX_F_MIXED_MODE as SPH on alternate steps (steps 1, 3, 5 get particle forces, 2, 4, 6 none: measured on
//   this core, a 512-particle blob in zero gravity). Stepped as no interaction (0), Last Light's main fluid (viscosity 24) would get
//   no pressure or viscosity at all, loose spray. 1 gives the forces on every step, twice the core's; 2 alternates as the core
//   does (Config::mixed_alternate), the default: beside the core's own fluid on a mesh floor (4800 particles sprayed over 2 s,
//   2026-12-13), 2 comes closest to its median height and speed at 1 and 2 s with either solver (visual: speed 1.46 m/s against
//   the core's 1.74 at 1 s, 1 gives 0.98; comparison: 1.738 against 1.741), and looks as 1 does in the visual solver (the same
//   spread, the same cost). With the comparison solver 1 matches the core's spread better (rms 0.46 m at 5 s, 2 gives 0.41).
// - limit_speed: the game's motion limit is a distance per its step; the first snapshot has particles at exactly 48.00 m/s (0.8 m
//   x 60). Applied per visual tick unscaled, 30 Hz would cap them at 24 m/s; scaled by the frame time, the cap would follow it.
// - Gravity off (types 1 to 3): the visual solver raises static friction to at least .15 per contact for BL2's goo, but smoke type 1
//   has 0.003 and is pushed into ceilings by its own +0.7 m/s2 in y; at .15 it stops drifting along them within a second. Their
//   own friction stays.
// - Restitution: the visual solver caps static restitution at .15 for BL2's goo; here the cap is the fluid's own static
//   restitution where that is higher (the main fluid's 0.5), so fresh spray rebounds off walls as on the core. Settled particles
//   still get none on floors (VisualConfig::fresh_time), so puddles stay calm.
// - strict_triangles: Last Light's floors are triangle meshes, on which the default test kept lifting particles that fell into
//   the floor by tenths of a metre and dropping them again: the fluid never settled (World::deepest).
const unsigned kLlMixedDefault=2;               // PXPAR_LL_OWNFLUID_MIXED when it is not set (or not 0, 1 or 2)
inline void ll_tune(Config& c,unsigned mixed) {
    if (c.method==MIXED) { c.mixed_interacts=mixed!=0; c.mixed_alternate=mixed==2; }
    c.visual.limit_speed=true;
    if (c.flags&FF_DISABLE_GRAVITY) c.visual.min_friction=0;
    c.visual.max_restitution=std::max(.15f,c.rest_static);
    c.visual.strict_triangles=true;
    c.visual.bounce_speed=1;                  // VisualConfig::bounce_speed
    c.visual.one_sided_triangles=true;        // VisualConfig::one_sided_triangles
}

} // namespace ux_fluid
