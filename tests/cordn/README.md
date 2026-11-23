# Cordn test (stage 14)

The Tab5's Cordn side against a real [cordn-rs](https://github.com/Cordn-msg/cordn-rs)
coordinator on a local relay: the coordinator client (`core/src/cvm.cpp`, `core/src/cordn.cpp`)
and the on-device MLS member (`mls/`, `core/src/mls.cpp`). Alice is a Torii Teams member using
Cordn's own client code (gift-wrapped transport, ts-mls).

Run: `tests/cordn/run.sh` (set `CORDN_SERVER_BIN` to skip building cordn-rs).

## What it covers

- ContextVM tool calls as kind 25910, gift-wrapped (kind 21059, one-time key, NIP-44), stateless
- stable key (the device, via the Signer) for key packages and welcomes; per-session ephemeral key for room traffic
- publish, list, take (checked against the owner's signed publication), welcomes with `after`, acknowledging welcomes
- MLS on the Tab5: key package, join from a Welcome, room name and admins (extension 0xC04D), save and reload of the state blob
- Cordn envelopes: id identical to nostr-tools, no sig, pubkey = authenticated sender = MLS credential
- room messages both ways, emoji, a kind 7 reaction, 75 KB read back through one oversized transfer
- a Tab5 self-update commit that Alice applies, then messages in the new epoch
- coordinator errors returned; plain (unencrypted) transport

## Result (23 Nov 2026)

cordn-rs v0.5.1-next.3, Cordn c07a83f, mls-rs 67fc7e2: Tab5 42/42, Alice 5/5.
