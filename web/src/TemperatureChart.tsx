/*
 * 温度趋势折线图组件（Recharts）：
 * - 纵轴右置（Trailing），使绘图区前缘与卡片标题、摘要严格左对齐；
 * - 叠加动态 lowC–highC 医药冷链合规安全温区带与上下限虚线参考线；
 * - 纵轴按 0.1 ℃ 定点整数计算 5 档等距刻度，兼顾阈值参照与细微波动，杜绝重复标签；
 * - 后端在缺测超过 4.5s 或跨重启处插入 valueC: null，曲线与面积均不连接空值，如实呈现断点。
 */

import { useId } from 'react'
import {
  Area,
  CartesianGrid,
  ComposedChart,
  Line,
  ReferenceArea,
  ReferenceLine,
  ResponsiveContainer,
  Tooltip,
  XAxis,
  YAxis
} from 'recharts'
import type { Analysis } from './api'

const timeFormat = new Intl.DateTimeFormat('zh-CN', {
  hour: '2-digit',
  minute: '2-digit',
  second: '2-digit',
  hourCycle: 'h23'
})
const shortTimeFormat = new Intl.DateTimeFormat('zh-CN', {
  hour: '2-digit',
  minute: '2-digit',
  hourCycle: 'h23'
})
const dateFormat = new Intl.DateTimeFormat('zh-CN', { month: '2-digit', day: '2-digit' })

function TimeTick({
  x = 0,
  y = 0,
  payload,
  dark,
  showSeconds
}: {
  x?: number
  y?: number
  payload?: { value: number }
  dark: boolean
  showSeconds: boolean
}) {
  if (!payload) return null
  const time = (showSeconds ? timeFormat : shortTimeFormat).format(payload.value)
  const date = dateFormat.format(payload.value)
  const primary = dark ? '#b8bec9' : '#4a5360'
  const secondary = dark ? '#7e8694' : '#737c8a'
  return (
    <text x={x} y={y} textAnchor="middle" fontSize={11} fill={primary}>
      <tspan x={x} dy={12}>
        {time}
      </tspan>
      <tspan x={x} dy={14} fill={secondary}>
        {date}
      </tspan>
    </text>
  )
}

function ChartTooltip({
  active,
  payload,
  label,
  lowC,
  highC
}: {
  active?: boolean
  payload?: Array<{ value?: number | null }>
  label?: number
  lowC?: number
  highC?: number
}) {
  if (!active || !payload?.length || label == null) return null
  const raw = payload[0]?.value
  if (typeof raw !== 'number') return null

  const zone =
    lowC != null && highC != null
      ? raw < lowC
        ? { text: '低温超限', tone: 'info' }
        : raw > highC
          ? { text: '高温超限', tone: 'danger' }
          : { text: '合规区间', tone: 'success' }
      : null

  return (
    <div className="chart-tooltip tabular-nums">
      <div className="chart-tooltip-time">
        {dateFormat.format(label)} {timeFormat.format(label)}
      </div>
      <div className="chart-tooltip-row">
        <strong>{raw.toFixed(1)} °C</strong>
        {zone && <span className={`zone-chip tone-${zone.tone}`}>{zone.text}</span>}
      </div>
    </div>
  )
}

