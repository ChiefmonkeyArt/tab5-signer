#!/usr/bin/env bash
# Torii Quest companion test on a seeded local relay.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
cd "$ROOT/tests/e2e"
PORT=${PORT:-7787}
trap 'kill $(jobs -p) 2>/dev/null || true' EXIT
node relay.mjs $PORT >/dev/null 2>&1 &
sleep 0.5
OUT=$(node quest_seed.mjs ws://127.0.0.1:$PORT)
v() { echo "$OUT" | awk -v k="$1" '$1==k{print $2}'; }
"$ROOT/build/test_quest" ws://127.0.0.1:$PORT "$(v ME)" "$(v ALICE)" "$(v DAN)" "$(v BOB)"
