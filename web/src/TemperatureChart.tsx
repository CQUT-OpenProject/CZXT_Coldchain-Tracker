import {
  CartesianGrid,
  Line,
  LineChart,
  ResponsiveContainer,
  Tooltip,
  XAxis,
  YAxis
} from 'recharts'

import type { Point } from './temperature'

const timeFormat = new Intl.DateTimeFormat('zh-CN', {
  hour: '2-digit',
  minute: '2-digit',
  second: '2-digit',
  hourCycle: 'h23'
})
const dateFormat = new Intl.DateTimeFormat('zh-CN', { month: '2-digit', day: '2-digit' })

function TimeTick({
  x = 0,
  y = 0,
  payload,
  dark
}: {
  x?: number
  y?: number
  payload?: { value: number }
  dark: boolean
}) {
  if (!payload) return null
  const time = timeFormat.format(payload.value)
  const date = dateFormat.format(payload.value)
  const primary = dark ? '#b8bec9' : '#4a5360'
  const secondary = dark ? '#8d95a3' : '#5f6875'
  return (
    <text x={x} y={y} textAnchor="middle" fontSize={11} fill={primary}>
      <tspan x={x} dy={12}>
        {time}
      </tspan>
      {time && (
        <tspan x={x} dy={15} fill={secondary}>
          {date}
        </tspan>
      )}
    </text>
  )
}

export default function TemperatureChart({
  data,
  startMs,
  endMs,
  dark = false
}: {
  data: Point[]
  startMs: number
  endMs: number
  dark?: boolean
}) {
  // 按 0.1 度整数计算刻度，避免四舍五入后相邻标签重复。
  const tenths = data.flatMap(({ valueC }) => (valueC == null ? [] : [Math.round(valueC * 10)]))
  const min = tenths.length ? Math.min(...tenths) : 0
  const max = tenths.length ? Math.max(...tenths) : 0
  const step = Math.max(1, Math.ceil((max - min) / 4))
  const start = Math.floor((min + max) / 2) - 2 * step
  const ticks = Array.from({ length: 5 }, (_, i) => (start + i * step) / 10)

  const lineColor = dark ? '#0a84ff' : '#007aff'
  const gridColor = dark ? '#38383a' : '#e5e5ea'
  const tickColor = dark ? '#a1a9b5' : '#596372'
  const tooltipBg = dark ? '#2c2c2e' : '#ffffff'
  const tooltipBorder = dark ? '#48484a' : '#d1d1d6'
  const tooltipText = dark ? '#f5f5f7' : '#1c1c1e'
  const dotStroke = dark ? '#1c1c1e' : '#ffffff'

  const summary = tenths.length
    ? `温度趋势图，共 ${tenths.length} 个有效读数，范围 ${(min / 10).toFixed(1)} 至 ${(max / 10).toFixed(1)} 摄氏度`
    : '温度趋势图，暂无有效读数'

  return (
    <div className="chart-frame" role="group" aria-label={summary}>
      <ResponsiveContainer width="100%" height={286}>
        <LineChart
          accessibilityLayer
          data={data}
          margin={{ top: 10, right: 20, bottom: 4, left: 4 }}
        >
          <CartesianGrid vertical={false} stroke={gridColor} />
          <XAxis
            dataKey="atMs"
            type="number"
            scale="time"
            domain={[startMs, endMs]}
            ticks={Array.from({ length: 7 }, (_, i) => startMs + (i * (endMs - startMs)) / 6)}
            interval="preserveStartEnd"
            tickLine={false}
            axisLine={false}
            height={46}
            minTickGap={24}
            tickFormatter={(value: number) => timeFormat.format(value)}
            tick={<TimeTick dark={dark} />}
          />
          <YAxis
            domain={[ticks[0], ticks[4]]}
            ticks={ticks}
            tickFormatter={(value: number) => value.toFixed(1)}
            tickLine={false}
            axisLine={false}
            tick={{ fill: tickColor, fontSize: 11 }}
            unit="°C"
            width={56}
          />
          <Tooltip
            labelFormatter={(value) =>
              dateFormat.format(Number(value)) + ' ' + timeFormat.format(Number(value))
            }
            contentStyle={{
              backgroundColor: tooltipBg,
              border: `1px solid ${tooltipBorder}`,
              borderRadius: 10,
              color: tooltipText,
              boxShadow: dark ? '0 8px 24px rgb(0 0 0 / 45%)' : '0 6px 20px rgb(0 0 0 / 8%)',
              fontSize: 12
            }}
            labelStyle={{ color: tickColor, marginBottom: 4 }}
            itemStyle={{ color: tooltipText }}
            formatter={(value) => [`${Number(value).toFixed(1)} °C`, '温度']}
          />
          <Line
            type="linear"
            isAnimationActive={false}
            dataKey="valueC"
            name="温度"
            stroke={lineColor}
            strokeWidth={2.25}
            dot={{ r: 1.8, strokeWidth: 0, fill: lineColor }}
            activeDot={{ r: 4.5, fill: lineColor, stroke: dotStroke, strokeWidth: 2 }}
          />
        </LineChart>
      </ResponsiveContainer>
    </div>
  )
}
