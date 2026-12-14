@echo off
rem Build script: same technique as FlappyBirdC++ (vcvars64 + cl), no CMake.
rem Usage: build.bat [release^|debug^|test^|all^|clean]   (default: release)
rem   release : optimized apps   -> bin\release\<app>.exe
rem   debug   : debug apps       -> bin\debug\<app>.exe
rem   test    : debug doctest suite -> bin\debug\tests.exe, then runs it
rem   all     : release + test
setlocal enabledelayedexpansion
cd /d "%~dp0"

set "TARGET=%~1"
if "%TARGET%"=="" set "TARGET=release"

if /i "%TARGET%"=="clean" (
    if exist build rmdir /s /q build
    if exist bin rmdir /s /q bin
    echo cleaned
    exit /b 0
)

if not defined VCINSTALLDIR (
    call "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul
    if errorlevel 1 ( echo vcvars64.bat failed & exit /b 1 )
)

set "COMMON=/nologo /std:c++20 /EHsc /W4 /WX /permissive- /utf-8 /Zc:__cplusplus /I cpp\include /external:I external /external:W0"
set "FLAGS_release=%COMMON% /O2 /Oi /DNDEBUG /MD"
set "FLAGS_debug=%COMMON% /Od /Zi /RTC1 /D_DEBUG /MDd"

if /i "%TARGET%"=="release" ( call :apps release & exit /b !errorlevel! )
if /i "%TARGET%"=="debug"   ( call :apps debug   & exit /b !errorlevel! )
if /i "%TARGET%"=="test"    ( call :tests        & exit /b !errorlevel! )
if /i "%TARGET%"=="all" (
    call :apps release || exit /b 1
    call :tests
    exit /b !errorlevel!
)
echo unknown target "%TARGET%" & exit /b 1

rem ---- compile engine core (cpp\src) to objects for config %1 ----
:core
set "CFG=%~1"
set "OBJ=build\%CFG%\src"
if exist "%OBJ%" rmdir /s /q "%OBJ%"
mkdir "%OBJ%"
cl /c !FLAGS_%CFG%! cpp\src\*.cpp /Fo"%OBJ%\\" /Fd"build\%CFG%\core.pdb" || exit /b 1
exit /b 0

rem ---- build every cpp\apps\*.cpp into its own exe ----
:apps
set "CFG=%~1"
call :core %CFG% || exit /b 1
if not exist "bin\%CFG%" mkdir "bin\%CFG%"
if not exist "build\%CFG%\apps" mkdir "build\%CFG%\apps"
for %%f in (cpp\apps\*.cpp) do (
    echo [%CFG%] %%~nf
    cl !FLAGS_%CFG%! "%%f" build\%CFG%\src\*.obj /Fo"build\%CFG%\apps\\" /Fd"build\%CFG%\apps\%%~nf.pdb" /Fe:"bin\%CFG%\%%~nf.exe" || exit /b 1
)
exit /b 0

rem ---- doctest suite (debug config) ----
:tests
call :core debug || exit /b 1
if not exist "bin\debug" mkdir "bin\debug"
if not exist "build\debug\tests" mkdir "build\debug\tests"
cl %FLAGS_debug% cpp\tests\*.cpp build\debug\src\*.obj /Fo"build\debug\tests\\" /Fd"build\debug\tests\tests.pdb" /Fe:"bin\debug\tests.exe" || exit /b 1
bin\debug\tests.exe
exit /b %errorlevel%
