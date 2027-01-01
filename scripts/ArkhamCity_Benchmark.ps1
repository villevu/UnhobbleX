# ArkhamCity_Benchmark.ps1 - Batman: Arkham City GOTY's built-in benchmark as a test scene (docs/ARKHAM_CITY_AUDIT.md).
# The game's own "In game benchmark" is the URL below (BatmanAC.exe's menu runs it as "start <url>"); passed on the command line it starts the benchmark
# directly, without the launcher (BmLauncher.exe) or the menus.  The pass (about two minutes) ends on a still "Benchmark complete - press ESC" screen
# showing Minimum / Maximum / Average FPS.  The script notices the still picture, reads the three numbers with Windows' OCR (the screen and the
# score box are kept in the run folder), prints them as [arkham-city-result] min=.. avg=.. max=.. and closes the game.  If OCR fails it posts ESC
# and looks for a "min= avg= max=" line in benchmark.log (UE3's own result file; not seen written in tests, see the audit).
# Another Steam game still running makes BatmanAC.exe quit at once: the script waits for the other test games to close first.
#
# Everything it changes is backed up first and restored (and verified by hash) after the game closes:
#   Binaries\Win32\physx_par.txt         threads for the hook ('0' = start in Off; switch modes from the panel or with F5 / F6)
#   Binaries\Win32\physx_loader.log      the run's log (kept in the run folder)
#   Binaries\Win32\unhobblex_working.txt written by the loader once a step ran in parallel
#   Binaries\Win32\PhysXLoader.dll       staged workspace loader for the run; previous file restored afterward
#   Binaries\Win32\par_nocityclothpool.txt, par_nocityclothhalf.txt cloth overrides, temporarily set or cleared and restored
#   Binaries\Win32\par_sphsplit.txt      experimental SPH task splitting marker, temporarily set or cleared and restored
#   Binaries\Win32\par_nocitysphapprox.txt temporarily set or cleared for Mode 3 A/B tests
#   Binaries\Win32\par_citynosphranges.txt, par_citysphtrace.txt temporarily set or cleared for SPH diagnostics
#   Binaries\Win32\par_citysphcapture.txt, city_sph_force_capture.bin for protected force snapshots
#   Documents\WB Games\Batman Arkham City GOTY\BmGame\Config\UserEngine.ini, BmEngine.ini
#                                        PhysXLevel=2 (High: the effects UnhobbleX speeds up), window or fullscreen size, no startup movies
#   the game's saves (Documents\...\SaveData, Steam userdata\<id>\200260\remote) are not touched by the benchmark; they are backed up and checked anyway.
# The game is started the ordinary way (CreateProcess), not through WMI, which Windows Defender's behaviour detection counts against an unknown
# program. A run started from a development tool whose environment holds a stale Steam session can make the game refuse to start ("Steam must
# be running"); start the panel itself normally in that case.
param(
    [Parameter(Mandatory = $true)][string]$GameDirectory,             # ...\Batman Arkham City GOTY\Binaries\Win32
    [ValidateSet('window1080','window720','fullscreen')][string]$DisplayMode='window1080',
    [switch]$BackgroundLaunch,
    [ValidateRange(0, 3600)][int]$Seconds = 300,                       # upper limit; the run ends when the benchmark has written its result
    [ValidateSet('off', 'exact')][string]$StartMode = 'exact',
    [ValidateRange(1, 32)][int]$Threads = 12,
    [switch]$SceneDiagnostic,                                          # opt-in, read-only scene descriptor logging
    [switch]$ClothPoolExperiment,                                      # explicitly use the default cloth worker pool
    [switch]$CollisionStats,                                           # diagnostic logging can affect timings
    [switch]$SphSplitExperiment,                                      # temporary marker for the existing SPH split path
    [switch]$DisableSphApprox,                                         # compare Mode 3 without dense-SPH approximation
    [switch]$SphChunkRanges,                                           # explicitly use the default dense SPH range plan
    [switch]$SphFlushTrace,
    [switch]$SphForceCapture,
    [string]$Marker = '',                                             # City experiment markers, including par_nocityclothpool.txt, par_nocityclothhalf.txt and par_citynosphranges.txt
    [string]$SegmentStopFile,
    [ValidateRange(0, 240)][int]$StopAfterPresentSeconds = 0,
    [int[]]$CaptureAtSeconds=@(),                                     # retained background screenshots for visual comparison
    [string]$Route = 'batentry?Area=benchmark_01,Steel,Steel_A1,Museum,Court,OW?DisableFrameSmoothing?Benchmark?NoFadeIn?Causeevent=PlayCam?Flags=Challenge',
    [switch]$DryRun,
    [string]$RestoreOnly
)
$ErrorActionPreference = 'Stop'
$UxRoot=if((Split-Path $PSScriptRoot -Leaf) -eq 'scripts'){Split-Path $PSScriptRoot}else{$PSScriptRoot}   # repo root in the source tree; the extracted copy keeps everything flat
. (Join-Path $UxRoot 'tools\SceneDisplay.ps1')
$display=Get-UnhobbleXSceneDisplay -Mode $DisplayMode -BackgroundLaunch:$BackgroundLaunch
if (-not $PSBoundParameters.ContainsKey('Threads')) { $Threads = [Math]::Max(2, [Math]::Min(12, [Environment]::ProcessorCount)) }
$runsRoot = Join-Path $(if($env:UNHOBBLEX_DATA){$env:UNHOBBLEX_DATA}else{Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'UnhobbleX'}) 'arkham-city-scenes'
trap {                                                                     # the panel shows only the last lines; keep the full error
    try { New-Item -ItemType Directory -Force -Path $runsRoot | Out-Null
          ("$(Get-Date -Format s) $($_.Exception.Message)`r`n$($_.InvocationInfo.PositionMessage)`r`n$($_.ScriptStackTrace)") | Set-Content -LiteralPath (Join-Path $runsRoot 'last-error.txt') } catch { }
    break
}
$dir = [IO.Path]::GetFullPath($GameDirectory)
$exe = Join-Path $dir 'BatmanAC.exe'
$docs = Join-Path ([Environment]::GetFolderPath('MyDocuments')) 'WB Games\Batman Arkham City GOTY'
$config = Join-Path $docs 'BmGame\Config'
$ourLoader = Join-Path $UxRoot 'loader\PhysXLoader.dll'
if (-not (Test-Path -LiteralPath $ourLoader)) { $ourLoader = Join-Path $UxRoot 'PhysXLoader.dll' }   # the panel's extracted copy keeps everything flat

