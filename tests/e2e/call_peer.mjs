// A 0xchat-style caller for interop tests with the Tab5's voice calls.
//   node call_peer.mjs <relay> answer            wait for a call and pick up
//   node call_peer.mjs <relay> call <pubkey hex>  ring the Tab5
// Signals are kind 25050 rumors, NIP-59 gift-wrapped with ["k"] and
// ["expiration"] tags, exactly as 0xchat sends them. Audio is WebRTC
// (werift) with G.711 A-law, opus offered first like a phone would.
// Env: TURN=turn:host:port TURN_USER TURN_PASS, RELAY_ONLY=1 (relay
// candidates only), VIDEO=1 (offer a video track too), SECS=6 (talk time),
// HANGUP=me|them (who ends it; default me), DM=<hex> (send a message first),
// TONE=1000 (Hz we send), LISTEN=500 (Hz we expect to hear), SK=<hex> (reuse a key),
// WAIT=90 (seconds before giving up).
// Prints PUB/NPUB, then SIGNAL lines, then RESULT {json}.
import { generateSecretKey, getPublicKey, finalizeEvent, SimplePool, getEventHash } from 'nostr-tools'
import * as nip17 from 'nostr-tools/nip17'
import * as nip44 from 'nostr-tools/nip44'
import { npubEncode } from 'nostr-tools/nip19'
import { hexToBytes } from 'nostr-tools/utils'
import { useWebSocketImplementation } from 'nostr-tools/pool'
import WebSocket from 'ws'
import { createRequire } from 'module'
const require = createRequire(import.meta.url)
const { RTCPeerConnection, RTCRtpCodecParameters, MediaStreamTrack, RtpPacket, RtpHeader } = require('werift')
useWebSocketImplementation(WebSocket)
globalThis.WebSocket ??= WebSocket

const [relay, mode, target] = process.argv.slice(2)
const env = process.env
const SECS = +(env.SECS || 6), TONE = +(env.TONE || 1000), LISTEN = +(env.LISTEN || 500)
const sk = env.SK ? hexToBytes(env.SK) : generateSecretKey(), pub = getPublicKey(sk)
const pool = new SimplePool()
const now = () => Math.floor(Date.now() / 1000)
const log = (...a) => console.log(...a)
log('PUB', pub)
log('NPUB', npubEncode(pub))
await Promise.any(pool.publish([relay], finalizeEvent({ kind: 10050, created_at: now(), tags: [['relay', relay]], content: '' }, sk)))
await Promise.any(pool.publish([relay], finalizeEvent({ kind: 0, created_at: now(), tags: [], content: JSON.stringify({ name: 'zoe', display_name: 'Zoe (0xchat)' }) }, sk)))
if (env.DM) await Promise.any(pool.publish([relay], nip17.wrapEvent(sk, { publicKey: env.DM }, 'hi, can I call you?')))

// ---- G.711 A-law ----
function alawEncode(s) {
  let sign = (~s >> 8) & 0x80
  if (!sign) s = -s
  if (s > 32635) s = 32635
  let e = 7, m
  if (s >= 256) { for (let x = 0x4000; (s & x) === 0 && e > 1; x >>= 1) e--; m = (s >> (e + 3)) & 0x0f } else { e = 0; m = s >> 4 }
  return ((e << 4) | m | sign) ^ 0x55
}
function alawDecode(a) {
  a ^= 0x55
  let t = (a & 0x0f) << 4, seg = (a & 0x70) >> 4
  if (seg === 0) t += 8; else if (seg === 1) t += 0x108; else t = (t + 0x108) << (seg - 1)
  return a & 0x80 ? t : -t
}
// Strength of one frequency over the whole recording, relative to all energy.
function toneShare(pcm, hz) {
  const n = pcm.length; if (!n) return 0
  const k = 2 * Math.cos(2 * Math.PI * hz / 8000)
  let s1 = 0, s2 = 0, all = 0
  for (const x of pcm) { const s0 = x + k * s1 - s2; s2 = s1; s1 = s0; all += x * x }
  const p = s1 * s1 + s2 * s2 - k * s1 * s2
  return all ? (2 * p / n) / all : 0
}

