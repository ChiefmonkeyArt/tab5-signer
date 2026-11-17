// Demo Lightning wallet for trying the till without real sats (NIP-47, fake invoices).
//   node demo-wallet.mjs [relay] [seconds-until-paid]
// Prints a nostr+walletconnect:// code. Paste it into Till > Settings > Wallet.
// Every invoice it makes is marked paid after the delay. Nothing is real.
import { generateSecretKey, getPublicKey, finalizeEvent, nip04 } from 'nostr-tools'
import { Relay, useWebSocketImplementation } from 'nostr-tools/relay'
import WebSocket from 'ws'
import { createHash, randomBytes } from 'crypto'
useWebSocketImplementation(WebSocket)

const url = process.argv[2] || 'wss://nos.lol'
const delay = Number(process.argv[3] || 8) * 1000
const wsk = generateSecretKey(), wpk = getPublicKey(wsk)
const csk = generateSecretKey(), cpk = getPublicKey(csk)
const invoices = new Map()
const relay = await Relay.connect(url)
await relay.publish(finalizeEvent({ kind: 13194, created_at: Math.floor(Date.now() / 1000), tags: [], content: 'make_invoice lookup_invoice' }, wsk))
console.log(`nostr+walletconnect://${wpk}?relay=${encodeURIComponent(url)}&secret=${Buffer.from(csk).toString('hex')}`)

relay.subscribe([{ kinds: [23194], '#p': [wpk], since: Math.floor(Date.now() / 1000) - 5 }], {
  async onevent(ev) {
    if (ev.pubkey !== cpk) return
    const req = JSON.parse(await nip04.decrypt(wsk, ev.pubkey, ev.content))
    let reply
    if (req.method === 'make_invoice') {
      const pre = randomBytes(32), hash = createHash('sha256').update(pre).digest('hex')
      const inv = { type: 'incoming', invoice: `lnbc${req.params.amount / 1000}n1demo${hash}`, payment_hash: hash,
        amount: req.params.amount, description: req.params.description || '', created_at: Math.floor(Date.now() / 1000) }
      invoices.set(hash, inv)
      setTimeout(() => { inv.settled_at = Math.floor(Date.now() / 1000); inv.state = 'settled'; console.log('paid', inv.amount / 1000, 'sats') }, delay)
      reply = { result_type: 'make_invoice', result: inv }
      console.log('invoice', inv.amount / 1000, 'sats')
    } else if (req.method === 'lookup_invoice') {
      const inv = invoices.get(req.params.payment_hash)
      reply = inv ? { result_type: 'lookup_invoice', result: inv } : { result_type: 'lookup_invoice', error: { code: 'NOT_FOUND', message: 'not found' } }
    } else reply = { result_type: req.method, error: { code: 'NOT_IMPLEMENTED', message: 'demo wallet' } }
    const content = await nip04.encrypt(wsk, ev.pubkey, JSON.stringify(reply))
    await relay.publish(finalizeEvent({ kind: 23195, created_at: Math.floor(Date.now() / 1000), tags: [['p', ev.pubkey], ['e', ev.id]], content }, wsk))
  }
})
