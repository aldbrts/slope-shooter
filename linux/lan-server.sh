#!/bin/sh
# Host a LAN party game: ./lan-server.sh          (server only; Ctrl+C stops it)
#                        ./lan-server.sh --play   (server, and the game opens and joins it for you)
# Everyone else just opens Slope Shooter -> Multiplayer: it finds this server by itself (or they type the address printed below).
cd "$(dirname "$0")" || exit 1
export LD_LIBRARY_PATH="$PWD/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
BIN=./slope-shooter; [ -x "$BIN" ] || BIN=slope-shooter
echo "Starting the LAN server (UDP port 27960; if you run a firewall, allow 27960 and 27959). Ctrl+C stops it."
if [ "$1" = "--play" ]; then ( sleep 2; exec "$BIN" --join 127.0.0.1 ) & fi
"$BIN" --server --lan
