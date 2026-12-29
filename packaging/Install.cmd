@echo off
setlocal
if "%~1"=="" (
    powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0Install-XIVRender.ps1"
) else (
    set "XIV_ARG=%~1"
    if "%XIV_ARG:~-1%"=="\" set "XIV_ARG=%XIV_ARG:~0,-1%"
    powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0Install-XIVRender.ps1" -GameDirectory "%XIV_ARG%" %2 %3 %4 %5
)
set "XIV_EXIT=%errorlevel%"
pause
exit /b %XIV_EXIT%
