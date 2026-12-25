/*
 * HTTP 查询参数校验、时间窗口解析与防篡改分页游标工具。
 *
 * 分页游标结构：base64url( JSON.stringify(key) + "." + raw_32byte_SHA256([scope, key]) )
 * - key 记录上一页末项的完整排序键，用于 Keyset 分页（避免大 OFFSET 扫描）；
 * - 尾部附加与查询条件（设备、路径、批次、时间范围）绑定的 SHA-256 摘要，
 *   防止客户端把一个查询条件的游标错用到另一个查询条件上。
 */

import { identifier, uint } from './records'

// 解码后游标尾部的固定校验后缀长度：1 字节分隔符 '.' + 32 字节 SHA-256 原始摘要
const CURSOR_DIGEST_SUFFIX_LENGTH = 1 + 32
const utf8 = new TextEncoder()

export const isJsonContentType = (header: string | undefined) =>
  header?.split(';')[0].trim().toLowerCase() === 'application/json'

export class QueryError extends Error {
  constructor(
    readonly code: 'INVALID_QUERY' | 'INVALID_CURSOR' | 'NOT_FOUND',
    message: string
  ) {
    super(message)
  }
}

export function check(condition: unknown, message = '查询参数无效'): asserts condition {
  if (!condition) throw new QueryError('INVALID_QUERY', message)
}

function parseNonNegativeDecimal(value: string | null) {
  check(value !== null && /^[0-9]+$/.test(value) && uint(Number(value)))
  return Number(value)
}

// 解析 URL 查询参数并强制白名单检查：拒绝未知参数和重复参数。
export function query(url: string, allowed: string[]) {
  const params = new URL(url).searchParams
  const seen = new Set<string>()
  for (const key of params.keys()) {
    check(allowed.includes(key) && !seen.has(key))
    seen.add(key)
  }
  return params
}

type CursorKey = [number | null, string, number | null]

// 将排序键和查询上下文摘要编码为 URL 安全的 Base64 游标字符串。
async function encodeCursor(scope: unknown[], key: CursorKey) {
  const digest = await crypto.subtle.digest('SHA-256', utf8.encode(JSON.stringify([scope, key])))
  const digestBinary = String.fromCharCode(...new Uint8Array(digest))
  return btoa(JSON.stringify(key) + '.' + digestBinary)
    .replaceAll('+', '-')
    .replaceAll('/', '_')
    .replace(/=+$/, '')
}

// 解析并校验分页参数 limit（1..200）和可选 cursor，确保游标与当前查询范围一致。
export async function pagination(params: URLSearchParams, scope: unknown[]) {
  const limit = parseNonNegativeDecimal(params.get('limit') ?? '50')
  check(limit >= 1 && limit <= 200)

  const cursor = params.get('cursor')
  const isBatchesQuery = scope[1] === 'batches'
  const after = cursor === null ? undefined : decodeCursor(cursor, isBatchesQuery)
  if (cursor !== null && (!after || (await encodeCursor(scope, after)) !== cursor)) {
    throw new QueryError('INVALID_CURSOR', '游标与查询不匹配')
  }

  return {
    limit,
    after,
    next: (key: CursorKey) => encodeCursor(scope, key)
  }
}

// 还原游标前半段的 JSON 排序键，并核对字段类型是否符合批次或记录分页格式。
function decodeCursor(cursor: string, isBatches: boolean): CursorKey | undefined {
  if (!/^[A-Za-z0-9_-]{1,512}$/.test(cursor)) return

  let parsedKey: unknown
  try {
    const decoded = atob(cursor.replaceAll('-', '+').replaceAll('_', '/'))
    parsedKey = JSON.parse(decoded.slice(0, -CURSOR_DIGEST_SUFFIX_LENGTH))
  } catch (error) {
    if (
      error instanceof SyntaxError ||
      (error instanceof DOMException && error.name === 'InvalidCharacterError')
    ) {
      return
    }
    throw error
  }

  if (!Array.isArray(parsedKey) || parsedKey.length !== 3 || !identifier(parsedKey[1])) return
  const [time, id, seq] = parsedKey

  if (isBatches) {
    if ((time === null || uint(time)) && seq === null) return [time, id, seq]
    return
  }
  if (uint(time) && uint(seq)) return [time, id, seq]
}

// 解析左闭右开时间窗口查询参数 [fromMs, toMs) 及 batchId。
export function timeRange(url: string, paged = false) {
  const allowedParams = paged
    ? ['batchId', 'fromMs', 'toMs', 'limit', 'cursor']
    : ['batchId', 'fromMs', 'toMs']
  const params = query(url, allowedParams)

  const batch = params.get('batchId')
  check(identifier(batch))
  const from = parseNonNegativeDecimal(params.get('fromMs'))
  const to = parseNonNegativeDecimal(params.get('toMs'))
  check(from < to, 'fromMs 必须小于 toMs')

  return { params, batch, from, to }
}
