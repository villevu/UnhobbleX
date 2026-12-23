// par_ctl.c - see par_ctl.h
#include "par_ctl.h"
#include "par_calls.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

extern void logf_(const char* fmt, ...);

C_ASSERT(offsetof(ParCtl, enabled) == 0x18);
C_ASSERT(offsetof(ParCtl, max_threads) == 0x38);
C_ASSERT(offsetof(ParCtl, calls_par) == 0x40);
C_ASSERT(offsetof(ParCtl, fluids_sph) == 0x50);
C_ASSERT(offsetof(ParCtl, last_packets) == 0x60);
C_ASSERT(offsetof(ParCtl, last_wall_ms) == 0x70);
C_ASSERT(offsetof(ParCtl, avg_par_ms) == 0x80);
C_ASSERT(offsetof(ParCtl, avg_eff) == 0x90);
C_ASSERT(offsetof(ParCtl, hist_total) == 0xA0);
C_ASSERT(offsetof(ParCtl, cloth_single) == 0xA4);
C_ASSERT(offsetof(ParCtl, overlay_mode) == 0xB8);
C_ASSERT(offsetof(ParCtl, overlay_status) == 0xBC);
C_ASSERT(offsetof(ParCtl, fluid_peak_particles) == 0xC0);
C_ASSERT(offsetof(ParCtl, workload_stats_version) == 0xC8);
C_ASSERT(offsetof(ParCtl, effects_schema) == 0xD8);
C_ASSERT(offsetof(ParCtl, effects_controller_ms) == 0xEC);
C_ASSERT(offsetof(ParCtl, effects_sprite_modules) == 0x100);
C_ASSERT(offsetof(ParCtl, effects_smoothed_frame_ms) == 0x110);
C_ASSERT(offsetof(ParCtl, bl2_adaptive_mode) == 0x114);
C_ASSERT(offsetof(ParCtl, bl2_adaptive_removed) == 0x128);
C_ASSERT(offsetof(ParCtl, hist) == 0x200);
C_ASSERT(offsetof(ParCtl, sound_schema) == 0x12C);
C_ASSERT(offsetof(ParCtl, sound_muted) == 0x130);
C_ASSERT(offsetof(ParCtl, effects_promax) == 0x134);
C_ASSERT(offsetof(ParCtl, overlay_pos) == 0x138);
C_ASSERT(offsetof(ParCtl, physx_processor) == 0x13C);
C_ASSERT(offsetof(ParCtl, budget_schema) == 0x140);
C_ASSERT(offsetof(ParCtl, budget_bench) == 0x150);
C_ASSERT(offsetof(ParCtl, benchmark_mode_lock) == 0x154);
C_ASSERT(offsetof(ParCtl, dir) == 0x1200);
C_ASSERT(offsetof(ParCtl, fps_src) == 0x1400);
C_ASSERT(offsetof(ParCtl, frames) == 0x1410);
C_ASSERT(sizeof(ParCtl) <= PARCTL_SIZE);

static LONGLONG g_freq, g_t0;               // shared clock epoch of the frame ring and clock_ms
static ParCtl g_local;                     // fallback if the named mapping cannot be created
ParCtl* g_ctl = &g_local;

// Under Wine (Proton) the block is also a file, Z:\dev\shm\UnhobbleX\PhysXParCtl_<pid>, so the native Linux panel (tools/linux) can map the same memory: a Linux
// program cannot open a Windows named mapping.  The mapping keeps its name, so a Windows panel inside the same prefix still finds it.  The file goes away when the game ends
// (delete on close; wineserver closes the handle even after a crash).  PXPAR_NO_SHM=1 keeps the old memory-only block.  On Windows nothing changes.
static HANDLE par_ctl_wine_file(const char* name)
{
    HMODULE nt = GetModuleHandleA("ntdll.dll");
    char value[8];
    if (!nt || !GetProcAddress(nt, "wine_get_version")) return INVALID_HANDLE_VALUE;
    if (GetEnvironmentVariableA("PXPAR_NO_SHM", value, sizeof(value)) && value[0] == '1') return INVALID_HANDLE_VALUE;
    if (GetFileAttributesA("Z:\\dev\\shm") == INVALID_FILE_ATTRIBUTES) return INVALID_HANDLE_VALUE;
    CreateDirectoryA("Z:\\dev\\shm\\UnhobbleX", NULL);
    char path[MAX_PATH]; snprintf(path, sizeof(path), "Z:\\dev\\shm\\UnhobbleX\\%s", name);
    HANDLE f = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, NULL);
    if (f == INVALID_HANDLE_VALUE) { logf_("par: could not create %s (error %lu) - the Linux panel cannot connect", path, GetLastError()); return f; }
    LARGE_INTEGER size; size.QuadPart = PARCTL_SIZE;
    if (!SetFilePointerEx(f, size, NULL, FILE_BEGIN) || !SetEndOfFile(f)) { CloseHandle(f); return INVALID_HANDLE_VALUE; }
    logf_("par: control block shared with Linux as /dev/shm/UnhobbleX/%s", name);
    return f;
}

