/*
 * 设备在线状态对账与运输批次远程管理路由：
 *   - GET  /state            查询设备在线状态、剩余活跃毫秒、存储可写标记与最近一次操作
 *   - POST /operations       提交开始/切换/结束运输批次指令（B1 协议，乐观锁版本校验 + 5s 限流）
 *   - GET  /operations/:id   查询单次操作执行状态
 *
 * 一致性保证：
 * - 仅经 IoTDA 回调验签的设备心跳（reconcile）可以推进数据库版本号与批次状态；
 * - 指令超时后在接口层标记为 uncertain 并锁定新操作，直到设备真实回报新版本（applied）或确认未变（expired）。
 */

import { Hono } from 'hono'
import { bodyLimit } from 'hono/body-limit'
import { identifier, isObject, InvalidRecord, uint } from './records'
import { sendMessage, type Downlink } from './volume'

const DEVICE_ONLINE_WINDOW_MS = 25_000 // 设备每 10s 上报状态，超过 25s 未更新视为离线
const OPERATION_TTL_MS = 40_000 // 下行 B1 控制指令有效期 40s
const MIN_SUBMIT_INTERVAL_MS = 5_000 // 单台设备两次操作最小间隔 5s

const isOperationId = (s: unknown): s is string => typeof s === 'string' && /^[0-9a-f]{32}$/.test(s)

const isTripBatchId = (s: unknown): s is string =>
  identifier(s) && s.length <= 24 && !['host-diagnostics', 'board-diagnostics'].includes(s)

const ACTIVE_BATCH_SUBQUERY =
  "(SELECT batch_id FROM batches WHERE device_id=devices.device_id AND status='active')"

/*
 * 根据设备实时上报的状态心跳推进数据库状态（3 条语句在同一 D1 事务批处理中按顺序执行）：
 * 1. 若设备上报了新版本和匹配的 operationId，将对应 pending 操作标为 applied
 *    （同时由数据库触发器 apply_operation 自动关闭旧批次、创建新批次并递增 devices.version）；
 * 2. 若上报时间严格更新且版本与当前活动批次一致，刷新设备的在线会话、心跳时间与可写标记；
 * 3. 若当前版本仍有已过期的 pending 操作且设备刚上报的仍是原版本，将其核销为 expired。
 */
export async function reconcile(db: D1Database, device: string, report: unknown, now: number) {
  if (!isObject(report)) throw new InvalidRecord('state')
  const { session, version, batchId, operationId, effectiveAtMs, atMs, writable } = report

  const validVersionFields =
    version === 0
      ? operationId === null && batchId === null && effectiveAtMs === 0
      : isOperationId(operationId) && effectiveAtMs !== 0

  if (
    Object.keys(report).length !== 7 ||
    typeof session !== 'string' ||
    !/^[a-f0-9]{16}$/.test(session) ||
    !uint(version) ||
    version > 4294967295 ||
    !(batchId === null || isTripBatchId(batchId)) ||
    !uint(atMs) ||
    !uint(effectiveAtMs) ||
    effectiveAtMs > atMs ||
    typeof writable !== 'boolean' ||
    !validVersionFields
  ) {
    throw new InvalidRecord('state')
  }

  // 忽略过旧（超过在线窗口）或超前过多的状态包，避免旧连接积压消息覆盖实时状态
  if (atMs > now + 5000 || atMs < now - DEVICE_ONLINE_WINDOW_MS) return

  await db.batch([
    db
      .prepare(`UPDATE operations SET status='applied',effective=?1
        WHERE device_id=?2 AND operation_id=?3 AND status='pending'
          AND version=?4-1 AND target IS ?5 AND ?1 BETWEEN submitted-5000 AND expires
          AND EXISTS(SELECT 1 FROM devices WHERE device_id=?2 AND version=?4-1 AND reported_at<?6)`)
      .bind(effectiveAtMs, device, operationId, version, batchId, atMs),
    db
      .prepare(`UPDATE devices SET session=?5,reported_at=?4,writable=?6
        WHERE device_id=?1 AND version=?2 AND ${ACTIVE_BATCH_SUBQUERY} IS ?3 AND reported_at<?4
          AND (?2=0 OR EXISTS(
            SELECT 1 FROM operations
            WHERE device_id=?1 AND operation_id=?7 AND status='applied'
              AND effective=?8 AND version=?2-1
          ))`)
      .bind(device, version, batchId, atMs, session, Number(writable), operationId, effectiveAtMs),
    db
      .prepare(`UPDATE operations SET status='expired'
        WHERE device_id=?1 AND version=?2 AND status='pending' AND expires<=?3
          AND EXISTS(SELECT 1 FROM devices WHERE device_id=?1 AND reported_at=?3 AND version=?2)`)
      .bind(device, version, atMs)
  ])
}

