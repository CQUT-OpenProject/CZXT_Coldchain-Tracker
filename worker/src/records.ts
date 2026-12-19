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

function object(value: unknown): Record<string, unknown> {
  requireField(isObject(value), 'object')
  return value
}

function choice(value: unknown, options: string[], field: string) {
  requireField(typeof value === 'string' && options.includes(value), field)
  return value
}

function finite(value: unknown, field: string) {
  requireField(typeof value === 'number' && Number.isFinite(value), field)
  return value
}

function thresholds(raw: Record<string, unknown>) {
  const lowC = finite(raw.lowC, 'lowC')
  const highC = finite(raw.highC, 'highC')
  requireField(lowC < highC, 'lowC/highC')
  return { lowC, highC }
}

function eventDetail(value: unknown) {
  const raw = object(value)
  const { kind, sampleSeq } = raw
  if (kind === 'storage_full' || kind === 'storage_recovered') {
    requireField(Object.keys(raw).length === 1, 'detail')
    return { kind }
  }
  requireField(Object.keys(raw).length === 5 && uint(sampleSeq), 'detail.sampleSeq')
  const { lowC, highC } = thresholds(raw)
  const valueC = finite(raw.valueC, 'detail.valueC')
  const expected =
    valueC < lowC
      ? 'temperature_low'
      : valueC > highC
        ? 'temperature_high'
        : 'temperature_recovered'
  requireField(kind === expected, 'detail.kind')
  return { kind, sampleSeq, valueC, lowC, highC }
}

// 重建固定字段顺序，避免同一记录仅因 JSON 键顺序不同产生冲突。
export function parseRecord(value: unknown) {
  const raw = object(value)
  const { deviceId, batchId, bootId, volumeId, uptimeMs, atMs, seq, eventSeq } = raw
  requireField(
    identifier(deviceId) && identifier(batchId) && identifier(bootId) && identifier(volumeId),
    'id'
  )
  requireField(uint(uptimeMs) && (atMs === null || uint(atMs)), 'time')
  const common = { deviceId, batchId, bootId, volumeId, uptimeMs, atMs }
  if ('eventSeq' in raw) {
    requireField(Object.keys(raw).length === 8 && uint(eventSeq), 'eventSeq')
    return { ...common, eventSeq, detail: eventDetail(raw.detail) }
  }
  requireField(Object.keys(raw).length === 13 && uint(seq), 'seq')
  const temp = object(raw.temperature)
  const status = choice(temp.status, ['valid', 'failed', 'not_due'], 'temperature.status')
  const valueC = status === 'valid' ? finite(temp.valueC, 'temperature.valueC') : null
  requireField(Object.keys(temp).length === 2 && temp.valueC === valueC, 'temperature')
  const { lowC, highC } = thresholds(raw)
  const alarm = choice(raw.alarm, ['unknown', 'low', 'normal', 'high'], 'alarm')
  if (valueC !== null)
    requireField(alarm === (valueC < lowC ? 'low' : valueC > highC ? 'high' : 'normal'), 'alarm')
  return {
    ...common,
    seq,
    temperature: { status, valueC },
    door: choice(raw.door, ['open', 'closed', 'error'], 'door'),
    lowC,
    highC,
    alarm,
    storage: choice(raw.storage, ['ok', 'error', 'full'], 'storage')
  }
}

type SampleRecord = Extract<ReturnType<typeof parseRecord>, { seq: number }>

function packetChunks(samples: SampleRecord[]) {
  const chunks: SampleRecord[][] = []
  let chunk: SampleRecord[] = []
  let minAt = Number.POSITIVE_INFINITY
  let maxAt = Number.NEGATIVE_INFINITY
  const flush = () => {
    if (!chunk.length) return
    chunks.push(chunk)
    chunk = []
    minAt = Number.POSITIVE_INFINITY
    maxAt = Number.NEGATIVE_INFINITY
  }
  for (const sample of samples) {
    const atMs = sample.atMs
    if (
      chunk.length &&
      atMs !== null &&
      maxAt !== Number.NEGATIVE_INFINITY &&
      Math.max(maxAt, atMs) - Math.min(minAt, atMs) >= 30_000
    )
      flush()
    if (chunk.length === 30) flush()
    chunk.push(sample)
    if (atMs !== null) {
      minAt = Math.min(minAt, atMs)
      maxAt = Math.max(maxAt, atMs)
    }
  }
  flush()
  return chunks
}

