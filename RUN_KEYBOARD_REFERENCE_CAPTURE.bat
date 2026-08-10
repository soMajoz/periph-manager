@echo off
setlocal

net session >nul 2>&1
if not "%errorlevel%"=="0" (
    powershell.exe -NoProfile -ExecutionPolicy Bypass -Command "Start-Process -FilePath '%~f0' -Verb RunAs"
    exit /b
)

powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\CAPTURE_KEYBOARD_REFERENCE.ps1"
if not "%errorlevel%"=="0" (
    echo.
    echo Capture did not complete. Read the error above.
)
echo.
pause
