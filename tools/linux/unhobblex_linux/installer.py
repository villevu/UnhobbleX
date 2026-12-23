"""Finds the supported games and installs / updates / removes the UnhobbleX loader in them, on Linux.

A port of the Windows panel's Installer (tools/UnhobbleX/Games.cs): the same game table, the same PhysX build checks, the same backups
(PhysXLoader.dll.orig, the marker for a loader UnhobbleX added) and the same files, so a game set up by either panel can be updated or removed
by the other.  What differs is where things are: Steam libraries and Proton prefixes instead of the registry, msiextract instead of msiexec,
and settings files inside the game's prefix instead of the Windows user's Documents."""
import hashlib
import os
import re
import shutil
import subprocess
import tempfile
import time
import urllib.request
import uuid
import zlib

from . import mafia2profile, shortcuts, steam
from .extras import Bl2Bridge, MirrorsEdge
from .paths import APP_FILES, ci_join, data_in, loader_path
from .prefix import WinePrefix, other_installs, prefix_hint

STEAM_STORE, GOG_STORE, EPIC_STORE, EA_STORE = "Steam", "GOG", "Epic", "EA app"
MISSING, ORIGINAL, CURRENT, OUTDATED = "missing", "original", "current", "outdated"


class GameDef:
    def __init__(self, name, steam_dir, tail, exe, app_id=0, local_core=False, system_loader=False, runtime="2.8.3", cloth=False,
                 bundled=None, effects="", effects_partial=None, hint=None, download=None, aside=(), dxvk=None, below=False, steam_tail=None):
        self.name, self.steam_dir, self.tail, self.exe, self.app_id = name, steam_dir, tail, exe, app_id
        self.local_core = local_core            # the game ships its own PhysXCore.dll next to the loader (else: the runtime installed in its prefix)
        self.system_loader = system_loader      # the original install may have no local loader DLL
        self.runtime, self.cloth, self.bundled = runtime, cloth, bundled    # bundled: the PhysX installer that came with the game, relative to its folder
        self.effects, self.effects_partial, self.hint = effects, effects_partial, hint
        self.download = download                # the Bundle to fetch from NVIDIA and pin, for a game whose own installer holds the wrong PhysX build
        self.aside = aside                      # files of the game that setup renames to <name>.orig, so the pinned PhysX is used
        self.dxvk = dxvk                        # (option, value) the game needs in dxvk.conf next to its exe
        self.below = below                      # the loader's folder is one below the one with the exe and the other PhysX DLLs
        self.steam_tail = steam_tail            # the Steam copy's tail when its layout differs from the other stores'

    def tails(self):
        return [t for t in (self.tail, self.steam_tail) if t is not None]

    def exe_dir(self, directory):
        return os.path.dirname(directory.rstrip("/")) if self.below else directory


class Bundle:
    def __init__(self, size, core, core_size, core_crc, support, msi_at=0, msi_len=0, url=None, sha256=None, core_sha256=None):
        self.size, self.core, self.core_size, self.core_crc, self.support, self.msi_at, self.msi_len = size, core, core_size, core_crc, support, msi_at, msi_len
        self.url, self.sha256, self.core_sha256 = url, sha256, core_sha256      # only for one that is downloaded


# PhysX System Software 9.09.1112.  Crazy Machines 2 asks for SDK 2.7.5; its puzzles break on later 2.7.5 cores (the 9.13.1220 installer in its folder
# has one) and the 2.8.4.4 core beside its exe is another SDK line.  Details: villevu/UnhobbleX issue #4.
PHYSX_909_1112 = Bundle(35989856, "2.7.5.22", 4789528, 0x1AB00C3B, "the build its puzzles were made for", msi_at=6152915, msi_len=28945408,
                        url="https://us.download.nvidia.com/Windows/9.09.1112/PhysX_9.09.1112_SystemSoftware.exe",
                        sha256="04ff724f80576c7bd070a4f9f0bce29021e132584469aab410012dd62ecfa199",
                        core_sha256="bf85b66d3a8ca3b202d104e807278679b7c5b3ec88dbe3046a9c1c2bcaab0ee1")


DEFS = [
    GameDef("Borderlands 2", "Borderlands 2", "Binaries/Win32", "Borderlands2.exe", 49520, local_core=True,
            effects="liquids, goo and debris", hint="Video settings → PhysX Effects: Medium or High"),
    # The Windows build (under Proton; Steam installs Aspyr's native Linux build unless a Proton version is forced): its own 2.8.4.6 core, BL2's code
    # built again (loader/par_bl2.c).
    GameDef("Borderlands: The Pre-Sequel", "BorderlandsPreSequel", "Binaries/Win32", "BorderlandsPreSequel.exe", 261640, local_core=True,
            effects="liquids and debris", hint="Video settings → PhysX Effects: Medium or High"),
    GameDef("Metro 2033", "Metro 2033", "", "metro2033.exe", 43110, system_loader=True, bundled="install/PhysX_10.02.22_9.10.0222_SystemSoftware.exe",
            effects="debris and particles", hint="Options → Advanced PhysX: on"),
    GameDef("Metro: Last Light", "Metro Last Light", "", "MetroLL.exe", 43160, local_core=True, cloth=True,
            effects="debris, particles and cloth", hint="Options → Advanced PhysX: on"),
    GameDef("Mafia II", "Mafia II", "pc", "mafia2.exe", 50130, cloth=True, bundled="../3rd/PhysX_9.10.0513_SystemSoftware.msi",
            effects="debris, particles and cloth", effects_partial="debris and particles", hint="Options → Display → APEX PhysX: Medium or High"),
    GameDef("Mafia II Public Demo", "Mafia II - Public Demo", "pc", "mafia2.exe", 50280, cloth=True, bundled="../3rd/PhysX_9.10.0513_SystemSoftware.msi",
            effects="debris, particles and cloth", effects_partial="debris and particles", hint="Options → Display → APEX PhysX: Medium or High"),
    GameDef("Batman: Arkham Asylum GOTY", "Batman Arkham Asylum GOTY", "Binaries", "ShippingPC-BmGame.exe", 35140, system_loader=True, runtime="2.8.1",
            cloth=True, bundled="../redist/PhysX_9.08.14_9.09.0814_SystemSoftware.exe",
            effects="debris, particles and cloth", effects_partial="debris and particles", hint="Options → Graphics → PhysX: Normal or High"),
    GameDef("Batman: Arkham City GOTY", "Batman Arkham City GOTY", "Binaries/Win32", "BatmanAC.exe", 200260, local_core=True,
            effects="debris, paper and smoke particles", hint="Launcher → Graphics → Hardware Accelerated PhysX: Normal or High"),
    GameDef("The Bureau: XCOM Declassified", "The Bureau", "Binaries/Win32", "TheBureau.exe", 65930, local_core=True,
            effects="particle and liquid effects", hint="Advanced graphics options → PhysX Particles: on"),
    GameDef("Alice: Madness Returns", "Alice Madness Returns", "Game/Alice2/Binaries/Win32/PhysXLocal", "AliceMadnessReturns.exe", 19680, local_core=True,
            below=True, effects="ink and shards", steam_tail="Binaries/Win32/PhysXLocal"),
    # Both copies load the PhysXLoader.dll in PhysXLocal/, which takes PhysXCore.dll from the folder above: the EA app installs under Game/Alice2/,
    # Steam straight into Binaries/Win32/ (same core, 3,567,104 bytes; checked on both).
    GameDef("Mirror's Edge (experimental)", "mirrors edge", "Binaries", "MirrorsEdge.exe", 17410, system_loader=True, runtime="2.8.0",
            effects="glass, debris and particle collision", hint="Options → PhysX: on"),
    # Sold on Steam (no longer) and on disc, Lutris or GOG-style set-ups run it from its own folder: its PhysXLoader.dll is the 2.8.1.4 SDK's, the core
    # comes from the PhysX System Software (2.8.1.57 from 9.19.0218, 2.8.1.58 from 9.23.1019; loader/par.c, par_281_*.c, par_273*.c, par_zones.c).
    GameDef("Darkest of Days", "Darkest of Days", "", "darkestofdays.exe", 37700, runtime="2.8.1",
            effects="APEX smoke, dust and debris", hint="Options → Video → APEX Effects: Medium or High"),
    GameDef("Cryostasis Tech Demo", "", "", "cryostasis.exe", 0, system_loader=True, runtime="2.7.3", bundled="PhysX/PhysX_8.11.18_SystemSoftware.exe",
            effects="water and debris"),
    # The full game (tested: the 505 Games / 1C retail disc, cryostasis.exe 3,051,520 bytes, CRC 6052A64F) has the demo's exe name and the same 2.7.3
    # fluids; it ships no PhysXLoader.dll and no PhysX installer in its folder, so it takes the runtime installed in its prefix. Only the demo has
    # TechDemoLauncher.exe, which tells the two apart (_is_game_dir).
    GameDef("Cryostasis", "", "", "cryostasis.exe", 0, system_loader=True, runtime="2.7.3",
            effects="water, icicles and sparks", hint="Options → Video → PhysX effects: on"),
    # dxvk.conf: its fluid labs read back write-only buffers, which is very slow under DXVK without this option.
    GameDef("Crazy Machines 2", "Crazy Machines 2", "", "cm2.exe", 18400, runtime="2.7.5", download=PHYSX_909_1112,
            aside=("PhysXCore.dll", "PhysXCooking.dll"), dxvk=("d3d9.cachedWriteOnlyBuffers", "True"), effects="liquids"),
]

