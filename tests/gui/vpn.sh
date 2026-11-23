#!/usr/bin/env bash
# WireGuard GUI flow in the simulator: Settings > WireGuard VPN, make a key
# on the Tab5, scan (paste) a server config without PrivateKey, review,
# connect, turn on "Block traffic if the tunnel drops", turn it off, and
# check the settings on disk are sealed. The simulator has no tunnel (it
# uses the laptop's network), so this tests the screens and storage; the
# tunnel itself is checked on the Tab5 (docs/HARDWARE-TEST.md).
#   XNUM=81 OUT=/tmp/vpn tests/gui/vpn.sh
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
WORK=$(mktemp -d)
PORT=${PORT:-7795}
OUT=${OUT:-$WORK/shots}; mkdir -p "$OUT"
export DISPLAY=:${XNUM:-81}
trap 'kill $(jobs -p) 2>/dev/null || true' EXIT
SERVER=$(head -c32 /dev/urandom | base64)
cat >"$WORK/tab5.conf" <<CONF
[Interface]
Address = 10.8.0.2/24
DNS = 10.8.0.1

[Peer]
PublicKey = $SERVER
Endpoint = torii.example:51820
AllowedIPs = 0.0.0.0/0
CONF

(cd "$ROOT/tests/e2e" && exec node relay.mjs $PORT >"$WORK/relay.log" 2>&1) &
Xvfb $DISPLAY -screen 0 1000x1000x24 >/dev/null 2>&1 &
sleep 1
SDL_RENDER_DRIVER=software "$ROOT/build/sim/t5sim" --data "$WORK/data" --relay ws://127.0.0.1:$PORT \
  >"$OUT/sim.log" 2>&1 &
sleep 1.5
xdotool search --sync --name "Torii Companion" windowmove 0 0
sleep 0.5
tap() { xdotool mousemove $(($1 * 5 / 8)) $(($2 * 5 / 8)) click 1; sleep "${3:-0.8}"; }
shot() { import -window root -crop 450x800+0+0 "$OUT/$1.png"; }
KEYS=(360:1134 140:664 360:664 580:664 140:820 360:820 580:820 140:976 360:976 580:976)
pin() { for d in $(echo "$1" | grep -o .); do IFS=: read -r x y <<<"${KEYS[$d]}"; tap $x $y 0.15; done; }
tap 360 750; pin 480715; tap 580 1134 1; pin 480715; tap 580 1134 3
tap ${SET_X:-360} ${SET_Y:-731} 3      # Settings
shot settings
tap ${WG_X:-360} ${WG_Y:-542} 1.5      # WireGuard VPN
shot vpn_empty
tap ${KEY_X:-360} ${KEY_Y:-440} 1.5    # Make a key on this Tab5
shot vpn_key
tap ${SCAN_X:-360} ${SCAN_Y:-968} 1.5 # Scan the server's config
xclip -selection clipboard -loops 1 <"$WORK/tab5.conf" &
sleep 0.3
tap ${PASTE_X:-360} ${PASTE_Y:-650}    # Paste from laptop
shot vpn_paste
tap ${USE_X:-360} ${USE_Y:-770} 1.5    # Use this code
shot vpn_review
tap ${CONN_X:-360} ${CONN_Y:-827} 1.5 # Connect
shot vpn_main
tap ${SW_X:-616} ${SW_Y:-608} 1        # Block traffic switch
tap ${OFF_X:-360} ${OFF_Y:-816} 1.5    # Turn off
shot vpn_off
if grep -rqa -- "$SERVER" "$WORK/data"; then echo "FAIL: server key stored in plain text"; exit 1; fi
ls -R "$WORK/data" | grep -q "wg.cfg" || { echo "FAIL: no wg.cfg"; exit 1; }
# Restart and unlock: the sealed settings open again with the same nsec.
kill %3; sleep 1
SDL_RENDER_DRIVER=software "$ROOT/build/sim/t5sim" --data "$WORK/data" --relay ws://127.0.0.1:$PORT \
  >>"$OUT/sim.log" 2>&1 &
sleep 1.5
xdotool search --sync --name "Torii Companion" windowmove 0 0
sleep 0.5
pin 480715; tap 580 1134 3
tap ${SET_X:-360} ${SET_Y:-731} 3
tap ${WG_X:-360} ${WG_Y:-542} 1.5
shot vpn_restart
D=$(compare -metric AE "$OUT/vpn_off.png" "$OUT/vpn_restart.png" null: 2>&1 || true)
[ "${D%% *}" -lt 2000 ] 2>/dev/null || { echo "FAIL: settings differ after restart ($D)"; exit 1; }
echo "VPN GUI TEST PASSED (screens in $OUT)"
