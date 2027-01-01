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
C_ASSERT(offsetof(ParCtl, ownfx_schema) == 0x158);
C_ASSERT(offsetof(ParCtl, ownfx_moving) == 0x17C);
C_ASSERT(offsetof(ParCtl, ownfx_work_us) == 0x184);
C_ASSERT(offsetof(ParCtl, ownfx_steps_total) == 0x188);
C_ASSERT(offsetof(ParCtl, ownfx_steps) == 0x7410 && sizeof(ParOwnStep) == 8);
C_ASSERT(offsetof(ParCtl, dir) == 0x1200);
C_ASSERT(offsetof(ParCtl, rate_schema) == 0x18C);
C_ASSERT(offsetof(ParCtl, rate_sync) == 0x1A0);
C_ASSERT(offsetof(ParCtl, fps_src) == 0x1400);
C_ASSERT(offsetof(ParCtl, frames) == 0x1410);
C_ASSERT(sizeof(ParCtl) <= PARCTL_SIZE);

static LONGLONG g_freq, g_t0;               // shared clock epoch of the frame ring and clock_ms
static ParCtl g_local;                     // fallback if the named mapping cannot be created
ParCtl* g_ctl = &g_local;

void par_ctl_init(int enabled, int threads, int log_stats, const char* dir)
{
    char name[64]; snprintf(name, sizeof(name), "PhysXParCtl_%lu", GetCurrentProcessId());
    HANDLE h = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, PARCTL_SIZE, name);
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
    unsigned i = c->hist_total % PARCTL_HIST;
    c->hist[i].ms = (float)ms; c->hist[i].flags = flags;
    c->hist_total++;
    if (flags == PC_FLAG_PAR) { c->calls_par++; ema(&c->avg_par_ms, ms, 0.02); if ((float)ms > c->peak_wall_ms) c->peak_wall_ms = (float)ms; }
    else if (flags == PC_FLAG_OFF) { c->calls_off++; ema(&c->avg_off_ms, ms, 0.02); if ((float)ms > c->peak_work_ms) c->peak_work_ms = (float)ms; }
    else { c->calls_small++; ema(&c->avg_small_ms, ms, 0.02); }
}

void par_ctl_last_parallel(unsigned packets, unsigned particles, unsigned tasks, unsigned woken,
                           double wall_ms, double work_ms, double maxthr_ms, double pred_ms, int threads)
{
    ParCtl* c = g_ctl;
    c->last_packets = packets; c->last_particles = particles; c->last_tasks = tasks; c->last_woken = woken;
    c->last_kind = 0;
    c->last_wall_ms = (float)wall_ms; c->last_work_ms = (float)work_ms; c->last_maxthr_ms = (float)maxthr_ms; c->last_pred_ms = (float)pred_ms;
    if (wall_ms > 0.0) {
        ema(&c->avg_speedup, work_ms / wall_ms, 0.02);
        ema(&c->avg_eff, 100.0 * work_ms / (wall_ms * (threads > 0 ? threads : 1)), 0.02);
    }
    if ((float)work_ms > c->peak_work_ms) c->peak_work_ms = (float)work_ms;
}

void par_ctl_fluid(unsigned method, unsigned flags)
{
    ParCtl* c = g_ctl;
    if (method == 1) c->fluids_sph++; else if (method == 2) c->fluids_nopi++; else c->fluids_other++;
    if (flags & 0x10) c->fluids_hw++;
}

