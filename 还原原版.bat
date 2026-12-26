@echo off
chcp 65001 >nul
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\patch.ps1" -Action uninstall -GameDir "%~1"
echo.
pause
