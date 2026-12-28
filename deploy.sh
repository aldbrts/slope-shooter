#!/bin/sh
# Build the game on the server and restart the service. Usage: ./deploy.sh [--no-restart]
# One-time server setup (see the chat): /opt/slope-server owned by `slope`, and a doas rule letting `slope` run
# `rc-service slope-server restart`.
set -e
HOST=${SLOPE_HOST:-slope@game-server}
PORT=${SLOPE_PORT:-27960}
cd "$(dirname "$0")"

echo "== sync source to $HOST"
rsync -a --exclude '*.png' --exclude '*.flac' --exclude '/slope-shooter' --exclude '*.cfg' --exclude '.git' --exclude '*.o' ./ "$HOST:~/slope-shooter/"

RESTART='&& doas rc-service slope-server restart'
[ "$1" = "--no-restart" ] && RESTART=''
echo "== build and install on the server"
# install under a temporary name, then rename: replacing a running binary in place fails with "Text file busy"
ssh "$HOST" "cd ~/slope-shooter && (make > build.log 2>&1 || { tail -15 build.log; echo 'BUILD FAILED on the server: nothing installed'; exit 1; }) \
  && install -m 755 slope-shooter /opt/slope-server/slope-server.new \
  && mv /opt/slope-server/slope-server.new /opt/slope-server/slope-server $RESTART"

if [ -z "$RESTART" ]; then echo "== installed (not restarted)"; exit 0; fi
echo "== check the server answers"
sleep 2
if [ -x ./slope-shooter ]; then
  ./slope-shooter --test-client "${HOST#*@}" --port "$PORT" --run-seconds 4 | tail -1
fi
