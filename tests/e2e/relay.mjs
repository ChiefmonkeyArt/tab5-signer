// Tiny in-memory Nostr relay for local tests (NIP-01 subset). ws://127.0.0.1:PORT
import { WebSocketServer } from 'ws'
import { verifyEvent, matchFilters } from 'nostr-tools'

const port = Number(process.argv[2] || 7777)
const wss = new WebSocketServer({ host: '127.0.0.1', port })
const events = []
const subs = new Map() // ws -> Map(id, filters)

wss.on('connection', ws => {
  subs.set(ws, new Map())
  ws.on('message', raw => {
    let msg
    try { msg = JSON.parse(raw) } catch { return }
    const [type, ...rest] = msg
    if (type === 'EVENT') {
      const ev = rest[0]
      if (!verifyEvent(ev)) return ws.send(JSON.stringify(['OK', ev?.id, false, 'invalid: bad signature']))
      if (!(ev.kind >= 20000 && ev.kind < 30000)) events.push(ev)
      ws.send(JSON.stringify(['OK', ev.id, true, '']))
      for (const [c, m] of subs) for (const [id, f] of m) if (matchFilters(f, ev)) c.send(JSON.stringify(['EVENT', id, ev]))
    } else if (type === 'REQ') {
      const [id, ...filters] = rest
      subs.get(ws).set(id, filters)
      for (const ev of events) if (matchFilters(filters, ev)) ws.send(JSON.stringify(['EVENT', id, ev]))
      ws.send(JSON.stringify(['EOSE', id]))
    } else if (type === 'CLOSE') {
      subs.get(ws).delete(rest[0])
    }
  })
  ws.on('close', () => subs.delete(ws))
})
console.log(`relay on ws://127.0.0.1:${port}`)
