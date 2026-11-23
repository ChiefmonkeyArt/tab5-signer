# Cordn interop (stage 14, step 1)

Checks that a Tab5 written with [mls-rs](https://github.com/awslabs/mls-rs) can be a full member of a Torii Teams (Cordn) room created by Cordn's own ts-mls code, using Cordn's wire formats: raw KeyPackage, Welcome as MLSMessage, ChaCha20-Poly1305 payload seal keyed by the MLS exporter (`cordn` / `group-payload`), unsigned Nostr envelope, sender pubkey as authenticated data, and room metadata extension 0xC04D.

Run: `tools/cordn-interop/run.sh`

## Result (23 Nov 2026)

Cordn c07a83f (ts-mls 2.0.0-rc.12) with mls-rs 0.58 (67fc7e2): 14 of 14 checks pass.

- mls-rs key package accepted by Cordn; identity is the Nostr pubkey
- mls-rs joins from a ts-mls Welcome and reads the room name
- same payload key on both sides at every epoch
- messages both ways, envelope ids valid
- mls-rs adds a ts-mls member, who joins from the mls-rs Welcome
- mls-rs key update accepted; ts-mls rename and remove processed by mls-rs

Size on the ESP32-P4 (no_std, RustCrypto, `-Oz`, LTO): about 413 KB of code for MLS and its crypto, linked into a test ELF (437 KB minus a 24 KB baseline). Fits in the 1.6 MB free in the update slot.
