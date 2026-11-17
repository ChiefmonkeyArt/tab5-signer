// A nostr-tools NIP-17 user ("Carol") for interop tests with the Tab5 messenger.
//   node dm_peer.mjs <relay> <their pubkey hex | any>
// Prints "PUB <hex>", publishes Carol's kind 10050, sends one message, then
// prints "GOT <text>" for each message that arrives (and replies to "ping").
import { generateSecretKey, getPublicKey, finalizeEvent, SimplePool } from 'nostr-tools'
import * as nip17 from 'nostr-tools/nip17'
import { useWebSocketImplementation } from 'nostr-tools/pool'
import WebSocket from 'ws'
useWebSocketImplementation(WebSocket)
globalThis.WebSocket ??= WebSocket

const [relay, them] = process.argv.slice(2)
const sk = generateSecretKey(), pub = getPublicKey(sk)
const pool = new SimplePool()
const onauth = async evt => finalizeEvent(evt, sk)
console.log('PUB', pub)
const now = () => Math.floor(Date.now() / 1000)
await Promise.any(pool.publish([relay], finalizeEvent({ kind: 10050, created_at: now(), tags: [['relay', relay]], content: '' }, sk)))
await Promise.any(pool.publish([relay], finalizeEvent({ kind: 0, created_at: now(), tags: [], content: JSON.stringify({ name: 'carol', display_name: 'Carol' }) }, sk)))
const send = async (text, to = them) => Promise.any(pool.publish([relay], nip17.wrapEvent(sk, { publicKey: to }, text)))
console.log('NPUB', (await import('nostr-tools/nip19')).npubEncode(pub))
if (them !== 'any') { await send('hello from nostr-tools'); console.log('SENT') }
pool.subscribeMany([relay], { kinds: [1059], '#p': [pub] }, {
  onauth,
  async onevent(ev) {
    const r = nip17.unwrapEvent(ev, sk)
    if (them !== 'any' && r.pubkey !== them) return
    console.log('GOT', r.content)
    if (r.content === 'ping') { await send('pong', r.pubkey); console.log('SENT pong') }
    if (r.content.startsWith('ping ')) { await send('pong: ' + r.content.slice(5) + ' 👋 café', r.pubkey); console.log('SENT pong') }
  }
})
