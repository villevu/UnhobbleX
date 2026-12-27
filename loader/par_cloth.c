// par_cloth.c - multi-threaded cloth for the PhysX 2.8.3 software core.
//
// What the core does (reverse engineered; RVAs for the 2010 build of the v2.8.3 core, 3,032,416 bytes):
//   ClothSystem::simulate(dt)  @1F320   (this = the scene's cloth system; cloth pointers in a vector at this+0x1C..+0x20)
//   runs five phases, each a loop over ALL cloths of the scene, bracketed by profiler zone push/pop:
//     1  (zone 0x17)  for each cloth, unless flags&2:                                   @8080(cloth)        prepare / bounds
//     2  (zone 0x18)  for each cloth, unless asleep or flags&2:                         @123B0(cloth, dt)   pre-step;  then maxIter = max over all cloths of cloth->iterations()
//     3  (zone 0x19)  for each cloth, unless asleep or flags&2:                         @8300(cloth)        compute new state / contacts
//     4  (zone 0x1A)  for each cloth, unless asleep or flags&2: n = min(maxIter, it)    @8330(cloth, dt) x n   solver iterations
//     5  (zone 0x1B)  for each cloth, unless flags&2:                                   @139C0(cloth, dt)   finish
//   Every per-cloth call touches only that cloth (its own particle arrays, grid and state) plus thread-safe C-runtime/allocator services and
//   read-only scene data; cloths never interact with each other in 2.8.  So the loops can run on several threads - the results are identical.
//
// This file replaces ClothSystem::simulate by a version that does exactly the same decisions in the same order but executes the per-cloth calls of a
// phase on a thread pool (barrier between phases).  Falls back to the original code when switched off, with < 2 cloths, or when the pool is busy.
// A game may step several cloth systems at the same instant on different threads (Arkham Asylum: up to three with real work).  Every system that
// has enough work opens its own job for a phase and the workers serve all open jobs, so no system has to wait for another or fall back to serial.
// Systems whose last step was below the work threshold, or that gain nothing from helpers (one dominant cloth), stay with the original code.
// Diagnostics: event trace (TR_CLOTH_*), PXPAR_CLOTHHASH=1 hashes every cloth's particle state after each step (used to prove serial == parallel).
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <float.h>
#include <malloc.h>
#include <intrin.h>
#include <xmmintrin.h>
#include "par_ctl.h"
#include "par_calls.h"
#include "par_bench.h"
#include "mafia_cloth_policy.h"
#include "mafia_update_policy.h"

extern void logf_(const char* fmt, ...);
extern int par_core_file_matches(HMODULE core,unsigned bytes,unsigned crc);
extern int par_exe_code_matches(HMODULE exe,unsigned bytes,unsigned crc);
extern int par_bg_on(void);                                   // par_bg.c: background mode keeps the game rendering behind other programs

typedef void (__fastcall *sys_fn)(void* self, void* edx, float dt);
typedef void (__fastcall *c0_fn)(void* cloth, void* edx);                       // thiscall, no stack args
typedef void (__fastcall *c1_fn)(void* cloth, void* edx, float dt);             // thiscall, one float on the stack (callee pops)
typedef void* (__fastcall *p0_fn)(void* self, void* edx);                       // fee70(P) -> ctx
typedef void (__fastcall *p1_fn)(void* ctx, void* edx, unsigned id);            // 1f120 / 1f1d0
typedef void (__fastcall *p2_fn)(void* obj, void* edx, unsigned id, unsigned z);// 12e860 / 12e900
typedef unsigned (__fastcall *vget_fn)(void* cloth, void* edx);

typedef struct ClothLayout {
    unsigned particles_begin, particles_end, owner_prof, vt_asleep, vt_flags, vt_iterations;
    int inline_zones;
    unsigned hash_skip; // address/padding words in each 0x80-byte particle record
    unsigned owner_scratch, f_acquire, f_release; // scene's pool of per-thread collision scratch objects (0 = not used); see hold_scratch
} ClothLayout;
static const ClothLayout g_layout283 = { 0x21624, 0x21628, 0x3EC, 0x158, 0x17C, 0xA8, 0, 0x80C00008u, 0, 0, 0 };
static const ClothLayout g_layout281 = { 0x21608, 0x2160C, 0x3DC, 0x128, 0x14C, 0x94, 1, 0x80080008u, 0x1D0, 0xA4720, 0xA47C0 };
static const ClothLayout g_layout281_33 = { 0x21608, 0x2160C, 0x3DC, 0x128, 0x14C, 0x94, 1, 0x80080008u, 0x1D0, 0xA4320, 0xA43C0 };

typedef struct ClothCore {
    const char* name;
    unsigned sys_rva; unsigned char sys_sig[12]; int sys_sig_len, steal;
    unsigned f_prepare, f_pre, f_state, f_solve, f_finish;
    unsigned f_ctx, f_zpush, f_zpop, f_epush, f_epop, g_prof;
    unsigned char sig_prepare[12], sig_pre[12], sig_state[12], sig_solve[12], sig_finish[12];
    const ClothLayout* layout;
} ClothCore;

static const ClothCore g_core2010 = {
    "2.8.3 (2010, 3,032,416 bytes)",
    0x1F320, { 0x83, 0xEC, 0x0C, 0x53, 0x55, 0x8B, 0xE9, 0x8B, 0x45, 0x04 }, 10, 5,
    0x8080, 0x123B0, 0x8300, 0x8330, 0x139C0,
    0xFEE70, 0x1F120, 0x1F1D0, 0x12E860, 0x12E900, 0x2CB40C,
    { 0x83, 0xEC, 0x20, 0x56, 0x8B, 0xF1, 0x8B, 0x86, 0x20, 0x16, 0x02, 0x00 },
    { 0xD9, 0xEE, 0x83, 0xEC, 0x18, 0xD9, 0xC0, 0x56, 0xD9, 0x44, 0x24, 0x20 },
    { 0x83, 0xEC, 0x0C, 0x83, 0xB9, 0x00, 0x2D, 0x04, 0x00, 0x00, 0x75, 0x1F },
    { 0x56, 0x8B, 0xF1, 0x83, 0xBE, 0x00, 0x2D, 0x04, 0x00, 0x00, 0x75, 0x42 },
    { 0x83, 0xEC, 0x10, 0x56, 0x8B, 0xF1, 0xF6, 0x86, 0xB0, 0x00, 0x00, 0x00 },
    &g_layout283,
};

// The caller has verified the full Last Light core identity before reaching
// this table. Phase ABI, particle records and system layout match core2010.
static const ClothCore g_coreLastLight = {
    "2.8.3.43 (Metro Last Light, 3,421,504 bytes)",
    0x1EF60, { 0x83, 0xEC, 0x0C, 0x53, 0x55, 0x8B, 0xE9, 0x8B, 0x45, 0x04 }, 10, 5,
    0x7FA0, 0x122B0, 0x8220, 0x8250, 0x13890,
    0x1DA410, 0x1ED60, 0x1EE10, 0xF94C0, 0xF9560, 0x24BFCC,
    { 0x83, 0xEC, 0x20, 0x56, 0x8B, 0xF1, 0x8B, 0x86, 0x20, 0x16, 0x02, 0x00 },
    { 0xD9, 0xEE, 0x83, 0xEC, 0x18, 0xD9, 0xC0, 0x56, 0xD9, 0x44, 0x24, 0x20 },
    { 0x83, 0xEC, 0x0C, 0x83, 0xB9, 0x00, 0x2D, 0x04, 0x00, 0x00, 0x75, 0x1F },
    { 0x56, 0x8B, 0xF1, 0x83, 0xBE, 0x00, 0x2D, 0x04, 0x00, 0x00, 0x75, 0x42 },
    { 0x83, 0xEC, 0x10, 0x56, 0x8B, 0xF1, 0xF6, 0x86, 0xB0, 0x00, 0x00, 0x00 },
    &g_layout283,
};

// par.c verifies the complete 2.8.1.51 core before selecting this table.
static const ClothCore g_coreArkham = {
    "2.8.1.51 (Arkham Asylum, 4,113,760 bytes)",
    0x20DF0, { 0x83, 0xEC, 0x14, 0x8B, 0x41, 0x04, 0x53, 0x8B, 0x98, 0xDC, 0x03, 0x00 }, 12, 6,
    0x87F0, 0x15D70, 0x8A70, 0x8AA0, 0x17760,
    0x187F00, 0, 0, 0x1B7C70, 0x1B7D10, 0x3CC2CC,
    { 0x83, 0xEC, 0x20, 0x56, 0x8B, 0xF1, 0x8B, 0x86, 0x04, 0x16, 0x02, 0x00 },
    { 0xD9, 0xEE, 0x83, 0xEC, 0x18, 0xD9, 0xC0, 0x56, 0xD9, 0x44, 0x24, 0x20 },
    { 0x83, 0xEC, 0x0C, 0x83, 0xB9, 0xD0, 0x2C, 0x04, 0x00, 0x00, 0x75, 0x1F },
    { 0x56, 0x8B, 0xF1, 0x83, 0xBE, 0xD0, 0x2C, 0x04, 0x00, 0x00, 0x75, 0x42 },
    { 0x83, 0xEC, 0x10, 0x56, 0x8B, 0xF1, 0xF6, 0x86, 0xA8, 0x00, 0x00, 0x00 },
    &g_layout281,
};

// 2.8.1.33 (PhysX 9.09.0814, the one Arkham Asylum brings along): the table above moved. ClothSystem::simulate, the five phases, the profiler helpers
// and the scratch pool are instruction-for-instruction the 2.8.1.51 code with everything they call (only assert file names differ). par.c verifies the file.
static const ClothCore g_coreArkham33 = {
    "2.8.1.33 (Arkham Asylum, 4,543,768 bytes)",
    0x20820, { 0x83, 0xEC, 0x14, 0x8B, 0x41, 0x04, 0x53, 0x8B, 0x98, 0xDC, 0x03, 0x00 }, 12, 6,
    0x8770, 0x15D00, 0x89F0, 0x8A20, 0x176F0,
    0x187840, 0, 0, 0x1B7970, 0x1B7A10, 0x4358EC,
    { 0x83, 0xEC, 0x20, 0x56, 0x8B, 0xF1, 0x8B, 0x86, 0x04, 0x16, 0x02, 0x00 },
    { 0xD9, 0xEE, 0x83, 0xEC, 0x18, 0xD9, 0xC0, 0x56, 0xD9, 0x44, 0x24, 0x20 },
    { 0x83, 0xEC, 0x0C, 0x83, 0xB9, 0xD0, 0x2C, 0x04, 0x00, 0x00, 0x75, 0x1F },
    { 0x56, 0x8B, 0xF1, 0x83, 0xBE, 0xD0, 0x2C, 0x04, 0x00, 0x00, 0x75, 0x42 },
    { 0x83, 0xEC, 0x10, 0x56, 0x8B, 0xF1, 0xF6, 0x86, 0xA8, 0x00, 0x00, 0x00 },
    &g_layout281_33,
};

// Mirror's Edge's bundled 2.8.0.7 core (2,976,848 bytes, CRC32 BC1603A1; par.c verifies the file). ClothSystem::simulate, the five phase functions,
// the profiler helpers and the scratch pool start with the 2.8.1.51 bytes above and use its cloth and scene offsets (particles, shapes, +3DCh, +1D0h,
// 56-byte zone records); the cloth vtable moved down two slots (asleep 120h, flags 144h; iterations still 94h) and the particle record orders its
// vectors differently (hash_skip: the address words +1Ch, +4Ch, +6Ch, +7Ch and the contact-shape pointer +5Ch differ between two identical serial minisim runs; +0Ch as on 2.8.1). One difference in ClothSystem::simulate: its solver loop runs the
// iterations outside and the cloths inside, 2.8.1 the other way round. Each cloth still gets its iterations in order, and nothing under the solver
// writes the wake counter (+A4h), iteration count (+80h) or flags (+A8h) that loop reads, so running a cloth's iterations together gives the same states.
// The contact phase has 2.8.1's never-initialised threshold in the triangle-mesh test (core+0xF6BA0, callback core+0xF5370 = 2.8.1's 0x1DB60 /
// 0x1C330; see the notes at STATE_RESIDUE), so the contact split runs here too (g_split_call0), with the marker start (g_split_sub). Bit-identical in
// minisim's clothtest -Meshes and run in the game (MIRRORS_EDGE_AUDIT.md); par.c still installs it only on request (PXPAR_ME_CLOTH=1). docs/MIRRORS_EDGE_AUDIT.md, "Step 2: the core mapped".
static const ClothLayout g_layoutME = { 0x21608, 0x2160C, 0x3DC, 0x120, 0x144, 0x94, 1, 0x88880088u, 0x1D0, 0x750E0, 0x75180 };
static const ClothCore g_coreME = {
    "2.8.0.7 (Mirror's Edge bundled, 2,976,848 bytes)",
    0xF9D50, { 0x83, 0xEC, 0x14, 0x8B, 0x41, 0x04, 0x53, 0x8B, 0x98, 0xDC, 0x03, 0x00 }, 12, 6,
    0xE22C0, 0xF0CD0, 0xE2540, 0xE2570, 0xF10B0,
    0x243860, 0, 0, 0x2141C0, 0x214260, 0x2BF9F0,
    { 0x83, 0xEC, 0x20, 0x56, 0x8B, 0xF1, 0x8B, 0x86, 0x04, 0x16, 0x02, 0x00 },
    { 0xD9, 0xEE, 0x83, 0xEC, 0x18, 0xD9, 0xC0, 0x56, 0xD9, 0x44, 0x24, 0x20 },
    { 0x83, 0xEC, 0x0C, 0x83, 0xB9, 0xD0, 0x2C, 0x04, 0x00, 0x00, 0x75, 0x1F },
    { 0x56, 0x8B, 0xF1, 0x83, 0xBE, 0xD0, 0x2C, 0x04, 0x00, 0x00, 0x75, 0x42 },
    { 0x83, 0xEC, 0x10, 0x56, 0x8B, 0xF1, 0xF6, 0x86, 0xA8, 0x00, 0x00, 0x00 },
    &g_layoutME,
};

// cloth object layout (offsets verified in the disassembly of the functions above)
#define CL_PARTICLES_BEGIN  (g_cc->layout->particles_begin) // particle records, 0x80 bytes each
#define CL_PARTICLES_END    (g_cc->layout->particles_end)
#define SYS_VEC_BEGIN       0x1C
#define SYS_VEC_END         0x20
#define SYS_OWNER           0x04
#define OWNER_PROF          (g_cc->layout->owner_prof)
#define PROF_TLS            0x60
#define VT_ASLEEP           (g_cc->layout->vt_asleep)
#define VT_FLAGS            (g_cc->layout->vt_flags)
#define VT_ITERATIONS       (g_cc->layout->vt_iterations)

enum { K_PREPARE, K_PRE, K_STATE, K_SOLVE, K_FINISH, NKIND };
static const struct { unsigned zid, name; } g_zone[NKIND] = { { 0x17, 0x2E }, { 0x18, 0x30 }, { 0x19, 0x32 }, { 0x1A, 0x34 }, { 0x1B, 0x36 } };

static const ClothCore* g_cc;
static unsigned char* g_cbase;
static sys_fn g_orig_sys;
static c0_fn F_prepare, F_state; static c1_fn F_pre, F_solve, F_finish;
static p0_fn F_ctx; static p1_fn F_zpush, F_zpop; static p2_fn F_epush, F_epop;
// The collision code of a cloth borrows a scratch object from its scene for every query: the first borrow of a thread takes a spin lock and pops
// one from the scene's free list, the last return takes the lock again and pushes it back; borrows in between only count.  Run side by side, the
// cloths of a scene spend much of the contact phase spinning on that lock.  A thread that runs a cloth task therefore borrows the object once
// around the task, so the queries inside only count.  Same object, same buffers (their capacity is checked when borrowed); results are unchanged.
typedef void* (__fastcall *acq_fn)(void* pool, void* edx);
typedef void (__fastcall *rel_fn)(void* pool, void* edx, void* obj);
static acq_fn F_acquire; static rel_fn F_release; static int g_scratch_on;
static unsigned g_serial_kinds;   // developer: bit k of the number in par_clothserial.txt runs phase k (K_PREPARE..K_FINISH) on the scene thread only

