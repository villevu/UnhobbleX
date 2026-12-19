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

# The panel has its own discovery code. Exercise it when a build is available,
# including during release checks. Use an unknown core so setup stays disabled.
$panel=Join-Path $PSScriptRoot '..\tools\UnhobbleX\UnhobbleX.exe'
if(Test-Path -LiteralPath $panel){
    [void][Reflection.Assembly]::LoadFrom([IO.Path]::GetFullPath($panel))
    $me=Join-Path $root 'steamapps\common\mirrors edge\Binaries'
    [void](New-Item -ItemType Directory -Path (Join-Path $me 'PhysXLocal'))
    [IO.File]::WriteAllText((Join-Path $me 'PhysXLocal\PhysXLoader.dll'),'original')
    [IO.File]::WriteAllText((Join-Path $me 'PhysXCore.dll'),'unknown')
    foreach($folder in @($me,(Split-Path $me))){
        $game=[UnhobbleX.Installer]::Identify($folder)
        if(!$game -or $game.Dir -ne $me -or $game.CoreOk){throw 'Mirror''s Edge discovery or core validation failed'}
    }
    $bl2=Join-Path $root 'steamapps\common\Borderlands 2'
    $reason=$null
    if([UnhobbleX.Installer]::Identify($bl2,[ref]$reason) -or $reason -notlike '*PhysXLoader.dll*'){throw 'Missing Borderlands 2 loader was not reported'}
    if([UnhobbleX.Installer]::Identify($root,[ref]$reason) -or $reason){throw 'An unrelated folder produced a loader warning'}
    [IO.File]::WriteAllText((Join-Path $bl2 'Binaries\Win32\PhysXLoader.dll'),'original')
    if(![UnhobbleX.Installer]::Identify($bl2,[ref]$reason) -or $reason){throw 'Restored Borderlands 2 loader was not recognized'}
    Write-Output 'Passed panel discovery checks for nested and missing loaders.'
}