type DeviceRow = {
  session: string | null
  version: number
  batchId: string | null
  reported: number
  writable: number
}

type OperationRow = {
  operationId: string
  expectedVersion: number
  batchId: string | null
  status: 'pending' | 'applied' | 'expired'
  expiresAtMs: number
  effectiveAtMs: number | null
  submitted: number
}

const SELECT_OPERATION_SQL = `SELECT operation_id AS operationId,version AS expectedVersion,target AS batchId,status,
  expires AS expiresAtMs,effective AS effectiveAtMs,submitted FROM operations WHERE device_id=?`

// 校验从数据库读出的操作行，并在超时未获设备确认时对外映射为 uncertain 状态。
function formatOperationRow(row: OperationRow, now: number) {
  const validEffective =
    row.status === 'applied' ? uint(row.effectiveAtMs) : row.effectiveAtMs === null
  if (
    !isOperationId(row.operationId) ||
    !uint(row.expectedVersion) ||
    !(row.batchId === null || isTripBatchId(row.batchId)) ||
    !['applied', 'pending', 'expired'].includes(row.status) ||
    !uint(row.submitted) ||
    !uint(row.expiresAtMs) ||
    !validEffective
  ) {
    throw new Error('操作记录损坏')
  }
  const derivedStatus =
    row.status === 'pending' && now >= row.expiresAtMs ? 'uncertain' : row.status
  return { ...row, status: derivedStatus }
}

// 一次性原子读取设备当前在线状态和最近一次操作记录。
async function readDeviceState(db: D1Database, device: string) {
  const [stateResult, latestOpResult] = await db.batch([
    db
      .prepare(
        `SELECT version,session,reported_at AS reported,writable,${ACTIVE_BATCH_SUBQUERY} AS batchId
         FROM devices WHERE device_id=?`
      )
      .bind(device),
    db.prepare(SELECT_OPERATION_SQL + ' ORDER BY submitted DESC LIMIT 1').bind(device)
  ])

  const row = stateResult.results[0] as DeviceRow | undefined
  if (!row) return undefined

  if (
    !uint(row.version) ||
    !uint(row.reported) ||
    !(row.batchId === null || isTripBatchId(row.batchId)) ||
    !(row.session === null || /^[a-f0-9]{16}$/.test(row.session)) ||
    ![0, 1].includes(row.writable)
  ) {
    throw new Error('设备状态损坏')
  }

  const lastRow = latestOpResult.results[0] as OperationRow | undefined
  const now = Date.now()
  const online = Boolean(row.session) && now - row.reported < DEVICE_ONLINE_WINDOW_MS

  return {
    session: row.session,
    state: {
      online,
      writable: online && Boolean(row.writable),
      version: row.version,
      batchId: row.batchId,
      remainingMs: online
        ? Math.min(DEVICE_ONLINE_WINDOW_MS, DEVICE_ONLINE_WINDOW_MS + row.reported - now)
        : 0,
      last: lastRow ? formatOperationRow(lastRow, now) : null
    }
  }
}

export const management = new Hono<{ Bindings: Env & Downlink }>()

// 所有实时管理接口禁止缓存，确保前端和移动端始终看到最新状态
management.use('*', async (c, next) => {
  c.header('Cache-Control', 'no-store')
  await next()
})

management.get('/state', async (c) => {
  const record = await readDeviceState(c.env.DB, c.req.param('deviceId') ?? '')
  if (!record) {
    return c.json({ error: { code: 'NOT_FOUND', message: '设备不存在' } }, 404)
  }
  return c.json(record.state)
})

management.get('/operations/:id', async (c) => {
  const row = await c.env.DB.prepare(SELECT_OPERATION_SQL + ' AND operation_id=?')
    .bind(c.req.param('deviceId') ?? '', c.req.param('id'))
    .first<OperationRow>()
  if (!row) {
    return c.json({ error: { code: 'NOT_FOUND', message: '操作不存在' } }, 404)
  }
  return c.json(formatOperationRow(row, Date.now()))
})

