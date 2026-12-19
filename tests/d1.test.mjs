import { readFileSync } from 'node:fs'
import { getPlatformProxy } from 'wrangler'
import { beforeAll, afterAll, beforeEach, expect, test, vi } from 'vite-plus/test'
import app from '../worker/src/index'
import { storeRecords } from '../worker/src/records'
import examples from '../docs/api/examples.json'

let platform, db
const device = 'demo-01'
const base = '/api/v1/devices/demo-01/'
const range = '?batchId=trip-01&fromMs=1797465600000&toMs=1797465610000'
const sample = examples.samples.items[0].record
const event = examples.alerts.items[0].record
const write = (records, time = 100) => storeRecords(db, device, records, time)

beforeAll(async () => {
  platform = await getPlatformProxy({ persist: false })
  db = platform.env.DB
  const sql = readFileSync('worker/migrations/0001_records.sql', 'utf8')
  for (const statement of sql
    .split(/\n\n+/)
    .map((s) => s.trim())
    .filter(Boolean))
    await db.prepare(statement).run()
  await db.prepare("INSERT INTO devices VALUES ('demo-01')").run()
})
beforeEach(async () => {
  await db.exec('DELETE FROM records; DELETE FROM boots; DELETE FROM batches;')
  await db
    .prepare(
      "INSERT INTO batches(device_id,batch_id,started_at) VALUES ('demo-01','trip-01',1797465600000)"
    )
    .run()
})
afterAll(async () => {
  await platform?.dispose()
})
async function get(path, status = 200) {
  const response = await app.request(base + path, {}, platform.env)
  const body = await response.json()
  expect(response.status, JSON.stringify(body)).toBe(status)
  return body
}

test('空设备、未知批次和非法条件分开处理', async () => {
  expect(await get('latest')).toBeNull()
  expect(await get('samples' + range)).toEqual(examples.emptyPage)
  expect((await get('alerts' + range.replace('trip-01', 'other'), 404)).error.code).toBe(
    'NOT_FOUND'
  )
  expect((await app.request('/api/v1/devices/unknown/latest', {}, platform.env)).status).toBe(404)
  for (const path of [
    'latest?x=1',
    'batches?limit=201',
    'batches?limit=0',
    'samples',
    'samples' + range + '&fromMs=2',
    'alerts' + range.replace('1797465610000', '0'),
    'samples' + range + '&limit=1e1'
  ]) {
    expect((await get(path, 400)).error.code).toBe('INVALID_QUERY')
  }
})
test('样例逆序补传后按时间查询，首次接收时间不变', async () => {
  for (const item of [...examples.samples.items, ...examples.alerts.items].reverse())
    await write([item.record], item.receivedAtMs)
  await write([{ seq: sample.seq, ...sample }, event], 999)
  expect(await get('samples' + range)).toEqual(examples.samples)
  expect(await get('alerts' + range)).toEqual(examples.alerts)
  expect(await get('latest')).toEqual(examples.latest)
})
test('同键异文整批回滚，拒绝跨设备和未登记批次', async () => {
  await write([sample, event])
  await expect(
    write([
      { ...sample, seq: 2 },
      { ...sample, door: 'open' }
    ])
  ).rejects.toThrow()
  await expect(write([{ ...event, volumeId: 'new' }])).rejects.toThrow()
  await expect(write([{ ...sample, deviceId: 'other' }])).rejects.toThrow()
  await expect(write([{ ...sample, batchId: 'other' }])).rejects.toThrow()
  expect((await get('samples' + range)).items).toHaveLength(1)
})
test('全部未校时按启动首次入库排序，旧启动补传不回退，可信时间优先', async () => {
  const unsynced = { ...sample, atMs: null }
  await write([unsynced, { ...unsynced, bootId: 'next' }])
  await write([{ ...unsynced, seq: 99 }])
  expect((await get('latest')).latest.record.bootId).toBe('next')
  expect(await get('samples' + range)).toEqual(examples.emptyPage)
  await write([{ ...sample, bootId: 'clock' }])
  await write([{ ...unsynced, bootId: 'late' }])
  expect((await get('latest')).latest.record.bootId).toBe('clock')
})
test('同一毫秒按完整键翻页，游标绑定路径与时间范围', async () => {
  await write([
    sample,
    { ...sample, seq: 2 },
    { ...sample, bootId: 'other' },
    { ...sample, seq: 3, atMs: examples.rangeQuery.toMs }
  ])
  const path = 'samples' + range
  const first = await get(path + '&limit=1')
  const suffix = '&cursor=' + first.nextCursor
  const rest = await get(path + suffix)
  expect(rest.items.map((i) => i.record.seq)).toEqual([2, 0])
  expect(rest.nextCursor).toBeNull()
  for (const bad of [
    'alerts' + range + suffix,
    path.replace('610000', '610001') + suffix,
    path + '&cursor=!',
    path + suffix + 'x'
  ]) {
    expect((await get(bad, 400)).error.code).toBe('INVALID_CURSOR')
  }
})
test('批次按时间降序，同一开始时间按标识排序，未知时间跨页排末尾', async () => {
  await db
    .prepare(
      "INSERT INTO batches(device_id,batch_id,started_at) VALUES ('demo-01','z',NULL),('demo-01','b',NULL),('demo-01','a',1797465600000)"
    )
    .run()
  const ids = []
  let cursor = ''
  do {
    const res = await get('batches?limit=1' + cursor)
    ids.push(res.items[0].batchId)
    cursor = res.nextCursor ? '&cursor=' + res.nextCursor : ''
  } while (cursor && ids.length < 5)
  expect(ids).toEqual(['a', 'trip-01', 'b', 'z'])
})

