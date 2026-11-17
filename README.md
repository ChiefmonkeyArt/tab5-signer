# Tab5 Signer

A Nostr signer and market companion for the M5Stack Tab5 (ESP32-P4, 720 x 1280 touchscreen).
Your nsec stays on the device. Apps such as Torii Quest ask to sign, and you tap Allow or Deny.

Status: works in the laptop simulator. Not yet tested on real Tab5 hardware.

| Home | Approve a request | Log in with code |
|---|---|---|
| ![home](docs/home.png) | ![approve](docs/approve.png) | ![bunker](docs/bunker.png) |
| ![quest](docs/quest.png) | ![mesh](docs/mesh.png) | |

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
- Private messages (NIP-17), the same kind 0xchat, Amethyst and Coracle use. Messages are sealed and gift-wrapped, so relays see neither who is talking nor what is said.
  - Start a chat by scanning someone's npub QR; "Show my code" shows yours.
  - "Publish" posts the device's message relays (kind 10050) so other apps know where to send. It is a public list of relays, nothing more.
  - Logs in to relays that ask (NIP-42), stores chats encrypted with a key from your nsec, and keeps a copy of what you send for your other devices.
  - One-to-one chats only for now; emoji show as boxes (the bundled font has Latin letters, £ and €, but no emoji).
- Torii Quest companion, beside the game on another screen:
  - "Scan Quest's code" logs Quest in with this device (Nostr Connect), so the game asks here before it signs anything.
  - Your score and rank, and the top 10, from the gamestr.io leaderboard (kind 30762, game torii-quest). People you follow get a tick.
  - Read-only: it posts nothing and shares no presence. Only scores signed by the player themselves count.
- Mesh messaging with no internet, through a Meshtastic radio (Heltec, T-Beam, RAK...) on your Wi-Fi:
  - Type the radio's address once. Chat on its primary channel and see which radios are in range.
  - Uses Meshtastic's own network API (port 4403), local network only. Messages are kept in memory, not saved.
  - Anyone with the channel key can read the channel, so it suits market news and meet-ups, not secrets.
- Optional hardening: flash encryption, Secure Boot v2, NVS encryption and an eFuse HMAC key. Off by default because it burns eFuses for good; see [docs/HARDENING.md](docs/HARDENING.md).

## Run the simulator on Linux (Zorin, Ubuntu, Debian)

```bash
sudo apt install -y git cmake ninja-build g++ pkg-config libsdl2-dev libmbedtls-dev libcjson-dev
git clone https://github.com/ChiefmonkeyArt/tab5-signer.git && cd tab5-signer
cmake -S . -B build -G Ninja && ninja -C build && ./build/sim/t5sim
```

Keys are kept in `~/.tab5-signer-sim`. Use `--data DIR` for a separate test identity and `--relay wss://...` to choose relays.
The simulator has no camera, so scan screens take a pasted code instead (one tap pastes from the laptop clipboard). Tap a text box and the laptop keyboard types into it.

## Build and flash the Tab5 firmware

Needs ESP-IDF 5.5 ([install guide](https://docs.espressif.com/projects/esp-idf/en/stable/esp32p4/get-started/linux-macos-setup.html)). Plug the Tab5 into USB-C, then:

```bash
cd firmware && . ~/esp/esp-idf/export.sh && idf.py set-target esp32p4 build flash monitor
```

First boot: create or import a key, choose a PIN, then Settings > Wi-Fi.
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
tests/quest/run.sh; tests/gui/quest.sh            # Quest leaderboard from a seeded local relay
tests/mesh/run.sh; tests/gui/mesh.sh              # mesh chat with a pretend Meshtastic radio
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
- `third_party/` libsecp256k1 0.7.1, LVGL 9.2.2, quirc

## Plan

1. Signer and simulator (done)
2. Camera QR scanning on the Tab5 (done, untested on hardware)
3. Market stall till: Lightning invoices over NWC, Cashu ecash, signed receipts (done, untested on hardware)
4. Private messages (NIP-17) (done, untested on hardware)
5. Torii Quest companion (done; logging in needs Quest to offer Nostr Connect)
6. Mesh messaging over Meshtastic, and opt-in hardening (done, untested on hardware)
7. Next ideas: over-the-air updates (needed before release-mode flash encryption), FIPS mesh transport, group chats

## Credits

Inspired by the [LNbits nsec remote signer](https://github.com/lnbits/nsec-remote-signer) (MIT). Written fresh; this version encrypts the key, removes the default PIN and verifies relay TLS.

Camera drivers (esp_video, esp_cam_sensor, esp_sccb_intf, esp_ipa) are copied from M5Stack's Tab5 firmware and keep their Espressif licences. QR decoding uses [quirc](https://github.com/dlbeer/quirc) (ISC). Fonts are Montserrat (SIL OFL, `ui/fonts/Montserrat-OFL.txt`), built into the firmware. Bitcoin prices come from [mempool.space](https://mempool.space).

MIT licence.
