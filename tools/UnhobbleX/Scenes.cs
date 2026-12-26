using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Diagnostics;
using System.Drawing;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Security.AccessControl;
using System.Security.Cryptography;
using System.Security.Principal;
using System.Text;
using System.Web.Script.Serialization;
using System.Windows.Forms;

namespace UnhobbleX
{
    public class TestScene
    {
        public string Id, Game, Name, Route, Description, Kind;
        public int MinimumSeconds, SegmentStartSeconds, SegmentDurationSeconds;
        public bool Verified;
        public override string ToString() { return Name; }
    }

    // A take is a recorded run in scripts\takes, named Take.<file>.json. The game launcher interprets its action data.
    public class SceneTake
    {
        public string Resource, Kind, Map, Title, ModeSchedule;
        public double Duration;
        public double MeasureFrom;                                       // seconds of the take before its measured window (Metro fire takes: chapter screen and intro)
        public double Measured { get { return Duration - MeasureFrom; } }
    }

    static class SceneLauncher
    {
        public static readonly string[] DisplayModes = { "window1080", "window720", "fullscreen" };
        public static string DisplayName(string mode) { return mode=="fullscreen"?"Fullscreen · max graphics settings":mode=="window720"?"720p windowed · free mouse":"1080p windowed · free mouse"; }
        public static void ConfigureBackgroundLaunch(CheckBox toggle, ReadableToolTip tips) {
            toggle.Text="Open behind other windows"; toggle.Checked=false;
            tips.SetToolTip(toggle,"Start windowed scenes behind other apps without taking keyboard focus. Off by default: the game opens in front. Applies to the next launch. Fullscreen opens normally. Video recording needs the game visible and turns this option off.");
        }
        // Virtual desktops in Task View order: Explorer keeps their IDs, 16 bytes each, in VirtualDesktopIDs; CurrentVirtualDesktop is the one shown.
        public static void FillVirtualDesktops(ComboBox picker) {
            int keep = picker.SelectedItem is DesktopChoice ? ((DesktopChoice)picker.SelectedItem).Number : 0;
            byte[] ids = null, current = null;
            try { using (var key = Microsoft.Win32.Registry.CurrentUser.OpenSubKey(@"Software\Microsoft\Windows\CurrentVersion\Explorer\VirtualDesktops")) {
                if (key != null) { ids = key.GetValue("VirtualDesktopIDs") as byte[]; current = key.GetValue("CurrentVirtualDesktop") as byte[]; } } } catch { }
            picker.Items.Clear(); picker.Items.Add(new DesktopChoice { Number = 0, Text = "This desktop" });
            int count = ids == null ? 0 : ids.Length / 16;
            for (int i = 0; i < count; i++) {
                bool shown = current != null && current.Length == 16 && Enumerable.Range(0, 16).All(b => ids[i * 16 + b] == current[b]);
                if (!shown) picker.Items.Add(new DesktopChoice { Number = i + 1, Text = "Desktop " + (i + 1) });
            }
            picker.SelectedIndex = Math.Max(0, picker.Items.Cast<DesktopChoice>().ToList().FindIndex(d => d.Number == keep));
        }
        public sealed class DesktopChoice { public int Number; public string Text; public override string ToString() { return Text; } }
        public static void ConfigureVirtualDesktop(Label label, ComboBox picker, ReadableToolTip tips) {
            FillVirtualDesktops(picker); picker.DropDown += delegate { FillVirtualDesktops(picker); };
            tips.SetToolTip(picker, "Open a windowed scene on another virtual desktop (Task View, Win+Tab), so it runs while you keep working on this one. The game opens there without taking focus and keeps running at full speed; switch to that desktop to watch it. Add desktops in Task View.");
            tips.SetToolTip(label, tips.GetToolTip(picker));
        }
        public static void ConfigureDisplay(ComboBox picker, ReadableToolTip tips) {
            foreach(string mode in DisplayModes)picker.Items.Add(DisplayName(mode)); picker.SelectedIndex=0;
            tips.SetToolTip(picker,"Windowed tests start with the mouse free. Click inside the game to capture it. Press Esc or switch away to release it. Fullscreen uses the main monitor's desktop resolution and normal mouse capture. It defaults to the game's highest graphics settings, including anti-aliasing. Original display and graphics settings are restored after the test.");
        }
        public static bool SupportsMetroSsaa(TestScene scene) { return scene != null && scene.Game == "MetroLL" && scene.Route.StartsWith("map:", StringComparison.Ordinal); }
        public static void ConfigureMetroSsaa(Label label, ComboBox picker, ReadableToolTip tips)
        {
            picker.Items.AddRange(new object[] { "Default", "Off", "0.5x", "2x", "3x", "4x" });
            picker.SelectedIndex = 0;
            tips.SetToolTip(picker, "Set supersampling for this level. Default uses 4x in fullscreen and your saved SSAA setting in windowed mode. Higher levels cost more GPU performance.");
            tips.SetToolTip(label, tips.GetToolTip(picker));
        }
        public static TestScene[] Catalog()
        {
            return new JavaScriptSerializer().Deserialize<TestScene[]>(File.ReadAllText(AppFiles.Need("SceneCatalog.json")));
        }

        public static SceneTake[] Takes()
        {
            var takes = new List<SceneTake>();
            string folder = AppFiles.Root == null ? null : Path.Combine(AppFiles.Root, TakesFolder);
            if (folder == null || !Directory.Exists(folder)) return takes.ToArray();
            // A take is named Take.<file> after its file in scripts\takes, as the benchmark list refers to it.
            foreach (var name in Directory.GetFiles(folder, "*.json").Select(f => "Take." + Path.GetFileName(f)).OrderBy(n => n, StringComparer.Ordinal))
                try {
                    {
                        var take = new JavaScriptSerializer { MaxJsonLength = 16 * 1024 * 1024 }.Deserialize<Dictionary<string, object>>(File.ReadAllText(Path.Combine(folder, name.Substring(5))));
                        object kind, map, title, duration, schedule, measureFrom;
                        if (!take.TryGetValue("kind", out kind)) continue;
                        string format = kind as string;
                        string routeKey = format == "bl2-demo-take" || format == "metro-fire-take" ? "map" : format == "mafia-street-take" ? "scene" : null;
                        if (routeKey == null || !take.TryGetValue(routeKey, out map) || !(map is string)) continue;
                        take.TryGetValue("mode_schedule", out schedule); take.TryGetValue("title", out title); take.TryGetValue("duration", out duration); take.TryGetValue("measure_from_ms", out measureFrom);
                        takes.Add(new SceneTake { Resource = name, Kind = format, Map = (string)map, Title = title as string, ModeSchedule = schedule as string, Duration = duration == null ? 0 : Convert.ToDouble(duration, System.Globalization.CultureInfo.InvariantCulture),
                            MeasureFrom = measureFrom == null ? 0 : Convert.ToDouble(measureFrom, System.Globalization.CultureInfo.InvariantCulture) / 1000.0 });
                    }
                } catch (Exception) { }                                 // a malformed take is left out of the list, not fatal to the panel
            return takes.ToArray();
        }

        const string TakesFolder = @"scripts\takes";
        // The files a scene or game setup script may use, in the layout of UnhobbleX-files (and the source tree).
        static readonly string[] SceneFiles = { "SceneCatalog.json", @"loader\PhysXLoader.dll", @"loader\mafia2de\version.dll", @"tools\SceneDisplay.ps1", @"tools\GamePaths.ps1",
            @"tools\PhysXCallCapture.cs", @"tools\me_glass_asset.ps1", @"tools\me_flyby_full.ps1",
            @"scripts\FixPhysx_SceneLauncher.ps1", @"scripts\ArkhamGOTY_Benchmark_Direct_TEST.ps1", @"scripts\ArkhamCity_Benchmark.ps1",
            @"scripts\BL2_StressScene.ps1", @"scripts\BL2_EnableEnhanced.ps1", @"scripts\Cryo_TestScene.ps1", @"scripts\Alice_TestScene.ps1", @"scripts\Mafia2_TestMode3.ps1",
            @"scripts\Metro_TestScene.ps1", @"scripts\ME_EnableEnhanced.ps1", @"scripts\ME_TestMode3.ps1" };
        // The packaged launcher uses the game configuration after the first normal launch.
        // A private development checkout's quick launcher can also start scenes without it; it isn't published (PRIVATE_ONLY in tools/release.py).

