// Included by par_280.c. Adapter for Mirror's Edge's bundled 2.8.0.7 core only.
// Keep native IDs, contact-cache slots and expiry. Only omit collision records
// after observed stillness on the native triangle path, with periodic support probes.
#include <float.h>
#include <math.h>
#include <stdint.h>

#define ME_ROW_BYTES 0x6C
#define ME_CONTACT_BYTES 64
#define ME_MAX_ROWS 8192
#define ME_HISTORY_ROWS 16384
#define ME_FILTER_RECORDS 192

typedef struct MeList { const unsigned char* data; unsigned count; } MeList;
typedef struct MeTriangles { const unsigned char* data; unsigned count, capacity; } MeTriangles;
typedef unsigned char (__cdecl *MeTriangleLookup)(MeTriangles*, const void*, const unsigned*, const unsigned char*);
typedef void (__fastcall *MeTriangleCollide)(void*, void* /* unused EDX */, void*, const MeTriangles*);
static MeTriangleLookup me_triangle_lookup;
static MeTriangleCollide me_triangle_collide;
static int me_sleep_enabled, me_sleep_observe_only;

typedef struct MeRest {
    const void* owner;
    unsigned id, epoch, seen, since, probe;
    unsigned __int64 geometry;
    float life, position[3], acceleration[3];
    unsigned short collision_flags;
    unsigned char asleep;
} MeRest;
typedef struct MeVisit {
    unsigned stage, packet;
    unsigned __int64 geometry;
    float old_position[3], acceleration[3], held_position[3];
    unsigned short collision_flags;
    unsigned char support, skip, slept;
} MeVisit;
typedef struct MeShape {
    float lo[3], hi[3], reach, motion, rotation;
    unsigned __int64 hash;
    int moving;
} MeShape;
typedef struct MeSleep {
    unsigned stage, epoch, now, count;
    const void* owner;
    unsigned char *rows, *output;
    const unsigned char* input;
    float dt, radius;
    unsigned shapes_count;
    MeShape shapes[6*128];
    unsigned long long observed, supported, stable, eligible, slept, probes, wakes, guarded;
    MeRest history[ME_HISTORY_ROWS];
    MeVisit visits[ME_MAX_ROWS];
} MeSleep;
static MeSleep me_sleep;
static __declspec(thread) int me_observe_support;
static int me_sleep_was_requested;

static unsigned short me_u16(const unsigned char* p) { return *(const unsigned short*)p; }
static float me_f32(const unsigned char* p) { return *(const float*)p; }
static float me_dist2(const float* a, const float* b)
{
    float x=a[0]-b[0], y=a[1]-b[1], z=a[2]-b[2];
    return x*x+y*y+z*z;
}
static int me_finite3(const float* p) { return _finite(p[0]) && _finite(p[1]) && _finite(p[2]); }
static unsigned __int64 me_hash(unsigned __int64 hash, const void* bytes, size_t count)
{
    const unsigned char* p = (const unsigned char*)bytes;
    while (count--) hash = (hash ^ *p++) * 1099511628211ui64;
    return hash;
}
static int me_sleep_requested(void)
{
    return me_sleep_enabled && g_ctl->game == PC_GAME_MIRRORS && par_ctl_mode_level(g_ctl) == 2;
}

// 0x1B8E13 calls the static-mesh triangle loop once per row. EBX is the
// verified 0x6C-byte row pointer plus 0x0C. Detect changes made by that loop
// alone, before native collision response combines it with the other tests.
static void __fastcall me_observe_triangles(void* context, unsigned char* row, unsigned char* state, const MeTriangles* triangles)
{
    MeVisit* visit = NULL;
    unsigned char before[0x94];
    if (me_observe_support && triangles->count) {
        uintptr_t offset = (uintptr_t)row - (uintptr_t)me_sleep.rows;
        if (offset < me_sleep.count*ME_ROW_BYTES && offset % ME_ROW_BYTES == 0) {
            visit = &me_sleep.visits[offset/ME_ROW_BYTES];
            if (visit->stage != me_sleep.stage) visit = NULL;
            if (visit && !visit->support) memcpy(before, state, sizeof before);
            else visit = NULL;
        }
    }
    me_triangle_collide(context, NULL, state, triangles);
    if (visit && memcmp(before, state, sizeof before)) visit->support = 1;
}
static __declspec(naked) void me_triangle_hook(void)
{
    __asm {
        cmp me_sleep_stage, 0
        jne observe
        jmp dword ptr [me_triangle_collide]
    observe:
        lea edx, [ebx-0Ch]
        jmp me_observe_triangles
    }
}

