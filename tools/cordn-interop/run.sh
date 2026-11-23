#!/usr/bin/env bash
# Stage 14 step 1: Cordn interop (ts-mls in Cordn's CLI code <-> mls-rs) and Tab5 size probe.
set -euo pipefail
D="$(cd "$(dirname "$0")" && pwd)"
CORDN_REV=c07a83f MLSRS_REV=67fc7e2
[ -d "$D/cordn" ] || git clone -q https://github.com/Cordn-msg/cordn "$D/cordn"
[ -d "$D/mls-rs" ] || git clone -q https://github.com/awslabs/mls-rs "$D/mls-rs"
git -C "$D/cordn" checkout -q "$CORDN_REV"; git -C "$D/mls-rs" checkout -q "$MLSRS_REV"
(cd "$D/cordn" && npx -y pnpm@10.17.1 install --frozen-lockfile >/dev/null)
[ -f "$D/tsx/node_modules/tsx/dist/esm/index.mjs" ] || (mkdir -p "$D/tsx" && echo "{}" > "$D/tsx/package.json" && npm i --prefix "$D/tsx" tsx >/dev/null)
(cd "$D/host" && cargo build --release -q)
cp "$D/interop.ts" "$D/cordn/packages/cli/src/zz-interop.ts"
(cd "$D/cordn" && RS_BIN="$D/host/target/release/cordn-interop" node --import "$D/tsx/node_modules/tsx/dist/esm/index.mjs" packages/cli/src/zz-interop.ts)
# Size on the ESP32-P4 (needs the IDF riscv32-esp-elf toolchain on PATH).
(cd "$D/p4" && cargo build --release -q)
if command -v riscv32-esp-elf-gcc >/dev/null; then
  F="-march=rv32imafc_zicsr_zifencei -mabi=ilp32f -Os -Wl,--gc-sections -specs=nosys.specs"
  (cd "$D/p4" && riscv32-esp-elf-gcc $F main.c target/riscv32imafc-unknown-none-elf/release/libcordn_mls_p4.a -o probe.elf 2>/dev/null \
    && riscv32-esp-elf-gcc $F base.c -o base.elf 2>/dev/null && riscv32-esp-elf-size probe.elf base.elf)
fi