// ---- signals ----
async function sendSignal(to, type, content, e = '') {
  const rumor = { kind: 25050, created_at: now(), pubkey: pub, tags: [['type', type], ['p', to], ['e', e]], content: JSON.stringify(content) }
  rumor.id = getEventHash(rumor)
  const seal = finalizeEvent({ kind: 13, created_at: now(), tags: [], content: nip44.encrypt(JSON.stringify(rumor), nip44.getConversationKey(sk, to)) }, sk)
  const wsk = generateSecretKey()
  const wrap = finalizeEvent({ kind: 1059, created_at: now(), tags: [['p', to], ['k', type === 'offer' ? '25050' : '25051'], ['expiration', String(now() + 60)]], content: nip44.encrypt(JSON.stringify(seal), nip44.getConversationKey(wsk, to)) }, wsk)
  await Promise.any(pool.publish([relay], wrap))
  log('SIGNAL sent', type, content.reason || '')
  return rumor.id
}

const iceServers = env.TURN ? [{ urls: env.TURN, username: env.TURN_USER, credential: env.TURN_PASS }] : []
const codecs = { audio: [
  new RTCRtpCodecParameters({ mimeType: 'audio/opus', clockRate: 48000, channels: 2, payloadType: 111 }),
  new RTCRtpCodecParameters({ mimeType: 'audio/PCMA', clockRate: 8000, channels: 1, payloadType: 8 }),
  new RTCRtpCodecParameters({ mimeType: 'audio/PCMU', clockRate: 8000, channels: 1, payloadType: 0 }) ],
  video: [new RTCRtpCodecParameters({ mimeType: 'video/VP8', clockRate: 90000, payloadType: 96 })] }
const on = v => !!v && v !== '0'
const VIDEO = on(env.VIDEO), RELAY_ONLY = on(env.RELAY_ONLY)
const pc = new RTCPeerConnection({ codecs, iceServers, bundlePolicy: 'max-bundle', iceUseLinkLocalAddress: true, iceTransportPolicy: RELAY_ONLY ? 'relay' : 'all' })
const track = new MediaStreamTrack({ kind: 'audio' })
const tr = pc.addTransceiver(track, { direction: 'sendrecv' })
if (VIDEO) pc.addTransceiver('video', { direction: 'sendrecv' })
// werift falls back to a Google STUN server when none is set (even with only
// TURN); keep the test local, as the Tab5 is.
for (const t of pc.secureManager.iceTransports) t.iceGather.connection.stunServer = undefined
const heard = []
let rx = 0
tr.onTrack.subscribe(t => t.onReceiveRtp.subscribe(p => { rx++; if (p.header.payloadType === 8) for (const b of p.payload) heard.push(alawDecode(b)) }))
const cands = { host: 0, srflx: 0, relay: 0 }
const countCands = sdp => { for (const m of sdp.matchAll(/typ (host|srflx|relay)/g)) cands[m[1]]++ }
let connectedAt = 0, peer = target, session = '', offerId = '', theirReason = null, done = false
pc.connectionStateChange.subscribe(s => { log('STATE', s); if (s === 'connected' && !connectedAt) connectedAt = Date.now() })
const gathered = () => new Promise(r => { if (pc.iceGatheringState === 'complete') r(); else pc.iceGatheringStateChange.subscribe(s => s === 'complete' && r()) })
// Trickle our candidates too, as 0xchat does (the SDP already has them).
async function trickle() {
  for (const l of pc.localDescription.sdp.split('\r\n')) if (l.startsWith('a=candidate:'))
    await sendSignal(peer, 'candidate', { candidate: { sdpMLineIndex: 0, sdpMid: '0', candidate: l.slice(2) }, session_id: session }, offerId)
}

