// UnhobbleX own fluid (Mode 3 only): an object the game can call exactly like a PhysX 2.8.4 NxFluid.
//
// The first member is a vtable pointer with the 81 NxFluid slots of the 2.8.4.4 headers (Borderlands 2's 2.8.4.6 core uses the
// same order, see par_bl2_liquid.cpp). Each slot is a __fastcall function with a dummy edx, which is how the loader already
// implements thiscall; methods that return a struct take the hidden return pointer as their first stack argument.
//
// Mode 3's createFluid hook returns this object. Scene hooks step/publish it and a scene link supplies collision geometry.
// The visual solver trades simulation detail for visible particle count; the original solver remains available for comparisons.
//
// Everything a step reads comes from the previous state, and the work is split by particle, so the result does not depend on
// the thread count. It is NOT the PhysX solver: compare it with the native fluid through minisim/ux_fluid_test.cpp.
//
// The parts, each a header that can be read and tested on its own:
//   ux_fluid_contract.h   what the game and the simulation exchange: buffers, ids, packets, one fluid's settings
//   ux_fluid_world.h      the collision world: static triangles and shapes in grids, one query
//   ux_fluid_sim.h        the fluid and its solvers (ux_fluid_visual.inl is the visual one)
//   ux_fluid_pool.h       the worker pool the steps run on; building a level's triangle grid borrows one too
//   ux_fluid_schedule.h   divide that pool between independent effects when there is enough work
//   ux_fluid_nx284.h      the PhysX 2.8.4 interface adapter: descriptor offsets, the 81 method slots, the call count
// This header is all four, with the 2.8.4 table as the one a new fluid gets.
#pragma once
#include "ux_fluid_contract.h"
#include "ux_fluid_world.h"
#include "ux_fluid_sim.h"
#include "ux_fluid_schedule.h"
#include "ux_fluid_nx284.h"

namespace ux_fluid {

inline void** default_table() { return Slots::table(); }

} // namespace ux_fluid
