/*
 * 监控页主内容面板集合：
 * - AnalysisPanel：温度趋势折线图（含缺测/重启断点）与合规区间分布视图
 * - AlertsPanel：  温度超限/恢复及存储满/恢复事件时间轴
 * - SamplesPanel： 近期 8 条逐秒原始采样记录明细表
 */

import { lazy, Suspense, useState } from 'react'
import { Button, Card, Empty, Segmented, Select, Spin, Tag, Timeline, Typography } from 'antd'
import type { Analysis, Temperature, EventRecord, Received } from './api'
import { formatTime } from './formatTime'

const { Text } = Typography
const TemperatureChart = lazy(() => import('./TemperatureChart'))

function formatTemperatureLabel(temperature: Temperature) {
  if (temperature.status === 'valid') return `${temperature.valueC.toFixed(1)} °C`
  return temperature.status === 'failed' ? '读取失败' : '—'
}

function getEventColor(kind: EventRecord['detail']['kind']) {
  if (kind.includes('recovered')) return 'green'
  if (kind === 'temperature_low') return 'blue'
  return 'red'
}

function getDoorText(door: 'open' | 'closed' | 'error') {
  if (door === 'open') return '已打开'
  if (door === 'closed') return '已关闭'
  return '异常'
}

function getStorageTag(storage: 'ok' | 'full' | 'error') {
  if (storage === 'ok') return { label: '正常', color: 'success' as const }
  if (storage === 'full') return { label: '已满', color: 'warning' as const }
  return { label: '异常', color: 'error' as const }
}

export function AnalysisPanel({
  analysis,
  minutes,
  onMinutesChange,
  windowEnd,
  loading,
  error,
  dark
}: {
  analysis: Analysis
  minutes: number
  onMinutesChange: (value: number) => void
  windowEnd: number
  loading: boolean
  error: string
  dark: boolean
}) {
  const { series: chartData, stats } = analysis
  const [view, setView] = useState('趋势')

  // 有效读数存在时构造顶部四项汇总指标
  const summaryMetrics =
    stats.count > 0
      ? [
          { label: '最低', value: `${stats.min!.toFixed(1)}°C` },
          { label: '平均', value: `${stats.mean!.toFixed(1)}°C` },
          { label: '最高', value: `${stats.max!.toFixed(1)}°C` },
          { label: '合规率', value: `${((100 * stats.normal) / stats.count).toFixed(1)}%` }
        ]
      : []

  const tempBands = [
    { name: '低于下限', count: stats.low, barColor: 'var(--info)' },
    { name: '合规', count: stats.normal, barColor: 'var(--success)' },
    { name: '高于上限', count: stats.high, barColor: 'var(--danger)' }
  ]

  return (
    <Card
      className="panel-card chart-card"
      variant="borderless"
      title={
        <PanelTitle
          title="温度分析"
          subtitle={
            windowEnd && !loading
              ? `${formatTime(windowEnd - minutes * 60000)} – ${formatTime(windowEnd)}`
              : '按采样时间汇总'
          }
        />
      }
      extra={
        <Select
          aria-label="统计时长"
          value={minutes}
          onChange={onMinutesChange}
          options={[3, 10, 30].map((value) => ({ value, label: `近 ${value} 分钟` }))}
        />
      }
    >
      <div className="chart-switch">
        <Segmented options={['趋势', '分布']} value={view} onChange={setView} />
        <span className="tabular-nums">
          有效 {stats.count} · 失败 {stats.failed}
        </span>
      </div>
      {loading ? (
        <div className="panel-loading">
          <Spin aria-label="正在加载温度数据" />
        </div>
      ) : !stats.count ? (
        <Empty
          className="chart-empty"
          image={Empty.PRESENTED_IMAGE_SIMPLE}
          description={error ? '暂时无法读取采样' : '暂无有效温度读数，可切换更长时间范围'}
        />
      ) : (
        <>
          <div className="temp-summary">
            {summaryMetrics.map(({ label, value }) => (
              <div key={label}>
                <span>{label}</span>
                <strong>{value}</strong>
              </div>
            ))}
          </div>
          {view === '趋势' ? (
            <>
              <Suspense
                fallback={
                  <div className="panel-loading">
                    <Spin aria-label="正在加载图表" />
                  </div>
                }
              >
                <TemperatureChart
                  data={chartData}
                  startMs={windowEnd - minutes * 60000}
                  endMs={windowEnd}
                  dark={dark}
                />
              </Suspense>
              <div className="chart-legend">
                <i aria-hidden="true" />
                温度读数<span>单位：°C（缺测或重启处断开）</span>
              </div>
            </>
          ) : (
            <div className="temp-bands">
              {tempBands.map(({ name, count, barColor }) => {
                const share = (count / stats.count) * 100
                return (
                  <div key={name}>
                    <div className="band-label">
                      <strong>{name}</strong>
                      <span className="tabular-nums">
                        {count} 次 · {share.toFixed(1)}%
                      </span>
                    </div>
                    <div
                      className="band-track"
                      role="progressbar"
                      aria-label={name}
                      aria-valuenow={Math.round(share)}
                      aria-valuemin={0}
                      aria-valuemax={100}
                    >
                      <div style={{ width: `${share}%`, background: barColor }} />
                    </div>
                  </div>
                )
              })}
              <p>按有效读数判定（含上下限）</p>
            </div>
          )}
        </>
      )}
    </Card>
  )
}

