# Tab5 Signer

A Nostr signer and market companion for the M5Stack Tab5 (ESP32-P4, 720 x 1280 touchscreen).
Your nsec stays on the device. Apps such as Torii Quest ask to sign, and you tap Allow or Deny.

Status: works in the laptop simulator. Not yet tested on real Tab5 hardware.

| Home | Approve a request | Log in with code |
|---|---|---|
| ![home](docs/home.png) | ![approve](docs/approve.png) | ![bunker](docs/bunker.png) |

## What works

- NIP-46 remote signing (bunker:// code on screen, or scan the app's nostrconnect:// code)
- Tap to allow, deny, or always allow one event kind per app. Profile, follows, zaps and wallet events always ask.
- NIP-44 v2 and NIP-04 encrypt and decrypt for apps
- nsec encrypted with your PIN plus a device secret (AES-256-GCM). No default PIN. 10 wrong tries wipes the key.
- Relays use verified TLS (plain ws:// only on your own network)
- Auto-lock after 5 minutes
- Camera QR scanning on the Tab5 (quirc decoder, live preview). The simulator takes a pasted code instead.
- Market till: type an amount in sats, take Lightning or Cashu ecash, see today's sales, show a signed receipt QR

## The till

![till screens](docs/till_screens.png)

- Lightning: connect your own wallet once with a Nostr Wallet Connect code (NIP-47, receive-only is enough). The till makes the invoice and shows "Paid" when your wallet sees it. Sats go straight to your wallet.
- Ecash: scan the customer's Cashu token. The first time a mint is seen you choose whether to trust it. The till swaps the token at the mint at once, so it can't be spent twice. Mint fees are shown.
- Ecash collected stays on the Tab5, encrypted. Settings > Move to my wallet shows it as one cashuB QR for your phone wallet.
- Each sale gets a receipt signed with your Nostr key (kind 30078). It is shown as a QR, not published.
- Sales, wallet code and ecash are stored encrypted to your key (NIP-44), so they're only readable while unlocked.

Try it without real sats:

```bash
(cd tests/e2e && npm install && node demo-wallet.mjs wss://nos.lol 8)   # prints a fake wallet code; invoices "pay" after 8 s
./build/t5faketoken https://testnut.cashu.space 2100                     # prints a test ecash token (fake sats)
```

Limits for now: sats only (no fiat prices); locked (P2PK) ecash is refused; if the Tab5 loses Wi-Fi mid-swap the ecash can be lost (no NUT-09 restore yet); NWC requests use NIP-04 encryption, which every wallet supports.

## Run the simulator on Linux (Zorin, Ubuntu, Debian)

```bash
sudo apt install -y git cmake ninja-build g++ pkg-config libsdl2-dev libmbedtls-dev libcjson-dev
git clone https://github.com/ChiefmonkeyArt/tab5-signer.git && cd tab5-signer
cmake -S . -B build -G Ninja && ninja -C build && ./build/sim/t5sim
```

Keys are kept in `~/.tab5-signer-sim`. Use `--data DIR` for a separate test identity and `--relay wss://...` to choose relays.
The simulator has no camera, so "Scan the app's code" takes a pasted nostrconnect:// code (one tap pastes from the laptop clipboard).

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
./build/test_core tests/nip44.vectors.json        # crypto, NIP-01/19/44, vault, signer, Cashu, till
(cd tests/e2e && npm install && ./run.sh)         # nostr-tools client logs in both ways
tests/gui/run.sh                                  # taps through the simulator (needs Xvfb xdotool xclip imagemagick)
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
4. Private messages (NIP-17)
5. Torii Quest companion
6. Mesh messaging, then flash encryption and secure boot

## Credits

Inspired by the [LNbits nsec remote signer](https://github.com/lnbits/nsec-remote-signer) (MIT). Written fresh; this version encrypts the key, removes the default PIN and verifies relay TLS.

Camera drivers (esp_video, esp_cam_sensor, esp_sccb_intf, esp_ipa) are copied from M5Stack's Tab5 firmware and keep their Espressif licences. QR decoding uses [quirc](https://github.com/dlbeer/quirc) (ISC).

MIT licence.
