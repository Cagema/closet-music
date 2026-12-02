@echo off
setlocal
cd /d "%~dp0"

for /f "usebackq tokens=*" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSINSTALL=%%i"
if not defined VSINSTALL (
  echo Visual Studio C++ tools not found.
  exit /b 1
)
call "%VSINSTALL%\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 exit /b 1

rem CLI diagnostic build
cl /nologo /utf-8 /std:c++17 /EHsc /O2 /MT /DUNICODE /D_UNICODE ^
  /D_WIN32_WINNT=0x0A00 /DWINVER=0x0A00 /DNTDDI_VERSION=0x0A00000A /DNOMINMAX ^
  /DCLOSET_CLI /I"%~dp0..\hook" ^
  "%~dp0main.cpp" "%~dp0audio.cpp" "%~dp0sessions.cpp" "%~dp0updater.cpp" ^
  /Fe:"%~dp0..\closet_native_cli.exe" ^
  /link ole32.lib oleaut32.lib uuid.lib mmdevapi.lib avrt.lib propsys.lib ^
  winhttp.lib bcrypt.lib runtimeobject.lib ^
  gdi32.lib user32.lib shell32.lib advapi32.lib
if errorlevel 1 exit /b 1

rem GUI build (single native app)
rc /nologo /fo "%~dp0resource.res" "%~dp0resource.rc"
if errorlevel 1 exit /b 1
cl /nologo /utf-8 /std:c++17 /EHsc /O2 /MT /DUNICODE /D_UNICODE ^
  /D_WIN32_WINNT=0x0A00 /DWINVER=0x0A00 /DNTDDI_VERSION=0x0A00000A /DNOMINMAX ^
  /I"%~dp0..\hook" ^
  "%~dp0main.cpp" "%~dp0gui.cpp" "%~dp0audio.cpp" "%~dp0sessions.cpp" ^
  "%~dp0updater.cpp" "%~dp0resource.res" ^
  /Fe:"%~dp0..\closet_native.exe" ^
  /link ole32.lib oleaut32.lib uuid.lib mmdevapi.lib avrt.lib propsys.lib ^
  winhttp.lib bcrypt.lib runtimeobject.lib ^
  dwmapi.lib gdi32.lib user32.lib shell32.lib advapi32.lib /SUBSYSTEM:WINDOWS
if errorlevel 1 exit /b 1

del /q "%~dp0*.obj" "%~dp0resource.res" 2>nul
echo Built native\closet_native.exe (GUI) and native\closet_native_cli.exe (diagnostics)
exit /b 0
