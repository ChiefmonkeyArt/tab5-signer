# WireGuard VPN

The Tab5 can keep a WireGuard tunnel to your own server, so it can reach
your relays, Cashu mint, FIPS daemon or clanker gateway from any Wi-Fi
without opening them to the internet.

- One tunnel to one server, IPv4 inside the tunnel.
- Uses [esp_wireguard for ESP-IDF 5.5](https://github.com/martin-ger/esp_wireguard_idf_5.5.x)
  (BSD-3-Clause), vendored in `firmware/components/esp_wireguard` at a
  pinned commit (see `VENDORED.md` there). About 25 KB of flash and 1 KB of RAM.
- The settings, including the tunnel's private key, are stored sealed with
  a key derived from your nsec (AES-256-GCM). The tunnel starts after you
  unlock and keeps running while the screen is locked.
- The simulator has no tunnel: it saves the settings and shows the screens,
  and uses the laptop's own network (run WireGuard on the laptop to test
  against your server).

Status: built and tested in the simulator; not yet tested on a Tab5
(see the WireGuard items in [HARDWARE-TEST.md](HARDWARE-TEST.md)).

## Set up (key made on the Tab5)

The private key never leaves the Tab5.

1. On the Tab5: Settings > WireGuard VPN > Make a key on this Tab5. It shows
   the public key as text and a QR code.
2. On your server, add it as a peer (here the server is `wg0` on
   10.8.0.1/24 and the Tab5 gets 10.8.0.2):

   ```bash
   sudo wg set wg0 peer TAB5_PUBLIC_KEY allowed-ips 10.8.0.2/32
   sudo wg-quick save wg0
   ```

3. Write the Tab5's config without a PrivateKey and show it as a QR code:

   ```bash
   cat > tab5.conf <<EOF
   [Interface]
   Address = 10.8.0.2/24

   [Peer]
   PublicKey = $(sudo wg show wg0 public-key)
   Endpoint = your.server.example:51820
   AllowedIPs = 10.8.0.0/24
   EOF
   qrencode -t ansiutf8 < tab5.conf
   ```

4. On the Tab5: tap Scan the server's config, point it at the QR, check
   the details and tap Connect.

A full config with a PrivateKey (for example one exported by a WireGuard
server app) can be scanned the same way: Settings > WireGuard VPN > Scan a
config.

## What goes through the tunnel

- Split tunnel (AllowedIPs like `10.8.0.0/24`): only that subnet goes
  through the tunnel; everything else uses Wi-Fi as usual. The Tab5 routes
  by the one subnet that holds its tunnel address, so extra ranges outside
  it (say `192.168.1.0/24` behind the server) can't be reached; the review
  screen lists them.
- Full tunnel (`AllowedIPs = 0.0.0.0/0`): once the tunnel is up, all traffic
  goes through it. Add `DNS = 10.8.0.1` (a DNS server inside the tunnel),
  otherwise name lookups still go to the Wi-Fi's DNS server.
- Block traffic if the tunnel drops (full tunnel only): the tunnel stays the
  default route while it is down, so packets are dropped instead of going
  out over Wi-Fi, and the Tab5's own connections (relays, mints, the AI
  gateway, updates) wait until the tunnel is up, DNS lookups included.
  Hosts on your local network are still reached directly.

The tunnel waits for Wi-Fi and the clock (synced over NTP after Wi-Fi joins;
WireGuard handshakes need the right time). If the server stays unreachable
for 2 minutes the Tab5 looks up its name again and reconnects.

## Server notes

- Keep `PersistentKeepalive` (the Tab5 uses 25 s if the config has none):
  the Tab5 is nearly always behind NAT.
- The Tab5's tunnel carries IPv4 only. The server's Endpoint can be a name or
  an IPv4 address.
