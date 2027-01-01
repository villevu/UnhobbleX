using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
using System.Windows.Forms;

namespace UnhobbleX
{
    static class LaunchGuard
    {
        const string WindowTitle = "UnhobbleX";
        const string OldWindowTitle = "UnhobbleX · CPU PhysX";      // panels from before the title stopped naming a processor
        static bool IsPanelTitle(string title) { return title == WindowTitle || title == OldWindowTitle; }
        // Explorer can give a folder the panel's exact window title. Check its owner too.
        internal static bool IsPanelProcess(string name, string currentName)
        {
            return string.Equals(name, "UnhobbleX", StringComparison.OrdinalIgnoreCase)
                || string.Equals(name, "UnhobbleX.preview", StringComparison.OrdinalIgnoreCase)
                || string.Equals(name, "UnhobbleX.next", StringComparison.OrdinalIgnoreCase) // staged launch if the old EXE is locked
                || string.Equals(name, currentName, StringComparison.OrdinalIgnoreCase);
        }
        delegate bool EnumWindowProc(IntPtr window, IntPtr data);
        [DllImport("user32.dll")] static extern bool EnumWindows(EnumWindowProc callback, IntPtr data);
        [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern int GetWindowText(IntPtr window, StringBuilder text, int size);
        [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr window, out uint pid);
        [DllImport("user32.dll")] static extern bool IsWindow(IntPtr window);
        [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr window);
        [DllImport("user32.dll")] static extern int GetWindowLong(IntPtr window,int index);
        [DllImport("user32.dll")] static extern IntPtr SendMessageTimeout(IntPtr window, uint message, IntPtr wParam, IntPtr lParam, uint flags, uint timeout, out IntPtr result);

        sealed class PanelWindow { public IntPtr Handle; public uint Pid; }
        static bool StillSamePanel(PanelWindow panel)
        {
            uint pid;
            if (!IsWindow(panel.Handle)) return false;
            GetWindowThreadProcessId(panel.Handle,out pid);
            var text=new StringBuilder(128); GetWindowText(panel.Handle,text,text.Capacity);
            return pid == panel.Pid && IsPanelTitle(text.ToString());
        }
        static List<PanelWindow> FindPanels()
        {
            var windows = new List<PanelWindow>();
            int ownPid = Process.GetCurrentProcess().Id;
            EnumWindows(delegate(IntPtr window, IntPtr data) {
                uint pid; GetWindowThreadProcessId(window,out pid);
                if (pid == ownPid) return true;
                var text = new StringBuilder(128);
                GetWindowText(window,text,text.Capacity);
                if (IsWindowVisible(window) && (GetWindowLong(window,-20)&0x08000000)==0 && IsPanelTitle(text.ToString())) windows.Add(new PanelWindow { Handle=window, Pid=pid });
                return true;
            },IntPtr.Zero);
            return windows;
        }
        static List<Process> FindProcesses(List<PanelWindow> windows)
        {
            var result=new List<Process>();
            if (windows.Count == 0) return result;
            using (var current=Process.GetCurrentProcess())
                foreach (var process in Process.GetProcesses()) {
                    bool keep=false;
                    try {
                        keep=windows.Exists(w => w.Pid == (uint)process.Id) && process.Id != current.Id
                            && process.SessionId == current.SessionId && IsPanelProcess(process.ProcessName, current.ProcessName);
                        if (keep) result.Add(process);
                    } catch { }
                    if (!keep) process.Dispose();
                }
            // Only verified owners may receive WM_CLOSE, even when both windows are open.
            windows.RemoveAll(w => !result.Exists(p => w.Pid == (uint)p.Id));
            return result;
        }
        static bool IsRunning(Process process) { try { return !process.HasExited; } catch { return false; } }

        // Dependencies are supplied explicitly so the replacement decision can be
        // tested without closing real windows or displaying confirmation dialogs.
        internal static bool ReplaceExisting(int count, Func<bool> confirm, Action requestClose, Func<bool> stillOpen, Action wait, Action blocked)
        {
            if (count == 0) return true;
            if (!confirm()) return false;
            requestClose();
            for (int attempt=0; attempt<50; ++attempt) {
                if (!stillOpen()) return true;
                wait();
            }
            if (!stillOpen()) return true;
            blocked(); return false;
        }

        public static bool Prepare()
        {
            var windows = FindPanels();
            var processes=FindProcesses(windows);
            try { return ReplaceExisting(processes.Count,
                delegate { return MessageBox.Show("UnhobbleX is already running.\n\nClose the existing control panel and open this one?", "Open UnhobbleX", MessageBoxButtons.YesNo, MessageBoxIcon.Question, MessageBoxDefaultButton.Button2) == DialogResult.Yes; },
                delegate { foreach (var window in windows) {
                    if (!StillSamePanel(window)) continue;
                    IntPtr result;
                    SendMessageTimeout(window.Handle,0x0010,IntPtr.Zero,IntPtr.Zero,0x0002,1000,out result); // WM_CLOSE, abort if hung
                }
                foreach (var process in processes) {
                    if (windows.Exists(w => w.Pid == (uint)process.Id) || !IsRunning(process)) continue;
                    try { process.CloseMainWindow(); } catch { }
                } },
                // A closed window does not mean Windows has released its executable.
                delegate { return processes.Exists(process => IsRunning(process)); },
                delegate { Thread.Sleep(100); },
                delegate { MessageBox.Show("The existing panel process has not exited. It may be setting up a game, displaying an error dialog, not responding, or running as administrator.\n\nLet any setup finish and close that panel or its error dialog, then launch again.", "Panel still running", MessageBoxButtons.OK, MessageBoxIcon.Information); }); }
            finally { foreach (var process in processes) process.Dispose(); }
        }
    }
}
