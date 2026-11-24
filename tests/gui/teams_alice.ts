// A small Torii Teams team for tests/gui/teams.sh: Kitsune (admin) and Shoki
// chat in "Kitsune den", add the simulator's Tab5 there and to "Torii gate",
// react to what it says, and share a "Market stall" room code it can scan.
// Cordn's own client code (cordnClient, ts-mls) and Torii Teams' kinds.
// Args: RELAY SERVER_HEX DIR. Runs until killed.
import { writeFileSync } from "node:fs";
import { finalizeEvent } from "nostr-tools/pure";
import { hexToBytes } from "nostr-tools/utils";
import { cordnClient } from "./coordinatorClient.ts";
import { decodeKeyPackage, encodeGroupRef } from "@cordn/core";
import { createMemberArtifacts, createPrivateKeyHex, deriveStablePubkey } from "./utils/mlsIdentity.ts";
import { createGroupState, addMemberToGroup, joinGroupFromWelcome } from "./utils/mlsGroupLifecycle.ts";
import { createApplicationMessageBase64, processMessageBase64, encryptGroupPayload, decryptGroupPayload, encodeAuthenticatedSender } from "./utils/mlsMessages.ts";
import { encodeWelcomeBase64 } from "./utils/mlsEncoding.ts";
import { createUnsignedCordnMessageEvent, finalizeCordnMessageEvent, decodeCordnMessageEvent } from "./messageEnvelope.ts";
import { decodeBase64, encodeBase64 } from "./utils/mlsBase.ts";

const [relay, server, dir] = process.argv.slice(2);
const sleep = (ms: number) => new Promise((r) => setTimeout(r, ms));
const log = (...a: any[]) => console.log(...a);

function publishProfile(sk: string, name: string) {
  const ev = finalizeEvent({ kind: 0, created_at: Math.floor(Date.now() / 1000), tags: [], content: JSON.stringify({ name }) }, hexToBytes(sk));
  const ws = new WebSocket(relay);
  ws.onopen = () => { ws.send(JSON.stringify(["EVENT", ev])); setTimeout(() => ws.close(), 500); };
}

const skA = createPrivateKeyHex(), A = deriveStablePubkey(skA);
const skB = createPrivateKeyHex(), B = deriveStablePubkey(skB);
publishProfile(skA, "Kitsune");
publishProfile(skB, "Shoki");
const cA = new cordnClient({ serverPubkey: server, relays: [relay], privateKey: skA, transportEncryption: "required" });
const cB = new cordnClient({ serverPubkey: server, relays: [relay], privateKey: skB, transportEncryption: "required" });
const sealed = async (state: any, b64: string) => (await encryptGroupPayload({ state, serializedMlsMessage: decodeBase64(b64) })).encryptedBase64;

// One room seen by both Kitsune (a) and Shoki (b).
class Room {
  s: Record<string, any> = {}; after = 0; tabIn = false;
  constructor(public gid: string) {}
  async create(name: string, description: string, withShoki: boolean) {
    const art = await createMemberArtifacts(A);
    this.s.a = await createGroupState({ groupId: this.gid, keyPackage: art.keyPackage, privateKeyPackage: art.privateKeyPackage, metadata: { name, description, adminPubkeys: [A] } });
    if (withShoki) {
      const bArt = await createMemberArtifacts(B);
      const add = await addMemberToGroup({ state: this.s.a, memberKeyPackage: bArt.keyPackage });
      this.s.a = add.newState;
      this.s.b = await joinGroupFromWelcome({ welcome: add.welcome, keyPackage: bArt.keyPackage, privateKeyPackage: bArt.privateKeyPackage });
    }
  }
  async addTab(taken: any) {
    const kp = decodeKeyPackage(decodeBase64(JSON.parse(taken.event.content).params.arguments.kp_64));
    const before = this.s.a;
    const add = await addMemberToGroup({ state: this.s.a, memberKeyPackage: kp });
    this.s.a = add.newState;
    if (this.s.b) this.s.b = (await processMessageBase64({ state: this.s.b, opaqueMessageBase64: add.commitMessageBase64 })).newState;
    const commit = await cA.PostGroupMessage({ gid: this.gid, msg_64: await sealed(before, add.commitMessageBase64) });
    this.after = commit.cursor;
    await cA.StoreWelcome({ target_pk: taken.pk, kp_ref: taken.kp_ref, welcome_64: encodeWelcomeBase64(add.welcome), after: commit.cursor });
    this.tabIn = true;
  }
  // who: "a" or "b". Everyone else applies it.
  async send(who: string, content: string, kind = 9, tags: string[][] = []) {
    const pk = who === "a" ? A : B;
    const ev = finalizeCordnMessageEvent(createUnsignedCordnMessageEvent({ pubkey: pk, content, kind, tags }));
    const r = await createApplicationMessageBase64({ state: this.s[who], event: ev, authenticatedData: encodeAuthenticatedSender(pk) });
    this.s[who] = r.newState;
    const msg = await sealed(this.s[who], r.opaqueMessageBase64);
    for (const o of Object.keys(this.s)) if (o !== who) {
      const { serializedMlsMessage } = await decryptGroupPayload({ state: this.s[o], encryptedBase64: msg });
      this.s[o] = (await processMessageBase64({ state: this.s[o], opaqueMessageBase64: encodeBase64(serializedMlsMessage) })).newState;
    }
    const p = await (who === "a" ? cA : cB).PostGroupMessage({ gid: this.gid, msg_64: msg });
    this.mine.add(p.cursor);
    await sleep(400);
    return ev;
  }
  mine = new Set<number>();
  // Tab5 events since last time (Kitsune's view; Shoki applies them too).
  async read(): Promise<any[]> {
    const out: any[] = [];
    const { messages } = await cA.FetchManyGroupMessages({ groups: [{ gid: this.gid, after: this.after }] });
    for (const m of messages) {
      this.after = m.cursor;
      if (this.mine.has(m.cursor)) continue;
      for (const o of Object.keys(this.s)) {
        try {
          const { serializedMlsMessage } = await decryptGroupPayload({ state: this.s[o], encryptedBase64: m.msg_64 });
          const res: any = await processMessageBase64({ state: this.s[o], opaqueMessageBase64: encodeBase64(serializedMlsMessage) });
          this.s[o] = res.newState;
          if (o === "a" && res.message) out.push(decodeCordnMessageEvent(res.message));
        } catch (e) { log("read", o, String(e)); }
      }
    }
    return out;
  }
}

