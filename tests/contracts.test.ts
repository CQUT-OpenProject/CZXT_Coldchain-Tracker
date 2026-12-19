import { Ajv } from 'ajv'
import { expect, test } from 'vite-plus/test'
import examples from '../docs/api/examples.json'
import schema from '../docs/api/schema.json'

const ajv = new Ajv({ strict: true })
ajv.addSchema(schema, 'v1')
function valid(name: keyof typeof schema.definitions, value: unknown) {
  return ajv.validate('v1#/definitions/' + name, value)
}

test('四类查询的参数和响应符合 v1 格式', () => {
  for (const key of [
    'latestQuery',
    'batchesQuery',
    'rangeQuery',
    'latest',
    'batches',
    'samples',
    'alerts',
    'error'
  ] as const) {
    expect(valid(key, examples[key]), key + ': ' + ajv.errorsText()).toBe(true)
  }
})

test('空状态、空列表和错误响应不能混用', () => {
  expect(valid('latest', examples.emptyLatest)).toBe(true)
  for (const key of ['samples', 'alerts', 'batches'] as const) {
    expect(valid(key, examples.emptyPage)).toBe(true)
    expect(valid(key, examples.emptyLatest)).toBe(false)
    expect(valid(key, examples.error)).toBe(false)
  }
  expect(valid('error', examples.emptyPage)).toBe(false)
})

test('续页保留原查询条件，拒绝空游标、缺失批次和越界页长', () => {
  const query = examples.rangeQuery
  expect(
    valid('batchesQuery', {
      ...examples.batchesQuery,
      cursor: examples.batches.nextCursor,
      limit: 200
    })
  ).toBe(true)
  for (const change of [
    { cursor: '' },
    { batchId: undefined },
    { limit: 0 },
    { limit: 201 },
    { limit: 1.5 }
  ]) {
    expect(valid('rangeQuery', { ...query, ...change })).toBe(false)
  }
})

test('未校时保留单调时间，测温失败和非测温时隙不能沿用旧值', () => {
  const sample = { ...examples.latest.latest.record, atMs: null }
  expect(valid('sample', sample)).toBe(true)
  expect(valid('sample', { ...sample, uptimeMs: -1 })).toBe(false)
  for (const status of ['failed', 'not_due']) {
    expect(valid('sample', { ...sample, temperature: { status, valueC: 5 } })).toBe(false)
  }
  expect(valid('sample', { ...sample, temperature: { status: 'valid', valueC: null } })).toBe(false)
})

test('历史查询按设备、批次和发生时间筛选，允许延迟接收', () => {
  const { deviceId, batchId, fromMs, toMs } = examples.rangeQuery
  expect(fromMs).toBeLessThan(toMs)
  for (const { record } of [...examples.samples.items, ...examples.alerts.items]) {
    expect(record).toMatchObject({ deviceId, batchId })
    expect(record.atMs).toBeGreaterThanOrEqual(fromMs)
    expect(record.atMs).toBeLessThan(toMs)
  }
  expect(examples.samples.items[0].receivedAtMs).toBeGreaterThan(toMs)
})

test('历史时隙逐秒连续，最新状态分开返回最近有效测温', () => {
  const rows = examples.samples.items.map((item) => item.record)
  const { latest, lastValid } = examples.latest
  expect(latest).toEqual(examples.samples.items.at(-1))
  for (const [i, row] of rows.entries()) {
    expect(row.seq).toBe(i)
    expect(row.atMs).toBe(examples.rangeQuery.fromMs + i * 1000)
    expect(row.temperature.status === 'not_due').toBe(i % 3 !== 0)
    expect(row.lowC).toBeLessThan(row.highC)
    if (row.temperature.status !== 'valid' && i > 0) {
      expect(row.alarm).toBe(rows[i - 1].alarm)
    }
  }
  const reading = rows
    .slice()
    .reverse()
    .find((row) => row.temperature.status === 'valid')
  expect(reading).toMatchObject({
    bootId: lastValid.bootId,
    seq: lastValid.seq,
    atMs: lastValid.atMs,
    temperature: { valueC: lastValid.valueC }
  })
  expect(latest.record.temperature.valueC).toBeNull()
})

test('超限及恢复引用有效样本，写满事件不依赖采样写入', () => {
  const events = examples.alerts.items.map((item) => item.record)
  const [trigger, recovery, full] = events
  expect(new Set(events.map((e) => e.eventSeq)).size).toBe(events.length)
  expect(trigger.detail.kind).toBe('temperature_high')
  expect(recovery.detail.kind).toBe('temperature_recovered')
  for (const event of [trigger, recovery]) {
    const sample = examples.samples.items.find(
      ({ record }) => record.seq === event.detail.sampleSeq
    )?.record
    expect(sample).toMatchObject({
      atMs: event.atMs,
      bootId: event.bootId,
      lowC: event.detail.lowC,
      highC: event.detail.highC,
      alarm: event === trigger ? 'high' : 'normal',
      temperature: { status: 'valid', valueC: event.detail.valueC }
    })
  }
  expect(trigger.detail.valueC).toBeGreaterThan(Number(trigger.detail.highC))
  expect(recovery.detail.valueC).toBe(recovery.detail.highC)
  expect(full.detail.kind).toBe('storage_full')
  expect(valid('event', full)).toBe(true)
  expect(valid('event', { ...full, eventSeq: undefined })).toBe(false)
  expect(valid('event', { ...full, detail: { kind: 'temperature_low' } })).toBe(false)
})

test('管理请求和设备报告区分结束运输、诊断与越界编号', () => {
  for (const key of ['operationRequest', 'operation', 'state', 'deviceReport'] as const) {
    expect(valid(key, examples[key]), ajv.errorsText()).toBe(true)
  }
  expect(valid('operationRequest', { ...examples.operationRequest, batchId: null })).toBe(true)
  for (const batchId of ['', 'a'.repeat(25), 'host-diagnostics', 'board-diagnostics', 'A:B']) {
    expect(valid('operationRequest', { ...examples.operationRequest, batchId })).toBe(false)
  }
  expect(valid('latestQuery', { deviceId: 'demo-01' })).toBe(false)
  expect(valid('deviceReport', { ...examples.deviceReport, session: 'bad' })).toBe(false)
})
