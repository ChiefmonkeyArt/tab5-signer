#!/usr/bin/env bash
# FIPS transport test: a local FIPS daemon and two microfips leaves (the
# t5fips Rust example). Leaf A sends messages of several sizes to leaf B
# through the daemon over an FSP session.
#   FIPSD=/path/to/fips tests/fips/run.sh
# FIPSD defaults to `fips` on PATH. See docs/FIPS.md for building it.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
FIPSD=${FIPSD:-$(command -v fips || true)}
[ -x "$FIPSD" ] || { echo "set FIPSD to the fips daemon binary"; exit 2; }
PORT=${PORT:-21214}
cd "$ROOT/fips"
cargo build -q --release --example peer
P="$ROOT/fips/target/release/examples/peer"
D=$(mktemp -d)
trap 'kill $(jobs -p) 2>/dev/null || true' EXIT
read DS DP < <($P keygen)
read AS AP < <($P keygen)
read BS BP < <($P keygen)
cat >"$D/daemon.yaml" <<YAML
node:
  identity:
    nsec: $DS
    persistent: false
  log_level: debug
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
for i in $(seq 50); do grep -q "UDP transport started" "$D/daemon.log" && break; sleep 0.1; done
"$P" "$BS" "$DP" "127.0.0.1:$PORT" >"$D/b.log" 2>&1 &
for i in $(seq 100); do grep -q "^state 2" "$D/b.log" && break; sleep 0.1; done
SIZES="1 120 121 1500 4000"
"$P" "$AS" "$DP" "127.0.0.1:$PORT" "$BP" $SIZES >"$D/a.log" 2>&1 || true
sleep 0.3
pass=0; fail=0
for n in $SIZES; do
  if grep -q "^send $n bytes ok=true" "$D/a.log" && grep -q "^recv $n bytes from $AP" "$D/b.log"; then
    echo "ok   $n bytes ($(grep -o "^send $n bytes ok=true in .*" "$D/a.log" | sed 's/.* in //'))"; pass=$((pass+1))
  else
    echo "FAIL $n bytes"; fail=$((fail+1))
  fi
done
echo "$pass passed, $fail failed (logs in $D)"
[ $fail = 0 ] && echo "FIPS TEST PASSED"
[ $fail = 0 ]
