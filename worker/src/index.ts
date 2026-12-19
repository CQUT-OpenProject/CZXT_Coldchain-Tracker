import { management } from './management'
import push from './iotda'
import { Hono } from 'hono'
import { identifier, parseRecord, uint } from './records'

const app = new Hono<{ Bindings: Env }>()
app.route('/iotda/messages', push)
const prefix = '/api/v1/devices/:deviceId'

app.route(prefix, management)

class QueryError extends Error {
  constructor(
    readonly code: 'INVALID_QUERY' | 'INVALID_CURSOR' | 'NOT_FOUND',
    message: string
  ) {
    super(message)
  }
}
function check(condition: unknown, message = '查询参数无效'): asserts condition {
  if (!condition) throw new QueryError('INVALID_QUERY', message)
}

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

function decimal(value: string | null) {
  check(value !== null && /^[0-9]+$/.test(value) && uint(Number(value)))
  return Number(value)
}

function query(url: string, allowed: string[]) {
  const params = new URL(url).searchParams
  const seen = new Set<string>()
  for (const key of params.keys()) {
    check(allowed.includes(key) && !seen.has(key))
    seen.add(key)
  }
  return params
}

async function known(db: D1Database, device: string, batch?: string) {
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
function received(row: Row, event: boolean) {
  const record = parseRecord(JSON.parse(row.payload))
  const isEvent = 'eventSeq' in record
  if (!uint(row.received_at) || isEvent !== event) throw new Error('存储记录类型或接收时间无效')
  return { record, receivedAtMs: row.received_at, source: 'iotda' }
}

// 跨启动比较可信时间，全部未校时则取首次入库最晚的启动。启动内按序号选取。
const latestSql = `WITH current AS (
  SELECT payload,received_at,batch_id FROM records
  WHERE device_id=?1 AND batch_id=?2 AND is_event=0 AND boot_id=(
    SELECT boot_id FROM boots WHERE device_id=?1 AND batch_id=?2 ORDER BY synced DESC,first_id DESC LIMIT 1
  ) ORDER BY seq DESC,id DESC LIMIT 1
), valid AS (
  SELECT payload,received_at FROM records WHERE id=(
    SELECT (
      SELECT id FROM records INDEXED BY valid_sample WHERE device_id=?1 AND boot_id=b.boot_id AND is_event=0
      AND batch_id=(SELECT batch_id FROM current) AND json_extract(payload,'$.temperature.status')='valid'
      ORDER BY seq DESC,id DESC LIMIT 1
    ) AS valid_id FROM boots b WHERE b.device_id=?1 AND b.batch_id=?2 AND valid_id IS NOT NULL
    ORDER BY synced DESC,first_id DESC LIMIT 1
  )
)
SELECT payload,received_at,0 AS part FROM current
UNION ALL SELECT payload,received_at,1 AS part FROM valid ORDER BY part`

app.get(prefix + '/latest', async (c) => {
  const batch = query(c.req.url, ['batchId']).get('batchId')
  check(identifier(batch))
  const device = c.req.param('deviceId') ?? ''
  const db = c.env.DB
  await known(db, device, batch)
  const { results } = await db.prepare(latestSql).bind(device, batch).all<Row>()
  if (!results.length) return c.json(null)
  const latest = received(results[0], false)
  if (!results[1]) return c.json({ latest, lastValid: null })
  const { record, receivedAtMs, source } = received(results[1], false)
  if (!('temperature' in record) || record.temperature.status !== 'valid')
    throw new Error('有效读数损坏')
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

type Key = [number | null, string, number | null]
async function cursorFor(scope: unknown[], key: Key) {
  const digest = await crypto.subtle.digest(
    'SHA-256',
    new TextEncoder().encode(JSON.stringify([scope, key]))
  )
  return btoa(JSON.stringify(key) + '.' + String.fromCharCode(...new Uint8Array(digest)))
    .replaceAll('+', '-')
    .replaceAll('/', '_')
    .replace(/=+$/, '')
}

async function pagination(params: URLSearchParams, scope: unknown[]) {
  const limit = decimal(params.get('limit') ?? '50')
  check(limit >= 1 && limit <= 200)
  const cursor = params.get('cursor')
  let after: Key | undefined
  if (cursor !== null) {
    try {
      if (/^[A-Za-z0-9_-]{1,512}$/.test(cursor)) {
        const decoded = atob(cursor.replaceAll('-', '+').replaceAll('_', '/'))
        const key: unknown = JSON.parse(decoded.slice(0, -33))
        if (
          Array.isArray(key) &&
          key.length === 3 &&
          identifier(key[1]) &&
          (scope[1] === 'batches'
            ? (key[0] === null || uint(key[0])) && key[2] === null
            : uint(key[0]) && uint(key[2]))
        ) {
          after = [key[0], key[1], key[2]]
        }
      }
    } catch {
      /* 非法编码统一返回 INVALID_CURSOR */
    }
    if (!after || (await cursorFor(scope, after)) !== cursor)
      throw new QueryError('INVALID_CURSOR', '游标与查询不匹配')
  }
  return { limit, after, next: (key: Key) => cursorFor(scope, key) }
}

type Batch = {
  deviceId: string
  batchId: string
  startedAtMs: number | null
  endedAtMs: number | null
  status: string
}
app.get(prefix + '/batches', async (c) => {
  const device = c.req.param('deviceId') ?? ''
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
    const device = c.req.param('deviceId') ?? ''
    const params = query(c.req.url, ['batchId', 'fromMs', 'toMs', 'limit', 'cursor'])
    const batch = params.get('batchId')
    check(identifier(batch))
    const from = decimal(params.get('fromMs')),
      to = decimal(params.get('toMs'))
    check(from < to, 'fromMs 必须小于 toMs')
    const page = await pagination(params, [device, path, batch, from, to])
    const db = c.env.DB
    await known(db, device, batch)
    const event = path === 'alerts'
    const { results } = await db
      .prepare(`SELECT payload,received_at FROM records
      WHERE device_id=? AND batch_id=? AND is_event=? AND at_ms>=? AND at_ms<?
      AND (at_ms,boot_id,seq) > (?,?,?) ORDER BY at_ms,boot_id,seq LIMIT ?`)
      .bind(
        device,
        batch,
        Number(event),
        from,
        to,
        ...(page.after ?? [from, '', 0]),
        page.limit + 1
      )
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
