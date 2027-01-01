using System;
using System.Drawing;
using System.IO;
using System.Text;
using System.Windows.Forms;

namespace UnhobbleX
{
    // IDs, modifier bits and defaults match loader/par_shortcuts.h.
    internal sealed class ShortcutSettings
    {
        internal const int Count=15, Enabled=0x10000;
        internal static string PathOverride=null;
        internal static string FilePath { get { return PathOverride ?? DataFolder.In("shortcuts.txt"); } }
        // The in-game loader (and the mini-game) read their copy from their own folder, so a game never looks outside its folder for them.
        // No copy means the default keys. Remove on the Games page deletes it with the loader.
        internal const string GameCopyName="unhobblex_shortcuts.txt";
        static readonly object copyLock=new object();
        internal static void CopyTo(string folder) {
            if(string.IsNullOrEmpty(folder) || !Directory.Exists(folder))return;
            lock(copyLock) {
                string target=Path.Combine(folder,GameCopyName);
                byte[] data=File.Exists(FilePath)?File.ReadAllBytes(FilePath):null;
                if(data==null){if(File.Exists(target))File.Delete(target);return;}
                if(File.Exists(target)){byte[] old=File.ReadAllBytes(target);if(old.Length==data.Length && System.Linq.Enumerable.SequenceEqual(old,data))return;}
                string temp=target+"."+Guid.NewGuid().ToString("N")+".tmp";
                try {File.WriteAllBytes(temp,data);if(File.Exists(target))File.Replace(temp,target,null);else File.Move(temp,target);}
                finally {if(File.Exists(temp))File.Delete(temp);}
            }
        }
        // Every game with UnhobbleX set up gets the current copy next to its loader (LoaderDir: Alice's is in PhysXLocal); best effort, a game folder
        // that can't be written keeps the keys it had.
        internal static void SyncGames(System.Collections.Generic.IEnumerable<GameInfo> games) {
            if(games==null || PathOverride!=null || DataFolder.GamesReadOnly)return;   // a test's scratch shortcuts never reach real game folders
            foreach(var g in games)
                if(g!=null && g.Dir!=null && (g.State==LoaderState.Current || g.State==LoaderState.Outdated))
                    try {CopyTo(g.LoaderDir);} catch(IOException) {} catch(UnauthorizedAccessException) {}
            if(MiniGamePackage.Included)try {CopyTo(MiniGamePackage.BuildDir);} catch(IOException) {} catch(UnauthorizedAccessException) {}
        }
        internal static readonly string[] Names={"Previous mode","Next mode","Show / hide overlay","Simple / full overlay","Toggle Original PhysX / UnhobbleX","Move overlay","Reserved","Take off / rise (hold)","Descend","Speed boost","Cancel flight","Forward","Backward","Left","Right"};
        internal int[] Values={0x10074,0x10075,0x10077,0x10076,0x350,0x34d,0x78,0x10020,0x10043,0x10010,0x10011,0x10057,0x10053,0x10041,0x10044};
        internal bool Flight=true;
        internal bool IsEnabled(int i) { return (Values[i]&Enabled)!=0 && (i<7 || Flight); }
        internal static bool Valid(int value,int i) {
            int key=value&255;
            if((value&~0x107ff)!=0 || key<8 || !Enum.IsDefined(typeof(Keys),(Keys)key))return false;
            bool modifier=key==(int)Keys.ControlKey || key==(int)Keys.ShiftKey || key==(int)Keys.Menu;
            return i>=7 ? (value&0x700)==0 : !modifier;
        }
        internal string Conflict() {
            for(int i=0;i<Count;i++)for(int j=0;j<i;j++)
                if(IsEnabled(i) && IsEnabled(j) && (((Values[i]^Values[j])&(i>=7?0xff:0x7ff))==0))
                    return Names[i]+" and "+Names[j]+" use the same key.";
            return "";
        }
        internal ShortcutSettings Copy() { return new ShortcutSettings {Values=(int[])Values.Clone(),Flight=Flight}; }
        internal static ShortcutSettings Load() {
            var result=new ShortcutSettings();
            try {
                if(!File.Exists(FilePath))return result;
                string[] lines=File.ReadAllLines(FilePath);
                if(lines.Length!=Count+2 || lines[0]!="UnhobbleX shortcuts 1" || (lines[1]!="flight 0" && lines[1]!="flight 1"))return result;
                var candidate=new ShortcutSettings {Flight=lines[1]=="flight 1"};
                for(int i=0;i<Count;i++) {
                    string[] parts=lines[i+2].Split(' '); int id,v;
                    if(parts.Length!=2 || !int.TryParse(parts[0],out id) || id!=i || !int.TryParse(parts[1],out v) || !Valid(v,i))return result;
                    candidate.Values[i]=v;
                }
                candidate.Values[6]&=~Enabled; // reserved legacy recorder slot; no public UI action
                if(candidate.Conflict().Length==0)return candidate;
            } catch(IOException) {} catch(UnauthorizedAccessException) {}
            return result;
        }
        internal void Save() {
            if(Conflict().Length>0)throw new InvalidOperationException(Conflict());
            string path=FilePath,temp=path+"."+Guid.NewGuid().ToString("N")+".tmp";
            var text=new StringBuilder("UnhobbleX shortcuts 1\nflight "+(Flight?"1":"0")+"\n");
            for(int i=0;i<Count;i++) {
                if(!Valid(Values[i],i))throw new InvalidOperationException("Invalid shortcut for "+Names[i]);
                text.Append(i).Append(' ').Append(Values[i]).Append('\n');
            }
            Directory.CreateDirectory(Path.GetDirectoryName(path));
            try {File.WriteAllText(temp,text.ToString(),Encoding.ASCII);if(File.Exists(path))File.Replace(temp,path,null);else File.Move(temp,path);}
            finally {if(File.Exists(temp))File.Delete(temp);}
        }
        internal static string KeyText(int v) {
            string key=((Keys)(v&255)).ToString();
            if(key=="ControlKey")key="Ctrl";else if(key=="ShiftKey")key="Shift";else if(key=="Menu")key="Alt";
            return ((v&0x200)!=0?"Ctrl+":"")+((v&0x100)!=0?"Alt+":"")+((v&0x400)!=0?"Shift+":"")+key;
        }
    }

