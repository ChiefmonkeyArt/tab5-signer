// Mock Nostr Wallet Connect (NIP-47) wallet service for tests.
//   node nwc_wallet.mjs <relay> nip44|nip04
// Prints "URI nostr+walletconnect://..." then answers get_info, make_invoice
// and lookup_invoice. Invoices count as paid on the second lookup.
import { generateSecretKey, getPublicKey, finalizeEvent, SimplePool } from 'nostr-tools'
import * as nip44 from 'nostr-tools/nip44'
import * as nip04 from 'nostr-tools/nip04'
import { useWebSocketImplementation } from 'nostr-tools/pool'
const bytesToHex = b => Buffer.from(b).toString('hex')
import { randomBytes } from 'crypto'
import WebSocket from 'ws'
useWebSocketImplementation(WebSocket)
globalThis.WebSocket ??= WebSocket

const [relay, mode = 'nip44'] = process.argv.slice(2)
const wallet = generateSecretKey(), walletPub = getPublicKey(wallet)
const client = generateSecretKey(), clientPub = getPublicKey(client)
const pool = new SimplePool()
const invoices = new Map()

const infoTags = mode === 'nip44' ? [['encryption', 'nip44_v2 nip04']] : []
await Promise.any(pool.publish([relay], finalizeEvent({ kind: 13194, created_at: Math.floor(Date.now() / 1000), tags: infoTags, content: 'get_info make_invoice lookup_invoice' }, wallet)))
console.log(`URI nostr+walletconnect://${walletPub}?relay=${encodeURIComponent(relay)}&secret=${bytesToHex(client)}`)

pool.subscribeMany([relay], [{ kinds: [23194], '#p': [walletPub] }], {
  async onevent(ev) {
    if (ev.pubkey !== clientPub) return
    const n44 = ev.tags.some(t => t[0] === 'encryption' && t[1] === 'nip44_v2')
    if ((mode === 'nip44') !== n44) { console.log('WRONG_ENCRYPTION'); return }
    const ck = nip44.getConversationKey(wallet, clientPub)
    const req = JSON.parse(n44 ? nip44.decrypt(ev.content, ck) : await nip04.decrypt(wallet, clientPub, ev.content))
    let result
    if (req.method === 'get_info') result = { alias: 'Mock wallet', methods: ['make_invoice', 'lookup_invoice'] }
    else if (req.method === 'make_invoice') {
      const hash = bytesToHex(randomBytes(32))
      invoices.set(hash, { lookups: 0, amount: req.params.amount })
      result = { type: 'incoming', invoice: 'lnbc' + req.params.amount / 1000 + 'n1mock' + hash.slice(0, 20), payment_hash: hash, amount: req.params.amount, description: req.params.description }
      console.log('INVOICE', req.params.amount, req.params.description)
    } else if (req.method === 'lookup_invoice') {
      const inv = invoices.get(req.params.payment_hash)
      inv.lookups++
      result = { type: 'incoming', payment_hash: req.params.payment_hash, amount: inv.amount, settled_at: inv.lookups >= 2 ? Math.floor(Date.now() / 1000) : null }
      console.log('LOOKUP', inv.lookups)
    }
    const body = JSON.stringify({ result_type: req.method, result: result ?? null, error: result ? null : { code: 'NOT_IMPLEMENTED', message: 'nope' } })
    const content = n44 ? nip44.encrypt(body, ck) : await nip04.encrypt(wallet, clientPub, body)
    const tags = [['p', clientPub], ['e', ev.id]]
    if (n44) tags.push(['encryption', 'nip44_v2'])
    pool.publish([relay], finalizeEvent({ kind: 23195, created_at: Math.floor(Date.now() / 1000), tags, content }, wallet))
  }
})
