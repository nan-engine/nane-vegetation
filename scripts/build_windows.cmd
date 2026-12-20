@echo off
setlocal EnableExtensions
for %%I in ("%~dp0..") do set "APP_ROOT=%%~fI"
if not defined NaneTools_DIR if exist "%LOCALAPPDATA%\nane\SDK\0.1.17\windows-release\cmake\NaneToolsConfig.cmake" set "NaneTools_DIR=%LOCALAPPDATA%\nane\SDK\0.1.17\windows-release\cmake"
if not defined NaneTools_DIR if exist "%LOCALAPPDATA%\nane\SDK\0.1.8\windows-release\include\nane_vegetation.h" set "NaneTools_DIR=%LOCALAPPDATA%\nane\SDK\0.1.8\windows-release\cmake"
if not defined NaneTools_DIR set "NaneTools_DIR=%LOCALAPPDATA%\nane\SDK\windows-release\cmake"
if not exist "%NaneTools_DIR%\NaneToolsConfig.cmake" (
    echo Set NaneTools_DIR to the cmake directory of the Release NaneTools SDK.
    exit /b 1
)
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" exit /b 1
for /f "usebackq tokens=*" %%V in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS_DIR=%%V"
if not defined VS_DIR exit /b 1
call "%VS_DIR%\VC\Auxiliary\Build\vcvars64.bat"
if errorlevel 1 exit /b 1
set "PATH=%NaneTools_DIR%\..\tools;%VS_DIR%\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;%PATH%"
cmake -S "%APP_ROOT%" -B "%APP_ROOT%\build\windows-release" -G Ninja -DCMAKE_BUILD_TYPE=Release "-DNaneTools_DIR=%NaneTools_DIR%" "-DNANE_SCATTER_PACKAGE=%NANE_SCATTER_PACKAGE%"
if errorlevel 1 exit /b 1
cmake --build "%APP_ROOT%\build\windows-release" --parallel
if errorlevel 1 exit /b 1
ctest --test-dir "%APP_ROOT%\build\windows-release" --output-on-failure
exit /b %errorlevel%
