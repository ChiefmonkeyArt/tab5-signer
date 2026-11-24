#!/usr/bin/env bash
# Stage 14 step 4: the Tab5's Teams rooms (t5::Teams) against a real cordn-rs
# coordinator on a local relay, with an admin using Cordn's own code.
# Shares tools/cordn-interop/ with tests/cordn/run.sh (run that once first).
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
I="$ROOT/tools/cordn-interop"
[ -d "$I/cordn/node_modules" ] || { echo "run tests/cordn/run.sh first (fetches Cordn)"; exit 1; }
SERVER_BIN=${CORDN_SERVER_BIN:-$I/cordn-rs/target/release/cordn-server}
cmake --build "$ROOT/build" --target test_teams -j4 >/dev/null
cp "$ROOT/tests/teams/alice.ts" "$I/cordn/packages/cli/src/zz-teams-alice.ts"

PORT=${PORT:-$((20000 + RANDOM % 20000))} WEB=${WEB:-$((40000 + RANDOM % 20000))}
D=$(mktemp -d)
trap 'kill $(jobs -p) 2>/dev/null || true' EXIT INT TERM
(cd "$ROOT/tests/e2e" && node relay.mjs $PORT >"$D/relay.log" 2>&1) &
sleep 0.5
SK=$(od -An -tx1 -N32 /dev/urandom | tr -d ' \n')
CORDN_SERVER_PRIVATE_KEY=$SK CORDN_RELAY_URLS=ws://127.0.0.1:$PORT CORDN_RATE_LIMIT_ENABLED=false \
  "$SERVER_BIN" >"$D/server.log" 2>&1 &
for i in $(seq 100); do grep -q "server_pubkey" "$D/server.log" 2>/dev/null && break; sleep 0.1; done
SERVER=$(grep -o "pubkey    [0-9a-f]*" "$D/server.log" | head -1 | awk '{print $2}')
echo "coordinator $SERVER"
# The team's discovery file, as https://teams.<domain>/torii-node.json serves it.
mkdir -p "$D/www" "$D/tab"
printf '{"version":1,"name":"Test team","coordinator":"%s","relays":["ws://127.0.0.1:%s"]}' "$SERVER" "$PORT" >"$D/www/torii-node.json"
(cd "$D/www" && python3 -m http.server $WEB --bind 127.0.0.1 >"$D/web.log" 2>&1) &
sleep 0.5
"$ROOT/build/test_teams" "$D" "http://127.0.0.1:$WEB" >"$D/tab.log" 2>&1 &
T=$!
for i in $(seq 100); do grep -q "^tab " "$D/tab.log" && break; sleep 0.1; done
TAB=$(grep -o "^tab [0-9a-f]*" "$D/tab.log" | cut -d' ' -f2)
OWNER=$(grep -o "^owner [0-9a-f]*" "$D/tab.log" | cut -d' ' -f2)
(cd "$I/cordn" && node --import "$I/tsx/node_modules/tsx/dist/esm/index.mjs" packages/cli/src/zz-teams-alice.ts ws://127.0.0.1:$PORT "$SERVER" "$TAB" "$D" "$OWNER") >"$D/alice.log" 2>&1 &
A=$!
wait $T && ok=1 || ok=0
wait $A && ok_a=1 || ok_a=0
echo "-- tab5"; cat "$D/tab.log"; echo "-- alice"; cat "$D/alice.log"
[ $ok = 1 ] && [ $ok_a = 1 ] || { echo "-- server"; tail -30 "$D/server.log"; exit 1; }
echo "TEAMS TEST PASSED"
