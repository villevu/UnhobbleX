// par_overlay_dxgi.c - the overlay in Direct3D 10 / 11 games, which present through DXGI.  The card itself, the options and the refresh thread are in par_overlay_gfx.c, the on/off
// switch and the status in par_overlay_state.c; design notes and limits are in docs/OVERLAY.md.
//
// Right before the game's own IDXGISwapChain::Present (called from the hook in par_fps.c, on the game's render thread) the card is written straight into the back buffer with
// UpdateSubresource.  That needs no shader, no render state, no view and no resource that outlives the call, so nothing of the game's has to be saved and restored, the game's
// ResizeBuffers never finds a reference of ours on the back buffer (it fails while any exists), and exclusive fullscreen and alt-tab need no special care.  What it cannot do: blend
// (the card is opaque), write into a multisampled back buffer, or into a format other than 8-bit RGBA / BGRA.  In those cases the log says why and the panel's check box is unavailable
// (status NO_DXGI); the back buffer is looked at again every 16th frame in that state (par_fps.c), so a resize or mode change that fixes it brings the overlay back.
#include "par_overlay.h"
#include "par_overlay_gfx.h"
#include "par_overlay_state.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#define COBJMACROS
#define CINTERFACE
#include <dxgi.h>
#include <d3d11.h>   // before d3d10.h: the Windows SDK refuses d3d10.h ahead of d3d10_1.h, which d3d11.h pulls in
#include <d3d10.h>

extern void logf_(const char* fmt, ...);

// interface ids, written out so that the loader needs no dxguid.lib
static const GUID IID_Dev11 = { 0xdb6f6ddb, 0xac77, 0x4e88, { 0x82, 0x53, 0x81, 0x9d, 0xf9, 0xbb, 0xf1, 0x40 } };      // ID3D11Device
static const GUID IID_Tex11 = { 0x6f15aaf2, 0xd208, 0x4e89, { 0x9a, 0xb4, 0x48, 0x95, 0x35, 0xd3, 0x4f, 0x9c } };      // ID3D11Texture2D
static const GUID IID_Dev10 = { 0x9b7e4c0f, 0x342c, 0x4106, { 0xa1, 0x9f, 0x4f, 0x27, 0x04, 0xf6, 0x89, 0xf0 } };      // ID3D10Device
static const GUID IID_Tex10 = { 0x9b7e4c04, 0x342c, 0x4106, { 0xa1, 0x9f, 0x4f, 0x27, 0x04, 0xf6, 0x89, 0xf0 } };      // ID3D10Texture2D

#define DX_MAX_FAILS 30                          // frames in a row in which a Direct3D call failed, before the overlay gives up

// Everything one frame holds on to.  Kept in a static (only the render thread uses it, one draw at a time) so that dx_finish() can run after a fault as well.
typedef struct DxFrame {
    int api;                                     // 11 or 10 once the swap chain's device is known
    ID3D11Device* dev11; ID3D11DeviceContext* ctx11; ID3D11Texture2D* bb11; ID3D11Predicate* pred11; BOOL pred11_value;
    ID3D10Device* dev10; ID3D10Texture2D* bb10; ID3D10Predicate* pred10; BOOL pred10_value;
    int pred_cleared;                            // the game had predication set: it is off for our write and goes back on in dx_finish
    int lock_held;                               // set while par_overlay_card copies the card under the card lock (for a fault in there; it is not held while Direct3D is called)
} DxFrame;
static DxFrame g_dx;

typedef struct DxBuf { UINT w, h, samples; DXGI_FORMAT fmt; } DxBuf;      // what the frame needs to know about the back buffer, from either API

static int g_fail, g_logged;                     // failed frames in a row; the first successful draw is logged once per API (bit 0: Direct3D 11, bit 1: Direct3D 10)
static char g_why[200];
static unsigned* g_conv; static size_t g_conv_cap;                          // the card as R8G8B8A8 (the only layout that needs a copy)
static unsigned g_conv_gen; static int g_conv_w, g_conv_h;

