# Cryo_TestScene.ps1 - the Cryostasis Tech Demo, or an area of the full game (-Area), as a test scene: 1920 x 1080 titled window, software PhysX,
# UnhobbleX loader in place for the run.
# Everything this script changes in the demo folder is backed up first and restored (and verified by hash) after the demo closes:
#   config.cfg       resolution 1920 x 1080, @r.windowed = 1, @p.hardware = 0 (CPU PhysX, the path UnhobbleX speeds up; 1 while the NVIDIA setting is GPU PhysX), @r.shadermodel = 4 (Direct3D 10;
#                    the Direct3D 9 path crashes on the test machine). The demo rewrites config.cfg on exit, so it is restored afterwards.
#   PhysXLoader.dll  the demo has none of its own (it uses the system loader); ours is added for the run unless UnhobbleX is already installed.
#   physx_par.txt    threads for the hook ('0' = start in Off; switch modes from the panel or with F5 / F6).
#   par_window.txt   turns the demo's borderless window into a titled window at 0,0 (client area = the 1920 x 1080 back buffer).
#   par_bgactive.txt keeps the demo running at full size when another window (the control panel) has the focus.
#   -Marker <names>  empty marker files beside the loader for this run only (for example par_stillstat.txt); -Loader <dll> uses that loader for this run
#                    even where UnhobbleX is installed. Both are backed up and restored like the rest.
# The demo refuses to start without -exec "@g.benchmark 1" (what its own launcher passes).
# The full game (GOG) has no benchmark sequence (its benchmark area has none, and the demo's recording does not fit its map). A full-game scene starts a
# new game in one area (-Area bios41a): the run's ux_scene.cfg sets new_game = 1 and pre_command = "map <area>", and -exec "exec ux_scene.cfg" runs it
# (a bare -exec "map ..." crashes before Direct3D starts). The player then stands at the area's start, where the water already runs.
# -Spawn <name> starts at one of the area's named spawn points (birthplaces, e.g. -Area bios51a -Spawn mt) instead: the area's Scripts\startup.cfg sets
# d.birthplacename start on every load, so the run adds "d.birthplacename <name>" after it (backed up and restored like the rest; -AreaCommands adds
# other lines the same way), and "temperature.influence = 0" so the player does not freeze standing in a cold spot. The story state is a fresh start of
# the area, so doors or events further on may be as at the area start. The full game also needs:
#   Data\Scripts\init.cfg  r.windowed (the game reads it before config.cfg), r.showlogos 0 (no 1C logo, which turns green on new drivers) and
#                           r.shadermodel 4: below shader model 4 the game turns the PhysX water off (@p.fluids 0, menu_options.s).
#   config.cfg             @p.fluids = 1 as well.
#   Data\Save              a new game can save over the player's quicksave: every save file is backed up and comes back, verified by hash,
#                           and files the run added are removed.
# Shader model 4 in a window needs par_bgactive.txt: without the focus the game sleeps before it starts Direct3D.
# -Normal (full game): the game starts as the player starts it, to its main menu, only in a window (always; fullscreen is plain Play). Nothing is passed to
# it and its own settings stay: the shader model, PhysX effects and the saves are not touched (play and save as usual). Changed for the run and restored:
# r.windowed and r.showlogos 0 in init.cfg, the window size and @r.windowed in config.cfg (so options changed in the game during the run go back too),
# and the loader's files.
# The exe is started with __COMPAT_LAYER=RunAsInvoker through CreateProcess, so a Run as administrator compatibility flag (GOG sets one) can never prompt.
param(
    [Parameter(Mandatory = $true)][string]$GameDirectory,
    [ValidateSet('window1080','window720','fullscreen')][string]$DisplayMode='window1080',
    [ValidateRange(0, 3600)][int]$Seconds = 300,
    [ValidateSet('off', 'exact')][string]$StartMode = 'exact',
    [ValidateRange(1, 32)][int]$Threads = 12,                            # 12 measured about 6% faster than 8; capped at the CPU's threads below
    [ValidateRange(640, 3840)][int]$Width = 1920,
    [ValidateRange(480, 2160)][int]$Height = 1080,
    [string[]]$Marker = @(),
    [string]$Loader,
    [ValidatePattern('^(|bios\d{2}a?)$')][string]$Area = '',            # full game only: the area to start a new game in (BIOS20 = chapter 1 ... BIOS91)
    [switch]$Normal,                                                     # full game only: start to the main menu in a window, the game's own settings and saves untouched
    [ValidatePattern('^(|[A-Za-z0-9_]+)$')][string]$Spawn = '',            # full game with -Area: start at this spawn point (birthplace) of the area instead of its start
    [ValidateRange(0,32)][int]$VirtualDesktop = 0,                       # 1..n: open the game window on that virtual desktop (windowed only; the loader moves it, par_desktop.txt)
    [string[]]$AreaCommands = @(),                                       # full game with -Area: script lines added to the end of the area's Scripts\startup.cfg for this run (restored after)
    [switch]$DryRun,
    [string]$RestoreOnly
)
$ErrorActionPreference = 'Stop'
$UxRoot=if((Split-Path $PSScriptRoot -Leaf) -eq 'scripts'){Split-Path $PSScriptRoot}else{$PSScriptRoot}   # repo root in the source tree; the extracted copy keeps everything flat
. (Join-Path $UxRoot 'tools\SceneDisplay.ps1')
if ($Normal -and $DisplayMode -eq 'fullscreen') { $DisplayMode = 'window1080' }   # this start is the windowed one
$display=Get-UnhobbleXSceneDisplay -Mode $DisplayMode -VirtualDesktop $VirtualDesktop -Width $(if($PSBoundParameters.ContainsKey('Width')){$Width}else{0}) -Height $(if($PSBoundParameters.ContainsKey('Height')){$Height}else{0})
$Width=$display.Width;$Height=$display.Height
if (-not $PSBoundParameters.ContainsKey('Threads')) { $Threads = [Math]::Max(2, [Math]::Min(12, [Environment]::ProcessorCount)) }
trap {                                                                     # the panel shows only the last lines; keep the full error
    try { $f = Join-Path $(if($env:UNHOBBLEX_DATA){$env:UNHOBBLEX_DATA}else{Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'UnhobbleX'}) 'cryo-scenes'; New-Item -ItemType Directory -Force -Path $f | Out-Null
          ("$(Get-Date -Format s) $($_.Exception.Message)`r`n$($_.InvocationInfo.PositionMessage)`r`n$($_.ScriptStackTrace)") | Set-Content -LiteralPath (Join-Path $f 'last-error.txt') } catch { }
    break
}
$dir = [IO.Path]::GetFullPath($GameDirectory)
$isDemo = Test-Path -LiteralPath (Join-Path $dir 'TechDemoLauncher.exe')
$gameName = if ($isDemo) { 'Cryostasis Tech Demo' } else { 'Cryostasis' }
$exe = Join-Path $dir 'cryostasis.exe'
$cfg = Join-Path $dir 'config.cfg'
$ourLoader = Join-Path $UxRoot 'loader\PhysXLoader.dll'
function Hash($path) {                                                     # .NET directly: Get-FileHash is missing when PSModulePath comes from PowerShell 7
    $sha = [Security.Cryptography.SHA256]::Create(); $fs = [IO.File]::OpenRead($path)
    try { [BitConverter]::ToString($sha.ComputeHash($fs)).Replace('-', '') } finally { $fs.Dispose(); $sha.Dispose() }
}
function Demo-Running { return Test-UnhobbleXSceneGameRunning cryostasis }
function Backup-Name($name) { $name -replace '[\\/]', '__' }              # Data\Save\100.dat -> Data__Save__100.dat in the run folder
# GPU PhysX is the NVIDIA Control Panel's PhysX processor setting (physxGpuId not all zero, or Auto-select).  The demo has its own "hardware PhysX" switch (@p.hardware) and
# creates software scenes when it is 0 whatever the NVIDIA setting says, so on GPU the scene leaves it on 1; for the CPU runs UnhobbleX speeds up it is 0.
function Test-GpuPhysX {
    try {
        $hive = [Microsoft.Win32.RegistryKey]::OpenBaseKey('LocalMachine', 'Registry64')
        $nv = $hive.OpenSubKey('SYSTEM\CurrentControlSet\Services\nvlddmkm\Parameters\NVAPI')
        if ($nv) { try { $id = $nv.GetValue('physxGpuId'); if ($id -is [byte[]]) { foreach ($b in $id) { if ($b) { return $true } } } } finally { $nv.Dispose() } }
        $nv = $hive.OpenSubKey('SYSTEM\CurrentControlSet\Services\nvlddmkm\Parameters\Global\NVTweak')
        if ($nv) { try { if ($nv.GetValue('NvCplPhysxAuto') -eq 1) { return $true } } finally { $nv.Dispose() } }
    } catch { }
    return $false
}
$gpuPhysX = Test-GpuPhysX
function Is-Ours($path) { (Test-Path -LiteralPath $path) -and ([IO.File]::ReadAllText($path, [Text.Encoding]::GetEncoding(28591)).Contains('physx_loader attach')) }

