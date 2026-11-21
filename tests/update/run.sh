#!/usr/bin/env bash
# Updates over Wi-Fi: signed releases on a local relay, firmware on local http.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
cd "$ROOT/tests/e2e"
PORT=${PORT:-7789}
HTTP=${HTTP:-7790}
DIR=$(mktemp -d)
trap 'kill $(jobs -p) 2>/dev/null || true; rm -rf "$DIR"' EXIT
node relay.mjs $PORT >/dev/null 2>&1 &
sleep 0.5
mkfifo "$DIR/out"
node update_seed.mjs ws://127.0.0.1:$PORT $HTTP "$DIR" >"$DIR/out" &
read -r _ PUB <"$DIR/out"
"$ROOT/build/test_update" ws://127.0.0.1:$PORT "$PUB" "$DIR"
