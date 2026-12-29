@echo off
rem Starts a LAN server in its own window and opens the game already joined to it.
cd /d "%~dp0"
start "Slope Shooter LAN server" "%~dp0LAN-Server.bat"
timeout /t 3 /nobreak >nul
start "" "%~dp0slope-shooter.exe" --join 127.0.0.1
