@echo off
setlocal EnableExtensions
cd /d "%~dp0"

if not exist "udp_pacer.dll" (
  echo ERROR: udp_pacer.dll is missing. Run build.bat first.
  exit /b 1
)
if not exist "injector.exe" (
  echo ERROR: injector.exe is missing. Run build.bat first.
  exit /b 1
)

for /f %%P in ('powershell.exe -NoProfile -Command "(Get-Process -Name AssettoCorsaEVO -ErrorAction SilentlyContinue ^| Select-Object -First 1 -ExpandProperty Id)"') do set "PID=%%P"
if not defined PID (
  echo ERROR: AssettoCorsaEVO.exe is not running.
  echo Start the game, reach the main menu, then run this script again.
  exit /b 1
)

echo Injecting UDP pacer into PID %PID% ...
injector.exe %PID% "%CD%\udp_pacer.dll"
if errorlevel 1 (
  echo ERROR: Injection failed. Run this script at the same privilege level as the game.
  exit /b 1
)
echo.
echo Done. Open the server browser and use Refresh.
echo.
echo A config with sane defaults is created next to udp_pacer.dll on first inject.
echo Edit udp_pacer.ini and save to change the rate; it re-applies automatically.
echo Log: %TEMP%\acevo-udp-pacer.log
echo To remove the tool, close the game completely and start it again.
