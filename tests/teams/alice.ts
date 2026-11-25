// Alice for tests/teams: a Torii Teams admin using Cordn's own client code
// (cordnClient, transportEncryption "required", ts-mls) and the message kinds
// Torii Teams writes. She adds the Tab5 to a room, chats, edits, reacts,
// deletes, removes it, then lets it join a second room from a room link.
// It also checks the Tab5's device claim (Torii Teams ADR 0025) and sends one
// of her own, as if she were someone's device.
// Copied into Cordn's packages/cli/src by run.sh. Args: RELAY SERVER_HEX TAB_HEX DIR OWNER_HEX
import { existsSync, readFileSync, writeFileSync } from "node:fs";
import { finalizeEvent, generateSecretKey, getPublicKey, verifyEvent } from "nostr-tools/pure";
import { cordnClient } from "./coordinatorClient.ts";
import { decodeKeyPackage, encodeGroupRef } from "@cordn/core";
import { createMemberArtifacts, createPrivateKeyHex, deriveStablePubkey } from "./utils/mlsIdentity.ts";
import { createGroupState, addMemberToGroup, listGroupMembers, removeMemberFromGroup, findMemberLeafIndexByStablePubkey } from "./utils/mlsGroupLifecycle.ts";
import { createApplicationMessageBase64, processMessageBase64, encryptGroupPayload, decryptGroupPayload, encodeAuthenticatedSender } from "./utils/mlsMessages.ts";
import { encodeWelcomeBase64 } from "./utils/mlsEncoding.ts";
import { createUnsignedCordnMessageEvent, finalizeCordnMessageEvent, decodeCordnMessageEvent } from "./messageEnvelope.ts";
import { decodeBase64, encodeBase64 } from "./utils/mlsBase.ts";

const [relay, server, tab, dir, owner] = process.argv.slice(2);
const sleep = (ms: number) => new Promise((r) => setTimeout(r, ms));
function check(c: boolean, what: string) { if (!c) { console.error("FAIL:", what); process.exit(1); } console.log("ok -", what); }
async function waitFile(f: string) { for (let i = 0; i < 600 && !existsSync(`${dir}/${f}`); i++) await sleep(200); check(existsSync(`${dir}/${f}`), `Tab5 signalled ${f}`); }

const sk = createPrivateKeyHex(), me = deriveStablePubkey(sk);
const c = new cordnClient({ serverPubkey: server, relays: [relay], privateKey: sk, transportEncryption: "required" });
const sealed = async (state: any, b64: string) => (await encryptGroupPayload({ state, serializedMlsMessage: decodeBase64(b64) })).encryptedBase64;

class Room {
  state: any; after = 0;
  constructor(public gid: string) {}
  async create(name: string) {
    const art = await createMemberArtifacts(me);
    this.state = await createGroupState({ groupId: this.gid, keyPackage: art.keyPackage, privateKeyPackage: art.privateKeyPackage, metadata: { name, adminPubkeys: [me] } });
  }
  async add(taken: any) {
    const args = JSON.parse(taken.event.content).params.arguments;
    const kp = decodeKeyPackage(decodeBase64(args.kp_64));
    const before = this.state;
    const add = await addMemberToGroup({ state: this.state, memberKeyPackage: kp });
    this.state = add.newState;
    const commit = await c.PostGroupMessage({ gid: this.gid, msg_64: await sealed(before, add.commitMessageBase64) });
    this.after = commit.cursor;
    await c.StoreWelcome({ target_pk: tab, kp_ref: taken.kp_ref, welcome_64: encodeWelcomeBase64(add.welcome), after: commit.cursor });
  }
  async send(content: string, kind = 9, tags: string[][] = []) {
    const ev = finalizeCordnMessageEvent(createUnsignedCordnMessageEvent({ pubkey: me, content, kind, tags }));
    const r = await createApplicationMessageBase64({ state: this.state, event: ev, authenticatedData: encodeAuthenticatedSender(me) });
    this.state = r.newState;
    const p = await c.PostGroupMessage({ gid: this.gid, msg_64: await sealed(this.state, r.opaqueMessageBase64) });
    this.after = Math.max(this.after, p.cursor);
    return ev;
  }
  // Tab5 events, oldest first.
  async read(): Promise<any[]> {
    const out: any[] = [];
    const { messages } = await c.FetchManyGroupMessages({ groups: [{ gid: this.gid, after: this.after }] });
    for (const m of messages) {
      this.after = m.cursor;
      try {
        const { serializedMlsMessage } = await decryptGroupPayload({ state: this.state, encryptedBase64: m.msg_64 });
        const res: any = await processMessageBase64({ state: this.state, opaqueMessageBase64: encodeBase64(serializedMlsMessage) });
        this.state = res.newState;
        if (res.message) out.push(decodeCordnMessageEvent(res.message));
      } catch { /* our own */ }
    }
    return out;
  }
  async until(pred: (evs: any[]) => boolean, what: string) {
    const seen: any[] = [];
    for (let i = 0; i < 480 && !pred(seen); i++) { seen.push(...(await this.read())); if (!pred(seen)) await sleep(250); }
    check(pred(seen), what);
    return seen;
  }
}
const tag = (ev: any, n: string) => (ev.tags.find((t: string[]) => t[0] === n) || [])[1];

