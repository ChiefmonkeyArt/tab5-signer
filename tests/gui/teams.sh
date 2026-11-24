#!/usr/bin/env bash
# Torii Teams rooms in the simulator against a local cordn-server and a small
# team (tests/gui/teams_alice.ts: Kitsune and Shoki on cordn's own client code).
# Checks, taking a screenshot at each step:
#   1. setup: type the team's address, confirm, join (torii-node.json lookup)
#   2. Kitsune adds the Tab5 to "Kitsune den" and "Torii gate"; both show up with unread counts
#   3. the room chat: names from kind-0 profiles, a NIP-22 reply quote, reaction chips
#   4. tap a message: react with 🔥, then reply; Kitsune sees both
#   5. room info, the "Add this Tab5" QR, then scanning the "Market stall" room code;
#      Kitsune accepts the join request and the room arrives
#   6. the home badge and Settings > Torii Teams
# Needs tools/cordn-interop set up (tests/cordn/run.sh) and a cordn-server binary:
#   CORDN_SERVER_BIN=/tmp/cordn-rs/target/release/cordn-server XNUM=91 OUT=/tmp/teams tests/gui/teams.sh
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
WORK=$(mktemp -d)
OUT=${OUT:-$WORK/shots}; mkdir -p "$OUT"
export DISPLAY=:${XNUM:-91}
SERVER_BIN=${CORDN_SERVER_BIN:-cordn-server}
I=$ROOT/tools/cordn-interop
CLI=$I/cordn/packages/cli
[ -d "$CLI/node_modules" ] || { echo "run tests/cordn/run.sh first (sets up tools/cordn-interop)"; exit 1; }
free_port() { python3 -c 'import socket; s=socket.socket(); s.bind(("127.0.0.1",0)); print(s.getsockname()[1])'; }
PORT=$(free_port) WEB=$(free_port)
cleanup() { kill $(jobs -p) 2>/dev/null || true; rm -f "$CLI/src/zz-gui-alice.ts"; }
trap cleanup EXIT INT TERM
fail() { echo "FAIL: $*"; tail -20 "$OUT/sim.log"; tail -20 "$OUT/alice.log"; exit 1; }
waitlog() { for _ in $(seq $((${3:-20} * 10))); do grep -q -- "$2" "$1" 2>/dev/null && return 0; sleep 0.1; done; return 1; }

(cd "$ROOT/tests/e2e" && node relay.mjs $PORT >"$WORK/relay.log" 2>&1) &
sleep 0.5
CORDN_SERVER_PRIVATE_KEY=$(head -c32 /dev/urandom | od -An -tx1 | tr -d ' \n') \
  CORDN_RELAY_URLS=ws://127.0.0.1:$PORT CORDN_RATE_LIMIT_ENABLED=false \
  "$SERVER_BIN" >"$WORK/server.log" 2>&1 &
waitlog "$WORK/server.log" "server_pubkey" 10 || fail "cordn-server did not start"
SERVER=$(grep -o "pubkey    [0-9a-f]*" "$WORK/server.log" | head -1 | awk '{print $2}')
[ -n "$SERVER" ] || fail "no server pubkey in the cordn-server log"
mkdir -p "$WORK/www"
printf '{"version":1,"name":"Chiefmonkey team","coordinator":"%s","relays":["ws://127.0.0.1:%s"]}' \
  "$SERVER" "$PORT" >"$WORK/www/torii-node.json"
(cd "$WORK/www" && python3 -m http.server $WEB --bind 127.0.0.1 >"$WORK/web.log" 2>&1) &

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
tap 360 750; pin 480715; tap 580 1134 1.5; pin 480715; tap 580 1134 5
shot 01_home

# 1. setup
tap 152 488 1.5                                   # Teams (row 2, left)
shot 02_setup
tap 360 258
xdotool type --delay 20 "http://127.0.0.1:$WEB"
sleep 0.3
tap 360 424 3                                     # Connect
shot 03_confirm
tap 360 504 4                                     # Join this team
shot 04_rooms_empty

# 2. the team adds the Tab5
cp "$ROOT/tests/gui/teams_alice.ts" "$CLI/src/zz-gui-alice.ts"
(cd "$CLI" && exec node --experimental-websocket --import "$I/tsx/node_modules/tsx/dist/esm/index.mjs" \
  src/zz-gui-alice.ts ws://127.0.0.1:$PORT "$SERVER" "$WORK" >"$OUT/alice.log" 2>&1) &
waitlog "$OUT/alice.log" "^GATE" 60 || fail "the team never added the Tab5"
# The Tab5 says whose it is (Torii Teams ADR 0025): a hidden kind-1013 claim.
waitlog "$OUT/alice.log" "FROM TAB kitsune-den 1013 .*torii-teams-device" 30 || fail "no device claim from the Tab5"
sleep 6
shot 05_rooms
# 3. the room chat (Kitsune den is second: Torii gate had the latest message)
tap 360 412 3
shot 06_chat
# 4. react with 🔥 to Shoki's question (first bubble), then reply to it
tap 304 336 1
shot 07_sheet
tap 621 1061 3
waitlog "$OUT/alice.log" "FROM TAB kitsune-den 7" 15 || fail "the reaction did not reach the team"
tap 304 336 1
tap 360 1181 1                                    # Reply
shot 08_reply_bar
xdotool type --delay 30 "Yes, it works on the Tab5"
xdotool key Return
waitlog "$OUT/alice.log" "FROM TAB kitsune-den 1111 Yes, it works" 15 || fail "the reply did not reach the team"
sleep 6
shot 09_chat_after
# 5. room info, my code, scan a room code
tap 651 54 1.5                                    # room info
shot 10_room_info
tap 70 54 1; tap 70 54 1.5                        # back to the list
tap 360 658 1.5                                   # Add this Tab5 from Teams
shot 11_my_code
tap 70 54 1.5
tap 360 542 1.5                                   # Scan a room code
xclip -selection clipboard -loops 1 <"$WORK/link" &
sleep 0.3
tap 360 650 1                                     # Paste from laptop
shot 12_scan
tap 360 770 3                                     # Use this code
shot 13_asked
waitlog "$OUT/alice.log" "^STALL" 30 || fail "the join request was not accepted"
sleep 8
shot 14_rooms_stall
# 6. home badge, Settings > Torii Teams
tap 70 54 1.5
shot 15_home_badge
tap 498 733 1.5                                   # Settings
shot 16_settings
echo "TEAMS GUI PASSED ($OUT)"
