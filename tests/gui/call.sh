#!/usr/bin/env bash
# Voice calls in the simulator against a 0xchat-style peer (tests/e2e/call_peer.mjs:
# nostr-tools gift wraps + werift WebRTC with G.711 A-law). Checks, with real
# audio both ways (a 500 Hz voice-like tone from the Tab5, 1000 Hz from the peer):
#   1. the Tab5 calls the peer, the peer hangs up
#   2. a stranger calls: nothing rings and nothing is sent back
#   3. the peer calls with video offered: the Tab5 rings, answers voice only, hangs up
#   4. Settings > Calls: your TURN server + "Hide my IP"; the peer calls again
#      (local coturn, or a real one via EXT_TURN / EXT_TURN_USER / EXT_TURN_PASS_FILE)
#      and only relay candidates are offered (needs coturn's turnserver)
#   XNUM=83 OUT=/tmp/call tests/gui/call.sh
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
WORK=$(mktemp -d)
PORT=${PORT:-7803}
OUT=${OUT:-$WORK/shots}; mkdir -p "$OUT"
export DISPLAY=:${XNUM:-83}
trap 'kill $(jobs -p) 2>/dev/null || true' EXIT
fail() { echo "FAIL: $*"; tail -20 "$OUT/sim.log"; exit 1; }
waitlog() { for _ in $(seq $((${3:-20} * 10))); do grep -q -- "$2" "$1" 2>/dev/null && return 0; sleep 0.1; done; return 1; }
# Waits until a line shows up for the n-th time.
waitn() { for _ in $(seq $((${4:-20} * 10))); do [ "$(grep -c -- "$2" "$1" 2>/dev/null)" -ge "$3" ] && return 0; sleep 0.1; done; return 1; }
result() { grep '^RESULT' "$1" | cut -d' ' -f2-; }
field() { node -e "const r=JSON.parse(process.argv[1]); console.log(process.argv[2].split('.').reduce((o,k)=>o[k],r))" "$1" "$2"; }

python3 - "$WORK/talk500.wav" <<'PY'
import math, struct, sys, wave
w = wave.open(sys.argv[1], 'wb'); w.setnchannels(1); w.setsampwidth(2); w.setframerate(8000)
f = []
for i in range(8000 * 3):  # 300 ms bursts like syllables (a steady tone is removed as noise)
    t = i / 8000; ph = t % 0.5
    f.append(int(9000 * (math.sin(math.pi * ph / 0.3) if ph < 0.3 else 0) * math.sin(2 * math.pi * 500 * t)))
w.writeframes(b''.join(struct.pack('<h', x) for x in f))
PY
PEER_SK=$(head -c32 /dev/urandom | od -An -tx1 | tr -d ' \n')

cd "$ROOT/tests/e2e"
node relay.mjs $PORT >"$WORK/relay.log" 2>&1 &
TURN_IP=$(ip -4 -o addr show scope global | awk '{print $4}' | cut -d/ -f1 | head -1)
HAVE_TURN=0
TURN_URL="turn:$TURN_IP:3479" TURN_U=t5 TURN_P=secretpass
if [ -n "${EXT_TURN:-}" ]; then
  # A real TURN server, e.g. EXT_TURN=turn:example.org:3478 EXT_TURN_USER=torii-test
  # EXT_TURN_PASS_FILE=/path (the password is read from a file, never the command line).
  TURN_URL="$EXT_TURN" TURN_U="$EXT_TURN_USER" TURN_P="$(cat "$EXT_TURN_PASS_FILE")"
  HAVE_TURN=1
elif command -v turnserver >/dev/null && [ -n "$TURN_IP" ]; then
  turnserver -n --lt-cred-mech --user=t5:secretpass --realm=t5.test -L "$TURN_IP" -p 3479 \
    --min-port=49200 --max-port=49300 --no-tls --no-dtls --no-cli --log-file=stdout >"$WORK/turn.log" 2>&1 &
  HAVE_TURN=1
