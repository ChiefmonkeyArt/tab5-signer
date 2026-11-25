# Day-one hardware test

Work through this the first time Torii Companion runs on a Tab5. Copy the file, fill in the boxes, and attach it with the saved log (from the installer page) to the issue or PR.

Tab5 bought from: ______  Date: ______  Firmware version: ______  Screen IC (Settings > About & self-test): ______

## Install

- [ ] Installer page connects (chip shows ESP32-P4)
- [ ] Install finishes and the Tab5 restarts by itself
- [ ] Log shows `Torii Companion <version>, panel: <IC>` and no `panic` or `abort`

## First boot

- [ ] Welcome screen is the right way up, sharp, colours correct
- [ ] Create a key, choose a PIN, see the home screen
- [ ] Lock, then unlock with the PIN
- [ ] Wrong PIN shows tries left (stop before 10: ten wrong PINs wipe the key)

## About & self-test (Settings)

- [ ] Rows filled in: version, screen, slot, PSRAM (about 32 MB), RAM, last start, Wi-Fi
- [ ] Touch: every square turns green, including corners and edges
- [ ] Screen colours: red, green, blue, white and black look even, no dead pixels
- [ ] Speaker: three rising notes, no crackle
- [ ] Microphone: your voice plays back after 3 seconds
- [ ] Camera: reads a QR code from a phone screen
- [ ] Test report QR scans on a phone

## Wi-Fi and relays

- [ ] Settings > Wi-Fi lists networks and joins yours
- [ ] Status bar says online; Settings shows relays with a tick
- [ ] Time on the status bar is right (SNTP)

## Apps

- [ ] Signer: log in to a web app with Nostr Connect (scan its QR), approve a signature
- [ ] Till: Lightning invoice over NWC; Cashu ecash receive
- [ ] Messages: send and receive a NIP-17 message with a phone app
- [ ] Emoji: a message with emoji from a phone shows glyphs, not boxes
- [ ] Groups: make a group with two phone users (e.g. 0xchat), send, rename, and see their replies in the same room
- [ ] Quest: leaderboard loads
- [ ] Mesh: joins a Meshtastic radio on Wi-Fi, sends and receives
- [ ] Clanker: text reply; voice question and spoken reply
- [ ] FIPS mesh (a build that printed `FIPS node: on`; see docs/FIPS.md): Settings > FIPS mesh > Set up daemon with a FIPS daemon on the same Wi-Fi; shows "Connected to the mesh"
- [ ] FIPS mesh: a message to someone on the same daemon shows "via FIPS"; with their FIPS off it still arrives through relays
- [ ] FIPS mesh: lock and unlock; it reconnects on its own
- [ ] WireGuard (docs/WIREGUARD.md): Make a key on this Tab5, add it to a server, scan a split-tunnel config; shows "Connected" and the serial log shows `tunnel 10.8.0.2/255.255.255.0`
- [ ] WireGuard: a relay or clanker gateway on the server's tunnel address (e.g. ws://10.8.0.1:7777) works from another Wi-Fi network
- [ ] WireGuard: a full tunnel (`AllowedIPs = 0.0.0.0/0` with `DNS`) connects; the server sees the relay traffic (`sudo wg show` transfer counts go up)
- [ ] WireGuard: with Block traffic if the tunnel drops, stop the server's WireGuard; relays go offline and nothing reaches them over plain Wi-Fi; start it again and they come back
- [ ] WireGuard: restart the Tab5 and unlock; the tunnel comes back on its own. Turn off and Forget work
- [ ] Calls (docs/CALLS.md): from a chat with a 0xchat user on the same Wi-Fi, tap the phone button; their phone rings, both hear each other clearly, no echo on the phone side
- [ ] Calls: the 0xchat user calls the Tab5; it rings (double ring), Answer works, Mute and Speaker work, Hang up ends it on both
- [ ] Calls: a 0xchat video call is answered with voice; a call from someone you've never written to doesn't ring
- [ ] Calls: with your TURN server and Hide my IP on, a call to a phone on mobile data connects; coturn's log shows the allocation

## Torii Teams rooms

- [ ] Home > Teams: type the team's domain; the confirm screen shows the team name, server and relays
- [ ] Join this team; the rooms list says "Connected to ..."
- [ ] In Torii Teams, add the Tab5 to a room by its code: the room shows up within about 20 seconds
- [ ] Teams > Add this Tab5 shows a different npub from Settings > your key (the Tab5's own room key)
- [ ] In Torii Teams (torii.30 or later) the Tab5's messages read "<your name>'s Tab5" with your avatar; room info shows a "Tab5 · device" pill
- [ ] Send a message and a reply from the Tab5; both show in Torii Teams with the quote
- [ ] React from the Tab5 and from Torii Teams; chips update on both sides
- [ ] Scan a room's Share room QR with the camera; accept in Torii Teams; the room appears
- [ ] Lock and unlock: rooms and messages are still there; the home badge shows unread
- [ ] Watch the serial log during a join: no stack overflow on the Teams worker (the worker runs MLS on a 64 KB stack; raise it in core/src/teams.cpp if it overflows)

## Battery and power

- [ ] Runs unplugged; charges when plugged in
- [ ] Survives a restart with the key still there (PIN unlock works)

## Updates over Wi-Fi (a build with a publisher key)

- [ ] Settings > Updates: "You're up to date" with no newer release
- [ ] Publish a newer test release: it shows version, summary, size and publisher
- [ ] Download and install shows progress, then "Restart now"
- [ ] After restart, Settings shows the new version and About shows "(on trial)" until you unlock
- [ ] After unlocking, About shows the slot without "(on trial)"
- [ ] Rollback: install an update, restart, and power off before unlocking. On the next start the old version runs
- [ ] A release with a wrong hash is refused and nothing changes

## Wipe

- [ ] Settings > Hold to wipe returns to the welcome screen; importing the nsec brings the same npub back

Notes:
