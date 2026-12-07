#!/usr/bin/env bash
# One test round on the console, with no SD card swap.
#
#   On the Switch: open the Homebrew Menu in title mode (hold R while starting
#   a game) and press Y: it waits for a program over Wi-Fi.
#   On the Mac:    port/switch/test.sh            (SECONDS_TO_RUN=60 by default)
#
# Builds if anything changed (ccache, -j2), sends rePOP.nro to
# SD:/switch/rePOP/rePOP.nro with nxlink, and saves what the game logs, which
# streams back over Wi-Fi, to logs/switch/<time>.txt. The Mac and the Switch
# must be on the same network. NXLINK_IP=<switch ip> skips the discovery.
set -uo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
export DEVKITPRO="${DEVKITPRO:-/opt/devkitpro}"
export PATH="$DEVKITPRO/tools/bin:$DEVKITPRO/devkitA64/bin:$PATH"
RUN_FOR="${SECONDS_TO_RUN:-60}"

if [ -z "${NO_BUILD:-}" ]; then
    cmake --build "$ROOT/build-switch" --target rePOP_nro -j"${JOBS:-2}" >"$ROOT/build-switch/test-build.log" 2>&1 \
        || { echo "build failed: $ROOT/build-switch/test-build.log"; tail -20 "$ROOT/build-switch/test-build.log"; exit 1; }
fi

mkdir -p "$ROOT/logs/switch"
LOG="$ROOT/logs/switch/$(date +%Y%m%d-%H%M%S).txt"
ADDR=()
[ -n "${NXLINK_IP:-}" ] && ADDR=(-a "$NXLINK_IP")
echo "Sending rePOP.nro (press Y in the Homebrew Menu if it is not waiting yet)..."
echo "Log: $LOG  (stops after ${RUN_FOR}s)"
nxlink ${ADDR[@]+"${ADDR[@]}"} -r 30 -p switch/rePOP/rePOP.nro -s "$ROOT/build-switch/rePOP.nro" >"$LOG" 2>&1 &
PID=$!
for ((i = 0; i < RUN_FOR; i++)); do
    kill -0 "$PID" 2>/dev/null || break
    sleep 1
done
kill "$PID" 2>/dev/null
wait "$PID" 2>/dev/null
echo "Saved $(wc -l <"$LOG" | tr -d ' ') lines to $LOG"
