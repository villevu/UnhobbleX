@echo off
rem Threaded cloth of loader\mafia2de.c against the game's own code. Usage: build_mafia2de_cloth_test.bat "<Mafia II Definitive Edition>\pc"
rem Works on a copy of the exe in scripts\results; the game does not start and its folder is only read. Takes under a minute.
setlocal
if not exist "%~1\Mafia II Definitive Edition.exe" echo Pass the game's pc folder.& exit /b 1
set "VSCMD_VER="
call "%~dp0..\tools\vsenv.bat" 64 || exit /b 1
cd /d "%~dp0.."
set "OUT=scripts\results\mafia2de-cloth"
if not exist %OUT%\obj mkdir %OUT%\obj
for %%f in ("Mafia II Definitive Edition.exe" bink2w64.dll fmod.dll steam_api64.dll PhysXCooking64.dll) do copy /y "%~1\%%~f" %OUT% >nul || exit /b 1
cl /nologo /O2 /MT /LD /W3 scripts\mafia2de_cloth_test.c loader\par_ctl.c loader\par_calls.c /Fo:%OUT%\obj\ /Fe:%OUT%\version.dll /link /DLL /IMPLIB:%OUT%\obj\version.lib || exit /b 1
start "" /wait /d %OUT% "%OUT%\Mafia II Definitive Edition.exe"
set "RESULT=%errorlevel%"
type %OUT%\physx_loader.log
exit /b %RESULT%
