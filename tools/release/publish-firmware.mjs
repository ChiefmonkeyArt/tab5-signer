#!/usr/bin/env node
// Signs and publishes a Torii Companion firmware release (NIP-94, kind 1063).
//
//   NOSTR_SECRET_KEY=nsec1... node publish-firmware.mjs \
//     --file ../../firmware/build/tab5_signer.bin \
//     --blossom https://blossom.example.com     (or --url https://.../tab5_signer.bin)
//     --summary "Group chats and a faster camera" \
//     [--notes "longer notes"] [--relay wss://...]... [--key-file path] [--dry-run]
//
// The Tab5 only installs it if the key matches the publisher built into its
// firmware (menuconfig > Torii Companion > Update publisher) and the version
// is newer than what it runs. The version comes from ../../VERSION.
import { finalizeEvent, getPublicKey } from 'nostr-tools'
import * as nip19 from 'nostr-tools/nip19'
import WebSocket from 'ws'
import crypto from 'node:crypto'
import fs from 'node:fs'
import path from 'node:path'
import { fileURLToPath } from 'node:url'

const here = path.dirname(fileURLToPath(import.meta.url))
const args = { relay: [] }
for (let i = 2; i < process.argv.length; i++) {
  const a = process.argv[i].replace(/^--/, '')
  if (a === 'dry-run') args.dry = true
  else if (a === 'relay') args.relay.push(process.argv[++i])
  else args[a] = process.argv[++i]
}
const die = m => { console.error(m); process.exit(1) }
if (!args.file || (!args.url && !args.blossom) || !args.summary)
  die('usage: publish-firmware.mjs --file BIN (--url URL | --blossom SERVER) --summary TEXT [--notes TEXT] [--relay URL]... [--key-file FILE] [--dry-run]')

const secret = (process.env.NOSTR_SECRET_KEY || (args['key-file'] && fs.readFileSync(args['key-file'], 'utf8')) || '').trim()
if (!secret) die('set NOSTR_SECRET_KEY or --key-file (the publisher nsec)')
const sk = secret.startsWith('nsec') ? nip19.decode(secret).data : Uint8Array.from(Buffer.from(secret, 'hex'))
const pk = getPublicKey(sk)

const version = fs.readFileSync(path.join(here, '../../VERSION'), 'utf8').trim()
if (!/^\d+\.\d+\.\d+$/.test(version)) die(`VERSION must look like 1.2.3, got "${version}"`)
const bin = fs.readFileSync(args.file)
if (bin[0] !== 0xe9) die(`${args.file} doesn't look like an ESP32 app image`)
if (bin.length > 6 * 1024 * 1024) die('image is bigger than an app slot (6 MB)')
const sha = crypto.createHash('sha256').update(bin).digest('hex')
const now = Math.floor(Date.now() / 1000)

let url = args.url
if (args.blossom) {
  // BUD-02 upload, authorised with a short-lived kind 24242 event.
  const auth = finalizeEvent({ kind: 24242, created_at: now, content: `Upload Torii Companion ${version}`,
    tags: [['t', 'upload'], ['x', sha], ['expiration', String(now + 300)]] }, sk)
  const server = args.blossom.replace(/\/$/, '')
  if (args.dry) url = `${server}/${sha}.bin`
  else {
    const res = await fetch(`${server}/upload`, { method: 'PUT', body: bin, headers: {
      'Content-Type': 'application/octet-stream',
      Authorization: 'Nostr ' + Buffer.from(JSON.stringify(auth)).toString('base64') } })
    if (!res.ok) die(`Blossom upload failed: ${res.status} ${await res.text()}`)
    const desc = await res.json()
    if (desc.sha256 !== sha) die('Blossom server stored a different file')
    url = desc.url
  }
}
if (!url.startsWith('https://')) die('the download address must be https://')

// Check the file is really there before telling every Tab5 about it.
if (!args.dry) {
  const head = await fetch(url, { method: 'HEAD', redirect: 'follow' })
  if (!head.ok) die(`can't reach ${url} (${head.status})`)
  const len = head.headers.get('content-length')
  if (len && Number(len) !== bin.length) die(`${url} is ${len} bytes, expected ${bin.length}`)
}

const ev = finalizeEvent({ kind: 1063, created_at: now, content: args.notes || '', tags: [
  ['url', url], ['x', sha], ['ox', sha], ['size', String(bin.length)], ['m', 'application/octet-stream'],
  ['t', 'torii-companion-firmware'], ['target', 'tab5'], ['version', version], ['summary', args.summary],
  ['alt', `Torii Companion ${version} firmware for the M5Stack Tab5`]] }, sk)

console.log(`publisher ${nip19.npubEncode(pk)}`)
console.log(`version   ${version}  ${bin.length} bytes  sha256 ${sha}`)
console.log(`url       ${url}`)
if (args.dry) { console.log(JSON.stringify(ev, null, 2)); process.exit(0) }

const relays = args.relay.length ? args.relay : ['wss://nos.lol', 'wss://relay.damus.io', 'wss://relay.primal.net']
const results = await Promise.all(relays.map(r => new Promise(done => {
  const ws = new WebSocket(r)
  const t = setTimeout(() => { ws.terminate(); done([r, false, 'timeout']) }, 10000)
  ws.on('open', () => ws.send(JSON.stringify(['EVENT', ev])))
  ws.on('message', m => { const [k, , ok, msg] = JSON.parse(m); if (k === 'OK') { clearTimeout(t); ws.close(); done([r, ok, msg]) } })
  ws.on('error', e => { clearTimeout(t); done([r, false, e.message]) })
})))
for (const [r, ok, msg] of results) console.log(`${ok ? 'ok  ' : 'FAIL'} ${r} ${msg || ''}`)
if (!results.some(x => x[1])) die('no relay accepted the release')
console.log(`event     ${nip19.neventEncode({ id: ev.id, relays: relays.slice(0, 2) })}`)
