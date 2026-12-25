"""The live link to a running game, through the loader's public live interface (loader/par_live.h, tools/unhobblex_live.py): which game it is,
its PhysX mode and thread count, its frame count and parallel physics calls, and requests to change the mode or the thread count.  The client
runs on a worker thread, so the window never waits for a game.  Also the CPU load per logical processor, from /proc/stat.
No GTK here: the window (monitor.py) draws what this module reads."""
import os
import re
import sys
import threading
import time

_TOOLS = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))      # tools/, which holds unhobblex_live.py
if os.path.isfile(os.path.join(_TOOLS, "unhobblex_live.py")) and _TOOLS not in sys.path:
    sys.path.append(_TOOLS)
import unhobblex_live as ul  # noqa: E402

# loader/par_ctl.h PC_GAME_*
GAME_NONE, GAME_METRO, GAME_BL2, GAME_ARKHAM, GAME_MIRRORS, GAME_CRYO, GAME_MAFIA, GAME_ARKHAM_CITY, GAME_ALICE = range(9)
GAME_NAMES = {GAME_METRO: "Metro 2033 / Last Light", GAME_BL2: "Borderlands 2", GAME_ARKHAM: "Batman: Arkham Asylum", GAME_MIRRORS: "Mirror's Edge",
              GAME_CRYO: "Cryostasis", GAME_MAFIA: "Mafia II", GAME_ARKHAM_CITY: "Batman: Arkham City", GAME_ALICE: "Alice: Madness Returns"}
GAME_EXES = {GAME_METRO: ("metro2033.exe", "metroll.exe"), GAME_BL2: ("borderlands2.exe",), GAME_ARKHAM: ("shippingpc-bmgame.exe",),
             GAME_MIRRORS: ("mirrorsedge.exe",), GAME_CRYO: ("cryostasis.exe",), GAME_MAFIA: ("mafia2.exe",), GAME_ARKHAM_CITY: ("batmanac.exe",),
             GAME_ALICE: ("alicemadnessreturns.exe",)}

OFF, EXACT, ENHANCED, PROMAX, GPU = "off", "exact", "plus", "max", "gpu"    # the client's mode names
MODE_LEVEL = {OFF: 0, EXACT: 1, ENHANCED: 2, PROMAX: 3, GPU: 4}

ORIGINAL_TEXT = "Stock PhysX (single-threaded). Runs the original, unmodified physics engine."
EXACT_TEXT = "Multithreaded CPU PhysX with stock effects. The physics give the same results as the original wherever this has been tested."
GPU_TEXT = ("PhysX runs on your graphics card. To speed PhysX up with UnhobbleX, set the PhysX processor to CPU and restart the game.")


def enhanced_tip(game):
    return "UnhobbleX+ (experimental). " + {
        GAME_ARKHAM_CITY: "Optimizes dense smoke and cloth physics for higher FPS. Cape motion and smoke density may look slightly different during heavy combat.",
        GAME_ARKHAM: "Reduces cloth solver passes to save CPU time. Capes may appear slightly softer or tear differently.",
        GAME_MAFIA: "Optimizes coat cloth and puts settled rubble to sleep until disturbed, freeing up CPU time during shootouts.",
        GAME_METRO: "Puts settled fluid and debris particles to sleep until disturbed, reducing CPU load in prolonged combat.",
        GAME_CRYO: "Simplifies fluid particle interactions and culls older droplets under heavy load for smoother water effects.",
        GAME_MIRRORS: "Multithreads standard particle and glass collisions. Switch to UnhobbleX Max for extra combat debris and flight.",
        GAME_ALICE: "Lifts the game's limit of about 30 FPS.",
    }.get(game, "Keeps stock particle counts while running a lighter fluid simulation for acid and slag. Under heavy load it lowers fluid detail to keep the frame rate up.")


def promax_tip(game):
    flight = "Hold the configured rise key to take off in no-clip flight."
    if game == GAME_BL2:
        return "UnhobbleX Max (Borderlands 2): maximum particles by default, with adaptive detail off, plus unlimited ammo and grenades. " + flight
    return ("UnhobbleX Max (Mirror's Edge): extra glass on door barges and takeoffs, plus glass, concrete and sparks on punches. Choosing another "
            "mode lands you and restores collision. " + flight)


class ModeView:
    """Which modes the connected game offers (the loader says so), which is in effect, and what to say under the switch."""

    def __init__(self, s):
        self.usable, self.selected, self.choices, self.note, self.placeholder = False, OFF, [], "", ""
        mode, game = s["mode"], s["game"]
        if mode == GPU:
            self.usable, self.selected, self.note = True, GPU, GPU_TEXT
            self.choices = [(GPU, "PhysX: GPU", GPU_TEXT)]
            return
        if mode not in MODE_LEVEL or not s["modes"]:
            self.placeholder = "PhysX hook not active"
            self.note = "Waiting for the game's PhysX core. If this persists, check physx_loader.log for an unsupported build or setup error."
            return
        self.usable, self.selected = True, mode
        texts = {OFF: ("Original PhysX", ORIGINAL_TEXT), EXACT: ("UnhobbleX", EXACT_TEXT),
                 ENHANCED: ("UnhobbleX+", enhanced_tip(game)), PROMAX: ("UnhobbleX Max", promax_tip(game))}
        self.choices = [(m,) + texts[m] for m in s["modes"] if m in texts]
        self.note = texts.get(mode, ("", ""))[1]
        if s["locked"]:
            self.note += "\nA benchmark is recording: the mode and thread count are held until it ends."

    def offers(self, m):
        return any(c[0] == m for c in self.choices)


