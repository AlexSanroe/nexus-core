@echo off
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0Upgrade-RUNEX.ps1" %*
pause
