// Mirror's Edge 1.0.1 opt-in cosmetic action preview. All engine calls run
// from PlayerTick on the game thread. Flight owns its rider and gas emitter.
// Only Pro Max runs the action bridge: extra bursts, a larger emitter budget,
// private glass, held punches, the sweep, and no-clip flight.
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <vector>
#include <string>
#include "me_action_policy.h"
extern "C" {
#include "par_ctl.h"
}

extern "C" void logf_(const char*, ...);
namespace {
typedef unsigned char* Obj;
struct Array { Obj* data; int count, capacity; };
struct Vec { float x,y,z; };
struct Rot { int pitch,yaw,roll; };
typedef void (__thiscall *Event)(void*,void*,void*,void*);
Event original;
Obj image;
ParCtl* ctl;
std::vector<std::string> names;
int propOffset=-1, tickName=-1;
bool busy=false, failed=false;
DWORD nextDiscovery, thread;
Obj lastPawn, lastWorld, glass, concrete, sparks, spawnFunction;
int pawnOffset=-1, worldOffset=-1, locationOffset=-1, rotationOffset=-1, velocityOffset=-1;
int physicsOffset=-1, movesOffset=-1, stateOffset=-1, poolOffset=-1;
int templateParam=-1, locationParam=-1, rotationParam=-1, returnParam=-1;
int previousPhysics=-1, previousState=-1, copies=12;
bool actionModeActive;
DWORD lastLog;
MeActionPolicy policy;
unsigned jumps, doors, punches, spawned, errors, ticks;
// Test switch PXPAR_ME_BURST_TEST=<ms> (250-10000; never set by the panel): in Pro Max a punch burst every that many ms, 110 units ahead of Faith,
// turned 72 degrees each time, so check-mode runs and benchmarks get Pro Max glass without player input.
unsigned burstTestPeriod, burstTestCount; DWORD burstTestLast;
unsigned glassComponents, concreteComponents, sparkComponents;
float playerDelta;

template<class T> T read(Obj p, int off) { return *(T*)(p+off); }
Array objects() { return read<Array>(image,0x1C4A344); }
bool live(Obj p) {
    if (!p) return false;
    Array a=objects(); int i=read<int>(p,4);
    return i>=0 && i<a.count && a.data[i]==p;
}
const char* name(Obj p) {
    if (!p) return "";
    unsigned n=read<unsigned>(p,0x2C);
    return n<names.size()?names[n].c_str():"";
}
const char* kind(Obj p) { return p?name(read<Obj>(p,0x34)):""; }
bool isA(Obj obj,const char* want) {
    Obj c=read<Obj>(obj,0x34);
    for(int i=0;c && i<32;++i,c=read<Obj>(c,0x3C)) if(!strcmp(name(c),want)) return true;
    return false;
}
std::string path(Obj p) {
    std::string s;
    for(int i=0;p && i<16;++i,p=read<Obj>(p,0x28)) s=std::string(name(p))+(s.empty()?"":"."+s);
    return s;
}
Obj findClass(const char* n) {
    Array a=objects();
    for(int i=0;i<a.count;++i) if(a.data[i] && !strcmp(name(a.data[i]),n) && !strcmp(kind(a.data[i]),"Class")) return a.data[i];
    return 0;
}
Obj field(Obj cls,const char* n,const char* type=0) {
    Array a=objects();
    for(int depth=0;cls && depth<32;++depth,cls=read<Obj>(cls,0x3C))
        for(int i=0;i<a.count;++i) {
            Obj p=a.data[i];
            if(p && read<Obj>(p,0x28)==cls && !strcmp(name(p),n) && (!type || !strcmp(kind(p),type))) return p;
        }
    return 0;
}
int property(const char* cls,const char* n,const char* type) {
    Obj p=field(findClass(cls),n,type);
    int off=p?read<int>(p,propOffset):-1;
    if(off<0 || off>0x8000) off=-1;
    logf_("par/me: %s.%s %s offset %x",cls,n,type,off);
    return off;
}
bool bootstrap() {
    Array n=read<Array>(image,0x1C4E7D8), a=objects();
    if(n.count<5 || n.count>200000 || a.count<1000 || a.count>1000000) return false;
    // Validate the name-table layout before dereferencing any engine object.
    if(wcscmp((wchar_t*)(n.data[0]+0x10),L"None") || wcscmp((wchar_t*)(n.data[1]+0x10),L"ByteProperty")) return false;
    names.resize(n.count);
    for(int i=0;i<n.count;++i) if(n.data[i]) {
        char text[256]={}; WideCharToMultiByte(CP_UTF8,0,(wchar_t*)(n.data[i]+0x10),-1,text,sizeof(text),0,0);
        text[255]=0; names[i]=text;
        if(names[i]=="PlayerTick") tickName=i;
    }
    const char* props[]={"LinearForwardTranslation","QuadraticForwardTranslation","StartTranslateAtDegree","ForwardPitchWorld"};
    const unsigned offsets[]={0x60,0x68,0x70,0x74};
    Obj c=findClass("TdSwanNeck"), known[4]={};
    for(int i=0;i<4;++i) known[i]=field(c,props[i]);
    int matches=0;
    for(int off=0x40;off<=0xB0;off+=4) {
        bool ok=true;
        for(int i=0;i<4;++i) if(!known[i] || read<unsigned>(known[i],off)!=offsets[i]) ok=false;
        if(ok) {propOffset=off; ++matches;}
    }
    if(matches!=1) {logf_("par/me: property layout validation failed (%d candidates)",matches); return false;}
    logf_("par/me: validated names=%d objects=%d property-offset field=%x",n.count,a.count,propOffset);
    pawnOffset=property("PlayerController","Pawn","ObjectProperty");
    worldOffset=property("Actor","WorldInfo","ObjectProperty");
    locationOffset=property("Actor","Location","StructProperty");
    rotationOffset=property("Actor","Rotation","StructProperty");
    velocityOffset=property("Actor","Velocity","StructProperty");
    physicsOffset=property("Actor","Physics","ByteProperty");
    stateOffset=property("TdPawn","MovementState","ByteProperty");
    movesOffset=property("TdPawn","Moves","ArrayProperty");
    poolOffset=property("WorldInfo","MyEmitterPool","ObjectProperty");
    return tickName>=0 && pawnOffset>=0 && worldOffset>=0 && locationOffset>=0 && velocityOffset>=0 && physicsOffset>=0 && poolOffset>=0;
}
void refreshNames() {
    Array n=read<Array>(image,0x1C4E7D8);
    if(n.count<(int)names.size() || n.count>200000) return;
    int first=(int)names.size(); names.resize(n.count);
    for(int i=first;i<n.count;++i) if(n.data[i]) {
        char text[256]={}; WideCharToMultiByte(CP_UTF8,0,(wchar_t*)(n.data[i]+0x10),-1,text,sizeof text,0,0);
        text[255]=0; names[i]=text;
    }
}

#include "me_particle_budget_impl.h"
bool spawnSchema(Obj fn) {
    templateParam=locationParam=rotationParam=returnParam=-1;
    Array a=objects(); bool supported=true;
    for(int i=0;i<a.count;++i) {
        Obj p=a.data[i];
        if(!p || read<Obj>(p,0x28)!=fn || !strstr(kind(p),"Property")) continue;
        int off=read<int>(p,propOffset); const char* n=name(p); const char* t=kind(p);
        unsigned flags=read<unsigned>(p,0x4C);
        logf_("par/me: SpawnEmitter field %s %s offset %x flags %x",n,t,off,flags);
        if(!(flags&0x80)) continue; // CPF_Parm: exclude script locals.
        if(off<0 || off>480) {supported=false; continue;}
        if(!strcmp(n,"EmitterTemplate") && !strcmp(t,"ObjectProperty")) templateParam=off;
        else if(!strcmp(n,"SpawnLocation") && !strcmp(t,"StructProperty")) locationParam=off;
        else if(!strcmp(n,"SpawnRotation") && !strcmp(t,"StructProperty")) rotationParam=off;
        else if(!strcmp(n,"ReturnValue") && (!strcmp(t,"ObjectProperty") || !strcmp(t,"ComponentProperty"))) returnParam=off;
        else if(strcmp(n,"AttachToActor") && strcmp(n,"bInheritScaleFromBase") && strcmp(n,"bSkipAutoActivate") && strcmp(n,"bAutoActivate")) supported=false;
    }
    return supported && templateParam>=0 && locationParam>=0 && rotationParam>=0 && returnParam>=0;
}
void discover(Obj pool) {
    refreshNames();
    spawnFunction=field(read<Obj>(pool,0x34),"SpawnEmitter","Function");
    if(!spawnFunction || !spawnSchema(spawnFunction)) {spawnFunction=0; return;}
    Array a=objects(); int best=-1;
    for(int i=0;i<a.count;++i) {
        Obj p=a.data[i]; if(!p || strcmp(kind(p),"ParticleSystem")) continue;
        std::string s=path(p), lower=s;
        if(s=="PX_ImpactEffects.Effects.PX_Impact_Concrete_Heli_02") concrete=p;
        if(s=="FX_LevelEffects.Effects.PS_FX_LevelFX_Sparks_BigSparkDirected_01") sparks=p;
        for(size_t j=0;j<lower.size();++j) if(lower[j]>='A' && lower[j]<='Z') lower[j]+=32;
        if(lower.find("glass")==std::string::npos || lower.find("default__")!=std::string::npos) continue;
        int score=0;
        if(lower.find("break")!=std::string::npos) score+=20;
        if(lower.find("impact")!=std::string::npos) score+=10;
        if(lower.find("px_")!=std::string::npos) score+=5;
        if(s=="PX_ImpactEffects.Effects.PX_Impact_Glass_Heli_01") score+=100; // original preview shards
        if(lower.find("loop")!=std::string::npos || lower.find("ambient")!=std::string::npos) score-=100;
        logf_("par/me: glass candidate score=%d %s",score,s.c_str());
        if(score>best) {best=score; glass=p;}
    }
    if(glass) {logf_("par/me: selected glass %s; %d copies per Pro Max action",path(glass).c_str(),copies); meBudgetAuditGlass(glass); ctl->effects_status=1;}
    logf_("par/me: punch templates concrete=%s sparks=%s",live(concrete)?path(concrete).c_str():"unavailable",live(sparks)?path(sparks).c_str():"unavailable");
}
#include "me_carpet_impl.h"
#include "me_glass_impl.h"
#include "me_punch_impl.h"
#include "me_flight_fog_impl.h"
bool actionModeRequested() {
    return !par_ctl_on_gpu(ctl) && MeActionPolicy::modeEnabled(ctl->enabled,ctl->effects_mode,ctl->effects_promax);
}
void tick(Obj controller) {
    actionModeActive=actionModeRequested();
    if(!actionModeActive) {
        meBudgetEnd();
        carpetEnd("mode disabled");
        previousPhysics=previousState=policy.physics=-1;
        ctl->effects_active_caps=PC_EFFECT_CAP_CPU_PHYSX;
        if(ctl->effects_status==2) ctl->effects_status=1;
        return;
    }
    ++ticks;
    if(names.empty() && !bootstrap()) return;
    Obj pawn=read<Obj>(controller,pawnOffset);
    if(!live(pawn) || !isA(pawn,"TdPlayerPawn")) {meBudgetEnd(); carpetEnd("pawn unavailable"); return;}
    Obj world=read<Obj>(pawn,worldOffset);
    if(!live(world)) {meBudgetEnd(); carpetEnd("world unavailable"); return;}
    if(pawn!=lastPawn || world!=lastWorld) {
        meEnhancedGlassReset();
        punchPattern.reset();
        sweepReset();
        meBudgetEnd();
        carpetEnd("pawn/world changed");
        lastPawn=pawn; lastWorld=world; previousPhysics=previousState=-1; glass=concrete=sparks=spawnFunction=0;
        policy=MeActionPolicy();
        nextDiscovery=0; ctl->effects_status=0;
    }
    Obj pool=read<Obj>(world,poolOffset);
    DWORD now=GetTickCount();
    meBudgetTick(pool,now);
    if(live(pool) && (!live(glass) || !live(spawnFunction)) && now>=nextDiscovery) {discover(pool); nextDiscovery=now+5000;}
    int physics=read<unsigned char>(pawn,physicsOffset);
    Vec vel=read<Vec>(pawn,velocityOffset), pos=read<Vec>(pawn,locationOffset);
    int state=stateOffset>=0?read<unsigned char>(pawn,stateOffset):-1;
    bool jump=previousPhysics==1 && physics==2 && vel.z>80;
    bool door=false, punch=false, melee=false;
    if(state>=0 && movesOffset>=0) {
        Array moves=read<Array>(pawn,movesOffset);
        if(state<moves.count && moves.count<256 && moves.data && live(moves.data[state]))
            melee=!strcmp(kind(moves.data[state]),"TdMove_Melee");
    }
    if(state>=0 && state!=previousState && movesOffset>=0) {
        Array moves=read<Array>(pawn,movesOffset);
        if(state<moves.count && moves.count<256 && moves.data && live(moves.data[state])) {
            const char* move=kind(moves.data[state]);
            logf_("par/me: movement %d -> %d (%s), physics %d vz %.1f",previousState,state,move,physics,vel.z);
            door=previousState>=0 && (!strcmp(move,"TdMove_Barge") || !strcmp(move,"TdMove_AirBarge"));
            // Only Faith's standing melee move: excludes weapons, kicks,
            // enemy melee, and attachment in the middle of an existing action.
            punch=previousState>=0 && !strcmp(move,"TdMove_Melee");
        }
    }
    previousPhysics=physics; previousState=state;
    bool active=live(pool) && live(glass) && live(spawnFunction);
    ctl->effects_active_caps=PC_EFFECT_CAP_CPU_PHYSX|(active?PC_EFFECT_CAP_ACTIONS:0);
    if(live(glass) && live(spawnFunction)) ctl->effects_status=active?2:1;
    sweepTick(pool,active);
    bool flying=carpetTick(controller,pawn,world,now,playerDelta);
    meEnhancedGlassTick(pawn);
    DWORD foregroundPid=0; GetWindowThreadProcessId(GetForegroundWindow(),&foregroundPid);
    bool mousePunch=foregroundPid==GetCurrentProcessId() && _finite(playerDelta) && playerDelta>0 && playerDelta<=0.1f
        && (GetAsyncKeyState(VK_LBUTTON)&0x8000) && (melee || carpetFlying);
    punch=punch || mousePunch;
    if(flying && !mousePunch) {policy.observe(false,physics,vel.z,false,now); return;}
    if(policy.observe(active,physics,vel.z,door,now,punch) && _finite(pos.x) && _finite(pos.y) && _finite(pos.z)) {
        if(jump) ++jumps; if(door) ++doors; if(punch) ++punches;
        Rot rot=rotationOffset>=0?read<Rot>(pawn,rotationOffset):Rot{0,0,0};
        if(punch) {
            if(rotationOffset>=0) rot=read<Rot>(controller,rotationOffset);
            double yaw=rot.yaw*(6.283185307179586/65536.0), pitch=rot.pitch*(6.283185307179586/65536.0);
            pos.x+=(float)(cos(yaw)*cos(pitch))*110; pos.y+=(float)(sin(yaw)*cos(pitch))*110;
            pos.z+=35+(float)sin(pitch)*110;
        }
        else if(door) {double angle=rot.yaw*(6.283185307179586/65536.0); pos.x+=(float)cos(angle)*100; pos.y+=(float)sin(angle)*100;}
        else pos.z-=45;
        burst(pool,pos,rot,punch?"punch":jump?"jump":"door",punch);
    }
    if(burstTestPeriod && active && now-burstTestLast>=burstTestPeriod) {
        Vec at=read<Vec>(pawn,locationOffset);
        if(_finite(at.x) && _finite(at.y) && _finite(at.z)) {
            burstTestLast=now; ++burstTestCount; ++punches;
            Rot rot=rotationOffset>=0?read<Rot>(pawn,rotationOffset):Rot{0,0,0};
            rot.yaw+=int(burstTestCount%5)*13107; rot.pitch=0;
            double yaw=rot.yaw*(6.283185307179586/65536.0);
            at.x+=(float)cos(yaw)*110; at.y+=(float)sin(yaw)*110; at.z+=35;
            burst(pool,at,rot,"test",true);
        }
    }
    if(now-lastLog>10000) {lastLog=now; logf_("par/me: tick=%u active=%d physics=%d vz=%.1f glass=%p",ticks,active,physics,vel.z,glass);}
}
void emergencyCarpetEnd() {
    __try {meBudgetEnd();} __except(EXCEPTION_EXECUTE_HANDLER) {}
    __try {carpetRestoreCollision(false);} __except(EXCEPTION_EXECUTE_HANDLER) {}
    // A failed cleanup may already have cleared carpetFlying. Release the
    // owned pawn before retrying calls so an exception cannot strand PHYS_Flying.
    __try {
        if(live(carpetPawn) && live(carpetWorld) && read<Obj>(carpetPawn,worldOffset)==carpetWorld) {
            unsigned& flags=*(unsigned*)(carpetPawn+carpetAllowOffset);
            flags=(flags&~carpetAllowMask)|carpetSavedAllow;
            if(read<unsigned char>(carpetPawn,physicsOffset)==4)
                *(unsigned char*)(carpetPawn+physicsOffset)=2;
        }
    } __except(EXCEPTION_EXECUTE_HANDLER) {}
    __try {carpetEnd("bridge exception");}
    __except(EXCEPTION_EXECUTE_HANDLER) {
        // Last-resort movement release if an engine cleanup call faults.
        __try {if(live(carpetPawn)) *(unsigned char*)(carpetPawn+physicsOffset)=2;} __except(EXCEPTION_EXECUTE_HANDLER) {}
        carpetFlying=false;
    }
}
// The action bridge is optional. Only inspect the live transient engine on PlayerTick.
ParSmoothing smoothing={};
bool smoothingFailed;
void updateSmoothing() {
    static Obj engine;
    static int offset;
    static unsigned mask;
    if(smoothingFailed || (!smoothing.field && !par_rate_request(ctl))) return;
    __try {
        if(!engine) {
            smoothingFailed=true;
            if(names.empty() && !bootstrap()) return;
            if(propOffset<0) return;
            Obj cls=findClass("GameEngine");
            Obj prop=field(cls,"bSmoothFrameRate","BoolProperty");
            if(!prop) return;
            offset=read<int>(prop,propOffset);
            mask=read<unsigned>(prop,0x84); // validated Mirror's Edge BoolProperty layout (me_carpet_impl.h)
            if(offset<0x3c || offset>=0x8000 || (offset&3) || !mask || (mask&(mask-1))) return;
            Array a=objects();
            for(int i=0;i<a.count;++i) {
                Obj p=a.data[i];
                if(p && !strcmp(name(read<Obj>(p,0x28)),"Transient") && isA(p,"GameEngine")) {
                    if(engine) return;
                    engine=p;
                }
            }
            if(!engine) return;
            smoothingFailed=false;
            logf_("par/me: found live GameEngine.bSmoothFrameRate");
        }
        if(live(engine)) par_smoothing_set(ctl,&smoothing,(unsigned*)(engine+offset),mask);
    } __except(EXCEPTION_EXECUTE_HANDLER) { smoothingFailed=true; }
    if(smoothingFailed) ctl->rate_engine=2;
}
void safeTick(Obj self) {
    __try { tick(self); }
    __except(EXCEPTION_EXECUTE_HANDLER) {emergencyCarpetEnd(); failed=true; ctl->effects_status=3; ctl->effects_mode=0; ctl->effects_promax=0; logf_("par/me: action bridge disabled after exception %08x",GetExceptionCode());}
}
void __fastcall hook(void* self,void*,void* fn,void* parms,void* result) {
    __try {if(!failed && actionModeActive && actionModeRequested() && carpetJump((Obj)self,(Obj)fn)) return;}
    __except(EXCEPTION_EXECUTE_HANDLER) {emergencyCarpetEnd();}
    original(self,fn,parms,result);
    bool actions=!failed && (actionModeActive || actionModeRequested());
    if(busy || (!actions && !smoothing.field && !par_rate_request(ctl))) return;
    // PlayerTick's interned name can be resolved without scanning the object table.
    __try {
        Array n=read<Array>(image,0x1C4E7D8); unsigned idx=read<unsigned>((Obj)fn,0x2C);
        if(idx>=(unsigned)n.count || !n.data || !n.data[idx] || wcscmp((wchar_t*)(n.data[idx]+0x10),L"PlayerTick")) return;
        if(thread && thread!=GetCurrentThreadId()) return;
        thread=GetCurrentThreadId(); playerDelta=parms?*(float*)parms:0;
        busy=true;
        updateSmoothing();
        if(smoothingFailed) ctl->rate_engine=2;
        if(actions) safeTick((Obj)self);
        busy=false;
    } __except(EXCEPTION_EXECUTE_HANDLER) {busy=false; emergencyCarpetEnd(); failed=true; ctl->effects_status=3; logf_("par/me: event validation failed; effects disabled");}
}
unsigned fileCRC(const char* p) {
    FILE* f=fopen(p,"rb"); if(!f) return 0;
    unsigned c=~0u; unsigned char b[8192]; size_t n;
    while((n=fread(b,1,sizeof b,f))!=0) for(size_t i=0;i<n;++i) {c^=b[i]; for(int k=0;k<8;++k)c=(c>>1)^(0xEDB88320u&-(int)(c&1));}
    fclose(f); return ~c;
}
}
extern "C" void par_me_install(void) {
    char env[32];
    DWORD opt=GetEnvironmentVariableA("PXPAR_ME_EFFECTS",env,sizeof env);
    if(opt) {if(atoi(env)!=1) return;}
    else {
        char marker[MAX_PATH*2]; snprintf(marker,sizeof marker,"%spar_me_effects.txt",g_ctl->dir);
        if(GetFileAttributesA(marker)==INVALID_FILE_ATTRIBUTES) return;
    }
    char exe[MAX_PATH]; GetModuleFileNameA(0,exe,sizeof exe);
    if(fileCRC(exe)!=0xD0F6BEE3u) {logf_("par/me: executable CRC mismatch; action bridge NOT installed"); return;}
    image=(Obj)GetModuleHandleA(0); ctl=g_ctl;
    Obj target=image+0xD4AB80;
    const unsigned char signature[]={0x55,0x8B,0xEC,0x6A,0xFF,0x68,0x58,0xD6,0x9C,0x01};
    if(memcmp(target,signature,sizeof signature)) {logf_("par/me: ProcessEvent signature mismatch; NOT installed"); return;}
    Obj trampoline=(Obj)VirtualAlloc(0,32,MEM_COMMIT|MEM_RESERVE,PAGE_EXECUTE_READWRITE);
    if(!trampoline) return;
    memcpy(trampoline,target,5); trampoline[5]=0xE9; *(int*)(trampoline+6)=int(target+5-(trampoline+10));
    original=(Event)trampoline;
    DWORD old;
    if(!VirtualProtect(target,5,PAGE_EXECUTE_READWRITE,&old)) {VirtualFree(trampoline,0,MEM_RELEASE); return;}
    target[0]=0xE9; *(int*)(target+1)=int((Obj)hook-(target+5));
    DWORD ignored; VirtualProtect(target,5,old,&ignored); FlushInstructionCache(GetCurrentProcess(),target,5);
    if(GetEnvironmentVariableA("PXPAR_ME_BURSTS",env,sizeof env)) {copies=atoi(env); if(copies<1) copies=1; if(copies>12) copies=12;}
    if(GetEnvironmentVariableA("PXPAR_ME_SWEEP_STAGGER",env,sizeof env) && atoi(env)==0) {sweepStagger=false; logf_("par/me: sweep groups all in one frame (PXPAR_ME_SWEEP_STAGGER=0)");}
    if(GetEnvironmentVariableA("PXPAR_ME_BURST_TEST",env,sizeof env)) {
        int ms=atoi(env); if(ms>=250 && ms<=10000) {burstTestPeriod=(unsigned)ms; logf_("par/me: test bursts every %u ms in Pro Max (PXPAR_ME_BURST_TEST)",burstTestPeriod);}
    }
    ctl->effects_backend=PC_EFFECT_BACKEND_CPU; ctl->effects_caps=PC_EFFECT_CAP_CPU_PHYSX|PC_EFFECT_CAP_ACTIONS;
    ctl->effects_active_caps=PC_EFFECT_CAP_CPU_PHYSX; ctl->effects_mode=0;
    if(GetEnvironmentVariableA("PXPAR_ME_START_MODE",env,sizeof env)) {
        ctl->effects_mode=!strcmp(env,"enhanced") || !strcmp(env,"promax")?1:0;
        ctl->effects_promax=!strcmp(env,"promax")?1:0;
        ctl->enabled=strcmp(env,"off")?1:0;
    }
    logf_("par/me: opt-in action bridge installed; waiting for PlayerTick and loaded glass assets");
}
