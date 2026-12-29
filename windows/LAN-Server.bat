@echo off
title Slope Shooter LAN server
cd /d "%~dp0"
echo Starting the LAN server. If Windows asks about the firewall, click "Allow access" (it must be allowed on private networks).
echo Players open Slope Shooter - Multiplayer: it finds this server by itself, or they type one of the addresses below.
echo Close this window to stop the server.
echo.
"%~dp0slope-shooter.exe" --server --lan
echo.
echo The server stopped.
pause