// The 8-bit formats a swap chain of these games has, in the two channel orders: the card's bytes are copied as they are, so UNORM, UNORM_SRGB and TYPELESS all take the same bytes.
static int px_kind(DXGI_FORMAT f)
{
    switch (f) {
    case DXGI_FORMAT_B8G8R8A8_TYPELESS: case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8X8_TYPELESS: case DXGI_FORMAT_B8G8R8X8_UNORM: case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB: return OVL_PX_BGRA8;
    case DXGI_FORMAT_R8G8B8A8_TYPELESS: case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return OVL_PX_RGBA8;
    default: return 0;
    }
}

// Lets go of everything the frame holds, in this order: the card lock, predication back on, then the references.  Also runs after a fault, and then it can run twice for one frame (a fault
// inside one of the Release calls below): what is to be let go of is moved out of g_dx first, so a second run finds nothing and no reference is released twice.  The price is that a fault
// in a Release leaks whatever came after it, which is better than a double release in the game's process.
static void dx_finish(void)
{
    DxFrame f;
    par_overlay_unlock(&g_dx.lock_held);
    f = g_dx;
    memset(&g_dx, 0, sizeof(g_dx));
    if (f.pred_cleared) {
        if (f.api == 11 && f.ctx11) ID3D11DeviceContext_SetPredication(f.ctx11, f.pred11, f.pred11_value);
        else if (f.api == 10 && f.dev10) ID3D10Device_SetPredication(f.dev10, f.pred10, f.pred10_value);
    }
    if (f.pred11) ID3D11Predicate_Release(f.pred11);
    if (f.ctx11) ID3D11DeviceContext_Release(f.ctx11);
    if (f.bb11) ID3D11Texture2D_Release(f.bb11);
    if (f.dev11) ID3D11Device_Release(f.dev11);
    if (f.pred10) ID3D10Predicate_Release(f.pred10);
    if (f.bb10) ID3D10Texture2D_Release(f.bb10);
    if (f.dev10) ID3D10Device_Release(f.dev10);
}

// Asks the swap chain for its device as one API and, if it is one, for back buffer 0 and its size, format and sample count.
// Returns 0 when that worked, 1 when the device does not answer as this API, -1 when a call failed (try again next frame).
static int dx_try10(IDXGISwapChain* sc, DxBuf* b)
{
    DxFrame* f = &g_dx; D3D10_TEXTURE2D_DESC d;
    if (FAILED(IDXGISwapChain_GetDevice(sc, &IID_Dev10, (void**)&f->dev10)) || !f->dev10) { f->dev10 = NULL; return 1; }
    f->api = 10;
    if (FAILED(IDXGISwapChain_GetBuffer(sc, 0, &IID_Tex10, (void**)&f->bb10)) || !f->bb10) { f->bb10 = NULL; return -1; }
    ID3D10Texture2D_GetDesc(f->bb10, &d);
    b->w = d.Width; b->h = d.Height; b->samples = d.SampleDesc.Count; b->fmt = d.Format;
    return 0;
}
static int dx_try11(IDXGISwapChain* sc, DxBuf* b)
{
    DxFrame* f = &g_dx; D3D11_TEXTURE2D_DESC d;
    if (FAILED(IDXGISwapChain_GetDevice(sc, &IID_Dev11, (void**)&f->dev11)) || !f->dev11) { f->dev11 = NULL; return 1; }
    f->api = 11;
    if (FAILED(IDXGISwapChain_GetBuffer(sc, 0, &IID_Tex11, (void**)&f->bb11)) || !f->bb11) { f->bb11 = NULL; return -1; }
    ID3D11Texture2D_GetDesc(f->bb11, &d);
    b->w = d.Width; b->h = d.Height; b->samples = d.SampleDesc.Count; b->fmt = d.Format;
    return 0;
}

