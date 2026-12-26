// mafia2de.c - UnhobbleX for Mafia II: Definitive Edition (64-bit).  Built as version.dll by build_mafia2de.bat.
//
// The Definitive Edition does not use the PhysX DLLs in its folder: PhysX 2.8.3 is compiled into the game's exe, so there is no loader to replace.
// The exe imports version.dll, so this DLL sits next to it, passes the version API on to Windows and patches the PhysX code in memory.
// The algorithms are those of par.c / par_cloth.c.  RVAs inside the exe (reverse engineered, x64):
//   178A910  fluid collision stage: for every packet of one fluid -> 178B460(packet), which works through its particles in chunks
//            (count % 300 first, then 300 each).  All it writes is the particles of that packet and the collision context inside `self`.
//   1489B80  ClothSystem::simulate: five phases over all cloths (prepare, pre-step, contacts, solver iterations, finish).
// Fluid: every chunk is one task; helpers use a private copy of `self`.  Cloth: pre-step, contacts and solver run per cloth in parallel.  prepare and
// finish stay on the scene thread: they talk to the scene's broadphase, which is not thread-safe (see the recorder notes in par_cloth.c).
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <intrin.h>
#include "par_ctl.h"

typedef unsigned char u8;
#define MAX_LANES 32

static char g_dir[MAX_PATH];
static u8* g_exe;

void logf_(const char* fmt, ...)
{
    char path[MAX_PATH + 32], line[1024]; SYSTEMTIME st; va_list ap;
    snprintf(path, sizeof(path), "%sphysx_loader.log", g_dir);
    va_start(ap, fmt); vsnprintf(line, sizeof(line), fmt, ap); va_end(ap);
    FILE* f = fopen(path, "a"); if (!f) return;
    GetLocalTime(&st); fprintf(f, "%02d:%02d:%02d.%03d [t%lu] %s\n", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, GetCurrentThreadId(), line);
    fclose(f);
}
void par_fps_start(void) {}                                      // par_ctl.c calls it; the frame hook and overlay (par_fps.c) are 32-bit only

// ------------------------------------------------------------------------------------------------ version.dll
#define VERSION_API(X) X(GetFileVersionInfoA) X(GetFileVersionInfoByHandle) X(GetFileVersionInfoExA) X(GetFileVersionInfoExW) X(GetFileVersionInfoSizeA) \
    X(GetFileVersionInfoSizeExA) X(GetFileVersionInfoSizeExW) X(GetFileVersionInfoSizeW) X(GetFileVersionInfoW) X(VerFindFileA) X(VerFindFileW) \
    X(VerInstallFileA) X(VerInstallFileW) X(VerLanguageNameA) X(VerLanguageNameW) X(VerQueryValueA) X(VerQueryValueW)
