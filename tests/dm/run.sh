#!/usr/bin/env bash
# Messenger (NIP-17) test on a local relay, plain and with NIP-42 AUTH.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
cd "$ROOT/tests/e2e"
PORT=${PORT:-7786}
trap 'kill $(jobs -p) 2>/dev/null || true' EXIT
for auth in 0 1; do
  echo "== AUTH=$auth"
  D=$(mktemp -d)
  AUTH=$auth node relay.mjs $PORT >"$D/relay.log" 2>&1 &
  RELAY=$!
  sleep 0.5
  "$ROOT/build/test_dm" "$D" ws://127.0.0.1:$PORT "$D/carol.log" >"$D/test.log" 2>&1 &
  T=$!
  for i in $(seq 50); do grep -q "alice " "$D/test.log" && break; sleep 0.1; done
  ALICE=$(grep -o "alice [0-9a-f]*" "$D/test.log" | cut -d' ' -f2)
  node dm_peer.mjs ws://127.0.0.1:$PORT "$ALICE" >"$D/carol.log" 2>&1 &
  wait $T && ok=1 || ok=0
  cat "$D/test.log"; echo "-- carol"; cat "$D/carol.log"
  [ $auth = 1 ] && { grep -c AUTH "$D/relay.log" | sed 's/^/auth logins: /'; }
  kill $RELAY 2>/dev/null || true; wait $RELAY 2>/dev/null || true
  [ $ok = 1 ] || exit 1
done
echo "DM TEST PASSED"
