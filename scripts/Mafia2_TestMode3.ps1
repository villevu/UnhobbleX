param(
    [string]$GameDirectory,
    [switch]$Demo,
    [switch]$Street,
    [switch]$Yard,
    [string]$ReplayTrack,
    [string]$LiveAimFile,
    [ValidateSet('window1080','window720','fullscreen')][string]$DisplayMode='window1080',
    [ValidateRange(0,3600)][int]$Seconds=180,
    [ValidateSet('enhanced','exact','off')][string]$StartMode='enhanced',
    [switch]$Menu,
    [ValidateRange(1,32)][int]$Threads=8,
    [switch]$Diagnostics,
    [switch]$CallTrace,
    [ValidateRange(16,4096)][int]$CallTraceMaxMB=1024,
    [switch]$NormalDebrisSleep,
    [switch]$ForceDeepSleep2s,
    [switch]$OriginalUpdateRates,
    [switch]$ExperimentalUpdateRates,
    [switch]$CollisionRateExperiment,
    [switch]$QuietClothExperiment,
    [switch]$NoGeometryCache,
    [switch]$VerifyGeometryCache,
    [switch]$OriginalSleepBookkeeping,
    [ValidateScript({$_ -eq 0 -or ($_ -ge 30 -and $_ -le 240)})][int]$FpsLimit=0,
    [switch]$DryRun,
    [string]$RestoreOnly
)
$UxRoot=if((Split-Path $PSScriptRoot -Leaf) -eq 'scripts'){Split-Path $PSScriptRoot}else{$PSScriptRoot}   # repo root in the source tree; the extracted copy keeps everything flat
$ErrorActionPreference='Stop'
. (Join-Path $UxRoot 'tools\SceneDisplay.ps1')
$display=Get-UnhobbleXSceneDisplay -Mode $DisplayMode
. (Join-Path $UxRoot 'tools\GamePaths.ps1')
$gameId=if($Demo){'Mafia2Demo'}else{'Mafia2'}
$edition=if($Demo){'Mafia II Public Demo'}else{'Mafia II Classic'}
$appId=if($Demo){'50280'}else{'50130'}
if($Street -and $Yard){throw 'Choose the distillery street or the front yard preset, not both.'}
if(($Street -or $Yard) -and (!$Demo -or $Menu)){throw 'The distillery street and front yard presets require -Demo and launch automatically.'}
if($ReplayTrack -and !$Street){throw 'A Mafia II take requires the Distillery street preset.'}
if($LiveAimFile -and ($ReplayTrack -or !$Street)){throw 'The live aim loop needs the Distillery street preset and no take.'}
if($LiveAimFile -and !(Test-Path -LiteralPath $LiveAimFile -PathType Leaf)){throw 'The live aim file was not found.'}
$replayLines=@()
if($ReplayTrack){
    $file=Get-Item -LiteralPath $ReplayTrack
    if($file.PSIsContainer -or $file.Length -gt 16384){throw 'Invalid Distillery street take file.'}
    $take=Get-Content -LiteralPath $file.FullName -Raw | ConvertFrom-Json
    $durationMs=[double]$take.duration*1000
    if($take.schema -ne 1 -or $take.kind -cne 'mafia-street-take' -or $take.scene -cne 'distillery-street' -or
        !($durationMs -ge 2000 -and $durationMs -le 90000) -or [Math]::Abs($durationMs-[Math]::Round($durationMs)) -gt 0.0001 -or
        !$take.bursts.Count -or $take.bursts.Count -gt 16){throw 'Invalid Distillery street take metadata.'}
    if($null -ne $take.hold_aim -and $take.hold_aim -isnot [bool]){throw 'Invalid Distillery street aim setting.'}
    $replayLines+=('{0} {1} {2}' -f [int]$durationMs,$take.bursts.Count,[int][bool]$take.hold_aim)
    $previousRelease=0
    $vehicles=@{'curb-car'=1;'sedan'=2;'coupe'=3}
    foreach($burst in $take.bursts){
        $values=@($burst.aim_ms,$burst.fire_ms,$burst.release_ms)+@($burst.target_cm)
        if($values.Count -ne 6 -or @($values | Where-Object {$_ -isnot [int] -and $_ -isnot [long]}).Count -or
            @($values | Where-Object {$_ -lt -200000 -or $_ -gt 200000}).Count){throw 'Invalid Distillery street burst.'}
        $aim,$fire,$release,$x,$y,$z=$values
        if(($replayLines.Count -eq 1 -and $aim -ne 0) -or $aim -lt $previousRelease -or
            $fire-$aim -lt 100 -or $release-$fire -lt 400 -or $release -ge $durationMs -or
            $x -lt -156500 -or $x -gt -150500 -or $y -lt -12600 -or $y -gt -6600 -or $z -lt -2100 -or $z -gt -900){
            throw 'Invalid Distillery street burst timing or target.'
        }
        $stand=@(0,0,0)
        if($null -ne $burst.stand_cm){
            $stand=@($burst.stand_cm)
            if(!$take.hold_aim -or $stand.Count -ne 3 -or @($stand | Where-Object {$_ -isnot [int] -and $_ -isnot [long]}).Count -or
                $stand[0] -lt -154300 -or $stand[0] -gt -153500 -or $stand[1] -lt -10500 -or $stand[1] -gt -8600 -or
                $stand[2] -lt -1850 -or $stand[2] -gt -1800){throw 'Invalid Distillery street firing position.'}
        }
        $vehicle=0
        $damage=0
        if($null -ne $burst.vehicle -or $null -ne $burst.damage_gain){
            $vehicle=$vehicles[[string]$burst.vehicle]
            $damage=$burst.damage_gain
            if(!$take.hold_aim -or !$vehicle -or ($damage -isnot [int] -and $damage -isnot [long]) -or $damage -lt 3 -or $damage -gt 80){
                throw 'Invalid Distillery street vehicle damage target.'
            }
        }
        $end=@(0,0,0)
        if($null -ne $burst.target_end_cm){
            $end=@($burst.target_end_cm)
            if(!$take.hold_aim -or $end.Count -ne 3 -or @($end | Where-Object {$_ -isnot [int] -and $_ -isnot [long]}).Count -or
                $end[0] -lt -156500 -or $end[0] -gt -150500 -or $end[1] -lt -12600 -or $end[1] -gt -6600 -or
                $end[2] -lt -2100 -or $end[2] -gt -900 -or ($vehicle -and $release-$fire -le 3000)){
                throw 'Invalid Distillery street sweep target.'
            }
        }
        if($null -ne $burst.advance_on_explosion -and ($burst.advance_on_explosion -isnot [bool] -or !$vehicle)){
            throw 'Invalid Distillery street explosion timing.'
        }
        $replayLines+=(($values+$stand+@($vehicle,$damage)+$end+@([int][bool]$burst.advance_on_explosion)) -join ' ')
        $previousRelease=$release
    }
}
$preset=[bool]($Street -or $Yard)
if(-not $GameDirectory){$GameDirectory=Find-UnhobbleXGameDirectory -Game $gameId}
if($OriginalUpdateRates -and ($ExperimentalUpdateRates -or $CollisionRateExperiment -or $QuietClothExperiment)){throw 'Choose OriginalUpdateRates or an update-rate experiment; they cannot be combined.'}
if($NoGeometryCache -and $VerifyGeometryCache){throw 'Choose NoGeometryCache or VerifyGeometryCache; they cannot be combined.'}
$geometryCache=$(if($NoGeometryCache){0}elseif($VerifyGeometryCache){2}else{1})
$sleepLookup=(-not $OriginalSleepBookkeeping)
$useCollisionExperiment=[bool]($ExperimentalUpdateRates -or $CollisionRateExperiment)
$useClothExperiment=[bool]($ExperimentalUpdateRates -or $QuietClothExperiment)
if($CallTrace){$Diagnostics=$true}
$game=[IO.Path]::GetFullPath($GameDirectory).TrimEnd('\')
$personal=Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) '2K Games\Mafia II'
$exe=Join-Path $game 'mafia2.exe'
$source=Join-Path $UxRoot 'loader\PhysXLoader.dll'
$introFiles=@('sds\video\Logos.bik','sds\video\Logos.wmv','sds\video\NVidia_logo.bik')
$managed=@('PhysXLoader.dll','physx_loader.log','par_prof.txt','par_window.txt','par_bgactive.txt')+$introFiles
function Hash([string]$p) { (Get-FileHash -LiteralPath $p -Algorithm SHA256).Hash }
function Is-Running { return Test-UnhobbleXSceneGameRunning mafia2 }
function Restore([string]$run) {
    if(Is-Running){throw 'Close Mafia II before restoration; the saved backup is retained.'}
    $manifest=Get-Content -LiteralPath (Join-Path $run 'manifest.json') -Raw | ConvertFrom-Json
    if($manifest.game -ne $game -or $manifest.personal -ne $personal){throw 'Manifest does not match this game/personal directory.'}
    $allowed=@();foreach($name in $managed){$allowed+=Join-Path $game $name}
    foreach($entry in $manifest.files){
        $path=[IO.Path]::GetFullPath($entry.path)
        if($path -notin $allowed -and -not $path.StartsWith($personal.TrimEnd('\')+'\',[StringComparison]::OrdinalIgnoreCase)) {throw 'Restoration target outside the protected directories.'}
        $backup=[IO.Path]::GetFullPath((Join-Path $run $entry.backup))
        if(-not $backup.StartsWith([IO.Path]::GetFullPath($run).TrimEnd('\')+'\',[StringComparison]::OrdinalIgnoreCase)){throw 'Backup path outside the report directory.'}
        if($entry.existed){
            if((Hash $backup) -ne $entry.hash){throw "Backup hash mismatch: $path"}
            for($attempt=0;;++$attempt){
                try {Copy-Item -LiteralPath $backup -Destination $path -Force;break}
                catch {if($attempt -ge 9){throw};Start-Sleep -Milliseconds 300}
            }
            if((Hash $path) -ne $entry.hash){throw "Restoration mismatch: $path"}
        } elseif(Test-Path -LiteralPath $path){Remove-Item -LiteralPath $path -Force}
    }
    @{verified=$true;original_files=@($manifest.files).Count;new_personal_files='preserved';at=(Get-Date).ToString('o')} | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $run 'restoration.json')
    Write-Output "Original loader, saves and settings verified restored. Results: $run"
}
if(Is-Running){throw 'Close Mafia II before starting this protected preview.'}
if($RestoreOnly){Restore ([IO.Path]::GetFullPath($RestoreOnly));return}
if(-not (Test-Path -LiteralPath $source)){throw 'Build loader\build.bat first.'}
if(-not (Test-Path -LiteralPath $exe)){throw "$edition executable not found: $exe"}
$expectedExe=if($Demo){'735D0F17C85A45070F6D83B255C0DBEFAF670BD795D121427BBC633D69E226D9'}else{'44BEFAD4C249CE9F22EC5DFF3DF9860B82C4A62B850352D3383743D86BE7C0A9'}
if((Hash $exe) -ne $expectedExe){throw "Only the inspected $edition executable is supported."}
# Check the runtime the loader will actually choose. Never substitute a core.
$localCore=Join-Path $game 'PhysXCore.dll'
$core=$localCore
# Same order as loader\physx_loader.c: beside the loader, then the core the panel pinned from the game's own PhysX installer, then the installed runtime.
if(-not (Test-Path -LiteralPath $core)){$core=Join-Path $game 'UnhobbleX_PhysX\v2.8.3\PhysXCore.dll'}
if(-not (Test-Path -LiteralPath $core)){
    $registry=[Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]::LocalMachine,[Microsoft.Win32.RegistryView]::Registry32)
    try {
        foreach($key in @('SOFTWARE\NVIDIA Corporation\PhysX\Runtimes','SOFTWARE\Ageia Technologies')){
            $runtime=$registry.OpenSubKey($key)
            if($runtime){try {$base=$runtime.GetValue('PhysXCore Path');if($base){$candidate=Join-Path $base 'v2.8.3\PhysXCore.dll';if(Test-Path -LiteralPath $candidate){$core=$candidate;break}}}finally{$runtime.Dispose()}}
        }
    }finally{$registry.Dispose()}
}
# GPU PhysX (the NVIDIA Control Panel setting) runs NVIDIA's own installed core with the CPU hooks off, so the 2010 core is only required for CPU PhysX.
$gpuPhysX=$false
try {
    $hive=[Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]::LocalMachine,[Microsoft.Win32.RegistryView]::Registry64)
    $nv=$hive.OpenSubKey('SYSTEM\CurrentControlSet\Services\nvlddmkm\Parameters\NVAPI')
    if($nv){try{$id=$nv.GetValue('physxGpuId');if($id -is [byte[]]){foreach($b in $id){if($b){$gpuPhysX=$true}}}}finally{$nv.Dispose()}}
    if(-not $gpuPhysX){$nv=$hive.OpenSubKey('SYSTEM\CurrentControlSet\Services\nvlddmkm\Parameters\Global\NVTweak');if($nv){try{if($nv.GetValue('NvCplPhysxAuto') -eq 1){$gpuPhysX=$true}}finally{$nv.Dispose()}}}
} catch {$gpuPhysX=$false}
if($gpuPhysX){
    if(-not (Test-Path -LiteralPath $core)){throw 'PhysX is set to the GPU, but NVIDIA''s PhysX runtime (v2.8.3) is not installed. Install the NVIDIA PhysX System Software or switch PhysX to the CPU in NVIDIA Control Panel. No runtime files were changed.'}
    Write-Output "PhysX processor: GPU (NVIDIA Control Panel). The game uses NVIDIA's own core; UnhobbleX only runs the scene and records performance."
} elseif(-not (Test-Path -LiteralPath $core) -or (Hash $core) -ne '8768AADE3D87FA1E782F445554582D88B62F2A2FB6070ED616FA8BB64B6F9E85') {throw "This cloth preview requires the verified 2010 PhysX 2.8.3 core (found: $core). Install or Update Mafia II in Games / install to pin the game's own core. No runtime files were changed."}
if($CallTrace -and !$DryRun){
    $captureSource=Join-Path $UxRoot 'tools\PhysXCallCapture.cs'
    if(!(Test-Path -LiteralPath $captureSource)){$captureSource=Join-Path $PSScriptRoot 'PhysXCallCapture.cs'}
    Add-Type -Path $captureSource -ReferencedAssemblies System.dll,System.Core.dll,System.Web.Extensions.dll
}
$scene=if($Street){'Distillery street with Thompson 1928'}elseif($Yard){'Front yard of the starting house with Thompson 1928'}elseif($Menu){'Manual menu launch'}else{'Built-in PhysX benchmark'}
if($DryRun){Write-Output "Geometry-query cache: $geometryCache (1 = normal, 2 = native verification); faster sleep bookkeeping: $sleepLookup.";Write-Output "Update-rate experiments: collision=$useCollisionExperiment, quiet cloth=$useClothExperiment (both off by default).";Write-Output "Validated $edition and 2010 core. $Seconds-second protected preview; $StartMode start; rendering cap $FpsLimit FPS (0 = follow loader policy), adaptive cloth target 60 FPS; original saves/settings restored after exit. Scene: $scene. $(if($display.Windowed){'Uses current APEX PhysX settings; Medium/High exercises cloth and debris.'}else{'Fullscreen: highest graphics settings, APEX PhysX High included (written to the profile, restored afterwards).'}) F5/F6 change modes. Settling-based deep sleep by default; -ForceDeepSleep2s enables the old debug cutoff; emission and lifetimes remain native.";if($ReplayTrack){Write-Output "Distillery street take: $durationMs ms, $($take.bursts.Count) bursts."};return}
$run=Join-Path $(if(Test-Path -LiteralPath (Join-Path $UxRoot 'minisim')){Join-Path $UxRoot 'minisim\results'}else{Join-Path $(if($env:UNHOBBLEX_DATA){$env:UNHOBBLEX_DATA}else{Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'UnhobbleX'}) 'results'}) ((Get-Date -Format 'yyyyMMdd-HHmmss')+$(if($Street){'-mafia2-demo-street'}elseif($Yard){'-mafia2-demo-yard'}elseif($Demo){'-mafia2-demo-benchmark'}else{'-mafia2-mode3'}))
New-Item -ItemType Directory -Path (Join-Path $run 'backups') -Force | Out-Null
$paths=@();foreach($name in $managed){$paths+=Join-Path $game $name}
$videoConfig=Join-Path $personal 'Saves\videoconfig.cfg'
if(-not (Test-Path -LiteralPath $videoConfig)){$paths+=$videoConfig}
if(Test-Path -LiteralPath $personal){$paths+=Get-ChildItem -LiteralPath $personal -File -Recurse | ForEach-Object FullName}
$entries=@();$index=0
foreach($path in $paths){
    $exists=Test-Path -LiteralPath $path;$backup="backups\$index.bin";++$index
    $entry=@{path=$path;existed=$exists;backup=$backup;hash=$null}
    if($exists){$entry.hash=Hash $path;Copy-Item -LiteralPath $path -Destination (Join-Path $run $backup)}
    $entries+=$entry
}
@{game=$game;personal=$personal;files=$entries;seconds=$Seconds;mode=$StartMode;benchmark=(!$Menu -and !$preset);street=[bool]$Street;yard=[bool]$Yard;diagnostics=[bool]$Diagnostics;fps_limit=$FpsLimit;call_trace=[bool]$CallTrace;call_trace_max_mb=$CallTraceMaxMB;debug_deep_sleep_2s=[bool]$ForceDeepSleep2s;settled_deep_sleep=(-not $NormalDebrisSleep);motion_update_budgets=($useCollisionExperiment -or $useClothExperiment);collision_rate_experiment=$useCollisionExperiment;quiet_cloth_experiment=$useClothExperiment;geometry_query_cache=$geometryCache;cheap_sleep_bookkeeping=$sleepLookup} | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $run 'manifest.json')
$environment=@{};$process=$null;$callCapture=$null;$benchmarkQueued=$false;$streetReady=$false;$streetCinematicsSkipped=$false
try {
    $video=if(Test-Path -LiteralPath $videoConfig){([IO.File]::ReadAllText($videoConfig).Trim() -split '\s+')}else{@('0','0','1920','1080','0','0','0','0')}
    if($video.Count -ne 8 -or @($video|Where-Object {$_ -notmatch '^\d+$'}).Count){throw 'Unrecognised Mafia II video settings; the protected files will be restored.'}
    $video[0]='20';$video[1]='20';$video[2]=[string]$display.Width;$video[3]=[string]$display.Height;$video[4]=[string][int](!$display.Windowed)
    [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($videoConfig))
    [IO.File]::WriteAllText($videoConfig,($video -join ' '))
    $maxGraphics=-not $display.Windowed -or $env:PXPAR_MAFIA_MAX_GRAPHICS -eq '1'   # the variable: a windowed measurement with APEX PhysX High, whatever the profile says
    if($maxGraphics -or ($Demo -and !$Menu)){
        $gameParams=@((Join-Path $game 'edit\tables\gameparams.bin'),(Join-Path (Split-Path $game -Parent) 'edit\tables\gameparams.bin')) | Where-Object {Test-Path -LiteralPath $_} | Select-Object -First 1
        if($Demo -and !$Menu -and $gameParams){
            # Classic and the demo share this folder. Only adapt a single backed-up profile.
            $profiles=@($entries | Where-Object { $_.existed -and $_.path -like '*\Saves\*\profile.dat' })
            if($profiles.Count -eq 1){
                if(-not ('UnhobbleXMafia2Profile' -as [type])){Add-Type -TypeDefinition $UnhobbleXMafia2ProfileSource}
                if([UnhobbleXMafia2Profile]::PrepareDemo($profiles[0].path,$gameParams)){
                    Write-Output 'Using a temporary demo profile with your Classic settings. The original will be restored on exit.'
                }
            }
        }
    }
    if($maxGraphics){
        if(-not $gameParams){throw 'Mafia II edit\tables\gameparams.bin was not found; the protected files will be restored.'}
        foreach($line in Set-UnhobbleXMafia2MaxGraphics (Join-Path $personal 'Saves') $gameParams){Write-Output "Highest graphics settings (profile $line); yours are restored afterwards."}}
    foreach($name in @('PXPAR','PXPAR_MAFIA_START_MODE','PXPAR_MAFIA_BENCHMARK','PXPAR_MAFIA_DEMO_STREET','PXPAR_MAFIA_DEMO_YARD','PXPAR_MAFIA_STREET_REPLAY','PXPAR_MAFIA_LIVE_AIM','PXPAR_PROF','PXPAR_CALL_TRACE','PXPAR_MAFIA_FPS_LIMIT','PXPAR_MAFIA_DEEP_SLEEP_2S','PXPAR_MAFIA_SETTLED_DEEP_SLEEP','PXPAR_MAFIA_UPDATE_RATES','PXPAR_MAFIA_COLLISION_RATE','PXPAR_MAFIA_CLOTH_MOTION','PXPAR_MAFIA_GEOMETRY_CACHE','PXPAR_MAFIA_SLEEP_LOOKUP','SteamAppId','SteamGameId')){$environment[$name]=[Environment]::GetEnvironmentVariable($name,'Process')}
    $env:PXPAR=[string]$Threads;$env:PXPAR_MAFIA_START_MODE=$StartMode;$env:PXPAR_PROF=$(if($Diagnostics){'1'}else{'0'});$env:SteamAppId=$appId;$env:SteamGameId=$appId
    $env:PXPAR_MAFIA_BENCHMARK=$(if($Menu -or $preset){'0'}else{'1'})
    $env:PXPAR_MAFIA_DEMO_STREET=$(if($Street){'1'}else{'0'})
    $env:PXPAR_MAFIA_DEMO_YARD=$(if($Yard){'1'}else{'0'})
    if($ReplayTrack){
        $inputPath=Join-Path $run 'replay.txt'
        [IO.File]::WriteAllLines($inputPath,[string[]]$replayLines,[Text.Encoding]::ASCII)
        $env:PXPAR_MAFIA_STREET_REPLAY=$inputPath
    }else{$env:PXPAR_MAFIA_STREET_REPLAY=$null}
    $env:PXPAR_MAFIA_LIVE_AIM=$(if($LiveAimFile){(Resolve-Path -LiteralPath $LiveAimFile).Path}else{$null})
    $env:PXPAR_CALL_TRACE=$(if($CallTrace){'1'}else{'0'})
    $env:PXPAR_MAFIA_FPS_LIMIT=[string]$FpsLimit
    $env:PXPAR_MAFIA_DEEP_SLEEP_2S=$(if($ForceDeepSleep2s){'1'}else{'0'})
    $env:PXPAR_MAFIA_SETTLED_DEEP_SLEEP=$(if($NormalDebrisSleep){'0'}else{'1'})
    $env:PXPAR_MAFIA_GEOMETRY_CACHE=[string]$geometryCache
    $env:PXPAR_MAFIA_SLEEP_LOOKUP=$(if($sleepLookup){'1'}else{'0'})
    $env:PXPAR_MAFIA_UPDATE_RATES='0'
    $env:PXPAR_MAFIA_COLLISION_RATE=$(if($useCollisionExperiment){'1'}else{'0'})
    $env:PXPAR_MAFIA_CLOTH_MOTION=$(if($useClothExperiment){'1'}else{'0'})
    Copy-Item -LiteralPath $source -Destination (Join-Path $game 'PhysXLoader.dll') -Force
    $log=Join-Path $game 'physx_loader.log'
    if($ReplayTrack -and (Test-Path -LiteralPath $log)){Remove-Item -LiteralPath $log}
    if($Diagnostics){[IO.File]::WriteAllText((Join-Path $game 'par_prof.txt'),'')}
    elseif(Test-Path -LiteralPath (Join-Path $game 'par_prof.txt')){Remove-Item -LiteralPath (Join-Path $game 'par_prof.txt')}
    if(-not $Menu){foreach($name in $introFiles){$path=Join-Path $game $name;if(Test-Path -LiteralPath $path){Remove-Item -LiteralPath $path}}}
    if(-not $Menu -and $display.Windowed){[IO.File]::WriteAllText((Join-Path $game 'par_bgactive.txt'),'')}
    Write-Output "$edition Mode 3 uses adaptive cloth iterations with a 60 FPS target. Native emission, IDs and lifetimes retained."
    Write-Output "Update-rate experiments: collision=$useCollisionExperiment, quiet cloth=$useClothExperiment. Movement stays at native cadence."
    if($ForceDeepSleep2s){Write-Output 'DEBUG: forced freeze after 2 seconds, including airborne debris; no support or force wake.'}
    elseif(!$NormalDebrisSleep){Write-Output 'Settled debris enters deep sleep after 0.25 seconds of stable contact, or after 1.5 seconds if supported and slow. Airborne debris stays active. Support checks are grouped by spatial cell about once per two seconds, budgeted to 64 rows per packet visit with up to 0.5 seconds deferral; meaningful velocity/displacement changes wake debris immediately. Complex shape lists use private clones up to 4096 nodes.'}
    Write-Output "Frame cap: $FpsLimit FPS (0 = follow loader policy). Detailed PhysX profiler: $([bool]$Diagnostics). Per-second performance samples are saved with the results."
    Write-Output "Scene: $scene."
    Write-Output $(if(-not $maxGraphics){'Uses current APEX PhysX settings (Medium/High exercises cloth and debris).'}else{'Uses the highest graphics settings, APEX PhysX High included.'})
    Write-Output ('F5/F6 change Off/Exact/Enhanced. Close the game to end the preview. ' + $(if($Seconds){'The preview also closes at the time limit. '}else{''}) + 'The launcher restores the original saves and settings.')
    $demoFlag=if($Demo){' -Demo'}else{''}
    Write-Output "Recovery after interruption: .\Mafia2_TestMode3.ps1$demoFlag -GameDirectory '$game' -RestoreOnly '$run'"
    if($CallTrace){Write-Output "Per-call trace enabled ($CallTraceMaxMB MB limit): inclusive wall timings at intercepted boundaries, not every internal function. Profiling can change FPS."}
    $process=Start-Process -FilePath $exe -WorkingDirectory $game -PassThru
    if($CallTrace){$callCapture=New-Object FixPhysx.PhysXCallCapture -ArgumentList $process.Id,$run,$CallTraceMaxMB;$callCapture.Start()}
    $process.Id | Set-Content -LiteralPath (Join-Path $run 'pid.txt')
    $watch=[Diagnostics.Stopwatch]::StartNew();$shown=@{};$samples=@();$mapping=$null;$view=$null;$lastCpu=0.0;$lastTime=0.0;$lastFrames=0
    $replayFinished=$false
    while(-not $process.HasExited -and !$replayFinished -and ($Seconds -eq 0 -or $watch.Elapsed.TotalSeconds -lt $Seconds)){
        [void]$process.WaitForExit(1000)
        if(-not $process.HasExited){
            $process.Refresh();$elapsed=$watch.Elapsed.TotalSeconds;$cpu=$process.TotalProcessorTime.TotalSeconds
            if(-not $mapping){try {$mapping=[IO.MemoryMappedFiles.MemoryMappedFile]::OpenExisting("PhysXParCtl_$($process.Id)");$view=$mapping.CreateViewAccessor(0,32768,[IO.MemoryMappedFiles.MemoryMappedFileAccess]::Read)}catch {}}
            $frames=0;if($view){$frames=$view.ReadUInt32(0x1404)}
            $samples+=[pscustomobject]@{seconds=$elapsed;cpu_cores=($cpu-$lastCpu)/($elapsed-$lastTime);working_set_mb=$process.WorkingSet64/1MB;threads=$process.Threads.Count;frames=$frames;fps=($frames-$lastFrames)/($elapsed-$lastTime)}
            $lastCpu=$cpu;$lastTime=$elapsed;$lastFrames=$frames
        }
        if(Test-Path -LiteralPath $log){foreach($line in (Get-Content -LiteralPath $log -ErrorAction SilentlyContinue | Where-Object {$_ -match 'par/mafia(?::|/street:)'})){
            if(-not $shown.ContainsKey($line)){$shown[$line]=$true;Write-Output $line}
            if($Demo -and !$Menu -and $line -match 'automatic benchmark cancelled'){throw "Mafia II Public Demo did not reach the launch menu state for $scene."}
            if($preset -and $line -match 'par/mafia/street: (street setup timed out|street hooks could not be installed|magazine setup failed|Lua error:)'){throw "Mafia II Public Demo could not prepare the $(if($Yard){'front yard'}else{'distillery street'}) preset."}
            if($preset -and $line -match 'par/mafia/street: cinematic bypass failed'){throw "Mafia II Public Demo could not skip the $(if($Yard){'front yard'}else{'distillery street'}) preset cinematics."}
            if($ReplayTrack -and $line -match 'par/mafia/street: replay failed: (.+)$'){throw "Distillery street replay failed. $($Matches[1])"}
            if($ReplayTrack -and $line -match 'par/mafia/street: replay window \d+ \d+ \d+$'){$replayFinished=$true}
        }}
    }
    if(-not $process.HasExited){[void]$process.CloseMainWindow();if(-not $process.WaitForExit(10000)){Stop-Process -Id $process.Id;$process.WaitForExit()}}
} finally {
    if($callCapture){try {
        $callCapture.Stop();if($callCapture.Error){Write-Warning $callCapture.Error}
        $captureReportPath=Join-Path $run 'physx-calls-summary.json'
        if(Test-Path -LiteralPath $captureReportPath){
            $captureReport=Get-Content -LiteralPath $captureReportPath -Raw | ConvertFrom-Json
            Write-Output "Call trace: $($captureReport.recorded_calls) records; dropped $($captureReport.dropped_records); file-limit omissions $($captureReport.not_saved_by_file_limit); pending $($captureReport.pending_records_at_end). Results: $run"
            if(!$captureReport.recorded_calls -or $captureReport.dropped_records -or $captureReport.not_saved_by_file_limit -or $captureReport.pending_records_at_end -or !$captureReport.process_exited){Write-Warning 'Call trace is empty or incomplete; inspect physx-calls-summary.json before interpreting totals.'}
        } else {Write-Warning 'Call trace summary missing; capture did not complete.'}
    }catch {Write-Warning $_}}
    try {
        if($view){$view.Dispose()};if($mapping){$mapping.Dispose()}
        if($samples){$samples | Export-Csv -LiteralPath (Join-Path $run 'performance.csv') -NoTypeInformation}
    } catch {Write-Warning "Performance recording failed; continuing restoration: $_"}
    foreach($name in $environment.Keys){[Environment]::SetEnvironmentVariable($name,$environment[$name],'Process')}
    if($process -and -not $process.HasExited){Stop-Process -Id $process.Id;$process.WaitForExit()}
    try {
        $log=Join-Path $game 'physx_loader.log'
        if(Test-Path -LiteralPath $log){
            Copy-Item -LiteralPath $log -Destination (Join-Path $run 'physx_loader.log')
            $text=Get-Content -LiteralPath $log -Raw
            $benchmarkQueued=$text -match 'native benchmark menu action queued'
            $streetReady=$text -match 'par/mafia/street: Thompson selected:' -and $text -match 'par/mafia/street: infinite magazines enabled for Vito'
            $streetCinematicsSkipped=$text -match 'par/mafia/street: skipped fmv_intro_start' -and ($Yard -or $text -match 'par/mafia/street: skipped fmv_0505_start')   # the yard never reaches the second cinematic
            $clothLogs=[regex]::Matches($text,'par/mafia: cloth step').Count
            @{call_trace_requested=[bool]$CallTrace;call_trace_summary_present=(Test-Path -LiteralPath (Join-Path $run 'physx-calls-summary.json'));settled_deep_sleep_installed=($text -match 'par/mafia/deep: settling sleep installed');debug_deep_sleep_installed=($text -match 'par/mafia/deep: DEBUG');deep_sleep_work_logged=($text -match 'par/mafia/deep: particle visits checked [0-9]+, frozen [1-9]');debris_sleep_installed=($text -match 'par/mafia/sleep: resting contact reuse installed');debris_sleep_work_logged=($text -match 'particle visits checked [0-9]+, slept [1-9]');ready=($text -match 'par/mafia: Mode 3 cloth preview ready');benchmark_requested=($text -match 'requesting native benchmark');benchmark_profile_ready=($text -match 'requesting native benchmark: profile/main menu ready');benchmark_action_queued=($text -match 'native benchmark menu action queued');benchmark_scene_opened=($text -match 'native benchmark scene-open request submitted');street_ready=$streetReady;street_cinematics_skipped=$streetCinematicsSkipped;cloth_steps_logged=$clothLogs;exception_logged=($text -match 'EXCEPTION code=');note=$(if($clothLogs){'Cloth simulation recorded. See performance.csv for one-second frame/CPU samples and the log for optional profiling.'}else{'No cloth steps recorded; this run does not validate gameplay performance.'})} | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $run 'report.json')
        }
    } finally {Restore $run; if($env:UNHOBBLEX_SCENE_CLEANUP_RECEIPT){[IO.File]::WriteAllText($env:UNHOBBLEX_SCENE_CLEANUP_RECEIPT,'complete')}}
}
if($Street -and !$streetReady){throw 'Mafia II Public Demo did not reach the distillery street with the Thompson equipped.'}
if($ReplayTrack){
    $window=[regex]::Match([string]$text,'(?m)par/mafia/street: replay window (\d+ \d+ \d+)\s*$')
    if(!$window.Success){throw 'Distillery street did not complete its replay window.'}
    Write-Output ('[mafia-replay-window] '+$window.Groups[1].Value)
}
if($Yard -and !$streetReady){throw 'Mafia II Public Demo did not reach the front yard with the Thompson equipped.'}
if($preset -and !$streetCinematicsSkipped){Write-Warning 'The loader did not confirm the cinematic skips. See physx_loader.log for the scene transition.'}
if($Demo -and !$Menu -and !$preset -and !$benchmarkQueued){throw 'Mafia II Public Demo did not start its benchmark. Confirm the game is using the bundled PhysX 2.8.3.37 runtime with CPU PhysX.'}