// ---- contact generation of ONE cloth on several threads (2.8.1.51 only).
// The phase-3 routine (core+0x5670, called by the wrapper at f_state) is a loop over the cloth's particles: every particle is tested against the
// shapes near the cloth and the best hit is stored in that particle's own record.  Particles do not depend on each other, the shape test never sees
// the cloth, and the two per-shape filters are list look-ups.  The routine reads its particle range from the cloth object, so it cannot be called
// for a part of the cloth.  We therefore run a COPY of exactly that machine code in which only the loop bounds come from the argument block
// (first particle, end particle behind the origin vector the original already takes), and in which the two writes of the cloth's "first step"
// byte (which the loop reads) are removed; the caller clears that byte once all ranges are done, as the original does when it returns.
// Every instruction that computes a contact is the original one, so each particle gets the bits it would get from the serial loop.
//
// One thing does travel from particle to particle in the original: the triangle-mesh test (core+0x1DB60) builds its report object on the stack and
// never sets the member at +0x0C, which the per-triangle callback (core+0x1C330) compares against.  The callback therefore sees whatever the previous
// shape test left in that stack dword - with a mesh first in a cloth's shape list, the value left by the LAST shape test of the PREVIOUS particle.
// The dword sits at a fixed distance below the routine's return address (STATE_RESIDUE below; found by planting values).  The other shape tests
// (box, capsule, convex, sphere, plane) store a local float there, but only in the branches taken when a particle is close to the shape.  So in the
// serial loop the value travels on unchanged - through the particles of a cloth and from one cloth to the next - until some particle comes close to
// some shape; the only reader is one comparison in the triangle callback ("value <= x", core+0x1C5AD).  To keep the split identical to the serial loop
// without running the particles in order:
//   * the routine is called for one particle at a time with a known value planted in the dword ("in");
//   * in the copy used for cloths whose meshes are the first shapes of their list (the callback only reads the dword, so all of them see "in"), a marker
//     that no shape test can produce is stored in the dword as soon as the last of those meshes has been handled, i.e. after the last possible read;
//     nothing can have written it before that.  At the end of the particle the dword therefore says exactly
//     whether a later shape test wrote it and what ("out"), or whether the value would have travelled through.  (For cloths without a mesh nothing
//     reads the dword, so the marker is planted up front.  Cloths with a mesh behind another kind of shape or with a heightfield stay one task -
//     except with the marker start, g_split_sub below, which cuts a mesh at any place in the list.)
//   * the triangle callback is hooked at its comparison and notes, per particle, the smallest and largest x the value was compared against;
//   * when all ranges are done, the scene thread walks the particles in serial order with the true value: a particle that ran with a different
//     "in" is fine if no noted x lies between the two values (every comparison went the same way, so the particle did exactly what the serial
//     loop does) - otherwise its record is put back from the snapshot and it is run again with the true value.  The true value then moves on
//     through the recorded writes.
// So every particle is computed as by the serial loop; a wrong guess for "in" costs nothing unless it could have changed a comparison.
typedef struct StateRange { float origin[3]; unsigned first, end, last_mesh; } StateRange;   // last_mesh: list index of the last leading mesh (marker copy)
typedef void (__fastcall *range_fn)(void* cloth, void* edx, StateRange* r);
static range_fn F_state_plain, F_state_mark;                 // without / with the marker after the last leading mesh
static volatile LONG g_split_live, g_split_wrongin, g_split_repaired, g_split_paused;
#define STATE_RESIDUE 268h          // [esp - STATE_RESIDUE] with esp as it is before the argument of the routine is pushed
#define STATE_RESIDUE_IN 0x174      // the same dword seen from inside the routine: [esp - STATE_RESIDUE_IN]
#define STATE_SENT 0x7FA5C3E1u      // a signalling NaN: the shape tests write with fst/fstp, which can never store one
#define PARTICLE_SKIPPED(rec) ((*(const unsigned*)((rec) + 0x3C) & 0x403u) != 0)   // the loop passes over these (tests at core+0x56BB / 0x56C6)
struct CTask;
static void run_range(struct CTask* t);
static void __fastcall city_cloth_step(unsigned index, void* edx, void* system, float dt);
// ---- what the triangle callback compared the value against (hook at core+0x1C5AD).  Integer code only: the x87 stack is nearly full there.
static __declspec(thread) unsigned* t_xrec;                  // { smallest key, largest key } of the particle being run by this thread, or NULL
// Marker start (g_split_sub, every split core since 2026-12-17): every particle starts with STATE_SENT in the dword instead of a real value, and the hook hands the
// comparison the particle's start value (t_in) whenever it reads the marker - i.e. exactly when the serial loop would have read the value carried in.
// A value written earlier in the same particle is compared as it is and not noted (it does not depend on the start value).  At the end of the
// particle the dword is STATE_SENT if and only if nothing wrote it.  This needs no list order, so a mesh behind boxes or spheres is cut too.
static __declspec(thread) unsigned t_in; static __declspec(thread) int t_sub; static int g_split_sub;
static unsigned fkey(unsigned bits) { if (bits == 0x80000000u) bits = 0; return (bits & 0x80000000u) ? ~bits : bits | 0x80000000u; }   // float order as unsigned order
static unsigned __cdecl rec_x(unsigned bits, unsigned val)    // returns the value the comparison uses
{
    unsigned* r = t_xrec; unsigned k;
    if (t_sub) { if (val != STATE_SENT) return val; val = t_in; }   // marker start: only a read of the carried-in value depends on it
    if (!r || (bits & 0x7FFFFFFFu) > 0x7F800000u) return val;    // x is NaN: the comparison is unordered whatever the value is
    k = fkey(bits); if (k < r[0]) r[0] = k; if (k > r[1]) r[1] = k;
    return val;
}
// would every noted comparison "value <= x" go the same way with b as with a?  (a NaN value compares unordered: taken, like the smallest value)
static int same_decisions(unsigned a, unsigned b, const unsigned* r)
{
    unsigned ka = (a & 0x7FFFFFFFu) > 0x7F800000u ? 0 : fkey(a), kb = (b & 0x7FFFFFFFu) > 0x7F800000u ? 0 : fkey(b), lo, hi;
    if (r[0] > r[1]) return 1;                               // nothing was compared
    lo = ka < kb ? ka : kb; hi = ka < kb ? kb : ka;
    return r[1] < lo || r[0] >= hi;                          // no x in [lo, hi)
}
// one particle with a planted start value; returns what it leaves in the dword (repair on the scene thread)
static unsigned run_one(void* cloth, unsigned particle, unsigned value, unsigned* xr, unsigned last_mesh)
{
    range_fn f = g_split_sub ? F_state_plain : F_state_mark; unsigned res = 0; StateRange r; StateRange* pr = &r;
    r.origin[0] = r.origin[1] = r.origin[2] = 0.0f; r.first = particle; r.end = particle + 1; r.last_mesh = last_mesh;
    xr[0] = 0xFFFFFFFFu; xr[1] = 0; t_xrec = xr;
    if (g_split_sub) { t_in = value; t_sub = 1; value = STATE_SENT; }
    __asm {
        mov eax, value
        mov [esp - STATE_RESIDUE], eax
        mov ecx, cloth
        mov eax, pr
        push eax
        call f
        mov eax, [esp - STATE_RESIDUE]
        mov res, eax
    }
    t_xrec = NULL; t_sub = 0;
    return res;
}
static int g_split_on, g_split_guess_set; static unsigned g_split_chunk = 64, g_split_guess;   // g_split_guess: PXPAR_CLOTHGUESS forces the "in" guess (correctness sweeps)
#define S281_FN        0x5670
#define S281_FN_END    0x5D49
#define S281_SKIP_PTR  0x42CD0     // the wrapper does nothing while this is set ...
#define S281_SKIP_FLAG 0xA8        // ... or while bit 4 of this byte is set
#define S281_FIRST     0x21600     // byte cleared by the routine on return
#define S281_SHAPES    0x215B4     // the shapes the cloth is tested against: array of entries, the shape pointer at entry+8 ...
#define S281_NSHAPES   0x215DC     // ... and their number
static int g_split_noguard;   // PXPAR_CLOTHGUARD=0: never pause the split (correctness sweeps)
// 2.8.1.33: the same machine code, the contact routine 0x80 bytes and the triangle callback 0x5D0 bytes lower (the RVAs in this section are 2.8.1.51's)
// Mirror's Edge's 2.8.0.7: the routine at core+0xE1BE0 has the same size, frame, locals and bytes at every place patched here; only its two shape
// filters are called in the other order, so the first call sits 6 bytes earlier (g_split_call0). The triangle callback (core+0xF5370) is the 2.8.1
// code, and the frames from the routine down to the triangle-mesh test (core+0xF6E10, 0xF6BA0) are 2.8.1's, so STATE_RESIDUE holds there too.
static int g_split_rd, g_split_cd; static unsigned g_split_call0 = 0x577B;
static unsigned char* make_state_copy(unsigned char* core, int mark)
{
    unsigned char* base = core + g_split_rd;
    static const unsigned char head[] = { 0x8B, 0x93, 0x0C, 0x16, 0x02, 0x00, 0x2B, 0x93, 0x08, 0x16, 0x02, 0x00, 0x89, 0x4C, 0x24, 0x30, 0x33, 0xC9, 0xC1, 0xFA, 0x07,
                                          0x89, 0x4C, 0x24, 0x10, 0x0F, 0x84, 0x98, 0x06, 0x00, 0x00, 0xD9, 0xEE, 0x55, 0x56, 0x57, 0x89, 0x4C, 0x24, 0x14, 0xEB, 0x02 };   // 5682..56AC
    static const unsigned char tail[] = { 0x8B, 0x8B, 0x0C, 0x16, 0x02, 0x00, 0x2B, 0x8B, 0x08, 0x16, 0x02, 0x00, 0x8B, 0x44, 0x24, 0x1C, 0x81, 0x44, 0x24, 0x14, 0x80, 0x00, 0x00, 0x00,
                                          0x83, 0xC0, 0x01, 0xC1, 0xF9, 0x07, 0x3B, 0xC1, 0x89, 0x44, 0x24, 0x1C, 0x0F, 0x82, 0x89, 0xF9, 0xFF, 0xFF };                          // 5CF9..5D23
    static const unsigned char clr0[] = { 0xC6, 0x83, 0x00, 0x16, 0x02, 0x00, 0x00 }, clr1[] = { 0x88, 0x8B, 0x00, 0x16, 0x02, 0x00 }, exit_[] = { 0x5B, 0x81, 0xC4, 0xDC, 0x00, 0x00, 0x00, 0xC2, 0x04, 0x00 };
    static const unsigned char wrap[] = { 0x83, 0xEC, 0x0C, 0x83, 0xB9, 0xD0, 0x2C, 0x04, 0x00, 0x00, 0x75, 0x1F, 0xF6, 0x81, 0xA8, 0x00, 0x00, 0x00, 0x04, 0x75, 0x16 };
    const unsigned calls[] = { g_split_call0, 0x578F, 0x5826 };                 // the only calls; the routine has no branch that leaves it
    if (memcmp(base + 0x5682, head, sizeof(head)) || memcmp(base + 0x5CF9, tail, sizeof(tail)) || memcmp(base + 0x5D28, clr0, sizeof(clr0)) ||
        memcmp(base + 0x5D39, clr1, sizeof(clr1)) || memcmp(base + 0x5D3F, exit_, sizeof(exit_)) || memcmp(core + g_cc->f_state, wrap, sizeof(wrap))) return NULL;
    static const unsigned char next[] = { 0x8B, 0x44, 0x24, 0x10, 0x83, 0xC0, 0x01, 0x3B, 0x83, 0xDC, 0x15, 0x02, 0x00 };   // 582E: next shape (all paths of the shape loop meet here)
    if (memcmp(base + 0x582E, next, sizeof(next))) return NULL;
    for (int i = 0; i < 3; ++i) if (base[calls[i]] != 0xE8) return NULL;
    unsigned size = S281_FN_END - S281_FN, room = size + 48;
    unsigned char* c = (unsigned char*)VirtualAlloc(NULL, room, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!c) return NULL;
    memcpy(c, base + S281_FN, size);                                            // from the loaded image: absolute operands are already relocated
    for (int i = 0; i < 3; ++i) {
        unsigned o = calls[i] - S281_FN; unsigned char* target = base + calls[i] + 5 + *(int*)(base + calls[i] + 1);
        *(int*)(c + o + 1) = (int)(target - (c + o + 5));
    }
#define AT(rva) ((rva) - S281_FN)
    {   // entry: counter = first, byte offset = first * 0x80; nothing to do when first >= end (leave by the exit that pops only ebx)
        unsigned char* q = c + AT(0x5682); unsigned char* e = c + AT(0x56AC);
        static const unsigned char a[] = { 0x8B, 0x94, 0x24, 0xE4, 0x00, 0x00, 0x00,    // mov edx,[esp+0E4h]   the argument block
                                           0x89, 0x4C, 0x24, 0x30,                      // mov [esp+30h],ecx    (kept from the original)
                                           0x8B, 0x4A, 0x0C,                            // mov ecx,[edx+0Ch]    first
                                           0x89, 0x4C, 0x24, 0x10,                      // mov [esp+10h],ecx    particle counter
                                           0x3B, 0x4A, 0x10,                            // cmp ecx,[edx+10h]    end
                                           0x0F, 0x83 };                                // jae exit
        memcpy(q, a, sizeof(a)); q += sizeof(a);
        *(int*)q = (int)(AT(0x5D3F) - (unsigned)(q + 4 - c)); q += 4;
        static const unsigned char b[] = { 0xC1, 0xE1, 0x07,                            // shl ecx,7
                                           0xD9, 0xEE, 0x55, 0x56, 0x57,                // fldz / push ebp / push esi / push edi   (original)
                                           0x89, 0x4C, 0x24, 0x14,                      // mov [esp+14h],ecx    byte offset of the particle
                                           0x33, 0xC9 };                                // xor ecx,ecx
        memcpy(q, b, sizeof(b)); q += sizeof(b);
        while (q < e) *q++ = 0x90;
    }
    {   // loop end: next particle while counter < end
        unsigned char* q = c + AT(0x5CF9); unsigned char* e = c + AT(0x5D23);
        static const unsigned char a[] = { 0x8B, 0x44, 0x24, 0x1C,                      // mov eax,[esp+1Ch]
                                           0x81, 0x44, 0x24, 0x14, 0x80, 0x00, 0x00, 0x00,   // add dword ptr [esp+14h],80h
                                           0x83, 0xC0, 0x01,                            // add eax,1
                                           0x8B, 0x8C, 0x24, 0xF0, 0x00, 0x00, 0x00,    // mov ecx,[esp+0F0h]   the argument block
                                           0x3B, 0x41, 0x10,                            // cmp eax,[ecx+10h]    end
                                           0x89, 0x44, 0x24, 0x1C,                      // mov [esp+1Ch],eax
                                           0x0F, 0x82 };                                // jb loop
        memcpy(q, a, sizeof(a)); q += sizeof(a);
        *(int*)q = (int)(AT(0x56AC) - (unsigned)(q + 4 - c)); q += 4;
        while (q < e) *q++ = 0x90;
    }
    memset(c + AT(0x5D28), 0x90, sizeof(clr0)); memset(c + AT(0x5D39), 0x90, sizeof(clr1));
    if (mark) {   // once the last leading mesh has been handled (tested or filtered), nothing reads the residue dword any more in this particle: store the marker
        unsigned char* q = c + AT(0x582E); unsigned char* stub = c + size;
        static const unsigned char a[] = { 0x8B, 0x84, 0x24, 0xF0, 0x00, 0x00, 0x00,    // mov eax,[esp+0F0h]   the argument block
                                           0x8B, 0x40, 0x14,                            // mov eax,[eax+14h]    last_mesh
                                           0x3B, 0x44, 0x24, 0x10,                      // cmp eax,[esp+10h]    shape index
                                           0x75, 0x0B,                                  // jne +11
                                           0xC7, 0x84, 0x24 };                          // mov dword ptr [esp-STATE_RESIDUE_IN], STATE_SENT
        unsigned char* w = stub;
        memcpy(w, a, sizeof(a)); w += sizeof(a);
        *(int*)w = -(int)STATE_RESIDUE_IN; w += 4; *(unsigned*)w = STATE_SENT; w += 4;
        *w++ = 0x8B; *w++ = 0x44; *w++ = 0x24; *w++ = 0x10;                             // mov eax,[esp+10h]    shape index      (original)
        *w++ = 0x83; *w++ = 0xC0; *w++ = 0x01;                                          // add eax,1            (original)
        *w++ = 0xE9; *(int*)w = (int)((c + AT(0x5835)) - (w + 4)); w += 4;              // jmp back to "cmp eax,[ebx+215DCh]"
        q[0] = 0xE9; *(int*)(q + 1) = (int)(stub - (q + 5)); q[5] = 0x90; q[6] = 0x90;
    }
#undef AT
    DWORD old; VirtualProtect(c, room, PAGE_EXECUTE_READ, &old); FlushInstructionCache(GetCurrentProcess(), c, room);
    return c;
}
// the triangle callback's comparison "fld [edi+0Ch] / fcomp st(4)": note x (st(3) before the load), then load the value rec_x returns (the
// dword itself, or with the marker start the particle's start value) and compare, and go back
static int hook_callback(unsigned char* base)
{
    static const unsigned char site[] = { 0xD9, 0x47, 0x0C, 0xD8, 0xDC, 0xDF, 0xE0, 0xDD, 0xDB, 0xF6, 0xC4, 0x41 };   // 1C5AD (no branch enters the first five bytes)
    static const unsigned char a[] = { 0x83, 0xEC, 0x04,                                // sub esp,4
                                       0xD9, 0xC3,                                      // fld st(3)            x (the original load below needs the same free register)
                                       0xD9, 0x1C, 0x24,                                // fstp dword ptr [esp]
                                       0x50, 0x51, 0x52,                                // push eax / ecx / edx
                                       0xFF, 0x77, 0x0C,                                // push dword ptr [edi+0Ch]  the value
                                       0xFF, 0x74, 0x24, 0x10,                          // push dword ptr [esp+10h]  x
                                       0xE8 };                                          // call rec_x
    static const unsigned char b[] = { 0x83, 0xC4, 0x08,                                // add esp,8
                                       0x89, 0x44, 0x24, 0x0C,                          // mov [esp+0Ch],eax         the value to compare (rec_x)
                                       0x5A, 0x59, 0x58,                                // pop edx / ecx / eax
                                       0xD9, 0x04, 0x24,                                // fld dword ptr [esp]       (was fld dword ptr [edi+0Ch])
                                       0x83, 0xC4, 0x04,                                // add esp,4
                                       0xD8, 0xDC,                                      // fcomp st(4)               (original)
                                       0xE9 };                                          // jmp core+0x1C5B2
    unsigned char* tgt = base + 0x1C5AD + g_split_cd; unsigned char* stub; unsigned char* w; DWORD old;
    if (memcmp(tgt, site, sizeof(site))) return 0;
    stub = (unsigned char*)VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!stub) return 0;
    w = stub; memcpy(w, a, sizeof(a)); w += sizeof(a);
    *(int*)w = (int)((unsigned char*)rec_x - (w + 4)); w += 4;
    memcpy(w, b, sizeof(b)); w += sizeof(b);
    *(int*)w = (int)((tgt + 5) - (w + 4)); w += 4;
    VirtualProtect(stub, 64, PAGE_EXECUTE_READ, &old); FlushInstructionCache(GetCurrentProcess(), stub, 64);
    if (!VirtualProtect(tgt, 5, PAGE_EXECUTE_READWRITE, &old)) return 0;
    tgt[0] = 0xE9; *(int*)(tgt + 1) = (int)(stub - (tgt + 5));
    VirtualProtect(tgt, 5, old, &old); FlushInstructionCache(GetCurrentProcess(), tgt, 5);
    return 1;
}
static int build_state_range(unsigned char* base)
{
    unsigned char* a = make_state_copy(base, 0); unsigned char* b = a ? make_state_copy(base, 1) : NULL;
    if (!b || !hook_callback(base)) return 0;
    F_state_plain = (range_fn)a; F_state_mark = (range_fn)b;
    return 1;
}
static double g_cfreq_us = 1.0;
static int g_cloth_on;                      // hook installed and not disabled
static int g_hash_on, g_cstats;
static int g_clive; // Arkham, Mirror's Edge: report complete cloth stages to the existing live panel
static volatile LONG g_live_lock;
// statistics of the step this thread is executing (several scene threads can be inside the hook at once)
static __declspec(thread) double t_work_us, t_slowest_us, t_lane_us[32];
static __declspec(thread) unsigned t_tasks, t_helpers, t_lane, t_shared;
static __declspec(thread) struct CTask* t_split; static __declspec(thread) unsigned t_split_cap; static __declspec(thread) unsigned char* t_snap; static __declspec(thread) unsigned t_snap_cap;   // phase-3 task list of this scene thread
static unsigned long long g_chash = 1469598103934665603ULL; static unsigned g_chash_steps;

// ------------------------------------------------------------------------------------------------ worker pool
#define MAX_CW 31
typedef struct ClothCost {
    unsigned char* cloth; unsigned char* begin; unsigned char* end;
    double unit_us[NKIND]; unsigned last[NKIND];
} ClothCost;
typedef struct CTask { unsigned char* cloth; int kind; unsigned count; double cost; double us; ClothCost* history; unsigned lane, first, end;      // end != 0: particles [first, end) of the cloth (phase 3 only)
                       unsigned seq, plant; unsigned char* snap; unsigned* after; unsigned* inv; unsigned* xr; int mark; } CTask;   // mark: number of leading meshes, 0 no mesh, -1 active but not splittable   // split ranges: see run_range
// One phase of one cloth system.  Jobs live in static slots so that a worker may look at a slot at any time: it takes a reference first and only
// touches the task list while the job is open; the owner closes the job and waits until the references are gone before it reuses the tasks.
#define MAX_JOBS 8
typedef struct CJob {
    CTask* t; int n; volatile LONG next; float dt; unsigned short cw; unsigned csr; void* scratch;
    volatile LONG state, open, refs, joined; LONG max_helpers; HANDLE done;
    int qdefer; struct QOp* q; LONG qcap; volatile LONG qn;     // broadphase-op calls of a parallel phase, replayed in serial order (see q_push)
} CJob;
typedef struct CWorker { HANDLE th; } CWorker;
static CWorker g_w[MAX_CW]; static volatile LONG g_nw; static CJob g_jobs[MAX_JOBS]; static HANDLE g_sem;
static volatile LONG g_quit, g_pool_lock, g_open_jobs;