let ts = 0, seq = 0, phase = 0
const timer = setInterval(() => {
  if (pc.connectionState !== 'connected') return
  const p = Buffer.alloc(160)
  for (let i = 0; i < 160; i++) p[i] = alawEncode(Math.round(8000 * Math.sin(2 * Math.PI * TONE * (phase++) / 8000)))
  track.writeRtp(new RtpPacket(new RtpHeader({ payloadType: 8, sequenceNumber: seq++ & 0xffff, timestamp: (ts += 160) >>> 0 }), p))
}, 20)

const START = Math.floor(Date.now() / 1000)
const sub = pool.subscribeMany([relay], { kinds: [1059], '#p': [pub] }, {
  onauth: async evt => finalizeEvent(evt, sk),
  async onevent(ev) {
    let r
    try { r = nip17.unwrapEvent(ev, sk) } catch { return }
    if (r.kind !== 25050) return
    // Gift wraps have random times, but the signed signal inside doesn't:
    // drop signals from before this run (same key, earlier test).
    if (r.created_at < START - 2) return
    const type = (r.tags.find(t => t[0] === 'type') || [])[1]
    const c = JSON.parse(r.content)
    log('SIGNAL got', type, c.reason || '')
    if (type === 'offer' && mode === 'answer' && !session) {
      peer = r.pubkey; session = c.session_id; offerId = r.id
      log('FROM', peer)
      countCands(c.description.sdp)
      await pc.setRemoteDescription({ type: 'offer', sdp: c.description.sdp })
      await pc.setLocalDescription(await pc.createAnswer())
      await gathered()
      await sendSignal(peer, 'answer', { description: { sdp: pc.localDescription.sdp, type: 'answer' }, session_id: session }, offerId)
      await trickle()
    } else if (type === 'answer' && c.session_id === session) {
      countCands(c.description.sdp)
      if (env.DEBUG) console.error('--- their answer\n' + c.description.sdp + '\n--- our offer\n' + pc.localDescription.sdp)
      await pc.setRemoteDescription({ type: 'answer', sdp: c.description.sdp })
    } else if (type === 'candidate' && c.session_id === session) {
      countCands(c.candidate.candidate)
      try { await pc.addIceCandidate(c.candidate) } catch (e) { log('CANDIDATE error', e.message) }
    } else if (type === 'disconnect' && c.session_id === session) {
      theirReason = c.reason
      finish()
    }
  }
})

if (mode === 'call') {
  session = `${pub}-${peer}-${START}`
  await pc.setLocalDescription(await pc.createOffer())
  await gathered()
  offerId = await sendSignal(peer, 'offer', { description: { sdp: pc.localDescription.sdp, type: 'offer' }, session_id: session, media: VIDEO ? 'video' : 'audio' })
}

function finish() {
  if (done) return
  done = true
  clearInterval(timer)
  const result = { mode, state: pc.connectionState, rx, heard: heard.length, tone: +toneShare(heard.slice(4000), LISTEN).toFixed(3), their_reason: theirReason, their_candidates: cands,
    relay_only: !!RELAY_ONLY, video: !!VIDEO }
  log('RESULT', JSON.stringify(result))
  setTimeout(() => { sub.close(); pool.close([relay]); pc.close(); process.exit(0) }, 500)
}

// Talk for SECS once connected, then hang up (or wait for them to).
const deadline = Date.now() + 1000 * +(env.WAIT || 90)
const watch = setInterval(async () => {
  if (done) return clearInterval(watch)
  if (Date.now() > deadline) { log('TIMEOUT'); finish(); return }
  if (connectedAt && Date.now() - connectedAt > SECS * 1000 && (env.HANGUP || 'me') === 'me') {
    clearInterval(watch)
    await sendSignal(peer, 'disconnect', { session_id: session, reason: 'hangUp' }, offerId)
    finish()
  }
}, 200)
