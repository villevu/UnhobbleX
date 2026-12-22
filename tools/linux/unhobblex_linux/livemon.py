"""The live link to a running game: the loader's control block (loader/par_ctl.h, version 4), which under Proton the loader also keeps as a file,
/dev/shm/UnhobbleX/PhysXParCtl_<Windows pid> (loader/par_ctl.c).  The panel maps the same memory: it reads the loader's statistics and the frame
ring, and writes the control fields (mode, threads, overlay) as the Windows panel does.  Also the CPU load per logical processor, from /proc/stat.
No GTK here: the window (monitor.py) draws what this module reads."""
import mmap
import os
import re
import struct
import time

SHM_DIR = "/dev/shm/UnhobbleX"
MAGIC, VERSION, SIZE = 0x43505850, 4, 32768
HIST_N, FRAMES_N = 512, 2048

# Offsets (loader/par_ctl.h; the same table as tools/UnhobbleX/UnhobbleX.cs class Off)
O = dict(magic=0x00, version=0x04, game=0x08, hook_ok=0x0C, pid=0x10, heartbeat=0x14,
         enabled=0x18, threads=0x1C, min_us=0x20, target_us=0x24, split_min=0x28, max_k=0x2C, log_stats=0x30,
         max_threads=0x38, hw_threads=0x3C,
         calls_par=0x40, calls_small=0x44, calls_busy=0x48, calls_off=0x4C,
         fluids_sph=0x50, fluids_nopi=0x54, fluids_other=0x58, fluids_hw=0x5C,
         last_packets=0x60, last_particles=0x64, last_tasks=0x68, last_woken=0x6C,
         last_kind=0x9C, hist_total=0xA0,
         cloth_single=0xA4, cloth_below=0xA8, cloth_unsup=0xAC, cloth_shared=0xB0, cloth_noscale=0xB4,
         overlay_mode=0xB8, overlay_status=0xBC,
         effects_mode=0xCC, effects_status=0xD0,
         bl2_adaptive_mode=0x114,
         sound_schema=0x12C, sound_muted=0x130, effects_promax=0x134, overlay_pos=0x138, physx_processor=0x13C,
         budget_schema=0x140, budget_mode=0x144, budget_fixed=0x148, budget_fps=0x14C, budget_bench=0x150, benchmark_mode_lock=0x154,
         hist=0x200, dir=0x1200, fps_src=0x1400, frames_total=0x1404, clock_ms=0x1408, fps_state=0x140C, frames=0x1410)
F = dict(last_wall_ms=0x70, last_work_ms=0x74, last_maxthr_ms=0x78, last_pred_ms=0x7C,
         avg_par_ms=0x80, avg_off_ms=0x84, avg_small_ms=0x88, avg_speedup=0x8C, avg_eff=0x90, peak_work_ms=0x94, peak_wall_ms=0x98,
         effects_multiplier=0xD4)

GAME_NONE, GAME_METRO, GAME_BL2, GAME_ARKHAM, GAME_MIRRORS, GAME_CRYO, GAME_MAFIA, GAME_ARKHAM_CITY = range(8)
FLAG_PAR, FLAG_SMALL, FLAG_OFF = 1, 2, 3
OFF, EXACT, ENHANCED, PROMAX, GPU = range(5)          # Modes.cs PhysMode
STATUS_ABSENT, STATUS_READY, STATUS_ACTIVE, STATUS_FAILED = range(4)
OVL_SUPPORTED, OVL_WAITING, OVL_ACTIVE, OVL_NO_DXGI, OVL_NO_FPS, OVL_FAILED, OVL_NO_HOOK, OVL_NO_API = 0x100, 0, 1, 2, 3, 4, 5, 6

