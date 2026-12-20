import { identifier, uint } from './records'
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

function decimal(value: string | null) {
  check(value !== null && /^[0-9]+$/.test(value) && uint(Number(value)))
  return Number(value)
}

export function query(url: string, allowed: string[]) {
  const params = new URL(url).searchParams
  const seen = new Set<string>()
  for (const key of params.keys()) {
    check(allowed.includes(key) && !seen.has(key))
    seen.add(key)
  }
  return params
}

type Key = [number | null, string, number | null]
async function cursorFor(scope: unknown[], key: Key) {
  const digest = await crypto.subtle.digest(
    'SHA-256',
    new TextEncoder().encode(JSON.stringify([scope, key]))
  )
  return btoa(JSON.stringify(key) + '.' + String.fromCharCode(...new Uint8Array(digest)))
    .replaceAll('+', '-')
    .replaceAll('/', '_')
    .replace(/=+$/, '')
}

export async function pagination(params: URLSearchParams, scope: unknown[]) {
  const limit = decimal(params.get('limit') ?? '50')
  check(limit >= 1 && limit <= 200)
  const cursor = params.get('cursor')
  const after = cursor === null ? undefined : decodeCursor(cursor, scope[1] === 'batches')
  if (cursor !== null && (!after || (await cursorFor(scope, after)) !== cursor))
    throw new QueryError('INVALID_CURSOR', '游标与查询不匹配')
  return { limit, after, next: (key: Key) => cursorFor(scope, key) }
}

function decodeCursor(cursor: string, batches: boolean): Key | undefined {
  if (!/^[A-Za-z0-9_-]{1,512}$/.test(cursor)) return
  let key: unknown
  try {
    const decoded = atob(cursor.replaceAll('-', '+').replaceAll('_', '/'))
    key = JSON.parse(decoded.slice(0, -33))
  } catch (error) {
    if (
      error instanceof SyntaxError ||
      (error instanceof DOMException && error.name === 'InvalidCharacterError')
    )
      return
    throw error
  }
  if (!Array.isArray(key) || key.length !== 3 || !identifier(key[1])) return
  const [time, id, seq] = key
  if (batches ? (time === null || uint(time)) && seq === null : uint(time) && uint(seq))
    return [time, id, seq]
}

export function timeRange(url: string, paged = false) {
  const params = query(
    url,
    paged ? ['batchId', 'fromMs', 'toMs', 'limit', 'cursor'] : ['batchId', 'fromMs', 'toMs']
  )
  const batch = params.get('batchId')
  check(identifier(batch))
  const from = decimal(params.get('fromMs'))
  const to = decimal(params.get('toMs'))
  check(from < to, 'fromMs 必须小于 toMs')
  return { params, batch, from, to }
}
