"""Game discovery of the Linux panel against made-up Steam, Heroic, Lutris and Epic installs in a temporary home folder.

Run from tools/linux:  python3 -B -m unittest discover -s tests
Nothing outside the temporary folder is read for games or written: HOME and UNHOBBLEX_DATA point into it.
"""
import json
import os
import sqlite3
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

from unhobblex_linux import installer as ins          # noqa: E402
from unhobblex_linux import livemon, prefix          # noqa: E402


def touch(path, data=b"MZ"):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(data)
    return path


def make_prefix(root):
    os.makedirs(os.path.join(root, "drive_c", "windows"), exist_ok=True)
    return root


class Discovery(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.home = os.path.realpath(self.tmp.name)
        self.env = {k: os.environ.get(k) for k in ("HOME", "UNHOBBLEX_DATA", "XDG_DATA_HOME")}
        os.environ["HOME"] = self.home
        os.environ["UNHOBBLEX_DATA"] = os.path.join(self.home, "unhobblex-data")
        os.environ.pop("XDG_DATA_HOME", None)

    def tearDown(self):
        for k, v in self.env.items():
            if v is None:
                os.environ.pop(k, None)
            else:
                os.environ[k] = v
        self.tmp.cleanup()

    def h(self, *parts):
        return os.path.join(self.home, *parts)

    # ------------------------------------------------------------ made-up launchers
    def steam_game(self, folder, appid, library=None):
        lib = library or self.h(".steam", "steam")
        game = os.path.join(lib, "steamapps", "common", folder)
        touch(os.path.join(lib, "steamapps", "appmanifest_%d.acf" % appid), b'"AppState" { "appid" "%d" }' % appid)
        return game, lib

    def add_library(self, lib):
        vdf = self.h(".steam", "steam", "steamapps", "libraryfolders.vdf")
        os.makedirs(os.path.dirname(vdf), exist_ok=True)
        os.makedirs(os.path.join(lib, "steamapps"), exist_ok=True)
        with open(vdf, "a") as f:
            f.write('"libraryfolders" { "1" { "path" "%s" } }\n' % lib)

    def heroic_gog(self, app, directory, pfx):
        cfg = self.h(".config", "heroic")
        os.makedirs(os.path.join(cfg, "gog_store"), exist_ok=True)
        path = os.path.join(cfg, "gog_store", "installed.json")
        data = {"installed": []}
        if os.path.isfile(path):
            with open(path) as f:
                data = json.load(f)
        data["installed"].append({"appName": app, "install_path": directory, "platform": "windows"})
        with open(path, "w") as f:
            json.dump(data, f)
        os.makedirs(os.path.join(cfg, "GamesConfig"), exist_ok=True)
        with open(os.path.join(cfg, "GamesConfig", app + ".json"), "w") as f:
            json.dump({app: {"winePrefix": pfx}}, f)

    def lutris(self, rows):
        base = self.h(".local", "share", "lutris")
        os.makedirs(os.path.join(base, "games"), exist_ok=True)
        con = sqlite3.connect(os.path.join(base, "pga.db"))
        con.execute("CREATE TABLE games (id INTEGER PRIMARY KEY, slug TEXT, runner TEXT, installed INTEGER, configpath TEXT, directory TEXT)")
        for slug, runner, installed, yml, directory in rows:
            con.execute("INSERT INTO games (slug, runner, installed, configpath, directory) VALUES (?, ?, ?, ?, ?)",
                        (slug, runner, installed, slug, directory))
            with open(os.path.join(base, "games", slug + ".yml"), "w") as f:
                f.write(yml)
        con.commit()
        con.close()

    def epic_app(self, lines):
        root = self.h(".local", "share", "com.epicgames.eglv2")
        os.makedirs(root, exist_ok=True)
        with open(os.path.join(root, "installations.jsonl"), "w") as f:
            for e in lines:
                f.write(json.dumps(e) + "\n")
        return root

    def copies(self, name):
        return [g for g in ins.find_games() if g.d.name == name and g.dir]

    # ------------------------------------------------------------ tests
    def test_bl2_steam_copy(self):
        # the Windows build under Proton: exe and its own loader in Binaries/Win32, settings in the prefix's My Games folder
        game, lib = self.steam_game(os.path.join("Borderlands 2", "Binaries", "Win32"), 49520)
        touch(os.path.join(game, "Borderlands2.exe"))
        touch(os.path.join(game, "PhysXLoader.dll"))
        found = self.copies("Borderlands 2")
        self.assertEqual([g.dir for g in found], [game])
        self.assertEqual(found[0].store, "Steam")
        self.assertTrue(ins.reads_effects(found[0].d))
        self.assertEqual(ins._ini_section(found[0].d), "SystemSettings")

    def test_old_gog_installer_marker(self):
        # older GOG installers (Cryostasis) leave goggame.dll instead of goggame-<id>.info
        gog = self.h("Games", "Metro2033", "Metro 2033")
        touch(os.path.join(gog, "metro2033.exe"))
        touch(os.path.join(gog, "goggame.dll"))
        ins.remember_folder(gog)
        found = self.copies("Metro 2033")
        self.assertEqual([g.store for g in found], ["GOG"])

    def test_steam_and_gog_copy_both_listed(self):
        steam_dir, _ = self.steam_game("Metro 2033", 43110)
        touch(os.path.join(steam_dir, "metro2033.exe"))
        gog = self.h("Games", "Metro2033", "Metro 2033")
        touch(os.path.join(gog, "metro2033.exe"))
        touch(os.path.join(gog, "goggame-1259935712.info"), b"{}")
        pfx = make_prefix(self.h("Games", "Heroic", "Prefixes", "Metro 2033"))
        self.heroic_gog("1259935712", gog, pfx)

        found = self.copies("Metro 2033")
        self.assertEqual([g.store for g in found], ["Steam", "GOG"])
        self.assertEqual([g.copies for g in found], [2, 2])
        self.assertEqual(found[1].prefix.root, pfx)
        self.assertEqual([ins.title(g) for g in found], ["Metro 2033 · Steam", "Metro 2033 · GOG"])

    def test_single_copy_keeps_plain_name(self):
        steam_dir, _ = self.steam_game("Metro 2033", 43110)
        touch(os.path.join(steam_dir, "metro2033.exe"))
        found = self.copies("Metro 2033")
        self.assertEqual(len(found), 1)
        self.assertEqual(ins.title(found[0]), "Metro 2033")

    def test_missing_game_gets_one_empty_entry(self):
        missing = [g for g in ins.find_games() if g.d.name == "Metro 2033"]
        self.assertEqual(len(missing), 1)
        self.assertIsNone(missing[0].dir)

    def test_two_steam_libraries_told_apart_by_folder(self):
        a, _ = self.steam_game("Metro 2033", 43110)
        touch(os.path.join(a, "metro2033.exe"))
        lib2 = self.h("second-library")
        self.add_library(lib2)
        b, _ = self.steam_game("Metro 2033", 43110, lib2)
        touch(os.path.join(b, "metro2033.exe"))
        found = self.copies("Metro 2033")
        self.assertEqual(len(found), 2)
        self.assertEqual({g.store for g in found}, {"Steam"})
        titles = [ins.title(g) for g in found]
        self.assertEqual(len(set(titles)), 2)
        for g, t in zip(found, titles):
            self.assertIn(g.dir, t)

    def test_same_folder_through_two_launchers_listed_once(self):
        gog = self.h("Games", "Metro 2033")
        touch(os.path.join(gog, "metro2033.exe"))
        pfx = make_prefix(self.h("pfx-metro"))
        self.heroic_gog("1", gog, pfx)
        ins.remember_folder(gog)
        self.assertEqual(len(self.copies("Metro 2033")), 1)

    def test_lutris_database_only_installed_wine_games(self):
        pfx = make_prefix(self.h("Games", "cryostasis"))
        game = os.path.join(pfx, "drive_c", "Cryostasis TechDemo")
        other = self.h("native", "cryo")
        gone = self.h("old", "cryo")
        for d in (game, other, gone):
            touch(os.path.join(d, "cryostasis.exe"))
            touch(os.path.join(d, "TechDemoLauncher.exe"))
        self.lutris([
            ("cryostasis", "wine", 1,
             "game:\n  exe: drive_c/Cryostasis TechDemo/cryostasis.exe\n  prefix: '%s'\nwine:\n  version: ge-proton\n" % pfx, pfx),
            ("cryo-native", "linux", 1, "game:\n  exe: %s/cryostasis.exe\n" % other, other),
            ("cryo-removed", "wine", 0, "game:\n  exe: %s/cryostasis.exe\n  prefix: %s\n" % (gone, pfx), pfx),
        ])
        found = self.copies("Cryostasis Tech Demo")
        self.assertEqual([g.dir for g in found], [game])
        self.assertEqual(found[0].prefix.root, pfx)

    def test_lutris_yml_section_parsing(self):
        text = ("game:\n  args: -windowed\n  exe: \"/x/y/game.exe\"\n  prefix: /x\n  working_dir: '/x/y'\n"
                "system:\n  exe: /not/this.exe\n")
        self.assertEqual(prefix._lutris_game_section(text), {"exe": "/x/y/game.exe", "prefix": "/x", "working_dir": "/x/y"})

    def test_epic_app_newest_entry_and_prefix(self):
        game = self.h("Games", "MetroLL")
        touch(os.path.join(game, "MetroLL.exe"))
        touch(os.path.join(game, "PhysXLoader.dll"))
        old = self.h("Games", "MetroLL-old")
        touch(os.path.join(old, "MetroLL.exe"))
        touch(os.path.join(old, "PhysXLoader.dll"))
        root = self.epic_app([
            {"installationId": "A1", "complete": True, "dir": old, "artifactId": "Nightjar"},
            {"installationId": "A1", "complete": True, "dir": game, "artifactId": "Nightjar"},
            {"installationId": "B2", "complete": False, "dir": self.h("Games", "half"), "artifactId": "Half"},
        ])
        make_prefix(os.path.join(root, "compat", "compatdata", "Nightjar", "pfx"))
        found = self.copies("Metro: Last Light")
        self.assertEqual([g.dir for g in found], [game])
        self.assertEqual(found[0].store, "Epic")
        self.assertEqual(found[0].prefix.root, os.path.join(root, "compat", "compatdata", "Nightjar", "pfx"))

    def test_game_from_store_app_inside_a_lutris_prefix(self):
        pfx = make_prefix(self.h("Games", "ea-app"))
        alice = os.path.join(pfx, "drive_c", "Program Files", "EA Games", "Alice Madness Returns")
        win32 = os.path.join(alice, "Game", "Alice2", "Binaries", "Win32")
        touch(os.path.join(win32, "AliceMadnessReturns.exe"))
        touch(os.path.join(win32, "PhysXLocal", "PhysXLoader.dll"))
        app = os.path.join(pfx, "drive_c", "Program Files", "Electronic Arts", "EA Desktop", "EA Desktop")
        touch(os.path.join(app, "EADesktop.exe"))
        self.lutris([("ea-app", "wine", 1, "game:\n  exe: %s/EADesktop.exe\n  prefix: %s\n" % (app, pfx), pfx)])
        found = self.copies("Alice: Madness Returns")
        self.assertEqual([g.dir for g in found], [os.path.join(win32, "PhysXLocal")])
        self.assertEqual(found[0].store, "EA app")
        self.assertEqual(found[0].prefix.root, pfx)

    def test_alice_steam_layout(self):
        # Steam installs Alice straight into Binaries/Win32 (the EA app under Game/Alice2/); both load the loader in PhysXLocal/
        game, _ = self.steam_game("Alice Madness Returns", 19680)
        win32 = os.path.join(game, "Binaries", "Win32")
        touch(os.path.join(win32, "AliceMadnessReturns.exe"))
        touch(os.path.join(win32, "PhysXLocal", "PhysXLoader.dll"))
        found = self.copies("Alice: Madness Returns")
        self.assertEqual([g.dir for g in found], [os.path.join(win32, "PhysXLocal")])
        self.assertEqual(found[0].store, "Steam")
        self.assertEqual(ins._root_of(found[0].d, found[0].dir), game)
        g = ins.identify(win32)
        self.assertIsNotNone(g)
        self.assertEqual(g.dir, os.path.join(win32, "PhysXLocal"))

    def test_picked_folder_gets_launcher_prefix(self):
        gog = self.h("Games", "Metro2033", "Metro 2033")
        touch(os.path.join(gog, "metro2033.exe"))
        pfx = make_prefix(self.h("Games", "Heroic", "Prefixes", "Metro 2033"))
        self.heroic_gog("1259935712", gog, pfx)
        g = ins.identify(gog)
        self.assertIsNotNone(g)
        self.assertIsNotNone(g.prefix)
        self.assertEqual(g.prefix.root, pfx)

    def test_picked_folder_inside_drive_c(self):
        pfx = make_prefix(self.h("wine", "cryo"))
        game = os.path.join(pfx, "drive_c", "Cryostasis TechDemo")
        touch(os.path.join(game, "cryostasis.exe"))
        touch(os.path.join(game, "TechDemoLauncher.exe"))
        g = ins.identify(game)
        self.assertEqual(g.d.name, "Cryostasis Tech Demo")
        self.assertEqual(g.prefix.root, pfx)

    def test_cryostasis_full_game_and_tech_demo_told_apart(self):
        # the retail game and the demo share cryostasis.exe; only the demo has TechDemoLauncher.exe. One prefix with both, as Lutris set it up here.
        pfx = make_prefix(self.h("Games", "cryostasis"))
        demo = os.path.join(pfx, "drive_c", "Cryostasis TechDemo")
        touch(os.path.join(demo, "cryostasis.exe"))
        touch(os.path.join(demo, "TechDemoLauncher.exe"))
        full = os.path.join(pfx, "drive_c", "Program Files (x86)", "505games", "1C", "Cryostasis")
        touch(os.path.join(full, "cryostasis.exe"))
        self.lutris([
            ("cryostasis", "wine", 1, "game:\n  exe: drive_c/Cryostasis TechDemo/cryostasis.exe\n  prefix: '%s'\n" % pfx, pfx),
            ("cryostasis-setup", "wine", 1, "game:\n  exe: %s/cryostasis.exe\n  prefix: %s\n" % (full, pfx), pfx),
        ])
        self.assertEqual([g.dir for g in self.copies("Cryostasis Tech Demo")], [demo])
        found = self.copies("Cryostasis")
        self.assertEqual([g.dir for g in found], [full])
        self.assertEqual(found[0].prefix.root, pfx)
        self.assertEqual(ins.identify(full).d.name, "Cryostasis")

    def test_live_monitor_matches_copy_through_its_prefix(self):
        a, _ = self.steam_game("Metro 2033", 43110)
        touch(os.path.join(a, "metro2033.exe"))
        lib2 = self.h("second-library")
        self.add_library(lib2)
        b, _ = self.steam_game("Metro 2033", 43110, lib2)
        touch(os.path.join(b, "metro2033.exe"))
        found = self.copies("Metro 2033")
        pa, pb = make_prefix(self.h("pa")), make_prefix(self.h("pb"))
        for p, lib in ((pa, self.h(".steam", "steam")), (pb, lib2)):
            os.makedirs(os.path.join(p, "dosdevices"), exist_ok=True)
            os.symlink(lib, os.path.join(p, "dosdevices", "d:"))
        for g in found:
            g.prefix = prefix.WinePrefix(pa if g.dir == a else pb)
        hit = livemon.windows_dir_to_game("D:\\steamapps\\common\\Metro 2033\\", list(reversed(found)))
        self.assertEqual(hit.dir, list(reversed(found))[0].dir)
        hit2 = livemon.windows_dir_to_game("D:\\steamapps\\common\\Metro 2033\\", found)
        self.assertEqual(hit2.dir, found[0].dir)


if __name__ == "__main__":
    unittest.main()
