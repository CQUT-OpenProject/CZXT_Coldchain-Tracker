import { QueryError, check, query, pagination, timeRange } from './query'
import { management } from './management'
import push from './iotda'
import { Hono } from 'hono'
import { identifier, parseRecord, uint } from './records'

const app = new Hono<{ Bindings: Env }>()
app.route('/iotda/messages', push)
const prefix = '/api/v1/devices/:deviceId'

app.route(prefix, management)

app.onError((error, c) => {
  if (error instanceof QueryError) {
    return c.json(
      { error: { code: error.code, message: error.message } },
      error.code === 'NOT_FOUND' ? 404 : 400
    )
  }
  console.error(
    'D1 查询失败',
    error.name,
    error instanceof SyntaxError ? 'JSON 解析失败' : error.message
  )
  return c.json({ error: { code: 'INTERNAL_ERROR', message: '查询失败' } }, 500)
})

async function known(db: D1Database, device: string | undefined, batch?: string) {
  check(identifier(device))
  const found =
    batch === undefined
      ? await db.prepare('SELECT 1 FROM devices WHERE device_id=?').bind(device).first()
      : await db
          .prepare('SELECT 1 FROM batches WHERE device_id=? AND batch_id=?')
          .bind(device, batch)
          .first()
  if (!found) throw new QueryError('NOT_FOUND', '设备或批次不存在')
}

type Row = { payload: string; received_at: number }
type PacketRow = {
  id: number
  payload: string
  receipt_times: string
  received_at: number
  last_valid_seq: number | null
}
function received(row: Row, event: boolean) {
  const record = parseRecord(JSON.parse(row.payload))
  const isEvent = 'eventSeq' in record
  if (!uint(row.received_at) || isEvent !== event) throw new Error('存储记录类型或接收时间无效')
  return { record, receivedAtMs: row.received_at, source: 'iotda' }
}

function unpackPacket(row: PacketRow) {
  const values: unknown = JSON.parse(row.payload)
  const receiptTimes: unknown = JSON.parse(row.receipt_times)
  if (
    !Array.isArray(values) ||
    !Array.isArray(receiptTimes) ||
    values.length < 1 ||
    values.length !== receiptTimes.length ||
    !uint(row.received_at)
  )
    throw new Error('样本包内容无效')
  return values.map((value, index) => {
    const record = parseRecord(value)
    if (!('seq' in record) || !uint(receiptTimes[index]))
      throw new Error('样本包记录或接收时间无效')
    return { record, receivedAtMs: receiptTimes[index] as number, source: 'iotda' }
  })
}

const currentPacketSql = `SELECT id,payload,receipt_times,received_at,last_valid_seq FROM packets
  WHERE device_id=?1 AND batch_id=?2 AND boot_id=(
    SELECT boot_id FROM boots WHERE device_id=?1 AND batch_id=?2
    ORDER BY synced DESC,first_id DESC LIMIT 1
  ) ORDER BY last_seq DESC,id DESC LIMIT 1`

const lastValidSql = `SELECT id,payload,receipt_times,received_at,last_valid_seq FROM packets
  WHERE device_id=?1 AND batch_id=?2 AND last_valid_seq IS NOT NULL
  AND boot_id=(
    SELECT b.boot_id FROM boots b
    WHERE b.device_id=?1 AND b.batch_id=?2
    AND EXISTS(
      SELECT 1 FROM packets p
      WHERE p.device_id=b.device_id AND p.batch_id=b.batch_id AND p.boot_id=b.boot_id
      AND p.last_valid_seq IS NOT NULL
    )
    ORDER BY b.synced DESC,b.first_id DESC LIMIT 1
  )
  ORDER BY last_valid_seq DESC,id DESC LIMIT 1`

type AnalysisStats = {
  count: number
  low: number
  normal: number
  high: number
  failed: number
  min: number | null
  max: number | null
  mean: number | null
}

app.get(prefix + '/latest', async (c) => {
  const batch = query(c.req.url, ['batchId']).get('batchId')
  check(identifier(batch))
  const device = c.req.param('deviceId')
  const db = c.env.DB
  await known(db, device, batch)
  const packet = await db.prepare(currentPacketSql).bind(device, batch).first<PacketRow>()
  if (!packet) return c.json(null)
  const samples = unpackPacket(packet)
  const latest = samples.reduce((best, item) => (item.record.seq > best.record.seq ? item : best))
  const valid = await db.prepare(lastValidSql).bind(device, batch).first<PacketRow>()
  if (!valid) return c.json({ latest, lastValid: null })
  const validSample = unpackPacket(valid).find(({ record }) => record.seq === valid.last_valid_seq)
  if (!validSample || validSample.record.temperature.status !== 'valid')
    throw new Error('有效读数损坏')
  const { record, receivedAtMs, source } = validSample
  const lastValid = {
    bootId: record.bootId,
    seq: record.seq,
    atMs: record.atMs,
    valueC: record.temperature.valueC,
    receivedAtMs,
    source
  }
  return c.json({ latest, lastValid })
})

app.get(prefix + '/analysis', async (c) => {
  const { batch, from, to } = timeRange(c.req.url)
  const device = c.req.param('deviceId')
  const db = c.env.DB
  await known(db, device, batch)
  const { results } = await db
    .prepare(`SELECT payload,receipt_times,received_at FROM packets
      WHERE device_id=? AND batch_id=? AND first_at_ms>=? AND first_at_ms<? AND last_at_ms>=?
      ORDER BY first_at_ms,boot_id,id`)
    .bind(device, batch, Math.max(0, from - 30_000), to, from)
    .all<PacketRow>()
  const samples = results.flatMap(unpackPacket)
  return c.json(analyzeWindow(samples, from, to))
})

