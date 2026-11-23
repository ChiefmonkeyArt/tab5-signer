# Cordn client test (stage 14, step 2)

The Tab5's coordinator client (`core/src/cvm.cpp`, `core/src/cordn.cpp`) against a real
[cordn-rs](https://github.com/Cordn-msg/cordn-rs) coordinator on a local relay. Alice is a
Torii Teams member using Cordn's own client code (gift-wrapped transport, ts-mls). The Tab5
side uses the mls-rs interop driver as its MLS engine until the on-device library lands.

Run: `tests/cordn/run.sh` (set `CORDN_SERVER_BIN` to skip building cordn-rs).

## What it covers

- ContextVM tool calls as kind 25910, gift-wrapped (kind 21059, one-time key, NIP-44), stateless
- stable key (the device, via the Signer) for key packages and welcomes; per-session ephemeral key for room traffic
- publish, list, take (checked against the owner's signed publication), welcomes with `after`, acknowledging welcomes
- room messages both ways, emoji, 75 KB read back through one oversized transfer (CEP-22 chunks, SHA-256 checked)
- coordinator errors returned; plain (unencrypted) transport

## Result (23 Nov 2026)

cordn-rs v0.5.1-next.3, Cordn c07a83f, mls-rs 0.58: Tab5 28/28, Alice 4/4.
