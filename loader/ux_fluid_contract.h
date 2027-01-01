// UnhobbleX own fluid, part 1 of 4: the contract.
//
// What the game and the simulation hand each other, in the 32-bit layouts PhysX 2.x uses: particle buffers, id lists, packets
// and update requests, and the settings of one fluid (Config). Nothing here knows the method table or the descriptor of one
// PhysX version: that is the interface adapter (ux_fluid_nx284.h). Include ux_fluid.h for all four parts.
#pragma once
#if defined(min) || defined(max)
#error "ux_fluid.h: define NOMINMAX before including windows.h"
#endif
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <cmath>
#include <algorithm>

namespace ux_fluid {

struct V3 { float x,y,z; };
inline V3 operator+(V3 a,V3 b) { return {a.x+b.x,a.y+b.y,a.z+b.z}; }
inline V3 operator-(V3 a,V3 b) { return {a.x-b.x,a.y-b.y,a.z-b.z}; }
inline V3 operator*(V3 a,float s) { return {a.x*s,a.y*s,a.z*s}; }
inline float dot(V3 a,V3 b) { return a.x*b.x+a.y*b.y+a.z*b.z; }
inline V3 cross(V3 a,V3 b) { return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x}; }
inline float len(V3 a) { return std::sqrt(dot(a,a)); }
inline V3 vmin(V3 a,V3 b) { return {std::min(a.x,b.x),std::min(a.y,b.y),std::min(a.z,b.z)}; }
inline V3 vmax(V3 a,V3 b) { return {std::max(a.x,b.x),std::max(a.y,b.y),std::max(a.z,b.z)}; }
inline float clampf(float v,float lo,float hi) { return v<lo?lo:v>hi?hi:v; }

// ---- 32-bit PhysX 2.8.4 ABI (sizes and descriptor offsets are checked against sdk284 by minisim/ux_fluid_test.cpp) -------------
struct ParticleData {
    uint32_t* count; float *pos,*vel,*life,*density; uint32_t *id,*flags; float* normal;
    uint32_t pos_stride,vel_stride,life_stride,density_stride,id_stride,flags_stride,normal_stride; const char* name;
};
struct IdData { uint32_t* count; uint32_t* ids; uint32_t stride; const char* name; };
struct Packet { V3 minimum,maximum; uint32_t first,count,id; };
struct PacketData { Packet* packets; uint32_t* count; };
struct UpdateData { uint32_t force_mode,count; float* force; uint32_t *flags,*ids; uint32_t force_stride,flags_stride,ids_stride; };
struct Plane { V3 n; float d; };                   // NxPlane: n.x + d = 0 (shape planes in World use n.x = d, like NxPlaneShapeDesc)
struct GroupsMask { uint32_t bits[4]; };
static_assert(sizeof(ParticleData)==64 && sizeof(IdData)==16 && sizeof(Packet)==36 && sizeof(PacketData)==8 && sizeof(UpdateData)==32,
              "32-bit PhysX ABI");

// MIXED: NX_F_MIXED_MODE (Last Light's main fluid). Its particles interact only if Config::mixed_interacts (Fluid::interacting).
enum : uint32_t { SPH=1, NO_INTERACTION=2, MIXED=4, COLLIDE_STATIC=1, COLLIDE_DYNAMIC=2 };
enum : uint32_t { FF_DISABLE_GRAVITY=1u<<1, FF_TWOWAY=1u<<2, FF_ENABLED=1u<<3, FF_HARDWARE=1u<<4, FF_PRIORITY=1u<<5, FF_PROJECT=1u<<6 };
enum : uint32_t { FP_STATIC=1u<<0, FP_DYNAMIC=1u<<1, FP_SEPARATED=1u<<2, FP_MOTION_LIMIT=1u<<3 };
enum : uint32_t { FP_DELETE=1u<<0 };
enum : uint32_t { FORCE=0, IMPULSE, VELOCITY_CHANGE, SMOOTH_IMPULSE, SMOOTH_VELOCITY_CHANGE, ACCELERATION };

