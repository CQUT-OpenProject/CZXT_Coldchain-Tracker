import { expect, test } from 'vite-plus/test'
import { temperatureSeries, temperatureStats } from '../web/src/temperature'

const sample = (atMs: number, valueC: number, bootId = 'a') => ({
  atMs,
  bootId,
  lowC: 2,
  highC: 8,
  temperature: { status: 'valid' as const, valueC }
})

test('按真实时间升序绘图，跨缺测和重启断线，不修改列表顺序', () => {
  const rows = [sample(15000, 5, 'b'), sample(12000, 4), sample(3000, 3), sample(0, 2)]
  expect(temperatureSeries(rows).map((p) => p.valueC)).toEqual([2, 3, null, 4, null, 5])
  expect(rows[0].atMs).toBe(15000)
})

test('按每条记录的阈值统计，边界计为合规，未到采样时刻不算失败', () => {
  const rows = [1, 2, 8, 9].map((v, i) => sample(i * 3000, v))
  rows.push({ ...sample(12000, 9), highC: 10 })
  const missing = (status: 'failed' | 'not_due') => ({
    ...sample(15000, 0),
    temperature: { status, valueC: null }
  })
  expect(temperatureStats([...rows, missing('failed'), missing('not_due')])).toEqual({
    count: 5,
    low: 1,
    normal: 3,
    high: 1,
    failed: 1,
    min: 1,
    max: 9,
    mean: 5.8
  })
  expect(temperatureStats([]).mean).toBeNull()
})
