"""A Wine/Proton prefix seen from Linux: its user folders (where games keep their settings), its registry files, and Windows paths translated
into Linux ones.  Plus the other launchers (Heroic for GOG and Epic, Lutris) that keep games in prefixes of their own."""
import glob
import json
import os
import re

from .paths import ci_join, home


class WinePrefix:
    def __init__(self, root):
        self.root = root.rstrip("/")            # the folder that holds drive_c and system.reg

    @staticmethod
    def at(directory):
        if not directory:
            return None
        if os.path.isdir(os.path.join(directory, "drive_c")):
            return WinePrefix(directory)
        if os.path.isdir(os.path.join(directory, "pfx", "drive_c")):   # a Proton "compatdata" folder
            return WinePrefix(os.path.join(directory, "pfx"))
        return None

    @staticmethod
    def enclosing(directory):
        """The prefix a folder lies inside (a game installed into drive_c), or None."""
        d = directory
        while d and d != "/":
            if os.path.basename(d).lower() == "drive_c":
                return WinePrefix.at(os.path.dirname(d))
            d = os.path.dirname(d)
        return None

    @property
    def drive_c(self):
        return os.path.join(self.root, "drive_c")

    @property
    def user_dir(self):
        """Proton's user is steamuser; plain Wine uses the Linux user name."""
        users = ci_join(self.drive_c, "users")
        for name in ("steamuser", os.environ.get("USER", "")):
            p = ci_join(users, name) if name else None
            if p and os.path.isdir(p):
                return p
        try:
            for e in sorted(os.listdir(users)):
                if e.lower() != "public" and os.path.isdir(os.path.join(users, e)):
                    return os.path.join(users, e)
        except OSError:
            pass
        return ci_join(users, "steamuser")

    @property
    def documents(self):
        return ci_join(self.user_dir, "Documents")

    @property
    def local_appdata(self):
        return ci_join(self.user_dir, "AppData/Local")

    def to_unix(self, windows_path):
        """C:\\... and the other drive letters through dosdevices (Z: is / in every prefix)."""
        if not windows_path or len(windows_path) < 2 or windows_path[1] != ":":
            return None
        drive = windows_path[0].lower()
        root = self.drive_c if drive == "c" else os.path.realpath(os.path.join(self.root, "dosdevices", drive + ":"))
        return ci_join(root, windows_path[2:])

    def registry_string(self, hive, key, name):
        """A string value from system.reg / user.reg.  Wine writes '[Software\\\\Wow6432Node\\\\AGEIA Technologies] 1797352350' headers and
        "name"="value" lines with \\\\ escapes.  32-bit programs in a 64-bit prefix see HKLM\\Software as Software\\Wow6432Node."""
        want = ("[" + key.replace("\\", "\\\\") + "]").lower()
        in_key = False
        try:
            with open(os.path.join(self.root, hive), encoding="utf-8", errors="replace") as f:
                for line in f:
                    if line.startswith("["):
                        close = line.find("]")
                        in_key = close > 0 and line[:close + 1].lower() == want
                        continue
                    if not in_key or not line.startswith('"'):
                        continue
                    m = re.match(r'"((?:[^"\\]|\\.)*)"="((?:[^"\\]|\\.)*)"', line)
                    if m and _unescape(m.group(1)).lower() == name.lower():
                        return _unescape(m.group(2))
        except OSError:
            pass
        return None


def _unescape(s):
    return re.sub(r"\\(.)", r"\1", s)


class OtherInstall:
    def __init__(self, directory, prefix, store):
        self.dir, self.prefix, self.store = directory, prefix, store


def _read_json(path):
    try:
        with open(path, encoding="utf-8") as f:
            return json.load(f)
    except (OSError, ValueError):
        return None


def _heroic(out, heroic, installed, store):
    """installed.json lists each game's install_path; Heroic's GamesConfig/<appName>.json says which winePrefix it runs in."""
    data = _read_json(installed)
    if data is None:
        return
    entries = data.get("installed", []) if isinstance(data, dict) and isinstance(data.get("installed"), list) else \
        list(data.values()) if isinstance(data, dict) else data if isinstance(data, list) else []
    for e in entries:
        if not isinstance(e, dict):
            continue
        app = e.get("appName") or e.get("app_name")
        directory = e.get("install_path")
        if not directory or not os.path.isdir(directory):
            continue
        prefix = None
        if heroic and app:
            cfg = _read_json(os.path.join(heroic, "GamesConfig", app + ".json"))
            if isinstance(cfg, dict):
                inner = cfg.get(app) if isinstance(cfg.get(app), dict) else cfg
                prefix = inner.get("winePrefix")
        out.append(OtherInstall(directory, prefix, store))


def _lutris_game_section(text):
    """The "game:" block of a Lutris game file (exe, prefix, working_dir): read by indentation, as the panel does not depend on PyYAML."""
    out, inside = {}, False
    for line in text.splitlines():
        if not line.strip() or line.lstrip().startswith("#"):
            continue
        if not line[0].isspace():
            inside = line.rstrip().rstrip(":") == "game"
            continue
        if inside:
            m = re.match(r"^\s+(exe|prefix|working_dir):\s*['\"]?([^'\"\r\n]*?)['\"]?\s*$", line)
            if m and m.group(2):
                out[m.group(1)] = m.group(2)
    return out