void par_ctl_init(int enabled, int threads, int log_stats, const char* dir)
{
    char name[64]; snprintf(name, sizeof(name), "PhysXParCtl_%lu", GetCurrentProcessId());
    HANDLE file = par_ctl_wine_file(name);
    HANDLE h = CreateFileMappingA(file, NULL, PAGE_READWRITE, 0, PARCTL_SIZE, name);
    if (!h && file != INVALID_HANDLE_VALUE) { CloseHandle(file); h = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, PARCTL_SIZE, name); }
    ParCtl* c = h ? (ParCtl*)MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, PARCTL_SIZE) : NULL;
    if (!c) { logf_("par: could not create control block %s (error %lu) - live control unavailable", name, GetLastError()); c = &g_local; }
    memset(c, 0, sizeof(ParCtl));
    c->version = PARCTL_VERSION; c->pid = GetCurrentProcessId();
    c->enabled = enabled; c->threads = threads; c->log_stats = log_stats;
    c->min_us = 150; c->target_us = 80; c->split_min = 600; c->max_k = 64;
    c->effects_schema = PC_EFFECTS_SCHEMA;
    { char value[8]; DWORD length=GetEnvironmentVariableA("PXPAR_BL2_ADAPTIVE_60",value,sizeof(value));
      c->bl2_adaptive_mode=!length || (length==1 && value[0]=='1'); }
    c->bl2_adaptive_quality=1;
    c->budget_schema=1;
    { char value[8]; if(GetEnvironmentVariableA("PXPAR_BUDGET_FIXED",value,sizeof(value))) c->budget_bench=(unsigned)atoi(value); }   // a script's benchmark lock (percent; the panel's Benchmarks page writes the field itself)
    c->overlay_status = PC_OVL_SUPPORTED;   // before the magic: the UI never sees a block of this loader without it
    SYSTEM_INFO si; GetSystemInfo(&si); c->hw_threads = (int)si.dwNumberOfProcessors; c->max_threads = 32;
    strncpy(c->dir, dir ? dir : "", sizeof(c->dir) - 1);
    g_ctl = c;
    { LARGE_INTEGER f, n; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&n); g_freq = f.QuadPart; g_t0 = n.QuadPart; }
    c->magic = PARCTL_MAGIC;                // the UI only trusts the block once the magic is there
    par_trace_init(dir);
    par_calls_init();
    par_fps_start();
}

void par_ctl_set_game(unsigned game) { g_ctl->game = game; g_ctl->hook_ok = 1; }

// Stage calls can end on several threads at once (the fluid stage on PhysX's thread, APEX field samplers on APEX's): one short lock for the statistics.
static volatile LONG g_stat_lock;
static double g_total_wall, g_total_work;
static void stat_lock(void) { while (_InterlockedCompareExchange(&g_stat_lock, 1, 0)) SwitchToThread(); }
static void stat_unlock(void) { _InterlockedExchange(&g_stat_lock, 0); }
void par_ctl_totals(double* wall_ms, double* work_ms) { stat_lock(); *wall_ms = g_total_wall; *work_ms = g_total_work; stat_unlock(); }

static void ema(float* v, double x, double a) { *v = (*v == 0.0f) ? (float)x : (float)(*v * (1.0 - a) + x * a); }

// The first step of this process that really ran on several threads: unhobblex_working.txt next to the loader says so ("<pid> <local time> game <id>"),
// so the panel can tell "set up" from "seen working" after the game has closed (Metro, for one, ends without running our detach code). Written once.
void par_ctl_mark_working(void)
{
    static volatile LONG done;
    if (done || _InterlockedExchange(&done, 1)) return;
    char p[MAX_PATH * 2]; snprintf(p, sizeof(p), "%sunhobblex_working.txt", g_ctl->dir);
    FILE* f = fopen(p, "w"); if (!f) return;
    SYSTEMTIME st; GetLocalTime(&st);
    fprintf(f, "%lu %04u-%02u-%02u %02u:%02u game %u\n", GetCurrentProcessId(), st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, g_ctl->game);
    fclose(f);
}

