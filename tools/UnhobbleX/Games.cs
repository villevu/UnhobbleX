// Games.cs - the embedded Games page: finds games and installs / updates / removes the UnhobbleX loader.
// Does by button what tools/install.ps1 does by script, for people who never open a terminal:
//   * games are found through the Steam library list (or a folder the user points at),
//   * the loader comes out of this exe (embedded by build.bat) or from a PhysXLoader.dll next to it,
//   * the game's own loader is kept once as PhysXLoader.dll.orig and put back by "Remove",
//   * the PhysX core the game will load is checked first, so an unsupported build is reported instead of silently doing nothing.
using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Diagnostics;
using System.Drawing;
using System.IO;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.RegularExpressions;
using System.Windows.Forms;
using Microsoft.Win32;

namespace UnhobbleX
{
    public class GameDef
    {
        public string Name, SteamDir, Tail, Exe; public int AppId;
        public bool LocalCore;                      // the game ships its own PhysXCore.dll next to the loader (else: the installed PhysX runtime)
        public bool SystemLoader;                   // original install may have no local loader DLL
        public string RuntimeVersion = "2.8.3";
        public bool Cloth;                          // report whether this supported core threads cloth
        public string Args;                         // command line for "Start game" outside Steam
        public string Bundled;                      // the PhysX System Software installer that comes with the game, relative to the game folder
        public string Effects, EffectsPartial;      // what gets faster, in players' words (EffectsPartial: on a core where cloth stays single-threaded)
        public string Hint;                         // where the game's PhysX effects are switched on
        public string LoaderSub;                    // the folder under the game folder the game loads PhysXLoader.dll from (Alice: PhysXLocal); null = the game folder
        public string SceneGame;                    // the scene catalog's game id, for games not on Steam (AppId 0), which the AppId cannot tell apart
        public bool RunAsInvoker;                   // its installer marks the exe "Run as administrator": Start game runs it as the user, so the panel can reach it
        public string CfgEffects;                   // its PhysX effects setting: "@key = value" in config.cfg beside the exe (Cryostasis)
        public int CfgMinShaderModel;               // the lowest @r.shadermodel in that config.cfg at which the effects exist (Cryostasis: 4; 0 = no limit)
        public bool InitWindowed;                   // windowed mode is r.windowed in Data\Scripts\init.cfg (Cryostasis): the Games page can switch it (Installer.SetWindowed)
        public bool MadnessPatch;                   // UnhobbleX+ lifts its 30 fps limit, and the community MadnessPatch keeps its hair and dress steady above it (Alice): the Games page says so and links to it
        public bool LargeAddressSwitch;             // a 32-bit exe without the Large Address Aware flag that can run out of its 2 GB (Cryostasis): the Games page can set it
    }

    public enum LoaderState { Missing, Original, Current, Outdated }

    public class GameInfo
    {
        public GameDef Def; public string Dir; public bool Steam;
        public string Store;                        // where the copy came from: Installer.Steam, Gog, Epic, or null when unknown (a disc, a demo installer)
        public LoaderState State; public bool HasBackup, Running;
        public bool CoreOk, RuntimeMissing; public string CoreText = "";
        public bool SetupIncomplete;
        public bool Partial;                        // supported core, but cloth stays single-threaded on it
        public int Effects = -1;                    // the game's PhysX effects setting: -1 not checked (no text config, or not written yet), 0 off, 1 on
        public int ShaderModel = -1;                // @r.shadermodel in config.cfg, for a game with CfgMinShaderModel; -1 not set (the game's default)
        public int Windowed = -1;                   // for a game with InitWindowed: 1 windowed, 0 fullscreen, -1 unknown
        public int LargeAddress = -1;               // for a game with LargeAddressSwitch: 1 the exe is Large Address Aware (4 GB), 0 not (2 GB), -1 unknown
        public int PatchFps = -2;                   // for a game with MadnessPatch: -1 the patch is not installed, 0 installed with MaxFPS = 0 (its "no limit"), n its MaxFPS; -2 any other game
        public string Working;                      // when unhobblex_working.txt was written (a step ran on several threads), or null
        public bool LastRunNoWork;                  // latest checked log did not confirm parallel work (diagnostic, not a fault)
        public string LoaderDir { get { return Def.LoaderSub == null ? Dir : Path.Combine(Dir, Def.LoaderSub); } }   // our loader, its log and its settings files
        public string LoaderPath { get { return Path.Combine(LoaderDir, "PhysXLoader.dll"); } }
    }

    public class NoBackupException : Exception { public NoBackupException(string m) : base(m) { } }

    public static class Installer
    {
        public static readonly GameDef[] Defs =
        {
            new GameDef { Name = "Borderlands 2", SteamDir = "Borderlands 2", Tail = @"Binaries\Win32", Exe = "Borderlands2.exe", AppId = 49520, LocalCore = true,
                          Effects = "liquids, goo and debris", Hint = "Video settings → PhysX Effects: Medium or High" },
            // its own "2.8.4.6" core in Binaries\Win32: Borderlands 2's code at other addresses (collision, SPH and mesh contacts; loader/par_bl2.c, par_bl2_contact.c)
            new GameDef { Name = "Borderlands: The Pre-Sequel", SteamDir = "BorderlandsPreSequel", Tail = @"Binaries\Win32", Exe = "BorderlandsPreSequel.exe", AppId = 261640, LocalCore = true,
                          Effects = "liquids, goo and debris", Hint = "Video settings → PhysX Effects: Medium or High" },
            // The Steam build has no PhysXLoader.dll of its own: it uses the one NVIDIA's PhysX System Software installs, and a Steam verify does not add one.
            new GameDef { Name = "Metro 2033", SteamDir = "Metro 2033", Tail = "", Exe = "metro2033.exe", AppId = 43110, SystemLoader = true, Bundled = @"install\PhysX_10.02.22_9.10.0222_SystemSoftware.exe",
                          Effects = "debris and particles", Hint = "Options → Advanced PhysX: on" },
            new GameDef { Name = "Metro: Last Light", SteamDir = "Metro Last Light", Tail = "", Exe = "MetroLL.exe", AppId = 43160, LocalCore = true, Cloth = true,
                          Effects = "debris, particles and cloth", Hint = "Options → Advanced PhysX: on" },
            new GameDef { Name = "Mafia II", SteamDir = "Mafia II", Tail = "pc", Exe = "mafia2.exe", AppId = 50130, Cloth = true, Bundled = @"..\3rd\PhysX_9.10.0513_SystemSoftware.msi",
                          Effects = "debris, particles and cloth", EffectsPartial = "debris and particles", Hint = "Options → Display → APEX PhysX: Medium or High" },
            new GameDef { Name = "Mafia II Public Demo", SteamDir = "Mafia II - Public Demo", Tail = "pc", Exe = "mafia2.exe", AppId = 50280, Cloth = true, Bundled = @"..\3rd\PhysX_9.10.0513_SystemSoftware.msi",
                          Effects = "debris, particles and cloth", EffectsPartial = "debris and particles", Hint = "Options → Display → APEX PhysX: Medium or High" },
            new GameDef { Name = "Batman: Arkham Asylum GOTY", SteamDir = "Batman Arkham Asylum GOTY", Tail = "Binaries", Exe = "ShippingPC-BmGame.exe", AppId = 35140, SystemLoader = true, RuntimeVersion = "2.8.1", Cloth = true, Bundled = @"..\redist\PhysX_9.08.14_9.09.0814_SystemSoftware.exe",
                          Effects = "debris, particles and cloth", EffectsPartial = "debris and particles", Hint = "Options → Graphics → PhysX: Normal or High" },
            // its own 2.8.4 core in Binaries\Win32 (collision and SPH; docs/ARKHAM_CITY_AUDIT.md)
            new GameDef { Name = "Batman: Arkham City GOTY", SteamDir = "Batman Arkham City GOTY", Tail = @"Binaries\Win32", Exe = "BatmanAC.exe", AppId = 200260, LocalCore = true,
                          Effects = "debris, paper and smoke particles", Hint = "Launcher → Graphics → Hardware Accelerated PhysX: Normal or High" },
            // its own 2.8.4.8 core in Binaries\Win32: Borderlands 2's code at other addresses (collision, SPH and mesh contacts; loader/par_bl2.c, par_bl2_contact.c).
            // Its APEX 1.2.3 particle effects are threaded too (loader/par_apex_jet.c, par_apex_particles.c).
            new GameDef { Name = "The Bureau: XCOM Declassified", SteamDir = "The Bureau", Tail = @"Binaries\Win32", Exe = "TheBureau.exe", AppId = 65930, LocalCore = true,
                          Effects = "particle and liquid effects", Hint = "Advanced graphics options → PhysX Particles: on, with high detail" },
            // experimental: collision stage of the 2.8.0 fluid path (loader/par_280.c), opt-in, see docs/MIRRORS_EDGE_AUDIT.md
            // Steam can keep the original in PhysXLocal. Our loader goes beside the exe, leaving that copy intact.
            new GameDef { Name = "Mirror's Edge (experimental)", SteamDir = "mirrors edge", Tail = "Binaries", Exe = "MirrorsEdge.exe", AppId = 17410, SystemLoader = true, RuntimeVersion = "2.8.0",
                          Effects = "glass, debris and particle collision", Hint = "Options → PhysX: on" },
            // not on Steam (AppId 0): found through "Add a game folder…". The exe refuses to start without the launcher's -exec argument.
            // its own 2.8.4.4 core ("special\Alice2") in Binaries\Win32, loaded through PhysXLocal\PhysXLoader.dll (collision and SPH; docs/ALICE_MADNESS_RETURNS_AUDIT.md)
            new GameDef { Name = "Alice: Madness Returns", SteamDir = "Alice Madness Returns", Tail = @"Binaries\Win32", Exe = "AliceMadnessReturns.exe", AppId = 19680, LocalCore = true, LoaderSub = "PhysXLocal", MadnessPatch = true,
                          Effects = "fluids and particles", Hint = "Options → Video → PhysX: High" },
            new GameDef { Name = "Cryostasis Tech Demo", SteamDir = "", Tail = "", Exe = "cryostasis.exe", SystemLoader = true, RuntimeVersion = "2.7.3", Args = "-exec \"@g.benchmark 1\"", Bundled = @"PhysX\PhysX_8.11.18_SystemSoftware.exe",
                          Effects = "water and debris", SceneGame = "Cryo" },
            // the full game (GOG; also the 1C / retail 1.02 PhysX patch): the demo's engine and the same PhysX 2.7.3 runtime, told apart from the demo by its exe (IsCryoDemo).
            // No PhysX installer in the GOG folder, so it runs on the installed 2.7.3 runtime. Its PhysX effects are @p.fluids in config.cfg beside the exe.
            new GameDef { Name = "Cryostasis", SteamDir = "", Tail = "", Exe = "cryostasis.exe", SystemLoader = true, RuntimeVersion = "2.7.3", SceneGame = "CryoFull", RunAsInvoker = true, CfgEffects = "@p.fluids", CfgMinShaderModel = 4, InitWindowed = true, LargeAddressSwitch = true,
                          Effects = "water, ice, sparks and debris", Hint = "Options → Video → PhysX effects: on" },
        };
        public const string MadnessPatchDownload = "https://github.com/Wemino/MadnessPatch/releases/latest";   // linked, never bundled or downloaded by the panel
        public const string PhysXDownload = "https://www.nvidia.com/en-us/drivers/physx/physx-9-23-1019-driver/";
        const long CoreBl2 = 4318208, Core283New = Runtime283.PX2_8_3_46_SIZE, Core283Old = Runtime283.PX2_8_3_37_SIZE; const uint CoreBl2Crc = 0x986310DDu;
        const long CoreLastLight = Runtime283.PX2_8_3_43_SIZE;
        const long CoreAlice = 3567104; const uint CoreAliceCrc = 0xC5BC4653u;                    // Alice: Madness Returns' own 2.8.4.4 ("special\Alice2")
        const long CoreArkhamCity = 3569000; const uint CoreArkhamCityCrc = 0x0048B81Fu;          // Arkham City GOTY's own 2.8.4.6 ("special\bm2-pcpatch")
        const long CoreBureau = 4029440; const uint CoreBureauCrc = 0xDD52B838u;                  // The Bureau: XCOM Declassified's own 2.8.4.8
        const long CorePreSequel = 4029440; const uint CorePreSequelCrc = 0x721E6935u;            // Borderlands: The Pre-Sequel's own "2.8.4.6" (June 2012)
        const long CoreArkham = 4113760; const uint CoreArkhamCrc = 0xE7E0E2FAu;
        const long CoreArkham58 = 5827112; const uint CoreArkham58Crc = 0xC20196E2u;                // 2.8.1.58 from PhysX 9.23.1019 (current NVIDIA drivers): collision stage only
        const long CoreArkham33 = 4543768; const uint CoreArkham33Crc = 0xAB09441Au;                // 2.8.1.33 from the PhysX 9.09.0814 that comes with the game: 2.8.1.51 moved
        const long Core283Metro = Runtime283.PX2_8_3_31_SIZE; const uint Core283MetroCrc = 0x2A41ECCEu;                // 2.8.3.31 from the PhysX 9.10.0222 that comes with Metro 2033
        const long CoreMirrors = 3933536; const uint CoreMirrorsCrc = 0x0BCF242Au;      // installed 2.8.0 runtime (PhysX System Software 9.10.0513)
        const long CoreMirrorsBundled = 2976848; const uint CoreMirrorsBundledCrc = 0xBC1603A1u;   // 2.8.0.7 shipped in the game's Binaries folder
        const long CoreCryo = 3724640; const uint CoreCryoCrc = 0xB46092B4u;                       // installed 2.7.3.50 runtime (Cryostasis; PhysX System Software 9.10.0513)
        const long CoreCryo28 = 4146456; const uint CoreCryo28Crc = 0x528B2226u;                   // 2.7.3.28: what the demo's bundled PhysX 8.11.18 installs (loader/par_273.h)
        const long CoreCryo57 = 5315112; const uint CoreCryo57Crc = 0x5C746EF9u;                   // 2.7.3.57 from PhysX 9.23.1019 (current NVIDIA drivers)
        const long CoreCryo56 = 5320128; const uint CoreCryo56Crc = 0x071D9860u;                   // 2.7.3.56 of older PhysX System Software: 2.7.3.57's code (loader/par.c)
        const long CryoDemoExe = 2969600; const uint CryoDemoExeCrc = 0x24CD1D71u;                 // the Tech Demo's cryostasis.exe (the full game's GOG exe: 3,051,520 bytes)
        const string AddedLoaderMarker = "PhysXLoader.dll.fixphysx-added";
        const string PinnedDir = "UnhobbleX_PhysX";     // loader/physx_loader.c takes <game>\UnhobbleX_PhysX\v<version>\PhysXCore.dll before the installed runtime

        // The PhysX installers the games bring along (GameDef.Bundled), told apart by size. Install unpacks the core for the game's PhysX version from the MSI
        // (inside an .exe it sits at MsiAt, MsiLen bytes long) into UnhobbleX_PhysX, so the game runs on the core it shipped with whatever PhysX System Software
        // is installed (or none). Support == null: UnhobbleX has no hook for that core yet, so nothing is unpacked (see WantsPin).
        class BundledPhysX { public long Size, MsiAt, MsiLen; public string Core; public long CoreSize; public uint CoreCrc; public string Support; }
        static readonly BundledPhysX[] Bundles =
        {
            new BundledPhysX { Size = 26978304, Core = "2.8.3.37", CoreSize = Core283Old, CoreCrc = 0xB25965F1u, Support = "particles and cloth" },                  // Mafia II: PhysX 9.10.0513
            new BundledPhysX { Size = 35996952, MsiAt = 1543052, MsiLen = 34058760, Core = "2.7.3.28", CoreSize = CoreCryo28, CoreCrc = CoreCryo28Crc,              // Cryostasis demo: PhysX 8.11.18
                               Support = "particle collision, neighbour search and SPH passes threaded, exact helper speed-ups" },
            new BundledPhysX { Size = 34304352, MsiAt = 6152915, MsiLen = 27258376, Core = "2.8.3.31", CoreSize = Core283Metro, CoreCrc = Core283MetroCrc,            // Metro 2033: PhysX 9.10.0222
                               Support = "particle collision threaded" },
            new BundledPhysX { Size = 41212184, MsiAt = 6153046, MsiLen = 34131976, Core = "2.8.1.33", CoreSize = CoreArkham33, CoreCrc = CoreArkham33Crc,          // Arkham Asylum: PhysX 9.09.0814
                               Support = "particle collision and cloth threaded, UnhobbleX+ cloth preview" },
        };
        const string Marker = "physx_loader attach";       // log text every build of our loader contains

        // ---------------------------------------------------------------- our loader
        static byte[] loader; static bool loaderTried;
        static readonly object loaderGate=new object();

        // BL2's Enhanced effects run in the loader (loader/par_bl2_live.c).  They used to be an add-on mod for the BL2 mod SDK; one of those that is still installed would
        // take Mode 3 over from the loader, so Update removes it (BL2_EnableEnhanced.ps1 -Remove: only the marked bridge files; the SDK and other mods stay).
        public static bool Bl2BridgeInstalled(string gameDirectory)
        {
            try { return File.Exists(Path.Combine(gameDirectory, @"..\..\sdk_mods\unhobblex_effects\unhobblex.install.json")); } catch (Exception) { return false; }
        }
        public static byte[] OurLoader()
        {
            lock(loaderGate) {
            if (loaderTried) return loader;
            loaderTried = true;
            try
            {
                // UnhobbleX-files\loader in the release ZIP, loader\ in a source checkout (see AppFiles).
                string folder = AppFiles.Root, p = folder == null ? null : Path.Combine(folder, @"loader\PhysXLoader.dll");
                if (p != null && File.Exists(p)) { var b = File.ReadAllBytes(p); if (IsOurs(b)) loader = b; }
            }
            catch (Exception) { }
            return loader;
            }
        }

        public static bool IsOurs(byte[] file)
        {
            int n = Marker.Length;
            for (int i = 0; i + n <= file.Length; i++)
            {
                if (file[i] != (byte)Marker[0]) continue;
                int k = 1; while (k < n && file[i + k] == (byte)Marker[k]) k++;
                if (k == n) return true;
            }
            return false;
        }

        static bool Same(byte[] a, byte[] b)
        {
            if (a.Length != b.Length) return false;
            for (int i = 0; i < a.Length; i++) if (a[i] != b[i]) return false;
            return true;
        }

        public static uint Crc32(string path)
        {
            var tab = new uint[256];
            for (uint i = 0; i < 256; i++) { uint c = i; for (int k = 0; k < 8; k++) c = (c & 1) != 0 ? 0xEDB88320u ^ (c >> 1) : c >> 1; tab[i] = c; }
            uint crc = 0xFFFFFFFFu; var buf = new byte[1 << 16];
            using (var f = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite))
            { int n; while ((n = f.Read(buf, 0, buf.Length)) > 0) for (int i = 0; i < n; i++) crc = tab[(crc ^ buf[i]) & 0xFF] ^ (crc >> 8); }
            return ~crc;
        }

        public static int DefaultThreads() { return CpuTopology.DefaultThreadCount; }
        // 12 threads: Cryostasis measured about 6% faster than 8 (docs/CRYOSTASIS_AUDIT.md, Thread count); Metro 2033 lifted its 1% low 59 -> 66 fps
        // and Last Light's heavy benchmark stretch ran 2.61 -> 1.78 ms per 1k particles (docs/METRO_LAST_LIGHT_AUDIT.md); Mirror's Edge's flyby ran its heavy
        // stretch about 8% faster (137 -> 149 fps; docs/MIRRORS_EDGE_AUDIT.md, Thread count with the skip); 16 added only noise
        public static int DefaultThreads(GameDef d)
        {
            bool twelve = d.Exe == "cryostasis.exe" || d.Exe == "MetroLL.exe" || d.Exe.Equals("metro2033.exe", StringComparison.OrdinalIgnoreCase)
                      || d.Exe.Equals("MirrorsEdge.exe", StringComparison.OrdinalIgnoreCase);
            return twelve ? Math.Max(2, Math.Min(12, Environment.ProcessorCount)) : DefaultThreads();
        }