function Restore-Run($run) {
    $manifest = Get-Content -Raw -LiteralPath (Join-Path $run 'manifest.json') | ConvertFrom-Json
    if (Demo-Running) { throw "Close $($manifest.game) before restoring." }
    $verified = 0
    foreach ($entry in $manifest.files) {
        for ($attempt = 0; ; ++$attempt) {                                  # handles can outlive the process briefly
            try {
                if ($entry.existed) { Copy-Item -LiteralPath (Join-Path $run $entry.backup) -Destination $entry.path -Force }
                elseif (Test-Path -LiteralPath $entry.path) { Remove-Item -LiteralPath $entry.path -Force }
                break
            } catch { if ($attempt -ge 9) { throw }; Start-Sleep -Milliseconds 300 }
        }
        if ($entry.existed) {
            if ((Hash $entry.path) -ne $entry.sha256) { throw "Restored file does not match its backup: $($entry.path)" }
        } elseif (Test-Path -LiteralPath $entry.path) { throw "Could not remove the added file: $($entry.path)" }
        ++$verified
    }
    foreach ($sweep in @($manifest.sweep | Where-Object { $_ -and $_.dir })) {   # files the run added to a folder it backed up whole (the saves); none for the demo or a normal start
        $keep = @($sweep.keep)
        foreach ($f in @(Get-ChildItem -LiteralPath $sweep.dir -File -ErrorAction SilentlyContinue)) {
            if ($keep -notcontains $f.Name) { Remove-Item -LiteralPath $f.FullName -Force; Write-Output "Removed $($f.Name), added by the run." }
        }
    }
    Write-Output "Restored and verified $verified files in $dir."
}

