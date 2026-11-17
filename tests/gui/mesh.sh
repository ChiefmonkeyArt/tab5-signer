#!/usr/bin/env bash
# Mesh GUI flow with a pretend Meshtastic radio: set the radio address, get
# "hello mesh", send a message, get the echo, open the radio list.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
WORK=$(mktemp -d)
PORT=${PORT:-4498}
OUT=${OUT:-$WORK/shots}; mkdir -p "$OUT"
export DISPLAY=:${XNUM:-95}
trap 'kill $(jobs -p) 2>/dev/null || true' EXIT
node "$ROOT/tests/e2e/mesh_node.mjs" $PORT >"$WORK/node.log" 2>&1 &
Xvfb $DISPLAY -screen 0 1000x1000x24 >/dev/null 2>&1 &
sleep 1
SDL_RENDER_DRIVER=software "$ROOT/build/sim/t5sim" --data "$WORK/data" >"$OUT/sim.log" 2>&1 &
sleep 1.5
xdotool search --sync --name "Torii Companion" windowmove 0 0
sleep 0.5
tap() { xdotool mousemove $(($1 * 5 / 8)) $(($2 * 5 / 8)) click 1; sleep "${3:-0.8}"; }
shot() { import -window root -crop 450x800+0+0 "$OUT/$1.png"; }
KEYS=(360:1134 140:664 360:664 580:664 140:820 360:820 580:820 140:976 360:976 580:976)
pin() { for d in $(echo "$1" | grep -o .); do IFS=: read -r x y <<<"${KEYS[$d]}"; tap $x $y 0.15; done; }
tap 360 750; pin 480715; tap 580 1134 1; pin 480715; tap 580 1134 2
tap 360 520 1                 # Mesh
tap 360 ${TA_Y:-300}
xdotool type --delay 30 "127.0.0.1:$PORT"
sleep 0.3
shot setup
xdotool key Return
sleep 2.5
shot chat_hello
tap 300 1220                  # message box -> keyboard
xdotool type --delay 40 "Stall 4 has fresh bread"
sleep 0.4
shot typing
xdotool key Return
sleep 1.5
shot chat
tap 651 56 1                  # radio list
shot radio
cat "$WORK/node.log"
grep -q "GOT Stall 4 has fresh bread" "$WORK/node.log" && echo "MESH GUI FLOW RAN (screenshots in $OUT)"
