// Scene link for UnhobbleX's own fluid: reads the collision shapes of a PhysX 2.x scene into a ux_fluid::World.
//
// Raw vtable calls, no SDK headers (normal loader builds have none). Every method number it uses is in one table, Slots, so
// the same code serves each PhysX version. Slots' defaults are the 2.8.4.4 headers' numbers as MSVC lays them out
// (minisim/ux_slots.cpp), checked against Borderlands 2's 2.8.4.6 core by minisim/ux_scene_link_test.cpp. The tables of the
// other cores, 2.7.3 to 2.8.3, are in par_census.cpp and are checked by minisim/census_check.ps1.
// What the fluid collides with, as in PhysX: shapes and actors without collision or fluid collision disabled, triggers and shape
// groups the scene does not let collide with the fluid's group are left out, and so are shapes whose groups mask the scene's filter
// does not let meet the fluid's (Filter); NX_SF_FLUID_DRAIN shapes delete what they touch.
// Static triangle meshes and convexes become triangles. Dynamic spheres, boxes and capsules follow their actor via refresh();
// a dynamic convex is its hull (World::hulls), moved by its pose; a kinematic triangle mesh is not read.
// Heightfields and wheels are not read. Call everything from the thread that steps the scene, never while it simulates.
#pragma once
#include "ux_fluid_world.h"
#include <chrono>
#include <cstring>

