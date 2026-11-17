#!/usr/bin/env bash
# Runs both login flows against a local relay. Needs: npm install (in this folder).
set -euo pipefail
cd "$(dirname "$0")"
BIN=${BIN:-../../build/t5cli}
PORT=${PORT:-7781}
RELAY=ws://127.0.0.1:$PORT
DATA=$(mktemp -d)
cleanup() { kill $(jobs -p) 2>/dev/null || true; rm -rf "$DATA"; }
trap cleanup EXIT

node relay.mjs $PORT > "$DATA/relay.log" 2>&1 & sleep 0.5
T5_PIN=480715 $BIN --data "$DATA" init >/dev/null 2>&1
mkfifo "$DATA/in"
( sleep 600 > "$DATA/in" ) &
T5_PIN=480715 T5_QUIET=1 $BIN --data "$DATA" --relay $RELAY --approve-all-for-tests run < "$DATA/in" > "$DATA/out" 2>&1 &
for i in $(seq 50); do grep -q '^BUNKER' "$DATA/out" && break; sleep 0.1; done
BUNKER=$(grep '^BUNKER' "$DATA/out" | cut -d' ' -f2)
sleep 0.5

echo "== bunker:// flow"
node e2e.mjs bunker "$BUNKER" || { cat "$DATA/relay.log" "$DATA/out"; exit 1; }

echo "== nostrconnect:// flow (QR scan)"
node e2e.mjs connect $RELAY > "$DATA/nc" 2>&1 &
NC=$!
for i in $(seq 50); do grep -q '^URI' "$DATA/nc" && break; sleep 0.1; done
grep '^URI' "$DATA/nc" | cut -d' ' -f2 > "$DATA/in" &
wait $NC || { cat "$DATA/nc"; exit 1; }
grep -v '^URI' "$DATA/nc"
echo "ALL E2E PASSED"