// 只供认证后的转发处理调用。设备和运输批次须预先登记。
export async function storeRecords(
  db: D1Database,
  deviceId: string,
  records: unknown[],
  receivedAtMs: number
) {
  requireField(identifier(deviceId) && uint(receivedAtMs) && records.length > 0, 'delivery')
  const parsed = records.map(parseRecord)
  for (const record of parsed) requireField(record.deviceId === deviceId, 'deviceId')

  const packets = new Map<
    string,
    {
      batchId: string
      bootId: string
      volumeId: string
      samples: Extract<ReturnType<typeof parseRecord>, { seq: number }>[]
    }
  >()
  const events = parsed.filter((record) => 'eventSeq' in record)
  for (const record of parsed) {
    if ('eventSeq' in record) continue
    const key = JSON.stringify([record.batchId, record.bootId, record.volumeId])
    const packet = packets.get(key) ?? {
      batchId: record.batchId,
      bootId: record.bootId,
      volumeId: record.volumeId,
      samples: []
    }
    packet.samples.push(record)
    packets.set(key, packet)
  }

  // 一包只占一行。相同内容重试保持首次接收时间；同键异文使整次投递回滚。
  const insertPacket = db.prepare(`INSERT INTO packets(
    device_id,batch_id,boot_id,volume_id,first_seq,last_seq,count,last_valid_seq,
    first_at_ms,last_at_ms,payload,receipt_times,received_at
  ) VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?)
  ON CONFLICT(device_id,batch_id,boot_id,first_seq) DO UPDATE SET payload=NULL
    WHERE packets.payload<>excluded.payload OR packets.volume_id<>excluded.volume_id
       OR packets.last_seq<>excluded.last_seq OR packets.count<>excluded.count
       OR packets.last_valid_seq IS NOT excluded.last_valid_seq`)
  const insertEvent = db.prepare(`INSERT INTO records(payload,received_at) VALUES (?,?)
    ON CONFLICT DO UPDATE SET payload=NULL WHERE records.payload <> excluded.payload`)
  const statements = []
  for (const packet of packets.values()) {
    packet.samples.sort((left, right) => left.seq - right.seq)
    requireField(packet.samples.length >= 1, 'packet.count')
    requireField(
      packet.samples.every(
        (sample, index) => index === 0 || sample.seq > packet.samples[index - 1].seq
      ),
      'packet.sequence'
    )
    for (const samples of packetChunks(packet.samples)) {
      const times = samples
        .map((sample) => sample.atMs)
        .filter((time): time is number => time !== null)
      let lastValidSeq: number | null = null
      for (const sample of samples) {
        if (
          sample.temperature.status === 'valid' &&
          (lastValidSeq === null || sample.seq > lastValidSeq)
        )
          lastValidSeq = sample.seq
      }
      statements.push(
        insertPacket.bind(
          deviceId,
          packet.batchId,
          packet.bootId,
          packet.volumeId,
          samples[0].seq,
          samples[samples.length - 1].seq,
          samples.length,
          lastValidSeq,
          times.length ? Math.min(...times) : null,
          times.length ? Math.max(...times) : null,
          JSON.stringify(samples),
          JSON.stringify(samples.map(() => receivedAtMs)),
          receivedAtMs
        )
      )
    }
  }
  for (const event of events) {
    statements.push(insertEvent.bind(JSON.stringify(event), receivedAtMs))
  }
  await db.batch(statements)
}