function Hash($path) {                                                     # .NET directly: Get-FileHash is missing when PSModulePath comes from PowerShell 7
    $sha = [Security.Cryptography.SHA256]::Create(); $fs = [IO.File]::Open($path, 'Open', 'Read', 'ReadWrite')
    try { [BitConverter]::ToString($sha.ComputeHash($fs)).Replace('-', '') } finally { $fs.Dispose(); $sha.Dispose() }
}
function Game-Running { return Test-UnhobbleXSceneGameRunning BatmanAC }
function Is-Ours($path) { (Test-Path -LiteralPath $path) -and ([IO.File]::ReadAllText($path, [Text.Encoding]::GetEncoding(28591)).Contains('physx_loader attach')) }
# Every save file of the game: the Documents folder and Steam's per-user copies.
function Save-Files {
    $l = @()
    $saveDir = Join-Path $docs 'SaveData'
    if (Test-Path -LiteralPath $saveDir) { $l += @(Get-ChildItem -LiteralPath $saveDir -File -Recurse -Force | ForEach-Object FullName) }
    try { $steam = (Get-ItemProperty -LiteralPath 'HKCU:\Software\Valve\Steam' -ErrorAction Stop).SteamPath } catch { $steam = $null }
    if ($steam) {
        $userdata = Join-Path ($steam.Replace('/', '\')) 'userdata'
        if (Test-Path -LiteralPath $userdata) {
            foreach ($u in Get-ChildItem -LiteralPath $userdata -Directory -Force) {
                $remote = Join-Path $u.FullName '200260\remote'
                if (Test-Path -LiteralPath $remote) { $l += @(Get-ChildItem -LiteralPath $remote -File -Recurse -Force | ForEach-Object FullName) }
            }
        }
    }
    return $l
}
# Where the game writes benchmark.log (UE3 log folder; checked in every place it could be).
function Result-Files { @((Join-Path $docs 'BmGame\Logs\benchmark.log'), (Join-Path $dir '..\..\BmGame\Logs\benchmark.log'), (Join-Path $dir 'benchmark.log')) | ForEach-Object { [IO.Path]::GetFullPath($_) } }
function Read-Result([hashtable]$Before) {
    foreach ($f in Result-Files) {
        if (-not (Test-Path -LiteralPath $f)) { continue }
        $len = (Get-Item -LiteralPath $f).Length
        if ($Before.ContainsKey($f) -and $len -le $Before[$f]) { continue }
        $fs = [IO.File]::Open($f, 'Open', 'Read', 'ReadWrite')
        try { $bytes = New-Object byte[] $len; [void]$fs.Read($bytes, 0, $len) } finally { $fs.Dispose() }
        $start = if ($Before.ContainsKey($f)) { [int]$Before[$f] } else { 0 }
        $text = [Text.Encoding]::Default.GetString($bytes, $start, $bytes.Length - $start)
        if ($bytes.Length -ge 2 -and $bytes[0] -eq 0xFF -and $bytes[1] -eq 0xFE) { $text = [Text.Encoding]::Unicode.GetString($bytes, [Math]::Max(2, $start), $bytes.Length - [Math]::Max(2, $start)) }
        $m = [regex]::Matches($text, 'min=\s*([\d.]+)\s+avg=\s*([\d.]+)\s+max=\s*([\d.]+)')
        if ($m.Count) { $r = $m[$m.Count - 1]; return [pscustomobject]@{ File = $f; Min = [double]$r.Groups[1].Value; Avg = [double]$r.Groups[2].Value; Max = [double]$r.Groups[3].Value; Line = $r.Value } }
    }
    return $null
}

# The end screen's score through Windows' own OCR (Windows.Media.Ocr; Windows PowerShell 5.1, which the panel uses). Each of the three numbers
# (Minimum, Maximum, Average, top to bottom) is read from its own crop of the box's number column at twelve sizes, alone and with its label (I l | read as 1, O o as 0); a
# number counts only when at least two sizes agree on it (single readings were wrong: "161" as "ISI"), and only min <= avg <= max is trusted.
function Read-ScoreImage([Drawing.Bitmap]$Box, [Drawing.Bitmap]$Reference = $null) {
    Add-Type -AssemblyName System.Runtime.WindowsRuntime
    $null = [Windows.Media.Ocr.OcrEngine, Windows.Foundation, ContentType = WindowsRuntime]
    $null = [Windows.Graphics.Imaging.BitmapDecoder, Windows.Graphics, ContentType = WindowsRuntime]
    $null = [Windows.Storage.Streams.InMemoryRandomAccessStream, Windows.Storage.Streams, ContentType = WindowsRuntime]
    $null = [Windows.Globalization.Language, Windows.Globalization, ContentType = WindowsRuntime]
    $asTask = ([System.WindowsRuntimeSystemExtensions].GetMethods() | Where-Object { $_.Name -eq 'AsTask' -and $_.GetParameters().Count -eq 1 -and $_.GetParameters()[0].ParameterType.Name -eq 'IAsyncOperation`1' })[0]
    $await = { param($op, [Type]$t) $task = $asTask.MakeGenericMethod($t).Invoke($null, @($op)); [void]$task.Wait(-1); $task.Result }
    $engine = [Windows.Media.Ocr.OcrEngine]::TryCreateFromLanguage([Windows.Globalization.Language]::new('en-US'))
    if (-not $engine) { $engine = [Windows.Media.Ocr.OcrEngine]::TryCreateFromUserProfileLanguages() }
    $values = @(); $texts = @()
    foreach ($row in 0..2) {
        $votes = @{}
        foreach ($part in @('number', 'line')) { foreach ($scale in @(0.4, 0.5, 0.6, 0.75, 0.9, 1.0, 1.25, 1.5, 1.75, 2.0, 2.5, 3.0)) {
            $w = if ($part -eq 'number') { [int]($Box.Width * 0.3) } else { $Box.Width }; $h = [int]($Box.Height / 3)
            $cell = New-Object Drawing.Bitmap ([int](($w + 40) * $scale)), ([int](($h + 40) * $scale))
            $g = [Drawing.Graphics]::FromImage($cell); $g.Clear([Drawing.Color]::White); $g.InterpolationMode = 'HighQualityBicubic'
            $g.DrawImage($Box, (New-Object Drawing.Rectangle ([int](20 * $scale)), ([int](20 * $scale)), ([int]($w * $scale)), ([int]($h * $scale))), (New-Object Drawing.Rectangle ($Box.Width - $w), ($row * $h), $w, $h), 'Pixel'); $g.Dispose()
            $ms = New-Object IO.MemoryStream; $cell.Save($ms, [Drawing.Imaging.ImageFormat]::Png); $cell.Dispose()
            $stream = New-Object Windows.Storage.Streams.InMemoryRandomAccessStream; $writer = New-Object Windows.Storage.Streams.DataWriter $stream
            $writer.WriteBytes($ms.ToArray()); [void](& $await ($writer.StoreAsync()) ([uint32])); [void]$stream.Seek(0)
            $decoder = & $await ([Windows.Graphics.Imaging.BitmapDecoder]::CreateAsync($stream)) ([Windows.Graphics.Imaging.BitmapDecoder])
            $bitmap = & $await ($decoder.GetSoftwareBitmapAsync()) ([Windows.Graphics.Imaging.SoftwareBitmap])
            $text = (& $await ($engine.RecognizeAsync($bitmap)) ([Windows.Media.Ocr.OcrResult])).Text
            $text = if ($part -eq 'number') { $text -replace '\s', '' } else { @($text -split '\s+')[-1] }
            $digits = $text -creplace '[Il|]', '1' -creplace '[Oo]', '0'
            if ($digits -match '^\d{1,4}$') { $votes[$digits] = 1 + [int]$votes[$digits] }
        } }
        $best = $votes.GetEnumerator() | Sort-Object Value -Descending | Select-Object -First 1
        $value = if ($best -and $best.Value -ge 2 -and @($votes.Values | Where-Object { $_ -eq $best.Value }).Count -eq 1) { [double]$best.Key } else { $null }
        # A tie (e.g. 8 vs 9) needs independent evidence. Both thresholds
        # must agree on every digit and the reading must be a leading OCR vote.
        if ($null -eq $value -and $Reference -and $best) {
            $digits = [ArkhamCityWindow]::Digits($Box, $row)
            if ($digits -and $votes[$digits] -eq $best.Value -and $digits -eq [ArkhamCityWindow]::Digits($Reference, $row)) {
                $value = [double]$digits
                $texts += "$digits (OCR and both digit masks)"
                $values += $value
                continue
            }
        }
        $texts += $(if ($null -ne $value) { "$($best.Key) ($($best.Value) of 24)" } else { 'unread (' + (($votes.GetEnumerator() | ForEach-Object { "$($_.Key) x$($_.Value)" }) -join ', ') + ')' })
        if ($null -eq $value) { Write-Output ("End-screen numbers: " + ($texts -join ' | ')) | Out-Host; return $null }
        $values += $value
    }
    Write-Output ("End-screen numbers: " + ($texts -join ' | ')) | Out-Host
    if (-not ($values[0] -le $values[2] -and $values[2] -le $values[1] -and $values[1] -gt 0)) { return $null }
    return [pscustomobject]@{ File = 'end screen, read by OCR'; Min = $values[0]; Max = $values[1]; Avg = $values[2]; Line = $texts -join ' | ' }
}
function Read-Score([IntPtr]$Window, [string]$Shot) {
    try {
        $box = [ArkhamCityWindow]::ScoreBox($Window, $Shot); if (-not $box) { return $null }
        try {
            $box.Save([IO.Path]::ChangeExtension($Shot, '.score.png'))
            $score = Read-ScoreImage $box
            if ($score) { return $score }
        } finally { $box.Dispose() }
        # At 720p the antialiased strokes can join. Retry on the same frame
        # with thinner digits, keeping the vote and min/average/max checks.
        $frame = [Drawing.Bitmap]::new($Shot)
        try { $box = [ArkhamCityWindow]::CropScore($frame, 190) } finally { $frame.Dispose() }
        try {
            $box.Save([IO.Path]::ChangeExtension($Shot, '.retry.png'))
            $reference = [Drawing.Bitmap]::new([IO.Path]::ChangeExtension($Shot, '.score.png'))
            try { return Read-ScoreImage $box $reference } finally { $reference.Dispose() }
        } finally { $box.Dispose() }
    } catch { Write-Output "OCR of the end screen failed: $($_.Exception.Message)" | Out-Host; return $null }
}

function Restore-Run($run) {
    $manifest = Get-Content -Raw -LiteralPath (Join-Path $run 'manifest.json') | ConvertFrom-Json
    if (Game-Running) { throw 'Close Batman: Arkham City before restoring.' }
    $verified = 0
    foreach ($entry in $manifest.files) {
        if ($entry.existed -and (Test-Path -LiteralPath $entry.path) -and (Hash $entry.path) -eq $entry.sha256) { ++$verified; continue }   # unchanged
        for ($attempt = 0; ; ++$attempt) {                                  # handles can outlive the process briefly
            try {
                if ($entry.existed) { Copy-Item -LiteralPath (Join-Path $run $entry.backup) -Destination $entry.path -Force }
                elseif (Test-Path -LiteralPath $entry.path) { Remove-Item -LiteralPath $entry.path -Force }
                break
            } catch { if ($attempt -ge 9) { throw }; Start-Sleep -Milliseconds 300 }
        }
        if ($entry.existed) {
            if ((Hash $entry.path) -ne $entry.sha256) { throw "Restored file does not match its backup: $($entry.path)" }
            if ($entry.save) { Write-Output "Save file changed during the run and was restored: $($entry.path)" }
        } elseif (Test-Path -LiteralPath $entry.path) { throw "Could not remove the added file: $($entry.path)" }
        ++$verified
    }
    $saveDir = Join-Path $docs 'SaveData'
    foreach ($f in Save-Files) { if (-not ($manifest.files | Where-Object { $_.path -eq $f })) { Write-Output "New save file written during the run (kept): $f" } }
    Write-Output "Restored and verified $verified files."
}

if ($RestoreOnly) { Restore-Run ([IO.Path]::GetFullPath($RestoreOnly)); exit 0 }
if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) { throw "BatmanAC.exe not found in $dir" }
foreach ($n in @('UserEngine.ini', 'BmEngine.ini')) { if (-not (Test-Path -LiteralPath (Join-Path $config $n))) { throw "$n not found in $config (start the game once through Steam so it writes its settings)." } }
if (Game-Running) { throw 'Close Batman: Arkham City before starting the benchmark.' }
# Another Steam game still running (another test scene, for one) makes BatmanAC.exe quit at once, and two games would share the GPU: wait for it.
$others = @('ShippingPC-BmGame', 'Borderlands2', 'metro2033', 'MetroLL', 'mafia2', 'MirrorsEdge', 'cryostasis')
$waited = [Diagnostics.Stopwatch]::StartNew(); $told = $false
while (-not $DryRun -and @($others | Where-Object { Test-UnhobbleXSceneGameRunning $_ }).Count) {
    if (-not $told) { Write-Output "Waiting for the other game ($((@($others | Where-Object { Test-UnhobbleXSceneGameRunning $_ })) -join ', ')) to close first..."; $told = $true }
    if ($waited.Elapsed.TotalMinutes -ge 20) { throw 'Another game has been running for 20 minutes. Close it, then start the Arkham City benchmark again.' }
    Start-Sleep -Seconds 2
}

$loaderPath = Join-Path $dir 'PhysXLoader.dll'
$installed = Is-Ours $loaderPath
if (-not (Test-Path -LiteralPath $ourLoader)) { throw "UnhobbleX loader not found: $ourLoader" }
$markers = [ordered]@{
    'par_nocityclothpool.txt' = $null
    'par_nocityclothhalf.txt' = $null
    'par_citynosphranges.txt' = $null
    'par_citym3.txt' = $null
    'par_sphsplit.txt' = $(if ($SphSplitExperiment) { '1' })
    'par_nocitysphapprox.txt' = $(if ($DisableSphApprox) { '1' })
    'par_citysphtrace.txt' = $(if ($SphFlushTrace) { '1' })
    'par_citysphcapture.txt' = $(if ($SphForceCapture) { '1' })
}
if ($SceneDiagnostic) { $markers['par_cityscenelog.txt'] = '1' }
foreach ($m in @($Marker -split ',' | Where-Object { $_ })) {
    $name, $value = $m.Trim() -split '=', 2
    if ($name -notmatch '^par_(city[a-z0-9]+|nocitycloth(pool|half)|nocitysphapprox|prof)\.txt$') { throw "Not an Arkham City experiment marker: $name" }
    if ($name -in @('par_cityclothpool.txt', 'par_citysphranges.txt')) { throw "Obsolete marker: $name. The benchmark enables cloth workers and SPH ranges by default." }
    $markers[$name] = $(if ($null -ne $value) { $value } else { '1' })
}
if ($ClothPoolExperiment -and $null -ne $markers['par_nocityclothpool.txt']) { throw '-ClothPoolExperiment conflicts with par_nocityclothpool.txt.' }
if ($SphChunkRanges -and $null -ne $markers['par_citynosphranges.txt']) { throw '-SphChunkRanges conflicts with par_citynosphranges.txt.' }
$changes = @('physx_par.txt', 'physx_loader.log', 'unhobblex_working.txt', 'PhysXLoader.dll') + @($markers.Keys) | ForEach-Object { Join-Path $dir $_ }
$forceCapture = Join-Path $dir 'city_sph_force_capture.bin'
$captureForces = $null -ne $markers['par_citysphcapture.txt']
if ($captureForces) { $changes += $forceCapture }
$changes += @('UserEngine.ini', 'BmEngine.ini') | ForEach-Object { Join-Path $config $_ }
$saves = @(Save-Files)
$startupArguments = @('-nomovies', '-nosplash')
$segmentRun = $SegmentStopFile -or $StopAfterPresentSeconds -gt 0
if ($DryRun) {
    [pscustomobject]@{ Game = 'Batman: Arkham City GOTY'; Directory = $dir; Route = $Route; Window = $display.Label; StartMode = $StartMode; Threads = $Threads; Seconds = $Seconds
        StartupArguments = ($startupArguments -join ' '); StopAfterPresentSeconds = $StopAfterPresentSeconds; LoaderAlreadyInstalled = $installed; ClothPool = ($null -eq $markers['par_nocityclothpool.txt']); HalfRateCloth = ($null -eq $markers['par_nocityclothpool.txt'] -and $null -eq $markers['par_nocityclothhalf.txt']); SphSplitExperiment = [bool]$SphSplitExperiment; SphChunkRanges = ($null -eq $markers['par_citynosphranges.txt'] -and $null -eq $markers['par_nocitysphapprox.txt']); SphFlushTrace = ($null -ne $markers['par_citysphtrace.txt']); SphForceCapture = $captureForces; CollisionStats = [bool]$CollisionStats; FilesChangedAndRestored = ($changes -join ', '); SaveFilesChecked = $saves.Count; ResultFiles = ((Result-Files) -join ', ') }
    exit 0
}

$run = Join-Path $runsRoot (Get-Date -Format 'yyyyMMdd-HHmmss')
New-Item -ItemType Directory -Force -Path $run | Out-Null
$i = 0
$files = foreach ($path in @($changes) + @($saves)) {
    $existed = Test-Path -LiteralPath $path; $backup = '{0:D3}_{1}' -f $i, [IO.Path]::GetFileName($path); ++$i
    if ($existed) { Copy-Item -LiteralPath $path -Destination (Join-Path $run $backup) }
    [pscustomobject]@{ path = $path; existed = $existed; backup = $backup; sha256 = $(if ($existed) { Hash $path } else { $null }); save = ($saves -contains $path) }
}
@{ game = 'Batman: Arkham City GOTY'; directory = $dir; files = @($files) } | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $run 'manifest.json')
Write-Output "Backup: $run (restore by hand with: ArkhamCity_Benchmark.ps1 -GameDirectory `"$dir`" -RestoreOnly `"$run`")"

