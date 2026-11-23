// Cordn interop: ts-mls (Cordn CLI code) <-> mls-rs (cordn-interop) over Cordn's wire formats.
import { spawn } from "node:child_process";
import { createInterface } from "node:readline";
import { mlsExporter } from "ts-mls";
import { bytesToHex } from "nostr-tools/utils";
import { decodeKeyPackage } from "@cordn/core";
import { createMemberArtifacts, createPrivateKeyHex, deriveStablePubkey } from "./utils/mlsIdentity.ts";
import { createGroupState, addMemberToGroup, joinGroupFromWelcome, removeMemberFromGroup, updateGroupMetadataExtension, listGroupMembers, findMemberLeafIndexByStablePubkey } from "./utils/mlsGroupLifecycle.ts";
import { createApplicationMessageBase64, processMessageBase64, encryptGroupPayload, decryptGroupPayload, encodeAuthenticatedSender } from "./utils/mlsMessages.ts";
import { decodeWelcomeBase64, encodeWelcomeBase64 } from "./utils/mlsEncoding.ts";
import { createUnsignedCordnMessageEvent, decodeCordnMessageEvent } from "./messageEnvelope.ts";
import { decodeBase64, encodeBase64, getCliCiphersuite } from "./utils/mlsBase.ts";


const rs = spawn(process.env.RS_BIN!, [], { stdio: ["pipe", "pipe", "inherit"] });
const lines = createInterface({ input: rs.stdout })[Symbol.asyncIterator]();
async function call(o: object): Promise<any> { rs.stdin.write(JSON.stringify(o) + "\n"); const r = await lines.next(); return JSON.parse(r.value); }
let pass = 0;
function check(c: boolean, what: string) { if (!c) { console.error("FAIL:", what); process.exit(1); } pass++; console.log("ok -", what); }
const exp = async (s: any) => bytesToHex(await mlsExporter(s.keySchedule.exporterSecret, "cordn", new TextEncoder().encode("group-payload"), 32, await getCliCiphersuite()));
const sealCommit = async (before: any, b64: string) => (await encryptGroupPayload({ state: before, serializedMlsMessage: decodeBase64(b64) })).encryptedBase64;
async function recv(state: any, payload: string) {
  const { serializedMlsMessage } = await decryptGroupPayload({ state, encryptedBase64: payload });
  return processMessageBase64({ state, opaqueMessageBase64: encodeBase64(serializedMlsMessage) });
}
async function send(state: any, pub: string, content: string) {
  const r = await createApplicationMessageBase64({ state, event: createUnsignedCordnMessageEvent({ pubkey: pub, content }), authenticatedData: encodeAuthenticatedSender(pub) });
  const p = (await encryptGroupPayload({ state: r.newState, serializedMlsMessage: decodeBase64(r.opaqueMessageBase64) })).encryptedBase64;
  return { state: r.newState, payload: p };
}
const appText = (res: any) => decodeCordnMessageEvent(res.message).content;

const alicePub = deriveStablePubkey(createPrivateKeyHex()), bobPub = deriveStablePubkey(createPrivateKeyHex()), tabPub = deriveStablePubkey(createPrivateKeyHex());
const aliceArt = await createMemberArtifacts(alicePub);
let alice = await createGroupState({ groupId: "torii-interop", keyPackage: aliceArt.keyPackage, privateKeyPackage: aliceArt.privateKeyPackage, metadata: { name: "Torii test room", adminPubkeys: [alicePub] } });

// 1. The Tab5 (mls-rs) publishes a key package; Alice (ts-mls) adds it.
await call({ cmd: "init", pubkey: tabPub });
const { kp } = await call({ cmd: "kp" });
const tabKp = decodeKeyPackage(decodeBase64(kp));
check(new TextDecoder().decode(tabKp.leafNode.credential.identity) === tabPub, "mls-rs key package decodes in Cordn, identity = Nostr pubkey");
check(tabKp.leafNode.capabilities.extensions.includes(0xc04d), "mls-rs key package advertises Cordn metadata extension 0xC04D");
const add = await addMemberToGroup({ state: alice, memberKeyPackage: tabKp });
alice = add.newState;
const j = await call({ cmd: "join", welcome: encodeWelcomeBase64(add.welcome) });
check(j.members.includes(alicePub) && j.members.includes(tabPub), "mls-rs joins from a ts-mls Welcome; roster matches");
check(j.name === "Torii test room", "mls-rs reads the Cordn room name (0xC04D)");
check(j.exporter === await exp(alice), "Cordn payload key (MLS exporter) matches");

