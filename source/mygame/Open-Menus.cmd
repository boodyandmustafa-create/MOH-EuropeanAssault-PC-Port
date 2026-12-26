@echo off
setlocal
cd /d "%~dp0"
set "MOHEA_NET="
start "" /D "host" "%CD%\host\MOHEuropeanAssault.exe"
start "" /D "join" "%CD%\join\MOHEuropeanAssault.exe"