        // ---------------------------------------------------------------- where things are
        public static List<string> SteamLibraries()
        {
            var roots = new List<string>(); var libs = new List<string>();
            try { using (var k = Registry.CurrentUser.OpenSubKey(@"Software\Valve\Steam")) if (k != null) { var v = k.GetValue("SteamPath") as string; if (v != null) roots.Add(v.Replace('/', '\\')); } } catch (Exception) { }
            try { using (var b = RegistryKey.OpenBaseKey(RegistryHive.LocalMachine, RegistryView.Registry32)) using (var k = b.OpenSubKey(@"SOFTWARE\Valve\Steam")) if (k != null) { var v = k.GetValue("InstallPath") as string; if (v != null) roots.Add(v); } } catch (Exception) { }
            foreach (var r in roots)
            {
                AddUnique(libs, r);
                try
                {
                    string vdf = Path.Combine(r, @"steamapps\libraryfolders.vdf");
                    if (!File.Exists(vdf)) continue;
                    foreach (Match m in Regex.Matches(File.ReadAllText(vdf), "\"path\"\\s+\"([^\"]+)\"")) AddUnique(libs, m.Groups[1].Value.Replace(@"\\", @"\"));
                }
                catch (Exception) { }
            }
            return libs;
        }
        public const string SteamStore = "Steam", GogStore = "GOG", EpicStore = "Epic";
        // Which store installed the copy in `dir`, judged from the folder itself, so a folder chosen with Browse gets the same answer as discovery.
        // Steam only when the folder is in a library Steam lists and has the game's app manifest: Steam can then launch and verify it.
        // GOG installs leave goggame-<id>.info in the game's root, Epic installs a .egstore folder.
        public static string StoreOf(GameDef d, string dir, List<string> steamLibraries)
        {
            try
            {
                string root = dir.TrimEnd('\\');
                if (d.Tail.Length > 0 && root.EndsWith("\\" + d.Tail, StringComparison.OrdinalIgnoreCase)) root = root.Substring(0, root.Length - d.Tail.Length - 1);
                var common = Directory.GetParent(root); var steamapps = common != null ? common.Parent : null; var library = steamapps != null ? steamapps.Parent : null;
                if (d.AppId != 0 && library != null && string.Equals(common.Name, "common", StringComparison.OrdinalIgnoreCase) && string.Equals(steamapps.Name, "steamapps", StringComparison.OrdinalIgnoreCase)
                    && File.Exists(Path.Combine(steamapps.FullName, "appmanifest_" + d.AppId + ".acf"))
                    && steamLibraries.Exists(l => string.Equals(l.TrimEnd('\\'), library.FullName.TrimEnd('\\'), StringComparison.OrdinalIgnoreCase)))
                    return SteamStore;
                if (Directory.GetFiles(root, "goggame-*.info").Length > 0 || File.Exists(Path.Combine(root, "goggame.dll"))) return GogStore;   // goggame.dll: older GOG installers (Cryostasis)
                if (Directory.Exists(Path.Combine(root, ".egstore"))) return EpicStore;
            }
            catch (Exception) { }
            return null;
        }
        static GameInfo Located(GameDef d, string dir, List<string> steamLibraries)
        {
            string store = StoreOf(d, dir, steamLibraries);
            return new GameInfo { Def = d, Dir = dir, Store = store, Steam = store == SteamStore };
        }
        static void AddUnique(List<string> l, string p)
        {
            p = p.TrimEnd('\\');
            foreach (var x in l) if (string.Equals(x, p, StringComparison.OrdinalIgnoreCase)) return;
            l.Add(p);
        }

        static string SettingsFile { get { return DataFolder.In("folders.txt"); } }
        // Until 2026-12-10 the list was kept in AppData (named FixPhysx until 2026-10-09). Those lists are still read, never written, so games located
        // with an older version stay found; the next Locate saves the merged list in the data folder.
        static string[] OldSettingsFiles
        {
            get
            {
                string appData = Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData);
                return new[] { Path.Combine(appData, @"UnhobbleX\folders.txt"), Path.Combine(appData, @"FixPh" + @"ysx\folders.txt") };
            }
        }
        public static List<string> CustomFolders()
        {
            var l = new List<string>();
            var files = new List<string> { SettingsFile }; files.AddRange(OldSettingsFiles);
            foreach (var file in files)
                try { if (File.Exists(file)) foreach (var s in File.ReadAllLines(file)) if (s.Trim().Length > 0) AddUnique(l, s.Trim()); } catch (Exception) { }
            return l;
        }
        public static void RememberFolder(string dir)
        {
            try { var l = CustomFolders(); AddUnique(l, dir); Directory.CreateDirectory(Path.GetDirectoryName(SettingsFile)); File.WriteAllLines(SettingsFile, l.ToArray()); } catch (Exception) { }
        }

        static bool IsGameDir(GameDef d, string dir)
        {
            string reason;
            return IsGameDir(d, dir, out reason);
        }

        static bool IsGameDir(GameDef d, string dir, out string reason)
        {
            reason = null;
            try
            {
                string exe = Path.Combine(dir, d.Exe);
                if (!File.Exists(exe)) return false;
                string loader = Path.Combine(d.LoaderSub ?? "", "PhysXLoader.dll");
                if (!d.SystemLoader && !File.Exists(Path.Combine(dir, loader)))
                {
                    reason = "Found " + d.Exe + ", but " + loader + " is missing. Verify the game files and rescan.";
                    return false;
                }
                if (d.Exe == "cryostasis.exe") return IsCryoDemo(dir) == (d.SceneGame == "Cryo");
                if (d.AppId != 50130 && d.AppId != 50280) return true;
                bool demo = new FileInfo(exe).Length == 24942232 && Crc32(exe) == 0x9CFF890Bu;
                if (d.AppId == 50280) return demo;
                string exeDir = Path.GetDirectoryName(Path.GetFullPath(exe));
                string root = Path.GetFileName(Path.GetDirectoryName(exeDir));
                return !demo && !(string.Equals(Path.GetFileName(exeDir), "pc", StringComparison.OrdinalIgnoreCase) &&
                                  string.Equals(root, "Mafia II - Public Demo", StringComparison.OrdinalIgnoreCase));
            }
            catch (Exception) { return false; }
        }

        // The Tech Demo has its own launcher next to the exe and a smaller exe; any other cryostasis.exe is the full game.
        static bool IsCryoDemo(string dir)
        {
            string exe = Path.Combine(dir, "cryostasis.exe");
            return File.Exists(Path.Combine(dir, "TechDemoLauncher.exe")) || (new FileInfo(exe).Length == CryoDemoExe && Crc32(exe) == CryoDemoExeCrc);
        }

        // A folder the user picked: the game folder itself, or the folder that holds the exe.
        public static GameInfo Identify(string folder)
        {
            string reason;
            return IdentifyFolder(folder, out reason);
        }

        public static GameInfo IdentifyFolder(string folder, out string reason)
        {
            if (folder.Length > Path.GetPathRoot(folder).Length) folder = folder.TrimEnd('\\', '/');
            return IdentifySelection(folder, null, out reason);
        }

        public static GameInfo IdentifyExecutable(string path, out string reason)
        {
            reason = null;
            if (!File.Exists(path)) return null;
            return IdentifySelection(Path.GetDirectoryName(Path.GetFullPath(path)), Path.GetFileName(path), out reason);
        }

        // A selected executable must match exactly. Only folder browsing may search a game's subfolder.
        static GameInfo IdentifySelection(string folder, string exe, out string reason)
        {
            string missingLoader = null;
            foreach (var d in Defs)
            {
                if (exe != null && !string.Equals(exe, d.Exe, StringComparison.OrdinalIgnoreCase)) continue;
                var candidates = exe == null && d.Tail.Length > 0 ? new[] { folder, Path.Combine(folder, d.Tail) } : new[] { folder };
                foreach (string dir in candidates)
                {
                    if (IsGameDir(d, dir, out reason)) return Inspect(Located(d, dir, SteamLibraries()));
                    if (reason != null) missingLoader = reason;
                }
            }
            reason = missingLoader;
            return null;
        }

        // The folder (the root itself or its exe sub-folder) that holds this game, or null.
        static string FirstGameDir(GameDef d, List<string> roots)
        {
            foreach (var root in roots)
                foreach (var c in new[] { root, d.Tail.Length > 0 ? Path.Combine(root, d.Tail) : root })
                    if (IsGameDir(d, c)) return c;
            return null;
        }

        // Install folders that other stores and installers record, for games that are not in a Steam library: GOG (registry), Epic (launcher manifests),
        // the Windows uninstall list (disc and other installers) and the usual GOG/Epic library folders on every fixed drive.  Read only; the caller checks each
        // folder against the known games, so a folder that is not one of them is ignored.
        public static List<string> OtherStoreFolders()
        {
            var l = new List<string>();
            try
            {
                foreach (var view in new[] { RegistryView.Registry32, RegistryView.Registry64 })
                    using (var b = RegistryKey.OpenBaseKey(RegistryHive.LocalMachine, view))
                    {
                        using (var k = b.OpenSubKey(@"SOFTWARE\GOG.com\Games"))
                            if (k != null) foreach (var n in k.GetSubKeyNames())
                                try { using (var s = k.OpenSubKey(n)) { var p = s != null ? s.GetValue("path") as string : null; if (!string.IsNullOrEmpty(p)) AddUnique(l, p); } } catch (Exception) { }
                        using (var k = b.OpenSubKey(@"SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall"))
                            if (k != null) foreach (var n in k.GetSubKeyNames())
                                try { using (var s = k.OpenSubKey(n)) { var p = s != null ? s.GetValue("InstallLocation") as string : null; if (!string.IsNullOrEmpty(p) && Directory.Exists(p)) AddUnique(l, p); } } catch (Exception) { }
                    }
            }
            catch (Exception) { }
            try
            {
                string manifests = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.CommonApplicationData), @"Epic\EpicGamesLauncher\Data\Manifests");
                if (Directory.Exists(manifests))
                    foreach (var f in Directory.GetFiles(manifests, "*.item"))
                        try { var m = Regex.Match(File.ReadAllText(f), "\"InstallLocation\"\\s*:\\s*\"([^\"]+)\""); if (m.Success) AddUnique(l, m.Groups[1].Value.Replace(@"\\", @"\").Replace("/", @"\")); } catch (Exception) { }
            }
            catch (Exception) { }
            try
            {
                foreach (var drive in DriveInfo.GetDrives())
                {
                    if (drive.DriveType != DriveType.Fixed || !drive.IsReady) continue;
                    foreach (var rel in new[] { @"GOG Games", @"GOG Galaxy\Games", @"Program Files (x86)\GOG Galaxy\Games", @"Program Files\Epic Games", @"Epic Games", @"Games" })
                    {
                        string parent = Path.Combine(drive.RootDirectory.FullName, rel);
                        if (!Directory.Exists(parent)) continue;
                        try { foreach (var sub in Directory.GetDirectories(parent)) AddUnique(l, sub); } catch (Exception) { }
                    }
                }
            }
            catch (Exception) { }
            return l;
        }

        // One entry per supported game; Dir == null when it was not found.
        public static List<GameInfo> FindGames()
        {
            var res = new List<GameInfo>(); var libs = SteamLibraries(); var custom = CustomFolders(); var other = OtherStoreFolders();
            foreach (var d in Defs)
            {
                GameInfo g = null;
                if (d.AppId != 0) foreach (var lib in libs)
                {
                    string dir = Path.Combine(lib, @"steamapps\common", d.SteamDir, d.Tail).TrimEnd('\\');
                    if (IsGameDir(d, dir)) { g = new GameInfo { Def = d, Dir = dir, Steam = true, Store = SteamStore }; break; }
                }
                if (g == null) foreach (var c in custom) if (IsGameDir(d, c)) { g = Located(d, c, libs); break; }
                if (g == null) { string dir = FirstGameDir(d, other); if (dir != null) g = Located(d, dir, libs); }
                res.Add(g != null ? Inspect(g) : new GameInfo { Def = d, State = LoaderState.Missing });
            }
            return res;
        }

        public static string RuntimeCore(string version = "2.8.3")
        {
            foreach (var key in new[] { @"Software\NVIDIA Corporation\PhysX\Runtimes", @"Software\Ageia Technologies" })
                try
                {
                    using (var b = RegistryKey.OpenBaseKey(RegistryHive.LocalMachine, RegistryView.Registry32)) using (var k = b.OpenSubKey(key))
                    {
                        var v = k != null ? k.GetValue("PhysXCore Path") as string : null;
                        if (v == null) continue;
                        string p = Path.Combine(v, "v" + version, "PhysXCore.dll");
                        if (File.Exists(p)) return p;
                    }
                }
                catch (Exception) { }
            return null;
        }

        public static bool HasNvidiaGpu()
        {
            try
            {
                using (var k = Registry.LocalMachine.OpenSubKey(@"SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}"))
                    if (k != null) foreach (var n in k.GetSubKeyNames())
                        try { using (var s = k.OpenSubKey(n)) { var d = s != null ? s.GetValue("DriverDesc") as string : null; if (d != null && d.IndexOf("NVIDIA", StringComparison.OrdinalIgnoreCase) >= 0) return true; } }
                        catch (Exception) { }
            }
            catch (Exception) { }
            return false;
        }

        // ---------------------------------------------------------------- state of one game
        public static GameInfo Inspect(GameInfo g)
        {
            if (g.Dir == null) { g.State = LoaderState.Missing; g.SetupIncomplete = false; return g; }
            try
            {
                byte[] cur = File.ReadAllBytes(g.LoaderPath), ours = OurLoader();
                g.State = !IsOurs(cur) ? LoaderState.Original : (ours != null && !Same(cur, ours)) ? LoaderState.Outdated : LoaderState.Current;
            }
            catch (Exception) { g.State = LoaderState.Original; }
            g.SetupIncomplete = g.State != LoaderState.Original && g.Def.AppId == 17410 && !MirrorSetupComplete(g.Dir);
            if (g.SetupIncomplete) g.State = LoaderState.Outdated;
            if (g.State == LoaderState.Current && g.Def.AppId == 49520 && Bl2BridgeInstalled(g.Dir))
                g.State = LoaderState.Outdated;     // the old SDK add-on is still there: Update removes it
            if (g.State == LoaderState.Current && (WantsPin(g) ? !PinnedCurrent(g) : Directory.Exists(Path.Combine(g.LoaderDir, PinnedDir))))
                g.State = LoaderState.Outdated;     // a pin is missing, old, or no longer wanted (the loader would still prefer it to a now fully supported runtime)
            g.HasBackup = Backup(g) != null || AddedLoader(g);
            // A process with no threads has exited and is only held open by another (Metro 2033 after Steam relaunched it): not running.
            try { var ps = Process.GetProcessesByName(Path.GetFileNameWithoutExtension(g.Def.Exe)); g.Running = false; foreach (var p in ps) { try { if (p.Threads.Count > 0) g.Running = true; } catch (Exception) { g.Running = true; } p.Dispose(); } } catch (Exception) { g.Running = false; }
            CheckCore(g);
            g.Partial = g.CoreOk && (g.CoreText.Contains("single-threaded") || g.CoreText.Contains("partly supported"));
            g.Effects = PhysXEffects(g);
            g.Windowed = WindowedMode(g);
            g.LargeAddress = LargeAddressMode(g);
            g.PatchFps = g.Def.MadnessPatch ? MadnessPatchFps(g.Dir) : -2;
            ReadWorking(g);
            return g;
        }

        // Alice's engine stops at 31 fps (bSmoothFrameRate, MaxSmoothedFrameRate in AliceEngine.ini). The loader lifts that to 144 in UnhobbleX+ (par_alice_rate.c),
        // where her hair and dress shake a little; Wemino's MadnessPatch (dinput8.dll and MadnessPatch.ini beside the exe) steadies them and writes its own MaxFPS into
        // the engine's limit, which the loader then leaves alone. -1: not installed. Otherwise its MaxFPS (120 without the line); it describes 0 as no limit.
        public static int MadnessPatchFps(string dir)
        {
            try
            {
                string ini = Path.Combine(dir, "MadnessPatch.ini");
                if (!File.Exists(ini) || !File.Exists(Path.Combine(dir, "dinput8.dll"))) return -1;
                Encoding enc; int fps = IniValue(ReadText(ini, out enc), "Graphics", "MaxFPS");
                return fps < 0 ? 120 : fps;
            }
            catch (Exception) { return -1; }
        }
        // The frame rate a player can expect, in one sentence (Games / install and Live monitor).
        public static string PatchFpsText(int fps)
        {
            return fps < 0 ? "UnhobbleX+ lifts the game's limit of about 30 FPS to 144. Alice's hair and dress shake slightly at high frame rates. Install MadnessPatch, a free community patch by Wemino, to fix that."
                 : fps == 0 ? "MadnessPatch is installed with no limit set (MaxFPS = 0 in MadnessPatch.ini). It recommends 120 FPS at most."
                 : "MadnessPatch is installed: up to " + fps + " FPS (MaxFPS in MadnessPatch.ini). VSync can hold it lower.";
        }

        static bool MirrorSetupComplete(string dir)
        {
            return File.Exists(Path.Combine(dir, "par_me_install.json"))
                && File.Exists(Path.Combine(dir, "par_allow280.txt"))
                && File.Exists(Path.Combine(dir, "par_me_effects.txt"))
                && File.Exists(Path.Combine(dir, "par_me_private_glass.txt"))
                && File.Exists(Path.Combine(dir, @"..\TdGame\CookedPC\Effects\PXPar_ImpactEffects.upk"));
        }

        // unhobblex_working.txt (loader/par_ctl.c): "<pid> <date> <time> game <id>", written at the first step that ran on several threads. The loader log of the
        // last start begins with "physx_loader attach, pid <pid>": a log from another process that installed a hook means the last start saw no such step.
        static void ReadWorking(GameInfo g)
        {
            g.Working = null; g.LastRunNoWork = false;
            string wpid = null;
            try
            {
                string w = Path.Combine(g.LoaderDir, "unhobblex_working.txt");
                if (File.Exists(w)) { var parts = File.ReadAllText(w).Trim().Split(' '); wpid = parts[0]; g.Working = parts.Length > 1 ? parts[1] : File.GetLastWriteTime(w).ToString("yyyy-MM-dd"); }
                string log = Path.Combine(g.LoaderDir, "physx_loader.log");
                if (g.Running || !File.Exists(log) || g.State == LoaderState.Original) return;
                var head = new char[65536]; int n;
                using (var r = new StreamReader(new FileStream(log, FileMode.Open, FileAccess.Read, FileShare.ReadWrite))) n = r.ReadBlock(head, 0, head.Length);
                string text = new string(head, 0, n);
                var m = Regex.Match(text, @"physx_loader attach, pid (\d+)");
                // A marker from a later run must not be contradicted by an older log.
                // A logged parallel-stage count is also direct evidence of work.
                bool newerLog = !File.Exists(w) || File.GetLastWriteTimeUtc(log) > File.GetLastWriteTimeUtc(w);
                bool loggedWork = Regex.IsMatch(text, @"collision stage calls parallel [1-9]\d*");
                g.LastRunNoWork = newerLog && !loggedWork && m.Success && m.Groups[1].Value != wpid && text.Contains("hook installed") && text.Contains("reports work in unhobblex_working.txt");
            }
            catch (Exception) { }
        }

        // ---------------------------------------------------------------- PhysX on the graphics card
        // The NVIDIA driver keeps the PhysX processor choice of its control panel under nvlddmkm: physxGpuId is all zero while it is "CPU",
        // NvCplPhysxAuto is 1 for "Auto-select" (which picks the graphics card). Read only; null when there is no NVIDIA driver.
        public static bool? PhysXOnGpu()
        {
            try
            {
                bool seen = false;
                using (var k = Registry.LocalMachine.OpenSubKey(@"SYSTEM\CurrentControlSet\Services\nvlddmkm\Parameters\NVAPI"))
                {
                    var v = k != null ? k.GetValue("physxGpuId") as byte[] : null;
                    if (v != null) { seen = true; foreach (var b in v) if (b != 0) return true; }
                }
                using (var k = Registry.LocalMachine.OpenSubKey(@"SYSTEM\CurrentControlSet\Services\nvlddmkm\Parameters\Global\NVTweak"))
                {
                    var a = k != null ? k.GetValue("NvCplPhysxAuto") : null;
                    if (a is int) { seen = true; if ((int)a != 0) return true; }
                }
                return seen ? (bool?)false : null;
            }
            catch (Exception) { return null; }
        }

        // The graphics card the NVIDIA PhysX setting names: physxGpuId's second byte is its PCI bus, matched against the display adapters' LocationInformation
        // ("...;(bus,device,function)").  Null for CPU, Auto-select, or no match.  RTX 50-series cards (no 32-bit CUDA) run GPU PhysX only for the games on NVIDIA's list (GpuPhysXSupport in Modes.cs).
        public static string PhysXGpuName()
        {
            try
            {
                byte[] id;
                using (var k = Registry.LocalMachine.OpenSubKey(@"SYSTEM\CurrentControlSet\Services\nvlddmkm\Parameters\NVAPI")) id = k != null ? k.GetValue("physxGpuId") as byte[] : null;
                if (id == null || id.Length < 2 || id[1] == 0) return null;
                string bus = "(" + id[1].ToString() + ",";
                using (var pci = Registry.LocalMachine.OpenSubKey(@"SYSTEM\CurrentControlSet\Enum\PCI"))
                    if (pci != null) foreach (var dev in pci.GetSubKeyNames())
                    {
                        if (!dev.StartsWith("VEN_10DE", StringComparison.OrdinalIgnoreCase)) continue;
                        using (var d = pci.OpenSubKey(dev)) if (d != null) foreach (var inst in d.GetSubKeyNames())
                            using (var i = d.OpenSubKey(inst))
                            {
                                var loc = i != null ? i.GetValue("LocationInformation") as string : null;
                                var cls = i != null ? i.GetValue("ClassGUID") as string : null;
                                if (loc == null || !loc.Contains(bus) || !string.Equals(cls, "{4d36e968-e325-11ce-bfc1-08002be10318}", StringComparison.OrdinalIgnoreCase)) continue;
                                var desc = (i.GetValue("FriendlyName") ?? i.GetValue("DeviceDesc")) as string;
                                if (desc != null) return desc.Substring(desc.LastIndexOf(';') + 1);
                            }
                    }
            }
            catch (Exception) { }
            return null;
        }

        public static void OpenNvidiaControlPanel()
        {
            foreach (var exe in new[] { @"C:\Program Files\NVIDIA Corporation\Control Panel Client\nvcplui.exe", @"C:\Windows\System32\nvcplui.exe" })
                if (File.Exists(exe)) { Process.Start(exe); return; }
            Process.Start(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.Windows), "explorer.exe"), @"shell:AppsFolder\NVIDIACorp.NVIDIAControlPanel_56jybvy8sckqj!NVIDIACorp.NVIDIAControlPanel");   // the Microsoft Store version
        }

