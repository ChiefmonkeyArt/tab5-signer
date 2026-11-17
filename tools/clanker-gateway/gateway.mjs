// Clanker gateway: lets only your Torii Companion talk to your AI server.
//
// The device signs every request with NIP-98 (a kind 27235 Nostr event in the
// Authorization header). This checks the signature, the URL, the method, the
// body hash, the time and that the npub is on your list, then passes the
// request to any OpenAI-compatible server (Ollama, llama.cpp, LocalAI,
// speaches, a hosted API...). Your upstream API key never leaves this box.
//
//   ALLOW=npub1... UPSTREAM=http://127.0.0.1:11434/v1 node gateway.mjs
//
// Env:
//   ALLOW         comma-separated npubs or hex pubkeys (required)
//   UPSTREAM      base URL of the AI server, ending in /v1
//   UPSTREAM_KEY  optional Bearer key for the upstream
//   PORT          default 8787
//   PUBLIC_URL    the address the device uses, e.g. https://ai.example.com/v1
//                 (needed behind a reverse proxy; otherwise Host is used)
//   MOCK=1        no upstream: fake replies, for tests
import http from 'node:http';
import crypto from 'node:crypto';
import { verifyEvent, nip19 } from 'nostr-tools';

const PORT = Number(process.env.PORT || 8787);
const UPSTREAM = (process.env.UPSTREAM || '').replace(/\/+$/, '');
const UPSTREAM_KEY = process.env.UPSTREAM_KEY || '';
const PUBLIC_URL = (process.env.PUBLIC_URL || '').replace(/\/+$/, '');
const MOCK = process.env.MOCK === '1';
const MAX_BODY = 10 * 1024 * 1024;

// ALLOW=* lets any valid signature in, and only in MOCK mode (for tests).
const ANY = process.env.ALLOW === '*' && process.env.MOCK === '1';
const allow = new Set(
  (process.env.ALLOW || '')
    .split(',')
    .map((s) => s.trim())
    .filter((s) => s && s !== '*')
    .map((s) => (s.startsWith('npub') ? nip19.decode(s).data : s.toLowerCase())),
);
if (!allow.size && !ANY) {
  console.error('set ALLOW to your device npub');
  process.exit(1);
}
if (!MOCK && !UPSTREAM) {
  console.error('set UPSTREAM (e.g. http://127.0.0.1:11434/v1) or MOCK=1');
  process.exit(1);
}

const seen = new Map(); // event id -> expiry, stops replays
function remember(id) {
  const now = Date.now();
  for (const [k, t] of seen) if (t < now) seen.delete(k);
  if (seen.has(id)) return false;
  seen.set(id, now + 120000);
  return true;
}

function check(req, body) {
  const h = req.headers.authorization || '';
  if (!h.startsWith('Nostr ')) return 'no NIP-98 header';
  let ev;
  try {
    ev = JSON.parse(Buffer.from(h.slice(6), 'base64').toString('utf8'));
  } catch {
    return 'bad header';
  }
  if (ev.kind !== 27235) return 'wrong kind';
  if (Math.abs(Date.now() / 1000 - ev.created_at) > 60) return 'stale';
  const tag = (n) => (ev.tags.find((t) => t[0] === n) || [])[1];
  const u = tag('u') || '';
  const want = PUBLIC_URL
    ? [PUBLIC_URL + req.url.replace(/^\/v1/, '')]
    : [`http://${req.headers.host}${req.url}`, `https://${req.headers.host}${req.url}`];
  if (!want.includes(u)) return 'wrong url';
  if ((tag('method') || '').toUpperCase() !== req.method) return 'wrong method';
  if (body.length) {
    const sum = crypto.createHash('sha256').update(body).digest('hex');
    if (tag('payload') !== sum) return 'body hash mismatch';
  }
  if (!verifyEvent(ev)) return 'bad signature';
  if (!ANY && !allow.has(ev.pubkey)) return 'npub not allowed';
  if (!remember(ev.id)) return 'replayed';
  return { pubkey: ev.pubkey };
}

// ---------------------------------------------------------------- mock