struct VisualConfig {
    bool enabled=false;                         // loader enables this for its own Mode 3 fluids only
    // Cheaper packets and publishing: a packet's rows keep the order they had instead of going by particle number, and are
    // regrouped only when a particle changed cell. Off: rows in the order the 2.8.4 core gives them. (In enabled's padding.)
    bool lean=false;
    float hz=30,slow_hz=15,budget_ms=6,fresh_time=1.2f,sleep_delay=.35f;
    uint32_t sph_limit=4096,neighbours=24;
    // Below: past the bytes a UXR2 replay snapshot holds (kSnapshotConfigBytes), so a snapshot gives them their defaults.
    // Static contacts: friction at least min_friction, restitution at most max_restitution (BL2's goo settles with both at .15).
    // limit_speed: the motion limit per tick is scaled by tick / the game's step, so the fastest speed in m/s stays the game's
    // when the visual tick is slower than its step (off: the limit is per tick, which at 30 Hz halves a 60 Hz game's top speed).
    float min_friction=.15f,max_restitution=.15f; bool limit_speed=false;
    // strict_triangles: collision against triangles counts a particle behind a triangle's plane as inside it only where it is over
    // the triangle (World::deepest's strict). Off, a particle that falls into a mesh floor in one tick can be pushed out along the
    // floor's normal by its distance to a neighbouring triangle's edge, tenths of a metre, and is then held there as grounded.
    bool strict_triangles=false;
    // one_sided_triangles: a level triangle collides from its front only (the side its winding faces), as the core's meshes do for
    // fluids: a particle more than the collision distance behind it passes. Last Light adds explosion debris 0.4 m under its floor
    // and the core lets it fly up through; two-sided, ours kept it under the floor until it fell out of the level.
    bool one_sided_triangles=false;
    // pass_from_inside: a still surface a particle's middle is already behind or inside of does not stop it: it flies out of it and
    // only then can touch it. What the core does (Mirror's Edge and Borderlands 2's replays, 2026-12-19): Borderlands 2 adds half of
    // its goo up to 0.2 m under a floor's surface, moving up; two-sided, the floor held it down and it fell out of the level. Goes
    // further than one_sided_triangles, which still lifts what is within the collision distance behind a triangle, and holds for
    // still boxes and convexes too. core_contacts always works this way.
    bool pass_from_inside=false;
    // bounce_speed: above 0, a particle older than fresh_time that meets a floor faster than this (m/s along the normal) still
    // rebounds with the static restitution; slower contacts get none, so resting particles stay calm and fall asleep. 0: old
    // particles never rebound from floors (BL2's goo). Last Light's debris lands after fresh_time and bounces half a metre on the core.
    float bounce_speed=0;
    // limit_step: the game's step that limit_speed's motion limit is per, in seconds. The host reads it from the scene's timing
    // (NxScene::getTiming): fixed timing, maxTimestep, whatever the frame time; unreadable, 1/60. 0: the dt simulate is given,
    // right under variable timing, where the core takes one step of that length.
    float limit_step=0;
    // min_neighbours: the neighbour limit never goes below this, whatever the time budget says (0: no floor). A detailed particle
    // keeps the first `neighbours` it finds, and the search goes through the grid from one corner, so a particle with more than
    // that sees one side only: its pressure then points one way and the whole fluid drifts. Thin liquids stay under the limit;
    // Arkham Asylum's fog (kernel 2, stacked four layers deep at 1.5 to 1.9 times the rest density) has 60 to 90 neighbours.
    uint32_t min_neighbours=0;
    // friction_per_step: a contact takes the friction once for every step of the game the tick spans (limit_step, as for
    // limit_speed): the share of sliding speed kept is (1 - friction) to the power tick / step. Off: once a tick. The core takes
    // it once a step, so a particle the solver updates every second frame (slow_hz) kept its sliding speed twice as long and
    // crept twice as fast under the same push: Arkham Asylum's settled fog, friction 0.2, at 0.2 m/s against the core's 0.1.
    bool friction_per_step=false;
    // static_friction: the fluid's static friction for static shapes (Config::sfric_static) holds a particle on a static shape
    // while its speed along the surface is below the friction times the speed it presses on the surface with. Measured on the
    // 2.8.1 core (one particle on a box, pushed harder until it slides; 30 to 114 steps a second, friction 0.01 to 0.05, damping
    // 0.25 to 2, with and without gravity): it slides once its speed along the surface exceeds
    //     friction * a * (1 - damping * step) / damping,   a: its acceleration into the surface
    // which is the friction times the speed a particle settles at when it accelerates into the surface every step and the
    // contact never takes that speed away. So the solver keeps that pressing speed per particle (VisualState::press): the
    // speed of the impact at first, then (press + a * tick) * (1 - damping * tick) for each further tick in contact. Arkham
    // Asylum gives both its fogs 0.05: a resting particle of the light fog (acceleration 6, damping 0.5) stays put below
    // 0.6 m/s, while the game pushes it sideways with 0.5 to 2.8 m/s2 every frame. Off: static friction is ignored.
    // The same test on the core: a particle landing at 4.57 m/s is held with 0.18 m/s along the floor and slides with 0.37
    // (0.05 * 4.57 = 0.23); one sliding in contact is held again at 0.6 m/s. In a crowd the core holds far fewer than that
    // rule alone would (Asylum's benchmark: 91% of the light fog's first, sparse batch lies still; once the second batch has
    // landed in it, 5%), so a particle that a neighbour's pressure acted on this tick starts again from this tick's own
    // pressing speed, a * tick. That part is fitted to the benchmark's trace, not measured on a single particle.
    bool static_friction=false;
    // sliding_steps: a particle that was in contact last tick and slides on a static shape moves as the core's does over the steps
    // the tick spans: in each step it speeds up, moves, and only then loses the friction's share. One long step with the friction
    // at its end (friction_per_step alone) creeps a third too far on two steps with friction 0.5. Alice: Madness Returns' goo
    // (friction 0.5) keeps creeping down into the Ruin's bowl at 0.1 m/s.
    bool sliding_steps=false;
    // sleep_speed: a resting particle falls asleep below this speed (m/s). 0: one rest spacing a second, which for coarse fluids
    // is faster than the core's slow creep (Alice's goo: 0.16 m/s against 0.1), so sleep froze it.
    float sleep_speed=0;
    // max_ticks: a simulate longer than one tick (1 / hz) is stepped in up to this many ticks. 1: in one, whatever its length (up
    // to 1/15 s). The core splits such a frame into steps of its own; one long step spreads dense goo further than two short ones.
    uint32_t max_ticks=1;
    // reuse_reach: a grounded particle keeps its floor's plane, and skips the triangles, until it has slid this far (m). 0: half a
    // rest spacing, centimetres for goo. Glass shards and debris do not act on each other and the games give them a spacing of 0.3
    // to 1.3 m, which says nothing of their size: they ran on past the edge of what they lay on.
    float reuse_reach=0;
    // friction_once: a fast particle is tested against the level up to three times a tick, and every test that touches charges the friction
    // again. On: once a tick, as the core charges it once a step. Mirror's Edge's glass roof (friction 0.01 a step, 60 steps/s): the
    // game's shards slide down it at 23 m/s, ours crept at 8.5.
    bool friction_once=false;
    // show_now: a particle that ticked at this fetch is shown where it is, not on its way there from where it was shown last. With a
    // tick per fetch the way there only put it one step behind (0.4 m for a shard at 25 m/s).
    bool show_now=false;
    // core_contacts: a contact as the core's own fluids have it, read off a replay of Mirror's Edge's flyby on its 2.8.0 core (2026-12-19;
    // with it our shards keep within a millimetre of the core's down 25 m of wall). start: where the particle is, v: its speed, v': its
    // speed after this step's gravity, pushes and damping; friction and restitution are the fluid's, relative to the surface's speed.
    //   No contact at start + v' dt: it goes there.
    //   Closer than one collision distance to touching: along the surface v' with the friction, away from it the rebound of v (not of v',
    //     and 0 if v already points away), and it goes to start + (that) dt. So a shard comes to rest: gravity alone gives no rebound.
    //     What it touched at start counts even where the target is past that surface's edge. A box counts as near only if the particle
    //     touches it at start or did one step earlier. A force field's push (field_tick) counts as part of v here.
    //     Static friction acts here and nowhere else: if this step changed the speed along the surface (v' - v) by less than the static
    //     friction times its change along the normal, the speed along the surface becomes 0. With gravity alone any static friction
    //     stops a particle dead, however fast it was and however hard a field pulls it sideways: Borderlands 2's chips (0.65, no damping)
    //     stop where they land, and a singularity grenade moves only those it lifts. Measured on Borderlands 2's 2.8.4.6 core with single particles at
    //     0.002 to 10 m/s, friction 0.005 to 0.65, damping 0 to 2, fields of 1 to 100 m/s2 (2026-12-19).
    //   Further away (it was fast): reflect v'. Where its middle stays outside it is put on the surface below the target; where its middle
    //     would go in, a box puts it on the surface where it goes in, and at a mesh or a convex it stays at start for this step.
    //   start is inside something that can move: out through the side nearest to start; v' is reflected if it points in, else kept.
    //   start is inside something still: that does not count until the target is outside it again.
    //   start touches nothing and is yet behind the contact (it fell past an edge): the target, pushed out along the contact's normal.
    // Off: the particle goes to its target, is pushed out of what it touches there along the contact's normal, and v' is reflected.
    bool core_contacts=false;
    // With core_contacts: the two rules the 2.8.0 cores do not have yet (both of Mirror's Edge's, single particles, 2026-12-19): there
    // static friction does nothing and a box is near like any other shape. Held by static friction, the window's shards stayed on ledges
    // that the game's slide off.
    bool core_280=false;
    // free_start: the first particles of a fluid that had none pass moving shapes for this many ticks. The core finds which of them a
    // new packet of particles may touch later: the first window's glass, spawned inside the pane, moves two steps by its own speed
    // and leaves on the side it flies to; with collisions at once a third of it was thrown back through the pane.
    uint32_t free_start=0;
};
// The visual solver for particles that do not act on each other, as single pieces: Mirror's Edge's glass, Borderlands 2's chips and
// sparks. What it derives from the rest spacing (above, and sleep_speed) suits goo; here it left shards asleep in the air at
// 1.2 m/s. A tick per fetch up to 240 a second, the fluid's own friction and restitution for as long as a piece lives.
inline void single_pieces(VisualConfig& v) {
    v.hz=240; v.slow_hz=60; v.min_friction=0; v.max_restitution=1; v.bounce_speed=.02f; v.sleep_speed=.05f; v.reuse_reach=.02f;
    v.friction_per_step=true; v.friction_once=true;
    v.show_now=v.core_contacts=true; v.free_start=2;
}
struct Config {
    uint32_t max_particles=32767,reserve=0,packet_mult=16,method=SPH,collision_method=COLLIDE_STATIC|COLLIDE_DYNAMIC,
             flags=FF_ENABLED;
    float rest_ppm=50,rest_density=1000,kernel_mult=2,motion_mult=3.6f,coll_dist_mult=0.1f,stiffness=20,viscosity=6,surface=0,
          damping=0,fade_in=0;
    V3 ext_acc{0,0,0}; Plane projection{{0,0,1},0};
    float rest_static=0.5f,dfric_static=0.05f,sfric_static=0,attr_static=0,rest_dyn=0.5f,dfric_dyn=0.5f,sfric_dyn=0,attr_dyn=0,
          response=0.2f;
    uint16_t group=0,ff_material=0; GroupsMask groups{};
    ParticleData initial{},write{}; IdData deletion{},creation{}; PacketData packets{};
    // Not in the descriptor: the scene's gravity, the SDK's NX_CONSTANT_FLUID_MAX_PACKETS and how many threads to use (0 = auto).
    V3 gravity{0,0,-9.81f}; uint32_t max_packets=924; unsigned threads=0;
    float max_step=2/60.f;      // simulated time per step at most: below 30 fps the fluid runs slower instead of costing more
    VisualConfig visual{};
    bool mixed_interacts=false;  // method MIXED: false steps it as no interaction (what both solvers did before), true as SPH
    // With mixed_interacts: particle forces on alternate steps only, as the 2.8.3.43 core runs NX_F_MIXED_MODE (its steps 1, 3, 5
    // get them, 2, 4, 6 not). The comparison solver alternates its 1/60 s substeps, the first with forces, the parity kept from one
    // step to the next. The visual solver weighs them by one half on every tick: a 1/30 s tick spans one core step with them and
    // one without, and a slower tick as many of each, so that is the core's impulse per tick without its pulses.
    bool mixed_alternate=false;
    // Particles add() takes between two steps, at most; 0 (the default): no limit, as before. The 2.8.3.43 and 2.8.4.6 cores
    // take 4096 adds between two of their steps (their waiting list) and refuse the rest: one add of 20,000 into a fresh fluid
    // gives 4096, and an add in the frame a 4096-particle chunk went in gives none. Counted from a step's start (begin_flight,
    // or step() outside a flight); initial particles do not count. Last Light's adapter sets 4096 (par_ll_ownfluid.cpp tune).
    uint32_t add_cap=0;
    // Priority mode's cull takes whole births: the oldest particles that share one time of birth leave together. Seen in a trace of
    // Alice's 2.8.4.4 core (30 s of life, 150 to 350 added at once, reserve 1,000 of 13,000): with an excess of 577 over the births
    // 400, 150 and 150 it removed 550 and then 150; with 162 over a birth of 900, all 900. Off: exactly the excess leaves.
    bool recycle_births=false;
};
// What a UXR2 replay snapshot holds of a Config (the host's dump, the census, ux_fluid_test replay): the bytes up to the fields
// added after it, which a reader leaves at their defaults. Writers write exactly this many so the format stays UXR2.
const size_t kSnapshotConfigBytes=372;
static_assert(offsetof(Config,visual)+offsetof(VisualConfig,min_friction)==kSnapshotConfigBytes,"UXR2 snapshot layout");

// Reads a T at a byte offset of a block that may not be aligned (a descriptor of the game's).
// (int)std::floor(x) without the library call a 32-bit build makes for it: the same value for every x.
inline int ifloor(float x) { const int i=(int)x; return i-(int)((x<(float)i)&(i!=(int)0x80000000)); }
template<class T> T at(const void* p,unsigned off) { T v; memcpy(&v,(const char*)p+off,sizeof(T)); return v; }

} // namespace ux_fluid
