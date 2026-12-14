@echo off
rem Separate server (optional). Usually not needed: you can host from the game with F8.
cd /d "%~dp0"
vimp-server.exe --name "vimp server" --max 8
pause
