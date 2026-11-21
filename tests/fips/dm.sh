#!/usr/bin/env bash
# Private messages over FIPS with relay fallback: a local FIPS daemon, a
# local relay and two Tab5 messengers (test_fips_dm), each its own node.
#   FIPSD=/path/to/fips tests/fips/dm.sh
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
FIPSD=${FIPSD:-$(command -v fips || true)}
[ -x "$FIPSD" ] || { echo "set FIPSD to the fips daemon binary"; exit 2; }
PORT=${PORT:-21215}
RPORT=${RPORT:-7791}
T="$ROOT/build/test_fips_dm"
[ -x "$T" ] || { echo "build first (ninja -C build test_fips_dm)"; exit 2; }
(cd "$ROOT/fips" && cargo build -q --example peer)
P="$ROOT/fips/target/debug/examples/peer"
D=$(mktemp -d)
trap 'kill $(jobs -p) 2>/dev/null || true' EXIT
read DS DP < <($P keygen)
DNPUB=$(cd "$ROOT/tests/e2e" && node -e "const {nip19}=require('nostr-tools');console.log(nip19.npubEncode('$DP'))")
cat >"$D/daemon.yaml" <<YAML
node:
  identity:
    nsec: $DS
    persistent: false
  log_level: info
transports:
  udp:
    bind_addr: "127.0.0.1:$PORT"
control:
  socket_path: "$D/control.sock"
tun:
  enabled: false
dns:
  enabled: false
YAML
"$FIPSD" --config "$D/daemon.yaml" >"$D/daemon.log" 2>&1 &
(cd "$ROOT/tests/e2e" && exec node relay.mjs $RPORT >"$D/relay.log" 2>&1) &
for i in $(seq 50); do grep -q "UDP transport started" "$D/daemon.log" && break; sleep 0.1; done
sleep 0.5
"$T" bob "$D" ws://127.0.0.1:$RPORT 127.0.0.1:$PORT "$DNPUB" >"$D/bob.log" 2>&1 &
B=$!
for i in $(seq 100); do grep -q "^     bob " "$D/bob.log" && break; sleep 0.1; done
BOB=$(grep -o "^     bob [0-9a-f]*" "$D/bob.log" | awk '{print $2}')
"$T" alice "$D" ws://127.0.0.1:$RPORT 127.0.0.1:$PORT "$DNPUB" "$BOB" >"$D/alice.log" 2>&1 && a=1 || a=0
wait $B && b=1 || b=0
echo "-- alice"; cat "$D/alice.log"; echo "-- bob"; cat "$D/bob.log"
[ $a = 1 ] && [ $b = 1 ] && echo "FIPS DM TEST PASSED"
[ $a = 1 ] && [ $b = 1 ]