namespace scene_link {
using ux_fluid::V3;

struct Slots {
    unsigned scene_gravity=6,scene_group_flag=48,scene_nb_actors=63,scene_actors=64;
    unsigned actor_nb_shapes=19,actor_shapes=20,actor_flag=27,actor_dynamic=29;
    unsigned shape_group=3,shape_bounds=4,shape_flag=6,shape_pose=16,shape_type=23;
    unsigned plane=41,sphere_radius=40,box_dims=40,capsule_radius=41,capsule_height=43,mesh=41,convex=41;
    unsigned mesh_count=2,mesh_format=3,mesh_base=4,mesh_stride=5;
    // NxScene::getTiming(maxTimestep&, maxIter&, method&, numSubSteps*): checked on Borderlands 2's 2.8.4.6 core and Last Light's
    // 2.8.3.43 by ux_scene_link_test.cpp (both below the slot Borderlands 2 adds). Only the own fluid's host asks (Link::timing).
    unsigned scene_timing=83;
    // Groups masks (Filter): NxScene getFilterOps / getFilterBool / getFilterConstant0 / 1 and NxShape getGroupsMask. Checked on every
    // core an adapter runs on by the trace replay's selftest and the wiring test (test_masks). masks=false: not read (2.7.3, where the numbers differ).
    bool masks=true; unsigned scene_filter_ops=59,scene_filter_bool=60,scene_filter_k0=61,scene_filter_k1=62,shape_mask=36;
    // Static heightfields and static convexes as hulls, read only where a layout turns them on (hf_on): the fluid trace's level
    // (par_trace.inl; without it a static convex becomes triangles and a heightfield is skipped). NxHeightFieldShape
    // saveToDesc / getHeightField / getHeightScale / getRowScale / getColumnScale, then NxHeightField saveCells and its getters 3-10, as
    // the 2.8.4.4 headers lay them out (minisim\ux_slots.cpp's method), checked on Alice's 2.8.4.4 core by the trace selftest.
    // True: a shape with NX_SF_DISABLE_RESPONSE is left out. Arkham Asylum's 2.8.1 cores let a fluid through such a shape
    // (ux_me_ownfluid_wiring_test.cpp, UX_TEST_ASYLUM: a particle falls through a static slab of it on each of the three cores).
    // Measured with a static shape only; not measured on the other cores, where such a shape collides as before.
    bool no_response_passes=false;
    // hf_world: a static heightfield's cells become two triangles each in the world the fluid collides with (Alice: Madness Returns).
    bool hf_world=false; bool hf_on=false; unsigned hf_desc=39,hf_field=40,hf_height_scale=41,hf_row_scale=42,hf_col_scale=43;
};
// A static heightfield as the core holds it: enough to build the very same one offline (the trace's HEIGHTFIELD record).
struct HeightField {
    struct { float m[9]; V3 t; } pose; unsigned rows,cols,format,flags; float height_scale,row_scale,col_scale,thickness,vertical_extent,edge;
    uint16_t hole_material,high_bits; bool drain; std::vector<uint32_t> samples;
};
// A static convex as its hull: the vertices and triangles the core keeps (local space) and the shape's pose (the trace's CONVEX record).
struct Hull { struct { float m[9]; V3 t; } pose; bool drain; std::vector<V3> verts; std::vector<uint32_t> tris; };
enum : unsigned { TIMESTEP_FIXED=0,TIMESTEP_VARIABLE=1,TIMESTEP_INHERIT=2 };   // NxTimeStepMethod

// The scene's second collision filter, next to the group table: a fluid (mask a) and a shape (mask b) meet when
// (a op0 K0) op2 (b op1 K1), taken as one bit, equals the scene's filter bool. Unreal Engine 3 sets it on every shape and fluid
// (SWAP_AND: what one is against what the other collides with); without it a fluid hits the blocking volumes its game lets it through
// (Mirror's Edge, 2026-12-19: a box over a whole window front threw the glass back). A scene left as created lets everything meet.
struct Mask {
    uint32_t b[4];
    bool operator==(const Mask& o) const { return !memcmp(b,o.b,sizeof(b)); }
};
struct Filter {
    unsigned op[3]={0,0,0}; bool want=false; Mask k0{},k1{};       // NxFilterOp: AND, OR, XOR, NAND, NOR, NXOR, SWAP_AND
    static Mask apply(unsigned op,const Mask& x,const Mask& y) {
        Mask r; for (int i=0;i<4;++i) { const uint32_t a=x.b[i],c=y.b[i];
            r.b[i]=op==0?a&c:op==1?a|c:op==2?a^c:op==3?~(a&c):op==4?~(a|c):op==5?~(a^c):a&y.b[(i+2)&3]; }
        return r;
    }
    bool passes(const Mask& fluid,const Mask& shape) const {
        const Mask r=apply(op[2],apply(op[0],fluid,k0),apply(op[1],shape,k1)); return ((r.b[0]|r.b[1]|r.b[2]|r.b[3])!=0)==want;
    }
    bool operator==(const Filter& o) const { return !memcmp(op,o.op,sizeof(op)) && want==o.want && k0==o.k0 && k1==o.k1; }
    static bool read(void* scene,const Slots& s,Filter& f);          // false: not read on this core, or no filter (a core with other slots)
};

struct Stats {
    unsigned actors,shapes,planes,spheres,boxes,capsules,meshes,convexes,triangles,dynamic,drains;
    unsigned skipped_flags,skipped_group,skipped_type,dynamic_meshes,heightfields,hulls,skipped_mask;
};
struct Pose { float m[9]; V3 t; };                // NxMat34: row-major NxMat33, then the translation
static_assert(sizeof(Pose)==48,"NxMat34");
inline V3 apply(const Pose& p,V3 v) {
    return {p.m[0]*v.x+p.m[1]*v.y+p.m[2]*v.z+p.t.x,p.m[3]*v.x+p.m[4]*v.y+p.m[5]*v.z+p.t.y,p.m[6]*v.x+p.m[7]*v.y+p.m[8]*v.z+p.t.z};
}
inline V3 column(const Pose& p,int c) { return {p.m[c],p.m[3+c],p.m[6+c]}; }

enum : unsigned { SHAPE_PLANE,SHAPE_SPHERE,SHAPE_BOX,SHAPE_CAPSULE,SHAPE_WHEEL,SHAPE_CONVEX,SHAPE_MESH,SHAPE_HEIGHTFIELD };
enum : unsigned { SF_TRIGGER_ON_ENTER=1,SF_TRIGGER_ON_LEAVE=2,SF_TRIGGER_ON_STAY=4,SF_DISABLE_COLLISION=1u<<4,SF_FLUID_DRAIN=1u<<8,
                  SF_FLUID_DISABLE_COLLISION=1u<<10,SF_DISABLE_RESPONSE=1u<<12,AF_DISABLE_COLLISION=1,AF_FLUID_DISABLE_COLLISION=1u<<3 };
enum : unsigned { ARRAY_TRIANGLES=0,ARRAY_VERTICES=1,FORMAT_FLOAT=1,FORMAT_BYTE=2,FORMAT_SHORT=3,FORMAT_INT=4 };

template<class R,class... A> R call(void* o,unsigned slot,A... a) { return ((R(__thiscall*)(void*,A...))(*(void***)o)[slot])(o,a...); }
inline bool Filter::read(void* scene,const Slots& s,Filter& f) {
    if (!s.masks) return false;
    call<void>(scene,s.scene_filter_ops,&f.op[0],&f.op[1],&f.op[2]); f.want=call<bool>(scene,s.scene_filter_bool);
    call<Mask*>(scene,s.scene_filter_k0,&f.k0); call<Mask*>(scene,s.scene_filter_k1,&f.k1);
    return f.op[0]<=6 && f.op[1]<=6 && f.op[2]<=6;
}

// Whether a force field (2.8.4: NxForceField getGroupsMask 16) and a fluid with this mask (an NxGroupsMask) meet.
template<class M> bool field_meets(const Filter& f,void* field,const M& fluid) {
    static_assert(sizeof(M)==sizeof(Mask),"NxGroupsMask"); Mask a,b; memcpy(&a,&fluid,sizeof(a)); call<Mask*>(field,16,&b); return f.passes(a,b);
}

class Link {
public:
    ux_fluid::World world; Stats stats{}; std::vector<HeightField> heightfields; std::vector<Hull> hulls;   // only with Slots::hf_on
    unsigned build_threads=1;                                       // a large level's triangle grid is built on this many
    float read_ms=0,build_ms=0;                                     // the last full read: taking the geometry, building the grid
    // The fluid group's row of the scene's group collision table, bit g = getGroupCollisionFlag(group, g): the only thing about
    // the group this link reads (add()), so another group with the same row gets the very same world and may share the link
    // (the own fluid's host), when its groups mask too picks the same shapes (serves). sharers: the other groups that do (bit per
    // group), for its log.
    uint32_t row=0,sharers=0;
    static uint32_t group_row(void* scene,const Slots& s,uint16_t group) {
        uint32_t r=0; for (unsigned g=0;g<32;++g) if (call<bool>(scene,s.scene_group_flag,group,(uint16_t)g)) r|=1u<<g;
        return r;
    }
    Link(void* scene,const Slots& slots,uint16_t fluid_group,const Mask& fluid_mask=Mask{}) : scene_(scene),s_(slots),group_(fluid_group),mask_(fluid_mask) {}
    const Mask& mask() const { return mask_; }
    const Filter& filter() const { return filter_; }
    size_t mask_classes() const { return classes_.size(); }
    // Whether a fluid with this groups mask meets exactly the shapes this link holds: the same answer for every shape mask seen so far.
    // A shape with a new mask can change that, so the host asks again after each update.
    bool serves(const Mask& m) const {
        if (!s_.masks || m==mask_) return true;
        for (const MaskClass& c:classes_) if (filter_.passes(m,c.mask)!=c.meets) return false;
        return true;
    }
    void* scene() const { return scene_; }
    uint16_t group() const { return group_; }
    V3 gravity() const { V3 g{0,0,0}; call<void>(scene_,s_.scene_gravity,&g); return g; }
    unsigned nb_actors() const { return call<unsigned>(scene_,s_.scene_nb_actors); }
    // The scene's timing: the step (maxTimestep), the most substeps per simulate and the method (TIMESTEP_*).
    void timing(float& max_step,unsigned& max_iter,unsigned& method) const {
        call<void>(scene_,s_.scene_timing,&max_step,&max_iter,&method,(unsigned*)nullptr);
    }

