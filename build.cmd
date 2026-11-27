@echo off
rem Local build: exe + zip in dist\. ASCII only (cmd parses in console codepage).
chcp 65001 >nul
setlocal
cd /d "%~dp0"

set "PY=.venv\Scripts\python.exe"
if not exist "%PY%" (
  echo [error] .venv not found. Create it first:
  echo   python -m venv .venv
  echo   .venv\Scripts\python.exe -m pip install numpy scipy soundfile sounddevice pyaudiowpatch pillow pyinstaller
  pause
  exit /b 1
)

"%PY%" -m pip install --quiet --upgrade pyinstaller
if errorlevel 1 goto :fail

"%PY%" -m PyInstaller --noconfirm --windowed --onedir --name ClosetMusic ^
  --icon assets\icon.ico ^
  --distpath dist --workpath build --specpath build ^
  --collect-all soundfile --collect-all sounddevice --collect-all pyaudiowpatch ^
  app\closet_gui.py
if errorlevel 1 goto :fail

copy /y README.md "dist\ClosetMusic\README.txt" >nul
if not exist "dist\ClosetMusic\sample" mkdir "dist\ClosetMusic\sample"
"%PY%" app\make_demo.py "dist\ClosetMusic\sample\demo_loop.wav"
copy /y "demo\src\cole_porter.ogg" "dist\ClosetMusic\sample\cole_porter.ogg" >nul
copy /y "demo\ATTRIBUTION.md" "dist\ClosetMusic\sample\ATTRIBUTION.md" >nul

powershell -NoProfile -Command "if (Test-Path ClosetMusic-win64.zip) { Remove-Item ClosetMusic-win64.zip }; Compress-Archive -Path 'dist\ClosetMusic' -DestinationPath 'ClosetMusic-win64.zip'"

rem Установщик — если установлен Inno Setup 6
set "ISCC=C:\Program Files (x86)\Inno Setup 6\ISCC.exe"
if not exist "%ISCC%" set "ISCC=C:\Program Files\Inno Setup 6\ISCC.exe"
if exist "%ISCC%" (
  for /f "tokens=2 delims== " %%v in ('findstr /b "__version__" app\version.py') do set "VER=%%~v"
  set "VER=%VER:"=%"
  "%ISCC%" /DAppVersion=%VER% installer\closet.iss
  echo Installer: dist\ClosetMusicSetup.exe
) else (
  echo Inno Setup 6 not found - installer skipped.
)

echo.
echo Done: dist\ClosetMusic\ClosetMusic.exe and ClosetMusic-win64.zip
goto :eof

:fail
echo.
echo Build failed.
pause
exit /b 1
