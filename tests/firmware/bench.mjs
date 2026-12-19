import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'

const path = process.argv[2]
assert(path, 'Pass a serial capture file')
const lines = readFileSync(path, 'utf8').split(/\r?\n/)
const sample =
  /Coldchain: seq=(\d+) elapsed_ms=(\d+) temp=(\w+) door=error simulated_e6=(-?\d+),(-?\d+)\s*$/
if (process.argv.includes('--rotate')) {
  let previous
  let changes = 0
  let files = []
  for (const line of lines) {
    assert(!/Coldchain: (storage_full|log_stopped)/.test(line), line)
    if (line.includes('Coldchain: batches=')) files = []
    const batch = /Coldchain: batch=([1-4]) bytes=([1-9]\d*) crc=(0x[0-9a-f]+)/i.exec(line)
    if (batch) files[Number(batch[1]) - 1] = batch[3]
    const match = /Coldchain: log_generation=(\d+)/.exec(line)
    if (!match || Number(match[1]) < 4) continue
    const generation = Number(match[1])
    assert.equal(files.filter(Boolean).length, 4)
    if (previous) {
      assert.equal(generation, previous.generation + 1)
      files.forEach((crc, i) => assert.equal(crc !== previous.files[i], i === (generation - 1) % 4))
      changes++
    }
    previous = { generation, files }
  }
  assert(changes >= 2, 'Capture at least two consecutive rotations')
  console.log('Verified rotations:', changes)
  process.exit(0)
}
let offset = 0
if (process.argv.includes('--storage')) {
  const status = /Coldchain: storage=(init|read) rc=0 bytes=([1-9]\d*) crc=(0x[0-9a-f]+)\s*$/i
  const init = lines.findIndex((line) => status.exec(line)?.[1] === 'init')
  assert(init >= 0, 'Missing successful initialization')
  const boot = lines.findIndex((line, i) => i > init && line.includes('Coldchain Tracker: boot'))
  assert(boot > init, 'Missing reset after initialization')
  const read = lines.findIndex((line, i) => i > boot && status.exec(line)?.[1] === 'read')
  assert(read > boot, 'Missing successful read after reset')
  assert(lines.slice(boot, read).some((line) => line.includes('flash_probe=nonblank')))
  const expected = status.exec(lines[init]).slice(2)
  assert.deepEqual(status.exec(lines[read]).slice(2), expected)
  console.log(`Verified readback of ${expected[0]} bytes, CRC ${expected[1]}.`)
  offset = read
}
if (process.argv.includes('--batches')) {
  const full = lines.findIndex((line) => line.includes('Coldchain: batches=4 free_blocks=1'))
  assert(full >= 0, 'Missing final batch summary')
  const boot = lines.findIndex((line, i) => i > full && line.includes('Coldchain Tracker: boot'))
  assert(boot > full, 'Missing reset after the last batch')
  const snapshot = (segment) => {
    const batches = new Map()
    for (const line of segment) {
      const match = /Coldchain: batch=([1-4]) bytes=([1-9]\d*) crc=(0x[0-9a-f]+)\s*$/i.exec(line)
      if (!match) continue
      const [, id, bytes, crc] = match
      if (batches.has(id)) assert.deepEqual(batches.get(id), { bytes, crc })
      batches.set(id, { bytes, crc })
    }
    assert.equal(batches.size, 4)
    assert(segment.some((line) => line.includes('Coldchain: batches=4 free_blocks=1')))
    assert.equal(
      segment.filter((line) => line.includes('Coldchain: storage_full event=')).length,
      1
    )
    assert(segment.some((line) => line.includes('Coldchain: log_stopped rc=-28')))
    const original = segment.find((line) => line.includes('Coldchain: storage=read rc=0 '))
    assert(original, 'Missing original file check')
    return { original, batches }
  }
  assert.deepEqual(snapshot(lines.slice(boot)), snapshot(lines.slice(0, boot)))
  console.log('Verified four batches, original file and full notifications across reset.')
  offset = boot
}
const start = lines.findIndex((line, i) => i >= offset && Number(sample.exec(line)?.[1]) % 30 === 0)
assert(start >= 0, 'Capture at least one aligned 30 s period')
const first = Number(sample.exec(lines[start])[1])
let count = 0
let maxDelay = 0
let summary = false
for (const line of lines.slice(start)) {
  if (!line.includes('Coldchain')) continue
  if (
    /Coldchain: (mqtt=(?:puback |online )|partition id=|storage=init rc=0 |batches=|batch=|storage_full event=|log_stopped rc=-28)/.test(
      line
    )
  )
    continue
  if (count === 30) {
    const stats = /Coldchain: period=(\d+) slots=30 attempts=10\s*$/.exec(line)
    assert.equal(Number(stats?.[1]), first / 30)
    summary = true
    break
  }
  const match = sample.exec(line)
  assert(match, `Invalid diagnostic at slot ${count}`)
  const [, seq, ms, status, lat, lon] = match
  const expected = first + count
  const step = 60 - Math.abs((expected % 120) - 60)
  assert.equal(Number(seq), expected)
  assert.equal(Math.floor(Number(ms) / 1000), expected)
  assert.equal(status, count % 3 === 0 ? 'failed' : 'not_due')
  assert.equal(Number(lat), 22300000 + step * 30)
  assert.equal(Number(lon), 114100000 + step * 60)
  maxDelay = Math.max(maxDelay, Number(ms) - expected * 1000)
  count++
}
assert(summary, 'Missing period summary')
console.log(`Verified 30 slots, 10 failed reads, max slot delay ${maxDelay} ms.`)
