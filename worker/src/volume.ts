import { InvalidRecord, parseRecord } from './records'

export type Downlink = Partial<
  Record<
    'IOTDA_API_ENDPOINT' | 'IOTDA_PROJECT_ID' | 'IOTDA_ACCESS_KEY' | 'IOTDA_SECRET_KEY',
    string
  >
>
const utf8 = new TextEncoder()
function hex(data: ArrayBuffer) {
  return Array.from(new Uint8Array(data), (b) => b.toString(16).padStart(2, '0')).join('')
}
async function sha(value: string) {
  return hex(await crypto.subtle.digest('SHA-256', utf8.encode(value)))
}

// 每个封存卷对应一次原子 D1 写入，保留原始小数书写形式。
export async function decodeVolume(lines: unknown) {
  if (!Array.isArray(lines) || !lines.length || lines.length > 40)
    throw new InvalidRecord('volume size')
  const seen = new Set<string>()
  let identity: string | undefined
  const records = lines.map((line: unknown) => {
    if (typeof line !== 'string' || line.length > 768 || /[\r\n]/.test(line))
      throw new InvalidRecord('volume line')
    const record = parseRecord(JSON.parse(line))
    const key = [record.deviceId, record.batchId, record.bootId, record.volumeId].join('/')
    identity ??= key
    const seq = 'seq' in record ? 's' + record.seq : 'e' + record.eventSeq
    if (identity !== key || seen.has(seq)) throw new InvalidRecord('volume identity')
    seen.add(seq)
    return record
  })
  return { records, receipt: 'CC1-' + (await sha(lines.join('\n'))) }
}

async function hmac(
  key: ArrayBuffer | Uint8Array<ArrayBuffer>,
  value: string | Uint8Array<ArrayBuffer>
) {
  const cryptoKey = await crypto.subtle.importKey(
    'raw',
    key,
    { name: 'HMAC', hash: 'SHA-256' },
    false,
    ['sign']
  )
  return crypto.subtle.sign(
    'HMAC',
    cryptoKey,
    typeof value === 'string' ? utf8.encode(value) : value
  )
}

async function deriveAuthorization(
  ak: string,
  sk: string,
  host: string,
  date: string,
  signed: string,
  canonical: string
) {
  const canonicalHash = await sha(canonical)
  const region = /\.iotda-app\.([a-z0-9-]+)\.myhuaweicloud\.com$/.exec(host)?.[1]
  if (!region) {
    const signature = hex(
      await hmac(utf8.encode(sk), ['SDK-HMAC-SHA256', date, canonicalHash].join('\n'))
    )
    return 'SDK-HMAC-SHA256 Access=' + ak + ', SignedHeaders=' + signed + ', Signature=' + signature
  }
  const info = date.slice(0, 8) + '/' + region + '/iotda'
  const tmpKey = await hmac(utf8.encode(ak), utf8.encode(sk))
  const infoBytes = utf8.encode(info)
  const expand = new Uint8Array(infoBytes.length + 1)
  expand.set(infoBytes)
  expand[infoBytes.length] = 0x01
  const derKeyHex = hex(await hmac(tmpKey, expand))
  const signature = hex(
    await hmac(utf8.encode(derKeyHex), ['V11-HMAC-SHA256', date, info, canonicalHash].join('\n'))
  )
  return (
    'V11-HMAC-SHA256 Credential=' +
    ak +
    '/' +
    info +
    ', SignedHeaders=' +
    signed +
    ', Signature=' +
    signature
  )
}

export async function sendMessage(
  env: Downlink,
  device: string,
  payload: { message: string; ttl?: 0 },
  now: number
) {
  const {
    IOTDA_API_ENDPOINT: endpoint,
    IOTDA_PROJECT_ID: project,
    IOTDA_ACCESS_KEY: ak,
    IOTDA_SECRET_KEY: sk
  } = env
  if (
    !endpoint ||
    !project ||
    !ak ||
    !sk ||
    !/^https:\/\/[a-z0-9.-]+\.myhuaweicloud\.com\/?$/.test(endpoint) ||
    !/^\w{32}$/.test(project)
  )
    return false
  const host = new URL(endpoint).host
  const path = '/v5/iot/' + project + '/devices/' + device + '/messages'
  const body = JSON.stringify(payload)
  const date = new Date(now).toISOString().replace(/[:-]|\.\d{3}/g, '')
  const signed = 'content-type;host;x-sdk-date'
  const canonical = [
    'POST',
    path + '/',
    '',
    'content-type:application/json',
    'host:' + host,
    'x-sdk-date:' + date,
    '',
    signed,
    await sha(body)
  ].join('\n')
  const authorization = await deriveAuthorization(ak, sk, host, date, signed, canonical)
  const response = await fetch('https://' + host + path, {
    method: 'POST',
    redirect: 'manual',
    signal: AbortSignal.timeout(payload.ttl === 0 ? 5000 : 10000),
    headers: {
      'Content-Type': 'application/json',
      'X-Sdk-Date': date,
      Authorization: authorization
    },
    body
  }).catch((error: unknown) => {
    if (!(error instanceof DOMException && error.name === 'TimeoutError')) throw error
    console.warn('IoTDA 下行请求超时，设备接收状态未知')
    return null
  })
  if (!response) return false
  await response.body?.cancel()
  return response.ok
}
