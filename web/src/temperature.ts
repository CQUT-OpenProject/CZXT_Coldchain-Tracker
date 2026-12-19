type Reading = {
  atMs: number | null
  bootId: string
  temperature: { status: string; valueC: number | null }
  lowC: number
  highC: number
}

export type Point = { atMs: number; valueC: number | null }

export function temperatureSeries(samples: Reading[]) {
  const points: Point[] = []
  let previous: Reading | undefined
  for (const sample of samples.toSorted((a, b) => (a.atMs ?? 0) - (b.atMs ?? 0))) {
    const { atMs, temperature } = sample
    if (atMs == null || temperature.status !== 'valid' || temperature.valueC == null) continue
    // Nominal readings are three seconds apart. Don't bridge a missed reading or restart.
    if (
      previous?.atMs != null &&
      (atMs - previous.atMs > 4500 || previous.bootId !== sample.bootId)
    ) {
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
    const v = temperature.valueC
    if (temperature.status !== 'valid' || v == null) continue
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