CORE_BL2, CORE_283_NEW, CORE_283_OLD, CORE_BL2_CRC = 4318208, 4788776, 3032416, 0x986310DD
# 2.8.3.46 of PhysX 9.19.0218 (GOG Metro 2033): the same code as CORE_283_NEW, signed again, so the file is bigger
CORE_283_GOG, CORE_283_GOG_CRC = 4793792, 0xE75ADD6C
CORE_LAST_LIGHT, CORE_LAST_LIGHT_CRC = 3421504, 0x31808860
CORE_ARKHAM_CITY, CORE_ARKHAM_CITY_CRC = 3569000, 0x0048B81F
CITY_EXE_STEAM, CITY_EXE_STEAM_CRC = 21135688, 0xA559ADA8   # the BatmanAC.exe the loader's UnhobbleX+ cloth budget accepts (par_cloth.c)
CORE_BUREAU, CORE_BUREAU_CRC = 4029440, 0xDD52B838
CORE_TPS, CORE_TPS_CRC = 4029440, 0x721E6935                # the Pre-Sequel's 2.8.4.6: The Bureau's file size, another build
CORE_ALICE, CORE_ALICE_CRC = 3567104, 0xC5BC4653
CORE_ARKHAM, CORE_ARKHAM_CRC = 4113760, 0xE7E0E2FA
CORE_ARKHAM58, CORE_ARKHAM58_CRC = 5827112, 0xC20196E2
CORE_281_57, CORE_281_57_CRC = 5833784, 0xDB4C211D        # 2.8.1.57 of PhysX 9.19.0218: 2.8.1.58's code, other pointers into .rdata
CORE_ARKHAM33, CORE_ARKHAM33_CRC = 4543768, 0xAB09441A
CORE_283_METRO, CORE_283_METRO_CRC = 3650912, 0x2A41ECCE
CORE_MIRRORS, CORE_MIRRORS_CRC = 3933536, 0x0BCF242A
CORE_MIRRORS_BUNDLED, CORE_MIRRORS_BUNDLED_CRC = 2976848, 0xBC1603A1
CORE_CRYO, CORE_CRYO_CRC = 3724640, 0xB46092B4
CORE_CRYO28, CORE_CRYO28_CRC = 4146456, 0x528B2226
CORE_CRYO57, CORE_CRYO57_CRC = 5315112, 0x5C746EF9
ADDED_LOADER_MARKER = "PhysXLoader.dll.fixphysx-added"
PINNED_DIR = "UnhobbleX_PhysX"      # loader/physx_loader.c takes <game>\UnhobbleX_PhysX\v<version>\PhysXCore.dll before the installed runtime
SCENE_RUN_MARKER = "unhobblex_scene_run.txt"
LOADER_MARKER = b"physx_loader attach"   # log text every build of our loader contains


BUNDLES = [
    Bundle(26978304, "2.8.3.37", 3032416, 0xB25965F1, "particles and cloth"),                                                   # Mafia II: PhysX 9.10.0513
    Bundle(35996952, "2.7.3.28", CORE_CRYO28, CORE_CRYO28_CRC, "particle collision, neighbour search and SPH passes threaded, exact helper speed-ups",
           msi_at=1543052, msi_len=34058760),                                                                                 # Cryostasis demo: PhysX 8.11.18
    Bundle(34304352, "2.8.3.31", CORE_283_METRO, CORE_283_METRO_CRC, "particle collision threaded", msi_at=6152915, msi_len=27258376),   # Metro 2033: 9.10.0222
    Bundle(41212184, "2.8.1.33", CORE_ARKHAM33, CORE_ARKHAM33_CRC, "particle collision and cloth threaded, UnhobbleX+ cloth preview",
           msi_at=6153046, msi_len=34131976),                                                                                 # Arkham Asylum: 9.09.0814
]


class NoBackup(Exception):
    pass


class GameInfo:
    def __init__(self, d, directory=None):
        self.d, self.dir = d, directory
        self.steam, self.store, self.library, self.prefix = False, None, None, None
        self.state, self.has_backup, self.added, self.running = MISSING, False, False, False
        self.core_ok, self.runtime_missing, self.core_text = False, False, ""
        self.setup_incomplete, self.partial = False, False
        self.effects = -1                       # -1 not checked (no prefix or settings file yet), 0 off, 1 on
        self.working, self.last_run_no_work = None, False
        self.start_enabled, self.start_threads = True, default_threads(d)
        self.copies, self.tag = 1, None         # how many copies of this game were found (Steam and GOG, two Steam libraries, ...); which one this is

    @property
    def loader(self):
        return os.path.join(self.dir, "PhysXLoader.dll")


# ---------------------------------------------------------------- helpers
def _read(path):
    with open(path, "rb") as f:
        return f.read()


def crc32(path):
    c = 0
    with open(path, "rb") as f:
        while True:
            b = f.read(1 << 20)
            if not b:
                return c
            c = zlib.crc32(b, c)


def is_ours(data):
    return LOADER_MARKER in data


_loader = None
_loader_tried = False


def our_loader():
    global _loader, _loader_tried
    if not _loader_tried:
        _loader_tried = True
        p = loader_path()
        try:
            if p:
                b = _read(p)
                if is_ours(b):
                    _loader = b
        except OSError:
            pass
    return _loader


