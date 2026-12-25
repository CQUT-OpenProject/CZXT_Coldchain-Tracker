/*
 * 华为云 IoTDA HTTPS 回调入口（POST /iotda/messages）。
 *
 * 职责：
 * 1. 验证请求体上限（64 KiB）、Content-Type 与 IoTDA 回调 SHA-256 签名；
 * 2. 解析设备消息信封，分发三类载荷：
 *    - {"state": ...}   -> 设备在线心跳与批次版本对账（reconcile）
 *    - {"sealed": [...]} -> 持久化整卷入库，事务成功后下行返回 CC1-<SHA-256> 确认回执
 *    - {"records": [...]} -> 诊断批量采样或即时事件入库
 */

import { Hono } from 'hono'
import { bodyLimit } from 'hono/body-limit'
import { reconcile } from './management'
import { isJsonContentType } from './query'
import { identifier, isObject, parseRecord, storeRecords, InvalidRecord } from './records'
import { decodeVolume, sendMessage, type Downlink } from './volume'

type Bindings = Env & Downlink & { IOTDA_PUSH_TOKEN?: string }

const push = new Hono<{ Bindings: Bindings }>()
const encoder = new TextEncoder()

// 允许的最大时钟偏差与重放窗口：±5 分钟
const MAX_CLOCK_SKEW_MS = 300_000

// 按华为云 IoTDA 回调鉴权规范校验签名：SHA-256(sort([token, timestamp, nonce]).join(''))。
export async function authenticate(headers: Headers, token: string, now: number) {
  const timestamp = headers.get('timestamp') ?? ''
  const nonce = headers.get('nonce') ?? ''
  const signature = headers.get('signature') ?? ''

  if (
    !/^[0-9]{13}$/.test(timestamp) ||
    Math.abs(now - Number(timestamp)) > MAX_CLOCK_SKEW_MS ||
    !/^[a-zA-Z0-9_-]{1,128}$/.test(nonce) ||
    !/^[a-f0-9]{64}$/.test(signature)
  ) {
    return false
  }

  const input = [token, timestamp, nonce].sort().join('')
  const expectedHash = new Uint8Array(await crypto.subtle.digest('SHA-256', encoder.encode(input)))

  // 使用常量时间逐字节异或比对，避免通过比较耗时推测签名内容
  let diff = 0
  for (let i = 0; i < expectedHash.length; i++) {
    const actualByte = Number.parseInt(signature.slice(i * 2, i * 2 + 2), 16)
    diff |= expectedHash[i] ^ actualByte
  }
  return diff === 0
}

// 解析并校验 IoTDA device.message report 推送体，核对主题与设备标识一致。
async function parseDelivery(value: unknown) {
  if (
    !isObject(value) ||
    value.resource !== 'device.message' ||
    value.event !== 'report' ||
    !isObject(value.notify_data)
  ) {
    return undefined
  }

  const { header, body } = value.notify_data
  if (!isObject(header) || !identifier(header.device_id) || !isObject(body)) return undefined

  const device = header.device_id
  if (body.topic !== '$oc/devices/' + device + '/sys/messages/up') return undefined

  const content: unknown =
    typeof body.content === 'string' ? JSON.parse(body.content) : body.content
  // 业务载荷只允许恰好包含 state / sealed / records 三者之一
  if (!isObject(content) || Object.keys(content).length !== 1) return undefined

  if ('state' in content) {
    return { device, state: content.state }
  }
  if ('sealed' in content) {
    return { device, ...(await decodeVolume(content.sealed)) }
  }
  if (
    !Array.isArray(content.records) ||
    content.records.length < 1 ||
    content.records.length > 40
  ) {
    return undefined
  }
  return { device, records: content.records.map(parseRecord), receipt: undefined }
}

push.post('/', bodyLimit({ maxSize: 65536, onError: (c) => c.body(null, 413) }), async (c) => {
  const now = Date.now()
  const token = c.env.IOTDA_PUSH_TOKEN
  if (!token || !/^[a-zA-Z0-9]{32}$/.test(token)) return c.body(null, 503)
  if (!(await authenticate(c.req.raw.headers, token, now))) return c.body(null, 401)
  if (!isJsonContentType(c.req.header('content-type'))) {
    return c.body(null, 415)
  }

  let data
  try {
    data = await parseDelivery(await c.req.json<unknown>())
  } catch (error) {
    if (error instanceof SyntaxError || error instanceof InvalidRecord) return c.body(null, 400)
    throw error
  }
  if (!data) return c.body(null, 400)

  try {
    if ('state' in data) {
      await reconcile(c.env.DB, data.device, data.state, now)
      return c.body(null, 200)
    }
    await storeRecords(c.env.DB, data.device, data.records, now)
  } catch (error) {
    if (error instanceof InvalidRecord) return c.body(null, 400)
    throw error
  }

  // 只有在 D1 事务完全提交成功后，才下发整卷确认回执；下发失败返回 503 促使重投
  if (data.receipt && !(await sendMessage(c.env, data.device, { message: data.receipt }, now))) {
    return c.body(null, 503)
  }
  return c.body(null, 200)
})

export default push