// Finds the swap chain's device and its back buffer 0.  Which API is asked first matters: a Direct3D 10 device also answers as a Direct3D 11 device (fpstest -Mode d3d10),
// and Metro: Last Light's Direct3D 11 device also answers as a Direct3D 10 one (Windows 10 19045, AMD); either way a card written through the other API never reaches the
// back buffer.  A process can only have a real Direct3D 10 device when d3d10.dll or d3d10_1.dll is loaded, so Direct3D 10 goes first only then.  Decided once
// (GetModuleHandle takes the loader lock, and this runs every frame).
// Returns 0 when that worked, -1 when a call failed (try again next frame), -2 when this swap chain cannot take the card at all (*why says why).
static int dx_acquire(IDXGISwapChain* sc, DxBuf* b, const char** why)
{
    static int prefer10 = -1; int r;
    if (prefer10 < 0) {
        prefer10 = GetModuleHandleA("d3d10.dll") != NULL || GetModuleHandleA("d3d10_1.dll") != NULL;
        logf_("par/overlay: %s", prefer10 ? "d3d10 is loaded - Direct3D 10 is asked first" : "no d3d10 loaded - Direct3D 11 is asked first");
    }
    if (prefer10 && (r = dx_try10(sc, b)) != 1) return r;
    if ((r = dx_try11(sc, b)) != 1) return r;
    if (!prefer10 && (r = dx_try10(sc, b)) != 1) return r;
    *why = "the swap chain's device is neither a Direct3D 11 nor a Direct3D 10 device";
    return -2;
}

// One frame.  probe_only stops after the checks (is this back buffer one the card can go into?).  Returns 1 drawn (or, when probing, yes), 0 nothing to do (no card yet, no room),
// -1 a call failed, -2 this back buffer cannot take the card (*why says why).
static int dx_draw(IDXGISwapChain* sc, int probe_only, const char** why)
{
    DxFrame* f = &g_dx; DxBuf b = { 0, 0, 0, DXGI_FORMAT_UNKNOWN }; const unsigned* px = NULL; const unsigned* data; int cw = 0, ch = 0, kind, x, y, r; unsigned gen = 0;
    memset(f, 0, sizeof(*f));
    r = dx_acquire(sc, &b, why);
    if (r) return r;
    if (b.samples > 1) { *why = "the back buffer is multisampled"; return -2; }
    kind = px_kind(b.fmt);
    if (!kind) { snprintf(g_why, sizeof(g_why), "the back buffer format (DXGI_FORMAT %d) is not 8-bit RGBA or BGRA", (int)b.fmt); *why = g_why; return -2; }
    if (probe_only) return 1;

    par_overlay_backbuffer(b.w, b.h);                                         // (the refresh thread renders the card at the right scale once it knows this)
    if (!par_overlay_card(&px, &cw, &ch, &gen, &f->lock_held)) return 0;     // (the rows to show this frame: the card and the unfolded part of the popup)
    if ((UINT)cw > b.w || (UINT)ch > b.h) return 0;                           // a very small window: no room
    data = px;
    if (kind == OVL_PX_RGBA8) {                                               // red and blue trade places; converted again only when the card, or its size, changed
        size_t n = (size_t)cw * (size_t)ch;
        if (n > g_conv_cap) { free(g_conv); g_conv = (unsigned*)malloc(n * sizeof(unsigned)); g_conv_cap = g_conv ? n : 0; g_conv_gen = 0; }
        if (!g_conv) return -1;
        if (gen != g_conv_gen || cw != g_conv_w || ch != g_conv_h) {
            if (!ovl_convert_card(g_conv, px, cw, ch, OVL_PX_RGBA8)) return -1;
            g_conv_gen = gen; g_conv_w = cw; g_conv_h = ch;
        }
        data = g_conv;
    }
    par_overlay_origin((int)b.w, (int)b.h, cw, ch, &x, &y);

    if (f->api == 11) {
        D3D11_BOX box;
        box.left = (UINT)x; box.top = (UINT)y; box.front = 0; box.right = (UINT)(x + cw); box.bottom = (UINT)(y + ch); box.back = 1;
        ID3D11Device_GetImmediateContext(f->dev11, &f->ctx11);
        if (!f->ctx11) return -1;
        ID3D11DeviceContext_GetPredication(f->ctx11, &f->pred11, &f->pred11_value);       // predication would skip the write when the game's predicate is false
        if (f->pred11) { ID3D11DeviceContext_SetPredication(f->ctx11, NULL, FALSE); f->pred_cleared = 1; }
        ID3D11DeviceContext_UpdateSubresource(f->ctx11, (ID3D11Resource*)f->bb11, 0, &box, data, (UINT)cw * 4u, 0);
    } else {
        D3D10_BOX box;
        box.left = (UINT)x; box.top = (UINT)y; box.front = 0; box.right = (UINT)(x + cw); box.bottom = (UINT)(y + ch); box.back = 1;
        ID3D10Device_GetPredication(f->dev10, &f->pred10, &f->pred10_value);
        if (f->pred10) { ID3D10Device_SetPredication(f->dev10, NULL, FALSE); f->pred_cleared = 1; }
        ID3D10Device_UpdateSubresource(f->dev10, (ID3D10Resource*)f->bb10, 0, &box, data, (UINT)cw * 4u, 0);
    }
    if (!(g_logged & (f->api == 11 ? 1 : 2))) {
        g_logged |= f->api == 11 ? 1 : 2;
        logf_("par/overlay: first card drawn (Direct3D %d): %dx%d at (%d,%d) on a %ux%u back buffer (DXGI_FORMAT %d)", f->api, cw, ch, x, y, b.w, b.h, (int)b.fmt);
    }
    return 1;
}