if ($RestoreOnly) { Restore-Run ([IO.Path]::GetFullPath($RestoreOnly)); exit 0 }
if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) { throw "cryostasis.exe not found in $dir" }
if ($isDemo -and $Area) { throw "$dir is the Cryostasis Tech Demo, which has no areas to choose (-Area is for the full game)." }
if (($AreaCommands.Count -or $Spawn) -and -not $Area) { throw '-Spawn and -AreaCommands need -Area.' }
if ($Spawn) {                                                            # the name sits in the area's sector files (32-byte name slots); an unknown one is refused
    # a slot: a zero byte, the name, then zeros to 32 bytes (a bare "<0>name<0>" match let short names from other areas through; this rule takes all
    # 58 names the area scripts use and refuses names from other areas)
    $latin1 = [Text.Encoding]::GetEncoding(28591); $hit = $false
    $isSlot = { param([string]$t, [int]$at)
        if ($at -lt 0 -or $at + 32 -gt $t.Length) { return $false }
        $z = $t.IndexOf([char]0, $at, 32); if ($z -le $at) { return $false }
        for ($q = $at; $q -lt $z; $q++) { $ch = [int]$t[$q]; if ($ch -lt 0x21 -or $ch -gt 0x7e) { return $false } }
        for ($q = $z; $q -lt $at + 32; $q++) { if ($t[$q] -ne [char]0) { return $false } }
        $true }
    foreach ($f in @(Get-ChildItem -LiteralPath (Join-Path $dir "Data\Areas\$Area") -Recurse -File -Filter *.csf -ErrorAction SilentlyContinue)) {
        $s = $latin1.GetString([IO.File]::ReadAllBytes($f.FullName)); $needle = "`0$Spawn`0"; $k = $s.IndexOf($needle, [StringComparison]::Ordinal)
        while ($k -ge 0 -and -not $hit) {
            $at = $k + 1
            if (& $isSlot $s $at) { $hit = $true }
            $k = $s.IndexOf($needle, $k + 1, [StringComparison]::Ordinal)
        }
        if ($hit) { break }
    }
    if (-not $hit) { throw "Cryostasis area $($Area.ToUpperInvariant()) has no spawn point named $Spawn." }
    # after the area's own d.birthplacename start, so the new game starts there; temperature.influence = 0 (the game's own switch, Chapter 1 uses it)
    # keeps the player's warmth where it is: a spawn point can be a cold place where standing still freezes the player in about two minutes
    $AreaCommands = @("d.birthplacename $Spawn", 'temperature.influence = 0') + @($AreaCommands)
}
foreach ($c in $AreaCommands) { if ($c -match '[\r\n]') { throw 'An -AreaCommands line must be one line.' } }
if ($Normal -and ($isDemo -or $Area)) { throw '-Normal is for the full game, without -Area.' }
if (-not $isDemo -and -not $Area -and -not $Normal) { throw "$dir is the full Cryostasis game, which has no benchmark sequence: choose an area with -Area (for example bios41a), or -Normal." }
$init = Join-Path $dir 'Data\Scripts\init.cfg'; $saveDir = Join-Path $dir 'Data\Save'
if (-not $isDemo -and -not (Test-Path -LiteralPath (Join-Path $dir "Data\Areas\$Area") -PathType Container)) { throw "Cryostasis has no area $Area in $dir\Data\Areas." }
if (-not $isDemo -and -not (Test-Path -LiteralPath $init -PathType Leaf)) { throw "Data\Scripts\init.cfg not found in $dir." }
if (-not (Test-Path -LiteralPath $cfg -PathType Leaf)) { throw "config.cfg not found in $dir (run $(if ($isDemo) { 'the demo''s TechDemoLauncher.exe' } else { 'the game' }) once)." }
if (Demo-Running) { throw "Close $gameName before starting the test scene." }

