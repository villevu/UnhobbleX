// Cores.cs - per-logical-processor CPU load for the panel (system-wide, read with NtQuerySystemInformation, no performance counters needed).
using System;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Runtime.InteropServices;
using System.Windows.Forms;

namespace UnhobbleX
{
    internal static class CpuTopology
    {
        [DllImport("kernel32.dll",SetLastError=true)]
        static extern bool GetLogicalProcessorInformationEx(int relationship,IntPtr buffer,ref uint length);
        internal static readonly int PhysicalCores=DetectPhysicalCores();
        internal static int DefaultThreads(int logical,int physical) {
            int preferred=logical==16 && physical==8?12:8;
            return Math.Max(2,Math.Min(preferred,logical));
        }
        internal static int DefaultThreadCount {get {return DefaultThreads(Environment.ProcessorCount,PhysicalCores);}}
        // The thread count a game starts with: the CPU default, except Metro, Cryostasis and Mirror's Edge, which measured best at 12 on any CPU that has them (Installer.DefaultThreads(GameDef)),
        // and Darkest of Days (DarkestOfDaysThreads).
        internal static int DefaultThreadsFor(int game,int logical,int physical) {
            if(game==GameId.Metro || game==GameId.Cryostasis || game==GameId.MirrorsEdge)return Math.Max(2,Math.Min(12,logical));
            if(game==GameId.DarkestOfDays)return DarkestOfDaysThreads(logical,physical);
            return DefaultThreads(logical,physical);
        }
        // Darkest of Days: one thread per physical core up to 8, then 1.5 per core. Measured on a Ryzen 9 5950X (benchmark level, APEX High, 2026-12-21):
        // limited to 4 cores 4 threads 70.8 fps, 6 68.3, 8 65.1; limited to 8 cores 8 threads 103.0, 12 96.9, 16 92.7; all 16 cores 16 threads 113.2,
        // 24 114.9, 32 107.9. The game's own main, APEX and PhysX threads need cores of their own.
        internal static int DarkestOfDaysThreads(int logical,int physical) {
            int cores=physical>0?physical:Math.Max(1,logical/2);
            return Math.Max(2,Math.Min(logical,cores<=8?cores:cores*3/2));
        }
        internal static int DefaultThreadsFor(int game) {return DefaultThreadsFor(game,Environment.ProcessorCount,PhysicalCores);}
        static int DetectPhysicalCores() {
            IntPtr buffer=IntPtr.Zero;
            try {
                uint length=0;GetLogicalProcessorInformationEx(0,IntPtr.Zero,ref length); // RelationProcessorCore
                if(length<32 || length>16*1024*1024)return 0;
                buffer=Marshal.AllocHGlobal((int)length);
                if(!GetLogicalProcessorInformationEx(0,buffer,ref length))return 0;
                int cores=0,logical=0,offset=0;
                while(offset+8<=length) {
                    IntPtr entry=IntPtr.Add(buffer,offset);int relation=Marshal.ReadInt32(entry),size=Marshal.ReadInt32(entry,4);
                    if(size<8 || size>length-offset)return 0;
                    if(relation==0) {
                        if(size<32)return 0;
                        int groups=(ushort)Marshal.ReadInt16(entry,30),stride=IntPtr.Size+8;
                        if(groups==0 || groups>(size-32)/stride)return 0;
                        cores++;
                        for(int i=0;i<groups;i++) {
                            IntPtr maskPointer=IntPtr.Add(entry,32+i*stride);
                            ulong mask=IntPtr.Size==8?unchecked((ulong)Marshal.ReadInt64(maskPointer)):unchecked((uint)Marshal.ReadInt32(maskPointer));
                            while(mask!=0){logical++;mask&=mask-1;}
                        }
                    }
                    offset+=size;
                }
                // Don't mistake a restricted process or partial topology for a full 8-core CPU.
                return offset==length && logical==Environment.ProcessorCount?cores:0;
            } catch(EntryPointNotFoundException) {return 0;} catch(DllNotFoundException) {return 0;}
            finally {if(buffer!=IntPtr.Zero)Marshal.FreeHGlobal(buffer);}
        }
    }

    // Samples SystemProcessorPerformanceInformation; Update() returns the load of every logical processor since the previous call (0..1).
    class CpuSampler
    {
        [DllImport("ntdll.dll")] static extern int NtQuerySystemInformation(int cls, IntPtr buf, int len, out int ret);
        const int Class = 8, Stride = 48;                       // SYSTEM_PROCESSOR_PERFORMANCE_INFORMATION: Idle, Kernel (incl. idle), User, Dpc, Interrupt (5 x 8 bytes) + count, padded to 48
        readonly int n = Environment.ProcessorCount;
        IntPtr buf = IntPtr.Zero; long[] idle, busy; bool have;
        public float[] Load; public float Total; public bool Ok = true;
        public int Count { get { return n; } }

