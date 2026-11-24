# Torii Teams rooms

The Tab5 can sit in your team's [Torii Teams](https://github.com/ChiefmonkeyArt/torii-teams) rooms
next to the people using the web app. Rooms are end-to-end encrypted with MLS and carried by the
team's own [Cordn](https://github.com/Cordn-msg/cordn-rs) server over Nostr relays.

## Set up

1. Home > Teams (or Settings > Torii Teams).
2. Type the team's domain, e.g. `chiefmonkey.art`. The Tab5 reads
   `https://teams.chiefmonkey.art/torii-node.json` to find the Cordn server and its relays.
3. Check the name and server, then tap Join this team.

The Tab5 now keeps one MLS key package on the server so a room admin can add it.

## Get into a room

- In Torii Teams, a room admin opens the room, chooses Add people and scans the Tab5's code
  (Teams > Add this Tab5 from Teams). The room shows up a few seconds later.
- Or scan the room's QR code from Torii Teams (Share room) with Teams > Scan a room code. That
  sends a join request; the room appears once an admin accepts it.

To leave, ask an admin to remove the Tab5. "Forget this room" only deletes the local copy.

## In a room

- Text, emoji, replies (tap a message > Reply) and reactions (tap a message, pick one; tap your
  own reaction again to take it back).
- Edits and deletes from Torii Teams show. Pictures, files and polls show as a short line and
  open in Torii Teams.
- The newest 200 messages per room are kept, sealed with a key from your nsec (AES-256-GCM).
  Nothing opens until the device is unlocked.

## What the server and relays see

The Cordn server passes sealed MLS messages along and stores key packages and welcomes. It can't
read messages. Room traffic is sent with a fresh key each session; the device's own key is only
used for its key package and welcomes. The relays see gift-wrapped events only.

## Tests

- `tests/teams/run.sh`: the service against a real cordn-rs server and a member on Cordn's own code.
- `tests/gui/teams.sh`: the screens with a two-person team (screenshots in `$OUT`).

Both need `tests/cordn/run.sh` run once (it sets up `tools/cordn-interop`). Set
`CORDN_SERVER_BIN` to a built `cordn-server` to skip building it.
