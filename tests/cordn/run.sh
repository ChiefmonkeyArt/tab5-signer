#!/usr/bin/env bash
# Stage 14 step 2: the Tab5's Cordn client (C++) against a real cordn-rs
# coordinator on a local relay, with a Node member using Cordn's own code.
# First run fetches Cordn, mls-rs and cordn-rs into tools/cordn-interop/.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
I="$ROOT/tools/cordn-interop"
CORDN_REV=c07a83f MLSRS_REV=67fc7e2 CORDNRS_REV=v0.5.1-next.3
[ -d "$I/cordn" ] || git clone -q https://github.com/Cordn-msg/cordn "$I/cordn"
[ -d "$I/mls-rs" ] || git clone -q https://github.com/awslabs/mls-rs "$I/mls-rs"
git -C "$I/cordn" checkout -q "$CORDN_REV"; git -C "$I/mls-rs" checkout -q "$MLSRS_REV"
(cd "$I/cordn" && npx -y pnpm@10.17.1 install --frozen-lockfile >/dev/null)
[ -f "$I/tsx/node_modules/tsx/dist/esm/index.mjs" ] || (mkdir -p "$I/tsx" && echo "{}" > "$I/tsx/package.json" && npm i --prefix "$I/tsx" tsx >/dev/null)
(cd "$I/host" && cargo build --release -q 2>/dev/null)
SERVER_BIN=${CORDN_SERVER_BIN:-$I/cordn-rs/target/release/cordn-server}
if [ ! -x "$SERVER_BIN" ]; then
  [ -d "$I/cordn-rs" ] || git clone -q https://github.com/Cordn-msg/cordn-rs "$I/cordn-rs"
  git -C "$I/cordn-rs" checkout -q "$CORDNRS_REV"
  (cd "$I/cordn-rs" && cargo build --release -q -p cordn-server --features server 2>/dev/null)
fi
(cd "$ROOT/tests/e2e" && [ -d node_modules ] || npm ci --silent)
cmake --build "$ROOT/build" --target test_cordn -j4 >/dev/null
cp "$ROOT/tests/cordn/alice.ts" "$I/cordn/packages/cli/src/zz-alice.ts"

PORT=${PORT:-7791}
D=$(mktemp -d)
trap 'kill $(jobs -p) 2>/dev/null || true' EXIT
(cd "$ROOT/tests/e2e" && node relay.mjs $PORT >"$D/relay.log" 2>&1) &
sleep 0.5
SK=$(od -An -tx1 -N32 /dev/urandom | tr -d ' \n')
CORDN_SERVER_PRIVATE_KEY=$SK CORDN_RELAY_URLS=ws://127.0.0.1:$PORT CORDN_RATE_LIMIT_ENABLED=false \
  "$SERVER_BIN" >"$D/server.log" 2>&1 &
for i in $(seq 100); do grep -q "server_pubkey" "$D/server.log" 2>/dev/null && break; sleep 0.1; done
SERVER=$(grep -o "pubkey    [0-9a-f]*" "$D/server.log" | head -1 | awk '{print $2}')
echo "coordinator $SERVER"
"$ROOT/build/test_cordn" "$D" ws://127.0.0.1:$PORT "$SERVER" "$I/host/target/release/cordn-interop" >"$D/tab.log" 2>&1 &
T=$!
for i in $(seq 100); do grep -q "^tab " "$D/tab.log" && break; sleep 0.1; done
TAB=$(grep -o "^tab [0-9a-f]*" "$D/tab.log" | cut -d' ' -f2)
(cd "$I/cordn" && node --import "$I/tsx/node_modules/tsx/dist/esm/index.mjs" packages/cli/src/zz-alice.ts ws://127.0.0.1:$PORT "$SERVER" "$TAB") >"$D/alice.log" 2>&1 &
A=$!
wait $T && ok=1 || ok=0
wait $A && ok_a=1 || ok_a=0
echo "-- tab5"; cat "$D/tab.log"; echo "-- alice"; cat "$D/alice.log"
[ $ok = 1 ] && [ $ok_a = 1 ] || { echo "-- server"; tail -30 "$D/server.log"; exit 1; }
echo "CORDN TEST PASSED"
