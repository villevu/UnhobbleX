// par_trace.inl - the census's fluid trace recorder (ux_trace_format.h). Included by par_census.cpp inside its namespace: it uses the census's
// layout (L, F), its lock, its counting table and its way of calling a fluid's own methods.
//
// On with the line "trace" in par_census.txt or PXPAR_CENSUS_TRACE=1, on the PhysX versions whose scene slots are checked
// (Layout::trace). It writes unhobblex_fluid_trace.uxt next to the loader. Besides the census's fetchResults it wraps NxScene simulate,
// createFluid and releaseFluid, NxPhysicsSDK releaseScene, and on the core's NxFluid table addParticles, removeAllParticles,
// updateParticles and the setters (each still counted for the report, then passed on unchanged).
// Every call it records is made under the census's lock, held across the core's own call, so the file has the order the core saw
// even when the game adds particles from a thread of its own (Last Light does). While recording the lock is also held across
// fetchResults, and the scene's level is read once per fluid group: a recording run is not a frame-rate run.
// The recorder records the core's own fluids only. A fluid of UnhobbleX's own (the unified core, armed in Mode 3) is noted and left
// out: record with the unified core off.
namespace trace {
using namespace ux_trace;
typedef ux_trace::Type Rec; typedef ux_trace::Layout BufLayout;  // the census has a Type and a Layout of its own

bool on=false; FILE* file=nullptr; std::vector<uint8_t> buf; DWORD t0=0,last_flush=0;
unsigned observe_every=60,observe_rows=4096; unsigned long long written=0; unsigned records=0,notes=0,faults=0,fluids_seen=0;
struct FluidRec { uint32_t id,scene; uint16_t group,key; scene_link::Mask mask; PD write; IDD created; bool world_checked; uint32_t max; std::vector<uint8_t> known; };   // known: ids the game holds
struct SceneInfo { void* ptr; uint32_t id; unsigned fetches; bool stepping; SceneHead last; scene_link::Filter filter; bool filter_written=false; std::map<uint16_t,uint32_t> rows;
                  std::map<uint16_t,std::shared_ptr<scene_link::Link>> links; std::map<uint16_t,uint16_t> owner; std::map<uint16_t,std::map<uint32_t,ShapeRec>> dyn_last;   // owner: group -> the key of the world it uses (a key is the group field of a world's records: a collision group, or 32 and up: FLUIDWORLD)
                  std::map<uint16_t,std::map<uint32_t,uint64_t>> hull_last; };   // hull_last: the hull (a hash of its vertices) last written for each moving convex (DYNHULL)   // links: each written world's, for its moving shapes (DYN)   // last: gravity and timing as written   // stepping: between a simulate and its fetch   // rows: group -> its collision row, for each group whose world is written
std::map<void*,uint32_t> scene_ids; std::vector<SceneInfo> scenes; std::map<void*,FluidRec> fluids; uint32_t next_fluid=0;

typedef void (__fastcall *SimFn)(void*,void*,float);
typedef void* (__fastcall *CreateFn)(void*,void*,const void*);
typedef void (__fastcall *ReleaseFn)(void*,void*,void*);
SimFn orig_sim; CreateFn orig_create; ReleaseFn orig_release,orig_release_scene;
const unsigned kSdkReleaseScene=5;

// ---- writing ---------------------------------------------------------------------------------------------------------------------
void put(const void* p,size_t n) { const uint8_t* b=(const uint8_t*)p; buf.insert(buf.end(),b,b+n); }
template<class T> void put(const T& v) { put(&v,sizeof(T)); }
void head(Rec t,size_t bytes) { buf.push_back((uint8_t)t); put((uint32_t)bytes); ++records; }
void flush() {
    if (!file || buf.empty()) return;
    if (fwrite(buf.data(),1,buf.size(),file)!=buf.size()) { logf_("census: trace: cannot write the trace file - recording stopped"); on=false; }
    fflush(file); written+=buf.size(); buf.clear(); last_flush=GetTickCount();
}
void note(const char* fmt,...) {
    char b[400]; va_list a; va_start(a,fmt); vsnprintf(b,sizeof(b),fmt,a); va_end(a); b[sizeof(b)-1]=0;
    const size_t n=strlen(b); head(NOTE,n); put(b,n); if (++notes<=40) logf_("census: trace: %s",b);
}
uint32_t now_ms() { return GetTickCount()-t0; }

// Runs one recording step under SEH (no C++ objects in this function): a fault stops the recording, never the game.
bool safe(void (*fn)(void*),void* ctx) { __try { fn(ctx); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; } }
void stop(const char* what) { if (!on) return; on=false; ++faults; logf_("census: trace: a fault while %s - recording stopped (the file keeps what came before)",what); }

// ---- scenes, fluids, worlds ------------------------------------------------------------------------------------------------------
SceneHead scene_state(void* scene,uint32_t id) {
    SceneHead h{}; h.scene=id;
    V3 g{0,0,0}; call<void>(scene,L->sl.scene_gravity,&g); h.gravity={g.x,g.y,g.z};
    float step=0; unsigned iter=0,method=0; call<void>(scene,L->sl.scene_timing,&step,&iter,&method,(unsigned*)nullptr);
    h.max_step=step; h.max_iter=iter; h.method=method; return h;
}
uint32_t scene_of(void* scene) {
    auto it=scene_ids.find(scene); if (it!=scene_ids.end()) return it->second;
    const SceneHead h=scene_state(scene,(uint32_t)scenes.size());
    head(SCENE,sizeof(h)); put(h);
    SceneInfo s; s.ptr=scene; s.id=h.scene; s.fetches=0; s.stepping=false; s.last=h; scenes.push_back(s); scene_ids[scene]=h.scene;
    return h.scene;
}

BufLayout layout_of(const PD& w,const IDD& cr,const IDD& del,const void* packets) {
    BufLayout l{}; const void* p[O_COUNT]={w.pos,w.vel,w.life,w.density,w.id,w.flags,w.normal};
    const uint32_t s[O_COUNT]={w.pos_stride,w.vel_stride,w.life_stride,w.density_stride,w.id_stride,w.flags_stride,w.normal_stride};
    const char* base=nullptr; for (unsigned k=0;k<O_COUNT;++k) if (p[k] && (!base || (const char*)p[k]<base)) base=(const char*)p[k];
    for (unsigned k=0;k<O_COUNT;++k) { l.offset[k]=p[k]?(int32_t)((const char*)p[k]-base):-1; l.stride[k]=p[k]?s[k]:0; }
    l.creation_ids=cr.ids!=nullptr; l.deletion_ids=del.ids!=nullptr; l.packets=packets!=nullptr;
    return l;
}

// A fluid created before the recorder saw it: its descriptor from its getters, at the 2.8 headers' offsets (ux_fluid_nx284.h).
void desc_from_getters(void* f,void* scene,uint8_t* d) {
    using namespace ux_fluid;
    memset(d,0,kDescBytes); V3 g{0,0,0}; call<void>(scene,L->sl.scene_gravity,&g); const Config c=read_config(f,g);
    auto w=[&](unsigned off,const void* p,size_t n) { memcpy(d+off,p,n); };
    w(d_max,&c.max_particles,4); w(d_reserve,&c.reserve,4); w(d_rest_ppm,&c.rest_ppm,4); w(d_rest_density,&c.rest_density,4);
    w(d_kernel,&c.kernel_mult,4); w(d_motion,&c.motion_mult,4); w(d_coll_dist,&c.coll_dist_mult,4); w(d_packet_mult,&c.packet_mult,4);
    w(d_stiffness,&c.stiffness,4); w(d_viscosity,&c.viscosity,4); w(d_surface,&c.surface,4); w(d_damping,&c.damping,4);
    w(d_fade_in,&c.fade_in,4); w(d_ext_acc,&c.ext_acc,12); w(d_projection,&c.projection,16);
    w(d_rest_static,&c.rest_static,4); w(d_dfric_static,&c.dfric_static,4); w(d_sfric_static,&c.sfric_static,4); w(d_attr_static,&c.attr_static,4);
    w(d_rest_dyn,&c.rest_dyn,4); w(d_dfric_dyn,&c.dfric_dyn,4); w(d_sfric_dyn,&c.sfric_dyn,4); w(d_attr_dyn,&c.attr_dyn,4);
    w(d_response,&c.response,4); w(d_method,&c.method,4); w(d_coll_method,&c.collision_method,4); w(d_group,&c.group,2);
    w(d_groups_mask,&c.groups,16); w(d_ff_material,&c.ff_material,2); w(d_flags,&c.flags,4);
    PD wd{}; fcall<PD*>(f,F->write,&wd); w(d_write,&wd,sizeof(wd));
    IDD cr{},del{}; fcall<IDD*>(f,F->created,&cr); fcall<IDD*>(f,F->deleted,&del); w(d_creation,&cr,sizeof(cr)); w(d_deletion,&del,sizeof(del));
    PKD pk{}; fcall<PKD*>(f,F->packets,&pk); w(d_packets,&pk,sizeof(pk));
}

// The rows a fluid holds, as an ADD: an adopted fluid's particles, or the initial particles of a descriptor (append 2).
void rows_as_add(const FluidRec& r,const PD& src,uint32_t n,uint32_t append,const PD& ids_from) {
    if (!n || !src.pos) return;
    const uint32_t mask=A_POS|(src.vel?A_VEL:0)|(src.life?A_LIFE:0)|(src.density?A_DENSITY:0);
    const uint32_t nids=ids_from.id?n:0;
    const AddHead a{r.id,append,n,mask,n,nids};
    head(ADD,sizeof(a)+(size_t)n*(12+(src.vel?12:0)+(src.life?4:0)+(src.density?4:0))+nids*4); put(a);
    for (uint32_t i=0;i<n;++i) put((const char*)src.pos+(size_t)i*src.pos_stride,12);
    if (src.vel) for (uint32_t i=0;i<n;++i) put((const char*)src.vel+(size_t)i*src.vel_stride,12);
    if (src.life) for (uint32_t i=0;i<n;++i) put((const char*)src.life+(size_t)i*src.life_stride,4);
    if (src.density) for (uint32_t i=0;i<n;++i) put((const char*)src.density+(size_t)i*src.density_stride,4);
    for (uint32_t i=0;i<nids;++i) put((const char*)ids_from.id+(size_t)i*ids_from.id_stride,4);
}
void mark_known(FluidRec& r,const uint32_t* ids,size_t n) { for (size_t i=0;i<n;++i) if (ids[i]<r.known.size()) r.known[ids[i]]=1; }

scene_link::Mask mask_of(void* f) { scene_link::Mask m{}; fcall<scene_link::Mask*>(f,F->groups_mask,&m); return m; }
FluidRec* reg(void* f,void* scene,const void* desc) {
    if (*(void***)f!=g_fluid_vt || !g_fluid_slots) {
        note("fluid %p is not one of the core's (UnhobbleX's own fluid?): not recorded. Record with the unified core off.",f); return nullptr;
    }
    FluidHead h{}; h.scene=scene_of(scene); h.fluid=next_fluid++; h.adopted=desc?0:1; ++fluids_seen;
    if (desc) memcpy(h.desc,desc,kDescBytes); else desc_from_getters(f,scene,h.desc);
    h.limit=F->limit==NONE?0:fcall<unsigned>(f,F->limit);
    PD w{}; fcall<PD*>(f,F->write,&w); IDD cr{},del{}; fcall<IDD*>(f,F->created,&cr); fcall<IDD*>(f,F->deleted,&del); PKD pk{}; fcall<PKD*>(f,F->packets,&pk);
    h.layout=layout_of(w,cr,del,pk.packets);
    const char* nm=fcall<const char*>(f,F->name); if (nm && !IsBadStringPtrA(nm,sizeof(h.name)-1)) strncpy(h.name,nm,sizeof(h.name)-1);
    head(FLUID,sizeof(h)); put(h);
    FluidRec r; r.id=h.fluid; r.scene=h.scene; r.group=r.key=(uint16_t)fcall<unsigned>(f,F->group); r.mask=mask_of(f); r.write=w; r.created=cr; r.world_checked=false;
    r.max=fcall<unsigned>(f,F->max); r.known.assign(std::min<uint32_t>(r.max,1u<<20),0);
    FluidRec& kept=fluids[f]=r;
    uint32_t n=0;
    if (!desc) rows_as_add(kept,w,n=w.count?std::min(*w.count,kept.max):0,0,w);
    else {
        const PD& init=*(const PD*)((const char*)desc+ux_fluid::d_initial);
        n=init.count?std::min(*init.count,kept.max):0;
        if (n) rows_as_add(kept,init,n,2,w);                         // the ids are the new rows', first to last
    }
    if (w.id) for (uint32_t i=0;i<n;++i) { const uint32_t id=*(const uint32_t*)((const char*)w.id+(size_t)i*w.id_stride); if (id<kept.known.size()) kept.known[id]=1; }
    return &kept;
}
void adopt(void* scene);
FluidRec* rec_of(void* f) {                                        // a fluid seen through a call before any fetch listed it: adopted
    auto it=fluids.find(f); if (it!=fluids.end()) return &it->second;
    if (*(void***)f!=g_fluid_vt) return nullptr;
    void* scene=fcall<void*>(f,58); if (!scene) return nullptr;     // getScene
    adopt(scene); it=fluids.find(f); return it!=fluids.end()?&it->second:reg(f,scene,nullptr);   // with the scene's others, in its order
}

ShapeRec shape_rec(const ux_fluid::Shape& sh) {
    ShapeRec q{}; q.kind=(uint32_t)(sh.kind==ux_fluid::Shape::convex?ux_fluid::Shape::box:sh.kind); q.drain=sh.drain; q.a={sh.a.x,sh.a.y,sh.a.z}; q.b={sh.b.x,sh.b.y,sh.b.z};
    for (int c=0;c<3;++c) q.axis[c]={sh.axis[c].x,sh.axis[c].y,sh.axis[c].z};
    q.half={sh.half.x,sh.half.y,sh.half.z}; q.radius=sh.radius; return q;
}
// After a fetch: the moving shapes each written world's group hits, where they stand now; only the ones that moved, appeared or went.
unsigned long long dyn_records=0,dyn_shapes=0,dyn_hulls=0; unsigned field_records=0,field_changes=0;
void fields(void* scene,uint32_t sid);   // below: the force fields (FIELDS), before each simulate
void write_world(uint32_t scene,uint16_t group,uint32_t row,const scene_link::Link& link,float read_ms,bool again);
void dyn(SceneInfo& s) {
    for (auto& kv:s.links) {
        scene_link::Link& link=*kv.second;
        // The static level read anew (actors added or released: a level streamed in or out): the group's world is written again
        if (link.update()==scene_link::Link::static_reread) write_world(s.id,kv.first,s.rows[kv.first],link,link.read_ms+link.build_ms,true);
        std::map<uint32_t,ShapeRec> now; std::map<uint32_t,size_t> convex;
        link.each_dynamic([&](void* shape,const ux_fluid::Shape& sh) { const uint32_t key=(uint32_t)(uintptr_t)shape; now[key]=shape_rec(sh); if (sh.kind==ux_fluid::Shape::convex) convex[key]=(size_t)sh.b.x; });
        std::map<uint32_t,ShapeRec>& last=s.dyn_last[kv.first]; std::vector<std::pair<uint32_t,ShapeRec>> changed; std::vector<uint32_t> removed;
        std::map<uint32_t,uint64_t>& hulls=s.hull_last[kv.first]; std::vector<uint64_t> id;   // by World::hulls
        for (const ux_fluid::Hull& h:link.world.hulls) { uint64_t x=1469598103934665603ull; const uint8_t* b=(const uint8_t*)h.verts.data(); for (size_t i=0;i<h.verts.size()*12;++i) { x^=b[i]; x*=1099511628211ull; } id.push_back(x|1); }
        for (auto& n:now) {
            auto c=convex.find(n.first); const uint64_t is=c!=convex.end() && c->second<id.size()?id[c->second]:0; auto was=hulls.find(n.first);
            const bool new_hull=is!=(was==hulls.end()?0:was->second);
            if (new_hull) {
                DynHullHead hh{}; hh.scene=s.id; hh.group=kv.first; hh.key=n.first; const ux_fluid::Hull* h=is?&link.world.hulls[c->second]:nullptr;
                if (h) { hh.nverts=(uint32_t)h->verts.size(); hh.ntris=(uint32_t)(h->tris.size()/3); }
                head(DYNHULL,sizeof(hh)+(size_t)hh.nverts*12+(size_t)hh.ntris*12); put(hh); if (h) { put(h->verts.data(),h->verts.size()*12); put(h->tris.data(),(size_t)hh.ntris*12); }
                if (is) hulls[n.first]=is; else hulls.erase(was); ++dyn_hulls;
            }
            auto it=last.find(n.first); if (new_hull || it==last.end() || memcmp(&it->second,&n.second,sizeof(ShapeRec))) changed.push_back(n);
        }
        for (auto& o:last) if (!now.count(o.first)) { removed.push_back(o.first); hulls.erase(o.first); }
        if (changed.empty() && removed.empty()) continue;
        DynHead h{}; h.scene=s.id; h.group=kv.first; h.changed=(uint32_t)changed.size(); h.removed=(uint32_t)removed.size();
        head(DYN,sizeof(h)+changed.size()*(4+sizeof(ShapeRec))+removed.size()*4); put(h);
        for (auto& c:changed) { put(c.first); put(c.second); }
        if (!removed.empty()) put(removed.data(),removed.size()*4);
        last.swap(now); ++dyn_records; dyn_shapes+=changed.size();
    }
}

// A group's world as its link holds it: at the group's first fluid, and again (again) each time the static level changed. A later WORLD
// of the same scene and group replaces the earlier one.
unsigned world_rewrites=0;
void write_world(uint32_t scene,uint16_t group,uint32_t row,const scene_link::Link& link,float read_ms,bool again) {
    const ux_fluid::World& w=link.world; std::vector<ShapeRec> shapes;
    for (const ux_fluid::Shape& sh:w.shapes) if (!sh.dynamic) shapes.push_back(shape_rec(sh));   // the moving ones: DYN records after each fetch (dyn())
    WorldHead h{}; h.scene=scene; h.group=group; h.same_as=0xFFFF; h.row=row; h.nverts=(uint32_t)w.verts.size(); h.nindices=(uint32_t)w.tris.size();
    h.nshapes=(uint32_t)shapes.size(); h.read_ms=read_ms;
    head(WORLD,sizeof(h)+(size_t)h.nverts*12+(size_t)h.nindices*4+shapes.size()*sizeof(ShapeRec)); put(h);
    put(w.verts.data(),w.verts.size()*12); put(w.tris.data(),w.tris.size()*4); if (!shapes.empty()) put(shapes.data(),shapes.size()*sizeof(ShapeRec));
    for (const scene_link::HeightField& f:link.heightfields) {
        HeightFieldHead hh{}; hh.scene=scene; hh.group=group; memcpy(hh.pose,&f.pose,48); hh.rows=f.rows; hh.cols=f.cols; hh.format=f.format; hh.flags=f.flags;
        hh.height_scale=f.height_scale; hh.row_scale=f.row_scale; hh.col_scale=f.col_scale; hh.thickness=f.thickness; hh.vertical_extent=f.vertical_extent; hh.edge=f.edge;
        hh.hole_material=f.hole_material; hh.high_bits=f.high_bits; hh.drain=f.drain;
        head(HEIGHTFIELD,sizeof(hh)+f.samples.size()*4); put(hh); put(f.samples.data(),f.samples.size()*4);
    }
    for (const scene_link::Hull& c:link.hulls) {
        ConvexHead ch{}; ch.scene=scene; ch.group=group; memcpy(ch.pose,&c.pose,48); ch.nverts=(uint32_t)c.verts.size(); ch.ntris=(uint32_t)(c.tris.size()/3); ch.drain=c.drain;
        head(CONVEX,sizeof(ch)+c.verts.size()*12+c.tris.size()*4); put(ch); put(c.verts.data(),c.verts.size()*12); put(c.tris.data(),c.tris.size()*4);
    }
    if (!again || ++world_rewrites<=40)
        logf_("census: trace: scene %u group %u%s: %u triangles, %u static shapes, %u heightfields, %u convexes, read in %.0f ms",scene,group,again?", the level changed":"",h.nindices/3,h.nshapes,(unsigned)link.heightfields.size(),(unsigned)link.hulls.size(),h.read_ms);
    flush();
}
// Which world a fluid collides with (its group's row of the collision table and its groups mask decide): an earlier one that holds the
// very same shapes, else a new one.
void world(void* scene,FluidRec& r) {
    SceneInfo& s=scenes[r.scene]; r.world_checked=true; const bool known=s.rows.count(r.group)!=0;
    auto uses=[&](uint16_t key) { if (key==r.key) return; r.key=key; const FluidWorldHead h{r.id,key,0}; head(FLUIDWORLD,sizeof(h)); put(h); };
    if (known && s.links[s.owner[r.group]]->serves(r.mask)) { uses(r.group); return; }
    const uint32_t row=scene_link::Link::group_row(scene,L->sl,r.group);
    for (auto& kv:s.links) if (s.rows[kv.first]==row && kv.second->serves(r.mask)) {
        if (known) { uses(kv.first); return; }                       // the group has a world, but for another mask
        WorldHead h{}; h.scene=r.scene; h.group=r.group; h.same_as=kv.first; h.row=row; head(WORLD,sizeof(h)); put(h); s.rows[r.group]=row; s.owner[r.group]=kv.first; uses(r.group); return;
    }
    uint16_t key=r.group; if (known) { key=32; while (s.rows.count(key)) ++key; }
    LARGE_INTEGER a,b,hz; QueryPerformanceCounter(&a);
    std::shared_ptr<scene_link::Link> lp=std::make_shared<scene_link::Link>(scene,L->sl,r.group,r.mask); scene_link::Link& link=*lp; link.rebuild();
    QueryPerformanceCounter(&b); QueryPerformanceFrequency(&hz);
    s.links[key]=lp; s.rows[key]=row; s.owner[key]=key;
    write_world(r.scene,key,row,link,(float)(1000.0*(double)(b.QuadPart-a.QuadPart)/(double)hz.QuadPart),false);
    const scene_link::Filter& f=link.filter(); const scene_link::Mask& m=r.mask;
    note("fluid %u: world %u (group %u, mask %08X %08X %08X %08X; the scene's filter: ops %u %u %u, bool %d): %u shapes, left out %u by flags, %u by group, %u by mask; %u kinds of shape mask",r.id,key,r.group,m.b[0],m.b[1],m.b[2],m.b[3],
         f.op[0],f.op[1],f.op[2],(int)f.want,link.stats.shapes,link.stats.skipped_flags,link.stats.skipped_group,link.stats.skipped_mask,(unsigned)link.mask_classes());
    uses(key);
}
// Does a game change a still shape in place (its flags, group, mask or pose), with its actor kept? The links read still shapes again only
// when the set of still actors, or which shapes the mask meets, changed. 200 still actors a fetch are looked at; each change is noted.
struct StillState { uint32_t flags,group; scene_link::Mask mask; V3f at; };
std::map<uint64_t,StillState> still; size_t still_next=0; unsigned still_changes=0;
void watch_still(void* scene,const SceneInfo& s) {
    using scene_link::call; const scene_link::Slots& k=L->sl; const unsigned n=call<unsigned>(scene,k.scene_nb_actors); void** actors=call<void**>(scene,k.scene_actors);
    for (unsigned i=0;i<200 && i<n;++i) {
        void* a=actors[still_next++%n]; if (call<bool>(a,k.actor_dynamic)) continue;
        const uint32_t af=(uint32_t)call<bool>(a,k.actor_flag,1u)<<30|(uint32_t)call<bool>(a,k.actor_flag,8u)<<31;
        const unsigned ns=call<unsigned>(a,k.actor_nb_shapes); void* const* sh=call<void* const*>(a,k.actor_shapes);
        for (unsigned j=0;j<ns;++j) {
            StillState now{}; now.flags=af; for (unsigned b=0;b<13;++b) if (call<int>(sh[j],k.shape_flag,1u<<b)) now.flags|=1u<<b;
            now.group=call<uint16_t>(sh[j],k.shape_group); if (k.masks) call<scene_link::Mask*>(sh[j],k.shape_mask,&now.mask);
            scene_link::Pose p; call<scene_link::Pose*>(sh[j],k.shape_pose,&p); now.at={p.t.x,p.t.y,p.t.z};
            auto it=still.emplace((uint64_t)(uintptr_t)a<<32|(uintptr_t)sh[j],now); StillState& was=it.first->second;
            if (it.second || !memcmp(&was,&now,sizeof(now))) continue;
            if (++still_changes<=25) note("scene %u: the still shape %p of actor %p changed in place: flags %X -> %X, group %u -> %u, mask %08X.%08X -> %08X.%08X, at (%.2f, %.2f, %.2f) -> (%.2f, %.2f, %.2f)",
                s.id,sh[j],a,was.flags,now.flags,was.group,now.group,was.mask.b[0],was.mask.b[2],now.mask.b[0],now.mask.b[2],was.at.x,was.at.y,was.at.z,now.at.x,now.at.y,now.at.z);
            was=now;
        }
    }
}

// After a fetch: ids in the rows the game did not know are births (an add held by the core until this fetch); known ids no longer in
// the rows are gone. Only where the game reads ids from its rows (the others list their new ids at the add).
void births(FluidRec& r) {
    const PD& w=r.write; if (!w.id) return; uint32_t count=w.count?*w.count:0; if (count>r.max) return;
    std::vector<uint8_t> seen(r.known.size(),0); std::vector<uint32_t> born;
    for (uint32_t i=0;i<count;++i) {
        const uint32_t id=*(const uint32_t*)((const char*)w.id+(size_t)i*w.id_stride); if (id>=seen.size()) continue;
        seen[id]=1; if (!r.known[id]) { r.known[id]=1; born.push_back(id); }
    }
    for (size_t id=0;id<seen.size();++id) if (r.known[id] && !seen[id]) r.known[id]=0;
    if (born.empty()) return;
    head(BORN,8+born.size()*4); put(r.id); put((uint32_t)born.size()); put(born.data(),born.size()*4);
}
void observe(const FluidRec& r,bool rows) {
    const PD& w=r.write; uint32_t count=w.count?*w.count:0; if (count>r.max) count=0;
    uint32_t step=1,n=0;
    if (rows && count && w.pos) { step=count>observe_rows?(count+observe_rows-1)/observe_rows:1; n=(count+step-1)/step; }
    head(OBSERVE,sizeof(ObserveHead)+(size_t)n*sizeof(Row)); put(ObserveHead{r.id,count,n});
    for (uint32_t i=0;i<count && n;i+=step) {
        Row q{}; q.pos=*(const V3f*)((const char*)w.pos+(size_t)i*w.pos_stride);
        if (w.vel) q.vel=*(const V3f*)((const char*)w.vel+(size_t)i*w.vel_stride);
        q.id=w.id?*(const uint32_t*)((const char*)w.id+(size_t)i*w.id_stride):0xFFFFFFFFu; put(q);
    }
}

// ---- the recorded calls (each a context for safe()) ---------------------------------------------------------------------------
struct AddCtx { void* f; const PD* d; int append; uint32_t n,before_rows,before_created,ret; FluidRec* r; };
void add_pre(void* p) {
    AddCtx& c=*(AddCtx*)p; c.r=rec_of(c.f); c.n=c.d && c.d->count?*c.d->count:0;
    if (c.r) { c.before_rows=c.r->write.count?*c.r->write.count:0; c.before_created=c.r->created.count?*c.r->created.count:0; }
}
void add_post(void* p) {
    AddCtx& c=*(AddCtx*)p; if (!c.r) return; const PD& d=*c.d; const FluidRec& r=*c.r; const uint32_t n=c.n;
    const uint32_t mask=(d.pos?A_POS:0)|(d.vel?A_VEL:0)|(d.life?A_LIFE:0)|(d.density?A_DENSITY:0)|(d.flags?A_FLAGS:0);
    // The ids the game can see for the new particles: from its rows (Last Light) or from its created-id list (appendIds). Not while
    // the scene steps: the core then puts the new rows in the count at once but writes their ids only at the fetch (births() finds them).
    std::vector<uint32_t> ids; const bool stepping=r.scene<scenes.size() && scenes[r.scene].stepping;
    if (stepping) {}
    else if (r.write.id && r.write.count && *r.write.count>=c.before_rows+c.ret)
        for (uint32_t i=0;i<c.ret;++i) ids.push_back(*(const uint32_t*)((const char*)r.write.id+(size_t)(c.before_rows+i)*r.write.id_stride));
    else if (c.append && r.created.ids && r.created.count && *r.created.count>=c.before_created+c.ret)
        for (uint32_t i=0;i<c.ret;++i) ids.push_back(*(const uint32_t*)((const char*)r.created.ids+(size_t)(c.before_created+i)*r.created.stride));
    const AddHead a{r.id,(uint32_t)(c.append!=0),n,mask,c.ret,(uint32_t)ids.size()};
    const size_t per=(d.pos?12:0)+(d.vel?12:0)+(d.life?4:0)+(d.density?4:0)+(d.flags?4:0);
    head(ADD,sizeof(a)+(size_t)n*per+ids.size()*4); put(a);
    if (d.pos) for (uint32_t i=0;i<n;++i) put((const char*)d.pos+(size_t)i*d.pos_stride,12);
    if (d.vel) for (uint32_t i=0;i<n;++i) put((const char*)d.vel+(size_t)i*d.vel_stride,12);
    if (d.life) for (uint32_t i=0;i<n;++i) put((const char*)d.life+(size_t)i*d.life_stride,4);
    if (d.density) for (uint32_t i=0;i<n;++i) put((const char*)d.density+(size_t)i*d.density_stride,4);
    if (d.flags) for (uint32_t i=0;i<n;++i) put((const char*)d.flags+(size_t)i*d.flags_stride,4);
    if (!ids.empty()) put(ids.data(),ids.size()*4);
    mark_known(*c.r,ids.data(),ids.size());
}
typedef unsigned (__fastcall *AddFn)(void*,void*,const PD*,int);
unsigned __fastcall hook_add(void* f,void* edx,const PD* d,int append) {
    InterlockedIncrement(&ux_census_calls[5]); const AddFn orig=(AddFn)ux_census_orig[5];
    if (!on) return orig(f,edx,d,append);
    EnterCriticalSection(&g_lock);
    AddCtx c{f,d,append,0,0,0,0,nullptr}; const bool ok=on && safe(add_pre,&c);
    c.ret=orig(f,edx,d,append);
    if (ok && on && !safe(add_post,&c)) stop("recording an addParticles");
    LeaveCriticalSection(&g_lock); return c.ret;
}

typedef ux_fluid::UpdateData UD;
struct UpdateCtx { void* f; const UD* u; };
void update_rec(void* p) {
    UpdateCtx& c=*(UpdateCtx*)p; FluidRec* r=rec_of(c.f); if (!r || !c.u) return; const UD& u=*c.u; const uint32_t n=u.count;
    const uint32_t mask=(u.force?U_FORCE:0)|(u.flags?U_FLAGS:0)|(u.ids?U_IDS:0);
    head(UPDATE,sizeof(UpdateHead)+(size_t)n*((u.force?12:0)+(u.flags?4:0)+(u.ids?4:0))); put(UpdateHead{r->id,u.force_mode,n,mask});
    if (u.force) for (uint32_t i=0;i<n;++i) put((const char*)u.force+(size_t)i*u.force_stride,12);
    if (u.flags) for (uint32_t i=0;i<n;++i) put((const char*)u.flags+(size_t)i*u.flags_stride,4);
    if (u.ids) for (uint32_t i=0;i<n;++i) put((const char*)u.ids+(size_t)i*u.ids_stride,4);
}
typedef void (__fastcall *UpdateFn)(void*,void*,const UD*);
void __fastcall hook_update(void* f,void* edx,const UD* u) {
    InterlockedIncrement(&ux_census_calls[17]); const UpdateFn orig=(UpdateFn)ux_census_orig[17];
    if (!on) { orig(f,edx,u); return; }
    EnterCriticalSection(&g_lock); UpdateCtx c{f,u}; if (!safe(update_rec,&c)) stop("recording an updateParticles");
    orig(f,edx,u); LeaveCriticalSection(&g_lock);
}

struct SetCtx { void* f; unsigned slot; const void* arg; unsigned bytes; };
void set_rec(void* p) {
    SetCtx& c=*(SetCtx*)p; FluidRec* r=rec_of(c.f); if (!r) return;
    if (c.slot==6) { head(REMOVE_ALL,4); put(r->id); return; }
    if (c.slot==7 || c.slot==9 || c.slot==11 || c.slot==18) {         // new output buffers: followed from here on, not replayed
        fcall<PD*>(c.f,F->write,&r->write); fcall<IDD*>(c.f,F->created,&r->created);
        note("fluid %u: %s called - the replay keeps the buffers given at creation",r->id,F->names[c.slot]);
    }
    SetHead s{}; s.fluid=r->id; s.slot=c.slot; s.bytes=std::min(c.bytes,16u); if (s.bytes) memcpy(s.arg,c.arg,s.bytes);
    head(SET,sizeof(s)); put(s);
}
void set_call(void* f,unsigned slot,const void* arg,unsigned bytes) { SetCtx c{f,slot,arg,bytes}; if (!safe(set_rec,&c)) stop("recording a setter"); }
typedef void (__fastcall *Set0)(void*,void*); typedef void (__fastcall *Set1)(void*,void*,uint32_t); typedef void (__fastcall *Set2)(void*,void*,uint32_t,uint32_t);
template<unsigned K> void __fastcall hook_set0(void* f,void* e) {        // removeAllParticles
    InterlockedIncrement(&ux_census_calls[K]); if (!on) { ((Set0)ux_census_orig[K])(f,e); return; }
    EnterCriticalSection(&g_lock); set_call(f,K,nullptr,0); ((Set0)ux_census_orig[K])(f,e); LeaveCriticalSection(&g_lock);
}
template<unsigned K> void __fastcall hook_val(void* f,void* e,uint32_t a) {   // one value: a float, an unsigned, a u16 group
    InterlockedIncrement(&ux_census_calls[K]); if (!on) { ((Set1)ux_census_orig[K])(f,e,a); return; }
    EnterCriticalSection(&g_lock); set_call(f,K,&a,4); ((Set1)ux_census_orig[K])(f,e,a); LeaveCriticalSection(&g_lock);
}
template<unsigned K> void __fastcall hook_two(void* f,void* e,uint32_t a,uint32_t b) {   // setFlag(flag, bool)
    InterlockedIncrement(&ux_census_calls[K]); if (!on) { ((Set2)ux_census_orig[K])(f,e,a,b); return; }
    EnterCriticalSection(&g_lock); const uint32_t v[2]={a,b&0xFF}; set_call(f,K,v,8); ((Set2)ux_census_orig[K])(f,e,a,b); LeaveCriticalSection(&g_lock);
}
template<unsigned K,unsigned B> void __fastcall hook_ref(void* f,void* e,uint32_t p) {   // a reference: what it points at
    InterlockedIncrement(&ux_census_calls[K]); if (!on) { ((Set1)ux_census_orig[K])(f,e,p); return; }
    EnterCriticalSection(&g_lock); ((Set1)ux_census_orig[K])(f,e,p); set_call(f,K,(const void*)p,B); LeaveCriticalSection(&g_lock);
}
template<unsigned K> void* __fastcall hook_emitter(void* f,void* e,uint32_t p) {
    InterlockedIncrement(&ux_census_calls[K]); typedef void* (__fastcall *Fn)(void*,void*,uint32_t);
    if (on) { EnterCriticalSection(&g_lock); FluidRec* r=fluids.count(f)?&fluids[f]:nullptr; if (r) note("fluid %u: createEmitter - emitters are not recorded",r->id); LeaveCriticalSection(&g_lock); }
    return ((Fn)ux_census_orig[K])(f,e,p);
}

// The core's NxFluid table: the recorded slots get the recording hooks in place of the counting jumps (2.8 slot numbers).
void wrap_fluid_slots(void** vt) {
    vt[5]=(void*)hook_add; vt[6]=(void*)hook_set0<6>; vt[17]=(void*)hook_update; vt[1]=(void*)hook_emitter<1>;
    vt[14]=(void*)hook_val<14>; vt[16]=(void*)hook_val<16>; vt[21]=(void*)hook_val<21>; vt[23]=(void*)hook_val<23>; vt[25]=(void*)hook_val<25>;
    vt[27]=(void*)hook_val<27>; vt[29]=(void*)hook_val<29>; vt[31]=(void*)hook_val<31>; vt[37]=(void*)hook_val<37>; vt[39]=(void*)hook_val<39>;
    vt[41]=(void*)hook_val<41>; vt[43]=(void*)hook_val<43>; vt[45]=(void*)hook_val<45>; vt[47]=(void*)hook_val<47>; vt[49]=(void*)hook_val<49>;
    vt[51]=(void*)hook_val<51>; vt[53]=(void*)hook_val<53>; vt[54]=(void*)hook_val<54>; vt[68]=(void*)hook_val<68>; vt[80]=(void*)hook_val<80>;
    vt[56]=(void*)hook_two<56>; vt[33]=(void*)hook_ref<33,12>; vt[35]=(void*)hook_ref<35,16>; vt[70]=(void*)hook_ref<70,16>;
    vt[7]=(void*)hook_ref<7,0>; vt[9]=(void*)hook_ref<9,0>; vt[11]=(void*)hook_ref<11,0>; vt[18]=(void*)hook_ref<18,0>;
}

// ---- the scene's methods -------------------------------------------------------------------------------------------------------
struct SimCtx { void* scene; float dt; };
// The fluids a scene had before the recorder first saw it, in the scene's own order, before anything else of that scene is written:
// a replay then creates them first, as the game did (the order the core keeps its fluids in changes its results in the last bits).
void adopt(void* scene) {
    const unsigned nf=call<unsigned>(scene,L->nb_fluids); void** list=nf && nf<4096?call<void**>(scene,L->fluids):nullptr;
    for (unsigned i=0;i<nf && list;++i) if (list[i] && !fluids.count(list[i])) { install_thunks(list[i]); if (*(void***)list[i]==g_fluid_vt) reg(list[i],scene,nullptr); }
}
void sim_rec(void* p) {
    SimCtx& c=*(SimCtx*)p; adopt(c.scene); const uint32_t sid=scene_of(c.scene);
    if (L->forces && L->sl.hf_on) fields(c.scene,sid);
    const SceneHead now=scene_state(c.scene,sid); SceneHead& last=scenes[sid].last;
    if (memcmp(&now,&last,sizeof(now))) { head(SCENE_SET,sizeof(now)); put(now); last=now; }
    const SimHead h{sid,c.dt,now_ms()}; head(SIMULATE,sizeof(h)); put(h); scenes[h.scene].stepping=true; }
void __fastcall hook_sim(void* scene,void* edx,float dt) {
    if (!on) { orig_sim(scene,edx,dt); return; }
    EnterCriticalSection(&g_lock); SimCtx c{scene,dt}; if (!safe(sim_rec,&c)) stop("recording a simulate");
    orig_sim(scene,edx,dt); LeaveCriticalSection(&g_lock);
}
struct CreateCtx { void* scene; const void* desc; void* f; };
void adopt_rec(void* scene) { adopt(scene); }
void create_rec(void* p) {
    CreateCtx& c=*(CreateCtx*)p; install_thunks(c.f); fluids.erase(c.f); reg(c.f,c.scene,c.desc);
}
void* __fastcall hook_create(void* scene,void* edx,const void* desc) {
    if (!on) return orig_create(scene,edx,desc);
    EnterCriticalSection(&g_lock); if (!safe(adopt_rec,scene)) stop("adopting a scene's fluids");
    void* f=orig_create(scene,edx,desc);
    if (f && on) { CreateCtx c{scene,desc,f}; if (!safe(create_rec,&c)) stop("recording a createFluid"); }
    LeaveCriticalSection(&g_lock); return f;
}
void release_rec(void* p) { auto it=fluids.find(p); if (it==fluids.end()) return; head(RELEASE,4); put(it->second.id); fluids.erase(it); }
void __fastcall hook_release(void* scene,void* edx,void* f) {
    if (!on) { orig_release(scene,edx,f); return; }
    EnterCriticalSection(&g_lock); if (!safe(release_rec,f)) stop("recording a releaseFluid"); orig_release(scene,edx,f); LeaveCriticalSection(&g_lock);
}
void scene_gone(void* p) {
    auto it=scene_ids.find(p); if (it==scene_ids.end()) return; const uint32_t id=it->second;
    head(SCENE_GONE,4); put(id); scene_ids.erase(it);
    for (auto f=fluids.begin();f!=fluids.end();) if (f->second.scene==id) f=fluids.erase(f); else ++f;
    flush();
}
void __fastcall hook_release_scene(void* sdk,void* edx,void* scene) {
    if (!on) { orig_release_scene(sdk,edx,scene); return; }
    EnterCriticalSection(&g_lock); if (!safe(scene_gone,scene)) stop("recording a releaseScene"); orig_release_scene(sdk,edx,scene); LeaveCriticalSection(&g_lock);
}
// ---- force fields: written (FIELDS) before a simulate when one changed; logged when a scene's count changes ----------------------------
// Slots from the 2.8.4.4 headers (minisim\ux_slots.cpp's method): NxScene getNbForceFields 16 (the census reads it), getForceFields 17;
// NxForceField getPose 2, getActor 4, getForceFieldKernel 7, getIncludeShapeGroup 8, getNbShapeGroups 11, reset/getNext 12/13,
// getGroup 14, getCoordinates 18, getName 21, getFluidType 22, getFlags 30, samplePoints 32, getForceFieldVariety 34; NxForceFieldShapeGroup
// getNbShapes 3, reset/getNext 4/5, getFlags 7; NxForceFieldShape getPose 1, getType 7; NxForceFieldLinearKernel saveToDesc 26.
std::map<void*,unsigned> ff_seen;
// A kernel that is not the core's own is game code (NxForceFieldKernelDefs.h: evaluate 2; the object: table, userData, a counter, the
// parameters). It is recorded as what it answers (KERNEL): kernel_of gives it a number, a new one whenever its answers change.
const unsigned kGrid=17,kProbes=256; struct KernelProbe { V3 p,v,f; }; struct KernelAnswers { V3 grid[kGrid*kGrid*kGrid]; KernelProbe probe[kProbes]; };
bool kernel_ask(void* kernel,float reach,KernelAnswers& a) {
    using scene_link::call;
    __try {
        auto ask=[&](V3 p,V3 v) { V3 f={0,0,0},t={0,0,0}; return call<bool>(kernel,2,&f,&t,(const V3*)&p,(const V3*)&v)?f:V3{0,0,0}; };
        const float h=2*reach/(kGrid-1); unsigned i=0,seed=1; auto rnd=[&]() { seed=seed*1103515245u+12345u; return ((seed>>16)&0x7FFF)/16383.5f-1; };
        for (unsigned z=0;z<kGrid;++z) for (unsigned y=0;y<kGrid;++y) for (unsigned x=0;x<kGrid;++x) a.grid[i++]=ask({x*h-reach,y*h-reach,z*h-reach},{0,0,0});
        for (unsigned k=0;k<kProbes;++k) {                          // every other one at rest, the rest at up to 20 m/s each way
            KernelProbe& q=a.probe[k]; q.p={rnd()*reach,rnd()*reach,rnd()*reach}; q.v={0,0,0}; if (k&1) q.v={rnd()*20,rnd()*20,rnd()*20}; q.f=ask(q.p,q.v);
        }
        return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
struct KernelSeen { uint32_t words[33],id; }; std::map<uint32_t,KernelSeen> ff_kernels; std::map<uint64_t,uint32_t> ff_answers; unsigned kernels=0;   // by the kernel's address; by the hash of the answers
bool kernel_words(void* kernel,uint32_t* w,uint32_t* code) {
    __try { memset(w,0,33*4); for (unsigned i=0;i<32;++i) w[i]=((uint32_t*)kernel)[3+i]; } __except(EXCEPTION_EXECUTE_HANDLER) {}   // it may end sooner
    __try { *code=((uint32_t**)kernel)[0][2]; return true; } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
uint32_t kernel_of(void* kernel,float reach) {                              // 0: it could not be asked
    uint32_t w[33],code=0; if (!kernel_words(kernel,w,&code)) return 0; memcpy(&w[32],&reach,4);
    auto it=ff_kernels.find((uint32_t)(uintptr_t)kernel); if (it!=ff_kernels.end() && !memcmp(it->second.words,w,sizeof(w))) return it->second.id;
    static KernelAnswers a; if (!kernel_ask(kernel,reach,a)) return 0;
    uint64_t h=1469598103934665603ull^code; for (size_t i=0;i<sizeof(a)/4;++i) h=(h^((const uint32_t*)&a)[i])*1099511628211ull; h=(h^w[32])*1099511628211ull;
    uint32_t& id=ff_answers[h];
    if (!id) {
        id=++kernels; HMODULE m=nullptr; GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,(LPCSTR)(uintptr_t)code,&m);
        KernelHead k{}; k.id=id; k.code=code-(uint32_t)(uintptr_t)m; k.n=kGrid; k.nprobes=kProbes; k.reach=reach; memcpy(k.words,w,sizeof(k.words));
        head(KERNEL,sizeof(k)+sizeof(a)); put(k); put(a);
    }
    KernelSeen& s=ff_kernels[(uint32_t)(uintptr_t)kernel]; memcpy(s.words,w,sizeof(w)); return s.id=id;
}
// Reads up to max fields into out (plain data, so it can sit in __try), and into own the kernels that are game code. A field whose shapes
// are not spheres, boxes or capsules, or that has exclude groups, is left out and counted in skipped.
bool ff_read(void* scene,FieldRec* out,void** own,unsigned max,unsigned* n,unsigned* skipped) {
    using scene_link::call; *n=0; *skipped=0;
    __try {
        const unsigned nf=call<unsigned>(scene,16); if (nf>256) return false; if (!nf) return true;
        void** list=call<void**>(scene,17); HMODULE core=nullptr;
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,(LPCSTR)*(void**)scene,&core);
        for (unsigned i=0;i<nf && *n<max;++i) {
            void* f=list[i]; FieldRec& r=out[*n]; memset(&r,0,sizeof(r)); r.key=(uint32_t)(uintptr_t)f;
            void* kernel=call<void*>(f,7); HMODULE km=nullptr;
            if (!kernel || !GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,(LPCSTR)*(void**)kernel,&km)) { ++*skipped; continue; }
            own[*n]=km!=core?kernel:nullptr;
            if (km==core) { unsigned char kd[256]; memset(kd,0,sizeof(kd)); call<void>(kernel,26,(void*)kd); memcpy(r.kernel,kd,148); }
            call<void*>(f,2,(void*)r.pose); r.coordinates=call<unsigned>(f,18); r.group=call<uint16_t>(f,14); r.fluid_type=call<unsigned>(f,22);
            r.flags=call<unsigned>(f,30); r.variety=call<uint16_t>(f,34);
            for (unsigned m=0;m<8;++m) r.scale[m]=call<float>(scene,34,(unsigned)r.variety,m);
            void* g=&call<char&>(f,8); const unsigned ns=call<unsigned>(g,3); bool ok=ns<=4; call<void>(g,4);
            for (unsigned k=0;k<ns && ok;++k) {
                void* sh=call<void*>(g,5); if (!sh) { ok=false; break; } FieldShape& s=r.shapes[r.nshapes++]; s.type=call<unsigned>(sh,7); call<void*>(sh,1,(void*)s.pose);
                if (s.type==2) call<void*>(sh,9,(void*)s.dims); else if (s.type==1) s.dims[0]=call<float>(sh,9);
                else if (s.type==3) { s.dims[0]=call<float>(sh,10); s.dims[1]=call<float>(sh,12); } else ok=false;
            }
            if (!ok || call<unsigned>(f,11)) { ++*skipped; continue; }    // other shape kinds, or exclude groups: not replayed
            ++*n;
        }
        return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
std::map<uint32_t,std::map<uint32_t,FieldRec>> ff_last;   // scene id -> the fields as last written
std::map<uint32_t,std::map<uint32_t,scene_link::Mask>> ff_mask;
bool field_mask(uint32_t key,scene_link::Mask& m) { __try { scene_link::call<scene_link::Mask*>((void*)(uintptr_t)key,16,&m); return true; } __except(EXCEPTION_EXECUTE_HANDLER) { return false; } }
void fields(void* scene,uint32_t sid) {
    static FieldRec buf[64]; static void* own[65]; unsigned n=0,skipped=0;
    if (!ff_read(scene,buf,own,64,&n,&skipped)) { static bool told; if (!told) { told=true; logf_("census: trace: reading force fields faulted - left out"); } return; }
    for (unsigned i=0;i<n;++i) if (own[i]) {
        float reach=0;                                               // how far from the field's origin its shapes go
        for (unsigned k=0;k<buf[i].nshapes;++k) {
            const FieldShape& s=buf[i].shapes[k]; auto l3=[](const float* v) { return std::sqrt(v[0]*v[0]+v[1]*v[1]+v[2]*v[2]); };
            reach=std::max(reach,l3(s.pose+9)+(s.type==2?l3(s.dims):s.type==1?s.dims[0]:s.dims[0]+s.dims[1]*.5f));
        }
        const uint32_t id=reach>0 && reach<1e6f?kernel_of(own[i],reach):0; memcpy(&buf[i].kernel[0],&kCustomKernel,4); memcpy(&buf[i].kernel[1],&id,4);
        if (!id) { ++skipped; --n; buf[i]=buf[n]; own[i]=own[n]; --i; }
    }
    { static unsigned told=0; unsigned& seen=ff_seen[scene]; if (seen!=n+skipped) { seen=n+skipped; if (told++<200) logf_("census: trace: scene %u: %u force fields written, %u left out (other shapes, exclude groups, or a kernel that did not answer); %u kernels of the game's own so far",sid,n,skipped,kernels); } }
    std::map<uint32_t,FieldRec>& last=ff_last[sid]; std::vector<const FieldRec*> changed; std::vector<uint32_t> removed; std::map<uint32_t,bool> now;
    for (unsigned i=0;i<n;++i) { now[buf[i].key]=true; auto it=last.find(buf[i].key); if (it==last.end() || memcmp(&it->second,&buf[i],sizeof(FieldRec))) changed.push_back(&buf[i]); }
    for (auto& kv:last) if (!now.count(kv.first)) removed.push_back(kv.first);
    for (unsigned i=0;i<n;++i) {
        scene_link::Mask m{}; std::map<uint32_t,scene_link::Mask>& was=ff_mask[sid]; if (!field_mask(buf[i].key,m)) continue; auto it=was.find(buf[i].key); if (it!=was.end() && it->second==m) continue;
        if (it!=was.end()) changed.push_back(&buf[i]); was[buf[i].key]=m;   // another field at a released one's address, or a new mask: the field is made again
        FieldMaskHead h{sid,buf[i].key,{m.b[0],m.b[1],m.b[2],m.b[3]}}; head(FIELDMASK,sizeof(h)); put(h);
    }
    if (changed.empty() && removed.empty()) return;
    FieldsHead h{sid,(uint32_t)changed.size(),(uint32_t)removed.size()};
    head(FIELDS,sizeof(h)+changed.size()*sizeof(FieldRec)+removed.size()*4); put(h);
    for (const FieldRec* r:changed) { put(*r); last[r->key]=*r; } for (uint32_t k:removed) { put(k); last.erase(k); }
    ++field_records; field_changes+=(unsigned)changed.size();
}

void filter_rec(void* scene,SceneInfo& s) {
    scene_link::Filter f; if (!scene_link::Filter::read(scene,L->sl,f) || (s.filter_written && f==s.filter)) return;
    s.filter=f; s.filter_written=true; SceneFilterHead h{}; h.scene=s.id; for (int i=0;i<3;++i) h.op[i]=f.op[i]; h.want=f.want; memcpy(h.k0,&f.k0,16); memcpy(h.k1,&f.k1,16);
    head(SCENEFILTER,sizeof(h)); put(h);
}
void fetch_rec(void* scene) {
    const uint32_t sid=scene_of(scene); SceneInfo& s=scenes[sid]; ++s.fetches; s.stepping=false;
    const FetchHead h{sid,g_ctl?g_ctl->frames_total:0,now_ms()}; head(FETCH,sizeof(h)); put(h);
    adopt(scene); filter_rec(scene,s);
    const bool rows=observe_every<=1 || s.fetches%observe_every==1;
    for (auto& kv:fluids) if (kv.second.scene==sid) { if (!kv.second.world_checked) world(scene,kv.second); births(kv.second); observe(kv.second,rows); }
    dyn(scenes[sid]);
    for (auto& kv:fluids) if (kv.second.scene==sid) {               // a shape with a mask of a new kind can tell two fluids of one world apart
        FluidRec& r=kv.second; r.mask=mask_of(kv.first); SceneInfo& si=scenes[sid]; if (r.world_checked && !si.links[si.owner[r.key]]->serves(r.mask)) world(scene,r);
    }
    watch_still(scene,scenes[sid]);
    if (buf.size()>(1u<<20) || GetTickCount()-last_flush>1000) flush();
}
void after_fetch(void* scene) { if (on && !safe(fetch_rec,scene)) stop("recording a fetchResults"); }

// ---- switching it on -----------------------------------------------------------------------------------------------------------
bool swap(void** slot,void* hook,void** orig) {
    DWORD old; if (!VirtualProtect(slot,sizeof(void*),PAGE_READWRITE,&old)) return false;
    void* cur=*slot; *orig=cur; const bool ok=InterlockedCompareExchangePointer(slot,hook,cur)==cur;
    VirtualProtect(slot,sizeof(void*),old,&old); return ok;
}
// After the census has wrapped fetchResults of this scene class. Takes the scene's other slots and the SDK's releaseScene.
void start(void* sdk,void** scene_vt,const char* dir) {
    char path[MAX_PATH*2]; snprintf(path,sizeof(path),"%sunhobblex_fluid_trace.uxt",dir);
    file=fopen(path,"wb"); if (!file) { logf_("census: trace: cannot create %s - not recording",path); return; }
    const unsigned s_sim=L->fetch-2,s_create=L->nb_fluids-2,s_release=L->nb_fluids-1;
    if (!swap(&scene_vt[s_sim],(void*)hook_sim,(void**)&orig_sim) || !swap(&scene_vt[s_create],(void*)hook_create,(void**)&orig_create) ||
        !swap(&scene_vt[s_release],(void*)hook_release,(void**)&orig_release) ||
        !swap(&(*(void***)sdk)[kSdkReleaseScene],(void*)hook_release_scene,(void**)&orig_release_scene)) {
        logf_("census: trace: cannot wrap the scene's methods - not recording"); fclose(file); file=nullptr; return;
    }
    fwrite(kMagic,1,4,file); fwrite(&kVersion,4,1,file); written=8;
    t0=last_flush=GetTickCount(); on=true;
    char exe[MAX_PATH]; GetModuleFileNameA(nullptr,exe,MAX_PATH); const char* base=strrchr(exe,'\\'); base=base?base+1:exe;
    note("trace of %s, game %u, PhysX SDK 0x%08X, interface %s; rows observed every %u fetches, at most %u per fluid",base,g_ctl->game,par_sdk_version(),L->name,observe_every,observe_rows);
    flush();
    logf_("census: trace: recording to %s (simulate slot %u, createFluid %u, releaseFluid %u wrapped; the lock is held across fetchResults: not a frame-rate run)",path,s_sim,s_create,s_release);
}
void finish() { if (!file) return; flush(); fclose(file); file=nullptr; logf_("census: trace: %u records, %.1f MB, %u fluids, %u notes, %u faults; moving shapes: %llu records, %llu shape moves, %llu hulls; force fields: %u records, %u changes, %u game kernels",records,written/1048576.0,fluids_seen,notes,faults,dyn_records,dyn_shapes,dyn_hulls,field_records,field_changes,kernels); }
} // namespace trace
