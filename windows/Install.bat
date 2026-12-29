@echo off
rem Double-click to install Slope Shooter for your Windows user (no administrator needed).
rem It copies the game to %LOCALAPPDATA%\Programs\SlopeShooter and adds Desktop + Start menu shortcuts and an entry in Settings > Apps.
rem Windows may warn about running a script from the internet: click "More info", then "Run anyway".
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0install.ps1"
echo.
pause
