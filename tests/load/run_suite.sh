#!/bin/sh
# Chay cac kich ban chiu tai L1-L5 voi server rieng va thu muc du lieu tam.
# Cach dung: sh tests/load/run_suite.sh [--quick] [build_dir]
#   --quick  chi chay L2, L4, L5 voi so lan nho (dung trong make test).
set -eu

QUICK=0
if [ "${1:-}" = "--quick" ]; then
    QUICK=1
    shift
fi
BUILD=${1:-build}
PORT=${PORT:-$((20000 + $$ % 20000))}
SERVER_PID=""
FAILED=""
DATA=$(mktemp -d)
GAME_DATA=$(mktemp -d)

cleanup() {
    stop_server
    rm -rf -- "$DATA" "$GAME_DATA"
}

stop_server() {
    if [ -n "$SERVER_PID" ]; then
        kill -TERM "$SERVER_PID" 2>/dev/null || true
        wait "$SERVER_PID" || true
        SERVER_PID=""
    fi
}

start_server() {
    "$BUILD/server" -p "$PORT" -d "$1" >/dev/null 2>&1 &
    SERVER_PID=$!
    tries=0
    until "$BUILD/loadtest" -m overflow -c 1 -p "$PORT" >/dev/null 2>&1; do
        tries=$((tries + 1))
        if [ "$tries" -ge 50 ]; then
            echo "Server did not start on port $PORT" >&2
            exit 1
        fi
        sleep 0.1
    done
}

run() {
    title=$1
    shift
    echo "== $title"
    if ! "$BUILD/loadtest" -p "$PORT" -P "$SERVER_PID" "$@"; then
        FAILED="$FAILED
  $title"
    fi
}

finish() {
    if [ -n "$FAILED" ]; then
        echo "Failed scenarios:$FAILED" >&2
        exit 1
    fi
    echo "All load scenarios passed"
    exit 0
}

trap cleanup EXIT INT TERM
cp data/questions.txt "$DATA/questions.txt"
head -n 5 data/questions.txt >"$GAME_DATA/questions.txt"

start_server "$DATA"
if [ "$QUICK" -eq 1 ]; then
    run "L2 overflow" -m overflow -c 110
    run "L4 churn" -m churn -n 500
    run "L5 bad input" -m bad -n 2
    finish
fi

run "L1a PING 10x1000" -m ping -c 10 -n 1000 -u ping
run "L1a PING 100x50" -m ping -c 100 -n 50 -u ping
run "L1a PING 100x200" -m ping -c 100 -n 200 -u ping
run "L1a PING 100x1000 (soak)" -m ping -c 100 -n 1000 -u ping
run "L1b REGISTER/LOGIN/JOIN 100" -m join -c 100 -u join
run "L2 overflow 150" -m overflow -c 150
run "L4 churn 5000" -m churn -n 5000
run "L5 bad input x100" -m bad -n 100
stop_server

start_server "$GAME_DATA"
run "L3 full game 100 players" -m game -c 100 -q "$GAME_DATA/questions.txt" -u game
finish