GAME_NAMES = {"borderlands2.exe": "Borderlands 2", "borderlandspresequel.exe": "Borderlands: The Pre-Sequel", "metro2033.exe": "Metro 2033", "metroll.exe": "Metro: Last Light",
              "shippingpc-bmgame.exe": "Batman: Arkham Asylum", "batmanac.exe": "Batman: Arkham City", "mafia2.exe": "Mafia II",
              "mirrorsedge.exe": "Mirror's Edge", "cryostasis.exe": "Cryostasis", "cm2.exe": "Crazy Machines 2",
              "thebureau.exe": "The Bureau: XCOM Declassified", "alicemadnessreturns.exe": "Alice: Madness Returns",
              "bmlauncher.exe": "Batman launcher (the game follows)"}     # both Arkhams' launchers load the loader too


class Block:
    """One game's control block, mapped.  Values are read straight from the shared memory at each call."""

    def __init__(self, path, pid, exe):
        self.path, self.pid, self.exe = path, pid, exe            # pid: the Linux process that maps it; exe: its Windows program name
        self._f = open(path, "r+b")
        try:
            self._m = mmap.mmap(self._f.fileno(), SIZE, mmap.MAP_SHARED, mmap.PROT_READ | mmap.PROT_WRITE)
        except Exception:
            self._f.close()
            raise
        self.key = os.fstat(self._f.fileno()).st_ino

    def current(self):
        """Still the file the game uses: Wine often reuses the same Windows pid, so a new session has the same file name but a new file."""
        try:
            return os.stat(self.path).st_ino == self.key
        except OSError:
            return False

    @property
    def valid(self):
        return self.u("magic") == MAGIC and self.u("version") == VERSION

    def close(self):
        try:
            self._m.close()
            self._f.close()
        except (OSError, ValueError, BufferError):
            pass

    def u(self, name):
        return struct.unpack_from("<I", self._m, O[name])[0]

    def i(self, name):
        return struct.unpack_from("<i", self._m, O[name])[0]

    def f(self, name):
        v = struct.unpack_from("<f", self._m, F[name])[0]
        return v if v == v and abs(v) != float("inf") else 0.0     # written by another process: never NaN in the text

    def set(self, name, value):
        struct.pack_into("<I", self._m, O[name], value & 0xFFFFFFFF)

    @property
    def name(self):
        return GAME_NAMES.get(self.exe, "PhysX 2.8.1 game" if self.u("game") == GAME_ARKHAM else "unknown game")

    @property
    def windows_dir(self):
        raw = self._m[O["dir"]:O["dir"] + 260]
        return raw.split(b"\0", 1)[0].decode("latin-1")

    def history(self, show=400):
        """The latest physics steps: [(ms, flags)], oldest first."""
        total = self.u("hist_total")
        n = min(total, HIST_N, show)
        out = []
        for k in range(total - n, total):
            ms, fl = struct.unpack_from("<fI", self._m, O["hist"] + (k % HIST_N) * 8)
            out.append((ms if ms == ms else 0.0, fl))
        return out

    def frames_since(self, last_total):
        """New frames since frames_total was last_total (None: the ones still in the ring).  Returns (frames_total, [(t_ms, ms, flags)])."""
        total = self.u("frames_total")
        if last_total is None or total < last_total:
            last_total = max(0, total - FRAMES_N)
        n = min(total - last_total, FRAMES_N)
        out = []
        for k in range(total - n, total):
            ms, t, fl = struct.unpack_from("<fII", self._m, O["frames"] + (k % FRAMES_N) * 12)
            out.append((t, ms, fl))
        return total, out


def _maps_of(pid):
    try:
        with open("/proc/%s/maps" % pid, "rb") as f:
            return f.read()
    except OSError:
        return b""


