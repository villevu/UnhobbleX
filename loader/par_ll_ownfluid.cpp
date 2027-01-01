// Opt-in Metro: Last Light Mode 3 preview: UnhobbleX's own fluid (ux_fluid.h) simulates the fluids the game creates while Mode 3 is selected.
//
// PXPAR_LL_OWNFLUID=1, or a file par_ll_ownfluid.txt next to the loader, arms it (see arm() for the file). Armed, an inline hook at
// NpScene::createFluid of Last Light's own core (2.8.3.43, the 3,421,504-byte file par.c calls variant 2) asks the shared host
// first: in Mode 3, SPH, no-interaction and mixed fluids reach the game as a ux_fluid::Fluid instead of the core's NxFluid.
// Leaving Mode 3 hands each fluid back to the core's own fluid, so Exact never simulates with our code. Fluids created outside
// Mode 3 are never ours. Not armed, nothing in the core is patched and nothing here runs: Exact stays the original.
//
// How that is done (the standby fluid, the wrapped scene methods, the stepper, the handover, the audits) is the same for every
// game and is in ux_fluid_host.inl, included below. This file holds what is true of Last Light and its PhysXCore build only,
// handed to the host as one GameAdapter (ux_fluid_game.h), the createFluid hook, and the entry point par.c calls.
//
// Last Light creates its five fluids once per scene and keeps them for the whole benchmark loop (SHARED_EFFECTS_BASELINES.md),
// so only a run that is in Mode 3 when the scene is built gets our fluids: start it in Enhanced (par_enhanced.txt or
// PXPAR_LL_START_MODE=enhanced, ll_debris_install). Steam restarts the game without the launcher's environment, which is why
// the file arms it too.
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
#include "ux_fluid_ll_tune.h"
extern "C" {
#include "par_ctl.h"
void logf_(const char*, ...);
void* __cdecl NxGetPhysicsSDK(void);
}

