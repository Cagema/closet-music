@echo off
rem ASCII-only: cmd parses this file in the console codepage.
chcp 65001 >nul
setlocal
cd /d "%~dp0"

set "PY=.venv\Scripts\python.exe"
if not exist "%PY%" (
  echo [error] .venv not found in "%~dp0"
  pause
  exit /b 1
)

rem Requires VB-Cable + Yandex Music output routed to "CABLE Input".
"%PY%" app\live_cable.py %*

if errorlevel 1 (
  echo.
  echo [hint] available loopback devices:  listen_cable.cmd --list
  pause
)
endlocal
