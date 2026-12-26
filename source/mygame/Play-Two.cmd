@echo off
cd /d "%~dp0"
start "Host" /D "host" cmd /c netplay.cmd host
timeout /t 2 /nobreak >nul
start "Join" /D "join" cmd /c netplay.cmd 127.0.0.1