    // Once per step. Moves the dynamic shapes; when actors were added or released, reads the dynamic ones again, and the static
    // level (above all its triangles, 100 ms for a large BL2 map) only if the set of static actors changed: in combat BL2 adds and
    // removes dynamic actors all the time. A static actor counts as unchanged while its address and shape count are.
    enum Change { refreshed,dynamic_reread,static_reread };
    // seconds: how long the step since the last update took, for the moving shapes' speeds (0: they are left at zero).
    Change update(float seconds=0) {
        // Streaming can replace an actor or a dynamic shape between two fetches without
        // changing the actor count. Never call through a cached shape until its owner
        // and the owner's current shape list have both been checked.
        if (nb_actors()!=actors_seen_ || (actors_seen_ && memcmp(actors_.data(),call<void**>(scene_,s_.scene_actors),actors_seen_*sizeof(void*))))
            return resync();
        for (const Owner& o:owners_) {
            if (call<unsigned>(o.actor,s_.actor_nb_shapes)!=o.count ||
                (o.count && memcmp(shapes_.data()+o.first,call<void**>(o.actor,s_.actor_shapes),o.count*sizeof(void*))))
                return resync();
            if (s_.masks) for (size_t k=o.first;k<o.first+o.count;++k) if (meets(shapes_[k])!=(met_[k]!=0)) return resync();   // a moving shape's mask was changed
        }
        refresh(seconds); return refreshed;
    }
    // After a time without update() (the scene had no fluid of ours, its world was kept): the shapes remembered may be gone,
    // so none of them is asked anything. The actors are read as when their number has changed.
    Change resync() {
        Scan scan=read_actors();
        if (scan.signature!=static_signature_) { read_static(scan); return static_reread; }
        read_dynamic(scan); return dynamic_reread;
    }
    void rebuild() { read_static(read_actors()); }
    template<class Fn> void each_dynamic(Fn fn) const { for (const Dyn& d:dyn_) fn(d.shape,world.shapes[d.index]); }   // the fluid trace (par_trace.inl)
    void refresh(float seconds=0) {                                 // dynamic shapes to their current poses
        for (const Dyn& d:dyn_) {
            ux_fluid::Shape& s=world.shapes[d.index]; const ux_fluid::Shape was=s; s.speed=s.turn=V3{0,0,0};
            if (d.type==SHAPE_CONVEX && s.kind!=ux_fluid::Shape::convex) { float b[6]; call<void>(d.shape,s_.shape_bounds,b); box_from_bounds(s,b); continue; }
            Pose p=pose(d.shape); s.a=p.t;
            if (d.type==SHAPE_CONVEX) { s.a=apply(p,d.centre); for (int c=0;c<3;++c) s.axis[c]=column(p,c); }
            if (d.type==SHAPE_BOX) for (int c=0;c<3;++c) s.axis[c]=column(p,c);
            if (d.type==SHAPE_CAPSULE) { s.a=apply(p,V3{0,-d.half_height,0}); s.b=apply(p,V3{0,d.half_height,0}); }
            if (!(seconds>0)) continue;
            s.speed=(s.a-was.a)*(1/seconds);
            if (d.type==SHAPE_CAPSULE) s.turn=(s.b-was.b)*(1/seconds)-s.speed;
            else if (d.type!=SHAPE_SPHERE) for (int c=0;c<3;++c) s.turn=s.turn+cross(was.axis[c],s.axis[c])*(.5f/seconds);
            if (!(dot(s.speed,s.speed)<kJump*kJump) || !(dot(s.turn,s.turn)<kJump*kJump)) s.speed=s.turn=V3{0,0,0};   // it was put there, it did not go there
        }
        if (!dyn_.empty()) world.moved();
    }

private:
    static constexpr float kJump=60;                                // m/s (and rad/s)
    struct Owner { void* actor; size_t first; unsigned count; };
    std::vector<Owner> owners_;
    std::vector<void*> actors_,shapes_;
    struct Dyn { void* shape; size_t index; unsigned type; float half_height; V3 centre; };   // centre: a convex's, in the shape's space
    struct Scan { std::vector<void*> statics,dynamics; std::vector<uint64_t> signature; unsigned actors=0,skipped=0; };
    std::vector<std::pair<void*,V3>> hull_of_;                      // by World::hulls: the core's convex mesh and the hull's centre in it
    void* scene_; Slots s_; uint16_t group_; unsigned actors_seen_=~0u; std::vector<Dyn> dyn_;
    std::vector<uint64_t> static_signature_; size_t static_shapes_=0; Stats static_stats_{};
    struct MaskClass { Mask mask; bool meets; };
    Mask mask_; Filter filter_; std::vector<MaskClass> classes_; std::vector<uint8_t> met_;   // classes_: each shape mask seen, and whether this link's fluid meets it; met_: by shapes_

