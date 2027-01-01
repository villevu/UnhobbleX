// Batman: Arkham City GOTY, included by par_bl2_ownfluid.cpp. Both 2.8.4.6 builds share
// the native particle store and createFluid hook. City uses the standard scene slots.
namespace city {
bool wanted() {
    return g_ctl && !par_ctl_on_gpu(g_ctl) && g_ctl->enabled && g_ctl->effects_mode==1 && host_wanted();
}
bool eligible(const void* desc) {
    if (!takes(desc) || (at<uint32_t>(desc,d_flags)&(FF_HARDWARE|FF_TWOWAY|FF_PROJECT))) return false;
    // Keep City's persistent debris on native contacts and per-particle force fields.
    // These are the non-SPH pools from the GOTY census, including their spawn reserves.
    if (at<uint32_t>(desc,d_method)==NO_INTERACTION) {
        const unsigned cap=at<uint32_t>(desc,d_max), reserve=at<uint32_t>(desc,d_reserve);
        if ((cap==8392 && reserve==200) || (cap==16384 && reserve==1000)) {
            static const bool take_debris=env_is("PXPAR_CITY_OWNFLUID_DEBRIS","1");
            return take_debris;
        }
    }
    return true;
}
bool valid_store(void* n) {
    __try { return **(unsigned char***)((char*)n+0x14)==g_core+0x3154d8; }
    __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
int busy(void* n) { return valid_store(n)?core_in_step(n):-1; }
int counts(void* n,uint32_t out[4]) { return valid_store(n)?core_counts(n,out):0; }

void configure(Config& c,const void*) {
    c.visual.limit_speed=true;
    c.visual.min_friction=0;
    c.visual.max_restitution=1;
}

// One representative position and velocity per occupied cell. Widen the cells when
// the level is spread out to bound the number of samples even with 200+ fields.
struct Samples {
    enum { capacity=256 };
    struct Cell { int x,y,z; unsigned index; };
    Cell table[1024];
    V3 pos[capacity],vel[capacity],sum[capacity],force[capacity],torque[capacity];
    V3 slope[3][capacity],faster[capacity],more[capacity]; bool sloped;   // how the answer grows with a particle's speed along x, y, z
    unsigned count;
    std::vector<uint16_t> cell;
    bool collect(Fluid& f,float width) {
        memset(table,0,sizeof table); count=0;
        bool full=false; int lx=0,ly=0,lz=0; unsigned last=0;         // the rows come grouped by place: often the cell of the one before
        f.each_held([&](uint32_t id,V3 p,V3 v,float,bool) {
            if (full) return;
            const int x=ifloor(p.x/width),y=ifloor(p.y/width),z=ifloor(p.z/width);
            if (last && x==lx && y==ly && z==lz) { cell[id]=(uint16_t)(last-1); return; }
            unsigned h=(x*73856093u ^ y*19349663u ^ z*83492791u)&1023;
            while (table[h].index && (table[h].x!=x || table[h].y!=y || table[h].z!=z)) h=(h+1)&1023;
            if (!table[h].index) {
                if (count==capacity) { full=true; return; }
                pos[count]=p; vel[count]=v; sum[count]={};
                table[h]={x,y,z,++count};
            }
            last=table[h].index; lx=x; ly=y; lz=z; cell[id]=(uint16_t)(last-1);
        });
        return !full;
    }
};

// SDK 2.8.4 NxScene and NxForceField slots. samplePoints handles inclusion/exclusion
// shapes and kernels. Scale its force for the fluid material, volume and particle mass.
// A field that slows what moves in it answers by the particle's own speed: Alice's follows her and takes 4 times the speed a second. With
// one answer per cell a blob flying past would drag the goo lying there along. So such a field is asked how its answer changes with
// speed, and each particle gets it for its own. Only the core's linear kernel says so (NxForceFieldLinearKernelDesc::velocityMultiplier,
// 9 numbers from 15); a game's own kernel stays at the cell's answer. Asked far off, so that its noise does not count.
bool by_speed(void* field) {
    static const size_t size=((IMAGE_NT_HEADERS*)(g_core+((IMAGE_DOS_HEADER*)g_core)->e_lfanew))->OptionalHeader.SizeOfImage;
    void* kernel=call<void*>(field,7); if (!kernel || (size_t)(*(unsigned char**)kernel-g_core)>=size) return false;
    float d[64]={}; call<void>(kernel,26,(void*)d);
    for (int i=15;i<24;++i) if (d[i]!=0) return true;
    return false;
}
int evaluate(void* scene,const Config& c,Samples& s) {
    s.sloped=false;
    __try {
        unsigned n=call<unsigned>(scene,16);
        if (!n) return 0;
        if (n>4096) return -1;
        void** fields=call<void**>(scene,17);
        const float volume=1.f/(c.rest_ppm*c.rest_ppm*c.rest_ppm);
        scene_link::Filter filter; const bool masks=scene_link::Filter::read(scene,scene_link::Slots(),filter);
        int used=0;
        for (unsigned i=0;i<n;++i) {
            void* field=fields[i];
            unsigned type=call<unsigned>(field,22);
            if (type!=2 && type!=3) continue;
            if (!call<bool>(scene,48,c.group,call<uint16_t>(field,14))) continue;
            if (masks && !scene_link::field_meets(filter,field,c.groups)) continue;   // its groups mask too has to let it reach this fluid
            float scale=call<float>(scene,34,call<uint16_t>(field,34),c.ff_material);
            if (!scale) continue;
            // Type 2 answers with an acceleration as it is; type 3 with a force, per volume if the volume flag (0x20) is set. The flag says
            // nothing about type 2 (measured on City's, Alice's and Borderlands 2's cores), though these games' fields all carry it.
            if (type==3) scale/=call<unsigned>(field,30)&32?c.rest_density:volume*c.rest_density;
            call<void>(field,32,s.count,s.pos,s.vel,s.force,s.torque);
            bool reached=false;
            for (unsigned j=0;j<s.count;++j) { s.sum[j]=s.sum[j]+s.force[j]*scale; reached|=dot(s.force[j],s.force[j])>0; }
            ++used;
            if (reached && by_speed(field)) {
                if (!s.sloped) { memset(s.slope,0,sizeof s.slope); s.sloped=true; }
                const float far_off=1000;
                for (int axis=0;axis<3;++axis) {
                    for (unsigned j=0;j<s.count;++j) { s.faster[j]=s.vel[j]; (&s.faster[j].x)[axis]+=far_off; }
                    call<void>(field,32,s.count,s.pos,s.faster,s.more,s.torque);
                    for (unsigned j=0;j<s.count;++j) s.slope[axis][j]=s.slope[axis][j]+(s.more[j]-s.force[j])*(scale/far_off);
                }
            }
        }
        return used;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
bool any_fields(void* scene) { __try { return call<unsigned>(scene,16)!=0; } __except(EXCEPTION_EXECUTE_HANDLER) { return true; } }   // true: evaluate reports the fault
void sample(Fluid& f) {
    f.field_acceleration.clear();
    if (!f.live_count() || f.field_share<.01f || !any_fields(f.scene)) return;
    Samples s;
    s.cell.resize(f.cfg.max_particles);
    float width=std::max(.5f,1.f/f.cfg.rest_ppm);
    while (!s.collect(f,width)) width*=2;
    const int used=evaluate(f.scene,f.cfg,s);
    if (used<0) { switch_off("force field sampling failed"); return; }
    if (!used) return;
    static bool logged=false;
    if (!logged) {
        logged=true;
        logf_("%s: sampled %d fluid force fields at %u occupied cells",g_game->log,used,s.count);
    }
    f.field_acceleration.resize(f.cfg.max_particles);
    f.each_held([&](uint32_t id,V3,V3 v,float,bool) {
        const unsigned k=s.cell[id]; V3 a=s.sum[k];
        if (s.sloped) { const V3 d=v-s.vel[k]; a=a+s.slope[0][k]*d.x+s.slope[1][k]*d.y+s.slope[2][k]*d.z; }
        if (std::isfinite(dot(a,a))) f.field_acceleration[id]=a*f.field_share;
    });
}
const GameAdapter adapter={
    "par/city/ownfluid","PXPAR_CITY_OWNFLUID","PXPAR_CITY_OWNFLUID_SNAPSHOT","PXPAR_CITY_OWNFLUID_VISUAL",
    127,140,142,5,3,78,scene_link::Slots(),wanted,eligible,busy,counts,
    "PXPAR_CITY_OWNFLUID_FAST",nullptr,configure,false,nullptr,sample,true
};
} // namespace city
