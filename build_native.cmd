@echo off
setlocal
cd /d "%~dp0"

call native\closet_native\build.cmd
if errorlevel 1 exit /b 1

if not exist "dist_native" mkdir "dist_native"
copy /y "native\closet_native.exe" "dist_native\ClosetMusic.exe" >nul
if errorlevel 1 exit /b 1

powershell -NoProfile -Command "$exe='dist_native\ClosetMusic.exe'; $h=(Get-FileHash $exe -Algorithm SHA256).Hash.ToLower(); \"$h  ClosetMusic.exe\" | Out-File -Encoding ascii 'dist_native\ClosetMusic.exe.sha256'; Write-Host \"sha256: $h\""

echo.
echo Done:
echo   dist_native\ClosetMusic.exe   (native C++, no Python/.NET runtime)
exit /b 0
