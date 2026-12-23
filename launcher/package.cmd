@echo off
setlocal
cd /d "%~dp0"

set "DIST=F:\LocalLLM\launcher-exe\dist\LocalLLM-Launcher"

if not exist "LocalLLM-Launcher.exe" (
    echo [ERR] LocalLLM-Launcher.exe missing. Run build.cmd first.
    exit /b 1
)

if exist "%DIST%" rmdir /s /q "%DIST%"
mkdir "%DIST%"

echo [1/2] Copying standalone All-in-One LocalLLM-Launcher.exe and README.md...
copy /y "LocalLLM-Launcher.exe" "%DIST%\" >nul
copy /y "README.md" "%DIST%\" >nul
if errorlevel 1 exit /b 1

echo [2/2] Verifying standalone single-file EXE via --dry-run (no external runtime folder)...
"%DIST%\LocalLLM-Launcher.exe" --dry-run --json > "%~dp0build\dist_verify.json"
if errorlevel 1 (
    echo [ERR] Standalone EXE dry-run verification failed!
    exit /b 1
)

echo [OK] Standalone All-in-One package ready: %DIST%\LocalLLM-Launcher.exe
exit /b 0
