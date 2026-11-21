// Torii Companion web installer: esptool-js over Web Serial, bundled locally.
import { ESPLoader, Transport } from 'esptool-js'

const $ = id => document.getElementById(id)
const out = $('console')
let port = null, transport = null, loader = null, reading = false, manifest = null
let logText = ''

function log(s) {
  logText += s
  out.textContent = logText.length > 400000 ? logText.slice(-400000) : logText
  out.scrollTop = out.scrollHeight
  $('save').disabled = !logText
}
const term = { clean() {}, writeLine: s => log(s + '\n'), write: s => log(s) }
const status = (s, bad) => { $('status').textContent = s; $('status').style.color = bad ? 'var(--bad)' : '' }

async function sha256hex(buf) {
  const d = await crypto.subtle.digest('SHA-256', buf)
  return [...new Uint8Array(d)].map(b => b.toString(16).padStart(2, '0')).join('')
}

async function loadManifest() {
  try {
    manifest = await (await fetch('firmware/manifest.json', { cache: 'no-store' })).json()
    $('version').textContent = manifest.version
    $('install').textContent = `Install ${manifest.version}`
  } catch {
    $('version').textContent = '(no firmware found: run build.sh)'
  }
}

async function stopReading() {
  reading = false
  if (transport) { try { await transport.disconnect() } catch {} }
  transport = null
}

$('connect').onclick = async () => {
  try {
    await stopReading()
    port = port || await navigator.serial.requestPort()
    transport = new Transport(port, false)
    loader = new ESPLoader({ transport, baudrate: 921600, terminal: term })
    const chip = await loader.main()
    $('chip').textContent = `Connected: ${chip}`
    if (!/ESP32-P4/i.test(chip)) { $('chip').textContent += ' (this is not a Tab5)'; return }
    $('install').disabled = !manifest
    status('Ready.')
  } catch (e) {
    $('chip').textContent = `Couldn't connect: ${e.message || e}. Is the Tab5 in download mode?`
  }
}

$('install').onclick = async () => {
  $('install').disabled = $('connect').disabled = true
  try {
    const files = []
    for (const p of manifest.parts) {
      status(`Fetching ${p.path}…`)
      const buf = await (await fetch(`firmware/${p.path}`, { cache: 'no-store' })).arrayBuffer()
      if (await sha256hex(buf) !== p.sha256) throw new Error(`${p.path} is damaged (hash mismatch)`)
      files.push({ data: new Uint8Array(buf), address: p.offset })
    }
    const total = files.reduce((n, f) => n + f.data.length, 0)
    const done = new Array(files.length).fill(0)
    status($('erase').checked ? 'Erasing everything (about a minute)…' : 'Installing…')
    await loader.writeFlash({
      fileArray: files, flashSize: 'keep', flashMode: 'keep', flashFreq: 'keep',
      eraseAll: $('erase').checked, compress: true,
      reportProgress: (i, w, t) => {
        done[i] = files[i].data.length * (w / t)
        const pct = Math.round(done.reduce((a, b) => a + b, 0) / total * 100)
        $('progress').style.width = pct + '%'
        status(`Installing… ${pct}%`)
      },
    })
    $('progress').style.width = '100%'
    await loader.after('hard_reset')
    status(`Installed ${manifest.version}. The Tab5 is restarting.`)
    await stopReading()
    setTimeout(() => $('log').click(), 1500)
  } catch (e) {
    status(`Install failed: ${e.message || e}`, true)
  } finally {
    $('connect').disabled = false
  }
}

$('log').onclick = async () => {
  try {
    await stopReading()
    port = port || await navigator.serial.requestPort()
    transport = new Transport(port, false)
    await transport.connect(115200)
    reading = true
    log(`\n--- log started ${new Date().toISOString()} ---\n`)
    const dec = new TextDecoder()
    transport.rawRead(d => log(dec.decode(d, { stream: true })), () => !reading)
  } catch (e) {
    log(`\n(couldn't open the log: ${e.message || e})\n`)
  }
}

$('save').onclick = () => {
  const a = document.createElement('a')
  a.href = URL.createObjectURL(new Blob([logText], { type: 'text/plain' }))
  a.download = `torii-companion-log-${new Date().toISOString().replace(/[:.]/g, '-')}.txt`
  a.click()
  setTimeout(() => URL.revokeObjectURL(a.href), 1000)
}
$('clear').onclick = () => { logText = ''; out.textContent = ''; $('save').disabled = true }

if (!('serial' in navigator)) {
  $('unsupported').hidden = false
  for (const b of ['connect', 'install', 'log']) $(b).disabled = true
}
loadManifest()
