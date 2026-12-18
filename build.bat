@echo off
rem ============================================================
rem  VolumeTray - reproducible build script
rem  Run from anywhere: paths resolve from this file's folder.
rem  Requires w64devkit (or MinGW-w64) on PATH.
rem ============================================================
setlocal
cd /d "%~dp0"
set "OUT=build"
if not exist "%OUT%" mkdir "%OUT%"

echo [1/3] windres: app.rc -- app.res
windres -i app.rc -O coff -o app.res
if errorlevel 1 goto :fail

echo [2/3] specs: suppress the injected default manifest
rem GCC 15/16 mingw-w64 (e.g. WinLibs GCC 16.2) injects default-manifest.o
rem through the if-exists(default-manifest.o) token of the *endfile spec.
rem Together with our own manifest in app.res that yields TWO type-24/ID-1
rem resources and the diagnostic ".rsrc merge failure: multiple non-default
rem manifests" (GNU ld still exits 0!). Generate a local specs file from the
rem compiler's own dumpspecs with that token removed and pass it via -specs.
rem On toolchains without the token (older MinGW/w64devkit) the replacement
rem is a no-op, so those builds stay unchanged.
set "VTOKEN=%%{!shared:%%:if-exists(default-manifest.o%%s)}"
g++ -dumpspecs > "%OUT%\no-default-manifest.specs"
if errorlevel 1 goto :fail
powershell -NoProfile -Command "$p='%OUT%\no-default-manifest.specs'; $s=[System.IO.File]::ReadAllText($p); $s=$s.Replace($env:VTOKEN,''); [System.IO.File]::WriteAllText($p,$s,(New-Object System.Text.UTF8Encoding($false)))"
if errorlevel 1 goto :fail

echo [3/3] g++: main.cpp + app.res -- build\VolumeTray.exe
rem -municode + -DUNICODE/-D_UNICODE are required by MinGW:
rem  - without -municode the entry point is searched as WinMain (wWinMain fails),
rem  - without UNICODE macros MAKEINTRESOURCE() resolves to the ANSI variant
rem    (MAKEINTRESOURCEA) and LoadIconW(IDI_APPICON) does not compile.
rem -finput-charset=UTF-8: source files are UTF-8 (no BOM); the flag makes
rem  wide L"" literals deterministic on any toolchain/locale, not just MinGW.
rem -lwininet: background update check via the GitHub releases API.
g++ -O2 -s -mwindows -municode -DUNICODE -D_UNICODE -Wall -finput-charset=UTF-8 -specs="%OUT%\no-default-manifest.specs" main.cpp app.res -o "%OUT%\VolumeTray.exe" -lshell32 -luser32 -lgdi32 -ladvapi32 -lwininet -lole32 -loleaut32
if errorlevel 1 goto :fail

echo OK: "%OUT%\VolumeTray.exe"
exit /b 0

:fail
echo BUILD FAILED
exit /b 1
