import { z } from 'zod'

const deviceId = (import.meta.env.VITE_DEVICE_ID ?? '').trim()
export const api = deviceId ? `/api/v1/devices/${encodeURIComponent(deviceId)}` : ''
const id = z.string().regex(/^[A-Za-z0-9_-]{1,128}$/)
const uint = z.int().nonnegative()
const time = uint.nullable()
const base = {
  deviceId: z.literal(deviceId),
  batchId: id,
  bootId: id,
  atMs: time,
  volumeId: id,
  uptimeMs: uint
}
const sample = z.strictObject({
  ...base,
  seq: uint,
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
const event = z.strictObject({
  ...base,
  eventSeq: uint,
  detail: z.union([
    z.strictObject({ kind: z.enum(['storage_full', 'storage_recovered']) }),
    z.strictObject({
      kind: z.enum(['temperature_low', 'temperature_high', 'temperature_recovered']),
      sampleSeq: uint,
      valueC: z.number(),
      lowC: z.number(),
      highC: z.number()
    })
  ])
})
const metadata = { receivedAtMs: uint, source: z.literal('iotda') }
const received = z.strictObject({ ...metadata, record: sample })
const alert = z.strictObject({ ...metadata, record: event })
const analysisStats = z.strictObject({
  count: uint,
  low: uint,
  normal: uint,
  high: uint,
  failed: uint,
  min: z.number().nullable(),
  max: z.number().nullable(),
  mean: z.number().nullable()
})
const trendPoint = z.strictObject({ atMs: uint, valueC: z.number().nullable() })
const analysis = z.strictObject({
  stats: analysisStats,
  series: z.array(trendPoint),
  recent: z.array(received)
})
const latest = z
  .strictObject({
    latest: received,
    lastValid: z
      .strictObject({ ...metadata, bootId: id, seq: uint, atMs: time, valueC: z.number() })
      .nullable()
  })
  .nullable()
const batch = z.strictObject({
  deviceId: z.literal(deviceId),
  batchId: id,
  status: z.enum(['active', 'closed']),
  startedAtMs: time,
  endedAtMs: time
})
const operation = z.object({
  operationId: z.string().regex(/^[a-f0-9]{32}$/),
  expectedVersion: uint,
  batchId: id.nullable(),
  status: z.enum(['pending', 'uncertain', 'applied', 'expired']),
  submitted: uint,
  expiresAtMs: uint,
  effectiveAtMs: time,
  sent: z.boolean().optional()
})
const state = z.strictObject({
  online: z.boolean(),
  writable: z.boolean(),
  remainingMs: uint.max(25000),
  batchId: id.nullable(),
  version: uint,
  last: operation.nullable()
})
export type DeviceState = z.infer<typeof state> & { until: number }
export type LatestResponse = z.infer<typeof latest>
type Batch = z.infer<typeof batch>
type SampleRecord = z.infer<typeof sample>
export type EventRecord = z.infer<typeof event>
export type Temperature = SampleRecord['temperature']
export type Received<T> = { record: T; receivedAtMs: number; source: 'iotda' }
export type Analysis = z.infer<typeof analysis>

export class ApiError extends Error {}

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
    const error = z.object({ error: z.object({ message: z.string() }) }).safeParse(json)
    throw new ApiError(
      error.success ? error.data.error.message : '服务请求失败 (' + response.status + ')'
    )
  }
  let json: unknown
  try {
    json = await response.json()
  } catch (cause) {
    if (!(cause instanceof SyntaxError)) throw cause
    throw new ApiError('服务器数据格式异常，请刷新', { cause })
  }
  const data = schema.safeParse(json)
  if (!data.success) throw new ApiError('服务器数据格式异常，请刷新', { cause: data.error })
  return data.data
}
async function pages<T>(path: string, item: z.ZodType<T>, signal: AbortSignal) {
  const schema = z.strictObject({
    items: z.array(item),
    nextCursor: z
      .string()
      .regex(/^[A-Za-z0-9_-]{1,512}$/)
      .nullable()
  })
  const rows: T[] = []
  const seen = new Set<string>()
  let cursor = ''
  do {
    const page = await request(path + cursor, schema, signal)
    rows.push(...page.items)
    cursor = page.nextCursor ? '&cursor=' + page.nextCursor : ''
    if (seen.has(cursor)) throw new Error('分页游标重复')
    seen.add(cursor)
  } while (cursor)
  return rows
}

export async function readState(signal: AbortSignal) {
  const start = Date.now()
  const data = await request('/state', state, signal)
  return { ...data, until: start + data.remainingMs }
}
export function submit(expectedVersion: number, batchId: string | null) {
  const operationId = crypto.randomUUID().replaceAll('-', '')
  return request(
    '/operations',
    operation,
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
export async function readOverview(
  selection: string,
  minutes: number,
  signal: AbortSignal
): Promise<Overview> {
  const batches = await pages('/batches?limit=200', batch, signal)
  const selected = selection
    ? batches.find((b) => b.batchId === selection)
    : (batches.find((b) => b.status === 'active') ?? batches[0])
  if (!selected) {
    if (selection) throw new Error('所选批次不存在')
    return emptyOverview
  }
  const batchId = selected.batchId
  const current = await request('/latest?batchId=' + batchId, latest, signal)
  const windowEnd = selected.endedAtMs ?? Date.now()
  const query =
    '?batchId=' +
    batchId +
    '&fromMs=' +
    Math.max(0, windowEnd + 1 - minutes * 60000) +
    '&toMs=' +
    (windowEnd + 1)
  const [summary, alerts] = await Promise.all([
    request('/analysis' + query, analysis, signal),
    pages('/alerts' + query + '&limit=200', alert, signal)
  ])
  if (
    (current && current.latest.record.batchId !== batchId) ||
    [...summary.recent, ...alerts].some((r) => r.record.batchId !== batchId)
  )
    throw new Error('批次不匹配')
  return {
    batches,
    selected,
    latest: current,
    analysis: summary,
    alerts: alerts.reverse(),
    windowEnd
  }
}
