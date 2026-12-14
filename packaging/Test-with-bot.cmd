@echo off
rem Connects a fake player (bot) to the game you are hosting.
rem First, in the game: F8 -> "Host a game (LAN)". Then open this file.
rem In the game chat (T): !follow  !come  !walk  !run  !drive  !outfit
rem (in Spanish too: !seguime  !ven  !caminar  !correr  !manejar  !ropa)
cd /d "%~dp0"
vimp-bot.exe --host 127.0.0.1 --name Bot
pause
