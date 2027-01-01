# Metro_TestScene.ps1 - Metro 2033 / Metro: Last Light (original releases, not Redux) as test scenes: 1920 x 1080 window, Advanced PhysX on.
# Routes (SceneCatalog.json):
#   benchmark    the game's own benchmark tool (metro2033benchmark.exe "Run Benchmark" / MetroLLbenchmark.exe "Run Selected") is started and
#                clicked; it launches the game through OpenAutomate. Results land in Documents\4A Games\<game>\Benchmark and are kept.
#   map:<name>   Last Light only: MetroLL.exe -map <name> loads that level directly at its start checkpoint (Metro 2033's retail build
#                ignores -map: it stops on the logo screen, so 2033 offers only its benchmark).
# Backed up first and restored (verified by hash) after the game closes:
#   user.cfg     (LocalAppData\4A Games\...) display mode, Advanced PhysX and max graphics for fullscreen Last Light maps.
#   saves        auto_save and the chapter *.player files: a level load autosaves over the player's Continue point.
#   game folder  physx_par.txt (the start mode: '0' = Off, else the thread count; written for every run, since the player's own startup
#                default may say Off), par_enhanced.txt (Last Light: start in Enhanced), par_window.txt (titled window at 20,20), par_bgactive.txt (background mode, below),
#                frontline.mbcfg (2033 benchmark: 1 run, PhysX on), par_metro_take.txt (fire take, -ReplayTrack; loader/par_metro_take.c),
#                par_ll_ownfluid.txt (Last Light, -OwnFluid: arms UnhobbleX's own Mode 3 fluid; loader/par_ll_ownfluid.cpp. Backed up only with
#                -OwnFluid or when one is already there, which is then taken away for the run, so a run without the switch is never armed).
# The loader's log of the run is kept in the backup folder as physx_loader.run.log and named by a "[metro-loader-log] <path>" line.
# A fire take closes the game once the loader reports its replay window, and prints it as "[metro-replay-window] <first> <last> <frames>".
# A "Previous launch was unsuccessful. Start in safe mode?" prompt (after a forced close) is answered No.
# Background mode (default; -Foreground turns it off): the game opens behind the window in use without taking the focus, and keeps rendering
# while another program is in front (Last Light otherwise stops rendering then, while its physics and benchmark clock run on). See loader/par_bg.c.
param(
    [Parameter(Mandatory = $true)][ValidateSet('Metro2033', 'MetroLL')][string]$Game,
    [Parameter(Mandatory = $true)][string]$GameDirectory,
    [ValidateSet('window1080','window720','fullscreen')][string]$DisplayMode='window1080',
    [string]$Route = 'benchmark',
    [ValidateRange(0, 3600)][int]$Seconds = 180,
    [ValidateSet('off', 'exact', 'enhanced')][string]$StartMode = 'exact',
    [ValidateRange(2, 32)][int]$Threads = [Math]::Max(2, [Math]::Min(12, [Environment]::ProcessorCount)),   # the panel's default for both Metros (Installer.DefaultThreads)
    [switch]$Foreground,
    [switch]$DryRun,
    [string]$RestoreOnly,
    [ValidateSet('default','off','0.5x','2x','3x','4x')][string]$MetroSsaa = 'default',
    [string]$ReplayTrack,                      # Last Light levels: a fire take (scripts\takes\metroll_*.json) the loader plays with a controller only the game sees
    [switch]$OwnFluid,                         # Last Light: write par_ll_ownfluid.txt for the run (UnhobbleX's own fluid; fluids are ours only when created in Mode 3)
    [string]$OwnFluidOptions                   # its option lines, comma-separated (fast, hide 1, hide 2, late, mixed 0, visual 0, snapshot); passed through unchecked
)
$UxRoot=if((Split-Path $PSScriptRoot -Leaf) -eq 'scripts'){Split-Path $PSScriptRoot}else{$PSScriptRoot}   # repo root in the source tree; the extracted copy keeps everything flat
$ErrorActionPreference = 'Stop'
. (Join-Path $UxRoot 'tools\SceneDisplay.ps1')
$display=Get-UnhobbleXSceneDisplay -Mode $DisplayMode
if(!$display.Windowed){$Foreground=$true}
$dir = [IO.Path]::GetFullPath($GameDirectory)
$is2033 = $Game -eq 'Metro2033'
$exeName = if ($is2033) { 'metro2033.exe' } else { 'MetroLL.exe' }
$benchName = if ($is2033) { 'metro2033benchmark.exe' } else { 'MetroLLbenchmark.exe' }
$runButton = if ($is2033) { 'Run Benchmark' } else { 'Run Selected' }
$docs = Join-Path ([Environment]::GetFolderPath('MyDocuments')) $(if ($is2033) { '4A Games\metro 2033' } else { '4A Games\Metro LL' })
$local = Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) $(if ($is2033) { '4A Games\Metro 2033' } else { '4A Games\Metro LL' })
$runRoot = Join-Path $(if($env:UNHOBBLEX_DATA){$env:UNHOBBLEX_DATA}else{Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'UnhobbleX'}) 'metro-scenes'
trap {                                                                     # the panel shows only the last lines; keep the full error
    try { New-Item -ItemType Directory -Force -Path $runRoot | Out-Null
          ("$(Get-Date -Format s) $($_.Exception.Message)`r`n$($_.InvocationInfo.PositionMessage)`r`n$($_.ScriptStackTrace)") | Set-Content -LiteralPath (Join-Path $runRoot 'last-error.txt') } catch { }
    break
}

