# Teams test (stage 14)

The Tab5's Teams rooms service (`core/src/teams.cpp`) against a real cordn-rs coordinator on a
local relay, with a Node admin (`alice.ts`) using Cordn's own client code.

Run: `CORDN_SERVER_BIN=/path/to/cordn-server tests/teams/run.sh` (after `tests/cordn/run.sh`).

## What it covers

- setup from a served `torii-node.json`; key package published and replaced after a welcome
- joining when an admin adds the Tab5; room name, description, members and admins
- text both ways, NIP-22 replies, reactions (and taking one back), edits and deletes
- unread counts and mark-read; join/leave lines
- a restart: rooms, messages and MLS state come back from sealed storage
- removal by an admin; joining from a `cordn1` room link through a join request

## GUI

`tests/gui/teams.sh` taps through setup, the rooms list, a room chat (reply and reaction), room
info, the Add this Tab5 code and scanning a room code, with screenshots at each step.

## Result (24 Nov 2026)

cordn-rs v0.5.1-next.3, Cordn c07a83f: Tab5 38/38, Alice passed; GUI passed.
