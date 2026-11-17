#!/usr/bin/env bash
# Till test against a local Nutshell mint with a fake Lightning backend.
#   python3.12 -m venv /tmp/nutvenv && /tmp/nutvenv/bin/pip install cashu "marshmallow<4" "limits<4"
set -euo pipefail
cd "$(dirname "$0")/../.."
NUT=${NUT:-/tmp/nutvenv/bin}
WORK=$(mktemp -d)
trap 'kill $MINT 2>/dev/null || true; rm -rf "$WORK"' EXIT
export MINT_BACKEND_BOLT11_SAT=FakeWallet MINT_PRIVATE_KEY=till-test-$$ MINT_LISTEN_HOST=127.0.0.1 \
  MINT_LISTEN_PORT=3338 MINT_DATABASE="$WORK/mint" MINT_INPUT_FEE_PPK=100 DEBUG=FALSE
"$NUT/mint" >"$WORK/mint.log" 2>&1 &
MINT=$!
for i in $(seq 1 40); do curl -sf http://127.0.0.1:3338/v1/keysets >/dev/null && break; sleep 0.5; done
export MINT_URL=http://127.0.0.1:3338 CASHU_DIR="$WORK/wallet" TOR=FALSE
"$NUT/cashu" invoice 500 >/dev/null 2>&1
tok() { "$NUT/cashu" send "$1" 2>&1 | grep -o "cashu[AB][A-Za-z0-9_=-]*" | head -1; }
T1=$(tok 21)
T2=$(tok 100)
mkdir -p "$WORK/store"
${TILL_BIN:-./build/test_till} "$WORK/store" "$T1" "$T2"
