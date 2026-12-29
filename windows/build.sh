#!/bin/sh
# Cross-compile the game for Windows (64-bit) with Zig and pack slope-shooter-win64.zip. Usage: windows/build.sh [setup]
#   setup  only fetch the toolchain / sources (checks the Zig download against its published checksum)
# Tools live OUTSIDE the repo (default ~/.local/share/slope-shooter-win, override with WIN_TOOLS) so they survive reboots
# and never get committed. Nothing here touches git.
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
T=${WIN_TOOLS:-$HOME/.local/share/slope-shooter-win}
ZIGV=0.17.1; ZIGSHA=3581863e3cbcfd0fce0efc682ce7e9e93da96668a977791d356a26d2a7e9b17a
RAYV=6.2; ENETV=1.3.18
RAYSHA=df7a13129b1bec9e73a6962efff170beba310ee6eab8f94cd000b7316b4db5ee; ENETSHA=28603c895f9ed24a846478180ee72c7376b39b4bb1287b73877e5eae7d96b0dd
mkdir -p "$T/dl" "$T/obj"

fetch() {   # fetch URL FILE
  [ -s "$2" ] || { echo "== downloading $1"; curl -fL --retry 5 -C - -o "$2" "$1"; }
}
if [ ! -x "$T/zig/zig" ]; then
  fetch "https://ziglang.org/download/$ZIGV/zig-x86_64-linux-$ZIGV.tar.xz" "$T/dl/zig-$ZIGV.tar.xz"
  echo "$ZIGSHA  $T/dl/zig-$ZIGV.tar.xz" | sha256sum -c - || { echo "Zig checksum mismatch: deleting the download"; rm -f "$T/dl/zig-$ZIGV.tar.xz"; exit 1; }
  mkdir -p "$T/zig" && tar -xf "$T/dl/zig-$ZIGV.tar.xz" -C "$T/zig" --strip-components=1
fi
if [ ! -d "$T/raylib/src" ]; then
  fetch "https://github.com/raysan5/raylib/archive/refs/tags/$RAYV.tar.gz" "$T/dl/raylib-$RAYV.tgz"
  echo "$RAYSHA  $T/dl/raylib-$RAYV.tgz" | sha256sum -c - || { rm -f "$T/dl/raylib-$RAYV.tgz"; echo "raylib checksum mismatch"; exit 1; }
  mkdir -p "$T/raylib" && tar -xzf "$T/dl/raylib-$RAYV.tgz" -C "$T/raylib" --strip-components=1
fi
if [ ! -d "$T/enet/include" ]; then
  fetch "https://github.com/lsalzman/enet/archive/refs/tags/v$ENETV.tar.gz" "$T/dl/enet-$ENETV.tgz"
  echo "$ENETSHA  $T/dl/enet-$ENETV.tgz" | sha256sum -c - || { rm -f "$T/dl/enet-$ENETV.tgz"; echo "enet checksum mismatch"; exit 1; }
  mkdir -p "$T/enet" && tar -xzf "$T/dl/enet-$ENETV.tgz" -C "$T/enet" --strip-components=1
fi
[ "$1" = setup ] && { echo "== toolchain ready in $T"; exit 0; }

ZIG="$T/zig/zig"; TARGET="-target x86_64-windows-gnu"
# libraries are compiled once and cached in $T/obj
for f in rcore rshapes rtextures rtext rmodels raudio utils rglfw; do
  [ -f "$T/raylib/src/$f.c" ] || continue      # (not every raylib version has every file)
  [ -f "$T/obj/$f.o" ] || { echo "== raylib $f"; "$ZIG" cc $TARGET -O2 -w -DPLATFORM_DESKTOP_GLFW -DGRAPHICS_API_OPENGL_33 -I "$T/raylib/src" -I "$T/raylib/src/external/glfw/include" -I "$T/raylib/src/external/glfw/deps/mingw" -c "$T/raylib/src/$f.c" -o "$T/obj/$f.o"; }
done
for f in callbacks compress host list packet peer protocol win32; do
  [ -f "$T/obj/enet_$f.o" ] || { echo "== enet $f"; "$ZIG" cc $TARGET -O2 -w -I "$T/enet/include" -c "$T/enet/$f.c" -o "$T/obj/enet_$f.o"; }
done
echo "== game"
EXE=slope-shooter; DIR=SlopeShooter; ZIPN=slope-shooter-win64.zip
"$ZIG" cc $TARGET -O2 -w ${GAME_VERSION:+-DGAME_VERSION=\"$GAME_VERSION\"} -DPLATFORM_DESKTOP_GLFW -I "$T/raylib/src" -I "$T/enet/include" -c "$ROOT/main.c" -o "$T/obj/game.o"
"$ZIG" rc "$ROOT/windows/slope-shooter.rc" "$T/obj/slope-shooter.res"                     # the program icon (windows/slope-shooter.rc)
"$ZIG" cc $TARGET -O2 "$T"/obj/*.o "$T/obj/slope-shooter.res" -static -Wl,--subsystem,windows -lopengl32 -lgdi32 -lwinmm -lws2_32 -lshell32 -o "$T/$EXE.exe"
rm -f "$T/obj/game.o"

echo "== package"
# default server address for the shipped cfg: your private windows/slope-shooter.cfg (git-ignored), else the public example
CFG="$ROOT/windows/slope-shooter.cfg"; { [ -f "$CFG" ] && [ -z "$SLOPE_PUBLIC" ]; } || CFG="$ROOT/windows/slope-shooter.cfg.example"   # SLOPE_PUBLIC=1: ship a blank server address
PKG=$(mktemp -d); mkdir "$PKG/$DIR"
cp "$T/$EXE.exe" "$ROOT/windows/README.txt" "$ROOT/windows/Install.bat" "$ROOT/windows/LAN-Server.bat" "$ROOT/windows/LAN-Host.bat" "$ROOT/windows/install.ps1" "$ROOT/windows/uninstall.ps1" "$PKG/$DIR/"
cp "$CFG" "$PKG/$DIR/slope-shooter.cfg"
OUT="$ROOT/$ZIPN"; NEW="$OUT.new"; rm -f "$NEW"
python3 -I - "$PKG" "$NEW" <<'PY'
import sys, zipfile, os
src, out = sys.argv[1], sys.argv[2]
with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
    for root, _, fs in os.walk(src):
        for f in sorted(fs):
            p = os.path.join(root, f); z.write(p, os.path.relpath(p, src))
PY
rm -rf "$PKG"
# only replace the zip if the new one really contains the exe
python3 -I -c "import sys,zipfile; n=zipfile.ZipFile(sys.argv[1]).namelist(); sys.exit(0 if sys.argv[2] in n else 1)" "$NEW" "$DIR/$EXE.exe" && mv "$NEW" "$OUT" || { echo "packaging failed; kept the old zip"; exit 1; }
ls -la "$OUT"
