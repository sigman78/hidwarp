@echo off
rem Builds hidwarp-tray.exe and runs the tests. Needs CMake, Ninja and MSVC (x64).
rem If cl.exe is not on PATH, set VCVARS to your vcvars64.bat, or let vswhere find it.
setlocal
cd /d "%~dp0"
where cl >nul 2>nul && goto build
if not defined VCVARS for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath 2^>nul`) do set "VCVARS=%%i\VC\Auxiliary\Build\vcvars64.bat"
if not defined VCVARS (echo Set VCVARS to vcvars64.bat & exit /b 1)
call "%VCVARS%" >nul || exit /b 1
:build
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release || exit /b 1
cmake --build build || exit /b 1
build\tests.exe %*
