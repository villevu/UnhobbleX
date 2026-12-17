"""Steam on Linux (native, Flatpak or Snap): its libraries, the Proton prefix of a game, the steam:// commands; and what /proc says about
running programs and the CPU."""
import os
import re
import subprocess

from .paths import home


def _add(lst, p):
    if p and p not in lst:
        lst.append(p)


def roots():
    h = home()
    candidates = [
        os.path.join(h, ".steam", "steam"), os.path.join(h, ".steam", "root"), os.path.join(h, ".local", "share", "Steam"),
        os.path.join(h, ".var", "app", "com.valvesoftware.Steam", ".local", "share", "Steam"),
        os.path.join(h, ".var", "app", "com.valvesoftware.Steam", "data", "Steam"),
        os.path.join(h, "snap", "steam", "common", ".local", "share", "Steam"),
    ]
    out = []
    for c in candidates:
        if os.path.isdir(os.path.join(c, "steamapps")):
            _add(out, os.path.realpath(c))
    return out


def libraries():
    """Every library folder: the Steam roots and what their libraryfolders.vdf lists."""
    libs = []
    for r in roots():
        _add(libs, r)
        for vdf in (os.path.join(r, "steamapps", "libraryfolders.vdf"), os.path.join(r, "config", "libraryfolders.vdf")):
            try:
                with open(vdf, encoding="utf-8", errors="replace") as f:
                    text = f.read()
            except OSError:
                continue
            for m in re.finditer(r'"path"\s+"([^"]+)"', text):
                p = m.group(1).replace("\\\\", "\\")
                if os.path.isdir(os.path.join(p, "steamapps")):
                    _add(libs, os.path.realpath(p))
    return libs


def library_of(directory, libs):
    """The library that holds a game folder (<library>/steamapps/common/...), or None."""
    real = os.path.realpath(directory) + "/"
    for lib in libs:
        if real.startswith(lib.rstrip("/") + "/steamapps/common/"):
            return lib
    return None


def prefix_of(app_id, game_library, libs):
    """The Proton prefix Steam made for the game: <library>/steamapps/compatdata/<appid>/pfx, the game's own library first."""
    if not app_id:
        return None
    for lib in ([game_library] if game_library else []) + libs:
        pfx = os.path.join(lib, "steamapps", "compatdata", str(app_id), "pfx")
        if os.path.isdir(os.path.join(pfx, "drive_c")):
            return pfx
    return None


def has_manifest(library, app_id):
    return bool(app_id and library and os.path.isfile(os.path.join(library, "steamapps", "appmanifest_%d.acf" % app_id)))


def open_url(url):
    """steam://... goes to the running Steam (or starts it) through the desktop's URL handler."""
    for tool in ("xdg-open", "steam"):
        try:
            subprocess.Popen([tool, url], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, start_new_session=True)
            return
        except OSError:
            continue
    raise RuntimeError("Could not hand %s to Steam: neither xdg-open nor steam is available." % url)


def run(app_id):
    open_url("steam://rungameid/%d" % app_id)


def verify(app_id):
    open_url("steam://validate/%d" % app_id)


def running_programs():
    """The Windows program names (lower case, no folder) of every live process.  Wine shows a program's Windows path as its command line
    (C:\\...\\ShippingPC-BmGame.exe); zombies don't count.  One pass over /proc answers for every game."""
    found = set()
    try:
        pids = [d for d in os.listdir("/proc") if d.isdigit()]
    except OSError:
        return found
    for pid in pids:
        try:
            with open("/proc/%s/cmdline" % pid, "rb") as f:
                first = f.read().split(b"\0", 1)[0].decode("utf-8", "replace")
            name = first[max(first.rfind("\\"), first.rfind("/")) + 1:].lower()
            if not name.endswith(".exe") or name in found:
                continue
            with open("/proc/%s/stat" % pid, "rb") as f:
                stat = f.read().decode("utf-8", "replace")
            close = stat.rfind(")")
            if close > 0 and close + 2 < len(stat) and stat[close + 2] == "Z":
                continue
            found.add(name)
        except OSError:
            continue
    return found


def running(exe):
    return exe.lower() in running_programs()


def physical_cores():
    """Distinct (package, core) pairs in /proc/cpuinfo; 0 when unknown."""
    seen, package = set(), "0"
    try:
        with open("/proc/cpuinfo") as f:
            for line in f:
                key, _, value = line.partition(":")
                key, value = key.strip(), value.strip()
                if key == "physical id":
                    package = value
                elif key == "core id":
                    seen.add((package, value))
    except OSError:
        return 0
    return len(seen)


MAX_THREADS = 32


def logical_processors():
    return os.cpu_count() or 2


def default_thread_count():
    """The Windows panel's choice (Cores.cs): 12 on an 8-core / 16-thread CPU, 8 on others, never more than the CPU has."""
    logical, physical = logical_processors(), physical_cores()
    preferred = 12 if logical == 16 and physical == 8 else 8
    return max(2, min(preferred, logical))


def thread_limit():
    return max(2, min(MAX_THREADS, logical_processors()))
