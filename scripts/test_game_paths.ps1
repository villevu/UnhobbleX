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
# With a built panel, check that picking an executable never selects a neighbour.
$panel=Join-Path $PSScriptRoot '..\tools\UnhobbleX\UnhobbleX.exe'
if(Test-Path -LiteralPath $panel){
    [void][Reflection.Assembly]::LoadFrom([IO.Path]::GetFullPath($panel))
    $mixed=Join-Path $root 'Two games'
    [void](New-Item -ItemType Directory -Path $mixed)
    foreach($file in 'metro2033.exe','MetroLL.exe','Launcher.exe','PhysXLoader.dll','PhysXCore.dll'){
        [IO.File]::WriteAllText((Join-Path $mixed $file),'fixture')
    }
    foreach($file in 'Launcher.exe','missing.exe','PhysXCore.dll'){
        if([UnhobbleX.Installer]::IdentifyExecutable((Join-Path $mixed $file))){throw ('Accepted '+$file)}
    }
    $selected=[UnhobbleX.Installer]::IdentifyExecutable((Join-Path $mixed 'metroll.EXE'))
    if(!$selected -or $selected.Def.Exe -ne 'MetroLL.exe' -or $selected.Dir -ne $mixed -or $selected.CoreOk){throw 'Wrong selected game or core validation'}
    Write-Output 'Passed panel executable selection checks.'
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
