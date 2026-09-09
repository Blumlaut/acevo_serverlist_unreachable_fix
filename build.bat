@echo off
setlocal EnableExtensions
cd /d "%~dp0"

rem Requires Visual Studio 2022 Build Tools or Community with C++ desktop tools.
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
  echo ERROR: Visual Studio Build Tools 2022 with the C++ x64/x86 tools were not found.
  echo Install the 'Desktop development with C++' workload, then run this again.
  exit /b 1
)

for /f "usebackq delims=" %%I in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSROOT=%%I"
if not defined VSROOT (
  echo ERROR: No Visual Studio installation with x64 C++ tools was found.
  exit /b 1
)
call "%VSROOT%\VC\Auxiliary\Build\vcvars64.bat"
if errorlevel 1 exit /b 1

cl /nologo /O2 /W4 /LD udp_pacer.c /Fe:udp_pacer.dll /link ws2_32.lib user32.lib
if errorlevel 1 exit /b 1
cl /nologo /O2 /W4 injector.c /Fe:injector.exe
if errorlevel 1 exit /b 1

echo.
echo Build succeeded:
echo   udp_pacer.dll
echo   injector.exe
echo Run inject.bat while Assetto Corsa EVO is open.
