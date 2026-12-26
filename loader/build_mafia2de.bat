@echo off
rem build_mafia2de.bat  -> mafia2de\version.dll (64-bit; Mafia II: Definitive Edition)
setlocal
set "VSCMD_VER="
call "%~dp0..\tools\vsenv.bat" 64 || exit /b 1
cd /d "%~dp0"
if not exist mafia2de mkdir mafia2de
cl /nologo /O2 /MT /LD /W3 mafia2de.c par_ctl.c par_calls.c /Fo:mafia2de\ /Fe:mafia2de\version.dll /link /DLL /IMPLIB:mafia2de\version.lib || exit /b 1