def find_live():
    """The control blocks of running games: {path: (linux pid, windows exe name)}.  A block is live while a Wine process maps its file; files
    nobody maps any more (a game killed with its wineserver) are removed."""
    try:
        files = [n for n in os.listdir(SHM_DIR) if n.startswith("PhysXParCtl_")]
    except OSError:
        return {}
    if not files:
        return {}
    wanted = {os.path.join(SHM_DIR, n).encode() for n in files}
    live = {}
    for pid in os.listdir("/proc"):
        if not pid.isdigit():
            continue
        try:
            with open("/proc/%s/cmdline" % pid, "rb") as f:
                first = f.read().split(b"\0", 1)[0].decode("utf-8", "replace")
        except OSError:
            continue
        exe = first[max(first.rfind("\\"), first.rfind("/")) + 1:].lower()
        if not exe.endswith(".exe"):
            continue
        maps = _maps_of(pid)
        if b"/dev/shm/UnhobbleX/" not in maps:
            continue
        for path in wanted:
            if path + b"\n" in maps:
                live[path.decode()] = (int(pid), exe)
    for n in files:
        p = os.path.join(SHM_DIR, n)
        if p not in live:
            try:
                st = os.stat(p)
                if st.st_size == SIZE and time.time() - st.st_mtime > 60:    # (a game that has just created it maps it a moment later)
                    os.remove(p)
            except OSError:
                pass
    return live


# ---------------------------------------------------------------- what the mode switch offers (tools/UnhobbleX/Modes.cs ModeView)
def offers_enhanced(game, status):
    return game in (GAME_BL2, GAME_MIRRORS) or (game in (GAME_MAFIA, GAME_METRO, GAME_ARKHAM, GAME_ARKHAM_CITY, GAME_CRYO)
                                                 and status in (STATUS_READY, STATUS_ACTIVE))


def offers_promax(game):
    return game in (GAME_MIRRORS, GAME_BL2)


ORIGINAL_TEXT = "Stock PhysX (single-threaded). Runs the original, unmodified physics engine."
EXACT_TEXT = "Multithreaded CPU PhysX with stock effects. The physics give the same results as the original wherever this has been tested."
GPU_TEXT = ("PhysX runs on your graphics card. UnhobbleX shows and records performance here. To speed PhysX up with UnhobbleX, set the PhysX "
            "processor to CPU and restart the game.")


def enhanced_tip(game):
    return "UnhobbleX+ (experimental). " + {
        GAME_ARKHAM_CITY: "Optimizes dense smoke and cloth physics for higher FPS. Cape motion and smoke density may look slightly different during heavy combat.",
        GAME_ARKHAM: "Reduces cloth solver passes to save CPU time. Capes may appear slightly softer or tear differently.",
        GAME_MAFIA: "Optimizes coat cloth and puts settled rubble to sleep until disturbed, freeing up CPU time during shootouts.",
        GAME_METRO: "Puts settled fluid and debris particles to sleep until disturbed, reducing CPU load in prolonged combat.",
        GAME_CRYO: "Simplifies fluid particle interactions and culls older droplets under heavy load for smoother water effects.",
        GAME_MIRRORS: "Multithreads standard particle and glass collisions. Switch to UnhobbleX Max for extra combat debris and flight.",
    }.get(game, "Keeps stock particle counts while running a lighter fluid simulation for acid and slag. Under heavy load it lowers fluid detail to keep the frame rate up.")


def promax_tip(game):
    flight = "Hold the configured rise key to take off in no-clip flight."
    if game == GAME_BL2:
        return "UnhobbleX Max (Borderlands 2): maximum particles by default, with adaptive detail off, plus unlimited ammo and grenades. " + flight
    return ("UnhobbleX Max (Mirror's Edge): extra glass on door barges and takeoffs, plus glass, concrete and sparks on punches. Choosing another "
            "mode lands you and restores collision. " + flight)


