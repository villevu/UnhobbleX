@echo off
setlocal
rem builds UnhobbleX.exe (WinForms, .NET Framework 4.x) - no installer, no dependencies
cd /d "%~dp0"
rem Optional output filename lets a preview build coexist with a running panel.
set "OUT=UnhobbleX.exe"
if not "%~1"=="" set "OUT=%~1"
set "CSC="
call "%~dp0..\vsenv.bat" >nul 2>&1
if defined VSROOT if exist "%VSROOT%\MSBuild\Current\Bin\Roslyn\csc.exe" set "CSC=%VSROOT%\MSBuild\Current\Bin\Roslyn\csc.exe"
if not defined CSC set "CSC=%windir%\Microsoft.NET\Framework\v4.0.30319\csc.exe"
rem The panel embeds only its own icon and sounds. The PhysX loader, the scene scripts and the mini-game are not embedded: they ship as
rem plain files next to the exe (UnhobbleX-files in the release ZIP, see tools\release.py), and a panel built here uses the files in this
rem source checkout, so the panel never writes programs or scripts out of itself.
rem The release packager supplies version attributes inside its isolated build tree.
set "RELEASEINFO="
if defined UNHOBBLEX_RELEASE_INFO set RELEASEINFO="%UNHOBBLEX_RELEASE_INFO%"
"%CSC%" /nologo /target:winexe /optimize+ /platform:anycpu /win32icon:"..\..\assets\branding\unhobblex.ico" /resource:"..\..\assets\branding\unhobblex.ico",UnhobbleX.Icon /out:"%OUT%" /resource:"..\..\assets\audio\deep-glide-off.wav",UnhobbleX.Sound.off /resource:"..\..\assets\audio\deep-glide-exact.wav",UnhobbleX.Sound.exact /resource:"..\..\assets\audio\deep-glide-enhanced.wav",UnhobbleX.Sound.enhanced /r:System.dll /r:System.Core.dll /r:System.Drawing.dll /r:System.Windows.Forms.dll /r:System.Web.Extensions.dll %RELEASEINFO% UnhobbleX.cs LaunchGuard.cs Benchmarks.cs BenchmarkVideo.cs RunExplanation.cs Games.cs Runtime283.cs Mafia2Profile.cs Cores.cs Scenes.cs Overlay.cs OverlayPicker.cs Modes.cs Shortcuts.cs MiniGame.cs DataFolder.cs
exit /b %errorlevel%
