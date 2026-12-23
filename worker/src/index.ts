/*
 * Cloudflare Workers（Hono）主入口：挂载 IoTDA 上行回调、在线管理及公开查询 API。
 *
 * 查询接口清单（前缀 /api/v1/devices/:deviceId）：
 *   - GET /latest    指定批次最新采样时隙 + 同批次最近有效温度读数
 *   - GET /analysis  时间窗口内的温度统计、带断点的绘图序列以及近期 8 条样本
 *   - GET /batches   运输批次列表（Keyset 分页，自动排除两个诊断批次）
 *   - GET /samples   时间窗口内的逐秒原始采样证据（展开 packets 表并 Keyset 分页）
 *   - GET /alerts    时间窗口内的温度告警与存储事件（Keyset 分页）
 */

import { Hono } from 'hono'
import push from './iotda'
import { management } from './management'
import { QueryError, check, query, pagination, timeRange } from './query'
import { identifier, parseRecord, uint } from './records'

const app = new Hono<{ Bindings: Env }>()
const devicePrefix = '/api/v1/devices/:deviceId'

app.route('/iotda/messages', push)
app.route(devicePrefix, management)

// 统一错误出口：客户端业务错误返回 400/404，内部异常隐藏细节仅返回 500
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

// 确认设备（及可选批次）已在数据库中登记，否则抛出 404。
async function ensureKnown(db: D1Database, device: string | undefined, batch?: string) {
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

type StoredRecordRow = { payload: string; received_at: number }

type PacketRow = {
  id: number
  payload: string
  receipt_times: string
  received_at: number
  last_valid_seq: number | null
}

// 解析单条事件或采样行，核对记录类型（事件/采样）与接收时间合法。
function unpackStoredRow(row: StoredRecordRow, expectEvent: boolean) {
  const record = parseRecord(JSON.parse(row.payload))
  const isEvent = 'eventSeq' in record
  if (!uint(row.received_at) || isEvent !== expectEvent) {
    throw new Error('存储记录类型或接收时间无效')
  }
  return { record, receivedAtMs: row.received_at, source: 'iotda' as const }
}

// 将 packets 表中的一行（最多 30 条样本数组 + 对应接收时间数组）还原为逐秒记录列表。
function unpackPacketRow(row: PacketRow) {
  const values: unknown = JSON.parse(row.payload)
  const receiptTimes: unknown = JSON.parse(row.receipt_times)
  if (
    !Array.isArray(values) ||
    !Array.isArray(receiptTimes) ||
    values.length < 1 ||
    values.length !== receiptTimes.length ||
    !uint(row.received_at)
  ) {
    throw new Error('样本包内容无效')
  }
  return values.map((value, index) => {
    const record = parseRecord(value)
    if (!('seq' in record) || !uint(receiptTimes[index])) {
      throw new Error('样本包记录或接收时间无效')
    }
    return { record, receivedAtMs: receiptTimes[index] as number, source: 'iotda' as const }
  })
}

/*
 * 最新样本包查询：
 * 借助 boots 摘要表先挑出同批次中“已校时最新、若均未校时则首次入库最晚”的那次启动，
 * 再取该启动下 last_seq 最大的样本包，避免旧包迟到重传导致看板状态回退。
 */
const LATEST_PACKET_SQL = `SELECT id,payload,receipt_times,received_at,last_valid_seq FROM packets
  WHERE device_id=?1 AND batch_id=?2 AND boot_id=(
    SELECT boot_id FROM boots WHERE device_id=?1 AND batch_id=?2
    ORDER BY synced DESC,first_id DESC LIMIT 1
  ) ORDER BY last_seq DESC,id DESC LIMIT 1`

// 同批次最近有效温度读数查询：只筛选包含有效读数（last_valid_seq IS NOT NULL）的启动与样本包。
const LAST_VALID_PACKET_SQL = `SELECT id,payload,receipt_times,received_at,last_valid_seq FROM packets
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

app.get(devicePrefix + '/latest', async (c) => {
  const batch = query(c.req.url, ['batchId']).get('batchId')
  check(identifier(batch))
  const device = c.req.param('deviceId')
  const db = c.env.DB
  await ensureKnown(db, device, batch)

  const latestPacket = await db.prepare(LATEST_PACKET_SQL).bind(device, batch).first<PacketRow>()
  if (!latestPacket) return c.json(null)

  const samples = unpackPacketRow(latestPacket)
  const latest = samples.reduce((best, item) => (item.record.seq > best.record.seq ? item : best))

  const validPacket = await db.prepare(LAST_VALID_PACKET_SQL).bind(device, batch).first<PacketRow>()
  if (!validPacket) return c.json({ latest, lastValid: null })

  const validSample = unpackPacketRow(validPacket).find(
    ({ record }) => record.seq === validPacket.last_valid_seq
  )
  if (!validSample || validSample.record.temperature.status !== 'valid') {
    throw new Error('有效读数损坏')
  }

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

/* ========================== 时间窗口汇总分析（/analysis） ========================== */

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

type ReceivedSample = ReturnType<typeof unpackPacketRow>[number]
type TimedSample = ReceivedSample & { record: { atMs: number } }

function compareTimedSamples({ record: left }: TimedSample, { record: right }: TimedSample) {
  if (left.atMs !== right.atMs) return left.atMs - right.atMs
  if (left.bootId !== right.bootId) return left.bootId < right.bootId ? -1 : 1
  return left.seq - right.seq
}

// 聚合 [from, to) 内的统计指标、绘图序列与近期 8 条样本：
// DHT11 每 3 秒测温一次；若相邻有效读数间隔超过 4.5 秒或跨越不同 bootId（发生过重启），
// 在序列中插入 valueC: null 的断点，让前端曲线如实断开而非做虚假线性插值。
function analyzeWindow(rows: ReceivedSample[], from: number, to: number) {
  const inWindow = rows
    .filter((item): item is TimedSample => {
      const { atMs } = item.record
      return atMs !== null && atMs >= from && atMs < to
    })
    .sort(compareTimedSamples)

  const series: Array<{ atMs: number; valueC: number | null }> = []
  let previousValid: { atMs: number; bootId: string } | undefined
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
  let tempSum = 0

  for (const { record } of inWindow) {
    const { atMs, temperature } = record
    if (temperature.status === 'failed') stats.failed++
    if (temperature.status !== 'valid') continue

    const valueC = temperature.valueC
    if (
      previousValid !== undefined &&
      (atMs - previousValid.atMs > 4500 || previousValid.bootId !== record.bootId)
    ) {
      series.push({ atMs: Math.floor((previousValid.atMs + atMs) / 2), valueC: null })
    }

    series.push({ atMs, valueC })
    previousValid = { atMs, bootId: record.bootId }

    stats.count++
    tempSum += valueC
    if (valueC < record.lowC) stats.low++
    else if (valueC > record.highC) stats.high++
    else stats.normal++

    stats.min = stats.min === null ? valueC : Math.min(stats.min, valueC)
    stats.max = stats.max === null ? valueC : Math.max(stats.max, valueC)
  }

  if (stats.count > 0) stats.mean = tempSum / stats.count
  return { stats, series, recent: inWindow.slice(-8).reverse() }
}

app.get(devicePrefix + '/analysis', async (c) => {
  const { batch, from, to } = timeRange(c.req.url)
  const device = c.req.param('deviceId')
  const db = c.env.DB
  await ensureKnown(db, device, batch)

  // 因每个样本包最多跨度 30 秒，索引下界回溯 30s 确保跨窗口边界的包不会被漏扫
  const { results } = await db
    .prepare(`SELECT payload,receipt_times,received_at FROM packets
      WHERE device_id=? AND batch_id=? AND first_at_ms>=? AND first_at_ms<? AND last_at_ms>=?
      ORDER BY first_at_ms,boot_id,id`)
    .bind(device, batch, Math.max(0, from - 30_000), to, from)
    .all<PacketRow>()

  const samples = results.flatMap(unpackPacketRow)
  return c.json(analyzeWindow(samples, from, to))
})

/* ========================== 运输批次列表（/batches） ========================== */

type BatchRow = {
  deviceId: string
  batchId: string
  startedAtMs: number | null
  endedAtMs: number | null
  status: string
}

app.get(devicePrefix + '/batches', async (c) => {
  const device = c.req.param('deviceId')
  const page = await pagination(query(c.req.url, ['limit', 'cursor']), [device, 'batches'])
  const db = c.env.DB
  await ensureKnown(db, device)

  // 按 started_at 降序、batch_id 升序排列（未知开始时间的批次排末尾），并排除两个诊断批次
  const { results } = await db
    .prepare(`SELECT device_id AS deviceId,batch_id AS batchId,
        started_at AS startedAtMs,ended_at AS endedAtMs,status
      FROM batches
      WHERE device_id=?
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
    .all<BatchRow>()

  const items = results.slice(0, page.limit)
  for (const batchRow of items) {
    if (
      batchRow.deviceId !== device ||
      !identifier(batchRow.batchId) ||
      (batchRow.startedAtMs !== null && !uint(batchRow.startedAtMs)) ||
      (batchRow.endedAtMs !== null && !uint(batchRow.endedAtMs)) ||
      !['active', 'closed'].includes(batchRow.status)
    ) {
      throw new Error('批次数据无效')
    }
  }

  const last = items[items.length - 1]
  return c.json({
    items,
    nextCursor:
      results.length > page.limit ? await page.next([last.startedAtMs, last.batchId, null]) : null
  })
})

