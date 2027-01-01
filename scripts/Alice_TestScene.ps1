# Alice_TestScene.ps1 - Alice: Madness Returns test scenes, reached with no one at the keyboard: a story map at its start (-Map), or a
# chapter point loaded through the main menu's Chapter Select (-Chapter, -Point), where Alice has that point's weapons and can fire one.
# Map scenes: the game starts with no command line (Steam asks the player to confirm any arguments) and boots straight into the map: its startup map,
# [URL] LocalMap in AliceEngine.ini (normally the front end, AliceEntry.umap), is set to the map for the run. No autosave notice, title
# screen or menu comes up, and nothing is typed. The end of the load is read from the loader's frame ring (PhysXParCtl_<pid>): the loading
# screen runs at 30 fps (MadnessPatch's FixHighFPSLoading), and gameplay runs faster. -Seconds counts from the moment the map has loaded;
# the game is then closed with the console's "exit" (F2 and the command are posted to the game window only, as ArkhamCity_Benchmark.ps1
# posts Escape; nothing else is clicked or typed).
# Needs MadnessPatch (github.com/Wemino/MadnessPatch: dinput8.dll and MadnessPatch.ini beside the exe): it keeps physics at 30 Hz above
# 30 fps, lifts the frame cap, skips the EA intro and turns on the console that closes the game.
# The scene launcher (FixPhysx_SceneLauncher.ps1) puts the UnhobbleX loader and the window files into Binaries\Win32\PhysXLocal, the folder
# the game loads PhysXLoader.dll from, and restores them. This script backs up, and restores verified by hash, what it changes itself:
#   Documents\My Games\Alice Madness Returns\AliceGame\Config\AliceEngine.ini   [URL] LocalMap=<map>.umap, PhysXLevel=2 (High), resolution,
#                                                                              Fullscreen (the game rewrites the file on exit)
#   ...\AliceGame\CheckPoint (every file)       a map can reach a checkpoint and autosave: the player's saves come back as they were,
#                                               and what the run added is taken away
#   Binaries\Win32\MadnessPatch.ini             EnableConsole=1, UseWindowed, SkipEAIntro=1, ShowProfileCreation=0, MaxFPS (-MaxFps),
#                                               FixHighFPSPhysX=1 (physics at 30 Hz at any frame rate), FixHighFPSLoading=1;
#                                               -NoHighFpsFixes: the patch's other high frame rate fixes and FixHighFPSPhysX = 0;
#                                               with -MaxFps 31 in UnhobbleX+ FixHighFPSLoading = 0 too: only UnhobbleX's own unlock
#   Binaries\Win32\dinput8.dll                  -NoMadnessPatch: taken away for the run (no console: the game is closed by its window)
#   Binaries\Win32\PhysXLocal\physx_par.txt     threads for the hook ('0' = start in Off)
#   ...\AliceGame\Config\AliceInput.ini         the game keeps the console's history in it
# Chapter-point scenes: Chapter Select is only on the main menu of a profile that has finished the game. That profile's CheckPoint folder
# (PC_ProfileList.sav and the profile's folder) is taken from -ProfileSaves (by default alice-chapter-select in the UnhobbleX data folder) and
# put in place of the player's saves for the run; the player's saves come back afterwards, verified by hash. The game boots the front end
# (LocalMap=AliceEntry.umap); keys posted to the game window pass the autosave notice and the title, open Chapter Select, the chapter
# and the point, and confirm "Load this Chapter Point?" (it deletes only the run's copy of the saves). The menus act on a key press and
# again on its release, so Enter is posted as a release alone. After the load the console's TryToCancelMatinee (Space's command; a
# posted Space does not reach it) skips a cutscene.
# Save scenes (-SaveProfile <folder>): a kept CheckPoint folder from the UnhobbleX data folder (a profile saved at a checkpoint, e.g. alice-ruin-save:
# Barrelbottom Revisited at the Colossal Ruin) is put in place of the player's saves the same way, and the main menu's Continue loads it.
# With -Fire pepper, God mode is turned on and the Pepper Grinder is fired from the console: one RangeWeaponFirePress keeps it firing,
# through its overheat pauses, until the game closes. -Seconds then counts from the first shot.
param(
    [Parameter(Mandatory = $true)][string]$GameDirectory,                # Binaries\Win32
    [ValidateSet('window1080','window720','fullscreen')][string]$DisplayMode = 'window1080',
    [ValidatePattern('^Chapter[1-6](_[LW][1-3])?_P$')][string]$Map,
    [ValidateRange(0, 6)][int]$Chapter = 0,                              # with -Point: a chapter point (Chapter Select's order, from 0)
    [ValidateRange(0, 10)][int]$Point = 0,
    [ValidateSet('none', 'pepper')][string]$Fire = 'none',
    # The boss can knock the shot out of Alice's hands for good. Fire again every n seconds (0 = never; the console flashes up each time).
    # UNHOBBLEX_ALICE_REFIRE sets it through the launcher.
    [ValidateRange(0, 300)][int]$RefireSeconds = $(if ($env:UNHOBBLEX_ALICE_REFIRE) { [int]$env:UNHOBBLEX_ALICE_REFIRE } else { 0 }),
    [ValidateRange(0, 300)][int]$SettleSeconds = 0,                      # extra wait after the load and the skipped cutscene
    [string]$ProfileSaves,
    [ValidatePattern('^[A-Za-z0-9_-]*$')][string]$SaveProfile = '',     # a save scene: this folder of the UnhobbleX data folder, loaded with Continue
    [ValidateRange(0, 5)][int]$ContinueUp = 0,                           # Up presses from the main menu's first choice to Continue
    [ValidatePattern('^(-?\d{1,6},-?\d{1,6},-?\d{1,6},-?\d{1,5})?$')][string]$Teleport = '',   # after the load: BugItGo to x,y,z facing yaw (Unreal units), then Walk
    [ValidateRange(0, 60)][int]$TeleportWait = 12,                       # seconds after the jump spent skipping its fight's intro cinematic
    [ValidateRange(0, 3600)][int]$Seconds = 90,
    [ValidateSet('off', 'exact', 'enhanced')][string]$StartMode = 'exact',   # enhanced: UnhobbleX+ with the unified physics core on
    [ValidateRange(1, 32)][int]$Threads = 8,
    [ValidateRange(0, 1000)][int]$MaxFps = 0,                            # MadnessPatch's [Graphics] MaxFPS for the run (0 = leave it; 120 by default)
    [switch]$NoVsync,                                                    # UseVsync=False for the run (the frame rate is otherwise held at the monitor's rate)
    [switch]$NoHighFpsFixes,                                             # a trial of what the frame limit alone would do: MadnessPatch's fixes for high frame rates off (loading stays held at 30 fps: the load is timed by it)
    [switch]$NoMadnessPatch,                                             # the game as it is without the patch (maps and chapter points; cutscenes play)
    [switch]$Measure,                                                    # loader logs for profiling: frame rate every 5 s, PhysX's profiler zones
    [ValidatePattern('^(par_[a-z0-9_]+\.txt)?(,par_[a-z0-9_]+\.txt)*$')][string]$LoaderFlags = '',   # extra loader flag files for the run (e.g. par_nosptab.txt), comma-separated
    [switch]$DryRun,
    [string]$RestoreOnly
)
$ErrorActionPreference = 'Stop'
$UxRoot = if ((Split-Path $PSScriptRoot -Leaf) -eq 'scripts') { Split-Path $PSScriptRoot } else { $PSScriptRoot }   # repo root in the source tree; the extracted copy keeps everything flat
. (Join-Path $UxRoot 'tools\SceneDisplay.ps1')
$display = Get-UnhobbleXSceneDisplay -Mode $DisplayMode
if (-not $PSBoundParameters.ContainsKey('Threads')) { $Threads = [Math]::Max(2, [Math]::Min(8, [Environment]::ProcessorCount)) }   # measured with 8 (docs/ALICE_MADNESS_RETURNS_AUDIT.md)
$dataRoot = if ($env:UNHOBBLEX_DATA) { $env:UNHOBBLEX_DATA } else { Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'UnhobbleX' }
trap {                                                                     # the panel shows only the last lines; keep the full error
    try { $f = Join-Path $dataRoot 'alice-scenes'; New-Item -ItemType Directory -Force -Path $f | Out-Null
          ("$(Get-Date -Format s) $($_.Exception.Message)`r`n$($_.InvocationInfo.PositionMessage)`r`n$($_.ScriptStackTrace)") | Set-Content -LiteralPath (Join-Path $f 'last-error.txt') } catch { }
    break
}
$dir = [IO.Path]::GetFullPath($GameDirectory)
$exe = Join-Path $dir 'AliceMadnessReturns.exe'
$loaderDir = Join-Path $dir 'PhysXLocal'
$patchIni = Join-Path $dir 'MadnessPatch.ini'
$userDir = Join-Path ([Environment]::GetFolderPath('MyDocuments')) 'My Games\Alice Madness Returns\AliceGame'
$engineIni = Join-Path $userDir 'Config\AliceEngine.ini'
$inputIni = Join-Path $userDir 'Config\AliceInput.ini'
$saveDir = Join-Path $userDir 'CheckPoint'
$saveRoute = [bool]$SaveProfile
$pointRoute = $Chapter -gt 0 -or $saveRoute                                 # both go through the main menu with a profile put in place
if ($NoMadnessPatch) {
    if ($saveRoute -or $Teleport) { throw '-NoMadnessPatch does not work with this scene: it needs the patch''s console.' }
    $Fire = 'none'                                                         # the console fires the weapon, too
}
$label = if ($saveRoute) { "the save $SaveProfile" } elseif ($pointRoute) { "Chapter $Chapter, chapter point $Point" } else { $Map }

