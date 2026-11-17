#!/usr/bin/env bash
# Screenshots of the till screens in the simulator (hidden X screen).
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
OUT=${OUT:-$(mktemp -d)}; mkdir -p "$OUT"
export DISPLAY=:${XNUM:-97}
trap 'kill $(jobs -p) 2>/dev/null || true' EXIT
Xvfb $DISPLAY -screen 0 1000x1000x24 >/dev/null 2>&1 &
sleep 1
SDL_RENDER_DRIVER=software "$ROOT/build/sim/t5sim" --data "$OUT/data" --relay ws://127.0.0.1:1 >"$OUT/sim.log" 2>&1 &
sleep 1.5
xdotool search --sync --name "Torii Companion" windowmove 0 0
sleep 0.5
tap() { xdotool mousemove $(($1 * 5 / 8)) $(($2 * 5 / 8)) click 1; sleep "${3:-0.6}"; }
shot() { import -window root -crop 450x800+0+0 "$OUT/$1.png"; }
KEYS=(360:1134 140:664 360:664 580:664 140:820 360:820 580:820 140:976 360:976 580:976)
pin() { for d in $(echo "$1" | grep -o .); do IFS=: read -r x y <<<"${KEYS[$d]}"; tap $x $y 0.15; done; }
ok() { tap 580 1134 "${1:-1}"; }
tap 360 750; pin 480715; ok; pin 480715; ok 2
shot home
for step in ${STEPS:-}; do
  case $step in clip:*) xclip -selection clipboard -loops 1 <"${step#clip:}" & sleep 0.3;; shot:*) shot "${step#shot:}";; wait:*) sleep "${step#wait:}";; *) IFS=, read -r x y <<<"$step"; tap $x $y 1;; esac
done
echo "OUT=$OUT"
