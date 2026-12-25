// UnhobbleX.cs - live control panel for the multi-threaded CPU PhysX hook (loader/par.c, loader/par_bl2.c).
// Connects to the named shared-memory block "PhysXParCtl_<pid>" that the loader creates inside Borderlands2.exe / metro2033.exe / mafia2.exe / cryostasis.exe (and the other supported games).
// Layout of the block: see loader/par_ctl.h (offsets are repeated below - keep in sync, version 4).
//   UnhobbleX.exe            normal use
//   UnhobbleX.exe --demo     fake data (layout preview)      UnhobbleX.exe --demo --shot out.png    save a screenshot and exit   (--fps N: hobble meter preview at N fps)
//                             (--game metro|arkham|bl2|me|none|nohook --bridge absent|ready|failed --mode off|exact|enhanced|promax: the mode switch for that game; the demo offers Enhanced only for bl2 with the bridge ready, and for me, which also offers Pro Max)
//                             (--ovl on|full|off: overlay switch state; --ovl-status N: what the loader reports for the overlay: 0 waiting, 1 showing, 2 Direct3D 10/11 back buffer refused, 3 par_nofps.txt, 4 failed, 5 hook not installed, 9 old loader)
//                             (--ovl-pos tl|tm|tr|ml|mr|bl|bm|br|center or X,Y: where the overlay sits, X and Y in percent across / down; --ovl-pos-word N: the raw word the "loader" reports, 0 = a loader without positions)
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.IO;
using System.IO.MemoryMappedFiles;
using System.Runtime.InteropServices;
using System.Windows.Forms;

namespace UnhobbleX
{
    // Native hover tips can otherwise stretch across the whole desktop.
    // Explicit word wrapping also works with the standard Windows tooltip theme.
    sealed class ReadableToolTip : ToolTip
    {
        public new void SetToolTip(Control control, string text)
        {
            base.SetToolTip(control, Wrap(text));
        }
        internal static string Wrap(string text)
        {
            if (string.IsNullOrEmpty(text)) return text;
            var result = new System.Text.StringBuilder();
            foreach (string line in text.Replace("\r\n", "\n").Split('\n'))
            {
                if (result.Length > 0) result.Append('\n');
                if (line.Length <= 64) { result.Append(line); continue; }
                int width = 0;
                foreach (string word in line.Split(new[] { ' ' }, StringSplitOptions.RemoveEmptyEntries))
                {
                    if (width > 0 && width + 1 + word.Length > 64) { result.Append('\n'); width = 0; }
                    if (width > 0) { result.Append(' '); width++; }
                    result.Append(word); width += word.Length;
                }
            }
            return result.ToString();
        }
    }

    // Keep a resize burst to one pending layout, without delaying the final size.
    // The same policy is used by every page; ordinary programmatic resizes stay synchronous.
    sealed class ResizeLayoutScheduler : IDisposable
    {
        readonly Control owner;
        readonly Action layout;
        readonly Timer timer = new Timer { Interval = 33 };
        bool interactive, pending, disposed, running;
        public ResizeLayoutScheduler(Control owner, Action layout)
        {
            this.owner = owner; this.layout = layout;
            timer.Tick += delegate { Flush(); };
        }
        public void Request()
        {
            if (disposed || owner.IsDisposed || owner.Disposing) return;
            pending = true;
            if (running) return;
            if (!interactive) Flush();
            else if (!timer.Enabled) timer.Start();
        }
        public void SetInteractive(bool active)
        {
            if (disposed) return;
            interactive = active;
            if (!active) Flush();
        }
        void Flush()
        {
            timer.Stop();
            if (!pending || running || disposed || owner.IsDisposed || owner.Disposing) return;
            pending = false; running = true;
            try { layout(); }
            finally { running = false; if (pending && !disposed) timer.Start(); }
        }
        public void Dispose() { disposed = true; timer.Dispose(); }
    }

    // Calls `tick` on the UI thread about once per 15 ms or more, paced by the desktop compositor (DwmFlush) rather than by WM_TIMER.
    // A WinForms timer is quantized to the 15.6 ms system tick, so a "30 ms" timer fires after 31 or 47 ms and an animation looks uneven; this follows the display
    // (every 3rd refresh at 144 Hz, every refresh at 60 Hz).  `tick` returns false when there is nothing to animate (hidden, minimized): the pacer then polls slowly.
    // A tick still queued when the next one is due is dropped, so a busy UI thread never builds a backlog.  Start/Stop pause and resume it (the tests stop it).
    sealed class FramePacer : IDisposable
    {
        [DllImport("dwmapi.dll")] static extern int DwmFlush();
        readonly Control owner; readonly Func<bool> tick; readonly double minFrameMs;
        System.Threading.Thread thread;
        volatile bool running, active = true, disposed;
        int queued;
        public FramePacer(Control owner, Func<bool> tick, double minFrameMs) { this.owner = owner; this.tick = tick; this.minFrameMs = minFrameMs; }
        public void Start()
        {
            running = true;
            if (thread == null) { thread = new System.Threading.Thread(Run) { IsBackground = true, Name = "UnhobbleX frame pacer" }; thread.Start(); }
        }
        public void Stop() { running = false; }
        public void Dispose() { disposed = true; running = false; }
        void Run()
        {
            var clock = Stopwatch.StartNew(); double lastTick = 0;
            while (!disposed)
            {
                if (!running) { System.Threading.Thread.Sleep(50); continue; }
                if (!active) System.Threading.Thread.Sleep(100);
                else
                {
                    double before = clock.Elapsed.TotalMilliseconds; int hr;
                    try { hr = DwmFlush(); } catch (Exception) { hr = -1; }
                    if (hr != 0 || clock.Elapsed.TotalMilliseconds - before < 0.5) System.Threading.Thread.Sleep(16);   // the compositor is not pacing us (composition off): about 60 Hz instead
                }
                double now = clock.Elapsed.TotalMilliseconds;
                if (now - lastTick < minFrameMs || !owner.IsHandleCreated) continue;
                lastTick = now;
                if (System.Threading.Interlocked.CompareExchange(ref queued, 1, 0) != 0) continue;
                try { owner.BeginInvoke(new MethodInvoker(Frame)); }
                catch (ObjectDisposedException) { disposed = true; }
                catch (InvalidOperationException) { queued = 0; }
            }
        }
        void Frame()
        {
            System.Threading.Interlocked.Exchange(ref queued, 0);
            if (disposed || !running) return;
            active = tick();
        }
    }

    sealed class BufferedContentPanel : Panel
    {
        public BufferedContentPanel() { DoubleBuffered = true; ResizeRedraw = true; }
    }

    static class PanelLayout
    {
        // Reserve a scrollbar gutter before overflow occurs. The client width
        // already excludes a visible scrollbar, so do not subtract it twice.
        public static int ContentWidth(ScrollableControl viewport)
        {
            int bar = SystemInformation.VerticalScrollBarWidth;
            return Math.Max(1, viewport.ClientSize.Width + (viewport.VerticalScroll.Visible ? bar : 0) - bar);
        }
    }

    // Calculate the complete geometry before changing HWND bounds. In particular,
    // a container receives its final width AND height instead of two intermediate sizes.
    sealed class ControlBoundsBatch
    {
        [DllImport("user32.dll")] static extern IntPtr BeginDeferWindowPos(int count);
        [DllImport("user32.dll")] static extern IntPtr DeferWindowPos(IntPtr batch,IntPtr window,IntPtr after,int x,int y,int width,int height,uint flags);
        [DllImport("user32.dll")] static extern bool EndDeferWindowPos(IntPtr batch);
        readonly Dictionary<Control, Rectangle> bounds = new Dictionary<Control, Rectangle>();
        readonly List<Control> order = new List<Control>();
        readonly HashSet<Control> repaint = new HashSet<Control>(), moved = new HashSet<Control>();
        public Rectangle Get(Control control) { Rectangle value; return bounds.TryGetValue(control, out value) ? value : control.Bounds; }
        public void Set(Control control, Rectangle value)
        {
            if (!bounds.ContainsKey(control)) order.Add(control);
            bounds[control] = value;
        }
        public void Set(Control control, int x, int y, int width, int height) { Set(control, new Rectangle(x,y,Math.Max(0,width),Math.Max(0,height))); }
        public void Apply()
        {
            var parents = new HashSet<Control>();
            foreach (var control in order) if (control.Parent != null && parents.Add(control.Parent)) control.Parent.SuspendLayout();
            try {
                foreach (var control in order) if (control.Bounds != bounds[control]) control.Bounds = bounds[control];
            } finally { foreach (var parent in parents) parent.ResumeLayout(false); }
        }
        // Native sibling windows move together. Discard old pixels rather than
        // copying button/label images through intermediate parent sizes. The
        // caller invalidates changed windows after scrollbars have settled.
        public bool ApplyNative()
        {
            var groups=new Dictionary<Control,List<Control>>();
            var parents=new List<Control>();bool changed=false;
            foreach(var control in order) {
                if(control.Bounds==bounds[control])continue;
                changed=true;
                moved.Add(control);if(control.Parent!=null)repaint.Add(control.Parent);
                if(control.Parent==null){control.Bounds=bounds[control];continue;}
                List<Control> siblings;
                if(!groups.TryGetValue(control.Parent,out siblings)){groups[control.Parent]=siblings=new List<Control>();parents.Add(control.Parent);}
                siblings.Add(control);
            }
            if(!changed)return false;
            if(Environment.OSVersion.Platform!=PlatformID.Win32NT){Apply();return true;}
            parents.Sort(delegate(Control a,Control b){return Depth(a).CompareTo(Depth(b));});
            foreach(var parent in parents)parent.SuspendLayout();
            try {
                foreach(var parent in parents) {
                    var native=new List<Control>();
                    foreach(var control in groups[parent]) {
                        // Let WinForms enforce AutoSize and bounds constraints.
                        if(!control.IsHandleCreated || control.AutoSize || control.MinimumSize!=Size.Empty || control.MaximumSize!=Size.Empty)control.Bounds=bounds[control];
                        else native.Add(control);
                    }
                    if(native.Count==0)continue;
                    IntPtr batch=BeginDeferWindowPos(native.Count);
                    foreach(var control in native) {
                        if(batch==IntPtr.Zero)break;
                        var r=bounds[control];
                        batch=DeferWindowPos(batch,control.Handle,IntPtr.Zero,r.X,r.Y,r.Width,r.Height,0x0004|0x0010|0x0008|0x0100); // NOZORDER, NOACTIVATE, NOREDRAW, NOCOPYBITS
                    }
                    bool applied=batch!=IntPtr.Zero && EndDeferWindowPos(batch);
                    if(!applied)foreach(var control in native)if(control.Bounds!=bounds[control])control.Bounds=bounds[control];
                }
            } finally {foreach(var parent in parents)parent.ResumeLayout(false);}
            return true;
        }
        // A moved window's old pixels were discarded without a repaint (NOCOPYBITS | NOREDRAW), its child windows' too: repaint those with their
        // children, or labels and buttons inside a moved panel keep showing whatever was at their new place. Parents repaint the spots left behind.
        public void InvalidateChanges() {
            foreach(var control in moved)if(!control.IsDisposed)control.Invalidate(true);
            foreach(var control in repaint)if(!control.IsDisposed && !moved.Contains(control))control.Invalidate();
        }
        static int Depth(Control control) {int depth=0;for(var parent=control.Parent;parent!=null;parent=parent.Parent)depth++;return depth;}
    }

    // Original approved WAVs, retained with their streams for asynchronous playback.
    // A newer request wins; a rapid sequence never leaves an old sound queued.
    static class ModeSounds
    {
        static readonly object gate=new object();
        static readonly System.Media.SoundPlayer[] players=new System.Media.SoundPlayer[3];
        static int request;
        public static void Play(PhysMode mode)
        {
            int index=mode==PhysMode.Gpu?0:Math.Min((int)mode,2);   // Pro Max shares the Enhanced cue (as in the loader); GPU PhysX the Original one (the hooks are off)
            if(index<0)return;
            int token=System.Threading.Interlocked.Increment(ref request);
            System.Threading.ThreadPool.QueueUserWorkItem(delegate {
                lock(gate) {
                    if(token!=System.Threading.Interlocked.CompareExchange(ref request,0,0))return;
                    try {
                        if(players[index]==null) {
                            string name="UnhobbleX.Sound."+new[]{"off","exact","enhanced"}[index];
                            Stream source=typeof(ModeSounds).Assembly.GetManifestResourceStream(name);
                            if(source==null)return; // silence, never a system notification fallback
                            var player=new System.Media.SoundPlayer(source);player.Load();players[index]=player;
                        }
                        if(token!=System.Threading.Interlocked.CompareExchange(ref request,0,0))return;
                        foreach(var player in players)if(player!=null)player.Stop();
                        players[index].Play();
                    } catch(Exception) { } // sound failure cannot interrupt a mode change
                }
            });
        }
        public static void Stop()
        {
            System.Threading.Interlocked.Increment(ref request);
            lock(gate)foreach(var player in players)if(player!=null)try{player.Stop();}catch(Exception){}
        }
    }

    static class Off
    {
        public const int Magic = 0x00, Version = 0x04, Game = 0x08, HookOk = 0x0C, Pid = 0x10, Heartbeat = 0x14;
        public const int Enabled = 0x18, Threads = 0x1C, MinUs = 0x20, TargetUs = 0x24, SplitMin = 0x28, MaxK = 0x2C, LogStats = 0x30;
        public const int MaxThreads = 0x38, HwThreads = 0x3C;
        public const int CallsPar = 0x40, CallsSmall = 0x44, CallsBusy = 0x48, CallsOff = 0x4C;
        public const int FluidsSph = 0x50, FluidsNopi = 0x54, FluidsOther = 0x58, FluidsHw = 0x5C;
        public const int LastPackets = 0x60, LastParticles = 0x64, LastTasks = 0x68, LastWoken = 0x6C;
        public const int LastWall = 0x70, LastWork = 0x74, LastMaxThr = 0x78, LastPred = 0x7C;
        public const int AvgPar = 0x80, AvgOff = 0x84, AvgSmall = 0x88, AvgSpeedup = 0x8C, AvgEff = 0x90;
        public const int LastKind = 0x9C, ClothSingle = 0xA4, ClothBelow = 0xA8, ClothUnsup = 0xAC, ClothShared = 0xB0, ClothNoScale = 0xB4;
        public const int HistTotal = 0xA0, OverlayMode = 0xB8, OverlayStatus = 0xBC, Hist = 0x200, Dir = 0x1200;      // overlay: mode 0 off / 1 on (both sides write it), status = loader -> UI (Overlay.cs OvlStatus)
        public const int OverlayPos = 0x138;                                                                             // overlay: where the card sits, both sides write it (Overlay.cs OvlPos); 0 = a loader without it
        public const int EffectsMode = 0xCC, EffectsStatus = 0xD0, EffectsMultiplier = 0xD4;
        public const int EffectsSchema = 0xD8, EffectsBackend = 0xDC, EffectsCaps = 0xE0, EffectsActiveCaps = 0xE4, EffectsPerfFlags = 0xE8;
        public const int EffectsControllerMs = 0xEC, EffectsApplyMs = 0xF0, EffectsDiscoverMs = 0xF4, EffectsGpuSimMs = 0xF8, EffectsGpuRenderMs = 0xFC;
        public const int EffectsSpriteModules = 0x100, EffectsGooLods = 0x104, EffectsBatchEmitters = 0x108, EffectsParameterWrites = 0x10C, EffectsSmoothedFrameMs = 0x110;
        public const int AdaptiveMode = 0x114, AdaptiveSchema = 0x118, AdaptiveQuality = 0x11C, AdaptiveLimit = 0x120, AdaptiveFrameMs = 0x124, AdaptiveRemoved = 0x128;
        public const int SoundSchema = 0x12C, SoundMuted = 0x130, EffectsPromax = 0x134;
        public const int BudgetSchema = 0x140, BudgetMode = 0x144, BudgetFixed = 0x148, BudgetFps = 0x14C, BudgetBench = 0x150;   // UnhobbleX+ effort budget (loader/par_ctl.h): schema 1 = read; mode 0 adaptive / 1 fixed; fixed %; target FPS; a benchmark's lock
        public const int RateSchema=0x18C, RatePolicy=0x190, RateBench=0x194, RateApplied=0x198, RateEngine=0x19C, RateSync=0x1A0;
        public const int BenchmarkModeLock = 0x154;
        public const int OwnFxSchema = 0x158, OwnFxState = 0x15C, OwnFxOurs = 0x160, OwnFxOursParticles = 0x164, OwnFxHanded = 0x168, OwnFxHandedParticles = 0x16C;   // who simulates the particle effects (loader -> UI, Modes.cs OwnFx); schema 1 = read
        public const int OwnFxOutside = 0x170, OwnFxOutsideParticles = 0x174, OwnFxAlways = 0x178, OwnFxMoving = 0x17C;
        public const int OwnFxStepsTotal = 0x188, OwnFxSteps = 0x7410, OwnFxStepsN = 256;                                // the unified core's steps (ParOwnStep: ms, PhysX's step count then), read with schema 1; 0 steps = none, or a loader without them
        public const int PhysXProcessor = 0x13C;                                                                         // (loader -> UI) Modes.cs Processor: which processor the game's PhysX SDK got; 0 = a loader without it
        public const int FpsSrc = 0x1400, FramesTotal = 0x1404, ClockMs = 0x1408, FpsState = 0x140C, Frames = 0x1410;
        public const int HistN = 512, FramesN = 2048, Size = 32768;
        public const uint MagicValue = 0x43505850u;
    }

    class Block : IDisposable
    {
        MemoryMappedFile mmf; MemoryMappedViewAccessor v;
        public int Pid; public string Name;
        public static Block TryOpen(int pid, string name)
        {
            try
            {
                var f = MemoryMappedFile.OpenExisting("PhysXParCtl_" + pid, MemoryMappedFileRights.ReadWrite);
                var b = new Block { mmf = f, v = f.CreateViewAccessor(0, Off.Size, MemoryMappedFileAccess.ReadWrite), Pid = pid, Name = name };
                if ((uint)b.I(Off.Magic) != Off.MagicValue || b.I(Off.Version) != 4) { b.Dispose(); return null; }
                return b;
            }
            catch (Exception) { return null; }
        }
        // The game's block exists but this process may not open it: the game runs as administrator and the panel does not (GOG's Cryostasis
        // marks its exe "Run as administrator"; the loader keeps the default security, so only an elevated panel can reach it).
        public static bool Denied(int pid)
        {
            try { using (MemoryMappedFile.OpenExisting("PhysXParCtl_" + pid, MemoryMappedFileRights.ReadWrite)) { } return false; }
            catch (UnauthorizedAccessException) { return true; }
            catch (Exception) { return false; }
        }
        public int I(int o) { return v.ReadInt32(o); }
        public float F(int o) { return v.ReadSingle(o); }
        public void Set(int o, int x) { v.Write(o, x); }
        public byte[] Bytes(int o, int n) { var a = new byte[n]; v.ReadArray(o, a, 0, n); return a; }
        public string Dir()
        {
            var a = Bytes(Off.Dir, 260); int n = Array.IndexOf(a, (byte)0); if (n < 0) n = a.Length;
            return System.Text.Encoding.Default.GetString(a, 0, n);
        }
        public void Dispose() { try { v.Dispose(); mmf.Dispose(); } catch (Exception) { } }
    }

    // ------------------------------------------------------------------------------------------------ frame history + statistics
    class FrameLog
    {
        public List<uint> T = new List<uint>(); public List<float> Ms = new List<float>(); public List<byte> On = new List<byte>();
        public void Clear() { T.Clear(); Ms.Clear(); On.Clear(); }
        public void Add(uint t, float ms, bool on)
        {
            T.Add(t); Ms.Add(ms); On.Add(on ? (byte)1 : (byte)0);
            if (T.Count > 160000) { T.RemoveRange(0, 20000); Ms.RemoveRange(0, 20000); On.RemoveRange(0, 20000); }
        }
        // index of the first frame with time >= t
        public int LowerBound(long t)
        {
            int lo = 0, hi = T.Count;
            while (lo < hi) { int mid = (lo + hi) >> 1; if (T[mid] < t) lo = mid + 1; else hi = mid; }
            return lo;
        }
    }

    class FpsStats
    {
        public double Now, Avg, Low1, FrameMs; public int N; public bool Any;
        public static FpsStats Compute(FrameLog log, long nowMs, int windowSec)
        {
            var s = new FpsStats();
            if (log.T.Count == 0) return s;
            s.Any = true;
            int i1 = log.LowerBound(nowMs - 1000);
            s.Now = (log.T.Count - i1) / 1.0;
            if (log.T.Count - i1 > 0) { double sum = 0; for (int i = i1; i < log.T.Count; i++) sum += log.Ms[i]; s.FrameMs = sum / (log.T.Count - i1); }
            int i0 = log.LowerBound(nowMs - windowSec * 1000L);
            var list = new List<float>(); double sum2 = 0;
            for (int i = i0; i < log.T.Count; i++)
            {
                float ms = log.Ms[i]; if (ms > 2000f) continue;                       // loading screens / pauses do not count
                list.Add(ms); sum2 += ms;
            }
            s.N = list.Count;
            if (s.N > 0)
            {
                s.Avg = 1000.0 / (sum2 / s.N);
                list.Sort(); int worst = Math.Max(1, s.N / 100); double w = 0; for (int k = 0; k < worst; k++) w += list[s.N - 1 - k];
                s.Low1 = 1000.0 / (w / worst);
            }
            return s;
        }
    }

    // ------------------------------------------------------------------------------------------------ custom controls
    static class Theme
    {
        public static readonly Color Bg = Color.FromArgb(24, 26, 30), Grid = Color.FromArgb(60, 64, 72), Text = Color.FromArgb(150, 156, 166), Bright = Color.FromArgb(235, 238, 242);
        public static readonly Color On = Color.FromArgb(70, 200, 120), Off = Color.FromArgb(235, 90, 80), Grey = Color.FromArgb(140, 146, 156);
        public static readonly Color Unified = Color.FromArgb(157, 132, 206);       // the unified physics core's steps: UnhobbleX+'s violet, lightened (the overlay's step chart has the same)
    }

    // ------------------------------------------------------------------------------------------------ the mode switch
    class ModeEventArgs : EventArgs { public readonly PhysMode Mode; public ModeEventArgs(PhysMode mode) { Mode = mode; } }

    // One segment per mode the connected game offers (Modes.cs), the one in effect filled in its colour: green for Exact and red for Off, as the big toggle button was, violet for the enhanced effects.
    // Painted by hand like the other panels of this window so that only the model decides what shows: no drop-down for the refresh timer to disturb, no selection by the mouse wheel (the pane
    // under it scrolls instead), and no hidden control that holds the state.  Keyboard: Left / Right / Home / End move the focus mark between the segments, Space or Enter picks the marked one (an arrow
    // key alone must not switch the physics of a running game).
    class ModeSwitch : Control
    {
        public event EventHandler<ModeEventArgs> ModeChosen;
        ModeView view = ModeView.From(false, false, 0, 0, 0, 0, null);
        int hot = -1, down = -1, kbd = -1;                                    // the segment under the mouse, the segment the left button went down on, the segment the focus mark is on
        readonly Font labelFont = new Font("Segoe UI", 10f, FontStyle.Bold), captionFont = new Font("Segoe UI", 8f, FontStyle.Regular);
        readonly ReadableToolTip tip = new ReadableToolTip { AutoPopDelay = 15000, InitialDelay = 450, ReshowDelay = 100 };
        static readonly Color IdleFill = Color.White, HoverFill = Color.FromArgb(236, 240, 246), PressFill = Color.FromArgb(220, 227, 237), MutedFill = Color.FromArgb(228, 233, 240), EdgeColor = Color.FromArgb(200, 208, 220), InkColor = Color.FromArgb(35, 44, 58);

        public static Color ColorOf(PhysMode m) { return m == PhysMode.Off ? Color.FromArgb(200, 70, 60) : (m == PhysMode.Exact ? Color.FromArgb(46, 160, 90) : m == PhysMode.Enhanced ? Color.FromArgb(122, 84, 190) : m == PhysMode.Gpu ? Color.FromArgb(86, 140, 20) : Color.FromArgb(214, 110, 30)); }

        public ModeSwitch()
        {
            SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer | ControlStyles.ResizeRedraw | ControlStyles.Selectable | ControlStyles.StandardClick, true);
            TabStop = true; AccessibleName = "PhysX mode";
            Describe(view);
        }

        // The tool tip (what each mode on offer does) and the accessible description (what is selected) for a view.
        void Describe(ModeView v)
        {
            var sb = new System.Text.StringBuilder();
            foreach (ModeChoice c in v.Choices) { if (sb.Length > 0) sb.Append('\n'); sb.Append(c.Tip); }
            tip.SetToolTip(this, sb.ToString());
            int si = v.IndexOf(v.Selected);
            AccessibleDescription = v.Usable && si >= 0 ? "Selected: " + v.Choices[si].Label : v.Placeholder;
        }

        public ModeView View { get { return view; } }
        public int HotIndex { get { return hot; } }                           // the segment under the mouse (-1: none)
        public int KeyboardIndex { get { return kbd; } }                      // the segment the keyboard focus mark is on (-1: none)

        // The mouse pointer in client coordinates (a test replaces it).
        protected virtual Point Pointer { get { return PointToClient(Control.MousePosition); } }

        // After the switch changed under a resting pointer, the segment below it is the hot one again (and the hand cursor is back) without the mouse having to move.
        void ResetPointer()
        {
            hot = down = -1; Cursor = Cursors.Default;
            if (!IsHandleCreated || !Visible) return;
            Point p = Pointer;
            if (!ClientRectangle.Contains(p)) return;
            int h = HitTest(p);
            if (h >= 0) { hot = h; Cursor = Cursors.Hand; }
        }

        // The switch for the values the control block has now.  Nothing happens (no repaint, no tool tip change) while what it draws is the same: the refresh timer calls this every quarter second.
        public void SetView(ModeView v)
        {
            bool same = view.SameSwitch(v);
            view = v;
            if (same) return;
            ResetPointer();
            if (!Focused || kbd < 0 || kbd >= v.Choices.Count) kbd = v.Usable ? v.IndexOf(v.Selected) : -1;
            Describe(v);
            Invalidate();
        }

        // Segment i of n: equal widths over the client area; neighbours share their 1 px edge.
        Rectangle Segment(int i, int n)
        {
            int w = ClientSize.Width, x0 = (int)((long)w * i / n), x1 = i == n - 1 ? w : (int)((long)w * (i + 1) / n);
            return new Rectangle(x0, 0, Math.Max(1, x1 - x0 + (i == n - 1 ? 0 : 1)), ClientSize.Height);
        }
        public int HitTest(Point p)
        {
            if (!view.Usable) return -1;
            int n = view.Choices.Count;
            for (int i = 0; i < n; i++) { Rectangle r = Segment(i, n); r.Width = Math.Max(1, r.Width - (i == n - 1 ? 0 : 1)); if (r.Contains(p)) return i; }
            return -1;
        }

        protected override void OnPaint(PaintEventArgs e)
        {
            Graphics g = e.Graphics; g.Clear(Parent != null ? Parent.BackColor : BackColor);
            if (ClientSize.Width < 4 || ClientSize.Height < 4) return;
            if (!view.Usable)
            {
                var r = new Rectangle(0, 0, ClientSize.Width, ClientSize.Height);
                using (var b = new SolidBrush(MutedFill)) g.FillRectangle(b, r);
                using (var pen = new Pen(EdgeColor)) g.DrawRectangle(pen, 0, 0, r.Width - 1, r.Height - 1);
                TextRenderer.DrawText(g, view.Placeholder, labelFont, r, Color.DimGray, TextFormatFlags.HorizontalCenter | TextFormatFlags.VerticalCenter | TextFormatFlags.EndEllipsis | TextFormatFlags.NoPrefix | TextFormatFlags.SingleLine);
                return;
            }
            int n = view.Choices.Count, sel = view.IndexOf(view.Selected);
            for (int i = 0; i < n; i++) if (i != sel) PaintSegment(g, i, n, false);
            if (sel >= 0) PaintSegment(g, sel, n, true);                            // last: its edge stays on top of the neighbours'
        }