typedef UINT_PTR (*api_fn)(UINT_PTR, UINT_PTR, UINT_PTR, UINT_PTR, UINT_PTR, UINT_PTR, UINT_PTR, UINT_PTR);
static api_fn system_api(const char* name)
{
    char p[MAX_PATH + 16]; UINT n = GetSystemDirectoryA(p, MAX_PATH); strcpy(p + n, "\\version.dll");
    HMODULE m = LoadLibraryA(p);
    return m ? (api_fn)GetProcAddress(m, name) : NULL;
}
// eight integer arguments cover every function of the API (VerFindFile and VerInstallFile take 8)
#define FORWARD(name) \
    __pragma(comment(linker, "/export:" #name "=fwd_" #name)) \
    UINT_PTR fwd_##name(UINT_PTR a, UINT_PTR b, UINT_PTR c, UINT_PTR d, UINT_PTR e, UINT_PTR f, UINT_PTR g, UINT_PTR h) \
    { static api_fn fn; if (!fn) fn = system_api(#name); return fn ? fn(a, b, c, d, e, f, g, h) : 0; }
VERSION_API(FORWARD)

// ------------------------------------------------------------------------------------------------ worker pool: one job at a time
typedef void (*task_fn)(void* job, unsigned index, int lane);
static struct {
    volatile LONG owner, open, inside, next;                     // owner: a physics thread has the pool; open: helpers may join; inside: helpers in the job
    HANDLE wake; int helpers;
    task_fn fn; void* job; LONG count; unsigned csr;
    LONGLONG busy[MAX_LANES];
} g_pool;

static LONGLONG now(void) { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }
static double to_us(LONGLONG t) { static double k; if (k == 0) { LARGE_INTEGER f; QueryPerformanceFrequency(&f); k = 1e6 / (double)f.QuadPart; } return (double)t * k; }

static void run_lane(int lane)
{
    LONGLONG t = now(); LONG i;
    while ((i = InterlockedIncrement(&g_pool.next) - 1) < g_pool.count) g_pool.fn(g_pool.job, (unsigned)i, lane);
    g_pool.busy[lane] = now() - t;
}
static DWORD WINAPI helper_main(LPVOID lane)
{
    for (;;) {
        WaitForSingleObject(g_pool.wake, INFINITE);
        InterlockedIncrement(&g_pool.inside);
        if (g_pool.open) { _mm_setcsr(g_pool.csr); run_lane((int)(INT_PTR)lane); }     // the job cannot end while `inside` counts this thread
        InterlockedDecrement(&g_pool.inside);
    }
}
static int pool_claim(void) { return InterlockedCompareExchange(&g_pool.owner, 1, 0) == 0; }
static void pool_release(void) { InterlockedExchange(&g_pool.owner, 0); }

// Runs fn(job, 0..count-1) on the caller and up to threads-1 helpers.  Returns the summed busy time of all threads in us.
static double pool_run(task_fn fn, void* job, unsigned count, int threads)
{
    int want = min(min(threads, MAX_LANES), (int)count) - 1;
    if (!g_pool.wake) g_pool.wake = CreateSemaphoreA(NULL, 0, 0x7FFFFFFF, NULL);
    while (g_pool.helpers < want) {
        HANDLE h = CreateThread(NULL, 4 << 20, helper_main, (LPVOID)(INT_PTR)(g_pool.helpers + 1), STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
        if (!h) break;                                           // no thread: go on with the helpers there are
        CloseHandle(h); ++g_pool.helpers;
    }
    memset(g_pool.busy, 0, sizeof(g_pool.busy));
    g_pool.fn = fn; g_pool.job = job; g_pool.count = (LONG)count; g_pool.next = 0; g_pool.csr = _mm_getcsr();
    InterlockedExchange(&g_pool.open, 1);
    want = min(want, g_pool.helpers);
    if (want > 0) ReleaseSemaphore(g_pool.wake, want, NULL);
    run_lane(0);
    InterlockedExchange(&g_pool.open, 0);
    for (unsigned spin = 0; g_pool.inside; ++spin) if (spin < 4000) YieldProcessor(); else SwitchToThread();
    while (WaitForSingleObject(g_pool.wake, 0) == WAIT_OBJECT_0) {}                    // wake-ups nobody took in time
    LONGLONG sum = 0; for (int i = 0; i < MAX_LANES; ++i) sum += g_pool.busy[i];
    return to_us(sum);
}

static void learn(volatile float* cost, double us, double units) { if (units > 0) { float v = (float)(us / units); *cost = *cost == 0 ? v : *cost * 0.95f + v * 0.05f; } }

// ------------------------------------------------------------------------------------------------ fluid collision
typedef void (*fluid_fn)(u8* self, u8* particles, u8* contacts, u8* previous, void* a5, void* a6, u8** packets, unsigned count, float dt);
static fluid_fn fluid_original; static void* (*fluid_ctor)(void* self);
#define SELF_BYTES 0x230                                         // 0..0x58 parameters, then the collision context and the shape transforms (scratch)
#define SELF_PARAMS 0x58
#define PK_LIST 0x50                                             // packet: list of shape nodes { prev, next, shape }, ended by the list head itself
#define CHUNK 300
typedef unsigned short (*count_fn)(void* packet);
typedef struct Node { struct Node *prev, *next; void* shape; } Node;
// Stands in for a packet: the core only asks a packet for its first particle and its count (virtual) and walks its shape list.
typedef struct Piece { void* const* vt; unsigned short first, count; u8 pad[PK_LIST - 12]; Node list; } Piece;
C_ASSERT(offsetof(Piece, list) == PK_LIST);
static unsigned short piece_first(void* p) { return ((Piece*)p)->first; }
static unsigned short piece_count(void* p) { return ((Piece*)p)->count; }
static void* const g_piece_vt[5] = { NULL, NULL, NULL, (void*)piece_first, (void*)piece_count };
static unsigned short packet_first(u8* p) { return ((count_fn)(*(void***)p)[3])(p); }
static unsigned short packet_count(u8* p) { return ((count_fn)(*(void***)p)[4])(p); }

typedef struct FluidJob { u8 *self, *particles, *contacts, *previous; void *a5, *a6; float dt; u8** tasks; } FluidJob;
static __declspec(align(64)) u8 g_shadow[MAX_LANES][(SELF_BYTES + 63) & ~63]; static u8 g_shadow_ready[MAX_LANES];

static void fluid_task(void* job, unsigned i, int lane)
{
    FluidJob* j = (FluidJob*)job; u8* self = j->self;
    if (lane) {
        self = g_shadow[lane];
        if (!g_shadow_ready[lane]) { fluid_ctor(self); g_shadow_ready[lane] = 1; }
        memcpy(self, j->self, SELF_PARAMS);
    }
    fluid_original(self, j->particles, j->contacts, j->previous, j->a5, j->a6, &j->tasks[i], 1, j->dt);
}

// One task per chunk the core itself would form, so each particle is computed exactly as in the serial code.  Returns 0 when out of memory.
static unsigned split(u8** packets, unsigned count, u8*** tasks)
{
    static u8 **list, *arena; static size_t list_cap, arena_cap;                       // used by the pool's owner only
    size_t n = 0, bytes = 0; Node* s;
    for (unsigned i = 0; i < count; ++i) {
        unsigned c = packet_count(packets[i]), pieces = (c + CHUNK - 1) / CHUNK, shapes = 0; Node* head = (Node*)(packets[i] + PK_LIST);
        n += pieces;
        if (pieces > 1) { for (s = head->next; s != head; s = s->next) ++shapes; bytes += pieces * (sizeof(Piece) + shapes * sizeof(Node)); }
    }
    if (n > list_cap) { free(list); list = (u8**)malloc((list_cap = n * 2) * sizeof(*list)); }
    if (bytes > arena_cap) { free(arena); arena = (u8*)malloc(arena_cap = bytes * 2); }
    if ((n && !list) || (bytes && !arena)) { list_cap = list ? list_cap : 0; arena_cap = arena ? arena_cap : 0; return 0; }
    u8* a = arena; n = 0;
    for (unsigned i = 0; i < count; ++i) {
        unsigned c = packet_count(packets[i]), first; Node* head = (Node*)(packets[i] + PK_LIST);
        if (c <= CHUNK) { if (c) list[n++] = packets[i]; continue; }
        first = packet_first(packets[i]);
        for (unsigned len = c % CHUNK ? c % CHUNK : CHUNK; c; first += len, c -= len, len = CHUNK) {
            Piece* p = (Piece*)a; Node *last = &p->list, *k = (Node*)(p + 1);
            p->vt = g_piece_vt; p->first = (unsigned short)first; p->count = (unsigned short)len;
            for (s = head->next; s != head; s = s->next, ++k) { k->shape = s->shape; k->prev = last; last->next = k; last = k; }
            last->next = &p->list; p->list.prev = last;
            list[n++] = (u8*)p; a = (u8*)k;
        }
    }
    *tasks = list;
    return (unsigned)n;
}

// par_verify.txt (diagnostic, slow): run every parallel step again with the game's own serial code from the same input and compare all results.
static int g_verify; static volatile LONG g_verified, g_differ;
static size_t copy_out(u8* buf, u8** packets, unsigned count, u8* particles, u8* contacts, int restore)
{
    size_t at = 0;
    for (unsigned i = 0; i < count; ++i) for (int k = 0; k < 2; ++k) {
        u8* p = (k ? contacts : particles) + (size_t)packet_first(packets[i]) * 64; size_t n = (size_t)packet_count(packets[i]) * 64;
        if (restore) memcpy(p, buf + at, n); else if (buf) memcpy(buf + at, p, n);
        at += n;
    }
    return at;
}

static void fluid_hook(u8* self, u8* particles, u8* contacts, u8* previous, void* a5, void* a6, u8** packets, unsigned count, float dt)
{
    static volatile float cost;                                  // learned us per particle
    ParCtl* c = g_ctl; unsigned n = 0; u8** tasks; LONGLONG t = now();
    InterlockedIncrement((volatile LONG*)&c->heartbeat);
    int on = c->enabled && c->threads > 1;
    if (on) for (unsigned i = 0; i < count; ++i) n += packet_count(packets[i]);
    if (on && (g_verify || n * cost >= c->min_us) && cost > 0 && pool_claim()) {
        unsigned nt = split(packets, count, &tasks);
        if (nt > 1) {
            u8* records = *(u8**)(particles + 8); size_t bytes = 0; u8 *before = NULL, *after = NULL;
            if (g_verify) {
                bytes = copy_out(NULL, packets, count, records, contacts, 0); before = (u8*)malloc(bytes); after = (u8*)malloc(bytes);
                if (before && after) copy_out(before, packets, count, records, contacts, 0);
            }
            FluidJob j = { self, particles, contacts, previous, a5, a6, dt, tasks };
            t = now();
            double work = pool_run(fluid_task, &j, nt, c->threads), wall = to_us(now() - t);
            if (before && after) {
                copy_out(after, packets, count, records, contacts, 0);
                copy_out(before, packets, count, records, contacts, 1);
                fluid_original(self, particles, contacts, previous, a5, a6, packets, count, dt);
                copy_out(before, packets, count, records, contacts, 0);
                LONG v = InterlockedIncrement(&g_verified), d = memcmp(before, after, bytes) ? InterlockedIncrement(&g_differ) : g_differ;
                if (v == 1 || v % 500 == 0) logf_("mafia2de/verify: %ld parallel fluid steps compared with the serial code, %ld differ", v, d);
            }
            free(before); free(after);
            learn(&cost, work, n);
            par_ctl_last_parallel(count, n, nt, min(nt, (unsigned)c->threads) - 1, wall / 1000, work / 1000, 0, n * cost / 1000, c->threads);
            par_ctl_push(PC_FLAG_PAR, wall / 1000);
            pool_release();
            return;
        }
        pool_release();
    }
    fluid_original(self, particles, contacts, previous, a5, a6, packets, count, dt);
    double us = to_us(now() - t);
    if (n) learn(&cost, us, n);
    par_ctl_push(on ? PC_FLAG_SMALL : PC_FLAG_OFF, us / 1000);
}

// ------------------------------------------------------------------------------------------------ cloth
typedef void (*sys_fn)(u8* sys, float dt);
typedef void (*cloth_fn)(void* cloth);
typedef void (*cloth_dt_fn)(void* cloth, float dt);
static sys_fn cloth_original; static cloth_fn cloth_prepare, cloth_state; static cloth_dt_fn cloth_pre, cloth_solve, cloth_finish;
typedef unsigned (*get_fn)(void* cloth);
#define VCALL(c, off) (((get_fn)(*(void***)(c))[(off) / 8])(c))
static int cloth_skipped(u8* c) { return VCALL(c, 0x2F8) & 2; }                         // flags & 2: the game switched this cloth off
static int cloth_idle(u8* c) { return (VCALL(c, 0x2B0) & 0xFF) || cloth_skipped(c); }     // asleep or off
#define ITERATIONS(c) VCALL(c, 0x150)
static unsigned cloth_particles(u8* c) { return (unsigned)((*(u8**)(c + 0x21740) - *(u8**)(c + 0x21738)) >> 7); }

typedef struct ClothTask { u8* cloth; unsigned units; } ClothTask;
typedef struct ClothJob { ClothTask* tasks; float dt; } ClothJob;
static void cloth_task(void* job, unsigned i, int lane)
{
    ClothJob* j = (ClothJob*)job; u8* c = j->tasks[i].cloth; (void)lane;
    cloth_pre(c, j->dt);                                         // only cloths that are awake became tasks
    if (!cloth_idle(c)) cloth_state(c);
    if (!cloth_idle(c)) for (unsigned n = ITERATIONS(c); n; --n) cloth_solve(c, j->dt);    // the core's min(own, largest of all) is always the cloth's own
}
static int by_cost(const void* a, const void* b) { unsigned x = ((const ClothTask*)a)->units, y = ((const ClothTask*)b)->units; return x < y ? 1 : x > y ? -1 : 0; }

static void cloth_hook(u8* sys, float dt)
{
    static ClothTask tasks[1024]; static volatile float cost;    // tasks: the pool's owner only; cost: learned us per particle and iteration
    ParCtl* c = g_ctl; u8 **first = *(u8***)(sys + 0x38), **last = *(u8***)(sys + 0x40);
    size_t n = (size_t)(last - first); unsigned units = 0, awake = 0, particles = 0; LONGLONG t = now();
    InterlockedIncrement((volatile LONG*)&c->heartbeat);
    int on = c->enabled && c->threads > 1;
    if (on && n > 1 && n <= 1024) for (size_t i = 0; i < n; ++i) if (!cloth_idle(first[i])) { ++awake; units += cloth_particles(first[i]) * ITERATIONS(first[i]); }
    if (awake > 1 && cost > 0 && units * cost >= c->min_us && pool_claim()) {
        size_t i; awake = 0;
        for (i = 0; i < n; ++i) if (!cloth_skipped(first[i])) cloth_prepare(first[i]);
        for (i = 0; i < n; ++i) if (!cloth_idle(first[i])) {
            unsigned p = cloth_particles(first[i]);
            tasks[awake].cloth = first[i]; tasks[awake++].units = p * ITERATIONS(first[i]); particles += p;
        }
        qsort(tasks, awake, sizeof(*tasks), by_cost);            // the largest first: they decide how long the step takes
        ClothJob j = { tasks, dt }; LONGLONG t1 = now();
        double work = pool_run(cloth_task, &j, awake, c->threads), par = to_us(now() - t1);
        for (i = 0; i < n; ++i) if (!cloth_skipped(first[i])) cloth_finish(first[i], dt);
        double wall = to_us(now() - t);
        learn(&cost, work, units);
        par_ctl_last_parallel(awake, particles, awake, min(awake, (unsigned)c->threads) - 1, wall / 1000, (wall - par + work) / 1000, 0, units * cost / 1000, c->threads);
        c->last_kind = 1;
        par_ctl_push(PC_FLAG_PAR, wall / 1000);
        pool_release();
        return;
    }
    cloth_original(sys, dt);
    double us = to_us(now() - t);
    if (units) learn(&cost, us, units);
    if (n) par_ctl_push(on ? PC_FLAG_SMALL : PC_FLAG_OFF, us / 1000);
}

// ------------------------------------------------------------------------------------------------ install
typedef struct Sig { unsigned rva; u8 code[16]; } Sig;
enum { FLUID, FLUID_PACKET, FLUID_CTOR, CLOTH_SYSTEM, CLOTH_PREPARE, CLOTH_PRE, CLOTH_STATE, CLOTH_SOLVE, CLOTH_FINISH, NSIG };
static const Sig g_sig[NSIG] = {
    { 0x178A910, { 0x48, 0x8B, 0xC4, 0x4C, 0x89, 0x48, 0x20, 0x4C, 0x89, 0x40, 0x18, 0x48, 0x89, 0x50, 0x10, 0x48 } }, // fluid collision stage
    { 0x178B460, { 0x40, 0x55, 0x53, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x8D, 0xAC } }, // fluid packet
    { 0x1788EF0, { 0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48 } }, // fluid stage constructor
    { 0x1489B80, { 0x48, 0x89, 0x5C, 0x24, 0x10, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57 } }, // ClothSystem::simulate
    { 0x1517D10, { 0x40, 0x53, 0x57, 0x41, 0x57, 0x48, 0x81, 0xEC, 0x90, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x81, 0x30 } }, // prepare
    { 0x1501520, { 0x48, 0x8B, 0xC4, 0x53, 0x48, 0x81, 0xEC, 0xC0, 0x00, 0x00, 0x00, 0x0F, 0x29, 0x70, 0xE8, 0x48 } }, // pre-step
    { 0x15034A0, { 0x48, 0x83, 0xEC, 0x38, 0x48, 0x83, 0xB9, 0x38, 0x31, 0x04, 0x00, 0x00, 0x75, 0x24, 0xF6, 0x81 } }, // contacts
    { 0x1512300, { 0x40, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x83, 0xB9, 0x38, 0x31, 0x04, 0x00, 0x00, 0x48, 0x8B } }, // solver iteration
    { 0x15073B0, { 0x4C, 0x8B, 0xDC, 0x55, 0x53, 0x49, 0x8D, 0x6B, 0xA1, 0x48, 0x81, 0xEC, 0xD8, 0x00, 0x00, 0x00 } }, // finish
};

// Replaces the start of a function (whole, position-independent instructions, at least 14 bytes) and returns a way to call the original.
static void* detour(unsigned rva, unsigned steal, void* to)
{
    static const u8 jmp[6] = { 0xFF, 0x25 };                     // jmp [rip+0]
    u8 *at = g_exe + rva, *back = at + steal, *tramp = (u8*)VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE); DWORD old;
    if (!tramp) return NULL;
    memcpy(tramp, at, steal); memcpy(tramp + steal, jmp, 6); memcpy(tramp + steal + 6, &back, 8);
    if (!VirtualProtect(at, steal, PAGE_EXECUTE_READWRITE, &old)) return NULL;
    memcpy(at, jmp, 6); memcpy(at + 6, &to, 8);
    VirtualProtect(at, steal, old, &old); FlushInstructionCache(GetCurrentProcess(), at, steal);
    return tramp;
}

static int file_exists(const char* name) { char p[MAX_PATH + 64]; snprintf(p, sizeof(p), "%s%s", g_dir, name); return GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES; }

static void install(void)
{
    char p[MAX_PATH + 64]; int threads = 0; SYSTEM_INFO si;
    snprintf(p, sizeof(p), "%sphysx_loader.log", g_dir); DeleteFileA(p);
    logf_("physx_loader attach, pid %lu: UnhobbleX for Mafia II: Definitive Edition (64-bit)", GetCurrentProcessId());
    g_exe = (u8*)GetModuleHandleA(NULL);
    IMAGE_NT_HEADERS* nt = (IMAGE_NT_HEADERS*)(g_exe + ((IMAGE_DOS_HEADER*)g_exe)->e_lfanew);
    int known = nt->FileHeader.TimeDateStamp == 0x5EE8BA60 && nt->OptionalHeader.SizeOfImage == 0x3898000;
    for (int i = 0; known && i < NSIG; ++i) known = !memcmp(g_exe + g_sig[i].rva, g_sig[i].code, 16);
    if (!known) { logf_("mafia2de: this exe is not the supported build - nothing is changed"); return; }

    GetSystemInfo(&si);
    snprintf(p, sizeof(p), "%sphysx_par.txt", g_dir);
    FILE* f = fopen(p, "r"); if (f) { if (fscanf(f, "%d", &threads) != 1) threads = 0; fclose(f); }
    int enabled = threads > 1;                                   // the panel saves 0 for Original PhysX, else the thread count (as in par.c); it can still switch
    if (threads < 2) threads = 8;
    threads = min(threads, min((int)si.dwNumberOfProcessors, MAX_LANES));
    par_ctl_init(enabled, threads, 0, g_dir);
    g_ctl->overlay_status = 0;                                   // no overlay and no frame counter here
    g_ctl->physx_processor = PC_PROC_KNOWN | PC_PROC_CPU;        // the PhysX inside the exe has no GPU part
    g_verify = file_exists("par_verify.txt");

    fluid_ctor = (void* (*)(void*))(g_exe + g_sig[FLUID_CTOR].rva);
    cloth_prepare = (cloth_fn)(g_exe + g_sig[CLOTH_PREPARE].rva); cloth_state = (cloth_fn)(g_exe + g_sig[CLOTH_STATE].rva);
    cloth_pre = (cloth_dt_fn)(g_exe + g_sig[CLOTH_PRE].rva); cloth_solve = (cloth_dt_fn)(g_exe + g_sig[CLOTH_SOLVE].rva); cloth_finish = (cloth_dt_fn)(g_exe + g_sig[CLOTH_FINISH].rva);
    fluid_original = (fluid_fn)detour(g_sig[FLUID].rva, 15, (void*)fluid_hook);
    cloth_original = (sys_fn)detour(g_sig[CLOTH_SYSTEM].rva, 14, (void*)cloth_hook);
    par_ctl_set_game(PC_GAME_MAFIA);
    logf_("mafia2de: particles %s, cloth %s, %d threads%s", fluid_original ? "hooked" : "NOT hooked", cloth_original ? "hooked" : "NOT hooked", threads, g_verify ? " [verification on: slow]" : "");
}

BOOL WINAPI DllMain(HINSTANCE dll, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(dll);
        GetModuleFileNameA(dll, g_dir, sizeof(g_dir)); char* s = strrchr(g_dir, '\\'); if (s) s[1] = 0;
        install();                                               // before the game's own code runs, so no thread can be inside the patched functions
    }
    return TRUE;
}
