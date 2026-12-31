@echo off
rem Offline tests: build\logic_test.exe (pure logic headers only) and build\camera_test.exe (the add-on's source
rem with a test host), then runs both.
rem Needs Visual Studio 2022 or newer (or its Build Tools) with "Desktop development with C++",
rem plus Git with Git LFS.
setlocal

call "%~dp0..\scripts\fetch-deps.bat" || exit /b 1

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
    echo Visual Studio was not found. Install Visual Studio or its Build Tools with the C++ workload.
    exit /b 1
)
set "VSDIR="
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR (
    echo No Visual Studio installation with the C++ tools was found.
    exit /b 1
)
rem Newer Visual Studio versions call vswhere from inside vcvars and expect it on PATH.
set "PATH=%PATH%;%ProgramFiles(x86)%\Microsoft Visual Studio\Installer"
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1

cd /d "%~dp0.."
if not exist build mkdir build
set "NGX=deps\Streamline\external\ngx-sdk"
cl /nologo /std:c++20 /O2 /EHsc /MD /W3 /permissive- /I src /I tests tests\logic.cpp /Fo:build\ /Fe:build\logic_test.exe || exit /b 1
build\logic_test.exe || exit /b 1
cl /nologo /std:c++20 /O2 /EHsc /MD /W3 /permissive- /D_CRT_SECURE_NO_WARNINGS /DFRAMEWARP_TEST_HOOKS /I deps\reshade\include /I "%NGX%\include" /I deps\imgui /I src /I tests tests\camera.cpp src\latewarp.cpp src\shaderwarp.cpp src\calibration.cpp src\passes.cpp src\back_bridge.cpp src\smear.cpp src\hold.cpp src\plain_layer.cpp src\bare_hud.cpp src\hud_look.cpp src\depth_copies.cpp src\layer_objects.cpp src\device_record.cpp src\session_record.cpp src\watcher_state.cpp tests\sl1_stubs.cpp /Fo:build\ /Fe:build\camera_test.exe /link /NOLOGO "%NGX%\lib\Windows_x86_64\nvsdk_ngx_d.lib" d3d12.lib d3dcompiler.lib dxgi.lib dxguid.lib user32.lib advapi32.lib version.lib || exit /b 1
build\camera_test.exe %*
exit /b %errorlevel%
