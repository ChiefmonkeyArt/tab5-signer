#!/usr/bin/env bash
# FIPS GUI flow: a local FIPS daemon and relay, the simulator as Alice (with
# --fips) and a headless Tab5 messenger as Bob (test_fips_dm). Alice opens
# Settings > FIPS mesh, then chats with Bob: the first message and Bob's
# reply go over FIPS; Bob then turns FIPS off and the next message falls
# back to the relay. Screenshots printed at the end.
#   FIPSD=/path/to/fips XNUM=80 OUT=/tmp/fips tests/gui/fips.sh
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
FIPSD=${FIPSD:-$(command -v fips || true)}
[ -x "$FIPSD" ] || { echo "set FIPSD to the fips daemon binary"; exit 2; }
WORK=$(mktemp -d)
PORT=${PORT:-7794}
FPORT=${FPORT:-21217}
OUT=${OUT:-$WORK/shots}; mkdir -p "$OUT"
export DISPLAY=:${XNUM:-80}
trap 'kill $(jobs -p) 2>/dev/null || true' EXIT
(cd "$ROOT/fips" && cargo build -q --example peer)
P="$ROOT/fips/target/debug/examples/peer"
read DS DP < <($P keygen)
DNPUB=$(cd "$ROOT/tests/e2e" && node -e "const {nip19}=require('nostr-tools');console.log(nip19.npubEncode('$DP'))")
cat >"$WORK/daemon.yaml" <<YAML
node:
  identity:
    nsec: $DS
    persistent: false
  log_level: info
transports:
  udp:
    bind_addr: "127.0.0.1:$FPORT"
control:
  socket_path: "$WORK/control.sock"
tun:
  enabled: false
dns:
  enabled: false
YAML
"$FIPSD" --config "$WORK/daemon.yaml" >"$WORK/daemon.log" 2>&1 &
(cd "$ROOT/tests/e2e" && exec node relay.mjs $PORT >"$WORK/relay.log" 2>&1) &
for i in $(seq 50); do grep -q "UDP transport started" "$WORK/daemon.log" && break; sleep 0.1; done
"$ROOT/build/test_fips_dm" bob "$WORK" ws://127.0.0.1:$PORT 127.0.0.1:$FPORT "$DNPUB" >"$WORK/bob.log" 2>&1 &
for i in $(seq 100); do grep -q "^     bob " "$WORK/bob.log" && break; sleep 0.1; done
BOB=$(grep -o "^     bob [0-9a-f]*" "$WORK/bob.log" | awk '{print $2}')
(cd "$ROOT/tests/e2e" && node -e "const {nip19}=require('nostr-tools');process.stdout.write(nip19.npubEncode('$BOB'))") >"$WORK/npub"

Xvfb $DISPLAY -screen 0 1000x1000x24 >/dev/null 2>&1 &
sleep 1
SDL_RENDER_DRIVER=software "$ROOT/build/sim/t5sim" --data "$WORK/data" --relay ws://127.0.0.1:$PORT \
  --fips 127.0.0.1:$FPORT --fips-pub "$DNPUB" >"$OUT/sim.log" 2>&1 &
sleep 1.5
xdotool search --sync --name "Torii Companion" windowmove 0 0
sleep 0.5
tap() { xdotool mousemove $(($1 * 5 / 8)) $(($2 * 5 / 8)) click 1; sleep "${3:-0.8}"; }
shot() { import -window root -crop 450x800+0+0 "$OUT/$1.png"; }
KEYS=(360:1134 140:664 360:664 580:664 140:820 360:820 580:820 140:976 360:976 580:976)
pin() { for d in $(echo "$1" | grep -o .); do IFS=: read -r x y <<<"${KEYS[$d]}"; tap $x $y 0.15; done; }
tap 360 750; pin 480715; tap 580 1134 1; pin 480715; tap 580 1134 3
tap ${SET_X:-360} ${SET_Y:-731} 1.5    # Settings
shot settings
tap ${FIPS_X:-360} ${FIPS_Y:-418} 2    # FIPS mesh
shot fips
tap 50 55 1; tap 50 55 1.5             # back to Settings, home
tap 568 245 1.5                        # Messages
tap 651 56                             # +
tap 360 176                            # Chat
xclip -selection clipboard -loops 1 <"$WORK/npub" &
sleep 0.3
tap 360 639; tap 360 759 1.5           # paste, use
tap 300 1220                           # message box -> keyboard
xdotool type --delay 40 "hello over FIPS"
xdotool key Return
for i in $(seq 100); do grep -q "reply over FIPS" "$WORK/bob.log" 2>/dev/null && break; sleep 0.2; done
sleep 3
shot chat_fips
for i in $(seq 100); do [ -e "$WORK/bob-fips-off" ] && break; sleep 0.2; done
xdotool type --delay 40 "hello over relays"   # keyboard still up, box keeps focus
xdotool key Return
sleep 14
shot chat_fallback
wait %3 2>/dev/null || true
echo "-- bob"; cat "$WORK/bob.log"
grep -q "bob: .* 0 failed" "$WORK/bob.log" && echo "FIPS GUI FLOW RAN (screenshots in $OUT)"