    // The experimental unified physics core (the shared fluid backend, loader/ux_fluid_host.inl): off unless the panel's checkbox is on.
    // The panel keeps the choice in its settings and shows it to each set-up game as a small file next to the loader, which the
    // loader looks for at most twice a second while the game runs. No file means off. Remove on the Games page deletes it with the loader.
    internal static class OwnEffectsSwitch
    {
        internal const string GameCopyName="unhobblex_own_effects.txt";
        static int state=-1;   // -1: the panel's setting is not loaded (previews, tests): game folders are left alone
        internal static void Set(bool on) {System.Threading.Interlocked.Exchange(ref state,on?1:0);}
        internal static void CopyTo(string folder) {
            int now=System.Threading.Interlocked.CompareExchange(ref state,0,0);
            if(now<0 || string.IsNullOrEmpty(folder) || !Directory.Exists(folder))return;
            string target=Path.Combine(folder,GameCopyName);
            if(now==0){if(File.Exists(target))File.Delete(target);}
            else if(!File.Exists(target))File.WriteAllText(target,"UnhobbleX own effects 1\n",Encoding.ASCII);
        }
        internal static void SyncGames(System.Collections.Generic.IEnumerable<GameInfo> games) {
            if(games==null || DataFolder.GamesReadOnly)return;
            foreach(var g in games)
                if(g!=null && g.Dir!=null && (g.State==LoaderState.Current || g.State==LoaderState.Outdated))
                    try {CopyTo(g.LoaderDir);} catch(IOException) {} catch(UnauthorizedAccessException) {}
        }
    }

