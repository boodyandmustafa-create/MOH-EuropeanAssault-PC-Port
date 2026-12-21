@echo off
cd /d "%~dp0"
setlocal
set "shell=powershell.exe"
where pwsh.exe >nul 2>&1 && set "shell=pwsh.exe"
"%shell%" -NoProfile -File "%~dp0Start-Simulation.ps1"
if errorlevel 1 pause
