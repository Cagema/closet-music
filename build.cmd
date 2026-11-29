@echo off
rem Local build. ASCII only (cmd parses this file in the console codepage).
chcp 65001 >nul
setlocal
cd /d "%~dp0"

set "PY=.venv\Scripts\python.exe"
set "ICON=%CD%\assets\icon.ico"
set "CSC=C:\Windows\Microsoft.NET\Framework64\v4.0.30319\csc.exe"
if not exist "%PY%" (
  echo [error] .venv not found. Create it first:
  echo   python -m venv .venv
  echo   .venv\Scripts\python.exe -m pip install pyaudiowpatch pycaw psutil comtypes pyinstaller pillow
  pause
  exit /b 1
)

rem --- 0. native tools (rebuild when the toolchains are present) ---
if exist "%CSC%" (
  "%CSC%" /nologo /target:exe /platform:x64 /out:native\capture.exe native\CaptureStream.cs
  "%CSC%" /nologo /target:exe /platform:x64 /out:native\route.exe native\RouteAudio.cs
)
if exist "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" (
  call native\hook\build_dsp_dll.cmd
) else (
  echo [warn] Visual Studio 2022 not found - using existing native\closet_dsp.dll
)

"%PY%" -m pip install --quiet --upgrade pyinstaller
if errorlevel 1 goto :fail

rem --- 1. folder build (used by the installer) ---
"%PY%" -m PyInstaller --noconfirm --windowed --onedir --name ClosetMusic ^
  --icon "%ICON%" --distpath dist --workpath build --specpath build ^
  --add-binary "%CD%\native\capture.exe;native" --add-binary "%CD%\native\route.exe;native" ^
  --add-binary "%CD%\native\closet_dsp.dll;native" ^
  --collect-all pyaudiowpatch ^
  --collect-all pycaw ^
  --exclude-module numpy --exclude-module scipy --exclude-module soundfile ^
  --exclude-module sounddevice --exclude-module PIL ^
  app\closet_gui.py
if errorlevel 1 goto :fail

rem --- 2. single-file build (downloadable app + self-update) ---
"%PY%" -m PyInstaller --noconfirm --onefile --windowed --name ClosetMusic ^
  --icon "%ICON%" --distpath dist_onefile --workpath build_onefile --specpath build_onefile ^
  --add-binary "%CD%\native\capture.exe;native" --add-binary "%CD%\native\route.exe;native" ^
  --add-binary "%CD%\native\closet_dsp.dll;native" ^
  --collect-all pyaudiowpatch ^
  --collect-all pycaw ^
  --exclude-module numpy --exclude-module scipy --exclude-module soundfile ^
  --exclude-module sounddevice --exclude-module PIL ^
  app\closet_gui.py
if errorlevel 1 goto :fail

copy /y README.md "dist\ClosetMusic\README.txt" >nul
if not exist "dist\ClosetMusic\sample" mkdir "dist\ClosetMusic\sample"
"%PY%" app\make_demo.py "dist\ClosetMusic\sample\demo_loop.wav"
copy /y "demo\src\cole_porter.ogg" "dist\ClosetMusic\sample\cole_porter.ogg" >nul
copy /y "demo\ATTRIBUTION.md" "dist\ClosetMusic\sample\ATTRIBUTION.md" >nul

rem --- 3. installer, if Inno Setup 6 is present ---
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

rem --- 4. checksum for the single-file build ---
powershell -NoProfile -Command "$exe='dist_onefile\ClosetMusic.exe'; if (!(Test-Path $exe)) { exit 1 }; $h=(Get-FileHash $exe -Algorithm SHA256).Hash.ToLower(); \"$h  ClosetMusic.exe\" | Out-File -Encoding ascii 'dist_onefile\ClosetMusic.exe.sha256'; Write-Host \"sha256: $h\""

echo.
echo Done:
echo   dist_onefile\ClosetMusic.exe        (one file, ready to share)
echo   dist\ClosetMusic\ClosetMusic.exe    (folder build)
echo   dist\ClosetMusicSetup.exe           (if Inno Setup installed)
goto :eof

:fail
echo.
echo Build failed.
pause
exit /b 1
