@echo off
rem Conecta un jugador falso (bot) a la partida que hosteaste en el juego.
rem Primero: en el juego, F8 -> "Hostear partida (LAN)". Despues abri este archivo.
rem En el chat del juego (T) podes escribir: !seguime  !ven  !caminar  !correr  !manejar  !ropa
cd /d "%~dp0"
vimp-bot.exe --host 127.0.0.1 --name Bot
pause
