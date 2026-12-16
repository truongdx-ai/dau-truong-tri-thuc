#!/bin/sh
# Bat server game va cong web cung luc. Ctrl+C de dung ca hai.
# Cach dung: sh web/play.sh [build_dir]
#   GAME_PORT=5500 WEB_PORT=8080 LISTEN=0.0.0.0 sh web/play.sh   (cho may khac trong LAN)
set -eu

BUILD=${1:-build}
GAME_PORT=${GAME_PORT:-5500}
WEB_PORT=${WEB_PORT:-8080}
LISTEN=${LISTEN:-127.0.0.1}

"$BUILD/server" -p "$GAME_PORT" -d data &
SERVER_PID=$!
trap 'kill "$SERVER_PID" 2>/dev/null || true; wait "$SERVER_PID" 2>/dev/null || true' EXIT INT TERM
sleep 0.3
if ! kill -0 "$SERVER_PID" 2>/dev/null; then
    echo "Khong bat duoc server moi o cong $GAME_PORT (co the server da dang chay); dung server hien co."
fi
echo "Mo trinh duyet tai http://localhost:$WEB_PORT  (Ctrl+C de dung)"
python3 web/gateway.py --listen "$LISTEN" --port "$WEB_PORT" --server-port "$GAME_PORT"
