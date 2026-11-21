# Hardening the Tab5 (optional, one-way)

The normal firmware already keeps your nsec encrypted (AES-256-GCM) with a key made from your PIN and a device secret. Ten wrong PINs wipe it. What it does not stop is someone with the device and a USB cable copying the flash and guessing PINs on a computer. These steps close that gap.

Every step below burns eFuses inside the chip. eFuses can never be reset. A mistake can leave a Tab5 that only runs signed firmware, or that can't be updated at all. Nothing here has been tested on real hardware yet.

## What each part does

| Part | Protects against | Cost |
|---|---|---|
| eFuse HMAC key | The device secret lives in the chip, not in flash, so a flash copy is useless for PIN guessing. | One key block used. |
| NVS encryption | Wi-Fi passwords, settings and the encrypted nsec are unreadable in a flash copy. | Needs flash encryption. |
| Flash encryption | Firmware and data are encrypted with a key only the chip knows. | Re-flashing needs `encrypted-flash` (development mode) or signed updates (release mode). |
| Secure Boot v2 | Only firmware signed with your key runs. | Lose the key and the device can never be updated. |

## Before you start

1. Have your nsec backed up somewhere safe. The device secret changes when the HMAC key appears, so the old vault can't be opened. You will import your nsec again.
2. Use a Tab5 you are happy to dedicate to this.
3. Make a signing key and keep it offline, with a backup:

```bash
cd firmware && . ~/esp/esp-idf/export.sh && espsecure.py generate_signing_key --version 2 --scheme rsa3072 secure_boot_signing_key.pem
```

`*.pem` files are ignored by git, so the key is never committed.

## Build and flash

The settings live in `firmware/sdkconfig.hardening`. A normal build ignores that file.

```bash
cd firmware && . ~/esp/esp-idf/export.sh && idf.py -B build_hard -D SDKCONFIG=build_hard/sdkconfig -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.hardening" build
```

With Secure Boot on, the bootloader is flashed on its own, first:

```bash
idf.py -B build_hard -p PORT bootloader-flash && idf.py -B build_hard -p PORT flash monitor
```

The hardened build uses a different partition layout (`partitions_hard.csv`, table at 0xE000, because the signed bootloader is bigger), so the old settings and key on the device are not carried over. Like the normal layout it has two app slots, so updates over Wi-Fi work.

On first boot the bootloader generates the flash encryption key, encrypts the flash, burns the Secure Boot key digest, and makes and burns a random HMAC key in block KEY4. This takes a minute. Don't unplug it.

Then set up the signer again: make a PIN and import your nsec.

## Updating later

Development mode, which is the default in the file, still allows re-flashing:

```bash
idf.py -B build_hard -p PORT encrypted-flash monitor
```

When you are happy, change `CONFIG_SECURE_FLASH_ENCRYPTION_MODE_DEVELOPMENT` to `CONFIG_SECURE_FLASH_ENCRYPTION_MODE_RELEASE` and flash once more. After that, USB flashing is off for good and new firmware only arrives over Wi-Fi ([docs/UPDATES.md](UPDATES.md)).

A hardened Tab5 checks two signatures on every update: the Nostr release event must be signed by the update publisher, and the firmware file itself must be signed with your Secure Boot key (the hardened build signs `build_hard/tab5_signer.bin` for you). Publish that signed file, not one from a normal build, or the Tab5 refuses it with "the file isn't valid firmware for this Tab5". Keep both keys offline.

## Only want the HMAC key?

This is the smallest step and the biggest win: flash copies become useless for PIN guessing. It still burns one eFuse block.

```bash
openssl rand -out hmac.bin 32 && espefuse.py --chip esp32p4 -p PORT burn_key BLOCK_KEY4 hmac.bin HMAC_UP && shred -u hmac.bin
```

The key is read-protected by the chip and never leaves it. Import your nsec again afterwards.

## Reference

- [ESP32-P4 flash encryption](https://docs.espressif.com/projects/esp-idf/en/v5.5.1/esp32p4/security/flash-encryption.html)
- [ESP32-P4 Secure Boot v2](https://docs.espressif.com/projects/esp-idf/en/v5.5.1/esp32p4/security/secure-boot-v2.html)
- [NVS encryption (HMAC scheme)](https://docs.espressif.com/projects/esp-idf/en/v5.5.1/esp32p4/api-reference/storage/nvs_encryption.html)
