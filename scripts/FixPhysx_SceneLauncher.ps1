param(
    [ValidateSet('Alice', 'Arkham', 'ArkhamCity', 'BL2', 'ME', 'Cryo', 'CryoFull', 'Mafia2', 'Mafia2Demo', 'Metro2033', 'MetroLL')][string]$Game,
    [string]$SceneId,
    [string]$GameDirectory,
    [ValidateSet('window1080','window720','fullscreen')][string]$DisplayMode='window1080',
    [switch]$BackgroundLaunch,
    [ValidateRange(0,32)][int]$VirtualDesktop = 0,   # 1..n: open the game window on that virtual desktop (windowed scenes; the loader moves it)
    [string]$RestoreDisplayRun,
    [ValidateRange(0, 3600)][int]$CloseAfterSeconds = 70,
    [int]$ControlPanelPid = 0,
    [switch]$NoPanel,                          # do not start the control panel for the run (measurement runs; the scene does not need it)
    [ValidateSet('off','collision','all','enhanced','gpu')][string]$HookMode = 'all',   # gpu: same as off (older callers); CPU or GPU is the NVIDIA Control Panel's PhysX processor setting
    [ValidateRange(1,32)][int]$Threads = 8,
    [ValidateRange(0,1000)][int]$MaxFps = 0,   # Alice: MadnessPatch's frame limit for the run (0 = as set; restored afterwards)
    [string]$LoaderFlags = '',                 # Alice: extra loader flag files for the run, comma-separated (par_*.txt; backed up and removed afterwards)
    [switch]$NoHighFpsFixes,                   # Alice: MadnessPatch's fixes for high frame rates off for the run (what lifting the frame limit alone would do)
    [switch]$NoMadnessPatch,                   # Alice: MadnessPatch taken away for the run and put back afterwards (maps and chapter points)
    [switch]$NoVsync,                          # Alice: UseVsync=False for the run (measurement runs above the monitor's rate)
    [switch]$RestartRunning,
    [int]$PreviousLauncherPid = 0,
    [string]$PreviousCleanupReceipt,
    [string]$CleanupReceipt,
    [string]$SegmentStopFile,
    [switch]$List,
    [switch]$DryRun,
    [switch]$Diagnostics,
    [string]$RecordTrack,                      # BL2 maps: save a demo take (needs a loader built with the local recorder)
    [string]$ReplayTrack,                      # BL2 maps, Mafia II Public Demo distillery street, or a Metro: Last Light fire take
    [string]$ReplayModes = 'off,all,enhanced',
    [string]$ModeSchedule,
    [switch]$Capture,                          # record each replay's game window with ffmpeg
    [ValidateSet('default','off','0.5x','2x','3x','4x')][string]$MetroSsaa = 'default',
    [switch]$OwnFluid,                         # Metro: Last Light: arm UnhobbleX's own Mode 3 fluid for the run (Metro_TestScene.ps1 writes par_ll_ownfluid.txt)
    [string]$OwnFluidOptions                   # its option lines, comma-separated (e.g. 'fast,hide 1')
)
$ErrorActionPreference = 'Stop'
$UxRoot=if((Split-Path $PSScriptRoot -Leaf) -eq 'scripts'){Split-Path $PSScriptRoot}else{$PSScriptRoot}   # repo root in the source tree; the extracted copy keeps everything flat
. (Join-Path $UxRoot 'tools\GamePaths.ps1')
. (Join-Path $UxRoot 'tools\SceneDisplay.ps1')
if($RestoreDisplayRun) {
    $restoreRoot=[IO.Path]::GetFullPath($RestoreDisplayRun)
    $state=Get-Content -LiteralPath (Join-Path $restoreRoot 'manifest.json') -Raw|ConvertFrom-Json
    if([IO.Path]::GetFullPath($state.run) -ne $restoreRoot){throw 'Display recovery manifest does not match its folder.'}
    foreach($name in @('Borderlands2','metro2033','MetroLL','mafia2','ShippingPC-BmGame','BatmanAC','MirrorsEdge','cryostasis','AliceMadnessReturns')) {
        foreach($p in @(Get-Process -Name $name -ErrorAction SilentlyContinue)) {try{if($p.Path -and [IO.Path]::GetDirectoryName($p.Path) -eq $state.game){throw 'Close the game before display recovery.'}}finally{$p.Dispose()}}
    }
    Restore-UnhobbleXDisplayRun $state
    Write-Output 'Original display-launch files restored.';exit 0
}
$display=Get-UnhobbleXSceneDisplay -Mode $DisplayMode -BackgroundLaunch:$BackgroundLaunch -VirtualDesktop $VirtualDesktop
$cryoThreads = if ($PSBoundParameters.ContainsKey('Threads')) { @{ Threads = $Threads } } else { @{} }   # Cryostasis, Arkham City and both Metros: their own default (12) unless given
if ($CleanupReceipt) { $env:UNHOBBLEX_SCENE_CLEANUP_RECEIPT = [IO.Path]::GetFullPath($CleanupReceipt) }
$catalog = Get-Content -LiteralPath (Join-Path $UxRoot 'SceneCatalog.json') -Raw | ConvertFrom-Json

