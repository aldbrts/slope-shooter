#!/bin/sh
# Builds the pacman package from your CURRENT working copy (no release, no network): ./packaging/arch/build-local.sh
# Result: slope-shooter-<ver>-1-x86_64.pkg.tar.zst in this folder's ../../dist/ ; install it with:  sudo pacman -U dist/slope-shooter-*.pkg.tar.zst
set -e
cd "$(dirname "$0")/../.."
ROOT=$(pwd); VER=0.0.0.local; W=$(mktemp -d)
mkdir -p "$W/slope-shooter-$VER/packaging/arch" "$W/slope-shooter-$VER/third_party"
cp main.c christmas.h updater.h lan.h Makefile README.md "$W/slope-shooter-$VER/"
cp third_party/dr_flac.h "$W/slope-shooter-$VER/third_party/"
cp -r packaging/icons packaging/icon_data.h "$W/slope-shooter-$VER/packaging/"
cp packaging/arch/slope-shooter.desktop packaging/arch/slope-shooter-lan.desktop packaging/arch/slope-shooter-lan "$W/slope-shooter-$VER/packaging/arch/"
tar czf "$W/slope-shooter-$VER.tar.gz" -C "$W" "slope-shooter-$VER"
sed -e "s/^pkgver=.*/pkgver=$VER/" -e "s|^source=.*|source=(\"slope-shooter-$VER.tar.gz\")|" packaging/arch/PKGBUILD > "$W/PKGBUILD"
mkdir -p dist
( cd "$W" && PKGDEST="$ROOT/dist" BUILDDIR="$W/build" makepkg -f --nodeps --nocheck )
rm -rf "$W"
ls -la dist/*.pkg.tar.zst