namespace {
using namespace ux_fluid;
using scene_link::call;
#include "ux_fluid_host.inl"                                       // the shared host: it sees this game only through the adapter below

// Last Light's 2.8.3.43 core has the 2.8.4.4 headers' slots, measured on the core itself: NxScene createFluid 126, releaseFluid
// 127, simulate 140, fetchResults 142 (one lower than Borderlands 2's from createFluid on); NxPhysicsSDK getParameter 3,
// releaseScene 5; getParameter(78) gives 925, the packet limit. The scene link's default Slots() passed every check there.
const unsigned kSceneRelease=127,kSceneSimulate=140,kSceneFetch=142,kSdkReleaseScene=5,kSdkParameter=3,kMaxPackets=78;

bool mode3() { return g_ctl && g_ctl->enabled && g_ctl->effects_mode==1; }
bool requested() { return mode3() && host_wanted(); }                // Mode 3, and the panel's checkbox when this run follows it
// Last Light's five fluid types (census of the D6 benchmark): 0 mixed, 12,503 particles at most, the heavy one; 1 to 3 SPH with
// scene gravity off (flags 0xA) and a 0.5 m collision distance, smoke or dust; 4 SPH, a small gravity-on goo. Borderlands 2
// leaves mixed fluids to the core; here that would leave the heavy fluid, the one with room for a gain, on the core.
bool takes(const void* desc) {                                      // asked in Mode 3 only: the host tests requested() first
    const uint32_t method=at<uint32_t>(desc,d_method);
    return method==SPH || method==NO_INTERACTION || method==MIXED;
}

// PXPAR_LL_OWNFLUID_MIXED (or the file's "mixed 0|1|2"), read once at install: how the mixed main fluid steps, 0 without particle
// forces, 1 with them on every step, 2 on alternate steps as the core (kLlMixedDefault, ux_fluid_ll_tune.h, when unset or not 0-2).
const unsigned kMixedDefault=kLlMixedDefault;
unsigned g_mixed=kMixedDefault;
const char* const kMixedNames[3]={"as no interaction","as SPH on every step","as SPH on alternate steps, as the core"};
// Per fluid, after from_desc (GameAdapter::tune): the mixed fluid's particle forces, limit_speed, the friction floor off for
// gravity-off fluids, the restitution cap lifted to the fluid's own static restitution (max(.15, restitutionForStaticShapes)),
// strict triangle contacts. Why each: ux_fluid_ll_tune.h, shared with the replay (ux_fluid_test.cpp --game ll). limit_speed's
// step is the host's: the scene's getTiming, maxTimestep under fixed timing (ux_fluid_host.inl, scene_step). Here, not in
// ll_tune (a replay loads its particles in one add): at most 4096 adds between two steps, as the core takes (Config::add_cap;
// ux_ll_ownfluid_wiring_test census: one add of 20,000 gave the core's fluid 4096 and ours, before, 16,383).
const uint32_t kCoreAddsPerStep=4096;
void tune(Config& c,const void*) { ll_tune(c,g_mixed); c.add_cap=kCoreAddsPerStep; }

// The core fluid behind an NpFluid (probes on this core, 2.8.3.43): NpFluid+0x14 points at Fluid+0x74, the low-level interface
// (vtable rva 0x200DB4; Fluid's own at +0 is rva 0x200F28). Fluid: +0x300 ids in use (particles plus adds not yet stepped),
// +0x308/+0x30c adds waiting for the next step start (32 bytes each, at most 4096: 0x27b6f), +0x348 id map {u16* index, u16 count,
// u16 max}, +0x74 slot 0x168: low-level count, +0x36b set by the step start (0x26c60) and cleared by fetchResults' write-out
// (0x26410), which is skipped while NX_FF_ENABLED is off: a fluid switched off with a step in flight keeps the byte set until it
// is switched on and stepped again. On this core a step never spanned two simulate/fetchResults pairs (blocking and polled
// fetches, checkResults, fixed and variable timing), and adds made between simulate and fetch are held by the NpFluid (+0x60,
// 32 bytes each) until fetch. Unlike Borderlands 2's, out[0] and out[2] count adds not yet stepped: after a fetch out[0] is the
// rows plus out[1], and out[3] equals the rows. Checked over 90 steps of each method, with and without particles, 3 runs.
char* core_fluid(void* n) { char* p=*(char**)((char*)n+0x14); return p?p-0x74:nullptr; }
int core_in_step(void* n) {                                         // 1 in flight, 0 not, -1 unreadable
  __try { char* F=core_fluid(n); return F?*(uint8_t*)(F+0x36b)!=0:-1; } __except(EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
int core_counts(void* n,uint32_t out[4]) {
  __try {
    char* F=core_fluid(n); if (!F) return 0;
    out[0]=*(uint32_t*)(F+0x300); out[1]=(uint32_t)((*(char**)(F+0x30c)-*(char**)(F+0x308))>>5);
    char* map=*(char**)(F+0x348); out[2]=map?*(uint16_t*)(map+4):~0u;
    void* ll=F+0x74; typedef uint32_t (__fastcall* GetFn)(void*,void*); out[3]=((GetFn)(*(void***)ll)[0x168/4])(ll,nullptr)&0xffff;
    return 1;
  } __except(EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

// Last Light's game adapter: all the host knows of this game, in the order of GameAdapter's fields (ux_fluid_game.h).
const GameAdapter kLl={
    "par/ll/ownfluid","PXPAR_LL_OWNFLUID","PXPAR_LL_OWNFLUID_SNAPSHOT","PXPAR_LL_OWNFLUID_VISUAL",   // log, env_arm, env_snapshot, env_visual
    kSceneRelease,kSceneSimulate,kSceneFetch,kSdkReleaseScene,kSdkParameter,kMaxPackets,
    scene_link::Slots(),                                           // link: the 2.8.4.4 headers' numbers, which this core has
    requested,takes,core_in_step,core_counts,
    "PXPAR_LL_OWNFLUID_FAST","PXPAR_LL_OWNFLUID_HIDE",             // env_fast, env_hide
    tune,
    true,"PXPAR_LL_OWNFLUID_LATE"};                                // core_steps_in_simulate (measured 2026-12-15, see the plan), env_launch_late

// NpScene::createFluid of this core: rva 0xE89A0, scene vtable (rva 0x217CF4) slot 126 at rva 0x217EEC, __thiscall(scene, const
// NxFluidDescBase&), ret 4. It starts sub esp,148h; push ebp; mov ebp,ecx; mov ecx,[ebp+10h]; call ...: the first instruction is
// exactly the 6 stolen bytes and has no relative operand, nothing in the file jumps into bytes 1 to 5, and the vtable slot is the
// only reference to the function. An inline hook, as Borderlands 2's (par_bl2.c), catches every scene's createFluid from the first
// one on, with no SDK or scene to wait for (par_install runs when the core loads, before the game has either).
const uint32_t kCreateFluidRva=0xE89A0,kCreateFluidSlotRva=0x217CF4+126*4;
const unsigned char kCreateFluidSig[]={0x81,0xEC,0x48,0x01,0x00,0x00,0x55,0x8B,0xE9,0x8B,0x4D,0x10,0xE8};
const unsigned kSteal=6;                                           // sub esp,148h
CreateFn g_core_create=nullptr;                                    // the trampoline: the stolen instruction, then a jump back
bool g_gpu_logged=false,g_mode_warned=false;

void* __fastcall ll_create_fluid(void* scene,void* edx,void* desc) {
    const unsigned char* d=(const unsigned char*)desc; void* r=nullptr; bool gpu=false;
    if (g_ctl && par_ctl_on_gpu(g_ctl)) {                           // known only once the SDK exists: GPU PhysX is NVIDIA's path, nothing of ours
        gpu=true; if (!g_gpu_logged) { g_gpu_logged=true; logf_("%s: PhysX runs on the graphics card - every fluid stays the core's",kLl.log); }
    } else r=host_create(scene,desc,g_core_create);                 // what par_ll_ownfluid_create does
    // Last Light builds its fluids once per scene: armed, but outside Mode 3 at that moment, the whole loop runs on the core's
    // fluids. That happens when the start in Enhanced was not applied (ll_debris_install applies it only once its packet hook is
    // in: PXPAR_MAFIA_DEBRIS_SLEEP=0 or a signature mismatch skip it). Said once, plainly.
    if (!gpu && !r && g_armed && !g_off && !mode3() && !g_mode_warned) {
        g_mode_warned=true;
        logf_("%s: WARNING: armed, but a fluid was created while Mode 3 (Enhanced) is not selected: it stays the core's, and Last Light keeps its "
              "fluids for the whole scene. Start in Enhanced (par_enhanced.txt or PXPAR_LL_START_MODE=enhanced; applied only with the debris sleep hook in)",kLl.log);
    }
    const bool ours=r!=nullptr;
    if (!r) { r=g_core_create(scene,edx,desc); if (!gpu) host_core_made(scene,desc,r); }   // the core's own: counted for the panel
    logf_("%s: createFluid: max %u, method %u (1 SPH, 2 no interaction, 4 mixed), flags 0x%X, %.3f per m, collision distance x%.3f, group %u -> %p (%s)",
          kLl.log,at<uint32_t>(d,d_max),at<uint32_t>(d,d_method),at<uint32_t>(d,d_flags),at<float>(d,d_rest_ppm),at<float>(d,d_coll_dist),
          (unsigned)at<uint16_t>(d,d_group),r,ours?"UnhobbleX's":!r?"FAILED":gpu?"the core's, GPU PhysX":"the core's");
    return r;
}

// The entry bytes and the vtable slot, before anything is armed: on any difference the preview stays off.
bool create_fluid_matches(unsigned char* core) {
    const uint32_t image=((IMAGE_NT_HEADERS32*)(core+((IMAGE_DOS_HEADER*)core)->e_lfanew))->OptionalHeader.SizeOfImage;
    if (kCreateFluidRva+sizeof(kCreateFluidSig)>image || kCreateFluidSlotRva+4>image) return false;
    return !memcmp(core+kCreateFluidRva,kCreateFluidSig,sizeof(kCreateFluidSig)) && *(unsigned char**)(core+kCreateFluidSlotRva)==core+kCreateFluidRva;
}
bool hook_create_fluid(unsigned char* core) {
    unsigned char* entry=core+kCreateFluidRva; DWORD old;
    unsigned char* tramp=(unsigned char*)VirtualAlloc(nullptr,64,MEM_COMMIT|MEM_RESERVE,PAGE_EXECUTE_READWRITE);
    if (!tramp) { logf_("%s: cannot allocate the createFluid trampoline - preview off",kLl.log); return false; }
    if (!VirtualProtect(entry,8,PAGE_EXECUTE_READWRITE,&old)) { VirtualFree(tramp,0,MEM_RELEASE); logf_("%s: cannot unprotect createFluid - preview off",kLl.log); return false; }
    memcpy(tramp,entry,kSteal);                                    // sub esp,148h
    tramp[kSteal]=0xE9; *(int*)(tramp+kSteal+1)=(int)((entry+kSteal)-(tramp+kSteal+5));
    FlushInstructionCache(GetCurrentProcess(),tramp,kSteal+5);
    g_core_create=(CreateFn)tramp;
    // One locked 8-byte store (the entry is 8-byte aligned, rva 0xE89A0): it replaces exactly the first instruction (bytes 6 and 7
    // are written back as they were), so a thread entering createFluid at that moment runs either the old instruction or the
    // jump, never a mix. Needed for the late install (par_ll_ownfluid_poll), harmless at load.
    unsigned char now[8]; memcpy(now,entry,8); unsigned char want[8]; memcpy(want,now,8);
    want[0]=0xE9; *(int*)(want+1)=(int)((unsigned char*)ll_create_fluid-(entry+5)); want[5]=0x90;
    LONG64 was,next; memcpy(&was,now,8); memcpy(&next,want,8);
    if (((uintptr_t)entry&7) || InterlockedCompareExchange64((volatile LONG64*)entry,next,was)!=was) {
        VirtualProtect(entry,8,old,&old); logf_("%s: createFluid's entry changed or is not aligned - preview off, nothing patched",kLl.log); return false;
    }
    if (!VirtualProtect(entry,8,old,&old)) logf_("%s: could not restore createFluid's page protection",kLl.log);
    FlushInstructionCache(GetCurrentProcess(),entry,8);
    return true;
}

// What arms it: the environment (PXPAR_LL_OWNFLUID, if set at all, decides), else par_ll_ownfluid.txt next to the loader, else the
// control panel's checkbox (unhobblex_own_effects.txt next to the loader, host_panel_follow: followed while the game runs; no options). The file
// arms it by setting PXPAR_LL_OWNFLUID=1 in this process, before host_install reads it; each of its lines may name an option,
// which sets that switch the same way unless the environment already has it: "fast", "hide 1", "hide 2", "late", "mixed 0", "mixed 1",
// "mixed 2", "visual 0", "snapshot". Empty lines and lines starting with # or ; are skipped. Returns the source, or null when not armed.
const char* arm(const char* dir,char* why,size_t why_size) {
    char v[16]; g_follow_panel=false;                               // the environment or par_ll_ownfluid.txt decide for the whole run
    if (env_get(kLl.env_arm,v,sizeof(v))) {                         // a value too long is "(too long)": not 1, so not armed
        if (strcmp(v,"1")) { snprintf(why,why_size,"%s=%s in the environment",kLl.env_arm,v); return nullptr; }
        snprintf(why,why_size,"%s=1; par_ll_ownfluid.txt not read",kLl.env_arm); return "the environment";
    }
    char path[MAX_PATH*2]; snprintf(path,sizeof(path),"%spar_ll_ownfluid.txt",dir?dir:"");
    FILE* f=fopen(path,"r");
    if (!f) {
        if (host_panel_follow(&kLl,dir) && panel_now()) { snprintf(why,why_size,"no options"); return "the control panel's switch"; }   // the default options
        snprintf(why,why_size,"no %s=1, no par_ll_ownfluid.txt",kLl.env_arm); return nullptr;
    }
    SetEnvironmentVariableA(kLl.env_arm,"1");
    static const struct { const char* line; const char* var; const char* value; } options[]={
        {"fast","PXPAR_LL_OWNFLUID_FAST","1"},{"hide 1","PXPAR_LL_OWNFLUID_HIDE","1"},{"hide 2","PXPAR_LL_OWNFLUID_HIDE","2"},{"late","PXPAR_LL_OWNFLUID_LATE","1"},
        {"mixed 0","PXPAR_LL_OWNFLUID_MIXED","0"},{"mixed 1","PXPAR_LL_OWNFLUID_MIXED","1"},{"mixed 2","PXPAR_LL_OWNFLUID_MIXED","2"},
        {"visual 0","PXPAR_LL_OWNFLUID_VISUAL","0"},{"snapshot","PXPAR_LL_OWNFLUID_SNAPSHOT","1"}};
    char line[128],set[256]=""; unsigned ignored=0;
    while (fgets(line,sizeof(line),f)) {
        // A line longer than the buffer comes back in pieces, and a later piece of a comment could name an option: the rest of
        // such a line is read and dropped, and the whole line is ignored.
        if (!strchr(line,'\n')) {
            unsigned extra=0; int ch; while ((ch=fgetc(f))!=EOF && ch!='\n') ++extra;
            if (extra) { ++ignored; logf_("%s: par_ll_ownfluid.txt: a line of more than %u characters - ignored",kLl.log,(unsigned)sizeof(line)-1); continue; }
        }
        char* s=line; while (*s==' ' || *s=='\t') ++s;
        size_t n=strlen(s); while (n && (s[n-1]=='\r' || s[n-1]=='\n' || s[n-1]==' ' || s[n-1]=='\t')) s[--n]=0;
        if (!n || *s=='#' || *s==';') continue;
        bool known=false;
        for (const auto& o:options) if (!_stricmp(s,o.line)) {
            known=true; char have[16];
            if (env_get(o.var,have,sizeof(have))) { logf_("%s: par_ll_ownfluid.txt: \"%s\" left alone, the environment has %s=%s",kLl.log,s,o.var,have); break; }
            SetEnvironmentVariableA(o.var,o.value);
            if (strlen(set)+strlen(o.var)+8<sizeof(set)) { strcat(set,set[0]?", ":""); strcat(set,o.var); strcat(set,"="); strcat(set,o.value); }
            break;
        }
        if (!known) { ++ignored; logf_("%s: par_ll_ownfluid.txt: line \"%s\" is not an option - ignored",kLl.log,s); }
    }
    fclose(f);
    snprintf(why,why_size,"%s",set[0]?set:"no options");
    return "par_ll_ownfluid.txt";
}
} // namespace

// par.c calls this for Last Light's core only (variant 2, PC_GAME_METRO), when the core is loaded; dir is the loader's folder with
// a trailing backslash. Returns 1 when armed and the createFluid hook is in place; 0 leaves the core untouched.
namespace {
unsigned char* g_late_core=nullptr; volatile LONG g_late_done=0;   // following the panel's checkbox, off at load: the core, for arming later
int install_now(unsigned char* core,const char* source,const char* why) {
    { char v[16]; g_mixed=kMixedDefault; if (env_get("PXPAR_LL_OWNFLUID_MIXED",v,sizeof(v))==1 && v[0]>='0' && v[0]<='2' && !v[1]) g_mixed=(unsigned)(v[0]-'0'); }
    logf_("%s: armed by %s (%s); mixed fluids step %s (PXPAR_LL_OWNFLUID_MIXED=%u)",kLl.log,source,why,kMixedNames[g_mixed],g_mixed);
    if (!host_install(&kLl,core,g_follow_panel)) return 0;
    if (!hook_create_fluid(core)) { g_off=true; return 0; }
    logf_("%s: createFluid hook at core+0x%X (signature matched, scene vtable slot 126 points there)",kLl.log,kCreateFluidRva);
    return 1;
}
}
extern "C" int par_ll_ownfluid_install(unsigned char* core,const char* dir) {
    char why[300]="";
    const char* source=arm(dir,why,sizeof(why));
    if (!source) {
        logf_("%s: not armed (%s); the core is not touched",kLl.log,why);
        if (create_fluid_matches(core)) host_offered();             // the panel can say "off" for this game
        if (g_follow_panel && create_fluid_matches(core)) g_late_core=core;   // the checkbox may be ticked later: par_ll_ownfluid_poll
        return 0;
    }
    // No GPU test here: the processor is known only once the SDK exists (publish_processor), after this runs. ll_create_fluid asks
    // at every createFluid and leaves GPU PhysX's fluids to the core (logged once); the hook then only passes calls through.
    if (!create_fluid_matches(core)) {
        logf_("%s: NpScene::createFluid at core+0x%X or its vtable slot is not Last Light's 2.8.3.43 one - not armed, the core is not touched",kLl.log,kCreateFluidRva);
        return 0;
    }
    return install_now(core,source,why);
}

// The checkbox ticked while the game runs. par.c calls this from its fluid collision hook (hook_ce60), that is from inside a
// simulate, between the scene's simulate and fetchResults: the one stretch in which the game may not call createFluid (the core
// refuses scene changes then), so no thread is in the six entry bytes the hook rewrites. It costs one test per call until then.
// Only fluids created afterwards are ours, and Last Light creates its fluids when a level (or a benchmark loop) loads.
extern "C" void par_ll_ownfluid_poll(void) {
    if (!g_late_core || g_late_done || !panel_now()) return;
    if (InterlockedExchange(&g_late_done,1)) return;
    if (g_ctl && par_ctl_on_gpu(g_ctl)) { logf_("%s: the control panel's switch is on, but PhysX runs on the graphics card - nothing installed",kLl.log); return; }
    install_now(g_late_core,"the control panel's switch, while the game runs","no options");
}

// par.c calls this instead for a Metro core that is not Last Light's 2.8.3.43 (another variant, an unknown build, or a file whose
// identity check failed): if the own fluid's switch is on, one line says it is not installed here. Read only: it arms nothing
// (arm() would set PXPAR_LL_OWNFLUID=1 and the options in the process) and patches nothing.
extern "C" void par_ll_ownfluid_not_here(const char* dir,const char* core) {
    char v[16]; const int env=env_get(kLl.env_arm,v,sizeof(v)); const char* by=nullptr;
    if (env) { if (env==1 && !strcmp(v,"1")) by="PXPAR_LL_OWNFLUID=1"; }
    else { char path[MAX_PATH*2]; snprintf(path,sizeof(path),"%spar_ll_ownfluid.txt",dir?dir:""); if (GetFileAttributesA(path)!=INVALID_FILE_ATTRIBUTES) by="par_ll_ownfluid.txt"; }
    if (by) logf_("%s: armed by %s, but this core (%s) is not Last Light's 2.8.3.43 one - not installed, nothing patched",kLl.log,by,core?core:"unknown");
}

// Called by the createFluid hook before the core's own createFluid. Returns the fluid to give the game, or NULL for "use the core".
extern "C" void* par_ll_ownfluid_create(void* scene,void* desc,CreateFn native_create) { return host_create(scene,desc,native_create); }

// 1 if the game's fluid object is one of ours that UnhobbleX still simulates.
extern "C" int par_ll_ownfluid_owns(void* fluid) { return host_owns(fluid); }
