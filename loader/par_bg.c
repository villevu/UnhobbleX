// par_bg.c - keep a windowed game running at full size while another program has the focus (opt-in: an empty "par_bgactive.txt" next to the loader).
//
// Some games stop or shrink when they are not the active window: the Cryostasis Tech Demo never starts its scene if it was not activated once, and
// collapses its window to 0x0 when it loses the focus. Both come from the game asking Windows whether it is active, so the answer is changed:
//   * the game exe's imports of GetActiveWindow / GetForegroundWindow / GetFocus return the game's main window (only the exe's own import table is
//     patched; system DLLs, the loader's hotkeys and every other caller still see the real foreground window),
//   * the main window is subclassed: WM_ACTIVATEAPP / WM_ACTIVATE / WM_NCACTIVATE reach the game as "active", WM_KILLFOCUS is swallowed,
//   * once its graphics are up (par_fps.c has hooked Present, or a frame was presented; at most 15 s after the window appeared) the window gets
//     one synthetic activation, so a game started behind another window begins running. Metro 2033 draws nothing until it is activated, but posted
//     as soon as its window appeared the activation reached it while it was still initialising: it crashed (an access violation just after
//     creating the PhysX SDK) or stayed paused.
//   * while another program is in front, the exe's ShowWindow / SetWindowPos do not activate the game window (it appears behind, without
//     taking the focus) and its SetCursorPos does nothing (a game that believes it is active must not move the user's mouse).  Clicking the
//     game window brings it to the front as usual, and then all three behave normally.
// Input still belongs to the real foreground program. The optional scene free-mouse profile starts released: click in the game's client area to
// allow normal mouse capture, then Esc or loss of focus releases it. Background games never warp or capture the foreground program's pointer.
// Started from the loader's attach (the exe's imports are bound by then, before the game can create a window) and again from par_fps_start
// (games that load the loader later); only the first call does anything.
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "par_ctl.h"

extern void logf_(const char* fmt, ...);

static HWND volatile g_main;                     // the game's main window once found
static int g_on;                                 // par_bgactive.txt was found
static int g_free_mouse;                         // process-scoped scene launcher opt-in
static int g_background_launch=1;                // legacy background flags keep their behavior; scene UI opts into front launch
static int g_launch_activated;
static volatile LONG g_mouse_captured;           // starts released; client click captures, Esc/focus loss releases
static UINT g_release_mouse_message;
static UINT g_capture_mouse_message;
static WNDPROC g_orig_proc;
static int g_unicode;
static HHOOK g_input_hook;
typedef HWND (WINAPI *hwnd_fn)(void);
static hwnd_fn g_orig_active, g_orig_fg, g_orig_focus;

static HWND WINAPI fake_active(void)  { HWND w = g_main; return w && IsWindow(w) ? w : g_orig_active(); }
static HWND WINAPI fake_fg(void)      { HWND w = g_main; return w && IsWindow(w) ? w : g_orig_fg(); }
static HWND WINAPI fake_focus(void)   { HWND w = g_main; return w && IsWindow(w) ? w : g_orig_focus(); }

typedef BOOL (WINAPI *show_fn)(HWND, int);
typedef BOOL (WINAPI *setpos_fn)(HWND, HWND, int, int, int, int, UINT);
typedef BOOL (WINAPI *cursor_fn)(int, int);
static show_fn g_orig_show; static setpos_fn g_orig_setpos; static cursor_fn g_orig_cursor;

