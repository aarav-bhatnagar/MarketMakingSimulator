@echo off
rem Build script: same technique as FlappyBirdC++ (vcvars64 + cl), no CMake.
rem Usage: build.bat [release^|debug^|test^|asan^|gbench^|all^|clean]   (default: release)
rem   release : optimized apps   -> bin\release\<app>.exe
rem   debug   : debug apps       -> bin\debug\<app>.exe
rem   test    : debug doctest suite -> bin\debug\tests.exe, then runs it
rem   asan    : doctest suite with /fsanitize=address -> bin\asan\tests.exe, then runs it
rem   gbench  : vendored Google Benchmark static lib (built once) + every
rem             cpp\benchmarks\*.cpp -> bin\release\<name>.exe
rem   all     : release + gbench + test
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
rem ASan: /RTC1 is incompatible with /fsanitize=address; /Zi for symbolised reports.
set "FLAGS_asan=%COMMON% /Od /Zi /fsanitize=address /D_DEBUG /MDd"
rem Vendored Google Benchmark: its own warning level, never /WX.
set "FLAGS_gb=/nologo /std:c++20 /EHsc /W0 /utf-8 /O2 /Oi /DNDEBUG /MD /DBENCHMARK_STATIC_DEFINE /DHAVE_STD_REGEX /I external\benchmark\include /I external\benchmark\src"

if /i "%TARGET%"=="release" ( call :apps release & exit /b !errorlevel! )
if /i "%TARGET%"=="debug"   ( call :apps debug   & exit /b !errorlevel! )
if /i "%TARGET%"=="test"    ( call :tests debug  & exit /b !errorlevel! )
if /i "%TARGET%"=="asan"    ( call :asan         & exit /b !errorlevel! )
if /i "%TARGET%"=="gbench"  ( call :gbench       & exit /b !errorlevel! )
if /i "%TARGET%"=="all" (
    call :apps release || exit /b 1
    call :gbench || exit /b 1
    call :tests debug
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

rem ---- Google Benchmark lib (once) + cpp\benchmarks\*.cpp (needs release core objs) ----
:gbench
set "GBLIB=build\gbench\benchmark.lib"
if not exist "%GBLIB%" (
    if exist build\gbench rmdir /s /q build\gbench
    mkdir build\gbench
    echo [gbench] compiling vendored Google Benchmark
    for %%f in (external\benchmark\src\*.cc) do (
        if /i not "%%~nf"=="benchmark_main" (
            cl /c %FLAGS_gb% "%%f" /Fo"build\gbench\\" >nul || ( echo failed: %%f & exit /b 1 )
        )
    )
    lib /nologo /out:"%GBLIB%" build\gbench\*.obj || exit /b 1
)
if not exist "build\release\src" call :core release || exit /b 1
if not exist "bin\release" mkdir "bin\release"
if not exist "build\release\benchmarks" mkdir "build\release\benchmarks"
for %%f in (cpp\benchmarks\*.cpp) do (
    echo [gbench] %%~nf
    cl %FLAGS_release% /DBENCHMARK_STATIC_DEFINE /external:I external\benchmark\include "%%f" build\release\src\*.obj "%GBLIB%" shlwapi.lib /Fo"build\release\benchmarks\\" /Fd"build\release\benchmarks\%%~nf.pdb" /Fe:"bin\release\%%~nf.exe" || exit /b 1
)
exit /b 0

rem ---- doctest suite (config %1: debug or asan) ----
:tests
set "TCFG=%~1"
call :core %TCFG% || exit /b 1
if not exist "bin\%TCFG%" mkdir "bin\%TCFG%"
if not exist "build\%TCFG%\tests" mkdir "build\%TCFG%\tests"
cl !FLAGS_%TCFG%! cpp\tests\*.cpp build\%TCFG%\src\*.obj /Fo"build\%TCFG%\tests\\" /Fd"build\%TCFG%\tests\tests.pdb" /Fe:"bin\%TCFG%\tests.exe" || exit /b 1
bin\%TCFG%\tests.exe
exit /b %errorlevel%

rem ---- ASan test run (needs the VC.ASAN component) ----
:asan
set "ASANLIB=%VCToolsInstallDir%lib\x64\clang_rt.asan_dynamic-x86_64.lib"
if exist "%ASANLIB%" goto :asan_ok
echo asan: MSVC AddressSanitizer runtime not installed: "%ASANLIB%" is missing.
echo asan: install VS component Microsoft.VisualStudio.Component.VC.ASAN from an elevated prompt:
echo   "%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\setup.exe" modify --installPath "%VSINSTALLDIR%." --add Microsoft.VisualStudio.Component.VC.ASAN --passive
exit /b 1
:asan_ok
call :tests asan
exit /b %errorlevel%