// Slow-frame log (par_ctl.h): physics time per frame, a side ring beside c->frames (not in the shared block, whose layout the panel reads).
volatile LONG g_frm_fetch_us, g_frm_fetches, g_frm_coll_us, g_frm_coll_calls;
typedef struct ParFramePhys { unsigned fetch_us, fetches, coll_us, coll_calls; } ParFramePhys;
static ParFramePhys g_fphys[PARCTL_FRAMES];
int par_slow_frame_ms(void)
{
    static int v = -1;
    if (v < 0) { char e[16]; DWORD n = GetEnvironmentVariableA("PXPAR_SLOW_FRAME_MS", e, sizeof(e)); int ms = n && n < sizeof(e) ? atoi(e) : 0; v = ms >= 5 && ms <= 500 ? ms : 0; }
    return v;
}
static void par_frame_physics(unsigned slot)                // the counters' growth since the previous frame of the game's window
{
    static unsigned last[4];
    unsigned now[4] = { (unsigned)g_frm_fetch_us, (unsigned)g_frm_fetches, (unsigned)g_frm_coll_us, (unsigned)g_frm_coll_calls };
    ParFramePhys* p = &g_fphys[slot];
    p->fetch_us = now[0] - last[0]; p->fetches = now[1] - last[1]; p->coll_us = now[2] - last[2]; p->coll_calls = now[3] - last[3];
    memcpy(last, now, sizeof(last));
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
    unsigned mode = gpu ? 4u : !enabled ? 0u : !c->effects_mode ? 1u : (par_ctl_offers_promax(c->game) && c->effects_promax) ? 3u : 2u;
    unsigned threads = gpu || !enabled ? 1u : c->threads;
    f->flags = PC_FRAME_MODE_INFO | enabled | (mode << 1) | ((c->effects_status & 3u) << 4) | ((threads & 63u) << 8);
    if (par_slow_frame_ms()) par_frame_physics(c->frames_total % PARCTL_FRAMES);
    if (g_trace_on) par_trace(TR_PRESENT, c->frames_total, key);
    if(g_call_trace_on){par_calls_register(PCALL_FRAME_HOOK);par_call_end(par_call_begin(),PCALL_FRAME,NULL,c->frames_total,key,(unsigned)(f->ms*1000));}
    c->frames_total++;
    return 1;
}