function Hash($path) {                                                     # .NET directly: Get-FileHash is missing when PSModulePath comes from PowerShell 7
    $sha = [Security.Cryptography.SHA256]::Create(); $fs = [IO.File]::OpenRead($path)
    try { [BitConverter]::ToString($sha.ComputeHash($fs)).Replace('-', '') } finally { $fs.Dispose(); $sha.Dispose() }
}
function Game-Running { return Test-UnhobbleXSceneGameRunning 'AliceMadnessReturns' }
function Put-Back([string]$path, [bool]$existed, [string]$backup, [string]$sha256) {
    for ($attempt = 0; ; ++$attempt) {                                      # handles can outlive the process briefly
        try {
            if ($existed) { if (-not (Test-Path -LiteralPath $path) -or (Hash $path) -ne $sha256) { [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($path)) | Out-Null; Copy-Item -LiteralPath $backup -Destination $path -Force } }
            elseif (Test-Path -LiteralPath $path) { Remove-Item -LiteralPath $path -Force }
            break
        } catch { if ($attempt -ge 9) { throw }; Start-Sleep -Milliseconds 300 }
    }
    if ($existed) { if ((Hash $path) -ne $sha256) { throw "Restored file does not match its backup: $path" } }
    elseif (Test-Path -LiteralPath $path) { throw "Could not remove the added file: $path" }
}
function Restore-Run($run) {
    $manifest = Get-Content -Raw -LiteralPath (Join-Path $run 'manifest.json') | ConvertFrom-Json
    if (Game-Running) { throw 'Close Alice: Madness Returns before restoring.' }
    $verified = 0
    foreach ($entry in @($manifest.files)) { Put-Back $entry.path $entry.existed (Join-Path $run $entry.backup) $entry.sha256; ++$verified }
    $saves = $manifest.saves; $removed = 0
    $root = [IO.Path]::GetFullPath([string]$saves.root)
    if (-not $root.EndsWith('\AliceGame\CheckPoint', [StringComparison]::OrdinalIgnoreCase)) { throw "Unexpected save folder in the backup: $root" }
    $known = @{}; foreach ($f in @($saves.files)) { $known[([string]$f.rel).ToLowerInvariant()] = $true }
    $dirs = @{}; foreach ($d in @($saves.dirs)) { if ($d) { $dirs[([string]$d).ToLowerInvariant()] = $true } }
    if (Test-Path -LiteralPath $root) {                                     # what the run added goes, then empty folders it added
        foreach ($file in @(Get-ChildItem -LiteralPath $root -Recurse -File -Force)) {
            $rel = $file.FullName.Substring($root.Length).TrimStart('\')
            if (-not $known.ContainsKey($rel.ToLowerInvariant())) { Put-Back $file.FullName $false $null $null; ++$removed }
        }
    }
    foreach ($f in @($saves.files)) { Put-Back (Join-Path $root $f.rel) $true (Join-Path $run $f.backup) $f.sha256; ++$verified }
    if (Test-Path -LiteralPath $root) {
        foreach ($d in @(Get-ChildItem -LiteralPath $root -Recurse -Directory -Force | Sort-Object { $_.FullName.Length } -Descending)) {
            $rel = $d.FullName.Substring($root.Length).TrimStart('\')
            if (-not $dirs.ContainsKey($rel.ToLowerInvariant()) -and -not (Get-ChildItem -LiteralPath $d.FullName -Force)) { Remove-Item -LiteralPath $d.FullName -Force }
        }
        if (-not $saves.existed -and -not (Get-ChildItem -LiteralPath $root -Force)) { Remove-Item -LiteralPath $root -Force }
    }
    Write-Output "Restored and verified $verified files$(if ($removed) { ", took away $removed the run added" })."
}

if ($RestoreOnly) { Restore-Run ([IO.Path]::GetFullPath($RestoreOnly)); exit 0 }
if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) { throw "AliceMadnessReturns.exe not found in $dir" }
if (-not (Test-Path -LiteralPath (Join-Path $loaderDir 'PhysXLoader.dll') -PathType Leaf)) { throw "PhysXLocal\PhysXLoader.dll not found in $dir" }
if (-not (Test-Path -LiteralPath (Join-Path $dir 'dinput8.dll') -PathType Leaf) -or -not (Test-Path -LiteralPath $patchIni -PathType Leaf) -or
    -not ([IO.File]::ReadAllText($patchIni)).Contains('EnableConsole')) {
    throw "Alice scenes need MadnessPatch (github.com/Wemino/MadnessPatch): it keeps physics right above 30 fps and its console closes the game. Put its dinput8.dll and MadnessPatch.ini into $dir."
}
if (-not (Test-Path -LiteralPath $engineIni -PathType Leaf)) { throw 'AliceEngine.ini not found: start Alice: Madness Returns once first.' }
if ($saveRoute) {
    if (-not $ProfileSaves) { $ProfileSaves = Join-Path $dataRoot $SaveProfile }
    $ProfileSaves = [IO.Path]::GetFullPath($ProfileSaves)
    if (-not (Test-Path -LiteralPath (Join-Path $ProfileSaves 'PC_ProfileList.sav') -PathType Leaf)) { throw "This scene needs its saved profile in $ProfileSaves (a CheckPoint folder: PC_ProfileList.sav and the profile's folder)." }
} elseif ($pointRoute) {
    $pointCounts = @(0, 10, 11, 11, 8, 11, 5)                             # Chapter Select's points per chapter ([Engine.CheckPointManager] order)
    if ($Point -ge $pointCounts[$Chapter]) { throw "Chapter $Chapter has $($pointCounts[$Chapter]) chapter points (0 to $($pointCounts[$Chapter] - 1))." }
    if (-not $ProfileSaves) { $ProfileSaves = Join-Path $dataRoot 'alice-chapter-select' }
    $ProfileSaves = [IO.Path]::GetFullPath($ProfileSaves)
    if (-not (Test-Path -LiteralPath (Join-Path $ProfileSaves 'PC_ProfileList.sav') -PathType Leaf)) {
        throw "Chapter-point scenes need the saves of a profile that has finished the game (its main menu has Chapter Select). Copy the contents of that CheckPoint folder (Documents\My Games\Alice Madness Returns\AliceGame\CheckPoint: PC_ProfileList.sav and the profile's folder) into $ProfileSaves. Your own saves are not touched by the run."
    }
} else {
    if (-not $Map) { throw 'Give -Map, or -Chapter and -Point.' }
    $cooked = [IO.Path]::GetFullPath((Join-Path $dir '..\..\AliceGame\CookedPC\Maps'))
    if (-not (Get-ChildItem -LiteralPath $cooked -Recurse -Filter "$Map.umap" -ErrorAction SilentlyContinue | Select-Object -First 1)) { throw "Map package not found: $Map.umap under $cooked" }
}
if (Game-Running) { throw 'Close Alice: Madness Returns before starting a test scene.' }
$profiles = Test-Path -LiteralPath (Join-Path $saveDir 'PC_ProfileList.sav')
if ($DryRun) {
    [pscustomobject]@{ Game = 'Alice: Madness Returns'; Directory = $dir; Scene = $label; Fire = $Fire; Window = $display.Label; StartMode = $StartMode; Threads = $Threads
        Seconds = $Seconds; Profile = $(if ($pointRoute) { $ProfileSaves } else { $profiles }); FilesChangedAndRestored = "$engineIni, $inputIni, $patchIni, $(Join-Path $loaderDir 'physx_par.txt'), every file in $saveDir" }
    exit 0
}

# ------------------------------------------------------------------ game window input and the loader's live block
if (-not ('UnhobbleXAliceWin' -as [type])) {
Add-Type -ReferencedAssemblies System.Drawing, System.Core -TypeDefinition @'
using System; using System.Drawing; using System.Runtime.InteropServices; using System.IO.MemoryMappedFiles;
public static class UnhobbleXAliceWin {
    [StructLayout(LayoutKind.Sequential)] struct RECT { public int L, T, R, B; }
    [DllImport("user32.dll")] static extern bool GetClientRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] static extern bool PrintWindow(IntPtr h, IntPtr dc, uint flags);
    [DllImport("user32.dll")] static extern bool PostMessage(IntPtr h, uint msg, IntPtr w, IntPtr l);
    static Bitmap Grab(IntPtr h) {                                          // the game window's own picture (never the desktop)
        RECT r; if (!GetClientRect(h, out r) || r.R < 64 || r.B < 36) return null;
        var full = new Bitmap(r.R, r.B);
        using (var g = Graphics.FromImage(full)) { IntPtr dc = g.GetHdc(); try { if (!PrintWindow(h, dc, 3)) { full.Dispose(); return null; } } finally { g.ReleaseHdc(dc); } }
        return full;
    }
    // The full console covers the upper part of the picture with pure black. 1 = shown, 0 = not shown, -1 = unknown (no picture, or nothing
    // drawn below it either: a fullscreen window gives PrintWindow no picture).
    public static int ConsoleState(IntPtr h) {
        using (var full = Grab(h)) {
            if (full == null) return -1;
            int dark = 0, n = 0, lit = 0;
            for (int x = full.Width / 4; x < full.Width * 3 / 4; x += 16) {
                for (int y = full.Height / 5; y < full.Height / 2; y += 16) { var c = full.GetPixel(x, y); n++; if (c.R + c.G + c.B < 6) dark++; }
                for (int y = full.Height * 3 / 4; y < full.Height - 8; y += 16) { var c = full.GetPixel(x, y); if (c.R + c.G + c.B >= 12) lit++; }
            }
            if (lit == 0) return -1;
            return dark > n * 97 / 100 ? 1 : 0;
        }
    }
    public static void Text(IntPtr h, string t) { foreach (char c in t) { PostMessage(h, 0x102, (IntPtr)c, (IntPtr)1); System.Threading.Thread.Sleep(15); } }
    public static void Key(IntPtr h, int vk, int scan) { PostMessage(h, 0x100, (IntPtr)vk, (IntPtr)(1 | (scan << 16))); System.Threading.Thread.Sleep(80); KeyUp(h, vk, scan); }
    public static void KeyUp(IntPtr h, int vk, int scan) { PostMessage(h, 0x101, (IntPtr)vk, unchecked((IntPtr)(int)(0xC0000001u | (uint)(scan << 16)))); }
    // The loader's live block (loader/par_ctl.h): frames_total at 0x1404, clock_ms at 0x1408, a ring of 2048 frames {float ms; uint t_ms; uint flags} at 0x1410.
    static MemoryMappedFile file; static MemoryMappedViewAccessor ctl;
    public static bool Open(int pid) {
        try { file = MemoryMappedFile.OpenExisting("PhysXParCtl_" + pid, MemoryMappedFileRights.Read); ctl = file.CreateViewAccessor(0, 32768, MemoryMappedFileAccess.Read); return true; }
        catch (Exception) { return false; }
    }
    public static uint Frames() { return ctl == null ? 0 : ctl.ReadUInt32(0x1404); }
    public static uint Steps() { return ctl == null ? 0 : ctl.ReadUInt32(0xA0); }      // hist_total: PhysX stage calls so far
    public static uint SphFluids() { return ctl == null ? 0 : ctl.ReadUInt32(0x50); }  // fluids_sph: SPH fluids the game has created so far
    // Frames in the last windowMs milliseconds of the ring and their mean frame time. clock_ms is updated only every 100 ms while each
    // frame carries its own time, so the newest frame can be later than clock_ms: "now" is the later of the two (during a stall the
    // newest frame gets old and clock_ms moves on).
    public static double RecentMeanMs(uint windowMs, out int count) {
        count = 0; if (ctl == null) return 0;
        uint total = ctl.ReadUInt32(0x1404), now = ctl.ReadUInt32(0x1408); double sum = 0;
        if (total == 0) return 0;
        uint newest = ctl.ReadUInt32(0x1410 + (int)((total - 1) % 2048) * 12 + 4);
        if ((int)(newest - now) > 0) now = newest;
        for (uint i = 1; i <= 2047 && i <= total; i++) { int off = 0x1410 + (int)((total - i) % 2048) * 12; uint t = ctl.ReadUInt32(off + 4); if ((int)(now - t) > (int)windowMs) break; sum += ctl.ReadSingle(off); count++; }
        return count > 0 ? sum / count : 0;
    }
}
'@
}
$keyCodes = @{ Enter = @(0x0D, 0x1C); F2 = @(0x71, 0x3C); Backspace = @(0x08, 0x0E); Down = @(0x28, 0x50); Up = @(0x26, 0x48); Right = @(0x27, 0x4D); Space = @(0x20, 0x39) }
function Send-Key([string]$name) { [UnhobbleXAliceWin]::Key($script:window, $keyCodes[$name][0], $keyCodes[$name][1]) }
function Send-KeyUp([string]$name) { [UnhobbleXAliceWin]::KeyUp($script:window, $keyCodes[$name][0], $keyCodes[$name][1]) }
# Opens the console if it is not known to be open, then types the command. A key press after the console key lets typed text through
# (until then the console swallows it), so a Backspace goes first.
function Send-Console([string]$command) {
    if ([UnhobbleXAliceWin]::ConsoleState($script:window) -ne 1) { Send-Key 'F2'; Start-Sleep -Milliseconds 1500 }
    Send-Key 'Backspace'; Start-Sleep -Milliseconds 300
    [UnhobbleXAliceWin]::Text($script:window, $command); Start-Sleep -Milliseconds 400
    Send-Key 'Enter'
}
# 'loaded': 2 s of frames faster than 20 ms each on average (gameplay; the loading screen runs at 30 fps), held for 3 s.
function Wait-MapLoaded([double]$timeout) {
    $t0 = Get-Date; $fastSince = $null
    while (((Get-Date) - $t0).TotalSeconds -lt $timeout) {
        Start-Sleep -Milliseconds 250
        if ($script:game.HasExited) { throw 'Alice: Madness Returns closed while the map was loading.' }
        $n2 = 0; $mean = [UnhobbleXAliceWin]::RecentMeanMs(2000, [ref]$n2)
        if ($n2 -ge 90 -and $mean -lt 20) { if (-not $fastSince) { $fastSince = Get-Date } elseif (((Get-Date) - $fastSince).TotalSeconds -ge 3) { return 'loaded' } }
        else { $fastSince = $null }
    }
    return 'timeout'
}
# A loading screen (30 fps) within $timeout seconds: a second of frames slower than 25 ms each on average.
function Wait-Loading([double]$timeout) {
    $t0 = Get-Date
    while (((Get-Date) - $t0).TotalSeconds -lt $timeout) {
        Start-Sleep -Milliseconds 250
        if ($script:game.HasExited) { throw 'Alice: Madness Returns closed while a chapter point was being loaded.' }
        $n1 = 0; $mean = [UnhobbleXAliceWin]::RecentMeanMs(1000, [ref]$n1)
        if ($n1 -ge 15 -and $mean -gt 25) { return $true }
    }
    return $false
}
function Close-Console {
    Send-Key 'F2'; Start-Sleep -Milliseconds 800
    if ([UnhobbleXAliceWin]::ConsoleState($script:window) -eq 1) { Send-Key 'F2'; Start-Sleep -Milliseconds 800 }
}
# Front end to the chapter point. The autosave notice takes Enter at once; the title takes it once its "Press ENTER" is up (about 6 s);
# the main menu then has New Game+ chosen, with Chapter Select below it. Chapter Select starts on chapter 1, a chapter's list on its
# first point, and the confirmation on Back.
function Enter-Continue {                                                  # the main menu's Continue loads the profile's checkpoint
    if ((Wait-MapLoaded 120) -ne 'loaded') { throw 'The title screen did not come up within 2 minutes.' }
    Start-Sleep -Seconds 1; Send-Key 'Enter'; Start-Sleep -Seconds 8; Send-Key 'Enter'; Start-Sleep -Seconds 3
    for ($k = 0; $k -lt $ContinueUp; $k++) { Send-Key 'Up'; Start-Sleep -Milliseconds 600 }
    Send-KeyUp 'Enter'
    if (-not (Wait-Loading 25)) { throw "The save did not start loading: Continue was not reached ($ContinueUp Up presses from the first choice)." }
}
function Enter-ChapterPoint {
    if ((Wait-MapLoaded 120) -ne 'loaded') { throw 'The title screen did not come up within 2 minutes.' }
    Start-Sleep -Seconds 1; Send-Key 'Enter'; Start-Sleep -Seconds 8; Send-Key 'Enter'; Start-Sleep -Seconds 2   # the title's prompt: 5 to 7 s
    if ($NoMadnessPatch) { Start-Sleep -Seconds 1; Send-KeyUp 'Enter'; Start-Sleep -Seconds 3 }   # without the patch the game asks for a profile first: take the one there is
    Send-Key 'Down'; Start-Sleep -Milliseconds 600
    Send-KeyUp 'Enter'; Start-Sleep -Milliseconds 1500                       # Chapter Select
    for ($k = 1; $k -lt $Chapter; $k++) { Send-Key 'Down'; Start-Sleep -Milliseconds 400 }
    Send-KeyUp 'Enter'; Start-Sleep -Milliseconds 1500                       # the chapter's points
    for ($k = 0; $k -lt $Point; $k++) { Send-Key 'Down'; Start-Sleep -Milliseconds 400 }
    Send-KeyUp 'Enter'; Start-Sleep -Milliseconds 1000                       # "Load this Chapter Point?"
    Send-Key 'Right'; Start-Sleep -Milliseconds 600
    Send-KeyUp 'Enter'                                                       # Confirm
    if (-not (Wait-Loading 25)) { throw "The chapter point did not start loading: Chapter Select was not reached. Is the profile in $ProfileSaves one that has finished the game?" }
}

