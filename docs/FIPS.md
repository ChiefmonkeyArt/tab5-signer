# FIPS mesh transport

Private messages can travel over [FIPS](https://github.com/jmcorgan/fips), a
mesh network addressed by Nostr keys, instead of Nostr relays. The Tab5 runs a
small FIPS leaf node ([microfips](https://github.com/Amperstrand/microfips))
that links to one FIPS daemon over UDP. Status: tested in the laptop
simulator; the Tab5 firmware builds with the node, not yet tested on hardware.

## How it works

- The FIPS address is your npub. The node uses your nsec as its FIPS identity,
  so anyone who knows your npub can reach the Tab5 over FIPS.
- Sending a private message: the NIP-17 gift wrap (kind 1059) goes straight to
  the recipient's FIPS node over an end-to-end FSP session. If that fails
  within 8 s, it goes to Nostr relays as before. Either way the message stays
  NIP-44 encrypted.
- Receiving: a gift wrap that arrives over FIPS is checked (signature, kind
  1059) and handled exactly like one from a relay.
- Messages sent over FIPS show "via FIPS" under the bubble.
- The copy of each message kept for your own other devices still goes to
  relays.

```
Tab5 (microfips leaf) --UDP--> FIPS daemon --mesh--> FIPS daemon <--UDP-- other leaf
```

## Code

| Part | Where |
| --- | --- |
| Rust node, C API (`t5fips_start/send/state/stop`) | `fips/src/lib.rs` |
| Fragments: 120-byte chunks, 8 in flight, any order | `fips/src/frame.rs` |
| C++ wrapper (stub without `T5_HAVE_FIPS`) | `core/include/t5/fips.h`, `core/src/fips.cpp` |
| FIPS first, relays second | `core/src/dm.cpp` (`Messenger::set_fips`) |
| Settings > FIPS mesh screen | `ui/src/fips_ui.cpp` |

microfips is pinned to `c2b82d9` in `fips/Cargo.toml`; `fips/Cargo.lock` is
committed and CMake builds with `--locked`.

## Build

The simulator builds the node when `cargo` is on PATH (`-DT5_FIPS=OFF` to skip):

```bash
curl --proto '=https' --tlsv1.2 -sSf https://sh.rustup.rs | sh   # once
cmake -S . -B build -G Ninja && ninja -C build
```

### Tab5 firmware

The firmware builds the same crate for the ESP32-P4 (`riscv32imafc-esp-espidf`,
Rust std on ESP-IDF). That target needs a pinned nightly with `rust-src`,
because std is built from source:

```bash
rustup toolchain install nightly-2026-09-01 --profile minimal --component rust-src
cd firmware && . ~/esp/esp-idf/export.sh && idf.py reconfigure && idf.py build
```

`idf.py reconfigure` prints `FIPS node: on`. Without that toolchain the
firmware still builds, with a stub, and prints `FIPS node: off`. The node adds
about 400 KB to the app (3.88 MB of the 6 MB slot) and runs in its own
thread with a 32 KB stack.

## Run a daemon

Tested with [Amperstrand/fips](https://github.com/Amperstrand/fips) at
`0aef8ea2a2bc8b8ca80f78c23cea956c36c5d535`:

```bash
sudo apt install -y libdbus-1-dev pkg-config libclang-dev clang libmnl-dev libnftnl-dev
git clone https://github.com/Amperstrand/fips && cd fips
git checkout 0aef8ea2a2bc8b8ca80f78c23cea956c36c5d535
cargo build --release   # binary: target/release/fips
```

`tests/fips/run.sh` shows a minimal daemon config (UDP transport on
127.0.0.1).

## Point the simulator at it

```bash
./build/sim/t5sim --fips 127.0.0.1:21217 --fips-pub npub1...daemon
```

Or on the device: Settings > FIPS mesh > Set up daemon (address and the
daemon's npub). The setting is saved and the node starts after unlock.

## Tests

```bash
(cd fips && cargo test)                                    # fragment framing
FIPSD=/path/to/fips tests/fips/run.sh                      # two leaves, 1 B to 4 KB
FIPSD=/path/to/fips tests/fips/dm.sh                       # two Tab5 users: FIPS both ways, then relay fallback
FIPSD=/path/to/fips tests/gui/fips.sh                      # simulator screens
```

## Limits

- Messages are split into 120-byte fragments because the microfips node uses
  a 256-byte link frame buffer. Up to 8 are in flight at once; a fragment
  still unacknowledged after three later ones were acknowledged is resent
  straight away, others after 700 ms. On localhost 4 KB takes about 12 ms and
  16 KB about 30 ms. A bigger buffer upstream would mean fewer, larger
  fragments.
- Each sender gets its own inbound session (up to 8 at once, least recently
  used dropped first), so several people can send to the Tab5 at the same
  time.
- The local test daemon drops roughly 1 datagram in 70 under bursts; the
  fast resend covers it.
- Relay fallback waits up to 8 s for the FIPS attempt first.
- A node restarted with the same key can take over 10 s to relink while the
  daemon drops the old link.
- Firmware: builds and links, but has not run on a Tab5 yet. The daemon must
  be reachable over Wi-Fi (same network, or a public address).