$loaderPath = Join-Path $dir 'PhysXLoader.dll'
$installed = Is-Ours $loaderPath
if (-not $installed -and (Test-Path -LiteralPath $loaderPath)) { throw "The $gameName folder has a PhysXLoader.dll that is not UnhobbleX's. Remove it (or install UnhobbleX from Games / install) first." }
if ($Loader) { $ourLoader = [IO.Path]::GetFullPath($Loader) }
if ((-not $installed -or $Loader) -and -not (Test-Path -LiteralPath $ourLoader)) { throw "UnhobbleX loader not found: $ourLoader" }
$Marker = @($Marker | ForEach-Object { $_ -split ',' } | Where-Object { $_ })     # -File passes a comma list as one string
foreach ($m in $Marker) { if ($m -notmatch '^par_[A-Za-z0-9_]+\.txt$') { throw "Not a loader marker file name: $m" } }
$changes = @('config.cfg', 'physx_par.txt', 'par_window.txt', 'par_bgactive.txt', 'par_desktop.txt', 'physx_loader.log') + $(if ($installed -and -not $Loader) { @() } else { @('PhysXLoader.dll') }) + $Marker
$saves = @()
if ($Normal) { $changes += @('Data\Scripts\init.cfg') }
elseif (-not $isDemo) {
    $saves = @(Get-ChildItem -LiteralPath $saveDir -File -ErrorAction SilentlyContinue | ForEach-Object { $_.Name })
    $changes += @('Data\Scripts\init.cfg', 'ux_scene.cfg') + @($saves | ForEach-Object { "Data\Save\$_" })
    if ($AreaCommands.Count) { $changes += @("Data\Areas\$Area\Scripts\startup.cfg") }
}
if ($DryRun) {
    [pscustomobject]@{ Game = $gameName; Directory = $dir; Area = $(if ($Area) { $Area.ToUpperInvariant() } elseif ($Normal) { 'main menu (normal start)' } else { 'benchmark sequence' }); Window = $display.Label; Physics = $(if ($Normal) { 'the game''s own settings (' + $(if ($gpuPhysX) { 'GPU' } else { 'CPU' }) + ' in the NVIDIA Control Panel)' } elseif ($gpuPhysX) { 'GPU (@p.hardware = 1, NVIDIA Control Panel)' } else { 'CPU (@p.hardware = 0)' })
        Spawn = $(if ($Spawn) { $Spawn } elseif ($Area) { 'start' } else { '' }); StartMode = $StartMode; Threads = $Threads; Seconds = $Seconds; LoaderAlreadyInstalled = $installed; FilesChangedAndRestored = ($changes -join ', ') }
    exit 0
}

