/*
 * 持久化整卷（sealed）校验回执计算与华为云 IoTDA 下行消息签名发送模块。
 *
 * 整卷确认闭环：
 * 1. 设备上报 {"sealed": ["<原始 JSON 行>", ...]}；
 * 2. decodeVolume 校验每条记录并保证同卷标识一致、序号无重，然后按数组原序以 '\n' 拼接
 *    原始文本（保留设备发来的小数尾零），计算 `CC1-<SHA-256>` 作为整卷入库回执；
 * 3. 待 D1 事务提交成功后，sendMessage 通过华为云 IoTDA 应用侧 API 签名下发该回执，
 *    设备核对回执一致后才允许回收 Flash 中的对应日志卷。
 */

import { InvalidRecord, parseRecord } from './records'

export type Downlink = Partial<
  Record<
    'IOTDA_API_ENDPOINT' | 'IOTDA_PROJECT_ID' | 'IOTDA_ACCESS_KEY' | 'IOTDA_SECRET_KEY',
    string
  >
>

const utf8 = new TextEncoder()

function toHex(data: ArrayBuffer) {
  return Array.from(new Uint8Array(data), (b) => b.toString(16).padStart(2, '0')).join('')
}

async function sha256Hex(value: string) {
  return toHex(await crypto.subtle.digest('SHA-256', utf8.encode(value)))
}

async function hmacSha256(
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

// 解码并校验设备上传的整卷数组，返回规范化记录列表与 `CC1-<SHA-256>` 回执摘要。
export async function decodeVolume(lines: unknown) {
  if (!Array.isArray(lines) || lines.length === 0 || lines.length > 40) {
    throw new InvalidRecord('volume size')
  }

  const seenKeys = new Set<string>()
  let volumeIdentity: string | undefined

  const records = lines.map((line: unknown) => {
    if (typeof line !== 'string' || line.length > 768 || /[\r\n]/.test(line)) {
      throw new InvalidRecord('volume line')
    }
    const record = parseRecord(JSON.parse(line))

    // 同卷内所有记录必须属于同一 (deviceId, batchId, bootId, volumeId) 且序号不重复
    const identity = [record.deviceId, record.batchId, record.bootId, record.volumeId].join('/')
    volumeIdentity ??= identity
    const seqKey = 'seq' in record ? 's' + record.seq : 'e' + record.eventSeq
    if (volumeIdentity !== identity || seenKeys.has(seqKey)) {
      throw new InvalidRecord('volume identity')
    }
    seenKeys.add(seqKey)
    return record
  })

  // 用原始 JSON 字符串原文拼接计算 SHA-256，与设备端 mqtt_seal 中的哈希输入逐字节一致
  const receipt = 'CC1-' + (await sha256Hex(lines.join('\n')))
  return { records, receipt }
}

// 按华为云规范生成 Authorization 请求头：
// - 标准地域接入域名（*.iotda-app.<region>.myhuaweicloud.com）使用 V11-HMAC-SHA256 派生密钥签名；
// - 其他域名回退为通用 SDK-HMAC-SHA256 签名。
async function deriveAuthorization(
  ak: string,
  sk: string,
  host: string,
  date: string,
  signedHeaders: string,
  canonicalRequest: string
) {
  const canonicalHash = await sha256Hex(canonicalRequest)
  const region = /\.iotda-app\.([a-z0-9-]+)\.myhuaweicloud\.com$/.exec(host)?.[1]

  if (!region) {
    const stringToSign = ['SDK-HMAC-SHA256', date, canonicalHash].join('\n')
    const signature = toHex(await hmacSha256(utf8.encode(sk), stringToSign))
    return (
      'SDK-HMAC-SHA256 Access=' +
      ak +
      ', SignedHeaders=' +
      signedHeaders +
      ', Signature=' +
      signature
    )
  }

  // V11 派生密钥流程：HMAC(AK, SK) -> HKDF 单块扩展 (info || 0x01) -> 十六进制派生密钥
  const info = date.slice(0, 8) + '/' + region + '/iotda'
  const prk = await hmacSha256(utf8.encode(ak), utf8.encode(sk))
  const infoBytes = utf8.encode(info)
  const expandInput = new Uint8Array(infoBytes.length + 1)
  expandInput.set(infoBytes)
  expandInput[infoBytes.length] = 0x01
  const derivedKeyHex = toHex(await hmacSha256(prk, expandInput))

  const stringToSign = ['V11-HMAC-SHA256', date, info, canonicalHash].join('\n')
  const signature = toHex(await hmacSha256(utf8.encode(derivedKeyHex), stringToSign))
  return (
    'V11-HMAC-SHA256 Credential=' +
    ak +
    '/' +
    info +
    ', SignedHeaders=' +
    signedHeaders +
    ', Signature=' +
    signature
  )
}

// 调用华为云 IoTDA v5 设备消息下发接口（用于下发 CC1 整卷回执和 B1 批次控制指令）。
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
  ) {
    return false
  }

  const host = new URL(endpoint).host
  const path = '/v5/iot/' + project + '/devices/' + device + '/messages'
  const body = JSON.stringify(payload)
  const sdkDate = new Date(now).toISOString().replace(/[:-]|\.\d{3}/g, '')
  const signedHeaders = 'content-type;host;x-sdk-date'
  const canonicalRequest = [
    'POST',
    path + '/',
    '',
    'content-type:application/json',
    'host:' + host,
    'x-sdk-date:' + sdkDate,
    '',
    signedHeaders,
    await sha256Hex(body)
  ].join('\n')

  const authorization = await deriveAuthorization(
    ak,
    sk,
    host,
    sdkDate,
    signedHeaders,
    canonicalRequest
  )

  // 实时控制指令（ttl === 0）超时缩短至 5 秒，整卷回执放宽至 10 秒；禁止自动重定向防凭据外泄
  const timeoutMs = payload.ttl === 0 ? 5000 : 10000
  const response = await fetch('https://' + host + path, {
    method: 'POST',
    redirect: 'manual',
    signal: AbortSignal.timeout(timeoutMs),
    headers: {
      'Content-Type': 'application/json',
      'X-Sdk-Date': sdkDate,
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
