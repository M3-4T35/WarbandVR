@echo off
rem WarbandVR - configure et compile en Release 64 bits (MSVC + vcpkg, triplet x64-windows-static).
rem Le detail va dans build\build.log, qui se termine par BUILD OK ou BUILD ECHEC.
rem vcpkg : variable WARBANDVR_VCPKG, sinon VCPKG_ROOT, sinon %USERPROFILE%\Documents\vcpkg.
rem   build.bat           compile (pause en cas d'echec)
rem   build.bat nopause   sans pause (appel depuis un autre script)
setlocal
cd /d "%~dp0"

if not defined WARBANDVR_VCPKG if defined VCPKG_ROOT set "WARBANDVR_VCPKG=%VCPKG_ROOT%"
if not defined WARBANDVR_VCPKG set "WARBANDVR_VCPKG=%USERPROFILE%\Documents\vcpkg"
set "CMAKE_EXE=cmake"
where cmake >nul 2>&1
if errorlevel 1 set "CMAKE_EXE=C:\Program Files\CMake\bin\cmake.exe"

if not exist build mkdir build
set "LOG=build\build.log"
echo === WarbandVR : compilation du %DATE% %TIME% === > "%LOG%"

echo [1/2] Configuration (CMake, x64, vcpkg x64-windows-static)...
echo === configuration === >> "%LOG%"
"%CMAKE_EXE%" -S . -B build -A x64 "-DCMAKE_TOOLCHAIN_FILE=%WARBANDVR_VCPKG%\scripts\buildsystems\vcpkg.cmake" >> "%LOG%" 2>&1
if errorlevel 1 goto fail

echo [2/2] Compilation (Release)...
echo === compilation === >> "%LOG%"
"%CMAKE_EXE%" --build build --config Release >> "%LOG%" 2>&1
if errorlevel 1 goto fail

echo BUILD OK >> "%LOG%"
echo Compilation reussie : build\Release\warband_vr.dll, warband_vr_injector.exe, warband_vr_config.exe
exit /b 0

:fail
echo BUILD ECHEC >> "%LOG%"
echo ECHEC : voir build\build.log
if /i not "%~1"=="nopause" pause
exit /b 1
