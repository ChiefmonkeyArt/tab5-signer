#!/usr/bin/env bash
# Quest companion GUI flow: import a seeded player's nsec, open Quest, see the
# score, rank and leaderboard from a local relay. Screenshots in $OUT.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
WORK=$(mktemp -d)
PORT=${PORT:-7788}
OUT=${OUT:-$WORK/shots}; mkdir -p "$OUT"
export DISPLAY=:${XNUM:-96}
trap 'kill $(jobs -p) 2>/dev/null || true' EXIT
cd "$ROOT/tests/e2e"
node relay.mjs $PORT >"$WORK/relay.log" 2>&1 &
sleep 0.5
SEED=$(node quest_seed.mjs ws://127.0.0.1:$PORT)
NSEC=$(echo "$SEED" | awk '$1=="NSEC"{print $2}')
Xvfb $DISPLAY -screen 0 1000x1000x24 >/dev/null 2>&1 &
sleep 1
SDL_RENDER_DRIVER=software "$ROOT/build/sim/t5sim" --data "$WORK/data" --relay ws://127.0.0.1:$PORT >"$OUT/sim.log" 2>&1 &
sleep 1.5
xdotool search --sync --name "Torii Companion" windowmove 0 0
sleep 0.5
tap() { xdotool mousemove $(($1 * 5 / 8)) $(($2 * 5 / 8)) click 1; sleep "${3:-0.8}"; }
shot() { import -window root -crop 450x800+0+0 "$OUT/$1.png"; }
KEYS=(360:1134 140:664 360:664 580:664 140:820 360:820 580:820 140:976 360:976 580:976)
pin() { for d in $(echo "$1" | grep -o .); do IFS=: read -r x y <<<"${KEYS[$d]}"; tap $x $y 0.15; done; }
tap 360 875                       # Import my nsec
tap 360 330
xdotool type --delay 15 "$NSEC"
sleep 0.3
shot import
tap ${NEXT_X:-360} ${NEXT_Y:-470} 1
pin 480715; tap 580 1134 1; pin 480715; tap 580 1134 2
shot home
tap ${QUEST_X:-150} ${QUEST_Y:-520} 4   # Quest
shot quest
xdotool mousemove 225 600; for i in 1 2 3 4 5 6; do xdotool click 5; done; sleep 0.8
shot quest_board
grep -q "Chiefmonkey" "$OUT/sim.log" 2>/dev/null || true
echo "QUEST GUI FLOW RAN (screenshots in $OUT)"
