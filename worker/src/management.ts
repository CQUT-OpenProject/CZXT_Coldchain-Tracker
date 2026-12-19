import { Hono } from 'hono'
import { bodyLimit } from 'hono/body-limit'
import { identifier, isObject, InvalidRecord, uint } from './records'
import { sendMessage, type Downlink } from './volume'

const liveMs = 25000
const operation = (s: unknown): s is string => typeof s === 'string' && /^[0-9a-f]{32}$/.test(s)
const trip = (s: unknown): s is string =>
  identifier(s) && s.length <= 24 && !['host-diagnostics', 'board-diagnostics'].includes(s)
const active =
  "(SELECT batch_id FROM batches WHERE device_id=devices.device_id AND status='active')"

// 只有经 IoTDA 验证的实时状态可以推进版本。超时后仍保留操作，直到设备上报实际结果。
export async function reconcile(db: D1Database, device: string, report: unknown, now: number) {
  if (!isObject(report)) throw new InvalidRecord('state')
  const { session, version, batchId, operationId, effectiveAtMs, atMs, writable } = report
  if (
    Object.keys(report).length !== 7 ||
    typeof session !== 'string' ||
    !/^[a-f0-9]{16}$/.test(session) ||
    !uint(version) ||
    version > 4294967295 ||
    !(batchId === null || trip(batchId)) ||
    !uint(atMs) ||
    !uint(effectiveAtMs) ||
    effectiveAtMs > atMs ||
    typeof writable !== 'boolean' ||
    (version === 0
      ? operationId !== null || batchId !== null || effectiveAtMs !== 0
      : !operation(operationId) || effectiveAtMs === 0)
  )
    throw new InvalidRecord('state')
  if (atMs > now + 5000 || atMs < now - liveMs) return
  const bindings = [device, version, batchId, atMs]
  await db.batch([
    db
      .prepare(`UPDATE operations SET status='applied',effective=?1 WHERE device_id=?2 AND operation_id=?3
 AND status='pending' AND version=?4-1 AND target IS ?5 AND ?1 BETWEEN submitted-5000 AND expires
 AND EXISTS(SELECT 1 FROM devices WHERE device_id=?2 AND version=?4-1 AND reported_at<?6)`)
      .bind(effectiveAtMs, device, operationId, version, batchId, atMs),
    db
      .prepare(`UPDATE devices SET session=?5,reported_at=?4,writable=?6 WHERE device_id=?1 AND version=?2
 AND ${active} IS ?3 AND reported_at<?4
 AND (?2=0 OR EXISTS(SELECT 1 FROM operations WHERE device_id=?1 AND operation_id=?7
 AND status='applied' AND effective=?8 AND version=?2-1))`)
      .bind(...bindings, session, Number(writable), operationId, effectiveAtMs),
    db
      .prepare(`UPDATE operations SET status='expired' WHERE device_id=?1 AND version=?2 AND status='pending'
 AND expires<=?3 AND EXISTS(SELECT 1 FROM devices WHERE device_id=?1 AND reported_at=?3 AND version=?2)`)
      .bind(device, version, atMs)
  ])
}

type State = {
  session: string | null
  version: number
  batchId: string | null
  reported: number
  writable: number
}
type Result = {
  operationId: string
  expectedVersion: number
  batchId: string | null
  status: 'pending' | 'applied' | 'expired'
  expiresAtMs: number
  effectiveAtMs: number | null
  submitted: number
}
function result(row: Result, now: number) {
  if (
    !operation(row.operationId) ||
    !uint(row.expectedVersion) ||
    !(row.batchId === null || trip(row.batchId)) ||
    !['applied', 'pending', 'expired'].includes(row.status) ||
    !uint(row.submitted) ||
    !uint(row.expiresAtMs) ||
    (row.status === 'applied' ? !uint(row.effectiveAtMs) : row.effectiveAtMs !== null)
  )
    throw new Error('操作记录损坏')
  return {
    ...row,
    status: row.status === 'pending' && now >= row.expiresAtMs ? 'uncertain' : row.status
  }
}
const selectOperation = `SELECT operation_id AS operationId,version AS expectedVersion,target AS batchId,status,
expires AS expiresAtMs,effective AS effectiveAtMs,submitted FROM operations WHERE device_id=?`
async function read(db: D1Database, device: string) {
  const [state, latest] = await db.batch([
    db
      .prepare(
        `SELECT version,session,reported_at AS reported,writable,${active} AS batchId FROM devices WHERE device_id=?`
      )
      .bind(device),
    db.prepare(selectOperation + ' ORDER BY submitted DESC LIMIT 1').bind(device)
  ])
  const row = state.results[0] as State | undefined
  if (!row) return
  if (
    !uint(row.version) ||
    !uint(row.reported) ||
    !(row.batchId === null || trip(row.batchId)) ||
    !(row.session === null || /^[a-f0-9]{16}$/.test(row.session)) ||
    ![0, 1].includes(row.writable)
  )
    throw new Error('设备状态损坏')
  const last = latest.results[0] as Result | undefined
  const now = Date.now()
  const online = !!row.session && now - row.reported < liveMs
  return {
    session: row.session,
    state: {
      online,
      writable: online && !!row.writable,
      version: row.version,
      batchId: row.batchId,
      remainingMs: online ? Math.min(liveMs, liveMs + row.reported - now) : 0,
      last: last ? result(last, now) : null
    }
  }
}