// Optional frame-rate log (PXPAR_FPS_LOG = seconds, 1-60, or the same number in par_fpslog.txt beside the loader; the scene launchers set it for measurement runs). It reads the frame ring the Present hooks
// fill, so it logs in every mode, Off included, and whether or not a physics hook runs (par_280.c logs fps only from its collision stage, which Off and
// a scene without particles never call). 1% low as in the overlay (par_overlay.c): the average of the slowest 1% of the frames. Polled by par_fps.c.
static int cmp_ms(const void* a, const void* b) { float x = *(const float*)a, y = *(const float*)b; return x < y ? -1 : x > y ? 1 : 0; }
void par_ctl_fps_log_poll(void)
{
    static int inited; static DWORD period, last_tick; static unsigned last_total; static float buf[PARCTL_FRAMES];
    static const char* const modes[] = { "off", "exact", "enhanced", "max", "gpu" };
    ParCtl* c = g_ctl;
    if (!inited) {
        char v[16]; DWORD n = GetEnvironmentVariableA("PXPAR_FPS_LOG", v, sizeof(v)); int s = n && n < sizeof(v) ? atoi(v) : 0;
        if (!s) {                                                           // or "par_fpslog.txt" beside the loader: games that Steam restarts lose the environment
            char p[MAX_PATH * 2]; snprintf(p, sizeof(p), "%spar_fpslog.txt", c->dir);
            FILE* f = fopen(p, "r"); if (f) { if (fscanf(f, "%d", &s) != 1) s = 5; fclose(f); }
        }
        inited = 1; period = s >= 1 && s <= 60 ? (DWORD)s * 1000u : 0;
        if (period) logf_("par/fps-log: frame rate every %d s from the Present hooks, in every mode (PXPAR_FPS_LOG)", s);
    }
    if (!period) return;
    DWORD now = GetTickCount(); unsigned total = c->frames_total;
    if (!last_tick) { last_tick = now; last_total = total; return; }
    if (now - last_tick < period) return;
    unsigned n = total - last_total, lost = 0;
    if (n > PARCTL_FRAMES - 32) { lost = n - (PARCTL_FRAMES - 32); n = PARCTL_FRAMES - 32; }   // the oldest slots of a full ring may be overwritten meanwhile
    double sum = 0, slow = 0; unsigned k = 0, flags = 0;
    int slow_ms = par_slow_frame_ms(); enum { NSLOW = 8 }; unsigned slow_idx[NSLOW], nslow = 0, over = 0; double fetch_us = 0, coll_us = 0, coll_calls = 0;
    for (unsigned i = 0; i < n; ++i) {
        unsigned idx = (total - n + i) % PARCTL_FRAMES;
        const ParFrame* f = &c->frames[idx];
        float ms = f->ms; if (!(ms > 0.0f)) continue;
        buf[k++] = ms; sum += ms; flags = f->flags;
        if (slow_ms) {
            const ParFramePhys* p = &g_fphys[idx]; fetch_us += p->fetch_us; coll_us += p->coll_us; coll_calls += p->coll_calls;
            if (ms > (float)slow_ms) {                                      // keep the NSLOW slowest, in time order
                ++over;
                if (nslow < NSLOW) slow_idx[nslow++] = idx;
                else { unsigned m = 0; for (unsigned j = 1; j < NSLOW; ++j) if (c->frames[slow_idx[j]].ms < c->frames[slow_idx[m]].ms) m = j;
                       if (ms > c->frames[slow_idx[m]].ms) { memmove(&slow_idx[m], &slow_idx[m + 1], (NSLOW - 1 - m) * sizeof(unsigned)); slow_idx[NSLOW - 1] = idx; } }
            }
        }
    }
    double secs = (now - last_tick) / 1000.0;
    last_tick = now; last_total = total;
    if (!k) return;                                                         // no frames (loading, minimised): nothing to say
    qsort(buf, k, sizeof(float), cmp_ms);
    unsigned worst = k / 100; if (!worst) worst = 1;
    for (unsigned i = 0; i < worst; ++i) slow += buf[k - 1 - i];
    unsigned mode = (flags >> 1) & 7u; if (mode > 4) mode = 0;
    logf_("par/fps-log: last %.1f s: %u frames, %.1f fps, 1%% low %.1f fps, slowest %.1f ms; %s, %u threads%s", secs, k + lost, 1000.0 * k / sum,
          1000.0 * worst / slow, buf[k - 1], modes[mode], (flags >> 8) & 63u, lost ? " (ring overrun: the oldest frames are counted but not timed)" : "");
    if (!slow_ms) return;
    // The game thread's wait in fetchResults is the part of the frame physics holds up; the collision stage runs on the PhysX thread inside that step.
    logf_("par/fps-log: physics per frame: fetchResults %.2f ms (%.0f%% of frame time), collision stage %.2f ms in %.1f calls; %u frames over %d ms",
          fetch_us / 1000.0 / k, fetch_us / 10.0 / sum, coll_us / 1000.0 / k, coll_calls / k, over, slow_ms);
    unsigned clock = par_ctl_now_ms();
    for (unsigned j = 0; j < nslow; ++j) {
        const ParFrame* f = &c->frames[slow_idx[j]]; const ParFramePhys* p = &g_fphys[slow_idx[j]];
        logf_("par/slow-frame: %.1f ms, %.2f s ago: fetchResults %.1f ms in %u blocking calls, collision stage %.1f ms in %u calls, the rest %.1f ms",
              f->ms, (clock - f->t_ms) / 1000.0, p->fetch_us / 1000.0, p->fetches, p->coll_us / 1000.0, p->coll_calls, f->ms - p->fetch_us / 1000.0);
    }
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

// physx_par.txt edited while the game runs (a plugin, a script, a text editor): the first number is the thread count, 0 or 1 is off, as at start-up.
// Checked once a second by file time. The first call only records the time, so values set live from the panel are not overwritten at start.
void par_cfg_watch(ParCtl* c)
{
    static DWORD next; static FILETIME last; static int primed;
    DWORD now = GetTickCount(); if ((int)(now - next) < 0) return;
    next = now + 1000;
    char p[MAX_PATH * 2]; snprintf(p, sizeof(p), "%sphysx_par.txt", c->dir);
    WIN32_FILE_ATTRIBUTE_DATA d; if (!GetFileAttributesExA(p, GetFileExInfoStandard, &d)) return;
    if (!primed) { last = d.ftLastWriteTime; primed = 1; return; }
    if (!CompareFileTime(&d.ftLastWriteTime, &last)) return;
    last = d.ftLastWriteTime;
    int v = -1; FILE* f = fopen(p, "r"); if (!f) return;
    int ok = fscanf(f, "%d", &v); fclose(f);
    if (ok != 1 || v < 0) return;                                          // half-written or unreadable: the next change tries again
    if (c->max_threads > 0 && v > c->max_threads) v = c->max_threads;
    if (v < 2) c->enabled = 0; else { c->threads = v; c->enabled = 1; }
    if (v < 2) logf_("par: physx_par.txt changed -> off"); else logf_("par: physx_par.txt changed -> %d threads", v);
}
