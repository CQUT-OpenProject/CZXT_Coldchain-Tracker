/*
 * 设备上报记录的严格解析校验与 D1 幂等入库模块。
 *
 * 核心设计：
 * 1. 规范化重建对象键顺序：避免同一记录因 JSON 键顺序不同被误判为“同键异文”。
 * 2. 30 秒分包入库（packets 表）：一个正常 30 秒上报包只写 1 行数据库记录，避免 24 小时
 *    产生 86,400 行写入放大；异常时钟跳变导致时间跨度 >= 30s 时自动拆包。
 * 3. 事务级冲突检测：在 ON CONFLICT 中刻意通过 `DO UPDATE SET payload=NULL` 触发
 *    SQLite NOT NULL 约束错误，实现“同键同文幂等重试、同键异文整批回滚”。
 */

export function identifier(value: unknown): value is string {
  return typeof value === 'string' && /^[A-Za-z0-9_-]{1,128}$/.test(value)
}

export function uint(value: unknown): value is number {
  return typeof value === 'number' && Number.isSafeInteger(value) && value >= 0
}

export class InvalidRecord extends Error {}

function requireField(condition: unknown, field: string): asserts condition {
  if (!condition) throw new InvalidRecord('记录字段无效 ' + field)
}

export function isObject(value: unknown): value is Record<string, unknown> {
  return typeof value === 'object' && value !== null && !Array.isArray(value)
}

function asObject(value: unknown): Record<string, unknown> {
  requireField(isObject(value), 'object')
  return value
}

function asChoice<const T extends string>(value: unknown, options: T[], field: string): T {
  const match = options.find((option) => option === value)
  requireField(match !== undefined, field)
  return match
}

function asFiniteNumber(value: unknown, field: string) {
  requireField(typeof value === 'number' && Number.isFinite(value), field)
  return value
}

function parseThresholds(raw: Record<string, unknown>) {
  const lowC = asFiniteNumber(raw.lowC, 'lowC')
  const highC = asFiniteNumber(raw.highC, 'highC')
  requireField(lowC < highC, 'lowC/highC')
  return { lowC, highC }
}

function classifyTemperatureKind(valueC: number, lowC: number, highC: number) {
  if (valueC < lowC) return 'temperature_low' as const
  if (valueC > highC) return 'temperature_high' as const
  return 'temperature_recovered' as const
}

function classifyAlarmLevel(valueC: number, lowC: number, highC: number) {
  if (valueC < lowC) return 'low' as const
  if (valueC > highC) return 'high' as const
  return 'normal' as const
}

// 校验告警事件 detail 字段：存储类事件仅含 kind；温度类事件须附带关联采样序号与阈值一致性。
function parseEventDetail(value: unknown) {
  const raw = asObject(value)
  const { kind, sampleSeq } = raw

  if (kind === 'storage_full' || kind === 'storage_recovered') {
    requireField(Object.keys(raw).length === 1, 'detail')
    return { kind }
  }

  requireField(Object.keys(raw).length === 5 && uint(sampleSeq), 'detail.sampleSeq')
  const { lowC, highC } = parseThresholds(raw)
  const valueC = asFiniteNumber(raw.valueC, 'detail.valueC')
  const expectedKind = classifyTemperatureKind(valueC, lowC, highC)
  requireField(kind === expectedKind, 'detail.kind')
  return { kind, sampleSeq, valueC, lowC, highC }
}

// 校验并按固定字段顺序重建单条采样（Sample）或事件（Event）记录。
export function parseRecord(value: unknown) {
  const raw = asObject(value)
  const { deviceId, batchId, bootId, volumeId, uptimeMs, atMs, seq, eventSeq } = raw

  requireField(
    identifier(deviceId) && identifier(batchId) && identifier(bootId) && identifier(volumeId),
    'id'
  )
  requireField(uint(uptimeMs) && (atMs === null || uint(atMs)), 'time')

  const common = { deviceId, batchId, bootId, volumeId, uptimeMs, atMs }

  // 分支 1：即时告警事件（含 eventSeq，共 8 个顶层字段）
  if ('eventSeq' in raw) {
    requireField(Object.keys(raw).length === 8 && uint(eventSeq), 'eventSeq')
    return { ...common, eventSeq, detail: parseEventDetail(raw.detail) }
  }

  // 分支 2：逐秒采样记录（含 seq，共 13 个顶层字段）
  requireField(Object.keys(raw).length === 13 && uint(seq), 'seq')
  const temp = asObject(raw.temperature)
  const status = asChoice(temp.status, ['valid', 'failed', 'not_due'], 'temperature.status')
  const temperature =
    status === 'valid'
      ? ({ status, valueC: asFiniteNumber(temp.valueC, 'temperature.valueC') } as const)
      : ({ status, valueC: null } as const)
  requireField(Object.keys(temp).length === 2 && temp.valueC === temperature.valueC, 'temperature')

  const { lowC, highC } = parseThresholds(raw)
  const alarm = asChoice(raw.alarm, ['unknown', 'low', 'normal', 'high'], 'alarm')
  if (temperature.valueC !== null) {
    requireField(alarm === classifyAlarmLevel(temperature.valueC, lowC, highC), 'alarm')
  }

  return {
    ...common,
    seq,
    temperature,
    door: asChoice(raw.door, ['open', 'closed', 'error'], 'door'),
    lowC,
    highC,
    alarm,
    storage: asChoice(raw.storage, ['ok', 'error', 'full'], 'storage')
  }
}