async function takeTabKp(skip: Set<string>) {
  for (;;) {
    const { keyPackages } = await cA.ListAvailableKeyPackages({});
    const k = (keyPackages || []).find((x: any) => x.pk !== A && x.pk !== B && !skip.has(x.kp_ref));
    if (k) { const t = (await cA.ConsumeKeyPackage({ id: k.kp_ref })).keyPackage; if (t) return t; }
    await sleep(500);
  }
}

const den = new Room("kitsune-den"), gate = new Room("torii-gate"), stall = new Room("market-stall");
await den.create("Kitsune den", "Builds, firmware and late-night tests", true);
await gate.create("Torii gate", "Announcements", false);
await stall.create("Market stall", "Selling at the Saturday market", false);
const m1 = await den.send("a", "Morning. Firmware 0.10 is building now \u{1F98A}");
const m2 = await den.send("b", "Nice. I'll flash my Tab5 after lunch");
await den.send("a", "\u{1F525}", 7, [["e", m2.id, "", B], ["p", B], ["k", "9"]]);
log("READY");

const t1 = await takeTabKp(new Set());
await den.addTab(t1);
log("TAB", t1.pk);
await sleep(2500);
const q = await den.send("b", "Is the Teams room working on the Tab5 yet?");
const ans = await den.send("a", "Testing it right now", 1111, [["E", q.id, "", B], ["K", "9"], ["P", B], ["e", q.id, "", B], ["k", "9"], ["p", B]]);
await den.send("b", "\u{1F44D}", 7, [["e", ans.id, "", A], ["p", A], ["k", "1111"]]);
await den.send("a", "\u{1F389}", 7, [["e", m1.id, "", A], ["p", A], ["k", "9"]]);
log("DEN");

const t2 = await takeTabKp(new Set([t1.kp_ref]));
await gate.addTab(t2);
await sleep(1500);
await gate.send("a", "Welcome to the gate \u{26E9}\u{FE0F} New rooms get announced here.");
log("GATE");
writeFileSync(`${dir}/link`, `https://teams.chiefmonkey.art/chat/${encodeGroupRef({ gid: stall.gid, coordinatorPubkey: server, relays: [relay] })}`);

// From here: react to whatever the Tab5 says, and accept its join request.
for (;;) {
  for (const r of [den, gate, stall]) {
    if (!r.tabIn) continue;
    for (const ev of await r.read()) {
      log("FROM TAB", r.gid, ev.kind, ev.content);
      if (ev.kind === 9 || ev.kind === 1111) {
        await r.send("a", "\u{2764}\u{FE0F}", 7, [["e", ev.id, "", ev.pubkey], ["p", ev.pubkey], ["k", String(ev.kind)]]);
        if (r === den && r.s.b) await r.send("b", "Got it on my side too");
      }
    }
  }
  if (!stall.tabIn) {
    const jr = (await cA.FetchManyPendingJoinRequests({ groups: [{ gid: stall.gid }] })).requests[0];
    if (jr) {
      const t = (await cA.ConsumeKeyPackage({ id: jr.kp_ref })).keyPackage;
      if (t) { await stall.addTab(t); await sleep(1500); await stall.send("a", "Joined from a QR code. Welcome \u{1F44B}"); log("STALL"); }
    }
  }
  await sleep(1000);
}
