@echo off
setlocal EnableExtensions EnableDelayedExpansion
cd /d "%~dp0"

set "LOG=%~dp0build.log"
set "STEPLOG=%TEMP%\acevo-build-step.log"
set "RC=1"
set "NOPAUSE=0"
if /i "%~1"=="nopause" set "NOPAUSE=1"

echo.
echo ============================================================
echo  AC EVO UDP pacer - build
echo  folder : %CD%
echo  log    : %LOG%
echo ============================================================
>"%LOG%" echo ==== build %DATE% %TIME% ====

rem ---------------------------------------------------------------- VS ----
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
  echo ERROR: vswhere.exe not found, so Visual Studio is not installed.
  echo        Install "Visual Studio 2022 Build Tools" ^(Community works too^)
  echo        and tick the "Desktop development with C++" workload.
  echo        https://visualstudio.microsoft.com/downloads/
  goto :fail
)

set "VSROOT="
for /f "usebackq delims=" %%I in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2^>nul`) do if not defined VSROOT set "VSROOT=%%I"
if not defined VSROOT (
  echo ERROR: Visual Studio is installed, but the C++ x64/x86 build tools are not.
  echo        Open "Visual Studio Installer" -^> Modify -^> check
  echo        "Desktop development with C++" -^> Install.
  goto :fail
)
echo.
echo ---- [1/3] compiler environment ----
echo   %VSROOT%
>>"%LOG%" echo VSROOT=%VSROOT%

call "%VSROOT%\VC\Auxiliary\Build\vcvars64.bat" >>"%LOG%" 2>&1
where cl >"%STEPLOG%" 2>&1
if errorlevel 1 (
  echo ERROR: vcvars64.bat failed to set up the compiler.
  echo        Run the Visual Studio Installer and choose "Repair".
  echo        Details: %LOG%
  goto :fail
)
for /f "usebackq delims=" %%C in ("%STEPLOG%") do echo   %%C

rem ------------------------------------------------------- stale output ----
echo.
echo ---- [2/3] removing previous build output ----
set "STALE="
for %%F in (udp_pacer.dll injector.exe udp_pacer.obj injector.obj udp_pacer.exp udp_pacer.lib) do (
  if exist "%%F" (
    del /f /q "%%F" >nul 2>&1
    if exist "%%F" set "STALE=!STALE! %%F"
  )
)
if defined STALE (
  echo WARNING: these files are locked and could not be deleted:!STALE!
  echo          Close the game / any injector.exe window and run build.bat again.
  goto :fail
)
echo   ok

rem ------------------------------------------------------------- compile ----
echo.
echo ---- [3/3] compiling ----
echo.
echo   [a] udp_pacer.c  -^>  udp_pacer.dll
cl /nologo /O2 /W4 /LD udp_pacer.c /Fe:udp_pacer.dll /link ws2_32.lib user32.lib >"%STEPLOG%" 2>&1
set "ERR=!errorlevel!"
type "%STEPLOG%"
type "%STEPLOG%" >>"%LOG%"
if not "!ERR!"=="0" (
  echo.
  echo *** udp_pacer.dll failed to build ^(cl exit code !ERR!^) ***
  goto :fail
)

echo.
echo   [b] injector.c  -^>  injector.exe
cl /nologo /O2 /W4 injector.c /Fe:injector.exe >"%STEPLOG%" 2>&1
set "ERR=!errorlevel!"
type "%STEPLOG%"
type "%STEPLOG%" >>"%LOG%"
if not "!ERR!"=="0" (
  echo.
  echo *** injector.exe failed to build ^(cl exit code !ERR!^) ***
  goto :fail
)

rem ----------------------------------------------------------- verify ----
if not exist "udp_pacer.dll" (
  echo.
  echo *** cl reported success, but udp_pacer.dll is not there ***
  goto :fail
)
if not exist "injector.exe" (
  echo.
  echo *** cl reported success, but injector.exe is not there ***
  goto :fail
)

echo.
echo ============================================================
echo  Build succeeded:
for %%F in (udp_pacer.dll injector.exe) do for %%S in ("%%F") do echo   %%F  ^(%%~zS bytes^)
echo ============================================================
echo Run inject.bat while Assetto Corsa EVO is open.
set "RC=0"
goto :done

:fail
echo.
echo =========================== BUILD FAILED ===========================
echo Common causes, in order of likelihood:
echo   1. Antivirus / Windows Defender blocked or deleted injector.exe
echo      ^(it is a process injector, so it gets flagged^). Add this folder
echo      as an exclusion, or allow the file, then run build.bat again.
echo   2. The folder is inside OneDrive / Dropbox / a network share, which
echo      locks .exe files while syncing. Move the folder to e.g. C:\acevo
echo      and build there.
echo   3. A previous injector.exe / udp_pacer.dll is still loaded - close
echo      the game and any console window that ran inject.bat.
echo   4. The "Desktop development with C++" workload is incomplete.
echo      Visual Studio Installer -^> Modify -^> check it -^> Repair.
echo   5. Windows path / username issues: build from C:\acevo-pacer instead
echo      of a path with spaces or non-ASCII characters.
echo.
echo Full error output is saved in: %LOG%
echo If the window seems stuck at "injector.c" for over a minute, that is
echo almost always antivirus scanning or locking the new .exe, not the
echo compiler - see cause 1 and 2 above.
echo =====================================================================
goto :done

:done
if "%NOPAUSE%"=="0" (
  echo.
  echo Press any key to close this window...
  pause >nul
)
endlocal & exit /b %RC%