// ---- optional sampling profiler (PXPAR_CLOTHSAMPLE=1, diagnostics only, never in a normal run): where are the cloth tasks while they run side by side?
// A sampler thread suspends each thread that is inside a cloth task, reads its instruction pointer (and, outside the core, the nearest return address
// into the core) and resumes it.  It touches no heap or log while a thread is suspended.  The histogram goes to the log with the final report.
#define SMP_THREADS 48
#define SMP_SLOTS 16384
typedef struct SmpRec { unsigned kind, ip, caller, n; } SmpRec;
static int g_smp_on; static HANDLE g_smp_th[SMP_THREADS]; static volatile LONG g_smp_kind[SMP_THREADS], g_smp_owners;
static __declspec(thread) int t_smp_slot;
static SmpRec g_smp[SMP_SLOTS]; static unsigned g_smp_total[8], g_csize; static double g_smp_period_us = 150.0; static int g_smp_file;
// per-cloth times of the step this thread is executing (sampling runs only)
#define DBG_CLOTHS 48
static __declspec(thread) unsigned char* t_dbg_cloth[DBG_CLOTHS]; static __declspec(thread) float t_dbg_us[DBG_CLOTHS][NKIND]; static __declspec(thread) unsigned t_dbg_n;
static void dbg_add(unsigned char* cloth, int kind, double us)
{
    unsigned i = 0; while (i < t_dbg_n && t_dbg_cloth[i] != cloth) ++i;
    if (i == t_dbg_n) { if (i >= DBG_CLOTHS) return; t_dbg_cloth[i] = cloth; memset(t_dbg_us[i], 0, sizeof(t_dbg_us[i])); ++t_dbg_n; }
    t_dbg_us[i][kind] += (float)us;
}
static int smp_slot(void)
{
    if (!t_smp_slot) {
        int slot = t_lane ? (int)t_lane : 31 + (int)_InterlockedIncrement(&g_smp_owners);
        if (slot >= SMP_THREADS) slot = SMP_THREADS - 1;
        HANDLE h = NULL; DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &h, 0, FALSE, DUPLICATE_SAME_ACCESS);
        g_smp_th[slot] = h; t_smp_slot = slot;
    }
    return t_smp_slot;
}
static DWORD WINAPI smp_main(LPVOID p)
{
    LARGE_INTEGER a, b; (void)p;
    for (;;) {
        QueryPerformanceCounter(&a);
        do { YieldProcessor(); QueryPerformanceCounter(&b); } while ((double)(b.QuadPart - a.QuadPart) / g_cfreq_us < g_smp_period_us);
        for (int i = 0; i < SMP_THREADS; ++i) {
            HANDLE h = g_smp_th[i]; if (!h || !g_smp_kind[i]) continue;
            if (SuspendThread(h) == (DWORD)-1) continue;
            unsigned kind = (unsigned)g_smp_kind[i], ip = 0, caller = 0; CONTEXT c; c.ContextFlags = CONTEXT_CONTROL;
            if (kind && GetThreadContext(h, &c)) {
                ip = c.Eip;
                if (ip - (unsigned)(size_t)g_cbase >= g_csize) {
                    unsigned stack[160]; SIZE_T got = 0;
                    if (ReadProcessMemory(GetCurrentProcess(), (void*)(size_t)c.Esp, stack, sizeof(stack), &got))
                        for (unsigned k = 0; k < got / 4; ++k) if (stack[k] - (unsigned)(size_t)g_cbase < g_csize) { caller = stack[k] - (unsigned)(size_t)g_cbase; break; }
                }
            }
            ResumeThread(h);
            if (!ip) continue;
            if (ip - (unsigned)(size_t)g_cbase < g_csize) ip = (ip - (unsigned)(size_t)g_cbase) & ~15u; else { ip &= ~15u; caller |= 0x80000000u; }
            ++g_smp_total[kind & 7];
            for (unsigned hsh = (ip * 2654435761u ^ caller * 40503u ^ kind) % SMP_SLOTS, tries = 0; tries < 64; ++tries, hsh = (hsh + 1) % SMP_SLOTS) {
                SmpRec* r = &g_smp[hsh];
                if (!r->n) { r->kind = kind; r->ip = ip; r->caller = caller; r->n = 1; break; }
                if (r->kind == kind && r->ip == ip && r->caller == caller) { ++r->n; break; }
            }
        }
    }
}
static int smp_cmp(const void* x, const void* y) { unsigned a = ((const SmpRec*)x)->n, b = ((const SmpRec*)y)->n; return a < b ? 1 : a > b ? -1 : 0; }
static void smp_report(void)
{
    static const char* names[8] = { "?", "prepare", "pre", "state", "solve", "finish", "?", "serial" };
    static SmpRec sorted[SMP_SLOTS]; static volatile LONG busy;
    if (!g_smp_on || _InterlockedCompareExchange(&busy, 1, 0)) return;
    memcpy(sorted, g_smp, sizeof(sorted));                            // the sampler keeps counting; a report is a snapshot
    qsort(sorted, SMP_SLOTS, sizeof(SmpRec), smp_cmp);
    for (int k = 1; k < 8; ++k) if (g_smp_total[k]) logf_("cloth: SAMPLES %s total %u", names[k], g_smp_total[k]);
    for (int i = 0; i < 70 && sorted[i].n; ++i) {
        SmpRec* r = &sorted[i];
        if (!(r->caller & 0x80000000u)) { logf_("cloth: SAMPLE %-7s %5u %5.1f%% core+0x%X", names[r->kind & 7], r->n, 100.0 * r->n / g_smp_total[r->kind & 7], r->ip); continue; }
        HMODULE m = NULL; char name[MAX_PATH] = "?"; const char* base = name;
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)(size_t)r->ip, &m) && m) {
            GetModuleFileNameA(m, name, sizeof(name)); for (const char* q = name; *q; ++q) if (*q == 92 || *q == 47) base = q + 1;
        }
        logf_("cloth: SAMPLE %-7s %5u %5.1f%% %s+0x%X called from core+0x%X", names[r->kind & 7], r->n, 100.0 * r->n / g_smp_total[r->kind & 7], base,
              m ? r->ip - (unsigned)(size_t)m : r->ip, r->caller & 0x7FFFFFFFu);
    }
    _InterlockedExchange(&busy, 0);
}

// the particles of a range, one call each, with the value planted before every call (see the notes at STATE_RESIDUE).  after[k]: what the particle
// left in the dword, STATE_SENT if nothing wrote it; inv[k]: what it started with; xr: what the triangle callback compared it against.
static void run_range(CTask* t)
{
    range_fn f = t->mark ? F_state_mark : F_state_plain; StateRange r; StateRange* pr = &r; void* cloth = t->cloth;
    unsigned cur = t->plant, got = 0, pv; unsigned* after = t->after; unsigned* inv = t->inv; unsigned* xr = t->xr; const unsigned char* snap = t->snap; int mark = t->mark;
    r.origin[0] = r.origin[1] = r.origin[2] = 0.0f; r.last_mesh = (unsigned)(mark - 1);
    if (g_split_sub) f = F_state_plain;
    for (unsigned k = t->first; k < t->end; ++k) {
        if (PARTICLE_SKIPPED(snap + (size_t)k * 0x80)) { after[k] = STATE_SENT; continue; }
        r.first = k; r.end = k + 1; inv[k] = cur; xr[2 * k] = 0xFFFFFFFFu; xr[2 * k + 1] = 0;
        pv = mark && !g_split_sub ? cur : STATE_SENT;                // no mesh: nothing reads the dword, the marker can go in up front
        t_xrec = mark ? &xr[2 * k] : NULL; t_in = cur; t_sub = g_split_sub;
        __asm {
            mov eax, pv
            mov [esp - STATE_RESIDUE], eax
            mov ecx, cloth
            mov eax, pr
            push eax
            call f
            mov eax, [esp - STATE_RESIDUE]
            mov got, eax
        }
        after[k] = got; if (got != STATE_SENT) cur = got;
    }
    t_xrec = NULL; t_sub = 0;
}

// ---- the compartment's broadphase-op recorder (2.8.1.33 addresses below; 2.8.1.51 has the same code, see q_install).  A cloth compartment keeps a grid of the cells its cloths cover; the finish phase of
// each cloth (core+0x17D1C1 / +0x17D1F0) reports cells that became empty or occupied to one recorder object per compartment (vtable core+0x322944:
// add = slot 1, core+0x1811A0, (key, 6-float box, extra), ret 0Ch; remove = slot 2, core+0x181310, (key, 6-float box), ret 8).  The recorder appends
// to a plain vector without a lock; the scene thread later applies the vector to its pair hash (core+0x180DC0).  Cloths finished side by side on
// several threads appended at the same time, entries were lost or torn, and a later "remove" found no entry: the access violation at core+0x125735
// (2026-11-09: about 6 of 14 threaded benchmark runs, none with the finish phases on one thread; a probe logged the overlapping appends).
// While a phase runs on several threads its recorder calls are therefore collected per task and replayed afterwards on the scene thread in the
// order of the serial loop (cloth order, then call order inside the cloth), so the recorder receives exactly the serial sequence.
// par_noclothqfix.txt turns this off (developers); par_clothqlog.txt logs who calls the recorder and any overlapping calls.
typedef struct QOp { unsigned long long order; void* self; unsigned op, key, extra; float box[6]; } QOp;
static __declspec(thread) int t_qkind;                 // cloth phase + 1 while this thread runs a cloth task
static __declspec(thread) CJob* t_qjob;                // the parallel job whose recorder calls this thread collects, or NULL
static __declspec(thread) unsigned t_qseq, t_qn;       // serial position of the running task, calls made by it so far
typedef void (__fastcall *qop_fn)(void* self, void* edx, void* a, void* b, void* c);
typedef void (__fastcall *qrem_fn)(void* self, void* edx, void* a, void* b);
static qop_fn g_q_add; static qrem_fn g_q_rem; static unsigned char* g_q_base; static int g_q_fix, g_q_log;
static CRITICAL_SECTION g_q_cs; static volatile LONG g_q_overflow;
static volatile LONG g_q_inflight, g_q_overlaps, g_q_nlog;
typedef struct QRec { unsigned caller, op, kind, worker; void* self; } QRec;
static QRec g_q_seen[256]; static volatile LONG g_q_nseen;
static void q_note(unsigned op, void* self, void* ret)
{
    unsigned caller = (unsigned)((unsigned char*)ret - g_q_base), kind = (unsigned)t_qkind, worker = t_lane != 0;
    LONG n = g_q_nseen;
    for (LONG i = 0; i < n && i < 256; ++i) { QRec* r = &g_q_seen[i]; if (r->caller == caller && r->op == op && r->kind == kind && r->worker == worker) return; }
    LONG k = _InterlockedIncrement(&g_q_nseen) - 1;
    if (k < 256) { QRec* r = &g_q_seen[k]; r->caller = caller; r->op = op; r->kind = kind; r->worker = worker; r->self = self; }
    static const char* kn[] = { "-", "prepare", "pre", "state", "solve", "finish" };
    logf_("cloth/qlog: %s from core+0x%X, thread %lu (%s), cloth phase %s, recorder %p", op ? "REMOVE" : "ADD", caller, GetCurrentThreadId(), worker ? "cloth helper" : "not a helper", kind < 6 ? kn[kind] : "?", self);
}
static void q_enter(unsigned op, void* self, void* ret)
{
    if (_InterlockedIncrement(&g_q_inflight) > 1 && _InterlockedIncrement(&g_q_overlaps) <= 40)
        logf_("cloth/qlog: OVERLAP - %s from core+0x%X on thread %lu (cloth phase %d, %s) while another append runs, recorder %p", op ? "REMOVE" : "ADD",
              (unsigned)((unsigned char*)ret - g_q_base), GetCurrentThreadId(), t_qkind - 1, t_lane ? "helper" : "not a helper", self);
    q_note(op, self, ret);
}
static void q_call(const QOp* o)
{
    if (o->op) g_q_rem(o->self, NULL, (void*)(size_t)o->key, (void*)o->box);
    else g_q_add(o->self, NULL, (void*)(size_t)o->key, (void*)o->box, (void*)(size_t)o->extra);
}
// a recorder call made by a task of a parallel phase: keep it for the replay
static int q_push(unsigned op, void* self, unsigned key, const float* box, unsigned extra)
{
    CJob* j = t_qjob; if (!j) return 0;
    QOp o; o.order = ((unsigned long long)t_qseq << 32) | t_qn++; o.self = self; o.op = op; o.key = key; o.extra = extra; memcpy(o.box, box, sizeof(o.box));
    LONG i = _InterlockedIncrement(&j->qn) - 1;
    if (i < j->qcap) { j->q[i] = o; return 1; }
    // more calls than the buffer holds: pass it on under a lock (no torn entries, but the order is the threads' order) and say so once
    EnterCriticalSection(&g_q_cs); q_call(&o); LeaveCriticalSection(&g_q_cs);
    if (_InterlockedIncrement(&g_q_overflow) == 1) logf_("cloth: broadphase-op buffer full (%ld calls) - extra calls were passed on in thread order", j->qcap);
    return 1;
}
static void __fastcall q_add_hook(void* self, void* edx, void* a, void* b, void* c)
{
    if (g_q_log) q_enter(0, self, _ReturnAddress());
    if (!q_push(0, self, (unsigned)(size_t)a, (const float*)b, (unsigned)(size_t)c)) g_q_add(self, edx, a, b, c);
    if (g_q_log) _InterlockedDecrement(&g_q_inflight);
}
static void __fastcall q_rem_hook(void* self, void* edx, void* a, void* b)
{
    if (g_q_log) q_enter(1, self, _ReturnAddress());
    if (!q_push(1, self, (unsigned)(size_t)a, (const float*)b, 0)) g_q_rem(self, edx, a, b);
    if (g_q_log) _InterlockedDecrement(&g_q_inflight);
}
static int cmp_qop(const void* a, const void* b) { unsigned long long x = ((const QOp*)a)->order, y = ((const QOp*)b)->order; return x < y ? -1 : x > y ? 1 : 0; }
// after the join, on the scene thread: the collected calls in serial order
static void q_replay(CJob* j)
{
    LONG n = j->qn; if (n > j->qcap) n = j->qcap;
    if (n > 1) qsort(j->q, (size_t)n, sizeof(QOp), cmp_qop);
    for (LONG i = 0; i < n; ++i) q_call(&j->q[i]);
    j->qn = 0;
}
// before a parallel phase opens: collect recorder calls if the hook is in
static void q_arm(CJob* j)
{
    j->qn = 0; j->qdefer = 0;
    if (!g_q_fix) return;
    if (!j->q) { j->q = (QOp*)malloc(sizeof(QOp) * 16384); j->qcap = j->q ? 16384 : 0; }
    j->qdefer = j->q != NULL;
}
// 2.8.1.33: slots core+0x322948 / +0x32294C -> core+0x1811A0 / +0x181310.  2.8.1.51 (same code): core+0x311520 / +0x311524 -> core+0x181B30 / +0x181CA0.
static void q_install(unsigned char* base, unsigned vt_rva, unsigned add_rva, unsigned rem_rva, int fix, int log)
{
    void** vt = (void**)(base + vt_rva);
    if (vt[0] != base + add_rva || vt[1] != base + rem_rva) { logf_("cloth: compartment broadphase-op recorder not recognised (%p %p) - its calls are not ordered", vt[0], vt[1]); return; }
    DWORD old; if (!VirtualProtect(vt, 8, PAGE_READWRITE, &old)) return;
    InitializeCriticalSection(&g_q_cs);
    g_q_base = base; g_q_add = (qop_fn)vt[0]; g_q_rem = (qrem_fn)vt[1]; g_q_fix = fix; g_q_log = log;
    vt[0] = (void*)q_add_hook; vt[1] = (void*)q_rem_hook;
    VirtualProtect(vt, 8, old, &old);
    logf_("cloth: compartment broadphase-op recorder (core+0x%X / +0x%X): %s%s", vt_rva, vt_rva + 4, fix ? "calls from parallel cloth tasks are replayed in serial order" : "NOT ordered (par_noclothqfix.txt)",
          log ? "; DEVELOPER LOG of its callers on (par_clothqlog.txt)" : "");
}

static void run_task(CTask* t, float dt)
{
    int smp = g_smp_on ? smp_slot() : 0; if (smp) g_smp_kind[smp] = t->kind + 1;
    int qk = t_qkind; t_qkind = t->kind + 1; t_qseq = t->seq; t_qn = 0;
    LARGE_INTEGER a, b; QueryPerformanceCounter(&a);
    switch (t->kind) {
    case K_PREPARE: F_prepare(t->cloth, NULL); break;
    case K_PRE:     F_pre(t->cloth, NULL, dt); break;
    case K_STATE:   if (t->end) {
                        run_range(t);
                    }
                    else F_state(t->cloth, NULL);
                    break;
    case K_SOLVE:   for (unsigned k = 0; k < t->count; ++k) F_solve(t->cloth, NULL, dt); break;
    case K_FINISH:  F_finish(t->cloth, NULL, dt); break;
    case NKIND:     city_cloth_step(t->seq, NULL, t->cloth, (float)t->cost); break; // City: native whole-cloth task, cost = its time step
    }
    QueryPerformanceCounter(&b); t->us = (double)(b.QuadPart - a.QuadPart) / g_cfreq_us;
    t->lane = t_lane; t_qkind = qk;
    if (smp) g_smp_kind[smp] = 0;
}

static void run_loop(CJob* j)
{
    void* pool = j->scratch; void* held = NULL;
    t_qjob = j->qdefer ? j : NULL;
    for (;;) {
        LONG i = _InterlockedIncrement(&j->next) - 1;
        if (i >= j->n) break;
        if (pool && !held) held = F_acquire(pool, NULL);
        run_task(&j->t[i], j->dt);
    }
    if (held) F_release(pool, NULL, held);
    t_qjob = NULL;
}

static DWORD WINAPI cworker_main(LPVOID p)
{
    CWorker* w = (CWorker*)p;
    t_lane = (unsigned)(w - g_w) + 1;
    for (;;) {
        WaitForSingleObject(g_sem, INFINITE);
        if (g_quit) break;
        for (int again = 1; again;) {
            again = 0;
            for (int i = 0; i < MAX_JOBS; ++i) {
                CJob* j = &g_jobs[i];
                if (!j->open) continue;
                _InterlockedIncrement(&j->refs);
                if (j->open && j->next < j->n && _InterlockedIncrement(&j->joined) <= j->max_helpers) {
                    { unsigned short cw = j->cw; unsigned csr = j->csr; __asm { fldcw cw } _mm_setcsr(csr); }   // same x87 / SSE mode as the thread that owns the scene
                    run_loop(j); again = 1;
                }
                if (_InterlockedDecrement(&j->refs) == 0 && !j->open) SetEvent(j->done);
            }
        }
    }
    return 0;
}

