@echo off
rem Sets up the Visual C++ build environment (finds Visual Studio with vswhere). Usage: call tools\vsenv.bat [64]  (32-bit without the argument)
if defined VSCMD_VER exit /b 0
set "VSW=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
set "VSROOT="
set "VSBITS=32"
if "%~1"=="64" set "VSBITS=64"
if exist "%VSW%" for /f "usebackq delims=" %%i in (`"%VSW%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSROOT=%%i"
if not defined VSROOT (
    echo Visual Studio with the C++ desktop tools was not found.
    exit /b 1
)
call "%VSROOT%\VC\Auxiliary\Build\vcvars%VSBITS%.bat" >nul