test('新批次无有效读数时不会沿用上一批温度', async () => {
  await db.prepare("INSERT INTO batches(device_id,batch_id) VALUES ('demo-01','next')").run()
  await write([sample, { ...examples.latest.latest.record, batchId: 'next' }])
  const latest = await get('latest')
  expect(latest.latest.record.batchId).toBe('next')
  expect(latest.lastValid).toBeNull()
})

test('投递前校验所有记录，拒绝错误温度、阈值、额外字段和异常事件', async () => {
  for (const invalid of [
    { ...sample, temperature: { status: 'failed', valueC: 1 } },
    { ...sample, highC: sample.lowC },
    { ...sample, extra: 1 },
    { ...sample, position: { ...sample.position, lat: 91 } },
    { ...event, detail: { ...event.detail, kind: 'temperature_low' } }
  ])
    await expect(write([sample, invalid])).rejects.toThrow()
  expect(await get('latest')).toBeNull()
})

test('读取损坏记录返回错误且不泄露内部细节', async () => {
  await db
    .prepare('INSERT INTO records(payload,received_at) VALUES (?,0)')
    .bind(JSON.stringify({ ...sample, alarm: 'broken' }))
    .run()
  const error = await get('latest', 500)
  expect(error).toEqual({ error: { code: 'INTERNAL_ERROR', message: '查询失败' } })
})

test('补传更新启动时间上界，重复和更早的采样不降低上界', async () => {
  const next = { ...sample, bootId: 'next', atMs: sample.atMs + 1000 }
  await write([next, { ...sample, atMs: null }])
  expect((await get('latest')).latest.record.bootId).toBe('next')
  const newest = { ...sample, seq: 3, atMs: sample.atMs + 3000 }
  await write([newest, { ...sample, seq: 1, atMs: sample.atMs + 500 }, next])
  expect((await get('latest')).latest.record).toEqual(newest)
})

test('华为云官方签名示例和时间窗口', async () => {
  const { authenticate } = await import('../worker/src/iotda')
  const headers = new Headers({
    nonce: '8b9b796d388d49bba43adaa53aaf5bc4',
    timestamp: '1675654743514',
    signature: '2ff821fb8a976ede7d06434395ec8c25e4100bff8b3d12d8099ef7e30b58bd4c'
  })
  expect(await authenticate(headers, 'aaaaaa', 1675654743514)).toBe(true)
  expect(await authenticate(headers, 'aaaaaa', 1675655043515)).toBe(false)
})

