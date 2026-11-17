#!/usr/bin/env bash
# NWC (Lightning) test with a mock wallet on a local relay, for both encryptions.
set -euo pipefail
cd "$(dirname "$0")/../e2e"
PORT=${PORT:-7782}
RELAY=ws://127.0.0.1:$PORT
D=$(mktemp -d)
trap 'kill $(jobs -p) 2>/dev/null || true; rm -rf "$D"' EXIT
node relay.mjs $PORT >"$D/relay.log" 2>&1 &
sleep 0.5
for mode in nip44 nip04; do
  echo "== $mode"
  node nwc_wallet.mjs $RELAY $mode >"$D/w.$mode" 2>&1 &
  for i in $(seq 50); do grep -q '^URI' "$D/w.$mode" && break; sleep 0.1; done
  URI=$(grep '^URI' "$D/w.$mode" | cut -d' ' -f2)
  ../../build/test_nwc "$URI" || { cat "$D/w.$mode"; exit 1; }
done
