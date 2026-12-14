@echo off
rem Builds CcdParkWidget.exe (x64, static C runtime: nothing to install on the target PC).
rem Needs Visual Studio 2022 or Build Tools 2022 with the "Desktop development with C++" workload.
setlocal
set "VSDIR="
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if exist "%VSWHERE%" for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR (
    echo Visual Studio with the C++ tools was not found.
    exit /b 1
)
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1 || exit /b 1
cd /d "%~dp0"
cl /nologo /std:c++17 /O1 /MT /EHsc /W4 /utf-8 /DUNICODE /D_UNICODE CcdParkWidget.cpp ^
   /link /SUBSYSTEM:WINDOWS /DELAYLOAD:pdh.dll /DELAYLOAD:winhttp.dll /DELAYLOAD:setupapi.dll /DELAYLOAD:uxtheme.dll /DELAYLOAD:d2d1.dll /DELAYLOAD:dwrite.dll delayimp.lib ^
   /MANIFEST:EMBED /MANIFESTUAC:"level='asInvoker' uiAccess='false'" ^
   /OUT:CcdParkWidget.exe || exit /b 1
del /q CcdParkWidget.obj 2>nul
echo OK: %~dp0CcdParkWidget.exe
