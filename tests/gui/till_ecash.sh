#!/usr/bin/env bash
# Till GUI flow: take a 21 sat Cashu token from a local test mint at the stall.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
NUT=${NUT:-/tmp/nutvenv/bin}
WORK=$(mktemp -d)
trap 'kill $MINT 2>/dev/null || true' EXIT
export MINT_BACKEND_BOLT11_SAT=FakeWallet MINT_PRIVATE_KEY=gui-test-$$ MINT_LISTEN_HOST=127.0.0.1 \
  MINT_LISTEN_PORT=3338 MINT_DATABASE="$WORK/mint" MINT_INPUT_FEE_PPK=100 DEBUG=FALSE
"$NUT/mint" >"$WORK/mint.log" 2>&1 &
MINT=$!
for i in $(seq 1 40); do curl -sf http://127.0.0.1:3338/v1/keysets >/dev/null && break; sleep 0.5; done
export MINT_URL=http://127.0.0.1:3338 CASHU_DIR="$WORK/wallet" TOR=FALSE
"$NUT/cashu" invoice 100 >/dev/null 2>&1
"$NUT/cashu" send 21 2>&1 | grep -o "cashu[AB][A-Za-z0-9_=-]*" | head -1 >"$WORK/token"
# Till, switch to sats, 2 1, Ecash, paste, use, then whatever $MORE says.
OUT=${OUT:-$WORK/shots} STEPS="360,300 wait:2 360,230 358,419 132,419 528,915 clip:$WORK/token 360,639 360,759 wait:2 shot:trust ${MORE:-}" \
  "$ROOT/tests/gui/till.sh"
