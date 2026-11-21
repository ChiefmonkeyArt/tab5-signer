#!/usr/bin/env bash
# Group chat GUI flow: make a group with two nostr-tools users (Carol and Dave),
# name it, send to it, and get both replies in the same room.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
WORK=$(mktemp -d)
PORT=${PORT:-7793}
OUT=${OUT:-$WORK/shots}; mkdir -p "$OUT"
export DISPLAY=:${XNUM:-97}
trap 'kill $(jobs -p) 2>/dev/null || true' EXIT
cd "$ROOT/tests/e2e"
AUTH=1 node relay.mjs $PORT >"$WORK/relay.log" 2>&1 &
sleep 0.5
for p in carol dave; do
  NAME=${p^} node dm_peer.mjs ws://127.0.0.1:$PORT any >"$WORK/$p.log" 2>&1 &
done
for p in carol dave; do
  for i in $(seq 50); do grep -q '^NPUB' "$WORK/$p.log" && break; sleep 0.1; done
  grep '^NPUB' "$WORK/$p.log" | cut -d' ' -f2 | tr -d '\n' >"$WORK/$p.npub"
done
Xvfb $DISPLAY -screen 0 1000x1000x24 >/dev/null 2>&1 &
sleep 1
SDL_RENDER_DRIVER=software "$ROOT/build/sim/t5sim" --data "$WORK/data" --relay ws://127.0.0.1:$PORT >"$OUT/sim.log" 2>&1 &
sleep 1.5
xdotool search --sync --name "Torii Companion" windowmove 0 0
sleep 0.5
tap() { xdotool mousemove $(($1 * 5 / 8)) $(($2 * 5 / 8)) click 1; sleep "${3:-0.8}"; }
shot() { import -window root -crop 450x800+0+0 "$OUT/$1.png"; }
KEYS=(360:1134 140:664 360:664 580:664 140:820 360:820 580:820 140:976 360:976 580:976)
pin() { for d in $(echo "$1" | grep -o .); do IFS=: read -r x y <<<"${KEYS[$d]}"; tap $x $y 0.15; done; }
tap 360 750; pin 480715; tap 580 1134 1; pin 480715; tap 580 1134 2
tap 568 245 1.5              # Messages
tap 651 56                   # +
shot new
tap 360 315                  # Group
shot group_empty
add_qr() {
  tap 360 288                # Add by QR
  xclip -selection clipboard -loops 1 <"$WORK/$1.npub" &
  sleep 0.3
  tap 360 639; tap 360 759 1.5  # paste, use
}
add_qr carol
add_qr dave
tap 360 195                  # Name
tap 360 195                  # its text box
xdotool type --delay 40 "Night market"
xdotool key Return
sleep 1
shot group_ready
tap 360 850 1.5 # Create group
shot chat_empty
tap 300 785                  # message box (the simulator already raised the keyboard)
xdotool type --delay 40 "group ping"
xdotool key Return
sleep 6
shot chat
tap 651 56 1                 # group info
shot info
tap 69 56 1; tap 69 56 1     # back to the list
shot list
cat "$WORK/carol.log" "$WORK/dave.log"
grep -q "GROUP Night market|group ping" "$WORK/carol.log" && grep -q "GROUP Night market|group ping" "$WORK/dave.log" &&
  grep -q "SENT group pong" "$WORK/dave.log" && echo "GROUP GUI FLOW RAN (screenshots in $OUT)"
