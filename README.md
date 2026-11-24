# Torii Companion

A privacy-first Nostr companion that runs on the M5Stack Tab5 (ESP32-P4, 720 x 1280 touchscreen): signer, market till, messages, Quest, mesh and a voice line to your own AI agent.
Your nsec stays on the device. Apps such as Torii Quest ask to sign, and you tap Allow or Deny.

Torii Companion is an independent project, not made or endorsed by M5Stack. The repository and the `t5sim`/`t5cli` binaries keep their original names.

Status: works in the laptop simulator. Not yet tested on real Tab5 hardware.

| Home | Approve a request | Log in with code |
|---|---|---|
| ![home](docs/home.png) | ![approve](docs/approve.png) | ![bunker](docs/bunker.png) |
| ![quest](docs/quest.png) | ![mesh](docs/mesh.png) | ![clanker](docs/clanker.png) |

## What works

- NIP-46 remote signing (bunker:// code on screen, or scan the app's nostrconnect:// code)
- Tap to allow, deny, or always allow one event kind per app. Profile, follows, zaps and wallet events always ask.
- NIP-44 v2 and NIP-04 encrypt and decrypt for apps
- nsec encrypted with your PIN plus a device secret (AES-256-GCM). No default PIN. 10 wrong tries wipes the key.
- Relays use verified TLS (plain ws:// only on your own network)
- Auto-lock after 5 minutes
- Camera QR scanning on the Tab5 (quirc decoder, live preview). The simulator takes a pasted code instead.
- Market stall till: type a price in £, € or $ (or sats), take Lightning by NWC or Cashu ecash, show a signed receipt QR.
  - Lightning: connect your wallet's Nostr Wallet Connect code. Make it a receive-only connection if your wallet allows it (Alby Hub does); the till only creates and checks invoices.
  - Ecash: scan the customer's Cashu token. You approve each new mint once. Tokens are swapped at the mint straight away, so a copied token can't be spent twice. "Move to my wallet" shows a QR to sweep it to your phone.
  - Sales, settings and ecash are stored encrypted with a key from your nsec, so the till only opens when the device is unlocked.
  - Bitcoin price from mempool.space, refreshed every 5 minutes.
- Private messages (NIP-17), the same kind 0xchat, Amethyst and Coracle use. Messages are sealed and gift-wrapped, so relays see neither who is talking nor what is said. Group chats of up to 13 people work the same way, and open in 0xchat and other NIP-17 apps. Emoji show as built-in line-art glyphs, with no downloads.
  - Start a chat by scanning someone's npub QR; "Show my code" shows yours.
  - "Publish" posts the device's message relays (kind 10050) so other apps know where to send. It is a public list of relays, nothing more.
  - Logs in to relays that ask (NIP-42), stores chats encrypted with a key from your nsec, and keeps a copy of what you send for your other devices.
- Torii Quest companion, beside the game on another screen:
  - "Scan Quest's code" logs Quest in with this device (Nostr Connect), so the game asks here before it signs anything.
  - Your score and rank, and the top 10, from the gamestr.io leaderboard (kind 30762, game torii-quest). People you follow get a tick.
  - Read-only: it posts nothing and shares no presence. Only scores signed by the player themselves count.
- Mesh messaging with no internet, through a Meshtastic radio (Heltec, T-Beam, RAK...) on your Wi-Fi:
  - Type the radio's address once. Chat on its primary channel and see which radios are in range.
  - Uses Meshtastic's own network API (port 4403), local network only. Messages are kept in memory, not saved.
  - Anyone with the channel key can read the channel, so it suits market news and meet-ups, not secrets.
- Talk to your clanker (your own AI agent) by text or voice:
  - Works with any OpenAI-compatible server: Ollama or llama.cpp at home, LocalAI, speaches, or a hosted API.
  - Type, or hold "Hold to talk" and speak. Speech goes to the server's Whisper endpoint; replies can be read aloud through its speech endpoint (Piper and others).
  - Signs in with this device's npub (NIP-98), so no password is stored. A Bearer API key, or nothing on your home network, also work.
  - `tools/clanker-gateway` is a small Node server for your own box: it lets only your npub in and passes requests to your AI server, so its API key never leaves home.
  - Settings are stored encrypted with a key from your nsec. The conversation stays in memory only and is gone when the device locks.
- Voice calls with 0xchat and other Tab5s, from any one-to-one chat. Only people you've written to can ring it (or anyone, if you choose); a call with video is answered with voice. End to end encrypted (DTLS-SRTP), signalled by NIP-17 gift wraps, with echo cancelling. Add your own TURN server for calls across strict routers, and "Hide my IP" to send all audio through it. See [docs/CALLS.md](docs/CALLS.md).
- Torii Teams rooms (Settings > Torii Teams, or the Teams app): type your team's domain once, then chat in the rooms a room admin adds this Tab5 to, or scan a room's code and ask to join. Rooms are end-to-end encrypted with MLS through the team's own Cordn server; replies, reactions, edits and deletes show as they do in Torii Teams, and pictures, files and polls open there. The Tab5 joins with its own key and shows in Torii Teams as "<your name>'s Tab5". Rooms are stored sealed with a key from your nsec. See [docs/TEAMS.md](docs/TEAMS.md).
- WireGuard VPN to your own server (Settings > WireGuard VPN): make the key on the Tab5 or scan a config QR; split or full tunnel, with an option to block traffic if the tunnel drops. Settings are sealed with a key from your nsec. See [docs/WIREGUARD.md](docs/WIREGUARD.md).
- Optional hardening: flash encryption, Secure Boot v2, NVS encryption and an eFuse HMAC key. Off by default because it burns eFuses for good; see [docs/HARDENING.md](docs/HARDENING.md).

## Run the simulator on Linux (Zorin, Ubuntu, Debian)

```bash
sudo apt install -y git cmake ninja-build g++ pkg-config libsdl2-dev libmbedtls-dev libcjson-dev
git clone https://github.com/ChiefmonkeyArt/tab5-signer.git && cd tab5-signer
cmake -S . -B build -G Ninja && ninja -C build && ./build/sim/t5sim
```

Keys are kept in `~/.torii-companion-sim` (an existing `~/.tab5-signer-sim` is still used, so old keys keep working). Use `--data DIR` for a separate test identity and `--relay wss://...` to choose relays.
The simulator has no camera, so scan screens take a pasted code instead (one tap pastes from the laptop clipboard). Tap a text box and the laptop keyboard types into it.
The clanker uses the laptop microphone and speakers. `--mic-wav FILE` sends a WAV file instead of the mic, and `--speaker-out FILE` also saves each spoken reply.

## Run your clanker gateway

On the machine that runs your AI (for example next to Ollama), with Node 20 or newer:

```bash
cd tools/clanker-gateway && npm install
ALLOW=npub1yourdevice UPSTREAM=http://127.0.0.1:11434/v1 PUBLIC_URL=https://ai.example.com/v1 node gateway.mjs
```

On the Tab5: Clanker > setup, address `https://ai.example.com/v1`, sign in with "This device's npub". The setup screen shows the npub to put in `ALLOW`.
Put it behind HTTPS (Caddy, a Tailscale or WireGuard address, or plain http on your own network). Speech needs a server with `/audio/transcriptions` and `/audio/speech`, such as [speaches](https://github.com/speaches-ai/speaches) or LocalAI.

## Install on a Tab5 from Chrome

No toolchain needed on the computer you flash from: build once, then open the installer page.

```bash
cd tools/web-installer && ./build.sh && python3 -m http.server -d site 8000
```

Open http://localhost:8000 in Chrome, Edge or Chromium. Put the Tab5 in download mode (plug in USB-C, hold Reset until the green light blinks), then Connect and Install. The page keeps showing the Tab5's log afterwards; "Save log" makes a file for bug reports. Then work through [docs/HARDWARE-TEST.md](docs/HARDWARE-TEST.md).

## Updates over Wi-Fi

Settings > Updates checks Nostr relays for a release signed by the publisher key built into the firmware, downloads it into the spare slot, checks its size and SHA-256, and restarts. If the new version doesn't start, or you don't unlock it with your PIN, the Tab5 goes back to the old one. Builds with no publisher key never update over Wi-Fi. See [docs/UPDATES.md](docs/UPDATES.md).

## Build and flash the Tab5 firmware

Needs ESP-IDF 5.5 ([install guide](https://docs.espressif.com/projects/esp-idf/en/stable/esp32p4/get-started/linux-macos-setup.html)). Plug the Tab5 into USB-C, then:

```bash
cd firmware && . ~/esp/esp-idf/export.sh && idf.py set-target esp32p4 build flash monitor
```

First boot: create or import a key, choose a PIN, then Settings > Wi-Fi. The version shown in Settings comes from the `VERSION` file.
The display and Wi-Fi drivers come from M5Stack's own Tab5 firmware (MIT), so all three panel types (ILI9881C, ST7123, ST7121) are handled.
Flash encryption and secure boot are off until stage 6; until then treat the Tab5 as a test device.

## Tests

```bash
./build/test_core tests/nip44.vectors.json        # crypto, NIP-01/19/44, vault, signer
(cd tests/e2e && npm install && ./run.sh)         # nostr-tools client logs in both ways
tests/gui/run.sh                                  # taps through the simulator (needs Xvfb xdotool xclip imagemagick)
tests/till/run.sh                                 # Cashu receive, recovery and spent checks against a local mint
tests/till/run_nwc.sh                             # Lightning over NWC with a mock wallet (NIP-44 and NIP-04)
tests/gui/till_ecash.sh; tests/gui/till_lightning.sh   # till screens, screenshots printed at the end
tests/dm/run.sh                                   # messages: two Tab5 users and a nostr-tools user, with and without relay AUTH
tests/gui/dm.sh                                   # messages screens with a nostr-tools user
tests/gui/group.sh                                # group chat with two nostr-tools users
tests/quest/run.sh; tests/gui/quest.sh            # Quest leaderboard from a seeded local relay
tests/mesh/run.sh; tests/gui/mesh.sh              # mesh chat with a pretend Meshtastic radio
tests/clanker/run.sh; tests/gui/clanker.sh        # text and voice with the gateway in mock mode (NIP-98 checked)
tests/update/run.sh; tests/gui/update.sh          # signed releases, bad hash/size/publisher refused, update and self-test screens
tests/fips/run.sh; tests/fips/dm.sh; tests/gui/fips.sh   # FIPS mesh: needs a FIPS daemon, see docs/FIPS.md
tests/gui/vpn.sh                                  # WireGuard screens and sealed settings (the tunnel itself runs on the Tab5)
tests/gui/call.sh                                 # voice calls with a 0xchat-style peer: out, stranger, video offer, relay-only TURN
tests/cordn/run.sh                                # Torii Teams rooms: Cordn coordinator and MLS with a Cordn (ts-mls) member
tests/teams/run.sh                                # Teams service: setup lookup, joins, replies, reactions, edits, removal, restart, device claim
tests/gui/teams.sh                                # Teams screens with a two-person team: rooms, reply, react, room info, scan to join
```

The Cashu tests need a local [Nutshell](https://github.com/cashubtc/nutshell) mint with its fake Lightning backend:

```bash
uv venv -p python3.12 /tmp/nutvenv && uv pip install -p /tmp/nutvenv/bin/python cashu "marshmallow<4" "limits<4"
```

## Layout

- `core/` signer logic shared by the laptop and the Tab5 (C++17, libsecp256k1, mbedTLS, cJSON)
- `ui/` LVGL 9 touch interface, shared too
- `sim/` laptop simulator (SDL2) and `t5cli`, a no-screen version
- `firmware/` ESP-IDF project for the Tab5
- `fips/` FIPS mesh node and `mls/` MLS room member (Rust, linked as one library)
- `tools/clanker-gateway/` NIP-98 gateway in front of your AI server
- `tools/web-installer/` flash from Chrome over USB-C and save the log
- `tools/release/` sign and publish a firmware release (NIP-94)
- `third_party/` libsecp256k1 0.7.1, LVGL 9.2.2, quirc, libpeer, libsrtp 2.6.0, speexdsp

## Plan

1. Signer and simulator (done)
2. Camera QR scanning on the Tab5 (done, untested on hardware)
3. Market stall till: Lightning invoices over NWC, Cashu ecash, signed receipts (done, untested on hardware)
4. Private messages (NIP-17) (done, untested on hardware)
5. Torii Quest companion (done; logging in needs Quest to offer Nostr Connect)
6. Mesh messaging over Meshtastic, and opt-in hardening (done, untested on hardware)
7. Talk to your clanker by text and voice (done, untested on hardware)
8. Day-one kit (browser installer, self-test screen, hardware checklist) and signed updates over Wi-Fi with rollback (done, untested on hardware)
9. Group chats (NIP-17 groups; done, untested on hardware)
10. Emoji in messages (done)
11. FIPS mesh transport for private messages (done, untested on hardware; see [docs/FIPS.md](docs/FIPS.md))
12. WireGuard VPN to your own server (done, untested on hardware; see [docs/WIREGUARD.md](docs/WIREGUARD.md))
13. Voice calls with 0xchat, with your own TURN server (done, untested on hardware; see [docs/CALLS.md](docs/CALLS.md))
14. Torii Teams rooms over Cordn and MLS (done, untested on hardware; see [docs/TEAMS.md](docs/TEAMS.md))

## Credits

Inspired by the [LNbits nsec remote signer](https://github.com/lnbits/nsec-remote-signer) (MIT). Written fresh; this version encrypts the key, removes the default PIN and verifies relay TLS.

Camera drivers (esp_video, esp_cam_sensor, esp_sccb_intf, esp_ipa) are copied from M5Stack's Tab5 firmware and keep their Espressif licences. QR decoding uses [quirc](https://github.com/dlbeer/quirc) (ISC). Calls use [libpeer](https://github.com/sepfy/libpeer) (MIT, with security and TURN fixes listed in `third_party/libpeer/VENDORED.md`), [libsrtp](https://github.com/cisco/libsrtp) (BSD-3-Clause) and [speexdsp](https://gitlab.xiph.org/xiph/speexdsp) (BSD-3-Clause). Fonts are Montserrat (SIL OFL, `ui/fonts/Montserrat-OFL.txt`) and [OpenMoji](https://openmoji.org) emoji (CC BY-SA 4.0, `ui/fonts/OpenMoji-LICENSE.txt`, rebuilt with `tools/fonts/build-emoji.sh`), built into the firmware. Bitcoin prices come from [mempool.space](https://mempool.space).

MIT licence.
