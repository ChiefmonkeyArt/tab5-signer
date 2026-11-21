#!/usr/bin/env bash
# Builds the installer into site/: the page, bundled esptool-js, and the
# firmware from ../../firmware/build (run `idf.py build` there first).
# Serve it locally and open it in Chrome:
#   ./build.sh && python3 -m http.server -d site 8000   ->  http://localhost:8000
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
FW=${FW:-$HERE/../../firmware/build}
cd "$HERE"
[ -d node_modules ] || npm install --silent
rm -rf site && mkdir -p site/firmware
cp src/index.html src/style.css site/
npx esbuild src/app.js --bundle --minify --format=iife --target=chrome100 --outfile=site/app.js --log-level=warning
[ -f "$FW/flash_args" ] || { echo "no firmware build at $FW (run idf.py build)"; exit 1; }
VERSION=$(cat ../../VERSION)
PARTS=""
# flash_args: first line is options, then "<offset> <file>" pairs.
while read -r off file; do
  case "$off" in 0x*) ;; *) continue ;; esac
  name=$(basename "$file")
  cp "$FW/$file" "site/firmware/$name"
  sum=$(sha256sum "site/firmware/$name" | cut -d' ' -f1)
  PARTS="$PARTS${PARTS:+,}{\"path\":\"$name\",\"offset\":$((off)),\"sha256\":\"$sum\"}"
done < "$FW/flash_args"
printf '{"version":"%s","chip":"ESP32-P4","parts":[%s]}\n' "$VERSION" "$PARTS" > site/firmware/manifest.json
echo "site/ ready: Torii Companion $VERSION ($(ls site/firmware | wc -l) files)"
