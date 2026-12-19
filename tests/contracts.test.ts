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
    'analysisQuery',
    'latest',
    'batches',
    'samples',
    'analysis',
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

test('写满事件不依赖采样写入，且校验事件结构', () => {
  const full = examples.alerts.items[2].record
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
