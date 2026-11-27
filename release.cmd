@echo off
rem Release helper. Usage:  release.cmd 0.1.3   |   release.cmd 0.1.3 -DryRun
chcp 65001 >nul
setlocal
cd /d "%~dp0"
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\release.ps1" %*
if errorlevel 1 pause
endlocal
