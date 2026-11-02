@echo off
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0Install-XIVRender.ps1" %*
set "XIV_EXIT=%errorlevel%"
pause
exit /b %XIV_EXIT%