$game = $null; $result = $null; $segmentStopped = $false
$frameMap = $null; $frameView = $null; $firstPresent = $null
try {
    # The launcher's choices (UserEngine.ini) are applied over BmEngine.ini when the game starts, so both get the run's values.
    $sections = [ordered]@{
        'SystemSettings' = [ordered]@{ Fullscreen = $(if ($display.Windowed) { 'False' } else { 'True' }); ResX = "$($display.Width)"; ResY = "$($display.Height)" }
        'Engine.Engine'  = [ordered]@{ PhysXLevel = '2' }
    }
    foreach ($n in @('UserEngine.ini', 'BmEngine.ini')) { Set-UnhobbleXIniFile (Join-Path $config $n) $sections }
    $engineIni = Join-Path $config 'BmEngine.ini'                          # no logo movies before the benchmark
    $text = [IO.File]::ReadAllText($engineIni, [Text.Encoding]::Default)
    $section = [regex]::Match($text, '(?ms)^(?<header>\[FullScreenMovie\][^\r\n]*\r?\n)(?<body>.*?)(?=^\[|\z)')
    if ($section.Success) {
        $body = [regex]::Replace($section.Groups['body'].Value, '(?im)^([ \t]*)(\+?StartupMovies[ \t]*=)', '$1;$2')
        [IO.File]::WriteAllText($engineIni, $text.Substring(0, $section.Groups['body'].Index) + $body + $text.Substring($section.Groups['body'].Index + $section.Groups['body'].Length), [Text.Encoding]::Default)
    }
    Copy-Item -LiteralPath $ourLoader -Destination $loaderPath -Force
    foreach ($name in $markers.Keys) {
        $path = Join-Path $dir $name
        if ($null -ne $markers[$name]) { Set-Content -LiteralPath $path -Value $markers[$name] -Encoding ascii }
        elseif (Test-Path -LiteralPath $path) { Remove-Item -LiteralPath $path -Force }
    }
    if ($captureForces -and (Test-Path -LiteralPath $forceCapture)) { Remove-Item -LiteralPath $forceCapture -Force }
    Set-Content -LiteralPath (Join-Path $dir 'physx_par.txt') -Value $(if ($StartMode -eq 'off') { '0' } elseif ($CollisionStats) { "$Threads 1" } else { "$Threads" }) -Encoding ascii
    $before = @{}; foreach ($f in Result-Files) { if (Test-Path -LiteralPath $f) { $before[$f] = (Get-Item -LiteralPath $f).Length } }

    $args = @("`"$Route`"", $(if ($display.Windowed) { '-windowed' } else { '-fullscreen' }), "-ResX=$($display.Width)", "-ResY=$($display.Height)") + $startupArguments
    $commandLine = "`"$exe`" " + ($args -join ' ')
    if (-not ('ArkhamCityStart' -as [type])) {
        Add-Type -TypeDefinition @'
using System; using System.Runtime.InteropServices; using System.Text;
public static class ArkhamCityStart {
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)] struct StartupInfo {
        public int cb; public string reserved, desktop, title; public int x, y, width, height, columns, rows, fill, flags;
        public short show, reservedSize; public IntPtr reservedData, input, output, error; }
    [StructLayout(LayoutKind.Sequential)] struct ProcessInfo { public IntPtr process, thread; public int id, threadId; }
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern bool CreateProcessW(string application, StringBuilder commandLine, IntPtr processAttributes, IntPtr threadAttributes, bool inheritHandles, int flags, IntPtr environment, string directory, ref StartupInfo startup, out ProcessInfo info);
    [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr handle);
    // Starts the game with its first window shown as asked: 1 normally, 4 without taking focus (background launch). Returns its process id.
    public static int Start(string exe, string commandLine, string directory, short show) {
        var startup = new StartupInfo(); startup.cb = Marshal.SizeOf(typeof(StartupInfo)); startup.flags = 1; startup.show = show;   // STARTF_USESHOWWINDOW
        ProcessInfo info;
        if (!CreateProcessW(exe, new StringBuilder(commandLine), IntPtr.Zero, IntPtr.Zero, false, 0, IntPtr.Zero, directory, ref startup, out info)) throw new System.ComponentModel.Win32Exception();
        CloseHandle(info.thread); CloseHandle(info.process); return info.id;
    }
}
'@
    }
    $gameId = [ArkhamCityStart]::Start($exe, $commandLine, $dir, [int16]$(if ($display.BackgroundLaunch) { 4 } else { 1 }))
    $game = Get-Process -Id $gameId -ErrorAction Stop
    $null = $game.Handle # Keep the original process object through shutdown and restoration.
    $closeMessage = if ($StopAfterPresentSeconds -gt 0) { "Closes $StopAfterPresentSeconds seconds after the first timed frame." } elseif ($SegmentStopFile) { 'Closes when the requested segment ends.' } else { 'Closes when the benchmark has written its result.' }
    Write-Output "Batman: Arkham City benchmark started (pid $($game.Id)): $($display.Label), PhysX High, mode $StartMode ($Threads threads). $closeMessage"
    # The pass ends on a still "Benchmark complete - press ESC" screen. Some builds never write benchmark.log. The end is
    # found by the picture: a small capture of the window (PrintWindow, so it works behind other windows) every 2 s that stops changing for 6 s.
    if (-not ('ArkhamCityWindow' -as [type])) {
        Add-Type -ReferencedAssemblies System.Drawing -TypeDefinition @'
using System; using System.Drawing; using System.Runtime.InteropServices;
public static class ArkhamCityWindow {
    [StructLayout(LayoutKind.Sequential)] struct RECT { public int L, T, R, B; }
    [DllImport("user32.dll")] static extern bool GetClientRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] static extern bool PrintWindow(IntPtr h, IntPtr dc, uint flags);
    [DllImport("user32.dll")] static extern bool PostMessage(IntPtr h, uint msg, IntPtr w, IntPtr l);
    // 64 x 36 grey thumbnail of the client area, or null.
    public static byte[] Thumb(IntPtr h) {
        RECT r; if (!GetClientRect(h, out r) || r.R < 64 || r.B < 36) return null;
        using (var full = new Bitmap(r.R, r.B)) {
            using (var g = Graphics.FromImage(full)) { IntPtr dc = g.GetHdc(); try { if (!PrintWindow(h, dc, 3)) return null; } finally { g.ReleaseHdc(dc); } }
            using (var small = new Bitmap(full, 64, 36)) {
                var px = new byte[64 * 36];
                for (int y = 0; y < 36; y++) for (int x = 0; x < 64; x++) { var c = small.GetPixel(x, y); px[y * 64 + x] = (byte)((c.R + c.G + c.B) / 3); }
                return px;
            }
        }
    }
    // The score box of the end screen (Minimum / Maximum / Average, top left), at full size, enlarged 2x, white text made black on white for OCR.
    // Also saves the whole client area to `shot` for the record.
    public static Bitmap ScoreBox(IntPtr h, string shot) {
        RECT r; if (!GetClientRect(h, out r) || r.R < 320 || r.B < 200) return null;
        using (var full = new Bitmap(r.R, r.B)) {
            using (var g = Graphics.FromImage(full)) { IntPtr dc = g.GetHdc(); try { if (!PrintWindow(h, dc, 3)) return null; } finally { g.ReleaseHdc(dc); } }
            full.Save(shot, System.Drawing.Imaging.ImageFormat.Png);
            return CropScore(full, 150);
        }
    }
    public static Bitmap CropScore(Bitmap full, int threshold) {
        var box = new Rectangle((int)(full.Width * 0.14), (int)(full.Height * 0.055), (int)(full.Width * 0.22), (int)(full.Height * 0.10));
        var o = new Bitmap(box.Width * 2, box.Height * 2);
        using (var g = Graphics.FromImage(o)) { g.InterpolationMode = System.Drawing.Drawing2D.InterpolationMode.HighQualityBicubic; g.DrawImage(full, new Rectangle(0, 0, o.Width, o.Height), box, GraphicsUnit.Pixel); }
        for (int y = 0; y < o.Height; y++) for (int x = 0; x < o.Width; x++) { var c = o.GetPixel(x, y); o.SetPixel(x, y, (c.R + c.G + c.B) / 3 > threshold ? Color.Black : Color.White); }
        return o;
    }
    // The score uses square digits. Read the horizontal and vertical strokes
    // inside each ink box, only when Windows OCR cannot resolve a row.
    public static string Digits(Bitmap box, int row) {
        int h = box.Height / 3, top = row * h, start = -1;
        string result = "";
        for (int x = box.Width * 7 / 10; x < box.Width; x++) {
            bool ink = false;
            for (int y = top; y < top+h; y++) if (box.GetPixel(x,y).R == 0) { ink = true; break; }
            if (ink) { if (start < 0) start = x; continue; }
            if (start < 0) continue;
            int w = x-start, a = top+h, b = top;
            for (int i = start; i < x; i++) for (int y = top; y < top+h; y++)
                if (box.GetPixel(i,y).R == 0) { a = Math.Min(a,y); b = Math.Max(b,y); }
            int height = b-a+1;
            if (height < h*.36 || height > h*.58 || w < height*.35 || w > height*.99) return null;
            Func<double,double,bool> on = (u,v) => box.GetPixel(start+(int)(u*w),a+(int)(v*height)).R == 0;
            string shape = "";
            foreach (bool bit in new [] {on(.5,.08),on(.13,.33),on(.86,.33),on(.5,.49),on(.13,.62),on(.86,.62),on(.5,.91),on(.5,.33),on(.5,.62)})
                shape += bit ? "1" : "0";
            // Top, upper left/right, middle, lower left/right, bottom,
            // then the two interior samples for the stem and diagonals.
            switch (shape) {
                case "111011100": result += "0"; break;
                case "100100111": result += "1"; break;
                case "101000101": case "101100101": result += "2"; break;
                case "101101100": result += "3"; break;
                case "101011001": result += "4"; break;
                case "110101100": result += "5"; break;
                case "110111100": result += "6"; break;
                case "101100001": case "100100001": result += "7"; break;
                case "111111100": result += "8"; break;
                case "111101100": result += "9"; break;
                default: return null;
            }
            start = -1;
        }
        return start < 0 && result.Length > 0 && result.Length <= 4 ? result : null;
    }
    public static double Diff(byte[] a, byte[] b) { double s = 0; for (int i = 0; i < a.Length; i++) s += Math.Abs(a[i] - b[i]); return s / a.Length; }
    public static void Escape(IntPtr h) { PostMessage(h, 0x100, (IntPtr)0x1B, (IntPtr)0x00010001); System.Threading.Thread.Sleep(80); PostMessage(h, 0x101, (IntPtr)0x1B, unchecked((IntPtr)(int)0xC0010001)); }
}
'@
    }
    $timer = [Diagnostics.Stopwatch]::StartNew()
    $previous = $null; $still = 0; $escapeAt = $null; $nextThumb = 45.0; $capturedSeconds = @{}
    while (-not $game.HasExited) {
        $presentLimitReached = $false
        if ($StopAfterPresentSeconds -gt 0) {
            if (-not $frameMap) {
                try { $frameMap = [IO.MemoryMappedFiles.MemoryMappedFile]::OpenExisting("PhysXParCtl_$($game.Id)", [IO.MemoryMappedFiles.MemoryMappedFileRights]::Read) }
                catch [IO.FileNotFoundException] { }
                if ($frameMap) { $frameView = $frameMap.CreateViewAccessor(0, 32768, [IO.MemoryMappedFiles.MemoryMappedFileAccess]::Read) }
            }
            if ($frameView -and $frameView.ReadUInt32(0) -eq 0x43505850 -and $frameView.ReadUInt32(4) -eq 4) {
                # ParCtl v4 publishes the frame count after filling the ring entry.
                $count = $frameView.ReadUInt32(0x1404)
                if ($count -gt 0) {
                    if ($null -eq $firstPresent) {
                        if ($count -gt 2048) { throw 'The first timed frame was overwritten before the heavy scene could be timed.' }
                        $firstPresent = $frameView.ReadUInt32(0x1414)
                    }
                    $latest = $frameView.ReadUInt32(0x1414 + (($count - 1) % 2048) * 12)
                    $presentLimitReached = $latest - $firstPresent -ge $StopAfterPresentSeconds * 1000
                }
            }
        }
        if ($presentLimitReached -or ($SegmentStopFile -and (Test-Path -LiteralPath $SegmentStopFile))) {
            $segmentStopped = $true
            Write-Output ('Requested benchmark segment complete after {0:F1} s from launch.' -f $timer.Elapsed.TotalSeconds)
            break
        }
        foreach ($second in $CaptureAtSeconds) {
            if (-not $capturedSeconds.ContainsKey($second) -and $timer.Elapsed.TotalSeconds -ge $second) {
                $game.Refresh()
                if ($game.MainWindowHandle -ne [IntPtr]::Zero) {
                    $box=[ArkhamCityWindow]::ScoreBox($game.MainWindowHandle,(Join-Path $run ("scene-{0:D3}.png" -f $second)))
                    if ($box) { $box.Dispose(); $capturedSeconds[$second]=$true }
                }
            }
        }
        if (-not $segmentRun) { $result = Read-Result $before }
        if ($result) { break }
        if ($Seconds -gt 0 -and $timer.Elapsed.TotalSeconds -ge $Seconds) { Write-Output $(if ($segmentRun) { 'Time limit reached before the requested segment ended.' } else { 'Time limit reached before the benchmark wrote a result.' }); break }
        if ($escapeAt -and $timer.Elapsed.TotalSeconds -ge $escapeAt + 10) { Write-Output 'ESC did not make the game write benchmark.log.'; break }
        if (-not $segmentRun -and -not $escapeAt -and $timer.Elapsed.TotalSeconds -ge $nextThumb) {
            $nextThumb = $timer.Elapsed.TotalSeconds + 2
            $game.Refresh(); $thumb = if ($game.MainWindowHandle -ne [IntPtr]::Zero) { [ArkhamCityWindow]::Thumb($game.MainWindowHandle) } else { $null }
            if ($thumb -and $previous) {
                $d = [ArkhamCityWindow]::Diff($thumb, $previous)
                $still = if ($d -lt 4.0) { $still + 1 } else { 0 }
                if ($still -ge 3) {
                    Write-Output ("Benchmark pass complete after {0:0} s (picture still)." -f $timer.Elapsed.TotalSeconds)
                    $result = Read-Score $game.MainWindowHandle (Join-Path $run 'end-screen.png')
                    if ($result) {
                        Write-Output 'Score captured. Press Esc in the game to exit normally if it stays open. Automatic cleanup follows in 15 seconds.'
                        [ArkhamCityWindow]::Escape($game.MainWindowHandle)
                        break
                    }
                    Write-Output 'Could not read the score from the end screen; pressing ESC for benchmark.log.'
                    [ArkhamCityWindow]::Escape($game.MainWindowHandle); $escapeAt = $timer.Elapsed.TotalSeconds
                }
            }
            $previous = $thumb
        }
        Start-Sleep -Milliseconds $(if ($segmentRun) { 100 } else { 500 })
    }
    if ($result) {
        Write-Output ([string]::Format([Globalization.CultureInfo]::InvariantCulture, "[arkham-city-result] min={0:0.00} avg={1:0.00} max={2:0.00} ({3})", $result.Min, $result.Avg, $result.Max, $result.File))
        Copy-Item -LiteralPath $result.File -Destination (Join-Path $run 'benchmark.log') -ErrorAction SilentlyContinue
        Start-Sleep -Seconds 2
    } elseif ($game.HasExited) {
        Write-Output $(if ($timer.Elapsed.TotalSeconds -lt 15) { 'The game quit right after starting. Is Steam running and signed in, with no other Steam game open?' } else { "The game exited (code $($game.ExitCode)) without a benchmark result." })
    }
} finally {
    if ($frameView) { $frameView.Dispose() }
    if ($frameMap) { $frameMap.Dispose() }
    if ($game -and -not $game.HasExited) {
        [void]$game.CloseMainWindow()
        if (-not $game.WaitForExit($(if ($segmentStopped) { 2000 } else { 15000 }))) {
            Write-Output 'The game did not close on request; stopping it.'
            try { $game.Kill() } catch { if (-not $game.HasExited) { throw } }
            if (-not $game.WaitForExit(10000)) { throw "Game still running. Close it before restoring from $run." }
        }
    }
    if ($game -and -not $segmentRun -and -not $result -and $before) { # the engine may write the result while it shuts down
        $result = Read-Result $before
        if ($result) {
            Write-Output ([string]::Format([Globalization.CultureInfo]::InvariantCulture, "[arkham-city-result] min={0:0.00} avg={1:0.00} max={2:0.00} ({3})", $result.Min, $result.Avg, $result.Max, $result.File))
            Copy-Item -LiteralPath $result.File -Destination (Join-Path $run 'benchmark.log') -ErrorAction SilentlyContinue
        }
    }
    for ($k = 0; $k -lt 40 -and (Game-Running); ++$k) { Start-Sleep -Milliseconds 250 }
    $log = Join-Path $dir 'physx_loader.log'
    if (Test-Path -LiteralPath $log) { Copy-Item -LiteralPath $log -Destination (Join-Path $run 'physx_loader.run.log') -ErrorAction SilentlyContinue }
    try {
        if ($captureForces -and (Test-Path -LiteralPath $forceCapture)) { Copy-Item -LiteralPath $forceCapture -Destination $run }
    } finally { Restore-Run $run }
    if ($env:UNHOBBLEX_SCENE_CLEANUP_RECEIPT) { [IO.File]::WriteAllText($env:UNHOBBLEX_SCENE_CLEANUP_RECEIPT, 'complete') }
}
if (-not $result -and -not $segmentStopped) { exit 2 }
