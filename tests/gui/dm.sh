#!/usr/bin/env bash
# Messages GUI flow: start a chat with a nostr-tools user by pasting their npub,
# send a message, get the reply. Screenshots printed at the end.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
WORK=$(mktemp -d)
PORT=${PORT:-7787}
OUT=${OUT:-$WORK/shots}; mkdir -p "$OUT"
export DISPLAY=:${XNUM:-97}
trap 'kill $(jobs -p) 2>/dev/null || true' EXIT
cd "$ROOT/tests/e2e"
AUTH=1 node relay.mjs $PORT >"$WORK/relay.log" 2>&1 &
sleep 0.5
node dm_peer.mjs ws://127.0.0.1:$PORT any >"$WORK/carol.log" 2>&1 &
for i in $(seq 50); do grep -q '^NPUB' "$WORK/carol.log" && break; sleep 0.1; done
grep '^NPUB' "$WORK/carol.log" | cut -d' ' -f2 | tr -d '\n' >"$WORK/npub"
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
shot list
tap 651 56                   # +
tap 360 176                  # Chat
xclip -selection clipboard -loops 1 <"$WORK/npub" &
sleep 0.3
tap 360 639; tap 360 759 1.5 # paste, use
shot chat_empty
tap 300 1220                 # message box -> keyboard
xdotool type --delay 40 "ping from the tab5"
sleep 0.5
shot typing
xdotool key Return
sleep 4
shot chat
tap 69 56 1                  # back to the list
shot list2
cat "$WORK/carol.log"
grep -q "GOT ping from the tab5" "$WORK/carol.log" && grep -q "SENT pong" "$WORK/carol.log" && echo "DM GUI FLOW RAN (screenshots in $OUT)"
