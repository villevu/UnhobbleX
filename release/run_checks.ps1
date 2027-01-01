$ErrorActionPreference='Stop'
$root=Split-Path $PSScriptRoot -Parent
$output=Join-Path $root ('scripts/results/public-checks-'+[Guid]::NewGuid().ToString('N'))
[void](New-Item -ItemType Directory -Path $output)
& (Join-Path $root 'scripts/test_game_paths.ps1')
$testExe=Join-Path $output 'mode_switch_test.exe'
$compiler=Join-Path $env:windir 'Microsoft.NET/Framework/v4.0.30319/csc.exe'
& $compiler /nologo ("/out:"+$testExe) (Join-Path $root 'scripts/mode_switch_test.cs') (Join-Path $root 'tools/UnhobbleX/Modes.cs')
if($LASTEXITCODE -ne 0){throw 'Mode-switch test compilation failed.'}
Push-Location -LiteralPath (Join-Path $root 'scripts')
try { & $testExe; if($LASTEXITCODE -ne 0){throw 'Mode-switch checks failed.'} }finally{Pop-Location}
$testExe=Join-Path $output 'benchmark_capture_test.exe'
& $compiler /nologo /main:BenchmarkCaptureTest ("/out:"+$testExe) /r:System.Drawing.dll /r:System.Windows.Forms.dll /r:System.Web.Extensions.dll `
    (Join-Path $root 'scripts/benchmark_capture_test.cs') (Join-Path $root 'tools/UnhobbleX/*.cs')
if($LASTEXITCODE -ne 0){throw 'Benchmark capture test compilation failed.'}
& $testExe
if($LASTEXITCODE -ne 0){throw 'Benchmark capture checks failed.'}
Write-Output 'Public Windows checks passed; no game files were modified.'