const eventNames: Record<EventRecord['detail']['kind'], string> = {
  temperature_low: '低温告警',
  temperature_high: '高温告警',
  temperature_recovered: '温度恢复正常',
  storage_full: '设备存储已满',
  storage_recovered: '设备存储已恢复'
}

export function AlertsPanel({
  alerts,
  loading,
  minutes
}: {
  alerts: Received<EventRecord>[]
  loading: boolean
  minutes: number
}) {
  const [showAllAlerts, setShowAllAlerts] = useState(false)
  const visibleAlerts = showAllAlerts ? alerts : alerts.slice(0, 6)

  return (
    <Card
      id="alerts"
      className="panel-card event-card"
      variant="borderless"
      title={<PanelTitle title="告警与事件" subtitle={`所选时段 · ${minutes} 分钟`} />}
      extra={
        alerts.length > 6 ? (
          <Button type="link" size="small" onClick={() => setShowAllAlerts((prev) => !prev)}>
            {showAllAlerts ? '收起' : `展开全部（${alerts.length}）`}
          </Button>
        ) : null
      }
    >
      {loading && alerts.length === 0 ? (
        <div className="panel-loading">
          <Spin aria-label="正在加载告警" />
        </div>
      ) : alerts.length ? (
        <Timeline
          className="event-timeline"
          items={visibleAlerts.map(({ record: event }) => {
            const kind = event.detail.kind
            return {
              color: getEventColor(kind),
              content: (
                <div className="event-entry">
                  <strong>{eventNames[kind]}</strong>
                  <Text type="secondary" className="tabular-nums">
                    {formatTime(event.atMs)}
                  </Text>
                </div>
              )
            }
          })}
        />
      ) : (
        <Empty image={Empty.PRESENTED_IMAGE_SIMPLE} description="所选时段无告警" />
      )}
    </Card>
  )
}

export function SamplesPanel({
  samples,
  displayedBatch,
  updatedAt,
  loading,
  minutes,
  error
}: {
  samples: Analysis['recent']
  displayedBatch: string | undefined
  updatedAt: number | null
  loading: boolean
  minutes: number
  error: string
}) {
  return (
    <Card
      id="samples"
      className="panel-card samples-card"
      variant="borderless"
      title={<PanelTitle title="近期采样" subtitle={displayedBatch || '暂无批次'} />}
      extra={
        <Text type="secondary" className="samples-updated tabular-nums">
          {updatedAt ? `更新于 ${formatTime(updatedAt)}` : '等待数据'}
        </Text>
      }
    >
      {loading && samples.length === 0 ? (
        <div className="panel-loading">
          <Spin aria-label="正在加载采样记录" />
        </div>
      ) : samples.length ? (
        <div className="sample-table">
          <div className="sample-row sample-header" aria-hidden="true">
            <span>采样时间</span>
            <span>温度</span>
            <span>门状态</span>
            <span>存储</span>
            <span>序号</span>
          </div>
          {samples.slice(0, 8).map(({ record: sample }) => {
            const storageTag = getStorageTag(sample.storage)
            const tempAria = sample.temperature.status === 'not_due' ? '未到测温周期' : undefined
            const tempClassName =
              sample.temperature.status === 'failed'
                ? ' sample-error'
                : sample.temperature.status === 'not_due'
                  ? ' sample-muted'
                  : ''
            return (
              <div className="sample-row" key={`${sample.bootId}-${sample.seq}`}>
                <span className="sample-time tabular-nums">{formatTime(sample.atMs)}</span>
                <span
                  className={`sample-temp tabular-nums${tempClassName}`}
                  title={tempAria}
                  aria-label={tempAria}
                >
                  {formatTemperatureLabel(sample.temperature)}
                </span>
                <span className="sample-door">{getDoorText(sample.door)}</span>
                <span className="sample-storage">
                  <Tag variant="filled" color={storageTag.color}>
                    {storageTag.label}
                  </Tag>
                </span>
                <span className="sample-seq tabular-nums">#{sample.seq}</span>
              </div>
            )
          })}
        </div>
      ) : (
        <Empty
          image={Empty.PRESENTED_IMAGE_SIMPLE}
          description={error ? '暂时无法读取采样' : `近 ${minutes} 分钟暂无采样`}
        />
      )}
    </Card>
  )
}

function PanelTitle({ title, subtitle }: { title: string; subtitle: string }) {
  return (
    <div className="panel-title">
      <strong>{title}</strong>
      <span>{subtitle}</span>
    </div>
  )
}