void par_ctl_push(unsigned flags, double ms)
{
    ParCtl* c = g_ctl;
    if (flags == PC_FLAG_PAR) par_ctl_mark_working();
    stat_lock();
    g_total_wall += ms; if (flags != PC_FLAG_PAR) g_total_work += ms;          // (a parallel step's work: par_ctl_last_parallel)
    unsigned i = c->hist_total % PARCTL_HIST;
    c->hist[i].ms = (float)ms; c->hist[i].flags = flags;
    c->hist_total++;
    if (flags == PC_FLAG_PAR) { c->calls_par++; ema(&c->avg_par_ms, ms, 0.02); if ((float)ms > c->peak_wall_ms) c->peak_wall_ms = (float)ms; }
    else if (flags == PC_FLAG_OFF) { c->calls_off++; ema(&c->avg_off_ms, ms, 0.02); if ((float)ms > c->peak_work_ms) c->peak_work_ms = (float)ms; }
    else { c->calls_small++; ema(&c->avg_small_ms, ms, 0.02); }
    stat_unlock();
}

void par_ctl_last_parallel(unsigned packets, unsigned particles, unsigned tasks, unsigned woken,
                           double wall_ms, double work_ms, double maxthr_ms, double pred_ms, int threads)
{
    par_ctl_last_parallel_kind(0, packets, particles, tasks, woken, wall_ms, work_ms, maxthr_ms, pred_ms, threads);
}

void par_ctl_last_parallel_kind(unsigned kind, unsigned packets, unsigned particles, unsigned tasks, unsigned woken,
                                double wall_ms, double work_ms, double maxthr_ms, double pred_ms, int threads)
{
    static DWORD sampler_t;
    ParCtl* c = g_ctl; DWORD now = GetTickCount();
    stat_lock();
    g_total_work += work_ms > wall_ms ? work_ms : wall_ms;
    // "Last step" stays on the bigger of the two when a game runs fluid steps and field samplers side by side, or it would flip between them every frame.
    if (kind != 0 || c->last_kind != 2 || (float)work_ms >= c->last_work_ms || (DWORD)(now - sampler_t) > 1000) {
        c->last_packets = packets; c->last_particles = particles; c->last_tasks = tasks; c->last_woken = woken;
        c->last_kind = kind;
        c->last_wall_ms = (float)wall_ms; c->last_work_ms = (float)work_ms; c->last_maxthr_ms = (float)maxthr_ms; c->last_pred_ms = (float)pred_ms;
        if (kind == 2) sampler_t = now;
    }
    if (wall_ms > 0.0) {
        ema(&c->avg_speedup, work_ms / wall_ms, 0.02);
        ema(&c->avg_eff, 100.0 * work_ms / (wall_ms * (threads > 0 ? threads : 1)), 0.02);
    }
    if ((float)work_ms > c->peak_work_ms) c->peak_work_ms = (float)work_ms;
    stat_unlock();
}

void par_ctl_fluid(unsigned method, unsigned flags)
{
    ParCtl* c = g_ctl;
    if (method == 1) c->fluids_sph++; else if (method == 2) c->fluids_nopi++; else c->fluids_other++;
    if (flags & 0x10) c->fluids_hw++;
}

