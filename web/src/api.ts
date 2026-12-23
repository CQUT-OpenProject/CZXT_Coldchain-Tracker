/*
 * 前端 API 客户端与 Zod 运行时响应契约校验层。
 *
 * 所有来自 Worker 的响应均经过严格 Zod strictObject 校验，
 * 避免后端返回字段漂移或异常数据时在界面层静默显示错误温度。
 */

import { z } from 'zod'

const deviceId = (import.meta.env.VITE_DEVICE_ID ?? '').trim()
export const api = deviceId ? `/api/v1/devices/${encodeURIComponent(deviceId)}` : ''

// 基础字段 Schema 定义
const idSchema = z.string().regex(/^[A-Za-z0-9_-]{1,128}$/)
const uintSchema = z.int().nonnegative()
const nullableTimeSchema = uintSchema.nullable()

const commonRecordFields = {
  deviceId: z.literal(deviceId),
  batchId: idSchema,
  bootId: idSchema,
  atMs: nullableTimeSchema,
  volumeId: idSchema,
  uptimeMs: uintSchema
}

const sampleSchema = z.strictObject({
  ...commonRecordFields,
  seq: uintSchema,
  temperature: z.discriminatedUnion('status', [
    z.strictObject({ status: z.literal('valid'), valueC: z.number() }),
    z.strictObject({ status: z.enum(['not_due', 'failed']), valueC: z.null() })
  ]),
  door: z.enum(['open', 'closed', 'error']),
  alarm: z.enum(['unknown', 'normal', 'low', 'high']),
  lowC: z.number(),
  highC: z.number(),
  storage: z.enum(['ok', 'full', 'error'])
})

const eventSchema = z.strictObject({
  ...commonRecordFields,
  eventSeq: uintSchema,
  detail: z.union([
    z.strictObject({ kind: z.enum(['storage_full', 'storage_recovered']) }),
    z.strictObject({
      kind: z.enum(['temperature_low', 'temperature_high', 'temperature_recovered']),
      sampleSeq: uintSchema,
      valueC: z.number(),
      lowC: z.number(),
      highC: z.number()
    })
  ])
})

const receivedMeta = { receivedAtMs: uintSchema, source: z.literal('iotda') }
const receivedSampleSchema = z.strictObject({ ...receivedMeta, record: sampleSchema })
const receivedAlertSchema = z.strictObject({ ...receivedMeta, record: eventSchema })

const analysisStatsSchema = z.strictObject({
  count: uintSchema,
  low: uintSchema,
  normal: uintSchema,
  high: uintSchema,
  failed: uintSchema,
  min: z.number().nullable(),
  max: z.number().nullable(),
  mean: z.number().nullable()
})

const trendPointSchema = z.strictObject({ atMs: uintSchema, valueC: z.number().nullable() })

const analysisSchema = z.strictObject({
  stats: analysisStatsSchema,
  series: z.array(trendPointSchema),
  recent: z.array(receivedSampleSchema)
})

const latestSchema = z
  .strictObject({
    latest: receivedSampleSchema,
    lastValid: z
      .strictObject({
        ...receivedMeta,
        bootId: idSchema,
        seq: uintSchema,
        atMs: nullableTimeSchema,
        valueC: z.number()
      })
      .nullable()
  })
  .nullable()

const batchSchema = z.strictObject({
  deviceId: z.literal(deviceId),
  batchId: idSchema,
  status: z.enum(['active', 'closed']),
  startedAtMs: nullableTimeSchema,
  endedAtMs: nullableTimeSchema
})

const operationSchema = z.object({
  operationId: z.string().regex(/^[a-f0-9]{32}$/),
  expectedVersion: uintSchema,
  batchId: idSchema.nullable(),
  status: z.enum(['pending', 'uncertain', 'applied', 'expired']),
  submitted: uintSchema,
  expiresAtMs: uintSchema,
  effectiveAtMs: nullableTimeSchema,
  sent: z.boolean().optional()
})

const stateSchema = z.strictObject({
  online: z.boolean(),
  writable: z.boolean(),
  remainingMs: uintSchema.max(25000),
  batchId: idSchema.nullable(),
  version: uintSchema,
  last: operationSchema.nullable()
})

export type DeviceState = z.infer<typeof stateSchema> & { until: number }
export type LatestResponse = z.infer<typeof latestSchema>
export type Batch = z.infer<typeof batchSchema>
type SampleRecord = z.infer<typeof sampleSchema>
export type EventRecord = z.infer<typeof eventSchema>
export type Temperature = SampleRecord['temperature']
export type Received<T> = { record: T; receivedAtMs: number; source: 'iotda' }
export type Analysis = z.infer<typeof analysisSchema>

export class ApiError extends Error {}

