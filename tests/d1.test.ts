import { readFile } from 'node:fs/promises'
import { createTestHarness, unstable_splitSqlQuery } from 'wrangler'
import { beforeAll, afterAll, beforeEach, describe, expect, test, vi } from 'vite-plus/test'
import app from '../worker/src/index'
import { parseRecord, storeRecords, InvalidRecord } from '../worker/src/records'
import examples from '../docs/api/examples.json'

let platform: ReturnType<typeof createTestHarness>
let db: D1Database
const device = 'demo-01'
const base = '/api/v1/devices/demo-01/'
const range = '?batchId=trip-01&fromMs=1797465600000&toMs=1797465610000'
const sample = examples.samples.items[0].record
const event = examples.alerts.items[0].record
const write = async (records: unknown[], time = 100) =>
  storeRecords(db, device, records.map(parseRecord), time)

beforeAll(async () => {
  platform = createTestHarness({ workers: [{ configPath: './wrangler.jsonc' }] })
  await platform.listen()
  const worker = platform.getWorker()
  db = (await worker.getEnv()).DB as D1Database
  const schema = await readFile(new URL('../worker/schema.sql', import.meta.url), 'utf8')
  await db.batch(unstable_splitSqlQuery(schema).map((sql) => db.prepare(sql)))
})
beforeEach(async () => {
  await db.exec(
    "DELETE FROM records; DELETE FROM packets; DELETE FROM boots; DELETE FROM operations; DELETE FROM batches; DELETE FROM devices; INSERT INTO devices(device_id) VALUES ('demo-01');"
  )
  await db
    .prepare(
      "INSERT INTO batches(device_id,batch_id,started_at) VALUES ('demo-01','trip-01',1797465600000)"
    )
    .run()
})
afterAll(async () => {
  await platform?.close()
})
async function get(path: string, status = 200): Promise<any> {
  if (path === 'latest') path += '?batchId=trip-01'
  const response = await app.request(base + path, {}, { DB: db })
  const body = await response.json()
  expect(response.status, JSON.stringify(body)).toBe(status)
  return body
}