# ------------------------------------------------------------------ backup
$run = Join-Path $dataRoot ('alice-scenes\' + (Get-Date -Format 'yyyyMMdd-HHmmss'))
New-Item -ItemType Directory -Force -Path $run | Out-Null
$i = 0
$patchDll = @(if ($NoMadnessPatch) { Join-Path $dir 'dinput8.dll' })
$flagFiles = @($LoaderFlags -split ',' | Where-Object { $_ } | ForEach-Object { Join-Path $loaderDir $_ })
if ($StartMode -eq 'enhanced') {                                          # the mode, and the panel's unified core checkbox (its file is left alone while an open panel keeps it)
    $flagFiles += Join-Path $loaderDir 'par_enhanced.txt'
    $ownMarker = Join-Path $loaderDir 'unhobblex_own_effects.txt'
    if (-not (Test-Path -LiteralPath $ownMarker)) { $flagFiles += $ownMarker }
}
$files = foreach ($path in @($engineIni, $patchIni, (Join-Path $loaderDir 'physx_par.txt'), $inputIni, (Join-Path $loaderDir 'par_fpslog.txt'), (Join-Path $loaderDir 'par_prof.txt')) + $flagFiles + $patchDll) {
    $existed = Test-Path -LiteralPath $path; $name = "$i.bin"; ++$i
    if ($existed) { Copy-Item -LiteralPath $path -Destination (Join-Path $run $name) }
    [pscustomobject]@{ path = $path; existed = $existed; backup = $name; sha256 = $(if ($existed) { Hash (Join-Path $run $name) } else { $null }) }
}
$saveFiles = @(); $saveDirs = @()
if (Test-Path -LiteralPath $saveDir) {
    New-Item -ItemType Directory -Force -Path (Join-Path $run 'saves') | Out-Null
    foreach ($d in @(Get-ChildItem -LiteralPath $saveDir -Recurse -Directory -Force)) { $saveDirs += $d.FullName.Substring($saveDir.Length).TrimStart('\') }
    foreach ($f in @(Get-ChildItem -LiteralPath $saveDir -Recurse -File -Force)) {
        $name = "saves\$i.bin"; ++$i
        Copy-Item -LiteralPath $f.FullName -Destination (Join-Path $run $name)
        $saveFiles += [pscustomobject]@{ rel = $f.FullName.Substring($saveDir.Length).TrimStart('\'); backup = $name; sha256 = (Hash (Join-Path $run $name)) }
    }
}
@{ game = 'Alice: Madness Returns'; directory = $dir; scene = $label; files = @($files)
   saves = @{ root = $saveDir; existed = (Test-Path -LiteralPath $saveDir); dirs = @($saveDirs); files = @($saveFiles) } } |
    ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $run 'manifest.json')
Write-Output "Backup: $run (restore by hand with: Alice_TestScene.ps1 -GameDirectory `"$dir`" -RestoreOnly `"$run`")"
if (-not $profiles -and -not $pointRoute) { Write-Output 'No Alice profile yet: the title screen may ask for one, and the scene may then not reach the map.' }

# ------------------------------------------------------------------ run
$script:game = $null
try {
    if ($pointRoute) {                                                     # the finished profile in place of the player's saves (backed up above)
        if (Test-Path -LiteralPath $saveDir) { Get-ChildItem -LiteralPath $saveDir -Force | Remove-Item -Recurse -Force }
        else { New-Item -ItemType Directory -Force -Path $saveDir | Out-Null }
        Copy-Item -Path (Join-Path $ProfileSaves '*') -Destination $saveDir -Recurse -Force
    }
    $sections = [ordered]@{ 'URL' = [ordered]@{ LocalMap = $(if ($pointRoute) { 'AliceEntry.umap' } else { "$Map.umap" }) }; 'Engine.Engine' = [ordered]@{ PhysXLevel = '2' }; 'SystemSettings' = [ordered]@{ ResX = "$($display.Width)"; ResY = "$($display.Height)"; Fullscreen = $(if ($display.Windowed) { 'False' } else { 'True' }) } }
    if (-not $display.Windowed) {                                          # fullscreen: the options menu's highest settings (SceneDisplay.ps1)
        $max = Get-UnhobbleXMaxGraphics 'Alice'
        foreach ($s in $max.Keys) { if (-not $sections.Contains($s)) { $sections[$s] = [ordered]@{} }; foreach ($k in $max[$s].Keys) { $sections[$s][$k] = $max[$s][$k] } }
    }
    if ($NoVsync) { $sections['SystemSettings']['UseVsync'] = 'False' }
    Set-UnhobbleXIniFile $engineIni $sections
    Set-UnhobbleXIniFile $patchIni ([ordered]@{
        'Fixes' = [ordered]@{ FixHighFPSPhysX = '1'; FixHighFPSLoading = '1' }
        'General' = [ordered]@{ ShowProfileCreation = '0'; EnableConsole = '1'; SkipEAIntro = '1' }
        'Display' = [ordered]@{ UseWindowed = $(if ($display.Windowed) { '1' } else { '0' }) } })
    if ($NoHighFpsFixes) {
        $off = [ordered]@{}; foreach ($k in 'Hair', 'Cloth') { $off["FixHighFPS${k}Physics"] = '0' }
        foreach ($k in 'ProjectileCollisionCheck', 'PhysX', 'MovementsPhysics', 'Camera') { $off["FixHighFPS$k"] = '0' }
        if ($MaxFps -eq 31 -and $StartMode -eq 'enhanced') { $off['FixHighFPSLoading'] = '0' }   # the game's own limit: UnhobbleX+ lifts it, and holds loads itself
        Set-UnhobbleXIniFile $patchIni ([ordered]@{ 'Fixes' = $off })
        Write-Output "MadnessPatch's fixes for high frame rates are off for this run."
    }
    if ($MaxFps -gt 0) { Set-UnhobbleXIniFile $patchIni ([ordered]@{ 'Graphics' = [ordered]@{ MaxFPS = "$MaxFps" } }) }
    foreach ($f in $patchDll) { Remove-Item -LiteralPath $f -Force; Write-Output 'MadnessPatch is taken away for this run.' }
    foreach ($f in $flagFiles) { Set-Content -LiteralPath $f -Value '' -Encoding ascii }   # loader options; the environment does not reach the game
    if ($Measure) { Set-Content -LiteralPath (Join-Path $loaderDir 'par_fpslog.txt') -Value '5' -Encoding ascii; Set-Content -LiteralPath (Join-Path $loaderDir 'par_prof.txt') -Value '' -Encoding ascii }   # environment variables don't survive Steam's restart
    Set-Content -LiteralPath (Join-Path $loaderDir 'physx_par.txt') -Value $(if ($StartMode -eq 'off') { '0' } else { "$Threads" }) -Encoding ascii
    if (-not (Get-Process steam -ErrorAction SilentlyContinue)) {            # without Steam the game restarts itself through Steam
        $steamExe = try { (Get-ItemProperty -LiteralPath 'HKCU:\Software\Valve\Steam').SteamExe } catch { $null }
        if ($steamExe -and (Test-Path -LiteralPath $steamExe)) {
            Write-Output 'Starting Steam first...'
            Start-Process -FilePath $steamExe -ArgumentList '-silent'
            for ($t = 0; $t -lt 90 -and -not (Get-Process steamwebhelper -ErrorAction SilentlyContinue); $t++) { Start-Sleep -Seconds 1 }
            Start-Sleep -Seconds 10
        }
    }
    $t0 = Get-Date
    Start-Process -FilePath $exe -WorkingDirectory $dir | Out-Null      # no arguments: Steam would ask the player to confirm them
    Write-Output "Alice: Madness Returns starting ($($display.Label), PhysX High, mode $StartMode$(if ($StartMode -ne 'off') { ", $Threads threads" })$(if ($MaxFps -gt 0) { ", frame limit $MaxFps" }))."
    # Steam can restart the game: take the newest game process with a window, then wait for the loader's first frames.
    $live = $false
    for ($n = 0; $n -lt 360; $n++) {
        Start-Sleep -Milliseconds 500
        if ($script:game -and $script:game.HasExited) { $script:game = $null; $live = $false }
        if (-not $script:game) {
            foreach ($p in @(Get-Process AliceMadnessReturns -ErrorAction SilentlyContinue)) {
                try { if ($p.StartTime -ge $t0.AddSeconds(-2) -and $p.MainWindowHandle -ne [IntPtr]::Zero) { $script:game = $p } } catch { }
            }
            if (-not $script:game) { continue }
        }
        if (-not $live) { $live = [UnhobbleXAliceWin]::Open($script:game.Id) }
        if ($live -and [UnhobbleXAliceWin]::Frames() -ge 60) { break }     # a Steam stub that restarts the game draws no frames
        if (-not $live -and $n -ge 60) { break }                            # an older loader without the live block: go by time
    }
    if (-not $script:game) { throw 'The game window did not appear within 3 minutes.' }
    $script:game.Refresh(); $script:window = $script:game.MainWindowHandle
    if (-not $live) {
        if ($pointRoute) { throw 'Chapter-point scenes need the loader''s live block (PhysXParCtl): reinstall UnhobbleX for this game.' }
        Write-Output 'The loader''s live block is not there (an older loader?): the load is timed instead of watched.'
    }
    if ($pointRoute) {
        if ($saveRoute) { Enter-Continue; Write-Output "Loading $label with Continue." }
        else { Enter-ChapterPoint; Write-Output "Loading $label from Chapter Select." }
        $state = Wait-MapLoaded 240
        for ($k = 0; $k -lt 2 -and -not $NoMadnessPatch; $k++) {                # a cutscene: the console's TryToCancelMatinee (Space's command) skips it,
            Send-Console 'TryToCancelMatinee'; Start-Sleep -Milliseconds 300; Close-Console   # and a short load follows; with none it does nothing
            if (-not (Wait-Loading 3)) { break }
            $state = Wait-MapLoaded 240
        }
        if ($SettleSeconds) { Start-Sleep -Seconds $SettleSeconds; if (Wait-Loading 1) { $state = Wait-MapLoaded 240 } }
        if ($Teleport) {                                                    # BugItGo moves the view target (in ghost mode, so Walk follows at once):
            $tp = $Teleport -split ','                                      # ViewSelf first makes that Alice, not the level camera a chapter point
            # starts on. A spot inside a trigger volume starts its fight, whose intro cinematic TryToCancelMatinee skips. The jump sometimes
            # starts nothing (about 1 run in 10, more in some batches): no fluid is created and Alice stands in a quiet level. A fight with a
            # fluid (the Colossal Ruin's goo) is seen in the loader's count of SPH fluids; with none after the jump, Alice is moved out of the
            # volume (well above it) and back in, up to 3 tries. A scene whose fight has no SPH fluid is checked by its PhysX stage calls instead.
            $sph0 = [UnhobbleXAliceWin]::SphFluids(); $started = $false
            for ($try = 1; $try -le 3 -and -not $started; $try++) {
                if ($try -gt 1) {
                    Send-Console 'ViewSelf'; Start-Sleep -Milliseconds 300
                    Send-Console "BugItGo $($tp[0]) $($tp[1]) $([int]$tp[2] + 4000) 0 $($tp[3]) 0"; Start-Sleep -Milliseconds 300
                    Send-Console 'Walk'; Start-Sleep -Milliseconds 300; Close-Console; Start-Sleep -Seconds 1
                }
                Send-Console 'ViewSelf'; Start-Sleep -Milliseconds 300
                Send-Console "BugItGo $($tp[0]) $($tp[1]) $($tp[2]) 0 $($tp[3]) 0"; Start-Sleep -Milliseconds 300
                Send-Console 'Walk'; Start-Sleep -Milliseconds 300; Close-Console
                for ($k = 0; $k -lt $TeleportWait; $k += 3) {
                    Start-Sleep -Seconds 3; Send-Console 'TryToCancelMatinee'; Start-Sleep -Milliseconds 300; Close-Console
                }
                $sph = [UnhobbleXAliceWin]::SphFluids() - $sph0
                $s0 = [UnhobbleXAliceWin]::Steps(); Start-Sleep -Seconds 2; $rate = ([UnhobbleXAliceWin]::Steps() - $s0) / 2
                $started = $sph -gt 0 -or $rate -ge 100                    # the quiet level steps PhysX about 60 times a second, the goo fight about 120
                $at = [Math]::Round(((Get-Date) - $t0).TotalSeconds)
                if ($started) { Write-Output "Moved to $Teleport (x,y,z,yaw) with BugItGo; the fight started (try $try, $at s after the start: $sph new SPH fluid(s), $rate PhysX stage calls a second)." }
                else { Write-Output "Moved to $Teleport with BugItGo, but no fight started (try $try, $at s after the start: no new SPH fluid, $rate PhysX stage calls a second)." }
            }
            if (-not $started) { Write-Warning "[scene-fight-not-started] The jump to $Teleport started no fight in 3 tries: this run measures the quiet level, not the scene." }
        }
        if ($Fire -eq 'pepper') {
            Send-Console 'God'; Start-Sleep -Milliseconds 300
            Send-Console 'SwitchToPG'; Start-Sleep -Milliseconds 1500
            Send-Console 'RangeWeaponFirePress'; Start-Sleep -Milliseconds 300
            Close-Console
            $steps0 = [UnhobbleXAliceWin]::Steps(); Start-Sleep -Seconds 5; $steps = [UnhobbleXAliceWin]::Steps() - $steps0
            Write-Output "God mode on; the Pepper Grinder fires until the game closes (it pauses by itself when it overheats). PhysX steps in its first 5 s: $steps."
            if ($steps -eq 0) { Write-Warning 'No PhysX work since the first shot: Alice may have no Pepper Grinder at this chapter point.' }
        }
    } else {
        $state = if ($live) { Wait-MapLoaded 180 } else { Start-Sleep -Seconds 40; 'timed' }
    }
    $loadSeconds = [Math]::Round(((Get-Date) - $t0).TotalSeconds, 1)
    Write-Output ("$label ready $loadSeconds s after the start$(if ($state -eq 'timeout') { ' (end of the load not seen; going on)' } elseif ($state -eq 'timed') { ' (timed)' }). " +
        $(if ($Seconds) { "Closes after $Seconds s." } else { 'Auto-close off; close the game when finished (your saves and settings are put back then).' }))
    $until = (Get-Date).AddSeconds($(if ($Seconds) { $Seconds } else { 86400 }))
    while ($RefireSeconds -and $Fire -eq 'pepper' -and (Get-Date).AddSeconds($RefireSeconds) -lt $until -and -not $script:game.WaitForExit($RefireSeconds * 1000)) {
        Send-Console 'SwitchToPG'; Start-Sleep -Milliseconds 700; Send-Console 'RangeWeaponFirePress'; Start-Sleep -Milliseconds 300; Close-Console
    }
    $left = [int][Math]::Max(1, ($until - (Get-Date)).TotalMilliseconds)
    if ($Seconds -eq 0) { $script:game.WaitForExit() }
    elseif (-not $script:game.WaitForExit($left)) {
        Write-Output 'Time limit reached; closing the game.'
        if (-not $NoMadnessPatch) { Send-Console 'exit' }
        if ($NoMadnessPatch -or -not $script:game.WaitForExit(20000)) { [void]$script:game.CloseMainWindow(); if (-not $script:game.WaitForExit(10000)) { Stop-Process -Id $script:game.Id -Force; [void]$script:game.WaitForExit(10000) } }
    } else { Write-Output 'The game was closed.' }
} finally {
    if ($script:game -and -not $script:game.HasExited) { Stop-Process -Id $script:game.Id -Force -ErrorAction SilentlyContinue; [void]$script:game.WaitForExit(10000) }
    for ($n = 0; $n -lt 40 -and (Game-Running); $n++) { Start-Sleep -Milliseconds 500 }
    $log = Join-Path $loaderDir 'physx_loader.log'
    if (Test-Path -LiteralPath $log) { Copy-Item -LiteralPath $log -Destination (Join-Path $run 'physx_loader.run.log') -ErrorAction SilentlyContinue }
    foreach ($f in 'unhobblex_fluid_trace.uxt', 'unhobblex_census.txt') {   # a census run (par_censustrace.txt): kept with the run, not removed with what the run added
        $p = Join-Path $loaderDir $f; if (Test-Path -LiteralPath $p) { Move-Item -LiteralPath $p -Destination (Join-Path $run $f) -Force -ErrorAction SilentlyContinue }
    }
    Restore-Run $run
    if ($env:UNHOBBLEX_SCENE_CLEANUP_RECEIPT) { [IO.File]::WriteAllText($env:UNHOBBLEX_SCENE_CLEANUP_RECEIPT, 'complete') }
}
