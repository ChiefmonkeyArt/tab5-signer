// A pretend Meshtastic radio speaking the TCP API (port 4403 framing), for tests.
//   node mesh_node.mjs <port>
// Sends its node list on want_config, says "hello mesh" from Bob, and Bob
// replies "echo: <text>" to anything sent. Prints "GOT <text>" for each send.
import net from 'node:net'

const port = Number(process.argv[2] || 4403)
const ME = 0x1234abcd, BOB = 0x0b0b0b0b
const varint = v => { const b = []; v = BigInt(v); while (v >= 0x80n) { b.push(Number(v & 0x7fn) | 0x80); v >>= 7n } b.push(Number(v)); return b }
const key = (f, w) => varint((f << 3) | w)
const fv = (f, v) => [...key(f, 0), ...varint(v)]
const f32 = (f, v) => [...key(f, 5), v & 255, (v >>> 8) & 255, (v >>> 16) & 255, (v >>> 24) & 255]
const fb = (f, bytes) => [...key(f, 2), ...varint(bytes.length), ...bytes]
const fs = (f, s) => fb(f, [...Buffer.from(s)])
const frame = pb => Buffer.from([0x94, 0xc3, pb.length >> 8, pb.length & 255, ...pb])
const user = (id, ln, sn) => [...fs(1, id), ...fs(2, ln), ...fs(3, sn)]
const nodeInfo = (num, u) => fb(4, [...fv(1, num), ...fb(2, u)])
const text = (from, to, id, s) => fb(2, [...f32(1, from), ...f32(2, to), ...fb(4, [...fv(1, 1), ...fs(2, s)]), ...f32(6, id)])

function parse(buf) { // returns [{field, wire, value|bytes}]
  const out = []; let i = 0
  const rv = () => { let v = 0n, s = 0n; for (;;) { const c = buf[i++]; v |= BigInt(c & 0x7f) << s; if (!(c & 0x80)) return v; s += 7n } }
  while (i < buf.length) {
    const k = Number(rv()), f = k >> 3, w = k & 7
    if (w === 0) out.push({ f, v: rv() })
    else if (w === 2) { const n = Number(rv()); out.push({ f, b: buf.subarray(i, i + n) }); i += n }
    else if (w === 5) { out.push({ f, v: BigInt(buf.readUInt32LE(i)) }); i += 4 }
    else if (w === 1) i += 8
    else throw new Error('bad wire')
  }
  return out
}

net.createServer(sock => {
  let buf = Buffer.alloc(0), n = 1
  sock.write('some debug log text\n')  // radios print logs on the same stream
  sock.on('data', d => {
    buf = Buffer.concat([buf, d])
    while (buf.length >= 4 && buf[0] === 0x94 && buf[1] === 0xc3) {
      const len = (buf[2] << 8) | buf[3]
      if (buf.length < 4 + len) break
      const pb = buf.subarray(4, 4 + len); buf = buf.subarray(4 + len)
      for (const x of parse(pb)) {
        if (x.f === 3) { // want_config_id
          sock.write(frame([...fb(3, fv(1, ME))]))
          sock.write(frame(nodeInfo(ME, user('!1234abcd', 'Tab5 Base', 'T5'))))
          sock.write(frame(nodeInfo(BOB, user('!0b0b0b0b', 'Bob on the hill', 'BOB'))))
          sock.write(frame(fv(7, x.v)))
          setTimeout(() => sock.write(frame(text(BOB, 0xffffffff, 777, 'hello mesh'))), 300)
        } else if (x.f === 1) { // packet
          const p = parse(x.b), dec = p.find(y => y.f === 4), to = p.find(y => y.f === 2)
          const s = Buffer.from(parse(dec.b).find(y => y.f === 2).b).toString()
          console.log(`GOT ${s} to=${Number(to.v).toString(16)}`)
          setTimeout(() => sock.write(frame(text(BOB, 0xffffffff, 1000 + n++, `echo: ${s}`))), 200)
        }
      }
    }
  })
  sock.on('error', () => {})
}).listen(port, '127.0.0.1', () => console.log(`MESH ${port}`))
