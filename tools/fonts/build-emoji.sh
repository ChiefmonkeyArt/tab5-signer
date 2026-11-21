#!/usr/bin/env bash
# Rebuilds ui/fonts/t5_emoji_28.c from OpenMoji's monochrome font
# (CC BY-SA 4.0, https://openmoji.org). The Tab5's text fonts fall back to
# it, so emoji in messages show as glyphs instead of boxes. One size serves
# the 24, 28 and 32 px text fonts, which keeps it to about 0.5 MB of flash.
#   tools/fonts/build-emoji.sh        (needs curl, unzip, node/npx)
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
VER=17.0.0
SHA=bfa18b01a9038fe06f0fe72c72bb6ad38e9de4d6ec99951e170f8e5cb776159a
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
curl -sSfL -o "$W/om.zip" "https://github.com/hfg-gmuend/openmoji/releases/download/$VER/openmoji-font.zip"
unzip -q -j "$W/om.zip" OpenMoji-black-glyf/OpenMoji-black-glyf.ttf -d "$W"
echo "$SHA  $W/OpenMoji-black-glyf.ttf" | sha256sum -c -
# The single-codepoint emoji people actually send: symbols, dingbats,
# pictographs, smileys, transport, and the newer supplemental blocks.
R="0x00A9,0x00AE,0x203C,0x2049,0x2139,0x2194-0x21AA,0x231A-0x23FF,0x24C2,0x25AA-0x25FE,0x2600-0x27BF,0x2934-0x2935"
R="$R,0x2B05-0x2B55,0x3030,0x303D,0x3297,0x3299,0x1F004,0x1F0CF,0x1F170-0x1F251,0x1F1E6-0x1F1FF,0x1F300-0x1F64F"
R="$R,0x1F680-0x1F6FF,0x1F7E0-0x1F7EB,0x1F90C-0x1F9FF,0x1FA70-0x1FAFF"
cd "$ROOT"
for s in 28; do
  npx -y lv_font_conv@1.5.3 --no-compress --no-prefilter --bpp 4 --size $s \
    --font "$W/OpenMoji-black-glyf.ttf" -r "$R" --format lvgl --lv-include lvgl.h \
    --lv-font-name t5_emoji_$s -o "ui/fonts/t5_emoji_$s.c"
  sed -i "s|$W/||g" "ui/fonts/t5_emoji_$s.c"   # no temp paths in the source
done
echo "built ui/fonts/t5_emoji_28.c (OpenMoji $VER)"