static int game_in_front(void)                 // the real foreground window (only the exe's imports are patched) belongs to this process
{
    HWND f = GetForegroundWindow(); DWORD pid = 0;
    if (f) GetWindowThreadProcessId(f, &pid);
    return pid == GetCurrentProcessId();
}
static BOOL WINAPI fake_show(HWND h, int cmd)
{
    if ((g_background_launch || g_launch_activated) && !game_in_front()) { if (cmd == SW_SHOWNORMAL || cmd == SW_RESTORE || cmd == SW_SHOWDEFAULT) cmd = SW_SHOWNOACTIVATE; else if (cmd == SW_SHOW) cmd = SW_SHOWNA; }
    return g_orig_show(h, cmd);
}
static BOOL WINAPI fake_setpos(HWND h, HWND after, int x, int y, int cx, int cy, UINT flags)
{
    if ((g_background_launch || g_launch_activated) && !game_in_front()) { flags |= SWP_NOACTIVATE; if (after == HWND_TOP || after == HWND_TOPMOST) flags |= SWP_NOZORDER; }
    return g_orig_setpos(h, after, x, y, cx, cy, flags);
}
static int mouse_captured(void) { return g_mouse_captured && game_in_front(); }
static BOOL WINAPI fake_cursor(int x, int y) { return game_in_front() && (!g_free_mouse || mouse_captured()) ? g_orig_cursor(x, y) : TRUE; }
static BOOL clip_scene_client(HWND window)
{
    RECT rect;
    if(!GetClientRect(window,&rect) || rect.right<=rect.left || rect.bottom<=rect.top)return FALSE;
    MapWindowPoints(window,NULL,(POINT*)&rect,2);
    return ClipCursor(&rect);
}
static BOOL WINAPI free_clip(const RECT* rect) { (void)rect;return mouse_captured() ? clip_scene_client(g_main) : ClipCursor(NULL); }
// In released mode satisfy games' show/hide loops without hiding the pointer.
static int WINAPI free_show_cursor(BOOL show) { return mouse_captured() ? ShowCursor(show) : (show ? 1 : -1); }
static HCURSOR WINAPI free_set_cursor(HCURSOR cursor) { return SetCursor(mouse_captured() ? cursor : (cursor ? cursor : LoadCursor(NULL,IDC_ARROW))); }
static HWND WINAPI free_capture(HWND window) { if(mouse_captured())return SetCapture(window); ReleaseCapture(); return NULL; }

static void release_scene_mouse(void)
{
    if(!InterlockedExchange(&g_mouse_captured,0))return;
    ClipCursor(NULL); ReleaseCapture();
    // ShowCursor is a per-thread count. Run on the window thread and bound the
    // adjustment in case the game has left an unusually negative count.
    for(int i=0;i<32 && ShowCursor(TRUE)<0;i++) {}
    SetCursor(LoadCursor(NULL,IDC_ARROW));
    logf_("par/bg: scene mouse released");
}
static void capture_scene_mouse(HWND window)
{
    if(!game_in_front() || InterlockedExchange(&g_mouse_captured,1))return;
    clip_scene_client(window);
    SetCapture(window);
    for(int i=0;i<32 && ShowCursor(FALSE)>=0;i++) {}
    SetCursor(NULL);
    logf_("par/bg: scene mouse captured in window %p",(void*)window);
}
static int cursor_in_game_client(HWND window)
{
    POINT point;RECT rect;
    if(!GetCursorPos(&point))return 0;
    HWND hit=WindowFromPoint(point);
    if(hit!=window && !IsChild(window,hit))return 0;
    return ScreenToClient(window,&point) && GetClientRect(window,&rect) && PtInRect(&rect,point);
}
static void poll_scene_mouse(HWND window,int* previous_left)
{
    int left=(GetAsyncKeyState(VK_LBUTTON)&0x8000)!=0,escape=(GetAsyncKeyState(VK_ESCAPE)&0x8000)!=0;
    if(g_mouse_captured && (!game_in_front() || escape))PostMessageA(window,g_release_mouse_message,0,0);
    else if(g_mouse_captured)clip_scene_client(window);
    else if(!g_mouse_captured && left && !*previous_left && !escape && game_in_front() && cursor_in_game_client(window))
        PostMessageA(window,g_capture_mouse_message,0,0);
    *previous_left=left;
}

int par_bg_on(void) { return g_on; }                                   // par_fps.c: background mode (par_bgactive.txt)
int par_bg_behind(void) { return g_on && !game_in_front(); }           // ... and another program is in front

static LRESULT CALLBACK scene_input_hook(int code,WPARAM removed,LPARAM data)
{
    // A game/overlay can replace its WndProc after startup. Observe its own
    // thread's retrieved messages as well; no global input hook is installed.
    if(code>=0 && removed==PM_REMOVE && g_free_mouse && g_main) {
        MSG* msg=(MSG*)data;
        if(msg->hwnd==g_main || IsChild(g_main,msg->hwnd)) {
            if(msg->message==g_release_mouse_message || ((msg->message==WM_KEYDOWN || msg->message==WM_SYSKEYDOWN) && msg->wParam==VK_ESCAPE))release_scene_mouse();
            else if(msg->message==WM_LBUTTONDOWN || msg->message==WM_LBUTTONDBLCLK)capture_scene_mouse(g_main);
            else if(msg->message==g_capture_mouse_message && !(GetAsyncKeyState(VK_ESCAPE)&0x8000) && cursor_in_game_client(g_main))capture_scene_mouse(g_main);
        }
    }
    return CallNextHookEx(g_input_hook,code,removed,data);
}

