@echo off
setlocal
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 exit /b 1
cl /nologo /std:c++17 /EHsc /O2 /LD "%~dp0dsp_c_api.cpp" /Fe:"%~dp0..\closet_dsp.dll" /Fo:"%~dp0dsp_c_api.obj"
if errorlevel 1 exit /b 1
del /q "%~dp0dsp_c_api.obj" "%~dp0..\closet_dsp.exp" "%~dp0..\closet_dsp.lib" 2>nul
echo Built native\closet_dsp.dll