void par_overlay_draw_dxgi(void* swapchain, unsigned flags)
{
    const char* why = ""; int r;
    if (!swapchain || !par_overlay_showing()) return;                         // the card is on, or the mode popup is open
    if (flags & DXGI_PRESENT_TEST) return;                                    // only asks whether the window can be seen: nothing is presented
    if (!par_overlay_busy_enter()) return;
    r = dx_draw((IDXGISwapChain*)swapchain, 0, &why);
    dx_finish();
    if (r == 1) { g_fail = 0; if (ovs_mode() != OVL_MODE_OFF) ovs_drawn(); }    // (the popup alone does not make the card's status ACTIVE)
    else if (r == -2) {                                                       // logged once: the mode goes to off, so this is not called again until the status is NO_DXGI no more
        char msg[260]; g_fail = 0;
        snprintf(msg, sizeof(msg), "the Direct3D 10/11 back buffer cannot take the card (%s)", why);
        ovs_unavailable(PC_OVL_NO_DXGI, msg);
    }
    else if (r < 0 && ++g_fail >= DX_MAX_FAILS) {                             // many failed frames in a row: give up instead of disturbing the game
        ovs_fault();
        logf_("par/overlay: Direct3D 10/11 calls keep failing (%d frames in a row) - the overlay is switched off for this run", g_fail);
    }
    par_overlay_busy_leave();
}

void par_overlay_dxgi_probe(void* swapchain)
{
    const char* why = "";
    if (!swapchain || !par_overlay_busy_enter()) return;
    if (dx_draw((IDXGISwapChain*)swapchain, 1, &why) == 1) ovs_dxgi_ok();
    dx_finish();
    par_overlay_busy_leave();
}

// The caller caught an exception in par_overlay_draw_dxgi or par_overlay_dxgi_probe.  Let go of what the frame holds as far as that is possible, switch the overlay off for this run.
void par_overlay_dxgi_fault(unsigned code)
{
    ovs_fault();
    logf_("par/overlay: exception %08X while drawing in a Direct3D 10/11 game - the overlay is switched off for this run", code);
    __try { dx_finish(); }
    __except (EXCEPTION_EXECUTE_HANDLER) {                                    // (a second fault: what dx_finish had not released yet stays unreleased, see there)
        logf_("par/overlay: the Direct3D objects could not be released after the exception");
        par_overlay_unlock(&g_dx.lock_held);
        memset(&g_dx, 0, sizeof(g_dx));
    }
    par_overlay_busy_leave();
}