type SampleRecord = Extract<ReturnType<typeof parseRecord>, { seq: number }>

type SampleChunk = {
  samples: SampleRecord[]
  firstAt: number | null
  lastAt: number | null
  lastValidSeq: number | null
}

// 将同一批次/启动/卷下已按 seq 升序排列的采样切分为 packets 行：
// 每包最多 30 条，且满足数据库 CHECK 约束 `last_at_ms - first_at_ms < 30000`。
function splitIntoPacketChunks(samples: SampleRecord[]): SampleChunk[] {
  const chunks: SampleChunk[] = []
  let currentSamples: SampleRecord[] = []
  let lastValidSeq: number | null = null
  let minAt = Number.POSITIVE_INFINITY
  let maxAt = Number.NEGATIVE_INFINITY

  const flushChunk = () => {
    if (currentSamples.length === 0) return
    chunks.push({
      samples: currentSamples,
      firstAt: Number.isFinite(minAt) ? minAt : null,
      lastAt: Number.isFinite(maxAt) ? maxAt : null,
      lastValidSeq
    })
    currentSamples = []
    lastValidSeq = null
    minAt = Number.POSITIVE_INFINITY
    maxAt = Number.NEGATIVE_INFINITY
  }

  for (const sample of samples) {
    const atMs = sample.atMs
    // 若加入当前样本后时间跨度达到或超过 30 秒（或本包已满 30 条），先结算旧包
    if (atMs !== null && Math.max(maxAt, atMs) - Math.min(minAt, atMs) >= 30_000) {
      flushChunk()
    }
    if (currentSamples.length === 30) {
      flushChunk()
    }

    currentSamples.push(sample)
    // 同包已按 seq 升序排列，因此最后一个有效测温样本的 seq 即为 lastValidSeq
    if (sample.temperature.status === 'valid') {
      lastValidSeq = sample.seq
    }
    if (atMs !== null) {
      minAt = Math.min(minAt, atMs)
      maxAt = Math.max(maxAt, atMs)
    }
  }

  flushChunk()
  return chunks
}

// 将已认证设备上报的记录原子写入 D1（设备和运输批次须已预先登记）。
export async function storeRecords(
  db: D1Database,
  deviceId: string,
  records: ReturnType<typeof parseRecord>[],
  receivedAtMs: number
) {
  const sampleGroups = new Map<string, SampleRecord[]>()
  const events: ReturnType<typeof parseRecord>[] = []

  // 1. 核对所有记录均属于当前认证设备，并将采样按 (batchId, bootId, volumeId) 分组
  for (const record of records) {
    requireField(record.deviceId === deviceId, 'deviceId')
    if ('eventSeq' in record) {
      events.push(record)
      continue
    }
    const groupKey = JSON.stringify([record.batchId, record.bootId, record.volumeId])
    const existing = sampleGroups.get(groupKey)
    if (existing) existing.push(record)
    else sampleGroups.set(groupKey, [record])
  }

  /*
   * 2. 幂等写入与“同键异文”冲突回滚语句：
   * - 当主键/唯一键冲突且内容完全相同时，WHERE 条件为假，SQLite 不执行 UPDATE，
   *   安全保留首次接收时间（received_at）实现幂等重试；
   * - 当主键冲突但内容、卷号或序号不一致时，WHERE 条件为真，故意执行 `SET payload = NULL`，
   *   触发 `payload TEXT NOT NULL` 约束异常，从而让整个 db.batch() 原子回滚，防止污染数据库或误发整卷回执。
   */
  const insertPacketStmt = db.prepare(`INSERT INTO packets(
    device_id,batch_id,boot_id,volume_id,first_seq,last_seq,count,last_valid_seq,
    first_at_ms,last_at_ms,payload,receipt_times,received_at
  ) VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?)
  ON CONFLICT(device_id,batch_id,boot_id,first_seq) DO UPDATE SET payload=NULL
    WHERE packets.payload<>excluded.payload OR packets.volume_id<>excluded.volume_id
       OR packets.last_seq<>excluded.last_seq OR packets.count<>excluded.count
       OR packets.last_valid_seq IS NOT excluded.last_valid_seq`)

  const insertEventStmt = db.prepare(`INSERT INTO records(payload,received_at) VALUES (?,?)
    ON CONFLICT DO UPDATE SET payload=NULL WHERE records.payload <> excluded.payload`)

  const statements: D1PreparedStatement[] = []

  for (const group of sampleGroups.values()) {
    group.sort((left, right) => left.seq - right.seq)
    // 同组采样序号不能重复
    requireField(
      group.every((sample, i) => i === 0 || sample.seq !== group[i - 1].seq),
      'packet.sequence'
    )
    const { batchId, bootId, volumeId } = group[0]
    for (const chunk of splitIntoPacketChunks(group)) {
      const { samples, firstAt, lastAt, lastValidSeq } = chunk
      statements.push(
        insertPacketStmt.bind(
          deviceId,
          batchId,
          bootId,
          volumeId,
          samples[0].seq,
          samples[samples.length - 1].seq,
          samples.length,
          lastValidSeq,
          firstAt,
          lastAt,
          JSON.stringify(samples),
          JSON.stringify(samples.map(() => receivedAtMs)),
          receivedAtMs
        )
      )
    }
  }

  for (const event of events) {
    statements.push(insertEventStmt.bind(JSON.stringify(event), receivedAtMs))
  }

  // 在单次 D1 批处理事务中提交全部语句
  await db.batch(statements)
}