// 1. Take the Tab5's key package and add it to "Kitsune den".
let taken: any = null;
for (let i = 0; i < 480 && !taken; i++) { taken = (await c.ConsumeKeyPackage({ id: tab })).keyPackage; if (!taken) await sleep(250); }
check(!!taken && taken.pk === tab, "took the key package the Tab5 keeps on the coordinator");
const r1 = new Room("torii-room-1");
await r1.create("Kitsune den");
await r1.add(taken);
check(listGroupMembers(r1.state).length === 2, "added the Tab5 to Kitsune den");
// The Tab5 says whose it is: a kind-1013 room message holding a kind-27532
// note signed by its owner's main key, naming the Tab5's own key.
const cl = (await r1.until((e) => e.some((x) => x.kind === 1013), "Tab5 device claim arrived")).find((x) => x.kind === 1013);
const note = JSON.parse(cl.content);
check(cl.pubkey === tab && tab !== owner, "the Tab5 speaks with its own key, not its owner's npub");
check(note.kind === 27532 && note.pubkey === owner && verifyEvent(note), "claim note is signed by the owner's main key");
check(tag(note, "t") === "torii-teams-device" && tag(note, "p") === tab && tag(note, "label") === "Tab5", "claim note names this Tab5");
// Alice's own claims: one for someone else (ignored), then a real one.
const osk = generateSecretKey(), opk = getPublicKey(osk);
const claim = (p: string, label: string) => JSON.stringify(finalizeEvent({ kind: 27532, created_at: Math.floor(Date.now() / 1000), tags: [["t", "torii-teams-device"], ["p", p], ["label", label]], content: "" }, osk));
await r1.send(claim(tab, "Stolen"), 1013);
await r1.send(claim(me, "Phone\u0007 of a very long name indeed"), 1013);
writeFileSync(`${dir}/owner`, opk);
const hello = await r1.send("hello Tab5 \u{1F98A}");
const del = await r1.send("delete me");

// 2. The Tab5 replies (NIP-22 tags, as Teams) and reacts.
let reply: any = null;
const evs = await r1.until((e) => e.some((x) => x.kind === 1111) && e.some((x) => x.kind === 7), "Tab5 reply and reaction arrived");
reply = evs.find((x) => x.kind === 1111);
const react = evs.find((x) => x.kind === 7);
check(reply.content === "replying" && tag(reply, "e") === hello.id && tag(reply, "E") === hello.id && tag(reply, "K") === "9" && tag(reply, "p") === me, "reply tags match Torii Teams (E/K/P root, e/k/p parent)");
check(react.content === "\u{1F44D}" && tag(react, "e") === hello.id && tag(react, "k") === "9", "reaction is kind 7 on the hello");

// 3. Edit, react to the Tab5's reply, delete a message.
await r1.send("hello Tab5, edited", 1010, [["e", hello.id, "", me], ["p", me], ["k", "9"]]);
await r1.send("\u{2764}\u{FE0F}", 7, [["e", reply.id, "", tab], ["p", tab], ["k", "1111"]]);
await r1.send("", 5, [["e", del.id, "", me], ["k", "9"]]);
writeFileSync(`${dir}/a3`, "1");

// 4. After the Tab5 restarts, one more message; it answers.
await waitFile("t5-reopened");
await r1.send("after restart");
await r1.until((e) => e.some((x) => x.kind === 9 && x.content === "got it"), "Tab5 answered after its restart");

// 5. Remove the Tab5 from the room.
const leaf = findMemberLeafIndexByStablePubkey(r1.state, tab);
const before = r1.state;
const rm = await removeMemberFromGroup({ state: r1.state, removedLeafIndex: leaf });
r1.state = rm.newState;
await c.PostGroupMessage({ gid: r1.gid, msg_64: await sealed(before, rm.commitMessageBase64) });
check(listGroupMembers(r1.state).length === 1, "removed the Tab5");

// 6. A second room, shared as a cordn1 link; the Tab5 asks to join; accept.
const r2 = new Room("torii-room-2");
await r2.create("Torii gate");
writeFileSync(`${dir}/link`, `https://teams.example/chat/${encodeGroupRef({ gid: r2.gid, coordinatorPubkey: server, relays: [relay] })}`);
let jr: any = null;
for (let i = 0; i < 480 && !jr; i++) { jr = (await c.FetchManyPendingJoinRequests({ groups: [{ gid: r2.gid }] })).requests.find((q: any) => q.pk === tab); if (!jr) await sleep(250); }
check(!!jr, "join request from the Tab5 arrived");
const t2 = (await c.ConsumeKeyPackage({ id: jr.kp_ref })).keyPackage;
check(!!t2 && t2.kp_ref === jr.kp_ref, "took the key package named in the request");
await r2.add(t2);
await r2.send("welcome to room 2");
await r2.until((e) => e.some((x) => x.content === "thanks"), "Tab5 spoke in room 2");
console.log("ALICE PASSED");
await sleep(1000);
process.exit(0);
