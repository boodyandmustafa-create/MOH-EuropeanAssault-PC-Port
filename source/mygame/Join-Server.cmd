@echo off
setlocal EnableDelayedExpansion
cd /d "%~dp0"
set "server=%~1"
if not defined server set /p "server=Server IPv4 address [127.0.0.1]: "
if not defined server set "server=127.0.0.1"
set "MOHEA_NET=server:!server!"
echo Waiting for the server to fill. Keep this window open.
MOHEuropeanAssault.exe
if errorlevel 1 pause