static void ensure_pool(int helpers)
{
    if (g_nw >= helpers || g_nw >= MAX_CW) return;
    while (_InterlockedCompareExchange(&g_pool_lock, 1, 0)) YieldProcessor();
    while (g_nw < helpers && g_nw < MAX_CW) {
        int i = g_nw;
        g_w[i].th = CreateThread(NULL, 1 << 20, cworker_main, &g_w[i], STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
        if (!g_w[i].th) break;                                      // no thread: stay with the helpers we have
        _InterlockedIncrement(&g_nw);
    }
    _InterlockedExchange(&g_pool_lock, 0);
}

static CJob* job_claim(void)
{
    for (int i = 0; i < MAX_JOBS; ++i) if (g_jobs[i].done && _InterlockedCompareExchange(&g_jobs[i].state, 1, 0) == 0) return &g_jobs[i];
    return NULL;
}

// ------------------------------------------------------------------------------------------------ what each cloth system cost last time
// One record per ClothSystem; a system is stepped by one thread at a time, so only slot ownership needs interlocked access.
#define LOAD_SLOTS 32
typedef struct SysLoad { void* volatile sys; volatile LONG stamp, known; volatile float work_us, ser_us, par_us; unsigned steps; int fresh; unsigned residue, sp_steps, sp_resume; float sp_cost_us, sp_whole_us; } SysLoad;   // last step's work, last serial wall, parallel wall (EMA)
static SysLoad g_load[LOAD_SLOTS]; static volatile LONG g_load_clock;
static SysLoad* sys_load(void* sys)
{
    LONG now = _InterlockedIncrement(&g_load_clock);
    SysLoad* victim = NULL;
    for (int i = 0; i < LOAD_SLOTS; ++i) {
        SysLoad* r = &g_load[i]; void* s = r->sys;
        if (s == sys) { r->stamp = now; return r; }
        if (!victim || (victim->sys && (!s || r->stamp - victim->stamp < 0))) victim = r;
    }
    void* seen = victim->sys;
    if (seen && now - victim->stamp < 4096) return NULL;           // all slots in recent use: this system is scheduled without a history
    if (_InterlockedCompareExchangePointer((void* volatile*)&victim->sys, sys, seen) != seen) return NULL;
    victim->known = 0; victim->work_us = victim->ser_us = victim->par_us = 0; victim->steps = 0; victim->fresh = 1; victim->residue = 0; victim->sp_steps = victim->sp_resume = 0; victim->sp_cost_us = victim->sp_whole_us = 0; victim->stamp = now;
    return victim;
}
// ------------------------------------------------------------------------------------------------ cost model (microseconds per work unit, per phase, learned from the measured task times)
static const double g_initial_unit[NKIND] = { 0.08, 0.15, 0.40, 0.15, 0.15 };
static int cmp_seq(const void* a, const void* b) { unsigned x = ((const CTask*)a)->seq, y = ((const CTask*)b)->seq; return x < y ? -1 : x > y ? 1 : 0; }
static int cmp_cost(const void* a, const void* b) { double x = ((const CTask*)a)->cost, y = ((const CTask*)b)->cost; return x < y ? 1 : x > y ? -1 : 0; }

static unsigned particles_of(unsigned char* c)
{
    unsigned char* b = *(unsigned char**)(c + CL_PARTICLES_BEGIN); unsigned char* e = *(unsigned char**)(c + CL_PARTICLES_END);
    return (b && e >= b) ? (unsigned)((e - b) >> 7) : 0;
}

// ---- adaptive helper count per phase: a phase that does not scale (e.g. allocator contention) gets fewer helpers.  Measure wall time per work unit for each helper
// count (EMA), probe best+1 / best-1 now and then, move to whichever is clearly (>3%) faster.
#define MAXH 31
#define MODEL_SCENES 16
typedef struct SceneCost {
    void* sys; void* owner; unsigned stamp, cloths, capacity, generation; int want;
    double unit_us[NKIND], eff[NKIND][MAXH + 1];
    int best[NKIND]; unsigned stepn[NKIND], phase_step[NKIND];
    ClothCost* cloth;
} SceneCost;
// A record is only used by the scene thread that steps its system; no worker modifies these records.
static SceneCost g_models[MODEL_SCENES], g_load_model[LOAD_SLOTS];   // model 0 learns per cloth system (g_load slot)
static volatile LONG g_model_lock;
static unsigned g_model_stamp;
static int g_model_mode = 0; // opt-in until representative workloads establish a gain: 0 legacy, 1 per scene, 2 per scene + per cloth
static void reset_learning(SceneCost* m)
{
    memcpy(m->unit_us, g_initial_unit, sizeof(g_initial_unit));
    memset(m->eff, 0, sizeof(m->eff)); memset(m->stepn, 0, sizeof(m->stepn));
    for (int k = 0; k < NKIND; ++k) m->best[k] = -1;
    ++m->generation;
}
static SceneCost* scene_cost(unsigned char* sys, unsigned char** C, unsigned n, int want)
{
    SceneCost* m = NULL; SceneCost* oldest = &g_models[0];
    for (int i = 0; i < MODEL_SCENES; ++i) {
        if (g_models[i].sys == sys) { m = &g_models[i]; break; }
        if (!g_models[i].sys || g_models[i].stamp < oldest->stamp) oldest = &g_models[i];
    }
    void* owner = *(void**)(sys + SYS_OWNER);
    if (!m) {
        m = oldest; free(m->cloth); memset(m, 0, sizeof(*m)); m->sys = sys;
    }
    int changed = m->owner != owner || m->cloths != n;
    if (m->capacity < n) {
        ClothCost* p = (ClothCost*)calloc(n, sizeof(ClothCost));
        if (!p) return NULL; // original simulation remains available on allocation failure
        free(m->cloth); m->cloth = p; m->capacity = n; changed = 1;
    }
    for (unsigned i = 0; i < n; ++i) {
        ClothCost* p = &m->cloth[i];
        unsigned char* b = *(unsigned char**)(C[i] + CL_PARTICLES_BEGIN);
        unsigned char* e = *(unsigned char**)(C[i] + CL_PARTICLES_END);
        if (p->cloth != C[i] || p->begin != b || p->end != e || m->owner != owner) {
            memset(p, 0, sizeof(*p)); p->cloth = C[i]; p->begin = b; p->end = e; changed = 1;
        }
    }
    if (changed || m->want != want) reset_learning(m);
    m->owner = owner; m->cloths = n; m->want = want; m->stamp = ++g_model_stamp;
    return m;
}
static const int g_cand[] = { 1, 2, 3, 4, 5, 6, 7, 8, 10, 12, 16, 20, 31 };
#define NCAND ((int)(sizeof(g_cand) / sizeof(g_cand[0])))
static int pick_helpers(SceneCost* m, int kind, int hmax)
{
    if (hmax <= 0) return 0;
    if (m->best[kind] < 0) m->best[kind] = hmax;
    int b = m->best[kind]; if (b > hmax) b = hmax;
    unsigned s = ++m->stepn[kind];
    // sweep over the candidate helper counts at the start (3 rounds) and again for 2 rounds every 2000 calls; in between probe best+-1
    if (s <= 3u * NCAND || (s % 2000u) < 2u * NCAND) { int c = g_cand[(s - 1) % NCAND]; return c > hmax ? hmax : c; }
    if (s % 16 == 0 && b + 1 <= hmax) return b + 1;
    if (s % 16 == 8 && b - 1 >= 0) return b - 1;
    return b;
}
static void record_eff(SceneCost* m, int kind, int h, int hmax, double wall_us, double units)
{
    if (units <= 0 || h < 0 || h > MAXH) return;
    double e = wall_us / units; m->eff[kind][h] = m->eff[kind][h] > 0 ? 0.85 * m->eff[kind][h] + 0.15 * e : e;
    int bi = m->best[kind] < 0 ? h : m->best[kind]; if (g_model_mode && bi > hmax) bi = hmax;
    double bv = m->eff[kind][bi] > 0 ? m->eff[kind][bi] : 1e300;
    for (int k = 0; k <= (g_model_mode ? hmax : MAXH); ++k) if (m->eff[kind][k] > 0 && m->eff[kind][k] < bv * 0.97) { bv = m->eff[kind][k]; bi = k; }
    m->best[kind] = bi;
}

static unsigned task_particles(const CTask* t) { return t->end ? t->end - t->first : particles_of(t->cloth); }

// executes the tasks of one phase; parallel when worthwhile.  Returns wall microseconds.
static double run_phase(SceneCost* m, int kind, CTask* t, int n, float dt, int want, double min_us, int* was_parallel, void* scratch)
{
    *was_parallel = 0;
    unsigned step = ++m->phase_step[kind];
    if (n <= 0) return 0.0;
    double pred = 0; for (int i = 0; i < n; ++i) {
        ClothCost* p = t[i].history; double unit = m->unit_us[kind];
        if (g_model_mode == 2 && p && p->unit_us[kind] > 0 && step - p->last[kind] <= 40) unit = p->unit_us[kind];
        t[i].cost = (double)task_particles(&t[i]) * (t[i].count ? t[i].count : 1) * unit; pred += t[i].cost;
    }
    LARGE_INTEGER a, b; QueryPerformanceCounter(&a);
    CJob local; CJob* j = &local; local.qdefer = 0; local.q = NULL; local.qcap = 0; local.qn = 0;
    if (kind != K_STATE && kind != NKIND) for (int i = 0; i < n; ++i) t[i].seq = (unsigned)i;   // serial position for the recorder replay (phase 3 and City's tasks set their own)
    int hmax = want - 1; if (hmax > n - 1) hmax = n - 1; if (hmax > MAX_CW) hmax = MAX_CW;
    int helpers = (pred >= min_us && g_sem && !(g_serial_kinds & (1u << kind))) ? pick_helpers(m, kind, hmax) : 0;
    double units0 = 0; for (int i = 0; i < n; ++i) units0 += (double)task_particles(&t[i]) * (t[i].count ? t[i].count : 1);
    int used_h = 0;
    double wait_us = 0;
    if (helpers >= 1) { ensure_pool(helpers); if (helpers > g_nw) helpers = g_nw; }
    if (helpers >= 1) { j = job_claim(); if (!j) { j = &local; helpers = 0; } }      // every slot taken: this phase runs on the scene thread
    j->t = t; j->n = n; j->next = 0; j->dt = dt; j->scratch = scratch;
    { unsigned short cw; __asm { fnstcw cw } j->cw = cw; j->csr = _mm_getcsr(); }
    if (helpers >= 1) {
        qsort(t, n, sizeof(CTask), cmp_cost);                       // heaviest first
        j->joined = 0; j->max_helpers = helpers;
        q_arm(j);
        if (_InterlockedIncrement(&g_open_jobs) > 1) t_shared = 1;
        _InterlockedExchange(&j->open, 1);
        ReleaseSemaphore(g_sem, helpers, NULL);
        run_loop(j);
        LARGE_INTEGER tw; if (g_bench_on) QueryPerformanceCounter(&tw);
        _InterlockedExchange(&j->open, 0);
        while (j->refs) WaitForSingleObject(j->done, INFINITE);     // a stale signal only costs one more look
        if (g_bench_on) { LARGE_INTEGER te; QueryPerformanceCounter(&te); wait_us = (double)(te.QuadPart - tw.QuadPart) / g_cfreq_us; }
        _InterlockedDecrement(&g_open_jobs);
        if (j->qdefer) { q_replay(j); j->qdefer = 0; }              // the recorder calls of this phase, in the serial loop's order
        used_h = j->joined < helpers ? (int)j->joined : helpers;    // helpers busy with another system's job may not have come
        _InterlockedExchange(&j->state, 0);
        *was_parallel = used_h > 0;
    } else {
        run_loop(j);                                                // original order, this thread
    }
    QueryPerformanceCounter(&b);
    record_eff(m, kind, used_h, hmax, (double)(b.QuadPart - a.QuadPart) / g_cfreq_us, units0);
    // learn: units = particles x iterations; unit_us = sum of task times / sum of units
    double us = 0, units = 0; for (int i = 0; i < n; ++i) {
        double u = (double)task_particles(&t[i]) * (t[i].count ? t[i].count : 1);
        us += t[i].us; units += u;
        if (g_model_mode == 2 && t[i].history && u > 0 && t[i].us > 0) {
            ClothCost* p = t[i].history; double sample = t[i].us / u;
            p->unit_us[kind] = p->unit_us[kind] > 0 && step - p->last[kind] <= 40 ? 0.8 * p->unit_us[kind] + 0.2 * sample : sample;
            p->last[kind] = step;
        }
    }
    if (units > 0 && us > 0) m->unit_us[kind] = 0.9 * m->unit_us[kind] + 0.1 * (us / units);
    t_work_us += us;
    if (g_smp_on) for (int i = 0; i < n; ++i) dbg_add(t[i].cloth, kind, t[i].us);
    if (g_clive) {
        t_tasks += n;
        if ((unsigned)used_h > t_helpers) t_helpers = (unsigned)used_h;
        for (int i = 0; i < n; ++i) { if (t[i].us > t_slowest_us) t_slowest_us = t[i].us; t_lane_us[t[i].lane & 31] += t[i].us; }
    }
    if (g_bench_on) {
        double slowest = 0; for (int i = 0; i < n; ++i) if (t[i].us > slowest) slowest = t[i].us;
        par_bench_phase(kind, n, used_h, (double)(b.QuadPart - a.QuadPart) / g_cfreq_us, us, wait_us, slowest);
    }
    return (double)(b.QuadPart - a.QuadPart) / g_cfreq_us;
}

// ------------------------------------------------------------------------------------------------ profiler zone push / pop exactly like the original function
// 2.8.1 inlines these operations. Its context has 56-byte records, a sentinel
// final record and a parent stack. Only the calling scene thread updates it.
static void zone281(unsigned char* ctx, unsigned id, int push)
{
    unsigned char* b = *(unsigned char**)(ctx + 4), *e = *(unsigned char**)(ctx + 8);
    if (e <= b || (unsigned)(e - b) / 56 <= id + 1) return;
    unsigned char* rec = *(unsigned char**)(ctx + 0x48) + id * 56;
    if (!*(unsigned*)rec) return;
    unsigned** stack = (unsigned**)(ctx + 0x4C);
    if (push) {
        if (!*(unsigned*)(rec + 8)) {
            *(unsigned*)(rec + 0x30) = (*(unsigned*)(ctx + 0x54))++;
            *(unsigned*)(rec + 0x20) = *(unsigned*)(ctx + 0x50);
            *(unsigned*)(rec + 4) = **stack;
        } else if (*(unsigned*)(rec + 4) != **stack) *(unsigned*)(rec + 4) = 0xFFFFFFFFu;
        ++*(unsigned*)(ctx + 0x50); ++*stack; **stack = id;
        QueryPerformanceCounter((LARGE_INTEGER*)(rec + 0x28));
    } else {
        LARGE_INTEGER now; QueryPerformanceCounter(&now);
        unsigned long long elapsed = (unsigned long long)now.QuadPart - *(unsigned long long*)(rec + 0x28);
        *(unsigned long long*)(rec + 0x28) = elapsed;
        --*(unsigned*)(ctx + 0x50); ++*(unsigned*)(rec + 8);
        *(unsigned long long*)(rec + 0x10) += elapsed;
        --*stack;
        unsigned char* parent = *(unsigned char**)(ctx + 0x48) + **stack * 56;
        *(unsigned long long*)(parent + 0x18) += elapsed;
    }
}

static void zone(unsigned char* sys, int ph, int push)
{
    unsigned char* owner = *(unsigned char**)(sys + SYS_OWNER);
    unsigned char* P = *(unsigned char**)(owner + OWNER_PROF);
    void* ctx = TlsGetValue(*(DWORD*)(P + PROF_TLS)); if (!ctx) ctx = F_ctx(P, NULL);
    if (g_cc->layout->inline_zones) zone281((unsigned char*)ctx, g_zone[ph].zid, push);
    else (push ? F_zpush : F_zpop)(ctx, NULL, g_zone[ph].zid);
    void* prof = *(void**)(g_cbase + g_cc->g_prof);
    unsigned short id = *(unsigned short*)(*(unsigned char**)P + g_zone[ph].name);
    (push ? F_epush : F_epop)(prof, NULL, id, 0);
}

static unsigned vcall(unsigned char* c, unsigned off) { void** vt = *(void***)c; return ((vget_fn)vt[off / 4])(c, NULL); }

// Mafia II preview. The internal virtual setter/getter are byte-verified
// in the exact 2010 core; the native fixture checks their whole-step behavior.
static int g_mafia_on,g_mafia_fixture,g_mafia_active,g_mafia_benchmark;
// Shared cosmetic iteration controller; the ABI remains specific to each core.
static unsigned g_budget_set_slot=41,g_budget_set_rva=0xCD30,g_budget_get_rva=0xCD40;
static const char* g_budget_tag="mafia";
static LONG g_mafia_lock;
static MafiaClothPolicy g_mafia_policy;
static unsigned g_mafia_frames,g_mafia_calls;
static float g_mafia_fraction=.7f;
static int g_mafia_was_fixed;
static int g_mafia_motion_on=0;
static volatile LONG g_mafia_motion_epoch=1;
typedef struct MafiaMotionEntry {
    volatile LONG busy;unsigned char *cloth,*begin,*end;
    unsigned epoch,authored;DWORD stamp;MafiaClothMotion policy;float positions[16][3];
} MafiaMotionEntry;
static MafiaMotionEntry g_mafia_motion[512];
__declspec(align(8)) static volatile LONG64 g_mafia_quiet_steps,g_mafia_motion_restores;
static int mafia_cloth_quiet(unsigned char* cloth,float dt,unsigned authored) {
    if(!g_mafia_motion_on)return 0;
    unsigned char* begin=*(unsigned char**)(cloth+CL_PARTICLES_BEGIN),*end=*(unsigned char**)(cloth+CL_PARTICLES_END);
    if(!begin || end<=begin || (end-begin)%128 || (end-begin)/128>65536)return 0;
    unsigned count=(unsigned)(end-begin)/128;
    unsigned base=(((unsigned)(size_t)cloth>>4)*2654435761u)%128*4;
    DWORD now=GetTickCount();unsigned generation=(unsigned)_InterlockedCompareExchange(&g_mafia_motion_epoch,0,0);
    MafiaMotionEntry* entry=NULL;unsigned victim=base;DWORD oldest=0;
    for(unsigned i=base;i<base+4;++i) {
        if(g_mafia_motion[i].cloth==cloth){victim=i;break;}
        DWORD age=now-g_mafia_motion[i].stamp;if(!g_mafia_motion[i].cloth || age>=oldest){oldest=age;victim=i;}
    }
    entry=&g_mafia_motion[victim];if(_InterlockedCompareExchange(&entry->busy,1,0))return 0;
    int same=entry->cloth==cloth && entry->begin==begin && entry->end==end &&
             entry->epoch==generation && entry->authored==authored && now-entry->stamp<250;
    if(!same)mafia_motion_reset(&entry->policy);
    float maximum=0;int valid=same;
    for(unsigned i=0;i<16;++i) {
        float* p=(float*)(begin+(size_t)(i*(count-1)/15)*128);float delta=0;
        for(unsigned axis=0;axis<3;++axis) {
            if(!_finite(p[axis]))valid=0;
            float d=p[axis]-entry->positions[i][axis];delta+=d*d;entry->positions[i][axis]=p[axis];
        }
        if(delta>maximum)maximum=delta;
    }
    int wasQuiet=entry->policy.quiet>=1.f;
    int quiet=mafia_motion_observe(&entry->policy,dt,maximum,valid);
    if(quiet)InterlockedIncrement64(&g_mafia_quiet_steps);
    else if(wasQuiet)InterlockedIncrement64(&g_mafia_motion_restores);
    entry->cloth=cloth;entry->begin=begin;entry->end=end;entry->authored=authored;
    entry->epoch=generation;entry->stamp=now;_InterlockedExchange(&entry->busy,0);return quiet;
}
typedef void (__fastcall *mafia_set_fn)(void*,void*,unsigned);
static void mafia_set(unsigned char* cloth,unsigned n) { ((mafia_set_fn)(*(void***)cloth)[g_budget_set_slot])(cloth,NULL,n); }
static float mafia_fraction(void) {
    ParCtl* c=g_ctl;
    if(_InterlockedCompareExchange(&g_mafia_lock,1,0)) return g_mafia_fraction;
    int active=c->enabled && c->effects_mode==1;
    if(!active) {
        if(g_mafia_active)_InterlockedIncrement(&g_mafia_motion_epoch);
        mafia_policy_reset(&g_mafia_policy); g_mafia_active=0; g_mafia_frames=c->frames_total;
    } else if(par_budget_fixed(c)) {                                       // fixed budget (panel setting or a benchmark's lock): the same work on every PC, no frame-time input
        g_mafia_active=1; g_mafia_was_fixed=1;
        mafia_policy_reset(&g_mafia_policy); g_mafia_policy.fraction=par_budget_fixed(c)/100.f; g_mafia_frames=c->frames_total;
    } else {
        if(!g_mafia_active || g_mafia_was_fixed) { mafia_policy_reset(&g_mafia_policy); g_mafia_frames=c->frames_total; g_mafia_active=1; g_mafia_was_fixed=0; }
        unsigned total=c->frames_total,delta=total-g_mafia_frames;
        float target_ms=1000.f/par_budget_fps(c);
        // Frame times of a game behind another program are not its real ones (it may be throttled), except in background mode (par_bg.c), which
        // keeps it rendering as if it were in front: test scenes and benchmarks start games that way, and their adaptive budget saw no frames.
        DWORD pid=0; GetWindowThreadProcessId(GetForegroundWindow(),&pid);
        if(!g_mafia_fixture && !g_mafia_benchmark && !par_bg_on() && pid!=GetCurrentProcessId()) mafia_policy_discard(&g_mafia_policy);
        else if(delta<=PARCTL_FRAMES) {
            unsigned first=delta>64?total-64:g_mafia_frames;
            for(unsigned i=first;i!=total;++i) mafia_policy_observe_target(&g_mafia_policy,c->frames[i%PARCTL_FRAMES].ms,target_ms);
        } else mafia_policy_discard(&g_mafia_policy);
        g_mafia_frames=total;
    }
    if(active) {                                                            // log each change of the budget in force
        static unsigned logged=0xFFFFFFFFu; unsigned now=par_budget_fixed(c)?par_budget_fixed(c)|(c->budget_bench?0x1000u:0):0x10000u|par_budget_fps(c);
        if(now!=logged) { logged=now;
            if(now&0x10000u) logf_("par/%s: cloth budget adaptive toward %u FPS (40-85%% of authored iterations)",g_budget_tag,now&0xFFFu);
            else logf_("par/%s: cloth budget fixed at %u%% of authored iterations%s",g_budget_tag,now&0xFFFu,now&0x1000u?" (benchmark)":""); }
    }
    g_mafia_fraction=g_mafia_policy.fraction;
    c->effects_status=active?2:1; c->effects_multiplier=active?g_mafia_fraction:1;
    c->effects_active_caps=active?c->effects_caps:0;
    c->effects_smoothed_frame_ms=g_mafia_policy.frame_ms;
    float result=g_mafia_fraction;
    _InterlockedExchange(&g_mafia_lock,0); return result;
}

// Arkham City's 2.8.4 core has its own per-cloth task scheduler. Its per-cloth
// function takes the vector index in ECX and (system, dt) on the stack. Keep
// that scheduler and all contact/attachment work intact; temporarily lower the
// authored iteration count for exactly one native call and always restore it.
typedef void (__fastcall *city_cloth_step_fn)(unsigned, void*, void*, float);
static city_cloth_step_fn g_city_step;
static unsigned char* g_city_core;
static volatile LONG g_city_changes;
typedef void (__stdcall *city_system_fn)(void*, float);
static city_system_fn g_city_serial, g_city_finish;
static volatile LONG g_city_parallel_steps;
// Called only during installation, before any worker can be started.
static void city_pool_install_cleanup(void)
{
    for (int i = 0; i < MAX_JOBS; ++i) if (g_jobs[i].done) { CloseHandle(g_jobs[i].done); g_jobs[i].done = NULL; }
    if (g_sem) { CloseHandle(g_sem); g_sem = NULL; }
}
static void __fastcall city_cloth_step(unsigned index, void* edx, void* system, float dt)
{
    float fraction = mafia_fraction();
    if (!g_ctl->enabled || g_ctl->effects_mode != 1 || !system) { g_city_step(index, edx, system, dt); return; }
    unsigned char** begin = *(unsigned char***)((unsigned char*)system + 0x14);
    unsigned char** end = *(unsigned char***)((unsigned char*)system + 0x18);
    if (!begin || !end || end < begin || (unsigned)(end - begin) > 2048 || index >= (unsigned)(end - begin) || !begin[index]) {
        g_city_step(index, edx, system, dt); return;
    }
    unsigned char* cloth = begin[index]; void** vt = *(void***)cloth;
    if (!vt || vt[0xA4 / 4] != g_city_core + 0x2D70 || vt[0xA8 / 4] != g_city_core + 0x2D80) {
        g_city_step(index, edx, system, dt); return;
    }
    typedef unsigned (__fastcall *get_iterations_fn)(void*, void*);
    typedef void (__fastcall *set_iterations_fn)(void*, void*, unsigned);
    unsigned original = ((get_iterations_fn)vt[0xA8 / 4])(cloth, NULL);
    unsigned budget = mafia_policy_iterations(original, fraction);
    if (original == budget) { g_city_step(index, edx, system, dt); return; }
    ((set_iterations_fn)vt[0xA4 / 4])(cloth, NULL, budget);
    __try { g_city_step(index, edx, system, dt); }
    __finally { ((set_iterations_fn)vt[0xA4 / 4])(cloth, NULL, original); }
    LONG changes = _InterlockedIncrement(&g_city_changes);
    if (changes == 1 || changes % 1000 == 0) logf_("par/city: cloth budget %u -> %u; authored value restored (%ld calls)", original, budget, changes);
}

// The core's serial dispatcher (0x1C1280) calls one native task per cloth and then the finish stage (0x1C1000: IntegrateTimeStep per cloth). Its own scheduler
// path runs the same tasks on threads; the game's scene has none, so this dispatcher hands them to the cloth workers (on by default since 2026-11-12,
// par_nocityclothpool.txt turns it off). In the benchmark's cloth stretch the tasks are 7 ms per frame: contact generation, self collision and the solver.
//
// Mode 3 only, "half rate": a cloth is stepped every other frame with the two frames' time added up, alternating by cloth index so each frame carries half
// of them. A cloth that is left out skips its task and its IntegrateTimeStep, which is what the core itself does for a cloth flagged NX_CLF_STATIC, and its
// mesh output keeps the previous state. Only while the frame rate is high enough (CITY_HALF_ON_DT / CITY_HALF_OFF_DT: a cloth then still moves at about 18 Hz or more); a cloth that owes
// time always runs. This changes cloth motion (larger steps, half the update rate); par_nocityclothhalf.txt turns it off.
#define CITY_MAX_CLOTHS 128
#define CITY_HALF_ON_DT 0.022f        // half rate starts at 45 FPS or more ...
#define CITY_HALF_OFF_DT 0.028f       // ... and ends under 36 FPS, so a frame rate near one limit does not switch it every few frames
typedef struct CityRate {
    struct CityRate* next;
    void* system;
    unsigned n, step;
    int half;
    unsigned char* cloth[CITY_MAX_CLOTHS];
    float carry[CITY_MAX_CLOTHS];
} CityRate;
static CityRate* g_city_rates;
static SRWLOCK g_city_rate_lock = SRWLOCK_INIT;
typedef void (__fastcall *city_destroy_fn)(void*, void*);
static city_destroy_fn g_city_destroy;
static int g_city_half_ok;
static volatile LONG g_city_half_steps, g_city_half_skips, g_city_half_logged, g_city_half_state = -1;
typedef unsigned (__fastcall *city_flags_fn)(void*, void*);
static void city_integrate(unsigned char* cloth, float dt)                 // core 0x1DE560: eax = cloth, dt on the stack, callee cleans
{
    void* fn = g_city_core + 0x1DE560;
    __asm {
        push ecx
        fld dt
        fstp dword ptr [esp]
        mov eax, cloth
        call fn
    }
}
// PhysX serializes stepping and destruction of a given system. The lock
// protects the list while different scenes step or are destroyed concurrently.
static CityRate* city_rate_of(void* system, int create)
{
    AcquireSRWLockExclusive(&g_city_rate_lock);
    CityRate* rate = g_city_rates;
    while (rate && rate->system != system) rate = rate->next;
    if (!rate && create) {
        rate = (CityRate*)calloc(1, sizeof(*rate));
        if (rate) {
            rate->system = system;
            rate->next = g_city_rates;
            g_city_rates = rate;
        }
    }
    ReleaseSRWLockExclusive(&g_city_rate_lock);
    return rate;
}
static void city_forget_rate(void* system)
{
    AcquireSRWLockExclusive(&g_city_rate_lock);
    CityRate** link = &g_city_rates;
    while (*link && (*link)->system != system) link = &(*link)->next;
    CityRate* rate = *link;
    if (rate) *link = rate->next;
    ReleaseSRWLockExclusive(&g_city_rate_lock);
    free(rate);
}
static void __fastcall city_cloth_destroy(void* system, void* edx)
{
    city_forget_rate(system);
    g_city_destroy(system, edx);
}
static int city_install_cloth_destroy(unsigned char* base)
{
    // The ClothSystem destructor, also called by its deleting destructor.
    // The first five bytes are three pushes and mov esi,ecx.
    static const unsigned char signature[] = { 0x53, 0x55, 0x56, 0x8B, 0xF1 };
    unsigned char* target = base + 0x1C0B70;
    if (memcmp(target, signature, sizeof signature)) return 0;
    unsigned char* tramp = (unsigned char*)VirtualAlloc(NULL, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!tramp) return 0;
    DWORD old, ignored;
    if (!VirtualProtect(target, sizeof signature, PAGE_EXECUTE_READWRITE, &old)) {
        VirtualFree(tramp, 0, MEM_RELEASE);
        return 0;
    }
    memcpy(tramp, target, sizeof signature);
    tramp[5] = 0xE9; *(int*)(tramp + 6) = (int)(target + 5 - (tramp + 10));
    g_city_destroy = (city_destroy_fn)tramp;
    target[0] = 0xE9; *(int*)(target + 1) = (int)((unsigned char*)city_cloth_destroy - (target + 5));
    VirtualProtect(target, sizeof signature, old, &ignored);
    FlushInstructionCache(GetCurrentProcess(), target, sizeof signature);
    return 1;
}
static void city_dispatch_serial(void* system, float dt)
{
    // Native dispatch takes a normal step. Drop deferred state so a later
    // compatible dispatch cannot apply it after intervening native steps.
    if (system && g_city_half_ok) city_forget_rate(system);
    g_city_serial(system, dt);
}
static void __stdcall city_cloth_dispatch(void* system, float dt)
{
    if (!g_ctl->enabled || !system || !g_sem) { city_dispatch_serial(system, dt); return; }
    unsigned char** begin = *(unsigned char***)((unsigned char*)system + 0x14);
    unsigned char** end = *(unsigned char***)((unsigned char*)system + 0x18);
    if (!begin || !end || end <= begin || (unsigned)(end - begin) > CITY_MAX_CLOTHS) { city_dispatch_serial(system, dt); return; }
    unsigned n = (unsigned)(end - begin);
    for (unsigned i = 0; i < n; ++i) {
        if (!begin[i] || !*(void***)begin[i] || (*(void***)begin[i])[0xA8 / 4] != g_city_core + 0x2D80) { city_dispatch_serial(system, dt); return; }
        for (unsigned k = 0; k < i; ++k) if (begin[k] == begin[i]) { city_dispatch_serial(system, dt); return; }
    }
    // ---- which cloths run this step, and with which time step
    float step_dt[CITY_MAX_CLOTHS]; unsigned char run[CITY_MAX_CLOTHS]; unsigned nrun = n, changed = 0;
    for (unsigned i = 0; i < n; ++i) { step_dt[i] = dt; run[i] = 1; }
    int wants_half = g_city_half_ok && g_ctl->effects_mode == 1 && dt > 0;
    CityRate* r = g_city_half_ok ? city_rate_of(system, wants_half && dt <= CITY_HALF_ON_DT) : NULL;
    int half = r && wants_half && dt <= (r->half ? CITY_HALF_OFF_DT : CITY_HALF_ON_DT);
    if (r) r->half = half;
    if (r) {
        float carry[CITY_MAX_CLOTHS];
        for (unsigned i = 0; i < n; ++i) {                                 // the time a cloth still owes, by cloth (the vector's order can change)
            carry[i] = 0;
            if (i < r->n && r->cloth[i] == begin[i]) carry[i] = r->carry[i];
            else for (unsigned k = 0; k < r->n; ++k) if (r->cloth[k] == begin[i]) { carry[i] = r->carry[k]; break; }
        }
        ++r->step;
        for (unsigned i = 0; i < n; ++i) {
            unsigned char* cloth = begin[i]; void** vt = *(void***)cloth;
            int idle = vt[0x18C / 4] != g_city_core + 0x2E970 || (((city_flags_fn)vt[0x18C / 4])(cloth, NULL) & 2) || *(float*)(cloth + 0x84) <= 0;   // static or asleep: the core's own early outs
            if (carry[i] > 0) { step_dt[i] = dt + carry[i]; carry[i] = 0; changed = 1; }
            else if (half && !idle && ((r->step + i) & 1)) { run[i] = 0; carry[i] = dt; --nrun; changed = 1; }
            r->cloth[i] = cloth; r->carry[i] = carry[i];
        }
        r->n = n;
        if (!half) city_forget_rate(system);
    }
    if (g_city_half_ok) {
        LONG state = half ? 1 : 0;
        if (_InterlockedExchange(&g_city_half_state, state) != state && _InterlockedIncrement(&g_city_half_logged) <= 40)
            logf_("par/city: half-rate cloth %s (step %.1f ms, %u cloths)", half ? "active" : "off", dt * 1000.0f, n);
        if (half) { _InterlockedIncrement(&g_city_half_steps); _InterlockedExchangeAdd(&g_city_half_skips, (LONG)(n - nrun)); }
    }
    // ---- the tasks: on the workers when there are at least two
    int helpers = (int)g_ctl->threads - 1;
    if (helpers > (int)nrun - 1) helpers = (int)nrun - 1;
    if (helpers > MAX_CW) helpers = MAX_CW;
    CJob* j = NULL; CTask* tasks = NULL;
    if (helpers >= 1) { ensure_pool(helpers); if (helpers > g_nw) helpers = g_nw; }
    if (helpers >= 1) { j = job_claim(); tasks = j ? (CTask*)calloc(nrun, sizeof(CTask)) : NULL; if (j && !tasks) { _InterlockedExchange(&j->state, 0); j = NULL; } }
    if (j) {
        unsigned m = 0;
        for (unsigned i = 0; i < n; ++i) if (run[i]) { tasks[m].cloth = (unsigned char*)system; tasks[m].kind = NKIND; tasks[m].seq = i; tasks[m].cost = step_dt[i]; ++m; }
        j->t = tasks; j->n = (int)nrun; j->next = 0; j->dt = dt; j->scratch = NULL;
        { unsigned short cw; __asm { fnstcw cw } j->cw = cw; j->csr = _mm_getcsr(); }
        j->joined = 0; j->max_helpers = helpers;
        _InterlockedExchange(&j->open, 1); ReleaseSemaphore(g_sem, helpers, NULL);
        run_loop(j); _InterlockedExchange(&j->open, 0);
        while (j->refs) WaitForSingleObject(j->done, INFINITE);
        LONG joined = j->joined; _InterlockedExchange(&j->state, 0); free(tasks);
        if (joined) { LONG steps = _InterlockedIncrement(&g_city_parallel_steps); if (steps == 1) logf_("par/city: cloth tasks ran on worker threads"); }
    } else {
        for (unsigned i = 0; i < n; ++i) if (run[i]) city_cloth_step(i, NULL, system, step_dt[i]);
    }
    // ---- finish: the core's own loop unless a cloth was left out or has another time step
    if (!changed) { g_city_finish(system, dt); return; }
    for (unsigned i = 0; i < n; ++i) {
        unsigned char* cloth = begin[i];
        if (!run[i] || (((city_flags_fn)(*(void***)cloth)[0x18C / 4])(cloth, NULL) & 2)) continue;
        city_integrate(cloth, step_dt[i]);
    }
}
void par_city_cloth_budget_install(unsigned char* base)
{
    static const unsigned char entry[] = { 0x83, 0xEC, 0x18, 0x53, 0x55 };
    static const unsigned char setter[] = { 0x8B, 0x44, 0x24, 0x04, 0x89, 0x41, 0x74, 0xC2, 0x04, 0x00 };
    static const unsigned char getter[] = { 0x8B, 0x41, 0x74, 0xC3 };
    char exe[MAX_PATH], test[8]; GetModuleFileNameA(NULL, exe, sizeof exe);
    const char* name = strrchr(exe, '\\'); name = name ? name + 1 : exe;
    int fixture = !_stricmp(name, "minisim.exe") && GetEnvironmentVariableA("PXPAR_CITY_CLOTH_TEST", test, sizeof test) && test[0] == '1';
    int identity = fixture || (!_stricmp(name, "BatmanAC.exe") && par_core_file_matches(GetModuleHandleA(NULL), 21135688, 0xA559ADA8u));
    if (!identity || !par_core_file_matches((HMODULE)base, 3569000, 0x0048B81Fu) ||
        memcmp(base + 0x1C10D0, entry, sizeof entry) || memcmp(base + 0x2D70, setter, sizeof setter) || memcmp(base + 0x2D80, getter, sizeof getter)) return;
    unsigned char* tramp = (unsigned char*)VirtualAlloc(NULL, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!tramp) { logf_("par/city: cloth budget trampoline allocation failed"); return; }
    memcpy(tramp, base + 0x1C10D0, sizeof entry);
    tramp[sizeof entry] = 0xE9; *(int*)(tramp + sizeof entry + 1) = (int)((base + 0x1C10D0 + sizeof entry) - (tramp + sizeof entry + 5));
    DWORD old, ignored; unsigned char* target = base + 0x1C10D0;
    if (!VirtualProtect(target, sizeof entry, PAGE_EXECUTE_READWRITE, &old)) { VirtualFree(tramp, 0, MEM_RELEASE); logf_("par/city: cloth budget protection failed"); return; }
    g_city_step = (city_cloth_step_fn)tramp; g_city_core = base;
    target[0] = 0xE9; *(int*)(target + 1) = (int)((unsigned char*)city_cloth_step - (target + 5));
    VirtualProtect(target, sizeof entry, old, &ignored); FlushInstructionCache(GetCurrentProcess(), target, sizeof entry);
    g_mafia_fixture = fixture; g_budget_tag = "city"; mafia_policy_reset(&g_mafia_policy);
    g_ctl->effects_schema = PC_EFFECTS_SCHEMA; g_ctl->effects_backend = PC_EFFECT_BACKEND_CPU;
    g_ctl->effects_caps = PC_EFFECT_CAP_CLOTH | PC_EFFECT_CAP_ADAPTIVE | PC_EFFECT_CAP_CPU_PHYSX;
    g_ctl->effects_status = 1; g_ctl->effects_multiplier = 1;
    if (fixture && GetEnvironmentVariableA("PXPAR_CITY_CLOTH_MODE", test, sizeof test) && test[0] == '1') { g_ctl->enabled = 1; g_ctl->effects_mode = 1; g_ctl->budget_mode = 1; g_ctl->budget_fixed = 70; }
    logf_("par/city: adaptive cloth budget ready; native scheduler and authored iterations retained");
    char cityPoolPath[MAX_PATH * 2]; snprintf(cityPoolPath, sizeof cityPoolPath, "%spar_nocityclothpool.txt", g_ctl->dir);
    if (!(GetEnvironmentVariableA("PXPAR_CITY_CLOTH_POOL", test, sizeof test) && test[0] == '0') && GetFileAttributesA(cityPoolPath) == INVALID_FILE_ATTRIBUTES) {
        static const unsigned char serial[] = { 0x53, 0x8B, 0x5C, 0x24, 0x08 };
        static const unsigned char finish[] = { 0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF8, 0x83, 0xEC, 0x0C };
        if (memcmp(base + 0x1C1280, serial, sizeof serial) || memcmp(base + 0x1C1000, finish, sizeof finish)) { logf_("par/city: cloth dispatcher signature mismatch"); return; }
        unsigned char* serialTramp = (unsigned char*)VirtualAlloc(NULL, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
        if (!serialTramp) return;
        g_sem = CreateSemaphoreA(NULL, 0, 0x7FFFFFFF, NULL);
        unsigned jobsReady = 0;
        for (int i = 0; i < MAX_JOBS; ++i) { g_jobs[i].done = CreateEventA(NULL, FALSE, FALSE, NULL); if (g_jobs[i].done) ++jobsReady; }
        LARGE_INTEGER frequency; QueryPerformanceFrequency(&frequency); g_cfreq_us = (double)frequency.QuadPart / 1e6;
        if (!g_sem || !jobsReady) { city_pool_install_cleanup(); VirtualFree(serialTramp, 0, MEM_RELEASE); logf_("par/city: cloth dispatcher synchronization unavailable"); return; }
        memcpy(serialTramp, base + 0x1C1280, sizeof serial); serialTramp[sizeof serial] = 0xE9;
        *(int*)(serialTramp + sizeof serial + 1) = (int)((base + 0x1C1280 + sizeof serial) - (serialTramp + sizeof serial + 5));
        target = base + 0x1C1280;
        if (!VirtualProtect(target, sizeof serial, PAGE_EXECUTE_READWRITE, &old)) { city_pool_install_cleanup(); VirtualFree(serialTramp, 0, MEM_RELEASE); logf_("par/city: cloth dispatcher protection failed"); return; }
        g_city_serial = (city_system_fn)serialTramp; g_city_finish = (city_system_fn)(base + 0x1C1000);
        target[0] = 0xE9; *(int*)(target + 1) = (int)((unsigned char*)city_cloth_dispatch - (target + 5));
        VirtualProtect(target, sizeof serial, old, &ignored); FlushInstructionCache(GetCurrentProcess(), target, sizeof serial);
        static const unsigned char integrate[] = { 0x83, 0xEC, 0x14, 0x53, 0x56, 0x8B, 0xF0 };
        snprintf(cityPoolPath, sizeof cityPoolPath, "%spar_nocityclothhalf.txt", g_ctl->dir);
        g_city_half_ok = !memcmp(base + 0x1DE560, integrate, sizeof integrate) && !memcmp(base + 0x2E970, "\x8B\x41\x08\xC3", 4) && GetFileAttributesA(cityPoolPath) == INVALID_FILE_ATTRIBUTES;
        if (fixture && !(GetEnvironmentVariableA("PXPAR_CITY_CLOTH_HALF", test, sizeof test) && test[0] == '1')) g_city_half_ok = 0;   // the simulator's budget fixtures compare against full-rate output
        if (g_city_half_ok && !city_install_cloth_destroy(base)) {
            g_city_half_ok = 0;
            logf_("par/city: cloth destruction hook unavailable");
        }
        logf_("par/city: cloth tasks on the worker pool; Mode 3 half-rate cloth %s", g_city_half_ok ? "ready" : "off");
    }
}

// ------------------------------------------------------------------------------------------------ statistics / hashing
static volatile LONG g_steps_par, g_steps_ser; static double g_wall_par_us, g_wall_ser_us; static double g_phase_us[NKIND]; static unsigned long g_phase_n;

static int g_dump_phase;   // PXPAR_CLOTHDUMPPHASE=1: dump right after contact generation of that step instead
static char g_dump_path[MAX_PATH]; static unsigned g_dump_step = 80, g_hash_every = 40;   // PXPAR_CLOTHDUMPSTEP / PXPAR_CLOTHHASHEVERY (diagnostics)
static void dump_state(unsigned char** C, unsigned n)
{
    FILE* f = fopen(g_dump_path, "wb"); if (!f) return;
    for (unsigned i = 0; i < n; ++i) {
        unsigned char* c = C[i]; unsigned char* b = *(unsigned char**)(c + CL_PARTICLES_BEGIN); unsigned char* e = *(unsigned char**)(c + CL_PARTICLES_END);
        unsigned bytes = (b && e >= b) ? (unsigned)(e - b) : 0; fwrite(&bytes, 4, 1, f); if (bytes) fwrite(b, 1, bytes, f);
    }
    fclose(f);
}

static void hash_state(unsigned char** C, unsigned n)
{
    unsigned long long h = g_chash;
    for (unsigned i = 0; i < n; ++i) {
        unsigned char* c = C[i]; unsigned char* b = *(unsigned char**)(c + CL_PARTICLES_BEGIN); unsigned char* e = *(unsigned char**)(c + CL_PARTICLES_END);
        if (!b || e < b) continue;
        // Exclude only per-core pointer/padding words established by independent
        // serial dumps. In 2.8.1 the contact-shape pointer is at +0x4C; +0x58/+0x5C
        // remain hashed. Geometry/topology output is also checked by the simulator.
        for (const unsigned char* p = b; p + 4 <= e; p += 4) {
            unsigned off = (unsigned)((p - b) & 0x7F);
            if (g_cc->layout->hash_skip & (1u << (off / 4))) continue;
            unsigned w = *(const unsigned*)p; h ^= w; h *= 1099511628211ULL; h ^= h >> 29;
        }
    }
    g_chash = h; ++g_chash_steps;
    if (g_dump_path[0] && g_chash_steps == g_dump_step && !g_dump_phase) dump_state(C, n);
    if (g_chash_steps % g_hash_every == 0) logf_("cloth: HASH after %u steps = %016llx (%u cloths)", g_chash_steps, g_chash, n);
}

// ------------------------------------------------------------------------------------------------ the replacement
static void serial_original(void* self, void* edx, float dt, unsigned n, unsigned char** C, double* wall_us)
{
    int smp = g_smp_on ? smp_slot() : 0; if (smp) g_smp_kind[smp] = 7;
    LARGE_INTEGER t0, t1; QueryPerformanceCounter(&t0);
    g_orig_sys(self, edx, dt);
    QueryPerformanceCounter(&t1);
    if (smp) g_smp_kind[smp] = 0;
    *wall_us = (double)(t1.QuadPart - t0.QuadPart) / g_cfreq_us;
}

// ------------------------------------------------------------------------------------------------ cloth census (developer diagnostics)
// physx_clothlog.txt next to the loader: every cloth the first time its system is stepped (flags, asleep, particles, first particle's position), then
// each change of its asleep state and of its first particle moving, and once a summary per system.  Read only; for faults like Arkham's papers that
// stay frozen in the air on CPU PhysX.
#define CENSUS_MAX 4096
typedef struct CensusRec { unsigned char* cloth; unsigned flags, asleep, moved, steps; float p0[3]; } CensusRec;
static CensusRec g_census[CENSUS_MAX]; static unsigned g_census_n; static int g_census_on = -1; static LONG g_census_lock; static unsigned g_census_steps;
static int census_enabled(void)
{
    if (g_census_on < 0) {
        char p[MAX_PATH * 2 + 32]; snprintf(p, sizeof(p), "%sphysx_clothlog.txt", g_ctl->dir); g_census_on = GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES;
        if (g_census_on) logf_("cloth census: on (physx_clothlog.txt)");
    }
    return g_census_on;
}
static void census(unsigned char* sys, unsigned char** C, unsigned n)
{
    if (!census_enabled() || !n) return;
    while (_InterlockedCompareExchange(&g_census_lock, 1, 0)) YieldProcessor();
    ++g_census_steps;
    for (unsigned i = 0; i < n; ++i) {
        unsigned char* c = C[i]; CensusRec* r = NULL;
        for (unsigned k = 0; k < g_census_n; ++k) if (g_census[k].cloth == c) { r = &g_census[k]; break; }
        unsigned flags = vcall(c, VT_FLAGS), asleep = vcall(c, VT_ASLEEP) & 0xFF;
        unsigned char* b = *(unsigned char**)(c + CL_PARTICLES_BEGIN); unsigned char* e = *(unsigned char**)(c + CL_PARTICLES_END);
        unsigned parts = (b && e > b) ? (unsigned)(e - b) / 128 : 0; float p[3] = { 0, 0, 0 }; if (parts) memcpy(p, b, sizeof(p));
        if (!r) {
            if (g_census_n >= CENSUS_MAX) continue;
            r = &g_census[g_census_n++]; r->cloth = c; r->flags = flags; r->asleep = asleep; r->moved = 0; r->steps = 0; memcpy(r->p0, p, sizeof(p));
            logf_("cloth census: new #%u sys=%p cloth=%p flags=0x%05x%s%s%s asleep=%u particles=%u p0=(%.1f %.1f %.1f) at system step %u",
                  g_census_n - 1, sys, c, flags, flags & 0x2000 ? " HARDWARE" : "", flags & 2 ? " STATIC" : "", flags & 0x20 ? " gravity" : " NO-GRAVITY", asleep, parts, p[0], p[1], p[2], g_census_steps);
            continue;
        }
        ++r->steps;
        if (asleep != r->asleep) { logf_("cloth census: #%u %s after %u steps", (unsigned)(r - g_census), asleep ? "fell asleep" : "woke up", r->steps); r->asleep = asleep; }
        if (flags != r->flags) { logf_("cloth census: #%u flags 0x%05x -> 0x%05x", (unsigned)(r - g_census), r->flags, flags); r->flags = flags; }
        if (!r->moved && parts && (fabsf(p[0] - r->p0[0]) + fabsf(p[1] - r->p0[1]) + fabsf(p[2] - r->p0[2])) > 0.5f) { r->moved = 1; logf_("cloth census: #%u first moved after %u steps", (unsigned)(r - g_census), r->steps); }
    }
    if (g_census_steps % 600 == 0) {
        unsigned asleep = 0, moved = 0, never = 0;
        for (unsigned k = 0; k < g_census_n; ++k) { asleep += g_census[k].asleep != 0; moved += g_census[k].moved; never += !g_census[k].moved; }
        logf_("cloth census: %u cloths seen, %u asleep now, %u have moved, %u never moved (step %u)", g_census_n, asleep, moved, never, g_census_steps);
    }
    _InterlockedExchange(&g_census_lock, 0);
}

// ------------------------------------------------------------------------------------------------ Arkham: cloths created asleep
// Some of Arkham's cloths (papers in the benchmark) are created asleep (wake counter 0) and nothing in the game ever wakes them, so on CPU PhysX they
// hang in the air where they were placed; GPU PhysX runs them.  While UnhobbleX is on (exact or relaxed) each cloth that is asleep the first time its
// system is stepped is woken once with the core's own Cloth::wakeUp(0) (= the default wake counter); it then settles and sleeps as usual.  A cloth
// that has been awake once is never touched again.  Off mode keeps the game's own behaviour; par_noclothwake.txt turns this off.
#define BORN_MAX 2048
typedef struct BornRec { unsigned char* sys; unsigned char* cloth; unsigned seen; int pending; } BornRec;
static BornRec g_born[BORN_MAX]; static unsigned g_born_n, g_born_tick, g_born_woken; static LONG g_born_lock; static int g_wake_born;
static void wake_born_asleep(unsigned char* sys, unsigned char** C, unsigned n, int en)
{
    static const unsigned char wake_sig[] = { 0xD9, 0x44, 0x24, 0x04, 0xD9, 0x91, 0x9C, 0x00, 0x00, 0x00 };   // fld [esp+4] ; fst [ecx+9Ch]
    if (!g_wake_born) return;
    while (_InterlockedCompareExchange(&g_born_lock, 1, 0)) YieldProcessor();
    unsigned tick = ++g_born_tick;
    for (unsigned i = 0; i < n; ++i) {
        unsigned char* c = C[i]; BornRec* r = NULL;
        for (unsigned k = 0; k < g_born_n; ++k) if (g_born[k].cloth == c && g_born[k].sys == sys) { r = &g_born[k]; break; }
        if (!r) {
            if (g_born_n >= BORN_MAX) continue;
            r = &g_born[g_born_n++]; r->sys = sys; r->cloth = c; r->pending = vcall(c, VT_ASLEEP) & 0xFF;
        }
        r->seen = tick;
        if (!r->pending) continue;
        if (!(vcall(c, VT_ASLEEP) & 0xFF)) { r->pending = 0; continue; }          // woke up by itself
        if (!en) continue;                                                         // off: the game's own behaviour; woken if UnhobbleX is turned on later
        unsigned char* f = (unsigned char*)(*(void***)c)[0x134 / 4]; r->pending = 0;
        if (memcmp(f, wake_sig, sizeof(wake_sig))) { g_wake_born = 0; logf_("cloth: Cloth::wakeUp not recognised at core+0x%X - cloths created asleep stay asleep", (unsigned)(f - g_cbase)); break; }
        ((void(__fastcall*)(void*, void*, float))f)(c, NULL, 0.0f);
        if (++g_born_woken <= 16) logf_("cloth: woke a cloth that was created asleep (%u so far)", g_born_woken);
    }
    for (unsigned k = 0; k < g_born_n; )                                           // forget cloths that left this system, so a reused address counts as new
        if (g_born[k].sys == sys && g_born[k].seen != tick) g_born[k] = g_born[--g_born_n]; else ++k;
    _InterlockedExchange(&g_born_lock, 0);
}

static void __fastcall run_cloth_sim(void* selfv, void* edx, float dt)
{
    unsigned char* sys = (unsigned char*)selfv;
    ParCtl* ctl = g_ctl;
    unsigned char** C = *(unsigned char***)(sys + SYS_VEC_BEGIN); unsigned char** E = *(unsigned char***)(sys + SYS_VEC_END);
    unsigned n = (C && E && E >= C) ? (unsigned)(E - C) : 0;
    census(sys, C, n);
    wake_born_asleep(sys, C, n, ctl->enabled);
    if (g_clive) _InterlockedIncrement((volatile LONG*)&ctl->heartbeat);
    int en = ctl->enabled; int want = en ? ctl->threads : 1; if (want > MAX_CW + 1) want = MAX_CW + 1;
    int unsupported = n > 2048;
    if ((g_clive || g_cc == &g_coreME) && !unsupported) for (unsigned i = 0; i < n; ++i) {
        if (vcall(C[i], VT_FLAGS) & 0x2000u) { unsupported = 1; break; } // hardware cloth stays with its original scheduler
    }
    double wall = 0;
    double min_us = ctl->min_us < 0 ? 0 : ctl->min_us;
    // why this step stays with the original code: 0 hook off, 1 single cloth, 3 unsupported / no model storage, 4 below the work threshold, 5 does not scale
    int reason = want < 2 ? 0 : (n < 2 && !(n == 1 && g_split_on && particles_of(C[0]) >= 2 * g_split_chunk)) ? 1 : unsupported ? 3 : -1;
    SysLoad* load = reason < 0 ? sys_load(sys) : NULL;
    if (reason < 0 && !load) reason = 3;
    if (reason < 0 && load->known && load->work_us < min_us) reason = 4;
    if (reason < 0 && load->known && load->par_us > 0 && (load->steps & 63) &&
        load->par_us > 0.8f * (load->ser_us > 0 ? load->ser_us : load->work_us)) reason = 5;
    // With the marker start the carried value lives in load->residue; the original code would read the stack slot instead.  Reasons 4 and 5 come
    // and go with measured times, so a step that falls back to the original code would break the chain at moments that differ from run to run:
    // run those steps through the phases on the scene thread (want 1) instead.  A single small cloth (reason 1) too, so that cloths coming and going
    // in a level do not move the chain between the two places either.  (Reason 0, the hook off, and 3, unsupported, keep the original code.)
    if (g_split_sub && g_split_on && ((reason == 1 && n) || reason == 4 || reason == 5)) {
        reason = -1; want = 1;
        if (!load && !(load = sys_load(sys))) reason = 3;   // reason 1 never fetched the scene's record (a NULL load crashed the Arkham fixture, 2026-12-17)
    }
    SceneCost* model = NULL;
    if (reason < 0) {
        if (g_model_mode) {
            while (_InterlockedCompareExchange(&g_model_lock, 1, 0)) YieldProcessor();
            model = scene_cost(sys, C, n, want);
            _InterlockedExchange(&g_model_lock, 0);
        } else {
            model = &g_load_model[load - g_load];
            if (load->fresh) { reset_learning(model); load->fresh = 0; }
        }
        if (!model) reason = 3;
    }
    if (reason >= 0) {
        serial_original(selfv, edx, dt, n, C, &wall);
        if (load) { load->work_us = load->ser_us = (float)wall; load->known = 1; ++load->steps; }
        if (g_clive && n) {
            while (_InterlockedCompareExchange(&g_live_lock, 1, 0)) YieldProcessor();
            par_ctl_push(reason == 0 ? PC_FLAG_OFF : PC_FLAG_SMALL, wall / 1000.0);
            if (reason == 1) ctl->cloth_single++; else if (reason == 3) ctl->cloth_unsup++; else if (reason == 4) ctl->cloth_below++; else if (reason == 5) ctl->cloth_noscale++;
            _InterlockedExchange(&g_live_lock, 0);
        }
        if (g_bench_on) par_bench_original(1, reason == 5 ? 4 : reason, wall);
        if (g_hash_on && n) hash_state(C, n);
        if (g_trace_on) par_trace3(TR_CLOTH_SYS, n, (unsigned)wall, 0);
        return;
    }
    t_work_us = 0; t_shared = 0; t_dbg_n = 0;
    ++load->steps;
    void* scratch = NULL;
    if (g_scratch_on) {
        // the pool: { free list, lock (-1 = free), .., .., .., TLS index }; anything else means this is not the object we know
        unsigned char* owner = *(unsigned char**)(sys + SYS_OWNER);
        unsigned* pool = owner ? *(unsigned**)(owner + g_cc->layout->owner_scratch) : NULL;
        if (pool && !IsBadReadPtr(pool, 0x18) && pool[5] < 1088 && (pool[1] == 0xFFFFFFFFu || pool[1] == 0)) scratch = pool;
        else if (g_scratch_on == 1) { g_scratch_on = 0; logf_("cloth: scene scratch pool not recognised (%p) - cloth tasks borrow per query as in the original", pool); }
        if (scratch && g_scratch_on == 1) { g_scratch_on = 2; logf_("cloth: cloth tasks hold the scene's collision scratch object (pool %p, TLS index %u)", pool, pool[5]); }
    }
    if (g_clive) { t_slowest_us = 0; t_tasks = t_helpers = 0; memset(t_lane_us, 0, sizeof(t_lane_us)); }
    LARGE_INTEGER t0, t1; QueryPerformanceCounter(&t0);
    unsigned maxIter = 0; int any_par = 0; unsigned cap = n;
    CTask* tasks = (CTask*)_alloca(sizeof(CTask) * cap);
    double ph_us[NKIND] = { 0 };
    int par;
    // ---- phase 1: prepare
    zone(sys, K_PREPARE, 1);
    { int nt = 0; for (unsigned i = 0; i < n; ++i) { unsigned char* c = C[i]; if (!(vcall(c, VT_FLAGS) & 2)) { tasks[nt].cloth = c; tasks[nt].kind = K_PREPARE; tasks[nt].count = 0; tasks[nt].us = 0; tasks[nt].end = 0; tasks[nt].history = g_model_mode ? &model->cloth[i] : NULL; ++nt; } }
      ph_us[K_PREPARE] = run_phase(model, K_PREPARE, tasks, nt, dt, want, min_us, &par, scratch); any_par |= par; }
    zone(sys, K_PREPARE, 0);
    // ---- phase 2: pre-step + the largest iteration count
    zone(sys, K_PRE, 1);
    { int nt = 0; for (unsigned i = 0; i < n; ++i) { unsigned char* c = C[i]; if (!(vcall(c, VT_ASLEEP) & 0xFF)) { if (!(vcall(c, VT_FLAGS) & 2)) { tasks[nt].cloth = c; tasks[nt].kind = K_PRE; tasks[nt].count = 0; tasks[nt].us = 0; tasks[nt].end = 0; tasks[nt].history = g_model_mode ? &model->cloth[i] : NULL; ++nt; } } }
      ph_us[K_PRE] = run_phase(model, K_PRE, tasks, nt, dt, want, min_us, &par, scratch); any_par |= par;
      for (unsigned i = 0; i < n; ++i) { unsigned it = vcall(C[i], VT_ITERATIONS); if (maxIter < it) maxIter = it; } }
    zone(sys, K_PRE, 0);
    // ---- phase 3: compute new state (contact generation); cloths are cut into particle ranges (see the notes at STATE_RESIDUE)
    zone(sys, K_STATE, 1);
    { int nt = 0; CTask* st = tasks; int split = g_split_on != 0 && load->steps >= load->sp_resume, any_split = 0; unsigned chunk = g_split_chunk; unsigned char* mem = NULL;
      unsigned start_value = load->residue;                                                      // the value the serial loop of this step starts with
      if (split) {
          unsigned need = 0, bytes = 0;
          for (unsigned i = 0; i < n; ++i) { unsigned np = particles_of(C[i]); need += np / chunk + 2; bytes += np * (0x80 + 16); }
          if (need > 16384) split = 0;
          if (split && need > t_split_cap) { CTask* q = (CTask*)realloc(t_split, sizeof(CTask) * need); if (q) { t_split = q; t_split_cap = need; } else split = 0; }
          if (split && bytes > t_snap_cap) { unsigned char* q = (unsigned char*)realloc(t_snap, bytes); if (q) { t_snap = q; t_snap_cap = bytes; } else split = 0; }
          if (split) { st = t_split; mem = t_snap; }
      }
      for (unsigned i = 0; i < n; ++i) { unsigned char* c = C[i]; if (!(vcall(c, VT_ASLEEP) & 0xFF) && !(vcall(c, VT_FLAGS) & 2)) {
          unsigned np = split ? particles_of(c) : 0; int mode = -1;
          if (np && !*(unsigned*)(c + S281_SKIP_PTR) && !(c[S281_SKIP_FLAG] & 4)) {               // same conditions as the wrapper at f_state
              // where are the readers of the residue dword?  NxShapeType 6 = triangle mesh, 7 = heightfield (its callback was not analysed)
              unsigned ns = *(unsigned*)(c + S281_NSHAPES); unsigned** list = *(unsigned***)(c + S281_SHAPES);
              mode = 0;
              for (unsigned k = 0; k < ns && mode >= 0; ++k) { unsigned ty = vcall((unsigned char*)(size_t)list[k][2], 4); if (ty == 7 || (ty == 6 && k != (unsigned)mode && !g_split_sub)) mode = -1; else if (ty == 6) ++mode; }   // meshes: only as the first shapes (any place with the marker start)
          }
          if (np && mode >= 0) {
              unsigned char* snap = mem; unsigned* after; unsigned* inv; unsigned* xr;
              memcpy(snap, *(unsigned char**)(c + CL_PARTICLES_BEGIN), (size_t)np * 0x80); mem += (size_t)np * 0x80;
              after = (unsigned*)mem; mem += (size_t)np * 4; inv = (unsigned*)mem; mem += (size_t)np * 4; xr = (unsigned*)mem; mem += (size_t)np * 8;
              for (unsigned first = 0; first < np; first += chunk) {
                  CTask* t = &st[nt];
                  t->cloth = c; t->kind = K_STATE; t->count = 0; t->us = 0; t->history = g_model_mode ? &model->cloth[i] : NULL;
                  t->first = first; t->end = first + chunk < np ? first + chunk : np; t->seq = (unsigned)nt; t->snap = snap; t->after = after; t->inv = inv; t->xr = xr;
                  t->mark = mode; t->plant = g_split_guess_set ? g_split_guess : start_value;
                  ++nt; }
              any_split = 1;
          } else { st[nt].cloth = c; st[nt].kind = K_STATE; st[nt].count = 0; st[nt].us = 0; st[nt].end = 0; st[nt].seq = (unsigned)nt; st[nt].mark = np ? -1 : 0;
                   st[nt].history = g_model_mode ? &model->cloth[i] : NULL; ++nt; }
      } }
      ph_us[K_STATE] = run_phase(model, K_STATE, st, nt, dt, want, min_us, &par, scratch); any_par |= par;
      if (any_split) {
          int state_par = par; LARGE_INTEGER r0, r1; QueryPerformanceCounter(&r0);
          // the serial order with the true value: repair what a wrong "in" could have changed
          unsigned v = start_value, live = 0, wrongin = 0, repaired = 0, writers = 0; int resync = 0, most_meshes = 0, unsplit = 0;
          qsort(st, nt, sizeof(CTask), cmp_seq);
          for (int k = 0; k < nt; ++k) { CTask* t = &st[k];
              if (!t->end) { if (t->mark < 0) { resync = 1; ++unsplit; } continue; }                              // a cloth that ran as one task: what it left behind is not known
              unsigned char* begin = *(unsigned char**)(t->cloth + CL_PARTICLES_BEGIN);
              if (t->mark > most_meshes) most_meshes = t->mark;
              for (unsigned q = t->first; q < t->end; ++q) {
                  const unsigned char* was = t->snap + (size_t)q * 0x80;
                  if (PARTICLE_SKIPPED(was)) continue;
                  ++live;
                  if (t->mark) {
                      if (resync) { v = t->inv[q]; resync = 0; }
                      if (v != t->inv[q]) {
                          ++wrongin;
                          if (!same_decisions(t->inv[q], v, &t->xr[2 * q])) {
                              memcpy(begin + (size_t)q * 0x80, was, 0x80);
                              t->after[q] = run_one(t->cloth, q, v, &t->xr[2 * q], (unsigned)(t->mark - 1)); ++repaired;
                          }
                      }
                  }
                  if (t->after[q] != STATE_SENT) { v = t->after[q]; resync = 0; ++writers; }
              }
          }
          load->residue = v;
          for (int k = 0; k < nt; ++k) if (st[k].end && !st[k].first) st[k].cloth[S281_FIRST] = 0;   // what the routine does when it has finished the cloth
          // Guard: is the split faster than running each cloth whole?  What the split cost is measured: the phase's wall time plus the repairs on this
          // thread.  Whole cloths could at best have taken the longest cloth's work (its ranges added up), or all work spread over the threads.
          // Ranges run side by side compete for memory, so their added times somewhat overstate a whole cloth: the guard leans towards keeping the split.
          // Over 32 parallel steps, a split that took longer than that bound pauses for 256 steps.  (Counting repaired particles instead paused the split
          // at the start of the Arkham benchmark's paper stretch, where a burst of cheap repairs comes with the largest gain.)
          QueryPerformanceCounter(&r1);
          if (state_par) {
              double total = 0, cloth = 0, longest = 0; unsigned char* cur = NULL;
              for (int k = 0; k < nt; ++k) { if (st[k].cloth != cur) { cur = st[k].cloth; cloth = 0; } cloth += st[k].us; total += st[k].us; if (cloth > longest) longest = cloth; }
              double whole = total / (want > 1 ? want : 1); if (whole < longest) whole = longest;
              load->sp_cost_us += (float)(ph_us[K_STATE] + (double)(r1.QuadPart - r0.QuadPart) / g_cfreq_us); load->sp_whole_us += (float)whole;
              if (++load->sp_steps >= 32) {
                  if (load->sp_cost_us > load->sp_whole_us && !g_split_noguard) { load->sp_resume = load->steps + 256; _InterlockedIncrement(&g_split_paused); }
                  load->sp_steps = 0; load->sp_cost_us = load->sp_whole_us = 0;
              }
          }
          _InterlockedExchangeAdd(&g_split_live, (LONG)live); _InterlockedExchangeAdd(&g_split_wrongin, (LONG)wrongin); _InterlockedExchangeAdd(&g_split_repaired, (LONG)repaired);
          if (g_clive) {                                                                           // experimental feature: a status line every 10 s
              static volatile LONG next_log; LONG now = (LONG)GetTickCount();
              LONG due = next_log;
              if (now - due >= 0 && _InterlockedCompareExchange(&next_log, now + 10000, due) == due)
                  logf_("cloth: SPLIT particles %ld, ran with a wrong start value %ld, repaired %ld, paused %ld times (ranges of %u) | this step: %u cloths, %d ranges, %u particles, %u wrote the value, %u wrong start, %u repaired, up to %d leading meshes, %d cloths not cut, contact phase %.2f ms",
                        g_split_live, g_split_wrongin, g_split_repaired, g_split_paused, g_split_chunk, n, nt, live, writers, wrongin, repaired, most_meshes, unsplit, ph_us[K_STATE] / 1000.0);
          }
      } }
    zone(sys, K_STATE, 0);
    if (g_dump_phase && g_dump_path[0] && g_chash_steps + 1 == g_dump_step) dump_state(C, n);
    // ---- phase 4: solver iterations
    zone(sys, K_SOLVE, 1);
    { int nt = 0; for (unsigned i = 0; i < n; ++i) { unsigned char* c = C[i];
          if (vcall(c, VT_ASLEEP) & 0xFF) continue; if (vcall(c, VT_FLAGS) & 2) continue;
          unsigned it = vcall(c, VT_ITERATIONS); unsigned cnt = (maxIter > it) ? vcall(c, VT_ITERATIONS) : maxIter;
          if (cnt) { tasks[nt].cloth = c; tasks[nt].kind = K_SOLVE; tasks[nt].count = cnt; tasks[nt].us = 0; tasks[nt].end = 0; tasks[nt].history = g_model_mode ? &model->cloth[i] : NULL; ++nt; } }
      ph_us[K_SOLVE] = run_phase(model, K_SOLVE, tasks, nt, dt, want, min_us, &par, scratch); any_par |= par; }
    zone(sys, K_SOLVE, 0);
    // ---- phase 5: finish
    zone(sys, K_FINISH, 1);
    { int nt = 0; for (unsigned i = 0; i < n; ++i) { unsigned char* c = C[i]; if (!(vcall(c, VT_FLAGS) & 2)) { tasks[nt].cloth = c; tasks[nt].kind = K_FINISH; tasks[nt].count = 0; tasks[nt].us = 0; tasks[nt].end = 0; tasks[nt].history = g_model_mode ? &model->cloth[i] : NULL; ++nt; } }
      ph_us[K_FINISH] = run_phase(model, K_FINISH, tasks, nt, dt, want, min_us, &par, scratch); any_par |= par; }
    zone(sys, K_FINISH, 0);
    QueryPerformanceCounter(&t1);
    wall = (double)(t1.QuadPart - t0.QuadPart) / g_cfreq_us;
    if (any_par) par_ctl_mark_working();                    // cloth-only steps count too (Last Light, Mafia II report no cloth steps to the panel)
    if (g_clive) {
        unsigned particles = 0; double phase_wall = 0;
        for (unsigned i = 0; i < n; ++i) particles += particles_of(C[i]);
        for (int k = 0; k < NKIND; ++k) phase_wall += ph_us[k];
        double work = t_work_us + (wall > phase_wall ? wall - phase_wall : 0);
        t_lane_us[0] += wall > phase_wall ? wall - phase_wall : 0;
        double busiest = 0; for (int i = 0; i < 32; ++i) if (t_lane_us[i] > busiest) busiest = t_lane_us[i];
        while (_InterlockedCompareExchange(&g_live_lock, 1, 0)) YieldProcessor();
        par_ctl_push(any_par ? PC_FLAG_PAR : PC_FLAG_SMALL, wall / 1000.0);
        if (any_par) {
            par_ctl_last_parallel(n, particles, t_tasks, t_helpers, wall / 1000.0, work / 1000.0,
                                  busiest / 1000.0, work / 1000.0, want);
            ctl->last_kind = 1;
        }
        if (t_shared) ctl->cloth_shared++;
        _InterlockedExchange(&g_live_lock, 0);
    }
    if (g_smp_on && n >= 3 && wall >= 3000.0 && load && (load->steps & 255) == 7) {
        char line[1600]; int o = snprintf(line, sizeof(line), "cloth: STEP %u cloths wall %.2f ms work %.2f ms, phase wall ms %.2f %.2f %.2f %.2f %.2f | per cloth particles:prepare/pre/state/solve/finish ms",
                                          n, wall / 1000.0, t_work_us / 1000.0, ph_us[0] / 1000.0, ph_us[1] / 1000.0, ph_us[2] / 1000.0, ph_us[3] / 1000.0, ph_us[4] / 1000.0);
        for (unsigned i = 0; i < t_dbg_n && i < 16 && o < (int)sizeof(line) - 80; ++i)
            o += snprintf(line + o, sizeof(line) - o, " | %u:%.2f/%.2f/%.2f/%.2f/%.2f", particles_of(t_dbg_cloth[i]), t_dbg_us[i][0] / 1000.0, t_dbg_us[i][1] / 1000.0,
                          t_dbg_us[i][2] / 1000.0, t_dbg_us[i][3] / 1000.0, t_dbg_us[i][4] / 1000.0);
        logf_("%s", line);
        if (g_split_on) logf_("cloth: SPLIT particles %ld, ran with a wrong start value %ld, repaired %ld, paused %ld times (ranges of %u)", g_split_live, g_split_wrongin, g_split_repaired, g_split_paused, g_split_chunk);
        if (g_cc == &g_coreArkham || g_cc == &g_coreArkham33 || g_cc == &g_coreME) for (unsigned i = 0; i < n && i < 16; ++i) {
            // which shapes each cloth is tested against, in list order (NxShapeType: 0 plane 1 sphere 2 box 3 capsule 4 wheel 5 convex 6 triangle mesh 7 heightfield)
            unsigned char* c = C[i]; unsigned ns = *(unsigned*)(c + S281_NSHAPES); unsigned** list = *(unsigned***)(c + S281_SHAPES);
            unsigned hist[9] = { 0 }; char seq[80]; unsigned q = 0; int first_mesh = -1;
            if (!list || IsBadReadPtr(list, ns * 4)) continue;
            for (unsigned k = 0; k < ns; ++k) {
                unsigned* ent = list[k]; unsigned char* shape = ent && !IsBadReadPtr(ent, 12) ? (unsigned char*)(size_t)ent[2] : NULL;
                unsigned ty = shape && !IsBadReadPtr(shape, 8) ? vcall(shape, 4) : 8; if (ty > 8) ty = 8;
                ++hist[ty]; if (q < sizeof(seq) - 1) seq[q++] = (char)('0' + ty);
                if (first_mesh < 0 && (ty == 6 || ty == 7)) first_mesh = (int)k;
            }
            seq[q] = 0;
            logf_("cloth: SHAPES cloth %u (%u particles): %u shapes | plane %u sphere %u box %u capsule %u convex %u mesh %u heightfield %u other %u | first mesh at %d | order %s",
                  i, particles_of(c), ns, hist[0], hist[1], hist[2], hist[3], hist[5], hist[6], hist[7], hist[4] + hist[8], first_mesh, seq);
        }
    }
    if (g_smp_file) {                                                  // in a game: a snapshot every 30 s, on the scene thread (diagnostic run)
        static DWORD last; DWORD now = GetTickCount();
        if (!last) last = now; else if (now - last > 30000) { last = now; smp_report(); }
    }
    if (load) {
        load->work_us = (float)t_work_us; load->known = 1;
        if (any_par) load->par_us = load->par_us > 0 ? 0.8f * load->par_us + 0.2f * (float)wall : (float)wall;
    }
    if (any_par) { _InterlockedIncrement(&g_steps_par); g_wall_par_us += wall; } else { _InterlockedIncrement(&g_steps_ser); g_wall_ser_us += wall; }
    for (int k = 0; k < NKIND; ++k) g_phase_us[k] += ph_us[k]; ++g_phase_n;
    if (g_hash_on) hash_state(C, n);
    if (g_trace_on) par_trace3(TR_CLOTH_SYS, n, (unsigned)wall, any_par ? 1u : 0u);
    if (g_cstats && (g_steps_par + g_steps_ser) % 200 == 0)
        logf_("cloth: %ld steps parallel (avg %.2f ms), %ld serial (avg %.2f ms) | per phase avg ms: prepare %.2f pre %.2f state %.2f solve %.2f finish %.2f | unit us %.3f %.3f %.3f %.3f %.3f | helpers %d %d %d %d %d",
              g_steps_par, g_steps_par ? g_wall_par_us / g_steps_par / 1000.0 : 0.0, g_steps_ser, g_steps_ser ? g_wall_ser_us / g_steps_ser / 1000.0 : 0.0,
              g_phase_us[0] / g_phase_n / 1000.0, g_phase_us[1] / g_phase_n / 1000.0, g_phase_us[2] / g_phase_n / 1000.0, g_phase_us[3] / g_phase_n / 1000.0, g_phase_us[4] / g_phase_n / 1000.0,
              model->unit_us[0], model->unit_us[1], model->unit_us[2], model->unit_us[3], model->unit_us[4], model->best[0], model->best[1], model->best[2], model->best[3], model->best[4]);
}

static int sig_ok(unsigned char* base, unsigned rva, const unsigned char* sig, int len) { return !memcmp(base + rva, sig, len); }

static void __fastcall cloth_sim_impl(void* selfv,void* edx,float dt) {
    if(!g_mafia_on) { run_cloth_sim(selfv,edx,dt); return; }
    float fraction=mafia_fraction();
    if(!g_ctl->enabled || g_ctl->effects_mode!=1) { run_cloth_sim(selfv,edx,dt); return; }
    unsigned char* sys=(unsigned char*)selfv;
    unsigned char** C=*(unsigned char***)(sys+SYS_VEC_BEGIN),**E=*(unsigned char***)(sys+SYS_VEC_END);
    unsigned n=(C && E && E>=C)?(unsigned)(E-C):0;
    if(!n || n>2048) { run_cloth_sim(selfv,edx,dt); return; }
    unsigned* original=(unsigned*)_alloca(n*sizeof(unsigned)); memset(original,0,n*sizeof(unsigned));
    // Validate the whole batch before the first write. Unknown/hardware cloth
    // keeps its original update. Motion history also checks particle-array
    // identity, authored budget, mode epoch and a short observation gap.
    for(unsigned i=0;i<n;++i) {
        void** vt=*(void***)C[i];
        if(vt[g_budget_set_slot]!=(void*)(g_cbase+g_budget_set_rva) || vt[VT_ITERATIONS/4]!=(void*)(g_cbase+g_budget_get_rva) || (vcall(C[i],VT_FLAGS)&0x2000u)) {
            run_cloth_sim(selfv,edx,dt); return;
        }
    }
    unsigned changed=0,budget=0,authored=0;
    __try {
        for(unsigned i=0;i<n;++i) {
            if((vcall(C[i],VT_FLAGS)&2) || (vcall(C[i],VT_ASLEEP)&255)) continue;
            unsigned was=vcall(C[i],VT_ITERATIONS),it=mafia_policy_iterations(was,fraction);
            // A budget already at the floor cannot benefit from motion scans.
            if(it>4)it=mafia_quiet_iterations(it,mafia_cloth_quiet(C[i],dt,was));
            authored+=was; budget+=it;
            if(it!=was) { original[i]=was; mafia_set(C[i],it); ++changed; }
        }
        run_cloth_sim(selfv,edx,dt);
    } __finally {
        for(unsigned i=0;i<n;++i) if(original[i]) mafia_set(C[i],original[i]);
    }
    if(!_InterlockedCompareExchange(&g_mafia_lock,1,0)) {
        g_ctl->effects_batch_emitters=n; g_ctl->effects_parameter_writes=changed*2;
        if((++g_mafia_calls%120)==1) logf_("par/%s: cloth step %u: %u cloths, iterations %u -> %u, fraction %.2f, frame %.2f ms; authored values restored",g_budget_tag,g_mafia_calls,n,authored,budget,fraction,g_mafia_policy.frame_ms);
        _InterlockedExchange(&g_mafia_lock,0);
    }
}

// called after core identification: 0 = modern, 1 = 2010, 2 = verified Last Light, 3 = verified Arkham
static void __fastcall hook_cloth_sim(void* selfv,void* edx,float dt) {
    LONGLONG start=par_call_begin();cloth_sim_impl(selfv,edx,dt);
    if(start){par_calls_register(PCALL_CLOTH_HOOK);par_call_end(start,PCALL_CLOTH,selfv,0,0,0);}
}

// Which verified Mafia II executable this process is: 1 Classic, 2 Public Demo, 0 neither.
static int mafia_edition(void)
{
    char exe[MAX_PATH]; GetModuleFileNameA(NULL,exe,sizeof exe);
    const char* name=strrchr(exe,'\\');name=name?name+1:exe;
    if(_stricmp(name,"mafia2.exe"))return 0;
    HMODULE game=GetModuleHandleA(NULL);
    if(par_core_file_matches(game,24942232,0x9CFF890Bu))return 2;
    // Steam can change Classic's headers and resources while keeping the code byte-for-byte identical.
    return (par_core_file_matches(game,24350872,0x21278C9Eu) || par_exe_code_matches(game,21865984,0x4D0EC707u))?1:0;
}

// GPU PhysX runs NVIDIA's own build of the core (variant 0), which none of the CPU hooks recognise.  The launcher-driven Mafia II scenes
// (built-in benchmark, Public Demo street and front yard) still have to start there, so arm just that part for a verified executable.
static void mafia_scenes_without_cpu_hooks(void)
{
    int edition=mafia_edition();
    if(!edition)return;
    extern void mafia_benchmark_enable(int demo);
    mafia_benchmark_enable(edition==2);
    { char value[8]; g_mafia_benchmark=GetEnvironmentVariableA("PXPAR_MAFIA_BENCHMARK",value,sizeof value) && value[0]=='1'; }
    logf_("par/mafia: scene automation armed without the CPU hooks (NVIDIA's PhysX core, e.g. GPU PhysX)%s",edition==2?"; verified Public Demo build":"");
}

void par_cloth_install(unsigned char* base, int core_variant_283, int stats)
{
    if (core_variant_283 == 0 && g_ctl->game == PC_GAME_MAFIA) { mafia_scenes_without_cpu_hooks(); return; }
    if (core_variant_283 != 1 && core_variant_283 != 2 && core_variant_283 != 3 && core_variant_283 != 5 && core_variant_283 != 7) return;
    const ClothCore* cc = core_variant_283 == 5 ? &g_coreME : core_variant_283 == 7 ? &g_coreArkham33 : core_variant_283 == 3 ? &g_coreArkham : core_variant_283 == 2 ? &g_coreLastLight : &g_core2010;
    char dir[MAX_PATH * 2]; snprintf(dir, sizeof(dir), "%s", g_ctl->dir); char p[MAX_PATH * 2 + 32]; snprintf(p, sizeof(p), "%spar_nocloth.txt", dir);
    if (GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES) { logf_("cloth: par_nocloth.txt present - cloth hook disabled"); return; }
    if (!sig_ok(base, cc->sys_rva, cc->sys_sig, cc->sys_sig_len) || !sig_ok(base, cc->f_prepare, cc->sig_prepare, 12) || !sig_ok(base, cc->f_pre, cc->sig_pre, 12) ||
        !sig_ok(base, cc->f_state, cc->sig_state, 12) || !sig_ok(base, cc->f_solve, cc->sig_solve, 12) || !sig_ok(base, cc->f_finish, cc->sig_finish, 12)) {
        logf_("cloth: code signature mismatch - not hooked"); return;
    }
    if (cc->layout->inline_zones) {                          // the 2.8.1 cores
        static const unsigned char ctx[] = { 0x83, 0xEC, 0x54, 0x53, 0x55, 0x56, 0x8B, 0xF1 };
        static const unsigned char evt[] = { 0x83, 0xEC, 0x24, 0x53, 0x56, 0x8B, 0xF1 };
        if (!sig_ok(base, cc->f_ctx, ctx, sizeof(ctx)) || !sig_ok(base, cc->f_epush, evt, sizeof(evt)) || !sig_ok(base, cc->f_epop, evt, sizeof(evt))) {
            logf_("cloth: profiler helper signature mismatch - not hooked"); return;
        }
    }
    LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_cfreq_us = (double)f.QuadPart / 1e6; g_sem = CreateSemaphoreA(NULL, 0, 0x7FFFFFFF, NULL); for (int i = 0; i < MAX_JOBS; ++i) g_jobs[i].done = CreateEventA(NULL, FALSE, FALSE, NULL); g_cbase = base; g_cc = cc; g_cstats = stats;
    g_clive = core_variant_283 == 3 || core_variant_283 == 7;
    if (g_clive) {                                                                 // Arkham: wake cloths created asleep (see wake_born_asleep)
        snprintf(p, sizeof(p), "%spar_noclothwake.txt", dir); g_wake_born = GetFileAttributesA(p) == INVALID_FILE_ATTRIBUTES;
        logf_("cloth: cloths created asleep %s", g_wake_born ? "are woken once while UnhobbleX is on (off mode keeps the game's behaviour)" : "stay asleep (par_noclothwake.txt)");
    }
    if (cc == &g_coreME) g_clive = 1;                                              // after the wake-up above, which stays Arkham's
    char e[8]; g_hash_on = GetEnvironmentVariableA("PXPAR_CLOTHHASH", e, sizeof(e)) > 0 && e[0] == '1';
    if (GetEnvironmentVariableA("PXPAR_CLOTHMODEL", e, sizeof(e)) > 0) { int mode = atoi(e); if (mode >= 0 && mode <= 2) g_model_mode = mode; }
    GetEnvironmentVariableA("PXPAR_CLOTHDUMP", g_dump_path, sizeof(g_dump_path));
    g_dump_phase = GetEnvironmentVariableA("PXPAR_CLOTHDUMPPHASE", e, sizeof(e)) > 0 && e[0] == '1';
    if (GetEnvironmentVariableA("PXPAR_CLOTHDUMPSTEP", e, sizeof(e)) > 0 && atoi(e) > 0) g_dump_step = (unsigned)atoi(e);
    if (GetEnvironmentVariableA("PXPAR_CLOTHHASHEVERY", e, sizeof(e)) > 0 && atoi(e) > 0) g_hash_every = (unsigned)atoi(e);
    if (cc->layout->owner_scratch) {
        static const unsigned char acq[] = { 0x56, 0x57, 0x8B, 0xF9, 0x8B, 0x47, 0x14, 0x50, 0xFF, 0x15 };
        static const unsigned char rel[] = { 0x56, 0x8B, 0x74, 0x24, 0x08, 0x83, 0x46, 0x0C, 0xFF, 0x57, 0x8B, 0xF9 };
        char ns[MAX_PATH * 2 + 32]; snprintf(ns, sizeof(ns), "%spar_clothnoscratch.txt", g_ctl->dir);
        int off = (GetEnvironmentVariableA("PXPAR_CLOTHSCRATCH", e, sizeof(e)) > 0 && e[0] == '0') || GetFileAttributesA(ns) != INVALID_FILE_ATTRIBUTES;
        if (off) logf_("cloth: holding the scratch object per task is switched off (PXPAR_CLOTHSCRATCH=0 / par_clothnoscratch.txt)");
        else if (!sig_ok(base, cc->layout->f_acquire, acq, sizeof(acq)) || !sig_ok(base, cc->layout->f_release, rel, sizeof(rel))) logf_("cloth: scratch pool code not recognised - not used");
        else { F_acquire = (acq_fn)(base + cc->layout->f_acquire); F_release = (rel_fn)(base + cc->layout->f_release); g_scratch_on = 1; }
    }
    if (cc == &g_coreArkham || cc == &g_coreArkham33 || cc == &g_coreME) {
        if (cc == &g_coreArkham33) { g_split_rd = -0x80; g_split_cd = -0x5D0; }
        else if (cc == &g_coreME) { g_split_rd = 0xE1BE0 - S281_FN; g_split_cd = 0xF5370 - 0x1C330; g_split_call0 = 0x5775; g_split_sub = 1; }
        // On by default (2026-11-09: the benchmark's paper stretch is one cloth's contact generation); see the notes at STATE_RESIDUE.
        // Off with PXPAR_CLOTHSPLIT=0 or a file par_noclothsplit.txt; a number in par_clothsplit.txt sets the particles per range.
        int off = GetEnvironmentVariableA("PXPAR_CLOTHSPLIT", e, sizeof(e)) > 0 && e[0] == '0';
        snprintf(p, sizeof(p), "%spar_noclothsplit.txt", dir); if (GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES) off = 1;
        snprintf(p, sizeof(p), "%spar_clothsplit.txt", dir);
        if (GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES) {
            FILE* f = fopen(p, "r"); int a = 0;
            if (f) { if (fscanf(f, "%d", &a) == 1 && a >= 4 && a <= 65536) g_split_chunk = (unsigned)a; fclose(f); }   // optional: particles per range
        }
        g_split_noguard = GetEnvironmentVariableA("PXPAR_CLOTHGUARD", e, sizeof(e)) > 0 && e[0] == '0';
        snprintf(p, sizeof(p), "%spar_clothnoguard.txt", dir); if (GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES) g_split_noguard = 1;   // developer: the same as PXPAR_CLOTHGUARD=0
        // The marker start on the 2.8.1 cores (Arkham Asylum's 2.8.1.33 and 2.8.1.51) too: default since 2026-12-17 (clothtest -Meshes identical in every
        // case on both cores, the benchmark A/B as fast as without it; MODES.md). PXPAR_CLOTHSUB=0 goes back to the plain start (developer comparisons).
        if (cc != &g_coreME) { g_split_sub = 1; if (GetEnvironmentVariableA("PXPAR_CLOTHSUB", e, sizeof(e)) > 0 && e[0] == '0') g_split_sub = 0; }
        if (g_split_sub) g_split_noguard = 1;   // a paused split runs whole cloths side by side, which cannot carry the value - nothing exact is faster than the split
        if (GetEnvironmentVariableA("PXPAR_CLOTHGUESS", e, sizeof(e)) > 0) { g_split_guess = (unsigned)strtoul(e, NULL, 16); g_split_guess_set = 1; }
        if (GetEnvironmentVariableA("PXPAR_CLOTHCHUNK", e, sizeof(e)) > 0) { int v = atoi(e); if (v >= 4 && v <= 65536) g_split_chunk = (unsigned)v; }
        if (off) logf_("cloth: contact generation is not cut into particle ranges (switched off: PXPAR_CLOTHSPLIT=0 / par_noclothsplit.txt)");
        else if (!build_state_range(base)) logf_("cloth: contact routine not recognised - one cloth stays one task");
        else { g_split_on = 1; logf_("cloth: contact generation of a cloth runs as particle ranges of %u (copies of core+0x%X at %p / %p, triangle callback hooked at core+0x%X)", g_split_chunk, S281_FN + g_split_rd, (void*)F_state_plain, (void*)F_state_mark, 0x1C5AD + g_split_cd); }
    }
    if (cc == &g_coreArkham33 || cc == &g_coreArkham) {          // see q_push: order the compartment recorder's calls from parallel cloth phases
        snprintf(p, sizeof(p), "%spar_clothqlog.txt", dir); int qlog = GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES;
        snprintf(p, sizeof(p), "%spar_noclothqfix.txt", dir); int qfix = GetFileAttributesA(p) == INVALID_FILE_ATTRIBUTES;
        if (qfix || qlog) {
            if (cc == &g_coreArkham33) q_install(base, 0x322948, 0x1811A0, 0x181310, qfix, qlog);
            else q_install(base, 0x311520, 0x181B30, 0x181CA0, qfix, qlog);
        }
    }
    snprintf(p, sizeof(p), "%spar_clothserial.txt", dir);
    { FILE* f = fopen(p, "r"); if (f) { unsigned m = 0; if (fscanf(f, "%u", &m) == 1) g_serial_kinds = m & 31u; fclose(f);
        logf_("cloth: developer switch par_clothserial.txt: phases with mask %u run on the scene thread only", g_serial_kinds); } }
    snprintf(p, sizeof(p), "%spar_clothsample.txt", dir);
    int sample_file = GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES;
    if (sample_file) { g_smp_period_us = 1000.0; g_smp_file = 1; }
    if (sample_file || (GetEnvironmentVariableA("PXPAR_CLOTHSAMPLE", e, sizeof(e)) > 0 && e[0] == '1')) {
        g_csize = ((IMAGE_NT_HEADERS32*)(base + ((IMAGE_DOS_HEADER*)base)->e_lfanew))->OptionalHeader.SizeOfImage;
        g_smp_on = 1; CreateThread(NULL, 0, smp_main, NULL, 0, NULL);
        logf_("cloth: SAMPLING PROFILER ON (diagnostics; timings of this run are not representative)");
    }
    F_prepare = (c0_fn)(base + cc->f_prepare); F_pre = (c1_fn)(base + cc->f_pre); F_state = (c0_fn)(base + cc->f_state); F_solve = (c1_fn)(base + cc->f_solve); F_finish = (c1_fn)(base + cc->f_finish);
    F_ctx = (p0_fn)(base + cc->f_ctx); F_zpush = (p1_fn)(base + cc->f_zpush); F_zpop = (p1_fn)(base + cc->f_zpop); F_epush = (p2_fn)(base + cc->f_epush); F_epop = (p2_fn)(base + cc->f_epop);
    unsigned char* tramp = (unsigned char*)VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    memcpy(tramp, base + cc->sys_rva, cc->steal);
    tramp[cc->steal] = 0xE9; *(int*)(tramp + cc->steal + 1) = (int)((base + cc->sys_rva + cc->steal) - (tramp + cc->steal + 5));
    g_orig_sys = (sys_fn)tramp;
    DWORD old; unsigned char* tgt = base + cc->sys_rva;
    VirtualProtect(tgt, 8, PAGE_EXECUTE_READWRITE, &old);
    tgt[0] = 0xE9; *(int*)(tgt + 1) = (int)((unsigned char*)hook_cloth_sim - (tgt + 5));
    for (int k = 5; k < cc->steal; ++k) tgt[k] = 0x90;
    VirtualProtect(tgt, 8, old, &old);
    FlushInstructionCache(GetCurrentProcess(), tgt, 8);
    g_cloth_on = 1;
    logf_("cloth: ClothSystem::simulate replaced at core+0x%X (%s): per-cloth phases run on the thread pool%s", cc->sys_rva, cc->name, g_hash_on ? " [state hashing on]" : "");
    logf_("cloth: scheduling model %d (0 global, 1 per scene, 2 per scene + per cloth)", g_model_mode);
    int try33=cc==&g_coreArkham33;
    if((cc==&g_coreArkham || try33) && g_ctl->game==PC_GAME_ARKHAM) {
        char exe[MAX_PATH],test[8]; GetModuleFileNameA(NULL,exe,sizeof exe);
        const char* name=strrchr(exe,'\\');name=name?name+1:exe;
        int fixture=!_stricmp(name,"arkham_cloth_adapter_test.exe") && GetEnvironmentVariableA("PXPAR_ARKHAM_TEST",test,sizeof test) && test[0]=='1';
        // Measured through the 2.8.1 cloth vtable, then checked against the
        // core's instructions: slot 36 writes +80h; slot 37 reads +80h.
        static const unsigned char setter[]={0x8b,0x44,0x24,0x04,0x89,0x81,0x80,0,0,0,0xc2,4,0};
        static const unsigned char getter[]={0x8b,0x81,0x80,0,0,0,0xc3};
        int identity=fixture || (!_stricmp(name,"ShippingPC-BmGame.exe") && par_core_file_matches(GetModuleHandleA(NULL),38758728,0x01F1F3A1u));
        char budget_switch[8];if(GetEnvironmentVariableA("PXPAR_ARKHAM_CLOTH_BUDGET",budget_switch,sizeof budget_switch) && budget_switch[0]=='0')identity=0;
        // Both Arkham cores: 2.8.1.51 (4,113,760 bytes) and the game's own 2.8.1.33 (4,543,768 bytes, pinned from the PhysX 9.09.0814 that comes with the game,
        // so a new install gets UnhobbleX+ without any PhysX download).  Same slots 36/37 and instructions (+80h), other addresses.
        unsigned set_rva=try33?0xD7C0:0xD860,get_rva=try33?0xD7D0:0x2152D0;
        if(identity && (try33?par_core_file_matches((HMODULE)base,4543768,0xAB09441Au):par_core_file_matches((HMODULE)base,4113760,0xE7E0E2FAu)) &&
           sig_ok(base,set_rva,setter,sizeof setter) && sig_ok(base,get_rva,getter,sizeof getter)) {
            g_budget_set_slot=36;g_budget_set_rva=set_rva;g_budget_get_rva=get_rva;g_budget_tag="arkham";
            g_mafia_fixture=fixture;g_mafia_on=1;mafia_policy_reset(&g_mafia_policy);
            // No Mafia debris hooks or motion heuristics on Arkham's layout.
            g_ctl->effects_schema=PC_EFFECTS_SCHEMA;g_ctl->effects_backend=PC_EFFECT_BACKEND_CPU;
            g_ctl->effects_caps=PC_EFFECT_CAP_CLOTH|PC_EFFECT_CAP_ADAPTIVE|PC_EFFECT_CAP_CPU_PHYSX;
            g_ctl->effects_status=1;g_ctl->effects_multiplier=1;
            char start[16];if(GetEnvironmentVariableA("PXPAR_ARKHAM_START_MODE",start,sizeof start)) {
                if(!_stricmp(start,"enhanced")){g_ctl->enabled=1;g_ctl->effects_mode=1;}
                else if(!_stricmp(start,"off")){g_ctl->effects_mode=0;g_ctl->enabled=0;}
                else if(!_stricmp(start,"exact")){g_ctl->effects_mode=0;g_ctl->enabled=1;}
            }
            logf_("par/arkham: Mode 3 cloth preview ready (core 2.8.1.%s): 60 FPS target, 40-85%% authored iterations (minimum 4, never increased); native contacts/attachments/cadence retained; per-step restoration",try33?"33":"51");
        } else logf_("par/arkham: Mode 3 identity/setter validation failed; existing Exact/Off paths retained");
    }
    if(cc==&g_core2010 && g_ctl->game==PC_GAME_MAFIA) {
        char exe[MAX_PATH],test[8]; GetModuleFileNameA(NULL,exe,sizeof exe);
        const char* name=strrchr(exe,'\\');name=name?name+1:exe;
        g_mafia_fixture=(!_stricmp(name,"mafia_cloth_adapter_test.exe") || !_stricmp(name,"mafia_debris_adapter_test.exe")) && GetEnvironmentVariableA("PXPAR_MAFIA_TEST",test,sizeof test) && test[0]=='1';
        static const unsigned char setter[]={0x8b,0x44,0x24,0x04,0x89,0x81,0x80,0,0,0,0xc2,4,0};
        static const unsigned char getter[]={0x8b,0x81,0x80,0,0,0,0xc3};
        int edition=mafia_edition(), demo=edition==2, classic=edition==1;
        if((g_mafia_fixture || classic || demo) && par_core_file_matches((HMODULE)base,3032416,0xB25965F1u) &&
           sig_ok(base,0xCD30,setter,sizeof setter) && sig_ok(base,0xCD40,getter,sizeof getter)) {
            extern void mafia_benchmark_enable(int demo);
            extern void mafia_debris_install(unsigned char*,int);
            mafia_debris_install(base, g_mafia_fixture);
            g_mafia_on=1; g_clive=1; mafia_policy_reset(&g_mafia_policy);
            { char value[8]; g_mafia_motion_on=GetEnvironmentVariableA("PXPAR_MAFIA_UPDATE_RATES",value,sizeof value) && value[0]=='1';
              if(GetEnvironmentVariableA("PXPAR_MAFIA_CLOTH_MOTION",value,sizeof value))g_mafia_motion_on=value[0]=='1'; }
            if (classic || demo) {
                char value[8];
                mafia_benchmark_enable(demo);
                g_mafia_benchmark = GetEnvironmentVariableA("PXPAR_MAFIA_BENCHMARK",value,sizeof value) && value[0]=='1';
            }
            g_ctl->effects_schema=PC_EFFECTS_SCHEMA;g_ctl->effects_backend=PC_EFFECT_BACKEND_CPU;
            g_ctl->effects_caps=PC_EFFECT_CAP_CLOTH|PC_EFFECT_CAP_ADAPTIVE|PC_EFFECT_CAP_CPU_PHYSX;
            g_ctl->effects_status=1; g_ctl->effects_multiplier=1;
            char start[16]; if(GetEnvironmentVariableA("PXPAR_MAFIA_START_MODE",start,sizeof start)) {
                if(!_stricmp(start,"enhanced")) {g_ctl->enabled=1;g_ctl->effects_mode=1;}
                else if(!_stricmp(start,"off")) {g_ctl->effects_mode=0;g_ctl->enabled=0;}
            }
            logf_("par/mafia: Mode 3 cloth preview ready: 60 FPS target, 40-85%% authored iterations (minimum 4, never increased); native contacts/attachments/cadence retained; per-step restoration");
            if(demo)logf_("par/mafia: verified Public Demo build");
            if(g_mafia_motion_on)logf_("par/mafia/rate: quiet cloth budget ready: 1 s below 0.05 units/s at 16 sampled points, half current solver iterations (minimum 4); observed motion restores budget; movement/contact cadence unchanged");
        } else logf_("par/mafia: Mode 3 identity/setter validation failed; existing Exact/Off paths retained");
    }
}

// Called by the benchmark reader after all scene threads have joined, never during timing.
void par_cloth_bench_report(void)
{
    if (!g_cloth_on) return;
    if (g_split_on) logf_("cloth: SPLIT particles %ld, ran with a wrong start value %ld, repaired %ld, paused %ld times (ranges of %u)", g_split_live, g_split_wrongin, g_split_repaired, g_split_paused, g_split_chunk);
    smp_report();
    if (!g_model_mode) {
        for (int i = 0; i < LOAD_SLOTS; ++i) if (g_load[i].sys && g_load_model[i].best[0] >= 0) {
            SceneCost* m = &g_load_model[i];
            logf_("cloth: MODEL system %d helpers %d %d %d %d %d", i, m->best[0], m->best[1], m->best[2], m->best[3], m->best[4]);
        }
        return;
    }
    for (int i = 0; i < MODEL_SCENES; ++i) {
        SceneCost* m = &g_models[i]; if (!m->sys) continue;
        logf_("cloth: MODEL scene %d cloths %u generation %u helpers %d %d %d %d %d", i, m->cloths, m->generation,
              m->best[0], m->best[1], m->best[2], m->best[3], m->best[4]);
    }
}

void par_cloth_report(void)
{
    if (!g_cloth_on) return;
    smp_report();
    logf_("cloth: steps parallel %ld (avg %.3f ms), serial %ld (avg %.3f ms)", g_steps_par, g_steps_par ? g_wall_par_us / g_steps_par / 1000.0 : 0.0, g_steps_ser, g_steps_ser ? g_wall_ser_us / g_steps_ser / 1000.0 : 0.0);
    if(g_mafia_on&&g_mafia_motion_on)logf_("par/mafia/rate: quiet cloth steps %I64d, motion/history restores %I64d",InterlockedCompareExchange64(&g_mafia_quiet_steps,0,0),InterlockedCompareExchange64(&g_mafia_motion_restores,0,0));
    if (g_hash_on) logf_("cloth: STATE HASH %016llx over %u cloth-system steps", g_chash, g_chash_steps);
}
