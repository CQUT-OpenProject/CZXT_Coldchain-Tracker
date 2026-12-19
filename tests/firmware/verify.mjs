import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'
import { Ajv } from 'ajv'
import schema from '../../docs/api/schema.json' with { type: 'json' }

const ajv = new Ajv({ strict: true })
ajv.addSchema(schema, 'v1')
function lines(name) {
  return readFileSync(`build/host/${name}.ndjson`, 'utf8')
    .trimEnd()
    .split('\n')
    .map((line) => JSON.parse(line))
}

const records = lines('records')
for (const record of records) {
  const type = 'eventSeq' in record ? 'event' : 'sample'
  assert(ajv.validate('v1#/definitions/' + type, record), ajv.errorsText())
}
const immediate = records.slice(0, 6)
const persisted = records.slice(6)
const fragments = lines('fragments')
assert(fragments.length > 1)
assert.deepEqual(fragments.flat(), persisted)
assert.deepEqual(
  persisted.filter((r) => 'eventSeq' in r),
  immediate.slice(0, 4)
)
assert.deepEqual(
  immediate.map((r) => r.eventSeq),
  [0, 1, 2, 3, 4, 5]
)
const samples = persisted.filter((r) => 'seq' in r)
assert.deepEqual(
  samples.map((r) => r.seq),
  Array.from({ length: 30 }, (_, i) => i * 9)
)
assert.equal(samples[0].atMs, null)
assert.equal(samples[6].temperature.status, 'failed')
assert.equal(samples[6].temperature.valueC, null)
assert.equal(samples[9].alarm, 'normal')
assert.equal(samples[12].alarm, 'normal')
console.log(
  `Verified ${records.length} records, ${fragments.length} fragments, ${samples.length} slots.`
)

const sealed = JSON.parse(readFileSync('build/host/sealed.json', 'utf8')).sealed
assert.equal(sealed.length, 31)
assert.equal(sealed.join('\n'), readFileSync('build/host/sealed.ndjson', 'utf8'))
for (const line of sealed) {
  const record = JSON.parse(line)
  const type = 'eventSeq' in record ? 'event' : 'sample'
  assert(ajv.validate('v1#/definitions/' + type, record), ajv.errorsText())
}

const { state } = JSON.parse(readFileSync('build/host/state.json', 'utf8'))
assert(ajv.validate('v1#/definitions/deviceReport', state), ajv.errorsText())
assert.equal(state.batchId, 'A')
assert.equal(state.version, 1)
assert(sealed.every((line) => JSON.parse(line).batchId === state.batchId))