    void read_filter() {
        Filter f; if (!s_.masks) return;
        if (!Filter::read(scene_,s_,f)) { s_.masks=false; classes_.clear(); return; }
        if (!(f==filter_)) { filter_=f; for (MaskClass& c:classes_) c.meets=filter_.passes(mask_,c.mask); }
    }
    bool meets(void* shape) {
        if (!s_.masks) return true;
        Mask m; call<Mask*>(shape,s_.shape_mask,&m); for (const MaskClass& c:classes_) if (c.mask==m) return c.meets;
        if (classes_.size()>=256) return filter_.passes(mask_,m);
        classes_.push_back({m,filter_.passes(mask_,m)}); return classes_.back().meets;
    }

    Scan read_actors() {                                           // a few calls per actor: cheap next to reading geometry
        read_filter();
        Scan s; const unsigned n=nb_actors(); void** actors=call<void**>(scene_,s_.scene_actors); actors_seen_=n; s.actors=n;
        actors_.resize(n);
        if (n) memcpy(actors_.data(),actors,n*sizeof(void*));
        for (unsigned a=0;a<n;++a) {
            void* actor=actors[a];
            if (call<bool>(actor,s_.actor_flag,AF_DISABLE_COLLISION) || call<bool>(actor,s_.actor_flag,AF_FLUID_DISABLE_COLLISION)) { ++s.skipped; continue; }
            if (call<bool>(actor,s_.actor_dynamic)) { s.dynamics.push_back(actor); continue; }
            s.statics.push_back(actor);
            // Its address, its shape count and which of its shapes the fluid's mask meets: a game may change a still shape's mask.
            const unsigned ns=call<unsigned>(actor,s_.actor_nb_shapes); uint32_t met=0;
            if (s_.masks && ns) { void* const* shapes=call<void* const*>(actor,s_.actor_shapes); for (unsigned k=0;k<ns;++k) met=met*31+meets(shapes[k]); }
            s.signature.push_back((uint64_t)(uintptr_t)actor<<32|(uint32_t)(ns*0x10001u^met));
        }
        std::sort(s.signature.begin(),s.signature.end());
        return s;
    }
    void add_actor(void* actor,bool dynamic) {
        const unsigned ns=call<unsigned>(actor,s_.actor_nb_shapes); void* const* shapes=call<void* const*>(actor,s_.actor_shapes);
        if (dynamic) {
            owners_.push_back({actor,shapes_.size(),ns});
            if (ns) shapes_.insert(shapes_.end(),shapes,shapes+ns);
            for (unsigned k=0;k<ns;++k) met_.push_back(meets(shapes[k]));
        }
        for (unsigned k=0;k<ns;++k) add(shapes[k],dynamic);
    }
    void read_static(const Scan& scan) {
        using clock=std::chrono::steady_clock; const clock::time_point t0=clock::now();
        world.clear(); dyn_.clear(); heightfields.clear(); hulls.clear(); stats=Stats{}; stats.actors=scan.actors; stats.skipped_flags=scan.skipped;
        for (void* a:scan.statics) add_actor(a,false);
        static_shapes_=world.shapes.size(); static_signature_=scan.signature;
        const size_t nt=world.tris.size()/3; const clock::time_point t1=clock::now();
        if (build_threads>1 && nt>=50000) { ux_fluid::Pool crew(build_threads); world.build(&crew); }   // the frame waits for this
        else world.build();
        read_ms=std::chrono::duration<float,std::milli>(t1-t0).count(); build_ms=std::chrono::duration<float,std::milli>(clock::now()-t1).count();
        stats.triangles=(unsigned)nt; static_stats_=stats;
        read_dynamic(scan);
    }
    void read_dynamic(const Scan& scan) {                          // the static shapes come first in world.shapes and stay
        world.shapes.resize(static_shapes_); world.hulls.clear(); hull_of_.clear(); dyn_.clear(); stats=static_stats_; stats.actors=scan.actors;   // the static shapes stay as they are: moved(), not touch(), below
        owners_.clear(); shapes_.clear(); met_.clear();
        for (void* a:scan.dynamics) add_actor(a,true);
        world.moved();
    }

