#!/usr/bin/env bash
# Updates and self-test GUI flow: a signed 0.9.0 release on a local relay,
# firmware on local http. Settings > Updates > Check > Install, then
# About & self-test. Screenshots in $OUT.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
WORK=$(mktemp -d)
PORT=${PORT:-7791}
HTTP=${HTTP:-7792}
OUT=${OUT:-$WORK/shots}; mkdir -p "$OUT"
export DISPLAY=:${XNUM:-77}
trap 'kill $(jobs -p) 2>/dev/null || true' EXIT
cd "$ROOT/tests/e2e"
node relay.mjs $PORT >"$WORK/relay.log" 2>&1 &
sleep 0.5
mkfifo "$WORK/seed"
node update_seed.mjs ws://127.0.0.1:$PORT $HTTP "$WORK" >"$WORK/seed" &
read -r _ PUB <"$WORK/seed"
NSEC=$(node -e "import('nostr-tools').then(t=>import('nostr-tools/nip19').then(n=>console.log(n.nsecEncode(t.generateSecretKey()))))")
Xvfb $DISPLAY -screen 0 1000x1000x24 >/dev/null 2>&1 &
sleep 1
SDL_RENDER_DRIVER=software "$ROOT/build/sim/t5sim" --data "$WORK/data" --relay ws://127.0.0.1:$PORT \
  --update-publisher "$PUB" --update-relay ws://127.0.0.1:$PORT >"$OUT/sim.log" 2>&1 &
sleep 1.5
xdotool search --sync --name "Torii Companion" windowmove 0 0
sleep 0.5
tap() { xdotool mousemove $(($1 * 5 / 8)) $(($2 * 5 / 8)) click 1; sleep "${3:-0.8}"; }
shot() { import -window root -crop 450x800+0+0 "$OUT/$1.png"; }
scroll() { for i in $(seq "$1"); do xdotool mousemove 225 650 mousedown 1 sleep 0.1 mousemove 225 450 sleep 0.1 mousemove 225 250 sleep 0.1 mouseup 1; sleep 0.6; done; }
KEYS=(360:1134 140:664 360:664 580:664 140:820 360:820 580:820 140:976 360:976 580:976)
pin() { for d in $(echo "$1" | grep -o .); do IFS=: read -r x y <<<"${KEYS[$d]}"; tap $x $y 0.15; done; }
tap 360 875                       # Import my nsec
tap 360 330
xdotool type --delay 15 "$NSEC"
sleep 0.3
tap 360 470 1
pin 480715; tap 580 1134 1; pin 480715; tap 580 1134 2
shot home
tap ${SET_X:-360} ${SET_Y:-731} 1.5   # Settings
shot settings
tap ${UPD_X:-360} ${UPD_Y:-704} 1.5    # Updates
shot updates
tap ${CHK_X:-360} ${CHK_Y:-407} 4      # Check for updates
shot updates_found
tap ${INS_X:-360} ${INS_Y:-707} 4     # Download and install
shot updates_installed
cmp "$WORK/data/update.bin" "$WORK/expected.bin" && echo "UPDATE FILE MATCHES"
tap 50 55 1.5                          # back to Settings
tap ${ABT_X:-360} ${ABT_Y:-827} 2      # About & self-test
shot selftest
scroll 2
shot selftest_mid
scroll 2
shot selftest_bottom
echo "UPDATE GUI FLOW RAN (screenshots in $OUT)"