describe('查询与入库', () => {
  test('空设备、未知批次和非法条件分开处理', async () => {
    expect(await get('latest')).toBeNull()
    expect(await get('samples' + range)).toEqual(examples.emptyPage)
    expect((await get('alerts' + range.replace('trip-01', 'other'), 404)).error.code).toBe(
      'NOT_FOUND'
    )
    expect(
      (await app.request('/api/v1/devices/unknown/latest?batchId=trip-01', {}, { DB: db })).status
    ).toBe(404)
    for (const path of [
      'latest?x=1',
      'batches?limit=201',
      'batches?limit=0',
      'samples',
      'samples' + range + '&fromMs=2',
      'alerts' + range.replace('1797465610000', '0'),
      'samples' + range + '&limit=1e1',
      'analysis' + range + '&limit=1',
      'analysis?batchId=trip-01&fromMs=1&toMs=1'
    ]) {
      expect((await get(path, 400)).error.code).toBe('INVALID_QUERY')
    }
  })
  test('样例逆序补传后按时间查询，首次接收时间不变', async () => {
    for (const item of [...examples.samples.items, ...examples.alerts.items].reverse())
      await write([item.record], item.receivedAtMs)
    await write([sample, event], 999)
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
    expect(rest.items.map((i: { record: { seq: number } }) => i.record.seq)).toEqual([2, 0])
    expect(rest.nextCursor).toBeNull()
    for (const bad of [
      'alerts' + range + suffix,
      path.replace('610000', '610001') + suffix,
      path + '&cursor=!',
      path + '&cursor=A',
      path + suffix + 'x'
    ]) {
      expect((await get(bad, 400)).error.code).toBe('INVALID_CURSOR')
    }
  })
  test('批次按时间降序，同一开始时间按标识排序，未知时间跨页排末尾', async () => {
    await db
      .prepare(
        "INSERT INTO batches(device_id,batch_id,started_at,status) VALUES ('demo-01','z',NULL,'closed'),('demo-01','b',NULL,'closed'),('demo-01','a',1797465600000,'closed')"
      )
      .run()
    const ids: string[] = []
    let cursor = ''
    do {
      const res = await get('batches?limit=1' + cursor)
      ids.push(res.items[0].batchId)
      cursor = res.nextCursor ? '&cursor=' + res.nextCursor : ''
    } while (cursor && ids.length < 5)
    expect(ids).toEqual(['a', 'trip-01', 'b', 'z'])
  })

  test('新批次无有效读数时不会沿用上一批温度', async () => {
    await db.exec("UPDATE batches SET status='closed'")
    await db.prepare("INSERT INTO batches(device_id,batch_id) VALUES ('demo-01','next')").run()
    await write([sample, { ...examples.latest.latest.record, batchId: 'next' }])
    const latest = await get('latest?batchId=next')
    expect(latest.latest.record.batchId).toBe('next')
    expect(latest.lastValid).toBeNull()
  })

  test('投递前校验所有记录，拒绝错误温度、阈值、额外字段和异常事件', async () => {
    for (const invalid of [
      { ...sample, temperature: { status: 'failed', valueC: 1 } },
      { ...sample, highC: sample.lowC },
      { ...sample, extra: 1 },
      { ...event, detail: { ...event.detail, kind: 'temperature_low' } }
    ])
      await expect(write([sample, invalid])).rejects.toThrow(InvalidRecord)
    expect(await get('latest')).toBeNull()
  })

  test('读取损坏记录返回错误且不泄露内部细节', async () => {
    await db
      .prepare(`INSERT INTO packets(
      device_id,batch_id,boot_id,volume_id,first_seq,last_seq,count,
      first_at_ms,last_at_ms,payload,receipt_times,received_at
    ) VALUES (?,?,?,?,?,?,?,?,?,?,?,0)`)
      .bind(
        device,
        sample.batchId,
        sample.bootId,
        sample.volumeId,
        sample.seq,
        sample.seq,
        1,
        sample.atMs,
        sample.atMs,
        JSON.stringify([{ ...sample, alarm: 'broken' }]),
        '[0]'
      )
      .run()
    const error = await get('latest', 500)
    expect(error).toEqual({ error: { code: 'INTERNAL_ERROR', message: '查询失败' } })
  })

  test('30 秒原始样本只写一行 D1，并可逐秒展开查询', async () => {
    const samples = Array.from({ length: 30 }, (_, index) => ({
      ...sample,
      seq: 500 + index,
      atMs: sample.atMs! + index * 1000,
      temperature: { status: 'not_due', valueC: null },
      alarm: 'normal'
    }))
    await write(samples, 123)
    const packet = await db
      .prepare('SELECT count(*) AS count FROM packets')
      .first<{ count: number }>()
    expect(packet?.count).toBe(1)
    const records = await db
      .prepare('SELECT count(*) AS count FROM records')
      .first<{ count: number }>()
    expect(records?.count).toBe(0)
    const result = await get(
      'samples?batchId=trip-01&fromMs=' +
        samples[0].atMs +
        '&toMs=' +
        (samples[29].atMs! + 1) +
        '&limit=30'
    )
    expect(result.items).toHaveLength(30)
    expect(result.items.map((item: { record: { seq: number } }) => item.record.seq)).toEqual(
      samples.map((item) => item.seq)
    )
    expect(
      new Set(result.items.map((item: { receivedAtMs: number }) => item.receivedAtMs))
    ).toEqual(new Set([123]))
  })

  test('同一投递跨越 30 秒时按时间分包，重复投递仍幂等', async () => {
    const samples = [0, 40_000, 80_000].map((offset, seq) => ({
      ...sample,
      seq,
      atMs: sample.atMs! + offset
    }))
    await write(samples, 123)
    await write(samples, 456)
    const packets = await db
      .prepare('SELECT count(*) AS count,MAX(last_at_ms-first_at_ms) AS span FROM packets')
      .first<{ count: number; span: number }>()
    expect(packets).toEqual({ count: 3, span: 0 })
    const result = await get(
      'analysis?batchId=trip-01&fromMs=' + samples[0].atMs + '&toMs=' + (samples[2].atMs! + 1)
    )
    expect(result.recent.map(({ receivedAtMs }: { receivedAtMs: number }) => receivedAtMs)).toEqual(
      [123, 123, 123]
    )
  })

  test('空窗口没有均值，重启打断曲线，每条样本使用自己的阈值', async () => {
    const empty = await get('analysis' + range)
    expect(empty.stats.mean).toBeNull()
    expect(empty.series).toEqual([])
    await write([
      sample,
      { ...sample, bootId: 'restart', atMs: sample.atMs! + 3000, highC: 9, alarm: 'normal' }
    ])
    const { stats, series } = await get('analysis' + range)
    expect(stats).toMatchObject({ count: 2, high: 1, normal: 1, mean: 9 })
    expect(series.map((point: { valueC: number | null }) => point.valueC)).toEqual([9, null, 9])
  })

  test('分析接口一次返回窗口统计、断点序列和近期样本', async () => {
    await write(
      examples.samples.items.map((item) => item.record),
      123
    )
    expect(await get('analysis' + range)).toEqual({
      stats: {
        count: 2,
        low: 0,
        normal: 1,
        high: 1,
        failed: 1,
        min: 8,
        max: 9,
        mean: 8.5
      },
      series: [
        { atMs: sample.atMs, valueC: 9 },
        { atMs: sample.atMs! + 3000, valueC: null },
        { atMs: sample.atMs! + 6000, valueC: 8 }
      ],
      recent: examples.samples.items.map((item) => ({ ...item, receivedAtMs: 123 })).reverse()
    })
  })

  test('补传更新启动时间上界，重复和更早的采样不降低上界', async () => {
    const next = { ...sample, bootId: 'next', atMs: sample.atMs + 1000 }
    await write([next, { ...sample, atMs: null }])
    expect((await get('latest')).latest.record.bootId).toBe('next')
    const newest = { ...sample, seq: 3, atMs: sample.atMs + 3000 }
    await write([newest, { ...sample, seq: 1, atMs: sample.atMs + 500 }, next])
    expect((await get('latest')).latest.record).toEqual(newest)
  })

  test('超过一百个批次仍能翻页，诊断批次不可见', async () => {
    await db.exec(
      "WITH RECURSIVE n(x) AS (VALUES(1) UNION ALL SELECT x+1 FROM n WHERE x<101) INSERT INTO batches(device_id,batch_id,status,started_at) SELECT 'demo-01','b'||x,'closed',x FROM n;"
    )
    const page = await get('batches?limit=100')
    expect(page.items).toHaveLength(100)
    expect((await get('batches?cursor=' + page.nextCursor)).items).toHaveLength(2)
  })
})
describe('IoTDA 回调和整卷确认', () => {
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
      records: unknown,
      sig = signature,
      topic = '$oc/devices/demo-01/sys/messages/up',
      config: Record<string, string> = {}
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
              body: {
                topic,
                content: JSON.stringify(Array.isArray(records) ? { records } : records)
              }
            }
          })
        },
        { DB: db, IOTDA_PUSH_TOKEN: token, ...config }
      )
    const state = {
      ...examples.deviceReport,
      atMs: Date.now(),
      version: 0,
      effectiveAtMs: 0,
      batchId: null,
      operationId: null
    }
    await db.exec("UPDATE batches SET status='closed'")
    expect((await send({ state }, 'bad')).status).toBe(401)
    expect((await send({ state, records: [sample] })).status).toBe(400)
    expect((await send({ state: { ...state, session: 'bad' } })).status).toBe(400)
    expect((await send({ state: { ...state, atMs: Date.now() - 26000 } })).status).toBe(200)
    expect((await get('state')).online).toBe(false)
    expect((await send({ state })).status).toBe(200)
    expect((await get('state')).online).toBe(true)
    expect((await send({ sealed: ['{'] })).status).toBe(400)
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
    const receipts: string[] = []
    const down = vi.fn(async (_url: RequestInfo | URL, options?: RequestInit) => {
      const auth = new Headers(options?.headers).get('Authorization') ?? ''
      expect(auth).toMatch(/^SDK-HMAC-SHA256 .*Signature=[a-f0-9]{64}$/)
      receipts.push(JSON.parse(options?.body as string).message)
      return new Response(null, { status: 201 })
    })
    vi.stubGlobal('fetch', down)
    try {
      down.mockRejectedValueOnce(new DOMException('下行超时', 'TimeoutError'))
      expect((await send(payload, undefined, undefined, config)).status).toBe(503)
      expect((await send(payload, undefined, undefined, config)).status).toBe(200)
      expect((await get('samples' + range)).items).toHaveLength(2)
      down.mockImplementationOnce(async (_url: RequestInfo | URL, options?: RequestInit) => {
        receipts.push(JSON.parse(options?.body as string).message)
        const auth = new Headers(options?.headers).get('Authorization') ?? ''
        expect(auth).toMatch(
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
      const receipt = 'CC1-' + createHash('sha256').update(payload.sealed[0]).digest('hex')
      expect(receipts).toEqual([receipt, receipt])
    } finally {
      vi.unstubAllGlobals()
    }
  })

  test('封卷按原文确认，重复、混卷和异文不能误确认', async () => {
    const { decodeVolume } = await import('../worker/src/volume')
    const { createHash } = await import('node:crypto')
    const lines = [sample, { ...sample, seq: sample.seq + 1 }].map((x) => JSON.stringify(x))
    const volume = await decodeVolume(lines)
    expect(volume.receipt).toBe(
      'CC1-' + createHash('sha256').update(lines.join('\n')).digest('hex')
    )
    await storeRecords(db, device, volume.records, 100)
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

  test('IoTDA 请求体大小边界', async () => {
    for (const size of [65536, 65537]) {
      const r = await app.request(
        '/iotda/messages',
        { method: 'POST', headers: { 'content-length': String(size) }, body: ' '.repeat(size) },
        { DB: db, IOTDA_PUSH_TOKEN: 'a'.repeat(32) }
      )
      expect(r.status).toBe(size === 65536 ? 401 : 413)
    }
  })
})
describe('批次管理', () => {
  const command = (id: string, batchId: string | null, expectedVersion = 0) =>
    app.request(
      base + 'operations',
      {
        method: 'POST',
        headers: { 'content-type': 'application/json' },
        body: JSON.stringify({ operationId: id.repeat(32), batchId, expectedVersion })
      },
      {
        DB: db,
        IOTDA_API_ENDPOINT: 'https://iotda.cn-north-4.myhuaweicloud.com',
        IOTDA_PROJECT_ID: 'a'.repeat(32),
        IOTDA_ACCESS_KEY: 'test',
        IOTDA_SECRET_KEY: 'test'
      }
    )

  test('仅在线执行，竞争操作只下发一次，重连对账后允许结束，旧卷可补传', async () => {
    const { reconcile } = await import('../worker/src/management')
    await db.exec("DELETE FROM batches WHERE status='active'")
    expect((await command('a', 'A')).status).toBe(409)
    const now = Date.now()
    const nowSpy = vi.spyOn(Date, 'now').mockReturnValue(now)
    const commands: unknown[] = []
    vi.stubGlobal('fetch', async (_url: RequestInfo | URL, options: RequestInit) => {
      commands.push(JSON.parse(options.body as string))
      return new Response(null, { status: 201 })
    })
    const state: {
      session: string
      batchId: string | null
      version: number
      operationId: string | null
      effectiveAtMs: number
      atMs: number
      writable: boolean
    } = {
      session: '0'.repeat(16),
      batchId: null,
      version: 0,
      operationId: null,
      effectiveAtMs: 0,
      atMs: now,
      writable: true
    }
    try {
      await reconcile(db, device, state, now)
      expect((await command('a', 'board-diagnostics')).status).toBe(400)
      const posts = await Promise.all([command('a', 'A'), command('a', 'A')])
      expect(posts.map((r) => r.status).sort((a, b) => a - b)).toEqual([200, 202])
      expect((await command('b', 'B')).status).toBe(409)
      expect(commands).toEqual([
        {
          message: 'B1:' + state.session + ':0:' + 'a'.repeat(32) + ':' + (now + 40000) + ':A:',
          ttl: 0
        }
      ])
      expect((await get('state')).batchId).toBeNull()
      const update = async (
        version: number,
        batchId: string | null,
        id: string,
        offset: number
      ) => {
        nowSpy.mockReturnValue(now + offset)
        Object.assign(state, {
          version,
          batchId,
          operationId: id.repeat(32),
          atMs: now + offset,
          effectiveAtMs: now + offset
        })
        await reconcile(db, device, state, Date.now())
      }
      await update(1, 'A', 'a', 1000)
      expect((await command('b', 'B', 1)).status).toBe(429)
      nowSpy.mockReturnValue(now + 10000)
      expect((await command('b', 'B', 1)).status).toBe(202)
      nowSpy.mockReturnValue(now + 51000)
      expect((await get('operations/' + 'b'.repeat(32))).status).toBe('uncertain')
      await reconcile(
        db,
        device,
        {
          ...state,
          session: 'f'.repeat(16),
          version: 2,
          batchId: 'B',
          operationId: 'b'.repeat(32),
          effectiveAtMs: now + 30000,
          atMs: Date.now()
        },
        Date.now()
      )
      expect((await get('state')).batchId).toBe('B')
      await write([
        { ...sample, batchId: 'A' },
        { ...sample, batchId: 'board-diagnostics', seq: 999 }
      ])
      expect(await get('latest?batchId=B')).toBeNull()
      expect((await command('c', null, 2)).status).toBe(202)
      await update(3, null, 'c', 60000)
      expect(
        (await get('batches')).items.map((b: { batchId: string; status: string }) => [
          b.batchId,
          b.status
        ])
      ).toEqual([
        ['B', 'closed'],
        ['A', 'closed']
      ])
      expect((await command('d', 'C', 3)).status).toBe(202)
      nowSpy.mockReturnValue(now + 101000)
      await reconcile(db, device, { ...state, atMs: Date.now() }, Date.now())
      expect((await get('state')).last.status).toBe('expired')
    } finally {
      vi.restoreAllMocks()
      vi.unstubAllGlobals()
    }
  })
})