/* ========================== 逐秒样本与告警分页查询（/samples, /alerts） ========================== */

const SAMPLES_PAGE_SQL = `SELECT s.value AS payload,
    json_extract(p.receipt_times,'$[' || s.key || ']') AS received_at
  FROM packets p, json_each(p.payload) s
  WHERE p.device_id=? AND p.batch_id=?
    AND p.last_at_ms>=? AND p.first_at_ms<?
    AND json_extract(s.value,'$.atMs')>=? AND json_extract(s.value,'$.atMs')<?
    AND (json_extract(s.value,'$.atMs'),p.boot_id,json_extract(s.value,'$.seq')) > (?,?,?)
  ORDER BY json_extract(s.value,'$.atMs'),p.boot_id,json_extract(s.value,'$.seq') LIMIT ?`

const ALERTS_PAGE_SQL = `SELECT payload,received_at FROM records
  WHERE device_id=? AND batch_id=? AND is_event=1 AND at_ms>=? AND at_ms<?
    AND (at_ms,boot_id,seq) > (?,?,?)
  ORDER BY at_ms,boot_id,seq LIMIT ?`

async function formatRecordPage(
  results: StoredRecordRow[],
  limit: number,
  expectEvent: boolean,
  nextCursorFor: (key: [number | null, string, number | null]) => Promise<string>
) {
  const items = results.slice(0, limit).map((row) => unpackStoredRow(row, expectEvent))
  const lastRecord = items[items.length - 1]?.record
  const nextCursor =
    results.length > limit && lastRecord
      ? await nextCursorFor([
          lastRecord.atMs,
          lastRecord.bootId,
          'seq' in lastRecord ? lastRecord.seq : lastRecord.eventSeq
        ])
      : null
  return { items, nextCursor }
}