    internal sealed class ShortcutEditor : UserControl
    {
        internal ShortcutSettings Settings;
        internal event EventHandler Changed, CaptureChanged;
        internal bool Capturing {get {return capture>=0;}}
        internal float ScaleFactor=1;
        readonly CheckBox[] enabled=new CheckBox[ShortcutSettings.Count];
        readonly Button[] keys=new Button[ShortcutSettings.Count];
        readonly Button[] resets=new Button[ShortcutSettings.Count];
        readonly CheckBox flight=new CheckBox {Text="Enable UnhobbleX Max flight controls",AutoSize=true};
        readonly Label note=new Label {ForeColor=Color.DimGray};
        readonly Label mainHead=new Label {Text="MAIN SHORTCUTS",AutoSize=true};
        readonly Label flightHead=new Label {Text="BORDERLANDS 2 / MIRROR'S EDGE · UNHOBBLEX MAX",AutoSize=true};
        readonly Button reset=new Button {Text="Reset shortcuts",FlatStyle=FlatStyle.Flat};
        int capture=-1; bool refreshing;
        internal string RegistrationWarning="";
        internal ShortcutEditor(ShortcutSettings settings) {
            Settings=settings; AutoScaleMode=AutoScaleMode.None; BackColor=Color.White;
            mainHead.AutoSize=flightHead.AutoSize=false;
            Controls.AddRange(new Control[]{mainHead,flightHead,flight,reset,note});
            for(int i=0;i<keys.Length;i++) {
                if(i==6)continue; // keep the serialized slot stable without creating recorder UI
                int id=i;
                enabled[i]=new CheckBox {Text=ShortcutSettings.Names[i],AutoEllipsis=true};
                keys[i]=new Button {FlatStyle=FlatStyle.Flat};
                resets[i]=new Button {Text="Reset",FlatStyle=FlatStyle.Flat,AccessibleName="Reset "+ShortcutSettings.Names[i]};
                resets[i].FlatAppearance.BorderColor=Color.FromArgb(215,222,232);
                keys[i].FlatAppearance.BorderColor=Color.FromArgb(215,222,232);
                Controls.Add(enabled[i]);Controls.Add(keys[i]);Controls.Add(resets[i]);
                keys[i].AccessibleName="Shortcut for "+ShortcutSettings.Names[i];
                resets[i].Click+=delegate {EndCapture();var next=Settings.Copy();next.Values[id]=new ShortcutSettings().Values[id];Commit(next);};
                enabled[i].CheckedChanged+=delegate {if(refreshing)return; var next=Settings.Copy();next.Values[id]=(next.Values[id]&~ShortcutSettings.Enabled)|(enabled[id].Checked?ShortcutSettings.Enabled:0);Commit(next);};
                keys[i].Click+=delegate {EndCapture();capture=id;keys[id].Text="Press a key…";if(CaptureChanged!=null)CaptureChanged(this,EventArgs.Empty);};
                keys[i].PreviewKeyDown+=delegate(object s,PreviewKeyDownEventArgs e){if(capture==id)e.IsInputKey=true;};
                keys[i].KeyDown+=delegate(object s,KeyEventArgs e) {
                    if(capture!=id)return;
                    e.Handled=true;e.SuppressKeyPress=true;
                    if(e.KeyCode==Keys.Escape){EndCapture();return;}
                    int key=(int)e.KeyCode;
                    if(id<7 && (key==16 || key==17 || key==18))return;
                    int value=key|(id>=7?0:(e.Alt?0x100:0)|(e.Control?0x200:0)|(e.Shift?0x400:0));
                    if(!ShortcutSettings.Valid(value,id)){note.Text="Choose a keyboard key"+(id>=7?" without modifiers.":".");return;}
                    var next=Settings.Copy();next.Values[id]=value|(Settings.Values[id]&ShortcutSettings.Enabled);EndCapture();Commit(next);
                };
                keys[i].LostFocus+=delegate {if(capture==id)EndCapture();};
            }
            flight.CheckedChanged+=delegate {if(refreshing)return;var next=Settings.Copy();next.Flight=flight.Checked;Commit(next);};
            reset.Click+=delegate {ResetDefaults();};
            RefreshValues();
        }
        // Hover text for every row, through the panel's shared tooltip.
        internal void Explain(ToolTip tips) {
            var defaults=new ShortcutSettings();
            for(int i=0;i<keys.Length;i++) {
                if(i==6)continue;
                string name=ShortcutSettings.Names[i];bool fly=i>=7;
                tips.SetToolTip(enabled[i],fly?"Use this key for "+name+" while flying. Off leaves the key to the game.":"Turn the "+name+" shortcut on or off, in the panel and in the game. Off leaves its key free.");
                tips.SetToolTip(keys[i],"Click, then press the new key for "+name+(fly?" (a single key, no Ctrl, Alt or Shift)":"; Ctrl, Alt and Shift combinations work")+". Esc cancels.");
                tips.SetToolTip(resets[i],"Put "+name+" back to its default key, "+ShortcutSettings.KeyText(defaults.Values[i])+".");
            }
            tips.SetToolTip(flight,"Fly the camera with the keys below in Borderlands 2 and Mirror's Edge while UnhobbleX Max runs. Hold the rise key for 1 second to take off. The keys work only while the game has focus.");
            tips.SetToolTip(reset,"Put every shortcut back to its default key and default on/off switch. Changes save immediately.");
        }
        internal void ResetDefaults() {EndCapture();Commit(new ShortcutSettings());}
        void Commit(ShortcutSettings next) {
            string conflict=next.Conflict();
            if(conflict.Length>0){RefreshValues();note.Text=conflict+" Disable one action or choose another key.";note.ForeColor=Color.Firebrick;return;}
            var previous=Settings;Settings=next;
            try {if(Changed!=null)Changed(this,EventArgs.Empty);RefreshValues();}
            catch(Exception ex){Settings=previous;RefreshValues();note.Text="Shortcuts weren't saved: "+ex.Message;note.ForeColor=Color.Firebrick;}
        }
        internal void EndCapture() {if(capture<0)return;capture=-1;RefreshValues();if(CaptureChanged!=null)CaptureChanged(this,EventArgs.Empty);}
        internal void RefreshValues() {
            refreshing=true;
            for(int i=0;i<keys.Length;i++){if(i==6)continue;enabled[i].Checked=(Settings.Values[i]&ShortcutSettings.Enabled)!=0;keys[i].Text=ShortcutSettings.KeyText(Settings.Values[i]);enabled[i].Enabled=keys[i].Enabled=i<7||Settings.Flight;}
            flight.Checked=Settings.Flight;refreshing=false;
            note.ForeColor=RegistrationWarning.Length>0?Color.Firebrick:Color.DimGray;
            note.Text=RegistrationWarning.Length>0?RegistrationWarning:"Click a key to change it; Esc cancels. Changes save immediately. Flight requires UnhobbleX Max; hold the rise key for 1 second. Game controls apply only while the game has focus. Restart games using an older loader after updating it.";
        }
        internal int Arrange(int width) {
            int y=0; mainHead.SetBounds(0,y,width,22);y+=26;
            for(int i=0;i<keys.Length;i++) {
                if(i==6)continue;
                if(i==7){flightHead.SetBounds(0,y+10,width,32);y+=46;flight.SetBounds(0,y,width,24);y+=28;}
                int keyWidth=Math.Min(130,width/3);
                enabled[i].SetBounds(0,y,width-keyWidth-64,28);keys[i].SetBounds(width-keyWidth-56,y,keyWidth,28);resets[i].SetBounds(width-50,y,50,28);y+=32;
            }
            reset.SetBounds(0,y+6,140,28);y+=42;
            int h=(int)Math.Ceiling(TextRenderer.MeasureText(note.Text,Font,new Size((int)(width*ScaleFactor),int.MaxValue),TextFormatFlags.WordBreak).Height/ScaleFactor)+8;
            note.SetBounds(0,y,width,h);
            foreach(Control control in Controls){var b=control.Bounds;control.SetBounds((int)Math.Round(b.X*ScaleFactor),(int)Math.Round(b.Y*ScaleFactor),(int)Math.Round(b.Width*ScaleFactor),(int)Math.Round(b.Height*ScaleFactor));}
            Size=new Size((int)Math.Round(width*ScaleFactor),(int)Math.Round((y+h)*ScaleFactor));return y+h;
        }
    }

