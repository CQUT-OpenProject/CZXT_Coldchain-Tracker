type Reading = {
  atMs: number | null
  bootId: string
  temperature: { status: 'valid'; valueC: number } | { status: 'failed' | 'not_due'; valueC: null }
  lowC: number
  highC: number
}

export type Point = { atMs: number; valueC: number | null }

export function temperatureSeries(samples: Reading[]) {
  const points: Point[] = []
  let previous: (Reading & { atMs: number }) | undefined
  const dated = samples
    .filter((sample): sample is Reading & { atMs: number } => sample.atMs != null)
    .toSorted((a, b) => a.atMs - b.atMs)
  for (const sample of dated) {
    const { atMs, temperature } = sample
    if (temperature.status !== 'valid') continue
    // 标称测温间隔为 3 秒；缺失读数或重启断点之间不连线。
    if (previous && (atMs - previous.atMs > 4500 || previous.bootId !== sample.bootId)) {
      points.push({ atMs: (previous.atMs + atMs) / 2, valueC: null })
    }
    points.push({ atMs, valueC: temperature.valueC })
    previous = sample
  }
  return points
}

export function temperatureStats(rows: Reading[]) {
  const values: number[] = []
  let low = 0,
    high = 0,
    failed = 0
  for (const { temperature, atMs, lowC, highC } of rows) {
    if (atMs == null) continue
    if (temperature.status === 'failed') failed++
    if (temperature.status !== 'valid') continue
    const v = temperature.valueC
    values.push(v)
    if (v < lowC) low++
    if (v > highC) high++
  }
  const count = values.length
  const normal = count - low - high
  return {
    count,
    low,
    normal,
    high,
    failed,
    min: count ? Math.min(...values) : null,
    max: count ? Math.max(...values) : null,
    mean: count ? values.reduce((a, b) => a + b, 0) / count : null
  }
}
