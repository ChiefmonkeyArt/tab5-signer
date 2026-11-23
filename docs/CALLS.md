# Voice calls

The Tab5 makes and takes encrypted voice calls with
[0xchat](https://github.com/0xchat-app) and other Tab5s, using the same
Nostr call signals 0xchat uses. There is no phone number and no call server:
the call is set up through your Nostr relays and the audio goes straight
between the two devices, or through your own TURN server if you set one up.

- Call from a one-to-one chat: tap the phone button in the chat's header.
- Calls ring while the Tab5 is unlocked. A locked Tab5 doesn't ring.
- Voice only. If someone calls with video, the Tab5 answers with voice and
  turns the video down.
- Audio is G.711 A-law (PCMA) at 8 kHz, which 0xchat offers on every call,
  with echo cancelling, noise suppression and automatic gain (speexdsp).
- Signals are NIP-17 gift wraps (kind 25050 inside, 1059 outside), so relays
  see neither who is calling nor when. Audio is DTLS-SRTP, end to end.

Status: tested in the simulator against a 0xchat-style peer (see
`tests/gui/call.sh`); not yet tested on a Tab5 (see the Calls items in
[HARDWARE-TEST.md](HARDWARE-TEST.md)).

## Who can ring the Tab5

By default only people you've written to ring the Tab5: there must be a
one-to-one chat where you have sent at least one message. Calls from anyone
else are dropped without a reply, so a stranger can't even learn that the
Tab5 is online.

Settings > Calls > Anyone can call turns this off. Take calls turns calls
off altogether.

## Your own TURN server

Without one, calls work when both devices are on the same network or behind
simple home routers. Phones on mobile data, and strict routers, need a relay.
The Tab5 never uses anyone else's server: it only talks to the STUN or TURN
server you enter.

On your VPS (Debian or Ubuntu), install coturn:

```bash
sudo apt install coturn
```

Write `/etc/turnserver.conf` (replace the address, realm and password):

```bash
sudo tee /etc/turnserver.conf >/dev/null <<'EOF'
listening-port=3478
external-ip=203.0.113.10
realm=turn.example.org
lt-cred-mech
user=tab5:CHANGE-THIS-PASSWORD
min-port=49160
max-port=49200
no-tcp
no-tls
no-dtls
no-cli
no-multicast-peers
denied-peer-ip=10.0.0.0-10.255.255.255
denied-peer-ip=172.16.0.0-172.31.255.255
denied-peer-ip=192.168.0.0-192.168.255.255
EOF
sudo systemctl enable --now coturn
```

Open the ports:

```bash
sudo ufw allow 3478/udp
sudo ufw allow 49160:49200/udp
```

On the Tab5: Settings > Calls > Your TURN server.

- Server: `turn:203.0.113.10:3478` (or `turn:turn.example.org:3478`)
- User and Password: as in `user=` above.

UDP only for now (`turns:` and TCP aren't supported). The settings, password
included, are stored sealed with a key from your nsec (AES-256-GCM).

If your phone app lets you set ICE servers, give it the same server so both
sides can use it.

## Hide my IP

With Hide my IP (relay only) on, the Tab5 offers and uses only its relay
address on your TURN server. The other side sees your VPS, never your home
address. It needs a TURN server; without one, calls won't start and the
screen says so.

## Libraries

- [libpeer](https://github.com/sepfy/libpeer) (MIT) for WebRTC, with a
  rewritten TURN client and security fixes (bounded STUN and ICE parsing,
  random transaction ids, DTLS seeding and key wiping); see
  `third_party/libpeer/VENDORED.md`.
- [libsrtp](https://github.com/cisco/libsrtp) 2.6.0 (BSD-3-Clause) on mbedTLS.
- [speexdsp](https://gitlab.xiph.org/xiph/speexdsp) (BSD-3-Clause) for the
  echo canceller.

## Test it

```bash
(cd tests/e2e && npm install)
tests/gui/call.sh
```

It runs four calls against `tests/e2e/call_peer.mjs` (nostr-tools gift wraps
and werift WebRTC, like 0xchat): the Tab5 calls out; a stranger is ignored;
a video call is answered with voice; and, if coturn's `turnserver` is
installed, a relay-only call through a local TURN server.
