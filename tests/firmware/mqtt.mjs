import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'

const directory = process.argv[2]
assert(directory, 'Pass a directory containing provision.log and mqtt.log')
const log = readFileSync(directory + '/mqtt.log', 'utf8')
const provision = readFileSync(directory + '/provision.log', 'utf8')
const boot =
  /mqtt_boot=([0-9a-f]{16})/.exec(provision)?.[1] ??
  /mqtt=online boot=([0-9a-f]{16})/.exec(log)?.[1]
assert(boot, 'Missing provisioned boot ID')
const device = /^IOTDA_DEVICE_ID=([\w-]{1,64})\r?$/m.exec(
  readFileSync('firmware/config/.env', 'utf8')
)?.[1]
assert(device, 'Missing device ID')
const slots = new Map()
for (const m of log.matchAll(
  /Coldchain: seq=(\d+) elapsed_ms=(\d+) temp=(not_due|failed) door=error simulated_e6=(\d+),(\d+)/g
)) {
  slots.set(Number(m[1]), m)
}
const groups = [...log.matchAll(/mqtt=puback id=\d+ samples=30 seq=(\d+)/g)].map((m) =>
  Number(m[1])
)
const first = groups.find((seq) =>
  Array.from({ length: 30 }, (_, i) => seq + i).every((s) => slots.has(s))
)
assert(first !== undefined, 'Need a complete 30-sample serial window and its PUBACK')
const apiBase = (process.env.COLDCHAIN_API_BASE ?? '').trim()
assert(
  apiBase.startsWith('https://'),
  'Set COLDCHAIN_API_BASE to https://<your-domain>/api/v1/devices/'
)
const base = apiBase.replace(/\/+$/, '') + '/' + device
async function read(path) {
  const r = await fetch(base + path, { signal: AbortSignal.timeout(15000) })
  assert(r.ok, 'HTTP ' + r.status)
  return r.json()
}
const { latest } = await read('/latest')
assert.equal(latest?.record.bootId, boot, 'Latest boot does not match this board run')
const anchor = latest.record
assert.equal(anchor.batchId, 'board-diagnostics')
assert(Number.isSafeInteger(anchor.atMs))
const fromMs = anchor.atMs - (anchor.seq - first) * 1000 - 1000
const params = new URLSearchParams({
  batchId: 'board-diagnostics',
  fromMs: String(fromMs),
  toMs: String(fromMs + 32000),
  limit: '200'
})
const page = await read('/samples?' + params)
assert.equal(page.nextCursor, null)
const items = page.items.filter(
  (i) => i.record.bootId === boot && i.record.seq >= first && i.record.seq < first + 30
)
assert.equal(items.length, 30, 'D1 has not returned the entire group')
for (const [i, { source, record: r }] of items.entries()) {
  const m = slots.get(first + i)
  assert.equal(source, 'iotda')
  assert.equal(r.seq, first + i)
  assert.equal(r.deviceId, device)
  assert.equal(r.volumeId, boot)
  assert.equal(r.atMs - r.uptimeMs, anchor.atMs - anchor.uptimeMs)
  assert.equal(r.uptimeMs - items[0].record.uptimeMs, Number(m[2]) - Number(slots.get(first)[2]))
  assert.deepEqual(r.temperature, { status: m[3], valueC: null })
  assert.equal(r.door, 'error')
  assert.equal(r.alarm, 'unknown')
  assert.deepEqual(r.position, {
    source: 'simulated',
    lat: Number(m[4]) / 1e6,
    lon: Number(m[5]) / 1e6
  })
}
console.log('D1 matches serial for boot', boot, 'seq', first, 'through', first + 29)
