// par_overlay_state.h - the overlay's on/off switch and status in the control block (ParCtl.overlay_mode / overlay_status, see par_ctl.h).
//
// Portable: no Direct3D and no Windows calls beyond interlocked operations, so minisim/overlay_state_test.c runs it on any machine - the sequences one by one, and a threaded stress
// test of the threads that really touch it (the panel process writing the mode, the key thread, the 100 ms refresh thread, the render thread, the fps thread).
#ifndef PAR_OVERLAY_STATE_H
#define PAR_OVERLAY_STATE_H

// ParCtl.overlay_status: the loader sets PC_OVL_SUPPORTED as soon as the block exists (an older loader leaves the whole word 0, which is how the UI tells it has no overlay),
// the low byte says what the overlay is doing.  While the code is NO_DXGI, NO_FPS, NO_HOOK or FAILED the loader keeps overlay_mode at 0: the UI shows the switch as unavailable.
#define PC_OVL_SUPPORTED 0x100
#define PC_OVL_WAITING   0                  // nothing drawn yet (or off): the card appears with the game's next frame once the overlay is on
#define PC_OVL_ACTIVE    1                  // the card has been drawn since the overlay was last switched on
#define PC_OVL_NO_DXGI   2                  // a Direct3D 10/11 (DXGI) game whose back buffer cannot take the card: multisampled, a format other than 8-bit RGBA / BGRA, or no Direct3D 10/11 device
#define PC_OVL_NO_FPS    3                  // par_nofps.txt switches the Present hooks off, and with them the overlay
#define PC_OVL_FAILED    4                  // an exception or repeated Direct3D failures switched it off for this run
#define PC_OVL_NO_HOOK   5                  // a Present hook (Direct3D 9, or DXGI) could not be installed and no frame has come through the other one
#define PC_OVL_NO_API    6                  // the game renders with OpenGL: frames are counted (SwapBuffers), the card is drawn with Direct3D only

// ParCtl.overlay_pos (0x138; both sides write it): where the card sits on the screen.  0 = a loader from before the position existed (the panel then has nothing to move); otherwise
// PC_OVL_POS_SET | fy << 16 | fx with fx, fy in permille 0..1000 (par_overlay.h OVL_POS_*): one word, so a reader never sees the x of one position with the y of another.  The loader fills it
// when it starts (from par_overlay.txt, default top-left) and takes it back from anything that is not a position (a stale zero, junk).
#define PC_OVL_POS_SET        0x80000000u
#define PC_OVL_POS_PACK(x, y) (PC_OVL_POS_SET | ((unsigned)(y) << 16) | (unsigned)(x))
#define PC_OVL_POS_X(w)       ((int)((w) & 0xFFFFu))
#define PC_OVL_POS_Y(w)       ((int)(((w) >> 16) & 0x7FFFu))
#define PC_OVL_POS_VALID(w)   (((w) & PC_OVL_POS_SET) != 0 && PC_OVL_POS_X(w) <= 1000 && PC_OVL_POS_Y(w) <= 1000)

// The status is one word that only changes through interlocked operations, so threads that race always leave a state that makes sense:
//   WAITING <-> ACTIVE (render thread: drawn, refresh thread: switched off), NO_DXGI / NO_HOOK -> WAITING (a frame arrives through a path that works),
//   any -> NO_DXGI / NO_FPS / NO_HOOK (never over FAILED), any -> FAILED (final).
// "Unavailable" is derived from that word, there is no second flag to get out of step with it.

void     ovs_attach(volatile unsigned* mode, volatile unsigned* status);   // once, before any thread uses the module: the two words of the control block (status becomes SUPPORTED | WAITING)
void     ovs_attach_pos(volatile unsigned* pos);   // once, right after ovs_attach: the position word of the control block (without this call the module keeps the position to itself)
void     ovs_config_mode(unsigned mode);       // the mode named by par_overlay.txt / PXPAR_OVERLAY (before the threads start)
void     ovs_config_pos(int fx, int fy);       // the position named by par_overlay.txt / PXPAR_OVERLAY, permille (before the threads start; clamped)
void     ovs_pos(int* fx, int* fy);            // the position now, permille, whoever set it (the panel, the key); the last good one if the word holds something that is none
void     ovs_pos_hotkey(void);                 // key thread: the next anchor round the screen; does nothing while the overlay is off, and is refused (and logged) while unavailable or failed
void     ovs_pos_tick(void);                   // refresh thread, every 100 ms: logs a position the panel set once it has stayed for two ticks (a drag is not logged step by step), heals a word that holds junk
unsigned ovs_mode(void);                       // the switch: 0 off, else on.  The panel and the hotkey write it too
int      ovs_failed(void);                     // status FAILED
int      ovs_inert(void);                      // status NO_DXGI / NO_FPS / NO_HOOK: this game cannot show the overlay
void     ovs_toggle(void);                     // F8: on/off, remembering the last visible mode
void     ovs_hotkey(void);                     // key thread: simple <-> full; off stays off (refused, and logged, while unavailable or failed)
void     ovs_unavailable(unsigned code, const char* why);   // PC_OVL_NO_DXGI (the DXGI path, render thread) / NO_FPS / NO_HOOK (fps thread).  Mode goes to 0; the mode that was on is kept for the next two
void     ovs_frame9(void);                     // render thread, every frame of the main window that reaches the Direct3D 9 hook: undoes a NO_DXGI or NO_HOOK verdict (and the mode that was on)
void     ovs_dxgi_ok(void);                    // render thread, while the status is NO_DXGI or NO_HOOK: the DXGI back buffer can take the card now (after a resize, say) - undoes the verdict the same way
unsigned ovs_status(void);                     // the PC_OVL_* code
void     ovs_drawn(void);                      // render thread: a card was drawn (WAITING -> ACTIVE)
void     ovs_fault(void);                      // render thread: an exception or repeated failures - FAILED, mode 0, final
int      ovs_tick(void);                       // refresh thread, every 100 ms: logs a change made from the panel, forces the mode to 0 where it cannot work, lets ACTIVE go back to
                                               // WAITING while off.  Returns non-zero when cards should be rendered (the overlay is on and can work)

#endif
