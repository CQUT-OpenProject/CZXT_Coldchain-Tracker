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
  payload
}: {
  x?: number
  y?: number
  payload?: { value: number }
}) {
  if (!payload) return null
  const time = timeFormat.format(payload.value)
  const date = dateFormat.format(payload.value)
  return (
    <text x={x} y={y} textAnchor="middle" fontSize={10} fill="#526785">
      <tspan x={x} dy={10}>
        {time}
      </tspan>
      {time && (
        <tspan x={x} dy={14} fill="#7586a1">
          {date}
        </tspan>
      )}
    </text>
  )
}

export default function TemperatureChart({
  data,
  startMs,
  endMs
}: {
  data: Point[]
  startMs: number
  endMs: number
}) {
  // Calculate in tenths so adjacent tick labels stay distinct after rounding.
  const tenths = data.flatMap(({ valueC }) => (valueC == null ? [] : [Math.round(valueC * 10)]))
  const min = tenths.length ? Math.min(...tenths) : 0
  const max = tenths.length ? Math.max(...tenths) : 0
  const step = Math.max(1, Math.ceil((max - min) / 4))
  const start = Math.floor((min + max) / 2) - 2 * step
  const ticks = Array.from({ length: 5 }, (_, i) => (start + i * step) / 10)

  return (
    <div className="chart-frame">
      <ResponsiveContainer width="100%" height={286}>
        <LineChart data={data} margin={{ top: 10, right: 28, bottom: 2, left: 0 }}>
          <CartesianGrid vertical={false} stroke="#eceef2" />
          <XAxis
            dataKey="atMs"
            type="number"
            scale="time"
            domain={[startMs, endMs]}
            ticks={Array.from({ length: 7 }, (_, i) => startMs + (i * (endMs - startMs)) / 6)}
            interval="preserveStartEnd"
            tickLine={false}
            axisLine={false}
            height={42}
            minTickGap={18}
            tickFormatter={(value: number) => timeFormat.format(value)}
            tick={<TimeTick />}
          />
          <YAxis
            domain={[ticks[0], ticks[4]]}
            ticks={ticks}
            tickFormatter={(value: number) => value.toFixed(1)}
            tickLine={false}
            axisLine={false}
            tick={{ fill: '#878d97', fontSize: 10 }}
            unit="°"
            width={54}
          />
          <Tooltip
            labelFormatter={(value) =>
              dateFormat.format(Number(value)) + ' ' + timeFormat.format(Number(value))
            }
            contentStyle={{
              border: '1px solid #e6e9ed',
              borderRadius: 10,
              boxShadow: '0 6px 20px #13233c14',
              fontSize: 11
            }}
            formatter={(value) => [`${Number(value).toFixed(1)} °C`, '温度']}
          />
          <Line
            type="linear"
            isAnimationActive={false}
            dataKey="valueC"
            name="温度"
            stroke="#2563eb"
            strokeWidth={2.5}
            dot={{ r: 1.6, strokeWidth: 0, fill: '#2563eb' }}
            activeDot={{ r: 4, fill: '#2563eb', stroke: '#fff', strokeWidth: 2 }}
          />
        </LineChart>
      </ResponsiveContainer>
    </div>
  )
}
