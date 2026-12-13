@echo off
rem Servidor aparte (opcional). Normalmente no hace falta: se puede hostear desde el juego con F8.
cd /d "%~dp0"
vimp-server.exe --name "Servidor vimp" --max 8
pause