static LRESULT CALLBACK bg_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    WNDPROC original=g_orig_proc; int unicode=g_unicode;
    if(g_free_mouse) {
        if(g_release_mouse_message && m==g_release_mouse_message) {release_scene_mouse();return 0;}
        if(g_capture_mouse_message && m==g_capture_mouse_message) {
            if(!(GetAsyncKeyState(VK_ESCAPE)&0x8000) && cursor_in_game_client(h))capture_scene_mouse(h);
            return 0;
        }
        if((m==WM_KEYDOWN || m==WM_SYSKEYDOWN) && wp==VK_ESCAPE)release_scene_mouse();
        if(m==WM_KILLFOCUS || (m==WM_ACTIVATEAPP && !wp) || (m==WM_ACTIVATE && LOWORD(wp)==WA_INACTIVE)
            || m==WM_ENTERSIZEMOVE || m==WM_NCDESTROY)release_scene_mouse();
        if(m==WM_LBUTTONDOWN || m==WM_LBUTTONDBLCLK)capture_scene_mouse(h);
        // Some engines use a child render viewport rather than the frame.
        if(m==WM_PARENTNOTIFY && LOWORD(wp)==WM_LBUTTONDOWN)capture_scene_mouse(h);
        if(m==WM_SETCURSOR && LOWORD(lp)==HTCLIENT && !mouse_captured()) {SetCursor(LoadCursor(NULL,IDC_ARROW));return TRUE;}
    }
    if(m==WM_NCDESTROY && h==g_main) {
        g_main=NULL;
        logf_("par/bg: game window destroyed; waiting for its replacement");
    }
    switch (m) {
        case WM_ACTIVATEAPP: wp = TRUE; break;
        case WM_ACTIVATE:    if (LOWORD(wp) == WA_INACTIVE) wp = MAKEWPARAM(WA_ACTIVE, HIWORD(wp)); break;
        case WM_NCACTIVATE:  wp = TRUE; break;
        case WM_KILLFOCUS:   return 0;
    }
    return unicode ? CallWindowProcW(original, h, m, wp, lp) : CallWindowProcA(original, h, m, wp, lp);
}

// Patch one import of the exe (by name, from user32.dll); returns the original target or NULL when the exe does not import it.
static void* patch_import(const char* fn, void* to)
{
    unsigned char* base = (unsigned char*)GetModuleHandleA(NULL);
    // The image's own width (IMAGE_NT_HEADERS and IMAGE_THUNK_DATA are the 32-bit forms in the loader, the 64-bit ones in loader64's helper).
    IMAGE_NT_HEADERS* nt = (IMAGE_NT_HEADERS*)(base + ((IMAGE_DOS_HEADER*)base)->e_lfanew);
    IMAGE_DATA_DIRECTORY dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress) return NULL;
    for (IMAGE_IMPORT_DESCRIPTOR* d = (IMAGE_IMPORT_DESCRIPTOR*)(base + dir.VirtualAddress); d->Name; ++d) {
        if (_stricmp((const char*)(base + d->Name), "user32.dll")) continue;
        IMAGE_THUNK_DATA* names = (IMAGE_THUNK_DATA*)(base + (d->OriginalFirstThunk ? d->OriginalFirstThunk : d->FirstThunk));
        IMAGE_THUNK_DATA* addrs = (IMAGE_THUNK_DATA*)(base + d->FirstThunk);
        for (; names->u1.AddressOfData; ++names, ++addrs) {
            if (names->u1.Ordinal & IMAGE_ORDINAL_FLAG) continue;
            IMAGE_IMPORT_BY_NAME* ibn = (IMAGE_IMPORT_BY_NAME*)(base + names->u1.AddressOfData);
            if (strcmp((const char*)ibn->Name, fn)) continue;
            void* orig = (void*)(size_t)addrs->u1.Function; DWORD old;
            if (!VirtualProtect(&addrs->u1.Function, sizeof(addrs->u1.Function), PAGE_READWRITE, &old)) return NULL;
            addrs->u1.Function = (ULONG_PTR)to;
            VirtualProtect(&addrs->u1.Function, sizeof(addrs->u1.Function), old, &old);
            return orig;
        }
    }
    return NULL;
}

