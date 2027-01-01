param(
    [Parameter(Mandatory=$true)][string]$GameDirectory,
    [ValidateSet('window1080','window720','fullscreen')][string]$DisplayMode='window1080',
    [ValidateSet('off','collision','all','enhanced')][string]$HookMode='all',
    [ValidateRange(1,32)][int]$Threads=8,
    [ValidateRange(3,30)][int]$PhaseSeconds=10,
    [ValidateRange(0,3600)][int]$CloseAfterSeconds=120,
    [ValidatePattern('^[A-Za-z0-9_]+$')][string]$MapRoute='Dam_P',
    [switch]$Manual,
    [switch]$Diagnostics,
    [ValidatePattern('^$|^((enhanced|exact|off):[0-9]+(\.[0-9]+)?)(,(enhanced|exact|off):[0-9]+(\.[0-9]+)?)*$')][string]$ModeSchedule,
    [switch]$SingleWeapon,
    [switch]$SlagSustained,
    [switch]$WindowOnSecondary,
    [switch]$SettledLiquid,
    [string]$OutputDirectory,
    [string]$RecordTrack,
    [string]$ReplayTrack,
    [ValidateRange(2,30)][int]$ReplaySettle=5,
    [switch]$Capture,
    [switch]$DryRun,
    [switch]$BuiltInBenchmark
)
$UxRoot=if((Split-Path $PSScriptRoot -Leaf) -eq 'scripts'){Split-Path $PSScriptRoot}else{$PSScriptRoot}   # repo root in the source tree; the extracted copy keeps everything flat
$ErrorActionPreference='Stop'
. (Join-Path $UxRoot 'tools\SceneDisplay.ps1')
$display=Get-UnhobbleXSceneDisplay -Mode $DisplayMode
# The scene runs in UnhobbleX's loader (loader\par_bl2_scene.c, docs/BL2_NATIVE_EFFECTS.md "Test scenes"): nothing is downloaded or added
# to the game but the loader, which is swapped in for the run and restored afterwards.
function Get-BL2Sha256([string]$Path){
    # A GUI-launched Windows PowerShell can inherit a PS7 module path without
    # the Get-FileHash script module. Use the framework directly in every host.
    $hash=[Security.Cryptography.SHA256]::Create()
    $stream=[IO.File]::OpenRead($Path)
    try{return [BitConverter]::ToString($hash.ComputeHash($stream)).Replace('-','')}
    finally{$stream.Dispose();$hash.Dispose()}
}
function Get-BL2SlagAdmissionProof([string[]]$Lines){
    if([Environment]::GetEnvironmentVariable('PXPAR_BL2_HYBRID','Process') -eq '1' -or [bool]($Lines -match 'simple births ON:|hybrid ON:')){
        $admitted=[uint64]0; $previous=[uint64]0; $lastWindow=[uint64]0; $evicted=[uint64]0; $retired=[uint64]0
        $native=0; $visible=0; $cheap=0; $cheapPeak=0; $cap=0; $samples=0
        $moving=$env:PXPAR_BL2_HYBRID_MOTION -eq '1' -or [bool]($Lines -match 'moving hybrid ON:'); $npiPeak=0; $npiTransferred=[uint64]0; $npiUpdates=[uint64]0
        foreach($line in $Lines){
            if($line -match 'W1 step \d+ pool free .* resting (\d+) frozen \d+ live (\d+) visible (\d+) .* cap (\d+)'){
                $cheap=[uint64]$Matches[1]; $native=[uint64]$Matches[2]; $visible=[uint64]$Matches[3]; $cap=[uint64]$Matches[4]
                $cheapPeak=[math]::Max($cheapPeak,$cheap)
            }
            if($line -match '\| adapter requested \d+ admitted (\d+).*\| bridge evicted (\d+)'){
                $previous=$admitted; $admitted=[uint64]$Matches[1]; $evicted=[uint64]$Matches[2]; $lastWindow=$admitted-$previous; $samples++
            }
            if($line -match 'native \d+ visible \d+ resting \d+ retired (\d+)'){$retired=[math]::Max($retired,[uint64]$Matches[1])}
            if($line -match 'NPI live (\d+) transferred (\d+) removed \d+ drained \d+ updates (\d+)'){
                $npiPeak=[math]::Max($npiPeak,[uint64]$Matches[1]); $npiTransferred=[math]::Max($npiTransferred,[uint64]$Matches[2]); $npiUpdates=[math]::Max($npiUpdates,[uint64]$Matches[3])
            }
        }
        $direct=[bool]($Lines -match 'simple births ON:')
        $nativeSPH=[bool]($Lines -match 'hybrid ON: fresh particles retain native method 1') -and -not [bool]($Lines -match 'Mode 3 interactions OFF')
        $motionOK=-not $moving -or ($npiPeak -gt 1000 -and $npiTransferred -gt 1000 -and $npiUpdates -gt $npiTransferred)
        return [pscustomobject]@{backend=$(if($direct){'simple'}elseif($moving){'moving-hybrid'}else{'hybrid'});passed=(($direct -or $nativeSPH) -and $motionOK -and $samples -ge 3 -and $admitted -gt 2*$cap -and $cheapPeak -gt 1000 -and $retired -gt 0 -and $evicted -gt 0 -and $lastWindow -gt 0);native_sph=$nativeSPH;native_last=$native;visible_last=$visible;cheap_last=$cheap;cheap_peak=$cheapPeak;npi_peak=$npiPeak;npi_transferred=$npiTransferred;npi_updates=$npiUpdates;accepted=$admitted;evicted=$evicted;retired=$retired;last_window_births=$lastWindow}
    }
    $fluids=@{}
    foreach($line in $Lines){
        if($line -notmatch 'births ([0-9A-Fa-f]+): max (\d+),.*live (\d+) \| requested (\d+), accepted (\d+), zero calls (\d+), recycled (\d+)'){continue}
        $id=$Matches[1]; $maximum=[uint64]$Matches[2]; $live=[uint64]$Matches[3]
        $accepted=[uint64]$Matches[5]; $zero=[uint64]$Matches[6]; $recycled=[uint64]$Matches[7]
        if($maximum -lt 24000){continue} # protected Chulainn goo, not its small spark/debris fluids
        $previous=$fluids[$id]
        $samples=1; $lastWindow=0
        if($previous -and $accepted -ge $previous.accepted){$samples=$previous.samples+1; $lastWindow=$accepted-$previous.accepted}
        $fluids[$id]=[pscustomobject]@{fluid=$id;maximum=$maximum;live=$live;accepted=$accepted;zero_calls=$zero;recycled=$recycled;samples=$samples;last_window_births=$lastWindow}
    }
    $proof=@($fluids.Values | Where-Object {$_.samples -ge 3 -and $_.accepted -gt 2*$_.maximum -and $_.recycled -gt $_.maximum -and $_.last_window_births -gt 0})
    return [pscustomobject]@{passed=($proof.Count -gt 0);fluids=@($fluids.Values)}
}
# The built-in benchmark and the fullscreen scenes run with PhysX High; a windowed test scene keeps the player's own setting.
# UNHOBBLEX_BL2_PHYSX_LEVEL=0, 1 or 2 (Low, Medium, High) sets the level for this run in any scene. It is for baseline runs: how fast
# a scene is without the PhysX effects (docs/SHARED_EFFECTS_BASELINES.md). The settings file is restored afterwards either way.
$physxForced=$env:UNHOBBLEX_BL2_PHYSX_LEVEL -match '^[012]$'
$physxLevel=if($physxForced){$env:UNHOBBLEX_BL2_PHYSX_LEVEL}else{'2'}
$physxName=@('Low','Medium','High')[[int]$physxLevel]
if($BuiltInBenchmark){
    if($MapRoute -ne 'Benchmark'){throw 'The built-in benchmark requires the Benchmark map.'}
    if($Manual -or $RecordTrack -or $ReplayTrack -or $ModeSchedule -or $SingleWeapon -or $SlagSustained -or $SettledLiquid){
        throw 'Test loadouts and demo tracks require a BL2 test scene.'
    }
}elseif(-not $Manual -and $MapRoute -ne 'Dam_P'){throw 'The automatic combat benchmark requires Dam_P.'}
# Demo takes: -RecordTrack saves what the player does between two recording-shortcut presses; -ReplayTrack plays a take back in this
# run's mode, and -Capture records the replay's game window for a side-by-side video.
if(($RecordTrack -or $ReplayTrack) -and (-not $Manual)){throw 'Demo takes need a manual scene.'}
if($RecordTrack -and $ReplayTrack){throw 'Record a take or replay one, not both.'}
if($Capture -and -not $ReplayTrack){throw 'Capture records replays: pass -ReplayTrack.'}
if($Capture -and $WindowOnSecondary){throw 'Capture records the main display; leave the game window there.'}
$take=$null
if($RecordTrack){$RecordTrack=[IO.Path]::GetFullPath($RecordTrack)}
if($ReplayTrack){
    $ReplayTrack=[IO.Path]::GetFullPath($ReplayTrack)
    if(-not (Test-Path -LiteralPath $ReplayTrack -PathType Leaf)){throw "Demo take not found: $ReplayTrack"}
    $take=Get-Content -LiteralPath $ReplayTrack -Raw | ConvertFrom-Json
    if($take.kind -ne 'bl2-demo-take'){throw "Not a BL2 demo take: $ReplayTrack"}
    if($take.map -ne $MapRoute){throw "The take was recorded in $($take.map); replay it there, not in $MapRoute."}
    if(-not $ModeSchedule -and $take.mode_schedule){$ModeSchedule=[string]$take.mode_schedule}
    $CloseAfterSeconds=[Math]::Min(3600,[Math]::Max($CloseAfterSeconds,[int](90+$ReplaySettle+[double]$take.duration)))
}
if($ModeSchedule -and (($Manual -and -not $ReplayTrack) -or $HookMode -ne 'enhanced' -or ($ReplayTrack -and -not $SettledLiquid))){throw 'ModeSchedule needs an automatic scene or replay with HookMode enhanced; replays also need SettledLiquid.'}
if($ModeSchedule){
    if($ModeSchedule -notmatch '^((enhanced|exact|off):[0-9]+(\.[0-9]+)?)(,(enhanced|exact|off):[0-9]+(\.[0-9]+)?)*$'){throw 'Invalid mode schedule.'}
    $parts=$ModeSchedule.Split(',')
    if($parts.Count -gt 16 -or @($parts | Where-Object {[double]$_.Split(':')[1] -le 0}).Count){throw 'Use 1 to 16 positive schedule durations.'}
    $scheduled=($ModeSchedule.Split(',') | ForEach-Object { [double]$_.Split(':')[1] } | Measure-Object -Sum).Sum
    if($ReplayTrack -and [Math]::Abs($scheduled-[double]$take.duration) -gt 0.01){throw 'The replay schedule must cover exactly the take duration.'}
    if($CloseAfterSeconds -gt 0 -and $CloseAfterSeconds -lt 35+5+$scheduled){throw "Allow at least $([int](40+$scheduled)) seconds for startup, warmup and the mode schedule."}
}
$ffmpeg=$null
if($Capture){
    $ffmpeg=if($env:FFMPEG){$env:FFMPEG}else{(Get-Command ffmpeg -ErrorAction SilentlyContinue).Source}
    if(-not $ffmpeg -or -not (Test-Path -LiteralPath $ffmpeg -PathType Leaf)){throw 'Capture needs ffmpeg in PATH (or its path in FFMPEG).'}
}
if($SlagSustained){
    if($Manual -or $HookMode -ne 'enhanced' -or -not $SettledLiquid){throw 'SlagSustained requires an automatic enhanced SettledLiquid run.'}
    $SingleWeapon=$true
    if(-not $ModeSchedule){$ModeSchedule='enhanced:90,exact:10,enhanced:15'}
}
$gameDir=[IO.Path]::GetFullPath($GameDirectory).TrimEnd('\')
$exe=Join-Path $gameDir 'Borderlands2.exe'
$benchmarkSeconds=85
$displayArguments=@($(if($display.Windowed){'-windowed'}else{'-fullscreen'}),("-ResX="+$display.Width),("-ResY="+$display.Height),'-nostartupmovies')
$benchmarkArguments=@('Benchmark','-benchmark',"-seconds=$benchmarkSeconds",'-NoLauncher')+$displayArguments
foreach($file in @($exe,(Join-Path $gameDir 'PhysXLoader.dll'),(Join-Path $gameDir ('..\..\WillowGame\CookedPCConsole\'+$MapRoute+'.upk')))){
    if(-not (Test-Path -LiteralPath $file -PathType Leaf)){throw "Required benchmark file missing: $file"}
}
function Write-BL2RestoredBytes([string]$Path,[byte[]]$Bytes){
    for($attempt=0;$attempt -lt 40;$attempt++){
        try{[IO.File]::WriteAllBytes($Path,$Bytes);return}
        catch [IO.IOException]{if($attempt -eq 39){throw};Start-Sleep -Milliseconds 250}
    }
}
$captureProcess=$null; $captureTried=$false   # not $capture: PowerShell names ignore case, and -Capture is a parameter
function Start-BL2Capture([IntPtr]$Window,[string]$Directory){
    # Desktop Duplication and a GPU encoder keep the capture off the CPU that the PhysX work runs on. Frame timestamps
    # are wall-clock seconds, the clock of report.json's demo.started_wall, so the runs line up in the edit.
    [void][BL2StressWindow]::SetProcessDPIAware()
    Add-Type -AssemblyName System.Windows.Forms
    $rect=if($Window -ne [IntPtr]::Zero){[BL2StressWindow]::Client($Window)}else{$null}
    $screen=[Windows.Forms.Screen]::PrimaryScreen.Bounds
    if(-not $rect -or $rect[0] -lt $screen.X -or $rect[1] -lt $screen.Y -or $rect[0]+$rect[2] -gt $screen.Right -or $rect[1]+$rect[3] -gt $screen.Bottom){
        Write-Output 'Capture skipped: the game window is not entirely on the main display.'; return
    }
    [void][BL2StressWindow]::SetWindowPos($Window,[IntPtr](-1),0,0,0,0,0x13)   # topmost, so nothing covers the picture
    $width=$rect[2]-$rect[2]%2; $height=$rect[3]-$rect[3]%2
    $source="ddagrab=output_idx=0:framerate=60:offset_x=$($rect[0]-$screen.X):offset_y=$($rect[1]-$screen.Y):video_size=${width}x${height}:draw_mouse=0"
    $file=Join-Path $Directory 'capture.mkv'
    foreach($encoder in @(@('h264_nvenc','-c:v h264_nvenc -preset p5 -tune hq -rc vbr -cq 17 -b:v 0'),
                          @('h264_amf','-c:v h264_amf -quality quality -rc cqp -qp_i 17 -qp_p 19'),
                          @('libx264','-vf hwdownload,format=bgra -c:v libx264 -preset ultrafast -crf 18'))){
        $info=[Diagnostics.ProcessStartInfo]::new($ffmpeg,"-hide_banner -loglevel error -nostats -use_wallclock_as_timestamps 1 -f lavfi -i `"$source`" -copyts $($encoder[1]) -g 120 -y `"$file`"")
        $info.UseShellExecute=$false; $info.RedirectStandardInput=$true; $info.CreateNoWindow=$true
        $started=[Diagnostics.Process]::Start($info)
        if($started.WaitForExit(1500)){$started.Dispose();continue}    # this encoder is not available here
        $script:captureProcess=$started
        @{file='capture.mkv';encoder=$encoder[0];x=$rect[0];y=$rect[1];width=$width;height=$height;fps=60;timestamps='UTC wall-clock seconds, the clock of report.json demo.started_wall'} | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $Directory 'capture.json') -Encoding UTF8
        Write-Output ("Capturing the game window ({0}x{1}, {2}) to {3}" -f $width,$height,$encoder[0],$file)
        if($encoder[0] -eq 'libx264'){Write-Output 'No GPU video encoder answered: x264 runs on the CPU and lowers the frame rate of every mode.'}
        return
    }
    Write-Output 'Capture could not start; the replay runs without video.'
}
function Stop-BL2Capture{
    if(-not $script:captureProcess){return}
    try{if(-not $script:captureProcess.HasExited){$script:captureProcess.StandardInput.Write('q');$script:captureProcess.StandardInput.Flush()}}catch{}
    if(-not $script:captureProcess.WaitForExit(20000)){$script:captureProcess.Kill()}
    $script:captureProcess.Dispose(); $script:captureProcess=$null
}
if($SettledLiquid -and $HookMode -ne 'enhanced' -and -not $Manual){throw 'Automatic SettledLiquid preview requires HookMode enhanced.'}
$previewLoader=Join-Path $UxRoot 'loader\PhysXLoader.dll'
if(-not (Test-Path -LiteralPath $previewLoader)){throw 'Build loader\build.bat before running a BL2 scene (the scene runs in the loader).'}
if(-not $BuiltInBenchmark -and -not ([Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($previewLoader)).Contains('bl2/scene: '))){throw 'This loader predates the native BL2 scenes; rebuild loader\build.bat (or update UnhobbleX).'}
if((Test-Path -LiteralPath (Join-Path $gameDir '..\..\sdk_mods\unhobblex_effects'))){throw 'An old UnhobbleX Enhanced mod is installed in BL2. Press Update for Borderlands 2 in the Games page first.'}
if(-not $BuiltInBenchmark -and -not $Manual -and $CloseAfterSeconds -gt 0 -and $CloseAfterSeconds -lt 35+5+6*$PhaseSeconds){throw 'Allow at least 35 seconds for startup, then warmup and all six weapon phases.'}
if(-not $Manual){
foreach($switchFile in @('par_nofps.txt','par_trace.txt','par_prof.txt')){
    if(Test-Path -LiteralPath (Join-Path $gameDir $switchFile)){throw "Remove $switchFile before a clean benchmark run."}
}
if($HookMode -in @('all','enhanced') -and (Test-Path -LiteralPath (Join-Path $gameDir 'par_nosph.txt'))){throw 'Remove par_nosph.txt to test collision + SPH.'}
}
if($DryRun){
    if($BuiltInBenchmark){
        [pscustomobject]@{Map=$MapRoute;Scene='Built-in PhysX benchmark';Executable=$exe;Arguments=$benchmarkArguments -join ' ';Mode=$HookMode;Threads=$Threads;PhysXLevel=[int]$physxLevel;MaximumSeconds=$CloseAfterSeconds;SavePolicy='back up, verify and restore'}
        return
    }
    [pscustomobject]@{Map=$MapRoute;Manual=[bool]$Manual;Scene='BL2 equipped effects test';Mode=$HookMode;Mode3Available=[bool]$SettledLiquid;Mode3Profile=$(if(-not $SettledLiquid){'legacy-sprites'}elseif($env:PXPAR_BL2_HYBRID -eq '0'){'settled-sph-sparks-32767'}elseif($env:PXPAR_BL2_SIMPLE_BIRTHS -eq '0' -or $env:PXPAR_BL2_HYBRID_MOTION -eq '0'){'settle-only-hybrid'}else{'simple-npi-sparks-32767'});Threads=$Threads;WarmupSeconds=$(if($Manual){0}else{5});MeasuredSeconds=$(if($Manual){0}else{6*$PhaseSeconds});MaximumSeconds=$CloseAfterSeconds;Weapons='slag, corrosive, fire, shock, Flakker, Nukem';Grenades='Quasar (equipped first), Pandemic, Fire Bee, Storm Front, Bonus Package';SavePolicy='back up, block writes, verify and restore';Runtime='UnhobbleX loader; nothing downloaded';Demo=$(if($ReplayTrack){'replay '+$ReplayTrack+$(if($Capture){' with capture'}else{''})}elseif($RecordTrack){'record (configured shortcut) to '+$RecordTrack}else{$null})}
    exit 0
}
if(Test-UnhobbleXSceneGameRunning Borderlands2){throw 'Close the running BL2 game before the disposable benchmark.'}
$id=[Guid]::NewGuid().ToString('N')
if(-not $OutputDirectory){
    $resultRoot=if(Test-Path -LiteralPath (Join-Path $UxRoot 'minisim')){Join-Path $UxRoot 'minisim\results'}else{Join-Path $(if($env:UNHOBBLEX_DATA){$env:UNHOBBLEX_DATA}else{Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'UnhobbleX'}) 'benchmarks'}
    $label=if($BuiltInBenchmark){'bl2-benchmark'}else{'bl2-stress'}
    $OutputDirectory=Join-Path $resultRoot ((Get-Date -Format 'yyyyMMdd-HHmmss')+'-'+$label+'-'+$HookMode+'-'+$id.Substring(0,8))
}
$out=[IO.Path]::GetFullPath($OutputDirectory)
if(Test-Path -LiteralPath $out){throw 'Choose a new output directory; existing benchmark results are preserved.'}
[void][IO.Directory]::CreateDirectory($out)

$backupDir=Join-Path $out 'backups'
[void][IO.Directory]::CreateDirectory($backupDir)
$roots=@(
    (Join-Path ([Environment]::GetFolderPath('MyDocuments')) 'My Games\Borderlands 2\WillowGame\SaveData'),
    (Join-Path ([Environment]::GetFolderPath('MyDocuments')) 'My Games\Borderlands 2\WillowGame\Config')
)
$backups=@()
for($rootIndex=0;$rootIndex -lt $roots.Count;$rootIndex++){
    $root=[IO.Path]::GetFullPath($roots[$rootIndex]).TrimEnd('\')
    if(Test-Path -LiteralPath $root){
        foreach($file in Get-ChildItem -LiteralPath $root -Recurse -File){
            $relative=$file.FullName.Substring($root.Length+1)
            $copy=Join-Path $backupDir ($rootIndex.ToString()+'\'+$relative)
            [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($copy))
            Copy-Item -LiteralPath $file.FullName -Destination $copy
            $backups+= [pscustomobject]@{Path=$file.FullName;Backup=$copy;Hash=(Get-BL2Sha256 $file.FullName);Root=$root}
        }
    }
}
$backups | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $out 'backup-manifest.json') -Encoding UTF8
$originalLoader=$null
$cmd=$null
$sceneFile=$null
if(!$BuiltInBenchmark){
    $cmd=Join-Path ([IO.Path]::GetFullPath((Join-Path $gameDir '..'))) ('unhobblex-stress-'+$id+'.txt')
    $config=@{mode_schedule=$ModeSchedule;single_weapon=[bool]$SingleWeapon;slag_sustained=[bool]$SlagSustained;output=$out;mode=$HookMode;threads=$Threads;phase_seconds=$PhaseSeconds;map=$MapRoute;manual=[bool]$Manual;settled_liquid=[bool]$SettledLiquid;record_track=$RecordTrack;replay_settle=$ReplaySettle}
    # The scene's run file (key=value lines) and, for a replay, the take as flat lines: s t x y z pitch yaw trigger mouse / e t grenade / e t weapon slot
    $sceneFile=Join-Path $out 'scene.cfg'
    $invariant=[Globalization.CultureInfo]::InvariantCulture
    $lines=foreach($key in 'output','mode','threads','phase_seconds','map','manual','settled_liquid','single_weapon','slag_sustained','mode_schedule','record_track','replay_settle'){
        $value=$config[$key]; if($value -is [bool]){$value=[int]$value}; if($null -eq $value){$value=''}
        $key+'='+([string]$value).Replace("`r",'').Replace("`n",'')
    }
    if($take){
        $takeFile=Join-Path $out 'take.txt'
        $flat=[Collections.Generic.List[string]]::new()
        $flat.Add('map='+$take.map); $flat.Add('duration='+([double]$take.duration).ToString($invariant)); $flat.Add('start_slot='+[int]$take.start_slot)
        foreach($sample in $take.samples){$flat.Add('s '+(@($sample | ForEach-Object {([double]$_).ToString($invariant)}) -join ' '))}
        foreach($event in $take.events){$flat.Add('e '+(@($event | ForEach-Object {if($_ -is [string]){$_}else{([double]$_).ToString($invariant)}}) -join ' '))}
        [IO.File]::WriteAllLines($takeFile,$flat,[Text.UTF8Encoding]::new($false))
        $lines+='replay_take='+$takeFile
    }
    [IO.File]::WriteAllLines($sceneFile,[string[]]$lines,[Text.UTF8Encoding]::new($false))
}
$process=$null
$passed=$false
$runnerFailure=$null
$restoration=@()
try{
    # Fullscreen: the highest graphics settings (SceneDisplay.ps1) in WillowEngine.ini; the Config folder backed up above is restored when the game closes.
    $willowEngine=Join-Path $roots[1] 'WillowEngine.ini'
    if($BuiltInBenchmark -and -not [IO.File]::Exists($willowEngine)){
        throw 'Start Borderlands 2 once to create WillowEngine.ini before running the built-in benchmark.'
    }
    if($BuiltInBenchmark -or (($physxForced -or -not $display.Windowed) -and (Test-Path -LiteralPath $willowEngine))){
        $settings=if($display.Windowed){[ordered]@{'SystemSettings'=[ordered]@{PhysXLevel=$physxLevel}}}else{Get-UnhobbleXMaxGraphics 'BL2'}
        $settings['SystemSettings']['PhysXLevel']=$physxLevel
        Set-UnhobbleXIniFile $willowEngine $settings
        if(!$display.Windowed){Write-Output "Fullscreen: highest graphics settings for this run (Ultra detail, FXAA, 16x anisotropic filtering, PhysX $physxName); yours are restored afterwards."}
    }
    $loaderPath=Join-Path $gameDir 'PhysXLoader.dll'
    if((Get-BL2Sha256 $loaderPath) -ne (Get-BL2Sha256 $previewLoader)){
        $originalLoader=[IO.File]::ReadAllBytes($loaderPath)
        [IO.File]::WriteAllBytes((Join-Path $backupDir 'PhysXLoader.dll'),$originalLoader)
        Copy-Item -LiteralPath $previewLoader -Destination $loaderPath -Force
    }
    if($cmd){
        $commands="openl "+$MapRoute+"`r`n"
        if($Diagnostics){$commands="stat levels`r`n"+$commands}
        [IO.File]::WriteAllText($cmd,$commands,[Text.Encoding]::ASCII)
    }
    $environment=@{}
    $changes=@{UNHOBBLEX_BL2_SCENE=$sceneFile;PXPAR_BL2_NATIVE='1';PXPAR=$Threads.ToString();PXPAR_NOSPH=$(if($HookMode -eq 'collision'){'1'}else{'0'});PXPAR_STATS='0';PXPAR_TRACE='0';PXPAR_PROF='0';PXPAR_NOHOOK='0'}
    if($Manual){$changes=@{UNHOBBLEX_BL2_SCENE=$sceneFile;PXPAR_BL2_NATIVE='1'}}
    if($BuiltInBenchmark){
        # Keep the control block and frame recording in the Original PhysX pass.
        $changes['PXPAR_BL2_NATIVE']=if($HookMode -eq 'enhanced'){'1'}else{'0'}
        if($HookMode -eq 'off'){$changes['PXPAR']='0'}
        $changes['SteamAppId']='49520'
        $changes['SteamGameId']='49520'
    }
    if($SettledLiquid){
        $changes['PXPAR_BL2_SETTLED']=$(if($env:PXPAR_BL2_SETTLED -eq '0'){'0'}else{'1'})   # 0: goo stays on the game's own SPH (comparison runs)
        $profile=@{PXPAR_BL2_RESERVE='1';PXPAR_BL2_HYBRID='1';PXPAR_BL2_HYBRID_MOTION='1';PXPAR_BL2_SIMPLE_BIRTHS='1';PXPAR_BL2_GOO_INTERACTIONS='1';PXPAR_BL2_ADAPTIVE_60='1';PXPAR_BL2_INTERACTIONS='1';PXPAR_BL2_ACTIVE_MIN='16383';PXPAR_BL2_ACTIVE_MAX='20479';PXPAR_BL2_NATIVE_MAX='4096';PXPAR_BL2_POOL_MAX='32767';PXPAR_BL2_SPARK_MULTIPLIER='4';PXPAR_BL2_SPARK_SURFACES='1'}
        foreach($key in $profile.Keys){
            $existing=[Environment]::GetEnvironmentVariable($key,'Process')
            $changes[$key]=$(if($null -ne $existing){$existing}else{$profile[$key]})
        }
        if($changes['PXPAR_BL2_HYBRID'] -eq '1' -and $changes['PXPAR_BL2_HYBRID_MOTION'] -eq '1' -and $changes['PXPAR_BL2_SIMPLE_BIRTHS'] -ne '0'){
            Write-Output 'Mode 3 simple particles available: goo births bypass SPH and use native gravity, collisions and grenade forces. Select Enhanced in the panel to activate.'
            if($changes['PXPAR_BL2_GOO_INTERACTIONS'] -ne '0'){Write-Output 'Goo neighbor overlay available: bounded cohesion, separation and velocity smoothing at 15 Hz scheduling.'}
        }elseif($changes['PXPAR_BL2_HYBRID'] -eq '1'){
            Write-Output 'Mode 3 hybrid available: native SPH for fresh liquid, permanent cheap visuals after settling. Select Enhanced in the panel to activate.'
        }else{
            Write-Output 'Mode 3 profile available: active SPH, sleeping excess, 32767 default liquid slots, 4x default impact sparks and extra surface sparks. Select Enhanced in the panel to activate.'
        }
    }
    foreach($key in $changes.Keys){$environment[$key]=[Environment]::GetEnvironmentVariable($key,'Process');[Environment]::SetEnvironmentVariable($key,$changes[$key],'Process')}
    try{
        if($BuiltInBenchmark){Write-Output "Starting the built-in Bloodshot Stronghold flythrough ($HookMode, PhysX $physxName)."}
        elseif($ReplayTrack){Write-Output ('Replaying the {0:N1} s demo take in {1} ({2}); keep your hands off the mouse and keyboard until the game closes.' -f [double]$take.duration,$MapRoute,$HookMode)}
        elseif($RecordTrack){Write-Output "Recording demo takes in $MapRoute ($(if($CloseAfterSeconds){"up to $CloseAfterSeconds seconds"}else{'auto-close off'})): move into position, press your configured recording shortcut to start a take and the same shortcut again to stop it. The last take is saved to $RecordTrack."}
        elseif($Manual){Write-Output "Starting equipped manual effects test in $MapRoute; $(if($CloseAfterSeconds){"$CloseAfterSeconds seconds"}else{'auto-close off; close the game when finished'}). Swap guns/grenades in inventory; ammo is replenished."}
        elseif($SlagSustained){Write-Output "Starting sustained Chulainn ground-fire ($Threads threads; schedule $ModeSchedule)."}
        else{Write-Output "Starting Bloodshot mixed-effects stress ($HookMode, $Threads threads). Six $PhaseSeconds-second firing/grenade phases after warmup."}
        $arguments=if($BuiltInBenchmark){$benchmarkArguments}else{$displayArguments+('-EXEC="'+[IO.Path]::GetFileName($cmd)+'"')}
        if($Diagnostics){$arguments+='-FORCELOGFLUSH'}
        # An ordinary start: the game inherits this scene's environment (the PXPAR_* settings above). Not through WMI, which Windows
        # Defender's behaviour detection counts against an unknown program.
        $launch=New-Object Diagnostics.ProcessStartInfo $exe
        $launch.Arguments=$arguments -join ' '; $launch.WorkingDirectory=$gameDir; $launch.UseShellExecute=$false
        $launchStarted=[DateTime]::UtcNow
        $process=[Diagnostics.Process]::Start($launch)
        if(!$process){throw 'The game did not start.'}
    }finally{foreach($key in $environment.Keys){[Environment]::SetEnvironmentVariable($key,$environment[$key],'Process')}}
    if($BuiltInBenchmark){
        $limit=if($CloseAfterSeconds){$CloseAfterSeconds}else{$benchmarkSeconds+90}
        if(!$process.WaitForExit($limit*1000)){throw "The built-in benchmark did not exit within $limit seconds."}
        $exitCode=$process.ExitCode
        if($null -ne $exitCode -and $exitCode -ne 0){throw "The built-in benchmark exited with code $exitCode."}
        $launchLog=Join-Path (Split-Path $roots[1]) 'Logs\Launch.log'
        $engineLog=Get-Item -LiteralPath $launchLog -ErrorAction SilentlyContinue
        if(!$engineLog -or $engineLog.LastWriteTimeUtc -lt $launchStarted){throw 'Borderlands 2 did not write a new launch log for the benchmark.'}
        $logText=[IO.File]::ReadAllText($launchLog)
        Copy-Item -LiteralPath $launchLog -Destination (Join-Path $out 'Launch.log')
        if($logText -notmatch 'Bringing World Benchmark\.TheWorld up for play'){throw 'The game did not load the built-in Benchmark map. See Launch.log.'}
        if($logText -notmatch 'Log: Log file closed,'){throw 'The benchmark did not shut down cleanly. See Launch.log.'}
        $passed=$true
        Write-Output 'The built-in Benchmark map loaded and the game shut down cleanly.'
        return
    }
    Add-Type -TypeDefinition @'
using System;using System.Runtime.InteropServices;
public static class BL2StressWindow {
 [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h,IntPtr after,int x,int y,int w,int height,uint flags);
 [StructLayout(LayoutKind.Sequential)] struct RECT { public int Left, Top, Right, Bottom; }
 [StructLayout(LayoutKind.Sequential)] struct POINT { public int X, Y; }
 [DllImport("user32.dll")] static extern bool GetClientRect(IntPtr h,out RECT r);
 [DllImport("user32.dll")] static extern bool ClientToScreen(IntPtr h,ref POINT p);
 [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
 // The window's picture on the screen: x, y, width, height in physical pixels.
 public static int[] Client(IntPtr h){ RECT r; POINT p=new POINT(); if(!GetClientRect(h,out r)||!ClientToScreen(h,ref p)) return null; return new[]{p.X,p.Y,r.Right-r.Left,r.Bottom-r.Top}; }
}
'@
    $windowX=0; $windowY=0                                         # -WindowOnSecondary: the first monitor that is not the primary one
    if($WindowOnSecondary){
        Add-Type -AssemblyName System.Windows.Forms
        $screen=[Windows.Forms.Screen]::AllScreens | Where-Object { -not $_.Primary } | Select-Object -First 1
        if($screen){$windowX=$screen.Bounds.X; $windowY=$screen.Bounds.Y}else{Write-Output 'No second monitor found; the window stays on the primary one.'}
    }
    $clock=[Diagnostics.Stopwatch]::StartNew()
    $lastDemoStatus=''
    $lastStatus=''
    $lastLiquidStatus=''
    $lastSparkStatus=''
    $report=$null
    while($CloseAfterSeconds -eq 0 -or $clock.Elapsed.TotalSeconds -lt $CloseAfterSeconds){
        $process.Refresh()
        if($process.HasExited){if($passed -and $process.ExitCode -eq 0){break};throw 'BL2 exited before the scene became ready/completed.'}
        if($display.Windowed -and $clock.Elapsed.TotalSeconds -lt 30 -and $process.MainWindowHandle -ne [IntPtr]::Zero){[void][BL2StressWindow]::SetWindowPos($process.MainWindowHandle,[IntPtr]::Zero,$windowX,$windowY,0,0,0x4015)}
        $reportPath=Join-Path $out 'report.json'
        if(Test-Path -LiteralPath $reportPath){
            if($Manual -and $report -and $report.status -eq 'ready' -and
               ([DateTime]::Now-(Get-Item -LiteralPath $reportPath).LastWriteTime).TotalSeconds -gt 20 -and -not $process.Responding){
                throw 'BL2 stopped responding and its test report has not updated for over 20 seconds. Ending the protected test and restoring the original setup.'
            }
            $report=Get-Content -LiteralPath $reportPath -Raw | ConvertFrom-Json
            $status=$report.status+' '+$report.phase
            if($status -ne $lastStatus){Write-Output $status.Trim();$lastStatus=$status}
            if($SettledLiquid -and $Manual -and $report.enhanced_liquids.settled_liquid){
                $liquid=$report.enhanced_liquids.settled_liquid
                $text=('Liquid particles: {0}; native {1}, published {2}, cheap {3}' -f $liquid.state,$liquid.native_particles,$liquid.visible_particles,$liquid.resting_particles)
                if($text -ne $lastLiquidStatus){Write-Output $text;$lastLiquidStatus=$text}
            }
            if($Manual -and $report.enhanced_effects.sparks){
                $sparks=$report.enhanced_effects.sparks
                $emberText=("Fire embers: {0} matched spawn modules, {1}x particles per original hit" -f $sparks.ember_modules,$sparks.ember_multiplier)
                if($emberText -ne $lastEmberStatus){Write-Output $emberText;$lastEmberStatus=$emberText}
                $text=('Impact sparks: {0} matched emitters; minimum {1}x; overlay {2}, surface hits {3}, spawned {4}, elemental fallback {5}, errors {6}.' -f $sparks.matched_emitters,$sparks.requested_multiplier,$sparks.overlay.state,$sparks.overlay.ground_hits,$sparks.overlay.spawned,$sparks.overlay.elemental_fallback_spawned,$sparks.overlay.errors)
                if($text -ne $lastSparkStatus){Write-Output $text;$lastSparkStatus=$text}
            }
            if($report.demo){
                $demo=$report.demo
                $text=switch($demo.state){
                    'armed'{if($demo.last.error){'Demo take not saved: '+$demo.last.error}elseif($demo.last){'Demo take {0} saved: {1:N1} s, {2:N1} s of firing, {3} grenades, {4} weapon switches. {5}' -f $demo.last.take,[double]$demo.last.seconds,[double]$demo.last.firing_seconds,$demo.last.grenades,$demo.last.weapon_switches,$(if($demo.last.trigger_hooked){''}else{'The game''s fire calls were not seen, so the replay follows the left mouse button.'})}else{'Demo recorder ready: press your configured recording shortcut in the game to start a take.'}}
                    'recording'{'Recording a demo take; press your configured recording shortcut to stop it.'}
                    'settling'{'Replay: holding the first pose for {0} s while the map settles.' -f $demo.settle_seconds}
                    'playing'{'Replay: playing the take.'}
                    default{if($demo.error){'Demo take: '+$demo.error}else{''}}
                }
                if($text -and $text -ne $lastDemoStatus){Write-Output $text;$lastDemoStatus=$text}
                if($Capture -and -not $captureProcess -and -not $captureTried -and $demo.state -eq 'settling'){$captureTried=$true;Start-BL2Capture $process.MainWindowHandle $out}
            }
            if($report.status -eq 'failed'){throw ('Stress scene failed: '+($report.failures -join '; '))}
            if($Manual -and -not $ReplayTrack -and $report.status -eq 'ready'){$passed=$true}
            if($report.status -eq 'passed' -and -not $passed){
                if($SlagSustained){
                    $proof=Get-BL2SlagAdmissionProof (Get-Content -LiteralPath (Join-Path $gameDir 'physx_loader.log'))
                    $proof | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $out 'slag-admissions.json') -Encoding UTF8
                    if(-not $proof.passed){throw 'Sustained slag emission was not verified: admissions must continue beyond saturation with old particles recycling.'}
                }
                $passed=$true;if($CloseAfterSeconds -gt 0){break}
            }
        }
        Start-Sleep -Milliseconds 500
    }
    Stop-BL2Capture
    if(-not $passed){throw "Benchmark timed out; no completed stress result. See $out"}
    if($ReplayTrack){
        if($null -ne $report.demo.started_frame_t_ms -and $null -ne $report.demo.ended_frame_t_ms){
            Write-Output ('[bl2-replay-window] {0} {1} {2}' -f $report.demo.started_frame_t_ms,$report.demo.ended_frame_t_ms,$report.demo.frames)
        }
        Write-Output ('Replay passed in {0}: {1:N1} FPS, 1% low {2:N1}, {3} frames.{4}' -f $HookMode,$report.summary.avg_fps,$report.summary.low1_fps,$report.summary.frames,$(if(Test-Path -LiteralPath (Join-Path $out 'capture.mkv')){' Video: '+(Join-Path $out 'capture.mkv')}else{''}))
    }
    if($ReplayTrack){}
    elseif($Manual){Write-Output 'Manual scene ready: seven weapons, five grenade types, four unlocked weapon slots and replenished ammo.'}
    else{Write-Output ('Passed: {0} shots, {1} grenades, peak {2} particles; {3:N1} FPS, 1% low {4:N1}.' -f $report.shots,$report.grenades,$report.peak_particles,$report.summary.avg_fps,$report.summary.low1_fps)}
}catch{
    $passed=$false
    $runnerFailure=$_.Exception.Message
    throw
}finally{
    Stop-BL2Capture
    if($process){$process.Refresh();if(-not $process.HasExited){Stop-Process -Id $process.Id -Force};$process.WaitForExit();$process.Dispose()}
    $loaderRestorationError=$null
    if($null -ne $originalLoader){
        try{
            Write-BL2RestoredBytes (Join-Path $gameDir 'PhysXLoader.dll') $originalLoader
            if((Get-BL2Sha256 (Join-Path $gameDir 'PhysXLoader.dll')) -ne (Get-BL2Sha256 (Join-Path $backupDir 'PhysXLoader.dll'))){throw 'Original loader restoration failed.'}
        }catch{$loaderRestorationError=$_.Exception.Message}
    }
    $log=Join-Path $gameDir 'physx_loader.log'; if(Test-Path -LiteralPath $log){Copy-Item -LiteralPath $log -Destination $out -Force}
    if($cmd -and (Test-Path -LiteralPath $cmd)){Remove-Item -LiteralPath $cmd -Force}
    foreach($entry in $backups){
        if(-not (Test-Path -LiteralPath $entry.Path) -or (Get-BL2Sha256 $entry.Path) -ne $entry.Hash){Copy-Item -LiteralPath $entry.Backup -Destination $entry.Path -Force;$restoration+= $entry.Path}
        if((Get-BL2Sha256 $entry.Path) -ne $entry.Hash){throw "Original file could not be restored: $($entry.Path)"}
    }
    for($rootIndex=0;$rootIndex -lt $roots.Count;$rootIndex++){
        $root=[IO.Path]::GetFullPath($roots[$rootIndex]).TrimEnd('\')
        if(-not (Test-Path -LiteralPath $root)){continue}
        foreach($file in Get-ChildItem -LiteralPath $root -Recurse -File){
            if(-not $file.FullName.StartsWith($root+'\',[StringComparison]::OrdinalIgnoreCase)){throw 'Save/config cleanup escaped its original root.'}
            if(@($backups | Where-Object Path -eq $file.FullName).Count -eq 0){
                $copy=Join-Path $backupDir ('generated\'+$rootIndex+'\'+$file.FullName.Substring($root.Length+1))
                [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($copy));Copy-Item -LiteralPath $file.FullName -Destination $copy
                Remove-Item -LiteralPath $file.FullName -Force
                $restoration+= $file.FullName
            }
        }
    }
    @{verified=($null -eq $loaderRestorationError);loader_error=$loaderRestorationError;original_files=$backups.Count;restored_or_archived=$restoration} | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $out 'restoration.json') -Encoding UTF8
    @{passed=$passed;failure=$runnerFailure;restoration_verified=($null -eq $loaderRestorationError)} | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $out 'runner-result.json') -Encoding UTF8
    if($loaderRestorationError){throw "Save/config cleanup completed, but loader restoration failed: $loaderRestorationError"}
    Write-Output "Original saves/config verified; temporary benchmark runtime removed. Results: $out"
    if($env:UNHOBBLEX_SCENE_CLEANUP_RECEIPT){[IO.File]::WriteAllText($env:UNHOBBLEX_SCENE_CLEANUP_RECEIPT,'complete')}
}