// 通用 JSON 请求封装：合并调用方取消信号与 15 秒超时，并对响应执行严格 Schema 校验。
async function request<T>(path: string, schema: z.ZodType<T>, signal: AbortSignal, body?: string) {
  const response = await fetch(api + path, {
    signal: AbortSignal.any([signal, AbortSignal.timeout(15000)]),
    cache: 'no-store',
    ...(body ? { method: 'POST', headers: { 'content-type': 'application/json' }, body } : {})
  })

  if (!response.ok) {
    const json: unknown = await response.json().catch((cause: unknown) => {
      if (cause instanceof SyntaxError) return undefined
      throw cause
    })
    const parsedError = z.object({ error: z.object({ message: z.string() }) }).safeParse(json)
    throw new ApiError(
      parsedError.success
        ? parsedError.data.error.message
        : '服务请求失败 (' + response.status + ')'
    )
  }

  let json: unknown
  try {
    json = await response.json()
  } catch (cause) {
    if (!(cause instanceof SyntaxError)) throw cause
    throw new ApiError('服务器数据格式异常，请刷新', { cause })
  }

  const parsed = schema.safeParse(json)
  if (!parsed.success) throw new ApiError('服务器数据格式异常，请刷新', { cause: parsed.error })
  return parsed.data
}

// 沿着后端返回的 nextCursor 自动拉取全部分页，并用 seen 集合防止异常重复游标引起死循环。
async function fetchAllPages<T>(path: string, itemSchema: z.ZodType<T>, signal: AbortSignal) {
  const pageSchema = z.strictObject({
    items: z.array(itemSchema),
    nextCursor: z
      .string()
      .regex(/^[A-Za-z0-9_-]{1,512}$/)
      .nullable()
  })

  const rows: T[] = []
  const seenCursors = new Set<string>()
  let cursorQuery = ''

  do {
    const page = await request(path + cursorQuery, pageSchema, signal)
    rows.push(...page.items)
    cursorQuery = page.nextCursor ? '&cursor=' + page.nextCursor : ''
    if (seenCursors.has(cursorQuery)) throw new Error('分页游标重复')
    seenCursors.add(cursorQuery)
  } while (cursorQuery)

  return rows
}

// 读取设备实时在线与批次控制状态，并按请求发起时刻折算本地在线截止时间戳 until。
export async function readState(signal: AbortSignal) {
  const startedAt = Date.now()
  const data = await request('/state', stateSchema, signal)
  return { ...data, until: startedAt + data.remainingMs }
}

// 提交开始/切换/结束运输批次指令（自动生成 32 位小写十六进制幂等 operationId）。
export function submit(expectedVersion: number, batchId: string | null) {
  const operationId = crypto.randomUUID().replaceAll('-', '')
  return request(
    '/operations',
    operationSchema,
    AbortSignal.timeout(12000),
    JSON.stringify({ operationId, expectedVersion, batchId })
  )
}

type Overview = {
  batches: Batch[]
  selected: Batch | undefined
  latest: LatestResponse
  analysis: Analysis
  alerts: Received<EventRecord>[]
  windowEnd: number
}

export const emptyOverview: Overview = {
  batches: [],
  selected: undefined,
  latest: null,
  analysis: {
    stats: { count: 0, low: 0, normal: 0, high: 0, failed: 0, min: null, max: null, mean: null },
    series: [],
    recent: []
  },
  alerts: [],
  windowEnd: 0
}

// 汇总看板一屏所需的全部数据：批次列表、最新状态、窗口聚合曲线以及告警时间轴。
export async function readOverview(
  selection: string,
  minutes: number,
  signal: AbortSignal
): Promise<Overview> {
  const batches = await fetchAllPages('/batches?limit=200', batchSchema, signal)
  const selected = selection
    ? batches.find((b) => b.batchId === selection)
    : (batches.find((b) => b.status === 'active') ?? batches[0])

  if (!selected) {
    if (selection) throw new Error('所选批次不存在')
    return emptyOverview
  }

  const batchId = selected.batchId
  const current = await request('/latest?batchId=' + batchId, latestSchema, signal)
  // 已结束批次以结束时刻为窗口右边界，进行中批次以当前时刻为窗口右边界
  const windowEnd = selected.endedAtMs ?? Date.now()
  const rangeQuery =
    '?batchId=' +
    batchId +
    '&fromMs=' +
    Math.max(0, windowEnd + 1 - minutes * 60000) +
    '&toMs=' +
    (windowEnd + 1)

  const [summary, alerts] = await Promise.all([
    request('/analysis' + rangeQuery, analysisSchema, signal),
    fetchAllPages('/alerts' + rangeQuery + '&limit=200', receivedAlertSchema, signal)
  ])

  // 二次核对返回记录归属同一批次，防止切换瞬间串批
  const batchMismatch =
    (current && current.latest.record.batchId !== batchId) ||
    [...summary.recent, ...alerts].some((item) => item.record.batchId !== batchId)
  if (batchMismatch) throw new Error('批次不匹配')

  return {
    batches,
    selected,
    latest: current,
    analysis: summary,
    alerts: alerts.reverse(),
    windowEnd
  }
}