app.get(devicePrefix + '/samples', async (c) => {
  const device = c.req.param('deviceId')
  const { params, batch, from, to } = timeRange(c.req.url, true)
  const page = await pagination(params, [device, 'samples', batch, from, to])
  const db = c.env.DB
  await ensureKnown(db, device, batch)

  const cursorKey = page.after ?? [from, '', 0]
  const { results } = await db
    .prepare(SAMPLES_PAGE_SQL)
    .bind(device, batch, from, to, from, to, ...cursorKey, page.limit + 1)
    .all<StoredRecordRow>()

  return c.json(await formatRecordPage(results, page.limit, false, page.next))
})

app.get(devicePrefix + '/alerts', async (c) => {
  const device = c.req.param('deviceId')
  const { params, batch, from, to } = timeRange(c.req.url, true)
  const page = await pagination(params, [device, 'alerts', batch, from, to])
  const db = c.env.DB
  await ensureKnown(db, device, batch)

  const cursorKey = page.after ?? [from, '', 0]
  const { results } = await db
    .prepare(ALERTS_PAGE_SQL)
    .bind(device, batch, from, to, ...cursorKey, page.limit + 1)
    .all<StoredRecordRow>()

  return c.json(await formatRecordPage(results, page.limit, true, page.next))
})

export default app
