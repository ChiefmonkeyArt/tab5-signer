#!/usr/bin/env bash
# Clanker GUI flow with the mock gateway: set the address, type a question,
# then hold the mic (a WAV file stands in for the laptop microphone).
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
WORK=$(mktemp -d)
PORT=${PORT:-8796}
OUT=${OUT:-$WORK/shots}; mkdir -p "$OUT"
export DISPLAY=:${XNUM:-96}
trap 'kill $(jobs -p) 2>/dev/null || true' EXIT
[ -d "$ROOT/tools/clanker-gateway/node_modules" ] || (cd "$ROOT/tools/clanker-gateway" && npm install --silent)
ALLOW='*' MOCK=1 PORT=$PORT node "$ROOT/tools/clanker-gateway/gateway.mjs" >"$WORK/gw.log" 2>&1 &
# One second of 440 Hz at 16 kHz as the "voice".
node -e '
const r=16000,n=r,b=Buffer.alloc(44+n*2);b.write("RIFF",0);b.writeUInt32LE(36+n*2,4);b.write("WAVEfmt ",8);
b.writeUInt32LE(16,16);b.writeUInt16LE(1,20);b.writeUInt16LE(1,22);b.writeUInt32LE(r,24);b.writeUInt32LE(r*2,28);
b.writeUInt16LE(2,32);b.writeUInt16LE(16,34);b.write("data",36);b.writeUInt32LE(n*2,40);
for(let i=0;i<n;i++)b.writeInt16LE(Math.round(5000*Math.sin(2*Math.PI*440*i/r)),44+i*2);
require("fs").writeFileSync(process.argv[1],b)' "$WORK/voice.wav"
Xvfb $DISPLAY -screen 0 1000x1000x24 >/dev/null 2>&1 &
sleep 1
SDL_AUDIODRIVER=dummy SDL_RENDER_DRIVER=software "$ROOT/build/sim/t5sim" --data "$WORK/data" \
  --mic-wav "$WORK/voice.wav" --speaker-out "$WORK/reply.wav" >"$OUT/sim.log" 2>&1 &
sleep 1.5
xdotool search --sync --name "Torii Companion" windowmove 0 0
sleep 0.5
tap() { xdotool mousemove $(($1 * 5 / 8)) $(($2 * 5 / 8)) click 1; sleep "${3:-0.8}"; }
hold() { xdotool mousemove $(($1 * 5 / 8)) $(($2 * 5 / 8)) mousedown 1; sleep "$3"; shot "$4"; xdotool mouseup 1; }
shot() { import -window root -crop 450x800+0+0 "$OUT/$1.png"; }
KEYS=(360:1134 140:664 360:664 580:664 140:820 360:820 580:820 140:976 360:976 580:976)
pin() { for d in $(echo "$1" | grep -o .); do IFS=: read -r x y <<<"${KEYS[$d]}"; tap $x $y 0.15; done; }
tap 360 750; pin 480715; tap 580 1134 1; pin 480715; tap 580 1134 2
shot home
tap ${TILE_X:-568} ${TILE_Y:-489} 1          # Clanker
shot setup
tap 360 ${TA_Y:-290}
xdotool type --delay 20 "http://127.0.0.1:$PORT/v1"
sleep 0.3
xdotool key Return
sleep 0.5
shot setup_typed
tap 360 ${SAVE_Y:-1059} 1.5                 # Save
shot chat_empty
tap 300 ${MSG_Y:-1076}                       # message box -> keyboard
xdotool type --delay 30 "What can you do offline?"
xdotool key Return
sleep 2.5
shot chat_text
tap 40 ${KB_CLOSE_Y:-1240} 0.6 || true
hold 360 ${MIC_Y:-1205} 1 listening
sleep 3
shot chat_voice
cat "$WORK/gw.log"
grep -q "last=What can you do offline?" "$WORK/gw.log"
grep -q "STT model=whisper-1 samples=16000" "$WORK/gw.log"
grep -q "TTS voice=alloy" "$WORK/gw.log"
[ -s "$WORK/reply.wav" ]
echo "CLANKER GUI FLOW RAN (screenshots in $OUT)"