static MeRest* me_history(unsigned id)
{
    unsigned key=((unsigned)(uintptr_t)me_sleep.owner>>4)*2654435761u ^ id*2246822519u;
    return &me_sleep.history[key & (ME_HISTORY_ROWS-1)];
}
static int me_same(const MeRest* h, unsigned id, float life, unsigned __int64 geometry)
{
    return h->owner == me_sleep.owner && h->id == id && h->epoch == me_sleep.epoch &&
        h->life == life && h->geometry == geometry && me_sleep.now-h->seen < 250;
}

// The six shape lists use the same 0xC0-byte pose and local-bound layout as
// par_273_coll.c. Compute the conservative swept reach once per stage.
static int me_prepare_shapes(const Def* d)
{
    me_sleep.shapes_count=0;
    for (unsigned i=7; i<13; ++i) {
        const MeList* list=(const MeList*)d->a[i];
        if (!list || list->count>128 || (list->count && !list->data)) return 0;
        for (unsigned j=0; j<list->count; ++j) {
            const unsigned char* shape=list->data+j*0xC0;
            MeShape* bounds=&me_sleep.shapes[me_sleep.shapes_count++];
            const float* t0=(const float*)(shape+0x2C), *t1=(const float*)(shape+0x5C);
            const float* r0=(const float*)(shape+0x08), *r1=(const float*)(shape+0x38);
            const float* lower=(const float*)(shape+0x68), *upper=(const float*)(shape+0x74);
            float radius2=0, motion2=0, rotation2=0;
            if (!me_finite3(t0) || !me_finite3(t1) || !me_finite3(lower) || !me_finite3(upper)) return 0;
            for (unsigned k=0; k<3; ++k) {
                if (lower[k]>upper[k]) return 0;
                float edge=fmaxf(fabsf(lower[k]),fabsf(upper[k]));
                float delta=t0[k]-t1[k];
                radius2+=edge*edge; motion2+=delta*delta;
                bounds->lo[k]=fminf(t0[k],t1[k]); bounds->hi[k]=fmaxf(t0[k],t1[k]);
            }
            for (unsigned k=0; k<9; ++k) { float delta=r0[k]-r1[k]; rotation2+=delta*delta; }
            if (!_finite(radius2) || !_finite(motion2) || !_finite(rotation2)) return 0;
            bounds->reach=2*sqrtf(radius2); bounds->motion=sqrtf(motion2); bounds->rotation=sqrtf(rotation2);
            bounds->moving=motion2>0 || rotation2>0;
            bounds->hash=me_hash(1469598103934665603ui64+i,shape,0xC0);
        }
    }
    return 1;
}