function Get-Scene([string]$GameId, [string]$Id) {
    $matches = @($catalog | Where-Object { $_.Game -ceq $GameId -and $_.Id -ceq $Id })
    if ($matches.Count -ne 1) { throw "Unknown scene: $GameId / $Id" }
    return $matches[0]
}

function Get-GameDirectory([string]$GameId) {
    if ($GameDirectory) { return [IO.Path]::GetFullPath($GameDirectory) }
    if ($GameId -eq 'Mafia2Demo') { return Find-UnhobbleXGameDirectory -Game Mafia2Demo }
    if ($GameId -eq 'ME') {
        $directory = Find-UnhobbleXGameDirectory -Game ME
        if ($directory) { return $directory }
    }
    if ($GameId -in @('Cryo', 'CryoFull')) {                             # not on Steam: the folders added in Games / install, then where installers put them
        $candidates = @()
        $lists = @()
        if ($env:UNHOBBLEX_DATA) { $lists += (Join-Path $env:UNHOBBLEX_DATA 'folders.txt') }   # the panel's own list (it publishes its data folder)
        $lists += (Join-Path $UxRoot 'tools\UnhobbleX\UnhobbleX-data\folders.txt'), (Join-Path $UxRoot 'UnhobbleX-data\folders.txt')
        foreach ($list in @('UnhobbleX\folders.txt', 'FixPhysx\folders.txt')) { $lists += (Join-Path ([Environment]::GetFolderPath('ApplicationData')) $list) }   # versions before 2026-12-10
        foreach ($file in $lists) {
            if (Test-Path -LiteralPath $file) { $candidates += @(Get-Content -LiteralPath $file | Where-Object { $_.Trim() }) }
        }
        if ($GameId -eq 'Cryo') { $candidates += (Join-Path $UxRoot 'CryostasisTechDemo') }
        else {                                                           # the full game: GOG's registry key and folder, or the uninstall list (disc installs)
            # .NET reads, one key at a time: Get-ChildItem stops the script at a broken registry link, whatever its ErrorAction
            foreach ($view in @('Registry32', 'Registry64')) {
                $hive = $null
                try { $hive = [Microsoft.Win32.RegistryKey]::OpenBaseKey('LocalMachine', $view) } catch { continue }
                foreach ($pair in @(@('SOFTWARE\GOG.com\Games', 'path', ''), @('SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall', 'InstallLocation', 'Cryostasis'))) {
                    $parent = $null
                    try { $parent = $hive.OpenSubKey($pair[0]); if (-not $parent) { continue }
                        foreach ($name in $parent.GetSubKeyNames()) {
                            try { $k = $parent.OpenSubKey($name); if ($k) { try { $p = $k.GetValue($pair[1]); if ($p -and (-not $pair[2] -or "$($k.GetValue('DisplayName'))" -match $pair[2])) { $candidates += "$p" } } finally { $k.Dispose() } } } catch { }
                        }
                    } catch { } finally { if ($parent) { $parent.Dispose() } }
                }
                $hive.Dispose()
            }
            foreach ($drive in [IO.DriveInfo]::GetDrives()) { if ($drive.DriveType -eq 'Fixed' -and $drive.IsReady) { $candidates += (Join-Path $drive.RootDirectory.FullName 'GOG Games\Cryostasis') } }
        }
        # the demo's launcher sits beside its exe; the full game has the same cryostasis.exe name without it
        foreach ($dir in $candidates) {
            $d = $dir.Trim(); if (-not $d -or -not [IO.File]::Exists([IO.Path]::Combine($d, 'cryostasis.exe'))) { continue }
            if ([IO.File]::Exists([IO.Path]::Combine($d, 'TechDemoLauncher.exe')) -eq ($GameId -eq 'Cryo')) { return [IO.Path]::GetFullPath($d) }
        }
        throw "$(if ($GameId -eq 'Cryo') { 'Cryostasis Tech Demo' } else { 'Cryostasis' }) not found. Add its folder in the control panel (Games / install, Add a game folder), then launch from Test scenes."
    }
    $folder = if ($GameId -eq 'BL2') { 'Borderlands 2\Binaries\Win32' } elseif($GameId -eq 'Alice') {'Alice Madness Returns\Binaries\Win32'} elseif($GameId -eq 'ME') {'mirrors edge\Binaries'} elseif($GameId -eq 'Mafia2') {'Mafia II\pc'} elseif($GameId -eq 'Metro2033') {'Metro 2033'} elseif($GameId -eq 'MetroLL') {'Metro Last Light'} elseif($GameId -eq 'ArkhamCity') {'Batman Arkham City GOTY\Binaries\Win32'} else { 'Batman Arkham Asylum GOTY\Binaries' }
    $libraries = [Collections.Generic.List[string]]::new()
    try {
        $steamPath = (Get-ItemProperty -LiteralPath 'HKCU:\Software\Valve\Steam').SteamPath
        if ($steamPath) {
            $libraries.Add($steamPath)
            $vdf = Join-Path $steamPath 'steamapps\libraryfolders.vdf'
            if (Test-Path -LiteralPath $vdf) {
                foreach ($m in [regex]::Matches([IO.File]::ReadAllText($vdf), '"path"\s*"([^\"]+)"')) {
                    $libraries.Add($m.Groups[1].Value.Replace('\\', '\'))
                }
            }
        }
    } catch { }
    $programFiles = [Environment]::GetFolderPath('ProgramFilesX86')
    if ($programFiles) { $libraries.Add((Join-Path $programFiles 'Steam')) }
    $exe = if ($GameId -eq 'BL2') { 'Borderlands2.exe' } elseif($GameId -eq 'Alice') {'AliceMadnessReturns.exe'} elseif($GameId -eq 'ME') {'MirrorsEdge.exe'} elseif($GameId -eq 'Mafia2') {'mafia2.exe'} elseif($GameId -eq 'Metro2033') {'metro2033.exe'} elseif($GameId -eq 'MetroLL') {'MetroLL.exe'} elseif($GameId -eq 'ArkhamCity') {'BatmanAC.exe'} else { 'ShippingPC-BmGame.exe' }
    foreach ($library in $libraries) {
        $dir = [IO.Path]::Combine($library, 'steamapps\common\' + $folder)
        if ([IO.File]::Exists([IO.Path]::Combine($dir, $exe))) { return $dir }
    }
    throw 'Game not found. Locate it in the control panel Games / install page, then launch from Test scenes.'
}

function Get-Panel {
    if ($ControlPanelPid -gt 0) { return Get-Process -Id $ControlPanelPid -ErrorAction SilentlyContinue }
    return Get-Process -Name 'ParControl', 'ParControl.next', 'UnhobbleX', 'UnhobbleX.next', 'UnhobbleX.updated' -ErrorAction SilentlyContinue | Select-Object -First 1
}

function Start-Panel {
    if ($NoPanel) { return $null }
    $panel = Get-Panel
    if ($panel) { return $panel }
    if ($ControlPanelPid -gt 0) { return $null } # the caller closed its panel; do not create another one
    $bat = Join-Path $UxRoot 'StartControlPanel.bat'
    if (-not (Test-Path -LiteralPath $bat -PathType Leaf)) { throw "Control panel launcher not found: $bat" }
    & $bat
    $deadline = [DateTime]::UtcNow.AddSeconds(20)
    do {
        $panel = Get-Panel
        if ($panel) { return $panel }
        Start-Sleep -Milliseconds 250
    } while ([DateTime]::UtcNow -lt $deadline)
    throw 'The control panel did not start.'
}

function Restart-SceneGame([string]$Executable) {
    if (-not $RestartRunning) { return }
    if ($DryRun) { Write-Output "Restart if running: $Executable; wait for previous preview cleanup."; return }
    $previous = if ($PreviousLauncherPid -gt 0) { Get-Process -Id $PreviousLauncherPid -ErrorAction SilentlyContinue } else { $null }
    $target = [IO.Path]::GetFullPath($Executable)
    foreach ($gameProcess in @(Get-Process -Name ([IO.Path]::GetFileNameWithoutExtension($target)) -ErrorAction SilentlyContinue)) {
        try {
            # No threads: it has exited and another process still holds it open (Metro 2033 after Steam relaunched it; that copy also
            # refuses handles, so HasExited and Path read $null). Nothing to close.
            if (-not (Test-UnhobbleXSceneProcessActive $gameProcess)) { continue }
            if ($gameProcess.Path -and -not [string]::Equals([IO.Path]::GetFullPath($gameProcess.Path), $target, [StringComparison]::OrdinalIgnoreCase)) {
                throw "A different installation of the game is running. Close it before launching this scene."
            }
            Write-Output "Closing the running game before loading the selected scene..."
            [void]$gameProcess.CloseMainWindow()
            if (-not $gameProcess.WaitForExit(10000)) {
                Write-Output 'Game did not exit after window close; stopping that process.'
                Stop-Process -InputObject $gameProcess -Force
                if (-not $gameProcess.WaitForExit(10000)) { throw 'The game did not stop.' }
            }
        } finally { $gameProcess.Dispose() }
    }
    if ($PreviousLauncherPid -gt 0) {
        Write-Output 'Waiting for the previous preview to restore saves and settings...'
        try {
            if ($previous -and -not $previous.WaitForExit(60000)) { throw 'Previous preview cleanup is still running. The new scene was not started.' }
        } finally { if ($previous) { $previous.Dispose() } }
        if (-not $PreviousCleanupReceipt -or -not (Test-Path -LiteralPath $PreviousCleanupReceipt) -or
            [IO.File]::ReadAllText($PreviousCleanupReceipt).Trim() -ne 'complete') {
            throw 'Previous preview did not confirm successful restoration. The new scene was not started; check its recovery instructions.'
        }
    }
}

# CPU or GPU PhysX is the NVIDIA Control Panel's PhysX processor setting, nothing else (loader/physx_loader.c): the games check the driver themselves and choose GPU-only
# effects from it, so keeping one on the CPU behind the setting's back lost those effects.  'gpu' when the setting names a graphics card (physxGpuId not all zero) or
# Auto-select is on, 'cpu' otherwise.  The scene only reports it; an old physx_processor.txt request (earlier panels wrote one; the loader ignores it now) is removed.
function Get-UnhobbleXPhysXProcessor {
    $gpu = $false
    try {
        $key = [Microsoft.Win32.RegistryKey]::OpenBaseKey('LocalMachine', 'Registry64').OpenSubKey('SYSTEM\CurrentControlSet\Services\nvlddmkm\Parameters\NVAPI')
        if ($key) { try { $id = $key.GetValue('physxGpuId'); if ($id -is [byte[]]) { foreach ($b in $id) { if ($b) { $gpu = $true } } } } finally { $key.Dispose() } }
        if (-not $gpu) {
            $key = [Microsoft.Win32.RegistryKey]::OpenBaseKey('LocalMachine', 'Registry64').OpenSubKey('SYSTEM\CurrentControlSet\Services\nvlddmkm\Parameters\Global\NVTweak')
            if ($key) { try { if ($key.GetValue('NvCplPhysxAuto') -eq 1) { $gpu = $true } } finally { $key.Dispose() } }
        }
    } catch { $gpu = $false }
    if ($gpu) { 'gpu' } else { 'cpu' }
}
function Clear-UnhobbleXPhysXProcessorRequest([string]$Directory) {
    $path = Join-Path $Directory 'physx_processor.txt'
    if ([IO.File]::Exists($path)) { [IO.File]::Delete($path) }
}

function Invoke-Scene([string]$GameId, [string]$Id) {
    $scene = Get-Scene $GameId $Id
    if ($GameId -eq 'CryoFull' -and $scene.Route -eq 'normal' -and $DisplayMode -eq 'fullscreen') {   # the windowed normal start: fullscreen is plain Play
        $DisplayMode = 'window1080'; $display = Get-UnhobbleXSceneDisplay -Mode $DisplayMode -BackgroundLaunch:$BackgroundLaunch -VirtualDesktop $VirtualDesktop
    }
    if ($MetroSsaa -ne 'default' -and ($GameId -ne 'MetroLL' -or $scene.Route -notlike 'map:*')) {
        throw 'SSAA levels are available for Metro: Last Light level scenes.'
    }
    if ($GameId -in @('Mafia2','Mafia2Demo') -and ($RecordTrack -or $ModeSchedule -or $Capture -or ($ReplayTrack -and $scene.Kind -ne 'MafiaDemoStreet'))) {
        throw 'Mafia II supports gameplay replay only in the Public Demo Distillery street scene.'
    }
    if ($GameId -in @('Metro2033','MetroLL') -and ($RecordTrack -or $ModeSchedule -or $Capture -or ($ReplayTrack -and ($GameId -ne 'MetroLL' -or $scene.Route -notlike 'map:*')))) {
        throw 'Metro supports only fire takes, and only in Metro: Last Light level scenes.'
    }
    if (($OwnFluid -or $OwnFluidOptions) -and $GameId -ne 'MetroLL') { throw 'The own fluid switch of this launcher is for Metro: Last Light.' }
    $ownFluidArgs = if ($OwnFluid) { @{ OwnFluid = $true; OwnFluidOptions = $OwnFluidOptions } } elseif ($OwnFluidOptions) { throw '-OwnFluidOptions needs -OwnFluid.' } else { @{} }
    $dir = Get-GameDirectory $GameId
    $processor = Get-UnhobbleXPhysXProcessor
    if ($HookMode -eq 'gpu') { $HookMode = 'off' }      # (this function's copy) older callers' GPU runs: the hook starts off.  A game that really gets the GPU has its hook switched off by the loader
                                                        # (a game the card cannot run on the GPU, an RTX 50 card with a game outside NVIDIA's list, falls back to the CPU despite the setting, and then keeps the chosen mode)
    $exeName = if ($GameId -eq 'BL2') { 'Borderlands2.exe' } elseif($GameId -eq 'Alice') {'AliceMadnessReturns.exe'} elseif($GameId -eq 'ME') {'MirrorsEdge.exe'} elseif ($GameId -in @('Cryo','CryoFull')) { 'cryostasis.exe' } elseif($GameId -in @('Mafia2','Mafia2Demo')) {'mafia2.exe'} elseif($GameId -eq 'Metro2033') {'metro2033.exe'} elseif($GameId -eq 'MetroLL') {'MetroLL.exe'} elseif($GameId -eq 'ArkhamCity') {'BatmanAC.exe'} else { 'ShippingPC-BmGame.exe' }
    $exe = Join-Path $dir $exeName
    if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) { throw "Game executable not found: $exe" }
    if ($GameId -eq 'BL2') {
        if ($scene.Route -notmatch '^[A-Za-z0-9_]+$') { throw 'Invalid BL2 map name in the scene catalog.' }
        $package = Join-Path $dir ('..\..\WillowGame\CookedPCConsole\' + $scene.Route + '.upk')
        if (-not (Test-Path -LiteralPath $package -PathType Leaf)) { throw "Map package not found: $package" }
    }
    Restart-SceneGame $exe
    if (-not $DryRun) {
        $stillRunning=$false
        foreach($process in @(Get-Process -Name ([IO.Path]::GetFileNameWithoutExtension($exeName)) -ErrorAction SilentlyContinue)) {
            try {if(Test-UnhobbleXSceneProcessActive $process){$stillRunning=$true}} finally {$process.Dispose()}
        }
        if($stillRunning){throw 'Close the running game and any crash dialog before starting another scene.'}
    }
    $displayRun=$null
    Write-Output $(if($processor -eq 'gpu'){'PhysX processor: GPU (NVIDIA Control Panel). UnhobbleX has no effect on GPU PhysX; it only shows and records performance. Set the PhysX processor to CPU in NVIDIA Control Panel to use UnhobbleX.'}else{'PhysX processor: CPU (NVIDIA Control Panel)'})
    Write-Output ("Display: "+$display.Label)
    Write-Output $(if($display.BackgroundLaunch){'Window opens behind other apps without taking focus.'}else{'Window opens in front.'})
    try {
    $loaderDir=if($GameId -eq 'Alice'){Join-Path $dir 'PhysXLocal'}else{$dir}   # Alice loads PhysXLoader.dll from Binaries\Win32\PhysXLocal: the loader and its files go there
    # Launch-only controls. Only force these when the whole run overrides stock.
    # Per-mode settings stay live in the loader where the engine exposes a runtime switch.
    $rateWord=1
    $rateFile=Join-Path $loaderDir 'unhobblex_fps.txt'
    if ((Test-Path -LiteralPath $rateFile) -and ((Get-Content -LiteralPath $rateFile -Raw) -match '^UX1 (\d{1,4})\s*$')) { $rateWord=[int]$Matches[1] }
    $forcedRate=if ($rateWord -band 2048) { $rateWord -band 1023 } else { 0 }
    if ($env:PXPAR_FRAME_BENCH -match '^\d{4}$' -and ([int]$env:PXPAR_FRAME_BENCH -band 4096)) {
        $forcedRate=[int]$env:PXPAR_FRAME_BENCH -band 1023
    }
    if ($GameId -eq 'Alice' -and !$MaxFps -and $forcedRate) {
        # The protected scene enables MadnessPatch's fixed 30 Hz physics. Keep its tested gameplay ceiling.
        $MaxFps=120
    }
    if(!$DryRun){$displayRun=Start-UnhobbleXDisplayRun $loaderDir (Join-Path $UxRoot 'loader\PhysXLoader.dll') $display;Clear-UnhobbleXPhysXProcessorRequest $loaderDir}
    Write-Output '[scene-launch-ready]'
    if ($scene.Kind -in @('MafiaBenchmark','MafiaDemoStreet','MafiaDemoYard')) {
        $street=$scene.Kind -eq 'MafiaDemoStreet'
        $yard=$scene.Kind -eq 'MafiaDemoYard'
        if (($street -and ($GameId -ne 'Mafia2Demo' -or $scene.Route -ne 'distillery-street')) -or
            ($yard -and ($GameId -ne 'Mafia2Demo' -or $scene.Route -ne 'front-yard')) -or
            (!$street -and !$yard -and $scene.Route -ne 'benchmark')) { throw 'Unsupported Mafia II scene route.' }
        $startMode=if($HookMode -eq 'off'){'off'}elseif($HookMode -eq 'all'){'exact'}else{'enhanced'}
        & (Join-Path $PSScriptRoot 'Mafia2_TestMode3.ps1') -Demo:($GameId -eq 'Mafia2Demo') -Street:$street -Yard:$yard -ReplayTrack $ReplayTrack -GameDirectory $dir -DisplayMode $DisplayMode -Seconds (Get-UnhobbleXSceneLimit $CloseAfterSeconds $scene.MinimumSeconds) -StartMode $startMode -Diagnostics:$Diagnostics -DryRun:$DryRun
        return
    }
    if ($GameId -eq 'ArkhamCity') {
        $route = $scene.Route
        if (!$forcedRate) { $route=$route.Replace('?DisableFrameSmoothing','') }
        if ($route -notmatch '^batentry\?Area=benchmark_01,') { throw 'Unsupported Arkham City benchmark route.' }
        if (-not $DryRun) { [void](Start-Panel) }
        $segment = if ($SegmentStopFile) { @{SegmentStopFile=$SegmentStopFile} } else { @{} }
        $limit = Get-UnhobbleXSceneLimit $CloseAfterSeconds $scene.MinimumSeconds
        & (Join-Path $PSScriptRoot 'ArkhamCity_Benchmark.ps1') -GameDirectory $dir -DisplayMode $DisplayMode -BackgroundLaunch:$BackgroundLaunch -Route $route -Seconds $limit -StartMode $(if ($HookMode -eq 'off') { 'off' } else { 'exact' }) @cryoThreads @segment -DryRun:$DryRun
        if ($LASTEXITCODE -eq 2) { Write-Warning "The game's own benchmark score could not be read; settings were restored and the panel's capture is unaffected." }
        return
    }
    if ($GameId -in @('Metro2033', 'MetroLL')) {
        if (-not $DryRun) { [void](Start-Panel) }
        & (Join-Path $PSScriptRoot 'Metro_TestScene.ps1') -Game $GameId -GameDirectory $dir -DisplayMode $DisplayMode -Route $scene.Route -Seconds (Get-UnhobbleXSceneLimit $CloseAfterSeconds $scene.MinimumSeconds) -StartMode $(if ($HookMode -eq 'off') { 'off' } elseif ($HookMode -eq 'enhanced' -and $GameId -eq 'MetroLL') { 'enhanced' } else { 'exact' }) @cryoThreads -DryRun:$DryRun -MetroSsaa $MetroSsaa -ReplayTrack $ReplayTrack @ownFluidArgs
        return
    }
    if ($GameId -eq 'Alice') {
        # map:<map> boots straight into a story map; point:<chapter>:<point>:<none|pepper>[:<settle s>] loads a chapter point through Chapter Select
        if ($scene.Kind -eq 'AliceMap' -and $scene.Route -match '^map:(Chapter[1-6](_[LW][1-3])?_P)$') { $aliceRoute = @{ Map = $Matches[1] } }
        elseif ($scene.Kind -eq 'AlicePoint' -and $scene.Route -match '^point:([1-6]):(\d{1,2}):(none|pepper)(?::(\d{1,3}))?(?:@(-?\d+,-?\d+,-?\d+,-?\d+))?$') {   # @x,y,z,yaw: BugItGo there after the load
            $aliceRoute = @{ Chapter = [int]$Matches[1]; Point = [int]$Matches[2]; Fire = $Matches[3] }
            if ($Matches[4]) { $aliceRoute.SettleSeconds = [int]$Matches[4] }
            if ($Matches[5]) { $aliceRoute.Teleport = $Matches[5] }
        } elseif ($scene.Kind -eq 'AlicePoint' -and $scene.Route -match '^save:([A-Za-z0-9_-]+):(none|pepper)(?::(\d{1,3}))?(?::up(\d))?$') {   # save:<data folder>:<fire>[:<settle s>][:up<n>] continues a kept save
            $aliceRoute = @{ SaveProfile = $Matches[1]; Fire = $Matches[2] }
            if ($Matches[3]) { $aliceRoute.SettleSeconds = [int]$Matches[3] }
            if ($Matches[4]) { $aliceRoute.ContinueUp = [int]$Matches[4] }
        } else { throw 'Unsupported Alice: Madness Returns scene route.' }
        if (-not $DryRun) { [void](Start-Panel) }
        & (Join-Path $PSScriptRoot 'Alice_TestScene.ps1') -GameDirectory $dir -DisplayMode $DisplayMode @aliceRoute -Seconds (Get-UnhobbleXSceneLimit $CloseAfterSeconds $scene.MinimumSeconds) -StartMode $(if ($HookMode -eq 'off') { 'off' } elseif ($HookMode -eq 'enhanced') { 'enhanced' } else { 'exact' }) @cryoThreads -MaxFps $MaxFps -NoHighFpsFixes:$NoHighFpsFixes -NoMadnessPatch:$NoMadnessPatch -NoVsync:$NoVsync -LoaderFlags $LoaderFlags -Measure:$Diagnostics -DryRun:$DryRun
        return
    }
    if ($GameId -in @('Cryo', 'CryoFull')) {
        $cryoArea = @{}
        if ($GameId -eq 'Cryo') { if ($scene.Route -ne 'benchmark') { throw 'Unsupported Cryostasis Tech Demo test route.' } }
        elseif ($scene.Route -match '^map:(bios\d{2}a?)(?:@([A-Za-z0-9_]+))?$') {                 # a new game started in that area, at its start or at a named spawn point
            $cryoArea = @{ Area = $Matches[1] }; if ($Matches[2]) { $cryoArea.Spawn = $Matches[2] }
        }
        elseif ($scene.Route -eq 'normal') { $cryoArea = @{ Normal = $true } }                     # the game's own start to its main menu, in a window
        else { throw 'Unsupported Cryostasis test route.' }
        if (-not $DryRun) { [void](Start-Panel) }
        & (Join-Path $PSScriptRoot 'Cryo_TestScene.ps1') -GameDirectory $dir @cryoArea -DisplayMode $DisplayMode -VirtualDesktop $(if ($DisplayMode -eq 'fullscreen') { 0 } else { $VirtualDesktop }) -Seconds (Get-UnhobbleXSceneLimit $CloseAfterSeconds $scene.MinimumSeconds) -StartMode $(if ($HookMode -eq 'off') { 'off' } else { 'exact' }) @cryoThreads -DryRun:$DryRun
        return
    }
    if($GameId -eq 'ME') {
        $flyby=$scene.Kind -eq 'MEFlyby'
        if($flyby -and $scene.Route -ne 'escape_p?LoadCheckpoint=ChaseFlyby?Causeevent=startflyby'){throw 'Unsupported Mirror''s Edge flyby route.'}
        if(!$flyby -and $scene.Route -notin @('factory_p?LoadCheckpoint=Pursuit_chase','Stormdrain_p?LoadCheckpoint=Container','cranes_p?LoadCheckpoint=SP03_Office_01','convoy_p?LoadCheckpoint=Atrium_soft_cp','Scraper_p?LoadCheckpoint=Server_room')){throw 'Unsupported Mirror''s Edge test route.'}
        if(-not $DryRun){[void](Start-Panel)}
        $startMode=if($HookMode -eq 'off'){'off'}elseif($HookMode -eq 'enhanced'){'enhanced'}else{'exact'}
        & (Join-Path $PSScriptRoot 'ME_TestMode3.ps1') -GameDirectory $dir -DisplayMode $DisplayMode -Map $scene.Route -VirtualDesktop $(if ($DisplayMode -eq 'fullscreen') { 0 } else { $VirtualDesktop }) -Seconds (Get-UnhobbleXSceneLimit $CloseAfterSeconds $scene.MinimumSeconds) -StartMode $startMode -Threads $Threads -Flyby:$flyby -DryRun:$DryRun
        return
    }
    if ($scene.Kind -eq 'BL2Benchmark') {
        if ($RecordTrack -or $ReplayTrack -or $ModeSchedule -or $Capture) { throw 'Demo tracks and mode schedules require a BL2 test workload.' }
        if (-not $DryRun) { [void](Start-Panel) }
        & (Join-Path $PSScriptRoot 'BL2_StressScene.ps1') -BuiltInBenchmark -GameDirectory $dir -DisplayMode $DisplayMode -MapRoute $scene.Route -HookMode $HookMode -Threads $Threads -CloseAfterSeconds (Get-UnhobbleXSceneLimit $CloseAfterSeconds $scene.MinimumSeconds) -Diagnostics:$Diagnostics -DryRun:$DryRun
        return
    }
    if ($scene.Kind -eq 'BL2Stress') {
        $stressSeconds = Get-UnhobbleXSceneLimit $CloseAfterSeconds $scene.MinimumSeconds
        if (-not $DryRun) { [void](Start-Panel) }
        & (Join-Path $PSScriptRoot 'BL2_StressScene.ps1') -GameDirectory $dir -DisplayMode $DisplayMode -HookMode $HookMode -ModeSchedule $ModeSchedule -SettledLiquid:($HookMode -eq 'enhanced') -Threads $Threads -CloseAfterSeconds $stressSeconds -Diagnostics:$Diagnostics -DryRun:$DryRun
        return
    }
    if ($GameId -eq 'BL2') {
        if (-not $DryRun) { [void](Start-Panel) }
        $manual = @{ GameDirectory = $dir; DisplayMode=$DisplayMode; MapRoute = $scene.Route; Manual = $true; SettledLiquid = ($processor -ne 'gpu'); Threads = $Threads; Diagnostics = [bool]$Diagnostics; DryRun = [bool]$DryRun }
        if ($ReplayTrack) {
            $takeInfo=Get-Content -LiteralPath $ReplayTrack -Raw | ConvertFrom-Json
            if(-not $ModeSchedule -and $takeInfo.mode_schedule){$ModeSchedule=[string]$takeInfo.mode_schedule}
            if($ModeSchedule){$ReplayModes='enhanced'}
            # One fresh game per mode, so no run inherits another's particles, AI or mode. A failed run stops the series.
            # 'gpu' replays with the hook off; whether the game is on the GPU is the NVIDIA setting's
            $modes = @($ReplayModes.Split(',') | ForEach-Object { $_.Trim() } | Where-Object { $_ } | ForEach-Object { if ($_ -eq 'gpu') { 'off' } else { $_ } })
            foreach ($mode in $modes) { if ($mode -notin @('off', 'collision', 'all', 'enhanced')) { throw "Unknown replay mode: $mode" } }
            $root = if (Test-Path -LiteralPath (Join-Path $UxRoot 'minisim')) { Join-Path $UxRoot 'minisim\results' } else { Join-Path $(if($env:UNHOBBLEX_DATA){$env:UNHOBBLEX_DATA}else{Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'UnhobbleX'}) 'benchmarks' }
            $series = Join-Path $root ((Get-Date -Format 'yyyyMMdd-HHmmss') + '-bl2-demo-' + $scene.Route.ToLowerInvariant())
            for ($i = 0; $i -lt $modes.Count; $i++) {
                $label = @{ off = 'off'; collision = 'collision'; all = 'exact'; enhanced = 'enhanced' }[$modes[$i]]
                Write-Output ('Demo replay {0} of {1}: {2}' -f ($i + 1), $modes.Count, $label)
                & (Join-Path $PSScriptRoot 'BL2_StressScene.ps1') @manual -HookMode $modes[$i] -ReplayTrack $ReplayTrack -ModeSchedule $ModeSchedule -Capture:$Capture -OutputDirectory (Join-Path $series $label) -CloseAfterSeconds 45
            }
            Write-Output "Demo replays finished: $series"
            return
        }
        & (Join-Path $PSScriptRoot 'BL2_StressScene.ps1') @manual -HookMode $HookMode -RecordTrack $RecordTrack -CloseAfterSeconds (Get-UnhobbleXSceneLimit $CloseAfterSeconds 45)
        return
    }
    if ($DryRun) {
        [pscustomobject]@{ Game = $GameId; Scene = $scene.Name; Directory = $dir; Route = $scene.Route; Command = $(if ($GameId -eq 'BL2') { 'openl ' + $scene.Route } else { $scene.Route }); Seconds = $CloseAfterSeconds; DisplayMode=$DisplayMode; Width=$display.Width; Height=$display.Height; Windowed=$display.Windowed; FreeMouse=$display.FreeMouse }
        return
    }
    if ($GameId -eq 'Arkham') {
        $launchRoute=$scene.Route
        if (!$forcedRate) { $launchRoute=$launchRoute.Replace('?DisableFrameSmoothing','') }
        & (Join-Path $PSScriptRoot 'ArkhamGOTY_Benchmark_Direct_TEST.ps1') -GameDirectory $dir -DisplayMode $DisplayMode -BackgroundLaunch:$BackgroundLaunch -LaunchUrl $launchRoute -SceneLabel $scene.Name -CloseAfterSeconds $CloseAfterSeconds -ControlPanelPid $ControlPanelPid
        return
    }


    } finally {
        if($displayRun){
            $profileRestored=($scene.Kind -notin @('BL2Benchmark','MEFlyby','MafiaBenchmark','MafiaDemoStreet','MafiaDemoYard','AliceMap','AlicePoint') -or !$CleanupReceipt -or
                ([IO.File]::Exists($CleanupReceipt) -and [IO.File]::ReadAllText($CleanupReceipt).Trim() -eq 'complete'))
            if($CleanupReceipt -and [IO.File]::Exists($CleanupReceipt)){[IO.File]::Delete($CleanupReceipt)}
            Restore-UnhobbleXDisplayRun $displayRun
            if($CleanupReceipt -and $profileRestored){[IO.File]::WriteAllText($CleanupReceipt,'complete')}
        }
    }
}

if ($List) { $catalog | Select-Object Game, Id, Name, Verified; exit 0 }
if ($Game) {
    try { Invoke-Scene $Game $SceneId; exit 0 }
    catch { [Console]::Error.WriteLine($_.Exception.Message); exit 1 }
}
if ($DryRun) { throw 'Choose -Game and -SceneId when using -DryRun.' }

# One key selects a game or scene; no Enter key is needed.
while ($true) {
    Clear-Host
    Write-Host "UnhobbleX - PhysX test scenes`n`n  1. Batman: Arkham Asylum GOTY`n  2. Borderlands 2`n  3. Mirror's Edge`n  4. Cryostasis Tech Demo`n  C. Cryostasis`n  5. Mafia II Classic`n  6. Metro 2033`n  7. Metro: Last Light`n  8. Batman: Arkham City GOTY`n  9. Mafia II Public Demo`n  A. Alice: Madness Returns`n  Q. Quit`n"
    Write-Host 'Choose a game: ' -NoNewline
    $key = [Console]::ReadKey($true).KeyChar.ToString().ToUpperInvariant()
    if ($key -eq 'Q') { exit 0 }
    $gameId = if ($key -eq '1') { 'Arkham' } elseif ($key -eq '2') { 'BL2' } elseif ($key -eq '3') {'ME'} elseif ($key -eq '4') { 'Cryo' } elseif ($key -eq '5') { 'Mafia2' } elseif ($key -eq '6') { 'Metro2033' } elseif ($key -eq '7') { 'MetroLL' } elseif ($key -eq '8') { 'ArkhamCity' } elseif ($key -eq '9') { 'Mafia2Demo' } elseif ($key -eq 'A') { 'Alice' } elseif ($key -eq 'C') { 'CryoFull' } else { continue }
    $scenes = @($catalog | Where-Object { $_.Game -eq $gameId })
    Clear-Host
    Write-Host "UnhobbleX - $gameId test scenes`n"
    for ($i = 0; $i -lt $scenes.Count; $i++) { Write-Host ('  {0}. {1}{2}' -f ($i + 1), $scenes[$i].Name, $(if ($scenes[$i].Verified) { ' (confirmed route)' } else { ' (experimental encounter)' })) }
    Write-Host "  Q. Back`n`n1080p window, logos skipped, $CloseAfterSeconds-second limit. Optional Offline Mode is selected in Steam.`n"
    if ($gameId -eq 'BL2') { Write-Host "Mixed-effects stress supplies guns, grenades and enemies automatically. Other maps equip Chulainn and Quasar, with more weapons/grenades in the backpack.`n" }
    Write-Host 'Choose a scene number (Enter), or Q to go back: ' -NoNewline
    $key = [Console]::ReadLine()
    $number = 0
    if (-not [int]::TryParse($key, [ref]$number) -or $number -lt 1 -or $number -gt $scenes.Count) { continue }
    Write-Host ''
    $previousHookMode=$HookMode
    try { if($gameId -in @('ME','Mafia2','Mafia2Demo')){$HookMode='enhanced'}; Invoke-Scene $gameId $scenes[$number - 1].Id }
    catch { Write-Host $_.Exception.Message -ForegroundColor Red }
    finally {$HookMode=$previousHookMode}
    Write-Host "`nPress any key to return to the scene launcher."
    [void][Console]::ReadKey($true)
}
