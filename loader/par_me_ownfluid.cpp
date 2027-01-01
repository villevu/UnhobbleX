// Mirror's Edge and Batman: Arkham Asylum CPU fluids. par.c verifies the core file and collision stage first.
#define NOMINMAX
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <cstdio>
#include <condition_variable>
#include <map>
#include <mutex>
#include <thread>
#include <memory>
#include <vector>
#include "ux_fluid.h"
#include "ux_scene_link.h"
#include "ux_fluid_game.h"

extern "C" {
#include "par_ctl.h"
void logf_(const char*, ...);
void* __cdecl NxGetPhysicsSDK(void);
}

namespace {
using namespace ux_fluid;
using scene_link::call;
#include "ux_fluid_host.inl"                                       // the shared host: it sees this game only through the adapter below

// Both 2.8.0 cores use the stock 2.8.x scene slots. The bundled core and the
// installed runtime have different scene tables. Validate slot 126 before arming.
struct Layout { unsigned table,create,fluid; };
const Layout bundled={0x292154,0x14d4d0,0x298984},runtime={0x2f1814,0x159660,0x2fd4ec};
const Layout* layout=nullptr;
const char* layout_name="";
CreateFn original_create=nullptr;
bool requested() {
    return g_ctl && g_ctl->enabled && g_ctl->effects_mode==1 && !par_ctl_on_gpu(g_ctl) && host_wanted();
}
bool takes(const void* desc) {
    // All seven captured types fit in a single handover and use CPU, one-way collisions.
    const uint32_t method=at<uint32_t>(desc,d_method),flags=at<uint32_t>(desc,d_flags);
    return (method==SPH || method==NO_INTERACTION) && !(flags&(FF_HARDWARE|FF_TWOWAY|FF_PROJECT)) &&
           at<uint32_t>(desc,d_max)<=4096;
}

// Called after the scene has completed fetchResults. On both 2.8.0 builds adds
// immediately enter the particle store, including on a frame without a substep.
// The live ID count at +0x3c follows deletions even when write buffers change.
// The counter at +0x24 is a high-water mark and stays nonzero after emptying.
int counts(void* n,uint32_t out[4]) {
    __try {
        unsigned char* f=*(unsigned char**)((char*)n+0x14);
        if (!f || *(void**)f!=g_core+layout->fluid) return 0;
        out[0]=out[2]=out[3]=*(uint16_t*)(f+0x3c); out[1]=0;
        return 1;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
int after_step(void* n) { uint32_t c[4]; return counts(n,c)?0:-1; }
void tune(Config& c,const void*) {
    c.visual.limit_speed=true;
    c.visual.min_friction=0;
    c.visual.max_restitution=1;
    // The level is triangles and thin convexes: without this one shard of the census snapshot was thrown 8 m (0.4 m with it).
    c.visual.strict_triangles=true;
    if (c.method==NO_INTERACTION) { single_pieces(c.visual); c.visual.core_280=true; }
    c.recycle_births=true;      // seen in a trace of the flyby: 78 and 370 shards more than the game at the start windows without it
}
const GameAdapter adapter={
    "par/me/ownfluid","PXPAR_ME_OWNFLUID","PXPAR_ME_OWNFLUID_SNAPSHOT","PXPAR_ME_OWNFLUID_VISUAL",
    127,140,142,5,3,78,scene_link::Slots(),requested,takes,after_step,counts,
    "PXPAR_ME_OWNFLUID_FAST",nullptr,tune,false,nullptr,nullptr,true,
    true     // core_clock: the game sets maxTimestep from the frame time (10 and 12 ms were read at the first fluid of two runs)
};
#include "par_asylum_ownfluid.inl"
const GameAdapter* game=&adapter;                                  // Mirror's Edge's, or asylum::adapter
void* __fastcall create(void* scene,void* edx,void* desc) {
    if (game==&asylum::adapter) asylum::note_fields(scene);
    if (void* ours=host_create(scene,desc,original_create)) return ours;
    void* native=original_create(scene,edx,desc);
    host_core_made(scene,desc,native);
    return native;
}
unsigned char* pending_core=nullptr;
volatile LONG pending=0;
int arm(unsigned char* core,bool panel) {
    void** slot=(void**)(core+layout->table)+126;
    if (*slot!=core+layout->create || !host_install(game,core,panel)) return 0;
    if (!patch(slot,(void*)create,(void**)&original_create)) {
        switch_off("cannot wrap createFluid"); return 0;
    }
    logf_("%s: createFluid wrapped for the %s core (%s)",game->log,layout_name,game==&adapter?"UnhobbleX+ and Max":"UnhobbleX+");
    return 1;
}
int install(unsigned char* core,const char* dir) {
    if (((void**)(core+layout->table))[126]!=core+layout->create) {
        logf_("%s: unexpected scene table, unified core off",game->log); return 0;
    }
    const bool panel=host_panel_follow(game,dir);
    if (panel?panel_now():env_is(game->env_arm,"1")) return arm(core,panel);
    host_offered();
    if (panel) { pending_core=core; InterlockedExchange(&pending,1); }
    return 0;
}
} // namespace

extern "C" int par_me_ownfluid_install(unsigned char* core,const char* dir,int build) {
    if (build!=1 && build!=2) return 0;
    layout=build==2?&bundled:&runtime; layout_name=build==2?"bundled":"runtime";
    return install(core,dir);
}
// Arkham Asylum's cores: build 1 is 2.8.1.51, 2 is 2.8.1.33, 3 is 2.8.1.58.
extern "C" int par_arkham_ownfluid_install(unsigned char* core,const char* dir,int build) {
    if (build<1 || build>3) return 0;
    layout=build==1?&asylum::v51:build==2?&asylum::v33:&asylum::v58;
    layout_name=build==1?"2.8.1.51":build==2?"2.8.1.33":"2.8.1.58";
    game=&asylum::adapter;
    char v[16];
    if (env_get("PXPAR_ARKHAM_OWNFLUID_MIXED",v,sizeof(v))==1 && v[0]>='0' && v[0]<='2' && !v[1]) asylum::g_mixed=(unsigned)(v[0]-'0');
    if (env_get("PXPAR_ARKHAM_OWNFLUID_NEIGHBOURS",v,sizeof(v))>0) { const int n=atoi(v); if (n>=4 && n<=4096) asylum::g_neighbours=(unsigned)n; }
    if (env_get("PXPAR_ARKHAM_OWNFLUID_TRIANGLES",v,sizeof(v))>0) { const int n=atoi(v); if (n>=0 && n<=2) asylum::g_tris=n; }
    if (env_get("PXPAR_ARKHAM_OWNFLUID_FRICTION",v,sizeof(v))>0) asylum::g_friction=atoi(v);
    if (env_get("PXPAR_ARKHAM_OWNFLUID_HZ",v,sizeof(v))>0) { const int n=atoi(v); if (n>=15 && n<=240) asylum::g_hz=(float)n; }
    return install(core,dir);
}
extern "C" void par_me_ownfluid_poll() {
    if (InterlockedCompareExchange(&pending,0,0) && panel_now() && InterlockedExchange(&pending,0))
        arm(pending_core,true);
}