// Optional "par_desktop.txt" (or PXPAR_SCENE_DESKTOP) holding a virtual desktop's GUID: the game window is moved to that desktop as soon as it is
// found, so a scene runs on a desktop the user is not looking at. Windows' public IVirtualDesktopManager moves only windows of the calling
// process, which is why the loader inside the game does it. ole32 is loaded on demand (no new import), and the call runs on this file's own
// thread in the multithreaded apartment, so it needs no message loop. A window that is recreated later is moved again.
static GUID g_desktop;
static int g_desktop_on;
typedef struct DesktopManager DesktopManager;
typedef struct DesktopManagerVtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(DesktopManager*, const GUID*, void**);
    ULONG (STDMETHODCALLTYPE *AddRef)(DesktopManager*);
    ULONG (STDMETHODCALLTYPE *Release)(DesktopManager*);
    HRESULT (STDMETHODCALLTYPE *IsWindowOnCurrentVirtualDesktop)(DesktopManager*, HWND, BOOL*);
    HRESULT (STDMETHODCALLTYPE *GetWindowDesktopId)(DesktopManager*, HWND, GUID*);
    HRESULT (STDMETHODCALLTYPE *MoveWindowToDesktop)(DesktopManager*, HWND, const GUID*);
} DesktopManagerVtbl;
struct DesktopManager { const DesktopManagerVtbl* v; };
static const GUID clsid_desktop_manager = { 0xAA509086, 0x5CA9, 0x4C25, { 0x8F, 0x95, 0x58, 0x9D, 0x3C, 0x07, 0xB4, 0x8A } };
static const GUID iid_desktop_manager = { 0xA5CD92FF, 0x29BE, 0x454C, { 0x8D, 0x04, 0xD8, 0x28, 0x79, 0xFB, 0x3F, 0x1B } };

static int parse_guid(const char* s, GUID* g)
{
    unsigned a, b, c, d[8]; while (*s == ' ' || *s == '{') s++;
    if (sscanf(s, "%8x-%4x-%4x-%2x%2x-%2x%2x%2x%2x%2x%2x", &a, &b, &c, &d[0], &d[1], &d[2], &d[3], &d[4], &d[5], &d[6], &d[7]) != 11) return 0;
    g->Data1 = a; g->Data2 = (unsigned short)b; g->Data3 = (unsigned short)c;
    for (int i = 0; i < 8; i++) g->Data4[i] = (unsigned char)d[i];
    return 1;
}
static void move_to_desktop(HWND window)
{
    static DesktopManager* vdm; static int tried;
    if (!g_desktop_on) return;
    if (!vdm && !tried) {
        tried = 1;
        typedef HRESULT (WINAPI *init_fn)(void*, DWORD);
        typedef HRESULT (WINAPI *create_fn)(const GUID*, void*, DWORD, const GUID*, void**);
        HMODULE ole = LoadLibraryA("ole32.dll");
        init_fn co_init = ole ? (init_fn)GetProcAddress(ole, "CoInitializeEx") : NULL;
        create_fn co_create = ole ? (create_fn)GetProcAddress(ole, "CoCreateInstance") : NULL;
        HRESULT hr = E_FAIL;
        if (co_init && co_create) { co_init(NULL, 0 /* COINIT_MULTITHREADED */); hr = co_create(&clsid_desktop_manager, NULL, CLSCTX_ALL, &iid_desktop_manager, (void**)&vdm); }
        if (FAILED(hr)) { vdm = NULL; logf_("par/bg: virtual desktop manager unavailable (0x%08lX); the window stays on the current desktop", (unsigned long)hr); }
    }
    if (!vdm) return;
    GUID now;
    if (SUCCEEDED(vdm->v->GetWindowDesktopId(vdm, window, &now)) && !memcmp(&now, &g_desktop, sizeof(GUID))) return;
    HRESULT hr = vdm->v->MoveWindowToDesktop(vdm, window, &g_desktop);
    logf_("par/bg: game window %p %s (0x%08lX)", (void*)window, SUCCEEDED(hr) ? "moved to the chosen virtual desktop" : "could not be moved to the chosen virtual desktop", (unsigned long)hr);
}