// 2. Messages both ways.
let s = await send(alice, alicePub, "hello Tab5 \u{1F98A}"); alice = s.state;
let r = await call({ cmd: "process", payload: s.payload });
check(r.type === "app" && r.event.content === "hello Tab5 \u{1F98A}" && r.id_ok && r.aad === alicePub, "mls-rs decrypts a Cordn message (envelope id + sender ok)");
r = await call({ cmd: "send", content: "hi from the Tab5" });
let res: any = await recv(alice, r.payload); alice = res.newState;
check(appText(res) === "hi from the Tab5", "ts-mls decrypts a message from mls-rs; envelope id valid");

// 3. mls-rs commits: adds Bob (ts-mls).
const bobArt = await createMemberArtifacts(bobPub);
const a2 = await call({ cmd: "add", kp: bobArt.keyPackageBase64 });
res = await recv(alice, a2.commit); alice = res.newState;
let bob = await joinGroupFromWelcome({ welcome: decodeWelcomeBase64(a2.welcome), keyPackage: bobArt.keyPackage, privateKeyPackage: bobArt.privateKeyPackage });
check(listGroupMembers(alice).length === 3 && listGroupMembers(bob).length === 3, "ts-mls processes an mls-rs add commit; ts-mls joins from an mls-rs Welcome");
check(a2.exporter === await exp(alice) && a2.exporter === await exp(bob), "all three agree on the epoch key after mls-rs commit");
s = await send(bob, bobPub, "bob here"); bob = s.state;
r = await call({ cmd: "process", payload: s.payload });
res = await recv(alice, s.payload); alice = res.newState;
check(r.event?.content === "bob here" && appText(res) === "bob here", "message from new member reaches mls-rs and ts-mls");

// 4. mls-rs key update.
const u = await call({ cmd: "update" });
res = await recv(alice, u.commit); alice = res.newState;
res = await recv(bob, u.commit); bob = res.newState;
check(u.exporter === await exp(alice) && u.exporter === await exp(bob), "mls-rs self-update accepted by both ts-mls members");

// 5. ts-mls renames the room and removes Bob.
const before = alice;
const m = await updateGroupMetadataExtension({ state: alice, metadata: { name: "Renamed room", adminPubkeys: [alicePub] } });
alice = m.newState;
r = await call({ cmd: "process", payload: await sealCommit(before, m.commitMessageBase64) });
res = await recv(bob, await sealCommit(before, m.commitMessageBase64)); bob = res.newState;
const j2 = await call({ cmd: "process", payload: (await send(alice, alicePub, "after rename")).payload });
check(r.type === "commit" && r.exporter === await exp(alice), "mls-rs processes a ts-mls metadata commit");
const before2 = alice;
const rm = await removeMemberFromGroup({ state: alice, removedLeafIndex: findMemberLeafIndexByStablePubkey(alice, bobPub)! });
alice = rm.newState;
r = await call({ cmd: "process", payload: await sealCommit(before2, rm.commitMessageBase64) });
check(r.type === "commit" && r.members.length === 2 && !r.members.includes(bobPub) && r.exporter === await exp(alice), "mls-rs processes a ts-mls remove commit");
s = await send(alice, alicePub, "bob is gone"); alice = s.state;
r = await call({ cmd: "process", payload: s.payload });
check(r.event?.content === "bob is gone", "messaging continues after remove");
console.log(`INTEROP PASSED: ${pass} checks (ts-mls via Cordn CLI code <-> mls-rs 0.58)`);
rs.stdin.end();