static int me_packet_geometry(const Def* packet, unsigned __int64* hash)
{
    const unsigned char* begin=(const unsigned char*)packet->a[1], *end=(const unsigned char*)packet->a[2];
    float lo[3]={FLT_MAX,FLT_MAX,FLT_MAX}, hi[3]={-FLT_MAX,-FLT_MAX,-FLT_MAX};
    float max_move=0;
    for (const unsigned char* rec=begin; rec<end; rec+=REC) {
        unsigned first=me_u16(rec+8), last=first+me_u16(rec+6);
        if (last>me_sleep.count) return 0;
        for (unsigned index=first; index<last; ++index) {
            const unsigned char* row=me_sleep.rows+index*ME_ROW_BYTES;
            const float* pos=(const float*)(row+4), *vel=(const float*)(row+0x10);
            if (!me_finite3(pos) || !me_finite3(vel)) return 0;
            float length=0;
            for (unsigned k=0; k<3; ++k) {
                float delta=vel[k]*me_sleep.dt;
                lo[k]=fminf(lo[k],fminf(pos[k],pos[k]+delta));
                hi[k]=fmaxf(hi[k],fmaxf(pos[k],pos[k]+delta));
                length+=fabsf(delta);
            }
            max_move=fmaxf(max_move,length);
        }
    }
    for (unsigned j=0; j<me_sleep.shapes_count; ++j) {
        const MeShape* shape=&me_sleep.shapes[j];
        float gap=0;
        for (unsigned k=0; k<3; ++k) gap=fmaxf(gap,fmaxf(lo[k]-shape->hi[k],shape->lo[k]-hi[k]));
        // Match the conservative reach test in par_273_coll.c, with extra room
        // for a particle's native contact correction within the same step.
        if (shape->rotation<1 && gap*(2-shape->rotation)>shape->reach+shape->motion+max_move+12*me_sleep.radius) continue;
        if (shape->moving) return 0;
        *hash=me_hash(*hash,&shape->hash,sizeof shape->hash);
    }
    return 1;
}
static int me_sleep_prepare(Queue* q)
{
    int requested=me_sleep_requested();
    if (requested != me_sleep_was_requested) { ++me_sleep.epoch; me_sleep_was_requested=requested; }
    if (!requested || !q->n) return 0;
    const Def* d=q->d;
    const unsigned char* pool=(const unsigned char*)d->a[0];
    const unsigned char* context=(const unsigned char*)d->self+0x44;
    if (!pool || !d->a[3] || !d->a[4] || d->a[3]==d->a[4]) return 0;
    me_sleep.count=me_u16(pool+2);
    me_sleep.rows=*(unsigned char* const*)(pool+4);
    me_sleep.output=(unsigned char*)d->a[3]; me_sleep.input=(const unsigned char*)d->a[4];
    me_sleep.owner=d->self;
    me_sleep.dt=me_f32(context+0x0C); me_sleep.radius=me_f32(context+0x20);
    if (!me_sleep.rows || !me_sleep.count || me_sleep.count>ME_MAX_ROWS ||
        !(me_sleep.dt>0 && me_sleep.dt<=0.1f) || !(me_sleep.radius>0 && _finite(me_sleep.radius))) return 0;
    if (++me_sleep.stage == 0) { memset(me_sleep.visits,0,sizeof me_sleep.visits); ++me_sleep.stage; }
    me_sleep.now=GetTickCount();

    unsigned __int64 geometry=1469598103934665603ui64;
    geometry=me_hash(geometry,context,0x0C);
    geometry=me_hash(geometry,context+0x10,0x30);
    if (!me_prepare_shapes(d)) { ++me_sleep.guarded; return 0; }

    unsigned candidates=0;
    for (unsigned i=0; i<q->n; ++i) {
        const Def* packet=&q->d[i];
        if (packet->self!=d->self || packet->a[0]!=d->a[0] || packet->a[3]!=d->a[3] || packet->a[4]!=d->a[4] ||
            memcmp(packet->a+7,d->a+7,6*sizeof(void*))) return 0;
        const unsigned char* begin=(const unsigned char*)packet->a[1];
        const unsigned char* end=(const unsigned char*)packet->a[2];
        unsigned __int64 packet_geometry=geometry;
        int has_triangles=0;
        for (const unsigned char* rec=begin; rec<end; rec+=REC) {
            packet_geometry=me_hash(packet_geometry,rec,6);
            if (!packet->a[5]) continue;
            MeTriangles triangles={0};
            me_triangle_lookup(&triangles,packet->a[5],packet->local,rec);
            if (!triangles.count) continue;
            if (!triangles.data || triangles.count>2048 || triangles.count>triangles.capacity) return 0;
            has_triangles=1;
            packet_geometry=me_hash(packet_geometry,&triangles.count,sizeof triangles.count);
            packet_geometry=me_hash(packet_geometry,triangles.data,triangles.count*36u);
        }
        if (!has_triangles) continue;
        if (!me_packet_geometry(packet,&packet_geometry)) { ++me_sleep.guarded; continue; }
        for (const unsigned char* rec=begin; rec<end; rec+=REC) {
            unsigned index=me_u16(rec+8), last=index+me_u16(rec+6);
            if (last>me_sleep.count) return 0;
            for (; index<last; ++index) {
                MeVisit* visit=&me_sleep.visits[index];
                if (visit->stage==me_sleep.stage) {
                    if (visit->packet!=i) return 0; // different workers could own it
                    continue;
                }
                const unsigned char* row=me_sleep.rows+index*ME_ROW_BYTES;
                const float* position=(const float*)(row+4);
                const float* velocity=(const float*)(row+0x10);
                const float* previous=(const float*)(row+0x3C);
                float life=me_f32(row+0x64);
                if (!(life>0 && _finite(life)) || (me_u16(row+0x58)&0x10) ||
                    !me_finite3(position) || !me_finite3(velocity) || !me_finite3(previous)) continue;
                visit->stage=me_sleep.stage; visit->packet=i; visit->geometry=packet_geometry;
                ++candidates;
                visit->support=visit->skip=visit->slept=0;
                memcpy(visit->old_position,position,12);
                for (unsigned j=0; j<3; ++j) visit->acceleration[j]=(velocity[j]-previous[j])/me_sleep.dt;
                MeRest* h=me_history(me_u16(row));
                if (!me_same(h,me_u16(row),life,packet_geometry) || !h->asleep) continue;
                const float zero[3]={0};
                float motion=me_sleep.radius*0.10f;
                float impulse=me_sleep.radius*0.10f/me_sleep.dt;
                float acceleration=impulse/me_sleep.dt;
                if (me_dist2(position,h->position)>motion*motion || me_dist2(previous,zero)>impulse*impulse ||
                    me_dist2(visit->acceleration,h->acceleration)>acceleration*acceleration || me_u16(row+0x5A)>=me_sleep.count) {
                    ++me_sleep.wakes;
                    visit->skip=2;
                } else if ((LONG)(me_sleep.now-h->probe)>=0) {
                    ++me_sleep.probes;
                } else if (!me_sleep_observe_only) {
                    visit->skip=1;
                    memcpy(visit->held_position,h->position,12);
                    visit->collision_flags=h->collision_flags;
                }
            }
        }
    }
    return candidates!=0;
}

