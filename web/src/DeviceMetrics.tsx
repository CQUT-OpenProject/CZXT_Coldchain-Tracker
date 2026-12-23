/*
 * 顶部核心监控指标主视窗（统一分组表面 + 1px 细分割线）：
 * - 左侧主区：最近/末次温度读数 + 线性温区量规（直观映射 2–8 °C 合规区间与实时游标）
 * - 右侧状态区：温控判定状态、箱门磁状态（开门态柔和底色提示）、设备本地存储健康状态与会话详情 Popover
 * - 当设备本地存储满（storage === 'full'）或异常（storage === 'error'）时，在主视窗上方弹出高优先级警示条
 */

import {
  CheckCircleOutlined,
  ClockCircleOutlined,
  DatabaseOutlined,
  ExclamationCircleOutlined,
  InfoCircleOutlined,
  LockOutlined,
  UnlockOutlined,
  WarningOutlined
} from '@ant-design/icons'
import { Alert, Popover } from 'antd'
import type { ReactNode } from 'react'
import type { EventRecord, LatestResponse, Received } from './api'
import { formatTime } from './formatTime'

type MetricMeta = { label: string; tone: string; icon: ReactNode }
type StorageMeta = MetricMeta & { foot: string }

function formatClock(ms: number | null) {
  if (ms == null) return '时间未校准'
  const date = new Date(ms)
  const today = new Date()
  const sameDay =
    date.getFullYear() === today.getFullYear() &&
    date.getMonth() === today.getMonth() &&
    date.getDate() === today.getDate()
  return sameDay
    ? new Intl.DateTimeFormat('zh-CN', {
        hour: '2-digit',
        minute: '2-digit',
        second: '2-digit',
        hourCycle: 'h23'
      }).format(date)
    : formatTime(ms)
}

// 将比最新采样更晚到达的即时事件（同 bootId、同 batchId）优先叠加到卡片状态，避免等待下一个 30s 周期包。
function resolveStorageState(
  latestStorage: 'ok' | 'full' | 'error' | undefined,
  eventKind: EventRecord['detail']['kind'] | undefined
) {
  if (eventKind === 'storage_full') return 'full' as const
  if (eventKind === 'storage_recovered') return 'ok' as const
  return latestStorage
}

function resolveAlarmState(
  latestAlarm: 'unknown' | 'normal' | 'low' | 'high' | undefined,
  eventKind: EventRecord['detail']['kind'] | undefined
) {
  if (eventKind === 'temperature_low') return 'low' as const
  if (eventKind === 'temperature_high') return 'high' as const
  if (eventKind === 'temperature_recovered') return 'normal' as const
  return latestAlarm
}

function getAlarmMeta(alarm: 'unknown' | 'normal' | 'low' | 'high' | undefined): MetricMeta {
  switch (alarm) {
    case 'normal':
      return { label: '温度正常', tone: 'success', icon: <CheckCircleOutlined /> }
    case 'high':
      return { label: '高温告警', tone: 'danger', icon: <ExclamationCircleOutlined /> }
    case 'low':
      return { label: '低温告警', tone: 'info', icon: <InfoCircleOutlined /> }
    default:
      return { label: '待判定', tone: 'neutral', icon: <ClockCircleOutlined /> }
  }
}

function getDoorMeta(
  door: 'open' | 'closed' | 'error' | undefined,
  hasRecord: boolean
): MetricMeta {
  if (door === 'open') {
    return { label: '已打开', tone: 'warning', icon: <UnlockOutlined /> }
  }
  if (door === 'closed') {
    return { label: '已关闭', tone: 'neutral', icon: <LockOutlined /> }
  }
  if (hasRecord) {
    return { label: '传感器异常', tone: 'danger', icon: <ExclamationCircleOutlined /> }
  }
  return { label: '—', tone: 'neutral', icon: <LockOutlined /> }
}

function getStorageMeta(storage: 'ok' | 'full' | 'error' | undefined): StorageMeta {
  switch (storage) {
    case 'ok':
      return {
        label: '运行正常',
        foot: '掉电保护已启用',
        tone: 'success',
        icon: <DatabaseOutlined />
      }
    case 'full':
      return {
        label: '空间已满',
        foot: '等待云端确认释放',
        tone: 'warning',
        icon: <DatabaseOutlined />
      }
    case 'error':
      return {
        label: '读取异常',
        foot: '请检查本地存储',
        tone: 'danger',
        icon: <DatabaseOutlined />
      }
    default:
      return { label: '—', foot: '暂无记录', tone: 'neutral', icon: <DatabaseOutlined /> }
  }
}

