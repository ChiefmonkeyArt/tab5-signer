#!/usr/bin/env bash
# Drives the simulator in a hidden X screen: creates a key, connects a
# nostr-tools app by its nostrconnect:// code, and taps Allow, then Always.
# Needs: Xvfb xdotool xclip imagemagick, and `npm install` in tests/e2e.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
OUT=${OUT:-$(mktemp -d)}
PORT=${PORT:-7792}
export DISPLAY=:${XNUM:-97}
cleanup() { kill $(jobs -p) 2>/dev/null || true; }
trap cleanup EXIT

Xvfb $DISPLAY -screen 0 1000x1000x24 >/dev/null 2>&1 &
node "$ROOT/tests/e2e/relay.mjs" $PORT >"$OUT/relay.log" 2>&1 &
sleep 1
SDL_RENDER_DRIVER=software "$ROOT/build/sim/t5sim" --data "$OUT/data" --relay ws://127.0.0.1:$PORT >"$OUT/sim.log" 2>&1 &
sleep 1.5
xdotool search --sync --name "Torii Companion" windowmove 0 0
sleep 0.5

tap() { xdotool mousemove $(($1 * 5 / 8)) $(($2 * 5 / 8)) click 1; sleep "${3:-0.6}"; }
shot() { import -window root -crop 450x800+0+0 "$OUT/$1.png"; }
KEYS=(360:1134 140:664 360:664 580:664 140:820 360:820 580:820 140:976 360:976 580:976)
pin() { for d in $(echo "$1" | grep -o .); do IFS=: read -r x y <<<"${KEYS[$d]}"; tap $x $y 0.15; done; }
ok() { tap 580 1134 "${1:-1}"; }

tap 360 750                 # Create a new key
pin 480715; ok; pin 480715; ok 2
shot home
tap 150 300                 # Signer
node "$ROOT/tests/e2e/e2e.mjs" gui ws://127.0.0.1:$PORT >"$OUT/app.log" 2>&1 &
APP=$!
for i in $(seq 30); do grep -q '^URI' "$OUT/app.log" && break; sleep 0.1; done
grep '^URI' "$OUT/app.log" | cut -d' ' -f2 | tr -d '\n' | xclip -selection clipboard -loops 1 &
sleep 0.3
tap 360 255                 # Scan the app's code
tap 360 635                 # Paste from laptop
tap 360 755 2.5             # Use this code -> approval sheet
shot approve
tap 518 962 1.5             # Allow
sleep 1.5
tap 360 1093 2              # Always allow Post
wait $APP
cat "$OUT/app.log"
grep -q 'second kind 1 signed' "$OUT/app.log" && echo "GUI TEST PASSED (screenshots in $OUT)"
