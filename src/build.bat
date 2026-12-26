@echo off
setlocal

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
set "VCVARS="

if exist "%VSWHERE%" (
    for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do (
        if exist "%%i\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%%i\VC\Auxiliary\Build\vcvars64.bat"
    )
)

if "%VCVARS%"=="" (
    echo [ERROR] Could not find Visual Studio x64 C++ Build Tools ^(vcvars64.bat^).
    exit /b 1
)

call "%VCVARS%" >nul
if not exist "%~dp0..\patch" mkdir "%~dp0..\patch"

cl /nologo /O2 /EHsc /W3 /LD "%~dp0esa_zh.cpp" /Fe:"%~dp0..\patch\version.dll" /Fo:"%~dp0esa_zh.obj" /link /DEF:"%~dp0version.def" /IMPLIB:"%~dp0version.lib" user32.lib gdi32.lib

if errorlevel 1 (
    echo [ERROR] Build failed.
    exit /b 1
)

del /q "%~dp0esa_zh.obj" "%~dp0version.lib" "%~dp0version.exp" 2>nul
echo [OK] Built ..\patch\version.dll successfully.
endlocal
