#!/usr/bin/env bash
# Till GUI flow: connect a mock NWC wallet and take a Lightning payment.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
WORK=$(mktemp -d)
PORT=${PORT:-7785}
trap 'kill $(jobs -p) 2>/dev/null || true' EXIT
cd "$ROOT/tests/e2e"
node relay.mjs $PORT >"$WORK/relay.log" 2>&1 &
sleep 0.5
node nwc_wallet.mjs ws://127.0.0.1:$PORT nip44 >"$WORK/wallet.log" 2>&1 &
for i in $(seq 50); do grep -q '^URI' "$WORK/wallet.log" && break; sleep 0.1; done
grep '^URI' "$WORK/wallet.log" | cut -d' ' -f2 | tr -d '\n' >"$WORK/uri"
# Till, settings, Connect wallet, paste, use, back, 1, Lightning.
OUT=${OUT:-$WORK/shots} STEPS="360,300 651,56 360,569 clip:$WORK/uri 360,639 360,759 wait:3 shot:connected 69,56 132,419 192,915 wait:2 shot:invoice wait:6 shot:paid ${MORE:-}" \
  "$ROOT/tests/gui/till.sh"
cat "$WORK/wallet.log"
grep -q LOOKUP "$WORK/wallet.log" && echo "LIGHTNING GUI FLOW RAN"
