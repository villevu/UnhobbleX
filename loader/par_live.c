// Called only by fps_thread. No work on the simulation threads and no config file polling.
#include "par_live.h"
#include <stdio.h>
#include <string.h>

extern void logf_(const char* fmt, ...);

static HANDLE windows_mapping(DWORD pid)
{
    char name[64];
    HANDLE token, mapping;
    DWORD size;
    union { TOKEN_USER user; BYTE space[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE]; } info;
    union { ACL acl; BYTE space[sizeof(ACL) + sizeof(ACCESS_ALLOWED_ACE) + SECURITY_MAX_SID_SIZE]; } access;
    SECURITY_DESCRIPTOR descriptor;
    SECURITY_ATTRIBUTES sa = {sizeof(sa), &descriptor, FALSE};
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return NULL;
    BOOL ok = GetTokenInformation(token, TokenUser, &info, sizeof(info), &size);
    CloseHandle(token);
    if (!ok || !InitializeAcl(&access.acl, sizeof(access), ACL_REVISION) ||
        !AddAccessAllowedAce(&access.acl, ACL_REVISION, FILE_MAP_ALL_ACCESS, info.user.User.Sid) ||
        !InitializeSecurityDescriptor(&descriptor, SECURITY_DESCRIPTOR_REVISION) ||
        !SetSecurityDescriptorDacl(&descriptor, TRUE, &access.acl, FALSE)) return NULL;
    snprintf(name, sizeof(name), "Local\\UnhobbleX_Live_v1_%lu", pid);
    SetLastError(ERROR_SUCCESS);
    mapping = CreateFileMappingA(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, 0, sizeof(ParLive), name);
    if (mapping && GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(mapping);
        return NULL;  // never publish into a pre-created or stale section
    }
    return mapping;
}

