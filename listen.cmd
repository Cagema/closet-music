@echo off
rem ASCII-only on purpose: cmd parses this file in the console codepage.
chcp 65001 >nul
setlocal
cd /d "%~dp0"

set "PY=.venv\Scripts\python.exe"
if not exist "%PY%" (
  echo [error] .venv not found in "%~dp0"
  echo Create it once:
  echo   python -m venv .venv
  echo   .venv\Scripts\python.exe -m pip install numpy scipy soundfile pillow sounddevice pycaw comtypes
  pause
  exit /b 1
)

rem no arguments - listen to Yandex Music; otherwise pass arguments as is
if "%~1"=="" (
  "%PY%" app\live.py --process YandexMusic
) else (
  "%PY%" app\live.py %*
)

if errorlevel 1 (
  echo.
  echo [hint] what is playing now:  listen.cmd --list
  pause
)
endlocal
