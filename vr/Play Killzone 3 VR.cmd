@echo off
setlocal EnableExtensions DisableDelayedExpansion
title Killzone 3 - OpenXR
set "player=%~dp0K3VR\Play.ps1"
if not exist "%player%" (
    echo Keep the K3VR folder next to this launcher.
    pause
    exit /b 1
)
if not "%~1"=="" goto arguments
echo.
echo   KILLZONE 3  /  OPENXR
echo.
echo   1   Simulator        Laptop preview without a headset
echo   2   Headset          Start here with a connected OpenXR headset
echo   3   RTX 5090         4K per eye, 100 fps target
echo   Q   Quit
echo.
echo   Press F7 during play to recenter. Keep this window open.
echo.
choice /c 123Q /n /m "  Choose 1, 2, 3 or Q: "
if errorlevel 4 exit /b 0
if errorlevel 3 (set "mode=5090") else if errorlevel 2 (set "mode=Headset") else if errorlevel 1 (set "mode=Simulator") else exit /b 1
powershell.exe -NoLogo -NoProfile -ExecutionPolicy Bypass -File "%player%" -Mode %mode%
goto result
:arguments
powershell.exe -NoLogo -NoProfile -ExecutionPolicy Bypass -File "%player%" %*
:result
set "status=%errorlevel%"
if not "%status%"=="0" (
    echo.
    echo Check the message above and the logs in K3VR\Local.
    pause
)
exit /b %status%