typedef struct Find { DWORD pid; HWND best; LONG area; } Find;
static BOOL CALLBACK find_cb(HWND h, LPARAM lp)
{
    Find* f = (Find*)lp; DWORD pid = 0; GetWindowThreadProcessId(h, &pid);
    if (pid != f->pid || !IsWindowVisible(h) || GetWindow(h, GW_OWNER)) return TRUE;
    RECT r; GetWindowRect(h, &r); LONG a = (r.right - r.left) * (r.bottom - r.top);
    if (!f->best || a > f->area) { f->best = h; f->area = a; }
    return TRUE;
}

static int attach_game_window(HWND window)
{
    if(g_input_hook){UnhookWindowsHookEx(g_input_hook);g_input_hook=NULL;}
    g_unicode = IsWindowUnicode(window) != 0;
    g_orig_proc = (WNDPROC)(g_unicode ? SetWindowLongPtrW(window, GWLP_WNDPROC, (LONG_PTR)bg_proc) : SetWindowLongPtrA(window, GWLP_WNDPROC, (LONG_PTR)bg_proc));
    if (!g_orig_proc) {logf_("par/bg: could not subclass the game window (error %lu)",GetLastError());return 0;}
    g_main=window;
    if(g_free_mouse) {
        HMODULE module=NULL;
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,(LPCSTR)scene_input_hook,&module);
        g_input_hook=SetWindowsHookExA(WH_GETMESSAGE,scene_input_hook,module,GetWindowThreadProcessId(window,NULL));
        logf_("par/bg: scene input queue hook %s",g_input_hook?"installed":"unavailable; window-message fallback active");
    }
    g_launch_activated=0;
    move_to_desktop(window);
    if (g_background_launch && !game_in_front())SetWindowPos(window,HWND_BOTTOM,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
    logf_("par/bg: game window %p subclassed (it keeps running while another program has the focus)",(void*)window);
    return 1;
}