class Link:
    """The connection to one running game.  A worker thread finds a session, reads its state twice a second and sends the requests; the window
    reads snapshot() and samples, and calls request()."""

    def __init__(self, on_change=None):
        self.on_change = on_change            # called on the worker thread after each new state or error (the window hands it to GTK)
        self._lock = threading.Lock()
        self._state, self._error, self._queue = None, None, []
        self.samples = []                     # [(monotonic s, frames, parallel calls, mode)], oldest first
        self._stop = threading.Event()
        self._thread = threading.Thread(target=self._run, name="unhobblex-live", daemon=True)
        self._thread.start()

    def close(self):
        self._stop.set()

    def snapshot(self):
        """(the latest state or None, the error of the last request or None); an error is returned once."""
        with self._lock:
            error, self._error = self._error, None
            return (dict(self._state) if self._state else None), error

    def request(self, mode=None, threads=None):
        with self._lock:
            self._queue.append((mode, threads))

    def _publish(self, state=None, error=None):
        with self._lock:
            if state and (not self._state or state["session"] != self._state["session"]):
                self.samples = []
            self._state, self._error = state, error
            if state:
                self.samples.append((time.monotonic(), state["frames"], state["parallel_calls"], state["mode"]))
                if len(self.samples) > 4000:
                    del self.samples[:500]
        if self.on_change:
            self.on_change()

    def _run(self):
        session = None
        while not self._stop.is_set():
            try:
                if session is None:
                    found = sorted(ul.sessions(), key=lambda s: s["session"])
                    if not found:
                        if self._state:
                            self._publish(None)
                        self._stop.wait(1.5)
                        continue
                    session = found[-1]["session"]
                with self._lock:
                    queue, self._queue = self._queue, []
                error = None
                for mode, threads in queue:
                    try:
                        ul.configure(session, mode=mode, threads=threads)
                    except ul.LiveError as ex:
                        error = str(ex)
                self._publish(ul.status(session), error)
            except (OSError, ul.LiveError):
                session = None
                self._publish(None)
            self._stop.wait(0.5)


def rates(samples, window_s, now=None):
    """(frames per second over the last second, over window_s, parallel calls per second over window_s) from Link.samples; None without two
    samples.  The loader counts frames only where its frame hook is installed."""
    if len(samples) < 2:
        return None
    now = now or samples[-1][0]

    def over(seconds, k):
        first = next((s for s in samples if s[0] >= now - seconds), samples[0])
        last = samples[-1]
        if first is last:
            first = samples[-2]
        dt = last[0] - first[0]
        return (last[k] - first[k]) / dt if dt > 0 else 0.0
    return over(1.2, 1), over(window_s, 1), over(window_s, 2)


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


def running_windows_dirs(exes):
    """The Windows folders of the running Wine programs named in exes (lower case), from their command lines."""
    out = []
    for pid in os.listdir("/proc"):
        if not pid.isdigit():
            continue
        try:
            with open("/proc/%s/cmdline" % pid, "rb") as f:
                first = f.read().split(b"\0", 1)[0].decode("utf-8", "replace")
        except OSError:
            continue
        cut = max(first.rfind("\\"), first.rfind("/"))
        if first[cut + 1:].lower() in exes and ":" in first[:3]:
            out.append(first[:cut])
    return out


def game_of(state, games):
    """The GameInfo (installer.find_games) the connected session belongs to: a found game of the session's kind whose folder a running program
    of that game has; else the only found game of that kind; else None."""
    exes = GAME_EXES.get(state["game"], ())
    kind = [g for g in games if g.dir and g.d.exe.lower() in exes]
    for windows_dir in running_windows_dirs(exes):
        g = windows_dir_to_game(windows_dir, kind)
        if g:
            return g
    return kind[0] if len(kind) == 1 else None


def windows_dir_to_game(windows_dir, games):
    """The GameInfo whose folder is windows_dir: matched by the folder's last two names, as the drive letters differ."""
    for g in games:                             # exact first: the Windows folder seen through the game's own prefix (two copies of a game)
        if g.dir and g.prefix:
            unix = g.prefix.to_unix(windows_dir.rstrip("\\"))
            if unix and os.path.realpath(unix) == os.path.realpath(g.dir):
                return g
    tail = [p.lower() for p in re.split(r"[\\/]+", windows_dir.strip("\\/")) if p][-2:]
    for g in games:
        if g.dir and [p.lower() for p in g.dir.rstrip("/").split("/")][-2:] == tail:
            return g
    return None