class ModeView:
    """Which modes the connected game offers, which is in effect, and what to say under the switch."""

    def __init__(self, b):
        self.usable, self.selected, self.choices, self.note, self.warn, self.placeholder = False, OFF, [], "", False, ""
        game, status, proc = b.u("game"), b.u("effects_status"), b.u("physx_processor")
        on_gpu = bool(proc & 0x100) and (proc & 3) == 1
        if not b.u("hook_ok") and not on_gpu:
            self.placeholder = "PhysX hook not active"
            self.note = "Waiting for the game's PhysX core. If this persists, check physx_loader.log for an unsupported build or setup error."
            return
        self.usable = True
        if on_gpu:
            self.choices = [(GPU, "PhysX: GPU", GPU_TEXT)]
            self.selected, self.note = GPU, GPU_TEXT
            return
        offered = offers_enhanced(game, status)
        promax = offered and offers_promax(game)
        self.choices = [(OFF, "Original PhysX", ORIGINAL_TEXT), (EXACT, "UnhobbleX", EXACT_TEXT)]
        if offered:
            self.choices.append((ENHANCED, "UnhobbleX+", enhanced_tip(game)))
        if promax:
            self.choices.append((PROMAX, "UnhobbleX Max", promax_tip(game)))
        if not b.u("enabled"):
            self.selected = OFF
        elif b.u("effects_mode") == 1 and offered:
            self.selected = PROMAX if b.u("effects_promax") == 1 and promax else ENHANCED
        else:
            self.selected = EXACT
        mult = b.f("effects_multiplier") or 0.7
        active = status == STATUS_ACTIVE
        if self.selected == OFF:
            self.note = ORIGINAL_TEXT
        elif self.selected == EXACT:
            self.note = EXACT_TEXT
        elif game == GAME_ARKHAM:
            self.note = ("UnhobbleX+ adaptive cloth: %.0f%% iteration budget, 60 FPS target. Native contacts, attachments and update timing retained.\n%s"
                         % (mult * 100, "Active; authored iterations restored after every step." if active else "Waiting for the next cloth step."))
        elif game == GAME_ARKHAM_CITY:
            self.note = ("UnhobbleX+ (experimental): simplifies dense smoke interactions and reduces cloth update frequency when frame rate allows. "
                         "Cloth solver budget: %.0f%%.\n%s" % (mult * 100, "Cloth active." if active else "Waiting for the next cloth step."))
        elif game == GAME_MAFIA:
            self.note = ("UnhobbleX+ adaptive cloth and settled debris: %.0f%% cloth budget target, 60 FPS target.\n%s"
                         % (mult * 100, "Active; authored iterations restored after every step." if active else "Waiting for the next cloth step."))
        elif game == GAME_CRYO:
            self.note = "UnhobbleX+ (experimental): the water leaves out its farthest SPH neighbours. Water motion can differ slightly."
        elif game == GAME_METRO:
            self.note = "UnhobbleX+: settled fluid particles skip repeated mesh collisions, with regular support checks."
        else:
            self.note = dict((m, t) for m, _, t in self.choices)[self.selected]
        if game in (GAME_BL2, GAME_MIRRORS) and status == STATUS_FAILED and self.selected >= ENHANCED:
            self.note += "\nThe effects bridge stopped with an error and the original effects are back. Restart the game to try again."
            self.warn = True

    def offers(self, m):
        return any(c[0] == m for c in self.choices)


def mode_writes(m):
    """(field, value) in the order Modes.cs Writes gives: the pair never reads as an enhanced request halfway."""
    enabled = 0 if m in (OFF, GPU) else 1
    fx = 1 if m in (ENHANCED, PROMAX) else 0
    pm = 1 if m == PROMAX else 0
    en, ef, px = ("enabled", enabled), ("effects_mode", fx), ("effects_promax", pm)
    return [en, ef, px] if m == PROMAX else [px, en, ef] if m == ENHANCED else [px, ef, en]


def select_mode(b, m):
    """Writes a mode the game offers; returns False when it was refused (a benchmark holds the mode, or the game doesn't offer it)."""
    if b.u("benchmark_mode_lock") or not ModeView(b).offers(m) or m == GPU:
        return False
    if b.u("game") == GAME_BL2 and m in (ENHANCED, PROMAX):
        b.set("bl2_adaptive_mode", 1 if m == ENHANCED else 0)
    for name, v in mode_writes(m):
        b.set(name, v)
    return True


