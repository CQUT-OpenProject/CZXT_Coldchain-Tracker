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

function object(value: unknown): Record<string, unknown> {
  requireField(value && typeof value === 'object' && !Array.isArray(value), 'object')
  return value as Record<string, unknown>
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
  requireField(Object.keys(raw).length === 14 && uint(seq), 'seq')
  const temp = object(raw.temperature)
  const status = choice(temp.status, ['valid', 'failed', 'not_due'], 'temperature.status')
  const valueC = status === 'valid' ? finite(temp.valueC, 'temperature.valueC') : null
  requireField(Object.keys(temp).length === 2 && temp.valueC === valueC, 'temperature')
  const pos = object(raw.position)
  const lat = finite(pos.lat, 'lat')
  const lon = finite(pos.lon, 'lon')
  requireField(
    Object.keys(pos).length === 3 &&
      pos.source === 'simulated' &&
      Math.abs(lat) <= 90 &&
      Math.abs(lon) <= 180,
    'position'
  )
  const { lowC, highC } = thresholds(raw)
  const alarm = choice(raw.alarm, ['unknown', 'low', 'normal', 'high'], 'alarm')
  if (valueC !== null)
    requireField(alarm === (valueC < lowC ? 'low' : valueC > highC ? 'high' : 'normal'), 'alarm')
  return {
    ...common,
    seq,
    temperature: { status, valueC },
    door: choice(raw.door, ['open', 'closed', 'error'], 'door'),
    position: { source: pos.source, lat, lon },
    lowC,
    highC,
    alarm,
    storage: choice(raw.storage, ['ok', 'error', 'full'], 'storage')
  }
}

// 只供认证后的转发处理调用。设备和运输批次须预先登记。
export async function storeRecords(
  db: D1Database,
  deviceId: string,
  records: unknown[],
  receivedAtMs: number
) {
  requireField(identifier(deviceId) && uint(receivedAtMs) && records.length > 0, 'delivery')
  // 同键同内容跳过，不同内容触发 NOT NULL 约束，整个投递事务回滚。
  const insert = db.prepare(`INSERT INTO records(payload,received_at) VALUES (?,?)
    ON CONFLICT DO UPDATE SET payload=NULL WHERE records.payload <> excluded.payload`)
  const statements = records.map((value) => {
    const record = parseRecord(value)
    requireField(record.deviceId === deviceId, 'deviceId')
    return insert.bind(JSON.stringify(record), receivedAtMs)
  })
  await db.batch(statements)
}
