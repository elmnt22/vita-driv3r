@echo off
rem Build the Vita VPK: vitasdk's gcc, with the CMake and Ninja that come with
rem Visual Studio. VITASDK defaults to E:\vitasdk. -> build-vita\driv3r.vpk
setlocal
if not defined VITASDK set "VITASDK=E:\vitasdk"
set "PATH=%VITASDK%\bin;%PATH%"
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.CMake.Project -property installationPath`) do set "VS=%%i"
set "PATH=%VS%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;%VS%\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;%PATH%"
cd /d "%~dp0.."
if not defined BUILD_DIR set "BUILD_DIR=build-vita"
if not exist %BUILD_DIR%\build.ninja cmake -S vita -B %BUILD_DIR% -G Ninja -DCMAKE_BUILD_TYPE=Release %CMAKE_ARGS% || exit /b 1
rem settings given for a folder that is there already: it would keep its old ones (another lift)
if defined CMAKE_ARGS cmake %CMAKE_ARGS% %BUILD_DIR% || exit /b 1
cmake --build %BUILD_DIR% %*
