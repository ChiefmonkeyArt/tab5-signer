// End-to-end test: nostr-tools (an independent NIP-46 client, as used by
// Nostr web apps) logs in to the Tab5 signer and asks it to sign and encrypt.
//
//   node e2e.mjs bunker   "<bunker://...>"
//   node e2e.mjs connect  <relay>          (prints a nostrconnect:// code on stdout, then waits)
import { BunkerSigner, parseBunkerInput, createNostrConnectURI } from 'nostr-tools/nip46'
import { generateSecretKey, getPublicKey, verifyEvent, SimplePool } from 'nostr-tools'
import * as nip44 from 'nostr-tools/nip44'
import { useWebSocketImplementation } from 'nostr-tools/pool'
import WebSocket from 'ws'
useWebSocketImplementation(WebSocket)
globalThis.WebSocket = WebSocket

const [mode, arg] = process.argv.slice(2)
const ok = (c, m) => { if (!c) { console.error('FAIL', m); process.exit(1) } console.log('ok  ', m) }

async function exercise(signer) {
  const pk = await signer.getPublicKey()
  ok(/^[0-9a-f]{64}$/.test(pk), 'get_public_key returns the user key')
  const ev = await signer.signEvent({ kind: 1, created_at: Math.floor(Date.now() / 1000), tags: [['t', 'tab5']], content: 'Signed on a Tab5' })
  ok(verifyEvent(ev) && ev.pubkey === pk, 'sign_event (kind 1) gives a valid signature from the user key')
  const other = generateSecretKey(), otherPub = getPublicKey(other)
  const ct = await signer.nip44Encrypt(otherPub, 'meet at the stall')
  ok(nip44.decrypt(ct, nip44.getConversationKey(other, pk)) === 'meet at the stall', 'nip44_encrypt readable by the recipient')
  const back = nip44.encrypt('reply from the market', nip44.getConversationKey(other, pk))
  ok(await signer.nip44Decrypt(otherPub, back) === 'reply from the market', 'nip44_decrypt')
  const c04 = await signer.nip04Encrypt(otherPub, 'legacy dm')
  ok(await signer.nip04Decrypt(otherPub, c04) === 'legacy dm', 'nip04 round trip')
  let denied = false
  try { await signer.signEvent({ kind: 0, created_at: Math.floor(Date.now() / 1000), tags: [], content: '{"name":"x"}' }) } catch (e) { denied = /rejected|timed out/.test(String(e)) }
  ok(denied, 'profile update (sensitive kind) is refused when the user taps deny')
  await signer.ping(); ok(true, 'ping')
}

if (mode === 'bunker') {
  const bp = await parseBunkerInput(arg)
  ok(bp && bp.relays.length > 0, 'bunker:// code parses')
  const signer = BunkerSigner.fromBunker(generateSecretKey(), bp, { timeout: 20000 })
  await signer.connect()
  ok(true, 'connect with the one-time secret')
  await exercise(signer)
  // A second app reusing the same (now spent) secret must be refused.
  const thief = BunkerSigner.fromBunker(generateSecretKey(), bp, { timeout: 8000 })
  let refused = false
  try { await thief.connect() } catch (e) { refused = true }
  ok(refused, 'reused bunker secret is refused')
  await signer.close(); await thief.close()
  process.exit(0)
} else if (mode === 'connect') {
  const sk = generateSecretKey()
  const uri = createNostrConnectURI({ clientPubkey: getPublicKey(sk), relays: [arg], secret: Math.random().toString(36).slice(2), name: 'Torii Quest test', url: 'https://example.invalid', perms: ['sign_event:1'] })
  console.log('URI ' + uri)
  const signer = await BunkerSigner.fromURI(sk, uri, { timeout: 20000 }, 30000)
  ok(true, 'signer answered the scanned nostrconnect:// code')
  await exercise(signer)
  await signer.close()
  process.exit(0)
}

// Manual/GUI mode: connect, then ask for one post signature and wait for a tap.
if (mode === 'gui') {
  const sk = generateSecretKey()
  const uri = createNostrConnectURI({ clientPubkey: getPublicKey(sk), relays: [arg], secret: Math.random().toString(36).slice(2), name: 'Torii Quest', url: 'https://quest.example', perms: ['sign_event:1'] })
  console.log('URI ' + uri)
  const signer = await BunkerSigner.fromURI(sk, uri, { timeout: 120000 }, 120000)
  ok(true, 'connected')
  const ev = await signer.signEvent({ kind: 1, created_at: Math.floor(Date.now() / 1000), tags: [], content: 'gm from the market stall, signed on a Tab5' })
  ok(verifyEvent(ev), 'kind 1 signed after tapping Allow')
  const ev2 = await signer.signEvent({ kind: 1, created_at: Math.floor(Date.now() / 1000), tags: [], content: 'second post' })
  ok(verifyEvent(ev2), 'second kind 1 signed')
  await signer.close(); process.exit(0)
}
