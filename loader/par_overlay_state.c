// par_overlay_state.c - the overlay's on/off switch and status, see par_overlay_state.h.
#include "par_overlay_state.h"
#include "par_overlay.h"

extern void logf_(const char* fmt, ...);

#ifdef _WIN32
#include <windows.h>
#define LOAD(p)         (*(volatile unsigned*)(p))
#define STORE(p, v)     (*(volatile unsigned*)(p) = (unsigned)(v))
#define XCHG(p, v)      ((unsigned)InterlockedExchange((volatile LONG*)(p), (LONG)(v)))
#define CAS(p, nv, ov)  ((unsigned)InterlockedCompareExchange((volatile LONG*)(p), (LONG)(nv), (LONG)(ov)))      /* returns the value that was there */
#else                                                                    /* the portable test build (gcc / clang) */
#define LOAD(p)         __atomic_load_n((p), __ATOMIC_SEQ_CST)
#define STORE(p, v)     __atomic_store_n((p), (unsigned)(v), __ATOMIC_SEQ_CST)
#define XCHG(p, v)      __atomic_exchange_n((p), (unsigned)(v), __ATOMIC_SEQ_CST)
static unsigned cas_portable(volatile unsigned* p, unsigned nv, unsigned ov) { __atomic_compare_exchange_n(p, &ov, nv, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); return ov; }
#define CAS(p, nv, ov)  cas_portable((p), (nv), (ov))
#endif

static volatile unsigned g_own[2];                           // used until ovs_attach: the module never touches a null pointer
static volatile unsigned* g_mode = &g_own[0];
static volatile unsigned* g_status = &g_own[1];
static volatile unsigned g_seen;                             // the mode as of the last log line: ovs_tick logs changes nobody else announced (the panel's check box)
static volatile unsigned g_last_on = 1;
static volatile unsigned g_saved;                            // the mode that was on when the overlay became unavailable

static const char* name(unsigned m) { return m == OVL_MODE_OFF ? "off" : m == OVL_MODE_FULL ? "full" : "simple"; }   // (any other non-zero value shows the simple card)
static unsigned code(void) { return LOAD(g_status) & 0xFFu; }
static void set_status(unsigned c) { XCHG(g_status, PC_OVL_SUPPORTED | c); }
static int move_status(unsigned from, unsigned to)           // 1 when the status was `from` and is `to` now
{
    return CAS(g_status, PC_OVL_SUPPORTED | to, PC_OVL_SUPPORTED | from) == (PC_OVL_SUPPORTED | from);
}
static void unavailable_status(unsigned c)                   // not over FAILED
{
    for (;;) {
        unsigned cur = LOAD(g_status);
        if ((cur & 0xFFu) == PC_OVL_FAILED) return;
        if (CAS(g_status, PC_OVL_SUPPORTED | c, cur) == cur) return;
    }
}
static void force_mode(unsigned m) { STORE(g_mode, m); STORE(&g_seen, m); }       // a change the loader makes (and logs) itself

void ovs_attach(volatile unsigned* mode, volatile unsigned* status)
{
    g_mode = mode ? mode : &g_own[0]; g_status = status ? status : &g_own[1];
    STORE(g_status, PC_OVL_SUPPORTED | PC_OVL_WAITING);
    STORE(&g_last_on, 1); STORE(&g_saved, 0); STORE(&g_seen, LOAD(g_mode));
}

// ---- the position.  One word again (x and y packed, par_overlay_state.h), written by the panel, the key thread and the configuration; readers take it as it is.
static volatile unsigned g_own_pos = PC_OVL_POS_PACK(0, 0);   // used until ovs_attach_pos
static volatile unsigned* g_posw = &g_own_pos;
static volatile unsigned g_pos_good = PC_OVL_POS_PACK(0, 0);  // the last word that was a position: what a word that is none is read as, and put back as
static volatile unsigned g_pos_logged = PC_OVL_POS_PACK(0, 0);   // as of the last log line (a change nobody announced is the panel's)
static volatile unsigned g_pos_pending = PC_OVL_POS_PACK(0, 0);  // seen on the previous tick: a change is logged when it is seen twice, so a drag in the panel makes one line

static int clamp_pm(int v) { return v < 0 ? 0 : (v > OVL_POS_MAX ? OVL_POS_MAX : v); }
static void pos_publish(int fx, int fy)                      // a change the loader makes (and logs) itself
{
    unsigned w = PC_OVL_POS_PACK(clamp_pm(fx), clamp_pm(fy));
    STORE(g_posw, w); STORE(&g_pos_good, w); STORE(&g_pos_logged, w); STORE(&g_pos_pending, w);
}
static unsigned pos_word(void)
{
    unsigned w = LOAD(g_posw);
    if (PC_OVL_POS_VALID(w)) { STORE(&g_pos_good, w); return w; }
    return LOAD(&g_pos_good);
}

void ovs_attach_pos(volatile unsigned* pos) { g_posw = pos ? pos : &g_own_pos; pos_publish(0, 0); }
void ovs_config_pos(int fx, int fy) { pos_publish(fx, fy); }
void ovs_pos(int* fx, int* fy) { unsigned w = pos_word(); *fx = PC_OVL_POS_X(w); *fy = PC_OVL_POS_Y(w); }

