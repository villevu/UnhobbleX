$ErrorActionPreference='Stop'
. (Join-Path $PSScriptRoot '..\tools\GamePaths.ps1')
$root=Join-Path $PSScriptRoot ('results\game-paths-'+[Guid]::NewGuid().ToString('N'))
[void](New-Item -ItemType Directory -Path $root)
$cases=@(
    @('BL2','Borderlands 2\Binaries\Win32','Borderlands2.exe'),
    @('Arkham','Batman Arkham Asylum GOTY\Binaries','ShippingPC-BmGame.exe'),
    @('ME','mirrors edge\Binaries','MirrorsEdge.exe'),
    @('Mafia2','Mafia II\pc','mafia2.exe'),
    @('Metro2033','Metro 2033','metro2033.exe'),
    @('MetroLL','Metro Last Light','MetroLL.exe')
)
foreach($case in $cases){
    $expected=Join-Path $root ('steamapps\common\'+$case[1])
    [void](New-Item -ItemType Directory -Path $expected -Force)
    [IO.File]::WriteAllBytes((Join-Path $expected $case[2]),[byte[]]@())
    $actual=Find-UnhobbleXGameDirectory -Game $case[0] -LibraryRoots @((Join-Path $root 'missing'),$root)
    if($actual -ne $expected){throw ('Wrong game path: '+$case[0])}
}
$rejected=$false
try {Find-UnhobbleXGameDirectory -Game BL2 -LibraryRoots @((Join-Path $root 'missing')) | Out-Null}catch{$rejected=$true}
if(-not $rejected){throw 'Missing installation was accepted'}
$demo=Join-Path $root 'steamapps\common\Mafia II - Public Demo\pc'
[void](New-Item -ItemType Directory -Path $demo -Force)
$exe=[IO.File]::Create((Join-Path $demo 'mafia2.exe'))
try {$exe.SetLength(24942232)}finally{$exe.Dispose()}
$rejected=$false
try {Find-UnhobbleXGameDirectory -Game Mafia2Demo -LibraryRoots @($root) | Out-Null}catch{$rejected=$true}
if(-not $rejected){throw 'An unverified executable was accepted as the demo'}
Write-Output 'Passed 8 game discovery contracts; no games launched.'

# Also exercise the actual panel when built, including during release checks.
$panel=Join-Path $PSScriptRoot '..\tools\UnhobbleX\UnhobbleX.exe'
if(Test-Path -LiteralPath $panel){
    [void][Reflection.Assembly]::LoadFrom([IO.Path]::GetFullPath($panel))
    $reason=$null
    $me=Join-Path $root 'steamapps\common\mirrors edge\Binaries'
    [void](New-Item -ItemType Directory -Path "$me\PhysXLocal")
    [IO.File]::WriteAllText("$me\PhysXLocal\PhysXLoader.dll",'original')
    [IO.File]::WriteAllText("$me\PhysXCore.dll",'unknown')
    foreach($folder in @($me,(Split-Path $me))){
        $game=[UnhobbleX.Installer]::IdentifyFolder($folder,[ref]$reason)
        if(!$game -or $reason -or $game.Dir -ne $me -or $game.CoreOk){throw 'Mirror''s Edge discovery or core validation failed'}
    }
    $game=[UnhobbleX.Installer]::IdentifyExecutable("$me\MirrorsEdge.exe",[ref]$reason)
    if(!$game -or $reason -or $game.LoaderDir -ne $me -or $game.CoreOk){throw 'Mirror''s Edge executable selected the wrong loader location or core'}

    $bl2=Join-Path $root 'steamapps\common\Borderlands 2'
    if([UnhobbleX.Installer]::IdentifyFolder($bl2,[ref]$reason) -or $reason -notlike '*PhysXLoader.dll*'){throw 'Missing Borderlands 2 loader was not reported'}
    if([UnhobbleX.Installer]::IdentifyExecutable("$bl2\Binaries\Win32\Borderlands2.exe",[ref]$reason) -or $reason -notlike '*PhysXLoader.dll*'){throw 'EXE picker missed the missing loader'}
    if([UnhobbleX.Installer]::IdentifyFolder($root,[ref]$reason) -or $reason){throw 'Unrelated folder produced a loader warning'}
    [IO.File]::WriteAllText("$bl2\Binaries\Win32\PhysXLoader.dll",'original')
    if(![UnhobbleX.Installer]::IdentifyFolder($bl2,[ref]$reason) -or $reason){throw 'Restored Borderlands 2 loader was not recognized'}

    $mixed=Join-Path $root 'Two games'
    [void](New-Item -ItemType Directory -Path $mixed)
    foreach($file in 'metro2033.exe','MetroLL.exe','Launcher.exe','PhysXLoader.dll','PhysXCore.dll'){
        [IO.File]::WriteAllText((Join-Path $mixed $file),'fixture')
    }
    foreach($file in 'Launcher.exe','missing.exe','PhysXCore.dll'){
        if([UnhobbleX.Installer]::IdentifyExecutable((Join-Path $mixed $file),[ref]$reason) -or $reason){throw ('Accepted '+$file)}
    }
    $selected=[UnhobbleX.Installer]::IdentifyExecutable("$mixed\metroll.EXE",[ref]$reason)
    if(!$selected -or $reason -or $selected.Def.Exe -ne 'MetroLL.exe' -or $selected.Dir -ne $mixed -or $selected.CoreOk){throw 'Wrong selected game or core validation'}

    # These editions share an executable name. Their normal checks must still run.
    [IO.File]::WriteAllText("$demo\PhysXLoader.dll",'original')
    if([UnhobbleX.Installer]::IdentifyExecutable("$demo\mafia2.exe",[ref]$reason)){throw 'Invalid Mafia II demo accepted as another edition'}
    $classic=Join-Path $root 'steamapps\common\Mafia II\pc'
    [IO.File]::WriteAllText("$classic\PhysXLoader.dll",'original')
    if([UnhobbleX.Installer]::IdentifyExecutable("$classic\mafia2.exe",[ref]$reason).Def.AppId -ne 50130){throw 'Mafia II Classic was not selected'}
    [IO.File]::WriteAllText("$mixed\cryostasis.exe",'fixture')
    if([UnhobbleX.Installer]::IdentifyExecutable("$mixed\cryostasis.exe",[ref]$reason).Def.SceneGame -ne 'CryoFull'){throw 'Cryostasis full game was not selected'}
    [IO.File]::WriteAllText("$mixed\TechDemoLauncher.exe",'fixture')
    if([UnhobbleX.Installer]::IdentifyExecutable("$mixed\cryostasis.exe",[ref]$reason).Def.SceneGame -ne 'Cryo'){throw 'Cryostasis demo was not selected'}
    Write-Output 'Passed panel folder, loader, executable and edition checks.'
}