function tone(seconds, rate = 22050) {
  const n = Math.floor(seconds * rate);
  const b = Buffer.alloc(44 + n * 2);
  b.write('RIFF', 0);
  b.writeUInt32LE(36 + n * 2, 4);
  b.write('WAVEfmt ', 8);
  b.writeUInt32LE(16, 16);
  b.writeUInt16LE(1, 20);
  b.writeUInt16LE(1, 22);
  b.writeUInt32LE(rate, 24);
  b.writeUInt32LE(rate * 2, 28);
  b.writeUInt16LE(2, 32);
  b.writeUInt16LE(16, 34);
  b.write('data', 36);
  b.writeUInt32LE(n * 2, 40);
  for (let i = 0; i < n; i++) b.writeInt16LE(Math.round(6000 * Math.sin((2 * Math.PI * 440 * i) / rate)), 44 + i * 2);
  return b;
}

function mock(req, body, res) {
  const path = req.url.replace(/^\/v1/, '');
  const json = (o) => {
    res.writeHead(200, { 'content-type': 'application/json' });
    res.end(JSON.stringify(o));
  };
  if (path === '/models') return json({ data: [{ id: 'mock-clanker' }] });
  if (path === '/chat/completions') {
    const j = JSON.parse(body.toString('utf8'));
    const users = j.messages.filter((m) => m.role === 'user');
    const last = users[users.length - 1]?.content || '';
    console.log(`CHAT ${j.messages.length} messages, system=${j.messages[0]?.role === 'system'} last=${last}`);
    return json({ choices: [{ message: { role: 'assistant', content: `<think>hm</think>You said: ${last}` } }] });
  }
  if (path === '/audio/transcriptions') {
    const s = body.toString('latin1');
    const model = (s.match(/name="model"\r\n\r\n([^\r]*)/) || [])[1];
    const i = s.indexOf('RIFF');
    const samples = i >= 0 ? body.readUInt32LE(i + 40) / 2 : 0;
    const rate = i >= 0 ? body.readUInt32LE(i + 24) : 0;
    console.log(`STT model=${model} samples=${samples} rate=${rate}`);
    return json({ text: ' what is the price of a sat ' });
  }
  if (path === '/audio/speech') {
    const j = JSON.parse(body.toString('utf8'));
    console.log(`TTS voice=${j.voice} format=${j.response_format} input=${j.input}`);
    res.writeHead(200, { 'content-type': 'audio/wav' });
    return res.end(tone(0.5));
  }
  res.writeHead(404, { 'content-type': 'application/json' });
  res.end(JSON.stringify({ error: { message: 'not found' } }));
}

// ---------------------------------------------------------------- proxy

async function proxy(req, body, res) {
  const path = req.url.replace(/^\/v1/, '');
  const headers = { 'content-type': req.headers['content-type'] || 'application/json' };
  if (req.headers.accept) headers.accept = req.headers.accept;
  if (UPSTREAM_KEY) headers.authorization = `Bearer ${UPSTREAM_KEY}`;
  try {
    const r = await fetch(UPSTREAM + path, {
      method: req.method,
      headers,
      body: req.method === 'GET' ? undefined : body,
    });
    const out = Buffer.from(await r.arrayBuffer());
    res.writeHead(r.status, { 'content-type': r.headers.get('content-type') || 'application/octet-stream' });
    res.end(out);
  } catch (e) {
    res.writeHead(502, { 'content-type': 'application/json' });
    res.end(JSON.stringify({ error: { message: 'upstream unreachable' } }));
  }
}

http
  .createServer((req, res) => {
    const chunks = [];
    let size = 0;
    req.on('data', (c) => {
      size += c.length;
      if (size > MAX_BODY) req.destroy();
      else chunks.push(c);
    });
    req.on('end', () => {
      const body = Buffer.concat(chunks);
      const ok = check(req, body);
      if (typeof ok === 'string') {
        console.log(`DENY ${req.method} ${req.url}: ${ok}`);
        res.writeHead(401, { 'content-type': 'application/json' });
        return res.end(JSON.stringify({ error: { message: ok } }));
      }
      console.log(`AUTH ok ${nip19.npubEncode(ok.pubkey)} ${req.method} ${req.url}`);
      if (MOCK) mock(req, body, res);
      else proxy(req, body, res);
    });
  })
  .listen(PORT, () => console.log(`clanker gateway on :${PORT} (${MOCK ? 'mock' : UPSTREAM})`));
