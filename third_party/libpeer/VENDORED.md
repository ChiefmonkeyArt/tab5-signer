# libpeer (vendored)

- Upstream: https://github.com/sepfy/libpeer (MIT, see `LICENSE`)
- Commit: 5b849de (2026-08-23)
- Copied: `src/` and `include/`. `peer_signaling.c` and `ssl_transport.c`
  (MQTT/HTTP signalling) are not compiled; calls are signalled over Nostr.
- Build flags (both builds): `CONFIG_USE_USRSCTP=0 DISABLE_PEER_SIGNALING=1
  AGENT_MAX_CANDIDATES=20 LOG_REDIRECT=1`; the Tab5 adds `CONFIG_USE_LWIP=1`.

## T5 patches

Every change is marked `T5:` in the source.

Security
- STUN parser rewritten with bounds checks; attribute writes keep room for
  MESSAGE-INTEGRITY and FINGERPRINT, padding is zeroed, the TURN key is never logged.
- STUN transaction ids and ICE credentials from the system CSPRNG
  (`getrandom`, `esp_fill_random`) instead of a constant / `rand()`.
- ICE candidate parsing with field widths (no `sscanf` overflow); remote SDP
  lines are cut at the buffer size; only `sha-256` fingerprints accepted.
- Remote candidates, local candidates and pairs are bounded.
- mDNS (`.local`) candidates are skipped: the lookup blocked for seconds and
  its parser wasn't bounded.
- DTLS: the DRBG is seeded before the cookie setup uses it; SRTP key material
  is wiped once libsrtp has it; a disabled block that printed the keys is gone.
- `addr_equal` really compares addresses (it always matched).
- RTP: CSRCs, header extensions and padding are skipped properly.

Calls
- TURN client rewritten (RFC 8656, UDP): allocation with long-term
  credentials, permissions per peer, refresh, release on close, and
  unwrapping of relayed data.
- `relay_only`: offer and use only TURN relay candidates ("Hide my IP").
- Answers as the DTLS server (`a=setup:passive`) unless the offer is passive.
- ICE checks are timed rather than counted in loop passes; best pairs first;
  a pair the peer just reached us on is checked next; answers go back the way
  the request came (relay or direct).
- Monotonic millisecond clock (the wall clock jumps when the Tab5 syncs time).
- Short non-STUN packets are logged at debug level, not as errors.
