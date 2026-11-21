// A nostr-tools NIP-17 user ("Carol") for interop tests with the Tab5 messenger.
//   node dm_peer.mjs <relay> <their pubkey hex | any>
// Prints "PUB <hex>", publishes Carol's kind 10050, sends one message, then
// prints "GOT <text>" for each message that arrives (and replies to "ping").
// Group messages (several p tags) print "GROUP <subject>|<text>", and "group ping"
// gets a reply to the whole group.
import { generateSecretKey, getPublicKey, finalizeEvent, SimplePool } from 'nostr-tools'
import * as nip17 from 'nostr-tools/nip17'
import * as nip59 from 'nostr-tools/nip59'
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
await Promise.any(pool.publish([relay], finalizeEvent({ kind: 0, created_at: now(), tags: [], content: JSON.stringify({ name: (process.env.NAME || 'Carol').toLowerCase(), display_name: process.env.NAME || 'Carol' }) }, sk)))
const send = async (text, to = them) => Promise.any(pool.publish([relay], nip17.wrapEvent(sk, { publicKey: to }, text)))
// A NIP-17 group message: one rumor p-tagging everyone, wrapped for each of
// them and for us. (nostr-tools' wrapManyEvents gives each person a rumor with
// only their own p tag, which other apps would read as a 1:1 chat.)
const sendGroup = async (members, text, subject) => {
  const tags = members.map(p => ['p', p])
  if (subject) tags.push(['subject', subject])
  const ev = { kind: 14, created_at: now(), tags, content: text }
  await Promise.all([pub, ...members].map(p => Promise.any(pool.publish([relay], nip59.wrapEvent(ev, sk, p)))))
}
console.log('NPUB', (await import('nostr-tools/nip19')).npubEncode(pub))
if (them !== 'any') { await send('hello from nostr-tools'); console.log('SENT') }
pool.subscribeMany([relay], { kinds: [1059], '#p': [pub] }, {
  onauth,
  async onevent(ev) {
    const r = nip17.unwrapEvent(ev, sk)
    const ps = r.tags.filter(t => t[0] === 'p').map(t => t[1])
    if (ps.length > 1) {
      const subject = (r.tags.find(t => t[0] === 'subject') || [])[1] || ''
      console.log('GROUP', subject + '|' + r.content)
      if (r.content === 'group ping') {
        const members = [...new Set([r.pubkey, ...ps])].filter(p => p !== pub)
        await sendGroup(members, 'group pong'); console.log('SENT group pong')
      }
      return
    }
    if (them !== 'any' && r.pubkey !== them) return
    console.log('GOT', r.content)
    if (r.content === 'ping') { await send('pong', r.pubkey); console.log('SENT pong') }
    if (r.content.startsWith('ping ')) { await send('pong: ' + r.content.slice(5) + ' 👋 café ❤️⚡️🍣 👍🏽 👨‍👩‍👧 🦊⛩️', r.pubkey); console.log('SENT pong') }
  }
})
