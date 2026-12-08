@echo off
setlocal
echo ====================================================================
echo   XIVRender - Penumbra Texture VRAM Optimizer (BGRA8 -^> BC7)
echo ====================================================================
echo.
set "TARGET=%~1"
if "%TARGET%"=="" (
    set /p "TARGET=Paste or drag your Penumbra mod folder here and press Enter: "
)
set "TARGET=%TARGET:"=%"
if "%TARGET%"=="" (
    echo No folder provided. Exiting.
    pause
    exit /b 1
)

echo.
echo [1/2] Running safe DRY-RUN scan (no files will be modified)...
python "%~dp0penumbra_tex_optimizer.py" "%TARGET%"
if errorlevel 1 (
    echo.
    echo Scan failed. Ensure Python 3 is installed and on PATH.
    pause
    exit /b 1
)

echo.
set /p "CONFIRM=Convert eligible uncompressed textures to BC7 with backup? (y/N): "
if /i not "%CONFIRM%"=="y" (
    echo Cancelled. No files were modified.
    pause
    exit /b 0
)

set "BACKUP=%TARGET%_XIVRender_TexBackup"
echo.
echo [2/2] Converting eligible textures (originals backed up to %BACKUP%)...
python "%~dp0penumbra_tex_optimizer.py" "%TARGET%" --apply --backup "%BACKUP%"
echo.
pause