test('仅允许已签名且与设备和主题匹配的上报，重复消息幂等', async () => {
  const { randomBytes, createHash } = await import('node:crypto')
  const token = randomBytes(16).toString('hex')
  const timestamp = String(Date.now()),
    nonce = randomBytes(16).toString('hex')
  const signature = createHash('sha256')
    .update([token, timestamp, nonce].sort().join(''))
    .digest('hex')
  const send = (
    records,
    sig = signature,
    topic = '$oc/devices/demo-01/sys/messages/up',
    config = {}
  ) =>
    app.request(
      '/iotda/messages',
      {
        method: 'POST',
        headers: { 'content-type': 'application/json', timestamp, nonce, signature: sig },
        body: JSON.stringify({
          resource: 'device.message',
          event: 'report',
          notify_data: {
            header: { device_id: device },
            body: { topic, content: JSON.stringify(Array.isArray(records) ? { records } : records) }
          }
        })
      },
      { DB: db, IOTDA_PUSH_TOKEN: token, ...config }
    )
  expect((await send([sample], 'bad')).status).toBe(401)
  expect((await send([sample], signature, 'other')).status).toBe(400)
  expect((await send([{ ...sample, deviceId: 'other' }])).status).toBe(400)
  expect(await get('latest')).toBeNull()
  for (let i = 0; i < 2; i++) expect((await send([sample, event])).status).toBe(200)
  expect((await get('samples' + range)).items).toHaveLength(1)
  expect((await get('alerts' + range)).items).toHaveLength(1)
  const next = { ...sample, seq: 900 }
  const payload = { sealed: [JSON.stringify(next)] }
  expect((await send(payload)).status).toBe(503)
  expect((await get('samples' + range)).items).toHaveLength(2)
  const config = {
    IOTDA_API_ENDPOINT: 'https://iotda.cn-north-4.myhuaweicloud.com',
    IOTDA_PROJECT_ID: 'a'.repeat(32),
    IOTDA_ACCESS_KEY: 'test',
    IOTDA_SECRET_KEY: 'test'
  }
  const instanceConfig = {
    ...config,
    IOTDA_API_ENDPOINT: 'https://example.st1.iotda-app.cn-north-4.myhuaweicloud.com'
  }
  const down = vi.fn(async (_url, options) => {
    expect(options.headers.Authorization).toMatch(/^SDK-HMAC-SHA256 .*Signature=[a-f0-9]{64}$/)
    expect(JSON.parse(options.body).message).toEqual(
      'CC1-' + createHash('sha256').update(payload.sealed[0]).digest('hex')
    )
    return new Response(null, { status: 201 })
  })
  vi.stubGlobal('fetch', down)
  try {
    for (let i = 0; i < 2; i++)
      expect((await send(payload, undefined, undefined, config)).status).toBe(200)
    down.mockImplementationOnce(async (_url, options) => {
      expect(options.headers.Authorization).toMatch(
        /^V11-HMAC-SHA256 Credential=test\/\d{8}\/cn-north-4\/iotda, SignedHeaders=content-type;host;x-sdk-date, Signature=[a-f0-9]{64}$/
      )
      return new Response(null, { status: 201 })
    })
    expect((await send(payload, undefined, undefined, instanceConfig)).status).toBe(200)
    expect(
      (
        await send(
          { sealed: [JSON.stringify({ ...next, volumeId: 'conflict' })] },
          undefined,
          undefined,
          config
        )
      ).status
    ).toBe(500)
    expect(down).toHaveBeenCalledTimes(3)
  } finally {
    vi.unstubAllGlobals()
  }
})

test('封卷按原文确认，重复、混卷和异文不能误确认', async () => {
  const { decodeVolume } = await import('../worker/src/volume')
  const { createHash } = await import('node:crypto')
  const lines = [sample, { ...sample, seq: sample.seq + 1 }].map((x) => JSON.stringify(x))
  const volume = await decodeVolume(lines)
  expect(volume.receipt).toBe('CC1-' + createHash('sha256').update(lines.join('\n')).digest('hex'))
  await write(volume.records)
  await write(volume.records)
  await expect(decodeVolume([lines[0], lines[0]])).rejects.toThrow()
  await expect(
    decodeVolume([lines[0], JSON.stringify({ ...sample, volumeId: 'other', seq: 88 })])
  ).rejects.toThrow()
  await expect(
    write([
      { ...sample, seq: 88 },
      { ...sample, volumeId: 'other' }
    ])
  ).rejects.toThrow()
  expect((await get('samples' + range)).items).toHaveLength(2)
})
