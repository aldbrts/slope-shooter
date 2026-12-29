#!/bin/sh
# Compares the .flac files in this folder with the ones on the game server (by SHA-256) and says what differs. Read-only.
#   ./scripts/check-music.sh            check
#   ./scripts/check-music.sh --fix      also upload missing/different files to the server (never deletes anything there)
# Uses the same host as deploy.sh (SLOPE_HOST, default slope@game-server) and the server's music folder /opt/slope-server/music.
HOST=${SLOPE_HOST:-slope@game-server}; DIR=${SLOPE_MUSIC_DIR:-/opt/slope-server/music}
cd "$(dirname "$0")/.." || exit 1
L=$(mktemp); S=$(mktemp); trap 'rm -f "$L" "$S"' EXIT
sha256sum ./*.flac 2>/dev/null | sed 's|  \./|  |' | sort -k2 > "$L"
ssh "$HOST" "cd '$DIR' && sha256sum *.flac" 2>/dev/null | sort -k2 > "$S" || { echo "could not reach $HOST"; exit 1; }
[ -s "$S" ] || { echo "the server has no .flac files in $DIR"; exit 1; }
bad=0; fix=""
while read -r h n; do
    sh_=$(grep -F "  $n" "$S" | head -1 | cut -d' ' -f1)
    if [ -z "$sh_" ]; then echo "ONLY HERE   $n"; bad=1; fix="$fix\n$n"
    elif [ "$sh_" != "$h" ]; then echo "DIFFERENT   $n (same name, different content)"; bad=1; fix="$fix\n$n"
    else echo "same        $n"; fi
done < "$L"
while read -r h n; do grep -qF "  $n" "$L" || { echo "ONLY ON SERVER  $n"; bad=1; }; done < "$S"
# the same audio under another name still counts as present
[ $bad = 0 ] && echo "OK: every local file is on the server, identical." || echo "Differences found (see above)."
if [ "$1" = "--fix" ] && [ -n "$fix" ]; then
    printf "$fix\n" | sed '/^$/d' | while read -r n; do echo "uploading $n"; rsync -t -- "$n" "$HOST:$DIR/"; done
fi
