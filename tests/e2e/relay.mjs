// Tiny in-memory Nostr relay for local tests (NIP-01 subset). ws://127.0.0.1:PORT
// With AUTH=1 it acts like a NIP-17 inbox relay: gift wraps (kind 1059) are only
// served after NIP-42 AUTH, and only to the key they are addressed to.
import { WebSocketServer } from 'ws'
import { verifyEvent, matchFilters } from 'nostr-tools'
import { randomBytes } from 'crypto'
const AUTH = process.env.AUTH === '1'

const port = Number(process.argv[2] || 7777)
const wss = new WebSocketServer({ host: '127.0.0.1', port })
const events = []
const subs = new Map() // ws -> Map(id, filters)

wss.on('connection', ws => {
  subs.set(ws, new Map())
  const challenge = randomBytes(16).toString('hex')
  let authed = null
  const allowed = ev => !AUTH || ev.kind !== 1059 || ev.tags.some(t => t[0] === 'p' && t[1] === authed)
  if (AUTH) ws.send(JSON.stringify(['AUTH', challenge]))
  ws.on('message', raw => {
    let msg
    try { msg = JSON.parse(raw) } catch { return }
    const [type, ...rest] = msg
    if (type === 'EVENT') {
      const ev = rest[0]
      if (!verifyEvent(ev)) return ws.send(JSON.stringify(['OK', ev?.id, false, 'invalid: bad signature']))
      if (!(ev.kind >= 20000 && ev.kind < 30000)) events.push(ev)
      ws.send(JSON.stringify(['OK', ev.id, true, '']))
      for (const [c, m] of subs) for (const [id, f] of m) if (matchFilters(f, ev) && c.allowed(ev)) c.send(JSON.stringify(['EVENT', id, ev]))
    } else if (type === 'REQ') {
      const [id, ...filters] = rest
      if (AUTH && !authed && filters.some(f => (f.kinds || []).includes(1059)))
        return ws.send(JSON.stringify(['CLOSED', id, 'auth-required: messages need AUTH']))
      subs.get(ws).set(id, filters)
      for (const ev of events) if (matchFilters(filters, ev) && allowed(ev)) ws.send(JSON.stringify(['EVENT', id, ev]))
      ws.send(JSON.stringify(['EOSE', id]))
    } else if (type === 'AUTH') {
      const ev = rest[0]
      const ok = verifyEvent(ev) && ev.kind === 22242 && ev.tags.some(t => t[0] === 'challenge' && t[1] === challenge) &&
        Math.abs(ev.created_at - Date.now() / 1000) < 600
      if (ok) authed = ev.pubkey
      ws.send(JSON.stringify(['OK', ev?.id, ok, ok ? '' : 'auth-required: bad auth']))
      if (ok) console.log('AUTH', ev.pubkey)
    } else if (type === 'CLOSE') {
      subs.get(ws).delete(rest[0])
    }
  })
  ws.allowed = allowed
  ws.on('close', () => subs.delete(ws))
})
console.log(`relay on ws://127.0.0.1:${port}`)
