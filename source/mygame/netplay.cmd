@echo off
setlocal
cd /d "%~dp0"
if "%~1"=="" (
  echo Usage: netplay.cmd host  OR  netplay.cmd 192.168.1.10
  exit /b 1
)
set "MOHEA_NET=%~1"
if not exist game\default.xbe (
  echo Missing game\default.xbe
  exit /b 1
)
if not exist MOHEuropeanAssault.exe (
  echo Missing MOHEuropeanAssault.exe built with netplay
  exit /b 1
)
MOHEuropeanAssault.exe >play_log.txt 2>&1
exit /b %errorlevel%