# ---------------------------------------------------------------- frames and statistics
class FrameLog:
    def __init__(self):
        self.t, self.ms, self.mode = [], [], []
        self.last_total = None

    def clear(self):
        self.__init__()

    def pull(self, b):
        self.last_total, new = b.frames_since(self.last_total)
        for t, ms, fl in new:
            self.t.append(t)
            self.ms.append(ms if ms == ms else 0.0)
            self.mode.append((fl >> 1) & 7 if fl & 0x80000000 else (EXACT if fl & 1 else OFF))
        if len(self.t) > 160000:
            del self.t[:20000], self.ms[:20000], self.mode[:20000]

    def lower_bound(self, t):
        lo, hi = 0, len(self.t)
        while lo < hi:
            mid = (lo + hi) >> 1
            if self.t[mid] < t:
                lo = mid + 1
            else:
                hi = mid
        return lo

    def stats(self, now_ms, window_s):
        """(now fps, average fps, 1% low fps, frame time ms, frames counted) as tools/UnhobbleX/UnhobbleX.cs FpsStats; None when no frames."""
        if not self.t:
            return None
        i1 = self.lower_bound(now_ms - 1000)
        now = float(len(self.t) - i1)
        frame_ms = sum(self.ms[i1:]) / (len(self.t) - i1) if len(self.t) > i1 else 0.0
        sample = [m for m in self.ms[self.lower_bound(now_ms - window_s * 1000):] if m <= 2000.0]   # loading screens and pauses don't count
        if not sample:
            return now, 0.0, 0.0, frame_ms, 0
        avg = 1000.0 / (sum(sample) / len(sample))
        sample.sort()
        worst = max(1, len(sample) // 100)
        low = 1000.0 / (sum(sample[-worst:]) / worst)
        return now, avg, low, frame_ms, len(sample)


def step_stats(hist):
    s = {FLAG_PAR: [0.0, 0.0, 0], FLAG_OFF: [0.0, 0.0, 0]}
    for ms, fl in hist:
        k = fl & 3
        if k in s:
            s[k][0] += ms
            s[k][1] = max(s[k][1], ms)
            s[k][2] += 1

    def one(k):
        tot, worst, n = s[k]
        return "–" if n == 0 else "avg %.2f, worst %.1f ms" % (tot / n, worst)
    return "Last %d steps:  hook on: %s   ·   hook off: %s" % (len(hist), one(FLAG_PAR), one(FLAG_OFF))


class CpuLoad:
    """Load per logical processor and in total, from /proc/stat, between two calls."""

    def __init__(self):
        self.prev = None

    def sample(self):
        cur = []
        try:
            with open("/proc/stat") as f:
                for line in f:
                    if not line.startswith("cpu"):
                        break
                    v = [int(x) for x in line.split()[1:]]
                    idle = v[3] + (v[4] if len(v) > 4 else 0)
                    cur.append((sum(v[:8]), idle))
        except (OSError, ValueError):
            return None
        prev, self.prev = self.prev, cur
        if not prev or len(prev) != len(cur):
            return None
        out = []
        for (t0, i0), (t1, i1) in zip(prev, cur):
            dt = t1 - t0
            out.append(0.0 if dt <= 0 else max(0.0, min(1.0, 1.0 - (i1 - i0) / dt)))
        return out[0], out[1:]


def windows_dir_to_game(windows_dir, games):
    """The GameInfo (from installer.find_games) whose folder is the loader's: matched by the folder's last two names, as the drive letters differ."""
    for g in games:                             # exact first: the loader's Windows folder seen through the game's own prefix (two copies of a game)
        if g.dir and g.prefix:
            unix = g.prefix.to_unix(windows_dir.rstrip("\\"))
            if unix and os.path.realpath(unix) == os.path.realpath(g.dir):
                return g
    tail = [p.lower() for p in re.split(r"[\\/]+", windows_dir.strip("\\/")) if p][-2:]
    for g in games:
        if g.dir and [p.lower() for p in g.dir.rstrip("/").split("/")][-2:] == tail:
            return g
    return None