static int me_can_skip(unsigned index)
{
    return index<me_sleep.count && me_sleep.visits[index].stage==me_sleep.stage && me_sleep.visits[index].skip==1;
}
static void me_sleep_run(Def* d)
{
    const unsigned char* begin=(const unsigned char*)d->a[1];
    const unsigned char* end=(const unsigned char*)d->a[2];
    unsigned char records[ME_FILTER_RECORDS*REC], *out=records;
    int skipped=0, overflow=0;
    for (const unsigned char* rec=begin; rec<end && !overflow; rec+=REC) {
        unsigned first=me_u16(rec+8), limit=first+me_u16(rec+6);
        while (first<limit) {
            if (me_can_skip(first)) { skipped=1; ++first; continue; }
            unsigned start=first++;
            while (first<limit && !me_can_skip(first)) ++first;
            if (out==records+sizeof records) { overflow=1; break; }
            memcpy(out,rec,REC);
            *(unsigned short*)(out+6)=(unsigned short)(first-start);
            *(unsigned short*)(out+8)=(unsigned short)start;
            out+=REC;
        }
    }
    me_observe_support=1;
    if (!skipped || overflow) run_packet(d,begin,end);
    else {
        if (out!=records) run_packet(d,records,out);
        for (const unsigned char* rec=begin; rec<end; rec+=REC) {
            unsigned first=me_u16(rec+8), limit=first+me_u16(rec+6);
            for (; first<limit; ++first) if (me_can_skip(first)) me_sleep.visits[first].slept=1;
        }
    }
    me_observe_support=0;
}