void ovs_pos_hotkey(void)
{
    int fx, fy, nx, ny; char where[48];
    if (ovs_failed()) { logf_("par/overlay: switched off after an error - restart the game to try again"); return; }
    if (ovs_inert()) { logf_("par/overlay: not available in this game (see the earlier par/overlay line)"); return; }
    if (LOAD(g_mode) == OVL_MODE_OFF) return;                // nothing to move (the popup alone is not worth a key of its own)
    ovs_pos(&fx, &fy);
    ovl_pos_next(fx, fy, &nx, &ny);
    pos_publish(nx, ny);
    ovl_pos_name(nx, ny, where, sizeof(where));
    logf_("par/overlay: position %s (hotkey)", where);
}

void ovs_pos_tick(void)
{
    unsigned w = LOAD(g_posw), good;
    if (!PC_OVL_POS_VALID(w)) {                              // a stale zero or junk: put the last position back (not over a valid word a writer has stored since)
        good = LOAD(&g_pos_good);
        CAS(g_posw, good, w);
        return;
    }
    STORE(&g_pos_good, w);
    if (w == LOAD(&g_pos_logged)) { STORE(&g_pos_pending, w); return; }
    if (w == LOAD(&g_pos_pending)) {
        char where[48];
        ovl_pos_name(PC_OVL_POS_X(w), PC_OVL_POS_Y(w), where, sizeof(where));
        STORE(&g_pos_logged, w);
        logf_("par/overlay: position %s (panel)", where);
    } else STORE(&g_pos_pending, w);
}

void ovs_config_mode(unsigned mode) { force_mode(mode); }
unsigned ovs_mode(void) { return LOAD(g_mode); }
int ovs_failed(void) { return code() == PC_OVL_FAILED; }
int ovs_inert(void) { unsigned c = code(); return c == PC_OVL_NO_DXGI || c == PC_OVL_NO_FPS || c == PC_OVL_NO_HOOK || c == PC_OVL_NO_API; }

void ovs_toggle(void)
{
    unsigned m;
    if(ovs_failed() || ovs_inert())return;
    m=LOAD(g_mode);
    if(m)STORE(&g_last_on,m);
    force_mode(m ? OVL_MODE_OFF : LOAD(&g_last_on));
    logf_("par/overlay: %s (hotkey)",name(LOAD(g_mode)));
}

void ovs_hotkey(void)
{
    unsigned m;
    if (ovs_failed()) { logf_("par/overlay: switched off after an error - restart the game to try again"); return; }
    if (ovs_inert()) { logf_("par/overlay: not available in this game (see the earlier par/overlay line)"); return; }
    m = LOAD(g_mode);
    if (m == OVL_MODE_OFF) return;  // The base overlay remains controlled by the panel/config.
    m = m == OVL_MODE_FULL ? OVL_MODE_SIMPLE : OVL_MODE_FULL;
    force_mode(m);
    logf_("par/overlay: %s (hotkey)", name(m));
}

// The mode goes to off first and the status changes last: the status is what lets ovs_frame9 act, and it must find the saved mode in place.
void ovs_unavailable(unsigned c, const char* why)
{
    unsigned m = LOAD(g_mode);
    if (m != OVL_MODE_OFF) { STORE(&g_saved, m); logf_("par/overlay: not available: %s", why); }
    force_mode(OVL_MODE_OFF);
    unavailable_status(c);
}

// NO_DXGI and NO_HOOK are verdicts about one API's path, and a frame that arrives through a path that works shows the verdict does not hold for the game as a whole: a Direct3D 9 frame of the
// main window (a game that shows both), a DXGI back buffer that can take the card after all (a resize, a mode change), a frame through a hook that was reported as not installed (the other
// API's hook failed first).  Then the overlay is available again and comes back on if it was on.  NO_FPS is not undone (the hooks are off by file) and neither is FAILED.
// One load per frame in the normal case.
static void undo_unavailable(const char* what)
{
    unsigned c = code();
    if ((c == PC_OVL_NO_DXGI || c == PC_OVL_NO_HOOK) && move_status(c, PC_OVL_WAITING)) {
        unsigned m = XCHG(&g_saved, 0);
        if (m != OVL_MODE_OFF) force_mode(m);
        logf_("par/overlay: %s - available now%s", what, m ? ", switched on again" : "");
    }
}
void ovs_frame9(void) { undo_unavailable("the game presents with Direct3D 9 after all"); }
void ovs_dxgi_ok(void) { undo_unavailable("the Direct3D 10/11 back buffer can take the card now"); }
unsigned ovs_status(void) { return code(); }

void ovs_drawn(void) { if (code() == PC_OVL_WAITING) move_status(PC_OVL_WAITING, PC_OVL_ACTIVE); }

void ovs_fault(void) { set_status(PC_OVL_FAILED); force_mode(OVL_MODE_OFF); }

int ovs_tick(void)
{
    unsigned m = LOAD(g_mode);
    if(m)STORE(&g_last_on,m);
    if (m != LOAD(&g_seen)) { STORE(&g_seen, m); logf_("par/overlay: %s (panel)", name(m)); }   // the hotkey and the loader itself log their own changes
    if (m != OVL_MODE_OFF && (ovs_failed() || ovs_inert())) { force_mode(OVL_MODE_OFF); m = OVL_MODE_OFF; }   // the panel (or a stale view of it) asked for what cannot work
    if (m == OVL_MODE_OFF) { move_status(PC_OVL_ACTIVE, PC_OVL_WAITING); return 0; }              // nothing is shown now: the next switch-on starts waiting again
    return !(ovs_failed() || ovs_inert());
}