Add-Type -ReferencedAssemblies Accessibility @"
using System; using System.Text; using System.Collections.Generic; using System.Runtime.InteropServices;
public static class MetroWin {
  delegate bool EnumProc(IntPtr h, IntPtr l);
  [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc cb, IntPtr l);
  [DllImport("user32.dll")] static extern bool EnumChildWindows(IntPtr p, EnumProc cb, IntPtr l);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern int GetWindowText(IntPtr h, StringBuilder s, int n);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern int GetClassName(IntPtr h, StringBuilder s, int n);
  [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
  [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll")] static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);   // posted: the tool's click handler blocks until the game exits
  static string Text(IntPtr h) { var t = new StringBuilder(256); GetWindowText(h, t, 256); return t.ToString().Replace("&", ""); }   // "&" = mnemonic marker
  static string Class(IntPtr h) { var c = new StringBuilder(128); GetClassName(h, c, 128); return c.ToString(); }
  static List<IntPtr> Buttons(IntPtr parent) {
    var r = new List<IntPtr>();
    EnumChildWindows(parent, (h, l) => { if (Class(h).IndexOf("BUTTON", StringComparison.OrdinalIgnoreCase) >= 0) r.Add(h); return true; }, IntPtr.Zero);
    return r;
  }
  // Clicks the button with this caption in any visible top-level window of the process (the benchmark tools: Win32 and WinForms buttons).
  public static bool Click(uint pid, string caption) {
    bool done = false;
    EnumWindows((h, l) => { uint p; GetWindowThreadProcessId(h, out p);
      if (p == pid && IsWindowVisible(h)) foreach (var b in Buttons(h)) if (Text(b) == caption) { PostMessage(b, 0xF5, IntPtr.Zero, IntPtr.Zero); done = true; return false; }
      return true; }, IntPtr.Zero);
    return done;
  }
  // The safe-mode question is a two-button message box (Yes / No, localised): press the second button = No.
  public static bool AnswerNo(uint pid) {
    bool done = false;
    EnumWindows((h, l) => { uint p; GetWindowThreadProcessId(h, out p);
      if (p == pid && IsWindowVisible(h) && Class(h) == "#32770") { var b = Buttons(h); if (b.Count == 2) { PostMessage(b[1], 0xF5, IntPtr.Zero, IntPtr.Zero); done = true; return false; } }
      return true; }, IntPtr.Zero);
    return done;
  }
  [DllImport("user32.dll")] static extern IntPtr SendMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern IntPtr SendMessage(IntPtr h, uint m, IntPtr w, string l);
  [DllImport("user32.dll")] static extern bool IsWindowEnabled(IntPtr h);
  static List<IntPtr> Kids(IntPtr parent) { var r = new List<IntPtr>(); EnumChildWindows(parent, (h, l) => { r.Add(h); return true; }, IntPtr.Zero); return r; }
  // Last Light's tool starts with an empty preset list and everything disabled.  Its last enabled caption-less button adds a preset ("Preset 0"), which enables the
  // options and the run buttons; then the runs box gets "1" and Advanced PhysX is clicked (a new preset has it off).  Returns null when done, else what is missing.
  [StructLayout(LayoutKind.Sequential)] struct Rect { public int Left,Top,Right,Bottom; }
  [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr h,out Rect r);
  [DllImport("user32.dll")] static extern IntPtr GetParent(IntPtr h);
  [DllImport("user32.dll")] static extern int GetDlgCtrlID(IntPtr h);
  [DllImport("user32.dll",CharSet=CharSet.Unicode)] static extern IntPtr SendMessage(IntPtr h,uint m,IntPtr w,StringBuilder l);
  [DllImport("oleacc.dll")] static extern int AccessibleObjectFromWindow(IntPtr window,uint objectId,ref Guid iid,[MarshalAs(UnmanagedType.Interface)] out Accessibility.IAccessible accessible);
  static int Checked(IntPtr window) {
    // WinForms owner-drawn checkboxes don't expose their Checked property via
    // BM_GETCHECK. Read the same accessibility state exposed to the user.
    Accessibility.IAccessible accessible=null;Guid iid=new Guid("618736E0-3C3D-11CF-810C-00AA00389B71");
    try {
      if(AccessibleObjectFromWindow(window,unchecked((uint)-4),ref iid,out accessible)!=0 || accessible==null)return -1;
      return (Convert.ToInt32(accessible.get_accState(0))&0x10)!=0?1:0;
    } catch {return -1;}
    finally {if(accessible!=null && Marshal.IsComObject(accessible))Marshal.ReleaseComObject(accessible);}
  }
  static void NotifySelection(IntPtr control,int notification) {
    IntPtr command=(IntPtr)((GetDlgCtrlID(control)&0xffff)|(notification<<16));
    // CB_SETCURSEL updates the native display but does not fire the managed
    // event that commits Last Light's preset. WinForms control IDs can exceed
    // 16 bits, so mask the ID before packing the notification's high word.
    SendMessage(GetParent(control),0x0111,command,control);
  }
  public static string PrepareLastLight(IntPtr main, int width, int height) { return PreparePreset(main,width,height,false); }
  public static string Prepare2033(IntPtr main, int width, int height) { return PreparePreset(main,width,height,true); }
  static string PreparePreset(IntPtr main, int width, int height, bool metro2033) {
    IntPtr add = IntPtr.Zero, list = IntPtr.Zero, runs = IntPtr.Zero, physx = IntPtr.Zero;
    foreach (var k in Kids(main)) {
      string c = Class(k), t = Text(k);
      if (c.Contains("BUTTON") && t.Length == 0 && IsWindowEnabled(k)) add = k;
      else if (c.Contains("LISTBOX")) list = k;
      else if (c.Contains("EDIT") && runs == IntPtr.Zero) runs = k;
      else if (c.Contains("BUTTON") && (t == "Advanced PhysX" || t == "Enable advanced PhysX")) physx = k;
    }
    if (add == IntPtr.Zero || list == IntPtr.Zero || runs == IntPtr.Zero || physx == IntPtr.Zero) return "the preset controls were not found";
    // Metro 2033 has enabled Open and New icon buttons when the list is empty.
    // New is aligned with the top of the list; don't rely on child/Z order.
    if(metro2033) {
      Rect lr;GetWindowRect(list,out lr);int best=int.MaxValue;
      foreach(var k in Kids(main))if(Class(k).Contains("BUTTON") && Text(k).Length==0 && IsWindowEnabled(k)) {
        Rect r;GetWindowRect(k,out r);
        if(r.Left<lr.Right)continue;
        int distance=Math.Abs(r.Top-lr.Top)*10+Math.Abs(r.Left-lr.Right);
        if(distance<best){best=distance;add=k;}
      }
    }
    if ((int)SendMessage(list, 0x018B, IntPtr.Zero, IntPtr.Zero) == 0) PostMessage(add, 0xF5, IntPtr.Zero, IntPtr.Zero);     // LB_GETCOUNT
    for (int i = 0; i < 50 && (int)SendMessage(list, 0x018B, IntPtr.Zero, IntPtr.Zero) == 0; i++) System.Threading.Thread.Sleep(100);
    if ((int)SendMessage(list, 0x018B, IntPtr.Zero, IntPtr.Zero) == 0) return "no preset could be added";
    if((int)SendMessage(list,0x0188,IntPtr.Zero,IntPtr.Zero)<0) { // LB_GETCURSEL / LB_SETCURSEL, LBN_SELCHANGE
      SendMessage(list,0x0186,IntPtr.Zero,IntPtr.Zero);
      NotifySelection(list,1);
    }
    for (int i = 0; i < 50 && !IsWindowEnabled(physx); i++) System.Threading.Thread.Sleep(100);
    if(!IsWindowEnabled(physx) || !IsWindowEnabled(runs))return "preset options remained disabled";
    SendMessage(runs, 0x000C, IntPtr.Zero, "1");                                                                                // WM_SETTEXT
    if(Checked(physx)<0)return "Advanced PhysX check state could not be read";
    if(Checked(physx)!=1) {
      PostMessage(physx, 0xF5, IntPtr.Zero, IntPtr.Zero);
      for(int i=0;i<50 && Checked(physx)!=1;i++)System.Threading.Thread.Sleep(100);
    }
    if(Checked(physx)!=1)return "Advanced PhysX could not be enabled";
    return SelectResolution(main,width,height);
  }
  // The combo box right of a label (the tools lay them out in rows): the item whose text is `item` is selected the way a click would (CBN_SELCHANGE).
  static IntPtr ComboBeside(IntPtr main,string label) {
    IntPtr found=IntPtr.Zero, combo=IntPtr.Zero;
    foreach(var k in Kids(main)) if(Class(k).Contains("STATIC") && string.Equals(Text(k).Trim().TrimEnd(':'),label,StringComparison.OrdinalIgnoreCase)) found=k;
    if(found==IntPtr.Zero)return IntPtr.Zero;
    Rect lr; GetWindowRect(found,out lr); int best=int.MaxValue;
    foreach(var k in Kids(main)) if(Class(k).Contains("COMBOBOX")) {
      Rect r; GetWindowRect(k,out r); if(r.Left<lr.Left)continue;
      int distance=Math.Abs(r.Top-lr.Top)*10+Math.Abs(r.Left-lr.Right);
      if(distance<best){best=distance;combo=k;}
    }
    return best<200?combo:IntPtr.Zero;
  }
  static string ComboText(IntPtr combo,int index) { var t=new StringBuilder(256); SendMessage(combo,0x0148,(IntPtr)index,t); return t.ToString().Trim(); }
  public static string SelectOption(IntPtr main,string label,string item) {
    IntPtr combo=ComboBeside(main,label);
    if(combo==IntPtr.Zero)return label+" selector not found";
    for(int i=0;i<30 && !IsWindowEnabled(combo);i++)System.Threading.Thread.Sleep(100);
    if(!IsWindowEnabled(combo))return label+" selector is disabled";
    int count=(int)SendMessage(combo,0x0146,IntPtr.Zero,IntPtr.Zero), index=-1;
    for(int i=0;i<count;i++) if(string.Equals(ComboText(combo,i),item,StringComparison.OrdinalIgnoreCase)){index=i;break;}
    if(index<0)return label+" has no '"+item+"' choice";
    if((int)SendMessage(combo,0x0147,IntPtr.Zero,IntPtr.Zero)!=index){SendMessage(combo,0x014E,(IntPtr)index,IntPtr.Zero);NotifySelection(combo,1);}
    for(int i=0;i<20 && (int)SendMessage(combo,0x0147,IntPtr.Zero,IntPtr.Zero)!=index;i++)System.Threading.Thread.Sleep(100);
    return (int)SendMessage(combo,0x0147,IntPtr.Zero,IntPtr.Zero)==index?null:label+" did not keep '"+item+"'";
  }
  public static string SetChecked(IntPtr main,string caption) {
    IntPtr box=IntPtr.Zero;
    foreach(var k in Kids(main)) if(Class(k).Contains("BUTTON") && Text(k)==caption) box=k;
    if(box==IntPtr.Zero)return caption+" box not found";
    for(int i=0;i<30 && !IsWindowEnabled(box);i++)System.Threading.Thread.Sleep(100);
    if(!IsWindowEnabled(box))return caption+" box is disabled";
    if(Checked(box)<0)return caption+" check state could not be read";
    if(Checked(box)!=1){PostMessage(box,0xF5,IntPtr.Zero,IntPtr.Zero);for(int i=0;i<50 && Checked(box)!=1;i++)System.Threading.Thread.Sleep(100);}
    return Checked(box)==1?null:caption+" could not be turned on";
  }
  // Fullscreen scenes: every option of the tool's preset at its top choice (DirectX 11 first: it enables the DirectX 11 options).  Metro 2033's tool can keep its
  // Tesselation box disabled under DirectX 11 (seen on an RTX 3090): then it stays off, and Skipped says so.
  public static string Skipped;
  public static string MaxGraphics(IntPtr main,bool metro2033) {
    Skipped=null;
    string[][] steps=metro2033
      ? new[]{new[]{"DirectX","DirectX 11"},new[]{"Quality","Very High"},new[]{"Antialiasing","MSAA 4X"},new[]{"Texture filtering","AF 16X"},new[]{"DOF"},new[]{"Tesselation"}}
      : new[]{new[]{"DirectX","DirectX 11"},new[]{"Quality","Very High"},new[]{"Texture filtering","AF 16X"},new[]{"Motion blur","Normal"},new[]{"Tesselation","Very High"},new[]{"SSAA"}};
    foreach(var s in steps){
      string problem=s.Length==2?SelectOption(main,s[0],s[1]):SetChecked(main,s[0]);
      if(problem!=null && metro2033 && s[0]=="Tesselation" && problem.EndsWith("disabled")){Skipped="tessellation (the tool keeps it disabled)";continue;}
      if(problem!=null)return problem;
    }
    return null;
  }
  public static string SelectResolution(IntPtr main,int width,int height) {
    IntPtr resolutionLabel=IntPtr.Zero, resolution=IntPtr.Zero;
    foreach(var k in Kids(main)) if(string.Equals(Text(k).Trim().TrimEnd(':'),"Resolution",StringComparison.OrdinalIgnoreCase) && Class(k).Contains("STATIC")) resolutionLabel=k;
    if(resolutionLabel==IntPtr.Zero)return "resolution label not found";
    Rect lr; GetWindowRect(resolutionLabel,out lr); int best=int.MaxValue;
    foreach(var k in Kids(main)) if(Class(k).Contains("COMBOBOX")) {
      Rect r; GetWindowRect(k,out r); int distance=Math.Abs(r.Top-lr.Top)*10+Math.Abs(r.Left-lr.Right);
      if(distance<best){best=distance;resolution=k;}
    }
    if(resolution==IntPtr.Zero)return "resolution selector not found";
    if(!IsWindowEnabled(resolution))return "resolution selector is disabled; select a benchmark preset first";
    int count=(int)SendMessage(resolution,0x0146,IntPtr.Zero,IntPtr.Zero), selected=-1;
    var available=new List<string>();
    for(int i=0;i<count;i++) {
      var text=new StringBuilder(256);SendMessage(resolution,0x0148,(IntPtr)i,text);
      available.Add(text.ToString());
      var match=System.Text.RegularExpressions.Regex.Match(text.ToString(),@"(\d+)\D+(\d+)");
      if(match.Success && int.Parse(match.Groups[1].Value)==width && int.Parse(match.Groups[2].Value)==height){selected=i;break;}
    }
    if(selected<0)return "selected resolution is unavailable: "+width+"x"+height+" (listed modes: "+string.Join(", ",available.ToArray())+")";
    SendMessage(resolution,0x014E,(IntPtr)selected,IntPtr.Zero);
    NotifySelection(resolution,1);
    return null;
  }
}
"@

function Hash($path) {
    $sha = [Security.Cryptography.SHA256]::Create(); $fs = [IO.File]::OpenRead($path)
    try { [BitConverter]::ToString($sha.ComputeHash($fs)).Replace('-', '') } finally { $fs.Dispose(); $sha.Dispose() }
}
# A game Steam relaunched can refuse every handle to itself (OpenProcess: access denied, seen with Metro 2033), and once it has exited
# it can linger with no threads while another process holds it. HasExited then reads $null and WaitForExit throws, so liveness comes
# from the thread list (no handle needed) and waits poll.
function Alive($p) {
    $q = Get-Process -Id $p.Id -ErrorAction SilentlyContinue
    if (-not $q) { return $false }
    $exited = $q.HasExited
    if ($null -ne $exited) { return -not $exited }
    return $q.Threads.Count -gt 0
}
function Observe-GameWindow($p) {
    try { $p.Refresh(); if ($p.MainWindowHandle -ne [IntPtr]::Zero) { $script:gameHadWindow = $true } } catch { }
}
function Test-StartupHandoff([bool]$hadWindow, [double]$elapsedSeconds) {
    # Steam's bootstrap exits before it creates a game window. A short, real
    # game session is a completed session, not a bootstrap to wait a minute for.
    return -not $hadWindow -and $elapsedSeconds -lt 90
}
function Wait-Exit($p, [int]$ms, [switch]$ObserveGame) {
    $until = if($ms -lt 0){[DateTime]::MaxValue}else{(Get-Date).AddMilliseconds($ms)}
    while ((Get-Date) -lt $until) {
        if (-not (Alive $p)) { return $true }
        if ($ObserveGame) { Observe-GameWindow $p; if ($takeLines -and (Test-TakeOver)) { $script:takeOver = $true; return $false } }
        Start-Sleep -Milliseconds 250
    }
    return -not (Alive $p)
}
function Live([string]$name) { @(Get-Process -Name ([IO.Path]::GetFileNameWithoutExtension($name)) -ErrorAction SilentlyContinue | Where-Object { Alive $_ }) }
function Stop-All {
    foreach ($p in @(Live $exeName) + @(Live $benchName)) {
        try { [void]$p.CloseMainWindow(); if (-not (Wait-Exit $p 10000)) { Stop-Process -Id $p.Id -Force; [void](Wait-Exit $p 10000) } } catch { }
    }
}
# Save folders: 2033 keeps them directly in Documents\4A Games\metro 2033, Last Light in a per-Steam-account subfolder. user.cfg likewise.
function Save-Dirs { if ($is2033) { @($docs) | Where-Object { Test-Path -LiteralPath $_ } } else { @(Get-ChildItem -LiteralPath $docs -Directory -ErrorAction SilentlyContinue | Where-Object { $_.Name -ne 'Benchmark' } | ForEach-Object FullName) } }
function Cfg-Files { if ($is2033) { @(Join-Path $local 'user.cfg') } else { @(Get-ChildItem -LiteralPath $local -Directory -ErrorAction SilentlyContinue | ForEach-Object { Join-Path $_.FullName 'user.cfg' }) } }

function Restore-Run($run) {
    $manifest = Get-Content -Raw -LiteralPath (Join-Path $run 'manifest.json') | ConvertFrom-Json
    if ((Live $exeName).Count) { throw "Close $exeName before restoring." }
    $verified = 0
    foreach ($entry in $manifest.files) {
        for ($attempt = 0; ; ++$attempt) {                                  # handles can outlive the process briefly
            try {
                if ($entry.existed) { Copy-Item -LiteralPath (Join-Path $run $entry.backup) -Destination $entry.path -Force }
                elseif (Test-Path -LiteralPath $entry.path) { Remove-Item -LiteralPath $entry.path -Force }
                break
            } catch { if ($attempt -ge 9) { throw }; Start-Sleep -Milliseconds 300 }
        }
        if ($entry.existed) { if ((Hash $entry.path) -ne $entry.sha256) { throw "Restored file does not match its backup: $($entry.path)" } }
        elseif (Test-Path -LiteralPath $entry.path) { throw "Could not remove the added file: $($entry.path)" }
        ++$verified
    }
    foreach ($saveDir in $manifest.saveDirs) {                              # saves the run created (a new chapter .player) are removed
        $known = @($manifest.files | ForEach-Object { $_.path })
        foreach ($f in @(Get-ChildItem -LiteralPath $saveDir -File -ErrorAction SilentlyContinue)) {
            if ($known -notcontains $f.FullName -and $f.Name -ne 'steam_autocloud.vdf') { Remove-Item -LiteralPath $f.FullName -Force; ++$verified }
        }
    }
    Write-Output "Restored and verified $verified files (saves, user.cfg, game folder)."
}

if ($RestoreOnly) { Restore-Run ([IO.Path]::GetFullPath($RestoreOnly)); exit 0 }
$exe = Join-Path $dir $exeName
if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) { throw "$exeName not found in $dir" }
$map = $null
if ($Route -eq 'benchmark') {
    if (-not (Test-Path -LiteralPath (Join-Path $dir $benchName) -PathType Leaf)) { throw "$benchName not found in $dir" }
} elseif ($Route -match '^map:([a-z0-9_]+)$') {
    if ($is2033) { throw 'Metro 2033 ignores -map; only its benchmark is available as a test scene.' }
    $map = $Matches[1]
} else { throw "Unsupported Metro route: $Route" }
if ($MetroSsaa -ne 'default' -and -not $map) { throw 'SSAA levels are available for Metro: Last Light level scenes.' }
if ($OwnFluid -and $is2033) { throw 'The own fluid preview is available for Metro: Last Light only.' }
if ($OwnFluidOptions -and -not $OwnFluid) { throw '-OwnFluidOptions needs -OwnFluid.' }
$ownFluidLines = @(if ($OwnFluidOptions) { $OwnFluidOptions.Split(',') | ForEach-Object { $_.Trim() } | Where-Object { $_ } })
if (@($ownFluidLines | Where-Object { $_ -match '[\x00-\x1F"]' }).Count) { throw 'Invalid own fluid option.' }
$takeLines = $null; $takeSeconds = 0
if ($ReplayTrack) {
    if (-not $map) { throw 'Fire takes are available for Metro: Last Light level scenes.' }
    $takeFile = Get-Item -LiteralPath $ReplayTrack
    if ($takeFile.PSIsContainer -or $takeFile.Length -gt 16384) { throw 'Invalid Metro fire take file.' }
    $take = Get-Content -LiteralPath $takeFile.FullName -Raw | ConvertFrom-Json
    $isInt = { param($v) $v -is [int] -or $v -is [long] }
    $durationMs = [int]([double]$take.duration * 1000)
    if ($take.schema -ne 1 -or $take.kind -cne 'metro-fire-take' -or $take.map -cne "map:$map" -or -not (& $isInt $take.settle_ms) -or -not (& $isInt $take.measure_from_ms) -or $take.measure_from_ms -lt 0 -or $take.measure_from_ms -gt ($durationMs - 1000) -or
        $take.settle_ms -lt 0 -or $take.settle_ms -gt 120000 -or $durationMs -lt 2000 -or $durationMs -gt 120000 -or
        -not $take.segments -or $take.segments.Count -lt 1 -or $take.segments.Count -gt 256) { throw "Invalid Metro fire take for level $map." }
    $buttons = @{ fire = 1; aim = 2; reload = 4; confirm = 8 }
    $takeLines = @(('{0} {1} {2} {3}' -f $take.settle_ms, $durationMs, $take.segments.Count, $take.measure_from_ms))
    $previous = 0
    foreach ($segment in $take.segments) {
        $press = 0; foreach ($name in @($segment.press | Where-Object { $null -ne $_ })) { if (-not $buttons.ContainsKey([string]$name)) { throw "Unknown fire take button: $name" }; $press = $press -bor $buttons[[string]$name] }
        # look: the right stick as [x, y] from -1 to 1 (y below 0 looks down)
        $look = @($segment.look | Where-Object { $null -ne $_ }); $rx = 0; $ry = 0
        if ($look.Count) {
            if ($look.Count -ne 2 -or @($look | Where-Object { $_ -isnot [int] -and $_ -isnot [long] -and $_ -isnot [double] -and $_ -isnot [decimal] }).Count -or
                [Math]::Abs([double]$look[0]) -gt 1 -or [Math]::Abs([double]$look[1]) -gt 1) { throw 'Invalid Metro fire take look direction.' }
            $rx = [int][Math]::Round([double]$look[0] * 32767); $ry = [int][Math]::Round([double]$look[1] * 32767)
        }
        if (-not (& $isInt $segment.from_ms) -or -not (& $isInt $segment.to_ms) -or $segment.from_ms -lt $previous -or
            $segment.to_ms -le $segment.from_ms -or $segment.to_ms -gt $durationMs -or ($press -eq 0 -and $rx -eq 0 -and $ry -eq 0)) { throw 'Invalid Metro fire take segment.' }
        $takeLines += ('{0} {1} {2} {3} {4}' -f $segment.from_ms, $segment.to_ms, $press, $rx, $ry); $previous = $segment.from_ms
    }
    $takeSeconds = [int][Math]::Ceiling(($take.settle_ms + $durationMs) / 1000.0)
}
# The loader's log is written while the game runs: read it shared.
function Read-LoaderLog {
    try { $fs = [IO.File]::Open((Join-Path $dir 'physx_loader.log'), 'Open', 'Read', 'ReadWrite, Delete'); try { (New-Object IO.StreamReader($fs)).ReadToEnd() } finally { $fs.Dispose() } } catch { '' }
}
function Test-TakeOver { $text = Read-LoaderLog; return $text -match 'par/metro/take: (replay window \d+ \d+ \d+|replay failed: )' }
if ((Live $exeName).Count -or (Live $benchName).Count) { throw "Close $exeName before starting the test scene." }

$maxMapGraphics = $map -and -not $display.Windowed
$effectiveSsaa = if ($MetroSsaa -ne 'default') { $MetroSsaa } elseif ($maxMapGraphics) { '4x' }
$gameFiles = @('physx_par.txt', 'par_enhanced.txt', 'par_window.txt', 'par_bgactive.txt', 'physx_loader.log', 'par_metro_take.txt') +$(if ($is2033 -and -not $map) { @('frontline.mbcfg') } else { @() })
$ownFluidFile = Join-Path $dir 'par_ll_ownfluid.txt'
$ownFluidStray = -not $OwnFluid -and (Test-Path -LiteralPath $ownFluidFile)   # one left in the folder would arm this run: taken away for it, put back after
if ($OwnFluid -or $ownFluidStray) { $gameFiles += 'par_ll_ownfluid.txt' }
$cfgFiles = @(Cfg-Files)
$targets = @($gameFiles | ForEach-Object { Join-Path $dir $_ }) + $cfgFiles
foreach ($saveDir in Save-Dirs) { $targets += @(Get-ChildItem -LiteralPath $saveDir -File | Where-Object { $_.Name -ne 'steam_autocloud.vdf' } | ForEach-Object FullName) }
if ($DryRun) {
    $plan = [pscustomobject]@{ Game = $Game; Directory = $dir; Route = $Route; Command = $(if ($map) { "$exeName -map $map" } else { "$benchName, $runButton" })
        Window = $display.Label
        SSAA = $(if ($map -and -not $effectiveSsaa) { 'Saved setting' } else { $effectiveSsaa })
        FireTake = $(if ($takeLines) { "$($take.segments.Count) segments, $takeSeconds s after loading" } else { $null })
        StartMode = $StartMode; Threads = $(if ($StartMode -eq 'off') { 0 } else { $Threads }); Seconds = $Seconds; FilesBackedUpAndRestored = $targets.Count; SaveFolders = ((Save-Dirs) -join '; ') }
    if ($OwnFluid) { $plan | Add-Member NoteProperty OwnFluid ('par_ll_ownfluid.txt: ' + $(if ($ownFluidLines.Count) { $ownFluidLines -join '; ' } else { 'no options' })) }
    elseif ($ownFluidStray) { $plan | Add-Member NoteProperty OwnFluid 'off (the par_ll_ownfluid.txt in the game folder is taken away for the run)' }
    $plan
    exit 0
}

$profiles = @($cfgFiles | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf })
if ($effectiveSsaa -and $profiles.Count -eq 0) {
    throw 'Metro: Last Light has no saved video profile. Start it normally and close it once, then launch the test scene again.'
}

