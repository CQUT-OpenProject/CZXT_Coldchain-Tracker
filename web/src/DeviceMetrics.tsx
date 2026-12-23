/*
 * 顶部核心监控指标卡片组：
 * 展示最近温度、温控告警状态、门磁状态与设备本地存储健康状态；
 * 当设备本地存储满（storage === 'full'）或异常（storage === 'error'）时，在页面顶部弹出醒目提示条。
 */

import {
  DashboardOutlined,
  CheckCircleOutlined,
  ClockCircleOutlined,
  DatabaseOutlined,
  ExclamationCircleOutlined,
  InfoCircleOutlined,
  LockOutlined,
  UnlockOutlined,
  WarningOutlined
} from '@ant-design/icons'
import { Alert, Card, Row, Col, Popover, Statistic } from 'antd'
import type { ReactNode } from 'react'
import type { LatestResponse, Received, EventRecord } from './api'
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

  return (
    <>
      {' '}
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
      <Row gutter={[16, 16]} className="metric-grid">
        <Col xs={12} lg={6}>
          <Card className="metric-card" variant="borderless">
            <div className="metric-heading">
              <span>{historical ? '批次末次温度' : '最近温度'}</span>
              <span className="metric-icon info" aria-hidden="true">
                <DashboardOutlined />
              </span>
            </div>
            <Statistic
              value={displayedTemperature ?? '暂无'}
              styles={{
                content: {
                  color: latestValid ? 'var(--text)' : 'var(--text-secondary)'
                }
              }}
              formatter={(value) =>
                typeof value === 'number' ? `${value.toFixed(1)} °C` : String(value)
              }
            />
            <div className="metric-foot">
              {record?.temperature.status === 'valid'
                ? `${formatClock(record.atMs)} 读数`
                : latest?.lastValid
                  ? `上次有效 ${formatClock(latest.lastValid.atMs)}`
                  : '暂无有效读数'}
            </div>
          </Card>
        </Col>
        <Col xs={12} lg={6}>
          <Card className="metric-card" variant="borderless">
            <div className="metric-heading">
              <span>温控状态</span>
              <span className={`metric-icon ${alarmMeta.tone}`} aria-hidden="true">
                {alarmMeta.icon}
              </span>
            </div>
            <div className="metric-status">{alarmMeta.label}</div>
            <div className="metric-foot">
              {record ? `目标 ${record.lowC}–${record.highC} °C` : '暂无阈值'}
            </div>
          </Card>
        </Col>
        <Col xs={12} lg={6}>
          <Card className="metric-card" variant="borderless">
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
          </Card>
        </Col>
        <Col xs={12} lg={6}>
          <Card className="metric-card" variant="borderless">
            <div className="metric-heading">
              <span>设备存储</span>
              <span className={`metric-icon ${storageMeta.tone}`} aria-hidden="true">
                {storageMeta.icon}
              </span>
            </div>
            <div className="metric-status">{storageMeta.label}</div>
            <div className="metric-foot metric-foot-interactive">
              <span>{storageMeta.foot}</span>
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
                        <span>#{record.seq}</span>
                      </div>
                    </div>
                  }
                >
                  <button type="button" className="foot-info-btn" aria-label="查看设备会话信息">
                    <InfoCircleOutlined />
                  </button>
                </Popover>
              )}
            </div>
          </Card>
        </Col>
      </Row>
    </>
  )
}
