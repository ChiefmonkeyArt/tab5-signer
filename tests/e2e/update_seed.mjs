// Serves a fake firmware file over local http, publishes signed releases to a
// local relay, and writes the unpublished test cases to <dir>/cases.txt.
//   node update_seed.mjs <relay> <http-port> <dir>
// Prints "PUB <hex>" and keeps serving until killed (tests/update/run.sh).
import { generateSecretKey, getPublicKey, finalizeEvent } from 'nostr-tools'
import WebSocket from 'ws'
import http from 'node:http'
import crypto from 'node:crypto'
import fs from 'node:fs'

const [relay, port, dir] = [process.argv[2], Number(process.argv[3]), process.argv[4]]
const fw = crypto.randomBytes(300 * 1024 + 123)
const sha = crypto.createHash('sha256').update(fw).digest('hex')
const base = `http://127.0.0.1:${port}`

http.createServer((req, res) => {
  if (req.url === '/fw.bin') { res.writeHead(200, { 'Content-Length': fw.length }); return res.end(fw) }
  if (req.url === '/go') { res.writeHead(302, { Location: '/fw.bin' }); return res.end() }
  if (req.url === '/chunked') { res.writeHead(200); res.write(fw.subarray(0, 1000)); return res.end(fw.subarray(1000)) }
  if (req.url === '/short') { res.writeHead(200, { 'Content-Length': fw.length }); res.write(fw.subarray(0, 5000)); return res.destroy() }
  res.writeHead(404); res.end()
}).listen(port, '127.0.0.1')

const key = () => { const sk = generateSecretKey(); return { sk, pk: getPublicKey(sk) } }
const pub = key(), stranger = key()
const now = Math.floor(Date.now() / 1000)
const rel = (k, version, o = {}) => finalizeEvent({
  kind: 1063, created_at: o.at ?? now, content: `Notes for ${version}`,
  tags: [['url', o.url ?? `${base}/go`], ['x', o.x ?? sha], ['size', String(o.size ?? fw.length)],
    ['m', 'application/octet-stream'], ['t', 'torii-companion-firmware'], ['target', o.target ?? 'tab5'],
    ['version', version], ['summary', `Torii Companion ${version}`]] }, k.sk)

const published = [
  rel(pub, '0.9.0'),                         // the one to pick
  rel(pub, '0.7.0'),                         // older than running
  rel(stranger, '9.9.9'),                    // not our publisher
  rel(pub, '5.0.0', { target: 'other' }),    // other device
  rel(pub, '6.0.0', { x: 'zz' }),            // malformed hash
]
const cases = {
  GOOD: rel(pub, '0.9.0'),
  BADHASH: rel(pub, '0.9.1', { x: '0'.repeat(64) }),
  BIGGER: rel(pub, '0.9.2', { size: fw.length - 1 }),
  PUBLICHTTP: rel(pub, '0.9.3', { url: 'http://example.com/fw.bin' }),
  CHUNKED: rel(pub, '0.9.4', { url: `${base}/chunked` }),
  SHORT: rel(pub, '0.9.5', { url: `${base}/short` }),
  TAMPERED: { ...rel(pub, '0.9.6'), content: 'changed after signing' },
}
fs.writeFileSync(`${dir}/cases.txt`, Object.entries(cases).map(([k, v]) => `${k} ${JSON.stringify(v)}`).join('\n') + '\n')
fs.writeFileSync(`${dir}/expected.bin`, fw)

const ws = new WebSocket(relay)
ws.on('open', () => { for (const e of published) ws.send(JSON.stringify(['EVENT', e])) })
let oks = 0
ws.on('message', m => {
  if (JSON.parse(m)[0] === 'OK' && ++oks === published.length) { console.log(`PUB ${pub.pk}`); ws.close() }
})