        void PaintSegment(Graphics g, int i, int n, bool selected)
        {
            ModeChoice c = view.Choices[i]; Rectangle r = Segment(i, n);
            Color accent = ColorOf(c.Mode);
            Color fill = selected ? accent : (i == down && i == hot ? PressFill : (i == hot ? HoverFill : IdleFill)), ink = selected ? Color.White : InkColor, sub = selected ? Color.FromArgb(235, 240, 245) : Color.DimGray;
            using (var b = new SolidBrush(fill)) g.FillRectangle(b, r);
            using (var pen = new Pen(selected ? ControlPaint.Dark(accent, 0.1f) : EdgeColor)) g.DrawRectangle(pen, r.X, r.Y, r.Width - 1, r.Height - 1);
            const TextFormatFlags flags = TextFormatFlags.HorizontalCenter | TextFormatFlags.EndEllipsis | TextFormatFlags.NoPrefix | TextFormatFlags.SingleLine | TextFormatFlags.NoPadding;
            var inner = Rectangle.Inflate(r, -4, 0);
            Func<string, bool> fits = t => TextRenderer.MeasureText(g, t, labelFont, new Size(int.MaxValue, int.MaxValue), flags).Width <= inner.Width;
            int dot = c.ShortLabel.IndexOf(" · ");
            string label = fits(c.Label) ? c.Label : fits(c.ShortLabel) || dot < 0 ? c.ShortLabel : c.ShortLabel.Substring(dot + 3);   // four segments in a narrow pane: the name without its number
            if (!fits(label) && c.Mode == PhysMode.Enhanced) label = "Enh.";
            int lh = labelFont.Height, ch = captionFont.Height;
            if (r.Height >= lh + ch + 8)                                            // room for two lines: the name, and a few words under it
            {
                int y0 = r.Y + (r.Height - (lh + ch - 2)) / 2;
                TextRenderer.DrawText(g, label, labelFont, new Rectangle(inner.X, y0, inner.Width, lh), ink, flags | TextFormatFlags.Top);
                TextRenderer.DrawText(g, c.Caption, captionFont, new Rectangle(inner.X, y0 + lh - 2, inner.Width, ch), sub, flags | TextFormatFlags.Top);
            }
            else TextRenderer.DrawText(g, label, labelFont, inner, ink, flags | TextFormatFlags.VerticalCenter);
            if (i == kbd && Focused && ShowFocusCues) ControlPaint.DrawFocusRectangle(g, Rectangle.Inflate(r, -3, -3), ink, fill);
        }

        protected override void OnMouseMove(MouseEventArgs e)
        {
            base.OnMouseMove(e);
            int h = HitTest(e.Location);
            if (h != hot) { hot = h; Cursor = h >= 0 ? Cursors.Hand : Cursors.Default; Invalidate(); }
        }
        protected override void OnMouseLeave(EventArgs e)
        {
            base.OnMouseLeave(e);
            if (hot != -1 || down != -1) { hot = down = -1; Cursor = Cursors.Default; Invalidate(); }
        }
        protected override void OnMouseDown(MouseEventArgs e)
        {
            base.OnMouseDown(e);
            if (e.Button != MouseButtons.Left) return;
            Focus(); down = HitTest(e.Location); Invalidate();
        }
        protected override void OnMouseUp(MouseEventArgs e)
        {
            base.OnMouseUp(e);
            int d = down; down = -1; Invalidate();
            if (e.Button == MouseButtons.Left && d >= 0 && d == HitTest(e.Location)) { kbd = d; Choose(d); }
        }
        protected override void OnGotFocus(EventArgs e) { base.OnGotFocus(e); if (view.Usable) kbd = view.IndexOf(view.Selected); Invalidate(); }
        protected override void OnLostFocus(EventArgs e) { base.OnLostFocus(e); Invalidate(); }

        protected override bool IsInputKey(Keys keyData)
        {
            switch (keyData & Keys.KeyCode) { case Keys.Left: case Keys.Right: case Keys.Home: case Keys.End: case Keys.Enter: return true; }
            return base.IsInputKey(keyData);
        }
        protected override void OnKeyDown(KeyEventArgs e)
        {
            base.OnKeyDown(e);
            if (!view.Usable) return;
            int n = view.Choices.Count, at = kbd >= 0 && kbd < n ? kbd : view.IndexOf(view.Selected), target = -1;
            if (e.KeyCode == Keys.Left) target = Math.Max(0, at - 1);
            else if (e.KeyCode == Keys.Right) target = Math.Min(n - 1, at + 1);
            else if (e.KeyCode == Keys.Home) target = 0;
            else if (e.KeyCode == Keys.End) target = n - 1;
            if (target >= 0) { e.Handled = true; if (target != kbd) { kbd = target; Invalidate(); } return; }
            if (e.KeyCode == Keys.Space || e.KeyCode == Keys.Enter) { e.Handled = true; Choose(at); }
        }

        // The user picked segment `index`: tell the owner (which writes the control block and calls SetView again); nothing when it is the mode already in effect.
        public void Choose(int index)
        {
            if (!view.Usable || index < 0 || index >= view.Choices.Count) return;
            PhysMode m = view.Choices[index].Mode;
            if (m == view.Selected) return;
            EventHandler<ModeEventArgs> h = ModeChosen;
            if (h != null) h(this, new ModeEventArgs(m));
        }

