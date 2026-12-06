@echo off
:: PSP Store - PC Companion Service Launcher
:: Double-click this file to start the companion on Windows.

setlocal

:: Locate the directory this script lives in
set "SCRIPT_DIR=%~dp0"
cd /d "%SCRIPT_DIR%"

:: Check for Python
where python >nul 2>&1
if errorlevel 1 (
    where python3 >nul 2>&1
    if errorlevel 1 (
        echo ERROR: Python is not installed or not on your PATH.
        echo Please install Python 3.8+ from https://www.python.org/
        echo and re-run this launcher.
        pause
        exit /b 1
    )
    set "PY=python3"
) else (
    set "PY=python"
)

echo PSP Store PC Companion Service
echo ===============================
echo Starting companion on http://0.0.0.0:8081
echo Press Ctrl+C to stop.
echo.

"%PY%" pspstore_companion.py --port 8081

if errorlevel 1 (
    echo.
    echo The companion exited with an error. See the message above.
    pause
)

endlocal