static DWORD WINAPI bg_thread(LPVOID unused)
{
    DWORD since=GetTickCount(),ready=0,next_find=since;
    HWND activated=NULL;
    int previous_left=(GetAsyncKeyState(VK_LBUTTON)&0x8000)!=0;
    // Engines may destroy their startup window when D3D creates the render
    // viewport. Keep discovering replacements instead of exiting with hooks
    // attached only to a dead HWND. Delay activation independently per window.
    for (;;) {
        DWORD now=GetTickCount();
        HWND window=g_main;
        if(!window || !IsWindow(window)) {
            if(window) {g_main=NULL;if(InterlockedExchange(&g_mouse_captured,0))ClipCursor(NULL);}
            if((LONG)(now-next_find)>=0) {
                next_find=now+200;
                Find f={GetCurrentProcessId(),NULL,-1};EnumWindows(find_cb,(LPARAM)&f);
                if(f.best && attach_game_window(f.best)) {since=now;ready=0;activated=NULL;}
            }
        } else {
            if(activated!=window) {
                int graphics=*(volatile unsigned*)&g_ctl->frames_total || (*(volatile unsigned*)&g_ctl->fps_state&3);
                if(graphics && !ready)ready=now;
                if((ready && (DWORD)(now-ready)>=500) || (DWORD)(now-since)>=15000) {
                    PostMessageA(window,WM_ACTIVATEAPP,TRUE,0);PostMessageA(window,WM_ACTIVATE,WA_ACTIVE,0);PostMessageA(window,WM_SETFOCUS,0,0);
                    if(!g_background_launch) {
                        ShowWindow(window,SW_SHOWNORMAL);
                        SetWindowPos(window,HWND_TOP,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
                        SetForegroundWindow(window);
                    }
                    g_launch_activated=1;
                    activated=window;
                    logf_("par/bg: game window activated %s",ready?"once its Present was hooked":"(Present not hooked within 15 s)");
                }
            }
            // DirectInput titles can consume Esc before DispatchMessage. The
            // window thread performs the actual release via this message.
            if(g_free_mouse && g_release_mouse_message && g_capture_mouse_message)poll_scene_mouse(window,&previous_left);
        }
        Sleep(g_free_mouse?25:200);
    }
    return 0;
}

void par_bg_start(const char* dir)
{
    static volatile LONG started;
    char p[MAX_PATH * 2]; snprintf(p, sizeof(p), "%spar_bgactive.txt", dir);
    char profile[8] = {0}; DWORD explicit_profile = GetEnvironmentVariableA("PXPAR_SCENE_WINDOWED", profile, sizeof(profile));
    if (explicit_profile && strcmp(profile,"1")) return; // fullscreen: bypass old window/background flags
    if ((!explicit_profile && GetFileAttributesA(p) == INVALID_FILE_ATTRIBUTES) || InterlockedExchange(&started, 1)) return;
    char free_mouse[8] = {0};
    snprintf(p,sizeof(p),"%spar_freemouse.txt",dir);
    g_free_mouse = (explicit_profile && GetEnvironmentVariableA("PXPAR_SCENE_FREE_MOUSE", free_mouse, sizeof(free_mouse)) && !strcmp(free_mouse,"1")) || GetFileAttributesA(p)!=INVALID_FILE_ATTRIBUTES;
    g_on = 1;
    snprintf(p,sizeof(p),"%spar_frontlaunch.txt",dir);
    g_background_launch=GetFileAttributesA(p)==INVALID_FILE_ATTRIBUTES;
    {
        char guid[64] = {0};
        if (!GetEnvironmentVariableA("PXPAR_SCENE_DESKTOP", guid, sizeof(guid))) {
            snprintf(p, sizeof(p), "%spar_desktop.txt", dir);
            FILE* f = fopen(p, "r"); if (f) { if (!fgets(guid, sizeof(guid), f)) guid[0] = 0; fclose(f); }
        }
        g_desktop_on = guid[0] && parse_guid(guid, &g_desktop);
        if (g_desktop_on) g_background_launch = 1;   // activating a window on another desktop would switch the user to it
    }
    logf_("par/bg: scene launch placement: %s%s",g_background_launch?"behind other windows":"foreground",g_desktop_on?", on another virtual desktop":"");
    // the fakes fall back to the real functions; set before the imports go live
    g_orig_active = GetActiveWindow; g_orig_fg = GetForegroundWindow; g_orig_focus = GetFocus;
    g_orig_show = ShowWindow; g_orig_setpos = SetWindowPos; g_orig_cursor = SetCursorPos;
    int a = patch_import("GetActiveWindow", (void*)fake_active) != NULL;
    int f = patch_import("GetForegroundWindow", (void*)fake_fg) != NULL;
    int c = patch_import("GetFocus", (void*)fake_focus) != NULL;
    int s = patch_import("ShowWindow", (void*)fake_show) != NULL;
    int w = patch_import("SetWindowPos", (void*)fake_setpos) != NULL;
    int m = patch_import("SetCursorPos", (void*)fake_cursor) != NULL;
    if (g_free_mouse) {
        g_release_mouse_message=RegisterWindowMessageA("UnhobbleX.SceneMouseRelease");
        g_capture_mouse_message=RegisterWindowMessageA("UnhobbleX.SceneMouseCapture");
        int clip = patch_import("ClipCursor", (void*)free_clip) != NULL;
        int show = patch_import("ShowCursor", (void*)free_show_cursor) != NULL;
        patch_import("SetCursor", (void*)free_set_cursor);
        patch_import("SetCapture", (void*)free_capture);
        ClipCursor(NULL);
        logf_("par/bg: scene free mouse: click to capture, Esc/focus loss to release (ClipCursor %s, SetCursorPos %s, ShowCursor %s)", clip ? "yes" : "not imported", m ? "yes" : "not imported", show ? "yes" : "not imported");
    }
    logf_("par/bg: par_bgactive.txt present - the game is told it is active (exe imports patched: GetActiveWindow %s, GetForegroundWindow %s, GetFocus %s; "
          "behind other windows: ShowWindow %s, SetWindowPos %s, SetCursorPos %s)",
          a ? "yes" : "no", f ? "yes" : "no", c ? "yes" : "no", s ? "yes" : "no", w ? "yes" : "no", m ? "yes" : "no");
    HANDLE h = CreateThread(NULL, 64 * 1024, bg_thread, NULL, 0, NULL);
    if (h) CloseHandle(h);
}
