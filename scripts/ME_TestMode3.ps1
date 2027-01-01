param(
    [string]$GameDirectory,
    [ValidateSet('window1080','window720','fullscreen')][string]$DisplayMode='window1080',
    [ValidateRange(1,12)][int]$Bursts=12,
    [ValidateRange(0,3600)][int]$Seconds=900,
    [string]$Map='factory_p?LoadCheckpoint=Pursuit_chase',
    [ValidateRange(640,3840)][int]$Width=1280,
    [ValidateRange(480,2160)][int]$Height=720,
    [switch]$DryRun,
    [switch]$CarpetTest,
    [switch]$Flyby,
    [ValidateSet('off','exact','enhanced','promax')][string]$StartMode='enhanced',
    [ValidateRange(0,32)][int]$VirtualDesktop=0,   # 1..n: windowed runs open on that virtual desktop (the loader moves the window, par_bg.c)
    [ValidateRange(0,1000)][int]$MaxFps=0,         # 0: the game's own limit (MaxSmoothedFrameRate=62); else this limit for the run, restored afterwards
    [ValidateRange(1,32)][int]$Threads=8,          # PhysX collision threads (PXPAR), the physics thread included
    [ValidateRange(0,500)][int]$SlowFrameMs=0,     # diagnostics: physics time per frame and the frames over this many ms in the fps log (PXPAR_SLOW_FRAME_MS, 5-500)
    [switch]$ClothProbe,
    [switch]$ClothThreads,                         # developer test: ME's cloth on the thread pool (PXPAR_ME_CLOTH; not proven bit-identical yet)                           # diagnostics: time ME's cloth step per phase and per cloth (PXPAR_ME_CLOTH_PROBE, me_cloth_probe.h)
    [ValidateRange(0,10000)][int]$BurstTestMs=0,   # test: in Pro Max a punch glass burst every this many ms without input (PXPAR_ME_BURST_TEST, 250-10000)
    [string]$RestoreOnly
)
$UxRoot=if((Split-Path $PSScriptRoot -Leaf) -eq 'scripts'){Split-Path $PSScriptRoot}else{$PSScriptRoot}   # repo root in the source tree; the extracted copy keeps everything flat
$ErrorActionPreference='Stop'
. (Join-Path $UxRoot 'tools\SceneDisplay.ps1')
$display=Get-UnhobbleXSceneDisplay -Mode $DisplayMode -Width $(if($PSBoundParameters.ContainsKey('Width')){$Width}else{0}) -Height $(if($PSBoundParameters.ContainsKey('Height')){$Height}else{0}) -VirtualDesktop $VirtualDesktop
$Width=$display.Width;$Height=$display.Height
. (Join-Path $UxRoot 'tools\GamePaths.ps1')
if(-not $GameDirectory){$GameDirectory=Find-UnhobbleXGameDirectory -Game ME}
$gameRoot=[IO.Path]::GetFullPath($GameDirectory)
$exe=Join-Path $gameRoot 'MirrorsEdge.exe'
$loader=Join-Path $gameRoot 'PhysXLoader.dll'
$source=Join-Path $UxRoot 'loader\PhysXLoader.dll'
$cookedRoot=[IO.Path]::GetFullPath((Join-Path $gameRoot '..\TdGame\CookedPC'))
$glassSource=Join-Path $cookedRoot 'Effects\PX_ImpactEffects.upk'
$glassTarget=Join-Path $cookedRoot 'Effects\PXPar_ImpactEffects.upk'
$documents=[IO.Path]::Combine([Environment]::GetFolderPath('MyDocuments'),"EA Games\Mirror's Edge")
function Game-IsRunning {
    return Test-UnhobbleXSceneGameRunning MirrorsEdge
}
if(Game-IsRunning){throw 'Close Mirror''s Edge before running or restoring this preview.'}
function Hash($path){(Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash}
function Restore-Preview($run){
    $manifest=Get-Content -Raw -LiteralPath (Join-Path $run 'manifest.json') | ConvertFrom-Json
    if(Game-IsRunning){throw 'Close Mirror''s Edge before restoration.'}
    $verified=0
    $failures=@()
    foreach($entry in $manifest.files){
        # A file can stay locked briefly after exit. Restore the other files even if one stays locked.
        for($attempt=0; ; ++$attempt){
            try {
                if($entry.existed){
                    if(!(Test-Path -LiteralPath $entry.path) -or (Hash $entry.path) -ne $entry.hash){
                        Copy-Item -LiteralPath (Join-Path $run $entry.backup) -Destination $entry.path -Force
                    }
                    if((Hash $entry.path) -ne $entry.hash){throw "Restoration mismatch: $($entry.path)"}
                }elseif(Test-Path -LiteralPath $entry.path){Remove-Item -LiteralPath $entry.path -Force}
                ++$verified
                break
            } catch {
                if($attempt -ge 9){$failures+="$(Split-Path $entry.path -Leaf): $($_.Exception.Message)";break}
                Start-Sleep -Milliseconds 300
            }
        }
    }
    if($failures.Count){throw "Mirror's Edge restoration incomplete. Backup: $run. $($failures -join ' | ')"}
    # Preserve new personal files: another application or the player may have
    # created them during the preview. Restore only known original files.
    $personalRoot=[IO.Path]::GetFullPath($manifest.documents).TrimEnd('\')+'\'
    $original=@{}; foreach($entry in $manifest.files){$original[$entry.path.ToLowerInvariant()]=$true}
    $newFiles=@()
    if(Test-Path -LiteralPath $manifest.documents){
        foreach($file in Get-ChildItem -LiteralPath $manifest.documents -File -Recurse){
            $resolved=[IO.Path]::GetFullPath($file.FullName)
            if(-not $resolved.StartsWith($personalRoot,[StringComparison]::OrdinalIgnoreCase)){throw 'Unexpected restoration target outside personal game directory.'}
            if(-not $original.ContainsKey($resolved.ToLowerInvariant())){$newFiles+=$resolved}
        }
    }
    @{restored=$true;verified_files=$verified;new_personal_files_preserved=$newFiles;at=(Get-Date).ToString('o')} | ConvertTo-Json -Depth 3 | Set-Content -LiteralPath (Join-Path $run 'restoration.json')
    Write-Output "Previous loader and $verified original files verified after restoration. Reports: $run"
}
if($RestoreOnly){Restore-Preview ([IO.Path]::GetFullPath($RestoreOnly)); return}
if(-not (Test-Path -LiteralPath $exe)){throw "Mirror's Edge not found at $exe. Pass -GameDirectory with its Binaries folder."}
if(-not (Test-Path -LiteralPath $source)){throw 'Build loader\build.bat first.'}
if((Hash $exe) -ne 'A0F653B63B299D5D3899B8B4FA6E4D47EEB390BF26B1F020710482EABFE297F0'){throw 'This preview supports only the inspected Mirror''s Edge executable.'}
if(-not (Test-Path -LiteralPath $glassSource)){throw "Original glass package missing: $glassSource"}
$quickLaunch=Join-Path $UxRoot 'tools\me_quick_launch.ps1'
$quick=Test-Path -LiteralPath $quickLaunch
$checkpoints=@{'factory_p?LoadCheckpoint=Pursuit_chase'='Pirandello Kruger, checkpoint E';'Stormdrain_p?LoadCheckpoint=Container'='Jacknife, checkpoint B';'cranes_p?LoadCheckpoint=SP03_Office_01'='Heat, checkpoint B';'convoy_p?LoadCheckpoint=Atrium_soft_cp'='Kate, checkpoint E';'Scraper_p?LoadCheckpoint=Server_room'='The Shard, checkpoint F'}
$checkpoint=if($checkpoints.ContainsKey($Map)){$checkpoints[$Map]}else{$Map}
if($Flyby -and !$PSBoundParameters.ContainsKey('Map')){$Map='escape_p?LoadCheckpoint=ChaseFlyby?Causeevent=startflyby'}
$tdEngine=Join-Path $documents 'TdGame\Config\TdEngine.ini'
$iniStart=!$quick -and (Test-Path -LiteralPath $tdEngine -PathType Leaf) -and (
    ($Flyby -and $Map -eq 'escape_p?LoadCheckpoint=ChaseFlyby?Causeevent=startflyby') -or (!$Flyby -and $checkpoints.ContainsKey($Map)))
if($Flyby -and !$quick -and !$iniStart){throw 'Use the standard flyby route and start the game normally once to create TdEngine.ini.'}
if($DryRun -and $Flyby){Write-Output "Validated Mirror's Edge flyby: $Map; mode $StartMode; $($display.Label); launcher limit $Seconds seconds."; return}
if($DryRun){Write-Output "Validated executable. Preview starts $StartMode (CarpetTest selects Pro Max when starting Enhanced). Enhanced: threaded CPU PhysX with stock effects. Pro Max: $Bursts glass emitters per action, 350ms cooldown, held punches, the 120-degree sweep and no-clip flight. $Seconds seconds; ${Width}x${Height} window; $(if($quick -or $iniStart){$Map}else{"main menu, then load $checkpoint"}); protected restoration including private package."; return}
$run=Join-Path $(if(Test-Path -LiteralPath (Join-Path $UxRoot 'minisim')){Join-Path $UxRoot 'minisim\results'}else{Join-Path $(if($env:UNHOBBLEX_DATA){$env:UNHOBBLEX_DATA}else{Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'UnhobbleX'}) 'results'}) ((Get-Date -Format 'yyyyMMdd-HHmmss')+'-me-mode3')
New-Item -ItemType Directory -Path (Join-Path $run 'backups') -Force | Out-Null
$glassGenerated=Join-Path $run 'PXPar_ImpactEffects.upk'
try{& (Join-Path $UxRoot 'tools\me_glass_asset.ps1') -Source $glassSource -Output $glassGenerated | Out-Null}
catch{throw "Private glass package generation failed; game files unchanged. $($_.Exception.Message)"}
$paths=@($loader,(Join-Path $gameRoot 'physx_loader.log'),(Join-Path $gameRoot 'par_allow280.txt'),$glassTarget)
# The stock flyby stops at 54 s of its 90-second camera path and quits (tools\me_flyby_full.ps1). For the run, a copy of its level with the
# whole path replaces the installed one, which is backed up and restored with the other files; the game still quits at the end.
$flybyLevel=Join-Path $cookedRoot 'Maps\SP01\Escape_R1_Spt.me1'; $flybyGenerated=Join-Path $run 'flyby\Escape_R1_Spt.me1'; $fullFlyby=$false
if($Flyby){
    try{& (Join-Path $UxRoot 'tools\me_flyby_full.ps1') -Source $flybyLevel -Output $flybyGenerated | Out-Null; $fullFlyby=$true; $paths+=$flybyLevel}
    catch{Write-Output "Full-length flyby unavailable, the game's own 54-second flyby runs: $($_.Exception.Message)"}
}
if(Test-Path -LiteralPath $documents){$paths+=@(Get-ChildItem -LiteralPath $documents -File -Recurse | ForEach-Object FullName)}
$files=@(); $index=0
foreach($path in $paths){
    $exists=Test-Path -LiteralPath $path; $backup="backups\$index.bin"; ++$index
    $entry=@{path=$path;existed=$exists;backup=$backup;hash=$null}
    if($exists){$entry.hash=Hash $path; Copy-Item -LiteralPath $path -Destination (Join-Path $run $backup)}
    $files+=$entry
}
@{documents=$documents;files=$files;game=$gameRoot;bursts=$Bursts;map=$Map;width=$Width;height=$Height} | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $run 'manifest.json')
$environment=@{}; $process=$null
try {
    # Fullscreen: the highest graphics settings (SceneDisplay.ps1) in TdEngine.ini; the personal files backed up above are restored on exit.
    if(Test-Path -LiteralPath $tdEngine){
        $graphics=[ordered]@{}
        if(-not $display.Windowed){
            $graphics=Get-UnhobbleXMaxGraphics 'ME'
            Write-Output 'Fullscreen: highest graphics settings for this run (highest detail, 8x anti-aliasing, 16x anisotropic filtering, PhysX effects); yours are restored afterwards.'
        }
        if($Flyby){
            if(!$graphics.Contains('SystemSettings')){$graphics['SystemSettings']=[ordered]@{}}
            $graphics['SystemSettings']['PhysXEnhanced']='True'
        }
        if($env:PXPAR_FRAME_BENCH -match '^\d{4}$' -and ([int]$env:PXPAR_FRAME_BENCH -band 4096) -and ([int]$env:PXPAR_FRAME_BENCH -band 1023)){
            # A common benchmark override is known before the first PlayerTick.
            $graphics['Engine.GameEngine']=[ordered]@{bSmoothFrameRate='FALSE'}
        } elseif($MaxFps -gt 0){
            # The game smooths to at most MaxSmoothedFrameRate (62 by default); measurement runs raise it to see what limits the frame beyond that.
            $graphics['Engine.GameEngine']=[ordered]@{bSmoothFrameRate='TRUE';MaxSmoothedFrameRate=[string]$MaxFps}
            Write-Output "Frame limit for this run: $MaxFps fps (yours is restored afterwards)."
        }
        if(-not $quick){
            if($iniStart){
                $graphics['URL']=[ordered]@{Map=$Map;LocalMap=$Map}
                # Keep the startup movie out of the panel's timed benchmark window.
                $graphics['FullScreenMovie']=[ordered]@{StartupMovies=''}
            }
            if(!$graphics.Contains('SystemSettings')){$graphics['SystemSettings']=[ordered]@{}}
            $graphics['SystemSettings']['ResX']=[string]$Width; $graphics['SystemSettings']['ResY']=[string]$Height
            $graphics['SystemSettings']['Fullscreen']=if($display.Windowed){'False'}else{'True'}
        }
        # The game rebuilds TdEngine.ini from its defaults, and re-applies its compatibility bucket (1600x1200 fullscreen), when [IniVersion] does not
        # hold the default inis' timestamps as it computes them now. It computes them with the current daylight-saving offset, so an ini written in
        # summer is rebuilt in winter and the settings above would be lost. Today's stamps keep them; the personal files are restored afterwards.
        $iniSources=@((Join-Path $gameRoot '..\Engine\Config\BaseEngine.ini'),(Join-Path $gameRoot '..\TdGame\Config\DefaultEngine.ini'))
        if($graphics.Count -and @($iniSources | Where-Object {Test-Path -LiteralPath $_}).Count -eq 2){
            $graphics['IniVersion']=[ordered]@{}
            for($i=0;$i -lt 2;$i++){
                $stamp=[IO.File]::GetLastWriteTimeUtc($iniSources[$i])
                $shift=[TimeZoneInfo]::Local.GetUtcOffset([DateTime]::UtcNow)-[TimeZoneInfo]::Local.GetUtcOffset($stamp)
                $graphics['IniVersion'][[string]$i]=([DateTimeOffset]::new($stamp).ToUnixTimeSeconds()+[long]$shift.TotalSeconds).ToString('0')+'.000000'
            }
        }
        if($graphics.Count){Set-UnhobbleXIniFile $tdEngine $graphics}
    }
    foreach($key in @('PXPAR_FRAME_BENCH','PXPAR_ALLOW280','PXPAR_ME_EFFECTS','PXPAR_ME_BURSTS','PXPAR_ME_CARPET_TEST','PXPAR_ME_PRIVATE_GLASS','PXPAR_ME_START_MODE','PXPAR','PXPAR_FPS_LOG','PXPAR_ME_BURST_TEST','PXPAR_SLOW_FRAME_MS','PXPAR_ME_CLOTH_PROBE','PXPAR_ME_CLOTH','PXPAR_SCENE_WINDOWED','PXPAR_SCENE_FREE_MOUSE','PXPAR_SCENE_DESKTOP')){$environment[$key]=[Environment]::GetEnvironmentVariable($key,'Process')}
    if ($MaxFps -gt 0 -and !$env:PXPAR_FRAME_BENCH) {
        # Explicit measurement runs use the INI limit above even in Plus and Max.
        $env:PXPAR_FRAME_BENCH='4096'
    }
    $env:PXPAR_ALLOW280='1'; $env:PXPAR_ME_EFFECTS='1'; $env:PXPAR_ME_BURSTS=[string]$Bursts; $env:PXPAR=[string]$Threads; $env:PXPAR_FPS_LOG='5'   # fps every 5 s in physx_loader.log, Off included (par_ctl.c)
    if($display.VirtualDesktopId){
        # Another virtual desktop: the loader keeps the unfocused game running (told it is active) and moves its window there, behind other windows.
        $env:PXPAR_SCENE_WINDOWED='1'; $env:PXPAR_SCENE_FREE_MOUSE='1'; $env:PXPAR_SCENE_DESKTOP=$display.VirtualDesktopId
        Write-Output "The game opens on virtual desktop $VirtualDesktop."
    }
    $env:PXPAR_ME_CARPET_TEST=if($CarpetTest){'1'}else{'0'}
    $env:PXPAR_ME_BURST_TEST=if($BurstTestMs){[string]$BurstTestMs}else{$null}
    $env:PXPAR_SLOW_FRAME_MS=if($SlowFrameMs){[string]$SlowFrameMs}else{$null}
    $env:PXPAR_ME_CLOTH_PROBE=if($ClothProbe){'1'}else{$null}
    $env:PXPAR_ME_CLOTH=if($ClothThreads){'1'}else{$null}
    $env:PXPAR_ME_PRIVATE_GLASS='1'
    if($CarpetTest -and $StartMode -eq 'enhanced'){$StartMode='promax'}   # flight is Pro Max only
    $env:PXPAR_ME_START_MODE=$StartMode
    Copy-Item -LiteralPath $glassGenerated -Destination $glassTarget -Force
    Copy-Item -LiteralPath $source -Destination $loader -Force
    if($fullFlyby){Copy-Item -LiteralPath $flybyGenerated -Destination $flybyLevel -Force; Write-Output 'Full-length flyby: 90 seconds (the game''s own cuts it at 54); the original level file is restored afterwards.'}
    Write-Output "Starting $StartMode. Enhanced uses threaded CPU PhysX with stock effects. Pro Max adds $Bursts glass emitters on punches, barges and takeoffs, plus concrete and sparks on punches. Every eleventh punch uses $($Bursts*5) glass emitters across a 120-degree sweep."
    Write-Output 'Pro Max uses a private glass pool (3500 particles / 450 reserve) and raises the emitter component limit to 512. The private package is restored/removed on exit.'
    Write-Output 'Pro Max only: hold Space 1 second for no-clip flight with collision-capable PhysX gas below Faith if supported. WASD steer, Space rise, C descend, Shift 4x speed; Ctrl cancels after 2 seconds. Release Space before re-entering. Returning to Enhanced, Exact or Off restores normal movement.'
    if($CarpetTest){Write-Output 'Carpet smoke test: mount once, fly gently for one second, then look down to inspect the gas.'}
    Write-Output 'F6 = next available mode, F5 = previous mode. Close the game and keep this console open for restoration.'
    Write-Output "Recovery if interrupted: .\ME_TestMode3.ps1 -RestoreOnly '$run'"
    $limit=$Seconds   # (a validated parameter cannot be raised past its range)
    if($quick){
        Write-Output "Quick start: ${Width}x${Height} window, $Map, no startup movies."
        try{$gameProcessId=& $quickLaunch -Exe $exe -Url $Map -Width $Width -Height $Height -Fullscreen:(!$display.Windowed)}
        catch{throw "Protected quick launch failed. $($_.Exception.Message)"}
    }else{
        if($iniStart){
            Write-Output "Starting $Map directly. TdEngine.ini will be restored on exit."
        }else{
            Write-Output "Load $checkpoint from Chapters. Your save must have reached that chapter."
            if($limit -gt 0){$limit+=120}
        }
        $gameProcessId=(Start-Process -FilePath $exe -WorkingDirectory $gameRoot -PassThru).Id
    }
    $process=Get-Process -Id ([int]$gameProcessId)
    if($Flyby){$null=$process.Handle} # Keep the process handle so ExitCode survives process exit.
    $process.Id | Set-Content -LiteralPath (Join-Path $run 'pid.txt')
    $timer=[Diagnostics.Stopwatch]::StartNew(); $shown=@{}
    while(-not $process.HasExited -and ($limit -eq 0 -or $timer.Elapsed.TotalSeconds -lt $limit)){
        $null=$process.WaitForExit(1000)
        $liveLog=Join-Path $gameRoot 'physx_loader.log'
        if(Test-Path -LiteralPath $liveLog){
            foreach($line in (Get-Content -LiteralPath $liveLog -ErrorAction SilentlyContinue | Where-Object {$_ -match 'par/me(?:/carpet|/fog|/budget|/glass)?:.*(selected glass|private glass ready|burst;|disabled|failed|NOT installed|mounted|dismounted|schemas|component limit|active-components=|glass PhysX system|emission waiting|scheduled punch|static-collision|emitter started|emission stopped|unavailable)'})){
                if(-not $shown.ContainsKey($line)){$shown[$line]=$true; Write-Output $line}
            }
        }
    }
    if(-not $process.HasExited){
        Write-Output 'Preview time limit reached; closing the preview game.'
        if(-not $process.CloseMainWindow()){Stop-Process -Id $process.Id}
        if(-not $process.WaitForExit(10000)){Stop-Process -Id $process.Id; $process.WaitForExit()}
        if($Flyby){throw 'Mirror''s Edge did not exit before the flyby time limit.'}
    }
    if($Flyby){
        if($process.ExitCode -ne 0){throw "Mirror's Edge exited during the flyby (code $($process.ExitCode))."}
        Write-Output 'Mirror''s Edge flyby exited (code 0).'
    }
} finally {
    foreach($key in $environment.Keys){[Environment]::SetEnvironmentVariable($key,$environment[$key],'Process')}
    if($process -and -not $process.HasExited){Stop-Process -Id $process.Id; $process.WaitForExit()}
    if($process){$process.Dispose()}
    try {
    $log=Join-Path $gameRoot 'physx_loader.log'
    if(Test-Path -LiteralPath $log){
        Copy-Item -LiteralPath $log -Destination (Join-Path $run 'physx_loader.log')
        $captured=Get-Content -LiteralPath $log -Raw
        $events=[regex]::Matches($captured,'(jump|door|punch) burst; jumps=(\d+) doors=(\d+) emitter-components=(\d+) errors=(\d+)')
        $last=if($events.Count){$events[$events.Count-1]}else{$null}
        $mix=[regex]::Matches($captured,'punches=(\d+) glass-components=(\d+) concrete-components=(\d+) spark-components=(\d+)')
        $lastMix=if($mix.Count){$mix[$mix.Count-1]}else{$null}
        $budgetSamples=[regex]::Matches($captured,'par/me/budget: active-components=(\d+) limit=(\d+) high-water=(\d+)')
        $budgetPeak=0; $budgetLimit=0
        foreach($sample in $budgetSamples){$budgetPeak=[Math]::Max($budgetPeak,[int]$sample.Groups[3].Value); $budgetLimit=[int]$sample.Groups[2].Value}
        @{bridge_installed=($captured -match 'par/me: opt-in action bridge installed');glass_ready=($captured -match 'par/me: selected glass');
            jump_bursts=if($last){[int]$last.Groups[2].Value}else{0};door_bursts=if($last){[int]$last.Groups[3].Value}else{0};
            spawned_components=if($last){[int]$last.Groups[4].Value}else{0};spawn_errors=if($last){[int]$last.Groups[5].Value}else{0};
            punch_bursts=if($lastMix){[int]$lastMix.Groups[1].Value}else{0};
            glass_components=if($lastMix){[int]$lastMix.Groups[2].Value}else{0};
            concrete_components=if($lastMix){[int]$lastMix.Groups[3].Value}else{0};
            spark_components=if($lastMix){[int]$lastMix.Groups[4].Value}else{0};
            emitter_component_high_water=$budgetPeak;
            emitter_component_limit_observed=$budgetLimit;
            glass_private_ready=($captured -match 'par/me/glass: private glass ready; max-particles=3500 reserve=450');
            carpet_mounts=[regex]::Matches($captured,'par/me/carpet: mounted ').Count;
            carpet_dismounts=[regex]::Matches($captured,'par/me/carpet: dismounted ').Count;
            carpet_flight_samples=[regex]::Matches($captured,'par/me/carpet: flying physics=4').Count;
            flight_fog_emitters=[regex]::Matches($captured,'par/me/fog: continuous emitter started').Count;
            flight_fog_schemas_ready=($captured -match 'par/me/fog: follow/deactivate schemas ready');
            flight_fog_collision_verified=($captured -match 'par/me/fog: PhysX modules=[1-9][0-9]* static-collision=enabled');
            exception_logged=($captured -match 'EXCEPTION|bridge disabled after exception|event validation failed');
            flyby_full_length=$fullFlyby;
            note='Component counts do not establish visible particle counts or visual acceptance.'} | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $run 'report.json')
    }
    } catch {
        Write-Warning "Could not finish diagnostic capture: $_"
    } finally {
        # A locked diagnostic log must never bypass restoration.
        Restore-Preview $run
        if($env:UNHOBBLEX_SCENE_CLEANUP_RECEIPT){[IO.File]::WriteAllText($env:UNHOBBLEX_SCENE_CLEANUP_RECEIPT,'complete')}
    }
}
