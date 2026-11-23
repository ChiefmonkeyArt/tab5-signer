// Alice for tests/cordn: a Torii Teams member using Cordn's own client code
// (cordnClient with transportEncryption "required", as Torii Teams does, and
// ts-mls). She takes the Tab5's key package, adds it, and chats with it.
// Copied into Cordn's packages/cli/src by run.sh. Args: RELAY SERVER_HEX TAB_HEX
import { cordnClient } from "./coordinatorClient.ts";
import { decodeKeyPackage } from "@cordn/core";
import { createMemberArtifacts, createPrivateKeyHex, deriveStablePubkey } from "./utils/mlsIdentity.ts";
import { createGroupState, addMemberToGroup, listGroupMembers } from "./utils/mlsGroupLifecycle.ts";
import { createApplicationMessageBase64, processMessageBase64, encryptGroupPayload, decryptGroupPayload, encodeAuthenticatedSender } from "./utils/mlsMessages.ts";
import { encodeWelcomeBase64 } from "./utils/mlsEncoding.ts";
import { createUnsignedCordnMessageEvent, decodeCordnMessageEvent } from "./messageEnvelope.ts";
import { decodeBase64, encodeBase64 } from "./utils/mlsBase.ts";

const [relay, server, tab] = process.argv.slice(2);
const sleep = (ms: number) => new Promise((r) => setTimeout(r, ms));
function check(c: boolean, what: string) { if (!c) { console.error("FAIL:", what); process.exit(1); } console.log("ok -", what); }

const sk = createPrivateKeyHex(), me = deriveStablePubkey(sk);
const c = new cordnClient({ serverPubkey: server, relays: [relay], privateKey: sk, transportEncryption: "required" });
const art = await createMemberArtifacts(me);
const gid = "torii-cvm-test";
let alice = await createGroupState({ groupId: gid, keyPackage: art.keyPackage, privateKeyPackage: art.privateKeyPackage, metadata: { name: "Torii CVM room", adminPubkeys: [me] } });
const sealed = async (state: any, b64: string) => (await encryptGroupPayload({ state, serializedMlsMessage: decodeBase64(b64) })).encryptedBase64;
async function send(content: string, kind = 9, tags: string[][] = []) {
  const r = await createApplicationMessageBase64({ state: alice, event: createUnsignedCordnMessageEvent({ pubkey: me, content, kind, tags }), authenticatedData: encodeAuthenticatedSender(me) });
  alice = r.newState;
  return c.PostGroupMessage({ gid, msg_64: await sealed(alice, r.opaqueMessageBase64) });
}

// 1. Take the Tab5's key package.
let taken: any = null;
for (let i = 0; i < 120 && !taken; i++) { taken = (await c.ConsumeKeyPackage({ id: tab })).keyPackage; if (!taken) await sleep(250); }
check(!!taken && taken.pk === tab, "took the Tab5 key package from the coordinator");
const args = JSON.parse(taken.event.content).params.arguments;
const kp = decodeKeyPackage(decodeBase64(args.kp_64));
check(new TextDecoder().decode(kp.leafNode.credential.identity) === tab && taken.event.pubkey === tab, "key package identity and publication signer = Tab5 pubkey");

// 2. Add it; post the commit (sealed under the old epoch); leave a Welcome after it.
const before = alice;
const add = await addMemberToGroup({ state: alice, memberKeyPackage: kp });
alice = add.newState;
const commit = await c.PostGroupMessage({ gid, msg_64: await sealed(before, add.commitMessageBase64) });
await c.StoreWelcome({ target_pk: tab, kp_ref: taken.kp_ref, welcome_64: encodeWelcomeBase64(add.welcome), after: commit.cursor });
check(listGroupMembers(alice).length === 2, "added the Tab5 and stored its Welcome");

// 3. A greeting plus six 12 kB messages (over one event's worth in total).
await send("hello Tab5 \u{1F98A}");
for (let i = 0; i < 6; i++) await send(String.fromCharCode(97 + i).repeat(12000));
console.log("sent 7 messages");

// 4. Wait for the Tab5's reply and its key-update commit, then react and say bye.
let after = commit.cursor, got = "", gotId = "", updated = false;
const epoch0 = alice.groupContext.epoch;
for (let i = 0; i < 240 && !(got && updated); i++) {
  const { messages } = await c.FetchManyGroupMessages({ groups: [{ gid, after }] });
  for (const m of messages) {
    after = m.cursor;
    try {
      const { serializedMlsMessage } = await decryptGroupPayload({ state: alice, encryptedBase64: m.msg_64 });
      const res: any = await processMessageBase64({ state: alice, opaqueMessageBase64: encodeBase64(serializedMlsMessage) });
      alice = res.newState;
      if (res.message) { const ev = decodeCordnMessageEvent(res.message); if (ev.pubkey === tab) { got = ev.content; gotId = ev.id; } }
      else if (alice.groupContext.epoch > epoch0) updated = true;
    } catch { /* our own messages */ }
  }
  if (!(got && updated)) await sleep(250);
}
check(got === "hi from the Tab5", "read the Tab5's reply");
check(updated && listGroupMembers(alice).length === 2, "applied the Tab5's update commit (new epoch)");
await send("+", 7, [["e", gotId], ["p", tab]]);
await send("bye Tab5");
console.log("ALICE PASSED");
await sleep(1500);
process.exit(0);