// Wine does not pass XDG_RUNTIME_DIR to Windows programs (Wine 12 drops it, as
// it drops HOME). Like the client, fall back to /run/user/<uid>. The
// uid is the first one on the Uid line of /proc/self/status: Wine opens files in
// wineserver, which runs as the same user as the game.
static DWORD wine_uid_dir(char* dir, DWORD size)
{
    char text[1024];
    DWORD got = 0;
    HANDLE f = CreateFileA("Z:\\proc\\self\\status", GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    BOOL ok = ReadFile(f, text, sizeof(text) - 1, &got, NULL);
    CloseHandle(f);
    if (!ok) return 0;
    text[got] = 0;
    const char* uid = strstr(text, "\nUid:\t");
    if (!uid) return 0;
    uid += 6;
    size_t digits = strspn(uid, "0123456789");
    if (!digits || digits > 10) return 0;
    int n = snprintf(dir, size, "/run/user/%.*s", (int)digits, uid);
    return n > 0 && (DWORD)n < size ? (DWORD)n : 0;
}

// A Wine section name isn't visible to native clients. Back an unnamed section
// with a new file in the user's runtime directory. No global tmp fallback.
static HANDLE runtime_file(DWORD pid, unsigned hi, unsigned lo)
{
    char dir[64], path[MAX_PATH];
    DWORD n = GetEnvironmentVariableA("PXPAR_LIVE_DIR", dir, sizeof(dir));
    if (!n) n = GetEnvironmentVariableA("XDG_RUNTIME_DIR", dir, sizeof(dir));
    if (!n) n = wine_uid_dir(dir, sizeof(dir));
    if (n <= 10 || n >= sizeof(dir) || strncmp(dir, "/run/user/", 10) ||
        strspn(dir + 10, "0123456789") != n - 10) return INVALID_HANDLE_VALUE;
    snprintf(path, sizeof(path), "Z:\\run\\user\\%s\\UnhobbleX-Live-v1-%lu-%08x%08x.shm", dir + 10, pid, hi, lo);
    return CreateFileA(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                       NULL, CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, NULL);
}

static ParLive* open_live(DWORD pid, unsigned hi, unsigned lo)
{
    HANDLE file = INVALID_HANDLE_VALUE, section;
    ParLive* view;
    char off[8];
    if (GetEnvironmentVariableA("PXPAR_NO_LIVE", off, sizeof(off)) == 1 && off[0] == '1') return NULL;
    if (GetProcAddress(GetModuleHandleA("ntdll.dll"), "wine_get_version")) {
        file = runtime_file(pid, hi, lo);
        if (file == INVALID_HANDLE_VALUE) {
            logf_("par/live: no shared memory in the Wine runtime directory (check XDG_RUNTIME_DIR and Z:)");
            return NULL;
        }
        // CreateFileMapping extends the new file to the requested size.
        section = CreateFileMappingA(file, NULL, PAGE_READWRITE, 0, sizeof(ParLive), NULL);
    } else section = windows_mapping(pid);
    view = section ? (ParLive*)MapViewOfFile(section, FILE_MAP_WRITE, 0, 0, sizeof(ParLive)) : NULL;
    if (!view) {
        if (section) CloseHandle(section);
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
        logf_("par/live: shared memory unavailable");
    }
    // Keep the named section, view and Wine delete-on-close handle until process exit.
    return view;
}

static int highest(const ParCtl* c)
{
    if (!par_ctl_offers_enhanced(c)) return 1;
    return par_ctl_offers_promax(c->game) ? 3 : 2;
}

static int thread_limit(const ParCtl* c)
{
    int n = c->max_threads < c->hw_threads ? c->max_threads : c->hw_threads;
    return n > 32 ? 32 : n < 0 ? 0 : n;
}

static int locked(const ParCtl* c) { return c->benchmark_mode_lock || c->budget_bench; }

static unsigned apply(ParCtl* c, unsigned word)
{
    int want = (int)((word >> 8) & 255) - 1;
    int threads = word & 255;
    if (!c->hook_ok || !(c->physx_processor & PC_PROC_KNOWN) || (c->physx_processor & 3u) != PC_PROC_CPU)
        return LIVE_UNAVAILABLE;
    if (!(word >> 16) || (want < 0 && !threads) || want > highest(c) ||
        (threads && (threads < 2 || threads > thread_limit(c)))) return LIVE_INVALID;
    if (locked(c)) return LIVE_LOCKED;
    if (threads) c->threads = threads;
    if (want >= 0 && want != par_ctl_mode_level(c)) par_ctl_select_mode(c, want);
    return LIVE_OK;
}

void par_live_tick(ParCtl* c)
{
    static int attempted;
    static ParLive* v;
    static unsigned hi, lo, sequence, ack, result;
    DWORD pid = GetCurrentProcessId();
    if (!attempted) {
        FILETIME ft;
        LARGE_INTEGER counter;
        attempted = 1;
        GetSystemTimeAsFileTime(&ft);
        QueryPerformanceCounter(&counter);
        hi = ft.dwHighDateTime ^ counter.HighPart;
        lo = ft.dwLowDateTime ^ counter.LowPart;
        v = open_live(pid, hi, lo);
    }
    if (!v) return;

    // The entire command is one aligned word. Never trust exported fields as
    // loader state, including the limits, sequence and last acknowledgement.
    LONG request = InterlockedCompareExchange(&v->request, 0, 0);
    if (request) {
        result = apply(c, (unsigned)request);
        ack = (unsigned)request;
    }
    InterlockedExchange(&v->sequence, ++sequence);
    v->magic = LIVE_MAGIC;
    v->version = LIVE_VERSION;
    v->bytes = sizeof(*v);
    v->pid = pid;
    v->session_hi = hi;
    v->session_lo = lo;
    v->game = c->game;
    v->hook = c->hook_ok;
    v->processor = c->physx_processor;
    v->locked = locked(c);
    v->mode = par_ctl_mode_level(c);
    v->highest_mode = highest(c);
    v->threads = c->threads;
    v->limit = thread_limit(c);
    v->frames = c->frames_total;
    v->parallel_calls = c->calls_par;
    v->ack = ack;
    v->result = result;
    InterlockedExchange(&v->sequence, ++sequence);
    if (request) InterlockedCompareExchange(&v->request, 0, request);
}