def default_threads(d):
    """12 threads for Metro and Cryostasis on any CPU that has them (measured best there); Darkest of Days one per physical core up to 8, then 1.5
    per core (Cores.cs DarkestOfDaysThreads, measured on a 16-core Ryzen); else the CPU default."""
    if d.exe.lower() in ("cryostasis.exe", "metroll.exe", "metro2033.exe"):
        return max(2, min(12, steam.logical_processors()))
    if d.exe.lower() == "darkestofdays.exe":
        logical = steam.logical_processors()
        cores = steam.physical_cores() or max(1, logical // 2)
        return max(2, min(logical, cores if cores <= 8 else cores * 3 // 2))
    return steam.default_thread_count()


def _running(d):
    return steam.running(d.exe)


def ensure_closed(d):
    if _running(d):
        raise RuntimeError(d.name + " is running. Close the game first.")


# ---------------------------------------------------------------- where the games are
def _root_of(d, directory):
    root = directory.rstrip("/")
    tail = d.tail
    if d.steam_tail and root.lower().endswith("/" + d.steam_tail.lower()) and not root.lower().endswith("/" + d.tail.lower()):
        tail = d.steam_tail
    if tail:
        for _ in tail.split("/"):
            root = os.path.dirname(root)
    return root or directory


def store_of(d, directory, libs, hint=None):
    """Steam only when the folder is in a Steam library with the game's app manifest (Steam can then launch and verify it); GOG installs leave
    goggame-<id>.info in the game's root, Epic installs a .egstore folder."""
    try:
        lib = steam.library_of(directory, libs)
        if lib and steam.has_manifest(lib, d.app_id):
            return STEAM_STORE
        root = _root_of(d, directory)
        if any(n.startswith("goggame-") and n.endswith(".info") for n in os.listdir(root)):
            return GOG_STORE
        if os.path.isdir(os.path.join(root, ".egstore")):
            return EPIC_STORE
    except OSError:
        pass
    return hint


def _located(d, directory, libs, prefix_hint=None, store_hint=None):
    g = GameInfo(d, directory)
    g.store = store_of(d, directory, libs, store_hint)
    g.steam = g.store == STEAM_STORE
    g.library = steam.library_of(directory, libs)
    g.prefix = WinePrefix.at(steam.prefix_of(d.app_id, g.library, libs)) if g.steam else None
    if g.prefix is None:
        g.prefix = WinePrefix.at(prefix_hint) or WinePrefix.enclosing(directory)
    return g


def _settings_file():
    return data_in("folders.txt")


def custom_folders():
    try:
        with open(_settings_file(), encoding="utf-8") as f:
            out = []
            for s in f:
                s = s.strip()
                if s and s not in out:
                    out.append(s)
            return out
    except OSError:
        return []


def remember_folder(directory):
    folders = custom_folders()
    if directory not in folders:
        folders.append(directory)
    os.makedirs(os.path.dirname(_settings_file()), exist_ok=True)
    with open(_settings_file(), "w", encoding="utf-8") as f:
        f.write("\n".join(folders) + "\n")


def _is_game_dir(d, directory):
    try:
        exe = ci_join(d.exe_dir(directory), d.exe)
        if not os.path.isfile(exe) or (not d.system_loader and not os.path.isfile(os.path.join(directory, "PhysXLoader.dll"))):
            return False
        if d.exe == "cryostasis.exe":                       # the tech demo and the full game: only the demo has its launcher
            return os.path.isfile(ci_join(d.exe_dir(directory), "TechDemoLauncher.exe")) == (d.name == "Cryostasis Tech Demo")
        if d.app_id not in (50130, 50280):
            return True
        demo = os.path.getsize(exe) == 24942232 and crc32(exe) == 0x9CFF890B
        if d.app_id == 50280:
            return demo
        exe_dir = os.path.dirname(os.path.abspath(exe))
        root = os.path.basename(os.path.dirname(exe_dir))
        return not demo and not (os.path.basename(exe_dir).lower() == "pc" and root.lower() == "mafia ii - public demo")
    except OSError:
        return False


def _candidates(d, folder):
    out = [folder] + [ci_join(folder, t) for t in d.tails() if t]
    return out + [ci_join(folder, os.path.basename(d.tail))] if d.below else out      # also the exe's own folder


def identify(folder):
    """A folder the user picked: the game folder itself, or the folder above its exe sub-folder.  A folder that Heroic, Lutris or Epic's app
    installed brings the prefix that launcher runs it in."""
    folder = folder.rstrip("/")
    libs, others = steam.libraries(), other_installs()
    for d in DEFS:
        for c in _candidates(d, folder):
            if _is_game_dir(d, c):
                o = prefix_hint(c, others)
                return inspect(_located(d, c, libs, o.prefix if o else None, o.store if o else None))
    return None


# Where store apps that run inside a Wine prefix (the EA app, Ubisoft Connect, GOG Galaxy or Epic's launcher, set up through Lutris or Heroic)
# put their games: <drive_c>/<one of these>/<the game's folder name>.  Only these exact folders are looked at, nothing is searched.
_IN_PREFIX = [("Program Files/EA Games", EA_STORE), ("Program Files (x86)/EA Games", EA_STORE), ("Program Files/Origin Games", EA_STORE),
              ("Program Files (x86)/Origin Games", EA_STORE), ("Program Files (x86)/GOG Galaxy/Games", GOG_STORE), ("GOG Games", GOG_STORE),
              ("Program Files/Epic Games", EPIC_STORE), ("Program Files (x86)/Ubisoft/Ubisoft Game Launcher/games", None),
              ("Program Files (x86)/Steam/steamapps/common", None)]


def _in_prefixes(d, prefixes):
    """Copies of the game inside the drive_c of prefixes that Heroic, Lutris or Epic's app use: (folder, prefix, store)."""
    names = [n for n in (d.steam_dir, d.name.split(" (")[0].replace(":", "")) if n]
    for root in prefixes:
        for sub, store in _IN_PREFIX:
            base = ci_join(root, "drive_c", sub)
            if not os.path.isdir(base):
                continue
            for n in names:
                for c in _candidates(d, ci_join(base, n)):
                    if _is_game_dir(d, c):
                        yield c, root, store


_STORE_ORDER = {STEAM_STORE: 0, GOG_STORE: 1, EPIC_STORE: 2, EA_STORE: 3}


def find_games():
    """Every copy of every supported game that was found (a game bought on Steam and on GOG is listed twice), in the order of DEFS; a game
    with no copy gets one entry with dir None."""
    out, libs, custom, other = [], steam.libraries(), custom_folders(), other_installs()
    prefixes = []
    for o in other:
        p = WinePrefix.at(o.prefix) if o.prefix else None
        if p and p.root not in prefixes:
            prefixes.append(p.root)
    for d in DEFS:
        found, seen = [], set()

        def add(c, prefix=None, store=None):
            key = os.path.realpath(c)
            if key not in seen:
                seen.add(key)
                found.append(_located(d, c, libs, prefix, store))
        if d.app_id:
            for lib in libs:
                for t in d.tails():
                    c = ci_join(lib, "steamapps/common", d.steam_dir, t).rstrip("/")
                    if _is_game_dir(d, c):
                        add(c)
        for folder in custom:
            for c in _candidates(d, folder):
                if _is_game_dir(d, c):
                    o = prefix_hint(c, other)
                    add(c, o.prefix if o else None, o.store if o else None)
        for o in other:
            for c in _candidates(d, o.dir):
                if _is_game_dir(d, c):
                    add(c, o.prefix, o.store)
        for c, pfx, store in _in_prefixes(d, prefixes):
            add(c, pfx, store)
        found.sort(key=lambda g: (_STORE_ORDER.get(g.store, 4), g.dir.lower()))
        stores = [g.store for g in found]
        for g in found:
            g.copies = len(found)
            g.tag = g.store or "other launcher"
            if stores.count(g.store) > 1:                   # two copies from the same store: tell them apart by their folder
                g.tag += " (%s)" % g.dir.rstrip("/")
            out.append(inspect(g))
        if not found:
            out.append(GameInfo(d))
    return out


def title(g):
    """The game's name, with where it came from when there is more than one copy."""
    if g.copies < 2:
        return g.d.name
    return "%s · %s" % (g.d.name, g.tag)


def _runtime_core(g, version):
    """The PhysX runtime installed in the game's prefix (NVIDIA's PhysX System Software, which Steam installs with the game): the registry
    gives its folder, v<version>\\PhysXCore.dll is the core."""
    p = g.prefix
    if p is None:
        return None
    for key in (r"Software\Wow6432Node\NVIDIA Corporation\PhysX\Runtimes", r"Software\Wow6432Node\AGEIA Technologies",
                r"Software\NVIDIA Corporation\PhysX\Runtimes", r"Software\AGEIA Technologies"):
        v = p.registry_string("system.reg", key, "PhysXCore Path")
        folder = p.to_unix(v) if v else None
        if folder:
            core = ci_join(folder, "v" + version, "PhysXCore.dll")
            if os.path.isfile(core):
                return core
    return None


# ---------------------------------------------------------------- state of one game
def inspect(g):
    if g.dir is None:
        g.state, g.setup_incomplete = MISSING, False
        return g
    try:
        ours = our_loader()
        if not os.path.isfile(g.loader):
            g.state = ORIGINAL
        else:
            cur = _read(g.loader)
            g.state = ORIGINAL if not is_ours(cur) else OUTDATED if ours is not None and cur != ours else CURRENT
    except OSError:
        g.state = ORIGINAL
    g.setup_incomplete = g.state != ORIGINAL and g.d.app_id == 17410 and not MirrorsEdge.setup_complete(g.dir)
    if g.setup_incomplete:
        g.state = OUTDATED
    if g.state == CURRENT and g.d.app_id == 49520 and Bl2Bridge.installed(g.dir):
        g.state = OUTDATED                      # the old SDK add-on is still there: Update removes it
    if g.state == CURRENT and ((not _pinned_current(g)) if _wants_pin(g) else os.path.isdir(os.path.join(g.dir, PINNED_DIR))):
        g.state = OUTDATED                      # a pin is missing, old, or no longer wanted
    if g.state == CURRENT and (_to_set_aside(g) or _dxvk_missing(g)):
        g.state = OUTDATED                      # Steam put the game's files back (Verify integrity), or dxvk.conf lost the option
    g.added = _added_loader(g)                  # our loader was added next to the game (Mirror's Edge): nothing of the game's was replaced
    g.has_backup = _backup(g) is not None or g.added
    g.running = _running(g.d)
    _check_core(g)
    g.partial = g.core_ok and ("single-threaded" in g.core_text or "partly supported" in g.core_text)
    g.effects = physx_effects(g)
    _read_working(g)
    _read_startup(g)
    return g


def _read_working(g):
    """unhobblex_working.txt (loader/par_ctl.c): "<pid> <date> <time> game <id>", written at the first step that ran on several threads."""
    g.working, g.last_run_no_work = None, False
    wpid = None
    w = os.path.join(g.dir, "unhobblex_working.txt")
    log = os.path.join(g.dir, "physx_loader.log")
    try:
        if os.path.isfile(w):
            with open(w, encoding="latin-1") as f:
                parts = f.read().strip().split(" ")
            wpid = parts[0]
            g.working = parts[1] if len(parts) > 1 else time.strftime("%Y-%m-%d", time.localtime(os.path.getmtime(w)))
        if g.running or not os.path.isfile(log) or g.state == ORIGINAL:
            return
        with open(log, encoding="latin-1") as f:
            text = f.read(65536)
        m = re.search(r"physx_loader attach, pid (\d+)", text)
        newer = not os.path.isfile(w) or os.path.getmtime(log) > os.path.getmtime(w)
        logged_work = re.search(r"collision stage calls parallel [1-9]\d*", text) is not None
        g.last_run_no_work = (newer and not logged_work and m is not None and m.group(1) != wpid and "hook installed" in text
                              and "reports work in unhobblex_working.txt" in text)
    except OSError:
        pass


# ---------------------------------------------------------------- what the loader starts with (physx_par.txt)
# "<threads> [log 0/1] ..." switches the threaded physics on at start; "0" starts the game on the original PhysX.  F5/F6 in the game switch
# modes while it runs; this file is only where it starts.  The loader reads the first numbers; anything after the first is kept as it was.
def _par(g):
    return os.path.join(g.dir, "physx_par.txt")


def _par_words(g):
    try:
        with open(_par(g), encoding="latin-1") as f:
            return f.read().split()
    except OSError:
        return None


def _read_startup(g):
    g.start_enabled, g.start_threads = True, default_threads(g.d)
    words = _par_words(g)
    if words:
        try:
            v = int(words[0])
            if v <= 0:
                g.start_enabled = False
            else:
                g.start_threads = max(2, min(steam.MAX_THREADS, v))
        except ValueError:
            pass


def save_startup(g, enabled, threads):
    if g.dir is None or g.state in (ORIGINAL, MISSING):
        raise RuntimeError("Set the game up first.")
    threads = max(2, min(steam.MAX_THREADS, int(threads)))
    words = _par_words(g) or []
    rest = " " + " ".join(words[1:]) if len(words) > 1 else " 0"
    text = str(threads) + rest if enabled else "0"
    old = None
    try:
        with open(_par(g), encoding="latin-1") as f:
            old = f.read()
    except OSError:
        pass
    if old != text:
        with open(_par(g), "w", encoding="latin-1") as f:
            f.write(text)
    g.start_enabled, g.start_threads = enabled, threads


# ---------------------------------------------------------------- the game's own PhysX effects setting
# Borderlands 2, both Arkhams and Alice (UE3 ini, PhysXLevel 0 = off), Mirror's Edge (TdEngine.ini PhysXEnhanced=True/False), both Metros (user.cfg,
# ph_advanced_physX), Mafia II (APEX PhysX in its binary profile.dat) and Darkest of Days (base/interface/user.cfg in the game folder, UseApex 0 / 1 / 2 =
# APEX Effects off / Medium / High).  All but the last inside the game's prefix; the games write them on exit, so they are changed only while the
# game is closed, and the first change keeps a copy as <file>.unhobblex.bak.
def _mafia2(d):
    return d.app_id in (50130, 50280)


def reads_effects(d):
    return d.exe in ("Borderlands2.exe", "BorderlandsPreSequel.exe", "ShippingPC-BmGame.exe", "BatmanAC.exe", "metro2033.exe", "MetroLL.exe", "MirrorsEdge.exe",
                     "AliceMadnessReturns.exe", "darkestofdays.exe") or _mafia2(d)


def _cfg_key(d):
    return "UseApex" if d.exe == "darkestofdays.exe" else "ph_advanced_physX"


def _setting_files(g):
    out, d = [], g.d
    if d.exe == "darkestofdays.exe":
        f = ci_join(g.dir, "base/interface/user.cfg") if g.dir else None
        return [f] if f and os.path.isfile(f) else []
    if g.prefix is None:
        return out
    docs, local = g.prefix.documents, g.prefix.local_appdata
    try:
        if d.exe == "Borderlands2.exe":
            out.append(ci_join(docs, "My Games/Borderlands 2/WillowGame/Config/WillowEngine.ini"))
        elif d.exe == "BorderlandsPreSequel.exe":
            out.append(ci_join(docs, "My Games/Borderlands The Pre-Sequel/WillowGame/Config/WillowEngine.ini"))
        elif d.exe == "ShippingPC-BmGame.exe":
            out.append(ci_join(docs, "Square Enix/Batman Arkham Asylum GOTY/BmGame/Config/BmEngine.ini"))
        elif d.exe == "BatmanAC.exe":        # the launcher's choice (UserEngine.ini, UTF-16) is applied over BmEngine.ini at start: both must say on
            out += [ci_join(docs, "WB Games/Batman Arkham City GOTY/BmGame/Config", n) for n in ("UserEngine.ini", "BmEngine.ini")]
        elif d.exe == "AliceMadnessReturns.exe":
            out.append(ci_join(docs, "My Games/Alice Madness Returns/AliceGame/Config/AliceEngine.ini"))
        elif d.exe == "metro2033.exe":
            out.append(ci_join(local, "4A Games/Metro 2033/user.cfg"))
        elif d.exe == "MetroLL.exe":
            root = ci_join(local, "4A Games/Metro LL")
            if os.path.isdir(root):
                out += [ci_join(os.path.join(root, s), "user.cfg") for s in sorted(os.listdir(root)) if os.path.isdir(os.path.join(root, s))]
        elif d.exe == "MirrorsEdge.exe":
            out.append(ci_join(docs, "EA Games/Mirror's Edge/TdGame/Config/TdEngine.ini"))
        elif _mafia2(d):                     # one profile per account, newest first: the one the game used last
            saves = ci_join(local, "2K Games/Mafia II/Saves")
            for dirpath, _, files in os.walk(saves):
                out += [os.path.join(dirpath, f) for f in files if f.lower() == "profile.dat"]
            out.sort(key=os.path.getmtime, reverse=True)
    except OSError:
        pass
    return [f for f in out if os.path.isfile(f)]


def _mafia2_schema(directory):
    for root in (directory, os.path.dirname(directory)):
        p = ci_join(root, "edit/tables/gameparams.bin")
        if os.path.isfile(p):
            return p
    return None


def _ini_section(d):
    return "SystemSettings" if d.exe in ("Borderlands2.exe", "BorderlandsPreSequel.exe") else "Engine.Engine"


BOOL_PATTERN = "True|False"


def _read_text(path):
    """Text and how to write it back.  Files without a byte-order mark are Latin-1, which gives every byte back unchanged."""
    b = _read(path)
    if b[:3] == b"\xEF\xBB\xBF":
        return b[3:].decode("utf-8"), "utf-8-sig"
    if b[:2] == b"\xFF\xFE":
        return b[2:].decode("utf-16-le"), "utf-16"
    if b[:2] == b"\xFE\xFF":
        return b[2:].decode("utf-16-be"), "utf-16-be-bom"
    return b.decode("latin-1"), "latin-1"


def _write_text(path, text, enc):
    if enc == "utf-16":
        data = b"\xFF\xFE" + text.encode("utf-16-le")
    elif enc == "utf-16-be-bom":
        data = b"\xFE\xFF" + text.encode("utf-16-be")
    else:
        data = text.encode(enc)
    with open(path, "wb") as f:
        f.write(data)


def _ini_key(text, section, key, value=r"\d+"):
    h = re.search(r"(?im)^\[" + re.escape(section) + r"\][ \t]*\r?$", text)
    if not h:
        return None, -1
    start = h.end()
    nxt = re.search(r"(?m)^\[", text[start:])
    body = text[start:start + nxt.start()] if nxt else text[start:]
    return re.search(r"(?im)^" + re.escape(key) + r"[ \t]*=[ \t]*(" + value + ")", body), start


def _ini_value(text, section, key):
    m, _ = _ini_key(text, section, key)
    return int(m.group(1)) if m else -1


def _ini_bool(text, section, key):
    m, _ = _ini_key(text, section, key, BOOL_PATTERN)
    return -1 if not m else 1 if m.group(1).lower() == "true" else 0


def _ini_set(text, section, key, value, pattern=r"\d+"):
    m, start = _ini_key(text, section, key, pattern)
    if start < 0:
        return text
    if m:
        at = start + m.start(1)
        return text[:at] + value + text[at + len(m.group(1)):]
    nl = "\r\n" if "\r\n" in text else "\n"
    return text[:start] + nl + key + "=" + value + text[start:]


def _cfg_value(text, key):
    m = re.search(r"(?m)^" + re.escape(key) + r"[ \t]+(\d+)", text)
    return int(m.group(1)) if m else -1


def _cfg_set(text, key, value):
    m = re.search(r"(?m)^" + re.escape(key) + r"[ \t]+(\d+)", text)
    if m:
        return text if m.group(1) == value else text[:m.start(1)] + value + text[m.end(1):]
    nl = "\r\n" if "\r\n" in text else "\n"
    return text + (nl if text and not text.endswith("\n") else "") + key + " " + value + nl


def physx_effects(g):
    d, files = g.d, _setting_files(g)
    if _mafia2(d):
        schema = _mafia2_schema(g.dir)
        if schema is None or not files:
            return -1
        try:
            return 1 if mafia2profile.read(files[0], schema, "ApexPhysx") > 0 else 0
        except Exception:
            return -1
    result = -1
    for f in files:
        try:
            text, _ = _read_text(f)
            cfg = f.lower().endswith(".cfg")
            v = _cfg_value(text, _cfg_key(d)) if cfg else \
                _ini_bool(text, "SystemSettings", "PhysXEnhanced") if d.exe == "MirrorsEdge.exe" else _ini_value(text, _ini_section(d), "PhysXLevel")
            if v == 0 or (v < 0 and cfg):
                return 0
            if v > 0:
                result = 1
        except (OSError, ValueError):
            pass
    return result


def turn_on_physx_effects(g):
    d = g.d
    ensure_closed(d)
    if g.prefix is None and d.exe != "darkestofdays.exe":
        raise RuntimeError("%s has no Wine prefix yet. Start it once so it writes its settings, close it, then try again. In the game: %s." % (d.name, d.hint))
    if _mafia2(d):
        profiles, schema = _setting_files(g), _mafia2_schema(g.dir)
        if not profiles:
            return
        if schema is None:
            raise RuntimeError(d.name + ": edit/tables/gameparams.bin is missing, so its settings can't be changed here. In the game: " + d.hint + ".")
        if mafia2profile.read(profiles[0], schema, "ApexPhysx") > 0:
            return
        if not os.path.exists(profiles[0] + ".unhobblex.bak"):
            shutil.copyfile(profiles[0], profiles[0] + ".unhobblex.bak")
        mafia2profile.set_value(profiles[0], schema, "ApexPhysx", 2)
        return
    for f in _setting_files(g):
        text, enc = _read_text(f)
        cfg, me = f.lower().endswith(".cfg"), d.exe == "MirrorsEdge.exe"
        if cfg:
            key = _cfg_key(d)
            nxt = text if _cfg_value(text, key) > 0 else _cfg_set(text, key, "2" if d.exe == "darkestofdays.exe" else "1")
        elif me:
            nxt = text if _ini_bool(text, "SystemSettings", "PhysXEnhanced") > 0 else _ini_set(text, "SystemSettings", "PhysXEnhanced", "True", BOOL_PATTERN)
        else:
            nxt = text if _ini_value(text, _ini_section(d), "PhysXLevel") > 0 else _ini_set(text, _ini_section(d), "PhysXLevel", "2")
        if nxt == text:
            continue
        if not os.path.exists(f + ".unhobblex.bak"):
            shutil.copyfile(f, f + ".unhobblex.bak")
        _write_text(f, nxt, enc)


# ---------------------------------------------------------------- which PhysX build the game will load
def pe_version(path):
    """The file version in a Windows DLL's VS_FIXEDFILEINFO."""
    b = _read(path)
    i = b.find(b"\xBD\x04\xEF\xFE")
    while i >= 0:
        if i % 4 == 0 and i + 16 <= len(b):
            ms, ls = int.from_bytes(b[i + 8:i + 12], "little"), int.from_bytes(b[i + 12:i + 16], "little")
            return "%d.%d.%d.%d" % (ms >> 16, ms & 0xFFFF, ls >> 16, ls & 0xFFFF)
        i = b.find(b"\xBD\x04\xEF\xFE", i + 1)
    return None


def _found(core):
    try:
        return " Found: PhysXCore %s, %s bytes." % (pe_version(core) or "(no version)", format(os.path.getsize(core), ","))
    except OSError:
        return ""


def _no_runtime(g, what):
    if g.prefix is None:
        return ("Steam hasn't made this game's Proton prefix yet, so its PhysX can't be checked. Start the game once from Steam, close it, then Rescan."
                if g.steam else "UnhobbleX can't tell which Wine prefix this game runs in, so its PhysX can't be checked. Start it once from its launcher, then Rescan.")
    return what + " is not installed in this game's Wine prefix; the game needs it. Steam normally installs it the first time the game starts."


def _sized(path, size, crc):
    return os.path.getsize(path) == size and crc32(path) == crc


def _check_core(g):
    g.core_ok, g.runtime_missing = False, False
    d = g.d
    local = os.path.join(d.exe_dir(g.dir), "PhysXCore.dll")
    try:
        if d.local_core:
            if not os.path.isfile(local):
                g.core_text = "PhysXCore.dll is missing from the game folder."
            elif d.exe == "MetroLL.exe":
                if not _sized(local, CORE_LAST_LIGHT, CORE_LAST_LIGHT_CRC):
                    g.core_text = "This Last Light PhysX build is not supported (original game, not Redux)." + _found(local)
                elif not os.path.isfile(ci_join(g.dir, "cudart32_41_22.dll")):
                    g.core_text = "Last Light's bundled cudart32_41_22.dll is missing. Restore the game files first."
                else:
                    g.core_ok, g.core_text = True, "Verified PhysX build: particle collision and cloth threading. UnhobbleX collision caching and UnhobbleX+ settled-particle sleep are available."
            elif d.exe == "BatmanAC.exe":
                if _sized(local, CORE_ARKHAM_CITY, CORE_ARKHAM_CITY_CRC):
                    exe = os.path.join(d.exe_dir(g.dir), d.exe)
                    plus = os.path.isfile(exe) and _sized(exe, CITY_EXE_STEAM, CITY_EXE_STEAM_CRC)
                    g.core_ok, g.core_text = True, "Verified PhysX build: particle collision, SPH and cloth threading. " + (
                        "UnhobbleX+ offers an experimental smoke and cloth preview." if plus else
                        "UnhobbleX+ is not offered: its cloth preview is checked on the Steam BatmanAC.exe only, and this one is a different build.")
                else:
                    g.core_text = "Unrecognized PhysXCore.dll build. UnhobbleX will leave this game untouched." + _found(local)
            elif d.exe == "BorderlandsPreSequel.exe":
                if _sized(local, CORE_TPS, CORE_TPS_CRC):
                    g.core_ok, g.core_text = True, "PhysX 2.8.4.6 supported (new, little tested): particle collision and SPH threading."
                else:
                    g.core_text = "Unrecognized PhysXCore.dll build. UnhobbleX will leave this game untouched." + _found(local)
            elif d.exe == "TheBureau.exe":
                if _sized(local, CORE_BUREAU, CORE_BUREAU_CRC):
                    g.core_ok, g.core_text = True, "PhysX 2.8.4.8 supported (new, little tested): particle collision and SPH threading."
                else:
                    g.core_text = "Unrecognized PhysXCore.dll build. UnhobbleX will leave this game untouched." + _found(local)
            elif d.exe == "AliceMadnessReturns.exe":
                if _sized(local, CORE_ALICE, CORE_ALICE_CRC):
                    g.core_ok, g.core_text = True, "PhysX 2.8.4.4 supported (new, little tested): particle collision and SPH threading."
                else:
                    g.core_text = "Unrecognized PhysXCore.dll build. UnhobbleX will leave this game untouched." + _found(local)
            elif _sized(local, CORE_BL2, CORE_BL2_CRC):
                g.core_ok, g.core_text = True, "PhysX build supported."
            else:
                g.core_text = "This version of the game has a PhysX build UnhobbleX does not know: it will change nothing." + _found(local)
            return
        if d.runtime == "2.8.0":
            rt = _runtime_core(g, "2.8.0")
            known = "Experimental support: UnhobbleX and UnhobbleX+ thread glass, debris and particle collisions. UnhobbleX Max adds extra action effects and no-clip flight."
            if os.path.isfile(local):
                if _sized(local, CORE_MIRRORS_BUNDLED, CORE_MIRRORS_BUNDLED_CRC):
                    g.core_ok, g.core_text = True, known
                else:
                    g.core_text = "Experimental. The PhysXCore.dll in the game folder is a build UnhobbleX does not know: no speed-up." + _found(local)
            elif rt is None:
                g.runtime_missing, g.core_text = True, _no_runtime(g, "NVIDIA PhysX System Software (with the 2.8.0 runtime)")
            elif _sized(rt, CORE_MIRRORS, CORE_MIRRORS_CRC):
                g.core_ok, g.core_text = True, known
            else:
                g.core_text = "Experimental. This PhysX 2.8.0 runtime is a build UnhobbleX does not know: no speed-up." + _found(rt)
            return
        if d.download:
            b = d.download
            if _pinned_current(g) and not os.path.isfile(local):
                g.core_text = "Runs on PhysX %s, %s. UnhobbleX has no speed-up for this PhysX build yet." % (b.core, b.support)
            else:
                g.core_text = ("Set up downloads PhysX %s from NVIDIA, %s, and uses it in place of the game's own. UnhobbleX has no speed-up for this PhysX build yet."
                               % (b.core, b.support))
            return
        pinned = _pinned_core(g)
        core = local if os.path.isfile(local) else pinned if os.path.isfile(pinned) else _runtime_core(g, d.runtime)
        if core != pinned and _wants_pin(g):
            b = _bundle(g)
            g.core_ok, g.core_text = True, "Set up uses the PhysX %s that came with the game: %s." % (b.core, b.support)
            return
        if core is None:
            g.runtime_missing, g.core_text = True, _no_runtime(g, "NVIDIA PhysX System Software")
            return
        size = os.path.getsize(core)
        if d.runtime == "2.7.3":
            if os.path.isfile(local):
                g.core_text = "The game folder has its own PhysXCore.dll, a build UnhobbleX does not know: no speed-up." + _found(local)
                return
            crc = crc32(core)
            if (size, crc) in ((CORE_CRYO, CORE_CRYO_CRC), (CORE_CRYO28, CORE_CRYO28_CRC), (CORE_CRYO57, CORE_CRYO57_CRC)):
                which = "2.7.3.50" if size == CORE_CRYO else "2.7.3.28 (PhysX 8.11.18, the one the Tech Demo installs)" if size == CORE_CRYO28 else "2.7.3.57 (current NVIDIA PhysX 9.23)"
                g.core_ok, g.core_text = True, "PhysX " + which + " supported: particle collision, neighbour search and SPH passes threaded, exact helper speed-ups."
            else:
                g.core_text = ("This PhysX 2.7.3 runtime is a build UnhobbleX does not know: no speed-up." + _found(core) +
                               " Supported: 2.7.3.50 (PhysX System Software 9.10.0513), 2.7.3.28 (the PhysX 8.11.18 that comes with the demo) and 2.7.3.57 (PhysX 9.23).")
            return
        if d.runtime == "2.8.1":
            crc = crc32(core)
            new = {(CORE_ARKHAM58, CORE_ARKHAM58_CRC): "2.8.1.58 (current NVIDIA PhysX 9.23)", (CORE_281_57, CORE_281_57_CRC): "2.8.1.57 (PhysX 9.19.0218)"}.get((size, crc))
            if d.exe == "darkestofdays.exe":
                if new:
                    g.core_ok, g.core_text = True, ("PhysX %s supported: particle collision, neighbour search, SPH passes, cell-hash build and reorder threaded, "
                                                    "unreachable collision tests skipped, exact helper speed-ups." % new)
                else:
                    g.core_text = ("This PhysX 2.8.1 core is a build UnhobbleX does not support in this game: no speed-up." + _found(core) +
                                   " Supported: 2.8.1.57 (PhysX 9.19.0218) and 2.8.1.58 (PhysX 9.23).")
                return
            if (size, crc) == (CORE_ARKHAM, CORE_ARKHAM_CRC):
                g.core_ok, g.core_text = True, "PhysX 2.8.1.51 supported: particle collision and cloth threading, with in-game cloth gains measured. UnhobbleX+ offers an experimental adaptive cloth budget."
            elif (size, crc) == (CORE_ARKHAM33, CORE_ARKHAM33_CRC):
                g.core_ok, g.core_text = True, "PhysX 2.8.1.33 (the one that comes with the game) supported: particle collision and cloth threading. UnhobbleX+ offers an experimental adaptive cloth budget."
            elif new:
                g.core_ok, g.core_text = True, "PhysX " + new + " partly supported: particle collision threaded. Cloth stays single-threaded and the UnhobbleX+ cloth preview is not available on this build."
            else:
                g.core_text = ("This PhysX 2.8.1 core is a build UnhobbleX does not know: no speed-up." + _found(core) +
                               " Supported: 2.8.1.51 (PhysX System Software 9.10.0513), 2.8.1.33 (the PhysX 9.09.0814 that comes with the game) and 2.8.1.58 (PhysX 9.23, collision only).")
            return
        if size == CORE_283_OLD:
            g.core_ok, g.core_text = True, "PhysX build supported: particles and cloth." if d.cloth else "PhysX build supported."
        elif size == CORE_283_NEW or _sized(core, CORE_283_GOG, CORE_283_GOG_CRC):
            g.core_ok, g.core_text = True, "PhysX build supported: particles (cloth stays single-threaded on this build)." if d.cloth else "PhysX build supported."
        elif _sized(core, CORE_283_METRO, CORE_283_METRO_CRC):
            g.core_ok = True
            g.core_text = "PhysX 2.8.3.31 supported: particles (cloth stays single-threaded on this build)." if d.cloth else "PhysX 2.8.3.31 (the one that comes with Metro 2033) supported."
        else:
            g.core_text = "The installed PhysX 2.8.3 runtime is a build UnhobbleX does not know: it will change nothing." + _found(core)
    except OSError as ex:
        g.core_text = "Could not check the PhysX build: " + str(ex)
    finally:
        if not d.local_core and not d.download and os.path.isfile(_pinned_core(g)) and not os.path.isfile(local):
            g.core_text = "Runs on the PhysX that came with the game. " + g.core_text


def _backup(g):
    for n in ("PhysXLoader.dll.orig", "PhysXLoader.dll.orig_bl2"):
        p = os.path.join(g.dir, n)
        if os.path.isfile(p):
            return p
    return None


def _added_loader(g):
    return g.d.system_loader and os.path.isfile(os.path.join(g.dir, ADDED_LOADER_MARKER))


# ---------------------------------------------------------------- the game's own PhysX
def _pinned_core(g):
    return os.path.join(g.dir, PINNED_DIR, "v" + g.d.runtime, "PhysXCore.dll")


def _bundled_path(g):
    return ci_join(g.dir, g.d.bundled) if g.d.bundled and g.dir else None


def _bundle(g):
    if g.d.download:
        return g.d.download
    p = _bundled_path(g)
    try:
        if p and os.path.isfile(p):
            size = os.path.getsize(p)
            for b in BUNDLES:
                if b.size == size:
                    return b
    except OSError:
        pass
    return None


def _wants_pin(g):
    """Unpack the game's own core whenever UnhobbleX supports it and the game has no PhysXCore.dll of its own next to the loader: every player
    then runs the same core, whatever PhysX is installed in the prefix.  A downloaded one is always wanted: the game's own is set aside for it."""
    if g.d.download:
        return True
    b = _bundle(g)
    return b is not None and b.support is not None and not os.path.isfile(os.path.join(g.dir, "PhysXCore.dll"))


def _pinned_current(g):
    b, core = _bundle(g), _pinned_core(g)
    try:
        return (b is not None and os.path.isfile(core) and _sized(core, b.core_size, b.core_crc)
                and os.path.isfile(os.path.join(os.path.dirname(core), "PhysXCooking.dll")))
    except OSError:
        return False


def _download(b, path):
    """Fetches NVIDIA's installer; it is only used when its size and SHA-256 are the expected ones."""
    h, n = hashlib.sha256(), 0
    with urllib.request.urlopen(b.url, timeout=30) as r, open(path, "wb") as f:
        while n <= b.size:
            chunk = r.read(1 << 20)
            if not chunk:
                break
            f.write(chunk)
            h.update(chunk)
            n += len(chunk)
    if n != b.size or h.hexdigest() != b.sha256:
        raise RuntimeError("the file NVIDIA's server sent is not the expected one (%s)." % b.url)


def _pin(g):
    """Unpacks the core, its cooking library and its CUDA runtime DLL from the game's PhysX installer (or the one downloaded for it) with msiextract
    (msitools): it only copies files out of the MSI, nothing is installed.  An .exe installer carries the MSI at a known offset."""
    b, src = _bundle(g), _bundled_path(g)
    dest = os.path.dirname(_pinned_core(g))
    fresh = dest + ".new"
    tmp = tempfile.mkdtemp(prefix="UnhobbleX_PhysX_")
    try:
        if b.url:
            src = os.path.join(tmp, "physx.exe")
            _download(b, src)
        msi = src
        if b.msi_at:
            msi = os.path.join(tmp, "physx.msi")
            with open(src, "rb") as i, open(msi, "wb") as o:
                i.seek(b.msi_at)
                left = b.msi_len
                while left > 0:
                    chunk = i.read(min(1 << 20, left))
                    if not chunk:
                        raise EOFError("The installer is shorter than expected.")
                    o.write(chunk)
                    left -= len(chunk)
        x = os.path.join(tmp, "x")
        os.mkdir(x)
        try:
            p = subprocess.run(["msiextract", "-C", x, msi], capture_output=True, text=True, timeout=180)
        except FileNotFoundError:
            raise RuntimeError("msiextract is not installed. Install the msitools package (Ubuntu: sudo apt install msitools) and press Update.")
        except subprocess.TimeoutExpired:
            raise RuntimeError("Unpacking the installer took too long.")
        if p.returncode != 0:
            raise RuntimeError("msiextract could not unpack it (exit code %d): %s" % (p.returncode, p.stderr.strip()))
        core = None
        for dirpath, _, files in os.walk(x):
            for f in files:
                c = os.path.join(dirpath, f)
                if (f.lower() == "physxcore.dll" and os.path.basename(dirpath).lower() == "v" + g.d.runtime
                        and _sized(c, b.core_size, b.core_crc)
                        and (b.core_sha256 is None or hashlib.sha256(_read(c)).hexdigest() == b.core_sha256)):
                    core = c
        if core is None:
            raise RuntimeError("The installer does not hold the expected PhysX %s core." % b.core)
        cooking = ci_join(os.path.dirname(core), "PhysXCooking.dll")
        if not os.path.isfile(cooking):
            raise RuntimeError("The installer's PhysX %s has no PhysXCooking.dll next to its core." % b.core)
        shutil.rmtree(fresh, ignore_errors=True)
        os.makedirs(fresh)
        shutil.copyfile(core, os.path.join(fresh, "PhysXCore.dll"))
        shutil.copyfile(cooking, os.path.join(fresh, "PhysXCooking.dll"))
        for dirpath, _, files in os.walk(x):            # cudart32_30_9.dll or physxcudart_20.dll, which the core imports
            for f in files:
                low = f.lower()
                if "cudart" in low and low.endswith(".dll") and "64" not in f and not os.path.exists(os.path.join(fresh, f)):
                    shutil.copyfile(os.path.join(dirpath, f), os.path.join(fresh, f))
        shutil.rmtree(dest, ignore_errors=True)
        os.makedirs(os.path.dirname(dest), exist_ok=True)
        os.rename(fresh, dest)
    except PermissionError:
        raise
    except Exception as ex:
        what = "the PhysX %s for %s could not be downloaded and unpacked" if b.url else "the PhysX %s that came with %s could not be unpacked"
        raise RuntimeError("UnhobbleX is installed, but " + what % (b.core, g.d.name) + ": " + str(ex)) from ex
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
        shutil.rmtree(fresh, ignore_errors=True)


# ---------------------------------------------------------------- the game's files set aside, and dxvk.conf
def _to_set_aside(g):
    return [p for p in (ci_join(g.dir, n) for n in g.d.aside) if os.path.isfile(p)]


def _set_aside(g):
    for p in _to_set_aside(g):
        kept = p + ".orig"
        if os.path.isfile(kept) and _read(kept) != _read(p) and not os.path.exists(kept + ".previous"):
            os.replace(kept, kept + ".previous")        # the game was updated since: the file in place now is what Remove must put back
        os.replace(p, kept)


def _put_back(g):
    for n in g.d.aside:
        p = ci_join(g.dir, n)
        kept = ci_join(g.dir, n + ".orig")
        if not os.path.isfile(kept):
            continue
        if not os.path.isfile(p):
            os.replace(kept, p)
        elif _read(kept) == _read(p):                   # Steam already put it back
            os.remove(kept)


DXVK_NOTE = "# Added by UnhobbleX, Remove takes it out again:"
DXVK_OLD = "# Replaced by UnhobbleX: "


def _dxvk_conf(g):
    return ci_join(g.dir, "dxvk.conf")


def _dxvk_lines(g):
    try:
        text, enc = _read_text(_dxvk_conf(g))
    except FileNotFoundError:
        return [], "latin-1", "\n"
    return text.splitlines(), enc, "\r\n" if "\r\n" in text else "\n"


def _dxvk_globals(g, lines):
    """(line number, value) of every active line that sets the game's option for all programs: those before the first [program.exe] section."""
    out = []
    for i, s in enumerate(lines):
        if s.lstrip().startswith("["):
            break
        key, eq, value = s.partition("=")
        if eq and key.strip() == g.d.dxvk[0]:
            out.append((i, value.strip()))
    return out


def _dxvk_missing(g):
    if not g.d.dxvk:
        return False
    found = _dxvk_globals(g, _dxvk_lines(g)[0])
    return not found or any(v.lower() != g.d.dxvk[1].lower() for _, v in found)


def _dxvk_set(g):
    lines, enc, nl = _dxvk_lines(g)
    for i, _ in _dxvk_globals(g, lines):
        lines[i] = DXVK_OLD + lines[i]
    lines = [DXVK_NOTE, "%s = %s" % g.d.dxvk] + lines           # at the top: further down could be inside another program's section
    _write_text(_dxvk_conf(g), nl.join(lines) + nl, enc)


def _dxvk_unset(g):
    """Takes out only what _dxvk_set added; the file goes too when nothing else is in it."""
    lines, enc, nl = _dxvk_lines(g)
    ours = "%s = %s" % g.d.dxvk
    if DXVK_NOTE not in lines:
        return
    i = lines.index(DXVK_NOTE)
    del lines[i:i + 2 if lines[i + 1:i + 2] == [ours] else i + 1]
    lines = [s[len(DXVK_OLD):] if s.startswith(DXVK_OLD) else s for s in lines]
    if any(s.strip() for s in lines):
        _write_text(_dxvk_conf(g), nl.join(lines) + nl, enc)
    else:
        os.remove(_dxvk_conf(g))


# ---------------------------------------------------------------- install / remove (raise on failure)
def _write_loader(path, data):
    """The new loader is written beside the old one, checked, and renamed over it in one step: a failed write never leaves a half-written DLL."""
    if os.path.isfile(path) and _read(path) == data:
        return
    staged = path + ".unhobblex-new-" + uuid.uuid4().hex
    try:
        with open(staged, "wb") as f:
            f.write(data)
        if _read(staged) != data:
            raise OSError("Staged loader verification failed.")
        os.replace(staged, path)
    finally:
        if os.path.exists(staged):
            os.remove(staged)


def install_plan(g):
    """What install() will change, in the order it does it: shown for confirmation before anything is touched."""
    out = []
    if not os.path.isfile(g.loader):
        out.append("Add UnhobbleX's PhysXLoader.dll (the game uses the PhysX installed in its prefix; Remove deletes it again).")
    elif g.state == ORIGINAL:
        out.append("Keep the game's PhysXLoader.dll as PhysXLoader.dll.orig, then put UnhobbleX's loader in its place." if _backup(g) is None
                   else "Put UnhobbleX's loader in place of the game's (the original is already kept as a backup).")
    elif _read(g.loader) != our_loader():
        out.append("Replace UnhobbleX's loader with this version.")
    if not os.path.isfile(_par(g)):
        out.append("Write physx_par.txt: start with UnhobbleX on, %d threads." % default_threads(g.d))
    if g.d.download and not _pinned_current(g):
        b = g.d.download
        out.append("Download NVIDIA's PhysX installer (%d MB, %s) and unpack its PhysX %s into %s/ (with msiextract; nothing is installed)."
                   % (round(b.size / 1e6), b.url, b.core, PINNED_DIR))
    elif _wants_pin(g) and not _pinned_current(g):
        out.append("Unpack the PhysX %s that came with the game into %s/ (with msiextract; nothing is installed)." % (_bundle(g).core, PINNED_DIR))
    elif not _wants_pin(g) and os.path.isdir(os.path.join(g.dir, PINNED_DIR)):
        out.append("Delete %s/, which this game no longer needs." % PINNED_DIR)
    for p in _to_set_aside(g):
        n = os.path.basename(p)
        out.append("Rename the game's %s (%s) to %s.orig; Remove puts it back." % (n, pe_version(p) or "no version", n))
    if _dxvk_missing(g):
        out.append("Set %s = %s in dxvk.conf next to the game." % g.d.dxvk)
    if g.d.app_id == 17410:
        out.append("Add Mirror's Edge's effects opt-ins and its private glass package (backups and a manifest are kept for Remove).")
    if g.d.app_id == 49520 and Bl2Bridge.installed(g.dir):
        out.append("Remove the old UnhobbleX add-on for the BL2 mod SDK (the SDK and other mods stay).")
    if shortcuts.has_custom():
        out.append("Copy your keyboard shortcuts (unhobblex_shortcuts.txt).")
    return out


def install(g):
    ours = our_loader()
    if ours is None:
        raise RuntimeError("The PhysX loader that comes with UnhobbleX was not found. Keep the %s folder next to the program." % APP_FILES)
    inspect(g)
    if g.running:
        raise RuntimeError(g.d.name + " is running. Close the game first.")
    if g.d.app_id == 17410:
        MirrorsEdge.check(g.dir)
    if not os.path.isfile(g.loader):
        if not g.d.system_loader:
            raise FileNotFoundError("The game's PhysXLoader.dll is missing: " + g.loader)
        if _backup(g) is None:
            with open(os.path.join(g.dir, ADDED_LOADER_MARKER), "w", newline="") as f:
                f.write("Original installation used the system loader; Remove deletes only UnhobbleX's local loader.\r\n")
    elif g.state == ORIGINAL:
        kept = _backup(g)
        if kept is None:
            shutil.copyfile(g.loader, os.path.join(g.dir, "PhysXLoader.dll.orig"))
        elif _read(kept) != _read(g.loader):
            # The game's own loader changed since it was saved (an update, or files replaced): the one in place now is what Remove must put back.
            if not os.path.exists(kept + ".previous"):
                shutil.copyfile(kept, kept + ".previous")
            shutil.copyfile(g.loader, kept)
    _write_loader(g.loader, ours)
    if not os.path.isfile(_par(g)):
        with open(_par(g), "w") as f:
            f.write(str(default_threads(g.d)))
    if _wants_pin(g):
        if not _pinned_current(g):
            _pin(g)
    else:
        shutil.rmtree(os.path.join(g.dir, PINNED_DIR), ignore_errors=True)
    _set_aside(g)                               # only now that the pin is in place: without it the game still needs its own files
    if _dxvk_missing(g):
        _dxvk_set(g)
    if g.d.app_id == 17410:
        MirrorsEdge.install(g.dir)
    if g.d.app_id == 49520 and Bl2Bridge.installed(g.dir):
        Bl2Bridge.remove(g.dir)
    try:
        shortcuts.copy_to(g.dir)
    except OSError:
        pass
    inspect(g)


def remove(g, without_original=False):
    """without_original: the user chose "Remove anyway" for a game whose original loader was never kept; the game then has no
    PhysXLoader.dll until Steam verifies its files."""
    inspect(g)
    if g.running:
        raise RuntimeError(g.d.name + " is running. Close the game first.")
    if g.d.app_id == 17410 and MirrorsEdge.installed(g.dir):
        MirrorsEdge.remove(g.dir)
    if g.d.app_id == 49520 and Bl2Bridge.installed(g.dir):
        Bl2Bridge.remove(g.dir)
    if g.state != ORIGINAL:
        src = _backup(g)
        if src:
            shutil.copyfile(src, g.loader)
        elif _added_loader(g) or without_original:
            os.remove(g.loader)
        else:
            raise NoBackup("There is no backup of the game's original PhysXLoader.dll in this folder.")
    if _added_loader(g):
        os.remove(os.path.join(g.dir, ADDED_LOADER_MARKER))
    for n in ("physx_par.txt", "physx_processor.txt", "physx_loader.log", "unhobblex_working.txt", shortcuts.GAME_COPY, SCENE_RUN_MARKER):
        p = os.path.join(g.dir, n)
        if os.path.isfile(p):
            os.remove(p)
    _put_back(g)
    if g.d.dxvk:
        _dxvk_unset(g)
    shutil.rmtree(os.path.join(g.dir, PINNED_DIR), ignore_errors=True)
    inspect(g)
