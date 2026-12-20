import { reconcile } from './management'
import { Hono } from 'hono'
import { bodyLimit } from 'hono/body-limit'
import { identifier, isObject, parseRecord, storeRecords, InvalidRecord } from './records'

import { decodeVolume, sendMessage, type Downlink } from './volume'
type Bindings = Env & Downlink & { IOTDA_PUSH_TOKEN?: string }
const push = new Hono<{ Bindings: Bindings }>()
const encoder = new TextEncoder()

export async function authenticate(headers: Headers, token: string, now: number) {
  const timestamp = headers.get('timestamp') ?? ''
  const nonce = headers.get('nonce') ?? ''
  const signature = headers.get('signature') ?? ''
  if (
    !/^[0-9]{13}$/.test(timestamp) ||
    Math.abs(now - Number(timestamp)) > 300000 ||
    !/^[a-zA-Z0-9_-]{1,128}$/.test(nonce) ||
    !/^[a-f0-9]{64}$/.test(signature)
  )
    return false
  const input = [token, timestamp, nonce].sort().join('')
  const hash = new Uint8Array(await crypto.subtle.digest('SHA-256', encoder.encode(input)))
  let diff = 0
  for (let i = 0; i < hash.length; i++)
    diff |= hash[i] ^ Number.parseInt(signature.slice(i * 2, i * 2 + 2), 16)
  return diff === 0
}

async function delivery(value: unknown) {
  if (
    !isObject(value) ||
    value.resource !== 'device.message' ||
    value.event !== 'report' ||
    !isObject(value.notify_data)
  )
    return
  const { header, body } = value.notify_data
  if (!isObject(header) || !identifier(header.device_id) || !isObject(body)) return
  const device = header.device_id
  if (body.topic !== '$oc/devices/' + device + '/sys/messages/up') return
  const content: unknown =
    typeof body.content === 'string' ? JSON.parse(body.content) : body.content
  if (!isObject(content) || Object.keys(content).length !== 1) return
  if ('state' in content) return { device, state: content.state }
  if ('sealed' in content) {
    return { device, ...(await decodeVolume(content.sealed)) }
  }
  if (!Array.isArray(content.records) || content.records.length < 1 || content.records.length > 40)
    return
  return { device, records: content.records.map(parseRecord), receipt: undefined }
}

push.post('/', bodyLimit({ maxSize: 65536, onError: (c) => c.body(null, 413) }), async (c) => {
  const now = Date.now()
  const token = c.env.IOTDA_PUSH_TOKEN
  if (!token || !/^[a-zA-Z0-9]{32}$/.test(token)) return c.body(null, 503)
  if (!(await authenticate(c.req.raw.headers, token, now))) return c.body(null, 401)
  if (c.req.header('content-type')?.split(';')[0].trim().toLowerCase() !== 'application/json')
    return c.body(null, 415)
  let data
  try {
    data = await delivery(await c.req.json<unknown>())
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
  if (data.receipt && !(await sendMessage(c.env, data.device, { message: data.receipt }, now)))
    return c.body(null, 503)
  return c.body(null, 200)
})
export default push
