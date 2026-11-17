#!/usr/bin/env bash
# Clanker test: the device talks to tools/clanker-gateway in mock mode (NIP-98 checked).
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
PORT=${PORT:-8797}
D=$(mktemp -d)
trap 'kill $(jobs -p) 2>/dev/null || true' EXIT
[ -d "$ROOT/tools/clanker-gateway/node_modules" ] || (cd "$ROOT/tools/clanker-gateway" && npm install --silent)
"$ROOT/build/test_clanker" "$D/data" "http://127.0.0.1:$PORT/v1" "$D/npub" &
T=$!
for _ in $(seq 50); do [ -s "$D/npub" ] && break; sleep 0.1; done
ALLOW=$(cat "$D/npub") MOCK=1 PORT=$PORT node "$ROOT/tools/clanker-gateway/gateway.mjs" >"$D/gw.log" 2>&1 &
wait $T
echo "-- gateway"; cat "$D/gw.log"
grep -q "CHAT 4 messages, system=true last=and again" "$D/gw.log"
grep -q "STT model=whisper-1 samples=16000 rate=16000" "$D/gw.log"
grep -q "TTS voice=nova format=wav" "$D/gw.log"
grep -q "DENY POST /v1/chat/completions: npub not allowed" "$D/gw.log"
grep -q "DENY GET /v1/models: no NIP-98 header" "$D/gw.log"
echo "clanker: all good"