management.post(
  '/operations',
  bodyLimit({ maxSize: 512, onError: (c) => c.body(null, 413) }),
  async (c) => {
    const device = c.req.param('deviceId') ?? ''
    const db = c.env.DB
    const contentType = c.req.header('content-type')?.split(';')[0].trim().toLowerCase()
    if (!identifier(device) || contentType !== 'application/json') {
      return c.body(null, 415)
    }

    const respondInvalid = () =>
      c.json({ error: { code: 'INVALID_QUERY', message: '操作参数无效' } }, 400)
    const respondConflict = () =>
      c.json(
        {
          error: {
            code: 'CONFLICT',
            message: '设备离线、不可写、批次已存在或状态已变化，请刷新'
          }
        },
        409
      )

    // 1. 解析并校验请求体（严格限定 3 个字段：operationId / expectedVersion / batchId）
    let body: unknown
    try {
      body = await c.req.json()
    } catch (error) {
      if (error instanceof SyntaxError) return respondInvalid()
      throw error
    }
    if (!isObject(body) || Object.keys(body).length !== 3) return respondInvalid()

    const { operationId, expectedVersion, batchId: targetBatch } = body
    if (
      !isOperationId(operationId) ||
      !uint(expectedVersion) ||
      expectedVersion >= 4294967295 ||
      !(targetBatch === null || isTripBatchId(targetBatch))
    ) {
      return respondInvalid()
    }

    // 2. 幂等重放检查：相同 operationId 且参数一致直接返回 200 已有结果；同号异参返回 409
    const findExistingOperation = async () => {
      const existing = await db
        .prepare(SELECT_OPERATION_SQL + ' AND operation_id=?')
        .bind(device, operationId)
        .first<OperationRow>()
      if (!existing) return undefined
      if (existing.expectedVersion === expectedVersion && existing.batchId === targetBatch) {
        return c.json(formatOperationRow(existing, Date.now()))
      }
      return respondConflict()
    }

    const replayResponse = await findExistingOperation()
    if (replayResponse) return replayResponse

    // 3. 核对设备当前在线、存储可写、版本号匹配、无未决操作且未触发 5 秒限流
    const record = await readDeviceState(db, device)
    if (!record) {
      return c.json({ error: { code: 'NOT_FOUND', message: '设备不存在' } }, 404)
    }
    const { session, state } = record
    const now = Date.now()
    const expires = now + OPERATION_TTL_MS

    if (state.last?.operationId === operationId) {
      return (await findExistingOperation()) ?? respondConflict()
    }
    const hasPendingOp = state.last?.status === 'pending' || state.last?.status === 'uncertain'
    if (
      !state.writable ||
      expectedVersion !== state.version ||
      targetBatch === state.batchId ||
      hasPendingOp
    ) {
      return respondConflict()
    }
    if (state.last && now - state.last.submitted < MIN_SUBMIT_INTERVAL_MS) {
      return c.json({ error: { code: 'RATE_LIMITED', message: '操作过于频繁，请稍后重试' } }, 429)
    }

    // 4. 在数据库层再做一次条件原子插入（防并发竞争及批次编号重复）
    const inserted = await db
      .prepare(`INSERT INTO operations(device_id,operation_id,version,target,session,submitted,expires)
        SELECT device_id,?2,version,?3,session,?4,?5
        FROM devices
        WHERE device_id=?1 AND session=?6 AND version=?7
          AND writable=1 AND reported_at>?8
          AND NOT EXISTS(SELECT 1 FROM batches WHERE device_id=?1 AND batch_id=?3)
        ON CONFLICT DO NOTHING
        RETURNING operation_id AS operationId,version AS expectedVersion,target AS batchId,status,
          expires AS expiresAtMs,effective AS effectiveAtMs,submitted`)
      .bind(
        device,
        operationId,
        targetBatch,
        now,
        expires,
        session,
        expectedVersion,
        now - DEVICE_ONLINE_WINDOW_MS
      )
      .first<OperationRow>()

    if (!inserted) {
      return (await findExistingOperation()) ?? respondConflict()
    }

    // 5. 构造 B1 控制消息并经 IoTDA 立即下发（ttl=0 表示不排队缓存，仅当前在线有效）
    const controlMessage = [
      'B1',
      session,
      expectedVersion,
      operationId,
      expires,
      targetBatch ?? '',
      ''
    ].join(':')
    const sent = await sendMessage(c.env, device, { message: controlMessage, ttl: 0 }, now).catch(
      (error: unknown) => {
        console.error(
          'IoTDA 下发失败',
          error instanceof Error ? `${error.name}: ${error.message}` : String(error)
        )
        return false
      }
    )

    return c.json({ ...formatOperationRow(inserted, Date.now()), sent }, 202)
  }
)
