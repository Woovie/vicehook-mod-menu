@echo off
rem Builds build\VHMM.asi with Visual Studio 2022 or newer (or its Build Tools) and the
rem "Desktop development with C++" workload. Run it from a "x64 Native Tools Command Prompt", or
rem double-click it: it looks for vcvars64.bat itself.
setlocal
cd /d "%~dp0"
where cl >nul 2>nul
if errorlevel 1 (
  for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS=%%i"
  if not defined VS ( echo No Visual Studio with C++ found. & exit /b 1 )
  call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
)
if not exist build mkdir build
lib /nologo /machine:x64 /def:sdk\vicehook\ViceHook.def /out:build\ViceHook.lib || exit /b 1
cl /nologo /std:c++17 /O2 /MT /EHsc /W4 /DNOMINMAX /DWIN32_LEAN_AND_MEAN /Isdk /Isdk\vicehook\inc ^
  /c src\vhmm.cpp /Fobuild\vhmm.obj || exit /b 1
link /nologo /machine:x64 /dll /out:build\VHMM.asi build\vhmm.obj build\ViceHook.lib kernel32.lib user32.lib || exit /b 1
echo built: build\VHMM.asi
