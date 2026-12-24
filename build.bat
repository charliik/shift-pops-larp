@echo off
setlocal

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
    echo [ERROR] vswhere.exe not found. Install Visual Studio Build Tools with C++ x64 workload.
    exit /b 1
)

for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do (
    set "VSDIR=%%i"
)

if "%VSDIR%"=="" (
    echo [ERROR] Visual Studio C++ x64 Build Tools not found.
    exit /b 1
)

call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 exit /b 1

if not exist build mkdir build

echo [BUILD] Generating ViceHook import library...
lib /nologo /DEF:src\ViceHook.def /MACHINE:X64 /OUT:build\ViceHook.lib
if errorlevel 1 exit /b 1

echo [BUILD] Compiling ShiftPopBang.asi...
cl /nologo /LD /O2 /W3 /std:c++20 /MT /EHa /Fo:build\ShiftPopBang.obj src\ShiftPopBang.cpp /Fe:build\ShiftPopBang.asi /link /IMPLIB:build\ShiftPopBang.lib build\ViceHook.lib
if errorlevel 1 exit /b 1

echo [OK] Built build\ShiftPopBang.asi