        protected override void Dispose(bool disposing)
        {
            if (disposing) { labelFont.Dispose(); captionFont.Dispose(); tip.Dispose(); }
            base.Dispose(disposing);
        }
    }

    class FpsPanel : Panel
    {
        public FpsStats S = new FpsStats(); public string Note = ""; public int Window = 30;
        public bool Compact, Narrow;
        // narrow panels shrink the whole readout instead of overlapping it (1 = designed size, from 480 px wide up)
        public static float FitFor(float widthPx) { return Math.Max(0.4f, Math.Min(1f, widthPx / 480f)); }
        public const int DesignHeight = 84;                  // the readout at its designed size: the big number on the left, three figures on the right, every caption on the top line above its figure
        readonly Font big = new Font("Segoe UI", 52f, FontStyle.Bold, GraphicsUnit.Pixel);
        readonly Font cap = new Font("Segoe UI", 10f, FontStyle.Regular, GraphicsUnit.Pixel);
        readonly Font val = new Font("Segoe UI", 23f, FontStyle.Bold, GraphicsUnit.Pixel);
        public FpsPanel() { DoubleBuffered = true; ResizeRedraw = true; BackColor = Theme.Bg; }
        protected override void Dispose(bool disposing)
        {
            if (disposing) { big.Dispose(); cap.Dispose(); val.Dispose(); }
            base.Dispose(disposing);
        }
        // The frames per second: the caption on the top line like the captions of the other figures, the number under it (smaller once it has four digits).
        void DrawNow(Graphics g, Brush bright, Brush grey, float captionY, float numberY)
        {
            bool huge = S.Now >= 1000;
            g.DrawString("FPS / NOW", cap, grey, 14, captionY);
            g.DrawString(S.Any ? S.Now.ToString("0") : "—", huge ? val : big, S.Any ? bright : grey, 8, huge ? numberY + 21 : numberY);
        }

        protected override void OnPaint(PaintEventArgs e)
        {
            var g = e.Graphics; float scale = g.DpiX / 96f;
            float fit = Compact ? 1f : Narrow ? Math.Min(1f, Height / (84f * scale)) : FitFor(Width / scale);
            g.ScaleTransform(scale * fit, scale * fit);
            float w = Width / (scale * fit);
            g.TextRenderingHint = System.Drawing.Text.TextRenderingHint.ClearTypeGridFit;
            using (var br = new SolidBrush(Theme.Bright)) using (var gr = new SolidBrush(Theme.Text))
            {
                if (Narrow && !Compact)
                {
                    if(w < 240)
                    {
                        float tightX = w * .47f, tightGap = (w - tightX - 8) / 2;
                        using(var nowFont=new Font("Segoe UI",36f,FontStyle.Bold,GraphicsUnit.Pixel))
                        using(var smallValue=new Font("Segoe UI",18f,FontStyle.Bold,GraphicsUnit.Pixel))
                        {
                            g.DrawString("FPS / NOW",cap,gr,10,8);
                            g.DrawString(S.Any?S.Now.ToString("0"):"—",S.Now>=1000?smallValue:nowFont,S.Any?br:gr,6,30);
                            g.DrawString("AVG",cap,gr,tightX,8);
                            g.DrawString("1% LOW",cap,gr,tightX+tightGap,8);
                            g.DrawString(S.Any?S.Avg.ToString("0"):"—",smallValue,br,tightX-2,25);
                            g.DrawString(S.Any?S.Low1.ToString("0"):"—",smallValue,br,tightX+tightGap-2,25);
                            g.DrawString("FRAME / ms",cap,gr,tightX,48);
                            g.DrawString(S.Any?S.FrameMs.ToString("0.0"):"—",smallValue,br,tightX-2,60);
                        }
                        return;
                    }
                    DrawNow(g, br, gr, 8, 17);
                    float narrowX = Math.Max(112, w * .41f), narrowGap = (w - narrowX) / 2;
                    g.DrawString("AVG / " + Window + " s", cap, gr, narrowX, 8);
                    g.DrawString("1% LOW", cap, gr, narrowX + narrowGap, 8);
                    g.DrawString(S.Any ? S.Avg.ToString("0") : "—", val, br, narrowX - 2, 20);
                    g.DrawString(S.Any ? S.Low1.ToString("0") : "—", val, br, narrowX + narrowGap - 2, 20);
                    g.DrawString("FRAME", cap, gr, narrowX, 61);
                    g.DrawString(S.Any ? S.FrameMs.ToString("0.0") + " ms" : "—", val, br, narrowX + 42, 48);
                    return;
                }
                if (Compact)
                {
                    g.TranslateTransform(0, Math.Max(0, Height / scale - 84) / 2);
                    DrawNow(g, br, gr, 12, 15);
                    float compactX = Math.Max(126, w * 0.44f), next = compactX + (w - compactX) / 2;
                    g.DrawString("1% LOW", cap, gr, compactX, 12);
                    g.DrawString(S.Any ? S.Low1.ToString("0") : "—", val, br, compactX - 2, 26);
                    g.DrawString("FRAME / ms", cap, gr, next, 12);
                    g.DrawString(S.Any ? S.FrameMs.ToString("0.0") : "—", val, br, next - 2, 26);
                    g.DrawString(S.Any ? "AVG " + S.Avg.ToString("0") + " FPS  /  " + Window + " s" : "FPS unavailable", cap, gr, compactX, 62);
                    return;
                }
                DrawNow(g, br, gr, 12, 13);
                float x = 150, gap = (w - x) / 3; int y = 12;
                g.DrawString("AVERAGE · " + Window + " s", cap, gr, x, y); g.DrawString(S.Any ? S.Avg.ToString("0") : "—", val, br, x - 2, y + 12);          // (average and 1% low are over the chosen window, the rest is the last second)
                g.DrawString("1% LOW · " + Window + " s", cap, gr, x + gap, y); g.DrawString(S.Any ? S.Low1.ToString("0") : "—", val, br, x + gap - 2, y + 12);
                g.DrawString("FRAME TIME", cap, gr, x + gap * 2, y); g.DrawString(S.Any ? S.FrameMs.ToString("0.0") + " ms" : "—", val, br, x + gap * 2 - 2, y + 12);
                if (!S.Any)                                                                                      // nothing counted yet: say why, under the (empty) figures
                    using (var format = new StringFormat { Trimming = StringTrimming.EllipsisCharacter, FormatFlags = StringFormatFlags.LineLimit })
                        g.DrawString(Note, cap, gr, new RectangleF(x, 58, w - x - 14, 26), format);
            }
        }
    }

    class FpsChart : Panel
    {
        public float[] Fps = new float[0]; public byte[] On = new byte[0]; public int Window = 30; public string Note = "";
        public bool Gpu;                                                     // NVIDIA GPU PhysX in the game: the hook-off frames are the graphics card's PhysX, not one CPU thread
        static readonly Color GpuColor = Color.FromArgb(118, 185, 0);
        public FpsChart() { DoubleBuffered = true; ResizeRedraw = true; BackColor = Theme.Bg; }
        protected override void OnPaint(PaintEventArgs e)
        {
            var g = e.Graphics; g.TextRenderingHint = System.Drawing.Text.TextRenderingHint.ClearTypeGridFit;
            int w = ClientSize.Width, h = ClientSize.Height; int padL = 36, padB = 18, padT = 8, padR = 8;
            int gw = w - padL - padR, gh = h - padB - padT;
            using (var f = new Font("Segoe UI", 7.5f)) using (var txt = new SolidBrush(Theme.Text)) using (var grid = new Pen(Theme.Grid))
            {
                if (Fps.Length == 0)
                {
                    using (var title = new Font("Segoe UI", 10f, FontStyle.Bold))
                    using (var centered = new StringFormat { Alignment = StringAlignment.Center, Trimming = StringTrimming.EllipsisCharacter })
                    {
                        int y = Math.Max(8, h / 2 - 26);
                        g.DrawString(w < 220 ? "No frames yet" : "FRAME-RATE HISTORY", title, txt, new RectangleF(12, y, w - 24, 24), centered);
                        if(h >= 75) g.DrawString(Note, f, txt, new RectangleF(20, y + 26, w - 40, Math.Max(16, h - y - 30)), centered);
                    }
                    return;
                }
                float max = 60f; foreach (var v in Fps) if (v > max) max = v; max = (float)(Math.Ceiling(max * 1.08 / 10.0) * 10.0);
                float[] lines = gh < 80 ? new[] { max, max * 0.5f } : new[] { max, max * 0.75f, max * 0.5f, max * 0.25f };
                foreach (var l in lines)
                {
                    int y = padT + (int)(gh - gh * l / max);
                    g.DrawLine(grid, padL, y, padL + gw, y); g.DrawString(l.ToString("0"), f, txt, 4, y - 7);
                }
                g.DrawString("-" + Window + " s", f, txt, padL, h - 15); g.DrawString("-" + (Window / 2) + " s", f, txt, padL + gw / 2 - 12, h - 15); g.DrawString("now", f, txt, padL + gw - 22, h - 15);
                int n = Fps.Length; float step = n > 1 ? (float)gw / (n - 1) : gw;
                g.SmoothingMode = SmoothingMode.AntiAlias;
                Color offColor = Gpu ? GpuColor : Theme.Off;
                using (var pOn = new Pen(Theme.On, 2f)) using (var pOff = new Pen(offColor, 2f)) using (var fOn = new SolidBrush(Color.FromArgb(40, Theme.On))) using (var fOff = new SolidBrush(Color.FromArgb(40, offColor)))
                {
                    pOn.LineJoin = LineJoin.Round; pOff.LineJoin = LineJoin.Round;
                    // One polygon and one polyline per run of samples with the same colour (a polygon and a line per sample made this the most expensive repaint in the window).
                    float bottom = padT + gh;
                    var run = new List<PointF>(n);
                    for (int i = 1; i < n; )
                    {
                        if (float.IsNaN(Fps[i - 1]) || float.IsNaN(Fps[i])) { i++; continue; }
                        bool on = On[i] != 0;
                        run.Clear();
                        run.Add(new PointF(padL + (i - 1) * step, padT + gh - gh * Math.Min(Fps[i - 1], max) / max));
                        for (; i < n && !float.IsNaN(Fps[i]) && (On[i] != 0) == on; i++)
                            run.Add(new PointF(padL + i * step, padT + gh - gh * Math.Min(Fps[i], max) / max));
                        var area = new PointF[run.Count + 2];
                        run.CopyTo(area); area[run.Count] = new PointF(run[run.Count - 1].X, bottom); area[run.Count + 1] = new PointF(run[0].X, bottom);
                        g.FillPolygon(on ? fOn : fOff, area);
                        g.DrawLines(on ? pOn : pOff, run.ToArray());
                    }
                }
                g.SmoothingMode = SmoothingMode.None;
                if (gh >= 90)
                using (var on = new SolidBrush(Theme.On)) using (var off = new SolidBrush(Gpu ? GpuColor : Theme.Off))
                {
                    bool anyOn = !Gpu || Array.IndexOf(On, (byte)1) >= 0;
                    if (anyOn) { g.FillRectangle(on, padL + 8, h - padB - 24, 8, 8); g.DrawString("UnhobbleX (multithreaded)", f, txt, padL + 20, h - padB - 27); }
                    g.FillRectangle(off, padL + 8, h - padB - 12, 8, 8); g.DrawString(Gpu ? "Hardware PhysX (GPU)" : "Stock PhysX (1 thread)", f, txt, padL + 20, h - padB - 15);
                }
            }
        }
    }

    // "Hobble meter": a team of stickmen hauling the physics load. What the game asks of PhysX is the cargo (an empty cart ... a crate ... an x87 anvil ...
    // a full cart ... everything, sized by the single-thread-equivalent PhysX work per frame); the strength is the thread count (one stickman when the hook is off,
    // one per thread when it is on). How hard they strain comes from the measured share of every frame the physics actually takes, so a light
    // scene is easy even for a single thread, and a heavy one is only a trudge until the team gets its hands on the rope.
    partial class HobblePanel : Panel
    {
        public bool Dense;
        // inputs (set by the main form about 4x a second; everything is smoothed here)
        public double Fps = double.NaN;                      // NaN = no frame data yet: the waiting-for-a-game scene
        public bool On, HasPhysics; public int Threads = 1;
        public double Load, Share, Speedup = 1;              // PhysX work per frame (ms, one-thread equivalent), share of the frame it takes, measured speed-up
        public bool OnGpu;                                   // NVIDIA GPU PhysX: the graphics card hauls everything (rendering, shading and the PhysX effects); the CPU threads sit it out
        // smoothed state
        bool primed; double sLoad, sShare, sT, sLogFps, sAnch, teamF = 1, leadX = -1;
        // sT = pace from the frame rate (how fast the game goes); the strain (lean, colour, sweat) comes from the physics share of the frame, Strain()
        // sAnch = how much of the slowness is NOT physics (0..1): the "game logic" load piled on top of the cargo (container, plus AI and DRM crates), heavier the worse it gets
        readonly ReadableToolTip tip = new ReadableToolTip { InitialDelay = 450, ReshowDelay = 100, AutoPopDelay = 15000 }; string tipText = "";
        const string Help = "The team hauls each frame's physics work.\n\nHeavier cargo means more physics per frame. More threads means more pullers (Original PhysX uses one).\n\nThe frame rate sets how fast the team goes. How hard they lean, and their colour, show how much of each frame physics takes (the bar). When the game itself is the slow part, an orange GAME LOGIC box rides on top.";
        void UpdateHelp(string reading)
        {
            string text = Help + "\n\n" + reading;
            if (text == tipText) return;
            tipText = text; tip.SetToolTip(this, text);
        }
        int cls = 1;
        double phase, scroll, roll, idleT;                   // run cycle, ground scroll, wheel angle, "waiting" clock
        readonly FramePacer anim;                            // display-paced animation tick (about 48 Hz at 144 Hz, 60 Hz at 60 Hz); a WM_TIMER one fired every 31 or 47 ms
        public string AdminGame;                             // a supported game runs as administrator, out of this panel's reach: said instead of "Waiting for a game"
        public bool Paused;                                  // set by the main window during a manual resize: the scene stands still instead of competing for the UI thread
        readonly Stopwatch clock = Stopwatch.StartNew(); double lastT;
        readonly Font cap = new Font("Segoe UI", 10.5f, FontStyle.Regular, GraphicsUnit.Pixel);
        readonly Font head = new Font("Segoe UI", 13f, FontStyle.Bold, GraphicsUnit.Pixel);
        float dpi = 1f;
        public HobblePanel() { DoubleBuffered = true; ResizeRedraw = true; BackColor = Theme.Bg; UpdateHelp("Waiting for frame data."); anim = new FramePacer(this, Step, 15); anim.Start(); }
        protected override void Dispose(bool disposing)
        {
            if (disposing) { anim.Dispose(); cap.Dispose(); head.Dispose(); tip.Dispose(); }
            base.Dispose(disposing);
        }

        // cargo classes by one-thread PhysX ms per frame (a 60 fps frame is 16.7 ms)
        static readonly double[] ClassMs = { 0.5, 1.5, 3.0, 5.5, 9.2 };
        // a plain "team green" accent (an evocative colour, not anybody's logo or exact brand value)
        static readonly Color Lime = Color.FromArgb(120, 196, 40), LimeDark = Color.FromArgb(48, 98, 20);
        // the trailer is always the same; each class piles one more thing on it: crate, barrel, x87 anvil, graphics card (a full cart), closed-source safe on top (everything),
        // (the card is always the same size, GpuScale; everything appears and disappears instantly).  The names match the overlay's k_cargo.
        static readonly string[] CargoName = { "an empty cart", "a crate", "a crate and a barrel", "an x87 anvil", "a full cart", "everything" };
        const float TrailerW = 92, GpuScale = 1f;
        const double need = 26 + 36 * GpuScale;               // scene height (in deck units) the view is fitted to: the tall card plus the deck; fixed, so nothing zooms
        const double FullStrain = 0.6;                       // physics taking this share of every frame = the team is at its limit (a quarter of the frame reads "steady")
        const double LogicShown = 0.25;                      // the game-logic box and its caption appear together from this much unexplained slowness
        double Strain() { return HasPhysics ? Math.Max(0, Math.Min(1, sShare / FullStrain)) : 0; }

        // effort (0 relaxed .. 1 flat out) from the frame rate: green from ~100 fps, yellowish below 60, straining (orange/red) below 40
        static double Effort(double fps)
        {
            if (fps >= 100) return 0;
            if (fps >= 60) return 0.25 * (100 - fps) / 40;
            if (fps >= 40) return 0.25 + 0.25 * (60 - fps) / 20;
            if (fps >= 15) return 0.5 + 0.5 * (40 - fps) / 25;
            return 1;
        }
        // 20 fps and below: all the way left, 40: almost, 60: the middle, 144 and up: all the way right
        static double PosOfFps(double fps)
        {
            if (fps <= 20) return 0;
            if (fps <= 40) return 0.15 * (fps - 20) / 20;
            if (fps <= 60) return 0.15 + 0.35 * (fps - 40) / 20;
            if (fps <= 144) return 0.5 + 0.5 * (fps - 60) / 84;
            return 1;
        }
        static int ClassOf(double ms) { int c = 0; while (c < ClassMs.Length && ms >= ClassMs[c]) c++; return c; }
        static float Lerp(float a, float b, double k) { return (float)(a + (b - a) * k); }
        static Color Mix(Color a, Color b, double k) { return Color.FromArgb((int)Lerp(a.A, b.A, k), (int)Lerp(a.R, b.R, k), (int)Lerp(a.G, b.G, k), (int)Lerp(a.B, b.B, k)); }
        static Color Tint(double t) { Color amber = Color.FromArgb(240, 200, 80); return t < 0.4 ? Mix(Theme.On, amber, t / 0.4) : Mix(amber, Theme.Off, (t - 0.4) / 0.6); }
        static double Smooth(double u) { u = Math.Max(0, Math.Min(1, u)); return u * u * (3 - 2 * u); }
        static double Pulse(double x, double a, double b, double edge) { return Smooth((x - a) / edge) * (1 - Smooth((x - b) / edge)); }

        // scene geometry; a short panel (tight) drops the title row and tucks the scene up under the commentary
        // a very short panel (tiny, under 64 px) has no room for a caption row above the scene: the caption goes on the left (x0 is where the scene starts) and the scene
        // uses the whole height, so it stays readable instead of shrinking to a smudge
        struct Geom { public float w, h, gy, sc, cargoW, gap, xMin, xRight, x0; public bool tight, tiny; public int nDraw; }
        Geom Gm(float w, float h)
        {
            var o = new Geom(); o.w = w; o.h = h; o.tight = h < 100; o.tiny = h < 64; o.gy = h - (o.tiny ? 6 : 14); float top = o.tiny ? 2 : o.tight ? 24 : 44;
            o.x0 = o.tiny ? (float)Math.Round(w * 0.40) : 0;
            o.sc = Math.Max(o.tiny ? 0.2f : 0.5f, Math.Min(1.4f, (o.gy - top - (o.tiny ? 4 : 10)) / (float)need));
            o.cargoW = TrailerW * o.sc; float rope = 16 * o.sc;
            int n = Math.Max(1, Math.Min(12, Threads));
            float span = (w - 70) - (o.x0 + 12 + o.cargoW + rope);            // room for the team's length
            float gap = 22 * o.sc;
            if (n > 1) gap = Math.Max(12 * o.sc, Math.Min(gap, span / (n - 1)));
            o.gap = gap; o.nDraw = n > 1 ? Math.Max(1, Math.Min(n, (int)(span / gap) + 1)) : 1;
            o.xMin = o.x0 + 12 + o.cargoW + rope + 10 * o.sc + (o.nDraw - 1) * gap; o.xRight = Math.Max(o.xMin + 24, w - 40);
            return o;
        }
        // the caption of a tiny panel: up to two lines on the left of the scene
        void TinyCaption(Graphics g, string text, Color c, Geom gm)
        {
            using (var b = new SolidBrush(c)) using (var f = new StringFormat { Trimming = StringTrimming.EllipsisWord, LineAlignment = StringAlignment.Center })
                g.DrawString(text, head, b, new RectangleF(10, 2, gm.x0 - 16, gm.h - 4), f);
        }

        // One animation frame.  Returns false when there is nothing to animate (the pacer then polls slowly), true otherwise.
        bool Step()
        {
            double now = clock.Elapsed.TotalSeconds, dt = Math.Min(0.1, now - lastT); lastT = now;
            var f = FindForm();
            if (!Visible || f == null || f.WindowState == FormWindowState.Minimized) return false;
            if (Paused) return true;
            if (double.IsNaN(Fps)) { UpdateHelp("Waiting for frame data."); primed = false; idleT += dt; Invalidate(); return true; }
            if (OnGpu)
            {
                if (!primed) { sLogFps = Math.Log(Math.Max(Fps, 1.0)); leadX = -1; primed = true; }
                sLogFps += (Math.Log(Math.Max(Fps, 1.0)) - sLogFps) * (1 - Math.Exp(-dt / 0.35));
                sT = Effort(Math.Exp(sLogFps)); idleT += dt;
                UpdateHelp(string.Format("GPU PhysX: frame {0:0.0} ms. The graphics card draws the game and runs PhysX in the same frame, so there's no CPU physics to time.", 1000.0 / Math.Exp(sLogFps)));
                var gg = Gm(Width / dpi, Height / dpi);
                double sg = 1.25 - 1.1 * sT;
                phase += dt * (3 + 9 * sg);
                double vg = 20 + 170 * sg; scroll += dt * vg; roll += dt * (vg / Math.Max(3.0, 7 * gg.sc) + 6 + 30 * sT);     // the fans spin up with the strain
                double goalG = gg.xMin + (gg.xRight - gg.xMin) * PosOfFps(Math.Exp(sLogFps));
                leadX = leadX < 0 ? goalG : leadX + (goalG - leadX) * (1 - Math.Exp(-dt / 0.3));
                Invalidate();
                return true;
            }
            double tl = HasPhysics ? Load : 0, ts = HasPhysics ? Share : 0;
            if (!primed) { sLoad = tl; sShare = ts; sT = Effort(Fps); cls = ClassOf(sLoad); sLogFps = Math.Log(Math.Max(Fps, 1.0)); teamF = Math.Max(1, Math.Min(12, Threads)); leadX = -1; primed = true; }
            double a = 1 - Math.Exp(-dt / 0.6);
            sLoad += (tl - sLoad) * a; sShare += (ts - sShare) * a;
            // cargo class with hysteresis; items appear and disappear instantly
            if (cls < ClassMs.Length && sLoad > ClassMs[cls] * 1.10) cls = ClassOf(sLoad);
            else if (cls > 0 && sLoad < ClassMs[cls - 1] * 0.90) cls = ClassOf(sLoad);
            sLogFps += (Math.Log(Math.Max(Fps, 1.0)) - sLogFps) * (1 - Math.Exp(-dt / 0.35));
            sT = Effort(Math.Exp(sLogFps));
            // the game-logic trailer: slowness that physics cannot explain (the physics share of the frame is small), strongest when the frame rate is really low;
            // nothing while the physics is still being measured (no physics timing yet says nothing about where the time goes)
            double tAnch = HasPhysics ? sT * Math.Max(0, Math.Min(1, 1 - sShare / 0.35)) : Load < 0 ? 0 : sT;
            sAnch += (tAnch - sAnch) * (1 - Math.Exp(-dt / 0.5));
            double frameMs = 1000.0 / Math.Exp(sLogFps);
            string tt = HasPhysics ? string.Format("Frame {0:0.0} ms: physics {1:0.0} ms, everything else {2:0.0} ms.", frameMs, Math.Min(frameMs, Share * frameMs), Math.Max(0, frameMs - Share * frameMs)) : Load < 0 ? "No physics timing yet." : "No physics work in recent frames.";
            UpdateHelp(tt);
            var gm = Gm(Width / dpi, Height / dpi);
            teamF += (gm.nDraw - teamF) * (1 - Math.Exp(-dt / 0.25));
            double s = 1.25 - 1.1 * sT;                                      // 1.25 = sprinting, 0.15 = crawling
            phase += dt * (3 + 9 * s);
            double v = 20 + 170 * s; scroll += dt * v; roll += dt * v / Math.Max(3.0, 7 * gm.sc);
            double goal = gm.xMin + (gm.xRight - gm.xMin) * PosOfFps(Math.Exp(sLogFps));      // where they are = the frame rate; how hard they strain = the physics
            leadX = leadX < 0 ? goal : leadX + (goal - leadX) * (1 - Math.Exp(-dt / 0.3));
            Invalidate();
            return true;
        }

        static PointF Dir(PointF p, double ang, float len) { return new PointF(p.X + (float)Math.Sin(ang) * len, p.Y + (float)Math.Cos(ang) * len); }   // ang 0 = straight down, + = forward

        static float HipY(float gy, float sc, double phase, double stride) { return gy - 23.5f * sc - (float)(Math.Abs(Math.Sin(phase)) * 2.4 * sc * stride); }

        // where the hands of a puller hold the rope (behind and at waist height)
        static PointF Hand(float x, float gy, float sc, double phase, double stride, double lean)
        {
            var hip = new PointF(x, HipY(gy, sc, phase, stride));
            var shoulder = Dir(hip, Math.PI - lean, 13 * sc);
            return Dir(Dir(shoulder, -0.75, 8 * sc), -0.95, 8 * sc);
        }

        // a stickman leaning into the rope: running legs, both arms back on the rope
        static void Puller(Graphics g, float x, float gy, float sc, Color c, double phase, double stride, double lean, double alpha)
        {
            var hip = new PointF(x, HipY(gy, sc, phase, stride));
            double up = Math.PI - lean;
            var neck = Dir(hip, up, 16 * sc); var shoulder = Dir(hip, up, 13 * sc); var headC = Dir(neck, up, 6.5f * sc);
            double amp = 0.45 + 0.30 * stride;
            Color cn = Color.FromArgb((int)(255 * alpha), c), cf = Color.FromArgb((int)(150 * alpha), c);
            using (var near = new Pen(cn, 2.5f * sc)) using (var far = new Pen(cf, 2.5f * sc)) using (var br = new SolidBrush(cn))
            {
                near.StartCap = near.EndCap = far.StartCap = far.EndCap = LineCap.Round; near.LineJoin = far.LineJoin = LineJoin.Round;
                for (int pass = 0; pass < 2; pass++)                           // far limbs first, then the body, then the near limbs
                {
                    if (pass == 1) g.DrawLine(near, hip, neck);
                    int k = 1 - pass; var pen = pass == 0 ? far : near;
                    double fi = phase + k * Math.PI;
                    double th = Math.Sin(fi) * amp, flex = 0.12 + 0.95 * Math.Max(0, Math.Cos(fi)) * (0.5 + 0.5 * stride);
                    var knee = Dir(hip, th, 13 * sc); var foot = Dir(knee, th - flex, 13 * sc); if (foot.Y > gy) foot.Y = gy;
                    g.DrawLines(pen, new[] { hip, knee, foot }); g.DrawLine(pen, foot, new PointF(foot.X + 3.5f * sc, foot.Y));
                    double tremble = Math.Sin(phase * 2 + k) * 0.05;
                    var elbow = Dir(shoulder, -0.75 + tremble - (pass == 0 ? 0.12 : 0), 8 * sc); var hand = Dir(elbow, -0.95 + tremble - (pass == 0 ? 0.12 : 0), 8 * sc);
                    g.DrawLines(pen, new[] { shoulder, elbow, hand });
                }
                g.FillEllipse(br, headC.X - 5 * sc, headC.Y - 5 * sc, 10 * sc, 10 * sc);
            }
        }

        static void Ground(Graphics g, float w, float h, float gy, float sc, double scroll)
        {
            using (var band = new LinearGradientBrush(new RectangleF(0, gy, w, h - gy + 1), Color.FromArgb(52, 56, 66), Theme.Bg, 90f)) g.FillRectangle(band, 0, gy + 1, w, h - gy);
            using (var line = new Pen(Theme.Grid, 2f)) g.DrawLine(line, 0, gy + 1, w, gy + 1);
            float spacing = 30 * sc, off = (float)(scroll % spacing);
            using (var tick = new Pen(Color.FromArgb(80, Theme.Text), 1.5f)) for (float x = -off; x < w + spacing; x += spacing) g.DrawLine(tick, x, gy + 4, x - 7 * sc, gy + 11);
        }

        static GraphicsPath RoundRect(float x, float y, float w, float h, float r)
        {
            var p = new GraphicsPath(); r = Math.Min(r, Math.Min(w, h) / 2); float d = r * 2;
            p.AddArc(x, y, d, d, 180, 90); p.AddArc(x + w - d, y, d, d, 270, 90); p.AddArc(x + w - d, y + h - d, d, d, 0, 90); p.AddArc(x, y + h - d, d, d, 90, 90); p.CloseFigure();
            return p;
        }

        static void Stencil(Graphics g, string text, float cx, float cy, float px, Color c)
        {
            using (var f = new Font("Segoe UI", Math.Max(5f, px), FontStyle.Bold, GraphicsUnit.Pixel)) using (var b = new SolidBrush(c))
            using (var fmt = new StringFormat { Alignment = StringAlignment.Center, LineAlignment = StringAlignment.Center })
                g.DrawString(text, f, b, new RectangleF(cx - 40, cy - 8, 80, 16), fmt);
        }

        static void Fan(Graphics g, float cx, float cy, float r, double roll, float squash)
        {
            var st = g.Save(); g.TranslateTransform(cx, cy); g.ScaleTransform(1f, squash);
            using (var b = new SolidBrush(Color.FromArgb(22, 24, 28))) g.FillEllipse(b, -r, -r, 2 * r, 2 * r);
            using (var p = new Pen(Lime, Math.Max(1f, r * 0.26f)) { StartCap = LineCap.Round, EndCap = LineCap.Round })
                for (int i = 0; i < 5; i++) { double an = roll * 2 + i * Math.PI * 2 / 5; g.DrawLine(p, 0, 0, (float)Math.Cos(an) * r * 0.8f, (float)Math.Sin(an) * r * 0.8f); }
            using (var p = new Pen(Color.FromArgb(90, 96, 106), 1f)) g.DrawEllipse(p, -r, -r, 2 * r, 2 * r);
            using (var b = new SolidBrush(Color.FromArgb(60, 64, 72))) g.FillEllipse(b, -r * 0.25f, -r * 0.25f, r * 0.5f, r * 0.5f);
            g.Restore(st);
        }

        // the upright graphics card (also the building block of the wall); l = left edge, bottom = ground line, f = size factor
        static void Gpu(Graphics g, float l, float bottom, float f, float sc, double roll)
        {
            float w = 15 * f * sc, h = 36 * f * sc;
            using (var path = RoundRect(l, bottom - h, w, h, Math.Max(1f, 2 * f * sc)))
            {
                using (var b = new SolidBrush(Color.FromArgb(46, 50, 58))) g.FillPath(b, path);
                using (var p = new Pen(Lime, Math.Max(0.8f, 1.4f * f))) g.DrawPath(p, path);
            }
            using (var b = new SolidBrush(Lime)) g.FillRectangle(b, l + 1 * f * sc, bottom - h, w - 2 * f * sc, 4 * f * sc);
            Fan(g, l + w / 2, bottom - 24 * f * sc, 5.6f * f * sc, roll, 1f); Fan(g, l + w / 2, bottom - 10 * f * sc, 5.6f * f * sc, roll, 1f);
        }

        // one piece of load on the trailer deck (y0 = deck top; x is the trailer's left edge); k pops it in (the colossal card drops in from above)
        static void Item(Graphics g, int tier, float x, float y0, float sc, double k, double roll)
        {
            float bx = 0, bw = 0;
            switch (tier) { case 1: bx = 5; bw = 18; break; case 2: bx = 25; bw = 14; break; case 3: bx = 41; bw = 22; break; case 4: bx = 64; bw = 15 * GpuScale; break; default: bx = 6; bw = 16; break; }
            float by = tier == 5 ? y0 - 15 * sc : y0;                                      // the safe sits on the crate
            var st = g.Save();
            { double s = Math.Max(0.02, Smooth(k)); g.TranslateTransform(x + (bx + bw / 2) * sc, by); g.ScaleTransform((float)s, (float)s); g.TranslateTransform(-(x + (bx + bw / 2) * sc), -by); }
            float l = x + bx * sc; Color edge = Color.FromArgb(25, 27, 32);
            switch (tier)
            {
                case 1:
                    using (var b = new SolidBrush(Color.FromArgb(176, 128, 74))) g.FillRectangle(b, l, y0 - 15 * sc, bw * sc, 15 * sc);
                    using (var p = new Pen(Color.FromArgb(120, 80, 42), 1.5f * sc)) { g.DrawRectangle(p, l, y0 - 15 * sc, bw * sc, 15 * sc); g.DrawLine(p, l + 1 * sc, y0 - 1 * sc, l + (bw - 1) * sc, y0 - 14 * sc); }
                    Stencil(g, "x87", l + bw * sc / 2, y0 - 10.5f * sc, 6.5f * sc, Lime);
                    break;
                case 2:
                    using (var path = RoundRect(l, y0 - 21 * sc, bw * sc, 21 * sc, 3 * sc))
                    {
                        using (var b = new LinearGradientBrush(new RectangleF(l, y0 - 21 * sc, bw * sc, 21 * sc), Color.FromArgb(150, 220, 70), LimeDark, 0f)) g.FillPath(b, path);
                        using (var p = new Pen(edge, 1.3f)) g.DrawPath(p, path);
                    }
                    using (var band = new Pen(Color.FromArgb(150, 20, 50, 10), 1.6f * sc)) { g.DrawLine(band, l, y0 - 15 * sc, l + bw * sc, y0 - 15 * sc); g.DrawLine(band, l, y0 - 6 * sc, l + bw * sc, y0 - 6 * sc); }
                    break;
                case 3:
                    using (var b = new SolidBrush(Color.FromArgb(104, 108, 120)))
                        g.FillPolygon(b, new[] { new PointF(l, y0 - 17 * sc), new PointF(l + 22 * sc, y0 - 17 * sc), new PointF(l + 20 * sc, y0 - 11 * sc), new PointF(l + 15 * sc, y0 - 10 * sc), new PointF(l + 16 * sc, y0 - 5 * sc), new PointF(l + 19 * sc, y0 - 5 * sc), new PointF(l + 19 * sc, y0), new PointF(l + 4 * sc, y0), new PointF(l + 4 * sc, y0 - 5 * sc), new PointF(l + 8 * sc, y0 - 5 * sc), new PointF(l + 9 * sc, y0 - 10 * sc), new PointF(l + 4 * sc, y0 - 11 * sc) });
                    using (var b = new SolidBrush(Lime)) g.FillRectangle(b, l, y0 - 17 * sc, 22 * sc, 2.4f * sc);
                    Stencil(g, "x87", l + 11 * sc, y0 - 8 * sc, 6.5f * sc, Color.FromArgb(235, 235, 240));
                    break;
                case 4:
                    Gpu(g, l, y0, GpuScale, sc, roll);
                    break;
                case 5:                                                                         // (drawn from by: on top of the crate, not over it)
                    using (var path = RoundRect(l, by - 14 * sc, bw * sc, 14 * sc, 2 * sc))
                    {
                        using (var b = new LinearGradientBrush(new RectangleF(l, by - 14 * sc, bw * sc, 14 * sc), Color.FromArgb(140, 214, 64), LimeDark, 90f)) g.FillPath(b, path);
                        using (var p = new Pen(edge, 1.3f)) g.DrawPath(p, path);
                    }
                    using (var p = new Pen(Color.FromArgb(235, 240, 235), 1.4f)) g.DrawEllipse(p, l + 3 * sc, by - 11 * sc, 6 * sc, 6 * sc);                      // dial
                    using (var b = new SolidBrush(Color.FromArgb(240, 200, 70))) g.FillRectangle(b, l + 10 * sc, by - 8 * sc, 5 * sc, 4.5f * sc);                // padlock
                    using (var p = new Pen(Color.FromArgb(220, 224, 232), 1.2f)) g.DrawArc(p, l + 10.6f * sc, by - 11 * sc, 3.8f * sc, 5 * sc, 180, 180);
                    break;
                default:
                    break;
            }
            g.Restore(st);
        }

        // the trailer, standing on the ground with its left edge at x, carrying the first `cls` items (the newest one pops in with k);
        // sag pushes the deck and load down (and back up) while the trailer settles under a dropped load
        static void Cargo(Graphics g, int cls, float x, float gy, float sc, double k, double roll, float sag, double heavy)
        {
            using (var sh = new SolidBrush(Color.FromArgb(80, 0, 0, 0))) g.FillEllipse(sh, x, gy - 2.5f, TrailerW * sc, 6);
            float y0 = gy - 15 * sc;
            var st = g.Save(); g.TranslateTransform(0, sag);
            for (int t = 1; t <= cls; t++) Item(g, t, x, y0, sc, 1, roll);
            if (heavy > LogicShown) DrawLogic(g, cls, x, y0, sc, heavy);
            using (var b = new SolidBrush(Color.FromArgb(96, 104, 118))) g.FillRectangle(b, x + 3 * sc, y0, 78 * sc, 4 * sc);
            using (var b = new SolidBrush(Lime)) g.FillRectangle(b, x + 3 * sc, y0, 78 * sc, 1.6f * sc);
            using (var p = new Pen(Color.FromArgb(96, 104, 118), 2.4f * sc) { StartCap = LineCap.Round, EndCap = LineCap.Round }) g.DrawLine(p, x + 78 * sc, y0 + 2 * sc, x + (TrailerW - 2) * sc, gy - 9 * sc);   // tow bar
            using (var p = new Pen(Color.FromArgb(200, 204, 214), 1.4f)) g.DrawEllipse(p, x + (TrailerW - 4.5f) * sc, gy - 11.5f * sc, 5 * sc, 5 * sc);
            g.Restore(st);
            foreach (float wx in new[] { 26f, 58f })
            {
                float cxw = x + wx * sc, cyw = gy - 7 * sc, rw = 7 * sc;
                using (var b = new SolidBrush(Color.FromArgb(30, 30, 34))) g.FillEllipse(b, cxw - rw, cyw - rw, 2 * rw, 2 * rw);
                using (var b = new SolidBrush(Lime)) g.FillEllipse(b, cxw - rw * 0.55f, cyw - rw * 0.55f, rw * 1.1f, rw * 1.1f);
                using (var p = new Pen(LimeDark, 1.2f)) for (int i = 0; i < 3; i++) { double an = roll + i * Math.PI / 3; g.DrawLine(p, cxw + (float)Math.Cos(an) * rw * 0.5f, cyw + (float)Math.Sin(an) * rw * 0.5f, cxw - (float)Math.Cos(an) * rw * 0.5f, cyw - (float)Math.Sin(an) * rw * 0.5f); }
            }
        }

        // Nobody is playing yet: he stands about next to his crate, breathing, taps a foot, checks his watch and shrugs, on a 9 s loop.
        void Idle(Graphics g, float w, float h)
        {
            var gm = Gm(w, h); float gy = gm.gy, sc = gm.sc; bool tight = gm.tight;
            Ground(g, w, h, gy, sc, 0);
            double it = idleT, cyc = it % 9.0;
            double watch = Pulse(cyc, 3.2, 5.6, 0.5), shrug = Pulse(cyc, 6.4, 7.6, 0.35);
            double tap = Math.Max(1 - Smooth((cyc - 2.6) / 0.4), Smooth((cyc - 8.4) / 0.5));
            float lift = (float)(tap * Math.Max(0, Math.Sin(it * 7)) * 3.5 * sc);
            Color col = Color.FromArgb(150, 170, 205);
            float x = Math.Max(gm.x0 + 150 * sc, gm.x0 + (w - gm.x0) * 0.5f), breath = (float)(Math.Sin(it * 2.2) * 0.7 * sc);
            float cx0 = x - 46 * sc - TrailerW * sc;
            var hip = new PointF(x, gy - 25 * sc + breath);
            double up = Math.PI - (0.03 + 0.10 * watch);
            var neck = Dir(hip, up, 16 * sc); var shoulder = Dir(hip, up, 13 * sc); shoulder.Y -= (float)(2 * sc * shrug);
            var headC = Dir(neck, up, 6.5f * sc); headC.X += (float)(1.6 * sc * watch); headC.Y += (float)(1.2 * sc * watch);
            Cargo(g, 1, cx0, gy, sc, 1, 0, 0, 0);
            var attach = new PointF(cx0 + TrailerW * sc, gy - 9 * sc); var waist = new PointF(x - 2 * sc, hip.Y + 2 * sc);
            using (var rp = new Pen(Color.FromArgb(185, 185, 190), 1.8f)) g.DrawCurve(rp, new[] { waist, new PointF((waist.X + attach.X) / 2, (waist.Y + attach.Y) / 2 + 9 * sc), attach }, 0.5f);
            using (var sh = new SolidBrush(Color.FromArgb(70, 0, 0, 0))) g.FillEllipse(sh, x - 14 * sc, gy - 2.5f, 28 * sc, 6);
            using (var near = new Pen(col, 2.5f * sc)) using (var far = new Pen(Color.FromArgb(150, col), 2.5f * sc)) using (var br = new SolidBrush(col))
            {
                near.StartCap = near.EndCap = far.StartCap = far.EndCap = LineCap.Round; near.LineJoin = far.LineJoin = LineJoin.Round;
                for (int pass = 0; pass < 2; pass++)
                {
                    var pen = pass == 0 ? far : near;
                    if (pass == 1) g.DrawLine(near, hip, neck);
                    var foot = new PointF(x + (pass == 0 ? -4 : 4) * sc, gy - (pass == 1 ? lift : 0));
                    var knee = new PointF((hip.X + foot.X) / 2 + (1.5f + (pass == 1 ? lift * 0.4f : 0)) * sc, (hip.Y + foot.Y) / 2);
                    g.DrawLines(pen, new[] { hip, knee, foot }); g.DrawLine(pen, foot, new PointF(foot.X + 3.5f * sc, foot.Y));
                    double ua, fa;
                    if (pass == 1) { ua = 0.1 + 0.4 * watch; ua += (0.8 - ua) * shrug; fa = 0.3 + 2.3 * watch; fa += (2.0 - fa) * shrug; }
                    else { ua = -0.1 + 0.9 * shrug; fa = 0.1 + 1.9 * shrug; }
                    var elbow = Dir(shoulder, ua, 8 * sc); var hand = Dir(elbow, fa, 8 * sc);
                    g.DrawLines(pen, new[] { shoulder, elbow, hand });
                }
                g.FillEllipse(br, headC.X - 5 * sc, headC.Y - 5 * sc, 10 * sc, 10 * sc);
            }
            using (var tb = new SolidBrush(Color.FromArgb((int)(220 * shrug), Theme.Bright))) g.DrawString("?", head, tb, headC.X + 8 * sc, headC.Y - 20 * sc);
            using (var tb = new SolidBrush(Color.FromArgb((int)(200 * watch), Theme.Text))) g.DrawString("...", head, tb, headC.X + 8 * sc, headC.Y - 20 * sc);
            string wait = AdminGame != null ? AdminGame + " runs as admin: use Start game in Games" : "Waiting for a game" + new string('.', (int)(it * 1.5) % 4);
            if (gm.tiny) TinyCaption(g, wait, Color.FromArgb(150, 170, 205), gm);
            else using (var gr = new SolidBrush(Color.FromArgb(150, 170, 205))) g.DrawString(wait, head, gr, 10, tight ? 4 : 21);
        }

        // Rotating one-liners in the title row. Pure parody, text only: no logos, no brand colours, nobody is named.
        // Pools: 0 no game yet, 1 light load, 2 one thread under a heavy load (plus the cargo lines below), 3 several threads, 4 the game itself is the slow part (plain explanations),
        // 5 no game yet in GPU PhysX mode.
        static readonly string[][] Jokes = {
            new[] { "Compiling excuses for single-threaded code...", "PhysX is waiting too. On one thread, naturally.", "Nothing says \"optimized\" like x87 math." },
            new[] { "Light physics: one thread copes. For once.", "Nothing to haul. Team Green takes the credit.", "One thread, no sweat. Enjoy it while it lasts." },
            new[] { "x87: cutting-edge floating point, circa 1980.", "Built for x87 long after SSE2 was everywhere.", "A GPU would fix this. Funny how that works.", "Team Green: have you tried buying more?" },
            new[] { "Many hands, light work. Mind the x87, though.", "Forced to share the load. Team Green can't relate.", "Ancient x87 math, modern teamwork." },
            new[] { "The orange box is the game's own work, not physics.", "Low FPS doesn't always mean physics.", "More threads can't speed up the game's own work." },
            new[] { "The graphics card is warmed up and waiting.", "GPU PhysX: one card will do it all.", "The CPU threads already booked the bench." }
        };
        // Pool 2 also counts this PC's idle threads and jokes about the cargo, but only about items that are on the cart right now.
        string[] pool2; int pool2Cls = -1;
        string[] JokePool(int pool)
        {
            if (pool != 2) return Jokes[pool];
            if (pool2 != null && pool2Cls == cls) return pool2;
            var list = new List<string>(Jokes[2]);
            int cores = Environment.ProcessorCount;
            if (cores > 2) list.Insert(0, "One thread pulls. " + (cores - 1) + " others watch.");
            if (cls >= 3) list.Add("The anvil is x87. Heavier than it needs to be.");
            if (cls >= 4) list.Add("Mega graphics card: sold separately, of course.");
            if (cls >= 5) list.Add("The safe is locked. Proprietary, naturally.");
            pool2 = list.ToArray(); pool2Cls = cls;
            return pool2;
        }
        void DrawJoke(Graphics g, float w, int pool, float reserve, float y)
        {
            if (pool < 0) return;                                                // (nothing fits the moment, e.g. while the physics is still being measured)
            string[] jokes = JokePool(pool);
            double slot = clock.Elapsed.TotalSeconds / 7.0; int i = (int)slot % jokes.Length; double f = slot - Math.Floor(slot);
            double fade = Math.Min(Smooth(f / 0.08), 1 - Smooth((f - 0.92) / 0.08));
            string text = jokes[i]; var sz = g.MeasureString(text, cap);
            if (sz.Width > w - reserve) return;                                  // never collide with the title / commentary
            using (var jb = new SolidBrush(Color.FromArgb((int)(190 * fade), Theme.Text))) g.DrawString(text, cap, jb, w - sz.Width - 10, y);
        }

        // The "game logic" load, piled on top of the other items: an orange container that grows taller with how much of the slowness is not physics
        // (heavy 0..1) on the barrel and anvil; past 0.4 an "AI" crate joins on the crate / safe, past 0.7 a "DRM" crate on the card.
        static void DrawLogic(Graphics g, int cls, float x, float y0, float sc, double heavy)
        {
            Color txt = Color.FromArgb(255, 245, 232);
            float baseY = y0 - (cls >= 2 ? 21 : 0) * sc;                                    // on the barrel when there is one, else on the deck
            float ch = (11 + 6 * (float)heavy) * sc, cx = x + 24 * sc, cw = 40 * sc;
            using (var p = new Pen(Color.FromArgb(76, 80, 92), 2f * sc))                     // a post down to the anvil / deck on the open end
                g.DrawLine(p, x + 62 * sc, baseY, x + 62 * sc, y0 - (cls >= 3 ? 17 : 0) * sc);
            using (var path = RoundRect(cx, baseY - ch, cw, ch, 1.5f * sc))
            {
                using (var b = new LinearGradientBrush(new RectangleF(cx, baseY - ch, cw, ch), Color.FromArgb(236, 154, 70), Color.FromArgb(214, 124, 48), 90f)) g.FillPath(b, path);
                using (var p = new Pen(Color.FromArgb(120, 62, 20), 1.2f)) g.DrawPath(p, path);
            }
            using (var p = new Pen(Color.FromArgb(110, 120, 62, 20), 1f)) for (int k = 1; k < 4; k++) g.DrawLine(p, cx + k * 10 * sc, baseY - ch + 1.5f * sc, cx + k * 10 * sc, baseY - 1.5f * sc);
            Stencil(g, "GAME LOGIC", cx + cw / 2, baseY - ch / 2, 5.8f * sc, txt);
            if (heavy > 0.4)
            {
                float by = y0 - (cls >= 5 ? 29 : (cls >= 1 ? 15 : 0)) * sc;
                using (var b = new SolidBrush(Color.FromArgb(150, 108, 74))) g.FillRectangle(b, x + 6 * sc, by - 9 * sc, 16 * sc, 9 * sc);
                Stencil(g, "AI", x + 14 * sc, by - 4.5f * sc, 6f * sc, txt);
            }
            if (heavy > 0.7)
            {
                float by = y0 - (cls >= 4 ? 36 : 0) * sc;
                using (var b = new SolidBrush(Color.FromArgb(96, 104, 140))) g.FillRectangle(b, x + 64 * sc, by - 9 * sc, 15 * sc, 9 * sc);
                Stencil(g, "DRM", x + 71.5f * sc, by - 4.5f * sc, 5.6f * sc, txt);
            }
        }

        // thin frame-time bar: how much of one frame the fluid physics takes (green) versus everything else (grey); the tick is the 60 fps budget (16.7 ms)
        void FrameBar(Graphics g, float w, float y)
        {
            double frameMs = 1000.0 / Math.Exp(sLogFps), physMs = Math.Min(frameMs, Math.Max(0, sShare) * frameMs), full = Math.Max(frameMs, 33.3);
            float x0 = 10, bw = w - 20;
            using (var b = new SolidBrush(Color.FromArgb(44, 48, 58))) g.FillRectangle(b, x0, y, bw, 4);
            float pw = (float)(bw * physMs / full); if (physMs > 0 && pw < 1.5f) pw = 1.5f;
            float rw = (float)(bw * (frameMs - physMs) / full);
            using (var b = new SolidBrush(Color.FromArgb(96, 104, 120))) g.FillRectangle(b, x0 + pw, y, Math.Max(0, rw), 4);
            using (var b = new SolidBrush(Lime)) g.FillRectangle(b, x0, y, pw, 4);
            float tx = (float)(x0 + bw * 16.7 / full);
            using (var p = new Pen(Color.FromArgb(150, 220, 120, 110), 1f)) g.DrawLine(p, tx, y - 2, tx, y + 6);
        }

        // t = the physics strain (Strain()): how hard the haul is, not how fast the game runs
        string Caption(double t)
        {
            if (!HasPhysics) return Load < 0 ? "Measuring physics load..." : sAnch > LogicShown ? "No physics right now. The game itself is the slow part." : "No physics to haul right now.";
            if (sAnch > LogicShown) return "Physics is fine. The game itself is the slow part.";
            string how = t < 0.2 ? "easy" : t < 0.5 ? "steady" : t < 0.8 ? "straining" : "at its limit";      // (easy: under 12% of the frame)
            int n = Math.Max(1, Threads);
            if (n == 1) return "One thread hauls " + CargoName[cls] + ": " + how + ".";
            if (Speedup < 1.3) return n + " threads on " + CargoName[cls] + ": too small to split.";      // the overlay's cut-off too
            return n + " threads share " + CargoName[cls] + ": " + how + ".";
        }

        protected override void OnPaint(PaintEventArgs e)
        {
            var g = e.Graphics; float k = g.DpiX / 96f; dpi = k; g.ScaleTransform(k, k);
            g.SmoothingMode = SmoothingMode.AntiAlias; g.TextRenderingHint = System.Drawing.Text.TextRenderingHint.ClearTypeGridFit;
            float w = Width / k, h = Height / k; if (w < 10 || h < 10) return;
            using (var bg = new LinearGradientBrush(new RectangleF(0, 0, w, h + 1), Theme.Bg, Color.FromArgb(32, 36, 44), 90f)) g.FillRectangle(bg, 0, 0, w, h);
            var gm = Gm(w, h); float gy = gm.gy, sc = gm.sc; bool tight = gm.tight;
            if (!tight) using (var gr = new SolidBrush(Theme.Text)) g.DrawString(Dense ? "HOBBLE METER" : OnGpu ? "HOBBLE METER  ·  one graphics card, all the work" : "HOBBLE METER  ·  physics load vs. threads", cap, gr, 10, 6);
            if (!primed) { if (!gm.tiny) DrawJoke(g, w, OnGpu ? 5 : 0, tight ? 220 : 240, 6); Idle(g, w, h); return; }
            if (OnGpu) { PaintGpu(g, w, h, gm); return; }
            // two separate readings: the pace (stride, speed, ground) is the frame rate, the strain (lean, colour, sweat) is the physics share of the frame
            double t = Strain(), s = 1.25 - 1.1 * sT;
            Color idleCol = Color.FromArgb(150, 170, 205), col = !HasPhysics && Load < 0 ? idleCol : Tint(t);     // (still measuring: no colour says how hard it is yet)
            double stride = Math.Min(1.2, 0.35 + 0.65 * s), lean = 0.12 + 0.50 * t;

            // commentary + joke (the game-logic line takes the frame rate's colour: it is about the game's speed, not the physics)
            string cmt = Caption(t);
            Color cmtCol = sAnch > LogicShown ? Tint(sT) : col;
            if (gm.tiny) TinyCaption(g, cmt, cmtCol, gm);
            else using (var cb = new SolidBrush(cmtCol)) using (var cf = new StringFormat { FormatFlags = StringFormatFlags.NoWrap, Trimming = StringTrimming.EllipsisCharacter })
                g.DrawString(cmt, head, cb, new RectangleF(10, tight ? 4 : 21, w - 20, 18), cf);
            int pool = !HasPhysics && Load < 0 ? -1 : sAnch > LogicShown ? 4 : (On && Threads > 1 ? 3 : (!HasPhysics || t < 0.2 ? 1 : 2));
            if (!gm.tiny) DrawJoke(g, w, pool, tight ? 10 + g.MeasureString(cmt, head).Width + 24 : 240, 6);

            Ground(g, w, h, gy, sc, scroll);   // marks stream past faster the faster they run
            if (HasPhysics && !tight) FrameBar(g, w, 39);

            int n = gm.nDraw; float lx = (float)leadX; if (lx < 0) lx = gm.xRight;
            float rearX = lx - (n - 1) * gm.gap;
            // speed streaks behind the leader when they are flying
            if (s > 0.9)
            {
                int a = (int)Math.Min(120, (s - 0.9) * 300);
                using (var sp = new Pen(Color.FromArgb(a, Theme.On), 2f) { StartCap = LineCap.Round, EndCap = LineCap.Round })
                    for (int i = 0; i < 3; i++) { float len = 14 + 20 * (float)(s - 0.9) * 3, sy = gy - 14 * sc - i * 13 * sc, sx = lx - 16 * sc - (float)((scroll * 2 + i * 9) % 14); g.DrawLine(sp, sx - len, sy, sx, sy); }
            }

            // cargo, rope, team
            float cargoRight = rearX - 23 * sc, cargoLeft = cargoRight - TrailerW * sc;
            Cargo(g, cls, cargoLeft, gy, sc, 1, roll, 0f, sAnch);
            var pts = new List<PointF>(); pts.Add(new PointF(cargoRight, gy - 9 * sc));
            for (int i = 0; i < n; i++) pts.Add(Hand(rearX + i * gm.gap, gy, sc, phase + i * 0.7, stride, lean));
            using (var rp = new Pen(Color.FromArgb(185, 185, 190), 1.8f)) g.DrawLines(rp, pts.ToArray());
            int shown = (int)Math.Ceiling(teamF);
            for (int i = 0; i < n; i++)
            {
                double alpha = Math.Max(0, Math.Min(1, teamF - i + (i == n - 1 ? 1 : 0)));          // the leader is always there; others fade in / out with the thread count
                if (i >= shown && i != n - 1) continue;
                float px = rearX + i * gm.gap;
                using (var sh = new SolidBrush(Color.FromArgb((int)(70 * alpha), 0, 0, 0))) g.FillEllipse(sh, px - 15 * sc, gy - 2.5f, 30 * sc, 6);
                Puller(g, px, gy, sc, col, phase + i * 0.7, stride, lean, alpha);
            }
            if (t > 0.3)                                                          // the leader sweats when the load is heavy
            {
                var headP = new PointF(lx + 4 * sc, HipY(gy, sc, phase, stride) - 36 * sc);
                for (int i = 0; i < 3; i++)
                {
                    double age = (phase / (2 * Math.PI) * 0.6 + i / 3.0) % 1.0;
                    int a = (int)(255 * (1 - age) * Math.Min(1, (t - 0.3) * 4));
                    using (var dr = new SolidBrush(Color.FromArgb(a, 135, 206, 250))) g.FillEllipse(dr, headP.X - (float)(age * 20 * sc) - 2, headP.Y - 3 * sc + (float)(age * age * 26 * sc), 3 * sc, 4.5f * sc);
                }
            }
        }
    }

    // GPU PhysX scene of the hobble meter (HobblePanel.OnGpu): one graphics card on legs hauls a trailer stacked with the frame's GPU work, rendering, shading and post effects, with the
    // PhysX crate on top; the CPU threads watch from a bench.  The frame rate sets the pace and the strain as in the CPU scene; as the card nears its limit its fans spin up,
    // it glows hot and heat rises off it: the PhysX work comes out of the same budget as the graphics.
    partial class HobblePanel
    {
        static readonly string[] GpuJokes = {
            "One card, one budget: graphics and PhysX share it.", "The CPU threads watch from the bench.", "Every particle is paid for in frame time.",
            "Rendering, shading, and now the physics too.", "A busy card has no spare room for PhysX.", "Power limit: the one wall no driver moves."
        };

        static void Crate(Graphics g, float x, float y, float w, float h, float sc, Color top, Color bottom, string label)
        {
            using (var path = RoundRect(x, y, w, h, 1.6f * sc))
            {
                using (var b = new LinearGradientBrush(new RectangleF(x, y, w, h + 1), top, bottom, 90f)) g.FillPath(b, path);
                using (var p = new Pen(Color.FromArgb(25, 27, 32), 1.2f)) g.DrawPath(p, path);
            }
            Stencil(g, label, x + w / 2, y + h / 2, Math.Min(6f * sc, h * 0.6f), Color.FromArgb(245, 247, 250));
        }

        // the trailer stacked with the frame's GPU work; t (0..1) is the strain: the PhysX crate on top grows with it
        static void GpuCargo(Graphics g, float x, float gy, float sc, double roll, double t)
        {
            Cargo(g, 0, x, gy, sc, 1, roll, 0f, 0);
            float y0 = gy - 15 * sc;
            Crate(g, x + 5 * sc, y0 - 12 * sc, 72 * sc, 12 * sc, sc, Color.FromArgb(86, 118, 170), Color.FromArgb(58, 82, 126), "RENDERING");
            Crate(g, x + 9 * sc, y0 - 23 * sc, 38 * sc, 11 * sc, sc, Color.FromArgb(136, 98, 200), Color.FromArgb(96, 66, 150), "SHADING");
            Crate(g, x + 49 * sc, y0 - 23 * sc, 26 * sc, 11 * sc, sc, Color.FromArgb(70, 150, 160), Color.FromArgb(44, 106, 116), "POST");
            float ph = (float)(10 + 8 * t) * sc;
            Crate(g, x + 16 * sc, y0 - 23 * sc - ph, 50 * sc, ph, sc, Color.FromArgb(150, 220, 70), LimeDark, "PHYSX");
        }

        // the graphics card as the hauler: the card upright as its body, stick legs running, both arms back on the rope; hot (0..1) reddens its edge
        static void GpuHauler(Graphics g, float x, float gy, float sc, double phase, double stride, double lean, double roll, double hot, out PointF hand)
        {
            float f = 0.85f, cw = 15 * f * sc, ch = 36 * f * sc;
            var hip = new PointF(x, HipY(gy, sc, phase, stride));
            using (var legs = new Pen(Color.FromArgb(200, 206, 216), 2.5f * sc) { StartCap = LineCap.Round, EndCap = LineCap.Round, LineJoin = LineJoin.Round })
            {
                double amp = 0.45 + 0.30 * stride;
                for (int k = 0; k < 2; k++)
                {
                    double fi = phase + k * Math.PI, th = Math.Sin(fi) * amp, flex = 0.12 + 0.95 * Math.Max(0, Math.Cos(fi)) * (0.5 + 0.5 * stride);
                    var knee = Dir(hip, th, 13 * sc); var foot = Dir(knee, th - flex, 13 * sc); if (foot.Y > gy) foot.Y = gy;
                    g.DrawLines(legs, new[] { hip, knee, foot }); g.DrawLine(legs, foot, new PointF(foot.X + 3.5f * sc, foot.Y));
                }
            }
            var st = g.Save();
            g.TranslateTransform(hip.X, hip.Y); g.RotateTransform((float)(-lean * 180 / Math.PI)); g.TranslateTransform(-cw / 2, 0);
            Gpu(g, 0, 0, f, sc, roll);
            if (hot > 0.05)
                using (var p = new Pen(Color.FromArgb((int)(220 * Math.Min(1, hot)), 240, 90, 50), 1.8f)) using (var path = RoundRect(0, -ch, cw, ch, Math.Max(1f, 2 * f * sc))) g.DrawPath(p, path);
            g.Restore(st);
            var shoulder = Dir(hip, Math.PI - lean, ch * 0.8f);
            using (var arm = new Pen(Color.FromArgb(200, 206, 216), 2.3f * sc) { StartCap = LineCap.Round, EndCap = LineCap.Round, LineJoin = LineJoin.Round })
            {
                double tremble = Math.Sin(phase * 2) * 0.05;
                var elbow = Dir(shoulder, -0.75 + tremble, 9 * sc); hand = Dir(elbow, -0.95 + tremble, 9 * sc);
                g.DrawLines(arm, new[] { shoulder, elbow, hand });
            }
        }

        // the CPU threads on a bench, off duty (they nod off while the card does the work)
        void Bench(Graphics g, float x, float gy, float sc, int n)
        {
            using (var b = new SolidBrush(Color.FromArgb(96, 104, 118))) g.FillRectangle(b, x - 4 * sc, gy - 12 * sc, (n * 11 + 6) * sc, 2.5f * sc);
            using (var p = new Pen(Color.FromArgb(96, 104, 118), 1.6f * sc)) { g.DrawLine(p, x - 2 * sc, gy - 10 * sc, x - 2 * sc, gy); g.DrawLine(p, x + (n * 11 + 0) * sc, gy - 10 * sc, x + (n * 11 + 0) * sc, gy); }
            Color c = Color.FromArgb(150, 170, 205);
            using (var pen = new Pen(c, 2f * sc) { StartCap = LineCap.Round, EndCap = LineCap.Round }) using (var br = new SolidBrush(c))
                for (int i = 0; i < n; i++)
                {
                    float px = x + (i * 11 + 3) * sc, seat = gy - 12 * sc;
                    double nod = Math.Sin(idleT * 1.3 + i * 1.7) * 0.5 + 0.5;
                    var neck = new PointF(px, seat - 11 * sc);
                    g.DrawLine(pen, new PointF(px, seat), neck);
                    g.DrawLines(pen, new[] { new PointF(px, seat), new PointF(px + 5 * sc, seat), new PointF(px + 5 * sc, gy) });
                    g.FillEllipse(br, neck.X - 3.6f * sc + (float)(nod * 1.5 * sc), neck.Y - 7 * sc + (float)(nod * 1.5 * sc), 7.2f * sc, 7.2f * sc);
                }
            double zt = idleT % 3.0;
            using (var zb = new SolidBrush(Color.FromArgb((int)(170 * (1 - zt / 3.0)), Theme.Text))) using (var zf = new Font("Segoe UI", Math.Max(6f, 8 * sc), FontStyle.Bold, GraphicsUnit.Pixel))
                g.DrawString("z", zf, zb, x + (n * 11 - 4) * sc + (float)(zt * 3 * sc), gy - (30 + (float)zt * 6) * sc);
            Stencil(g, "CPU: idle", x + (n * 11) * sc / 2, gy - 40 * sc, Math.Max(6f, 6.5f * sc), Color.FromArgb(150, Theme.Text));
        }

        // frame time against the 60 FPS budget, all of it on the card
        void GpuFrameBar(Graphics g, float w, float y)
        {
            double frameMs = 1000.0 / Math.Exp(sLogFps), full = Math.Max(frameMs, 33.3);
            float x0 = 10, bw = w - 20, fw = (float)(bw * frameMs / full);
            using (var b = new SolidBrush(Color.FromArgb(44, 48, 58))) g.FillRectangle(b, x0, y, bw, 4);
            using (var b = new SolidBrush(Mix(Lime, Theme.Off, Math.Max(0, Math.Min(1, (frameMs - 16.7) / 16.7))))) g.FillRectangle(b, x0, y, fw, 4);
            float tx = (float)(x0 + bw * 16.7 / full);
            using (var p = new Pen(Color.FromArgb(150, 220, 120, 110), 1f)) g.DrawLine(p, tx, y - 2, tx, y + 6);
        }

        // the long caption, or a short one when the panel is too narrow for it (the "how" must never be cut off)
        string GpuCaption(double t, bool shortForm)
        {
            string how = t < 0.12 ? "with room to spare" : t < 0.5 ? "steady" : t < 0.8 ? "near its limit" : "at its limit";
            return (shortForm ? "The graphics card hauls it all: " : "The graphics card hauls rendering, shading and PhysX: ") + how + ".";
        }

        void PaintGpu(Graphics g, float w, float h, Geom gm)
        {
            float gy = gm.gy, sc = gm.sc; bool tight = gm.tight;
            double t = sT, s = 1.25 - 1.1 * t;
            Color col = Tint(t);
            double stride = Math.Min(1.2, 0.35 + 0.65 * s), lean = 0.12 + 0.50 * t;
            string cmt = GpuCaption(t, false);
            if (gm.tiny || g.MeasureString(cmt, head).Width > w - 20) cmt = GpuCaption(t, true);
            if (gm.tiny) TinyCaption(g, cmt, col, gm);
            else using (var cb = new SolidBrush(col)) using (var cf = new StringFormat { FormatFlags = StringFormatFlags.NoWrap, Trimming = StringTrimming.EllipsisCharacter })
                g.DrawString(cmt, head, cb, new RectangleF(10, tight ? 4 : 21, w - 20, 18), cf);
            if (!gm.tiny)
            {
                double slot = clock.Elapsed.TotalSeconds / 7.0; int i = (int)slot % GpuJokes.Length; double f = slot - Math.Floor(slot);
                double fade = Math.Min(Smooth(f / 0.08), 1 - Smooth((f - 0.92) / 0.08));
                string text = GpuJokes[i]; var sz = g.MeasureString(text, cap);
                if (sz.Width <= w - (tight ? 10 + g.MeasureString(cmt, head).Width + 24 : 300))
                    using (var jb = new SolidBrush(Color.FromArgb((int)(190 * fade), Theme.Text))) g.DrawString(text, cap, jb, w - sz.Width - 10, 6);
            }
            Ground(g, w, h, gy, sc, scroll);
            if (!tight) GpuFrameBar(g, w, 39);
            float lx = (float)leadX; if (lx < 0) lx = gm.xRight;
            if (s > 0.9)
            {
                int a = (int)Math.Min(120, (s - 0.9) * 300);
                using (var sp = new Pen(Color.FromArgb(a, Theme.On), 2f) { StartCap = LineCap.Round, EndCap = LineCap.Round })
                    for (int i = 0; i < 3; i++) { float len = 14 + 20 * (float)(s - 0.9) * 3, sy = gy - 14 * sc - i * 13 * sc, sx = lx - 16 * sc - (float)((scroll * 2 + i * 9) % 14); g.DrawLine(sp, sx - len, sy, sx, sy); }
            }
            float cargoRight = lx - 23 * sc, cargoLeft = cargoRight - TrailerW * sc;
            if (cargoLeft > gm.x0 + 70 * sc) Bench(g, gm.x0 + 12, gy, sc, Math.Max(2, Math.Min(4, (int)((cargoLeft - gm.x0 - 30 * sc) / (11 * sc)))));
            GpuCargo(g, cargoLeft, gy, sc, roll, t);
            using (var sh = new SolidBrush(Color.FromArgb(70, 0, 0, 0))) g.FillEllipse(sh, lx - 15 * sc, gy - 2.5f, 30 * sc, 6);
            PointF hand; GpuHauler(g, lx, gy, sc, phase, stride, lean, roll, (t - 0.45) / 0.4, out hand);
            using (var rp = new Pen(Color.FromArgb(185, 185, 190), 1.8f)) g.DrawLine(rp, new PointF(cargoRight, gy - 9 * sc), hand);
            if (t > 0.45)                                                         // heat shimmer off the card near its limit
            {
                var top = new PointF(lx, HipY(gy, sc, phase, stride) - 30 * sc);
                using (var hp = new Pen(Color.FromArgb((int)(200 * Math.Min(1, (t - 0.45) * 3)), 240, 140, 80), 1.4f))
                    for (int i = 0; i < 3; i++)
                    {
                        double age = (idleT * 0.8 + i / 3.0) % 1.0; float yy = top.Y - (float)(age * 18 * sc), xx = top.X + (i - 1) * 5 * sc;
                        g.DrawBezier(hp, xx, yy, xx + 3 * sc, yy - 3 * sc, xx - 3 * sc, yy - 6 * sc, xx, yy - 9 * sc);
                    }
            }
        }
    }

    class StepChart : Panel
    {
        public float[] Ms = new float[0]; public int[] Flags = new int[0];
        // The scale stays 0-20 ms. It only opens up to 0-50 (or more, if needed) once enough of the visible steps exceed 20 ms, and stays open for a while.
        bool tall; long tallUntil;
        public StepChart() { DoubleBuffered = true; ResizeRedraw = true; BackColor = Theme.Bg; }
        protected override void OnPaint(PaintEventArgs e)
        {
            var g = e.Graphics; g.TextRenderingHint = System.Drawing.Text.TextRenderingHint.ClearTypeGridFit;
            int w = ClientSize.Width, h = ClientSize.Height; int padL = 36, padB = 4, padT = 8;
            int gw = w - padL - 8, gh = h - padB - padT;
            float top = 0; int over = 0; foreach (var m in Ms) { if (m > top) top = m; if (m > 20f) over++; }
            long now = Environment.TickCount;
            if (over >= Math.Max(3, Ms.Length / 50)) { tall = true; tallUntil = now + 10000; }      // 2 % of the steps (at least 3) are above 20 ms: zoom out for 10 s
            else if (tall && (Ms.Length == 0 || now - tallUntil > 0)) tall = false;
            float max = 20f;
            if (tall) max = Math.Max(50f, (float)Math.Ceiling(top * 1.08f / 10f) * 10f);
            using (var grid = new Pen(Theme.Grid)) using (var txt = new SolidBrush(Theme.Text)) using (var f = new Font("Segoe UI", 7.5f))
            {
                float[] lines = { max, max / 2 };
                foreach (var l in lines) { int y = padT + (int)(gh - gh * l / max); g.DrawLine(grid, padL, y, padL + gw, y); g.DrawString(l.ToString("0.#"), f, txt, 4, y - 7); }
                if (16.7f < max) { int y = padT + (int)(gh - gh * 16.7f / max); using (var p = new Pen(Color.FromArgb(120, 90, 90), 1) { DashStyle = DashStyle.Dash }) g.DrawLine(p, padL, y, padL + gw, y); g.DrawString("16.7", f, txt, padL + 2, y - 12); }
            }
            int n = Ms.Length; if (n == 0) return;
            float bw = (float)gw / Math.Max(n, 1);
            using (var par = new SolidBrush(Theme.On)) using (var off = new SolidBrush(Theme.Off)) using (var small = new SolidBrush(Theme.Grey)) using (var unified = new SolidBrush(Theme.Unified))
                for (int i = 0; i < n; i++)
                {
                    float bh = gh * Ms[i] / max; if (bh < 1) bh = 1; if (bh > gh) bh = gh;
                    var b = Flags[i] == OwnFx.StepUnified ? unified : Flags[i] == 1 ? par : (Flags[i] == 3 ? off : small);
                    g.FillRectangle(b, padL + i * bw, padT + gh - bh, Math.Max(bw - 0.3f, 1f), bh);
                }
        }
    }

    // Scrolling the settings must never change the thread budget accidentally.
    sealed class ThreadTrackBar : TrackBar
    {
        protected override void OnMouseWheel(MouseEventArgs e)
        {
            var handled = e as HandledMouseEventArgs;
            if (handled != null) handled.Handled = true;
        }
    }

    // ------------------------------------------------------------------------------------------------ main window
    // Matches par_rate_request. The loader owns playback settings per installation.
    sealed class RatePicker : UserControl
    {
        readonly ComboBox list=new ComboBox { DropDownStyle=ComboBoxStyle.DropDownList };
        readonly NumericUpDown custom=new NumericUpDown { Minimum=30, Maximum=1000, Value=120 };
        static readonly int[] Values={0,60,90,120,144,165,240,2,1,-1,8192};
        public event EventHandler Changed;
        public static string Describe(int n)
        {
            return n==8192?"Follow mode settings":n==0?"Game default":n==1?"Unlimited":n==2?"Monitor refresh rate":n==-1?"Custom":n+" FPS";
        }
        public RatePicker(bool benchmark)
        {
            Controls.AddRange(new Control[]{list,custom});
            foreach(int n in Values) if(benchmark || n!=8192) list.Items.Add(Describe(n));
            list.SelectedIndex=8;
            list.SelectedIndexChanged+=delegate { Arrange(); NotifyChange(); };
            custom.ValueChanged+=delegate { NotifyChange(); };
            Resize+=delegate { Arrange(); };
            Arrange();
        }
        void NotifyChange() { if(Changed!=null)Changed(this,EventArgs.Empty); }
        void Arrange()
        {
            bool show=list.SelectedIndex==9;
            list.SetBounds(0,0,Math.Max(1,Width-(show?76:0)),Height);
            custom.Visible=show;
            if(show)custom.SetBounds(Width-72,0,72,Height);
        }
        public int Value {
            get { return list.SelectedIndex==9?(int)custom.Value:Values[list.SelectedIndex]; }
            set { int i=Array.IndexOf(Values,value); if(i<0){custom.Value=Math.Max(30,Math.Min(1000,value));i=9;} list.SelectedIndex=i; }
        }
        public void SetHelp(ReadableToolTip tips, string explanation)
        {
            tips.SetToolTip(this, explanation);
            tips.SetToolTip(list, explanation);
            tips.SetToolTip(custom, "Set a custom limit from 30 to 1000 frames per second. " + explanation);
        }
        public int BenchmarkWord {get {return Value==8192?8192:4096|Value;}}
        public static string Status(Block b)
        {
            if(b==null)return "Connect a game to change its frame rate.";
            if(b.I(Off.RateSchema)!=1)return "Update the game's loader for frame rate controls.";
            if((b.I(Off.FpsState)&3)==0)return "Waiting for a supported display hook.";
            int n=b.I(Off.RateApplied), engine=b.I(Off.RateEngine), game=b.I(Off.Game);
            string info=n==0?"Game default":n==1?"No loader cap":n==2?"Monitor rate unknown":n+" FPS cap";
            if(n!=0) {
                if(engine==1)info+=game==GameId.Alice?" / game limit lifted to 144 FPS":" / smoothing off";
                else if(game==GameId.Cryostasis)info+=" / Cryostasis pacing";
                else if(game!=GameId.Alice)info+=" / game limits may still apply";
            }
            if(game==GameId.Alice && !(n!=0 && engine==1))info+=AliceLimit(b.Dir(),n==0 && b.I(Off.RatePolicy)!=0);
            return info;
        }
        // Alice limits itself to about 30 FPS. UnhobbleX+ lifts that unless Game default is chosen here (liftable); with MadnessPatch the patch's own limit counts
        // in every mode (Installer.MadnessPatchFps). Its files are beside the exe, one folder above the loader. Read at most every 5 seconds: the monitor asks on every tick.
        static string aliceDir; static int aliceFps; static DateTime aliceNext;
        internal static string AliceLimit(string loaderDir, bool liftable)
        {
            if(loaderDir!=aliceDir || DateTime.UtcNow>=aliceNext) {
                string game=string.IsNullOrEmpty(loaderDir)?null:Path.GetDirectoryName(loaderDir.TrimEnd('\\','/'));
                aliceFps=game==null?-2:Installer.MadnessPatchFps(game);
                aliceDir=loaderDir; aliceNext=DateTime.UtcNow.AddSeconds(5);
            }
            int fps=aliceFps;
            return fps==-2?" / Alice or MadnessPatch limit applies":fps==-1?(liftable?" / Alice stops near 30 FPS; UnhobbleX+ lifts it to 144":" / Alice's own limit applies")
                :fps==0?" / no limit set in MadnessPatch":" / MadnessPatch allows up to "+fps+" FPS";
        }
    }

    partial class MainForm : Form
    {
        Block blk; readonly bool demo; readonly Random rnd = new Random(7);
        Timer timer = new Timer();
        bool populating; int demoTick;
        FrameLog frames = new FrameLog(); uint lastTotal; bool haveLast;
        // ---- controls
        Label lblStatus, lblAvg, lblThreads, lblHint, lblEffects, lblLast, lblTimes, lblEff, lblCalls, lblFluids, lblHotkey, lblFpsHead, lblStepHead, lblFpsSrc, lblOverlay, lblOverlayPos;
        OverlayPicker pickOverlay;
        CheckBox chkLog, chkTop, chkBeep, chkOwnEffects, chkOverlay, chkOverlayFull, chkAdaptive;
        public bool demoAdaptive=true;   // demo only: the Adaptive 60 FPS request
        TrackBar trkThreads;
        NumericUpDown numMin, numTarget, numSplit, numMaxK;
        Button btnDefaults, btnAdv, btnScheduling;
        Label lblSaveStatus;
        readonly Timer saveTimer = new Timer { Interval = 750 };
        bool settingsReady, savePending;
        int waitingOverlay = 1, waitingX, waitingY;
        sealed class SetupProfile {
            public int Threads=Installer.DefaultThreads(), Min=150, Target=80, Split=600, MaxK=64, Overlay=1, X, Y, Window=1;
            public bool Log, Sounds=true, Keys=true, Top, OwnEffects;   // OwnEffects: the experimental own-effects core, off unless the user turns it on
            public Dictionary<string,int> GameThreads;                // thread count per game (GameId), so one game's setting never lands on another; null in a profile from before this existed
            public int BudgetMode, BudgetFixed=70, BudgetFps=60;      // Physics budget: 0 adaptive / 1 fixed, fixed cloth effort %, adaptive target FPS
        }
        internal static string SettingsPathOverride = null;
        static string ProfilePath { get { return SettingsPathOverride ?? DataFolder.In("panel-settings.json"); } }
        // Threads per game (GameId -> count), and the count shown while no game is connected.
        readonly Dictionary<string,int> gameThreads=new Dictionary<string,int>();int waitingThreads=Installer.DefaultThreads();
        int ThreadsForGame(int game){int saved;return gameThreads.TryGetValue(game.ToString(),out saved)?saved:CpuTopology.DefaultThreadsFor(game);}
        SetupProfile CaptureSetup() { return new SetupProfile { Threads=waitingThreads,GameThreads=new Dictionary<string,int>(gameThreads), Min=(int)numMin.Value, Target=(int)numTarget.Value, Split=(int)numSplit.Value, MaxK=(int)numMaxK.Value, Log=chkLog.Checked, Sounds=chkBeep.Checked, Keys=chkFKeys.Checked, Top=chkTop.Checked, OwnEffects=chkOwnEffects.Checked, Overlay=waitingOverlay, X=waitingX,Y=waitingY, Window=cmbWindow.SelectedIndex, BudgetMode=budgetMode, BudgetFixed=(int)numBudgetFixed.Value, BudgetFps=(int)numBudgetFps.Value }; }
        void RestoreSetup(SetupProfile p) {
            // A profile from before per-game counts holds one global value that whichever game connected last had left there: drop it.
            gameThreads.Clear();if(p.GameThreads!=null)foreach(var pair in p.GameThreads)gameThreads[pair.Key]=Math.Max(2,Math.Min(32,pair.Value));
            waitingThreads=p.GameThreads==null?Installer.DefaultThreads():Math.Max(2,Math.Min(32,p.Threads));
            trkThreads.Value=Math.Max(2,Math.Min(trkThreads.Maximum,blk!=null?ThreadsForGame(blk.I(Off.Game)):waitingThreads));
            if(blk!=null)Write(Off.Threads,trkThreads.Value);
            numMin.Value=Clamp(p.Min,numMin); numTarget.Value=Clamp(p.Target,numTarget); numSplit.Value=Clamp(p.Split,numSplit); numMaxK.Value=Clamp(p.MaxK,numMaxK);
            chkLog.Checked=p.Log; chkBeep.Checked=p.Sounds; chkFKeys.Checked=p.Keys; chkTop.Checked=p.Top; chkOwnEffects.Checked=p.OwnEffects;
            cmbWindow.SelectedIndex=Math.Max(0,Math.Min(cmbWindow.Items.Count-1,p.Window));
            waitingOverlay=Math.Max(0,Math.Min(2,p.Overlay)); waitingX=OvlPos.Clamp(p.X); waitingY=OvlPos.Clamp(p.Y);
            budgetMode=p.BudgetMode==1?1:0; numBudgetFixed.Value=Clamp(p.BudgetFixed,numBudgetFixed); numBudgetFps.Value=Clamp(p.BudgetFps,numBudgetFps);
            if(blk!=null && blk.I(Off.BudgetSchema)==1) Write(Off.BudgetMode,budgetMode);
            BenchmarksView.FixedBudget=(int)numBudgetFixed.Value; UpdateBudgetUi();
        }
        void LoadSetup() { try { if(File.Exists(ProfilePath)) RestoreSetup(new System.Web.Script.Serialization.JavaScriptSerializer().Deserialize<SetupProfile>(File.ReadAllText(ProfilePath))); } catch { } PublishOwnEffects(); }
        // Tells the set-up games what the checkbox says (a file next to each loader, OwnEffectsSwitch). Previews and tests with their own settings file never touch game folders.
        void PublishOwnEffects() {
            if(demo || SettingsPathOverride!=null)return;
            OwnEffectsSwitch.Set(chkOwnEffects.Checked);
            System.Threading.ThreadPool.QueueUserWorkItem(delegate {try {OwnEffectsSwitch.SyncGames(GameDiscovery.Read(false).Games);} catch(Exception) {}});
        }
        void SaveSetup() {
            string path=ProfilePath, temp=path+"."+Guid.NewGuid().ToString("N")+".tmp";
            Directory.CreateDirectory(Path.GetDirectoryName(path));
            try {
                File.WriteAllText(temp,new System.Web.Script.Serialization.JavaScriptSerializer().Serialize(CaptureSetup()));
                if(File.Exists(path))File.Replace(temp,path,null);else File.Move(temp,path);
            } finally { if(File.Exists(temp))File.Delete(temp); }
        }
        void RequestSave() {
            if(!settingsReady || demo || populating || IsDisposed || Disposing)return;
            savePending=true; saveTimer.Stop(); saveTimer.Start();
        }
        void ConfigureAutosave() {
            saveTimer.Tick+=delegate { FlushSettings(); };
            foreach(var n in new[]{numMin,numTarget,numSplit,numMaxK}) n.ValueChanged+=delegate { RequestSave(); };
            foreach(var c in new[]{chkLog,chkTop,chkBeep,chkFKeys,chkOwnEffects,chkOverlay,chkOverlayFull}) c.CheckedChanged+=delegate { RequestSave(); };
            chkOwnEffects.CheckedChanged+=delegate { if(settingsReady && !populating) PublishOwnEffects(); };
            trkThreads.ValueChanged+=delegate { RequestSave(); };
            cmbWindow.SelectedIndexChanged+=delegate { RequestSave(); };
            settingsReady=true;
        }
        void FlushSettings() {
            if(!settingsReady)return;
            saveTimer.Stop();
            if(!savePending || demo || !settingsReady)return;
            string error="", detail="";
            try { SaveSetup(); } catch(Exception ex) { error="Panel settings couldn't be saved."; detail=ex.Message; }
            try { SaveGameDefaults(); } catch(Exception ex) { error+=(error.Length>0?"\n":"")+"Game startup settings couldn't be saved."; detail+=(detail.Length>0?"\n":"")+ex.Message; }
            savePending=error.Length>0;
            if(lblSaveStatus.Text!=error) { lblSaveStatus.Text=error; if(IsHandleCreated && !Disposing && !IsDisposed)LayoutUi(); }
            tips.SetToolTip(lblSaveStatus,detail);
        }
        void ApplyCurrentSetup() {
            if(blk==null)return;
            // Apply once on connection, then let individual control changes write
            // immediately. Do not repeatedly undo changes from in-game hotkeys.
            int threads = ThreadsForGame(blk.I(Off.Game));      // this game's own count, not whatever the last game left on the slider
            bool wasPopulating = populating; populating = true;
            trkThreads.Maximum = ThreadLimit;
            trkThreads.Value = Math.Max(2, Math.Min(trkThreads.Maximum, threads));
            populating = wasPopulating;
            Write(Off.Threads,trkThreads.Value);
            Write(Off.MinUs,(int)numMin.Value); Write(Off.TargetUs,(int)numTarget.Value); Write(Off.SplitMin,(int)numSplit.Value); Write(Off.MaxK,(int)numMaxK.Value); Write(Off.LogStats,chkLog.Checked?1:0);
            if((blk.I(Off.OverlayStatus)&OvlStatus.Supported)!=0)Write(Off.OverlayMode,waitingOverlay);
            if(blk.I(Off.OverlayPos)!=0)Write(Off.OverlayPos,unchecked((int)OvlPos.Pack(waitingX,waitingY)));
            if(blk.I(Off.BudgetSchema)==1) { Write(Off.BudgetMode,budgetMode); Write(Off.BudgetFixed,(int)numBudgetFixed.Value); Write(Off.BudgetFps,(int)numBudgetFps.Value); }
        }
        ComboBox cmbWindow;
        GroupBox grpAdv;
        CoresChart coresChart = new CoresChart(); CpuSampler cpu = new CpuSampler();
        FpsPanel fpsPanel = new FpsPanel(); FpsChart fpsChart = new FpsChart(); StepChart stepChart = new StepChart(); HobblePanel hobble = new HobblePanel();
        CheckBox chkFKeys; bool fKeysOk; readonly bool demoOff; readonly Queue<long[]> rate = new Queue<long[]>();
        const int HOTKEY_ID = 0x5058, HOTKEY_F5 = 0x5059, HOTKEY_F6 = 0x505A, HOTKEY_F7 = 0x505B, HOTKEY_F8 = 0x505C;
        bool f7Ok, f8Ok;
        bool hotkeyOk;
        bool interactiveResize;
        readonly ResizeLayoutScheduler resizeLayout;
        const int LX = 14, LW = 420, RX = 462;
        Panel leftPane, leftContent, rightPane;
        ControlBoundsBatch layoutBounds;
        readonly TabControl pages = new TabControl { Dock = DockStyle.Fill, Padding = new Point(12, 7) };
        readonly TabPage monitorPage = new TabPage("Live monitor"), gamesPage = new TabPage("Games / install"), scenesPage = new TabPage("Test scenes"), benchmarksPage = new TabPage("Benchmarks");
        GamesView gamesView;
        ScenesView scenesView;
        BenchmarksView benchmarksView;
        readonly System.ComponentModel.BackgroundWorker startupDiscovery=new System.ComponentModel.BackgroundWorker();
        int pageNavigationVersion;
        Label compactInfo, lblGpuNote;
        Button btnExpand;
        bool compact, stacked, portrait, shortText, advancedOpen, schedulingOpen, layingOut;
        bool DenseControls { get { return portrait; } }
        int OverlayPreviewWidth(int cw) { return Math.Min(112,Math.Max(100,cw*2/5)); }
        readonly List<Label> advLabels = new List<Label>(); readonly List<NumericUpDown> advNums = new List<NumericUpDown>();
        float uiScale = 1f;
        readonly ModeSwitch modeSwitch = new ModeSwitch();
        ModeView modeView = ModeView.From(false, false, 0, 0, 0, 0, null);     // the mode switch as last computed (UpdateMode)
        public const int DemoNoGame = -1, DemoNoHook = -2;
        public bool demoGpu;                 // demo only (--mode gpu): the pretend NVIDIA setting names a graphics card, so the switch offers NVIDIA GPU PhysX
        public PhysMode demoPhys = PhysMode.Exact; public int demoGame = GameId.Metro, demoEffects = EffectsStatus.Absent;      // demo only: the "game", its mode, and what the SDK bridge reports for it
        OverlayView ovlView = OverlayView.From(false, 0, 0, 0, 0);    // the overlay switch as last computed (UpdateOverlayUi)
        public int demoOverlayMode, demoOverlayStatus = -1;           // demo only: the switch, and what the "loader" reports (-1: active while on, waiting while off)
        public int demoOverlayPosX, demoOverlayPosY; public long demoOverlayPosWord = -1;   // demo only: where the overlay sits (permille), and the raw word the "loader" reports (-1: the position above)
        OvlPosView ovlPosView = OvlPosView.From(false, false, 0);     // the position picker as last computed (UpdateOverlayUi)
        readonly ReadableToolTip tips = new ReadableToolTip { InitialDelay = 450, ReshowDelay = 100, AutoPopDelay = 15000, ShowAlways = true };

        [DllImport("user32.dll")] static extern bool RegisterHotKey(IntPtr h, int id, uint mod, uint vk);
        [DllImport("user32.dll")] static extern bool UnregisterHotKey(IntPtr h, int id);
        [DllImport("user32.dll")] static extern IntPtr GetForegroundWindow();
        [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);

        public MainForm(bool demoMode, bool demoOffState)
        {
            demo = demoMode; demoOff = demoOffState; KeyPreview = true;
            if (demoOffState) demoPhys = PhysMode.Off;
            Text = "UnhobbleX"; Font = new Font("Segoe UI", 9f); AutoScaleMode = AutoScaleMode.None;
            using (var iconStream = typeof(MainForm).Assembly.GetManifestResourceStream("UnhobbleX.Icon"))
            {
                if (iconStream != null)
                    using (var appIcon = new Icon(iconStream)) Icon = (Icon)appIcon.Clone();
            }
            Disposed += delegate { if (Icon != null) Icon.Dispose(); };
            BackColor = Color.FromArgb(244, 246, 249); ForeColor = Color.FromArgb(35, 44, 58);
            DoubleBuffered = true;
            StartPosition = FormStartPosition.CenterScreen; FormBorderStyle = FormBorderStyle.Sizable; MaximizeBox = true;
            ClientSize = new Size(980, 680);
            monitorPage.BackColor = gamesPage.BackColor = scenesPage.BackColor = BackColor;
            pages.TabPages.AddRange(new[] { monitorPage, gamesPage, scenesPage, benchmarksPage, miniGamePage });
            Controls.Add(pages);
            pages.SelectedIndexChanged += delegate {
                if (Disposing || IsDisposed) return;
                pageNavigationVersion++;
                if(pages.SelectedTab==miniGamePage){EnsureMiniGame();miniGameView.RefreshState();}
                if (pages.SelectedTab == gamesPage) { if (gamesView == null) EnsureGames(); else gamesView.RefreshGames(); }
                if (pages.SelectedTab == scenesPage) { if (scenesView == null) EnsureScenes(); else scenesView.RefreshGames(); }
                if(pages.SelectedTab==benchmarksPage){if(benchmarksView==null)EnsureBenchmarks();else benchmarksView.RefreshData();}
                LayoutUi();
            };
            resizeLayout = new ResizeLayoutScheduler(this, LayoutUi);
            monitorPage.Resize += delegate { RequestResizeLayout(); };
            BuildUi();
            startupDiscovery.DoWork+=delegate(object sender,System.ComponentModel.DoWorkEventArgs e){e.Result=GameDiscovery.Read(false).Games.Exists(game=>game.Dir!=null && game.State!=LoaderState.Original);};
            startupDiscovery.RunWorkerCompleted+=delegate(object sender,System.ComponentModel.RunWorkerCompletedEventArgs e){
                if(Disposing || IsDisposed || pageNavigationVersion!=startupNavigationVersion || pages.SelectedTab!=monitorPage)return;
                if(e.Error!=null || !(bool)e.Result)ShowGames();
            };
            ConfigureTooltips();
            // Minimize/restore may not resize the tab's client area, but must
            // still switch the telemetry polling rate for background operation.
            Resize += delegate { UpdateRefreshRate(); };
            ResizeBegin += delegate {
                interactiveResize = true;
                if (hobble != null) hobble.Paused = true;
                resizeLayout.SetInteractive(true);
                if (gamesView != null) gamesView.SetInteractiveResize(true);
                if (scenesView != null) scenesView.SetInteractiveResize(true);
                if (benchmarksView != null) benchmarksView.SetInteractiveResize(true);
            };
            ResizeEnd += delegate {
                interactiveResize = false;
                if (hobble != null) hobble.Paused = false;
                resizeLayout.SetInteractive(false);
                if (gamesView != null) gamesView.SetInteractiveResize(false);
                if (scenesView != null) scenesView.SetInteractiveResize(false);
                if (benchmarksView != null) benchmarksView.SetInteractiveResize(false);
            };
            timer.Interval = 250; timer.Tick += delegate { Tick(); }; timer.Start();
        }

        protected override void OnLoad(EventArgs e)
        {
            base.OnLoad(e);
            using (var g = CreateGraphics()) uiScale = g.DpiX / 96f;
            if (uiScale != 1f) Scale(new SizeF(uiScale, uiScale));
            var chrome = new Size(Width - ClientSize.Width, Height - ClientSize.Height);
            MinimumSize = new Size(Px(300) + chrome.Width + pages.Width - monitorPage.ClientSize.Width,
                                   Px(230) + chrome.Height + pages.Height - monitorPage.ClientSize.Height);
            LayoutUi(); UpdateMode(); UpdateThreadLabel();
        }

        int Px(int value) { return (int)Math.Round(value * uiScale); }
        void Place(Control c, int x, int y, int w, int h)
        {
            var bounds = new Rectangle(Px(x), Px(y), Px(w), Px(h));
            if (layoutBounds != null) layoutBounds.Set(c, bounds);
            else if (c.Bounds != bounds) c.Bounds = bounds;
        }

        T Add<T>(T c, int x, int y, int w, int h) where T : Control { c.SetBounds(x, y, w, h); monitorPage.Controls.Add(c); return c; }

        void BuildUi()
        {
            // ---------------- left column
            lblStatus = Add(new Label { Font = new Font("Segoe UI", 10.5f, FontStyle.Bold), AutoEllipsis = true }, LX, 10, LW, 24);
            lblStatus.TextChanged += delegate { tips.SetToolTip(lblStatus, lblStatus.Text); };
            Add(modeSwitch, LX, 40, LW, 56);
            modeSwitch.ModeChosen += delegate (object sender, ModeEventArgs a) { SelectMode(a.Mode, false); };
            lblHotkey = Add(new Label { ForeColor = Color.DimGray }, LX, 106, LW, 44);
            chkOverlay = Add(new CheckBox { Text = "Show overlay in the game (F8)", AutoSize = true }, LX, 156, LW, 22);
            chkOverlay.CheckedChanged += delegate { if (!populating) SetOverlay(chkOverlay.Checked); };
            chkOverlayFull = Add(new CheckBox { Text = "Full: mode info, threads, CPU and physics charts (F7)", AutoSize = true, Enabled = false }, LX + 20, 180, LW - 20, 22);
            chkOverlayFull.CheckedChanged += delegate { if (!populating) SetOverlay(chkOverlay.Checked); };
            lblOverlay = Add(new Label { ForeColor = Color.DimGray }, LX + 20, 180, LW - 20, 34);
            lblOverlayPos = Add(new Label { ForeColor = Color.DimGray }, LX + 20, 214, LW - 20, 18);
            pickOverlay = Add(new OverlayPicker(), LX + 20, 234, 200, 112);
            pickOverlay.PositionChosen += delegate (object sender, PositionEventArgs a) { SetOverlayPosition(a.X, a.Y); };
            chkAdaptive = Add(new CheckBox { Text = "Mode 3/4: Adaptive 60 FPS", AutoSize = true, Visible = false }, LX, 216, LW, 22);
            tips.SetToolTip(chkAdaptive, "Adjust goo simulation detail toward 60 FPS. UnhobbleX+ uses the original particle budgets. In UnhobbleX Max, adaptive detail can also reduce the extra goo population. On by default in UnhobbleX+.");
            chkAdaptive.CheckedChanged += delegate {
                if (populating) return;
                if (blk != null && blk.I(Off.Game) == GameId.Borderlands2 && blk.I(Off.AdaptiveSchema) == 1)
                    Write(Off.AdaptiveMode, chkAdaptive.Checked ? 1 : 0);
                else if (demo) demoAdaptive = chkAdaptive.Checked;
                UpdateMode();
            };

            lblThreads = Add(new Label { Font = new Font("Segoe UI", 10f, FontStyle.Bold) }, LX, 166, LW, 24);
            trkThreads = Add(new ThreadTrackBar { Minimum = 2, Maximum = ThreadLimit, Value = Math.Min(Installer.DefaultThreads(),ThreadLimit), TickStyle = TickStyle.None, SmallChange = 1, LargeChange = 2 }, LX - 6, 194, LW + 8, 36);
            trkThreads.ValueChanged += delegate { if (!populating) { Write(Off.Threads, trkThreads.Value); if (blk != null) gameThreads[blk.I(Off.Game).ToString()] = trkThreads.Value; else waitingThreads = trkThreads.Value; } UpdateThreadLabel(); };
            lblHint = Add(new Label { ForeColor = Color.DimGray }, LX, 234, LW, 42);

            btnAdv = Add(new Button { Text = "Extra settings ▾" }, LX, 284, 170, 30);
            btnAdv.Click += delegate { advancedOpen = !advancedOpen; LayoutBelow(); };
            btnScheduling = Add(new Button { Text = "Advanced ▾", Visible = false }, LX, 0, 170, 30);
            btnScheduling.Click += delegate { schedulingOpen = !schedulingOpen; LayoutBelow(); };
            CreateBudget();
            grpAdv = Add(new GroupBox { Text = "Scheduling · applies immediately", Visible = false }, LX, 326, LW, 206);
            int y = 22;
            numMin = AdvRow(grpAdv, ref y, "Run a step serially below (µs of work)", 0, 5000, 150, Off.MinUs);
            numTarget = AdvRow(grpAdv, ref y, "Smallest task a packet is split into (µs)", 10, 2000, 80, Off.TargetUs);
            numSplit = AdvRow(grpAdv, ref y, "Always split packets above (particles)", 2, 5000, 600, Off.SplitMin);
            numMaxK = AdvRow(grpAdv, ref y, "Maximum pieces per packet", 1, 256, 64, Off.MaxK);
            chkLog = new CheckBox { Text = "Detailed log into physx_loader.log", AutoSize = true, Location = new Point(10, y + 2) };
            chkLog.CheckedChanged += delegate { if (!populating) Write(Off.LogStats, chkLog.Checked ? 1 : 0); };
            grpAdv.Controls.Add(chkLog); y += 28;
            btnDefaults = new Button { Text = "Defaults", Location = new Point(10, y), Size = new Size(90, 26) };
            btnDefaults.Click += delegate { var p=CaptureSetup(); var defaults=new SetupProfile(); defaults.Overlay=p.Overlay; defaults.X=p.X; defaults.Y=p.Y; defaults.Window=p.Window; RestoreSetup(defaults); shortcutEditor.ResetDefaults(); if(ratePicker.Enabled){ratePicker.Value=1;rateAll.Checked=false;} };
            monitorPage.Controls.Add(btnDefaults);
            lblSaveStatus=Add(new Label { ForeColor=Color.Firebrick, Visible=false },LX,0,LW,24);

            var live = Add(new Label { Text = "PHYSICS / fluid collision", Font = new Font("Segoe UI", 10f, FontStyle.Bold) }, LX, 0, LW, 24); live.Name = "liveHead";
            lblEffects = Add(new Label(), LX, 0, LW, 18);
            lblLast = Add(new Label(), LX, 0, LW, 18); lblTimes = Add(new Label(), LX, 0, LW, 18); lblAvg = Add(new Label(), LX, 0, LW, 34); lblEff = Add(new Label(), LX, 0, LW, 18);
            lblCalls = Add(new Label(), LX, 0, LW, 34); lblFluids = Add(new Label(), LX, 0, LW, 34);
            lblGpuNote = Add(new Label { ForeColor = Color.DimGray, Visible = false, Text = GpuNotice.PopupTitle + ". " + GpuNotice.Monitor }, LX, 0, LW, 50);
            chkTop = Add(new CheckBox { Text = "Keep on top", AutoSize = true }, LX, 0, 130, 20);
            chkTop.CheckedChanged += delegate { TopMost = chkTop.Checked; };
            chkBeep = Add(new CheckBox { Text = "Mode sounds", AutoSize = true, Checked = true }, LX, 0, 240, 20);
            chkBeep.CheckedChanged += delegate { if(!populating) { SyncSoundSetting(); if(!chkBeep.Checked) ModeSounds.Stop(); } };
            chkFKeys = Add(new CheckBox { Text = "Enable global F5 / F6 / F7 / F8 keys", AutoSize = true, Checked = true }, LX, 0, 430, 20);
            chkFKeys.CheckedChanged += delegate { RegisterFKeys(); };
            chkOwnEffects = Add(new CheckBox { Text = "Experimental: unified physics core", AutoSize = true }, LX, 0, 430, 20);
            CreateShortcuts();

            // ---------------- right column (positions: LayoutUi)
            Add(fpsPanel, RX, 10, 400, FpsPanel.DesignHeight);
            Add(hobble, RX, 118, 400, 96);
            lblFpsHead = Add(new Label { Text = "FRAME RATE", Font = new Font("Segoe UI", 10f, FontStyle.Bold) }, RX, 224, 120, 22);
            lblFpsSrc = Add(new Label { ForeColor = Color.DimGray, TextAlign = ContentAlignment.MiddleRight, AutoEllipsis = true }, RX + 118, 226, 160, 20);
            cmbWindow = Add(new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList }, RX + 288, 222, 112, 24);
            cmbWindow.Items.AddRange(new object[] { "last 15 s", "last 30 s", "last 60 s", "last 2 min" }); cmbWindow.SelectedIndex = 1;
            Add(fpsChart, RX, 250, 400, 170);
            Add(coresChart, RX, 250, 150, 170);
            lblStepHead = Add(new Label { Text = "PHYSICS STEP / ms", Font = new Font("Segoe UI", 10f, FontStyle.Bold) }, RX, 430, 400, 22);
            Add(stepChart, RX, 454, 400, 110);

            leftPane = new BufferedContentPanel { AutoScroll = true, BackColor = Color.White };
            leftContent = new BufferedContentPanel { BackColor = Color.White };
            leftPane.Controls.Add(leftContent);
            rightPane = new BufferedContentPanel { BackColor = BackColor };
            var children = new List<Control>(); foreach (Control c in monitorPage.Controls) children.Add(c);
            foreach (Control c in children)
            {
                if (c == fpsPanel || c == chkTop) continue;
                if (c.Left >= RX) { c.Left -= RX; rightPane.Controls.Add(c); }
                else leftContent.Controls.Add(c);
            }
            monitorPage.Controls.Add(leftPane); monitorPage.Controls.Add(rightPane);
            compactInfo = Add(new Label { AutoEllipsis = true, ForeColor = Color.DimGray }, 10, 0, 280, 18);
            btnExpand = Add(new Button { Text = "Expand ↗", FlatStyle = FlatStyle.Flat }, 0, 0, 90, 26);
            btnExpand.FlatAppearance.BorderSize = 0;
            btnExpand.Click += delegate { ClientSize = new Size(Px(980), Px(680)); };
            foreach (Control c in leftContent.Controls)
            {
                var button = c as Button;
                if (button != null) { button.FlatStyle = FlatStyle.Flat; button.FlatAppearance.BorderColor = Color.FromArgb(215, 222, 232); button.BackColor = Color.FromArgb(248, 250, 252); }
                var label = c as Label; if (label != null) label.AutoEllipsis = true;
            }
            if(!demo)LoadSetup();
            UpdateOverlayUi();
            ConfigureAutosave();
            LayoutBelow();
        }

        int WindowSeconds() { switch (cmbWindow.SelectedIndex) { case 0: return 15; case 2: return 60; case 3: return 120; default: return 30; } }

        NumericUpDown AdvRow(GroupBox gb, ref int y, string text, int min, int max, int val, int offset)
        {
            var lab = new Label { Text = text, Location = new Point(10, y + 3), Size = new Size(300, 18), AutoEllipsis = true }; gb.Controls.Add(lab); advLabels.Add(lab);
            var n = new NumericUpDown { Minimum = min, Maximum = max, Value = val, Location = new Point(320, y), Size = new Size(94, 22), Increment = min >= 100 ? 10 : 1 };
            n.ValueChanged += delegate { if (!populating) Write(offset, (int)n.Value); };
            gb.Controls.Add(n); advNums.Add(n); y += 28; return n;
        }

        public void OpenAdvanced() { advancedOpen = true; LayoutBelow(); }   // preview only (--adv)
        // LayoutUi preserves the viewport and clamps it only if the content shrinks.
        // Expanding a section must not send the reader back to the top.
        void LayoutBelow() { LayoutUi(); }

        // Height (logical px) a wrapping label needs for its current text at the given width (0 when empty).
        sealed class LabelMeasurement { public string Text; public Font Font; public int Width, Height; public float Scale; }
        readonly Dictionary<Label, LabelMeasurement> labelMeasurements = new Dictionary<Label, LabelMeasurement>();
        int TextH(Label l, int wLogical)
        {
            if (string.IsNullOrEmpty(l.Text)) return 0;
            LabelMeasurement previous;
            if (labelMeasurements.TryGetValue(l, out previous) && previous.Text == l.Text && previous.Font == l.Font && previous.Width == wLogical && previous.Scale == uiScale) return previous.Height;
            int hpx = TextRenderer.MeasureText(l.Text, l.Font, new Size(Math.Max(10, Px(wLogical)), int.MaxValue), TextFormatFlags.WordBreak | TextFormatFlags.NoPrefix).Height;
            int height = (int)Math.Ceiling(hpx / uiScale) + 6;
            labelMeasurements[l] = new LabelMeasurement { Text=l.Text, Font=l.Font, Width=wLogical, Scale=uiScale, Height=height };
            return height;
        }

        // signature of the physics rows' heights: when it changes (values arrive / disappear, lines wrap differently) the layout re-runs
        int physSig, lastCw = 400;
        int PhysSig()
        {
            int s = (chkAdaptive.Visible ? 24 : 0) + (GpuView ? 7 : 0);
            s = s * 31 + TextH(lblGpuNote, lastCw);
            s = s * 31 + TextH(lblBudgetNote, lastCw - 20);
            foreach (var row in new[] { lblEffects, lblLast, lblTimes, lblAvg, lblEff, lblCalls, lblFluids }) s = s * 31 + TextH(row, lastCw);
            int hintWidth = DenseControls ? lastCw : lastCw - 20;
            int posWidth = DenseControls ? lastCw - OverlayPreviewWidth(lastCw) - 10 : lastCw - 20;
            return ((s * 31 + TextH(lblOverlay, hintWidth)) * 31 + TextH(lblOverlayPos, posWidth)) * 31 + TextH(lblHotkey, lastCw);
        }

        int PutHotkey(int y, int cw) { int hg = TextH(lblHotkey, cw); Place(lblHotkey, LX, y, cw, hg); return y + hg + 10; }
        // NVIDIA GPU PhysX in the game: the CPU hook is off, so the thread, scheduling and physics-step controls have nothing to act on or show
        bool GpuView { get { return modeView != null && modeView.OnGpu; } }
        static bool PlusMode(PhysMode m) { return m == PhysMode.Enhanced || m == PhysMode.ProMax; }      // the modes with UnhobbleX's effects (Gpu sorts above them)
        bool AdaptiveGame() { return !GpuView && (blk != null ? blk.I(Off.Game) == GameId.Borderlands2 : demo && demoGame == GameId.Borderlands2); }
        int PutAdaptive(int y, int cw) { if(AdaptiveGame()) { Place(chkAdaptive, LX, y, cw, 22); y += 28; } return y; }

        // the overlay switch with its hint under the text of the check box (the compact window shows the check box alone, see LayoutUi)
        int PutOverlay(int y, int cw)
        {
            if (portrait)
            {
                int previewW = OverlayPreviewWidth(cw), previewH = previewW * 9 / 16;
                int textW = cw - previewW - 10;
                Place(chkOverlay, LX, y, textW, 22);
                Place(chkOverlayFull, LX, y + 24, textW, 22);
                int posH = TextH(lblOverlayPos, textW);
                Place(lblOverlayPos, LX, y + 48, textW, posH);
                Place(pickOverlay, LX + cw - previewW, y + 2, previewW, previewH);
                y += Math.Max(48 + posH, previewH + 2) + 4;
                int hintH = TextH(lblOverlay, cw); Place(lblOverlay, LX, y, cw, hintH);
                return y + (hintH > 0 ? hintH + 8 : 0);
            }
            Place(chkOverlay, LX, y, cw, 22); y += 24;
            Place(chkOverlayFull, LX + 20, y, cw - 20, 22); y += 24;
            int hg = TextH(lblOverlay, cw - 20); Place(lblOverlay, LX + 20, y, cw - 20, hg); if (hg > 0) y += hg + 8;
            int pg = TextH(lblOverlayPos, cw - 20); Place(lblOverlayPos, LX + 20, y, cw - 20, pg); y += pg + 2;
            int pw = Math.Max(120, Math.Min(224, cw - 20)), ph = pw * 9 / 16;               // a small picture of the game's screen, in its proportions
            Place(pickOverlay, LX + 20, y, pw, ph); y += ph + 12;
            return y;
        }

        int PutThreads(int y, int cw)
        {
            Place(lblThreads, LX, y, cw, 24); y += 26;
            Place(trkThreads, LX - 6, y, cw + 8, 36); y += Math.Max(36, (int)Math.Ceiling(trkThreads.Height / uiScale)) + 4;
            int hg = TextH(lblHint, cw); Place(lblHint, LX, y, cw, hg); return y + hg + 8;
        }

        // advanced rows: label and box side by side, or stacked when the pane is narrow
        int LayoutAdv(int gw)
        {
            bool two = gw < 360; int y = 22;
            for (int i = 0; i < advNums.Count; i++)
            {
                if (two) { Place(advLabels[i], 10, y, gw - 20, 18); Place(advNums[i], 10, y + 20, Math.Min(120, gw - 20), 22); y += 48; }
                else { Place(advLabels[i], 10, y + 3, gw - 20 - 104, 18); Place(advNums[i], gw - 104, y, 94, 22); y += 28; }
            }
            chkLog.Location = new Point(Px(10), Px(y + 2)); y += 28;
            return y + 4;
        }

        // ---------------------------------------------------------------- Physics budget: the UnhobbleX+ / Max effort (ParCtl.budget_*, loader/par_ctl.h)
        // Batman and Mafia II cloth: adaptive toward a target frame rate, or a fixed share of the game's solver iterations.  Borderlands 2: its Adaptive switch
        // (ParCtl.bl2_adaptive_mode; Fixed = standard simulation detail).  Benchmarks lock the fixed level themselves (BenchmarksView.FixedBudget).
        Button btnBudget; GroupBox grpBudget; ComboBox cmbBudget; NumericUpDown numBudgetFps, numBudgetFixed; Label lblBudgetFps, lblBudgetFixed, lblBudgetNote;
        bool budgetOpen; int budgetMode;
        RatePicker ratePicker;
        CheckBox rateAll;
        Label rateTitle,rateStatus;
        Block rateSource;
        bool loadingRate;
        string rateError="";
        void SaveRate()
        {
            if(loadingRate || blk==null || blk!=rateSource || blk.I(Off.RateBench)!=0 || blk.I(Off.RateSchema)!=1)return;
            int word=ratePicker.Value|(rateAll.Checked?2048:0);
            blk.Set(Off.RatePolicy,word);
            rateError="";
            try {
                string dir=blk.Dir();
                if(string.IsNullOrEmpty(dir))throw new IOException("Game folder unavailable.");
                File.WriteAllText(Path.Combine(dir,"unhobblex_fps.txt"),"UX1 "+word,System.Text.Encoding.ASCII);
            } catch(Exception ex) { rateError="Live only. "+ex.Message; }
            SyncRate();
        }
        void SyncRate()
        {
            if(ratePicker==null)return;
            bool available=blk!=null && blk.I(Off.RateSchema)==1;
            if(rateSource!=blk || (available && !ratePicker.Enabled && blk.I(Off.RateBench)==0)) {
                loadingRate=true;
                rateSource=blk; rateError="";
                int word=available?blk.I(Off.RatePolicy):1;
                ratePicker.Value=word&1023;
                rateAll.Checked=(word&2048)!=0;
                loadingRate=false;
            }
            bool locked=available && blk.I(Off.RateBench)!=0;
            ratePicker.Enabled=rateAll.Enabled=available && !locked;
            string detail=rateError.Length>0?rateError:(locked?"Benchmark / ":"")+RatePicker.Status(blk);
            if(rateStatus.Text!=detail) {rateStatus.Text=detail;tips.SetToolTip(rateStatus,detail);}
        }
        void CreateBudget()
        {
            rateTitle=Add(new Label {Text="Frame rate limit for this game",Visible=false},LX,0,LW,24);
            ratePicker=Add(new RatePicker(false){Visible=false},LX,0,LW,28);
            rateAll=Add(new CheckBox{Text="Also apply to Original and UnhobbleX",Visible=false},LX,0,LW,28);
            rateStatus=Add(new Label{AutoEllipsis=true,Visible=false,ForeColor=Color.DimGray},LX,0,LW,44);
            ratePicker.SetHelp(tips,"Applies to Plus and Max by default. VSync stays as configured. Engine limits can still restrict FPS.");
            tips.SetToolTip(rateAll,"Use this frame rate limit in Original PhysX and UnhobbleX as well as Plus and Max.");
            ratePicker.Changed+=delegate{SaveRate();};
            rateAll.CheckedChanged+=delegate{SaveRate();};
            btnBudget = Add(new Button { Text = "Physics budget ▾", Visible = false }, LX, 0, 190, 28);
            btnBudget.Click += delegate { budgetOpen = !budgetOpen; LayoutBelow(); };
            grpBudget = Add(new GroupBox { Text = "Physics budget · applies immediately", Visible = false }, LX, 0, LW, 170);
            cmbBudget = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList };
            cmbBudget.Items.AddRange(new object[] { "Adaptive: aim for the target frame rate", "Fixed: the same work on every PC" });
            cmbBudget.SelectedIndex = 0;
            lblBudgetFps = new Label { Text = "Adaptive physics target (FPS)", AutoEllipsis = true };
            numBudgetFps = new NumericUpDown { Minimum = 30, Maximum = 240, Value = 60, Increment = 5 };
            lblBudgetFixed = new Label { Text = "Fixed cloth effort (% of the game's)", AutoEllipsis = true };
            numBudgetFixed = new NumericUpDown { Minimum = 40, Maximum = 100, Value = 70, Increment = 5 };
            lblBudgetNote = new Label { ForeColor = Color.DimGray };
            foreach (Control c in new Control[] { cmbBudget, lblBudgetFps, numBudgetFps, lblBudgetFixed, numBudgetFixed, lblBudgetNote }) grpBudget.Controls.Add(c);
            cmbBudget.SelectedIndexChanged += delegate {
                if (populating) return;
                int fixedMode = cmbBudget.SelectedIndex == 1 ? 1 : 0;
                if (AdaptiveGame()) {                                                  // Borderlands 2: the same switch as its Adaptive check box
                    if (blk != null && blk.I(Off.AdaptiveSchema) == 1) Write(Off.AdaptiveMode, 1 - fixedMode); else if (demo) demoAdaptive = fixedMode == 0;
                } else { budgetMode = fixedMode; Write(Off.BudgetMode, fixedMode); }
                UpdateMode();
            };
            numBudgetFps.ValueChanged += delegate { if (!populating) Write(Off.BudgetFps, (int)numBudgetFps.Value); if (modeView != null) UpdateMode(); };
            numBudgetFixed.ValueChanged += delegate { BenchmarksView.FixedBudget = (int)numBudgetFixed.Value; if (!populating) Write(Off.BudgetFixed, (int)numBudgetFixed.Value); if (modeView != null) UpdateMode(); };
            tips.SetToolTip(btnBudget, "How much physics effort UnhobbleX+ and UnhobbleX Max spend. UnhobbleX (Exact) and Original PhysX are not affected.");
            tips.SetToolTip(cmbBudget, "Adaptive lowers the effort while the frame rate stays under the target and raises it again with headroom.\nFixed keeps one level: use it to compare PCs.");
            tips.SetToolTip(numBudgetFps, "Adaptive aims for this frame rate: below it the physics effort drops, and with headroom above it the effort rises again. Used only in Adaptive.");
            tips.SetToolTip(numBudgetFixed, "Fixed runs the cloth solver at this share of the game's own effort on every PC (100% = the game's). Used only in Fixed; Borderlands 2 goo uses standard detail instead.");
            tips.SetToolTip(lblBudgetFps, tips.GetToolTip(numBudgetFps));
            tips.SetToolTip(lblBudgetFixed, tips.GetToolTip(numBudgetFixed));
        }
        bool ClothBudgetGame() { int g = blk != null ? blk.I(Off.Game) : demo ? demoGame : 0; return !GpuView && (g == GameId.Arkham || g == GameId.ArkhamCity || g == GameId.Mafia2); }
        bool BudgetBench() { return blk != null && blk.I(Off.BudgetSchema) == 1 && blk.I(Off.BudgetBench) != 0; }
        int BudgetFps() { return (int)numBudgetFps.Value; }
        // the fixed cloth effort in force (percent), or 0 while adaptive
        int BudgetFixed()
        {
            if (BudgetBench()) return Math.Max(40, Math.Min(100, blk.I(Off.BudgetBench)));
            return budgetMode == 1 ? (int)numBudgetFixed.Value : 0;
        }
        void UpdateBudgetUi()
        {
            if (cmbBudget == null) return;
            bool bl2 = AdaptiveGame(), bench = BudgetBench();
            int index = bl2 ? (chkAdaptive.Checked ? 0 : 1) : budgetMode;
            if (cmbBudget.SelectedIndex != index) { bool was = populating; populating = true; cmbBudget.SelectedIndex = index; populating = was; }
            cmbBudget.Enabled = !bench && (!bl2 || chkAdaptive.Enabled);
            numBudgetFps.Enabled = !bench && index == 0;
            numBudgetFixed.Enabled = !bench && index == 1 && !bl2;
            string note = bench ? "A benchmark is recording at a fixed level, so its results compare across PCs; your choice returns after it." :
                bl2 ? "Borderlands 2 goo: Adaptive scales simulation detail toward the target. Fixed uses standard simulation detail. In UnhobbleX Max, Fixed also uses the full expanded pool. Benchmarks run fixed." :
                "Batman: Arkham Asylum, Arkham City and Mafia II cloth: Adaptive uses 40-85% of the game's solver effort, lower while the frame rate stays under the target. Fixed keeps one level.";
            if (lblBudgetNote.Text != note) lblBudgetNote.Text = note;
        }
        int LayoutBudget(int gw)
        {
            bool two = gw < 360; int y = 22;
            Place(cmbBudget, 10, y, gw - 20, 24); y += 32;
            Label[] labels = { lblBudgetFps, lblBudgetFixed }; NumericUpDown[] nums = { numBudgetFps, numBudgetFixed };
            for (int i = 0; i < 2; i++)
            {
                if (two) { Place(labels[i], 10, y, gw - 20, 18); Place(nums[i], 10, y + 20, Math.Min(120, gw - 20), 22); y += 48; }
                else { Place(labels[i], 10, y + 3, gw - 20 - 104, 18); Place(nums[i], gw - 104, y, 94, 22); y += 28; }
            }
            int nh = TextH(lblBudgetNote, gw - 20); Place(lblBudgetNote, 10, y + 2, gw - 20, nh); y += nh + 4;
            return y + 6;
        }

        void SetExtraVisibility(bool visible)
        {
            bool cpu = visible && !GpuView;
            foreach (Control control in new Control[] { btnDefaults,chkBeep,chkFKeys,chkOwnEffects,chkTop }) control.Visible=visible;
            foreach (Control control in new Control[] { lblThreads,trkThreads,lblHint,btnScheduling,
                leftContent.Controls["liveHead"],lblEffects,lblLast,lblTimes,lblAvg,lblEff,lblCalls,lblFluids }) control.Visible=cpu;
            lblGpuNote.Visible=visible && GpuView;
            grpAdv.Visible=cpu && schedulingOpen;
            btnBudget.Visible=cpu; grpBudget.Visible=cpu && budgetOpen;
            rateTitle.Visible=ratePicker.Visible=rateAll.Visible=rateStatus.Visible=visible;
            btnShortcuts.Visible=visible;
            shortcutEditor.Visible=visible && shortcutsOpen;
            if(!visible)shortcutEditor.EndCapture();
        }
        int PutExtraSettings(int y, int cw)
        {
            btnAdv.Text=advancedOpen?"Extra settings ▴":"Extra settings ▾";
            Place(btnAdv,LX,y,Math.Min(170,cw),DenseControls?26:30); y+=DenseControls?34:42;
            if(lblSaveStatus.Text.Length>0) { int sh=TextH(lblSaveStatus,cw); Place(lblSaveStatus,LX,y,cw,sh); y+=sh+6; }
            if(advancedOpen) {
                Place(btnDefaults,LX,y,100,28); y+=34;
                if(GpuView) { int gh=TextH(lblGpuNote,cw); Place(lblGpuNote,LX,y,cw,gh); y+=gh+8; }
                else y=PutThreads(y,cw);
                Place(rateTitle,LX,y,cw,22); y+=23;
                Place(ratePicker,LX,y,cw,28); y+=31;
                Place(rateAll,LX,y,cw,36); y+=38;
                Place(rateStatus,LX,y,cw,44); y+=48;
                y=PutPhysics(y,cw);
                Place(chkTop,LX,y,cw,24); y+=32;
                btnShortcuts.Text=shortcutsOpen?"Keyboard shortcuts ▴":"Keyboard shortcuts ▾";
                Place(btnShortcuts,LX,y,Math.Min(220,cw),30);y+=36;
                if(shortcutsOpen){shortcutEditor.ScaleFactor=uiScale;int kh=shortcutEditor.Arrange(cw);Place(shortcutEditor,LX,y,cw,kh);y+=kh+10;}
                if(!GpuView) {
                    btnBudget.Text=budgetOpen?"Physics budget ▴":"Physics budget ▾";
                    Place(btnBudget,LX,y,Math.Min(190,cw),28); y+=34;
                    if(budgetOpen) { int gh=LayoutBudget(cw); Place(grpBudget,LX,y,cw,gh); y+=gh+10; }
                    btnScheduling.Text=schedulingOpen?"Advanced ▴":"Advanced ▾";
                    Place(btnScheduling,LX,y,Math.Min(170,cw),28); y+=34;
                    if(schedulingOpen) { int gh=LayoutAdv(cw); Place(grpAdv,LX,y,cw,gh); y+=gh+10; }
                }
            }
            physSig=PhysSig();
            return y;
        }

        int PutPhysics(int y, int cw)
        {
            if (!GpuView)
            {
                Place(leftContent.Controls["liveHead"], LX, y, cw, 24); y += 30;
                foreach (var row in new[] { lblEffects, lblLast, lblTimes, lblAvg, lblEff, lblCalls, lblFluids }) { int hg = TextH(row, cw); Place(row, LX, y, cw, hg); if (hg > 0) y += hg + 2; }
                y += 8;
            }
            physSig = PhysSig();
            Place(chkBeep,LX,y,cw,24); y += 28; Place(chkFKeys,LX,y,cw,24); y += 28; Place(chkOwnEffects,LX,y,cw,24); y += 32;
            return y;
        }

        // frame-rate chart header row (title, source, window picker) at x/y, then the chart itself
        int PutFpsChart(Control parentRow, int x, int y, int cw, int chartH, int cpuH = 64)
        {
            Place(lblFpsHead, x, y, 120, 22); Place(cmbWindow, x + cw - 112, y - 2, 112, 26);
            if (!portrait && cw < 260) { Place(lblFpsHead,x,y,cw-96,22); Place(cmbWindow,x+cw-90,y-2,90,26); }
            Place(lblFpsSrc, x + 126, y + 3, Math.Max(40, cw - 246), 20); lblFpsSrc.Visible = !compact && cw - 246 >= 110;
            y += DenseControls ? 24 : 32;
            if (portrait)
            {
                // Both histories remain readable at phone-width windows. A thin
                // full-width CPU strip avoids squeezing or hiding either chart.
                Place(fpsChart, x, y, cw, chartH);
                coresChart.Visible = true;
                Place(coresChart, x, y + chartH + 4, cw, cpuH);
                return y + chartH + 4 + cpuH;
            }
            // the CPU-core bars sit right of the frame-rate chart at every size where both still fit (they shrink with the window)
            int coreW = Math.Max(72, Math.Min(230, (int)(cw * 0.34)));
            bool cores = !compact && cw >= 200 && chartH >= 50;
            coresChart.Visible = cores;
            if (cores) { Place(fpsChart, x, y, cw - coreW - 8, chartH); Place(coresChart, x + cw - coreW, y, coreW, chartH); }
            else Place(fpsChart, x, y, cw, chartH);
            return y + chartH;
        }

        void UpdateCores()
        {
            if (compact || !coresChart.Visible) return;
            cpu.Update(); coresChart.Load = (float[])cpu.Load.Clone(); coresChart.Total = cpu.Total; coresChart.Invalidate();
        }

        void LayoutUi()
        {
            if (Disposing || IsDisposed || leftPane == null || layingOut || pages.SelectedTab != monitorPage) return;
            layingOut = true; SuspendLayout(); monitorPage.SuspendLayout(); leftPane.SuspendLayout(); leftContent.SuspendLayout(); rightPane.SuspendLayout();
            layoutBounds = new ControlBoundsBatch();
            int scrollY = 0;
            try
            {
                int w = (int)(monitorPage.ClientSize.Width / uiScale), h = (int)(monitorPage.ClientSize.Height / uiScale);
                bool wasCompact = compact, wasStacked = stacked;
                compact = h < 330;
                stacked = !compact && w < 420;
                portrait = stacked && w < 420;
                bool wide = !compact && !stacked;
                scrollY=compact != wasCompact || stacked != wasStacked?0:Math.Max(0,-leftPane.AutoScrollPosition.Y);
                // Children stay in content coordinates while the viewport scrolls.
                // Keep the old extent until the final content geometry is ready.
                int contentHeight = 0, contentWidth = 0;
                int lpw = Math.Min(454, Math.Max(190, (int)(w * 0.46)));
                int cw = wide ? lpw - LX - 20 : w - LX - 12 - 18;           // usable width inside the scrolling pane (room kept for its scrollbar)
                shortText = compact || cw < 400; lastCw = cw;
                UpdateMonitorCopy();
                UpdateThreadLabel();
                leftPane.Visible = !compact; rightPane.Visible = wide;
                compactInfo.Visible = btnExpand.Visible = compact;
                fpsPanel.Compact = compact;
                fpsPanel.Narrow = DenseControls;
                fpsPanel.Parent = monitorPage;
                hobble.Dense = DenseControls;
                modeSwitch.Visible = !portrait || !WaitingForGame;
                // status + toggle live in the left pane when wide, pinned on the form otherwise; the charts follow the pane they fit in
                Control head = wide ? (Control)leftContent : monitorPage;
                lblStatus.Parent = head; modeSwitch.Parent = head;
                Control charts = wide ? (Control)rightPane : leftContent;
                foreach (Control c in new Control[] { hobble, lblFpsHead, lblFpsSrc, cmbWindow, fpsChart, coresChart, lblStepHead, stepChart }) { c.Parent = charts; c.Visible = !compact; }
                lblStepHead.Visible = stepChart.Visible = !compact && !GpuView;        // no CPU physics steps to time on the GPU: the frame-rate chart takes the room

                lblStatus.BackColor = compactInfo.BackColor = Color.Transparent;
                chkOverlay.Parent = compact ? (Control)monitorPage : leftContent;
                bool smallControls = DenseControls || wide && cw < 260;
                chkOverlay.AutoSize = chkOverlayFull.AutoSize = !smallControls;
                chkOverlay.Text = compact || smallControls ? "Overlay (F8)" : "Show overlay in the game (F8)";
                chkOverlayFull.Text = smallControls ? "Full details (F7)" : "Full: mode info, threads, CPU and physics charts (F7)";
                chkOverlay.Visible = !compact || ovlView.Usable;
                chkOverlayFull.Parent = leftContent; chkOverlayFull.Visible = !compact;
                chkAdaptive.Parent = head;
                chkAdaptive.Text = compact || smallControls ? "Adaptive 60 FPS" : "Mode 3/4: Adaptive 60 FPS";
                chkAdaptive.Visible = AdaptiveGame();
                int adaptiveHeight = AdaptiveGame() ? 28 : 0;
                trkThreads.BackColor = Color.White;
                chkTop.Parent=leftContent;
                SetExtraVisibility(advancedOpen && !compact);
                lblSaveStatus.Visible=!compact && lblSaveStatus.Text.Length>0;
                int y;
                if (compact)
                {
                    Place(lblStatus, 12, 8, w - 24, 22);
                    Place(modeSwitch, 12, 34, w - 24, 34);
                    if(adaptiveHeight>0) Place(chkAdaptive, 12, 72, w - 24, 22);
                    int metricY=78+adaptiveHeight;
                    int metricHeight = Math.Min(140, Math.Max(56, h - 154 - adaptiveHeight));
                    Place(fpsPanel, 12, metricY, w - 24, metricHeight);
                    Place(compactInfo, 12, metricY + metricHeight + 8, w - 24, 20);
                    Place(chkOverlay, 12, h - 34, 120, 24);
                    Place(btnExpand, w - 106, h - 38, 94, 30);
                }
                else if (wide)
                {
                    Place(leftPane, 0, 0, lpw, h);
                    y = 14;
                    Place(lblStatus, LX, y, cw, 24); y += 34;
                    int th = cw >= 360 ? 52 : 44; Place(modeSwitch, LX, y, cw, th); y += th + 10;
                    y = PutAdaptive(y,cw); y = PutHotkey(y, cw); y = PutOverlay(y, cw); y = PutExtraSettings(y, cw);
                    contentHeight = Px(y); contentWidth = Px(lpw) - SystemInformation.VerticalScrollBarWidth;
                    int rx = lpw + 8, rw = w - rx - 16;
                    int fh = (int)Math.Round(FpsPanel.DesignHeight * FpsPanel.FitFor(rw));
                    Place(fpsPanel, rx, 14, rw, fh);
                    int ry = 14 + fh + 12, rh = Math.Max(120, h - ry - 16);
                    Place(rightPane, rx, ry, rw, rh);
                    int hh = Math.Max(64, Math.Min(140, (int)(rh * 0.27)));
                    int free = Math.Max(60, rh - hh - 84), h1 = GpuView ? free + 26 :(int)(free * 0.6), h2 = free - h1;
                    Place(hobble, 0, 0, rw, hh);
                    y = PutFpsChart(null, 0, hh + 12, rw, h1) + 10;
                    if (!GpuView) { Place(lblStepHead, 0, y, rw, 22); y += 26; Place(stepChart, 0, y, rw, h2); }
                }
                else
                {
                    Place(lblStatus, 12, 6, w - 24, 22);
                    int headerY = 32;
                    if (!portrait || !WaitingForGame) { Place(modeSwitch, 12, headerY, w - 24, 36); headerY += 42; }
                    int fh = portrait ? Math.Max(56, Math.Min(84, (h - 400) / 4 + 56)) : (int)Math.Round(FpsPanel.DesignHeight * FpsPanel.FitFor(w - 24));
                    if(adaptiveHeight>0) { Place(chkAdaptive, 12, headerY - 2, w - 24, 22); headerY += adaptiveHeight; }
                    Place(fpsPanel, 12, headerY, w - 24, fh);
                    int py = headerY + fh + 6;
                    Place(leftPane, 0, py, w, Math.Max(40, h - py - 12));
                    y = portrait ? 6 : 10;
                    y = PutHotkey(y, cw);                                               // (the note under the mode switch: first in the pane, right below the switch and the numbers, not at the bottom)
                    y = PutOverlay(y, cw);
                    y = PutExtraSettings(y, cw);
                    int hobbleH = portrait ? 100 : 120;
                    int historyH = portrait ? (h >= 850 ? 140 : 110) : 150;
                    int stepH = portrait ? 80 : 100, cpuH = 64;
                    if (portrait)
                    {
                        // Shrink the visuals together before requiring scroll,
                        // then distribute spare height when the viewport grows.
                        int available = h - py - 12 - y - 68;
                        int natural = hobbleH + historyH + cpuH + stepH;
                        if (available < natural)
                        {
                            double ratio = Math.Max(0, Math.Min(1, (available - 142) / (double)(natural - 142)));
                            hobbleH = 40 + (int)((hobbleH - 40) * ratio);
                            historyH = 40 + (int)((historyH - 40) * ratio);
                            cpuH = 32 + (int)((cpuH - 32) * ratio);
                            stepH = Math.Max(30, available - hobbleH - historyH - cpuH);
                        }
                        int minimumBottom = y + hobbleH + 4 + 24 + historyH + 4 + cpuH + 6 + 22 + stepH + 8;
                        int spare = Math.Max(0, h - py - 12 - minimumBottom);
                        int hobbleExtra = (int)(spare * .18), historyExtra = (int)(spare * .45), cpuExtra = (int)(spare * .12);
                        hobbleH += hobbleExtra; historyH += historyExtra; cpuH += cpuExtra;
                        stepH += spare - hobbleExtra - historyExtra - cpuExtra;
                    }
                    if (GpuView) { historyH += stepH + (portrait ? 28 : 36); stepH = 0; }
                    Place(hobble, LX, y, cw, hobbleH); y += hobbleH + (portrait ? 4 : 10);
                    y = PutFpsChart(null, LX, y, cw, historyH, cpuH) + (portrait ? 6 : 10);
                    if (!GpuView)
                    {
                        Place(lblStepHead, LX, y, cw, 22); y += portrait ? 22 : 24;
                        Place(stepChart, LX, y, cw, stepH); y += stepH + (portrait ? 8 : 12);
                    }
                    else y += 2;
                    contentHeight = Px(y); contentWidth = Px(w) - SystemInformation.VerticalScrollBarWidth;
                }
                if (!compact) layoutBounds.Set(leftContent, leftPane.AutoScrollPosition.X, leftPane.AutoScrollPosition.Y, contentWidth, contentHeight);
                layoutBounds.Apply();
                if (!compact && leftPane.AutoScrollMinSize.Height != contentHeight) leftPane.AutoScrollMinSize = new Size(0, contentHeight);
                UpdateRefreshRate();
                fpsPanel.Invalidate();
            }
            finally {
                layoutBounds = null;
                rightPane.ResumeLayout(false); leftContent.ResumeLayout(false); leftPane.ResumeLayout(false); monitorPage.ResumeLayout(false); ResumeLayout();
                leftPane.PerformLayout();
                if(!compact && -leftPane.AutoScrollPosition.Y != scrollY) leftPane.AutoScrollPosition=new Point(0,scrollY);
                layingOut = false;
            }
        }
        void UpdateRefreshRate() { timer.Interval = WindowState == FormWindowState.Minimized || (!demo && blk == null) ? 1000 : (compact ? 500 : 250); }

        // ---------------------------------------------------------------- pages within the main window
        public bool OpenGamesAtStart, OpenScenesAtStart;
        void EnsureGames()
        {
            if (gamesView != null) return;
            gamesView = new GamesView { Dock = DockStyle.Fill };
            gamesView.SetInteractiveResize(interactiveResize);
            gamesView.OperationStateChanged += delegate { UpdateLaunchAvailability(); };
            FormClosing += delegate(object sender, FormClosingEventArgs e) {
                if (gamesView.IsBusy && e.CloseReason == CloseReason.UserClosing) { e.Cancel = true; pages.SelectedTab = gamesPage; gamesView.ExplainBusy(); }
            };
            gamesPage.Controls.Add(gamesView);
            UpdateLaunchAvailability();
        }
        void EnsureScenes()
        {
            if (scenesView != null) return;
            scenesView = new ScenesView { Dock = DockStyle.Fill };
            scenesView.SetInteractiveResize(interactiveResize);
            scenesView.Enabled = gamesView == null || !gamesView.IsBusy;
            scenesView.RunStateChanged+=delegate {UpdateLaunchAvailability();};
            scenesPage.Controls.Add(scenesView);
            UpdateLaunchAvailability();
        }
        void EnsureBenchmarks()
        {
            if(benchmarksView!=null)return;
            benchmarksView=new BenchmarksView {Dock=DockStyle.Fill};
            benchmarksView.SetInteractiveResize(interactiveResize);
            benchmarksView.LaunchAllowed=delegate {return (gamesView==null || !gamesView.IsBusy) && (scenesView==null || !scenesView.IsBusy) && (miniGameView==null || !miniGameView.IsBusy);};
            benchmarksView.BusyChanged+=delegate {UpdateLaunchAvailability();};
            benchmarksPage.Controls.Add(benchmarksView);
            FormClosing+=delegate(object sender,FormClosingEventArgs e) {
                if(benchmarksView.IsBusy && e.CloseReason==CloseReason.UserClosing){e.Cancel=true;pages.SelectedTab=benchmarksPage;MessageBox.Show("A benchmark is still running or restoring settings. You can stop recording, then wait for the scene launcher to finish before closing the panel.","Benchmark running",MessageBoxButtons.OK,MessageBoxIcon.Information);}
            };
            UpdateLaunchAvailability();
        }
        void UpdateLaunchAvailability()
        {
            if(Disposing || IsDisposed)return;
            bool installing=gamesView!=null && gamesView.IsBusy;
            bool scene=scenesView!=null && scenesView.IsBusy;
            bool benchmark=benchmarksView!=null && benchmarksView.IsBusy;
            bool miniGame=miniGameView!=null && miniGameView.IsBusy;
            if(gamesView!=null)gamesView.Enabled=!scene && !benchmark && !miniGame;
            if(scenesView!=null)scenesView.Enabled=!installing && !benchmark && !miniGame;
            if(benchmarksView!=null)benchmarksView.RefreshState();
            if(miniGameView!=null)miniGameView.RefreshState();
        }
        public void ShowBenchmarks() {EnsureBenchmarks();pages.SelectedTab=benchmarksPage;}
        public void ShowGames() { EnsureGames(); if (pages.SelectedTab == gamesPage) gamesView.RefreshGames(); else pages.SelectedTab = gamesPage; }
        public void ShowScenes() { EnsureScenes(); if (pages.SelectedTab == scenesPage) scenesView.RefreshGames(); else pages.SelectedTab = scenesPage; }
        public void SelectScene(string game, string id, bool launch) { ShowScenes(); scenesView.SelectScene(game, id, launch && (gamesView == null || !gamesView.IsBusy)); }
        int startupNavigationVersion;
        protected override void OnShown(EventArgs e)
        {
            base.OnShown(e);
            if(demo || OpenScenesAtStart || pages.SelectedTab==miniGamePage)return;
            if(OpenGamesAtStart){BeginInvoke((MethodInvoker)delegate {if(!Disposing && !IsDisposed)ShowGames();});return;}
            // File hashes, runtime checks and process enumeration must not block
            // the first paint. Do not override a tab the user chose while scanning.
            startupNavigationVersion=pageNavigationVersion;
            GameDiscovery.Start(startupDiscovery,null);
        }

        // ---------------------------------------------------------------- connection
        string adminGame;           // a supported game whose block this panel may not open (it runs as administrator); shown while waiting
        void Connect()
        {
            adminGame = null; if (hobble != null) hobble.AdminGame = null;
            foreach (var nm in new[] { "Borderlands2", "BorderlandsPreSequel", "metro2033", "MetroLL", "mafia2", "ShippingPC-BmGame", "BatmanAC", "TheBureau", "MirrorsEdge", "cryostasis", "AliceMadnessReturns", "minisim", "fpstest" })       // minisim / fpstest = my test harnesses
                foreach (var p in Process.GetProcessesByName(nm))
                    using (p)
                    {
                        var b = Block.TryOpen(p.Id, p.ProcessName + ".exe");
                        if (b != null)
                        {
                            blk = b; sceneSession = SceneRunActive || SceneRunMarked(b); ApplyCurrentSetup();
                            UpdateMode(); UpdateThreadLabel(); UpdateOverlayUi();
                            frames.Clear(); haveLast = false;
                            UpdateRefreshRate();
                            RegisterKey();
                            return;
                        }
                        if (adminGame == null && Block.Denied(p.Id)) adminGame = FriendlyGameName(p.ProcessName) ?? p.ProcessName;
                    }
            if (hobble != null) hobble.AdminGame = adminGame;
        }
        static decimal Clamp(int v, NumericUpDown n) { return Math.Max(n.Minimum, Math.Min(n.Maximum, v)); }

        void Disconnect() { FlushSettings(); if (blk != null) blk.Dispose(); blk = null; sceneSession = false; { bool was = populating; populating = true; trkThreads.Value = Math.Max(2, Math.Min(trkThreads.Maximum, waitingThreads)); populating = was; } frames.Clear(); rate.Clear(); haveLast = false; UpdateMode(); UpdateRefreshRate(); }

        void Write(int o, int v) {
            if (blk != null) blk.Set(o, v);
            if(o==Off.Enabled || o==Off.Threads || o==Off.MinUs || o==Off.TargetUs || o==Off.SplitMin || o==Off.MaxK || o==Off.LogStats || o==Off.OverlayMode || o==Off.OverlayPos || o==Off.BudgetMode || o==Off.BudgetFixed || o==Off.BudgetFps)RequestSave();
        }

        // Updated loaders own playback for both panel changes and in-game keys.
        // Old loaders and the demo use the same embedded WAVs in the panel.
        void SyncSoundSetting()
        {
            if(blk != null && blk.I(Off.SoundSchema)==1) {
                int muted=chkBeep.Checked?0:1;
                if(blk.I(Off.SoundMuted)!=muted) Write(Off.SoundMuted,muted);
            }
        }

        // The mode in effect for what the switch shows: the hook runs (Exact or Enhanced) or the game's own code does (Off).
        bool HookOn { get { return modeView.Usable && modeView.Selected != PhysMode.Off && modeView.Selected != PhysMode.Gpu; } }

        // The NVIDIA PhysX setting (read again every 3 s: it changes outside the panel).  It alone decides CPU or GPU; the panel only reports it.
        bool? gpuSetting; string gpuName; int gpuCheckedTick; const int fileRequest = -1;
        void RefreshProcessorInfo(Block b)
        {
            int now = Environment.TickCount;
            if (gpuCheckedTick == 0 || unchecked(now - gpuCheckedTick) > 3000)
            {
                gpuCheckedTick = now == 0 ? 1 : now;
                gpuSetting = Installer.HasNvidiaGpu() ? Installer.PhysXOnGpu() : null;
                gpuName = gpuSetting == true ? Installer.PhysXGpuName() : null;      // (RTX 50 series: the connected game's own processor, from the loader, says whether NVIDIA's list covers it)
            }
        }

        // The mode the player picked (a segment, or a hotkey).  Only a mode the connected game offers is written: the hotkeys ask for Off or Exact, which every game with a hook offers, and a click on a
        // segment that has just gone away does nothing.  The two control block values are written in the order Modes.cs gives (the bridge acts on "enabled and effects_mode == 1", so the pair must never
        // read as an enhanced request halfway), and the switch shows the result at once instead of at the next refresh.
        void SelectMode(PhysMode m, bool fromHotkey)
        {
            if (blk == null && !demo) return;
            if (blk != null && blk.I(Off.BenchmarkModeLock) != 0) { UpdateMode(); return; }
            if (!modeView.Offers(m)) { UpdateMode(); return; }
            if(modeView.Selected==m || m==PhysMode.Gpu)return;                     // (on the GPU the switch offers only Gpu: the NVIDIA setting decides, nothing to write)
            SyncSoundSetting();
            if (blk == null) { demoPhys = m; int adaptive = ModeView.AdaptiveDefault(demoGame, m); if (adaptive >= 0) demoAdaptive = adaptive == 1; }
            else {
                int adaptive = ModeView.AdaptiveDefault(blk.I(Off.Game), m);
                if (adaptive >= 0) Write(Off.AdaptiveMode, adaptive);                                         // (before the request, so the bridge starts with it)
                foreach (KeyValuePair<int, int> w in ModeView.Writes(m, Off.Enabled, Off.EffectsMode, Off.EffectsPromax)) Write(w.Key, w.Value);
            }
            UpdateMode();
            if (chkBeep.Checked && (blk==null || blk.I(Off.SoundSchema)!=1)) ModeSounds.Play(m);
        }

        void ConfigureTooltips()
        {
            pages.ShowToolTips = true;
            monitorPage.ToolTipText = "Monitor frame rate and physics cost; change the connected game's mode and thread settings.";
            gamesPage.ToolTipText = "Install, update or remove UnhobbleX, and start supported games.";
            scenesPage.ToolTipText = "Launch repeatable test scenes or equipped effects previews.";
            benchmarksPage.ToolTipText = "Record benchmark runs and compare saved frame timings.";
            tips.SetToolTip(trkThreads, "CPU threads used for physics, including the calling thread. Start with the default budget and compare FPS in the same scene. Too many threads can leave less CPU time for the game.");
            tips.SetToolTip(lblThreads, tips.GetToolTip(trkThreads));
            tips.SetToolTip(btnAdv, "Show thread and scheduling controls, physics stats, sounds and hotkeys. Settings save automatically and stay active when this section is closed.");
            tips.SetToolTip(btnScheduling, "Show scheduling controls and detailed logging. These settings stay active when Advanced is closed.");
            string[] advanced = {
                "Keep steps below this estimated work time on one thread. Raising it saves scheduling overhead on small steps. Measured in microseconds; default 150.",
                "Minimum work per split task, in microseconds. Lower values make smaller tasks with more scheduling overhead. Default 80.",
                "Split collision packets above this particle count, even when the usual size estimate would keep them together. Default 600.",
                "Limit the pieces created from one collision packet. Higher limits allow more parallel work, with more scheduling overhead. Default 64."
            };
            for (int i = 0; i < advNums.Count; i++) {
                tips.SetToolTip(advNums[i], advanced[i]); tips.SetToolTip(advLabels[i], advanced[i]);
            }
            tips.SetToolTip(chkLog, "Write detailed physics stats to physx_loader.log in the game folder. Extra logging can slow the game; leave it off for FPS comparisons.");
            tips.SetToolTip(btnDefaults, "Reset the controls in Extra settings, including all keyboard shortcuts and their enable switches. Changes take effect immediately. Your overlay position and game mode stay as they are.");
            tips.SetToolTip(chkTop, "Keep this panel above other windows.");
            tips.SetToolTip(chkBeep, "Play a sound when switching modes. Controls both panel and in-game sounds; update older game installations to use both.");
            tips.SetToolTip(chkOwnEffects, "Off by default; still being tested. UnhobbleX simulates particle fluids in UnhobbleX+ for Borderlands 2, Metro: Last Light, Mirror's Edge, Batman: Arkham Asylum and Batman: Arkham City. Max also supports this in Borderlands 2 and Mirror's Edge.\n\nWorks while the game runs. On: effects the game creates from then on are UnhobbleX's, and effects that went back to the PhysX core when you switched this off or changed mode return to UnhobbleX. Effects created while it was off stay with PhysX until the game creates them anew (in Last Light, at the next level or benchmark loop). Off: they go back to the PhysX core at once. Original and Exact are not affected.");
            tips.SetToolTip(chkFKeys, "Register the enabled main shortcuts while the panel is open. Choose keys under Keyboard shortcuts.\n\nEach action's enable switch also controls the updated loader in the game. par_nokeys.txt disables the loader's main shortcuts.");
            tips.SetToolTip(cmbWindow, "Choose how much recent frame history to show. Shorter windows react faster; longer ones smooth out variation.");
            tips.SetToolTip(btnExpand, "Enlarge this compact window to show the full monitor and settings.");
            tips.SetToolTip(fpsPanel, "NOW shows recent FPS. Average and 1% low cover the selected time window. Frame time is the time between rendered frames, in milliseconds.");
            tips.SetToolTip(fpsChart, "Recent FPS, coloured by threading on or off. Compare the same scene to see how frame rate changes.");
            tips.SetToolTip(coresChart, "CPU load for each logical processor and for the whole system.");
            tips.SetToolTip(stepChart, "Time spent in each recorded physics collision step, in milliseconds. Lower bars mean faster steps. Purple bars are steps of the experimental unified physics core.");
            tips.SetToolTip(lblFpsHead, tips.GetToolTip(fpsChart));
            tips.SetToolTip(lblStepHead, tips.GetToolTip(stepChart));
            tips.SetToolTip(lblFpsSrc, "How frame timing is being captured and whether frames are arriving.");
            tips.SetToolTip(grpAdv, "Adjust how physics work is split between threads. Changes apply immediately. The controls used depend on the game and physics stage.");
            tips.SetToolTip(leftContent.Controls["liveHead"], "Timing and task counts from the collision and cloth stages handled by UnhobbleX.");
            tips.SetToolTip(lblEffects, "Who simulates the game's particle effects right now: UnhobbleX's unified physics core or the PhysX core. Shown for Borderlands 2, Metro: Last Light, Mirror's Edge, Batman: Arkham Asylum and Batman: Arkham City. Effects created while another mode was selected, or while the unified core was off, stay with PhysX until the game creates them again.");
            tips.SetToolTip(lblLast, "The latest parallel step: packets or cloths, particles, tasks and helper threads. Tasks are pieces of work shared between the threads.");
            tips.SetToolTip(lblTimes, "Work adds up the time spent on all tasks. Wall time is how long the step took to finish.");
            tips.SetToolTip(lblAvg, "Average and slowest recent physics steps, grouped by threading on or off, and the unified physics core's own steps while it runs effects. Compare results from the same scene.");
            tips.SetToolTip(lblEff, "Efficiency is summed task time divided by elapsed step time and the thread count. A long busiest-thread time can point to uneven work sharing.");
            tips.SetToolTip(lblCalls, "How many steps ran in parallel, stayed on one thread because they were small, ran with threading off, or found the workers busy. Cloth counters give more detail about single-threaded steps.");
            tips.SetToolTip(lblFluids, "Fluid objects created by the game. SPH particles interact with each other; no-interaction particles move independently. Hardware counts fluids the game requested for GPU processing.");
        }

        void RequestResizeLayout()
        {
            if (Disposing || IsDisposed || pages.SelectedTab != monitorPage) return;
            if (resizeLayout != null) resizeLayout.Request();
        }

        void StepMode(int direction)
        {
            UpdateMode(); // use current bridge availability, including failures
            PhysMode next = modeView.Step(direction);
            if (modeView.Usable && next != modeView.Selected) SelectMode(next, true);
        }

        bool GameHandlesHotkeys()
        {
            if (blk == null || (blk.I(Off.FpsState) & 16) != 0) return false;
            uint pid;
            GetWindowThreadProcessId(GetForegroundWindow(), out pid);
            return pid == (uint)blk.Pid;
        }

        static EffectsTelemetry ReadTelemetry(Block b)
        {
            return new EffectsTelemetry
            {
                Backend = b.I(Off.EffectsBackend), ActiveCaps = b.I(Off.EffectsActiveCaps), PerfFlags = b.I(Off.EffectsPerfFlags), SpriteModules = b.I(Off.EffectsSpriteModules), GooLods = b.I(Off.EffectsGooLods),
                BatchEmitters = b.I(Off.EffectsBatchEmitters), ParameterWrites = b.I(Off.EffectsParameterWrites), Multiplier = b.F(Off.EffectsMultiplier), ControllerMs = b.F(Off.EffectsControllerMs),
                ApplyMs = b.F(Off.EffectsApplyMs), SmoothedFrameMs = b.F(Off.EffectsSmoothedFrameMs)
            };
        }

        // What the mode switch shows: the connected game's control block, or the demo's pretend game.
        ModeView CurrentModeView()
        {
            Block b = blk;
            if (b != null)
            {
                int status = b.I(Off.EffectsStatus);
                RefreshProcessorInfo(b);
                return ModeView.From(true, b.I(Off.HookOk) != 0, b.I(Off.Game), b.I(Off.Enabled), b.I(Off.EffectsMode), status, status == EffectsStatus.Active ? ReadTelemetry(b) : null, b.I(Off.EffectsPromax),
                                     b.I(Off.PhysXProcessor), gpuSetting, fileRequest, gpuName);
            }
            if (demo)
            {
                if (demoGame == DemoNoGame) return ModeView.From(false, false, 0, 0, 0, 0, null);                     // (--game none / nohook: how the switch looks without a game, or without a hook)
                if (demoGame == DemoNoHook) return ModeView.From(true, false, 0, 0, 0, 0, null);
                int enabled, effects, promax; ModeView.Request(demoPhys, out enabled, out effects, out promax);
                int status = effects == 1 ? EffectsStatus.Active : demoEffects;               // the demo's bridge applies a request at once
                var t = new EffectsTelemetry { Backend = 1, ActiveCaps = 12, PerfFlags = 1, SpriteModules = 118, GooLods = 7, Multiplier = 3.2f, ControllerMs = 0.21f, ApplyMs = 0.04f, BatchEmitters = 14, ParameterWrites = 42, SmoothedFrameMs = 19.4f };
                return ModeView.From(true, true, demoGame, enabled, effects, status, status == EffectsStatus.Active ? t : null, promax,
                                     Processor.Known | (demoPhys == PhysMode.Gpu ? Processor.Gpu : 0), demoGpu ? true : (bool?)null, -1, "NVIDIA GeForce (demo)");
            }
            return ModeView.From(false, false, 0, 0, 0, 0, null);
        }

        string HotkeyHint() {
            if(shortcutEditor==null)return "";
            if(blk!=null && (blk.I(Off.FpsState)&128)==0)return "Update this game's loader and restart the game to apply keyboard shortcut settings.";
            var settings=shortcutEditor.Settings;string text="";
            for(int i=0;i<2;i++)if(settings.IsEnabled(i))text+=(text.Length>0?" · ":"")+ShortcutSettings.KeyText(settings.Values[i])+(i==0?" previous mode":" next mode");
            return text.Length>0?text:"Keyboard shortcuts: Extra settings.";
        }

        // The switch and the text under it, from what the control block says now.  Called at every refresh: while nothing changed nothing is touched, so nothing flickers and a mode picked a moment ago
        // is not argued with.
        string modeNote = ""; int modeNoteTick;
        bool WaitingForGame { get { return blk == null && (!demo || demoGame == DemoNoGame); } }
        string MonitorModeText(string text)
        {
            if (blk != null && blk.I(Off.BenchmarkModeLock) != 0) return text;
            if ((!DenseControls && lastCw >= 260) || modeView.Warn) return text;
            if (WaitingForGame) return "Set up a game in Games / install, then start it.";
            if (!modeView.Usable) return text;
            string shortNote = modeView.Selected == PhysMode.Off ? "Original PhysX · the game's own physics." :
                modeView.Selected == PhysMode.Exact ? "UnhobbleX · Threaded CPU PhysX" :
                modeView.Selected == PhysMode.Enhanced ? "UnhobbleX+ · Experimental" : modeView.Selected == PhysMode.Gpu ? "PhysX: GPU\nUnhobbleX shows and records performance." : "UnhobbleX Max · more effects, gameplay tools.";
            if (modeView.RestartPending) shortNote += "\nRestart the game to use UnhobbleX.";
            if (AdaptiveGame() && chkAdaptive.Enabled && PlusMode(modeView.Selected))
                shortNote += chkAdaptive.Checked ? "\nAdaptive " + BudgetFps() + " FPS" : "\nMaximum particles";
            return shortNote;
        }
        void UpdateMonitorCopy()
        {
            lblHotkey.Text = MonitorModeText(modeNote);
            tips.SetToolTip(lblHotkey, modeNote);
            string hint = WaitingForGame ? "" : ovlView.Hint;
            lblOverlay.Text = hint;
            tips.SetToolTip(lblOverlay, hint);
        }
        void UpdateMode()
        {
            SyncSoundSetting();
            SyncRate();
            ModeView v = CurrentModeView();
            modeView = v;
            modeSwitch.SetView(v);
            bool modeLocked = blk != null && blk.I(Off.BenchmarkModeLock) != 0;
            modeSwitch.Enabled = !modeLocked;
            bool conn = blk != null || demo;
            bool adaptiveGame = AdaptiveGame();
            bool adaptiveSupported = adaptiveGame && (blk != null ? blk.I(Off.AdaptiveSchema) == 1 : demo);
            chkAdaptive.Visible = adaptiveGame;
            chkAdaptive.Enabled = adaptiveSupported && PlusMode(v.Selected);
            bool adaptiveOn = adaptiveSupported && (blk != null ? blk.I(Off.AdaptiveMode) == 1 : demoAdaptive);
            if(chkAdaptive.Checked != adaptiveOn) { bool wasPopulating=populating; populating=true; chkAdaptive.Checked=adaptiveOn; populating=wasPopulating; }
            UpdateBudgetUi();
            trkThreads.Enabled = true; grpAdv.Enabled = true;
            grpAdv.Text=conn?"Scheduling · applies immediately":"Scheduling · settings for the next game";
            Color c = v.Warn ? Color.Firebrick : Color.DimGray;
            if (lblHotkey.ForeColor != c) lblHotkey.ForeColor = c;
            string hint = modeLocked ? "Mode locked for the benchmark." : conn && v.Usable && !v.OnGpu ? HotkeyHint() : "";
            string text =hint.Length > 0 ? v.Note + "\n" + hint : v.Note;                        // (no keys to point to while nothing can be switched)
            if(adaptiveSupported && PlusMode(v.Selected)) {
                if(BudgetBench()) text += "\nGoo preset: Maximum particles (benchmark).";
                else if(!adaptiveOn) text += "\nGoo preset: Maximum particles.";
                else text += blk == null ? "\nAdaptive " + BudgetFps() + " FPS: goo detail rises toward 200% with spare frame time; oldest goo retires under load." :
                    string.Format("\nAdaptive {3} FPS: goo detail {0:0}% (standard 100%), pool limit {1:N0}; retired early {2:N0}.",
                        blk.F(Off.AdaptiveQuality)*100, blk.I(Off.AdaptiveLimit), (uint)blk.I(Off.AdaptiveRemoved), BudgetFps());
            }
            if (PlusMode(v.Selected) && ClothBudgetGame()) text = text.Replace("60 FPS target", BudgetFixed() > 0 ? "fixed" + (BudgetBench() ? " for the benchmark" : "") : BudgetFps() + " FPS target");
            if (text == modeNote) return;
            if (ModeView.OnlyNumbersChanged(modeNote, text) && unchecked(Environment.TickCount - modeNoteTick) < 1000) return;     // (the bridge's timings: at most once a second)
            modeNote = text; modeNoteTick = Environment.TickCount; lblHotkey.Text = MonitorModeText(text);
            tips.SetToolTip(lblHotkey, text);
            if (!compact && !layingOut && leftPane != null && IsHandleCreated && PhysSig() != physSig) LayoutUi();       // the note may need more or fewer lines
        }

        // ---------------------------------------------------------------- in-game overlay switch
        // The switch and the loader share ParCtl.overlay_mode (the in-game hotkey F8 writes it too); overlay_status says whether the overlay can work in this game.
        void SetOverlay(bool on)
        {
            int m = !on ? OverlayConfig.Off : chkOverlayFull.Checked ? OverlayConfig.Full : OverlayConfig.Simple;
            if (demo) demoOverlayMode = m; else if(blk==null)waitingOverlay=m; else Write(Off.OverlayMode, m);
            UpdateOverlayUi();
            RequestSave();
        }
        // The picker moved the card (every step of a drag): into the control block, where the loader reads it on the game's next frame.  It sits there as one word, so the loader never sees half a move.
        void SetOverlayPosition(int x, int y)
        {
            if (blk == null && !demo) { waitingX=x; waitingY=y; UpdateOverlayUi(); RequestSave(); return; }
            if (demo) { demoOverlayPosX = x; demoOverlayPosY = y; demoOverlayPosWord = -1; }
            else Write(Off.OverlayPos, unchecked((int)OvlPos.Pack(x, y)));
            UpdateOverlayUi();
        }
        void ToggleOverlay()
        {
            UpdateOverlayUi();
            if(ovlView.Usable)SetOverlay(!chkOverlay.Checked);
        }
        void ToggleFullOverlay()
        {
            UpdateOverlayUi();
            if (!ovlView.Usable) return;
            int mode = demo ? demoOverlayMode : blk!=null?blk.I(Off.OverlayMode):waitingOverlay;
            if (mode == OverlayConfig.Off) return;
            int next = mode == OverlayConfig.Full ? OverlayConfig.Simple : OverlayConfig.Full;
            if (demo) demoOverlayMode = next; else if(blk==null)waitingOverlay=next; else Write(Off.OverlayMode, next);
            UpdateOverlayUi();
            RequestSave();
        }

        // Shows the state the control block has now (or the demo's): check box, whether it can be used, and the hint.  Cheap enough for every refresh.
        void UpdateOverlayUi()
        {
            int mode, status, fst, fr;
            if (blk != null) { mode = blk.I(Off.OverlayMode); status = blk.I(Off.OverlayStatus); fst = blk.I(Off.FpsState); fr = blk.I(Off.FramesTotal); }
            else if (demo) { mode = demoOverlayMode; status = demoOverlayStatus >= 0 ? demoOverlayStatus : (OvlStatus.Supported | (demoOverlayMode != 0 ? OvlStatus.Active : OvlStatus.Waiting)); fst = 1; fr = 1000; }
            else { mode = waitingOverlay; status = OvlStatus.Supported; fst = 1; fr = 0; }
            var v = OverlayView.From(true, mode, status, fst, fr); ovlView = v;
            if(shortcutEditor!=null) {
                string keys="";
                if((fst&16)==0)for(int i=2;i<4;i++)if(shortcutEditor.Settings.IsEnabled(i))keys+=" "+ShortcutSettings.KeyText(shortcutEditor.Settings.Values[i])+(i==2?" toggles the overlay.":" toggles full details.");
                v.Hint=v.Hint.Replace(" F8 toggles the overlay; F7 toggles full details.",keys);
                v.Tip=v.Tip.Replace(" F8 toggles the overlay; F7 toggles full details.",keys);
            }
            if (chkOverlay.Enabled != v.Usable) chkOverlay.Enabled = v.Usable;
            if (chkOverlay.Checked != v.On) { populating = true; chkOverlay.Checked = v.On; populating = false; }
            bool fullUsable = v.Usable && v.On;                                     // while off the box keeps what was picked last: switching on brings that kind back
            if (chkOverlayFull.Enabled != fullUsable) chkOverlayFull.Enabled = fullUsable;
            if (v.On && chkOverlayFull.Checked != v.Full) { populating = true; chkOverlayFull.Checked = v.Full; populating = false; }
            string hint=WaitingForGame?"":v.Hint;
            string displayHint = hint;
            bool hintChanged = lblOverlay.Text != displayHint;
            if (hintChanged) { lblOverlay.Text = displayHint; tips.SetToolTip(lblOverlay, hint); }
            Color hc = v.Warn ? Color.Firebrick : Color.DimGray;
            if (lblOverlay.ForeColor != hc) lblOverlay.ForeColor = hc;
            // where the card sits: the block's word (the loader's own at the start, then whoever moved it last - this picker, the in-game key), or the demo's
            uint posWord = blk != null ? unchecked((uint)blk.I(Off.OverlayPos)) : demo ? (demoOverlayPosWord >= 0 ? (uint)demoOverlayPosWord : OvlPos.Pack(demoOverlayPosX, demoOverlayPosY)) : OvlPos.Pack(waitingX,waitingY);
            var pv = OvlPosView.From(true, v.Usable, posWord); ovlPosView = pv;
            if (blk != null) {
                bool changed = v.Usable && waitingOverlay != mode || pv.Usable && (waitingX != pv.X || waitingY != pv.Y);
                if (v.Usable) waitingOverlay = mode;
                if (pv.Usable) { waitingX = pv.X; waitingY = pv.Y; }
                if(changed)RequestSave();
            }
            pickOverlay.SetState(pv.X, pv.Y, pv.Usable, chkOverlayFull.Checked);
            pickOverlay.OverlayOn=v.On;
            lblOverlayPos.ForeColor=v.On?Color.DimGray:Color.Gray;
            bool posCaptionChanged = lblOverlayPos.Text != pv.Caption;
            if (posCaptionChanged) lblOverlayPos.Text = pv.Caption;
            if (ovlTip != v.Tip)
            {
                ovlTip = v.Tip; tips.SetToolTip(chkOverlay, v.Tip); tips.SetToolTip(chkOverlayFull, "Add mode details, the thread team, CPU bars and recent physics steps to the in-game overlay.");
                string keyNote = shortcutEditor!=null && shortcutEditor.Settings.IsEnabled(5) && (fst&16)==0 ? "\n"+ShortcutSettings.KeyText(shortcutEditor.Settings.Values[5])+" cycles through the edge positions." : "";
                string posTip = "Choose where the overlay sits on the game's screen.\n\nDrag the card or click anywhere. It snaps to the edges and centre; hold Shift to place it freely.\nThe eight dots mark the corners and edge centres.\n\nArrow keys: move in 5% steps when the preview has focus." + keyNote;
                tips.SetToolTip(pickOverlay, posTip); tips.SetToolTip(lblOverlayPos, posTip);
            }
            bool show = !compact || v.Usable;                                       // the compact window has no room for the reason: the switch is simply not there while it cannot be used
            if (chkOverlay.Visible != show) chkOverlay.Visible = show;
            if ((hintChanged || posCaptionChanged) && !compact && !layingOut && leftPane != null && IsHandleCreated && PhysSig() != physSig) LayoutUi();       // the hint may need more or fewer lines
        }
        string ovlTip = "";

        int LogicalProcessors { get { int hw=blk!=null?blk.I(Off.HwThreads):0;return hw>0?hw:demo?16:Environment.ProcessorCount; } }
        int ThreadLimit { get { return Math.Max(2,Math.Min(32,LogicalProcessors)); } }
        void UpdateThreadLabel()
        {
            // Keep waiting, restored profiles and disconnected games within the same CPU limit.
            if(trkThreads.Maximum!=ThreadLimit) {
                bool wasPopulating=populating;populating=true;
                trkThreads.Maximum=ThreadLimit;populating=wasPopulating;
            }
            int hw = LogicalProcessors;
            lblThreads.Text = string.Format(shortText ? "{0} threads  /  {1} logical" : "{0} threads  /  {1} logical processors", trkThreads.Value, hw);
            lblHint.Text = "Physics worker threads. Default budget is recommended; allocating too many threads may starve the game engine.";
        }

        // The connected game was started by a test scene or benchmark: one the panel runs, or any scene launcher run (its loader folder then holds
        // unhobblex_scene_run.txt, see tools/SceneDisplay.ps1). Its mode and threads are the run's, not the player's, and the launcher puts the game's
        // own files back when it closes, so this connection never writes the startup defaults; a save after that restore would replace them.
        bool sceneSession;
        internal const string SceneRunMarker = "unhobblex_scene_run.txt";
        bool SceneRunActive { get { return (scenesView != null && scenesView.IsBusy) || (benchmarksView != null && benchmarksView.IsBusy); } }
        static bool SceneRunMarked(Block b) { try { string dir = b.Dir(); return dir.Length > 0 && File.Exists(Path.Combine(dir, SceneRunMarker)); } catch { return false; } }

        void SaveGameDefaults()
        {
            if (sceneSession) return;
            string dir = blk != null ? blk.Dir() : "";
            if (dir.Length == 0)return;
            // With GPU PhysX the loader switches the CPU hooks off by itself. That is not the player's choice, so the file keeps its on/off state.
            if (!Processor.OnGpu(blk.I(Off.PhysXProcessor))) {
                string txt = blk.I(Off.Enabled)!=0 ? string.Format("{0} {1}", trkThreads.Value, chkLog.Checked ? 1 : 0) : "0";
                string path=Path.Combine(dir,"physx_par.txt");
                if(!File.Exists(path) || File.ReadAllText(path)!=txt)File.WriteAllText(path,txt);
            }
            if (ovlView.Usable) {
                string where=ovlPosView.Usable?OvlPos.FileWords(pickOverlay.X,pickOverlay.Y):null;
                string error=OverlayConfig.Save(dir,waitingOverlay,where);
                if(error!=null)throw new IOException(error);
            }
        }

        // ---------------------------------------------------------------- hotkey
        void RegisterKey()
        {
            RegisterFKeys();
            UpdateMode();
        }
        void RegisterFKeys()
        {
            RegisterShortcuts();
        }
        protected override void OnKeyDown(KeyEventArgs e)              // F5/F6 while this window has focus (also when the global keys are off or taken)
        {
            if(shortcutEditor!=null && !shortcutEditor.Capturing && chkFKeys.Checked)for(int i=0;i<6;i++) {
                int v=shortcutEditor.Settings.Values[i], pressed=(int)e.KeyCode|(e.Alt?0x100:0)|(e.Control?0x200:0)|(e.Shift?0x400:0);
                if(!shortcutRegistered[i] && shortcutEditor.Settings.IsEnabled(i) && (v&0x7ff)==pressed){PerformShortcut(i);e.Handled=true;e.SuppressKeyPress=true;break;}
            }
            base.OnKeyDown(e);
        }
        protected override void OnHandleCreated(EventArgs e) { base.OnHandleCreated(e); RegisterKey(); }
        protected override void OnFormClosed(FormClosedEventArgs e) { FlushSettings(); timer.Stop(); ReleaseShortcuts(); if(blk!=null)blk.Dispose(); blk=null; base.OnFormClosed(e); }
        protected override void Dispose(bool disposing)
        {
            if (disposing) { ReleaseShortcuts(); FlushSettings(); settingsReady=false; saveTimer.Dispose(); startupDiscovery.Dispose(); if(resizeLayout!=null)resizeLayout.Dispose(); timer.Dispose(); tips.Dispose(); if (blk != null) blk.Dispose(); }
            base.Dispose(disposing);
        }
        protected override void WndProc(ref Message m)
        {
            if (m.Msg == 0x0312)
            {
                int id = m.WParam.ToInt32();
                if(shortcutEditor!=null && !shortcutEditor.Capturing && chkFKeys.Checked)
                    for(int i=0;i<6;i++)if(id==shortcutIds[i] && shortcutRegistered[i] && shortcutEditor.Settings.IsEnabled(i)) {
                        bool native=GameHandlesHotkeys();
                        if(i==2)native=native && (blk.I(Off.FpsState)&32)!=0;
                        if(i==3)native=native && (blk.I(Off.FpsState)&64)!=0;
                        if(!native)PerformShortcut(i);
                        break;
                    }
            }
            base.WndProc(ref m);
        }

        // ---------------------------------------------------------------- refresh
        void Tick()
        {
            // CPU sampling, process discovery and chart formatting compete with
            // the modal sizing loop. Resume on the next tick after release.
            if (interactiveResize) return;
            UpdateCores();
            if (demo) { DemoTick(); return; }
            if (blk != null)
            {
                bool alive = false;
                try { using (var p = Process.GetProcessById(blk.Pid)) alive = !p.HasExited; } catch (Exception) { }
                if (!alive) { Disconnect(); }
            }
            if (blk == null) { lblStatus.Text = shortText ? "Waiting for game" : "Waiting for a supported game"; lblStatus.ForeColor = Color.DimGray; compactInfo.Text = "Start a game with the patched loader"; ClearLive(); Connect(); return; }
            RefreshLive(blk);
        }

        // The "Effects:" row: empty for a game or loader that does not say who simulates its effects.
        void ShowEffects(string text, OwnFx.Tone tone)
        {
            lblEffects.Text = text ?? "";
            lblEffects.ForeColor = tone == OwnFx.Tone.Good ? Color.FromArgb(30, 120, 60) : tone == OwnFx.Tone.Warn ? Color.FromArgb(170, 95, 0) : tone == OwnFx.Tone.Bad ? Color.Firebrick : lblLast.ForeColor;
        }

        void ClearLive()
        {
            leftContent.Controls["liveHead"].Text="PHYSICS · waiting for a game";
            lblEffects.Text = lblLast.Text = lblTimes.Text = lblAvg.Text = lblEff.Text = lblCalls.Text = lblFluids.Text = "";
            stepChart.Ms = new float[0]; stepChart.Flags = new int[0]; stepChart.Invalidate();
            UpdateOverlayUi();
            fpsPanel.S = new FpsStats(); fpsPanel.Note = "Waiting for the game to start rendering."; fpsPanel.Invalidate(); hobble.Fps = double.NaN; fpsChart.Fps = new float[0]; fpsChart.Note = "Start a game to see frame-rate history."; fpsChart.Invalidate(); lblFpsSrc.Text = "";
            if (!compact && PhysSig() != physSig) LayoutUi();
        }

        // friendly name from the process (the 2.8.3 hook serves several games, so the core id alone is not enough)
        static string GameName(Block b)
        {
            string f = FriendlyGameName(b.Name);
            if (f != null) return f;
            if (b.I(Off.Game) == 3) return "PhysX 2.8.1 game";
            return b.I(Off.Game) == 2 ? "Borderlands 2" : (b.I(Off.Game) == 1 ? "PhysX 2.8.3 game" : "unknown core");
        }
        static string FriendlyGameName(string process)
        {
            string n = (process ?? "").ToLowerInvariant();
            if (n.StartsWith("borderlands2")) return "Borderlands 2";
            if (n.StartsWith("borderlandspresequel")) return "Borderlands: The Pre-Sequel";
            if (n.StartsWith("metro2033")) return "Metro 2033";
            if (n.StartsWith("metroll")) return "Metro: Last Light";
            if (n.StartsWith("shippingpc-bmgame")) return "Batman: Arkham Asylum";
            if (n.StartsWith("batmanac")) return "Batman: Arkham City";
            if (n.StartsWith("thebureau")) return "The Bureau: XCOM Declassified";
            if (n.StartsWith("mafia2")) return "Mafia II";
            if (n.StartsWith("mirrorsedge")) return "Mirror's Edge";
            if (n.StartsWith("cryostasis")) return "Cryostasis";
            if (n.StartsWith("alicemadnessreturns")) return "Alice: Madness Returns";
            return null;
        }

        void RefreshLive(Block b)
        {
            leftContent.Controls["liveHead"].Text="PHYSICS / fluid collision";
            string game = GameName(b);
            if (b.I(Off.HookOk) == 0 && !Processor.OnGpu(b.I(Off.PhysXProcessor))) { lblStatus.Text = shortText ? game + " · hook unavailable" : game + ": PhysX core not recognised (see physx_loader.log)"; lblStatus.ForeColor = Color.Firebrick; }
            else { lblStatus.Text = shortText ? game + " · connected" : "Connected · " + game + "  /  PID " + b.Pid; lblStatus.ForeColor = Color.FromArgb(30, 120, 60); }
            UpdateMode();
            int processor = b.I(Off.PhysXProcessor);
            if (Processor.IsKnown(processor))
                lblStatus.Text += Processor.OnGpu(processor) ? (shortText ? " · PhysX: GPU" : "  ·  " + GpuNotice.ChipText(gpuName)) : (shortText ? " · CPU PhysX" : "  ·  PhysX on the CPU");
            int threads = Math.Max(2, Math.Min(trkThreads.Maximum, b.I(Off.Threads)));
            if (threads != trkThreads.Value) { populating = true; trkThreads.Value = threads; populating = false; }      // show what the game runs; only the slider itself changes the saved count
            compactInfo.Text = GpuView ? "PhysX on the graphics card  ·  CPU threads off" : string.Format("{0} threads  ·  PhysX {1:0.00} ms / step", threads, b.F(Off.LastWall));
            UpdateOverlayUi();

            // Only read/build the physics chart and detailed strings when they can be seen.
            if (!compact && WindowState != FormWindowState.Minimized)
            {
                {
                    OwnFx.Tone tone;
                    string fx = OwnFx.Line(b.I(Off.OwnFxSchema), b.I(Off.OwnFxState), b.I(Off.OwnFxOurs), b.I(Off.OwnFxOursParticles), b.I(Off.OwnFxHanded), b.I(Off.OwnFxHandedParticles), b.I(Off.OwnFxOutside), b.I(Off.OwnFxOutsideParticles),
                        b.I(Off.OwnFxAlways), b.I(Off.OwnFxMoving), b.I(Off.Enabled) != 0 && b.I(Off.EffectsMode) == 1, out tone);
                    ShowEffects(fx, tone);
                }
                lblLast.Text = string.Format("Last parallel step: {0} {4}, {1} particles → {2} tasks, {3} helper threads", b.I(Off.LastPackets), b.I(Off.LastParticles), b.I(Off.LastTasks), b.I(Off.LastWoken), b.I(Off.LastKind) == 1 ? "cloths" : "packets");
                float work = b.F(Off.LastWork), wall = b.F(Off.LastWall);
                lblTimes.Text = string.Format("That step: {0:0.00} ms of work finished in {1:0.00} ms", work, wall);
                lblEff.Text = string.Format("Thread efficiency {0:0}%   (busiest thread: {1:0.00} ms)", b.F(Off.AvgEff), b.F(Off.LastMaxThr));
                lblCalls.Text = string.Format("Steps: {0} parallel, {1} light (serial), {2} with hook off, {3} serial because the pool was busy", (uint)b.I(Off.CallsPar), (uint)b.I(Off.CallsSmall), (uint)b.I(Off.CallsOff), (uint)b.I(Off.CallsBusy)) + (b.I(Off.Game) == 3 ? string.Format("\nLight steps: {0} single cloth, {1} below threshold, {4} not scaling, {2} unsupported  ·  {3} parallel steps shared the workers", (uint)b.I(Off.ClothSingle), (uint)b.I(Off.ClothBelow), (uint)b.I(Off.ClothUnsup), (uint)b.I(Off.ClothShared), (uint)b.I(Off.ClothNoScale)) : "");
                lblFluids.Text = b.I(Off.Game) == 2
                    ? string.Format("Fluids created by the game: {0} no-interaction, {1} SPH, {2} other ({3} flagged hardware)", b.I(Off.FluidsNopi), b.I(Off.FluidsSph), b.I(Off.FluidsOther), b.I(Off.FluidsHw))
                    : "";
                // step history: PhysX's ring and the unified core's, in the order the steps happened (the core's newest slots may be half written, so they are left out, as the overlay does)
                uint total = (uint)b.I(Off.HistTotal), ownTotal = b.I(Off.OwnFxSchema) == 1 ? (uint)b.I(Off.OwnFxStepsTotal) : 0;
                int n = (int)Math.Min(total, (uint)Off.HistN), nOwn = (int)Math.Min(ownTotal, (uint)Off.OwnFxStepsN - 8);
                if (n + nOwn > 0)
                {
                    float[] ms; int[] fl;
                    OwnFx.MergeSteps(b.Bytes(Off.Hist, Off.HistN * 8), total, Off.HistN, n, nOwn > 0 ? b.Bytes(Off.OwnFxSteps, Off.OwnFxStepsN * 8) : null, ownTotal, Off.OwnFxStepsN, nOwn, 400, out ms, out fl);
                    stepChart.Ms = ms; stepChart.Flags = fl; stepChart.Invalidate();
                    lblAvg.Text = WindowStats(ms, fl);
                }
            }
            if (!compact && PhysSig() != physSig) LayoutUi();
            // frames
            uint ft = (uint)b.I(Off.FramesTotal);
            if (!haveLast || ft < lastTotal) { lastTotal = ft > (uint)Off.FramesN ? ft - (uint)Off.FramesN : 0; haveLast = true; }   // on connect: pick up the frames the loader already buffered
            uint nNew = ft - lastTotal; if (nNew > Off.FramesN) nNew = Off.FramesN;
            if (nNew > 0)
            {
                var raw = b.Bytes(Off.Frames, Off.FramesN * 12);
                for (uint k = ft - nNew; k != ft; k++)
                {
                    int idx = (int)(k % (uint)Off.FramesN) * 12;
                    frames.Add(BitConverter.ToUInt32(raw, idx + 4), BitConverter.ToSingle(raw, idx), (BitConverter.ToUInt32(raw, idx + 8) & 1) != 0);
                }
            }
            lastTotal = ft;
            // Continue collecting frames when minimized; defer statistics, chart arrays and painting.
            if (WindowState == FormWindowState.Minimized) return;
            string note = "";
            int fst = b.I(Off.FpsState);
            if ((fst & 4) != 0 && (fst & 3) == 0) note = "The frame counter could not be installed on this system (see physx_loader.log). Everything else works.";
            else if (frames.T.Count == 0) note = "Waiting for frames ... the counter starts about 8 s after the game's PhysX started and needs the game to be rendering.";
            lblFpsSrc.Text = (fst & 1) != 0 ? "counted via Direct3D 9" : ((fst & 2) != 0 ? "counted via DXGI (Direct3D 10/11)" : "");
            UpdateFps((long)(uint)b.I(Off.ClockMs), note);
            if (!compact) UpdateHobble(b);
        }

        // The hobble meter shows the physics load (cargo = PhysX work per frame, one-thread equivalent), the strength (threads) and the measured
        // share of each frame the physics really takes. Nothing here is an FPS projection.
        void UpdateHobble(Block b)
        {
            long now = Environment.TickCount, parCalls=(uint)b.I(Off.CallsPar), smallCalls=(uint)b.I(Off.CallsSmall), offCalls=(uint)b.I(Off.CallsOff), fr=(uint)b.I(Off.FramesTotal);
            bool en=b.I(Off.Enabled)!=0;
            if(rate.Count>0 && rate.Peek()[5]!=(en?1:0))rate.Clear();
            rate.Enqueue(new long[] { now, parCalls, smallCalls, offCalls, fr, en?1:0 });
            while (rate.Count > 1 && now - rate.Peek()[0] > 3000) rate.Dequeue();
            var o=rate.Peek(); double dFr=fr-o[4], dp=parCalls-o[1], ds=smallCalls-o[2], dOff=offCalls-o[3];
            double par=b.F(Off.AvgPar), small=b.F(Off.AvgSmall), off=b.F(Off.AvgOff), sp=Math.Max(1.0,b.F(Off.AvgSpeedup));
            double serial=ds*small+dOff*off;
            double wall=dFr>0?(dp*par+serial)/dFr:0, work=dFr>0?(dp*par*sp+serial)/dFr:0;
            hobble.OnGpu=modeView.OnGpu; if(fpsChart.Gpu!=modeView.OnGpu){fpsChart.Gpu=modeView.OnGpu;fpsChart.Invalidate();} hobble.On=en && !hobble.OnGpu; hobble.Threads=hobble.On?Math.Max(2,trkThreads.Value):1;
            hobble.Fps=fpsPanel.S.Any?fpsPanel.S.Now:double.NaN;
            double frameMs=fpsPanel.S.FrameMs;
            bool known=dFr>0 && dp>=0 && ds>=0 && dOff>=0 && (dp==0 || par>0) && (ds==0 || small>0) && (dOff==0 || off>0) && !double.IsNaN(work) && !double.IsInfinity(work);
            if(frameMs<=0 || !known || work<=0) { hobble.HasPhysics=false; hobble.Load=known && frameMs>0?0:-1; hobble.Share=0; hobble.Speedup=1; return; }
            hobble.HasPhysics=true; hobble.Load=work; hobble.Share=Math.Min(0.95,wall/frameMs); hobble.Speedup=work/Math.Max(wall,1e-6);
            // the threads that really pulled: the helpers woken for the last parallel step plus the game's own thread, when the parallel steps are most of the physics time
        }

        void UpdateFps(long nowMs, string note)
        {
            int W = WindowSeconds();
            if (frames.T.Count > 0 && nowMs < frames.T[frames.T.Count - 1]) nowMs = frames.T[frames.T.Count - 1];
            var st = FpsStats.Compute(frames, nowMs, W);
            fpsPanel.S = st; fpsPanel.Note = note; fpsPanel.Window = W; fpsPanel.Invalidate();
            if (compact) return;
            if (frames.T.Count < 2) { fpsChart.Fps = new float[0]; fpsChart.Note = note.Length > 0 ? note : "Collecting frames ..."; fpsChart.Window = W; fpsChart.Invalidate(); return; }
            int pts = Math.Max(60, Math.Min(600, fpsChart.Width - 44));
            var fps = new float[pts]; var on = new byte[pts];
            double half = 500.0;                                                  // 1 s smoothing window
            for (int i = 0; i < pts; i++)
            {
                double t = nowMs - W * 1000.0 + (double)i / (pts - 1) * W * 1000.0;
                if (t < frames.T[0]) { fps[i] = float.NaN; on[i] = 1; continue; }              // before the first recorded frame
                double lo = t - half, hi = Math.Min(t + half, (double)nowMs); if (hi - lo < 300) lo = hi - 300;   // never look past "now"
                int a = frames.LowerBound((long)lo), c = frames.LowerBound((long)hi);
                fps[i] = (float)((c - a) * 1000.0 / (hi - lo));
                int near = Math.Min(frames.T.Count - 1, Math.Max(0, frames.LowerBound((long)t)));
                on[i] = frames.On[near];
            }
            fpsChart.Fps = fps; fpsChart.On = on; fpsChart.Window = W; fpsChart.Note = ""; fpsChart.Invalidate();
        }

        static string WindowStats(float[] ms, int[] fl)
        {
            double[] sum = new double[5]; double[] max = new double[5]; int[] cnt = new int[5];      // 1..3: PhysX's steps by flag, 4: the unified core's
            for (int i = 0; i < ms.Length; i++) { int k = fl[i] == OwnFx.StepUnified ? 4 : fl[i] & 3; sum[k] += ms[i]; cnt[k]++; if (ms[i] > max[k]) max[k] = ms[i]; }
            Func<int, string> one = delegate (int k) { return cnt[k] == 0 ? "-" : string.Format("avg {0:0.00}, worst {1:0.0} ms", sum[k] / cnt[k], max[k]); };
            return string.Format("Last {0} steps:\n  hook ON: {1}    |    hook OFF: {2}", ms.Length, one(1), one(3)) + (cnt[4] == 0 ? "" : "\n  unified core (purple bars): " + one(4));
        }

        // ---------------------------------------------------------------- demo (layout preview)
        void DemoTick()
        {
            demoTick++;
            lblStatus.Text = shortText ? "Preview · demo data" : "Preview · demo data / no game connected"; lblStatus.ForeColor = Color.DimGray;
            if (demoTick == 1)
            {
                UpdateMode(); UpdateThreadLabel(); LayoutBelow();
                // synthetic frame history: 70 s, hook switched off between 45 s and 58 s
                double t = 0; uint now = 0;
                while (demoFps != 0 && t < 70000) { bool off = t > 45000 && t < 58000; double fps = (off ? 92 : 141) + 18 * Math.Sin(t / 2300.0) + (rnd.NextDouble() - 0.5) * 10; if (t > 20000 && t < 21500) fps *= 0.55; double ms = 1000.0 / fps; t += ms; frames.Add((uint)t, (float)ms, !off); now = (uint)t; }
                demoNow = now;
            }
            UpdateOverlayUi();
            UpdateMode();                                                       // (what --game, --bridge and --mode set, and what a click changed)
            compactInfo.Text = GpuView ? "PhysX on the graphics card  ·  CPU threads off" : "8 threads  ·  PhysX 3.51 ms / step";
            lblFpsSrc.Text = "counted via Direct3D 9";
            { OwnFx.Tone tone = OwnFx.Tone.Plain; string fx = demoOwnFx == null ? null : OwnFx.Line(1, demoOwnFx[0], demoOwnFx[1], demoOwnFx[2], demoOwnFx[3], demoOwnFx[4], demoOwnFx[5], demoOwnFx[6], demoOwnFx[7], demoOwnFx[8], demoPhys == PhysMode.Enhanced || demoPhys == PhysMode.ProMax, out tone); ShowEffects(fx, tone); }
            lblLast.Text = "Last parallel step: 185 packets, 4729 particles → 201 tasks, 7 helper threads";
            lblTimes.Text = "That step: 23.16 ms of work finished in 3.51 ms";
            lblAvg.Text = "Last 400 steps:\n  hook ON: avg 0.78, worst 3.5 ms    |    hook OFF: avg 5.21, worst 23.2 ms";
            lblEff.Text = "Thread efficiency 74%   (busiest thread: 3.40 ms)";
            lblCalls.Text = "Steps: 10694 parallel, 167 light (serial), 0 with hook off, 0 serial because the pool was busy";
            lblFluids.Text = "Fluids created by the game: 11 no-interaction, 0 SPH, 0 other (0 flagged hardware)";
            int n = 400; var ms2 = new float[n]; var fl = new int[n];
            for (int i = 0; i < n; i++) { bool offp = i > 150 && i < 230; double burst = Math.Max(0, Math.Sin(i / 23.0)) * (offp ? 14 : 2.6); ms2[i] = (float)(0.2 + burst + rnd.NextDouble() * 0.5); fl[i] = offp ? 3 : (ms2[i] < 0.25f ? 2 : 1); }
            if (demoOwnFx != null && (demoOwnFx[0] & (OwnFx.Armed | OwnFx.Stopped)) == OwnFx.Armed && demoOwnFx[1] > 0 && (demoPhys == PhysMode.Enhanced || demoPhys == PhysMode.ProMax))
            {                                                                   // (--ownfx with effects on the unified core: its steps, alone or among PhysX's when some effects are PhysX's)
                bool mixed = demoOwnFx[3] + demoOwnFx[5] > 0;
                for (int i = 0; i < n; i++) if (!mixed || i % 2 == 0) { fl[i] = OwnFx.StepUnified; ms2[i] = (float)(0.9 + 1.4 * Math.Max(0, Math.Sin(i / 31.0)) + (i % 19 == 0 ? 2.2 : 0) + rnd.NextDouble() * 0.4); } else fl[i] = 1;
                lblAvg.Text = WindowStats(ms2, fl);
            }
            stepChart.Ms = ms2; stepChart.Flags = fl; stepChart.Invalidate();
            UpdateFps(demoNow, demoFps == 0 ? "Waiting for frames ... the counter starts about 8 s after the game's PhysX started and needs the game to be rendering." : "");     // (--fps 0: no frame data yet)
            if (!compact && PhysSig() != physSig) LayoutUi();
            hobble.OnGpu = modeView.OnGpu; fpsChart.Gpu = modeView.OnGpu; hobble.On = HookOn; hobble.Fps = demoFps == 0 ? double.NaN : (demoFps > 0 ? demoFps : 60); hobble.HasPhysics = demoLoad >= 0 && !hobble.OnGpu;
            hobble.Threads = HookOn ? 8 : 1; hobble.Load = Math.Max(0, demoLoad); hobble.Speedup = HookOn ? 5.9 : 1;
            hobble.Share = demoShare >= 0 ? demoShare : (HookOn ? 0.1 : 0.4) * demoLoad / 7.0;
        }
        public int[] demoOwnFx;                                                  // demo only (--ownfx): state, ours, particles, handed, particles, outside, particles, always, moving
        uint demoNow; public double demoFps = -1, demoLoad = 7, demoShare = -1;
    }

    static class Program
    {
        static System.Threading.Mutex startupGate;
        static bool ownsStartupGate;
        static void ReleaseStartupGate()
        {
            if (ownsStartupGate) { ownsStartupGate=false; startupGate.ReleaseMutex(); }
        }
        // A demo flag's value must be one of `allowed` (a typo is an error, not a silent default).
        static string Choice(string flag, string value, params string[] allowed)
        {
            if (Array.IndexOf(allowed, value) < 0) throw new ArgumentException(flag + " takes " + string.Join(", ", allowed) + " (got '" + value + "')");
            return value;
        }

        [STAThread]
        static void Main(string[] args)
        {
            Application.EnableVisualStyles(); Application.SetCompatibleTextRenderingDefault(false);
            // Previews are intentionally independent of the user's running panel.
            if (Array.IndexOf(args,"--demo") >= 0 || Array.IndexOf(args,"--shot") >= 0) { RunPanel(args); return; }
            using (startupGate = new System.Threading.Mutex(false,@"Local\UnhobbleX.PanelStartup"))
            {
                try {
                    try { ownsStartupGate=startupGate.WaitOne(10000); }
                    catch (System.Threading.AbandonedMutexException) { ownsStartupGate=true; }
                    if (!ownsStartupGate) { MessageBox.Show("Another control panel is starting. Try opening it again shortly.","UnhobbleX"); Environment.ExitCode=1; return; }
                    if (!LaunchGuard.Prepare()) { Environment.ExitCode=1; return; }
                    if (Array.IndexOf(args,"--prepare-launch") >= 0) return;
                    if (!DataFolder.CheckAtStartup()) { Environment.ExitCode=1; return; }
                    RunPanel(args);
                }
                finally { ReleaseStartupGate(); }
            }
        }
        static void RunPanel(string[] args)
        {
            bool demo = Array.IndexOf(args, "--demo") >= 0; string shot = null;
            int si = Array.IndexOf(args, "--shot"); if (si >= 0 && si + 1 < args.Length) shot = args[si + 1];
            var f = new MainForm(demo, Array.IndexOf(args, "--off") >= 0);
            f.Shown += delegate { ReleaseStartupGate(); };
            if (Array.IndexOf(args, "--adv") >= 0) f.OpenAdvanced();
            if(Array.IndexOf(args,"--mini-game")>=0)f.ShowMiniGame();
            bool games = Array.IndexOf(args, "--games") >= 0; f.OpenGamesAtStart = games && shot == null;
            if (games && shot != null) f.Shown += delegate { f.ShowGames(); };
            if (Array.IndexOf(args, "--scenes") >= 0) { f.OpenScenesAtStart = true; f.Shown += delegate { f.ShowScenes(); }; }
            int sceneArg = Array.IndexOf(args, "--scene");
            bool launchScene = false;
            if (sceneArg < 0) { sceneArg = Array.IndexOf(args, "--launch-scene"); launchScene = sceneArg >= 0; }
            if (sceneArg >= 0 && sceneArg + 2 < args.Length)
            {
                f.OpenScenesAtStart = true;
                string gameId = args[sceneArg + 1], sceneId = args[sceneArg + 2];
                f.Shown += delegate { f.SelectScene(gameId, sceneId, launchScene && shot == null); };
            }
            int fi = Array.IndexOf(args, "--fps"); if (fi >= 0 && fi + 1 < args.Length) f.demoFps = double.Parse(args[fi + 1], System.Globalization.CultureInfo.InvariantCulture);
            int li = Array.IndexOf(args, "--load"); if (li >= 0 && li + 1 < args.Length) f.demoLoad = double.Parse(args[li + 1], System.Globalization.CultureInfo.InvariantCulture);      // PhysX ms per frame; -1 = idle
            int hi = Array.IndexOf(args, "--share"); if (hi >= 0 && hi + 1 < args.Length) f.demoShare = double.Parse(args[hi + 1], System.Globalization.CultureInfo.InvariantCulture);   // share of the frame
            int oi = Array.IndexOf(args, "--ovl"); if (oi >= 0 && oi + 1 < args.Length) f.demoOverlayMode = args[oi + 1] == "full" ? 2 : args[oi + 1] == "on" ? 1 : 0;                                     // overlay switch in the demo
            int osi = Array.IndexOf(args, "--ovl-status"); if (osi >= 0 && osi + 1 < args.Length) { int code = int.Parse(args[osi + 1]); f.demoOverlayStatus = code == 9 ? 0 : (OvlStatus.Supported | code); }   // what the "loader" reports; 9 = a loader without the overlay
            int opi = Array.IndexOf(args, "--ovl-pos"); if (opi >= 0 && opi + 1 < args.Length) { int px, py; if (OvlPos.TryParse(args[opi + 1], out px, out py)) { f.demoOverlayPosX = px; f.demoOverlayPosY = py; } }   // where the overlay sits: an anchor word or X,Y in percent
            int ofx = Array.IndexOf(args, "--ownfx"); if (ofx >= 0 && ofx + 1 < args.Length) { var parts = args[ofx + 1].Split(','); if (parts.Length == 9) f.demoOwnFx = Array.ConvertAll(parts, int.Parse); }   // the "Effects:" row, as the loader would report it
            int opw = Array.IndexOf(args, "--ovl-pos-word"); if (opw >= 0 && opw + 1 < args.Length) f.demoOverlayPosWord = long.Parse(args[opw + 1]) & 0xFFFFFFFFL;   // the raw word the "loader" reports; 0 = a loader without positions
            int gmi = Array.IndexOf(args, "--game"); if (gmi >= 0 && gmi + 1 < args.Length)           // the demo's pretend game: the modes on offer differ
                switch (Choice("--game", args[gmi + 1], "metro", "arkham", "bl2", "me", "none", "nohook")) { case "bl2": f.demoGame = GameId.Borderlands2; break; case "me": f.demoGame = GameId.MirrorsEdge; break; case "arkham": f.demoGame = GameId.Arkham; break; case "none": f.demoGame = MainForm.DemoNoGame; break; case "nohook": f.demoGame = MainForm.DemoNoHook; break; default: f.demoGame = GameId.Metro; break; }
            int bri = Array.IndexOf(args, "--bridge"); if (bri >= 0 && bri + 1 < args.Length)         // Borderlands 2's SDK bridge
                switch (Choice("--bridge", args[bri + 1], "absent", "ready", "failed")) { case "ready": f.demoEffects = EffectsStatus.Ready; break; case "failed": f.demoEffects = EffectsStatus.Failed; break; default: f.demoEffects = EffectsStatus.Absent; break; }
            int mdi = Array.IndexOf(args, "--mode"); if (mdi >= 0 && mdi + 1 < args.Length)
                switch (Choice("--mode", args[mdi + 1], "off", "exact", "enhanced", "promax", "gpu")) { case "off": f.demoPhys = PhysMode.Off; break; case "enhanced": f.demoPhys = PhysMode.Enhanced; break; case "promax": f.demoPhys = PhysMode.ProMax; break; case "gpu": f.demoPhys = PhysMode.Gpu; f.demoGpu = true; break; default: f.demoPhys = PhysMode.Exact; break; }
            { int adaptive = ModeView.AdaptiveDefault(f.demoGame, f.demoPhys); if (adaptive >= 0) f.demoAdaptive = adaptive == 1; }      // as if the mode had been chosen
            int zi = Array.IndexOf(args, "--size"); if (zi >= 0 && zi + 1 < args.Length) { var wh = args[zi + 1].Split((char)120); f.ClientSize = new Size(int.Parse(wh[0]), int.Parse(wh[1])); }
            if (shot != null)
            {
                f.Show(); for (int i = 0; i < 25; i++) { Application.DoEvents(); System.Threading.Thread.Sleep(100); }
                using (var bmp = new Bitmap(f.Width, f.Height)) { f.DrawToBitmap(bmp, new Rectangle(0, 0, f.Width, f.Height)); bmp.Save(shot, System.Drawing.Imaging.ImageFormat.Png); }
                return;
            }
            try { Application.Run(f); }
            finally { SceneLauncher.RemoveAdminCopy(); }
        }
    }
}