static void me_sleep_finish(void)
{
    const float zero[3]={0};
    float distance=me_sleep.radius*0.08f, speed=distance/me_sleep.dt;
    for (unsigned i=0; i<me_sleep.count; ++i) {
        MeVisit* visit=&me_sleep.visits[i];
        if (visit->stage!=me_sleep.stage) continue;
        unsigned char* row=me_sleep.rows+i*ME_ROW_BYTES;
        unsigned id=me_u16(row);
        float life=me_f32(row+0x64);
        float* position=(float*)(row+4);
        float* velocity=(float*)(row+0x10);
        MeRest* h=me_history(id);
        int same=me_same(h,id,life,visit->geometry);
        ++me_sleep.observed;
        if (visit->slept) {
            // The native routine writes two 32-byte contact halves to the new
            // slot and changes +0x5A to point at it. Carry forward the native
            // static contact and reproduce that bookkeeping for sleeping rows.
            unsigned old_slot=me_u16(row+0x5A);
            memcpy(me_sleep.output+i*ME_CONTACT_BYTES,me_sleep.input+old_slot*ME_CONTACT_BYTES,ME_CONTACT_BYTES);
            *(unsigned short*)(row+0x5A)=(unsigned short)i;
            *(unsigned short*)(row+0x48)=visit->collision_flags;
            memcpy(position,visit->held_position,12);
            memset(velocity,0,12);
            memset(row+0x4C,0,12); // dynamic feedback is never replayed
            if (same) h->seen=me_sleep.now;
            ++me_sleep.slept;
            continue;
        }
        int still=visit->support && !(me_u16(row+0x48)&1) &&
            me_dist2((const float*)(row+0x4C),zero)==0 && me_dist2(position,visit->old_position)<=distance*distance &&
            me_dist2(velocity,zero)<=speed*speed;
        if (visit->support) ++me_sleep.supported;
        if (still) ++me_sleep.stable;
        unsigned since=still && same && visit->skip!=2 && h->since ? h->since : still ? me_sleep.now : 0;
        if (same && h->asleep && !still) ++me_sleep.wakes;
        h->owner=me_sleep.owner; h->id=id; h->life=life; h->geometry=visit->geometry;
        h->epoch=me_sleep.epoch; h->seen=me_sleep.now; h->since=since;
        h->asleep=since && me_sleep.now-since>=250;
        h->probe=me_sleep.now+500+(id%401u);
        h->collision_flags=me_u16(row+0x48);
        memcpy(h->position,position,12);
        memcpy(h->acceleration,visit->acceleration,12);
        if (h->asleep) ++me_sleep.eligible;
    }
}

static void me_sleep_report(void)
{
    if (me_sleep_enabled) logf_("par/me/sleep: particle visits %llu, mesh contacts %llu, still %llu, ready %llu, slept %llu, support probes %llu, woke %llu, guarded packets/stages %llu",
        me_sleep.observed,me_sleep.supported,me_sleep.stable,me_sleep.eligible,me_sleep.slept,me_sleep.probes,me_sleep.wakes,me_sleep.guarded);
}

// par_273_coll.c's triangle skip, installed after this hook: its loop (same arguments as 0x1B9970) takes the native loop's place behind the hook.
int par_280_me_triangles_via(void* loop)
{
    if (!me_sleep_enabled) return 0;
    me_triangle_collide = (MeTriangleCollide)loop;
    return 1;
}
static int site_is(unsigned char* base, unsigned site, unsigned target);
static void retarget(unsigned char* base, unsigned site, void* to);
static void me_sleep_install(unsigned char* base)
{
    char exe[MAX_PATH], opt[8];
    if (!GetModuleFileNameA(NULL,exe,sizeof exe)) return;
    const char* name=strrchr(exe,'\\');
    if (!name || _stricmp(name+1,"MirrorsEdge.exe")) return;
    DWORD option=GetEnvironmentVariableA("PXPAR_ME_SHARD_SLEEP",opt,sizeof opt);
    if (option!=1 || (opt[0]!='1' && opt[0]!='2')) return;
    me_sleep_observe_only=opt[0]=='2';
    static const unsigned char row_pointer[]={0x8B,0x9C,0x24,0x68,0x01,0,0};
    static const unsigned char row_offset[]={0x83,0xC3,0x0C};
    // The collision observer uses EBX. Check its native setup and both calls.
    if (memcmp(base+0x1B885A,row_pointer,sizeof row_pointer) || memcmp(base+0x1B8869,row_offset,sizeof row_offset) ||
        !site_is(base,0x1B71CA,0x1B9040) ||
        !site_is(base,0x1B8E13,0x1B9970)) return;
    me_triangle_collide=(MeTriangleCollide)(base+0x1B9970);
    me_triangle_lookup=(MeTriangleLookup)(base+0x1B9040);
    retarget(base,0x1B8E13,(void*)me_triangle_hook);
    me_sleep_enabled=1;
    logf_("par/me/sleep: %s for settled static-mesh particles (Mode 3)",me_sleep_observe_only?"diagnostics only":"collision sleep installed");
}