    Pose pose(void* shape) const { Pose p; call<Pose*>(shape,s_.shape_pose,&p); return p; }
    bool flag(void* shape,unsigned f) const { return call<int>(shape,s_.shape_flag,f)!=0; }
    static void box_from_bounds(ux_fluid::Shape& s,const float* b) {
        s.a={(b[0]+b[3])/2,(b[1]+b[4])/2,(b[2]+b[5])/2}; s.half={(b[3]-b[0])/2,(b[4]-b[1])/2,(b[5]-b[2])/2};
    }
    void add(void* shape,bool dynamic) {
        ++stats.shapes;
        if (flag(shape,SF_TRIGGER_ON_ENTER) || flag(shape,SF_TRIGGER_ON_LEAVE) || flag(shape,SF_TRIGGER_ON_STAY) ||
            flag(shape,SF_DISABLE_COLLISION) || flag(shape,SF_FLUID_DISABLE_COLLISION) ||
            (s_.no_response_passes && flag(shape,SF_DISABLE_RESPONSE))) { ++stats.skipped_flags; return; }
        if (!call<bool>(scene_,s_.scene_group_flag,group_,call<uint16_t>(shape,s_.shape_group))) { ++stats.skipped_group; return; }
        if (!meets(shape)) { ++stats.skipped_mask; return; }
        const unsigned type=call<unsigned>(shape,s_.shape_type); const bool drain=flag(shape,SF_FLUID_DRAIN);
        ux_fluid::Shape s{}; s.dynamic=dynamic; s.drain=drain; const Pose p=pose(shape); float half_height=0; V3 centre{0,0,0};
        switch (type) {
        case SHAPE_PLANE: {                                          // getPlane: n.x = d, like NxPlaneShapeDesc (checked by the test)
            float pl[4]; call<float*>(shape,s_.plane,pl); s.kind=ux_fluid::Shape::plane; s.a={pl[0],pl[1],pl[2]}; s.radius=pl[3]; ++stats.planes; break;
        }
        case SHAPE_SPHERE: s.kind=ux_fluid::Shape::sphere; s.a=p.t; s.radius=call<float>(shape,s_.sphere_radius); ++stats.spheres; break;
        case SHAPE_BOX: {
            V3 h; call<V3*>(shape,s_.box_dims,&h); s.kind=ux_fluid::Shape::box; s.a=p.t; s.half=h;
            for (int c=0;c<3;++c) s.axis[c]=column(p,c);
            ++stats.boxes; break;
        }
        case SHAPE_CAPSULE:
            s.kind=ux_fluid::Shape::capsule; s.radius=call<float>(shape,s_.capsule_radius); half_height=call<float>(shape,s_.capsule_height)/2;
            s.a=apply(p,V3{0,-half_height,0}); s.b=apply(p,V3{0,half_height,0}); ++stats.capsules; break;
        case SHAPE_CONVEX:
            ++stats.convexes;
            if (dynamic && moving_hull(call<void*>(shape,s_.convex),s,centre)) { s.a=apply(p,centre); for (int c=0;c<3;++c) s.axis[c]=column(p,c); break; }
            if (dynamic) { float b[6]; call<void>(shape,s_.shape_bounds,b); s.kind=ux_fluid::Shape::box; box_from_bounds(s,b); break; }
            if (s_.hf_on) { hull(call<void*>(shape,s_.convex),p,drain); return; }
            triangles(call<void*>(shape,s_.convex),p); return;
        case SHAPE_HEIGHTFIELD:
            if ((!s_.hf_on && !s_.hf_world) || dynamic) { ++stats.skipped_type; return; }
            heightfield(shape,p,drain); return;
        case SHAPE_MESH:
            if (dynamic) { ++stats.dynamic_meshes; return; }            // kinematic: not read (its triangles would never move)
            ++stats.meshes; triangles(call<void*>(shape,s_.mesh),p); return;
        default: ++stats.skipped_type; return;
        }
        if (drain) ++stats.drains;
        if (dynamic) { ++stats.dynamic; dyn_.push_back({shape,world.shapes.size(),type,half_height,centre}); }
        world.shapes.push_back(s);
    }
    void heightfield(void* shape,const Pose& p,bool drain) {
        HeightField h{}; memcpy(&h.pose,&p,sizeof(h.pose)); h.drain=drain;
        alignas(8) unsigned char desc[256]={}; call<void>(shape,s_.hf_desc,(void*)desc);   // NxHeightFieldShapeDesc: hole material, material high bits
        memcpy(&h.high_bits,desc+124,2); memcpy(&h.hole_material,desc+126,2);
        void* f=call<void*>(shape,s_.hf_field);
        h.height_scale=call<float>(shape,s_.hf_height_scale); h.row_scale=call<float>(shape,s_.hf_row_scale); h.col_scale=call<float>(shape,s_.hf_col_scale);
        h.rows=call<unsigned>(f,3); h.cols=call<unsigned>(f,4); h.format=call<unsigned>(f,5); const unsigned stride=call<unsigned>(f,6);
        h.vertical_extent=call<float>(f,7); h.thickness=call<float>(f,8); h.edge=call<float>(f,9); h.flags=call<unsigned>(f,10);
        if (!h.rows || !h.cols || h.rows>8192 || h.cols>8192 || stride!=4) { ++stats.skipped_type; return; }
        h.samples.resize((size_t)h.rows*h.cols); call<unsigned>(f,2,(void*)h.samples.data(),(unsigned)(h.samples.size()*4));
        ++stats.heightfields;
        if (s_.hf_world) field_triangles(h,p);
        if (s_.hf_on) heightfields.push_back(std::move(h));
    }
    // A sample: the height in 16 bits, material 0 in 7 with the tessellation flag above it, material 1 in 7. Rows run along the
    // shape's x, columns along its z. Flag clear: the diagonal joins (row, column + 1) and (row + 1, column); set: (row, column)
    // and (row + 1, column + 1). Checked with rays on Alice's 2.8.4.4 core. Wound so that the front faces the shape's +y.
    void field_triangles(const HeightField& h,const Pose& p) {
        if (h.rows<2 || h.cols<2) return;
        const uint32_t base=(uint32_t)world.verts.size(); const unsigned n=h.cols; const unsigned hole=h.hole_material&0x7f;
        for (unsigned r=0;r<h.rows;++r) for (unsigned c=0;c<n;++c)
            world.verts.push_back(apply(p,V3{r*h.row_scale,(float)(int16_t)(h.samples[(size_t)r*n+c]&0xffff)*h.height_scale,c*h.col_scale}));
        const bool flip=(h.row_scale<0)!=(h.col_scale<0);
        auto tri=[&](uint32_t a,uint32_t b,uint32_t c) { world.tris.push_back(base+a); world.tris.push_back(base+(flip?c:b)); world.tris.push_back(base+(flip?b:c)); };
        for (unsigned r=0;r+1<h.rows;++r) for (unsigned c=0;c+1<n;++c) {
            const uint32_t s=h.samples[(size_t)r*n+c],v00=r*n+c,v01=v00+1,v10=v00+n,v11=v10+1;
            const bool first=(s>>16&0x7f)!=hole,second=(s>>24&0x7f)!=hole;
            if (s>>23&1) { if (first) tri(v00,v11,v10); if (second) tri(v00,v01,v11); }
            else { if (first) tri(v00,v01,v10); if (second) tri(v01,v11,v10); }
        }
    }
    // A convex mesh as a World hull (shared by the shapes that use it), its size and its centre. False: unreadable, or flat.
    bool moving_hull(void* mesh,ux_fluid::Shape& s,V3& centre) {
        size_t i=0; while (i<hull_of_.size() && hull_of_[i].first!=mesh) ++i;
        if (i==hull_of_.size()) {
            ux_fluid::Hull h; const size_t v0=world.verts.size(),t0=world.tris.size(); const Pose id{{1,0,0,0,1,0,0,0,1},{0,0,0}}; triangles(mesh,id);
            h.verts.assign(world.verts.begin()+v0,world.verts.end()); for (size_t t=t0;t<world.tris.size();++t) h.tris.push_back(world.tris[t]-(uint32_t)v0);
            world.verts.resize(v0); world.tris.resize(t0);
            if (h.verts.size()<4 || h.tris.size()<12) return false;
            V3 lo=h.verts[0],hi=lo,mid{0,0,0}; for (const V3& v:h.verts) { lo=vmin(lo,v); hi=vmax(hi,v); mid=mid+v; }
            const V3 c=(lo+hi)*.5f; mid=mid*(1.f/h.verts.size())-c; for (V3& v:h.verts) v=v-c;
            const float size=ux_fluid::len(hi-lo);
            for (size_t t=0;t+2<h.tris.size();t+=3) {                // its planes: each face once, whatever way its triangles are wound
                const V3 a=h.verts[h.tris[t]],u=h.verts[h.tris[t+1]]-a,w=h.verts[h.tris[t+2]]-a; V3 n=ux_fluid::cross(u,w); const float l=ux_fluid::len(n);
                if (!(l>1e-10f*size*size)) continue;                 // a sliver has no direction
                n=n*(1/l); float d=ux_fluid::dot(n,a); if (ux_fluid::dot(n,mid)>d) { n=n*-1.f; d=-d; }
                bool known=false; for (const ux_fluid::Hull::Face& f:h.faces) known|=ux_fluid::dot(f.n,n)>.99999f && std::fabs(f.d-d)<1e-4f*size;
                if (!known) h.faces.push_back({n,d});
            }
            if (h.faces.size()<4) return false;
            world.hulls.push_back(std::move(h)); hull_of_.push_back({mesh,c});
        }
        V3 half{0,0,0}; for (const V3& v:world.hulls[i].verts) half=vmax(half,V3{std::fabs(v.x),std::fabs(v.y),std::fabs(v.z)});
        s.kind=ux_fluid::Shape::convex; s.b={(float)i,0,0}; s.half=half; centre=hull_of_[i].second; return true;
    }
    void hull(void* mesh,const Pose& p,bool drain) {                // submesh 0, in the shape's space
        Hull h; memcpy(&h.pose,&p,sizeof(h.pose)); h.drain=drain; const size_t v0=world.verts.size(),t0=world.tris.size();
        const Pose id{{1,0,0,0,1,0,0,0,1},{0,0,0}}; triangles(mesh,id);
        h.verts.assign(world.verts.begin()+v0,world.verts.end()); for (size_t i=t0;i<world.tris.size();++i) h.tris.push_back(world.tris[i]-(uint32_t)v0);
        world.verts.resize(v0); world.tris.resize(t0);
        if (h.verts.size()<4 || h.tris.empty()) { ++stats.skipped_type; return; }
        ++stats.hulls; hulls.push_back(std::move(h));
    }
    void triangles(void* mesh,const Pose& p) {                     // submesh 0, in world space
        const unsigned nv=call<unsigned>(mesh,s_.mesh_count,0u,(unsigned)ARRAY_VERTICES),nt=call<unsigned>(mesh,s_.mesh_count,0u,(unsigned)ARRAY_TRIANGLES);
        if (!nv || !nt || call<unsigned>(mesh,s_.mesh_format,0u,(unsigned)ARRAY_VERTICES)!=FORMAT_FLOAT) return;
        const char* vb=(const char*)call<const void*>(mesh,s_.mesh_base,0u,(unsigned)ARRAY_VERTICES); const unsigned vs=call<unsigned>(mesh,s_.mesh_stride,0u,(unsigned)ARRAY_VERTICES);
        const char* tb=(const char*)call<const void*>(mesh,s_.mesh_base,0u,(unsigned)ARRAY_TRIANGLES); const unsigned ts=call<unsigned>(mesh,s_.mesh_stride,0u,(unsigned)ARRAY_TRIANGLES);
        const unsigned tf=call<unsigned>(mesh,s_.mesh_format,0u,(unsigned)ARRAY_TRIANGLES);
        if (!vb || !tb || (tf!=FORMAT_BYTE && tf!=FORMAT_SHORT && tf!=FORMAT_INT)) return;
        const uint32_t base=(uint32_t)world.verts.size(); const unsigned isz=tf==FORMAT_INT?4:tf==FORMAT_SHORT?2:1;
        for (unsigned v=0;v<nv;++v) world.verts.push_back(apply(p,*(const V3*)(vb+(size_t)v*vs)));
        for (unsigned t=0;t<nt;++t) for (unsigned k=0;k<3;++k) {
            const char* e=tb+(size_t)t*ts+k*isz; uint32_t i=isz==4?*(const uint32_t*)e:isz==2?*(const uint16_t*)e:*(const uint8_t*)e;
            world.tris.push_back(base+std::min(i,nv-1));
        }
    }
};

} // namespace scene_link
