@echo off
setlocal EnableDelayedExpansion
if "%NGX_SDK_DIR%"=="" if exist "%~dp0..\.cache\ngx-sdk\nvsdk_ngx.h" set "NGX_SDK_DIR=%~dp0..\.cache\ngx-sdk"
if "%NGX_SDK_DIR%"=="" (
 echo Set NGX_SDK_DIR to the licensed NVIDIA SDK include directory.
 exit /b 1
)
where cl >nul 2>nul
if errorlevel 1 (
 for /f "usebackq tokens=*" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do call "%%i\VC\Auxiliary\Build\vcvars64.bat" >nul
)
if exist "%~dp0..\build\CMakeCache.txt" (
 for /f "usebackq tokens=1,* delims==" %%a in ("%~dp0..\build\CMakeCache.txt") do (
  if "%%a"=="CMAKE_CXX_COMPILER:FILEPATH" (
   set "CACHED_CL=%%b"
   set "CACHED_CL=!CACHED_CL:/=\!"
   if not exist "!CACHED_CL!" (
    echo Cached MSVC toolset no longer exists; resetting stale CMake cache.
    del /f /q "%~dp0..\build\CMakeCache.txt" >nul 2>nul
    if exist "%~dp0..\build\CMakeFiles" rmdir /s /q "%~dp0..\build\CMakeFiles"
   )
  )
 )
)
cmake -S "%~dp0.." -B "%~dp0..\build" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DNGX_SDK_DIR="%NGX_SDK_DIR%"
if not "%errorlevel%"=="0" exit /b 1
cmake --build "%~dp0..\build"
if not "%errorlevel%"=="0" exit /b 1
set "TEMP=%~dp0..\build\test-temp"
set "TMP=%TEMP%"
if exist "%TEMP%" rmdir /s /q "%TEMP%"
mkdir "%TEMP%"
ctest --test-dir "%~dp0..\build" --output-on-failure
if not "%errorlevel%"=="0" exit /b 1
cmake -E touch "%~dp0..\build\tests-passed.stamp"