export const management = new Hono<{ Bindings: Env & Downlink }>()
management.use('*', async (c, next) => {
  c.header('Cache-Control', 'no-store')
  await next()
})
management.get('/state', async (c) => {
  const record = await read(c.env.DB, c.req.param('deviceId') ?? '')
  return record
    ? c.json(record.state)
    : c.json({ error: { code: 'NOT_FOUND', message: '设备不存在' } }, 404)
})
management.get('/operations/:id', async (c) => {
  const row = await c.env.DB.prepare(selectOperation + ' AND operation_id=?')
    .bind(c.req.param('deviceId') ?? '', c.req.param('id'))
    .first<Result>()
  return row
    ? c.json(result(row, Date.now()))
    : c.json({ error: { code: 'NOT_FOUND', message: '操作不存在' } }, 404)
})
management.post(
  '/operations',
  bodyLimit({ maxSize: 512, onError: (c) => c.body(null, 413) }),
  async (c) => {
    const device = c.req.param('deviceId') ?? ''
    const db = c.env.DB
    if (
      !identifier(device) ||
      c.req.header('content-type')?.split(';')[0].trim().toLowerCase() !== 'application/json'
    )
      return c.body(null, 415)
    const invalid = () => c.json({ error: { code: 'INVALID_QUERY', message: '操作参数无效' } }, 400)
    let body: unknown
    try {
      body = await c.req.json()
    } catch (error) {
      if (error instanceof SyntaxError) return invalid()
      throw error
    }
    if (!isObject(body) || Object.keys(body).length !== 3) return invalid()
    const { operationId: id, expectedVersion: version, batchId: target } = body
    if (
      !operation(id) ||
      !uint(version) ||
      version >= 4294967295 ||
      !(target === null || trip(target))
    )
      return invalid()
    const conflict = () =>
      c.json(
        {
          error: { code: 'CONFLICT', message: '设备离线、不可写、批次已存在或状态已变化，请刷新' }
        },
        409
      )
    const previous = async () => {
      const row = await db
        .prepare(selectOperation + ' AND operation_id=?')
        .bind(device, id)
        .first<Result>()
      if (!row) return
      return row.expectedVersion === version && row.batchId === target
        ? c.json(result(row, Date.now()))
        : conflict()
    }
    const duplicate = await previous()
    if (duplicate) return duplicate
    const record = await read(db, device)
    if (!record) return c.json({ error: { code: 'NOT_FOUND', message: '设备不存在' } }, 404)
    const { session, state } = record
    const now = Date.now(),
      expires = now + 40000
    if (state.last?.operationId === id) return (await previous()) ?? conflict()
    if (
      !state.writable ||
      version !== state.version ||
      target === state.batchId ||
      ['pending', 'uncertain'].includes(state.last?.status ?? '')
    )
      return conflict()
    if (state.last && now - state.last.submitted < 5000)
      return c.json({ error: { code: 'RATE_LIMITED', message: '操作过于频繁，请稍后重试' } }, 429)
    const row = await db
      .prepare(`INSERT INTO operations(device_id,operation_id,version,target,session,submitted,expires)
 SELECT device_id,?2,version,?3,session,?4,?5 FROM devices WHERE device_id=?1 AND session=?6 AND version=?7
 AND writable=1 AND reported_at>?8 AND NOT EXISTS(SELECT 1 FROM batches WHERE device_id=?1 AND batch_id=?3)
 ON CONFLICT DO NOTHING RETURNING operation_id AS operationId,version AS expectedVersion,target AS batchId,status,
 expires AS expiresAtMs,effective AS effectiveAtMs,submitted`)
      .bind(device, id, target, now, expires, session, version, now - liveMs)
      .first<Result>()
    if (!row) return (await previous()) ?? conflict()
    const message = ['B1', session, version, id, expires, target ?? '', ''].join(':')
    const sent = await sendMessage(c.env, device, { message, ttl: 0 }, now).catch(
      (error: unknown) => {
        console.error(
          'IoTDA 下发失败',
          error instanceof Error ? `${error.name}: ${error.message}` : String(error)
        )
        return false
      }
    )
    return c.json({ ...result(row, Date.now()), sent }, 202)
  }
)
