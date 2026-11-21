# Updates over Wi-Fi

The Tab5 installs new firmware from the internet only when all of these hold:

1. A Nostr release event (NIP-94 file metadata, kind 1063) is signed by the **update publisher** key built into the firmware.
2. It is tagged `t=torii-companion-firmware` and `target=tab5`, and its `version` is higher than the one running. Downgrades are refused.
3. The file at its `url` (https only, up to 3 redirects) has exactly the `size` and SHA-256 (`x`) the event names. The check happens while downloading, before the new slot is made bootable.
4. ESP-IDF accepts the image (and, on hardened Tab5s, its Secure Boot signature).

The new firmware goes into the spare app slot (`ota_0`/`ota_1`, 6 MB each). After the restart it runs on trial: the first successful PIN unlock keeps it. If it crashes, or the Tab5 restarts before you unlock, the bootloader goes back to the previous version.

## Choose a publisher

Use a separate Nostr key just for releases, not your personal one, and keep it offline. Put its npub in the firmware:

```bash
cd firmware && . ~/esp/esp-idf/export.sh && idf.py menuconfig    # Torii Companion > Update publisher
```

Leave it empty and that build never updates over Wi-Fi: it can only be re-flashed over USB-C. Anyone who builds their own firmware picks their own publisher, so nobody else can push code to their Tab5.

## Publish a release

1. Bump `VERSION` (e.g. `0.8.1`), commit, and build: `idf.py build` (or the hardened build, see HARDENING.md).
2. Sign and publish. Either upload to a Blossom server you trust, or host the file anywhere on https and pass `--url`:

```bash
cd tools/release && npm install && NOSTR_SECRET_KEY=nsec1... node publish-firmware.mjs --file ../../firmware/build/tab5_signer.bin --blossom https://your.blossom.server --summary "What changed, in one line"
```

`--dry-run` prints the event without uploading or publishing. `--relay` (repeatable) picks relays; the Tab5 looks on the relays set in menuconfig (`nos.lol`, `relay.damus.io`, `relay.primal.net` by default).

## Try it without a Tab5

The simulator runs the same checks and saves the file as `<data>/update.bin`:

```bash
./build/sim/t5sim --update-publisher npub1... --update-relay wss://nos.lol
```

`tests/update/run.sh` and `tests/gui/update.sh` do this against a local relay and http server, including the refusals.

## Release event

```json
{
  "kind": 1063,
  "content": "Release notes",
  "tags": [
    ["url", "https://blossom.example/abc….bin"],
    ["x", "<sha256 hex>"], ["ox", "<sha256 hex>"], ["size", "3081232"],
    ["m", "application/octet-stream"],
    ["t", "torii-companion-firmware"], ["target", "tab5"],
    ["version", "0.8.1"], ["summary", "One line shown on the Tab5"],
    ["alt", "Torii Companion 0.8.1 firmware for the M5Stack Tab5"]
  ]
}
```
