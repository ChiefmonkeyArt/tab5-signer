// Seeds a local relay with Torii Quest gamestr scores (kind 30762), profiles
// and a follow list, then prints "ME <hex>" for tests/quest/run.sh.
import { generateSecretKey, getPublicKey, finalizeEvent } from 'nostr-tools'
import { nsecEncode } from 'nostr-tools/nip19'
import WebSocket from 'ws'

const relay = process.argv[2]
const key = () => { const sk = generateSecretKey(); return { sk, pk: getPublicKey(sk) } }
const me = key(), alice = key(), bob = key(), dan = key(), mallory = key(), eve = key()
const now = Math.floor(Date.now() / 1000)
const score = (k, s, at, extra = []) => finalizeEvent({ kind: 30762, created_at: at, content: '',
  tags: [['d', `torii-quest:${k.pk}`], ['game', 'torii-quest'], ['score', String(s)], ['p', k.pk], ...extra] }, k.sk)
const evs = [
  score(me, 120, now - 50, [['duration', '95']]),
  score(alice, 300, now - 40),
  score(bob, 500, now - 900),          // older: replaced by the 50 below
  score(bob, 50, now - 30),
  score(dan, 200, now - 20),
  finalizeEvent({ kind: 30762, created_at: now, content: '',   // claims to be me: ignored
    tags: [['d', `torii-quest:${me.pk}`], ['game', 'torii-quest'], ['score', '9999'], ['p', me.pk]] }, mallory.sk),
  finalizeEvent({ kind: 30762, created_at: now, content: '',   // bad score: ignored
    tags: [['game', 'torii-quest'], ['score', 'lots'], ['p', eve.pk]] }, eve.sk),
  finalizeEvent({ kind: 30762, created_at: now, content: '',   // another game: ignored
    tags: [['game', 'other-game'], ['score', '7777'], ['p', eve.pk]] }, eve.sk),
  finalizeEvent({ kind: 0, created_at: now, content: JSON.stringify({ name: 'chief', display_name: 'Chiefmonkey' }), tags: [] }, me.sk),
  finalizeEvent({ kind: 0, created_at: now, content: JSON.stringify({ name: 'Alice' }), tags: [] }, alice.sk),
  finalizeEvent({ kind: 3, created_at: now - 100, content: '', tags: [['p', bob.pk]] }, me.sk),  // older list
  finalizeEvent({ kind: 3, created_at: now, content: '', tags: [['p', alice.pk], ['p', dan.pk]] }, me.sk),
]
const ws = new WebSocket(relay)
ws.on('open', () => { for (const e of evs) ws.send(JSON.stringify(['EVENT', e])) })
let oks = 0
ws.on('message', m => {
  if (JSON.parse(m)[0] === 'OK' && ++oks === evs.length) {
    console.log(`ME ${me.pk}`); console.log(`NSEC ${nsecEncode(me.sk)}`); console.log(`ALICE ${alice.pk}`); console.log(`DAN ${dan.pk}`); console.log(`BOB ${bob.pk}`)
    ws.close()
  }
})
