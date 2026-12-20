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
import type { LatestResponse, Received, EventRecord } from './api'
import { formatTime } from './formatTime'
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
  const recent = alerts.filter(
    ({ record: event }) =>
      record &&
      event.bootId === record.bootId &&
      event.batchId === record.batchId &&
      event.atMs != null &&
      event.atMs > (record.atMs ?? -1)
  )
  const storageEvent = recent.find(({ record }) => record.detail.kind.startsWith('storage_'))
    ?.record.detail.kind
  const storage =
    storageEvent === 'storage_full'
      ? 'full'
      : storageEvent === 'storage_recovered'
        ? 'ok'
        : record?.storage
  const temperatureEvent = recent.find(({ record }) =>
    record.detail.kind.startsWith('temperature_')
  )?.record.detail.kind
  const alarm =
    temperatureEvent === 'temperature_low'
      ? 'low'
      : temperatureEvent === 'temperature_high'
        ? 'high'
        : temperatureEvent === 'temperature_recovered'
          ? 'normal'
          : record?.alarm
  const latestValid = record?.temperature.status === 'valid'
  const displayedTemperature =
    record?.temperature.status === 'valid' ? record.temperature.valueC : latest?.lastValid?.valueC
  const alarmMeta =
    alarm === 'normal'
      ? { label: '温度正常', tone: 'success', icon: <CheckCircleOutlined /> }
      : alarm === 'high'
        ? { label: '高温告警', tone: 'danger', icon: <ExclamationCircleOutlined /> }
        : alarm === 'low'
          ? { label: '低温告警', tone: 'info', icon: <InfoCircleOutlined /> }
          : { label: '待判定', tone: 'neutral', icon: <ClockCircleOutlined /> }

  const doorMeta =
    record?.door === 'open'
      ? { label: '已打开', tone: 'warning', icon: <UnlockOutlined /> }
      : record?.door === 'closed'
        ? { label: '已关闭', tone: 'neutral', icon: <LockOutlined /> }
        : record
          ? { label: '传感器异常', tone: 'danger', icon: <ExclamationCircleOutlined /> }
          : { label: '—', tone: 'neutral', icon: <LockOutlined /> }

  const storageMeta =
    storage === 'ok'
      ? { label: '运行正常', foot: '掉电保护已启用', tone: 'success', icon: <DatabaseOutlined /> }
      : storage === 'full'
        ? {
            label: '空间已满',
            foot: '等待云端确认释放',
            tone: 'warning',
            icon: <DatabaseOutlined />
          }
        : storage === 'error'
          ? {
              label: '读取异常',
              foot: '请检查本地存储',
              tone: 'danger',
              icon: <DatabaseOutlined />
            }
          : { label: '—', foot: '暂无记录', tone: 'neutral', icon: <DatabaseOutlined /> }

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