def _lutris_entry(out, yml, directory_hint=None):
    try:
        with open(yml, encoding="utf-8", errors="replace") as f:
            game = _lutris_game_section(f.read())
    except OSError:
        return
    prefix = game.get("prefix") or directory_hint
    path = game.get("exe")
    if not path:
        return
    if not os.path.isabs(path) and prefix:
        path = os.path.join(prefix, path)
    d = os.path.dirname(path)
    if os.path.isdir(d):
        out.append(OtherInstall(d, prefix, None))
    wd = game.get("working_dir")
    if wd and os.path.isdir(wd) and os.path.abspath(wd) != os.path.abspath(d):
        out.append(OtherInstall(wd, prefix, None))


def _lutris(out, h):
    """Lutris keeps its games in pga.db (runner, install state, the name of each game's .yml); only installed Wine games can hold a Windows
    PhysX.  Without the database, every .yml with a game: exe is read as before."""
    import sqlite3
    dirs = [os.path.join(h, ".local", "share", "lutris"), os.path.join(h, ".config", "lutris"),
            os.path.join(h, ".var", "app", "net.lutris.Lutris", "data", "lutris"), os.path.join(h, ".var", "app", "net.lutris.Lutris", "config", "lutris")]
    rows = None
    for d in dirs:
        db = os.path.join(d, "pga.db")
        if os.path.isfile(db):
            try:
                con = sqlite3.connect("file:%s?mode=ro" % db, uri=True)
                try:
                    rows = (rows or []) + list(con.execute("SELECT configpath, directory FROM games WHERE runner = 'wine' AND installed = 1"))
                finally:
                    con.close()
            except sqlite3.Error:
                pass
    if rows is not None:
        for configpath, directory in rows:
            for d in dirs:
                yml = os.path.join(d, "games", (configpath or "") + ".yml")
                if configpath and os.path.isfile(yml):
                    _lutris_entry(out, yml, directory or None)
                    break
        return
    for d in dirs:
        for yml in glob.glob(os.path.join(d, "games", "*.yml")):
            _lutris_entry(out, yml)


def _epic_app(out, h):
    """Epic's own Linux app writes installations.jsonl: one JSON line per change, the newest last.  Each game gets a Proton prefix in
    compat/compatdata/<artifactId>/pfx."""
    from .installer import EPIC_STORE
    for root in (os.path.join(h, ".local", "share", "com.epicgames.eglv2"),
                 os.path.join(h, ".var", "app", "com.epicgames.eglv2", "data", "com.epicgames.eglv2")):
        latest = {}
        try:
            with open(os.path.join(root, "installations.jsonl"), encoding="utf-8", errors="replace") as f:
                for line in f:
                    try:
                        e = json.loads(line)
                    except ValueError:
                        continue
                    if isinstance(e, dict) and e.get("installationId") and e.get("dir"):
                        latest[e["installationId"]] = e
        except OSError:
            continue
        for e in latest.values():
            if not e.get("complete", True) or not os.path.isdir(e["dir"]):
                continue
            prefix = None
            for name in (e.get("artifactId"), e.get("installationId")):
                p = os.path.join(root, "compat", "compatdata", name) if name else None
                if p and WinePrefix.at(p):
                    prefix = p
                    break
            out.append(OtherInstall(e["dir"], prefix, EPIC_STORE))


def other_installs():
    """Folders that Heroic (GOG, Epic), Epic's own app and Lutris installed games into, with the Wine prefix each runs in."""
    from .installer import GOG_STORE, EPIC_STORE
    out, h = [], home()
    for heroic in (os.path.join(h, ".config", "heroic"), os.path.join(h, ".var", "app", "com.heroicgameslauncher.hgl", "config", "heroic")):
        if os.path.isdir(heroic):
            _heroic(out, heroic, os.path.join(heroic, "gog_store", "installed.json"), GOG_STORE)
            _heroic(out, heroic, os.path.join(heroic, "legendaryConfig", "legendary", "installed.json"), EPIC_STORE)
    _heroic(out, None, os.path.join(h, ".config", "legendary", "installed.json"), EPIC_STORE)
    _epic_app(out, h)
    _lutris(out, h)
    seen, unique = set(), []
    for o in out:
        key = os.path.realpath(o.dir)
        if key not in seen:
            seen.add(key)
            unique.append(o)
    return unique


def prefix_hint(directory, others=None):
    """For a folder the user picked: the prefix (and store) a launcher records for it, when the folder is that install, inside it or above it."""
    want = os.path.realpath(directory)
    for o in other_installs() if others is None else others:
        if not o.prefix:
            continue
        have = os.path.realpath(o.dir)
        if want == have or want.startswith(have + os.sep) or have.startswith(want + os.sep):
            return o
    return None