        // ---------------------------------------------------------------- the game's own PhysX effects setting
        // Borderlands 2, the Pre-Sequel and both Arkhams (UE3 ini, PhysXLevel 0 = off), Mirror's Edge (TdEngine.ini: the options menu's PhysX switch is SystemSettings
        // PhysXEnhanced=True/False), both Metros (user.cfg, ph_advanced_physX) and Mafia II (the APEX PhysX option in its binary profile.dat, 0 = off; see
        // Mafia2Profile.cs; the Public Demo writes the same profile, and its schema has the same layout). The games write them on exit, so they are
        // changed only while the game is closed; the first change keeps a copy as <file>.unhobblex.bak.
        static List<string> SettingFiles(GameDef d)
        {
            var l = new List<string>();
            string docs = Environment.GetFolderPath(Environment.SpecialFolder.MyDocuments), local = Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData);
            try
            {
                if (d.Exe == "Borderlands2.exe") l.Add(Path.Combine(docs, @"My Games\Borderlands 2\WillowGame\Config\WillowEngine.ini"));
                else if (d.Exe == "BorderlandsPreSequel.exe") l.Add(Path.Combine(docs, @"My Games\Borderlands The Pre-Sequel\WillowGame\Config\WillowEngine.ini"));
                else if (d.Exe == "ShippingPC-BmGame.exe") l.Add(Path.Combine(docs, @"Square Enix\Batman Arkham Asylum GOTY\BmGame\Config\BmEngine.ini"));
                else if (d.Exe == "BatmanAC.exe")       // the launcher's choice (UserEngine.ini, UTF-16) is applied over BmEngine.ini when the game starts: both must say on
                    foreach (var n in new[] { "UserEngine.ini", "BmEngine.ini" }) l.Add(Path.Combine(docs, @"WB Games\Batman Arkham City GOTY\BmGame\Config\" + n));
                else if (d.Exe == "metro2033.exe") l.Add(Path.Combine(local, @"4A Games\Metro 2033\user.cfg"));
                else if (d.Exe == "MetroLL.exe") { string root = Path.Combine(local, @"4A Games\Metro LL"); if (Directory.Exists(root)) foreach (var sub in Directory.GetDirectories(root)) l.Add(Path.Combine(sub, "user.cfg")); }
                else if (d.Exe == "MirrorsEdge.exe") l.Add(Path.Combine(docs, @"EA Games\Mirror's Edge\TdGame\Config\TdEngine.ini"));
                else if (d.Exe == "AliceMadnessReturns.exe") l.Add(Path.Combine(docs, @"My Games\Alice Madness Returns\AliceGame\Config\AliceEngine.ini"));
                else if (Mafia2(d))                     // one profile per Steam account, newest first: the one the game used last
                {
                    string saves = Path.Combine(local, @"2K Games\Mafia II\Saves");
                    if (Directory.Exists(saves)) l.AddRange(Directory.GetFiles(saves, "profile.dat", SearchOption.AllDirectories));
                    l.Sort((a, b) => File.GetLastWriteTimeUtc(b).CompareTo(File.GetLastWriteTimeUtc(a)));
                }
            }
            catch (Exception) { }
            return l.FindAll(File.Exists);
        }
        // Whether the panel can read this game's PhysX effects setting at all, once the game has written it.
        public static bool ReadsEffects(GameDef d)
        {
            return d.CfgEffects != null || d.Exe == "Borderlands2.exe" || d.Exe == "BorderlandsPreSequel.exe" || d.Exe == "ShippingPC-BmGame.exe" || d.Exe == "BatmanAC.exe" || d.Exe == "metro2033.exe" || d.Exe == "MetroLL.exe"
                || d.Exe == "MirrorsEdge.exe" || d.Exe == "AliceMadnessReturns.exe" || Mafia2(d);
        }
        static bool Mafia2(GameDef d) { return d.AppId == 50130 || d.AppId == 50280; }
        // The scene / benchmark pages pick a game by AppId; games not on Steam (AppId 0: the Cryostasis Tech Demo and the full game) by their scene game id.
        public static bool IsSceneGame(GameDef d, int appId, string sceneGame) { return d.AppId == appId && (appId != 0 || d.SceneGame == sceneGame); }

        static string IniSection(GameDef d) { return d.Exe == "Borderlands2.exe" || d.Exe == "BorderlandsPreSequel.exe" ? "SystemSettings" : "Engine.Engine"; }
        const string BoolPattern = "True|False";
        // Mafia II's option schema, edit\tables\gameparams.bin, is beside the pc folder the game runs from.
        static string Mafia2Schema(string dir)
        {
            if (string.IsNullOrEmpty(dir)) return null;
            foreach (var root in new[] { dir, Path.GetDirectoryName(dir) })
                if (!string.IsNullOrEmpty(root) && File.Exists(Path.Combine(root, @"edit\tables\gameparams.bin"))) return Path.Combine(root, @"edit\tables\gameparams.bin");
            return null;
        }

        public static int PhysXEffects(GameInfo g)
        {
            var d = g.Def; var files = SettingFiles(d);
            if (d.CfgEffects != null)
            {
                try
                {
                    string f = Path.Combine(g.Dir, "config.cfg"); if (!File.Exists(f)) return -1;
                    Encoding enc; string text = ReadText(f, out enc); int v = AtValue(text, d.CfgEffects);
                    if (d.CfgMinShaderModel > 0) g.ShaderModel = AtValue(text, ShaderModelKey);
                    // Cryostasis turns its PhysX water off below shader model 4 whatever @p.fluids says (menu_options.s; 0 physics steps measured at 3)
                    return v < 0 ? -1 : v > 0 && !ShaderModelTooLow(g) ? 1 : 0;
                }
                catch (Exception) { return -1; }
            }
            if (Mafia2(d))
            {
                string schema = Mafia2Schema(g.Dir);
                if (schema == null || files.Count == 0) return -1;
                try { return Mafia2Profile.Read(files[0], schema, "ApexPhysx") > 0 ? 1 : 0; }
                catch (Exception) { return -1; }
            }
            int result = -1;
            foreach (var f in files)
                try
                {
                    Encoding enc; string text = ReadText(f, out enc);
                    int v = f.EndsWith(".cfg", StringComparison.OrdinalIgnoreCase) ? CfgValue(text, "ph_advanced_physX")
                        : d.Exe == "MirrorsEdge.exe" ? IniBool(text, "SystemSettings", "PhysXEnhanced") : IniValue(text, IniSection(d), "PhysXLevel");
                    if (v == 0 || (v < 0 && f.EndsWith(".cfg", StringComparison.OrdinalIgnoreCase))) return 0;    // a Metro config without the line: the game's default, off
                    if (v > 0) result = 1;
                }
                catch (Exception) { }
            return result;
        }

        // Cryostasis (full game) windowed mode. The game reads r.windowed from Data\Scripts\init.cfg at start (that file sets it to 0 itself, and the game drops
        // @r.windowed from config.cfg when it rewrites it). On: r.windowed 1, r.showlogos 0 (the 1C logo turns the screen green on new drivers), @r.windowed = 1 and a
        // window size that fits the screen in config.cfg, and par_bgactive.txt (the game sleeps before it starts Direct3D until its window has been active once).
        // What it replaces is kept in unhobblex_windowed.txt and comes back when it is turned off (or UnhobbleX is removed). Works at shader model 3 and 4.
        public const string WindowedState = "unhobblex_windowed.txt";
        static string InitCfg(GameInfo g) { return Path.Combine(g.Dir, @"Data\Scripts\init.cfg"); }
        public static int WindowedMode(GameInfo g)
        {
            if (!g.Def.InitWindowed || string.IsNullOrEmpty(g.Dir)) return -1;
            try { string f = InitCfg(g); if (!File.Exists(f)) return -1; Encoding enc; int v = CfgValue(ReadText(f, out enc), "r.windowed"); return v < 0 ? -1 : v > 0 ? 1 : 0; }
            catch (Exception) { return -1; }
        }
        // The game's resolution in config.cfg (@v.sx, @v.sy), or 0 x 0.
        public static Size CfgSize(GameInfo g)
        {
            try { string f = Path.Combine(g.Dir, "config.cfg"); Encoding enc; string t = ReadText(f, out enc); return new Size(Math.Max(0, AtValue(t, "@v.sx")), Math.Max(0, AtValue(t, "@v.sy"))); }
            catch (Exception) { return Size.Empty; }
        }
        public static void SetWindowed(GameInfo g, bool on, int width, int height)
        {
            EnsureClosed(g.Def);
            string init = InitCfg(g), cfg = Path.Combine(g.Dir, "config.cfg"), state = Path.Combine(g.Dir, WindowedState), bg = Path.Combine(g.Dir, "par_bgactive.txt");
            if (!File.Exists(init)) throw new FileNotFoundException(g.Def.Name + ": Data\\Scripts\\init.cfg is missing, so windowed mode can't be set here.");
            Encoding ie, ce = Encoding.Default; string itext = ReadText(init, out ie), ctext = File.Exists(cfg) ? ReadText(cfg, out ce) : "";
            string inext, cnext;
            if (on)
            {
                if (!File.Exists(state))
                    File.WriteAllText(state, "r.showlogos=" + CfgValue(itext, "r.showlogos")
                        + "\r\n" + "@r.windowed=" + AtValue(ctext, "@r.windowed")
                        + "\r\n" + "@v.sx=" + AtValue(ctext, "@v.sx")
                        + "\r\n" + "@v.sy=" + AtValue(ctext, "@v.sy")
                        + "\r\nbgactive=" + (File.Exists(bg) ? 1 : 0) + "\r\n", Encoding.ASCII);
                inext = CfgSet(CfgSet(itext, "r.windowed", "1"), "r.showlogos", "0");
                cnext = AtSet(ctext, "@r.windowed", "1");
                if (width > 0 && height > 0) cnext = AtSet(AtSet(cnext, "@v.sx", width.ToString()), "@v.sy", height.ToString());
            }
            else
            {
                var kept = new Dictionary<string, int>();
                if (File.Exists(state)) foreach (var line in File.ReadAllLines(state)) { int eq = line.IndexOf('='), v; if (eq > 0 && int.TryParse(line.Substring(eq + 1), out v)) kept[line.Substring(0, eq)] = v; }
                inext = CfgSet(itext, "r.windowed", "0");
                int logos, sx, sy, hadBg;
                if (kept.TryGetValue("r.showlogos", out logos) && logos >= 0) inext = CfgSet(inext, "r.showlogos", logos.ToString());
                int cw;                                                   // the @r.windowed line as it was, or none
                cnext = kept.TryGetValue("@r.windowed", out cw) && cw >= 0 ? AtSet(ctext, "@r.windowed", cw.ToString()) : Regex.Replace(ctext, @"(?m)^@r\.windowed[ \t]*=[ \t]*\d+[ \t]*(\r?\n|$)", "");
                if (kept.TryGetValue("@v.sx", out sx) && kept.TryGetValue("@v.sy", out sy) && sx > 0 && sy > 0) cnext = AtSet(AtSet(cnext, "@v.sx", sx.ToString()), "@v.sy", sy.ToString());
                if (File.Exists(bg) && (!kept.TryGetValue("bgactive", out hadBg) || hadBg == 0)) File.Delete(bg);
            }
            if (inext != itext) { string bak = init + ".unhobblex.bak"; if (!File.Exists(bak)) File.Copy(init, bak); WriteText(init, inext, ie); }
            if (cnext != ctext && File.Exists(cfg)) { string bak = cfg + ".unhobblex.bak"; if (!File.Exists(bak)) File.Copy(cfg, bak); WriteText(cfg, cnext, ce); }
            if (on) { if (!File.Exists(bg)) File.WriteAllText(bg, ""); }
            else if (File.Exists(state)) File.Delete(state);
        }

        // Cryostasis (full game) is a 32-bit exe without the Large Address Aware flag, so Windows gives it 2 GB of address space. At 3440 x 1440 with the highest
        // settings it uses about 1.75 GB at an area start with the hook in (docs/CRYOSTASIS_AUDIT.md); running out shows as "Can't upload texture". The flag (0x20 in
        // the PE file header's Characteristics) gives it 4 GB on 64-bit Windows: checked with the game, its PhysX 2.7.3 and the hook loading a level entirely above
        // 2 GB. On: a copy of the exe is kept (<exe>.unhobblex.bak), then that one bit is written in place (and the header checksum, if the exe has one; the GOG exe
        // has none). Off: the copy comes back when the exe is still that copy with the bit set; otherwise (replaced by an update or a repair) the bit is cleared.
        public const string LargeAddressBackup = ".unhobblex.bak";
        const ushort LargeAddressAware = 0x20;
        static string ExePath(GameInfo g) { return Path.Combine(g.Dir, g.Def.Exe); }
        // The offset of the file header's Characteristics in a 32-bit x86 PE image, or -1. The optional header's CheckSum is 66 bytes further.
        static int PeCharacteristics(byte[] b)
        {
            if (b.Length < 0x40 || b[0] != 'M' || b[1] != 'Z') return -1;
            int pe = BitConverter.ToInt32(b, 0x3C);
            if (pe <= 0 || (pe & 3) != 0 || pe + 24 + 96 > b.Length || b[pe] != 'P' || b[pe + 1] != 'E' || b[pe + 2] != 0 || b[pe + 3] != 0) return -1;
            if (BitConverter.ToUInt16(b, pe + 4) != 0x14C || BitConverter.ToUInt16(b, pe + 24) != 0x10B) return -1;   // i386, PE32
            return pe + 22;
        }
        // The PE header checksum as imagehlp's CheckSumMappedFile computes it: 16-bit one's-complement sum of the file with the CheckSum field as 0, plus its length.
        static uint PeChecksum(byte[] b, int sumAt)
        {
            ulong sum = 0;
            for (int i = 0; i + 1 < b.Length; i += 2)
            {
                if (i == sumAt || i == sumAt + 2) continue;
                sum += BitConverter.ToUInt16(b, i); sum = (sum & 0xFFFF) + (sum >> 16);
            }
            if ((b.Length & 1) != 0) { sum += b[b.Length - 1]; sum = (sum & 0xFFFF) + (sum >> 16); }
            return (uint)((sum & 0xFFFF) + (ulong)b.Length);
        }
        public static int LargeAddressMode(GameInfo g)
        {
            if (!g.Def.LargeAddressSwitch || string.IsNullOrEmpty(g.Dir)) return -1;
            try
            {
                string exe = ExePath(g); if (!File.Exists(exe)) return -1;
                byte[] head = new byte[4096]; int n;
                using (var f = new FileStream(exe, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete)) n = f.Read(head, 0, head.Length);
                if (n < head.Length) Array.Resize(ref head, n);
                int at = PeCharacteristics(head); if (at < 0) return -1;
                return (BitConverter.ToUInt16(head, at) & LargeAddressAware) != 0 ? 1 : 0;
            }
            catch (Exception) { return -1; }
        }
        public static void SetLargeAddress(GameInfo g, bool on)
        {
            EnsureClosed(g.Def);
            string exe = ExePath(g), bak = exe + LargeAddressBackup;
            byte[] b = File.ReadAllBytes(exe);
            int at = PeCharacteristics(b);
            if (at < 0) throw new InvalidDataException(g.Def.Name + ": " + g.Def.Exe + " is not a 32-bit Windows program UnhobbleX can read, so it was left alone.");
            ushort flags = BitConverter.ToUInt16(b, at);
            if (on)
            {
                if ((flags & LargeAddressAware) != 0) return;
                File.Copy(exe, bak, true);                                  // the exe as it is now, without the flag: what switching back restores
                WriteExeFlags(exe, b, at, (ushort)(flags | LargeAddressAware));
                return;
            }
            if (File.Exists(bak))
            {
                byte[] o = File.ReadAllBytes(bak);
                if (SameButFlags(b, o, at)) { File.Copy(bak, exe, true); File.Delete(bak); return; }
                File.Delete(bak);                                           // the exe was replaced since (an update, a repair): the copy is of another one
            }
            if ((flags & LargeAddressAware) != 0) WriteExeFlags(exe, b, at, (ushort)(flags & ~LargeAddressAware));
        }
        // b is o apart from the Characteristics word and the header checksum.
        static bool SameButFlags(byte[] b, byte[] o, int at)
        {
            if (b.Length != o.Length) return false;
            for (int i = 0; i < b.Length; i++)
                if (b[i] != o[i] && !(i >= at && i < at + 2) && !(i >= at + 66 && i < at + 70)) return false;
            return true;
        }
        // Writes only the two Characteristics bytes (and the four checksum bytes, when the exe has a checksum) into the exe, in place.
        static void WriteExeFlags(string exe, byte[] b, int at, ushort flags)
        {
            int sumAt = at + 66;
            b[at] = (byte)flags; b[at + 1] = (byte)(flags >> 8);
            bool sum = BitConverter.ToUInt32(b, sumAt) != 0;
            if (sum) BitConverter.GetBytes(PeChecksum(b, sumAt)).CopyTo(b, sumAt);
            using (var f = new FileStream(exe, FileMode.Open, FileAccess.Write, FileShare.None))
            {
                f.Position = at; f.Write(b, at, 2);
                if (sum) { f.Position = sumAt; f.Write(b, sumAt, 4); }
            }
        }

        const string ShaderModelKey = "@r.shadermodel";
        // The effects setting is on, or about to be, but the game's shader model is below the one its effects need, so it makes none.
        public static bool ShaderModelTooLow(GameInfo g) { return g.Def.CfgMinShaderModel > 0 && g.ShaderModel >= 0 && g.ShaderModel < g.Def.CfgMinShaderModel; }

        // Also raises the shader model where the effects need a higher one (Cryostasis; the caller asks first, since saves made at another one may not load).
        public static void TurnOnPhysXEffects(GameInfo g)
        {
            var d = g.Def;
            EnsureClosed(d);
            if (d.CfgEffects != null)
            {
                string f = Path.Combine(g.Dir, "config.cfg"); if (!File.Exists(f)) return;
                Encoding enc; string text = ReadText(f, out enc), next = AtSet(text, d.CfgEffects, "1");
                if (d.CfgMinShaderModel > 0) { int sm = AtValue(next, ShaderModelKey); if (sm >= 0 && sm < d.CfgMinShaderModel) next = AtSet(next, ShaderModelKey, d.CfgMinShaderModel.ToString()); }
                if (next == text) return;
                string bak = f + ".unhobblex.bak"; if (!File.Exists(bak)) File.Copy(f, bak);
                WriteText(f, next, enc);
                return;
            }
            if (Mafia2(d))
            {
                var profiles = SettingFiles(d); string schema = Mafia2Schema(g.Dir);
                if (profiles.Count == 0) return;
                if (schema == null) throw new FileNotFoundException(d.Name + ": edit\\tables\\gameparams.bin is missing, so its settings can't be changed here. In the game: " + d.Hint + ".");
                if (Mafia2Profile.Read(profiles[0], schema, "ApexPhysx") > 0) return;
                string kept = profiles[0] + ".unhobblex.bak"; if (!File.Exists(kept)) File.Copy(profiles[0], kept);
                Mafia2Profile.Set(profiles[0], schema, "ApexPhysx", 2);
                return;
            }
            foreach (var f in SettingFiles(d))
            {
                Encoding enc; string text = ReadText(f, out enc);
                bool cfg = f.EndsWith(".cfg", StringComparison.OrdinalIgnoreCase), me = d.Exe == "MirrorsEdge.exe";
                string next = cfg ? CfgSet(text, "ph_advanced_physX", "1")
                    : me ? (IniBool(text, "SystemSettings", "PhysXEnhanced") > 0 ? text : IniSet(text, "SystemSettings", "PhysXEnhanced", "True", BoolPattern))
                    : IniValue(text, IniSection(d), "PhysXLevel") > 0 ? text : IniSet(text, IniSection(d), "PhysXLevel", "2");
                if (next == text) continue;
                string bak = f + ".unhobblex.bak"; if (!File.Exists(bak)) File.Copy(f, bak);
                WriteText(f, next, enc);
            }
        }

        public static void EnsureClosed(GameDef d)
        {
            var processes = Process.GetProcessesByName(Path.GetFileNameWithoutExtension(d.Exe));
            bool running = false;                   // a thread-less process has exited, but Windows can retain its mapped DLLs
            foreach (var process in processes) { try { if (process.Threads.Count > 0) running = true; } catch (Exception) { running = true; } process.Dispose(); }
            if (running) throw new InvalidOperationException(d.Name + " is running. Close the game first.");
        }

        static string ReadText(string path, out Encoding enc)
        {
            var b = File.ReadAllBytes(path);
            if (b.Length >= 3 && b[0] == 0xEF && b[1] == 0xBB && b[2] == 0xBF) { enc = new UTF8Encoding(true); return Encoding.UTF8.GetString(b, 3, b.Length - 3); }
            if (b.Length >= 2 && b[0] == 0xFF && b[1] == 0xFE) { enc = new UnicodeEncoding(false, true); return Encoding.Unicode.GetString(b, 2, b.Length - 2); }
            if (b.Length >= 2 && b[0] == 0xFE && b[1] == 0xFF) { enc = new UnicodeEncoding(true, true); return Encoding.BigEndianUnicode.GetString(b, 2, b.Length - 2); }
            enc = Encoding.Default; return enc.GetString(b);
        }
        static void WriteText(string path, string text, Encoding enc)
        {
            var pre = enc.GetPreamble(); var body = enc.GetBytes(text);
            using (var f = new FileStream(path, FileMode.Create, FileAccess.Write)) { f.Write(pre, 0, pre.Length); f.Write(body, 0, body.Length); }
        }
        static Match IniKey(string text, string section, string key, out int bodyStart, string value = @"\d+")
        {
            bodyStart = -1;
            var h = Regex.Match(text, @"(?im)^\[" + Regex.Escape(section) + @"\][ \t]*\r?$");
            if (!h.Success) return Match.Empty;
            bodyStart = h.Index + h.Length;
            var next = Regex.Match(text.Substring(bodyStart), @"(?m)^\[");
            string body = next.Success ? text.Substring(bodyStart, next.Index) : text.Substring(bodyStart);
            var m = Regex.Match(body, @"(?im)^" + Regex.Escape(key) + @"[ \t]*=[ \t]*(" + value + ")");
            return m;
        }
        static int IniValue(string text, string section, string key)
        {
            int start; var m = IniKey(text, section, key, out start);
            int v; return m.Success && int.TryParse(m.Groups[1].Value, out v) ? v : -1;
        }
        // True = 1, False = 0, missing = -1.
        static int IniBool(string text, string section, string key)
        {
            int start; var m = IniKey(text, section, key, out start, BoolPattern);
            return !m.Success ? -1 : string.Equals(m.Groups[1].Value, "True", StringComparison.OrdinalIgnoreCase) ? 1 : 0;
        }
        static string IniSet(string text, string section, string key, string value, string pattern = @"\d+")
        {
            int start; var m = IniKey(text, section, key, out start, pattern);
            if (start < 0) return text;
            if (m.Success) { int at = start + m.Groups[1].Index; return text.Substring(0, at) + value + text.Substring(at + m.Groups[1].Length); }
            string nl = text.Contains("\r\n") ? "\r\n" : "\n";
            return text.Substring(0, start) + nl + key + "=" + value + text.Substring(start);
        }
        // Cryostasis' config.cfg: "@p.fluids = 1"
        static int AtValue(string text, string key)
        {
            var m = Regex.Match(text, @"(?m)^" + Regex.Escape(key) + @"[ \t]*=[ \t]*(\d+)");
            int v; return m.Success && int.TryParse(m.Groups[1].Value, out v) ? v : -1;
        }
        static string AtSet(string text, string key, string value)
        {
            var m = Regex.Match(text, @"(?m)^" + Regex.Escape(key) + @"[ \t]*=[ \t]*(\d+)");
            if (m.Success) return m.Groups[1].Value == value ? text : text.Substring(0, m.Groups[1].Index) + value + text.Substring(m.Groups[1].Index + m.Groups[1].Length);
            string nl = text.Contains("\r\n") ? "\r\n" : "\n";
            return text + (text.Length > 0 && !text.EndsWith("\n") ? nl : "") + key + " = " + value + nl;
        }
        static int CfgValue(string text, string key)
        {
            var m = Regex.Match(text, @"(?m)^" + Regex.Escape(key) + @"[ \t]+(\d+)");
            int v; return m.Success && int.TryParse(m.Groups[1].Value, out v) ? v : -1;
        }
        static string CfgSet(string text, string key, string value)
        {
            var m = Regex.Match(text, @"(?m)^" + Regex.Escape(key) + @"[ \t]+(\d+)");
            if (m.Success) return m.Groups[1].Value == value ? text : text.Substring(0, m.Groups[1].Index) + value + text.Substring(m.Groups[1].Index + m.Groups[1].Length);
            string nl = text.Contains("\r\n") ? "\r\n" : "\n";
            return text + (text.Length > 0 && !text.EndsWith("\n") ? nl : "") + key + " " + value + nl;
        }

        // " Found: PhysXCore 2.7.3.28, 4,146,456 bytes." - so a report of an unknown build says which one it is
        static string Found(string core)
        {
            try
            {
                var v = FileVersionInfo.GetVersionInfo(core);
                return string.Format(System.Globalization.CultureInfo.InvariantCulture, " Found: PhysXCore {0}.{1}.{2}.{3}, {4:N0} bytes.", v.FileMajorPart, v.FileMinorPart, v.FileBuildPart, v.FilePrivatePart, new FileInfo(core).Length);
            }
            catch (Exception) { return ""; }
        }

        static bool MatchesRuntime(string path, string expected)
        {
            using (var file = File.OpenRead(path))
            using (var hash = System.Security.Cryptography.SHA256.Create())
                return String.Equals(BitConverter.ToString(hash.ComputeHash(file)).Replace("-", ""),
                                     expected, StringComparison.OrdinalIgnoreCase);
        }

        static void CheckCore(GameInfo g)
        {
            g.CoreOk = false; g.RuntimeMissing = false;
            try
            {
                string local = Path.Combine(g.Dir, "PhysXCore.dll");
                if (g.Def.LocalCore)
                {
                    if (!File.Exists(local)) { g.CoreText = "PhysXCore.dll is missing from the game folder."; return; }
                    if (g.Def.Exe == "MetroLL.exe")
                    {
                        if (new FileInfo(local).Length != CoreLastLight || !MatchesRuntime(local, Runtime283.PX2_8_3_43_SHA))
                            g.CoreText = "This Last Light PhysX build is not supported (original game, not Redux)." + Found(local);
                        else if (!File.Exists(Path.Combine(g.Dir, "cudart32_41_22.dll")))
                            g.CoreText = "Last Light's bundled cudart32_41_22.dll is missing. Restore the game files first.";
                        else { g.CoreOk = true; g.CoreText = "Verified PhysX build: particle collision and cloth threading. UnhobbleX collision caching and UnhobbleX+ settled-particle sleep are available."; }
                        return;
                    }
                    if (g.Def.Exe == "AliceMadnessReturns.exe")
                    {
                        if (new FileInfo(local).Length == CoreAlice && Crc32(local) == CoreAliceCrc) { g.CoreOk = true; g.CoreText = "Verified PhysX build: particle collision and SPH threading. UnhobbleX+ offers an experimental black goo simulation."; }
                        else g.CoreText = "Unrecognized PhysXCore.dll build. UnhobbleX will leave this game untouched." + Found(local);
                        return;
                    }
                    if (g.Def.Exe == "TheBureau.exe")
                    {
                        if (new FileInfo(local).Length == CoreBureau && Crc32(local) == CoreBureauCrc) { g.CoreOk = true; g.CoreText = "PhysX 2.8.4.8 supported (new, little tested): particle collision, SPH and mesh-contact threading, and threaded APEX particle effects."; }
                        else g.CoreText = "Unrecognized PhysXCore.dll build. UnhobbleX will leave this game untouched." + Found(local);
                        return;
                    }
                    if (g.Def.Exe == "BorderlandsPreSequel.exe")
                    {
                        if (new FileInfo(local).Length == CorePreSequel && Crc32(local) == CorePreSequelCrc) { g.CoreOk = true; g.CoreText = "PhysX 2.8.4.6 supported (new, little tested): particle collision, SPH and mesh-contact threading."; }
                        else g.CoreText = "Unrecognized PhysXCore.dll build. UnhobbleX will leave this game untouched." + Found(local);
                        return;
                    }
                    if (g.Def.Exe == "BatmanAC.exe")
                    {
                        if (new FileInfo(local).Length == CoreArkhamCity && Crc32(local) == CoreArkhamCityCrc) { g.CoreOk = true; g.CoreText = "Verified PhysX build: particle collision, SPH and cloth threading. UnhobbleX+ offers an experimental smoke and cloth preview."; }
                        else g.CoreText = "Unrecognized PhysXCore.dll build. UnhobbleX will leave this game untouched." + Found(local);
                        return;
                    }
                    if (new FileInfo(local).Length == CoreBl2 && Crc32(local) == CoreBl2Crc) { g.CoreOk = true; g.CoreText = "PhysX build supported."; }
                    else g.CoreText = "This version of the game has a PhysX build UnhobbleX does not know: it will change nothing." + Found(local);
                    return;
                }
                if (g.Def.RuntimeVersion == "2.8.0")       // separately verified experimental collision hook
                {
                    string rt = RuntimeCore("2.8.0");
                    const string known = "Experimental support: UnhobbleX and UnhobbleX+ thread glass, debris and particle collisions. UnhobbleX Max adds extra action effects and no-clip flight.";
                    if (File.Exists(local))
                    {
                        if (new FileInfo(local).Length == CoreMirrorsBundled && Crc32(local) == CoreMirrorsBundledCrc) { g.CoreOk = true; g.CoreText = known; }
                        else g.CoreText = "Experimental. The PhysXCore.dll in the game folder is a build UnhobbleX does not know: no speed-up." + Found(local);
                    }
                    else if (rt == null) { g.RuntimeMissing = true; g.CoreText = "NVIDIA PhysX System Software (with the 2.8.0 runtime) is not installed; the game needs it."; }
                    else if (new FileInfo(rt).Length == CoreMirrors && Crc32(rt) == CoreMirrorsCrc) { g.CoreOk = true; g.CoreText = known; }
                    else g.CoreText = "Experimental. This PhysX 2.8.0 runtime is a build UnhobbleX does not know: no speed-up." + Found(rt);
                    return;
                }
                string pinned = PinnedCore(g);
                string core = File.Exists(local) ? local : File.Exists(pinned) ? pinned : RuntimeCore(g.Def.RuntimeVersion);
                if (core != pinned && WantsPin(g))
                { g.CoreOk = true; g.CoreText = "Install sets the game up with the PhysX " + Bundle(g).Core + " that came with it: " + Bundle(g).Support + "."; return; }
                if (core == null) { g.RuntimeMissing = true; g.CoreText = "NVIDIA PhysX System Software is not installed (the game needs it, on any graphics card)."; return; }
                long len = new FileInfo(core).Length;
                if (g.Def.RuntimeVersion == "2.7.3")
                {
                    uint crc = File.Exists(local) ? 0 : Crc32(core);
                    if (File.Exists(local)) g.CoreText = "The game folder has its own PhysXCore.dll, a build UnhobbleX does not know: no speed-up." + Found(local);
                    else if ((len == CoreCryo && crc == CoreCryoCrc) || (len == CoreCryo28 && crc == CoreCryo28Crc) || (len == CoreCryo57 && crc == CoreCryo57Crc) || (len == CoreCryo56 && crc == CoreCryo56Crc))
                    {
                        g.CoreOk = true;
                        g.CoreText = "PhysX " + (len == CoreCryo ? "2.7.3.50" : len == CoreCryo28 ? "2.7.3.28 (the one the demo installs)" : len == CoreCryo57 ? "2.7.3.57 (current NVIDIA PhysX 9.23)" : "2.7.3.56 (older NVIDIA PhysX, the same code as 2.7.3.57)")
                                   + " supported: particle collision, neighbour search and SPH passes threaded, exact helper speed-ups. Simulator checks passed; about 4.7x the frame rate in the demo (measured on 2.7.3.50).";
                    }
                    else g.CoreText = "This PhysX 2.7.3 runtime is a build UnhobbleX does not know: no speed-up." + Found(core) + " Supported: 2.7.3.50 (PhysX System Software 9.10.0513), 2.7.3.28 (the PhysX 8.11.18 that comes with the demo), 2.7.3.56 and 2.7.3.57 (PhysX 9.23).";
                    return;
                }
                if (g.Def.RuntimeVersion == "2.8.1")
                {
                    uint crc = Crc32(core);
                    if (len == CoreArkham && crc == CoreArkhamCrc)
                    { g.CoreOk = true; g.CoreText = "PhysX 2.8.1.51 supported: particle collision and cloth threading, with in-game cloth gains measured. UnhobbleX+ offers an experimental adaptive cloth budget."; }
                    else if (len == CoreArkham33 && crc == CoreArkham33Crc)
                    { g.CoreOk = true; g.CoreText = "PhysX 2.8.1.33 (the one that comes with the game) supported: particle collision and cloth threading. UnhobbleX+ offers an experimental adaptive cloth budget."; }
                    else if (len == CoreArkham58 && crc == CoreArkham58Crc)
                    { g.CoreOk = true; g.CoreText = "PhysX 2.8.1.58 (current NVIDIA PhysX 9.23) partly supported: particle collision threaded. Cloth stays single-threaded and the UnhobbleX+ cloth preview is not available on this build."; }
                    else g.CoreText = "This PhysX 2.8.1 core is a build UnhobbleX does not know: no speed-up." + Found(core) + " Supported: 2.8.1.51 (PhysX System Software 9.10.0513), 2.8.1.33 (the PhysX 9.09.0814 that comes with the game) and 2.8.1.58 (PhysX 9.23, collision only).";
                    return;
                }
                if (len == Core283Old && MatchesRuntime(core, Runtime283.PX2_8_3_37_SHA)) { g.CoreOk = true; g.CoreText = g.Def.Cloth ? "PhysX build supported: particles and cloth." : "PhysX build supported."; }
                else if ((len == Core283New && MatchesRuntime(core, Runtime283.PX2_8_3_46_SHA)) ||
                         (len == Runtime283.PX2_8_3_46_4793792_SIZE && MatchesRuntime(core, Runtime283.PX2_8_3_46_4793792_SHA))) { g.CoreOk = true; g.CoreText = g.Def.Cloth ? "PhysX build supported: particles (cloth stays single-threaded on this build)." : "PhysX build supported."; }
                else if (len == Core283Metro && MatchesRuntime(core, Runtime283.PX2_8_3_31_SHA)) { g.CoreOk = true; g.CoreText = g.Def.Cloth ? "PhysX 2.8.3.31 supported: particles (cloth stays single-threaded on this build)." : "PhysX 2.8.3.31 (the one that comes with Metro 2033) supported. Simulator checks passed, and the built-in benchmark runs on it with UnhobbleX working."; }
                else g.CoreText = "The installed PhysX 2.8.3 runtime is a build UnhobbleX does not know: it will change nothing." + Found(core);
            }
            catch (Exception ex) { g.CoreText = "Could not check the PhysX build: " + ex.Message; }
            finally { if (!g.Def.LocalCore && File.Exists(PinnedCore(g)) && !File.Exists(Path.Combine(g.Dir, "PhysXCore.dll"))) g.CoreText = "Runs on the PhysX that came with the game. " + g.CoreText; }
        }

        static string Backup(GameInfo g)
        {
            foreach (var n in new[] { "PhysXLoader.dll.orig", "PhysXLoader.dll.orig_bl2" }) { string p = Path.Combine(g.LoaderDir, n); if (File.Exists(p)) return p; }
            return null;
        }

        static bool AddedLoader(GameInfo g)
        {
            return g.Def.SystemLoader && File.Exists(Path.Combine(g.LoaderDir, AddedLoaderMarker));
        }

        // ---------------------------------------------------------------- the game's own PhysX
        static string PinnedCore(GameInfo g) { return Path.Combine(g.LoaderDir, PinnedDir, "v" + g.Def.RuntimeVersion, "PhysXCore.dll"); }

        // the known installer that came with the game, if it is there
        static BundledPhysX Bundle(GameInfo g)
        {
            if (g.Def.Bundled == null || g.Dir == null) return null;
            try
            {
                var f = new FileInfo(Path.GetFullPath(Path.Combine(g.Dir, g.Def.Bundled)));
                if (f.Exists) foreach (var b in Bundles) if (b.Size == f.Length) return b;
            }
            catch (Exception) { }
            return null;
        }

        // unpack the game's own core whenever UnhobbleX supports it and the game does not carry a PhysXCore.dll of its own next to the loader (that one
        // would win): every player then runs the same core, whatever PhysX System Software is installed.  GPU PhysX is unaffected: with the NVIDIA setting
        // on GPU the loader takes NVIDIA's runtime build first (physx_loader.c, runtime_first), since the shipped 2009/2010 builds do nothing on current cards.
        static bool WantsPin(GameInfo g) { var b = Bundle(g); return b != null && b.Support != null && !File.Exists(Path.Combine(g.Dir, "PhysXCore.dll")); }

        static bool BundledCoreMatches(BundledPhysX b, string core)
        {
            if (core == null || !File.Exists(core) || new FileInfo(core).Length != b.CoreSize) return false;
            if (b.CoreSize == Core283Metro) return MatchesRuntime(core, Runtime283.PX2_8_3_31_SHA);
            if (b.CoreSize == Core283Old) return MatchesRuntime(core, Runtime283.PX2_8_3_37_SHA);
            return Crc32(core) == b.CoreCrc;
        }
        static bool PinnedCurrent(GameInfo g)
        {
            var b = Bundle(g); string core = PinnedCore(g);
            try { return b != null && BundledCoreMatches(b, core) && File.Exists(Path.Combine(Path.GetDirectoryName(core), "PhysXCooking.dll")); }
            catch (Exception) { return false; }
        }

        // Unpacks the core, its cooking library and its CUDA runtime DLL from the game's PhysX installer with an administrative install (msiexec /a only
        // copies the files out: nothing is installed or registered, no administrator rights needed).
        static void Pin(GameInfo g)
        {
            var b = Bundle(g); string src = Path.GetFullPath(Path.Combine(g.Dir, g.Def.Bundled));
            string tmp = Path.Combine(Path.GetTempPath(), "UnhobbleX_PhysX_" + Guid.NewGuid().ToString("N"));
            string dest = Path.GetDirectoryName(PinnedCore(g)), fresh = dest + ".new";
            Directory.CreateDirectory(tmp);
            try
            {
                string msi = src;
                if (b.MsiAt > 0)
                {
                    msi = Path.Combine(tmp, "physx.msi");
                    using (var i = new FileStream(src, FileMode.Open, FileAccess.Read, FileShare.Read)) using (var o = File.Create(msi))
                    {
                        i.Position = b.MsiAt; var buf = new byte[1 << 16]; long left = b.MsiLen;
                        while (left > 0) { int n = i.Read(buf, 0, (int)Math.Min(buf.Length, left)); if (n <= 0) throw new EndOfStreamException(); o.Write(buf, 0, n); left -= n; }
                    }
                }
                string x = Path.Combine(tmp, "x");
                var psi = new ProcessStartInfo(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.System), "msiexec.exe"), "/a \"" + msi + "\" /qn TARGETDIR=\"" + x + "\"") { UseShellExecute = false, CreateNoWindow = true };
                using (var p = Process.Start(psi))
                {
                    if (!p.WaitForExit(180000)) { try { p.Kill(); } catch (Exception) { } throw new TimeoutException("Unpacking the installer took too long."); }
                    if (p.ExitCode == 1618) throw new InvalidOperationException("Another installation is running. Wait for it to finish and press Update.");
                    if (p.ExitCode != 0) throw new InvalidOperationException("Windows Installer could not unpack it (error " + p.ExitCode + ").");
                }
                string core = null;
                foreach (var c in Directory.GetFiles(x, "PhysXCore.dll", SearchOption.AllDirectories))
                    if (string.Equals(Path.GetFileName(Path.GetDirectoryName(c)), "v" + g.Def.RuntimeVersion, StringComparison.OrdinalIgnoreCase)) { core = c; break; }
                if (!BundledCoreMatches(b, core)) throw new InvalidDataException("The installer does not hold the expected PhysX " + b.Core + " core.");
                if (Directory.Exists(fresh)) Directory.Delete(fresh, true);
                Directory.CreateDirectory(fresh);
                File.Copy(core, Path.Combine(fresh, "PhysXCore.dll"));
                File.Copy(Path.Combine(Path.GetDirectoryName(core), "PhysXCooking.dll"), Path.Combine(fresh, "PhysXCooking.dll"));
                foreach (var c in Directory.GetFiles(x, "*cudart*.dll", SearchOption.AllDirectories))      // cudart32_30_9.dll or physxcudart_20.dll, which the core imports
                {
                    string n = Path.GetFileName(c);
                    if (n.IndexOf("64", StringComparison.Ordinal) < 0 && !File.Exists(Path.Combine(fresh, n))) File.Copy(c, Path.Combine(fresh, n));
                }
                if (Directory.Exists(dest)) Directory.Delete(dest, true);
                Directory.Move(fresh, dest);
            }
            catch (UnauthorizedAccessException) { throw; }
            catch (Exception ex) { throw new InvalidOperationException("UnhobbleX is installed, but the PhysX " + b.Core + " that came with " + g.Def.Name + " could not be unpacked: " + ex.Message, ex); }
            finally { try { Directory.Delete(tmp, true); } catch (Exception) { } try { if (Directory.Exists(fresh)) Directory.Delete(fresh, true); } catch (Exception) { } }
        }

        // ---------------------------------------------------------------- install / remove (throw on failure)
        static void WriteLoader(string path, byte[] bytes)
        {
            if (File.Exists(path) && Same(File.ReadAllBytes(path), bytes)) return;
            string token = Guid.NewGuid().ToString("N");
            string staged = path + ".unhobblex-new-" + token, retired = path + ".unhobblex-retired-" + token;
            bool moved = false;
            try {
                File.WriteAllBytes(staged, bytes);
                if (!Same(File.ReadAllBytes(staged), bytes)) throw new IOException("Staged loader verification failed.");
                // An exited process can retain an image mapping that prevents
                // overwriting the DLL but permits renaming it. Keep that image
                // intact and put the complete new file at the original path.
                if (File.Exists(path)) { File.Move(path, retired); moved = true; }
                try { File.Move(staged, path); }
                catch {
                    if (moved) {
                        try { File.Move(retired, path); moved = false; }
                        catch (Exception restore) { throw new IOException("Loader replacement could not finish. The previous loader is preserved at " + retired + ". Restore it to " + path + ".", restore); }
                    }
                    throw;
                }
            } catch (IOException ex) {
                throw new IOException("Could not replace " + path + ". A leftover process can lock a DLL even after the game has closed. If retrying fails, restart Windows. " + ex.Message, ex);
            } finally {
                try { if (File.Exists(staged)) File.Delete(staged); } catch (IOException) {} catch (UnauthorizedAccessException) {}
            }
            // Discard the retired copy if Windows permits; otherwise leave it
            // intact. This never replaces the permanent original-game .orig backup.
            if (moved) { try { File.Delete(retired); } catch (IOException) {} catch (UnauthorizedAccessException) {} }
        }
        public static void Install(GameInfo g)
        {
            byte[] ours = OurLoader();
            if (ours == null) throw new InvalidOperationException("This build of the panel does not contain the loader. Put PhysXLoader.dll (from the UnhobbleX download) next to this program.");
            Inspect(g);
            if (g.Running) throw new InvalidOperationException(g.Def.Name + " is running. Close the game first.");
            if (!File.Exists(g.LoaderPath))
            {
                if (!g.Def.SystemLoader) throw new FileNotFoundException("The game's PhysXLoader.dll is missing.", g.LoaderPath);
                if (Backup(g) == null) File.WriteAllText(Path.Combine(g.LoaderDir, AddedLoaderMarker), "No loader was present beside the game's executable. Remove deletes only UnhobbleX's local loader.\r\n");
            }
            else if (g.State == LoaderState.Original)
            {
                string kept = Backup(g);
                if (kept == null) File.Copy(g.LoaderPath, Path.Combine(g.LoaderDir, "PhysXLoader.dll.orig"));
                else if (!Same(File.ReadAllBytes(kept), File.ReadAllBytes(g.LoaderPath)))
                {
                    // The game's own loader is not the one saved earlier (the game was updated, or its files were replaced after UnhobbleX was set up): the file
                    // in place now is the one Remove has to put back. The earlier copy stays beside it once as <backup>.previous.
                    string previous = kept + ".previous";
                    if (!File.Exists(previous)) File.Copy(kept, previous);
                    File.Copy(g.LoaderPath, kept, true);
                }
            }
            WriteLoader(g.LoaderPath, ours);
            string par = Path.Combine(g.LoaderDir, "physx_par.txt");
            if (!File.Exists(par)) File.WriteAllText(par, DefaultThreads(g.Def).ToString());   // keep the user's own startup default
            if (WantsPin(g)) { if (!PinnedCurrent(g)) Pin(g); }
            else { string pin = Path.Combine(g.LoaderDir, PinnedDir); if (Directory.Exists(pin)) Directory.Delete(pin, true); }   // e.g. a fully supported runtime was installed since
            try { ShortcutSettings.CopyTo(g.LoaderDir); } catch (IOException) { } catch (UnauthorizedAccessException) { }   // the loader reads custom keys from its own folder
            try { OwnEffectsSwitch.CopyTo(g.LoaderDir); } catch (IOException) { } catch (UnauthorizedAccessException) { }
            Inspect(g);
        }

        // withoutOriginal: the user chose "Remove anyway" for a game whose original loader was never kept. Our loader is deleted and the game
        // has no PhysXLoader.dll until Steam verifies its files or it is reinstalled; the panel tells the user so.
        public static void Remove(GameInfo g, bool withoutOriginal = false)
        {
            Inspect(g);
            if (g.Running) throw new InvalidOperationException(g.Def.Name + " is running. Close the game first.");
            if (g.State != LoaderState.Original)       // otherwise the game's own loader is already back (Steam Verify, a reinstall): only our other files are left
            {
                string from = Backup(g);
                if (from != null) File.Copy(from, g.LoaderPath, true);
                else if (AddedLoader(g) || withoutOriginal) File.Delete(g.LoaderPath); // Inspect confirmed this is our loader
                else throw new NoBackupException("There is no backup of the game's original PhysXLoader.dll in this folder.");
            }
            if (AddedLoader(g)) File.Delete(Path.Combine(g.LoaderDir, AddedLoaderMarker));
            foreach (var n in new[] { "physx_par.txt", "unhobblex_fps.txt", "physx_processor.txt", "physx_loader.log", "unhobblex_working.txt", ShortcutSettings.GameCopyName, OwnEffectsSwitch.GameCopyName, MainForm.SceneRunMarker }) { string p = Path.Combine(g.LoaderDir, n); if (File.Exists(p)) File.Delete(p); }
            if (g.Def.LoaderSub != null)     // until 2026-12-17 the shortcut and own-effects copies went to the game folder above Alice's PhysXLocal
                foreach (var n in new[] { ShortcutSettings.GameCopyName, OwnEffectsSwitch.GameCopyName }) { string p = Path.Combine(g.Dir, n); if (File.Exists(p)) File.Delete(p); }
            string pin = Path.Combine(g.LoaderDir, PinnedDir); if (Directory.Exists(pin)) Directory.Delete(pin, true);   // only our own loader looks there
            if (g.Def.InitWindowed && File.Exists(Path.Combine(g.Dir, WindowedState))) SetWindowed(g, false, 0, 0);       // windowed mode set here goes back too
            if (g.Def.LargeAddressSwitch && File.Exists(ExePath(g) + LargeAddressBackup)) SetLargeAddress(g, false);         // and the exe, when the 4 GB flag was set here
            Inspect(g);
        }
    }

    // Discovery is disk/process work. Share a short-lived snapshot between the
    // two pages, on workers only; never let tab activation wait for this lock.
    static class GameDiscovery
    {
        internal sealed class Snapshot { public List<GameInfo> Games; public bool HasNvidia; public bool? PhysXOnGpu; }
        static readonly object gate=new object();
        static Snapshot cached; static long stamp; static int generation,cachedGeneration;
        public static void Start(BackgroundWorker worker,object request)
        {
            // Application.Run normally supplies this context. Explicitly keep
            // completion on the UI thread for embedded and pre-show callers too.
            var previous=System.Threading.SynchronizationContext.Current;
            if(previous is WindowsFormsSynchronizationContext) {worker.RunWorkerAsync(request);return;}
            System.Threading.SynchronizationContext.SetSynchronizationContext(new WindowsFormsSynchronizationContext());
            try {worker.RunWorkerAsync(request);}
            finally {System.Threading.SynchronizationContext.SetSynchronizationContext(previous);}
        }
        public static void Invalidate() {System.Threading.Interlocked.Increment(ref generation);}
        static GameInfo Copy(GameInfo g) {return new GameInfo {Def=g.Def,Dir=g.Dir,Steam=g.Steam,Store=g.Store,State=g.State,HasBackup=g.HasBackup,Running=g.Running,CoreOk=g.CoreOk,RuntimeMissing=g.RuntimeMissing,SetupIncomplete=g.SetupIncomplete,CoreText=g.CoreText,Partial=g.Partial,Effects=g.Effects,ShaderModel=g.ShaderModel,Windowed=g.Windowed,LargeAddress=g.LargeAddress,PatchFps=g.PatchFps,Working=g.Working,LastRunNoWork=g.LastRunNoWork};}
        public static Snapshot Read(bool force)
        {
            lock(gate) {
                int version=System.Threading.Interlocked.CompareExchange(ref generation,0,0);
                long now=Stopwatch.GetTimestamp();
                if(force || cached==null || cachedGeneration!=version || now-stamp>5*Stopwatch.Frequency) {
                    cached=new Snapshot {Games=Installer.FindGames(),HasNvidia=Installer.HasNvidiaGpu(),PhysXOnGpu=Installer.PhysXOnGpu()};
                    try {ShortcutSettings.SyncGames(cached.Games);} catch(Exception) {}
                    try {OwnEffectsSwitch.SyncGames(cached.Games);} catch(Exception) {}   // copies only what changed; games set up before a shortcut change catch up here
                    cachedGeneration=version;stamp=Stopwatch.GetTimestamp();
                }
                var games=new List<GameInfo>();foreach(var game in cached.Games)games.Add(Copy(game));
                return new Snapshot {Games=games,HasNvidia=cached.HasNvidia,PhysXOnGpu=cached.PhysXOnGpu};
            }
        }
        public static bool Same(List<GameInfo> a,List<GameInfo> b)
        {
            if(a.Count!=b.Count)return false;
            for(int i=0;i<a.Count;++i) {
                var x=a[i];var y=b[i];
                if(x.Def!=y.Def || x.Dir!=y.Dir || x.Steam!=y.Steam || x.Store!=y.Store || x.State!=y.State || x.HasBackup!=y.HasBackup || x.Running!=y.Running || x.CoreOk!=y.CoreOk || x.RuntimeMissing!=y.RuntimeMissing || x.SetupIncomplete!=y.SetupIncomplete || x.CoreText!=y.CoreText || x.Effects!=y.Effects || x.ShaderModel!=y.ShaderModel || x.Windowed!=y.Windowed || x.LargeAddress!=y.LargeAddress || x.PatchFps!=y.PatchFps || x.Working!=y.Working || x.LastRunNoWork!=y.LastRunNoWork)return false;
            }
            return true;
        }
    }

    // ------------------------------------------------------------------------------------------------ progress
    // Shown at the top of "Your games" while it changes game files: what it is doing, a bar, and for more than one game a list with each
    // game's state (done, working, waiting, failed). It paints itself, so it stays readable while the rest of the page is disabled, and a
    // timer turns the spinner and sweeps the bar so a step that takes a few seconds still looks alive.
    sealed class ProgressCard : Control
    {
        public enum StepState { Waiting, Working, Done, Failed }
        public sealed class Step { public string Verb, Name; public StepState State; }
        public string Title = "", Detail = "", Note = "";
        public List<Step> Steps = new List<Step>();
        public Font TitleFont, TextFont, SmallFont;
        public bool Active { get; private set; }
        readonly Timer timer = new Timer { Interval = 40 };
        int phase;
        float s = 1f;
        static readonly Color Back = Color.FromArgb(246, 248, 251), Border = Color.FromArgb(222, 227, 234), Track = Color.FromArgb(226, 230, 236),
                              Fill = Color.FromArgb(30, 132, 73), Accent = Color.FromArgb(40, 100, 180), Ink = Color.FromArgb(28, 34, 44),
                              Dim = Color.FromArgb(105, 112, 124), Bad = Color.FromArgb(190, 40, 40);
        const TextFormatFlags Line = TextFormatFlags.Left | TextFormatFlags.VerticalCenter | TextFormatFlags.NoPadding | TextFormatFlags.NoPrefix | TextFormatFlags.EndEllipsis | TextFormatFlags.SingleLine;

        public ProgressCard()
        {
            SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer | ControlStyles.ResizeRedraw, true);
            SetStyle(ControlStyles.Selectable, false); TabStop = false; Visible = false;
            AccessibleRole = AccessibleRole.ProgressBar;
            timer.Tick += delegate { phase++; Invalidate(); };
        }
        public void Begin(string title, string detail, string note, List<Step> steps)
        {
            Title = title ?? ""; Detail = detail ?? ""; Note = note ?? ""; Steps = steps ?? new List<Step>(); phase = 0;
            Active = true; Visible = true; timer.Start(); Changed();
        }
        public void End() { timer.Stop(); Active = false; Visible = false; }
        public void Set(int index, StepState state) { if (index >= 0 && index < Steps.Count) { Steps[index].State = state; Changed(); } }
        public void SetDetail(string detail) { Detail = detail ?? ""; Changed(); }
        void Changed() { AccessibleName = Title; AccessibleDescription = Current() + (Steps.Count > 1 ? " (" + Count() + ")" : ""); Invalidate(); }

        public int Finished { get { return Steps.FindAll(x => x.State == StepState.Done || x.State == StepState.Failed).Count; } }
        // The line under the bar: the game being worked on, or what the whole operation does.
        public string Current()
        {
            var working = Steps.Find(x => x.State == StepState.Working);
            return working != null && Steps.Count > 1 ? working.Verb + " " + working.Name + " …" : Detail;
        }
        string Count()
        {
            int failed = Steps.FindAll(x => x.State == StepState.Failed).Count;
            return Finished + " of " + Steps.Count + (failed > 0 ? " · " + failed + " failed" : "");
        }

        int P(float v) { return (int)Math.Round(v * s); }
        public int Measure(int width) { using (var g = CreateGraphics()) { s = g.DpiX / 96f; return Lay(null, width); } }
        protected override void OnPaint(PaintEventArgs e)
        {
            var g = e.Graphics; g.Clear(Back);
            using (var pen = new Pen(Border)) g.DrawRectangle(pen, 0, 0, Width - 1, Height - 1);
            if (TitleFont == null) return;
            g.SmoothingMode = System.Drawing.Drawing2D.SmoothingMode.AntiAlias;
            Lay(g, Width);
        }
        protected override void Dispose(bool disposing) { if (disposing) timer.Dispose(); base.Dispose(disposing); }

        // Lays the card out for `width` and, given a Graphics, paints it; returns the height. One walk for both keeps them in step.
        int Lay(Graphics g, int width)
        {
            if (TitleFont == null) return 0;
            int pad = P(16), inner = Math.Max(P(80), width - 2 * pad), y = pad;
            // title line: spinner, title, and "3 of 9 done" on the right
            int titleH = Math.Max(P(22), TextRenderer.MeasureText("Ag", TitleFont).Height), spin = P(18);
            string count = Steps.Count > 1 ? Count() : "";
            int countW = count.Length > 0 ? TextRenderer.MeasureText(count, TextFont).Width + P(4) : 0;
            if (g != null)
            {
                Spinner(g, new Rectangle(pad, y + (titleH - spin) / 2, spin, spin), P(2.5f));
                TextRenderer.DrawText(g, Title, TitleFont, new Rectangle(pad + spin + P(10), y, inner - spin - P(10) - countW - P(8), titleH), Ink, Line);
                if (countW > 0) TextRenderer.DrawText(g, count, TextFont, new Rectangle(pad + inner - countW, y, countW, titleH), Dim, Line | TextFormatFlags.Right);
            }
            y += titleH + P(10);
            // the bar: done games filled in, the current one's share swept; one step sweeps the whole bar
            int barH = P(8);
            if (g != null) Bar(g, new Rectangle(pad, y, inner, barH));
            y += barH + P(10);
            int textH = TextRenderer.MeasureText("Ag", TextFont).Height;
            if (g != null) TextRenderer.DrawText(g, Current(), TextFont, new Rectangle(pad, y, inner, textH), Ink, Line);
            y += textH;
            if (Steps.Count > 1)
            {
                y += P(10);
                int widest = 0; foreach (var step in Steps) widest = Math.Max(widest, TextRenderer.MeasureText(step.Name, TextFont).Width);
                int cellW = Math.Min(inner, Math.Max(P(180), widest + P(36))), cols = Math.Max(1, inner / cellW), cellH = Math.Max(P(24), textH + P(4));
                cellW = inner / cols;
                for (int i = 0; i < Steps.Count; i++)
                {
                    int cx = pad + (i % cols) * cellW, cy = y + (i / cols) * cellH;
                    if (g != null) Cell(g, Steps[i], new Rectangle(cx, cy, cellW - P(8), cellH));
                }
                y += ((Steps.Count + cols - 1) / cols) * cellH;
            }
            if (Note.Length > 0)
            {
                y += P(8);
                int noteH = TextRenderer.MeasureText(Note, SmallFont, new Size(inner, int.MaxValue), TextFormatFlags.WordBreak | TextFormatFlags.NoPrefix | TextFormatFlags.NoPadding).Height;
                if (g != null) TextRenderer.DrawText(g, Note, SmallFont, new Rectangle(pad, y, inner, noteH), Dim, TextFormatFlags.WordBreak | TextFormatFlags.NoPrefix | TextFormatFlags.NoPadding);
                y += noteH;
            }
            return y + pad;
        }
        void Spinner(Graphics g, Rectangle r, float thickness)
        {
            using (var track = new Pen(Track, thickness)) g.DrawEllipse(track, r);
            using (var arc = new Pen(Accent, thickness) { StartCap = System.Drawing.Drawing2D.LineCap.Round, EndCap = System.Drawing.Drawing2D.LineCap.Round })
                g.DrawArc(arc, r, (phase * 14) % 360, 100);
        }
        static System.Drawing.Drawing2D.GraphicsPath Pill(RectangleF r)
        {
            var path = new System.Drawing.Drawing2D.GraphicsPath(); float d = Math.Min(r.Height, r.Width);
            if (d <= 0) return path;
            path.AddArc(r.X, r.Y, d, d, 90, 180); path.AddArc(r.Right - d, r.Y, d, d, 270, 180); path.CloseFigure();
            return path;
        }
        void Bar(Graphics g, Rectangle r)
        {
            using (var path = Pill(r)) using (var track = new SolidBrush(Track)) g.FillPath(track, path);
            int total = Math.Max(1, Steps.Count);
            float done = Steps.Count > 1 ? r.Width * Finished / (float)total : 0, slot = Steps.Count > 1 ? r.Width / (float)total : r.Width;
            if (done > 0) using (var path = Pill(new RectangleF(r.X, r.Y, Math.Max(done, r.Height), r.Height))) using (var fill = new SolidBrush(Fill)) g.FillPath(fill, path);
            if (Finished >= total && Steps.Count > 1) return;
            // a soft band that runs through the current step's share of the bar
            float band = Math.Max(P(36), slot * 0.4f), travel = slot + band, at = (phase % 40) / 40f * travel - band;     // one pass every 1.6 s
            var state = g.Save();
            using (var clip = Pill(r)) g.SetClip(clip);
            g.IntersectClip(new RectangleF(r.X + done, r.Y, slot, r.Height));
            using (var sweep = new SolidBrush(Color.FromArgb(150, Fill))) g.FillRectangle(sweep, r.X + done + at, r.Y, band, r.Height);
            g.Restore(state);
        }
        void Cell(Graphics g, Step step, Rectangle r)
        {
            int mark = P(14), my = r.Y + (r.Height - mark) / 2;
            var markRect = new Rectangle(r.X + P(1), my, mark, mark);
            Color text = Ink;
            switch (step.State)
            {
                case StepState.Working: Spinner(g, markRect, P(2f)); break;
                case StepState.Waiting: using (var pen = new Pen(Color.FromArgb(176, 184, 196), P(1.5f))) g.DrawEllipse(pen, markRect); text = Dim; break;
                case StepState.Done:
                    using (var brush = new SolidBrush(Fill)) g.FillEllipse(brush, markRect);
                    using (var pen = new Pen(Color.White, P(1.8f)) { StartCap = System.Drawing.Drawing2D.LineCap.Round, EndCap = System.Drawing.Drawing2D.LineCap.Round, LineJoin = System.Drawing.Drawing2D.LineJoin.Round })
                        g.DrawLines(pen, new[] { new PointF(markRect.X + mark * 0.28f, markRect.Y + mark * 0.52f), new PointF(markRect.X + mark * 0.44f, markRect.Y + mark * 0.68f), new PointF(markRect.X + mark * 0.73f, markRect.Y + mark * 0.35f) });
                    break;
                case StepState.Failed:
                    using (var brush = new SolidBrush(Bad)) g.FillEllipse(brush, markRect);
                    using (var pen = new Pen(Color.White, P(1.8f)) { StartCap = System.Drawing.Drawing2D.LineCap.Round, EndCap = System.Drawing.Drawing2D.LineCap.Round })
                    {
                        float a = mark * 0.32f, b = mark * 0.68f;
                        g.DrawLine(pen, markRect.X + a, markRect.Y + a, markRect.X + b, markRect.Y + b); g.DrawLine(pen, markRect.X + b, markRect.Y + a, markRect.X + a, markRect.Y + b);
                    }
                    text = Bad; break;
            }
            TextRenderer.DrawText(g, step.Name, TextFont, new Rectangle(r.X + mark + P(10), r.Y, Math.Max(0, r.Width - mark - P(10)), r.Height), text, Line);
        }
    }

    // ------------------------------------------------------------------------------------------------ embedded page
    // "Your games": one row per game UnhobbleX is set up in (status in plain words, Play, a ••• menu), a banner for supported games found but not set up yet,
    // one button that sets up / updates everything at once, and a banner for checking the NVIDIA CPU/GPU selection.
    // A small on/off switch with a label, used for the power user view.
    sealed class ViewSwitch : Control
    {
        public bool On;
        public event EventHandler Toggled;
        float scale = 1f; bool hot;
        public ViewSwitch(string label)
        {
            SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer | ControlStyles.ResizeRedraw | ControlStyles.Selectable, true);
            TabStop = true; Cursor = Cursors.Hand; Font = new Font("Segoe UI", 9.5f); Text = label;
            AccessibleRole = AccessibleRole.CheckButton; AccessibleName = Text;
        }
        public int Measure()
        {
            using (var g = CreateGraphics()) scale = g.DpiX / 96f;
            return (int)(44 * scale) + TextRenderer.MeasureText(Text, Font, new Size(int.MaxValue, int.MaxValue), TextFormatFlags.NoPadding).Width + (int)(6 * scale);
        }
        protected override void OnPaint(PaintEventArgs e)
        {
            var g = e.Graphics; g.SmoothingMode = System.Drawing.Drawing2D.SmoothingMode.AntiAlias; g.Clear(Parent != null ? Parent.BackColor : Color.White);
            int tw = (int)(34 * scale), th = (int)(18 * scale), ty = (Height - th) / 2;
            using (var path = new System.Drawing.Drawing2D.GraphicsPath())
            {
                path.AddArc(0, ty, th, th, 90, 180); path.AddArc(tw - th, ty, th, th, 270, 180); path.CloseFigure();
                using (var fill = new SolidBrush(On ? Color.FromArgb(40, 100, 180) : Color.FromArgb(176, 184, 196))) g.FillPath(fill, path);
            }
            int knob = th - (int)(4 * scale), kx = On ? tw - knob - (int)(2 * scale) : (int)(2 * scale);
            g.FillEllipse(Brushes.White, kx, ty + (int)(2 * scale), knob, knob);
            var textArea = new Rectangle(tw + (int)(10 * scale), 0, Width - tw - (int)(10 * scale), Height);
            TextRenderer.DrawText(g, Text, Font, textArea, hot || Focused ? Color.FromArgb(28, 34, 44) : Color.FromArgb(70, 80, 94), TextFormatFlags.Left | TextFormatFlags.VerticalCenter | TextFormatFlags.NoPadding | TextFormatFlags.NoPrefix);
            if (Focused) ControlPaint.DrawFocusRectangle(g, new Rectangle(0, 0, Width, Height));
        }
        protected override void OnMouseEnter(EventArgs e) { hot = true; Invalidate(); base.OnMouseEnter(e); }
        protected override void OnMouseLeave(EventArgs e) { hot = false; Invalidate(); base.OnMouseLeave(e); }
        protected override void OnGotFocus(EventArgs e) { Invalidate(); base.OnGotFocus(e); }
        protected override void OnLostFocus(EventArgs e) { Invalidate(); base.OnLostFocus(e); }
        protected override void OnClick(EventArgs e) { base.OnClick(e); Flip(); }
        protected override bool IsInputKey(Keys key) { return key == Keys.Space || base.IsInputKey(key); }
        protected override void OnKeyDown(KeyEventArgs e) { if (e.KeyCode == Keys.Space || e.KeyCode == Keys.Enter) { e.Handled = true; Flip(); } base.OnKeyDown(e); }
        void Flip() { On = !On; Invalidate(); if (Toggled != null) Toggled(this, EventArgs.Empty); }
    }

    class GamesView : UserControl
    {
        sealed class BufferedPanel : Panel
        {
            public BufferedPanel() { DoubleBuffered = true; ResizeRedraw = true; }
        }
        readonly Panel content = new BufferedPanel();
        readonly ReadableToolTip tips = new ReadableToolTip { AutoPopDelay = 15000, InitialDelay = 450, ReshowDelay = 100, ShowAlways = true };
        ToolStripDropDown statusPopup;
        ToolStripDropDown statusHelpPopup;
        readonly Timer statusPopupTimer = new Timer { Interval = 10000 };
        List<GameInfo> games = new List<GameInfo>(); readonly List<GameInfo> extra = new List<GameInfo>();
        int extraAtScanStart;
        readonly Font titleFont = new Font("Segoe UI", 20f, FontStyle.Bold), subFont = new Font("Segoe UI", 11f), nameFont = new Font("Segoe UI", 11.5f, FontStyle.Bold),
                      statusFont = new Font("Segoe UI", 10.5f), buttonFont = new Font("Segoe UI", 10f, FontStyle.Bold), smallFont = new Font("Segoe UI", 9f);
        bool building, hasNvidia, scanAgain, scanned; volatile bool closing; bool? onGpu;
        string message = ""; Color messageColor;
        readonly ResizeLayoutScheduler resizeLayout;
        readonly BackgroundWorker discovery = new BackgroundWorker();
        readonly BackgroundWorker iconWorker = new BackgroundWorker();
        sealed class IconRequest { public string Path; public int Pixels; }
        readonly List<IconRequest> pendingIcons = new List<IconRequest>();
        internal static Func<string,int,Bitmap> IconLoaderOverride = null;
        readonly BackgroundWorker operation = new BackgroundWorker { WorkerReportsProgress = true };
        bool operationBusy;
        OperationRequest activeOperation;
        public bool IsBusy { get { return operationBusy; } }
        public event EventHandler OperationStateChanged;
        readonly ProgressCard progress = new ProgressCard();
        sealed class StepReport { public int Index; public ProgressCard.StepState State; }
        static void Report(BackgroundWorker worker, int index, ProgressCard.StepState state) { worker.ReportProgress(0, new StepReport { Index = index, State = state }); }
        sealed class OperationRequest
        {
            public GameInfo Game;
            public Action<BackgroundWorker, OperationRequest> Run;
            public string Title, Detail, Note;         // the progress card: what is being done, the line under its bar, and a reminder
            public List<ProgressCard.Step> Steps;      // one per game; the worker reports each one's state (Report)
            public string Message;
            public Color Color;
            public List<GameInfo> NoBackup;   // Remove all: games whose original loader is not kept here; offered a repair when it finishes
            public Action Done;               // runs on the UI thread after a successful operation's message
        }
        sealed class ScanRequest { public bool Force; public GameInfo[] Extra; }
        readonly Dictionary<string, Bitmap> icons = new Dictionary<string, Bitmap>(StringComparer.OrdinalIgnoreCase);
        float s = 1f;
        static readonly Color Good = Color.FromArgb(30, 132, 73), Warn = Color.FromArgb(176, 96, 0), Bad = Color.FromArgb(190, 40, 40), Info = Color.FromArgb(40, 100, 180),
                              Dim = Color.FromArgb(105, 112, 124), Line = Color.FromArgb(226, 230, 236), Ink = Color.FromArgb(28, 34, 44);

        public GamesView()
        {
            Text = "UnhobbleX · Games"; Font = smallFont; AutoScaleMode = AutoScaleMode.None;
            BackColor = Color.White; ForeColor = Ink; AutoScroll = true; DoubleBuffered = true;
            using (var g = CreateGraphics()) s = g.DpiX / 96f;
            Controls.Add(content);
            progress.TitleFont = nameFont; progress.TextFont = statusFont; progress.SmallFont = smallFont;
            statusPopupTimer.Tick += delegate { HideStatusHelp(); };
            VisibleChanged += delegate { if (!Visible) HideStatusHelp(); };
            operation.DoWork += delegate(object sender, DoWorkEventArgs e) {
                var request = (OperationRequest)e.Argument;
                request.Run(operation, request); e.Result = request;
            };
            operation.ProgressChanged += delegate(object sender, ProgressChangedEventArgs e) {
                if (closing) return;
                var step = e.UserState as StepReport;
                if (step != null) progress.Set(step.Index, step.State);
                else if (e.UserState is string) progress.SetDetail((string)e.UserState);
            };
            operation.RunWorkerCompleted += delegate(object sender, RunWorkerCompletedEventArgs e) {
                if (closing || IsDisposed) return;
                var request = activeOperation; activeOperation = null;
                progress.End();
                SetOperationBusy(false);
                Build();     // the card's place closes before any question below is asked
                if (e.Error != null) OperationError(e.Error, request.Game);
                else {
                    Say(request.Message, request.Color);
                    if (request.NoBackup != null && request.NoBackup.Count > 0) OfferOriginalRepair(request.NoBackup);
                    if (request.Done != null) request.Done();
                }
                GameDiscovery.Invalidate(); Reload(true);
            };
            discovery.DoWork += delegate(object sender, DoWorkEventArgs e) {
                var request = (ScanRequest)e.Argument;
                var snapshot = GameDiscovery.Read(request.Force);
                foreach (var added in request.Extra) for (int i = 0; i < snapshot.Games.Count; ++i)
                    if (snapshot.Games[i].Def == added.Def && snapshot.Games[i].Dir == null)
                        snapshot.Games[i] = Installer.Inspect(new GameInfo { Def = added.Def, Dir = added.Dir, Steam = added.Steam, Store = added.Store });
                e.Result = snapshot;
            };
            discovery.RunWorkerCompleted += delegate(object sender, RunWorkerCompletedEventArgs e) {
                if (closing || IsDisposed || Disposing) return;
                if (e.Error != null) Say("Could not check your games: " + e.Error.Message, Bad);
                else {
                    var snapshot = (GameDiscovery.Snapshot)e.Result;
                    games = snapshot.Games; hasNvidia = snapshot.HasNvidia; onGpu = snapshot.PhysXOnGpu; scanned = true;
                    // A picker can finish while the worker is still using the previous folder list.
                    for (int i = extraAtScanStart; i < extra.Count; ++i) ShowSelection(extra[i]);
                    Build();
                }
                if (scanAgain) { scanAgain = false; Reload(true); }
            };
            iconWorker.DoWork += delegate(object sender,DoWorkEventArgs e) {
                var result=new Dictionary<string,Bitmap>(StringComparer.OrdinalIgnoreCase);
                try {
                    foreach(var request in (IconRequest[])e.Argument) {
                        if(closing)break;
                        Bitmap bitmap=null;
                        try {bitmap=IconLoaderOverride!=null?IconLoaderOverride(request.Path,request.Pixels):LoadGameIcon(request.Path,request.Pixels);}catch{}
                        if(bitmap!=null)result[request.Path]=bitmap;
                    }
                } finally {if(closing){foreach(var bitmap in result.Values)bitmap.Dispose();result.Clear();}}
                e.Result=result;
            };
            iconWorker.RunWorkerCompleted += delegate(object sender,RunWorkerCompletedEventArgs e) {
                if(e.Error==null && !e.Cancelled) {
                    var loaded=(Dictionary<string,Bitmap>)e.Result;
                    if(closing || IsDisposed || Disposing){foreach(var bitmap in loaded.Values)bitmap.Dispose();return;}
                    foreach(var item in loaded) {
                        Bitmap old;icons.TryGetValue(item.Key,out old);icons[item.Key]=item.Value;
                        foreach(var row in rowViews)if(string.Equals(row.IconKey,item.Key,StringComparison.OrdinalIgnoreCase))row.Icon.Image=item.Value;
                        if(old!=null)old.Dispose();
                    }
                }
                StartIcons();
            };
            resizeLayout = new ResizeLayoutScheduler(this, Build);
            Resize += delegate {
                if (building) return;
                // A drag defers the real layout. Until it runs, keep the content panel no wider than the window: otherwise it overflows,
                // a horizontal scrollbar flashes in, and the page looks shifted and clipped.
                int fit = PanelLayout.ContentWidth(this);
                if (content.Width > fit) { content.Width = fit; if (HorizontalScroll.Visible) AdjustFormScrollbars(AutoScroll); }
                resizeLayout.Request();
            };
            Build(); Reload();
        }

        public void SetInteractiveResize(bool active)
        {
            resizeLayout.SetInteractive(active);
        }

        int P(int v) { return (int)Math.Round(v * s); }
        protected override Point ScrollToControl(Control activeControl)
        {
            // Layout and busy-state changes must not scroll to a replacement
            // control. Normal keyboard navigation keeps WinForms focus scrolling.
            return building || operationBusy || changingBusy ? AutoScrollPosition : base.ScrollToControl(activeControl);
        }
        void Say(string text, Color c) { message = text; messageColor = c; Build(); }
        public void RefreshGames() { Reload(); }

        void Reload(bool force = false)
        {
            if (closing || IsDisposed || Disposing) return;
            if (discovery.IsBusy) { scanAgain |= force; return; }
            extraAtScanStart = extra.Count;
            GameDiscovery.Start(discovery, new ScanRequest { Force = force, Extra = extra.ToArray() });
        }

        // ---------------------------------------------------------------- what a row says
        enum Kind { Ready, Working, Update, Attention, NoSpeedUp, Running }
        sealed class RowInfo { public Kind Kind; public string Status, Line; public Color Color; public string Glyph; public bool FixEffects; }

        static bool Fixable(GameInfo g) { return g.Effects == 0; }
        // "the PhysX water needs shader model 4; the game is set to 3"
        static string ShaderModelText(GameInfo g) { return "the PhysX effects need shader model " + g.Def.CfgMinShaderModel + "; the game is set to " + g.ShaderModel; }
        static string FirstUpper(string t) { return string.IsNullOrEmpty(t) ? t : char.ToUpperInvariant(t[0]) + t.Substring(1); }
        const string ShaderModelSaves = "Players report that saves made at another shader model may not load (Effect::Load failed). Finish or restart a chapter after the change, or set it back in the game's video options.";
        static string Effects(GameInfo g) { return g.Partial && g.Def.EffectsPartial != null ? g.Def.EffectsPartial : g.Def.Effects; }

        static RowInfo Describe(GameInfo g)
        {
            var r = new RowInfo();
            if (g.Running) { r.Kind = Kind.Running; r.Status = "Running"; r.Color = Dim; r.Glyph = "•"; r.Line = "Close the game to change its setup."; return r; }
            if (!g.CoreOk) { r.Kind = Kind.NoSpeedUp; r.Status = "Unsupported Build"; r.Color = Bad; r.Glyph = "×"; r.Line = FirstSentence(g.CoreText); return r; }
            if (g.SetupIncomplete) { r.Kind = Kind.Update; r.Status = "Setup incomplete"; r.Color = Warn; r.Glyph = "!"; r.Line = "Some UnhobbleX files are missing from this game. Choose Repair to try again."; return r; }
            // A newer version is not a fault, so it gets the calm information colour and not the warning colour.
            if (g.State == LoaderState.Outdated) { r.Kind = Kind.Update; r.Status = "Update available"; r.Color = Info; r.Glyph = "↑"; r.Line = "Installed loader is out of date. Click Update to install latest version."; return r; }
            if (Fixable(g)) { r.Kind = Kind.Attention; r.Status = "Game effects are off"; r.Color = Warn; r.Glyph = "!"; r.Line = Installer.ShaderModelTooLow(g) ? FirstUpper(ShaderModelText(g)) + "." : "Enable PhysX in the game's video settings to use multithreading."; r.FixEffects = true; return r; }
            if (g.Working != null) { r.Kind = Kind.Working; r.Status = "Working"; r.Color = Good; r.Glyph = "✓"; r.Line = "Confirmed in a previous run on " + g.Working + "."; return r; }
            r.Kind = Kind.Ready; r.Status = "Ready"; r.Color = Good; r.Glyph = "✓";
            r.Line = g.Def.AppId == 17410 ? "UnhobbleX and UnhobbleX+ accelerate particle collisions. UnhobbleX Max adds action effects and flight."
                   : g.Def.AppId == 49520 ? "UnhobbleX accelerates particle collision; UnhobbleX+ runs goo more cheaply; UnhobbleX Max adds maximum particles and flight." : "";
            return r;
        }
        static string FirstSentence(string t) { int i = t.IndexOf(". "); return i > 0 ? t.Substring(0, i + 1) : t; }

        static string StatusExplanation(GameInfo g, RowInfo info)
        {
            // Native hover tips do not consistently wrap across Windows versions.
            // Explicit paragraphs and short lines keep hover and click help readable.
            string text = StatusExplanationText(g, info).Replace(". ", ".\n\n");
            var formatted = new StringBuilder();
            foreach (string paragraph in text.Split(new[] { "\n\n" }, StringSplitOptions.None))
            {
                if (formatted.Length > 0) formatted.Append("\n\n");
                int width = 0;
                foreach (string word in paragraph.Split(' '))
                {
                    if (width > 0 && width + 1 + word.Length > 55) { formatted.Append('\n'); width = 0; }
                    if (width > 0) { formatted.Append(' '); ++width; }
                    formatted.Append(word); width += word.Length;
                }
            }
            return formatted.ToString();
        }
        static string StatusExplanationText(GameInfo g, RowInfo info)
        {
            switch (info.Status)
            {
                case "Ready": return "Nothing to do. Start the game as usual and Live monitor connects on its own.";
                case "Working": return "UnhobbleX was seen working in a previous run" + (g.Working != null ? " on " + g.Working : "") + ". Open Live monitor to see how the game is running now.";
                case "Game effects are off": return "The game's extra PhysX effects are switched off, so there is little to show. Close the game and choose Turn effects on, or turn PhysX on in the game's graphics settings.";
                case "Update available": return "A newer version of UnhobbleX is available for this game. Close the game and choose Update. Your original files stay backed up.";
                case "Unsupported Build": return "The game's PhysX files are missing or not supported. Choose Details to see what was found and what to change.";
                case "Running": return "You can watch the game in Live monitor. Close it before updating, removing UnhobbleX or changing its settings.";
                default: return info.Line;
            }
        }

        ToolStripDropDown CreateStatusHelp(Control anchor, string explanation)
        {
            int width = Math.Min(P(360), Screen.FromControl(anchor).WorkingArea.Width - P(32));
            var label = new Label { Text=explanation, Font=smallFont, AutoSize=true,
                MaximumSize=new Size(width,0), Padding=new Padding(P(12)),
                BackColor=SystemColors.Info, ForeColor=SystemColors.InfoText, UseMnemonic=false };
            var popup = new ToolStripDropDown { AutoClose=true, Padding=Padding.Empty, Margin=Padding.Empty };
            popup.Items.Add(new ToolStripControlHost(label) { Margin=Padding.Empty, Padding=Padding.Empty });
            label.Click += delegate { HideStatusHelp(); };
            // WinForms still uses the popup/host after raising Closed. Never call
            // Close again or dispose controls from inside that notification.
            popup.Closed += delegate {
                if (statusPopup == popup) { statusPopup=null; statusPopupTimer.Stop(); }
            };
            return popup;
        }
        void ShowStatusHelp(Control anchor, string explanation)
        {
            if (closing || Disposing || IsDisposed || anchor.IsDisposed || !anchor.IsHandleCreated) return;
            HideStatusHelp(); tips.Hide(anchor);
            if (statusHelpPopup == null || statusHelpPopup.IsDisposed) statusHelpPopup=CreateStatusHelp(anchor,explanation);
            var popup=statusHelpPopup;
            var label=(Label)((ToolStripControlHost)popup.Items[0]).Control;
            label.Text=explanation;
            label.MaximumSize=new Size(Math.Min(P(360),Screen.FromControl(anchor).WorkingArea.Width-P(32)),0);
            statusPopup=popup;
            popup.Show(anchor,new Point(0,anchor.Height));
            if (statusPopup == popup && !popup.IsDisposed && popup.Visible) statusPopupTimer.Start();
        }
        void HideStatusHelp()
        {
            statusPopupTimer.Stop();
            var popup=statusPopup; statusPopup=null;
            if (popup != null && !popup.IsDisposed) popup.Close();
        }

        // ---------------------------------------------------------------- drawing helpers
        Label Text_(Control parent, string text, int x, int y, int w, int h, Color c, Font f)
        {
            var l = new Label { Text = text, ForeColor = c, AutoEllipsis = true, UseMnemonic = false, Font = f, BackColor = Color.Transparent };
            if (text.Length > 40) tips.SetToolTip(l, text);
            l.SetBounds(P(x), P(y), P(w), P(h)); parent.Controls.Add(l); return l;
        }
        Button Btn(Control parent, string text, int x, int y, int w, int h, EventHandler click, bool primary, string tooltip = null)
        {
            var b = new Button { Text = text, FlatStyle = FlatStyle.Flat, Font = primary ? buttonFont : statusFont, UseMnemonic = false, Cursor = Cursors.Hand };
            b.FlatAppearance.BorderColor = primary ? Good : Color.FromArgb(196, 204, 216);
            b.BackColor = primary ? Good : Color.White; b.ForeColor = primary ? Color.White : Ink;
            b.SetBounds(P(x), P(y), P(w), P(h)); b.Click += click; parent.Controls.Add(b);
            if (!string.IsNullOrWhiteSpace(tooltip)) tips.SetToolTip(b, tooltip);
            return b;
        }
        Bitmap Glyph(Color c, string ch, int size)
        {
            string key = "glyph|" + c.ToArgb() + "|" + ch + "|" + size;
            Bitmap cached;
            if (icons.TryGetValue(key, out cached)) return cached;
            var b = new Bitmap(P(size), P(size));
            using (var g = Graphics.FromImage(b)) using (var br = new SolidBrush(c)) using (var f = new Font("Segoe UI Symbol", size * 0.48f, FontStyle.Bold, GraphicsUnit.Pixel))
            {
                g.SmoothingMode = System.Drawing.Drawing2D.SmoothingMode.AntiAlias; g.TextRenderingHint = System.Drawing.Text.TextRenderingHint.AntiAliasGridFit;
                g.ScaleTransform(s, s); g.FillEllipse(br, 0, 0, size - 1, size - 1);
                var sf = new StringFormat { Alignment = StringAlignment.Center, LineAlignment = StringAlignment.Center };
                g.DrawString(ch, f, Brushes.White, new RectangleF(0, 1, size, size), sf);
            }
            icons[key] = b; return b;
        }
        Bitmap PlayIcon()
        {
            var b = new Bitmap(P(12), P(14));
            using (var g = Graphics.FromImage(b)) using (var br = new SolidBrush(Good))
            { g.SmoothingMode = System.Drawing.Drawing2D.SmoothingMode.AntiAlias; g.ScaleTransform(s, s); g.FillPolygon(br, new[] { new PointF(0, 0), new PointF(12, 7), new PointF(0, 14) }); }
            return b;
        }
        // Shell extraction may touch slow disks or invoke shell extensions. Only the
        // worker calls it; rows start with a cached letter tile and keep working.
        static Bitmap LoadGameIcon(string exe,int pixels)
        {
            if(!File.Exists(exe))return null;
            using(var icon=Icon.ExtractAssociatedIcon(exe)) {
                if(icon==null)return null;
                var bitmap=new Bitmap(pixels,pixels);
                try {using(var g=Graphics.FromImage(bitmap)){g.InterpolationMode=System.Drawing.Drawing2D.InterpolationMode.HighQualityBicubic;using(var original=icon.ToBitmap())g.DrawImage(original,0,0,pixels,pixels);}return bitmap;}
                catch {bitmap.Dispose();throw;}
            }
        }
        Bitmap GameIcon(GameInfo game)
        {
            string exe=Path.Combine(game.Dir,game.Def.Exe);Bitmap bitmap;
            if(icons.TryGetValue(exe,out bitmap))return bitmap;
            bitmap=new Bitmap(P(40),P(40));
            using(var g=Graphics.FromImage(bitmap))using(var brush=new SolidBrush(Color.FromArgb(232,236,242)))using(var font=new Font("Segoe UI",16f,FontStyle.Bold,GraphicsUnit.Pixel))using(var format=new StringFormat {Alignment=StringAlignment.Center,LineAlignment=StringAlignment.Center}) {
                g.FillRectangle(brush,0,0,bitmap.Width,bitmap.Height);
                g.DrawString(game.Def.Name.Substring(0,1),font,Brushes.DimGray,new RectangleF(0,0,bitmap.Width,bitmap.Height),format);
            }
            icons[exe]=bitmap;pendingIcons.Add(new IconRequest {Path=exe,Pixels=P(40)});
            return bitmap;
        }
        void StartIcons()
        {
            if(closing || Disposing || IsDisposed || iconWorker.IsBusy || pendingIcons.Count==0)return;
            var requests=pendingIcons.ToArray();pendingIcons.Clear();
            GameDiscovery.Start(iconWorker,requests);
        }
        static string DisplayName(GameDef d) { return d.Name.Replace(" (experimental)", "").Replace(" GOTY", ""); }

        // Rebuild only when discovery or status changes. Resizing reuses native controls,
        // icons, fonts and handlers, including across the narrow-layout breakpoint.
        readonly Panel rows = new BufferedPanel();
        readonly List<GameRow> rowViews = new List<GameRow>();
        Panel header, checkBanner, foundBanner, footer;
        PhysXChip gpuChip; Label gpuNote;
        ViewSwitch powerSwitch;
        Label heading, summary, checkTitle, checkText, resultLabel, foundTitle, foundText, emptyLabel, footerNote;
        Button btnAll, btnFound, btnRemoveAll;
        LinkLabel btnAdd, btnExe, btnRefresh;
        List<GameInfo> batch = new List<GameInfo>();
        string renderedKey;
        // Rows show plain words by default; a row's Details button opens its explanation, location, effects and actions.
        // The "Power user view" switch turns the list into a dense one: folder, effects and every action visible on each row.
        bool power;
        readonly HashSet<string> expandedRows = new HashSet<string>();
        sealed class GameRow
        {
            public string Key;
            public Panel Panel;
            public Label Name, Folder, Support, Status;
            public PictureBox Icon, StateIcon;
            public string IconKey;
            public Button Play, More;
            public LinkLabel Fix;
            public bool Expanded;
            public Label About, LocCap, EffCap, RateCap, Rate, SeenCap, Seen, WhyCap, Why;
            public List<Button> Actions = new List<Button>();
            public bool StyledPower;
            public string SupportDetail, SupportPower;
            public Color SupportColor;
        }
        static string Cap(string s) { return string.IsNullOrEmpty(s) ? s : char.ToUpper(s[0]) + s.Substring(1); }

        // The steps that stay outside the panel, listed only while one of them is open.  The NVIDIA GPU case has its own banner with a button.
        List<string> Checklist()
        {
            var l = new List<string>();
            var present = games.FindAll(g => g.Dir != null);
            if (present.Count == 0) return l;
            if (hasNvidia && onGpu == null)
                l.Add("•  Couldn't tell whether PhysX runs on your processor or your graphics card. Open NVIDIA Control Panel, then Configure Surround, PhysX, and check it.");
            // one line per game; the same in-game hint is not repeated (Metro 2033 and Last Light share one)
            foreach (var g in present.FindAll(g => g.RuntimeMissing))
                l.Add("✗  " + DisplayName(g.Def) + " needs NVIDIA PhysX System Software. Open its Details, choose Get PhysX, install it, then press Rescan Games.");
            var setUp = present.FindAll(g => g.State != LoaderState.Original);
            foreach (var g in setUp.FindAll(g => g.Effects == 0))
                l.Add("✗  " + DisplayName(g.Def) + ": game effects are off" + (Installer.ShaderModelTooLow(g) ? " (" + ShaderModelText(g) + ")" : g.Def.Hint != null ? " (" + g.Def.Hint + ")" : "") + ". Update and fix turns them on where it can.");
            // Only games whose setting the panel can read once the game has written it (starting the game once does that). A game it can't read at all
            // would stay on this list for good; its Details names the setting instead.
            var unknown = setUp.FindAll(g => g.Effects == -1 && g.Def.Hint != null && Installer.ReadsEffects(g.Def));
            if (unknown.Count > 0)
            {
                l.Add("•  We couldn't read the effects setting yet. Start each game once, close it, and press Rescan Games. Or check it in the game:");
                var seen = new List<string>();
                foreach (var g in unknown)
                {
                    string key = g.Def.Hint;
                    if (seen.Contains(key)) continue;
                    seen.Add(key);
                    var names = unknown.FindAll(o => o.Def.Hint == key).ConvertAll(o => DisplayName(o.Def));
                    l.Add("      " + string.Join(" / ", names.ToArray()) + ": " + key);
                }
            }
            return l;
        }

        string RenderKey()
        {
            var key = new StringBuilder().Append(scanned).Append(hasNvidia).Append(onGpu);
            foreach (var g in games) key.Append('|').Append(g.Def.AppId).Append(':').Append(g.Dir).Append(':').Append(g.Steam).Append(g.HasBackup).Append(g.RuntimeMissing)
                .Append(g.State).Append(g.Running).Append(g.CoreOk).Append(g.Partial).Append(g.SetupIncomplete)
                .Append(g.Effects).Append(g.ShaderModel).Append(g.Windowed).Append(g.LargeAddress).Append(g.PatchFps).Append(g.Working).Append(g.LastRunNoWork).Append(g.CoreText);
            return key.ToString();
        }
        LinkLabel Link(Control parent, string text, EventHandler action, string tooltip = null)
        {
            var link = new LinkLabel { Text = text, Font = statusFont, AutoSize = true, LinkColor = Info };
            if (!string.IsNullOrEmpty(tooltip)) tips.SetToolTip(link, tooltip);
            link.LinkClicked += delegate { action(link, EventArgs.Empty); }; parent.Controls.Add(link); return link;
        }
        void Build()
        {
            if (building || closing || IsDisposed || Disposing) return;
            int scroll = Math.Max(0,-AutoScrollPosition.Y), anchorOffset = 0;
            string anchorKey = null, focusKey = null, focusRole = null;
            foreach(var row in rowViews)
            {
                int top=rows.Top+row.Panel.Top;
                if(anchorKey==null && scroll>=rows.Top && top+row.Panel.Height>scroll) { anchorKey=row.Key; anchorOffset=top-scroll; }
                if(row.Play.ContainsFocus) { focusKey=row.Key; focusRole="play"; }
                else if(row.More.ContainsFocus) { focusKey=row.Key; focusRole="more"; }
                else if(row.Status.ContainsFocus) { focusKey=row.Key; focusRole="status"; }
            }
            bool rebuilt=false,geometryChanged=false;
            ControlBoundsBatch changedBounds=null;
            building = true; SuspendLayout(); content.SuspendLayout();
            try
            {
                string key = RenderKey();
                if (renderedKey != key)
                {
                    rebuilt=true;
                    HideStatusHelp();
                    renderedKey = key;
                    content.Controls.Remove(rows); content.Controls.Remove(progress);
                    while (content.Controls.Count > 0) { var c = content.Controls[0]; content.Controls.Remove(c); c.Dispose(); }
                    while (rows.Controls.Count > 0) { var c = rows.Controls[0]; rows.Controls.Remove(c); c.Dispose(); }
                    rowViews.Clear();
                    var setUp = games.FindAll(g => g.Dir != null && g.State != LoaderState.Original);
                    var found = games.FindAll(g => g.Dir != null && g.State == LoaderState.Original);
                    var updates = setUp.FindAll(g => g.CoreOk && g.State == LoaderState.Outdated && !g.Running);
                    var effectsOff = setUp.FindAll(g => g.CoreOk && Fixable(g) && !g.Running);
                    // The NVIDIA setting decides CPU or GPU for every game, test scene and benchmark (the panel does not override it).  On the GPU UnhobbleX has no effect and only
                    // shows and records performance; the banner says so and opens the setting.
                    bool gpuSetting = hasNvidia && onGpu == true;
                    int ready = setUp.FindAll(g => { var k = Describe(g).Kind; return k == Kind.Ready || k == Kind.Working; }).Count;
                    int needStep = setUp.FindAll(g => { var k = Describe(g).Kind; return k == Kind.Attention || k == Kind.NoSpeedUp || g.SetupIncomplete; }).Count;
                    int newer = setUp.FindAll(g => Describe(g).Kind == Kind.Update && !g.SetupIncomplete).Count;
                    batch = new List<GameInfo>(updates);
                    if (setUp.Count == 0) batch.AddRange(found.FindAll(g => g.CoreOk && !g.Running));
                    foreach (var g in effectsOff) if (!batch.Contains(g)) batch.Add(g);

                    header = new BufferedPanel(); content.Controls.Add(header); content.Controls.Add(progress);
                    heading = Text_(header, "Your games", 0, 0, 360, 44, Ink, titleFont);
                    // Say what needs the user first, then what is optional, then what is fine.
                    var parts = new List<string>();
                    if (needStep > 0) parts.Add(needStep + (needStep == 1 ? " needs a step" : " need a step"));
                    if (newer > 0) parts.Add(newer + (newer == 1 ? " update available" : " updates available"));
                    if (ready > 0) parts.Add(ready + " ready");
                    if (found.Count > 0 && setUp.Count > 0) parts.Add(found.Count + (found.Count == 1 ? " new game found" : " new games found"));
                    string sub = !scanned ? "Looking for your games…" : setUp.Count == 0 ? (found.Count == 0 ? "No supported games found yet" : found.Count + (found.Count == 1 ? " supported game found" : " supported games found"))
                        : parts.Count > 0 ? string.Join(" · ", parts.ToArray()) : setUp.Count + " installed";
                    summary = Text_(header, sub, 0, 46, 360, 44, Dim, subFont);
                    string primary = !scanned ? "Checking games…" : batch.Count == 0 ? "All up to date" : setUp.Count == 0 ? "Set up all (" + batch.Count + ")" : effectsOff.Count > 0 ? "Update and fix all (" + batch.Count + ")" : "Update all (" + batch.Count + ")";
                    powerSwitch = new ViewSwitch("Power user view") { On = power };
                    powerSwitch.Toggled += delegate { power = powerSwitch.On; if (!building) Build(); };
                    tips.SetToolTip(powerSwitch, "A dense list: every game's folder and effects, and all actions (update, reinstall, details, open folder, remove) directly on its row.");
                    header.Controls.Add(powerSwitch);
                    btnAll = Btn(header, primary, 0, 0, 270, 46, delegate { DoAll(new List<GameInfo>(batch)); }, batch.Count > 0 && !gpuSetting,
                        "Update UnhobbleX in your games and turn on game effects where they are off. Games that are running or not supported are skipped.");
                    btnAll.Enabled = batch.Count > 0;
                    var removable = setUp.FindAll(g => !g.Running);
                    btnRemoveAll = null;
                    if (setUp.Count > 0)
                    {
                        btnRemoveAll = Btn(header, "Remove all", 0, 0, 130, 46, delegate { DoRemoveAll(new List<GameInfo>(removable)); }, false,
                            "Remove UnhobbleX from every set-up game and put the original files back. Games that are running are skipped.");
                        btnRemoveAll.Enabled = removable.Count > 0;
                    }

                    gpuChip = null; gpuNote = null;
                    if (gpuSetting)
                    {
                        gpuChip = new PhysXChip(); gpuChip.SetCard(Installer.PhysXGpuName()); gpuChip.Visible = true; header.Controls.Add(gpuChip);
                        gpuNote = Text_(header, GpuNotice.Games, 0, 0, 400, 20, Dim, smallFont);
                    }
                    checkBanner = null;
                    var todo = scanned ? Checklist() : new List<string>();
                    if (todo.Count > 0)
                    {
                        checkBanner = new BufferedPanel { BackColor = Color.FromArgb(232,240,252) }; content.Controls.Add(checkBanner);
                        checkTitle = Text_(checkBanner, "A few things need a step from you", 16, 12, 400, 24, Ink, nameFont);
                        checkText = Text_(checkBanner, string.Join("\n", todo.ToArray()), 16, 40, 400, 48, Dim, smallFont);
                    }
                    resultLabel = Text_(content, message, 0, 0, 400, 20, messageColor, statusFont); resultLabel.AutoEllipsis = false;
                    content.Controls.Add(rows);
                    foreach (var g in setUp) CreateRow(g, Describe(g));

                    foundBanner = null; emptyLabel = null;
                    if (found.Count > 0)
                    {
                        foundBanner = new BufferedPanel { BackColor = Color.FromArgb(234,247,238) }; content.Controls.Add(foundBanner);
                        foundTitle = Text_(foundBanner, found.Count == 1 ? (setUp.Count == 0 ? "1 supported game found" : "1 more game found") : found.Count + (setUp.Count == 0 ? " supported games found" : " more games found"), 16, 10, 400, 24, Ink, nameFont);
                        foundText = Text_(foundBanner, string.Join(", ",found.ConvertAll(g => DisplayName(g.Def)).ToArray()),16,38,400,44,Dim,statusFont);
                        var list = new List<GameInfo>(found);
                        btnFound = Btn(foundBanner,"Review setup…",0,0,150,36,delegate { DoSetUpFound(list); },false,
                            "Review the supported games found on this PC and confirm which ones can be set up now.");
                    }
                    else if(scanned && setUp.Count==0) emptyLabel=Text_(content,"Choose the game's folder or its main .exe.",0,0,400,44,Dim,statusFont);
                    footer = new BufferedPanel(); content.Controls.Add(footer);
                    btnAdd = Link(footer,"Browse for Game Folder...",delegate { AddFolder(); },"Choose a game installation folder to check a supported game that automatic discovery missed, including installations outside Steam.");
                    btnExe = Link(footer,"Browse for Game EXE...",delegate { AddExecutable(); },"Choose the main executable of a supported game without launching it.");
                    btnRefresh = Link(footer,"Rescan Games",delegate { if(operationBusy)return; Say("",Dim); Reload(true); },"Check game folders, installed UnhobbleX files, PhysX settings and running games again.");
                    footerNote = Text_(footer,"Your original game files are backed up before any change, so you can undo it.",0,0,400,40,Dim,smallFont);
                    content.Enabled = !operationBusy;
                }
                resultLabel.Text=message; resultLabel.ForeColor=messageColor;
                geometryChanged=LayoutContent(out changedBounds);
            }
            // Recalculate the scroll extent after all bounds are final. Deferring this
            // leaves an obsolete horizontal scrollbar after a shrink/expand sequence.
            finally {
                content.ResumeLayout(false); ResumeLayout(false);
                try {
                    PerformLayout();
                    foreach(var row in rowViews)
                    {
                        if(row.Key==anchorKey) scroll=rows.Top+row.Panel.Top-anchorOffset;
                        if(rebuilt && row.Key==focusKey && !operationBusy) {
                            Control target = focusRole == "play" ? row.Play : focusRole == "more" ? (Control)row.More : row.Status;
                            if(target.CanFocus)target.Focus();
                        }
                    }
                    scroll=Math.Max(0,scroll);
                    if(AutoScrollPosition.X!=0 || -AutoScrollPosition.Y!=scroll)AutoScrollPosition=new Point(0,scroll);
                } finally {
                    building=false;
                    if(rebuilt)Invalidate(true);
                    else if(geometryChanged){changedBounds.InvalidateChanges();Invalidate();}
                }
            }
            StartIcons();
        }
        int TextHeight(Label label, int width)
        {
            return TextRenderer.MeasureText(label.Text,label.Font,new Size(Math.Max(1,width-P(6)),int.MaxValue),TextFormatFlags.WordBreak | TextFormatFlags.NoPrefix).Height + P(6);
        }
        bool LayoutContent(out ControlBoundsBatch changes)
        {
            changes=null;
            if(header==null)return false;
            var b = new ControlBoundsBatch();
            changes=b;
            int w=Math.Max(P(200),PanelLayout.ContentWidth(this)-P(48));
            bool narrow=w<P(700); int y=P(14), gap=P(10), x=P(24);
            int reserve=btnRemoveAll!=null?P(430):P(290);
            b.Set(heading,0,0,narrow?w:Math.Max(P(200),w-reserve),P(44));
            b.Set(summary,0,P(46),narrow?w:Math.Max(P(200),w-reserve),TextHeight(summary,narrow?w:Math.Max(P(200),w-reserve)));
            b.Set(btnAll,narrow?0:w-P(270),narrow?b.Get(summary).Bottom+P(10):P(6),Math.Min(w,P(270)),P(46));
            int headerBottom=Math.Max(b.Get(summary).Bottom,b.Get(btnAll).Bottom);
            if(btnRemoveAll!=null)
            {
                if(narrow)b.Set(btnRemoveAll,0,b.Get(btnAll).Bottom+P(8),Math.Min(w,P(270)),P(40));
                else b.Set(btnRemoveAll,w-P(270)-P(8)-P(130),P(6),P(130),P(46));
                headerBottom=Math.Max(headerBottom,b.Get(btnRemoveAll).Bottom);
            }
            if(gpuChip!=null)
            {
                // At narrow widths the action button sits under the summary, so the chip goes under the button.
                int noteW=narrow?w:Math.Max(P(200),w-P(290)),chipY=(narrow?headerBottom:b.Get(summary).Bottom)+P(8);
                b.Set(gpuChip,0,chipY,Math.Min(w,gpuChip.Measure()),gpuChip.RowHeight);
                int noteY=b.Get(gpuChip).Bottom+P(6);
                b.Set(gpuNote,0,noteY,noteW,TextHeight(gpuNote,noteW));
                headerBottom=Math.Max(headerBottom,b.Get(gpuNote).Bottom);
            }
            {
                int swW=Math.Min(w,powerSwitch.Measure()), swH=P(26), row2Y=b.Get(summary).Bottom+P(8);
                if(narrow) b.Set(powerSwitch,0,headerBottom+P(6),swW,swH);
                else b.Set(powerSwitch,w-swW,row2Y,swW,swH);
                headerBottom=Math.Max(headerBottom,b.Get(powerSwitch).Bottom);
            }
            int headerH=headerBottom+gap;
            b.Set(header,x,y,w,headerH); y+=headerH;
            if(progress.Active){int progressH=progress.Measure(w);b.Set(progress,x,y,w,progressH);y+=progressH+gap;}
            if(checkBanner!=null)
            {
                int textW=w-P(32);
                b.Set(checkTitle,P(16),P(12),textW,TextHeight(checkTitle,textW));
                b.Set(checkText,P(16),b.Get(checkTitle).Bottom+P(4),textW,TextHeight(checkText,textW));
                int checkH=b.Get(checkText).Bottom+P(12);
                b.Set(checkBanner,x,y,w,checkH);y+=checkH+gap;
            }
            resultLabel.Visible=message.Length>0;
            if(resultLabel.Visible){int resultH=TextHeight(resultLabel,w);b.Set(resultLabel,x,y,w,resultH);y+=resultH+gap;}
            int rowY=0, rowsTop=y;
            // Plain rows are a head (name, one status line, one action, Details) and, when opened, a detail block with the explanation,
            // location, effects and actions. The power user view is a dense list with the folder, effects and every action on the row.
            foreach(var r in rowViews)
            {
                if(r.StyledPower!=power)StyleRow(r);
                int rowH=power?LayoutPowerRow(b,r,w):LayoutPlainRow(b,r,w,narrow);
                b.Set(r.Panel,0,rowY,w,rowH);rowY+=rowH;
            }
            b.Set(rows,x,rowsTop,w,rowY); y+=rowY;
            if(foundBanner!=null)
            {
                y+=gap;
                int fw=narrow?w-P(32):w-P(200);
                b.Set(foundTitle,P(16),P(12),fw,TextHeight(foundTitle,fw));
                b.Set(foundText,P(16),b.Get(foundTitle).Bottom+P(4),fw,TextHeight(foundText,fw));
                b.Set(btnFound,narrow?P(16):w-P(166),narrow?b.Get(foundText).Bottom+P(10):P(18),Math.Min(P(150),w-P(32)),P(36));
                int foundH=Math.Max(b.Get(foundText).Bottom,b.Get(btnFound).Bottom)+P(12);
                b.Set(foundBanner,x,y,w,foundH);y+=foundH;
            }
            if(emptyLabel!=null){y+=gap;int emptyH=TextHeight(emptyLabel,w);b.Set(emptyLabel,x,y,w,emptyH);y+=emptyH;}
            y+=gap;
            int linkX=0, linkY=0, linkBottom=0;
            foreach (var link in new[] { btnAdd, btnExe, btnRefresh })
            {
                if (linkX > 0 && linkX + link.Width > w) { linkX=0; linkY=linkBottom+gap; }
                b.Set(link,linkX,linkY,link.Width,link.Height);
                linkX+=link.Width+P(24);
                linkBottom=Math.Max(linkBottom,linkY+link.Height);
            }
            b.Set(footerNote,0,linkBottom+P(12),w,TextHeight(footerNote,w));
            int footerH=b.Get(footerNote).Bottom+P(12);b.Set(footer,x,y,w,footerH);y+=footerH;
            b.Set(content,0,AutoScrollPosition.Y,PanelLayout.ContentWidth(this),y);
            bool changed=b.ApplyNative();
            if(AutoScrollMinSize!=new Size(0,y))AutoScrollMinSize=new Size(0,y);
            return changed;
        }
        // Restyle a row's shared labels and buttons when the power user view is switched on or off.
        void StyleRow(GameRow r)
        {
            r.StyledPower = power;
            r.Folder.Font = power ? smallFont : statusFont; r.Folder.ForeColor = power ? Dim : Ink; r.Folder.AutoEllipsis = power;
            r.Support.Font = power ? smallFont : statusFont; r.Support.AutoEllipsis = power;
            r.Support.Text = power ? r.SupportPower : r.SupportDetail;
            r.Support.ForeColor = r.SupportColor == Bad ? Bad : (power ? Dim : Ink);
            foreach (var a in r.Actions)
            {
                var labels = (string[])a.Tag;
                a.Text = power ? labels[1] : labels[0];
                a.Width = TextRenderer.MeasureText(a.Text, a.Font).Width + P(power ? 20 : 28);
            }
        }
        void HideDetails(GameRow r)
        {
            foreach (var c in new Control[] { r.About, r.LocCap, r.EffCap, r.RateCap, r.Rate, r.SeenCap, r.Seen, r.WhyCap, r.Why }) if (c != null) c.Visible = false;
        }
        int LayoutPlainRow(ControlBoundsBatch b, GameRow r, int w, bool narrow)
        {
            int playW=P(120), moreW=P(96), btnGap=P(8);
            int textX=P(50), textW=narrow?w-textX-P(8):Math.Max(P(100),w-playW-btnGap-moreW-textX-P(20));
            r.Play.Visible=true; r.More.Visible=true;
            b.Set(r.Icon,P(6),P(8),P(32),P(32));
            b.Set(r.Name,textX,P(4),textW,P(24));
            b.Set(r.StateIcon,textX,P(32),P(20),P(20));
            int statusX=textX+P(26), statusAvail=Math.Max(P(60),textW-P(26));
            int fixW=r.Fix!=null?r.Fix.Width+P(14):0;
            int statusWidth=Math.Min(TextRenderer.MeasureText(r.Status.Text,r.Status.Font).Width+P(12),Math.Max(P(60),statusAvail-fixW));
            b.Set(r.Status,statusX,P(30),statusWidth,P(24));
            if(r.Fix!=null)b.Set(r.Fix,statusX+statusWidth+P(8),P(31),r.Fix.Width,r.Fix.Height);
            int headH=P(58);
            int buttonY=P(12);
            if(narrow){buttonY=headH;headH+=P(34)+P(8);}
            int playWidth=narrow?Math.Min(P(120),w-textX-moreW-P(24)):playW;
            b.Set(r.Play,narrow?textX:w-playW-btnGap-moreW,buttonY,playWidth,P(34));
            b.Set(r.More,narrow?textX+playWidth+P(8):w-moreW,buttonY,moreW,P(34));
            int rowH=headH;
            HideDetails(r);
            r.Folder.Visible=r.Expanded; r.Support.Visible=r.Expanded;
            foreach(var a in r.Actions)a.Visible=r.Expanded;
            if(!r.Expanded)return rowH;
            foreach(var c in new Control[]{r.About,r.LocCap,r.EffCap,r.RateCap,r.Rate,r.SeenCap,r.Seen,r.WhyCap,r.Why})if(c!=null)c.Visible=true;
            int dw=Math.Max(P(160),w-textX-P(16)), capW=P(150), valX=textX+capW, valW=Math.Max(P(80),dw-capW), y2=headH;
            b.Set(r.About,textX,y2,dw,TextHeight(r.About,dw)); y2=b.Get(r.About).Bottom+P(6);
            var pairs=new[]{ new[]{r.LocCap,r.Folder}, new[]{r.EffCap,r.Support}, new[]{r.RateCap,r.Rate}, new[]{r.SeenCap,r.Seen}, new[]{r.WhyCap,r.Why} };
            foreach(var pair in pairs)
            {
                if(pair[0]==null)continue;
                int vh=Math.Max(P(20),TextHeight(pair[1],valW)); if(pair[1].Text.IndexOf('\\')>=0)vh+=P(18); // unbroken paths wrap at slashes, which the measure cannot predict
                b.Set(pair[0],textX,y2,capW-P(8),P(20)); b.Set(pair[1],valX,y2,valW,vh); y2+=vh+P(2);
            }
            y2+=P(8); int ax=textX, ay=y2;
            foreach(var a in r.Actions)
            {
                int aw=a.Width;
                if(ax>textX&&ax+aw>textX+dw){ax=textX;ay+=P(38);}
                b.Set(a,ax,ay,aw,P(32)); ax+=aw+P(8);
            }
            return ay+(r.Actions.Count>0?P(32):0)+P(14);
        }
        // The dense view: name, folder and effects on the left; status, Play and every other action on the right (below on narrow windows).
        int LayoutPowerRow(ControlBoundsBatch b, GameRow r, int w)
        {
            int textX=P(50), gap=P(6), btnH=P(30), playWidth=P(100);
            HideDetails(r);
            r.More.Visible=false; r.Play.Visible=true; r.Folder.Visible=true; r.Support.Visible=true;
            foreach(var a in r.Actions)a.Visible=true;
            int rightW=playWidth; foreach(var a in r.Actions)rightW+=gap+a.Width;
            bool stack=w<textX+P(260)+rightW+P(16);
            int statusTextW=TextRenderer.MeasureText(r.Status.Text,r.Status.Font).Width+P(12), fixW=r.Fix!=null?r.Fix.Width+P(14):0;
            b.Set(r.Icon,P(6),P(8),P(32),P(32));
            if(!stack)
            {
                int rx=w-rightW, leftW=Math.Max(P(120),rx-textX-P(16));
                b.Set(r.Name,textX,P(4),leftW,P(24)); b.Set(r.Folder,textX,P(28),leftW,P(17)); b.Set(r.Support,textX,P(45),leftW,P(18));
                b.Set(r.StateIcon,rx,P(7),P(20),P(20));
                int sw=Math.Min(statusTextW,Math.Max(P(60),rightW-P(26)-fixW));
                b.Set(r.Status,rx+P(26),P(5),sw,P(24));
                if(r.Fix!=null)b.Set(r.Fix,rx+P(26)+sw+P(8),P(6),r.Fix.Width,r.Fix.Height);
                int bx=rx; b.Set(r.Play,bx,P(36),playWidth,btnH); bx+=playWidth+gap;
                foreach(var a in r.Actions){b.Set(a,bx,P(36),a.Width,btnH);bx+=a.Width+gap;}
                return P(76);
            }
            int lw=w-textX-P(8);
            b.Set(r.Name,textX,P(4),lw,P(24)); b.Set(r.Folder,textX,P(28),lw,P(17)); b.Set(r.Support,textX,P(45),lw,P(18));
            b.Set(r.StateIcon,textX,P(68),P(20),P(20));
            int sw2=Math.Min(statusTextW,Math.Max(P(60),lw-P(26)-fixW));
            b.Set(r.Status,textX+P(26),P(66),sw2,P(24));
            if(r.Fix!=null)b.Set(r.Fix,textX+P(26)+sw2+P(8),P(67),r.Fix.Width,r.Fix.Height);
            int fx=textX, fy=P(96);
            var all=new List<Button>{r.Play}; all.AddRange(r.Actions);
            foreach(var a in all)
            {
                int aw=a==r.Play?playWidth:a.Width;
                if(fx>textX&&fx+aw>w-P(8)){fx=textX;fy+=btnH+gap;}
                b.Set(a,fx,fy,aw,btnH); fx+=aw+gap;
            }
            return fy+btnH+P(10);
        }

        void ToggleRow(GameRow r)
        {
            if (operationBusy || building || power) return;
            if (!expandedRows.Add(r.Key)) expandedRows.Remove(r.Key);
            r.Expanded = expandedRows.Contains(r.Key);
            r.More.Text = r.Expanded ? "Hide" : "Details";
            Build();
        }
        Button RowAction(GameRow r, string text, string shortText, EventHandler click, string tip, bool enabled)
        {
            var b = Btn(r.Panel, text, 0, 0, 100, 32, click, false, tip);
            b.Tag = new[] { text, shortText };
            b.Width = TextRenderer.MeasureText(text, b.Font).Width + P(28);
            b.Enabled = enabled; b.Visible = false; r.Actions.Add(b);
            return b;
        }
        Label Caption(GameRow r, string text, Color c, Font f)
        {
            var l = Text_(r.Panel, text, 0, 0, 100, 20, c, f); l.AutoEllipsis = false; l.Visible = false; return l;
        }
        void CreateRow(GameInfo g, RowInfo info)
        {
            var r=new GameRow { Key=g.Def.AppId+"|"+g.Dir, Panel=new BufferedPanel {BackColor=Color.White} };rows.Controls.Add(r.Panel); rowViews.Add(r);
            r.Expanded = expandedRows.Contains(r.Key);
            r.Panel.Paint+=delegate(object sender,PaintEventArgs e){using(var pen=new Pen(Line))e.Graphics.DrawLine(pen,0,r.Panel.Height-1,r.Panel.Width,r.Panel.Height-1);};
            r.Panel.Click+=delegate { ToggleRow(r); };
            r.IconKey=Path.Combine(g.Dir,g.Def.Exe);
            r.Icon=new PictureBox {Image=GameIcon(g),SizeMode=PictureBoxSizeMode.Zoom};r.Panel.Controls.Add(r.Icon);
            r.Icon.Click+=delegate { ToggleRow(r); };
            r.Name=Text_(r.Panel,DisplayName(g.Def),0,0,400,26,Ink,nameFont);
            r.Name.Cursor=Cursors.Hand; r.Name.Click+=delegate { ToggleRow(r); };
            r.StateIcon=new PictureBox {Image=Glyph(info.Color,info.Glyph,24),SizeMode=PictureBoxSizeMode.Zoom};r.Panel.Controls.Add(r.StateIcon);
            string explanation = StatusExplanation(g, info);
            var statusLink = new LinkLabel { Text=info.Status, Font=statusFont, AutoEllipsis=true, UseMnemonic=false,
                LinkColor=info.Color, ActiveLinkColor=info.Color, VisitedLinkColor=info.Color, LinkBehavior=LinkBehavior.HoverUnderline,
                BackColor=Color.White, Cursor=Cursors.Hand, AccessibleName=DisplayName(g.Def)+": "+info.Status, AccessibleDescription=explanation };
            r.Status=statusLink; r.Panel.Controls.Add(statusLink);
            tips.SetToolTip(statusLink, explanation); tips.SetToolTip(r.StateIcon, explanation);
            statusLink.LinkClicked += delegate { tips.Hide(r.StateIcon); ToggleRow(r); };
            r.StateIcon.Cursor=Cursors.Hand;
            r.StateIcon.AccessibleName=statusLink.AccessibleName; r.StateIcon.AccessibleDescription=explanation;
            r.StateIcon.Click += delegate { tips.Hide(r.StateIcon); ToggleRow(r); };
            if(info.FixEffects)r.Fix=Link(r.Panel,"Turn effects on",delegate {DoEffects(g);},"Enable the game's additional PhysX effects using its supported configuration settings. Close the game first; the changed settings are backed up.");
            else if(g.PatchFps==-1)r.Fix=Link(r.Panel,"MadnessPatch",delegate {GetMadnessPatch(g);},Installer.PatchFpsText(-1)+"\nOpens its download page in your browser.");

            bool update=g.State==LoaderState.Outdated;
            r.Play=Btn(r.Panel,g.SetupIncomplete?"Repair":update?"Update":"Play",0,0,150,40,delegate {if(update)DoInstall(g);else Play(g);},false,
                g.SetupIncomplete?"Retry Mirror's Edge setup and restore its missing UnhobbleX files.":update?"Update UnhobbleX for this game. When it finishes, choose Play to launch.":"Launch normally using the game's existing display settings, then open Live monitor.");
            r.Play.Enabled=!g.Running;
            r.More=Btn(r.Panel,r.Expanded?"Hide":"Details",0,0,96,40,delegate {ToggleRow(r);},false,"Show or hide this game's explanation, folder, effects and actions");
            r.More.AccessibleName="Details for "+DisplayName(g.Def);

            // The opened details: the explanation first, then where the game is and which effects it has.
            string about = explanation.Replace("\n\n", " ").Replace("\n", " ");
            if (info.Kind == Kind.Ready && !string.IsNullOrEmpty(info.Line)) about += " " + info.Line;
            r.About=Caption(r,about,Ink,statusFont);
            r.LocCap=Caption(r,"Location",Dim,statusFont);
            r.Folder=Text_(r.Panel,g.Dir,0,0,400,18,Ink,statusFont);r.Folder.AutoEllipsis=false;tips.SetToolTip(r.Folder,g.Dir);
            r.EffCap=Caption(r,g.CoreOk?"Accelerated effects":"PhysX",Dim,statusFont);
            r.SupportDetail=g.CoreOk?Cap(Effects(g))+(g.Def.AppId==17410?" (experimental).":"."):FirstSentence(g.CoreText);
            r.SupportPower=g.CoreOk?"PhysX supported: "+Effects(g)+(g.Def.AppId==17410?" (experimental).":"."):FirstSentence(g.CoreText);
            if(info.Kind==Kind.Working)r.SupportPower+=" · confirmed "+g.Working;
            else if(!string.IsNullOrEmpty(info.Line)&&info.Kind!=Kind.NoSpeedUp)r.SupportPower+=" · "+info.Line;
            r.SupportColor=g.CoreOk?Ink:Bad;
            r.Support=Text_(r.Panel,r.SupportDetail,0,0,400,18,r.SupportColor,statusFont);
            r.Support.AutoEllipsis=false; r.Support.Visible=false;
            tips.SetToolTip(r.Support,r.SupportPower+"\n"+g.CoreText);
            if (g.PatchFps >= -1) { r.RateCap=Caption(r,"Frame rate",Dim,statusFont); r.Rate=Caption(r,Installer.PatchFpsText(g.PatchFps),Ink,statusFont); }
            if (g.Working != null) { r.SeenCap=Caption(r,"Last verified",Dim,statusFont); r.Seen=Caption(r,g.Working,Ink,statusFont); }
            if (update && !g.SetupIncomplete) { r.WhyCap=Caption(r,"Update details",Dim,statusFont); r.Why=Caption(r,"Installed loader files are older than this panel's bundled version.",Ink,statusFont); }

            if (!update && !g.SetupIncomplete)
                RowAction(r,"Reinstall","Reinstall",delegate {DoInstall(g);},"Install the UnhobbleX version bundled with this panel again. Close the game first; original files are backed up.",!g.Running);
            if (g.RuntimeMissing)
                RowAction(r,"Get PhysX…","Get PhysX…",delegate {GetPhysX(g);},"Open the PhysX System Software download page in your browser. Install it, then return here and choose Rescan Games.",true);
            if (g.PatchFps == -1)
                RowAction(r,"Get MadnessPatch…","Get MadnessPatch…",delegate {GetMadnessPatch(g);},"Open MadnessPatch's download page in your browser. Extract the ZIP into the game folder, next to "+g.Def.Exe+", then return here and choose Rescan Games.",true);
            if (g.Windowed >= 0)
                RowAction(r,g.Windowed==1?"Switch to fullscreen":"Switch to windowed",g.Windowed==1?"Fullscreen":"Windowed",delegate {DoWindowed(g);},
                    g.Windowed==1?"Run the game fullscreen again, at the resolution it had before. Close the game first.":"Run the game in a window that fits your screen, without the startup logos. Close the game first; the changed settings are backed up and come back when you switch back.",!g.Running);
            if (g.LargeAddress >= 0)
                RowAction(r,g.LargeAddress==1?"Back to 2 GB of memory":"Allow 4 GB of memory",g.LargeAddress==1?"2 GB memory":"4 GB memory",delegate {DoLargeAddress(g);},
                    g.LargeAddress==1?"Let the game use 2 GB of memory again, as it shipped. Close the game first.":"Let the game use 4 GB of memory instead of 2 GB (marks its exe Large Address Aware). At high settings it can run out of 2 GB, which shows as \"Can't upload texture\". Close the game first; a copy of the exe is kept.",!g.Running);
            RowAction(r,"Full details…","Details…",delegate {Details(g);},"Show the detected game folder, PhysX core and loader information, including why setup may be unavailable.",true);
            RowAction(r,"Open game folder","Open folder",delegate { try { Process.Start(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.Windows), "explorer.exe"), "\"" + g.Dir + "\""); } catch (Exception ex) { Say(ex.Message, Bad); } },"Open this game's installation folder in File Explorer.",true);
            RowAction(r,"Remove UnhobbleX","Remove",delegate {DoRemove(g);},"Remove UnhobbleX from this game and restore backed-up original files and settings. Close the game first.",!g.Running);
        }

        void Details(GameInfo g)
        {
            string pinned = Path.Combine(g.LoaderDir, "UnhobbleX_PhysX");
            string fx = g.Effects == 1 ? "on" : g.Effects == 0 ? (Installer.ShaderModelTooLow(g) ? "off: " + ShaderModelText(g) : "off") : Installer.ReadsEffects(g.Def) ? "not checked yet" : "set in the game (UnhobbleX can't read it for this game)";
            MessageBox.Show(this, DisplayName(g.Def) + "\n\nFolder: " + g.Dir + "\nUnhobbleX: " + (g.SetupIncomplete ? "setup incomplete" : g.State == LoaderState.Current ? "installed, current" : g.State == LoaderState.Outdated ? "installed, update available" : "not installed")
                + "\nPhysX: " + g.CoreText + (Directory.Exists(pinned) ? "\nUses the PhysX that came with the game (" + pinned + ")." : "")
                + "\nPhysX effects in the game: " + fx + (g.Def.Hint != null ? " (" + g.Def.Hint + ")" : "")
                + (g.LargeAddress >= 0 ? "\nMemory: " + (g.LargeAddress == 1 ? "4 GB (the exe is Large Address Aware)" : "2 GB (the exe is not Large Address Aware)") : "")
                + (g.PatchFps >= -1 ? "\nFrame rate: " + Installer.PatchFpsText(g.PatchFps) : "")
                + "\nLast verified: " + (g.Working ?? "not yet")
                + (g.LastRunNoWork ? "\nLatest checked log: parallel work was not confirmed. Menus, short runs and small workloads can cause this; it does not establish a fault." : "")
                + "\nLog of the last start: " + Path.Combine(g.LoaderDir, "physx_loader.log"),
                "Details", MessageBoxButtons.OK, MessageBoxIcon.Information);
        }

        // ---------------------------------------------------------------- actions
        // run an action that writes into the game folder; offer a restart as administrator when Windows refuses
        bool changingBusy;
        void SetOperationBusy(bool busy)
        {
            int scroll=Math.Max(0,-AutoScrollPosition.Y);
            changingBusy=true;
            try { operationBusy = busy; content.Enabled = !busy; AutoScrollPosition=new Point(0,scroll); }
            finally { changingBusy=false; }
            if (OperationStateChanged != null) OperationStateChanged(this, EventArgs.Empty);
        }
        public void ExplainBusy() { Say("Setup is still running. Wait for it to finish before closing UnhobbleX.", Warn); }
        void StartOperation(OperationRequest request)
        {
            if (operationBusy || closing) return;
            activeOperation = request;
            message = "";     // the last result would read as this operation's
            progress.Begin(request.Title ?? "Working on your games", request.Detail, request.Note ?? "Keep the games closed until this finishes.", request.Steps);
            SetOperationBusy(true);
            try { GameDiscovery.Start(operation, request); }
            catch { activeOperation = null; progress.End(); SetOperationBusy(false); Build(); throw; }
            Build();
            // Started from a row further down: bring the card into view (with the heading when it fits).
            int scroll = Math.Max(0, -AutoScrollPosition.Y);
            if (progress.Top < scroll || progress.Bottom > scroll + ClientSize.Height)
                AutoScrollPosition = new Point(0, progress.Bottom <= ClientSize.Height ? 0 : Math.Max(0, progress.Top - P(8)));
        }
        // A one-game operation: the card's title names the game and the line under the bar says what happens.
        static List<ProgressCard.Step> OneStep(GameInfo g, string verb) { return new List<ProgressCard.Step> { new ProgressCard.Step { Verb = verb, Name = DisplayName(g.Def) } }; }
        void OperationError(Exception ex, GameInfo game)
        {
            if (ex is UnauthorizedAccessException) { OfferElevation(); return; }
            if (ex is NoBackupException && game != null) OfferOriginalRepair(new List<GameInfo> { game });
            else Say(ex.Message, Bad);
        }
        // The game's own PhysXLoader.dll was replaced before UnhobbleX kept a copy, so Remove cannot put it back. The user chooses: let Steam
        // restore it first (then Remove again clears UnhobbleX's other files), remove UnhobbleX anyway and leave the game without a loader
        // until it is verified or reinstalled, or keep UnhobbleX.
        const string SteamVerifyPath = "Properties › Installed Files › Verify integrity of game files";
        string Names(List<GameInfo> games) { return string.Join(", ", games.ConvertAll(g => DisplayName(g.Def)).ToArray()); }
        // How to get a non-Steam copy's original files back, in the words of the store that installed it (Installer.StoreOf).
        string RepairSteps(List<GameInfo> games)
        {
            return string.Join("\n", games.ConvertAll(g => "• " + (
                g.Store == Installer.GogStore ? "In GOG Galaxy, open " + DisplayName(g.Def) + ", then the settings button next to Play › Manage installation › Verify / Repair."
                : g.Store == Installer.EpicStore ? "In the Epic Games Launcher, open Library, then " + DisplayName(g.Def) + "'s ••• menu › Manage › Verify."
                : "Repair or reinstall " + DisplayName(g.Def) + " from where you got it.")).ToArray());
        }
        void OfferOriginalRepair(List<GameInfo> games)
        {
            var steam = games.FindAll(g => g.Steam); var other = games.FindAll(g => !g.Steam);
            bool one = games.Count == 1;
            string msg = "UnhobbleX has no copy of the original PhysXLoader.dll for " + Names(games) + ", so it cannot put it back itself.\n\n";
            if (steam.Count > 0)
                msg += "Verify with Steam: Steam restores the original file (" + SteamVerifyPath + "). When it has finished, press Rescan Games, then Remove again"
                    + " to clear UnhobbleX's other files." + (other.Count > 0 ? " This works only for " + Names(steam) + "." : "") + "\n\n";
            if (other.Count > 0)
                msg += "To keep " + Names(other) + " working, get the original file back first, then press Remove again:\n" + RepairSteps(other) + "\n\n";
            msg += "Remove anyway: UnhobbleX deletes its loader now. " + (one ? "The game" : "These games") + " will not start until "
                + (steam.Count > 0 && other.Count == 0 ? "Steam verifies " + (one ? "its" : "their") + " files" : (one ? "its" : "their") + " original files are back") + ".";
            var buttons = new List<string>();
            if (steam.Count > 0) buttons.Add("Verify with Steam");
            buttons.Add("Remove anyway"); buttons.Add("Keep UnhobbleX");
            // Enter verifies with Steam when it can, and otherwise keeps UnhobbleX: never the choice that leaves a game unable to start.
            string choice = ChoiceDialog.Show(this, "Remove", msg, steam.Count > 0 ? 0 : buttons.Count - 1, buttons.ToArray());
            if (choice == "Verify with Steam") VerifyWithSteam(steam, "When it has finished, press Rescan Games, then Remove again.");
            else if (choice == "Remove anyway") RemoveWithoutOriginal(games);
        }
        void VerifyWithSteam(List<GameInfo> steam, string after)
        {
            try { foreach (var g in steam) Process.Start("steam://validate/" + g.Def.AppId); Say("Steam is verifying " + Names(steam) + ". " + after, Warn); }
            catch (Exception failure) { Say(failure.Message, Bad); }
        }
        void RemoveWithoutOriginal(List<GameInfo> games)
        {
            if (operationBusy) return;
            var removed = new List<GameInfo>();
            StartOperation(new OperationRequest { Color = Warn,
                Title = games.Count == 1 ? "Removing UnhobbleX from " + DisplayName(games[0].Def) : "Removing UnhobbleX",
                Detail = "Deleting UnhobbleX's loader and files.", Note = games.Count == 1 ? "Keep the game closed until this finishes." : "Keep these games closed until this finishes.",
                Steps = games.ConvertAll(g => new ProgressCard.Step { Verb = "Removing UnhobbleX from", Name = DisplayName(g.Def) }),
                Run = delegate(BackgroundWorker worker, OperationRequest request) {
                    foreach (var g in games) Installer.EnsureClosed(g.Def);
                    var failed = new List<string>();
                    for (int i = 0; i < games.Count; i++) {
                        var g = games[i];
                        Report(worker, i, ProgressCard.StepState.Working);
                        try { RemoveOne(g, true); removed.Add(g); Report(worker, i, ProgressCard.StepState.Done); }
                        catch (Exception ex) { failed.Add(DisplayName(g.Def) + ": " + ex.Message); Report(worker, i, ProgressCard.StepState.Failed); }
                    }
                    request.Message = (removed.Count > 0 ? "Removed UnhobbleX from " + Names(removed) + ". Get the original files back before playing: "
                            + (removed.Count == 1 ? "the game has" : "these games have") + " no PhysXLoader.dll now." : "")
                        + (failed.Count > 0 ? (removed.Count > 0 ? "\n" : "") + "Not removed: " + string.Join("; ", failed.ToArray()) : "");
                    request.Color = failed.Count > 0 && removed.Count == 0 ? Bad : Warn;
                },
                Done = delegate { if (removed.Count > 0) TellToRestoreOriginal(removed); } });
        }
        void TellToRestoreOriginal(List<GameInfo> removed)
        {
            var steam = removed.FindAll(g => g.Steam); var other = removed.FindAll(g => !g.Steam);
            bool one = removed.Count == 1;
            string msg = "UnhobbleX is removed from " + Names(removed) + ". " + (one ? "The game has" : "These games have") + " no PhysXLoader.dll now and will not start until "
                + (one ? "its" : "their") + " original files are back.\n\n";
            if (other.Count > 0) msg += RepairSteps(other) + "\n\n";
            if (steam.Count == 0) { MessageBox.Show(this, msg.TrimEnd(), "Remove", MessageBoxButtons.OK, MessageBoxIcon.Warning); return; }
            msg += "Steam puts the file back when it verifies the game (" + SteamVerifyPath + "). Let Steam verify " + Names(steam) + " now?";
            if (MessageBox.Show(this, msg, "Remove", MessageBoxButtons.YesNo, MessageBoxIcon.Warning) == DialogResult.Yes)
                VerifyWithSteam(steam, "The game" + (steam.Count == 1 ? "" : "s") + " can be played again when it has finished.");
        }
        void Guarded(GameInfo game, string verb, string detail, Action action, string done)
        {
            StartOperation(new OperationRequest { Game=game, Message=done, Color=Good,
                Title=verb+" "+DisplayName(game.Def), Detail=detail, Note="Keep the game closed until this finishes.", Steps=OneStep(game,verb),
                Run=delegate(BackgroundWorker worker, OperationRequest request) {
                    Report(worker,0,ProgressCard.StepState.Working); action(); Report(worker,0,ProgressCard.StepState.Done);
                } });
        }

        void InstallOne(GameInfo g)
        {
            if (g.Def.AppId == 17410) SceneLauncher.CheckMirrorSetup(g);
            Installer.Install(g);
            if (g.Def.AppId == 17410) SceneLauncher.ConfigureEnhanced(g, false);
            if (g.Def.AppId == 49520 && Installer.Bl2BridgeInstalled(g.Dir)) SceneLauncher.ConfigureEnhanced(g, true);     // the old SDK add-on would take Mode 3 over from the loader
        }

        static string ModeTip(GameInfo g)
        {
            GameDef d = g.Def;
            return d.AppId == 49520 ? " Select UnhobbleX+ for cheaper goo with the stock effects, or UnhobbleX Max for maximum particles, unlimited ammo and flight."
                 : d.AppId == 17410 ? " Select UnhobbleX+ for threaded stock effects, or UnhobbleX Max for extra glass and no-clip flight."
                 : d.AppId == 50130 ? " On the verified Classic build, select UnhobbleX+ for adaptive cloth and settled-debris collision sleep."
                 : d.AppId == 50280 ? " Select UnhobbleX+ for experimental adaptive cloth and settled-debris collision sleep." : "";
        }

        void DoInstall(GameInfo g)
        {
            if (operationBusy) return;
            if (!g.CoreOk && MessageBox.Show(this, g.CoreText + "\n\nThe game will still run normally with UnhobbleX in place, it just will not be any faster. Set it up anyway?", g.Def.Name,
                                             MessageBoxButtons.YesNo, MessageBoxIcon.Warning) != DialogResult.Yes) return;
            string verb = g.State == LoaderState.Original ? "Setting up" : g.State == LoaderState.Outdated ? "Updating" : g.SetupIncomplete ? "Repairing" : "Reinstalling";
            Guarded(g, verb, "Backing up the original files and adding UnhobbleX. Unpacking the game's own PhysX can take a few seconds.",
                           delegate { InstallOne(g); },
                           "Done: " + DisplayName(g.Def) + " is set up. Choose Play when you're ready; this panel connects by itself." + ModeTip(g));
        }
        void DoRemove(GameInfo g)
        {
            if (operationBusy) return;
            if (MessageBox.Show(this, "Remove UnhobbleX from " + DisplayName(g.Def) + " and put the game's original files back?", "Remove", MessageBoxButtons.YesNo, MessageBoxIcon.Question) != DialogResult.Yes) return;
            Guarded(g, "Removing UnhobbleX from", "Putting the game's original files back.", delegate { RemoveOne(g); }, DisplayName(g.Def) + ": UnhobbleX removed; the original files are back. Shared SDK and other mods are preserved.");
        }
        void RemoveOne(GameInfo g, bool withoutOriginal = false)
        {
            if (g.Def.AppId == 17410 && File.Exists(Path.Combine(g.Dir, "par_me_install.json"))) SceneLauncher.ConfigureEnhanced(g, true);
            if (g.Def.AppId == 49520 && Installer.Bl2BridgeInstalled(g.Dir)) SceneLauncher.ConfigureEnhanced(g, true);
            Installer.Remove(g, withoutOriginal);
        }
        // Removes UnhobbleX from every set-up game that is not running. Asks once and lists the games; a failure in one game does not stop the others.
        void DoRemoveAll(List<GameInfo> targets)
        {
            if (operationBusy) return;
            var list = targets.FindAll(g => !g.Running && g.State != LoaderState.Original);
            if (list.Count == 0) return;
            string names = string.Join("\n", list.ConvertAll(g => "  " + DisplayName(g.Def)).ToArray());
            if (MessageBox.Show(this, "Remove UnhobbleX and restore original game files for the following games?\n\n" + names + "\n\n(Running games will be skipped.)",
                                "Remove all", MessageBoxButtons.YesNo, MessageBoxIcon.Question, MessageBoxDefaultButton.Button2) != DialogResult.Yes) return;
            StartOperation(new OperationRequest {
                Title=list.Count==1?"Removing UnhobbleX from "+DisplayName(list[0].Def):"Removing UnhobbleX", Detail="Putting the original files back.",
                Note=list.Count==1?"Keep the game closed until this finishes.":"Keep these games closed until this finishes.",
                Steps=list.ConvertAll(g => new ProgressCard.Step { Verb="Removing UnhobbleX from", Name=DisplayName(g.Def) }),
                Run=delegate(BackgroundWorker worker, OperationRequest request) {
                foreach (var g in list) Installer.EnsureClosed(g.Def);
                var done=new List<string>(); var failed=new List<string>();
                for (int i=0;i<list.Count;i++) {
                    var g=list[i]; var state=ProgressCard.StepState.Failed;
                    Report(worker,i,ProgressCard.StepState.Working);
                    try { RemoveOne(g); done.Add(DisplayName(g.Def)); state=ProgressCard.StepState.Done; }
                    catch (NoBackupException) {
                        failed.Add(DisplayName(g.Def)+": no copy of its original PhysXLoader.dll is kept, so UnhobbleX is still in it");
                        (request.NoBackup ?? (request.NoBackup = new List<GameInfo>())).Add(g);
                    }
                    catch (Exception ex) { failed.Add(DisplayName(g.Def)+": "+ex.Message); }
                    Report(worker,i,state);
                }
                request.Message=(done.Count>0?"Removed UnhobbleX from "+string.Join(", ",done.ToArray())+". The original files are back.":"")
                    +(failed.Count>0?(done.Count>0?"\n":"")+"Not removed: "+string.Join("; ",failed.ToArray()):"");
                request.Color=failed.Count>0?Warn:Good;
            }});
        }
        void DoEffects(GameInfo g)
        {
            if (operationBusy) return;
            if (g.Running) { Say("Close " + DisplayName(g.Def) + " first: it rewrites its settings when it exits.", Warn); return; }
            bool sm = Installer.ShaderModelTooLow(g);
            if (sm && MessageBox.Show(this, DisplayName(g.Def) + " makes its PhysX effects only at shader model " + g.Def.CfgMinShaderModel + ", and it is set to " + g.ShaderModel
                    + ". Turning the effects on also sets shader model " + g.Def.CfgMinShaderModel + " in config.cfg (a copy of the old file is kept).\n\n" + ShaderModelSaves,
                    "Turn effects on", MessageBoxButtons.OKCancel, MessageBoxIcon.Question) != DialogResult.OK) return;
            Guarded(g, "Turning on PhysX effects in", "Changing the game's settings file. A copy of the old one is kept.", delegate { Installer.TurnOnPhysXEffects(g); },
                DisplayName(g.Def) + ": PhysX effects are on" + (sm ? ", at shader model " + g.Def.CfgMinShaderModel : "") + " (a copy of the old settings file was kept).");
        }

        void DoWindowed(GameInfo g)
        {
            if (operationBusy) return;
            if (g.Running) { Say("Close " + DisplayName(g.Def) + " first: it rewrites its settings when it exits.", Warn); return; }
            bool on = g.Windowed != 1; var size = on ? WindowFit(Installer.CfgSize(g), Screen.PrimaryScreen.WorkingArea.Size) : Size.Empty;
            Guarded(g, on ? "Switching to windowed mode in" : "Switching to fullscreen in", "Changing the game's settings files. A copy of the old ones is kept.",
                delegate { Installer.SetWindowed(g, on, size.Width, size.Height); },
                DisplayName(g.Def) + (on ? " runs in a " + size.Width + " × " + size.Height + " window now (startup logos off)." : " runs fullscreen again."));
        }
        void DoLargeAddress(GameInfo g)
        {
            if (operationBusy) return;
            if (g.Running) { Say("Close " + DisplayName(g.Def) + " first: Windows doesn't let its exe change while it runs.", Warn); return; }
            bool on = g.LargeAddress != 1;
            if (on && MessageBox.Show(this, DisplayName(g.Def) + " is a 32-bit game, so Windows gives it 2 GB of memory. At high settings it can run out, which shows as a \"Can't upload texture\" error. "
                    + "This sets one flag in " + g.Def.Exe + " (Large Address Aware) so it gets 4 GB.\n\nA copy of the original exe is kept: switching back, or Remove UnhobbleX, puts it back. "
                    + "Repairing the game (GOG Galaxy's Verify / Repair) also puts the original back.",
                    "Allow 4 GB of memory", MessageBoxButtons.OKCancel, MessageBoxIcon.Question) != DialogResult.OK) return;
            Guarded(g, on ? "Allowing 4 GB of memory in" : "Going back to 2 GB of memory in", on ? "Setting one flag in the game's exe. A copy of the original is kept." : "Putting the game's original exe back.",
                delegate { Installer.SetLargeAddress(g, on); },
                DisplayName(g.Def) + (on ? " can use 4 GB of memory now (a copy of the original exe was kept)." : " uses 2 GB of memory again, as it shipped."));
        }
        // The game's own resolution if a window that size (with its title bar) fits the work area, else the largest common size that does.
        internal static Size WindowFit(Size game, Size work)
        {
            int maxW = work.Width - 16, maxH = work.Height - 39;
            if (game.Width > 0 && game.Height > 0 && game.Width <= maxW && game.Height <= maxH) return game;
            foreach (var s in new[] { new Size(3440, 1440), new Size(2560, 1440), new Size(2560, 1080), new Size(1920, 1200), new Size(1920, 1080), new Size(1680, 1050), new Size(1600, 900), new Size(1366, 768) })
                if (s.Width <= maxW && s.Height <= maxH) return s;
            return new Size(1280, 720);
        }

        void DoSetUpFound(List<GameInfo> found)
        {
            if (operationBusy) return;
            var ok = found.FindAll(g => g.CoreOk && !g.Running);
            var skip = found.FindAll(g => !g.CoreOk || g.Running);
            if (ok.Count == 0) { Say("None of these can be set up now: " + string.Join("; ", skip.ConvertAll(g => DisplayName(g.Def) + (g.Running ? " is running" : ": " + FirstSentence(g.CoreText))).ToArray()), Warn); return; }
            DoAll(ok, skip);
        }

        // Sets up / updates the games and turns their PhysX effects on where they are off. Asks once, checks first that every folder can be written to, so the
        // administrator question (if any) comes before anything has changed.
        void DoAll(List<GameInfo> targets, List<GameInfo> skipped = null)
        {
            if (operationBusy) return;
            var install = targets.FindAll(g => !g.Running && (g.State != LoaderState.Current));
            var effects = targets.FindAll(g => !g.Running && Fixable(g));
            foreach (var g in install) if (g.Effects == 0 && !effects.Contains(g)) effects.Add(g);
            if (install.Count == 0 && effects.Count == 0) return;
            var text = new StringBuilder();
            var fresh = install.FindAll(g => g.State == LoaderState.Original); var upd = install.FindAll(g => g.State == LoaderState.Outdated);
            if (fresh.Count > 0) text.Append("Set up: " + string.Join(", ", fresh.ConvertAll(g => DisplayName(g.Def)).ToArray()) + "\n");
            if (upd.Count > 0) text.Append("Update: " + string.Join(", ", upd.ConvertAll(g => DisplayName(g.Def)).ToArray()) + "\n");
            if (effects.Count > 0) text.Append("Turn PhysX effects on: " + string.Join(", ", effects.ConvertAll(g => DisplayName(g.Def)).ToArray()) + "\n");
            foreach (var g in effects.FindAll(Installer.ShaderModelTooLow))
                text.Append(DisplayName(g.Def) + " also gets shader model " + g.Def.CfgMinShaderModel + " (now " + g.ShaderModel + "): its PhysX effects need it. " + ShaderModelSaves + "\n");
            if (skipped != null && skipped.Count > 0) text.Append("Skipped: " + string.Join(", ", skipped.ConvertAll(g => DisplayName(g.Def) + (g.Running ? " (running)" : " (Unsupported Build)")).ToArray()) + "\n");
            text.Append("\nThe original files are backed up. Close these games first.");
            if (MessageBox.Show(this, text.ToString(), "Set up UnhobbleX", MessageBoxButtons.OKCancel, MessageBoxIcon.Question) != DialogResult.OK) return;
            // One step per game: set up or update it, then turn its effects on where they are off.
            var order = new List<GameInfo>(install); foreach (var g in effects) if (!order.Contains(g)) order.Add(g);
            var steps = order.ConvertAll(g => new ProgressCard.Step { Name = DisplayName(g.Def),
                Verb = !install.Contains(g) ? "Turning on PhysX effects in" : g.State == LoaderState.Outdated ? "Updating" : "Setting up" });
            string title = steps.Count == 1 ? steps[0].Verb + " " + steps[0].Name : install.Count == 0 ? "Turning on PhysX effects" : fresh.Count == 0 ? "Updating your games" : "Setting up your games";
            StartOperation(new OperationRequest { Title=title, Steps=steps,
                Detail=steps.Count == 1 ? (install.Count > 0 ? "Backing up the original files and adding UnhobbleX." : "Changing the game's settings file. A copy of the old one is kept.") : "Checking that the game folders can be changed …",
                Note=(steps.Count == 1 ? "Keep the game closed until this finishes." : "Keep these games closed until this finishes.") + " The original files are backed up first.",
                Run=delegate(BackgroundWorker worker, OperationRequest request) {
                // Unique probe names cannot overwrite a user's file. Fail the preflight
                // before any installations if a folder cannot be written to.
                foreach (var g in install) {
                    Installer.EnsureClosed(g.Def);
                    string probe=Path.Combine(g.LoaderDir,"unhobblex_write_test_"+Guid.NewGuid().ToString("N")+".tmp");
                    try { using(File.Open(probe,FileMode.CreateNew,FileAccess.Write)) {} }
                    finally { if(File.Exists(probe))File.Delete(probe); }
                }
                var done=new List<string>(); var failed=new List<string>();
                for(int i=0;i<order.Count;i++) {
                    var g=order[i]; bool ok=true;
                    Report(worker,i,ProgressCard.StepState.Working);
                    if(install.Contains(g)) {
                        try { InstallOne(g); }
                        catch(Exception ex) { ok=false;failed.Add(DisplayName(g.Def)+": "+ex.Message); }
                    }
                    if(ok && effects.Contains(g)) {
                        try { Installer.TurnOnPhysXEffects(g); }
                        catch(Exception ex) { ok=false;failed.Add(DisplayName(g.Def)+" settings: "+ex.Message); }
                    }
                    if(ok)done.Add(DisplayName(g.Def));
                    Report(worker,i,ok?ProgressCard.StepState.Done:ProgressCard.StepState.Failed);
                }
                request.Message=(done.Count>0?"Done: "+string.Join(", ",done.ToArray())+". Start a game; this panel connects by itself.":"")
                    +(failed.Count>0?(done.Count>0?"\n":"")+"Not done: "+string.Join("; ",failed.ToArray()):"");
                request.Color=failed.Count>0?Warn:Good;
            }});
        }

        void OfferElevation()
        {
            if (MessageBox.Show(this, "Windows does not let this program write into the game's folder.\n\nRestart UnhobbleX as administrator and try again?", "Administrator rights needed",
                                MessageBoxButtons.YesNo, MessageBoxIcon.Question) != DialogResult.Yes) return;
            try { Process.Start(new ProcessStartInfo(Application.ExecutablePath, "--games") { Verb = "runas", UseShellExecute = true }); Application.Exit(); }
            catch (Exception) { Say("Not restarted (administrator rights were not granted).", Bad); }
        }

        internal static ProcessStartInfo PlayStartInfo(GameInfo g) {
            if (g.Steam) return new ProcessStartInfo("steam://rungameid/"+g.Def.AppId) {UseShellExecute=true};
            if (!g.Def.RunAsInvoker) return new ProcessStartInfo(Path.Combine(g.Dir,g.Def.Exe),g.Def.Args??"") {WorkingDirectory=g.Dir,UseShellExecute=true};
            // GOG's installer sets the compatibility flag RUNASADMIN on the exe: started as administrator, the game would ask for UAC and the panel (which
            // runs as the user) could not open its control block. RunAsInvoker for this start only; CreateProcess, so Windows never prompts.
            var psi = new ProcessStartInfo(Path.Combine(g.Dir,g.Def.Exe),g.Def.Args??"") {WorkingDirectory=g.Dir,UseShellExecute=false};
            psi.EnvironmentVariables["__COMPAT_LAYER"] = "RunAsInvoker";
            return psi;
        }
        void Play(GameInfo g)
        {
            if (operationBusy) return;
            try
            {
                Process.Start(PlayStartInfo(g));
                Say("Starting " + DisplayName(g.Def) + " …", Good);
            }
            catch (Exception ex) { Say(ex.Message, Bad); }
        }

        void GetPhysX(GameInfo g)
        {
            if (operationBusy) return;
            try { Process.Start(Installer.PhysXDownload); Say("Install the PhysX System Software, then press Rescan Games.", Warn); }
            catch (Exception ex) { Say(ex.Message, Bad); }
        }

        void GetMadnessPatch(GameInfo g)
        {
            if (operationBusy) return;
            try { Process.Start(Installer.MadnessPatchDownload); Say("Extract MadnessPatch.zip into " + g.Dir + " (next to " + g.Def.Exe + "), then press Rescan Games. Close the game first.", Info); }
            catch (Exception ex) { Say(ex.Message, Bad); }
        }

        void AddExecutable()
        {
            if (operationBusy) return;
            using (var dialog = new OpenFileDialog { Title = "Choose the game's main executable",
                Filter = "Game executables (*.exe)|*.exe", RestoreDirectory = true })
            {
                if (dialog.ShowDialog(this) != DialogResult.OK) return;
                string problem;
                var game = Installer.IdentifyExecutable(dialog.FileName, out problem);
                AddGame(game, problem ?? "Choose a supported game's main .exe. If it isn't recognized, verify the game files and try again.");
            }
        }

        void AddFolder()
        {
            if (operationBusy) return;
            var path = FolderPicker.Pick(this, "Choose the game's folder (the one that contains its .exe)",
                "Choose the folder of a supported game, e.g. Borderlands 2, Metro 2033, Mafia II, Cryostasis or the Cryostasis Tech Demo (the one that contains the game's .exe).");
            if (path == null) return;
            string problem;
            var g = Installer.IdentifyFolder(path, out problem);
            AddGame(g, problem ?? "No supported game found in that folder (it needs the game's .exe).");
        }

        void AddGame(GameInfo g, string problem)
        {
            if (g == null) { Say(problem, Bad); return; }
            Installer.RememberFolder(g.Dir); extra.Add(g);
            GameDiscovery.Invalidate();
            ShowSelection(g);
            Say(DisplayName(g.Def) + " found.", Good);
        }

        void ShowSelection(GameInfo g)
        {
            for (int i = 0; i < games.Count; i++) if (games[i].Def == g.Def) games[i] = g;
        }

        protected override void Dispose(bool disposing)
        {
            if (disposing)
            {
                closing = true; HideStatusHelp();
                if (statusHelpPopup != null) { statusHelpPopup.Dispose(); statusHelpPopup=null; }
                statusPopupTimer.Dispose(); discovery.Dispose(); iconWorker.Dispose(); operation.Dispose(); resizeLayout.Dispose(); tips.Dispose();
            }
            // Hidden child controls can still create their native handles during teardown.
            // Keep their shared fonts and images alive until that teardown has finished.
            base.Dispose(disposing);
            if(disposing){
                foreach (var f in new[] { titleFont, subFont, nameFont, statusFont, buttonFont, smallFont }) f.Dispose();
                foreach (var b in icons.Values) b.Dispose();
            }
        }
    }

    // The Explorer-style folder picker (Vista+ IFileOpenDialog in folder mode). .NET Framework's FolderBrowserDialog
    // only offers the old tree dialog; the classic one is still the fallback if the COM dialog can't be created.
    static class FolderPicker
    {
        public static string Pick(IWin32Window owner, string title, string fallbackDescription)
        {
            IFileDialog d = null;
            try { d = (IFileDialog)new FileOpenDialogRCW(); }
            catch (Exception) { }
            if (d == null)
                using (var f = new FolderBrowserDialog { Description = fallbackDescription, ShowNewFolderButton = false })
                    return f.ShowDialog(owner) == DialogResult.OK ? f.SelectedPath : null;
            try
            {
                uint opts; d.GetOptions(out opts);
                d.SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR);
                d.SetTitle(title);
                if (d.Show(owner != null ? owner.Handle : IntPtr.Zero) != 0) return null;   // cancelled (or failed)
                IShellItem item; d.GetResult(out item);
                string path; item.GetDisplayName(SIGDN_FILESYSPATH, out path);
                Marshal.ReleaseComObject(item);
                return path;
            }
            finally { Marshal.ReleaseComObject(d); }
        }

        const uint FOS_NOCHANGEDIR = 0x8, FOS_PICKFOLDERS = 0x20, FOS_FORCEFILESYSTEM = 0x40, FOS_PATHMUSTEXIST = 0x800;
        const uint SIGDN_FILESYSPATH = 0x80058000;

        [ComImport, Guid("DC1C5A9C-E88A-4dde-A5A1-60F82A20AEF7")] class FileOpenDialogRCW { }

        [ComImport, Guid("42f85136-db7e-439c-85f1-e4075d135fc8"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
        interface IFileDialog
        {
            [PreserveSig] int Show(IntPtr parent);
            void SetFileTypes(uint count, IntPtr specs);
            void SetFileTypeIndex(uint index);
            void GetFileTypeIndex(out uint index);
            void Advise(IntPtr events, out uint cookie);
            void Unadvise(uint cookie);
            void SetOptions(uint fos);
            void GetOptions(out uint fos);
            void SetDefaultFolder(IShellItem item);
            void SetFolder(IShellItem item);
            void GetFolder(out IShellItem item);
            void GetCurrentSelection(out IShellItem item);
            void SetFileName([MarshalAs(UnmanagedType.LPWStr)] string name);
            void GetFileName([MarshalAs(UnmanagedType.LPWStr)] out string name);
            void SetTitle([MarshalAs(UnmanagedType.LPWStr)] string title);
            void SetOkButtonLabel([MarshalAs(UnmanagedType.LPWStr)] string text);
            void SetFileNameLabel([MarshalAs(UnmanagedType.LPWStr)] string label);
            void GetResult(out IShellItem item);
        }

        [ComImport, Guid("43826D1E-E718-42EE-BC55-A1E261C37BFE"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
        interface IShellItem
        {
            void BindToHandler(IntPtr pbc, ref Guid bhid, ref Guid riid, out IntPtr ppv);
            void GetParent(out IShellItem parent);
            void GetDisplayName(uint sigdn, [MarshalAs(UnmanagedType.LPWStr)] out string name);
            void GetAttributes(uint mask, out uint attribs);
            void Compare(IShellItem other, uint hint, out int order);
        }
    }

    // A message box whose buttons say what they do. Returns the chosen button's text, or null for the last (safe) choice, Esc and the close
    // button. `preferred` is the button Enter presses and that has the focus at first.
    static class ChoiceDialog
    {
        public static string Show(IWin32Window owner, string title, string text, int preferred, params string[] choices)
        {
            using (var form = Build(title, text, preferred, choices))
                return form.ShowDialog(owner) == DialogResult.OK ? (string)form.Tag : null;
        }
        internal static Form Build(string title, string text, int preferred, string[] choices)
        {
            var form = new Form { Text = title, FormBorderStyle = FormBorderStyle.FixedDialog, MaximizeBox = false, MinimizeBox = false, ShowInTaskbar = false,
                StartPosition = FormStartPosition.CenterParent, AutoScaleMode = AutoScaleMode.Dpi, AutoScaleDimensions = new SizeF(96f, 96f),
                Font = new Font("Segoe UI", 9f), BackColor = Color.White, AutoSize = true, AutoSizeMode = AutoSizeMode.GrowAndShrink };
            var layout = new TableLayoutPanel { AutoSize = true, AutoSizeMode = AutoSizeMode.GrowAndShrink, ColumnCount = 1, Padding = new Padding(18, 16, 18, 14) };
            var message = new Label { Text = text, AutoSize = true, MaximumSize = new Size(470, 0), Margin = new Padding(0, 0, 0, 16), UseMnemonic = false };
            var row = new FlowLayoutPanel { AutoSize = true, AutoSizeMode = AutoSizeMode.GrowAndShrink, FlowDirection = FlowDirection.RightToLeft, Anchor = AnchorStyles.Right, Margin = Padding.Empty, WrapContents = false };
            // Right to left: add the last (safe) choice first so the buttons read in the given order.
            for (int i = choices.Length - 1; i >= 0; i--)
            {
                string choice = choices[i]; bool safe = i == choices.Length - 1;
                var button = new Button { Text = choice, AutoSize = true, MinimumSize = new Size(110, 30), Padding = new Padding(8, 0, 8, 0), Margin = new Padding(8, 0, 0, 0), UseMnemonic = false };
                if (safe) { button.DialogResult = DialogResult.Cancel; form.CancelButton = button; }
                else button.Click += delegate { form.Tag = choice; form.DialogResult = DialogResult.OK; };
                if (i == preferred) form.AcceptButton = button;
                row.Controls.Add(button);
            }
            layout.Controls.Add(message, 0, 0); layout.Controls.Add(row, 0, 1);
            form.Controls.Add(layout);
            if (form.AcceptButton != null) form.ActiveControl = (Control)form.AcceptButton;
            return form;
        }
    }
}