export default function TemperatureChart({
  data,
  startMs,
  endMs,
  lowC,
  highC,
  dark = false
}: {
  data: Analysis['series']
  startMs: number
  endMs: number
  lowC?: number
  highC?: number
  dark?: boolean
}) {
  const gradientId = useId().replace(/:/g, '')
  const hasThreshold = lowC != null && highC != null && lowC < highC

  // 按 0.1 ℃ 定点整数计算纵轴 5 个等距刻度，同时纳入合规温区以便直观对照超限幅度
  const validTenths = data.flatMap(({ valueC }) =>
    valueC == null ? [] : [Math.round(valueC * 10)]
  )
  const boundTenths = [...validTenths]
  if (hasThreshold) {
    boundTenths.push(Math.round(lowC * 10), Math.round(highC * 10))
  }

  const rawMin = boundTenths.length ? Math.min(...boundTenths) : 0
  const rawMax = boundTenths.length ? Math.max(...boundTenths) : 100
  const paddedMin = rawMin - 5
  const paddedMax = rawMax + 5

  // 范围较大时步长按 0.5 ℃ 对齐，使纵轴刻度更符合常规数字习惯
  let stepTenths = Math.max(1, Math.ceil((paddedMax - paddedMin) / 4))
  if (stepTenths >= 5) {
    stepTenths = Math.ceil(stepTenths / 5) * 5
  }
  const centerTenths = Math.round((paddedMin + paddedMax) / 2)
  const alignedCenter = stepTenths >= 5 ? Math.round(centerTenths / 5) * 5 : centerTenths
  const startTenths = alignedCenter - 2 * stepTenths
  const yTicks = Array.from({ length: 5 }, (_, i) => (startTenths + i * stepTenths) / 10)

  const durationMs = Math.max(1, endMs - startMs)
  const showSeconds = durationMs <= 15 * 60_000
  const xTicks = Array.from({ length: 5 }, (_, i) => startMs + (i * durationMs) / 4)

  const lineColor = dark ? '#5a9aff' : '#165dc8'
  const gridColor = dark ? 'rgb(255 255 255 / 9%)' : 'rgb(0 0 0 / 7%)'
  const tickColor = dark ? '#98a0ad' : '#636c7a'
  const dotStroke = dark ? '#1c1c1e' : '#ffffff'
  const safeBandFill = dark ? 'rgb(85 201 140 / 11%)' : 'rgb(31 138 59 / 8%)'
  const highLineColor = dark ? 'rgb(251 116 108 / 55%)' : 'rgb(217 48 37 / 48%)'
  const lowLineColor = dark ? 'rgb(90 154 255 / 55%)' : 'rgb(0 122 255 / 45%)'
  const refLabelColor = dark ? '#a1a9b5' : '#596372'

  const minVal = validTenths.length ? (Math.min(...validTenths) / 10).toFixed(1) : null
  const maxVal = validTenths.length ? (Math.max(...validTenths) / 10).toFixed(1) : null
  const summary = validTenths.length
    ? `温度趋势图，共 ${validTenths.length} 个有效读数，范围 ${minVal} 至 ${maxVal} 摄氏度${hasThreshold ? `，合规区间 ${lowC} 至 ${highC} 摄氏度` : ''}`
    : '温度趋势图，暂无有效读数'

  return (
    <div className="chart-frame" role="group" aria-label={summary}>
      <ResponsiveContainer width="100%" height={292}>
        <ComposedChart
          accessibilityLayer
          data={data}
          margin={{ top: 10, right: 4, bottom: 4, left: 6 }}
        >
          <defs>
            <linearGradient id={gradientId} x1="0" y1="0" x2="0" y2="1">
              <stop offset="0%" stopColor={lineColor} stopOpacity={dark ? 0.24 : 0.16} />
              <stop offset="100%" stopColor={lineColor} stopOpacity={0.01} />
            </linearGradient>
          </defs>

          <CartesianGrid vertical={false} stroke={gridColor} />

          {hasThreshold && (
            <ReferenceArea
              y1={lowC}
              y2={highC}
              fill={safeBandFill}
              fillOpacity={1}
              ifOverflow="extendDomain"
            />
          )}

          {hasThreshold && (
            <ReferenceLine
              y={highC}
              stroke={highLineColor}
              strokeDasharray="4 4"
              strokeWidth={1}
              label={{
                value: `上限 ${highC}°C`,
                position: 'insideTopLeft',
                fill: refLabelColor,
                fontSize: 11
              }}
            />
          )}

          {hasThreshold && (
            <ReferenceLine
              y={lowC}
              stroke={lowLineColor}
              strokeDasharray="4 4"
              strokeWidth={1}
              label={{
                value: `下限 ${lowC}°C`,
                position: 'insideBottomLeft',
                fill: refLabelColor,
                fontSize: 11
              }}
            />
          )}

          <XAxis
            dataKey="atMs"
            type="number"
            scale="time"
            domain={[startMs, endMs]}
            ticks={xTicks}
            padding={{ left: 14, right: 14 }}
            interval="preserveStartEnd"
            tickLine={false}
            axisLine={false}
            height={44}
            minTickGap={14}
            tick={<TimeTick dark={dark} showSeconds={showSeconds} />}
          />

          <YAxis
            orientation="right"
            domain={[yTicks[0], yTicks[4]]}
            ticks={yTicks}
            tickFormatter={(value: number) => `${value.toFixed(1)}°`}
            tickLine={false}
            axisLine={false}
            tick={{ fill: tickColor, fontSize: 11 }}
            width={44}
          />

          <Tooltip
            cursor={{ stroke: gridColor, strokeWidth: 1 }}
            content={<ChartTooltip lowC={lowC} highC={highC} />}
          />

          <Area
            type="linear"
            isAnimationActive={false}
            connectNulls={false}
            dataKey="valueC"
            baseValue={yTicks[0]}
            stroke="none"
            fill={`url(#${gradientId})`}
            tooltipType="none"
          />

          <Line
            type="linear"
            isAnimationActive={false}
            connectNulls={false}
            dataKey="valueC"
            name="温度"
            stroke={lineColor}
            strokeWidth={2.25}
            dot={validTenths.length <= 90 ? { r: 2, strokeWidth: 0, fill: lineColor } : false}
            activeDot={{ r: 4.5, fill: lineColor, stroke: dotStroke, strokeWidth: 2 }}
          />
        </ComposedChart>
      </ResponsiveContainer>
    </div>
  )
}