type ReceivedSample = ReturnType<typeof unpackPacket>[number]
type TimedSample = ReceivedSample & { record: { atMs: number } }

function compareSamples({ record: left }: TimedSample, { record: right }: TimedSample) {
  if (left.atMs !== right.atMs) return left.atMs - right.atMs
  if (left.bootId !== right.bootId) return left.bootId < right.bootId ? -1 : 1
  return left.seq - right.seq
}

function analyzeWindow(rows: ReceivedSample[], from: number, to: number) {
  const samples = rows
    .filter((item): item is TimedSample => {
      const { atMs } = item.record
      return atMs !== null && atMs >= from && atMs < to
    })
    .sort(compareSamples)
  const series: Array<{ atMs: number; valueC: number | null }> = []
  let previous: { atMs: number; bootId: string } | undefined
  const stats: AnalysisStats = {
    count: 0,
    low: 0,
    normal: 0,
    high: 0,
    failed: 0,
    min: null,
    max: null,
    mean: null
  }
  let sum = 0
  for (const { record } of samples) {
    const atMs = record.atMs
    const temperature = record.temperature
    if (temperature.status === 'failed') stats.failed++
    if (temperature.status !== 'valid') continue
    const valueC = temperature.valueC
    if (previous && (atMs - previous.atMs > 4500 || previous.bootId !== record.bootId))
      series.push({ atMs: Math.floor((previous.atMs + atMs) / 2), valueC: null })
    series.push({ atMs, valueC })
    previous = { atMs, bootId: record.bootId }
    stats.count++
    sum += valueC
    if (valueC < record.lowC) stats.low++
    else if (valueC > record.highC) stats.high++
    else stats.normal++
    stats.min = stats.min === null ? valueC : Math.min(stats.min, valueC)
    stats.max = stats.max === null ? valueC : Math.max(stats.max, valueC)
  }
  if (stats.count) stats.mean = sum / stats.count
  return { stats, series, recent: samples.slice(-8).reverse() }
}

type Batch = {
  deviceId: string
  batchId: string
  startedAtMs: number | null
  endedAtMs: number | null
  status: string
}
app.get(prefix + '/batches', async (c) => {
  const device = c.req.param('deviceId')
  const page = await pagination(query(c.req.url, ['limit', 'cursor']), [device, 'batches'])
  const db = c.env.DB
  await known(db, device)
  const { results } = await db
    .prepare(`SELECT device_id AS deviceId,batch_id AS batchId,
    started_at AS startedAtMs,ended_at AS endedAtMs,status FROM batches WHERE device_id=?
    AND batch_id NOT IN ('board-diagnostics','host-diagnostics')
    AND (coalesce(started_at,-1) < ? OR (coalesce(started_at,-1) = ? AND batch_id > ?))
    ORDER BY coalesce(started_at,-1) DESC,batch_id LIMIT ?`)
    .bind(
      device,
      page.after ? (page.after[0] ?? -1) : 2 ** 53,
      page.after?.[0] ?? -1,
      page.after?.[1] ?? '',
      page.limit + 1
    )
    .all<Batch>()
  const items = results.slice(0, page.limit)
  for (const b of items) {
    if (
      b.deviceId !== device ||
      !identifier(b.batchId) ||
      (b.startedAtMs !== null && !uint(b.startedAtMs)) ||
      (b.endedAtMs !== null && !uint(b.endedAtMs)) ||
      !['active', 'closed'].includes(b.status)
    )
      throw new Error('批次数据无效')
  }
  const last = items[items.length - 1]
  return c.json({
    items,
    nextCursor:
      results.length > page.limit ? await page.next([last.startedAtMs, last.batchId, null]) : null
  })
})

for (const path of ['samples', 'alerts']) {
  app.get(prefix + '/' + path, async (c) => {
    const device = c.req.param('deviceId')
    const { params, batch, from, to } = timeRange(c.req.url, true)
    const page = await pagination(params, [device, path, batch, from, to])
    const db = c.env.DB
    await known(db, device, batch)
    const event = path === 'alerts'
    const { results } = event
      ? await db
          .prepare(`SELECT payload,received_at FROM records
          WHERE device_id=? AND batch_id=? AND is_event=1 AND at_ms>=? AND at_ms<?
          AND (at_ms,boot_id,seq) > (?,?,?) ORDER BY at_ms,boot_id,seq LIMIT ?`)
          .bind(device, batch, from, to, ...(page.after ?? [from, '', 0]), page.limit + 1)
          .all<Row>()
      : await db
          .prepare(`SELECT s.value AS payload,
          json_extract(p.receipt_times,'$[' || s.key || ']') AS received_at
          FROM packets p,json_each(p.payload) s
          WHERE p.device_id=? AND p.batch_id=?
          AND p.last_at_ms>=? AND p.first_at_ms<?
          AND json_extract(s.value,'$.atMs')>=? AND json_extract(s.value,'$.atMs')<?
          AND (json_extract(s.value,'$.atMs'),p.boot_id,json_extract(s.value,'$.seq')) > (?,?,?)
          ORDER BY json_extract(s.value,'$.atMs'),p.boot_id,json_extract(s.value,'$.seq') LIMIT ?`)
          .bind(device, batch, from, to, from, to, ...(page.after ?? [from, '', 0]), page.limit + 1)
          .all<Row>()
    const items = results.slice(0, page.limit).map((row) => received(row, event))
    const last = items[items.length - 1]?.record
    return c.json({
      items,
      nextCursor:
        results.length > page.limit
          ? await page.next([last.atMs, last.bootId, 'seq' in last ? last.seq : last.eventSeq])
          : null
    })
  })
}

export default app
