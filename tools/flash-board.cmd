@echo off
rem Writes the firmware in this folder to the board, then starts the tray app.
rem Part of the release zip; needs nothing installed.
setlocal
title HIDWarp: set up the board
set "HERE=%~dp0"
if not exist "%HERE%hidwarp.exe" (
    echo Please unzip the whole folder first, then run this file again.
    pause
    exit /b 1
)
rem the tray app holds the board's port
set "WAS_RUNNING="
"%SystemRoot%\System32\tasklist.exe" /fi "imagename eq hidwarp-tray.exe" | "%SystemRoot%\System32\find.exe" /i "hidwarp-tray.exe" >nul && set "WAS_RUNNING=1"
if defined WAS_RUNNING "%HERE%hidwarp-tray.exe" --exit

"%HERE%hidwarp.exe" flash %*
if errorlevel 1 (
    echo.
    echo Not finished, see the message above. You can run this file again.
    if defined WAS_RUNNING start "" "%HERE%hidwarp-tray.exe"
    pause
    exit /b 1
)
echo.
echo Starting the tray app: look for the key icon next to the clock.
echo To connect a phone or computer, right-click the icon and choose "Pair a host".
start "" "%HERE%hidwarp-tray.exe"
pause