$run = Join-Path $runRoot ((Get-Date -Format 'yyyyMMdd-HHmmss') + '-' + $Game)
New-Item -ItemType Directory -Force -Path $run | Out-Null
$i = 0
$files = foreach ($path in $targets) {
    $existed = Test-Path -LiteralPath $path; $backup = '{0:D3}-{1}' -f (++$i), [IO.Path]::GetFileName($path)
    if ($existed) { Copy-Item -LiteralPath $path -Destination (Join-Path $run $backup) }
    [pscustomobject]@{ path = $path; existed = $existed; backup = $backup; sha256 = $(if ($existed) { Hash $path } else { $null }) }
}
@{ game = $Game; directory = $dir; files = @($files); saveDirs = @(Save-Dirs) } | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $run 'manifest.json')
Write-Output "Backup: $run (restore by hand with: Metro_TestScene.ps1 -Game $Game -GameDirectory `"$dir`" -RestoreOnly `"$run`")"

$resultsDir = Join-Path $docs 'Benchmark'
$before = @(Get-ChildItem -LiteralPath $resultsDir -Directory -ErrorAction SilentlyContinue | ForEach-Object Name)
$proc = $null; $tool = $null
try {
    $settings = [ordered]@{
        r_fullscreen = if ($display.Windowed) { 'off' } else { 'on' }
        r_res_hor = $display.Width
        r_res_vert = $display.Height
        ph_advanced_physX = 1
    }
    if ($maxMapGraphics) {
        # These are the original Last Light menu values.
        $settings.r_api = 2
        $settings.r_quality_level = 3
        $settings.r_af_level = 1
        $settings.r_blur_level = 1
        $settings.r_enum_tess = 3
        $settings.r_dx11_tess = 1
        $settings.r_tess_ss = 2
    }
    if ($effectiveSsaa) {
        # Write both the menu selection and the render scale saved by the original game.
        $ssaaValues = @{ 'off' = @(10, '1.'); '0.5x' = @(5, '0.5'); '2x' = @(20, '2.'); '3x' = @(30, '3.'); '4x' = @(40, '4.') }
        $ssaa = $ssaaValues[$effectiveSsaa]
        $settings.r_enum_ssaa = $ssaa[0]
        $settings.r_ssaa_auto = '0.'
        $settings.r_supersample = $ssaa[1]
    }
    $overridePattern = '^\s*(?:' + ($settings.Keys -join '|') + ')(?:\s|$)'
    $overrides = foreach ($key in $settings.Keys) { "$key $($settings[$key])" }
    foreach ($cfg in $profiles) {
        $keep = Get-Content -LiteralPath $cfg | Where-Object { $_ -notmatch $overridePattern }
        Set-Content -LiteralPath $cfg -Value (@($keep) + @($overrides)) -Encoding ascii
    }
    if ($maxMapGraphics) {
        Write-Output 'Fullscreen graphics preset applied to the temporary profile (DirectX 11, Very High, AF 16X, Very High tessellation, normal motion blur).'
    }
    if ($effectiveSsaa) { Write-Output "SSAA for this scene: $effectiveSsaa." }
    # The start mode is written for every run. physx_par.txt is also the player's own startup default (the panel saves '0' when the hook was off,
    # and a game that was never set up has none, which leaves the hook dormant), so keeping it would start an UnhobbleX run in Original PhysX.
    # Both files were backed up above and are restored after the run.
    Set-Content -LiteralPath (Join-Path $dir 'physx_par.txt') -Value $(if ($StartMode -eq 'off') { '0' } else { "$Threads" }) -Encoding ascii
    $enhancedFile = Join-Path $dir 'par_enhanced.txt'
    if ($StartMode -eq 'enhanced') { [IO.File]::WriteAllText($enhancedFile, '') }   # Last Light: the loader starts in Enhanced (mode 3)
    else { [IO.File]::Delete($enhancedFile) }
    $modeThreads = if ($StartMode -eq 'off') { '' } else { ", $Threads threads" }
    if($display.Windowed){Set-Content -LiteralPath (Join-Path $dir 'par_window.txt') -Value '20 20' -Encoding ascii}
    else{[IO.File]::Delete((Join-Path $dir 'par_window.txt'))}
    $takePath = Join-Path $dir 'par_metro_take.txt'
    if ($takeLines) { [IO.File]::WriteAllText($takePath, ($takeLines -join "`r`n") + "`r`n"); Write-Output "Fire take: $($take.title) ($($take.segments.Count) inputs from the chapter screen on; measured $([Math]::Round(($durationMs - $take.measure_from_ms) / 1000.0, 1)) s from $([Math]::Round($take.measure_from_ms / 1000.0, 1)) s)." }
    else { [IO.File]::Delete($takePath) }
    if ($OwnFluid) {                                                        # (backed up) read by the loader of every game process, also one Steam restarts
        [IO.File]::WriteAllText($ownFluidFile, ((@('# UnhobbleX test scene (Metro_TestScene.ps1 -OwnFluid); restored after the run') + $ownFluidLines) -join "`r`n") + "`r`n")
        Write-Output ("Own fluid armed (par_ll_ownfluid.txt" + $(if ($ownFluidLines.Count) { ': ' + ($ownFluidLines -join '; ') } else { ', no options' }) + ')' + $(if ($StartMode -ne 'enhanced') { "; the run starts in $StartMode, and only fluids created in Mode 3 are UnhobbleX's." } else { '.' }))
    } elseif ($ownFluidStray) { [IO.File]::Delete($ownFluidFile); Write-Output 'par_ll_ownfluid.txt taken away for this run (put back afterwards).' }
    $bgFile = Join-Path $dir 'par_bgactive.txt'
    if ($Foreground) { Remove-Item -LiteralPath $bgFile -ErrorAction SilentlyContinue } else { [IO.File]::WriteAllText($bgFile, '') }
    $where = if ($Foreground -or (Test-Path -LiteralPath (Join-Path $dir 'par_frontlaunch.txt'))) { 'window in front' } else { 'window in the background' }
    if (-not (Get-Process steam -ErrorAction SilentlyContinue)) {               # without Steam the game restarts itself through Steam (the benchmark tool then loses it)
        $steamExe = try { (Get-ItemProperty -LiteralPath 'HKCU:\Software\Valve\Steam').SteamExe } catch { $null }
        if ($steamExe -and (Test-Path -LiteralPath $steamExe)) {
            Write-Output 'Starting Steam first...'
            Start-Process -FilePath $steamExe -ArgumentList '-silent'
            for ($t = 0; $t -lt 90 -and -not (Get-Process steamwebhelper -ErrorAction SilentlyContinue); $t++) { Start-Sleep -Seconds 1 }
            Start-Sleep -Seconds 10
        }
    }
    if ($takeLines) { [IO.File]::Delete((Join-Path $dir 'physx_loader.log')) }   # (backed up) an older log must not end the new take
    $script:takeOver = $false
    if ($map) {
        $proc = Start-Process -FilePath $exe -ArgumentList '-map', $map -WorkingDirectory $dir -PassThru
        Write-Output "Metro: Last Light started at level $map ($($display.Label), Advanced PhysX, mode $StartMode$modeThreads). $(if($Seconds){"Closes after $Seconds s."}else{'Auto-close off; close the game when finished.'})"
    } else {
        $mbcfg = Join-Path $dir 'frontline.mbcfg'
        if ($is2033 -and (Test-Path -LiteralPath $mbcfg)) {
            $xml = [IO.File]::ReadAllText($mbcfg) -replace '<runs>\d+</runs>', '<runs>1</runs>' -replace '<physx>\w+</physx>', '<physx>True</physx>'
            $xml=$xml -replace '<res_w>\d+</res_w>',("<res_w>"+$display.Width+"</res_w>") -replace '<res_h>\d+</res_h>',("<res_h>"+$display.Height+"</res_h>")
            if(!$display.Windowed){                                           # fullscreen: the tool's top choices (DirectX 11, Very High, MSAA 4X, AF 16X, tessellation, DOF)
                $xml=$xml -replace '<dx_api>\d+</dx_api>','<dx_api>2</dx_api>' -replace '<quality>\d+</quality>','<quality>3</quality>' -replace '<antialiasing>\d+</antialiasing>','<antialiasing>1</antialiasing>' -replace '<texture_filtering>\d+</texture_filtering>','<texture_filtering>1</texture_filtering>' -replace '<tesselation>\w+</tesselation>','<tesselation>True</tesselation>' -replace '<dof>\w+</dof>','<dof>True</dof>'
            }
            [IO.File]::WriteAllText($mbcfg, $xml)
        }
        $tool = Start-Process -FilePath (Join-Path $dir $benchName) -WorkingDirectory $dir -PassThru
        for ($t = 0; $t -lt 60 -and $tool.MainWindowHandle -eq [IntPtr]::Zero; $t++) { Start-Sleep -Milliseconds 500; $tool.Refresh() }
        Start-Sleep -Seconds 2
        if (-not $is2033) {
            $problem = [MetroWin]::PrepareLastLight($tool.MainWindowHandle,$display.Width,$display.Height)
            if ($problem) { throw "Metro: Last Light benchmark tool: $problem." }
            Write-Output 'Benchmark preset added: 1 run, Advanced PhysX on.'
            if (!$display.Windowed) {
                $problem = [MetroWin]::MaxGraphics($tool.MainWindowHandle, $false)
                if ($problem) { throw "Metro: Last Light benchmark tool: $problem." }
                Write-Output 'Fullscreen: highest graphics settings for this run (DirectX 11, Very High, SSAA, AF 16X, Very High tessellation, normal motion blur).'
            }
        } else {
            $problem=[MetroWin]::Prepare2033($tool.MainWindowHandle,$display.Width,$display.Height)
            if($problem){throw "Metro 2033 benchmark tool: $problem."}
            if(!$display.Windowed){
                $problem=[MetroWin]::MaxGraphics($tool.MainWindowHandle,$true)
                if($problem){throw "Metro 2033 benchmark tool: $problem."}
                Write-Output ('Fullscreen: highest graphics settings for this run (DirectX 11, Very High, MSAA 4X, AF 16X, depth of field, tessellation)'+$(if([MetroWin]::Skipped){'; not available: '+[MetroWin]::Skipped}else{''})+'.')
            }
        }
        $clicked = $false
        for ($t = 0; $t -lt 60 -and -not $clicked; $t++) { Start-Sleep -Milliseconds 500; $clicked = [MetroWin]::Click([uint32]$tool.Id, $runButton) }
        if (-not $clicked) { throw "Could not find the benchmark tool's '$runButton' button." }
        Write-Output "Benchmark tool started ('$runButton' pressed); waiting for the game..."
        for ($t = 0; $t -lt 240 -and -not $proc; $t++) { Start-Sleep -Milliseconds 500; $proc = @(Live $exeName) | Select-Object -First 1 }
        if (-not $proc) { throw 'The benchmark tool did not start the game.' }
        Write-Output "Built-in benchmark running ($where, Advanced PhysX, mode $StartMode$modeThreads). $(if($Seconds){"Closes when the run ends or after $Seconds s."}else{'Auto-close off; the game can still exit when its built-in benchmark finishes.'})"
    }
    $deadline = (Get-Date).AddSeconds($Seconds)
    while ($true) {
        $startedAt = Get-Date
        $script:gameHadWindow = $false
        for ($t = 0; $t -lt 30; $t++) { Observe-GameWindow $proc; if ([MetroWin]::AnswerNo([uint32]$proc.Id)) { Write-Output 'Answered the safe-mode question with No.'; break }; if (-not (Alive $proc)) { break }; Start-Sleep -Milliseconds 500 }
        $waitMilliseconds=if($Seconds -eq 0){-1}else{[int][Math]::Max(0, ($deadline - (Get-Date)).TotalMilliseconds)}
        if (-not (Wait-Exit $proc $waitMilliseconds -ObserveGame)) {
            Write-Output $(if ($script:takeOver) { 'Fire take finished; closing the game.' } else { 'Time limit reached; closing the game.' })
            [void]$proc.CloseMainWindow()
            if (-not (Wait-Exit $proc 15000)) { Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue; [void](Wait-Exit $proc 10000) }
            break
        }
        # Started while Steam is not running, the game starts Steam, quits, and Steam starts it again with the same arguments: follow that copy.
        $next = $null
        if (Test-StartupHandoff $script:gameHadWindow ((Get-Date) - $startedAt).TotalSeconds) {
            Write-Output 'Game startup exited before opening a window; waiting for Steam to relaunch it...'
            for ($t = 0; $t -lt 120 -and -not $next; $t++) { Start-Sleep -Milliseconds 500; $next = @(Live $exeName) | Where-Object { $_.Id -ne $proc.Id } | Select-Object -First 1 }
        }
        if (-not $next) { Write-Output 'The game exited.'; break }
        Write-Output 'Steam restarted the game; following the new process.'
        $proc = $next
    }
} finally {
    Write-Output 'Finishing scene; closing the benchmark tool and restoring settings...'
    Stop-All
    $log = Join-Path $dir 'physx_loader.log'
    if (Test-Path -LiteralPath $log) { Copy-Item -LiteralPath $log -Destination (Join-Path $run 'physx_loader.run.log') -ErrorAction SilentlyContinue }
    if (Test-Path -LiteralPath (Join-Path $run 'physx_loader.run.log')) { Write-Output "[metro-loader-log] $(Join-Path $run 'physx_loader.run.log')" }
    Restore-Run $run
    $new = @(Get-ChildItem -LiteralPath $resultsDir -Directory -ErrorAction SilentlyContinue | Where-Object { $before -notcontains $_.Name } | Sort-Object Name)
    if ($new.Count) {
        Write-Output "Benchmark results: $($new[-1].FullName)"
        $report = Join-Path $new[-1].FullName 'metro_report.html'                # Last Light's report lists the options the run used
        if (Test-Path -LiteralPath $report) {
            $text = [regex]::Replace([IO.File]::ReadAllText($report), '<[^>]+>', ' ')
            if ($text -match 'Options:\s*(.+?)\s*Run 0') { Write-Output ('Benchmark options: ' + ($Matches[1] -replace '\s+', ' ')) }
            if ($text -match 'Advanced PhysX:\s*Disabled') { Write-Output 'Warning: the benchmark ran with Advanced PhysX disabled.' }
            if ($text -match 'Average Framerate:\s*([\d.,]+)') { Write-Output "Average framerate: $($Matches[1])" }
        }
    }
    if ($env:UNHOBBLEX_SCENE_CLEANUP_RECEIPT) { [IO.File]::WriteAllText($env:UNHOBBLEX_SCENE_CLEANUP_RECEIPT, 'complete') }
}
if ($takeLines) {
    $runLog = Join-Path $run 'physx_loader.run.log'
    $text = if (Test-Path -LiteralPath $runLog) { [IO.File]::ReadAllText($runLog) } else { '' }
    $window = [regex]::Match($text, '(?m)par/metro/take: replay window (\d+ \d+ \d+)\s*$')
    $failure = [regex]::Match($text, '(?m)par/metro/take: replay failed: ([^\r\n]+)')
    if ($window.Success) { Write-Output ('[metro-replay-window] ' + $window.Groups[1].Value) }
    elseif ($failure.Success) { throw "Fire take failed: $($failure.Groups[1].Value.Trim())" }
    else { throw 'The fire take did not complete its replay window. See physx_loader.run.log in the backup folder.' }
}
