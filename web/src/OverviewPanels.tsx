/*
 * 监控页主内容面板集合：
 * - AnalysisPanel：温度趋势折线图（含合规温区带与缺测/重启断点统计）与三段比例分布视图
 * - AlertsPanel：  含实测温度数值与阈值的告警时间轴，支持按温度/存储快速筛选
 * - SamplesPanel： 近期 8 条逐秒原始采样记录明细表，自动标示跨 bootId 重启会话分界
 */

import {
  CheckCircleOutlined,
  DatabaseOutlined,
  ExclamationCircleOutlined,
  InfoCircleOutlined,
  SwapOutlined
} from '@ant-design/icons'
import { Button, Card, Empty, Segmented, Spin, Tag, Timeline, Typography } from 'antd'
import { Fragment, lazy, Suspense, useState } from 'react'
import type { Analysis, Batch, EventRecord, Received, Temperature } from './api'
import { formatTime } from './formatTime'

const { Text } = Typography
const TemperatureChart = lazy(() => import('./TemperatureChart'))

const DURATION_OPTIONS = [
  { label: '3分', value: 3 },
  { label: '10分', value: 10 },
  { label: '30分', value: 30 },
  { label: '1时', value: 60 }
]

function formatDurationLabel(minutes: number) {
  return minutes >= 60 ? `${minutes / 60} 小时` : `${minutes} 分钟`
}

function formatTemperatureLabel(temperature: Temperature) {
  if (temperature.status === 'valid') return `${temperature.valueC.toFixed(1)} °C`
  return temperature.status === 'failed' ? '读取失败' : '—'
}

