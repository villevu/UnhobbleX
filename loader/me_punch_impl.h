// Included in the ME namespace after the checked engine-call helpers.
#include "me_punch_policy.h"
MePunchPattern punchPattern;
bool punchPrepared=false;
void punchPrepare() {
    if(punchPrepared) return;
    punchPrepared=true;
    logf_("par/me: original fist glass; repeating ten normal punches then one five-burst 120-degree front sweep");
}
Obj emitOne(Obj pool,Obj effect,Vec pos,Rot rot) {
    if(!live(effect) || !live(spawnFunction)) return 0;
    __declspec(align(16)) unsigned char parms[512]={};
    *(Obj*)(parms+templateParam)=effect; *(Vec*)(parms+locationParam)=pos; *(Rot*)(parms+rotationParam)=rot;
    original(pool,spawnFunction,parms,0);
    Obj component=*(Obj*)(parms+returnParam);
    if(live(component) && isA(component,"ParticleSystemComponent")) {
        ++spawned; return component;
    }
    ++errors; return 0;
}
void emit(Obj pool,Obj effect,int count,Vec pos,Rot rot,unsigned& components) {
    for(int i=0;i<count;++i) {
        Vec at=pos; at.x+=float((i%3)-1)*35; at.y+=float((i/3)-1)*35;
        if(emitOne(pool,effect,at,rot)) ++components;
    }
}
// The sweep's five groups go out one per frame (left to right), not all in one frame: 60 glass emitters spawned in a single
// PlayerTick made one 27-42 ms frame every sweep. PXPAR_ME_SWEEP_STAGGER=0 (test only) spawns them together as before.
bool sweepStagger=true;
int sweepNext=5; Vec sweepPos; Rot sweepView; double sweepMs;
double msSince(LARGE_INTEGER t0) {
    LARGE_INTEGER t1,f; QueryPerformanceCounter(&t1); QueryPerformanceFrequency(&f);
    return double(t1.QuadPart-t0.QuadPart)*1000.0/double(f.QuadPart);
}
// One of the sweep's five bursts across the front: left, middle-left, straight, middle-right, right.
void sweepGroup(Obj pool,int group,Vec pos,Rot view) {
    double yaw=(view.yaw&65535)*(6.283185307179586/65536.0);
    Vec right={(float)-sin(yaw),(float)cos(yaw),0};
    float side=MePunchPattern::sweepSide(group);
    Vec groupPos=pos; groupPos.x+=right.x*side; groupPos.y+=right.y*side;
    Rot groupRot=view; groupRot.yaw+=int(MePunchPattern::sweepYawDegrees(group)*(65536.0/360.0));
    for(int shard=0;shard<copies;++shard) {
        Vec at=groupPos; at.x+=float((shard%3)-1)*35; at.y+=float((shard/3)-1)*35;
        if(emitOne(pool,meGlassForBurst(),at,groupRot)) ++glassComponents;
    }
}
void sweepReset() {sweepNext=5;}
// Called every PlayerTick: the next pending sweep group, if any.
void sweepTick(Obj pool,bool active) {
    if(sweepNext>=5) return;
    if(!active) {sweepNext=5; return;}
    LARGE_INTEGER t0; QueryPerformanceCounter(&t0);
    sweepGroup(pool,sweepNext++,sweepPos,sweepView);
    sweepMs+=msSince(t0);
    if(sweepNext==5) logf_("par/me: sweep spread over five frames; its glass spawns took %.2f ms in all; glass-components=%u",sweepMs,glassComponents);
}
void punchGlass(Obj pool,Vec pos,Rot view) {
    punchPrepare();
    int repeats=punchPattern.repetitions(),total=copies*repeats;
    if(repeats==5) {
        // A sweep still pending from the punch before finishes now, so none is lost.
        while(sweepNext<5) sweepGroup(pool,sweepNext++,sweepPos,sweepView);
        if(sweepStagger) {sweepPos=pos; sweepView=view; sweepMs=0; sweepNext=1; sweepGroup(pool,0,pos,view);}
        else for(int group=0;group<5;++group) sweepGroup(pool,group,pos,view);
    } else {
        for(int shard=0;shard<total;++shard) {
            Vec at=pos; at.x+=float((shard%3)-1)*35; at.y+=float((shard/3)-1)*35;
            if(emitOne(pool,meGlassForBurst(),at,view)) ++glassComponents;
        }
    }
    logf_("par/me: scheduled punch glass=%d baseline=%d repeats=%d big-fan=%d%s normal-count=%u original-template=%s",total,copies,repeats,repeats==5,
        repeats==5&&sweepStagger?" (one group per frame)":"",punchPattern.normalCount,path(meGlassForBurst()).c_str());
}
void burst(Obj pool,Vec pos,Rot rot,const char* action,bool punch) {
    LARGE_INTEGER t0; QueryPerformanceCounter(&t0);
    if(punch) {
        punchGlass(pool,pos,rot);
        emit(pool,concrete,copies>1?copies/2:1,pos,rot,concreteComponents);
        emit(pool,sparks,2,pos,rot,sparkComponents);
    } else emit(pool,meGlassForBurst(),copies,pos,rot,glassComponents);
    double ms=msSince(t0);
    logf_("par/me: %s burst; spawn %.2f ms; jumps=%u doors=%u emitter-components=%u errors=%u punches=%u glass-components=%u concrete-components=%u spark-components=%u position %.1f %.1f %.1f",action,ms,jumps,doors,spawned,errors,punches,glassComponents,concreteComponents,sparkComponents,pos.x,pos.y,pos.z);
}
