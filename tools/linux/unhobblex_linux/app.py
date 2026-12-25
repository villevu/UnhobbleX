"""Starts the window, or runs a command-line option without one:
  unhobblex --list                       what was found, and each game's state
  unhobblex --plan <game>                what --install would change
  unhobblex --install <game>             set up or update
  unhobblex --remove <game> [--force]    put the original files back (--force: also when no original loader was kept)
  unhobblex --effects <game>             turn the game's PhysX effects on
  unhobblex --threads <game> <n|off>     what the game starts with
  unhobblex --live [seconds]             print what the live monitor reads, once a second (default: until stopped)
To change a running game's mode or threads from a script, use tools/unhobblex_live.py (DEVELOPMENT.md, "Live controls for scripts").
<game> is a Steam app id, the exe name or part of the game's name, or the game's folder (to pick one copy of a game installed twice)."""
import os
import sys

from . import installer as ins
from . import steam
from .paths import data_root, loader_path


def effects_text(g):
    return "on" if g.effects == 1 else "off" if g.effects == 0 else "not checked yet" if ins.reads_effects(g.d) else "set in the game"


def _list():
    print("Loader: %s%s" % (loader_path() or "(not found)", "" if ins.our_loader() else "  [missing]"))
    print("Steam libraries: " + ", ".join(steam.libraries()))
    print("Settings: " + data_root())
    for g in ins.find_games():
        if g.dir is None:
            print("\n%s: not found" % g.d.name)
            continue
        print("\n%s [%s]%s" % (ins.title(g), g.store or "other", "  RUNNING" if g.running else ""))
        print("  folder:  " + g.dir)
        print("  prefix:  " + (g.prefix.root if g.prefix else "(none yet)"))
        kept = ", added (the game's own files untouched)" if g.added else ", original kept" if g.has_backup else ""
        print("  loader:  " + g.state + kept + (", setup incomplete" if g.setup_incomplete else ""))
        print("  physx:   %s - %s" % ("supported" if g.core_ok else "NOT supported", g.core_text))
        print("  effects: " + effects_text(g))
        if g.state != ins.ORIGINAL:
            print("  start:   " + ("UnhobbleX on, %d threads" % g.start_threads if g.start_enabled else "original PhysX"))
        if g.working:
            print("  parallel physics confirmed: " + g.working)
        elif g.last_run_no_work:
            print("  last run: no parallel physics seen (effects off, GPU PhysX, or no effects-heavy scene)")


def _live(seconds):
    """The monitor without the window: connects as the Live monitor page does and prints one line a second."""
    import time
    from . import livemon as lm
    end = time.time() + seconds if seconds else None
    link, session, waiting = lm.Link(), None, False
    names = {lm.OFF: "Original", lm.EXACT: "UnhobbleX", lm.ENHANCED: "UnhobbleX+", lm.PROMAX: "Max", lm.GPU: "GPU"}
    while end is None or time.time() < end:
        s, error = link.snapshot()
        if error:
            print(time.strftime("%H:%M:%S"), "request refused:", error, flush=True)
        if session and (not s or s["session"] != session):
            print(time.strftime("%H:%M:%S"), "disconnected: the game ended", flush=True)
            session = None
        if s:
            if not session:
                session, waiting = s["session"], False
                print(time.strftime("%H:%M:%S"), "connected: %s, session %s" % (lm.GAME_NAMES.get(s["game"], "PhysX game"), session), flush=True)
            v = lm.ModeView(s)
            r = lm.rates(list(link.samples), 10)
            fps = "fps now %.0f avg10s %.0f" % r[:2] if r and s["frames"] else "no frames counted"
            print(time.strftime("%H:%M:%S"), "mode %s | threads %d of %d | %s | parallel calls %d (%s/s)%s"
                  % (names.get(v.selected, "?") if v.usable else v.placeholder, s["threads"], s["limit"], fps, s["parallel_calls"],
                     "%.0f" % r[2] if r else "?", " | locked by a benchmark" if s["locked"] else ""), flush=True)
        elif not waiting:
            print(time.strftime("%H:%M:%S"), "waiting for a game", flush=True)
            waiting = True
        time.sleep(1)
    link.close()


def _find(args):
    if len(args) < 2:
        raise ValueError(args[0] + " needs a game: a Steam app id, the exe name or part of its name.")
    q, hits = args[1], []
    if os.path.isdir(q):                        # a game folder: picks one copy when the game is installed more than once
        g = ins.identify(os.path.abspath(q))
        if g is None:
            raise ValueError("No supported game in %s." % q)
        return g
    for g in ins.find_games():
        if g.dir and (q == str(g.d.app_id) or q.lower() == g.d.exe.lower() or q.lower() in g.d.name.lower()):
            hits.append(g)
    if not hits:
        raise ValueError('No installed supported game matches "%s". See --list.' % q)
    if len(hits) > 1:
        raise ValueError('"%s" matches %d games: %s. Give the game\'s folder instead to pick one.'
                         % (q, len(hits), "; ".join("%s (%s)" % (ins.title(h), h.dir) for h in hits)))
    return hits[0]


def cli(args):
    try:
        op = args[0]
        if op in ("--help", "-h"):
            print(__doc__)
        elif op == "--list":
            _list()
        elif op == "--live":
            _live(float(args[1]) if len(args) > 1 else 0)
        elif op == "--plan":
            for s in ins.install_plan(_find(args)):
                print("  - " + s)
        elif op == "--install":
            g = _find(args)
            ins.install(g)
            print("%s: set up. %s" % (ins.title(g), g.core_text))
        elif op == "--remove":
            g = _find(args)
            ins.remove(g, "--force" in args[2:])
            print(ins.title(g) + ": UnhobbleX removed, the original files are back.")
        elif op == "--effects":
            g = _find(args)
            ins.turn_on_physx_effects(g)
            ins.inspect(g)
            print("%s: PhysX effects %s" % (ins.title(g), effects_text(g)))
        elif op == "--threads":
            g = _find(args)
            if len(args) < 3:
                raise ValueError("--threads <game> <n|off>")
            if args[2] == "off":
                ins.save_startup(g, False, g.start_threads)
            else:
                ins.save_startup(g, True, int(args[2]))
            print("%s: starts %s" % (ins.title(g), "with UnhobbleX on, %d threads" % g.start_threads if g.start_enabled else "on the original PhysX"))
        else:
            print("Unknown option %s. See --help." % op, file=sys.stderr)
            return 2
        return 0
    except ins.NoBackup as ex:
        print("%s Use --remove <game> --force to delete UnhobbleX's loader anyway, then let Steam verify the game." % ex, file=sys.stderr)
        return 1
    except Exception as ex:
        print(ex, file=sys.stderr)
        return 1


def main(args):
    if args and args[0].startswith("-"):
        return cli(args)
    try:
        from .window import run
    except (ImportError, ValueError) as ex:
        print("The window needs GTK 4 and libadwaita for Python (Ubuntu: sudo apt install python3-gi gir1.2-gtk-4.0 gir1.2-adw-1): %s" % ex,
              file=sys.stderr)
        return 1
    return run(args)
