@echo off
setlocal
cd /d "%~dp0"
powershell.exe -NoLogo -NoProfile -ExecutionPolicy Bypass -File "%~dp0Play.ps1" -Mode Simulator %*
if errorlevel 1 pause
