@echo off
setlocal
cd /d "%~dp0"
if exist "launcher\fc3_coop_launcher.py" (
    python "launcher\fc3_coop_launcher.py" %*
) else (
    echo [ERROR] launcher\fc3_coop_launcher.py not found!
    pause
    exit /b 1
)
