# Installs Slope Shooter for the current user: files, Desktop shortcut, Start menu shortcut, and an uninstall entry. No administrator needed.
$ErrorActionPreference = 'Stop'
$src  = Split-Path -Parent $MyInvocation.MyCommand.Path
$dest = Join-Path $env:LOCALAPPDATA 'Programs\SlopeShooter'
$exe  = Join-Path $dest 'slope-shooter.exe'

if (-not (Test-Path (Join-Path $src 'slope-shooter.exe'))) {
    Write-Host 'Could not find slope-shooter.exe next to this installer. Unzip the whole download first, then run Install.bat again.' -ForegroundColor Red
    exit 1
}
Write-Host "Installing Slope Shooter to $dest ..."
New-Item -ItemType Directory -Force -Path $dest | Out-Null
try {
    Copy-Item -Force (Join-Path $src 'slope-shooter.exe') $dest
    Copy-Item -Force (Join-Path $src 'README.txt') $dest -ErrorAction SilentlyContinue
    Copy-Item -Force (Join-Path $src 'uninstall.ps1') $dest
    foreach ($f in 'LAN-Server.bat', 'LAN-Host.bat') { Copy-Item -Force (Join-Path $src $f) $dest -ErrorAction SilentlyContinue }
    # your settings are never overwritten by a reinstall
    if (-not (Test-Path (Join-Path $dest 'slope-shooter.cfg'))) { Copy-Item (Join-Path $src 'slope-shooter.cfg') $dest -ErrorAction SilentlyContinue }
} catch {
    Write-Host 'Could not copy the files. If Slope Shooter is running, close it and run Install.bat again.' -ForegroundColor Red
    Write-Host $_.Exception.Message
    exit 1
}

# shortcuts (the icon is inside the exe)
$shell = New-Object -ComObject WScript.Shell
function New-Shortcut($path) {
    $s = $shell.CreateShortcut($path)
    $s.TargetPath = $exe
    $s.WorkingDirectory = $dest
    $s.IconLocation = "$exe,0"
    $s.Description = 'Snowboard down an icy slope and one-shot your friends'
    $s.Save()
}
$desktop = [Environment]::GetFolderPath('Desktop')
$start   = [Environment]::GetFolderPath('Programs')
New-Shortcut (Join-Path $desktop 'Slope Shooter.lnk')
New-Shortcut (Join-Path $start 'Slope Shooter.lnk')
# Start menu: host a LAN party game (server + you join it)
$lan = $shell.CreateShortcut((Join-Path $start 'Slope Shooter - Host LAN game.lnk'))
$lan.TargetPath = (Join-Path $dest 'LAN-Host.bat'); $lan.WorkingDirectory = $dest; $lan.IconLocation = "$exe,0"; $lan.Description = 'Start a LAN server and join it'; $lan.Save()

# "Settings > Apps > Installed apps" entry with an Uninstall button
$key = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\SlopeShooter'
New-Item -Force -Path $key | Out-Null
Set-ItemProperty $key DisplayName 'Slope Shooter'
Set-ItemProperty $key DisplayIcon $exe
Set-ItemProperty $key InstallLocation $dest
Set-ItemProperty $key Publisher 'Slope Shooter'
Set-ItemProperty $key UninstallString "powershell -NoProfile -ExecutionPolicy Bypass -File `"$dest\uninstall.ps1`""
Set-ItemProperty $key NoModify 1 -Type DWord
Set-ItemProperty $key NoRepair 1 -Type DWord

Write-Host ''
Write-Host 'Done. Slope Shooter is on your Desktop and in the Start menu.' -ForegroundColor Green
$ans = Read-Host 'Start it now? (Y/N)'
if ($ans -match '^[Yy]') { Start-Process -FilePath $exe -WorkingDirectory $dest }