$run = Join-Path $(if($env:UNHOBBLEX_DATA){$env:UNHOBBLEX_DATA}else{Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'UnhobbleX'}) ('cryo-scenes\' + (Get-Date -Format 'yyyyMMdd-HHmmss'))
New-Item -ItemType Directory -Force -Path $run | Out-Null
$files = foreach ($name in $changes) {
    $path = Join-Path $dir $name; $existed = Test-Path -LiteralPath $path
    if ($existed) { Copy-Item -LiteralPath $path -Destination (Join-Path $run (Backup-Name $name)) }
    [pscustomobject]@{ path = $path; existed = $existed; backup = (Backup-Name $name); sha256 = $(if ($existed) { Hash $path } else { $null }) }
}
$sweep = if ($isDemo -or $Normal) { @() } else { @([pscustomobject]@{ dir = $saveDir; keep = @($saves) }) }
@{ game = $gameName; directory = $dir; files = @($files); sweep = $sweep } | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $run 'manifest.json')
Write-Output "Backup: $run (restore by hand with: Cryo_TestScene.ps1 -GameDirectory `"$dir`" -RestoreOnly `"$run`")"

$demo = $null
try {
    $maxGraphics = if ($display.Windowed -or $Normal) { [ordered]@{} } else { Get-UnhobbleXMaxGraphics 'Cryo' }   # fullscreen: the demo launcher's highest settings (SceneDisplay.ps1)
    $cfgKeys = if ($Normal) { 'r\.windowed|v\.sx|v\.sy' } else { 'r\.windowed|v\.sx|v\.sy|p\.hardware|r\.shadermodel|p\.fluids' }   # a normal start keeps the player's settings
    $keep = Get-Content -LiteralPath $cfg | Where-Object { $_ -notmatch "^@($cfgKeys)\s" -and ($maxGraphics.Count -eq 0 -or $_ -notmatch ('^(' + (($maxGraphics.Keys | ForEach-Object { [regex]::Escape($_) }) -join '|') + ')\s')) }
    $keep += @("@v.sx = $Width", "@v.sy = $Height", ("@r.windowed = "+[int]$display.Windowed))
    if (-not $Normal) { $keep += @("@p.hardware = $([int]$gpuPhysX)", '@r.shadermodel = 4') + $(if ($isDemo) { @() } else { @('@p.fluids = 1') }) }
    foreach ($key in $maxGraphics.Keys) { $keep += "$key = $($maxGraphics[$key])" }
    if ($maxGraphics.Count) { Write-Output 'Fullscreen: highest graphics settings for this run (best textures, real shadows, motion blur, caustics, 16x anisotropic filtering); config.cfg is restored afterwards.' }
    Set-Content -LiteralPath $cfg -Value $keep -Encoding ascii
    if (-not $isDemo) {
        $latin1 = [Text.Encoding]::GetEncoding(28591); $text = [IO.File]::ReadAllText($init, $latin1)
        $text = $text -replace '(?m)^r\.windowed\s+\d', "r.windowed $([int]$display.Windowed)" -replace '(?m)^r\.showlogos\s+\d', 'r.showlogos 0'
        if (-not $Normal) { $text = $text -replace '(?m)^r\.shadermodel\s+\d', 'r.shadermodel 4' }
        [IO.File]::WriteAllText($init, $text, $latin1)
        if ($AreaCommands.Count) {                                    # e.g. a spawn point: the area's startup.cfg sets d.birthplacename start on every load
            $startup = Join-Path $dir "Data\Areas\$Area\Scripts\startup.cfg"; [IO.File]::AppendAllText($startup, "`r`n// UnhobbleX test scene`r`n" + (($AreaCommands -join "`r`n") + "`r`n"), $latin1)
        }
        if (-not $Normal) { [IO.File]::WriteAllText((Join-Path $dir 'ux_scene.cfg'), "new_game = 1`r`npre_command = `"map $($Area.ToLowerInvariant())`"`r`n", $latin1) }
    }
    if (-not $installed -or $Loader) { Copy-Item -LiteralPath $ourLoader -Destination $loaderPath -Force }
    foreach ($m in $Marker) { Set-Content -LiteralPath (Join-Path $dir $m) -Value '' -Encoding ascii }
    Set-Content -LiteralPath (Join-Path $dir 'physx_par.txt') -Value $(if ($StartMode -eq 'off') { '0' } else { "$Threads" }) -Encoding ascii
    if($display.Windowed) {
        Set-Content -LiteralPath (Join-Path $dir 'par_window.txt') -Value '0 0' -Encoding ascii
        Set-Content -LiteralPath (Join-Path $dir 'par_bgactive.txt') -Value '' -Encoding ascii
    } else { foreach($name in @('par_window.txt','par_bgactive.txt')){[IO.File]::Delete((Join-Path $dir $name))} }
    $desktopFile = Join-Path $dir 'par_desktop.txt'                     # the loader moves the game window to that desktop and keeps it behind (loader/par_bg.c)
    if ($display.VirtualDesktopId) { [IO.File]::WriteAllText($desktopFile, $display.VirtualDesktopId) } else { [IO.File]::Delete($desktopFile) }
    $psi = New-Object Diagnostics.ProcessStartInfo $exe, $(if ($isDemo) { '-exec "@g.benchmark 1"' } elseif ($Normal) { '' } else { '-exec "exec ux_scene.cfg"' })
    $psi.WorkingDirectory = $dir; $psi.UseShellExecute = $false
    $psi.EnvironmentVariables['__COMPAT_LAYER'] = 'RunAsInvoker'       # run as the user even with a Run as administrator flag (see the top)
    $demo = [Diagnostics.Process]::Start($psi)
    $physxText = if ($gpuPhysX) { 'GPU PhysX (NVIDIA Control Panel)' } else { "CPU PhysX, mode $StartMode ($Threads threads)" }
    Write-Output "$gameName started$(if ($Area) { " in $($Area.ToUpperInvariant())$(if ($Spawn) { " at spawn point $Spawn" })" } elseif ($Normal) { ' to its main menu' }): $($display.Label), $physxText. $(if($Seconds){"Closes after $Seconds s or when the game ends."}else{'Auto-close off; close the game when finished.'})"
    if($Seconds -eq 0){$demo.WaitForExit()}
    if ($Seconds -gt 0 -and -not $demo.WaitForExit($Seconds * 1000)) {
        Write-Output 'Time limit reached; closing the game.'
        [void]$demo.CloseMainWindow()
        if (-not $demo.WaitForExit(10000)) { Stop-Process -Id $demo.Id -Force; [void]$demo.WaitForExit(10000) }
    } else { Write-Output "The $(if ($isDemo) { 'demo' } else { 'game' }) exited (code $($demo.ExitCode))." }   # Benchmarks.cs reads the demo's line
} finally {
    if ($demo -and -not $demo.HasExited) { Stop-Process -Id $demo.Id -Force -ErrorAction SilentlyContinue; [void]$demo.WaitForExit(10000) }
    $log = Join-Path $dir 'physx_loader.log'
    if (Test-Path -LiteralPath $log) { Copy-Item -LiteralPath $log -Destination (Join-Path $run 'physx_loader.run.log') -ErrorAction SilentlyContinue }
    Restore-Run $run
    if ($env:UNHOBBLEX_SCENE_CLEANUP_RECEIPT) { [IO.File]::WriteAllText($env:UNHOBBLEX_SCENE_CLEANUP_RECEIPT, 'complete') }
}
