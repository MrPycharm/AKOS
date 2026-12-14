#!/usr/bin/env bash
set -e

N=${1:-4}
STRATEGY=${2:-random}
SEED=${3:-42}
MAX_PAR=${4:-2}
DELAY=${5:-200}

PORT=9500
SRV_IP=127.0.0.1

./server "$PORT" "$N" "$MAX_PAR" "$SEED" 3000 &
SRV_PID=$!
sleep 0.4

./observer "$SRV_IP" "$PORT" 1 0 &
OBS_PID=$!

NAMES=(Alice Bob Cadrol D.VA Eriniega Frank Spike Shelly Ivan Jupiter Banana Octopus)
CLIENT_PIDS=()
for i in $(seq 1 "$N"); do
    name=${NAMES[$((i-1))]:-player$i}
    ./client "$SRV_IP" "$PORT" "$i" "$name" "$STRATEGY" "$DELAY" &
    CLIENT_PIDS+=($!)
done

wait "$SRV_PID" || true
sleep 0.3
kill "${CLIENT_PIDS[@]}" "$OBS_PID" 2>/dev/null || true
wait 2>/dev/null || true