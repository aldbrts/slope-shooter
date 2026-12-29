#!/bin/sh
# Adds Slope Shooter to your application menu (just for your user, no root): ./install-desktop.sh   (remove: ./install-desktop.sh --remove)
D=$(cd "$(dirname "$0")" && pwd)
APPS="${XDG_DATA_HOME:-$HOME/.local/share}/applications"; ICON="${XDG_DATA_HOME:-$HOME/.local/share}/icons/hicolor/256x256/apps"
if [ "$1" = "--remove" ]; then rm -f "$APPS/slope-shooter.desktop" "$APPS/slope-shooter-lan.desktop" "$ICON/slope-shooter.png"; echo "removed the menu entry"; exit 0; fi
mkdir -p "$APPS" "$ICON"
cp "$D/slope-shooter.png" "$ICON/slope-shooter.png"
cat > "$APPS/slope-shooter.desktop" <<EOT
[Desktop Entry]
Type=Application
Name=Slope Shooter
Comment=Snowboard down an icy slope and one-shot your friends with a railgun
Exec="$D/play.sh"
Path=$D
Icon=slope-shooter
Terminal=false
Categories=Game;ActionGame;
StartupWMClass=SLOPE SHOOTER
EOT
cat > "$APPS/slope-shooter-lan.desktop" <<EOT
[Desktop Entry]
Type=Application
Name=Slope Shooter - Host LAN game
Comment=Start a LAN server and join it
Exec="$D/lan-server.sh" --play
Path=$D
Icon=slope-shooter
Terminal=true
Categories=Game;ActionGame;
EOT
command -v update-desktop-database >/dev/null 2>&1 && update-desktop-database "$APPS" >/dev/null 2>&1
echo "Added Slope Shooter to your application menu (it points at $D, so don't move that folder; run this again if you do)."
