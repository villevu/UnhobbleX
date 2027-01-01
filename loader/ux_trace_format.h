// ux_trace_format.h - a fluid trace: everything a game asked of PhysX's fluids during one run, in the order the core saw it.
//
// The census records it (loader/par_census.cpp, the line "trace" in par_census.txt or PXPAR_CENSUS_TRACE=1) and
// minisim/ux_trace_replay.cpp plays it back offline, into the real PhysX core or into UnhobbleX's unified core, so a fluid
// change can be tried on a whole recorded run in a minute instead of a new game run. docs/TRACE_REPLAY.md describes both.
//
// The file: the 8-byte header {"UXT1", version}, then records {u8 type, u32 payload bytes, payload}. A reader skips a type it does
// not know and stops cleanly at a record the file ends in the middle of (a game closed by force).
// Order: records are written under one lock in the order the calls reached the core, across all the game's threads. SIMULATE comes
// before the core's simulate call, FETCH after a fetchResults that completed; an add or update made between them is held by the core
// until that fetch, and a replay that keeps the order gets the same result.
// Ids: every scene and fluid gets a small number of the recorder's own (pointers are reused by the game); the particle ids in ADD,
// UPDATE and OBSERVE are the ones the game was given. A replay matches them to its own engine's by birth: the k-th particle born
// into a fluid in the trace (ADD ids, then BORN ids, in record order) is the k-th born in the replay, found the same way.
#pragma once
#include <cstdint>