// 线性温区标尺呈现当前值与合规温区上下限的关系。
function TemperatureGauge({
  valueC,
  lowC,
  highC
}: {
  valueC: number | undefined
  lowC: number | undefined
  highC: number | undefined
}) {
  if (lowC == null || highC == null || lowC >= highC) {
    return (
      <div className="temp-gauge temp-gauge-empty" aria-hidden="true">
        <div className="temp-gauge-track-placeholder" />
        <div className="temp-gauge-labels">
          <span>等待阈值配置</span>
        </div>
      </div>
    )
  }

  const span = Math.max(2, highC - lowC)
  let scaleMin = lowC - span * 0.5
  let scaleMax = highC + span * 0.5
  if (valueC != null) {
    if (valueC < scaleMin) scaleMin = Math.floor(valueC - 1)
    if (valueC > scaleMax) scaleMax = Math.ceil(valueC + 1)
  }
  const total = scaleMax - scaleMin
  const lowPct = ((lowC - scaleMin) / total) * 100
  const highPct = ((highC - scaleMin) / total) * 100
  const valuePct =
    valueC == null ? null : Math.min(98, Math.max(2, ((valueC - scaleMin) / total) * 100))

  const zoneTone =
    valueC == null ? 'neutral' : valueC < lowC ? 'info' : valueC > highC ? 'danger' : 'success'

  const zoneText =
    valueC == null
      ? '暂无有效读数'
      : valueC < lowC
        ? `${valueC.toFixed(1)} 摄氏度，低于下限 ${lowC} 摄氏度`
        : valueC > highC
          ? `${valueC.toFixed(1)} 摄氏度，高于上限 ${highC} 摄氏度`
          : `${valueC.toFixed(1)} 摄氏度，处于 ${lowC} 至 ${highC} 摄氏度合规区间`

  return (
    <div
      className="temp-gauge"
      role="meter"
      aria-label="冷链温区量规"
      aria-valuemin={lowC}
      aria-valuemax={highC}
      aria-valuenow={valueC != null ? Number(valueC.toFixed(1)) : undefined}
      aria-valuetext={zoneText}
    >
      <div className="temp-gauge-track">
        <span className="temp-gauge-seg seg-low" style={{ width: `${lowPct}%` }} />
        <span className="temp-gauge-seg seg-safe" style={{ width: `${highPct - lowPct}%` }} />
        <span className="temp-gauge-seg seg-high" style={{ width: `${100 - highPct}%` }} />
        {valuePct != null && (
          <span
            className={`temp-gauge-thumb tone-${zoneTone}`}
            style={{ left: `${valuePct}%` }}
            aria-hidden="true"
          />
        )}
      </div>
      <div className="temp-gauge-ticks tabular-nums" aria-hidden="true">
        <span className="temp-gauge-tick" style={{ left: `${lowPct}%` }}>
          下限 {lowC}°C
        </span>
        <span className="temp-gauge-tick" style={{ left: `${highPct}%` }}>
          上限 {highC}°C
        </span>
      </div>
    </div>
  )
}

