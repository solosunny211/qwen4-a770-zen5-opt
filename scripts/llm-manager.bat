@echo off
chcp 65001 >nul
title 本地大模型管理 - Qwen4-35B-A3B Uncensored (b13024)
set "SCRIPT=%~dp0llm-manager.ps1"
if not "%~1"=="" (
    powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "%SCRIPT%" %*
    exit /b
)
where pwsh >nul 2>&1
if %errorlevel%==0 (
    pwsh -NoProfile -ExecutionPolicy Bypass -File "%SCRIPT%"
) else (
    powershell -NoProfile -ExecutionPolicy Bypass -File "%SCRIPT%"
)
pause
