@echo off
cd /d "%~dp0"
python tools\launch_two_instances.py %*
pause
