#!/bin/sh
# Builds slope-shooter-linux-x64.tar.gz: the game + the raylib/enet shared libraries they need, so a friend on
# another Arch-based distro (CachyOS...) doesn't have to install or compile anything. Run via `make linux`.
set -e
cd "$(dirname "$0")/.."
OUT=SlopeShooter
D=$(mktemp -d)
mkdir -p "$D/$OUT/lib"
RP='-Wl,-rpath,$ORIGIN/lib'
gcc -O2 -Wall -Wextra -Wno-unused-parameter ${GAME_VERSION:+-DGAME_VERSION=\"$GAME_VERSION\"} main.c -o "$D/$OUT/slope-shooter" -lraylib -lenet -lm "$RP"
# copy the actual libraries the binary resolves (follow symlinks, keep the soname as file name)
for so in libraylib libenet; do
    p=$(ldd "$D/$OUT/slope-shooter" | awk -v s="$so" '$1 ~ s {print $3}')
    [ -n "$p" ] || { echo "cannot find $so"; exit 1; }
    cp -L "$p" "$D/$OUT/lib/$(basename "$p")"
done
strip "$D/$OUT/slope-shooter"
printf '#!/bin/sh\ncd "$(dirname "$0")"\nexec ./slope-shooter "$@"\n' > "$D/$OUT/play.sh"
chmod +x "$D/$OUT/play.sh"
cp linux/README.txt "$D/$OUT/README.txt"
cp linux/lan-server.sh "$D/$OUT/lan-server.sh"; cp linux/install-desktop.sh "$D/$OUT/install-desktop.sh"; cp packaging/icons/slope-shooter-256.png "$D/$OUT/slope-shooter.png"      # (menu entry + icon, see README)
CFG=windows/slope-shooter.cfg; { [ -f "$CFG" ] && [ -z "$SLOPE_PUBLIC" ]; } || CFG=windows/slope-shooter.cfg.example   # SLOPE_PUBLIC=1: ship a blank server address
cp "$CFG" "$D/$OUT/slope-shooter.cfg"
tar czf slope-shooter-linux-x64.tar.gz -C "$D" "$OUT"
rm -rf "$D"
echo "wrote slope-shooter-linux-x64.tar.gz"