// One present (key = window handle of the present, so a game's overlay/secondary windows do not mix into its frame rate).
// The window with the most presents in the last 2 s is the game's.
int par_ctl_frame(unsigned key)
{
    enum { NSRC = 4 };
    static unsigned src_key[NSRC]; static unsigned src_cnt[NSRC]; static LONGLONG src_last[NSRC], win_start; static unsigned primary; static int have_primary;
    LARGE_INTEGER n; QueryPerformanceCounter(&n);
    LONGLONG freq = g_freq, t0 = g_t0; if (!freq) return 0;
    ParCtl* c = g_ctl;
    int slot = -1, low = 0;
    for (int i = 0; i < NSRC; ++i) { if (src_cnt[i] == 0 && src_key[i] == 0 && slot < 0) slot = i; if (src_key[i] == key && src_cnt[i] | src_last[i]) { slot = i; break; } if (src_cnt[i] < src_cnt[low]) low = i; }
    if (slot < 0 || (src_key[slot] != key && (src_cnt[slot] || src_last[slot]))) { slot = low; src_key[slot] = key; src_cnt[slot] = 0; src_last[slot] = 0; }
    src_key[slot] = key; src_cnt[slot]++;
    if (!win_start) win_start = n.QuadPart;
    if (n.QuadPart - win_start > 2 * freq) {
        int best = 0; for (int i = 1; i < NSRC; ++i) if (src_cnt[i] > src_cnt[best]) best = i;
        if (src_cnt[best]) { if (!have_primary || primary != src_key[best]) { primary = src_key[best]; have_primary = 1; } }
        for (int i = 0; i < NSRC; ++i) src_cnt[i] = 0;
        win_start = n.QuadPart;
    }
    if (!have_primary) { primary = key; have_primary = 1; }
    LONGLONG prev = src_last[slot]; src_last[slot] = n.QuadPart;
    if (key != primary || !prev) return 0;
    c->fps_src = 1;
    ParFrame* f = &c->frames[c->frames_total % PARCTL_FRAMES];
    f->ms = (float)((double)(n.QuadPart - prev) * 1000.0 / (double)freq);
    f->t_ms = (unsigned)((n.QuadPart - t0) * 1000 / freq);
    unsigned enabled = c->enabled != 0;
    unsigned gpu = (c->physx_processor & (PC_PROC_KNOWN | PC_PROC_GPU)) == (PC_PROC_KNOWN | PC_PROC_GPU);
    unsigned mode = gpu ? 4u : !enabled ? 0u : !c->effects_mode ? 1u : c->effects_promax ? 3u : 2u;
    unsigned threads = gpu || !enabled ? 1u : c->threads;
    f->flags = PC_FRAME_MODE_INFO | enabled | (mode << 1) | ((c->effects_status & 3u) << 4) | ((threads & 63u) << 8);
    if (g_trace_on) par_trace(TR_PRESENT, c->frames_total, key);
    if(g_call_trace_on){par_calls_register(PCALL_FRAME_HOOK);par_call_end(par_call_begin(),PCALL_FRAME,NULL,c->frames_total,key,(unsigned)(f->ms*1000));}
    c->frames_total++;
    return 1;
}

// ------------------------------------------------------------------------------------------------ optional event trace
#define TRACE_EVENTS (1 << 16)
typedef struct TraceEv { unsigned t_us, tid, kind, a, b, pad; } TraceEv;          // 24 bytes; kind 0 = slot is being written
typedef struct TraceHdr { unsigned magic, version, nevents, pad; volatile LONG count; unsigned char reserved[64 - 20]; } TraceHdr;
C_ASSERT(sizeof(TraceEv) == 24);
C_ASSERT(sizeof(TraceHdr) == 64);
volatile int g_trace_on;
static TraceHdr* g_trh;

void par_trace_init(const char* dir)
{
    char p[MAX_PATH * 2]; snprintf(p, sizeof(p), "%spar_trace.txt", dir ? dir : "");
    char e[8]; int env = GetEnvironmentVariableA("PXPAR_TRACE", e, sizeof(e)) > 0 && e[0] == '1';
    if (!env && GetFileAttributesA(p) == INVALID_FILE_ATTRIBUTES) return;
    char name[64]; snprintf(name, sizeof(name), "PhysXParTrace_%lu", GetCurrentProcessId());
    DWORD size = sizeof(TraceHdr) + sizeof(TraceEv) * TRACE_EVENTS;
    HANDLE h = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, size, name);
    TraceHdr* t = h ? (TraceHdr*)MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, size) : NULL;
    if (!t) { logf_("par: could not create trace block %s (error %lu)", name, GetLastError()); return; }
    memset(t, 0, sizeof(TraceHdr)); t->version = 1; t->nevents = TRACE_EVENTS; t->magic = 0x52545850u;   // 'PXTR'
    g_trh = t; g_trace_on = 1;
    logf_("par: event trace on (%s, %u events)", name, (unsigned)TRACE_EVENTS);
}

void par_trace(unsigned kind, unsigned a, unsigned b) { par_trace3(kind, a, b, 0); }

void par_trace3(unsigned kind, unsigned a, unsigned b, unsigned c)
{
    TraceHdr* t = g_trh; if (!t || !g_freq) return;
    LARGE_INTEGER n; QueryPerformanceCounter(&n);
    LONG i = InterlockedIncrement(&t->count) - 1;
    TraceEv* ev = (TraceEv*)((unsigned char*)t + sizeof(TraceHdr)) + ((unsigned)i & (TRACE_EVENTS - 1));
    ev->kind = 0;                                                      // 0 while being written; readers skip it
    ev->t_us = (unsigned)((n.QuadPart - g_t0) * 1000000 / g_freq); ev->tid = GetCurrentThreadId(); ev->a = a; ev->b = b; ev->pad = c;
    MemoryBarrier(); ev->kind = kind;
}

unsigned par_ctl_now_ms(void)
{
    LARGE_INTEGER n; QueryPerformanceCounter(&n);
    return g_freq ? (unsigned)((n.QuadPart - g_t0) * 1000 / g_freq) : 0;
}
