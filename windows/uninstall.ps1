# Removes Slope Shooter (what install.ps1 added): shortcuts, the Apps entry, and the program folder.
$ErrorActionPreference = 'SilentlyContinue'
$dest = Join-Path $env:LOCALAPPDATA 'Programs\SlopeShooter'
Remove-Item -Force (Join-Path ([Environment]::GetFolderPath('Desktop')) 'Slope Shooter.lnk')
Remove-Item -Force (Join-Path ([Environment]::GetFolderPath('Programs')) 'Slope Shooter.lnk')
Remove-Item -Force (Join-Path ([Environment]::GetFolderPath('Programs')) 'Slope Shooter - Host LAN game.lnk')
Remove-Item -Recurse -Force 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\SlopeShooter'
Stop-Process -Name 'slope-shooter' -Force
# this script lives inside the folder it deletes, so hand the delete to a tiny cmd that waits a moment
Start-Process -WindowStyle Hidden -FilePath 'cmd.exe' -ArgumentList "/c timeout /t 3 /nobreak >nul & rmdir /s /q `"$dest`""
Write-Host 'Slope Shooter was removed (including your saved settings and any downloaded music).'