function getEventPresentation(kind: EventRecord['detail']['kind']) {
  switch (kind) {
    case 'temperature_high':
      return { name: '高温告警', color: 'red', tone: 'danger', icon: <ExclamationCircleOutlined /> }
    case 'temperature_low':
      return { name: '低温告警', color: 'blue', tone: 'info', icon: <InfoCircleOutlined /> }
    case 'temperature_recovered':
      return {
        name: '温度恢复正常',
        color: 'green',
        tone: 'success',
        icon: <CheckCircleOutlined />
      }
    case 'storage_full':
      return { name: '设备存储已满', color: 'orange', tone: 'warning', icon: <DatabaseOutlined /> }
    case 'storage_recovered':
      return {
        name: '设备存储已恢复',
        color: 'green',
        tone: 'success',
        icon: <CheckCircleOutlined />
      }
  }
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
  lowC,
  highC,
  loading,
  error,
  dark
}: {
  analysis: Analysis
  minutes: number
  onMinutesChange: (value: number) => void
  windowEnd: number
  lowC?: number
  highC?: number
  loading: boolean
  error: string
  dark: boolean
}) {
  const { series: chartData, stats } = analysis
  const [view, setView] = useState<'趋势' | '分布'>('趋势')

  // 统计后端插入的缺测/跨重启断点次数（valueC === null）
  const gapCount = chartData.reduce((acc, point) => acc + (point.valueC === null ? 1 : 0), 0)
  const hasThreshold = lowC != null && highC != null && lowC < highC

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
    { name: '合规区间', count: stats.normal, barColor: 'var(--success)' },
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
        <Segmented
          className="duration-segmented"
          aria-label="统计时长"
          options={DURATION_OPTIONS}
          value={minutes}
          onChange={(val) => onMinutesChange(Number(val))}
        />
      }
    >
      <div className="chart-switch">
        <Segmented
          options={['趋势', '分布']}
          value={view}
          onChange={(val) => setView(val as '趋势' | '分布')}
        />
        <div className="sample-quality-pills tabular-nums" aria-label="测温统计摘要">
          <span className="quality-pill">有效读数 {stats.count}</span>
          <span className={`quality-pill ${stats.failed > 0 ? 'is-danger' : ''}`}>
            失败 {stats.failed}
          </span>
          {gapCount > 0 && <span className="quality-pill is-warning">断点 {gapCount} 处</span>}
        </div>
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
                  lowC={lowC}
                  highC={highC}
                  dark={dark}
                />
              </Suspense>
              <div className="chart-legend">
                <span className="legend-item">
                  <i className="legend-dot" aria-hidden="true" />
                  温度读数（°C）
                </span>
                {hasThreshold && (
                  <span className="legend-item">
                    <i className="legend-band" aria-hidden="true" />
                    合规温区 {lowC}–{highC}°C
                  </span>
                )}
                <span className="legend-note">缺测或重启处自动断开</span>
              </div>
            </>
          ) : (
            <div className="temp-bands">
              <div className="band-overview" aria-hidden="true">
                {tempBands
                  .filter((band) => band.count > 0)
                  .map(({ name, count, barColor }) => (
                    <span
                      key={name}
                      style={{
                        width: `${(count / stats.count) * 100}%`,
                        background: barColor
                      }}
                    />
                  ))}
              </div>
              {tempBands.map(({ name, count, barColor }) => {
                const share = (count / stats.count) * 100
                return (
                  <div key={name} className="band-item">
                    <div className="band-label">
                      <span className="band-name">
                        <i style={{ background: barColor }} aria-hidden="true" />
                        <strong>{name}</strong>
                      </span>
                      <span className="band-metrics tabular-nums">
                        <strong className="band-share">{share.toFixed(1)}%</strong>
                        <span className="band-count">{count} 次</span>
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
              <p>按有效读数判定（包含上下限边界值）</p>
            </div>
          )}
        </>
      )}
    </Card>
  )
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
  const [category, setCategory] = useState<'全部' | '温度' | '存储'>('全部')

  const hasTemp = alerts.some(({ record }) => record.detail.kind.startsWith('temperature_'))
  const hasStorage = alerts.some(({ record }) => record.detail.kind.startsWith('storage_'))
  const showFilter = hasTemp && hasStorage

  const filteredAlerts = alerts.filter(({ record }) => {
    if (category === '温度') return record.detail.kind.startsWith('temperature_')
    if (category === '存储') return record.detail.kind.startsWith('storage_')
    return true
  })

  const visibleAlerts = showAllAlerts ? filteredAlerts : filteredAlerts.slice(0, 6)

  return (
    <Card
      id="alerts"
      className="panel-card event-card"
      variant="borderless"
      title={
        <PanelTitle
          title="告警与事件"
          subtitle={
            alerts.length > 0
              ? `近 ${formatDurationLabel(minutes)}，共 ${alerts.length} 条`
              : `近 ${formatDurationLabel(minutes)}`
          }
        />
      }
      extra={
        filteredAlerts.length > 6 ? (
          <Button type="link" size="small" onClick={() => setShowAllAlerts((prev) => !prev)}>
            {showAllAlerts ? '收起' : `展开全部（${filteredAlerts.length}）`}
          </Button>
        ) : null
      }
    >
      {showFilter && (
        <div className="alerts-filter">
          <Segmented
            size="small"
            block
            options={['全部', '温度', '存储']}
            value={category}
            onChange={(val) => {
              setCategory(val as '全部' | '温度' | '存储')
              setShowAllAlerts(false)
            }}
          />
        </div>
      )}

      {loading && alerts.length === 0 ? (
        <div className="panel-loading">
          <Spin aria-label="正在加载告警" />
        </div>
      ) : visibleAlerts.length ? (
        <Timeline
          className="event-timeline"
          items={visibleAlerts.map(({ record: event }) => {
            const detail = event.detail
            const meta = getEventPresentation(detail.kind)
            const hasTempDetail = 'valueC' in detail
            return {
              color: meta.color,
              content: (
                <div className="event-entry">
                  <div className="event-entry-top">
                    <span className="event-entry-title">
                      <span className={`event-icon tone-${meta.tone}`} aria-hidden="true">
                        {meta.icon}
                      </span>
                      <strong>{meta.name}</strong>
                    </span>
                    {hasTempDetail && (
                      <span className={`event-value-pill tone-${meta.tone} tabular-nums`}>
                        {detail.valueC.toFixed(1)} °C
                      </span>
                    )}
                  </div>
                  <div className="event-entry-meta tabular-nums">
                    <Text type="secondary">{formatTime(event.atMs)}</Text>
                    {hasTempDetail && (
                      <Text type="secondary">
                        阈值 {detail.lowC}–{detail.highC} °C
                      </Text>
                    )}
                  </div>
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

function formatBatchRange(batch: Batch | undefined) {
  if (!batch?.startedAtMs) return ''
  const start = formatTime(batch.startedAtMs)
  if (batch.endedAtMs) return `${start} 至 ${formatTime(batch.endedAtMs)}`
  return `始于 ${start}`
}

export function SamplesPanel({
  samples,
  batch,
  displayedBatch,
  updatedAt,
  loading,
  minutes,
  error
}: {
  samples: Analysis['recent']
  batch: Batch | undefined
  displayedBatch: string | undefined
  updatedAt: number | null
  loading: boolean
  minutes: number
  error: string
}) {
  const visibleSamples = samples.slice(0, 8)
  const batchRange = formatBatchRange(batch)

  return (
    <Card
      id="samples"
      className="panel-card samples-card"
      variant="borderless"
      title={
        <div className="panel-title">
          <strong>近期采样</strong>
          <div className="samples-subtitle tabular-nums">
            <span className="samples-batch-id">{displayedBatch || '暂无批次'}</span>
            {batchRange && <span className="samples-batch-range">{batchRange}</span>}
          </div>
        </div>
      }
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
      ) : visibleSamples.length ? (
        <div className="sample-table">
          <div className="sample-row sample-header" aria-hidden="true">
            <span>采样时间</span>
            <span>温度</span>
            <span>门状态</span>
            <span>存储</span>
            <span>序号</span>
          </div>
          {visibleSamples.map(({ record: sample }, index) => {
            const previous = index > 0 ? visibleSamples[index - 1].record : null
            const bootChanged = previous != null && previous.bootId !== sample.bootId
            const storageTag = getStorageTag(sample.storage)
            const tempAria = sample.temperature.status === 'not_due' ? '未到测温周期' : undefined
            const outHigh =
              sample.temperature.status === 'valid' && sample.temperature.valueC > sample.highC
            const outLow =
              sample.temperature.status === 'valid' && sample.temperature.valueC < sample.lowC
            const tempClassName =
              sample.temperature.status === 'failed' || outHigh
                ? ' sample-error'
                : outLow
                  ? ' sample-low'
                  : sample.temperature.status === 'not_due'
                    ? ' sample-muted'
                    : ''

            return (
              <Fragment key={`${sample.bootId}-${sample.seq}`}>
                {bootChanged && (
                  <div className="sample-boot-divider" role="separator">
                    <SwapOutlined aria-hidden="true" />
                    <span>重启会话分界</span>
                    <code className="inline-code">{previous.bootId}</code>
                    <span aria-hidden="true">←</span>
                    <code className="inline-code">{sample.bootId}</code>
                  </div>
                )}
                <div className={`sample-row ${index % 2 === 1 ? 'is-alt' : ''}`}>
                  <span className="sample-time tabular-nums">{formatTime(sample.atMs)}</span>
                  <span
                    className={`sample-temp tabular-nums${tempClassName}`}
                    title={tempAria}
                    aria-label={tempAria}
                  >
                    {formatTemperatureLabel(sample.temperature)}
                  </span>
                  <span className={`sample-door ${sample.door === 'open' ? 'is-open' : ''}`}>
                    {getDoorText(sample.door)}
                  </span>
                  <span className="sample-storage">
                    <Tag variant="filled" color={storageTag.color}>
                      {storageTag.label}
                    </Tag>
                  </span>
                  <span className="sample-seq tabular-nums">#{sample.seq}</span>
                </div>
              </Fragment>
            )
          })}
        </div>
      ) : (
        <Empty
          image={Empty.PRESENTED_IMAGE_SIMPLE}
          description={error ? '暂时无法读取采样' : `近 ${formatDurationLabel(minutes)}暂无采样`}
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