fi
Xvfb $DISPLAY -screen 0 1000x1000x24 >/dev/null 2>&1 &
sleep 1
SDL_RENDER_DRIVER=software "$ROOT/build/sim/t5sim" --data "$WORK/data" --relay ws://127.0.0.1:$PORT \
  --call-wav "$WORK/talk500.wav" --call-out "$WORK/heard.wav" >"$OUT/sim.log" 2>&1 &
sleep 1.5
xdotool search --sync --name "Torii Companion" windowmove 0 0
sleep 0.5
tap() { xdotool mousemove $(($1 * 5 / 8)) $(($2 * 5 / 8)) click 1; sleep "${3:-0.8}"; }
shot() { import -window root -crop 450x800+0+0 "$OUT/$1.png"; }
KEYS=(360:1134 140:664 360:664 580:664 140:820 360:820 580:820 140:976 360:976 580:976)
pin() { for d in $(echo "$1" | grep -o .); do IFS=: read -r x y <<<"${KEYS[$d]}"; tap $x $y 0.2; done; }
tap 360 750; pin 480715; tap 580 1134 1.5; pin 480715; tap 580 1134 5
tap 568 245 2                # Messages
tap 360 366 2                # Publish the inbox relays

# 1. The Tab5 calls the peer (who answers and hangs up after 5 s).
SK=$PEER_SK SECS=5 node call_peer.mjs ws://127.0.0.1:$PORT answer >"$WORK/peer1.log" 2>&1 &
waitlog "$WORK/peer1.log" '^NPUB' 10 || fail "peer didn't start"
PEER=$(grep '^PUB' "$WORK/peer1.log" | cut -d' ' -f2)
grep '^NPUB' "$WORK/peer1.log" | cut -d' ' -f2 | tr -d '\n' >"$WORK/npub"
tap 651 56; tap 360 176      # + > Chat
xclip -selection clipboard -loops 1 <"$WORK/npub" &
sleep 0.3
tap 360 639; tap 360 759 2   # paste, use
tap 300 1220                 # say hello first: people you've written to may call you
xdotool type --delay 30 "hi zoe"; xdotool key Return; sleep 2
shot call_chat
tap 572 56 0.8               # call button
shot call_calling
waitlog "$OUT/sim.log" 'sent offer' 10 || { tap 572 56 0.5; waitlog "$OUT/sim.log" 'sent offer' 10 || fail "no offer sent"; }
waitlog "$OUT/sim.log" 'audio connected' 30 || fail "the call didn't connect"
sleep 2.5
shot call_active
sleep 1.5; shot call_active_later
# The timer must tick: the status line differs between the two shots.
python3 - "$OUT" <<'PY' || fail "the call timer didn't move"
import sys
from PIL import Image, ImageChops
d = sys.argv[1]
a = Image.open(f"{d}/call_active.png").convert("RGB").crop((100, 300, 350, 340))
b = Image.open(f"{d}/call_active_later.png").convert("RGB").crop((100, 300, 350, 340))
sys.exit(0 if ImageChops.difference(a, b).getbbox() else 1)
PY
waitlog "$WORK/peer1.log" '^RESULT' 30 || fail "peer 1 didn't finish"
waitlog "$OUT/sim.log" 'ended: hangUp' 10 || fail "the Tab5 didn't see the hang-up"
sleep 0.3
shot call_ended
R1=$(result "$WORK/peer1.log"); echo "1: $R1"
[ "$(field "$R1" rx)" -gt 100 ] || fail "peer heard too few packets"
node -e "process.exit(JSON.parse(process.argv[1]).tone > 0.05 ? 0 : 1)" "$R1" || fail "peer didn't hear the Tab5's 500 Hz"
python3 - "$WORK/heard.wav" <<'PY' || fail "the Tab5 didn't hear the peer's 1000 Hz"
import math, struct, sys, wave
w = wave.open(sys.argv[1]); n = w.getnframes(); d = struct.unpack('<%dh' % n, w.readframes(n))[4000:]
k = 2 * math.cos(2 * math.pi * 1000 / 8000); s1 = s2 = a = 0
for x in d: s0 = x + k * s1 - s2; s2 = s1; s1 = s0; a += x * x
share = (2 * (s1 * s1 + s2 * s2 - k * s1 * s2) / len(d)) / a if a else 0
print("Tab5 heard %d samples, 1000 Hz share %.2f" % (len(d), share)); sys.exit(0 if share > 0.5 else 1)
PY
sleep 4                      # the ended screen goes back to the chat
ME=$(grep '^FROM' "$WORK/peer1.log" | cut -d' ' -f2)
[ ${#ME} -eq 64 ] || fail "no caller pubkey"

# 2. A stranger calls: silence.
WAIT=8 node call_peer.mjs ws://127.0.0.1:$PORT call "$ME" >"$WORK/stranger.log" 2>&1 &
waitlog "$WORK/stranger.log" '^RESULT' 20 || fail "stranger peer hung"
grep -q 'SIGNAL got' "$WORK/stranger.log" && fail "the Tab5 answered a stranger"
grep -q "ignored a call from someone you haven't messaged" "$OUT/sim.log" || fail "stranger call not ignored"
echo "2: stranger ignored"

# 3. The peer calls with video: ring, answer (voice only), hang up from the Tab5.
SK=$PEER_SK DEBUG="${PDEBUG:-}" VIDEO=${V3-1} HANGUP=them node call_peer.mjs ws://127.0.0.1:$PORT call "$ME" >"$WORK/peer3.log" 2>&1 &
waitlog "$OUT/sim.log" 'ringing (' 20 || fail "no ring"
sleep 1
shot call_incoming
tap 500 1019 0.5             # Answer
waitn "$OUT/sim.log" 'audio connected' 2 30 || fail "answered call didn't connect"
sleep 2.5
shot call_voice_only
tap 360 1019 1               # Hang up
waitlog "$WORK/peer3.log" '^RESULT' 15 || fail "peer 3 didn't see the hang-up"
R3=$(result "$WORK/peer3.log"); echo "3: $R3"
[ "$(field "$R3" their_reason)" = hangUp ] || fail "expected hangUp"
[ "$(field "$R3" rx)" -gt 50 ] || fail "no audio on the answered call"
sleep 4.5

# 4. Your own TURN server and "Hide my IP".
if [ $HAVE_TURN = 1 ]; then
  tap 69 56 1.5; tap 69 56 1.5   # back to Messages, then home
  tap 360 731 3                  # Settings
  tap 360 666 1.5                # Calls
  tap 610 608 0.8                # Hide my IP
  tap 360 1066 1                 # Server
  xdotool type --delay 30 "$TURN_URL"; xdotool key Return; sleep 0.4
  xdotool type --delay 30 "$TURN_U"; xdotool key Return; sleep 0.4
  xdotool type --delay 30 "$TURN_P"; xdotool key Return; sleep 0.4
  tap 661 1221 1                 # close the keyboard
  shot call_settings
  tap 360 1182 1.5               # Save
  grep -rqaF -- "$TURN_P" "$WORK/data" && fail "TURN password stored in plain text"
  SK=$PEER_SK RELAY_ONLY=1 TURN="$TURN_URL" TURN_USER="$TURN_U" TURN_PASS="$TURN_P" SECS=4 \
    node call_peer.mjs ws://127.0.0.1:$PORT call "$ME" >"$WORK/peer4.log" 2>&1 &
  waitlog "$OUT/sim.log" 'ringing (voice)' 20 || fail "no ring with TURN"
  sleep 1                        # let the ringing screen draw
  tap 500 1019 0.5
  waitn "$OUT/sim.log" 'audio connected' 3 40 || fail "relay-only call didn't connect"
  waitlog "$WORK/peer4.log" '^RESULT' 30 || fail "peer 4 didn't finish"
  R4=$(result "$WORK/peer4.log"); echo "4: $R4"
  [ "$(field "$R4" their_candidates.host)" = 0 ] || fail "host candidates leaked with Hide my IP"
  [ "$(field "$R4" their_candidates.relay)" -ge 1 ] || fail "no relay candidate"
  [ "$(field "$R4" rx)" -gt 50 ] || fail "no audio through TURN"
else
  echo "4: skipped (no turnserver)"
fi
echo "CALL GUI TEST PASSED (screens in $OUT)"