    partial class MainForm
    {
        ShortcutEditor shortcutEditor;
        Button btnShortcuts;
        bool shortcutsOpen;
        readonly bool[] shortcutRegistered=new bool[6];
        static readonly int[] shortcutIds={HOTKEY_F5,HOTKEY_F6,HOTKEY_F7,HOTKEY_F8,HOTKEY_ID,0x505d};
        void CreateShortcuts() {
            shortcutEditor=Add(new ShortcutEditor(demo?new ShortcutSettings():ShortcutSettings.Load()){Visible=false},LX,0,LW,600);
            shortcutEditor.Explain(tips);
            btnShortcuts=Add(new Button{Text="Keyboard shortcuts ▾",Visible=false},LX,0,200,30);
            tips.SetToolTip(btnShortcuts,"Show or hide the keys for switching modes, the overlay and UnhobbleX Max flight, and choose your own.");
            btnShortcuts.Click+=delegate {shortcutEditor.EndCapture();shortcutsOpen=!shortcutsOpen;LayoutBelow();};
            shortcutEditor.Changed+=delegate {
                if(!demo){shortcutEditor.Settings.Save();System.Threading.ThreadPool.QueueUserWorkItem(delegate {try {ShortcutSettings.SyncGames(GameDiscovery.Read(false).Games);} catch(Exception) {}});}
                RegisterFKeys();UpdateMode();UpdateOverlayUi();LayoutUi();
            };
            shortcutEditor.CaptureChanged+=delegate {RegisterFKeys();};
            chkFKeys.Text="Enable panel shortcuts";
        }
        void ReleaseShortcuts() {
            if(!IsHandleCreated)return;
            for(int i=0;i<6;i++){UnregisterHotKey(Handle,shortcutIds[i]);shortcutRegistered[i]=false;}
        }
        void RegisterShortcuts() {
            if(!IsHandleCreated || shortcutEditor==null)return;
            ReleaseShortcuts();
            string warning="";
            if(chkFKeys.Checked && !shortcutEditor.Capturing)for(int i=0;i<6;i++) {
                if(!shortcutEditor.Settings.IsEnabled(i))continue;
                int v=shortcutEditor.Settings.Values[i];
                shortcutRegistered[i]=RegisterHotKey(Handle,shortcutIds[i],0x4000u|(uint)((v>>8)&7),(uint)(v&255));
                if(!shortcutRegistered[i])warning+=(warning.Length>0?"\n":"")+ShortcutSettings.KeyText(v)+" could not be registered; another app or Windows may reserve it.";
            }
            fKeysOk=shortcutRegistered[0]&&shortcutRegistered[1];f7Ok=shortcutRegistered[2];f8Ok=shortcutRegistered[3];hotkeyOk=shortcutRegistered[4];
            shortcutEditor.RegistrationWarning=warning;shortcutEditor.RefreshValues();
        }
        void PerformShortcut(int i) {
            if(miniGameView!=null && miniGameView.TryShortcut(i))return;
            if(i==0)StepMode(-1);else if(i==1)StepMode(1);else if(i==2)ToggleOverlay();else if(i==3)ToggleFullOverlay();
            else if(i==4)SelectMode(HookOn?PhysMode.Off:PhysMode.Exact,true);
            else if(i==5 && ovlView.Usable && ovlView.On) {int x,y;OvlPos.Next(waitingX,waitingY,out x,out y);SetOverlayPosition(x,y);}
        }
    }
}
