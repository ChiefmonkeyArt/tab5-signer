#!/usr/bin/env bash
# Mesh test with a pretend Meshtastic radio on localhost.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
PORT=${PORT:-4499}
D=$(mktemp -d)
trap 'kill $(jobs -p) 2>/dev/null || true' EXIT
node "$ROOT/tests/e2e/mesh_node.mjs" $PORT >"$D/node.log" 2>&1 &
sleep 0.5
"$ROOT/build/test_mesh" "$D/data" 127.0.0.1:$PORT
echo "-- radio"; cat "$D/node.log"
grep -q "GOT market opens at 9 to=ffffffff" "$D/node.log"