export function DeviceMetrics({
  latest,
  alerts,
  historical
}: {
  latest: LatestResponse
  alerts: Received<EventRecord>[]
  historical: boolean
}) {
  const record = latest?.latest.record

  // 筛选发生在最近一次采样之后的即时事件（告警队列独立直发，可能早于 30s 周期包到达）
  const newerEvents = alerts.filter(
    ({ record: event }) =>
      record &&
      event.bootId === record.bootId &&
      event.batchId === record.batchId &&
      event.atMs != null &&
      event.atMs > (record.atMs ?? -1)
  )

  const latestStorageEvent = newerEvents.find(({ record: ev }) =>
    ev.detail.kind.startsWith('storage_')
  )?.record.detail.kind
  const latestTempEvent = newerEvents.find(({ record: ev }) =>
    ev.detail.kind.startsWith('temperature_')
  )?.record.detail.kind

  const storage = resolveStorageState(record?.storage, latestStorageEvent)
  const alarm = resolveAlarmState(record?.alarm, latestTempEvent)

  const latestValid = record?.temperature.status === 'valid'
  // 最新时隙若处于未到测温周期（not_due）或失败（failed），展示同批次最近一次有效读数并在底部标明时间
  const displayedTemperature =
    record?.temperature.status === 'valid' ? record.temperature.valueC : latest?.lastValid?.valueC

  const alarmMeta = getAlarmMeta(alarm)
  const doorMeta = getDoorMeta(record?.door, Boolean(record))
  const storageMeta = getStorageMeta(storage)

  const tempZoneChip =
    displayedTemperature == null || !record
      ? { label: '待测温', tone: 'neutral' }
      : displayedTemperature < record.lowC
        ? { label: '低温超限', tone: 'info' }
        : displayedTemperature > record.highC
          ? { label: '高温超限', tone: 'danger' }
          : { label: '合规区间', tone: 'success' }

  return (
    <>
      {storage === 'full' && (
        <Alert
          className="notice"
          type="warning"
          showIcon
          aria-live="polite"
          icon={<WarningOutlined />}
          title="设备存储已满"
          description="历史记录已保留，等待云端确认后释放空间。恢复前可能无法写入新数据"
        />
      )}
      {storage === 'error' && (
        <Alert
          className="notice"
          type="error"
          showIcon
          aria-live="polite"
          icon={<ExclamationCircleOutlined />}
          title="设备存储异常"
          description="无法读取本地日志，请检查设备状态"
        />
      )}

      <section className="telemetry-surface" aria-label="设备核心监控指标">
        <div className="telemetry-pane-temp">
          <div className="hero-temp-header">
            <span className="metric-label">{historical ? '批次末次温度' : '最近温度'}</span>
            <span className={`zone-chip tone-${tempZoneChip.tone}`}>{tempZoneChip.label}</span>
          </div>

          <div className={`hero-temp-reading tabular-nums ${latestValid ? '' : 'is-stale'}`}>
            {displayedTemperature != null ? (
              <>
                <span className="hero-temp-value">{displayedTemperature.toFixed(1)}</span>
                <span className="hero-temp-unit">°C</span>
              </>
            ) : (
              <span className="hero-temp-empty">暂无</span>
            )}
          </div>

          <TemperatureGauge
            valueC={displayedTemperature}
            lowC={record?.lowC}
            highC={record?.highC}
          />

          <div className="metric-foot">
            {record?.temperature.status === 'valid'
              ? `${formatClock(record.atMs)} 实时读数`
              : latest?.lastValid
                ? `上次有效读数 ${formatClock(latest.lastValid.atMs)}`
                : '暂无有效温度读数'}
          </div>
        </div>

        <div className="telemetry-pane-matrix">
          <div className="telemetry-matrix-top">
            <div className="telemetry-cell telemetry-cell-alarm">
              <div className="metric-heading">
                <span>温控状态</span>
                <span className={`metric-icon ${alarmMeta.tone}`} aria-hidden="true">
                  {alarmMeta.icon}
                </span>
              </div>
              <div className="metric-status">{alarmMeta.label}</div>
              <div className="metric-foot">
                {record ? `合规目标 ${record.lowC}–${record.highC} °C` : '暂无阈值'}
              </div>
            </div>

            <div
              className={`telemetry-cell telemetry-cell-door ${record?.door === 'open' ? 'is-tint-warm' : ''}`}
            >
              <div className="metric-heading">
                <span>门状态</span>
                <span className={`metric-icon ${doorMeta.tone}`} aria-hidden="true">
                  {doorMeta.icon}
                </span>
              </div>
              <div className="metric-status">{doorMeta.label}</div>
              <div className="metric-foot">
                {record ? `${formatClock(record.atMs)} 采样` : '暂无记录'}
              </div>
            </div>
          </div>

          <div
            className={`telemetry-cell-storage ${storage === 'full' ? 'is-tint-warm' : storage === 'error' ? 'is-tint-danger' : ''}`}
          >
            <div className="storage-card-inner">
              <div className="storage-card-main">
                <span className={`metric-icon ${storageMeta.tone}`} aria-hidden="true">
                  {storageMeta.icon}
                </span>
                <div className="storage-card-copy">
                  <div className="storage-card-title-row">
                    <span className="metric-label">设备存储</span>
                    <span className="storage-status-text">{storageMeta.label}</span>
                  </div>
                  <div className="storage-foot-text">{storageMeta.foot}</div>
                </div>
              </div>

              {record && (
                <Popover
                  title="设备会话信息"
                  trigger={['hover', 'click']}
                  content={
                    <div className="session-popover tabular-nums">
                      <div>
                        <span>启动标识</span>
                        <code>{record.bootId}</code>
                      </div>
                      <div>
                        <span>当前序号</span>
                        <code>#{record.seq}</code>
                      </div>
                      <div>
                        <span>日志卷号</span>
                        <code>{record.volumeId}</code>
                      </div>
                    </div>
                  }
                >
                  <button type="button" className="session-info-btn" aria-label="查看设备会话信息">
                    <InfoCircleOutlined aria-hidden="true" />
                    <span>会话详情</span>
                  </button>
                </Popover>
              )}
            </div>
          </div>
        </div>
      </section>
    </>
  )
}