        public CpuSampler() { Load = new float[n]; idle = new long[n]; busy = new long[n]; try { buf = Marshal.AllocHGlobal(Stride * n); } catch (Exception) { Ok = false; } }

        public void Update()
        {
            if (!Ok) return;
            try
            {
                int ret; if (NtQuerySystemInformation(Class, buf, Stride * n, out ret) != 0 || ret < Stride * n) { Ok = false; return; }
                long di = 0, db = 0;
                for (int i = 0; i < n; i++)
                {
                    IntPtr p = IntPtr.Add(buf, i * Stride);
                    long id = Marshal.ReadInt64(p, 0), kern = Marshal.ReadInt64(p, 8), user = Marshal.ReadInt64(p, 16);
                    long total = kern + user;                    // kernel time already contains the idle time
                    if (have)
                    {
                        long t = total - busy[i], d = id - idle[i];
                        float l = t > 0 ? 1f - (float)d / t : Load[i];
                        l = Math.Max(0f, Math.Min(1f, l));
                        Load[i] = Load[i] * 0.35f + l * 0.65f;   // light smoothing so the bars do not flicker
                        di += d; db += t;
                    }
                    idle[i] = id; busy[i] = total;
                }
                if (have && db > 0) Total = Math.Max(0f, Math.Min(1f, 1f - (float)di / db));
                have = true;
            }
            catch (Exception) { Ok = false; }
        }
    }

    // One bar per logical processor, coloured green -> amber -> red with the load; the title row shows the overall load and the number of busy cores.
    class CoresChart : Panel
    {
        public float[] Load = new float[0]; public float Total;
        public CoresChart() { DoubleBuffered = true; ResizeRedraw = true; BackColor = Theme.Bg; }

        static Color Heat(float v)
        {
            Color a = Theme.On, b = Color.FromArgb(235, 190, 70), c = Theme.Off;
            if (v < 0.5f) return Mix(a, b, v / 0.5f);
            return Mix(b, c, (v - 0.5f) / 0.5f);
        }
        static Color Mix(Color a, Color b, float t) { return Color.FromArgb((int)(a.R + (b.R - a.R) * t), (int)(a.G + (b.G - a.G) * t), (int)(a.B + (b.B - a.B) * t)); }

        protected override void OnPaint(PaintEventArgs e)
        {
            var g = e.Graphics; g.TextRenderingHint = System.Drawing.Text.TextRenderingHint.ClearTypeGridFit;
            int w = ClientSize.Width, h = ClientSize.Height; int n = Load.Length;
            using (var f = new Font("Segoe UI", 7.5f)) using (var head = new Font("Segoe UI", 8.5f, FontStyle.Bold)) using (var txt = new SolidBrush(Theme.Text)) using (var bright = new SolidBrush(Theme.Bright)) using (var grid = new Pen(Theme.Grid))
            {
                if (n == 0) { g.DrawString(w < 110 ? "CPU —" : w < 150 ? "CPU unavailable" : "CPU cores unavailable", f, txt, 10, 10); return; }
                int busy = 0; foreach (var v in Load) if (v >= 0.5f) busy++;
                string title = "CPU  " + (Total * 100).ToString("0") + " %";
                g.DrawString(title, head, bright, 8, 5);
                string sub = busy + " / " + n + " cores > 50 %";
                SizeF sz = g.MeasureString(sub, f);
                if (g.MeasureString(title, head).Width + sz.Width + 22 < w) g.DrawString(sub, f, txt, Math.Max(8, w - sz.Width - 6), 7);      // only when it does not collide with the title
                bool small = h < 90;
                int padL = 26, padR = 8, padT = h < 60 ? 20 : small ? 30 : 26, padB = n <= 24 && !small ? 16 : 2;
                int gw = w - padL - padR, gh = h - padT - padB; if (gw < 20 || gh < 4) return;
                foreach (float l in h < 60 ? new float[0] : new[] { 1f, 0.5f })
                {
                    int y = padT + (int)(gh - gh * l);
                    g.DrawLine(grid, padL, y, padL + gw, y); g.DrawString((l * 100).ToString("0"), f, txt, 3, y - 7);
                }
                float slot = (float)gw / n, bw = Math.Max(2f, slot - Math.Min(3f, slot * 0.25f));
                for (int i = 0; i < n; i++)
                {
                    float v = Load[i]; float x = padL + i * slot + (slot - bw) / 2f; float bh = Math.Max(1f, gh * v);
                    using (var br = new SolidBrush(Heat(v))) g.FillRectangle(br, x, padT + gh - bh, bw, bh);
                    if (padB >= 12 && slot >= 5f && (slot >= 12f || i % 2 == 0)) g.DrawString(i.ToString(), f, txt, x + bw / 2f - (i >= 10 ? 6 : 3), padT + gh + 1);
                }
            }
        }
    }
}