        internal const string MeQuickLaunchFile = @"tools\me_quick_launch.ps1";
        static readonly string[] OptionalSceneFiles = { MeQuickLaunchFile };
        internal static bool HasMeQuickLaunch { get { string root = AppFiles.Root; return root != null && File.Exists(Path.Combine(root, MeQuickLaunchFile)); } }
        internal static bool CanStartMirrorScene { get { return HasMeQuickLaunch || File.Exists(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.MyDocuments), @"EA Games\Mirror's Edge\TdGame\Config\TdEngine.ini")); } }
        internal const string MeQuickLaunchNote = "Start Mirror's Edge normally once to create TdEngine.ini, close the game, then press Refresh.";

        // The scene scripts run from UnhobbleX-files (see AppFiles) where they are. They run with this process's rights, so an elevated panel
        // first copies them to a folder that only administrators can write: an unelevated program of the same user could otherwise swap a
        // script just before it runs as administrator.
        static string adminCopy;
        // The administrators-only copy is the one thing outside UnhobbleX's own folder: it goes when the panel closes.
        internal static void RemoveAdminCopy()
        {
            if (adminCopy == null) return;
            try { if (Directory.Exists(adminCopy)) Directory.Delete(adminCopy, true); } catch (Exception) { }
        }
        // The full path of the scene launcher script, in the folder the scripts run from.
        static string LauncherScript()
        {
            foreach (var file in SceneFiles) AppFiles.Need(file);
            if (!IsElevated()) return AppFiles.Need(@"scripts\FixPhysx_SceneLauncher.ps1");
            string id = Assembly.GetExecutingAssembly().ManifestModule.ModuleVersionId.ToString("N");
            string root = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.CommonApplicationData), "UnhobbleX");
            string scenes = Path.Combine(root, "scenes"), dir = Path.Combine(scenes, id);
            EnsureAdministratorsOnlyDirectory(root); EnsureAdministratorsOnlyDirectory(scenes); EnsureAdministratorsOnlyDirectory(dir);
            adminCopy = root;
            // One copy per panel build: copies from earlier builds are removed (best effort; one in use by a running scene stays until next time).
            try { foreach (var old in Directory.GetDirectories(scenes)) if (!string.Equals(Path.GetFileName(old), id, StringComparison.OrdinalIgnoreCase)) try { Directory.Delete(old, true); } catch (Exception) { } } catch (Exception) { }
            var files = SceneFiles.ToList();
            foreach (var file in OptionalSceneFiles) {
                if (File.Exists(Path.Combine(AppFiles.Root, file))) files.Add(file);
                else try { File.Delete(Path.Combine(dir, file)); } catch (Exception) { }   // taken out since an earlier copy
            }
            string takes = Path.Combine(AppFiles.Root, TakesFolder);
            if (Directory.Exists(takes)) files.AddRange(Directory.GetFiles(takes, "*.json").Select(f => Path.Combine(TakesFolder, Path.GetFileName(f))));
            foreach (var file in files) {
                string target = Path.Combine(dir, file);
                Directory.CreateDirectory(Path.GetDirectoryName(target));   // inherits the administrators-only list
                WriteVerified(File.ReadAllBytes(Path.Combine(AppFiles.Root, file)), target);
            }
            return Path.Combine(dir, @"scripts\FixPhysx_SceneLauncher.ps1");
        }

        static bool IsElevated()
        {
            try { using (var me = WindowsIdentity.GetCurrent()) return new WindowsPrincipal(me).IsInRole(WindowsBuiltInRole.Administrator); }
            catch (Exception) { return false; }
        }

        // Leaves a file that already holds these bytes alone (a running script may have it open), otherwise writes it and reads it back.
        static void WriteVerified(byte[] bytes, string path)
        {
            if (File.Exists(path) && SameBytes(File.ReadAllBytes(path), bytes)) return;
            File.WriteAllBytes(path, bytes);
            if (!SameBytes(File.ReadAllBytes(path), bytes)) throw new IOException("A launcher file changed while it was being written: " + Path.GetFileName(path));
        }

        static bool SameBytes(byte[] a, byte[] b)
        {
            if (a.Length != b.Length) return false;
            using (var sha = SHA256.Create()) {
                byte[] x = sha.ComputeHash(a), y = sha.ComputeHash(b);
                for (int i = 0; i < x.Length; i++) if (x[i] != y[i]) return false;
            }
            return true;
        }

        // Creates the folder with only SYSTEM and Administrators in its access list. A folder that already exists must be owned by them and
        // list nobody else, otherwise another program prepared it: stop rather than run scripts from it.
        static void EnsureAdministratorsOnlyDirectory(string path)
        {
            var admins = new SecurityIdentifier(WellKnownSidType.BuiltinAdministratorsSid, null);
            var system = new SecurityIdentifier(WellKnownSidType.LocalSystemSid, null);
            if (!Directory.Exists(path)) {
                var security = new DirectorySecurity();
                security.SetAccessRuleProtection(true, false);
                foreach (var sid in new[] { admins, system })
                    security.AddAccessRule(new FileSystemAccessRule(sid, FileSystemRights.FullControl, InheritanceFlags.ContainerInherit | InheritanceFlags.ObjectInherit, PropagationFlags.None, AccessControlType.Allow));
                try { security.SetOwner(admins); Directory.CreateDirectory(path, security); }   // a policy that makes the creator the owner would let this user's unelevated programs rewrite the list
                catch (Exception ex) { if (!(ex is UnauthorizedAccessException || ex is IOException || ex is InvalidOperationException)) throw; security.SetOwner(WindowsIdentity.GetCurrent().User); Directory.CreateDirectory(path, security); }
            }
            var actual = Directory.GetAccessControl(path);
            var owner = actual.GetOwner(typeof(SecurityIdentifier)) as SecurityIdentifier;
            bool trusted = actual.AreAccessRulesProtected && owner != null && (owner.Equals(admins) || owner.Equals(system));
            foreach (FileSystemAccessRule rule in actual.GetAccessRules(true, false, typeof(SecurityIdentifier)))
                if (rule.AccessControlType == AccessControlType.Allow && !rule.IdentityReference.Equals(admins) && !rule.IdentityReference.Equals(system)) trusted = false;
            if (!trusted) throw new UnauthorizedAccessException(path + " is not private to administrators. Delete it as an administrator and try again.");
        }

        static string PowerShellPath { get { return Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.System), @"WindowsPowerShell\v1.0\powershell.exe"); } }

        // Every script the panel runs starts here. A panel opened from PowerShell 7 inherits its module folders (PSModulePath), and Windows PowerShell
        // then has no Get-FileHash. Without the variable, Windows PowerShell uses its own folders.
        static ProcessStartInfo PowerShellStart(string args)
        {
            Environment.SetEnvironmentVariable("PSModulePath", null);
            return new ProcessStartInfo(PowerShellPath, args) { UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true, RedirectStandardError = true };
        }

        // The script's own message is the first thing PowerShell writes for an error; the "At line ..." position block after it is for us, not the player.
        // PowerShell cuts a long message into pieces of the console's width, in the middle of words: put them together again.
        static string ErrorMessage(string error)
        {
            var lines = error.Split(new[] { "\r\n", "\n" }, StringSplitOptions.None).SkipWhile(l => l.Trim().Length == 0).ToArray();
            if (lines.Length == 0) return null;
            int width = lines.Max(l => l.Length), last = 0;
            while (lines[last].Length == width && last + 1 < lines.Length && !lines[last + 1].StartsWith("At ") && !lines[last + 1].StartsWith("+ ")) last++;
            return string.Concat(lines.Take(last + 1)).Trim();
        }

        public static void ConfigureEnhanced(GameInfo game, bool remove)
        {
            RunEnhancedSetup(game, remove, false);
        }

        public static void CheckMirrorSetup(GameInfo game)
        {
            RunEnhancedSetup(game, false, true);
        }

        static void RunEnhancedSetup(GameInfo game, bool remove, bool dryRun)
        {
            string script = Path.Combine(Path.GetDirectoryName(LauncherScript()), game.Def.AppId == 17410 ? "ME_EnableEnhanced.ps1" : "BL2_EnableEnhanced.ps1");
            var info = PowerShellStart("-NoProfile -NonInteractive -ExecutionPolicy Bypass -File " + Quote(script) + " -GameDirectory " + Quote(game.Dir) + (remove ? " -Remove" : "") + (dryRun ? " -DryRun" : ""));
            using (var p = Process.Start(info)) {
                string output = p.StandardOutput.ReadToEnd(), error = p.StandardError.ReadToEnd();
                p.WaitForExit();
                if (p.ExitCode != 0) throw new IOException(ErrorMessage(error) ?? output.Trim());
            }
        }

        static string Quote(string value)
        {
            if (value.IndexOf('"') >= 0) throw new ArgumentException("A launcher path contains a quote.");
            return "\"" + value.TrimEnd('\\') + "\"";
        }

        public static Process Start(TestScene scene, GameInfo game, int seconds, DataReceivedEventHandler output, string hookMode = "all", int previousLauncherPid = 0, string previousCleanupReceipt = null, string cleanupReceipt = null, string displayMode = "window1080", bool backgroundLaunch = false, string take = null, string segmentStopFile = null, string metroSsaa = null, int virtualDesktop = 0, int frameBenchmark = 0)
        {
            var preset = take == null ? null : Takes().FirstOrDefault(t => t.Resource == take);
            if(preset != null && !string.IsNullOrEmpty(preset.ModeSchedule)) hookMode = "enhanced";
            string script = LauncherScript();
            string args = "-NoLogo -NoProfile -NonInteractive -ExecutionPolicy Bypass -File " + Quote(script)
                + " -Game " + scene.Game + " -SceneId " + scene.Id + " -GameDirectory " + Quote(game.Dir)
                + " -ControlPanelPid " + Process.GetCurrentProcess().Id + " -CloseAfterSeconds " + seconds + " -HookMode " + hookMode;
            args += " -RestartRunning";
            if(Array.IndexOf(DisplayModes,displayMode)<0)throw new ArgumentException("Unknown display mode");
            args += " -DisplayMode " + displayMode;
            if(backgroundLaunch && displayMode!="fullscreen")args+=" -BackgroundLaunch";
            if(virtualDesktop>0 && displayMode!="fullscreen")args+=" -VirtualDesktop "+virtualDesktop;   // the loader moves the game window there
            if (metroSsaa != null) args += " -MetroSsaa " + Quote(metroSsaa);
            if (previousLauncherPid > 0) args += " -PreviousLauncherPid " + previousLauncherPid + " -PreviousCleanupReceipt " + Quote(previousCleanupReceipt);
            if (cleanupReceipt != null) args += " -CleanupReceipt " + Quote(cleanupReceipt);
            if (segmentStopFile != null) args += " -SegmentStopFile " + Quote(segmentStopFile);
            if (take != null) {                                         // a recorded take replays in this run's one mode
                if (!take.StartsWith("Take.") || take.IndexOfAny(Path.GetInvalidFileNameChars()) >= 0) throw new ArgumentException("Invalid take");
                args += " -ReplayTrack " + Quote(Path.Combine(Path.GetDirectoryName(script), "takes", take.Substring(5))) + " -ReplayModes " + hookMode;
            }
            var p = new Process { StartInfo = PowerShellStart(args) };
            if(frameBenchmark!=0)p.StartInfo.EnvironmentVariables["PXPAR_FRAME_BENCH"]=frameBenchmark.ToString();
            p.OutputDataReceived += output; p.ErrorDataReceived += output;
            try { p.Start(); p.BeginOutputReadLine(); p.BeginErrorReadLine(); return p; }
            catch { p.Dispose(); throw; }
        }
    }

    // Composited painting renders the list, description and buttons off-screen together,
    // so resizing does not flash their native white backgrounds.
    sealed class ComposedContentPanel : Panel
    {
        public ComposedContentPanel() { DoubleBuffered = true; ResizeRedraw = true; }
        protected override CreateParams CreateParams { get { var cp = base.CreateParams; cp.ExStyle |= 0x02000000; return cp; } }
    }

    sealed class SteadyListBox : ListBox
    {
        public SteadyListBox() { DoubleBuffered = true; ResizeRedraw = true; }
    }

    sealed class SteadyLabel : Label
    {
        public SteadyLabel() { DoubleBuffered = true; }
    }

    // What every tab says about NVIDIA GPU PhysX, in one place: a status chip beside the page title opens the one full explanation, and each tab adds a
    // single line about what GPU PhysX means there.
    static class GpuNotice
    {
        public const string PopupTitle = "PhysX runs on your graphics card";
        public const string Games = "Updating adds the overlay and recording. It doesn't change PhysX speed on the GPU.";
        public const string Scenes = "Scenes run on GPU PhysX and record performance. UnhobbleX modes aren't offered.";
        public const string Monitor = ModeView.GpuNoEffect;
        public const string Benchmarks = "Runs on GPU PhysX and records performance. To compare with UnhobbleX, set the PhysX processor to CPU in NVIDIA Control Panel, restart the game, and record again.";
        public static string ShortCard(string card)
        {
            if (string.IsNullOrEmpty(card)) return null;
            return card.Replace("NVIDIA GeForce ", "").Replace("NVIDIA ", "").Trim();
        }
        public static string ChipText(string card) { string s = ShortCard(card); return "PhysX: GPU" + (s == null ? "" : " · " + s); }
        public static string Detail(string card)
        {
            return (string.IsNullOrEmpty(card) ? "The NVIDIA graphics card" : card) + ", set in NVIDIA Control Panel. UnhobbleX shows and records performance here. To speed PhysX up with UnhobbleX, set the PhysX processor to CPU and restart the game."
                + (GpuPhysXSupport.IsBlackwell(card) ? "\n\nRTX 50-series cards have no 32-bit CUDA: NVIDIA's driver runs GPU PhysX on them only for the games on its list (Arkham City, Borderlands 2, Mafia II, Metro 2033, Metro: Last Light, Mirror's Edge). Any other game runs its PhysX on the CPU, where UnhobbleX speeds it up." : "");
        }
    }

    // Shown on Test scenes and Benchmarks while the selected game is found but UnhobbleX isn't set up in it. Those tabs don't need it set up:
    // every run puts the UnhobbleX loader into the game for the run and the game's original files back when it closes (Start-UnhobbleXDisplayRun
    // in SceneDisplay.ps1). The link opens Games / install.
    static class SetupNotice
    {
        const string LinkText = "set it up on the Games tab";
        public static LinkLabel Create()
        {
            var note = new LinkLabel { ForeColor = Color.DimGray, Visible = false, UseCompatibleTextRendering = false };
            note.LinkClicked += delegate { var form = note.FindForm() as MainForm; if (form != null) form.ShowGames(); };
            return note;
        }
        // Not set up: found on this PC, with its own loader still in place.
        public static bool Needed(GameInfo game) { return game != null && !string.IsNullOrEmpty(game.Dir) && game.State == LoaderState.Original; }
        public static string Text(string gameName, string run)
        {
            return "UnhobbleX isn't set up in " + gameName + " yet. You can still run " + run + ": UnhobbleX is added just for the run, and the game's original files are put back when it closes. To use UnhobbleX when you play normally, " + LinkText + ".";
        }
        public static void Update(LinkLabel note, string text)
        {
            if (note.Text == text) return;
            note.Text = text; note.Links.Clear();
            int at = text.IndexOf(LinkText, StringComparison.Ordinal);
            if (at >= 0) note.Links.Add(at, LinkText.Length);
        }
        // The note's height (layout units) at a width, wrapped as the label draws it.
        public static int Height(LinkLabel note, int width, float scale)
        {
            return (int)Math.Ceiling(TextRenderer.MeasureText(note.Text, note.Font, new Size((int)Math.Round(Math.Max(100, width) * scale), int.MaxValue), TextFormatFlags.WordBreak | TextFormatFlags.NoPrefix).Height / scale) + 4;
        }
    }

    // The status chip: the same control, wording and colour on every tab. Clicking it opens the explanation and the way to NVIDIA Control Panel.
    sealed class PhysXChip : Control
    {
        static readonly Color NvidiaGreen = Color.FromArgb(118, 185, 0);
        string card; bool hot; float scale = 1f;
        readonly ToolStripDropDown popup = new ToolStripDropDown { AutoClose = true };
        public PhysXChip()
        {
            SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer | ControlStyles.ResizeRedraw | ControlStyles.Selectable, true);
            TabStop = true; Cursor = Cursors.Hand; Visible = false; AccessibleRole = AccessibleRole.PushButton;
            Font = new Font("Segoe UI", 9f);
        }
        public void SetCard(string name) { card = name; Text = GpuNotice.ChipText(name); AccessibleName = Text + ". Opens an explanation."; Invalidate(); }
        public int Measure()
        {
            using (var g = CreateGraphics()) scale = g.DpiX / 96f;
            return TextRenderer.MeasureText(Text, Font, new Size(int.MaxValue, int.MaxValue), TextFormatFlags.NoPadding).Width + (int)(46 * scale);
        }
        public int RowHeight { get { return (int)(26 * scale); } }
        protected override void OnPaint(PaintEventArgs e)
        {
            var g = e.Graphics; g.SmoothingMode = System.Drawing.Drawing2D.SmoothingMode.AntiAlias; g.Clear(Parent != null ? Parent.BackColor : SystemColors.Control);
            var r = new Rectangle(0, 0, Width - 1, Height - 1);
            using (var path = new System.Drawing.Drawing2D.GraphicsPath())
            {
                int d = r.Height; path.AddArc(r.X, r.Y, d, d, 90, 180); path.AddArc(r.Right - d, r.Y, d, d, 270, 180); path.CloseFigure();
                using (var fill = new SolidBrush(hot ? Color.FromArgb(240, 244, 236) : Color.White)) g.FillPath(fill, path);
                using (var pen = new Pen(Focused ? SystemColors.Highlight : Color.FromArgb(176, 184, 196))) g.DrawPath(pen, path);
            }
            int dot = (int)(8 * scale);
            using (var b = new SolidBrush(NvidiaGreen)) g.FillEllipse(b, (int)(11 * scale), (Height - dot) / 2, dot, dot);
            var textArea = new Rectangle((int)(26 * scale), 0, Width - (int)(46 * scale), Height);
            TextRenderer.DrawText(g, Text, Font, textArea, Color.FromArgb(35, 44, 58), TextFormatFlags.Left | TextFormatFlags.VerticalCenter | TextFormatFlags.NoPadding | TextFormatFlags.NoPrefix);
            TextRenderer.DrawText(g, "▾", Font, new Rectangle(Width - (int)(20 * scale), 0, (int)(14 * scale), Height), Color.FromArgb(90, 100, 114), TextFormatFlags.HorizontalCenter | TextFormatFlags.VerticalCenter | TextFormatFlags.NoPadding);
        }
        protected override void OnMouseEnter(EventArgs e) { hot = true; Invalidate(); base.OnMouseEnter(e); }
        protected override void OnMouseLeave(EventArgs e) { hot = false; Invalidate(); base.OnMouseLeave(e); }
        protected override void OnGotFocus(EventArgs e) { Invalidate(); base.OnGotFocus(e); }
        protected override void OnLostFocus(EventArgs e) { Invalidate(); base.OnLostFocus(e); }
        protected override void OnClick(EventArgs e) { base.OnClick(e); Toggle(); }
        protected override bool IsInputKey(Keys key) { return key == Keys.Enter || key == Keys.Space || base.IsInputKey(key); }
        protected override void OnKeyDown(KeyEventArgs e) { if (e.KeyCode == Keys.Enter || e.KeyCode == Keys.Space) { e.Handled = true; Toggle(); } base.OnKeyDown(e); }
        void Toggle()
        {
            if (popup.Visible) { popup.Close(); return; }
            int w = (int)(340 * scale), pad = (int)(12 * scale);
            var body = new Panel { Width = w + 2 * pad, BackColor = Color.White };
            var title = new Label { Text = GpuNotice.PopupTitle, Font = new Font(Font, FontStyle.Bold), AutoSize = false, Left = pad, Top = pad, Width = w, Height = (int)(20 * scale) };
            string detail = GpuNotice.Detail(card);
            int dh = TextRenderer.MeasureText(detail, Font, new Size(w, int.MaxValue), TextFormatFlags.WordBreak | TextFormatFlags.NoPrefix).Height + 4;
            var text = new Label { Text = detail, AutoSize = false, Left = pad, Top = title.Bottom + (int)(4 * scale), Width = w, Height = dh, ForeColor = Color.FromArgb(70, 80, 94) };
            var open = new Button { Text = "Open NVIDIA Control Panel", FlatStyle = FlatStyle.System, Left = pad, Top = text.Bottom + pad, Width = (int)(220 * scale), Height = (int)(30 * scale) };
            open.Click += delegate { try { Installer.OpenNvidiaControlPanel(); popup.Close(); } catch (Exception ex) { text.Text = ex.Message; } };
            body.Controls.AddRange(new Control[] { title, text, open }); body.Height = open.Bottom + pad;
            popup.Items.Clear(); popup.Items.Add(new ToolStripControlHost(body) { Margin = Padding.Empty, Padding = Padding.Empty, AutoSize = false, Size = body.Size });
            popup.Show(this, new Point(0, Height + 2));
        }
        protected override void Dispose(bool disposing) { if (disposing) popup.Dispose(); base.Dispose(disposing); }
    }

    // The game lists of the Test scenes and Benchmarks tabs show every game the panel can test, installed or not. A game that game discovery did not
    // find is drawn grey with a "(not detected)" tag; it stays selectable, so its scenes and the way to add the game can still be read.
    static class GameListDrawing
    {
        public const string Tag = "(not detected)";
        const int TagGap = 6;
        static readonly Color Dim = Color.FromArgb(118, 126, 140), DimOnHighlight = Color.FromArgb(228, 236, 248);
        const TextFormatFlags Flags = TextFormatFlags.Left | TextFormatFlags.VerticalCenter | TextFormatFlags.NoPrefix | TextFormatFlags.SingleLine | TextFormatFlags.NoPadding;

        // Call once the control has its font (after it is added to its parent): an owner-drawn list does not size its rows itself, so it keeps the height
        // the default drawing used.
        public static void Use(ListBox list) { int row = list.ItemHeight; list.DrawMode = DrawMode.OwnerDrawFixed; list.ItemHeight = row; }
        public static void Use(ComboBox box) { int row = box.Font.Height + 2; box.DrawMode = DrawMode.OwnerDrawFixed; box.ItemHeight = row; }

        // The width of the widest row with its tag: the list's horizontal scroll range and the combo box's drop-down width.
        public static int Width(Control owner, IEnumerable<string> names)
        {
            int widest = 0; var room = new Size(int.MaxValue, int.MaxValue);
            using (var italic = new Font(owner.Font, FontStyle.Italic))
            {
                int tag = TextRenderer.MeasureText(Tag, italic, room, Flags).Width;
                foreach (var name in names) widest = Math.Max(widest, TextRenderer.MeasureText(name, owner.Font, room, Flags).Width + TagGap + tag);
            }
            return widest + 12;
        }

        // The colour of a row's text: the control's own for a game that was found, grey for one that was not (lighter on the selection's highlight).
        public static Color TextColor(bool enabled, bool missing, bool highlighted, Color normal)
        {
            return !enabled ? SystemColors.GrayText : missing ? (highlighted ? DimOnHighlight : Dim) : normal;
        }

        public static void Draw(Control owner, DrawItemEventArgs e, string text, bool missing)
        {
            if (e.Index < 0) return;
            e.DrawBackground();
            Color color = TextColor(owner.Enabled, missing, (e.State & DrawItemState.Selected) != 0, e.ForeColor);
            var area = new Rectangle(e.Bounds.X + 2, e.Bounds.Y, Math.Max(1, e.Bounds.Width - 2), e.Bounds.Height);
            TextRenderer.DrawText(e.Graphics, text, e.Font, area, color, Flags);
            if (missing)
            {
                int used = TextRenderer.MeasureText(e.Graphics, text, e.Font, new Size(int.MaxValue, area.Height), Flags).Width + TagGap;
                using (var italic = new Font(e.Font, FontStyle.Italic))
                    TextRenderer.DrawText(e.Graphics, Tag, italic, new Rectangle(area.X + used, area.Y, Math.Max(1, area.Width - used), area.Height), color, Flags);
            }
            e.DrawFocusRectangle();
        }
    }

    class ScenesView : UserControl
    {
        readonly Panel content = new ComposedContentPanel();
        readonly ResizeLayoutScheduler resizeLayout;
        ControlBoundsBatch layoutBounds;
        bool layingOut;
        readonly Label title = new Label(), path = new Label(), details = new SteadyLabel(), status = new Label(), options = new Label();
        readonly Label restoreNote = new Label { Text = "All test scenes use isolated temporary profiles. Original saves, video settings, and loader files are automatically restored on exit.", ForeColor = Color.DimGray };
        readonly ComboBox gamePicker = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList };
        readonly Label displayLabel = new Label { Text="Display" };
        readonly ComboBox displayPicker = new ComboBox { DropDownStyle=ComboBoxStyle.DropDownList };
        readonly Label metroSsaaLabel = new Label { Text = "SSAA", Visible = false };
        readonly ComboBox metroSsaaPicker = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList, AccessibleName = "SSAA", Visible = false };
        readonly CheckBox backgroundLaunch = new CheckBox();
        readonly Label desktopLabel = new Label { Text = "Run on" };
        readonly ComboBox desktopPicker = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList, AccessibleName = "Run on virtual desktop" };
        readonly ListBox scenePicker = new SteadyListBox { IntegralHeight = false };
        readonly Button launch = new Button(), refresh = new Button();
        readonly NumericUpDown duration = new NumericUpDown { Minimum = 10, Maximum = 3600, Value = 70 };
        readonly CheckBox autoClose = new CheckBox { Text = "Auto-close", Checked = false };
        readonly Label modeLabel = new Label { Text = "Stress test mode" };
        readonly ComboBox modePicker = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList };
        // Shown while the NVIDIA setting names a card that can run GPU PhysX: the scene then runs NVIDIA GPU PhysX (the setting decides; the panel does not override it), where
        // UnhobbleX has no effect.  The link opens the setting.
        readonly LinkLabel gpuNote = new LinkLabel { Text = GpuNotice.Scenes, ForeColor = Color.DimGray };
        readonly PhysXChip gpuChip = new PhysXChip();
        bool gpuAvailable; DateTime gpuChecked; string gpuGame;
        // The selected game is found but UnhobbleX isn't set up in it: the scene still runs (it adds UnhobbleX for the run). See SetupNotice.
        readonly LinkLabel setupNote = SetupNotice.Create();
        bool setupNeeded;
        readonly Timer poll = new Timer { Interval = 250 };
        readonly ReadableToolTip tips = new ReadableToolTip { InitialDelay = 450, ReshowDelay = 100, AutoPopDelay = 15000, ShowAlways = true };
        readonly StringBuilder log = new StringBuilder(); readonly object logLock = new object();
        readonly TestScene[] catalog;
        List<GameInfo> found = new List<GameInfo>();
        Process runner; bool refreshing; volatile bool launchPending;
        sealed class RunOutput { public int ClosedStreams; public DateTime DrainDeadline; }
        RunOutput runOutput;
        readonly BackgroundWorker discovery=new BackgroundWorker();
        bool scanAgain,closing;
        TestScene pendingScene;
        int runnerAppId; string cleanupReceipt; DateTime nextScan;
        float scale = 1f;
        public event EventHandler RunStateChanged;
        public bool IsBusy {get{return runner!=null || launchPending;}}

        sealed class Choice
        {
            public string Game, Name; public int AppId;
            public override string ToString() { return Name; }
        }

        public ScenesView()
        {
            resizeLayout = new ResizeLayoutScheduler(this, LayoutPage);
            Font = new Font("Segoe UI", 9f); AutoScaleMode = AutoScaleMode.None; AutoScroll = true;
            BackColor = Color.FromArgb(244, 246, 249); ForeColor = Color.FromArgb(35, 44, 58);
            using (var g = CreateGraphics()) scale = g.DpiX / 96f;
            title.Text = "PhysX test scenes"; title.Font = new Font("Segoe UI", 14f, FontStyle.Bold);
            path.AutoEllipsis = true; path.ForeColor = Color.DimGray;
            details.BackColor = Color.White; details.Padding = new Padding(P(12));
            status.ForeColor = Color.DimGray; status.AutoEllipsis = true;
            path.TextChanged += delegate { tips.SetToolTip(path, path.Text); };
            status.TextChanged += delegate { tips.SetToolTip(status, status.Text); };
            options.Text = "Close the game after (seconds)";
            launch.Text = "Launch selected scene"; launch.FlatStyle = FlatStyle.Flat;
            launch.BackColor = Color.FromArgb(34, 139, 80); launch.ForeColor = Color.White;
            launch.Font = new Font(Font, FontStyle.Bold);
            refresh.Text = "Refresh";
            tips.SetToolTip(gamePicker, "Choose a game to see its test scenes. It doesn't need to be set up in Games / install: each scene adds UnhobbleX just for the run.");
            tips.SetToolTip(scenePicker, "Choose a map or test. The description lists its setup and whether the scene has been tested.");
            tips.SetToolTip(duration, "How long to run the scene, including loading. The game closes and your settings are restored afterward. Some scenes have a minimum run time.");
            tips.SetToolTip(options, tips.GetToolTip(duration));
            tips.SetToolTip(autoClose,"Close the game after the selected number of seconds. Off by default: close the game yourself when finished, then its temporary settings are restored. Benchmarks still finish their recorded runs automatically.");
            duration.Enabled=false;
            autoClose.CheckedChanged+=delegate {duration.Enabled=autoClose.Enabled && autoClose.Checked;};
            tips.SetToolTip(modePicker, "Starting mode for the stress test:\nOriginal PhysX: the game's own physics.\nCollision only: SPH interaction disabled.\nUnhobbleX: identical physics across threads.\nUnhobbleX+: better effects and speed (experimental).\n\nKeep this mode for the whole run so the results stay comparable.");
            tips.SetToolTip(modeLabel, tips.GetToolTip(modePicker));
            tips.SetToolTip(launch, "Start this scene, restarting the game if needed.");
            tips.SetToolTip(refresh, "Rescan game installations and running processes, then refresh which scenes can be launched.");
            SceneLauncher.ConfigureDisplay(displayPicker,tips);tips.SetToolTip(displayLabel,tips.GetToolTip(displayPicker));
            SceneLauncher.ConfigureMetroSsaa(metroSsaaLabel,metroSsaaPicker,tips);
            metroSsaaPicker.SelectedIndexChanged += delegate { UpdateSelection(); };
            SceneLauncher.ConfigureBackgroundLaunch(backgroundLaunch,tips);
            backgroundLaunch.CheckedChanged+=delegate{UpdateSelection();};
            SceneLauncher.ConfigureVirtualDesktop(desktopLabel,desktopPicker,tips);
            desktopPicker.SelectedIndexChanged+=delegate{UpdateSelection();};
            gpuNote.Links.Clear();
            tips.SetToolTip(gpuChip, "Where PhysX runs for these scenes. Click for details.");
            displayPicker.SelectedIndexChanged+=delegate{UpdateSelection();};
            Controls.Add(content); content.Controls.AddRange(new Control[] { title, restoreNote, path, details, status, options, gamePicker, scenePicker, launch, refresh, desktopLabel, desktopPicker, duration, autoClose, modeLabel, modePicker, displayLabel, displayPicker, metroSsaaLabel, metroSsaaPicker, backgroundLaunch, gpuNote, gpuChip, setupNote });
            modePicker.Items.AddRange(new object[] { "Original PhysX", "Collision only (diagnostic)", "UnhobbleX (collision + SPH)", "UnhobbleX+ (experimental)" }); modePicker.SelectedIndex = 2;
            catalog = SceneLauncher.Catalog();
            gamePicker.Items.Add(new Choice { Game = "Alice", Name = "Alice: Madness Returns", AppId = 19680 });   // needs MadnessPatch: its physics fix and console
            gamePicker.Items.Add(new Choice { Game = "Arkham", Name = "Batman: Arkham Asylum GOTY", AppId = 35140 });
            gamePicker.Items.Add(new Choice { Game = "ArkhamCity", Name = "Batman: Arkham City GOTY", AppId = 200260 });
            gamePicker.Items.Add(new Choice { Game = "BL2", Name = "Borderlands 2", AppId = 49520 });
            gamePicker.Items.Add(new Choice { Game = "ME", Name = "Mirror's Edge", AppId = 17410 });
            gamePicker.Items.Add(new Choice { Game = "Mafia2", Name = "Mafia II Classic", AppId = 50130 });
            gamePicker.Items.Add(new Choice { Game = "Mafia2Demo", Name = "Mafia II Public Demo", AppId = 50280 });
            gamePicker.Items.Add(new Choice { Game = "Metro2033", Name = "Metro 2033", AppId = 43110 });
            gamePicker.Items.Add(new Choice { Game = "MetroLL", Name = "Metro: Last Light", AppId = 43160 });
            gamePicker.Items.Add(new Choice { Game = "Cryo", Name = "Cryostasis Tech Demo", AppId = 0 });   // not on Steam: Games / install, Add a game folder
            gamePicker.Items.Add(new Choice { Game = "CryoFull", Name = "Cryostasis", AppId = 0 });             // GOG, or a disc install added in Games / install
            GameListDrawing.Use(gamePicker);
            gamePicker.DropDownWidth = Math.Max(gamePicker.DropDownWidth, GameListDrawing.Width(gamePicker, gamePicker.Items.Cast<Choice>().Select(c => c.Name)));
            gamePicker.DrawItem += delegate(object sender, DrawItemEventArgs e) { if (e.Index >= 0) { var c = (Choice)gamePicker.Items[e.Index]; GameListDrawing.Draw(gamePicker, e, c.Name, Missing(c)); } };
            gamePicker.SelectedIndexChanged += delegate { PopulateScenes(); };
            scenePicker.SelectedIndexChanged += delegate { pendingScene=null;UpdateSelection(); };
            modePicker.SelectedIndexChanged += delegate { UpdateSelection(); };
            refresh.Click += delegate { RequestGames(true); };
            discovery.DoWork += delegate(object sender,DoWorkEventArgs e) {e.Result=GameDiscovery.Read((bool)e.Argument);};
            discovery.RunWorkerCompleted += delegate(object sender,RunWorkerCompletedEventArgs e) {
                if(closing || IsDisposed || Disposing)return;
                refresh.Enabled=true;
                if(e.Error!=null)status.Text="Could not find games: "+e.Error.Message;
                else {found=((GameDiscovery.Snapshot)e.Result).Games;scanned=true;gamePicker.Invalidate();if(status.Text=="Checking installed games…")status.Text="";}
                UpdateSelection();
                if(pendingScene!=null) {
                    var requested=pendingScene;pendingScene=null;
                    if(e.Error==null && scenePicker.SelectedItem==requested)Launch();
                }
                if(scanAgain) {scanAgain=false;RequestGames(true);}
            };
            launch.Click += delegate { Launch(); };
            Resize += delegate { if (!layingOut) resizeLayout.Request(); };
            poll.Tick += delegate { PollRun(); };
            gamePicker.SelectedIndex = 0;
            RefreshGames(); LayoutPage();
        }

        int P(int n) { return (int)Math.Round(n * scale); }
        public void SetInteractiveResize(bool active) { resizeLayout.SetInteractive(active); }
        void Place(Control c, int x, int y, int w, int h)
        {
            var bounds = new Rectangle(P(x), P(y), P(Math.Max(1,w)), P(h));
            if (layoutBounds != null) layoutBounds.Set(c,bounds);
            else if (c.Bounds != bounds) c.Bounds = bounds;
        }
        // Game discovery has run and did not find this game. Before its first result nothing is marked, so the list does not flash grey on opening.
        bool scanned;
        bool Missing(Choice c)
        {
            if (!scanned) return false;
            foreach (var g in found) if (Installer.IsSceneGame(g.Def, c.AppId, c.Game) && !string.IsNullOrEmpty(g.Dir)) return false;
            return true;
        }
        Choice SelectedGame { get { return gamePicker.SelectedItem as Choice; } }
        internal const string NeedsMadnessPatch = "Alice's test scenes need MadnessPatch, a free community patch. Open Games / install, choose MadnessPatch next to Alice, extract the download into the game folder, then press Refresh here.";
        GameInfo InstalledGame
        {
            get { if (SelectedGame != null) foreach (var g in found) if (Installer.IsSceneGame(g.Def, SelectedGame.AppId, SelectedGame.Game)) return g; return null; }
        }

        public void RefreshGames()
        {
            RequestGames(false);
        }
        void RequestGames(bool force)
        {
            if(closing || IsDisposed || Disposing)return;
            if(discovery.IsBusy) {scanAgain|=force;return;}
            refresh.Enabled=false;if(found.Count==0)status.Text="Checking installed games…";
            GameDiscovery.Start(discovery,force);
        }

        public void SelectScene(string game, string id, bool start)
        {
            int gameIndex = -1;
            for (int i = 0; i < gamePicker.Items.Count; i++) if (((Choice)gamePicker.Items[i]).Game == game) gameIndex = i;
            if (gameIndex < 0) throw new ArgumentException("Unknown scene game: " + game);
            gamePicker.SelectedIndex = gameIndex;
            int sceneIndex = -1;
            for (int i = 0; i < scenePicker.Items.Count; i++) if (((TestScene)scenePicker.Items[i]).Id == id) sceneIndex = i;
            if (sceneIndex < 0) throw new ArgumentException("Unknown scene: " + id);
            scenePicker.SelectedIndex = sceneIndex;
            if (start) {
                if(found.Count==0 && discovery.IsBusy)pendingScene=scenePicker.SelectedItem as TestScene;
                else Launch();
            }
        }

        void PopulateScenes()
        {
            refreshing = true; scenePicker.Items.Clear();
            if (SelectedGame != null) foreach (var scene in catalog) if (scene.Game == SelectedGame.Game) scenePicker.Items.Add(scene);
            if (scenePicker.Items.Count > 0) scenePicker.SelectedIndex = 0;
            refreshing = false; UpdateSelection();
        }

        void UpdateSelection()
        {
            if (refreshing) return;
            backgroundLaunch.Enabled=desktopPicker.Enabled=desktopLabel.Enabled=displayPicker.SelectedIndex!=2;
            var scene = scenePicker.SelectedItem as TestScene; var g = InstalledGame;
            bool supportsSsaa = SceneLauncher.SupportsMetroSsaa(scene);
            metroSsaaLabel.Visible = metroSsaaPicker.Visible = supportsSsaa;
            path.Text = g == null || g.Dir == null ? "Game not found. Locate it in Games / install, then press Refresh." : g.Dir;
            bool meQuick = scene == null || scene.Game != "ME" || SceneLauncher.CanStartMirrorScene;
            bool needsPatch = scene != null && scene.Game == "Alice" && g != null && g.PatchFps == -1;   // the scene script refuses without it: its console and 30 Hz physics
            launch.Enabled = scene != null && g != null && g.Dir != null && !launchPending && !needsPatch
                && (runner == null || (runnerAppId == g.Def.AppId && g.Running)) && (meQuick || scene.Kind != "MEFlyby");
            launch.Text = runner != null && !launchPending && (g == null || !g.Running) ? "Finishing scene…"
                : launchPending ? "Starting scene…" : g != null && g.Running ? "Restart into selected scene" : "Launch selected scene";
            setupNeeded = SetupNotice.Needed(g) && SelectedGame != null;
            if (setupNeeded) SetupNotice.Update(setupNote, SetupNotice.Text(SelectedGame.Name, "its test scenes"));
            if (setupNote.Visible != setupNeeded) setupNote.Visible = setupNeeded;
            if (scene == null) { details.Text = "Choose a scene."; return; }
            bool segment = scene.SegmentDurationSeconds > 0;
            options.Visible = autoClose.Visible = duration.Visible = !segment;
            autoClose.Enabled = !segment;
            duration.Enabled = !segment && autoClose.Checked;
            bool stress = scene.Kind == "BL2Stress";
            bool mafia = scene.Game == "Mafia2" || scene.Game == "Mafia2Demo";
            if (DateTime.UtcNow > gpuChecked || gpuGame != scene.Game) { gpuChecked = DateTime.UtcNow.AddSeconds(3); gpuGame = scene.Game; gpuAvailable = ModePlan.GpuAvailable(gpuGame); }
            gpuNote.Visible = gpuAvailable;
            if (gpuAvailable) gpuChip.SetCard(Installer.PhysXGpuName());
            if (gpuChip.Visible != gpuAvailable) { gpuChip.Visible = gpuAvailable; }
            modeLabel.Visible = modePicker.Visible = stress && !gpuAvailable;
            if (!segment && scene.MinimumSeconds > 0 && duration.Value < scene.MinimumSeconds) duration.Value = scene.MinimumSeconds;
            details.Text = scene.Name + "\n\n" + (scene.Verified ? (stress ? "Validated automatic combat scene" : "Confirmed direct launch") : "Experimental scene / encounter state")
                + "\n\n" + scene.Description + (scene.Game == "Cryo" ? "\n\n1920 × 1080 titled window at the top left of the main display\nCPU PhysX, starts in UnhobbleX (Your mode shortcuts or Live monitor switch modes)\nKeeps running while the panel has the focus\nconfig.cfg and the added files are restored when the demo closes" : scene.Game == "CryoFull" && scene.Route == "normal" ? "\n\nWindow at the top left of the main display (always windowed)\nThe game's own start: main menu, your saves\nCPU PhysX, starts in UnhobbleX (Your mode shortcuts or Live monitor switch modes)\nKeeps running while the panel has the focus\nWindow settings are restored when the game closes" : scene.Game == "CryoFull" ? "\n\nWindow at the top left of the main display, shader model 4 for the run\nNew game in this area: no menu, no input\nCPU PhysX, starts in UnhobbleX (Your mode shortcuts or Live monitor switch modes)\nKeeps running while the panel has the focus\nconfig.cfg, init.cfg and your saves are restored when the game closes" : scene.Game == "ME" ? "\n\n1280 × 720 window\nIntro/menu skipped\nStarts in UnhobbleX+ with threaded CPU PhysX and stock effects\nSelect UnhobbleX Max for extra glass on punches, barges and takeoffs, held punches, and the 120° sweep\nEnable and configure UnhobbleX Max flight in Live monitor > Extra settings > Keyboard shortcuts\nYour mode shortcuts or Live monitor switch modes\nOriginal loader, private package, saves and settings restored on exit" : "\n\n1920 × 1080 window\nStartup logos skipped\nShown without foreground activation\nControl panel stays beside the game");
            if (scene.Kind == "MEFlyby") details.Text = scene.Name + "\n\n" + scene.Description + "\n\nNo input required.\n{display}";
            if (!meQuick) details.Text = scene.Kind == "MEFlyby" ? scene.Name + "\n\n" + scene.Description + "\n\n" + SceneLauncher.MeQuickLaunchNote
                : details.Text.Replace("Intro/menu skipped", "Starts at the main menu: load this chapter and checkpoint from Chapters yourself (your save must have reached it).");
            if (stress) details.Text += "\n\nSix automatic weapon phases with repeated grenades and enemy waves. Results include FPS and actual PhysX activity. Keep the game unpaused; no input is required.";
            if (scene.Game == "Metro2033" || scene.Game == "MetroLL") details.Text = scene.Name + "\n\n" + (scene.Verified ? "Confirmed direct launch" : "Experimental scene / encounter state") + "\n\n" + scene.Description
                + "\n\n1920 × 1080 window, Advanced PhysX on\nStarts in UnhobbleX (Live monitor switches modes)\nA safe-mode question after a forced close is answered No\nuser.cfg and saves (auto_save, chapter files) are restored when the game closes";
            if (mafia) details.Text = scene.Name + "\n\n" + scene.Description + "\n\nUses your current APEX PhysX setting. Set it to Medium or High to exercise cloth and debris. Starts in UnhobbleX+; Your configured shortcuts switch modes. Adaptive cloth and the frame rate limit are independent.";
            if (scene.Game == "Alice" && scene.Kind == "AlicePoint") details.Text = scene.Name + "\n\n" + scene.Description
                + "\n\n1920 × 1080 window, PhysX High\nStarts in UnhobbleX (Live monitor switches modes)\nNo input needed: UnhobbleX goes through the menus itself and fires from the game's console, with God mode on (MadnessPatch must be installed)"
                + "\nNeeds the saves of a profile that has finished the game (it has Chapter Select): put that CheckPoint folder's contents into UnhobbleX-data\\alice-chapter-select"
                + "\nThe time limit counts from the first shot\nYour own saves, AliceEngine.ini, AliceInput.ini and MadnessPatch.ini are restored when the game closes";
            else if (scene.Game == "Alice") details.Text = scene.Name + "\n\n" + scene.Description
                + "\n\n1920 × 1080 window, PhysX High\nStarts in UnhobbleX (Live monitor switches modes)\nNo input needed: the game boots straight into the map, with no menu (MadnessPatch must be installed)"
                + "\nThe time limit counts from the moment the map has loaded\nYour saves, AliceEngine.ini (its startup map included), AliceInput.ini and MadnessPatch.ini are restored when the game closes";
            if (needsPatch) details.Text = scene.Name + "\n\n" + NeedsMadnessPatch + "\n\n" + scene.Description;
            if (scene.Game == "Arkham") details.Text += "\n\nWith the updated loader installed, select UnhobbleX+ in Live monitor for the experimental adaptive cloth budget (60 FPS target). Your configured shortcuts switch modes. Enable PhysX effects to exercise cloth. Fewer iterations can soften cloth or change tearing.";
            if (stress && modePicker.SelectedIndex == 3) details.Text += "\n\nUnhobbleX+ uses the original particle budgets with optimized goo physics. Simulation detail is reported in effects.json.";
            if (!stress && scene.Game == "BL2" && scene.Kind != "BL2Benchmark") details.Text += "\n\nTemporary equipped character: Chulainn unique SMG in slot 1 for purple-liquid ground tests; corrosive/fire/shock SMGs in slots 2–4; slag launcher/Flakker/Nukem and five grenade types in inventory. Quasar is equipped: its singularity pulls nearby particles before exploding. Pandemic remains in the backpack for green-fluid tests. Shoot enemies for blood and combat effects. Ammo/grenades replenish every second; god mode enabled.\nSelect Enhanced in Live monitor for enhanced liquid and impact effects.\nOriginal saves/settings are backed up and restored. The scene runs in the UnhobbleX loader; nothing is downloaded.";
            if (runner == null && g != null && g.Running) status.Text = "Launching will restart the running game into the selected scene.";
            string displayText=displayPicker.SelectedIndex==2?"Fullscreen at desktop resolution, highest graphics settings (anti-aliasing included), yours restored afterwards":displayPicker.SelectedIndex==1?"1280 × 720 window, free mouse":"1920 × 1080 window, free mouse";
            if (supportsSsaa && metroSsaaPicker.SelectedIndex > 0) {
                if (displayPicker.SelectedIndex == 2) displayText = "Fullscreen at desktop resolution, Very High graphics";
                displayText += ", SSAA " + metroSsaaPicker.SelectedItem;
            }
            if (scene.Game == "Alice") displayText = displayText.Replace("(anti-aliasing included)", "(anti-aliasing as you set it)");
            details.Text=details.Text.Replace("1920 × 1080 titled window at the top left of the main display","{display}").Replace("1280 × 720 window","{display}").Replace("1920 × 1080 window","{display}").Replace("{display}",displayText);
            details.Text=details.Text.Replace("Shown without foreground activation\nControl panel stays beside the game",displayPicker.SelectedIndex!=2 && desktopPicker.SelectedIndex>0?"Opens on "+desktopPicker.SelectedItem+" without taking focus; you stay on this desktop":backgroundLaunch.Checked && displayPicker.SelectedIndex!=2?"Opens behind other windows without taking focus":"Opens in front");
            if(displayPicker.SelectedIndex==2 && mafia)details.Text=details.Text.Replace("Uses your current APEX PhysX setting. Set it to Medium or High to exercise cloth and debris.","Fullscreen uses the highest graphics settings (anti-aliasing, 16× filtering, High shadows and detail, ambient occlusion) and APEX PhysX High; your profile is restored afterwards.");
            if(displayPicker.SelectedIndex==2)details.Text=details.Text.Replace("Shown without foreground activation\nControl panel stays beside the game","Normal fullscreen input and focus").Replace("Keeps running while the panel has the focus","Normal fullscreen input and focus");
            else if(scene.Kind!="MEFlyby" && !needsPatch)details.Text+="\n\nMouse starts free. Click inside the game to capture it; Esc or switching away releases it. Esc also reaches the game's normal menu.";
            if (gpuAvailable) details.Text = details.Text.Replace("CPU PhysX, starts in UnhobbleX (Your mode shortcuts or Live monitor switch modes)", "GPU PhysX (the demo's hardware PhysX switch stays on)").Replace("Starts in UnhobbleX+; Your configured shortcuts switch modes. ", "").Replace("\nStarts in UnhobbleX (Live monitor switches modes)", "").Replace(" Your configured shortcuts switch modes.", "");
            if (gpuAvailable) details.Text = System.Text.RegularExpressions.Regex.Replace(details.Text, @"\n\nWith the updated loader installed[^\n]*", "").Replace("\nSelect UnhobbleX Max for extra glass on punches, barges and takeoffs, held punches, and the 120° sweep", "").Replace("\nEnable and configure UnhobbleX Max flight in Live monitor > Extra settings > Keyboard shortcuts", "").Replace("\nYour mode shortcuts or Live monitor switch modes", "").Replace("\nSelect Enhanced in Live monitor for enhanced liquid and impact effects.", "").Replace("Starts in UnhobbleX+ with threaded CPU PhysX and stock effects", "Starts with the game's own PhysX on the graphics card");
            LayoutPage();
        }

        // The GPU note's height (layout units) for a width, wrapped as the label draws it.
        int NoteHeight(int width)
        {
            return (int)Math.Ceiling(TextRenderer.MeasureText(gpuNote.Text, gpuNote.Font, new Size(P(Math.Max(100, width)), int.MaxValue), TextFormatFlags.WordBreak | TextFormatFlags.NoPrefix).Height / scale) + 4;
        }

        void LayoutPage()
        {
            if (layingOut || closing || IsDisposed || Disposing) return;
            layingOut = true; layoutBounds = new ControlBoundsBatch();
            SuspendLayout(); content.SuspendLayout();
            try {
            int w = Math.Max(270, (int)(PanelLayout.ContentWidth(this) / scale) - 18), h = (int)(ClientSize.Height / scale);
            bool wide = w >= 780;
            int chipW = gpuChip.Visible ? (int)Math.Ceiling(gpuChip.Measure() / scale) : 0;
            Place(title, 14, 12, w - 28 - (chipW > 0 ? chipW + 8 : 0), 32);
            if (chipW > 0) Place(gpuChip, w - 14 - chipW, 15, chipW, 26);
            int noteH = (int)Math.Ceiling(TextRenderer.MeasureText(restoreNote.Text, restoreNote.Font, new Size(P(w - 28), int.MaxValue), TextFormatFlags.WordBreak | TextFormatFlags.NoPrefix).Height / scale);
            Place(restoreNote, 14, 48, w - 28, noteH);
            int pickerY = 60 + noteH;
            int listY = pickerY + 84;
            var selectedScene = scenePicker.SelectedItem as TestScene;
            bool stressScene = selectedScene != null && selectedScene.Kind == "BL2Stress";
            bool segment = selectedScene != null && selectedScene.SegmentDurationSeconds > 0;
            int y;
            // Size the scene list to its entries (scrolls beyond the cap) instead of a fixed tall box.
            int fitH = (int)Math.Ceiling(scenePicker.Items.Count * scenePicker.ItemHeight / scale) + 8;
            if (wide) {
                // Two columns: game and scene list on the left; run options, launch buttons and the scene description on the right.
                int listW = Math.Min(400, (w - 40) / 2), rx = listW + 26, rw = w - rx - 14, lw = 190, fx = rx + lw + 8, fw = Math.Max(100, rw - lw - 8);
                int ry = pickerY;
                Place(displayLabel, rx, ry + 4, lw, 22); Place(displayPicker, fx, ry, Math.Min(300, fw), 28); ry += 34;
                if (SceneLauncher.SupportsMetroSsaa(selectedScene)) {
                    Place(metroSsaaLabel, rx, ry + 4, lw, 22); Place(metroSsaaPicker, fx, ry, Math.Min(112, fw), 28); ry += 34;
                }
                Place(backgroundLaunch, fx, ry, fw, 26); ry += 32;
                Place(desktopLabel, rx, ry + 4, lw, 22); Place(desktopPicker, fx, ry, Math.Min(200, fw), 28); ry += 34;
                if (gpuNote.Visible) { int nh = NoteHeight(rw); Place(gpuNote, rx, ry, rw, nh); ry += nh + 8; }
                if (!segment) { Place(options, rx, ry + 3, lw, 22); Place(duration, fx, ry, 96, 26); Place(autoClose, fx + 108, ry, 120, 26); ry += 34; }
                if (stressScene && !gpuAvailable) { Place(modeLabel, rx, ry + 4, lw, 22); Place(modePicker, fx, ry, Math.Min(300, fw), 28); ry += 36; }
                if (setupNeeded) { int sh = SetupNotice.Height(setupNote, rw, scale); Place(setupNote, rx, ry, rw, sh); ry += sh + 4; }
                ry += 6;
                Place(launch, rx, ry, Math.Min(250, rw - 96), 36); Place(refresh, rx + Math.Min(250, rw - 96) + 8, ry, 88, 36); ry += 50;
                int detailW = rw;
                int textH = (int)Math.Ceiling(TextRenderer.MeasureText(details.Text, details.Font, new Size(P(Math.Max(100, detailW - 24)), int.MaxValue), TextFormatFlags.WordBreak | TextFormatFlags.NoPrefix).Height / scale) + 46;
                int listH = Math.Max(120, Math.Min(Math.Max(380, h - listY), fitH));
                Place(gamePicker, 14, pickerY, listW, 28);
                Place(path, 14, pickerY + 38, listW, 34);
                Place(scenePicker, 14, listY, listW, listH);
                Place(details, rx, ry, detailW, textH);
                y = Math.Max(listY + listH, ry + textH) + 18;
            } else {
                Place(gamePicker, 14, pickerY, Math.Min(410, w - 28), 28);
                Place(path, 14, pickerY + 38, w - 28, 34);
                int narrowListH = Math.Max(90, Math.Min(200, fitH));
                Place(scenePicker, 14, listY, w - 28, narrowListH);
                int textH = (int)Math.Ceiling(TextRenderer.MeasureText(details.Text, details.Font, new Size(P(Math.Max(100, w - 28 - 24)), int.MaxValue), TextFormatFlags.WordBreak | TextFormatFlags.NoPrefix).Height / scale) + 28;
                int detailH = Math.Max(200, textH);
                int dy = listY + narrowListH + 12;
                Place(details, 14, dy, w - 28, detailH);
                y = dy + detailH + 18;
                if (!segment) {
                    Place(options, 14, y + 4, Math.Min(228, w - 28), 22);
                    y += 28; Place(duration, 14, y, 96, 26); Place(autoClose, 122, y, 120, 26);
                    y += 40;
                }
                Place(displayLabel, 14, y, w - 28, 22); y += 24;
                Place(displayPicker, 14, y, Math.Min(360, w - 28), 28); y += 38;
                if (SceneLauncher.SupportsMetroSsaa(selectedScene)) {
                    Place(metroSsaaLabel, 14, y + 4, 56, 22); Place(metroSsaaPicker, 72, y, 112, 28); y += 34;
                }
                Place(backgroundLaunch, 14, y, w - 28, 26); y += 34;
                Place(desktopLabel, 14, y + 4, 70, 22); Place(desktopPicker, 88, y, Math.Min(200, w - 102), 28); y += 36;
                if (gpuNote.Visible) { int nh = NoteHeight(w - 28); Place(gpuNote, 14, y, w - 28, nh); y += nh + 8; }
                if (stressScene && !gpuAvailable) {
                    Place(modeLabel, 14, y + 4, Math.Min(228, w - 28), 22);
                    if (w < 560) { y += 28; Place(modePicker, 14, y, Math.Min(300, w - 28), 28); }
                    else Place(modePicker, 244, y, Math.Min(300, w - 258), 28);
                    y += 40;
                }
                if (setupNeeded) { int sh = SetupNotice.Height(setupNote, w - 28, scale); Place(setupNote, 14, y, w - 28, sh); y += sh + 8; }
                Place(launch, 14, y, Math.Min(250, w - 28), 36);
                y += 44;
                Place(refresh, 14, y, 88, 36);
                y += 50;
            }
            Place(status, 14, y, w - 28, 100);
            layoutBounds.Set(content,0,AutoScrollPosition.Y,P(w),P(y+116));
            layoutBounds.Apply();
            if (AutoScrollMinSize.Height != P(y+116)) AutoScrollMinSize = new Size(0,P(y+116));
            } finally {
                layoutBounds=null;content.ResumeLayout(false);ResumeLayout(false);
                // Child-bound batching suppresses intermediate layout requests;
                // explicitly recalculate the viewport once its final extent is known.
                PerformLayout();layingOut=false;
            }
        }

        void Launch()
        {
            if (!Enabled || launchPending) return;
            var scene = scenePicker.SelectedItem as TestScene; var g = InstalledGame;
            // Revalidate only the chosen game at action time; tab navigation
            // and the runner's polling never perform a synchronous full scan.
            if(g!=null)Installer.Inspect(g);
            if (scene == null || g == null || g.Dir == null || (runner != null && (runnerAppId != g.Def.AppId || !g.Running))) return;
            try
            {
                var previous = runner;
                int previousPid = previous != null ? previous.Id : 0;
                string previousReceipt = cleanupReceipt;
                // Receipts live in UnhobbleX's data folder; one left by a run that ended early is removed once it is a day old.
                string receipts = DataFolder.In("scene-receipts"); Directory.CreateDirectory(receipts);
                try { foreach (var old in Directory.GetFiles(receipts, "*.txt")) if (old != previousReceipt && File.GetLastWriteTimeUtc(old) < DateTime.UtcNow.AddDays(-1)) File.Delete(old); } catch (Exception) { }
                string nextReceipt = Path.Combine(receipts, "scene-cleanup-" + Guid.NewGuid().ToString("N") + ".txt");
                launchPending = true;
                var outputState = new RunOutput();
                lock (logLock) { log.Length = 0; runOutput = outputState; }
                var started = SceneLauncher.Start(scene, g, autoClose.Checked ? (int)duration.Value : 0, delegate(object sender, DataReceivedEventArgs e) {
                    if (e.Data == null) { System.Threading.Interlocked.Increment(ref outputState.ClosedStreams); return; }
                    lock (logLock) {
                        if (runOutput != outputState) return; // ignore late output from a replaced launcher
                        if (e.Data == "[scene-launch-ready]") launchPending = false;
                        log.AppendLine(e.Data); if (log.Length > 24000) log.Remove(0, log.Length - 12000);
                    }
                }, gpuAvailable ? "gpu" : scene.Kind == "MEFlyby" ? "all" : (scene.Game == "ME" || scene.Game == "Mafia2" || scene.Game == "Mafia2Demo") ? "enhanced" : new[] { "off", "collision", "all", "enhanced" }[modePicker.SelectedIndex], previousPid, previousReceipt, nextReceipt,
                   SceneLauncher.DisplayModes[displayPicker.SelectedIndex], backgroundLaunch.Checked,
                   metroSsaa: SceneLauncher.SupportsMetroSsaa(scene) ? (string)metroSsaaPicker.SelectedItem : null,
                   virtualDesktop: desktopPicker.SelectedItem is SceneLauncher.DesktopChoice ? ((SceneLauncher.DesktopChoice)desktopPicker.SelectedItem).Number : 0);
                runner = started; if(RunStateChanged!=null)RunStateChanged(this,EventArgs.Empty); runnerAppId = g.Def.AppId; cleanupReceipt = nextReceipt;
                if (previous != null) previous.Dispose();
                status.Text = "Starting " + scene.Name + " …"; status.ForeColor = Color.DimGray;
                launch.Enabled = false; launch.Text = "Starting scene…"; poll.Start();
            }
            catch (Exception ex) { launchPending = false; status.Text = "Could not launch: " + ex.Message; status.ForeColor = Color.Firebrick; UpdateSelection(); }
        }

        void PollRun()
        {
            if (runner == null) return;
            string output; lock (logLock) output = log.ToString();
            if (output.Length > 0) status.Text = output.Substring(Math.Max(0, output.Length - 900)).Trim();
            if (!runner.HasExited) {
                if (DateTime.UtcNow >= nextScan) { nextScan = DateTime.UtcNow.AddSeconds(1); RefreshGames(); }
                return;
            }
            // An inherited stdout/stderr handle can outlive the launcher. Never
            // WaitForExit() on the UI thread: it also waits for asynchronous readers.
            // Give trailing output a bounded grace period while continuing to pump UI.
            if (runOutput != null && System.Threading.Interlocked.CompareExchange(ref runOutput.ClosedStreams, 0, 0) < 2) {
                if (runOutput.DrainDeadline == default(DateTime)) runOutput.DrainDeadline = DateTime.UtcNow.AddSeconds(1);
                if (DateTime.UtcNow < runOutput.DrainDeadline) return;
            }
            int code = runner.ExitCode; runner.Dispose(); runner = null; launchPending = false; poll.Stop();
            // The last scan may still describe the game before it exited.
            // Polling stops here, so a cached running result would leave Restart
            // on the button indefinitely. Invalidate before notifying other pages.
            GameDiscovery.Invalidate();
            if(RunStateChanged!=null)RunStateChanged(this,EventArgs.Empty);
            lock (logLock) output = log.ToString();
            status.Text = output.Length == 0 ? (code == 0 ? "Test finished. Review the run in Live monitor." : "The scene launcher failed.") : output.Substring(Math.Max(0, output.Length - 900)).Trim();
            status.ForeColor = code == 0 ? Color.FromArgb(34, 139, 80) : Color.Firebrick;
            RequestGames(true);
        }

        protected override void Dispose(bool disposing)
        {
            if (disposing) { closing=true;resizeLayout.Dispose();discovery.Dispose(); tips.Dispose(); poll.Stop(); poll.Dispose(); if (runner != null) { runner.Dispose(); runner = null; } }
            base.Dispose(disposing);
        }
    }
}
