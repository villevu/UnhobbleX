// overlay_dxgi_test.c - does the overlay card reach the back buffer?  Draws it with par_overlay_dxgi.c for Direct3D 10 and 11 devices, also for a Direct3D 11 device that answers as a
// Direct3D 10 one, and reads the pixels back.  Needs no window.  Not part of the loader.
// Build (Windows): cl /MT overlay_dxgi_test.c user32.lib d3d11.lib d3d10.lib dxgi.lib ; run: overlay_dxgi_test.exe
#include "par_overlay_dxgi.c"
#include <d3d11_1.h>
#include <stdarg.h>
static char g_log[300]; void logf_(const char* f, ...) { va_list a; va_start(a, f); vsnprintf(g_log, sizeof(g_log), f, a); va_end(a); }
static unsigned g_card[64 * 32];
int par_overlay_busy_enter(void) { return 1; } void par_overlay_busy_leave(void) {} void par_overlay_backbuffer(unsigned w, unsigned h) {} int par_overlay_showing(void) { return 1; }
void par_overlay_origin(int bw, int bh, int cw, int ch, int* x, int* y) { *x = *y = 8; } void par_overlay_unlock(int* l) { *l = 0; }
int par_overlay_card(const unsigned** px, int* w, int* h, unsigned* gen, int* l) { *px = g_card; *w = 64; *h = 32; *gen = 1; return 1; }
int ovl_convert_card(unsigned* d, const unsigned* s, int w, int h, int k) { for (int i = 0; i < w * h; ++i) d[i] = (s[i] & 0xFF00FF00) | (s[i] >> 16 & 255) | (s[i] & 255) << 16; return 1; }
unsigned ovs_mode(void) { return 1; } void ovs_drawn(void) {} void ovs_fault(void) {} void ovs_dxgi_ok(void) {} void ovs_unavailable(unsigned c, const char* w) { printf("unavailable: %s\n", w); }
static const GUID IID_Dev11_1 = { 0xa04bfb29, 0x08ef, 0x43d6, { 0xa4, 0x9c, 0xa9, 0xbd, 0xbd, 0xcb, 0xe6, 0x86 } };
// Stands in for the swap chain: par_overlay_dxgi.c asks it only for its device and its back buffer (so the test needs no window and no desktop)
typedef struct Chain { IDXGISwapChainVtbl* vt; IUnknown *dev, *tex; } Chain;
static HRESULT STDMETHODCALLTYPE ch_dev(IDXGISwapChain* t, REFIID id, void** p) { return ((Chain*)t)->dev->lpVtbl->QueryInterface(((Chain*)t)->dev, id, p); }
static HRESULT STDMETHODCALLTYPE ch_buf(IDXGISwapChain* t, UINT n, REFIID id, void** p) { return ((Chain*)t)->tex->lpVtbl->QueryInterface(((Chain*)t)->tex, id, p); }
static int run(const char* name, int api, D3D_FEATURE_LEVEL level, int emulate, D3D_DRIVER_TYPE type)
{
    static IDXGISwapChainVtbl vt; vt.GetDevice = ch_dev; vt.GetBuffer = ch_buf; Chain chain = { &vt, NULL, NULL }; IDXGISwapChain* sc = (IDXGISwapChain*)&chain;
    ID3D11Device* d = NULL; ID3D11DeviceContext* c = NULL; ID3D10Device* e = NULL; HRESULT hr; unsigned px = 0, out = 0;
    if (api == 11) { D3D11_TEXTURE2D_DESC t = { 320, 240, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0 }; hr = D3D11CreateDevice(NULL, type, NULL, 0, &level, 1, D3D11_SDK_VERSION, &d, NULL, &c); if (SUCCEEDED(hr)) hr = ID3D11Device_CreateTexture2D(d, &t, NULL, (ID3D11Texture2D**)&chain.tex); chain.dev = (IUnknown*)d; }
    else { D3D10_TEXTURE2D_DESC t = { 320, 240, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, { 1, 0 }, D3D10_USAGE_DEFAULT, D3D10_BIND_RENDER_TARGET, 0, 0 }; hr = D3D10CreateDevice(NULL, type == D3D_DRIVER_TYPE_WARP ? D3D10_DRIVER_TYPE_WARP : D3D10_DRIVER_TYPE_HARDWARE, NULL, 0, D3D10_SDK_VERSION, &e); if (SUCCEEDED(hr)) hr = ID3D10Device_CreateTexture2D(e, &t, NULL, (ID3D10Texture2D**)&chain.tex); chain.dev = (IUnknown*)e; }
    if (FAILED(hr)) { printf("%-52s no device (%08lX)\n", name, hr); return 0; }
    if (emulate) { ID3D11Device1* d1 = NULL; ID3DDeviceContextState* st = NULL; D3D_FEATURE_LEVEL got, ten = D3D_FEATURE_LEVEL_10_0; hr = ID3D11Device_QueryInterface(d, &IID_Dev11_1, (void**)&d1);
        if (SUCCEEDED(hr)) hr = ID3D11Device1_CreateDeviceContextState(d1, 0, &ten, 1, D3D11_SDK_VERSION, &IID_Dev10, &got, &st); if (FAILED(hr)) printf("no state %08lX ", hr); }
    void *q10 = NULL, *q11 = NULL; IDXGISwapChain_GetDevice(sc, &IID_Dev10, &q10); IDXGISwapChain_GetDevice(sc, &IID_Dev11, &q11); D3D_FEATURE_LEVEL fl = q11 ? ID3D11Device_GetFeatureLevel((ID3D11Device*)q11) : 0;
    g_logged = 0; g_log[0] = 0; par_overlay_draw_dxgi(sc, 0);
    if (api == 11) { ID3D11Texture2D *b, *t = NULL; D3D11_TEXTURE2D_DESC td; D3D11_MAPPED_SUBRESOURCE m; IDXGISwapChain_GetBuffer(sc, 0, &IID_Tex11, (void**)&b); ID3D11Texture2D_GetDesc(b, &td); td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ; td.MiscFlags = 0;
        ID3D11Device_CreateTexture2D(d, &td, NULL, &t); ID3D11DeviceContext_CopyResource(c, (ID3D11Resource*)t, (ID3D11Resource*)b); if (SUCCEEDED(ID3D11DeviceContext_Map(c, (ID3D11Resource*)t, 0, D3D11_MAP_READ, 0, &m))) { px = ((unsigned*)((char*)m.pData + 20 * m.RowPitch))[20]; out = ((unsigned*)((char*)m.pData + 100 * m.RowPitch))[200]; } }
    else { ID3D10Texture2D *b, *t = NULL; D3D10_TEXTURE2D_DESC td; D3D10_MAPPED_TEXTURE2D m; IDXGISwapChain_GetBuffer(sc, 0, &IID_Tex10, (void**)&b); ID3D10Texture2D_GetDesc(b, &td); td.Usage = D3D10_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D10_CPU_ACCESS_READ; td.MiscFlags = 0;
        ID3D10Device_CreateTexture2D(e, &td, NULL, &t); ID3D10Device_CopyResource(e, (ID3D10Resource*)t, (ID3D10Resource*)b); if (SUCCEEDED(ID3D10Texture2D_Map(t, 0, D3D10_MAP_READ, 0, &m))) { px = ((unsigned*)((char*)m.pData + 20 * m.RowPitch))[20]; out = ((unsigned*)((char*)m.pData + 100 * m.RowPitch))[200]; } }
    int ok = px == 0xFF332211 && out != px; char* a = strstr(g_log, "(Direct3D"); printf("%-52s answers as 10: %d, as 11: %d, level %x; drawn through %.11s: %s (%08X)\n", name, q10 != NULL, q11 != NULL, fl, a ? a + 1 : "nothing", ok ? "card is there" : "CARD MISSING", px);
    return !ok;
}
int main(void)
{
    int bad = 0; for (int i = 0; i < 64 * 32; ++i) g_card[i] = 0xFF112233;
    for (int k = 0; k < 2; ++k) { D3D_DRIVER_TYPE t = k ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE; printf("%s\n", k ? "-- software device" : "-- graphics card");
        bad += run("Direct3D 11", 11, D3D_FEATURE_LEVEL_11_0, 0, t); bad += run("Direct3D 11 that also answers as 10", 11, D3D_FEATURE_LEVEL_11_0, 1, t);
        bad += run("Direct3D 11, level 10.0", 11, D3D_FEATURE_LEVEL_10_0, 0, t); run("Direct3D 11, level 10.0, also as 10 (known gap)", 11, D3D_FEATURE_LEVEL_10_0, 1, t); bad += run("Direct3D 10", 10, 0, 0, t); }
    printf("%d missing\n", bad); return bad != 0;
}