namespace ux_trace {

const char kMagic[4]={'U','X','T','1'};
const uint32_t kVersion=1;
const uint32_t kDescBytes=0x140;   // NxFluidDescBase of the 2.8 headers up to and with flags (ux_fluid_nx284.h, d_flags=0x13C)

enum Type : uint8_t {
    SCENE=1,      // SceneHead: a scene seen for the first time (gravity and timing, read before its first simulate)
    WORLD=2,      // WorldHead + verts + tris + shapes: what a fluid collision group of a scene can hit, static shapes only. Written at
                  // the group's first fluid, and again after a fetch whenever the static level changed (a level streamed in or out): a
                  // later WORLD of the same scene and group (with arrays) replaces the earlier one, its heightfields and convexes too
    FLUID=3,      // FluidHead: a fluid, as created (the game's descriptor) or adopted (created before the recorder saw it)
    RELEASE=4,    // u32 fluid
    SIMULATE=5,   // SimHead
    FETCH=6,      // FetchHead: a fetchResults that completed; OBSERVE records of that scene's fluids follow
    ADD=7,        // AddHead + the game's buffers + the ids the new particles got
    UPDATE=8,     // UpdateHead + buffers
    REMOVE_ALL=9, // u32 fluid
    SET=10,       // SetHead: a setter the game called on a fluid
    OBSERVE=11,   // ObserveHead + rows: what the game read back after a fetch
    NOTE=12,      // text (the recorder's notes: unsupported calls, its own faults)
    SCENE_GONE=13,// u32 scene: the game released the scene (its fluids with it); a later scene may get its address
    BORN=14,      // u32 fluid, u32 n, u32 ids[n]: particles whose ids the game first saw in its rows at this fetch (an add made while the
                  // core was stepping is held until the fetch), in row order. With the ids an ADD lists, a fluid's births in order.
    SCENE_SET=15, // SceneHead: the scene's gravity or timing changed (setGravity, setTiming); read before each simulate, written
                  // only when it differs (Last Light sets maxIter 2 after its first simulate: a replay without it drops steps)
    DYN=16,       // DynHead + nchanged x {u32 key, ShapeRec} + nremoved x u32 key: the moving shapes a world's group hits, as they stand
                  // after a fetch (world space, as the scene link reads them: sphere, box, capsule, a convex as its world bounds). Written
                  // after the FETCH of the step that moved them, only what changed; key: the game's shape. A replay moves kinematic
                  // stand-ins there during that same step (moveGlobalPose before its simulate).
    DYNHULL=20,   // DynHullHead + nverts x V3f + ntris x 3 u32: the hull of a moving convex, before the DYN record that first holds its key
                  // (and again if the key's hull changes; nverts 0: the key is no convex any more). The DYN record's box is the hull's own
                  // oriented box, and the vertices are in that box's frame. A trace without these (before 2026-12-19) has bounds only.
    FLUIDWORLD=21,// FluidWorldHead: the world a fluid collides with, when it is not the one its collision group names: two fluids of one
                  // group whose groups masks meet different shapes (Unreal Engine 3). key: the group field of that world's records; 32 and
                  // up are no collision groups, only names. Comes after the fluid's FLUID record, and again if its world changes. A
                  // trace without these (before 2026-12-19) ignored groups masks: its worlds hold shapes the fluids do not meet.
    SCENEFILTER=22,// SceneFilterHead: the scene's groups mask filter (NxScene::setFilterOps and the rest), at the first fetch and when it changes
    FIELDMASK=23, // FieldMaskHead: a force field's groups mask, before the FIELDS record that first has its key (and when it changes)
    FIELDS=19,    // FieldsHead + changed x FieldRec + removed x u32 key: the scene's force fields that changed since the last one, read just
                  // before a simulate (written before its SIMULATE record), on the layouts that read them (Alice's 2.8.4.4); linear kernels, and the
                  // game's own ones as a KERNEL record: FieldRec::kernel then starts with kCustomKernel and the record's id (both u32)
    KERNEL=24,    // KernelHead + n^3 x V3f + nprobes x {V3f position, velocity, force}: a force field kernel that is game code (Borderlands 2's
                  // explosions and vortexes), as what it answers: on a grid over -reach..reach of the field's space at velocity 0 (x fastest),
                  // and at some points and speeds in between. Before the FIELDS record that first names it
    CONVEX=18,    // ConvexHead + hull: a static convex shape of a world (after its WORLD record), on the layouts that read them: cooked again
    HEIGHTFIELD=17, // HeightFieldHead + rows x cols u32 samples (NxHeightFieldSample, as saveCells gives them): a static heightfield of a
                  // world (after its WORLD record), on the layouts that read them (Alice's 2.8.4.4): a replay builds the very same one
};

struct V3f { float x,y,z; };

struct SceneHead { uint32_t scene; V3f gravity; float max_step; uint32_t max_iter,method; };   // method: NxTimeStepMethod

// Shapes as ux_fluid::Shape holds them (ux_fluid_world.h), written field by field so the file does not depend on that struct.
struct ShapeRec { uint32_t kind; uint32_t drain; V3f a,b,axis[3],half; float radius; };   // kind: 0 plane, 1 sphere, 2 capsule, 3 box
struct HeightFieldHead {
    uint32_t scene; uint16_t group,pad; float pose[12];             // the shape's global pose: row-major 3x3, then the translation
    uint32_t rows,cols,format,flags; float height_scale,row_scale,col_scale,thickness,vertical_extent,edge;
    uint16_t hole_material,high_bits; uint32_t drain;
};
struct ConvexHead {               // CONVEX=18: + nverts x V3f (the shape's space) + ntris x 3 u32: a static convex of a world, after it
    uint32_t scene; uint16_t group,pad; float pose[12]; uint32_t nverts,ntris,drain;
};
struct FieldShape { uint32_t type; float pose[12]; float dims[3]; };   // NxShapeType (1 sphere, 2 box, 3 capsule); pose: the field's space;
                                                                        // dims: box half extents, sphere radius, capsule radius and height
struct FieldRec {
    uint32_t key; float pose[12]; uint32_t coordinates,fluid_type,flags; uint16_t group,variety;
    float kernel[37];              // NxForceFieldLinearKernelDesc: constant, positionMultiplier, positionTarget, velocityMultiplier, velocityTarget,
                                   // torusRadius, falloffLinear, falloffQuadratic, noise (the 148 bytes before its name)
    float scale[8];                // the scene's force field scale for this variety and materials 0-7
    uint32_t nshapes; FieldShape shapes[4];   // the include group's shapes (at most 4)
};
struct FieldsHead { uint32_t scene,changed,removed; };
const uint32_t kCustomKernel=0xFFFFCE11u;                                   // no float a game would give a constant: not a number
struct KernelHead { uint32_t id,code,n,nprobes; float reach; uint32_t words[32]; };   // code: its evaluate's address in the game's exe, from
                                                                        // the image's start; words: the kernel object after its counter (the parameters, then whatever follows)
struct SceneFilterHead { uint32_t scene,op[3],want,k0[4],k1[4]; };
struct FieldMaskHead { uint32_t scene,key,mask[4]; };
struct FluidWorldHead { uint32_t fluid; uint16_t key,pad; };
struct DynHullHead { uint32_t scene; uint16_t group,pad; uint32_t key,nverts,ntris; };
struct DynHead { uint32_t scene; uint16_t group,pad; uint32_t changed,removed; };
struct WorldHead {
    uint32_t scene; uint16_t group,same_as;   // same_as: another group of this scene with the same group collision row (its world
                                              // is this one: no arrays follow), or 0xFFFF
    uint32_t row;                             // bit g: getGroupCollisionFlag(group, g)
    uint32_t nverts,nindices,nshapes;         // then V3f verts[nverts], u32 indices[nindices] (3 per triangle), ShapeRec shapes[nshapes]
    float read_ms;
};

// Where each of the game's output buffers sits, relative to the position buffer (the game interleaves them in one array of
// records), so a replay can lay out buffers of the same shape. offset -1: the game did not ask for that buffer.
enum Out : uint32_t { O_POS,O_VEL,O_LIFE,O_DENSITY,O_ID,O_FLAGS,O_NORMAL,O_COUNT };
struct Layout { int32_t offset[O_COUNT]; uint32_t stride[O_COUNT]; uint32_t creation_ids,deletion_ids,packets; };
struct FluidHead {
    uint32_t scene,fluid,adopted;             // adopted: 1 when created before the recorder saw it; the descriptor is then rebuilt from
                                              // the fluid's getters and an ADD with its particles follows
    uint32_t limit;                           // getCurrentParticleLimit at creation
    uint8_t desc[kDescBytes];                 // the descriptor bytes (pointers in it are the game's and mean nothing offline)
    Layout layout; char name[32];
};

struct SimHead { uint32_t scene; float dt; uint32_t ms; };
struct FetchHead { uint32_t scene,frames,ms; };   // frames: frames the game had presented; ms: since the trace started

// Which buffers an ADD or UPDATE carries, tightly packed after the head in this order, each with n entries.
enum AddMask : uint32_t { A_POS=1,A_VEL=2,A_LIFE=4,A_DENSITY=8,A_FLAGS=16 };   // V3f, V3f, float, float, u32
struct AddHead { uint32_t fluid,append_ids,n,mask,added,nids; };   // added: what the core returned; then u32 ids[nids], the ids the
                                                                   // game could see for the new particles (from its rows or id list)
enum UpdateMask : uint32_t { U_FORCE=1,U_FLAGS=2,U_IDS=4 };        // V3f, u32, u32
struct UpdateHead { uint32_t fluid,force_mode,n,mask; };

struct SetHead { uint32_t fluid,slot,bytes; uint8_t arg[16]; };    // the NxFluid slot and its argument bytes (a value, or what a
                                                                   // reference argument points at)

// After a fetch: the game's row count, and every k-th row (all of them when there are few) with position, velocity and the id the
// game read (0xFFFFFFFF when it reads none).
struct ObserveHead { uint32_t fluid,count,n; };
struct Row { V3f pos,vel; uint32_t id; };

} // namespace ux_trace
