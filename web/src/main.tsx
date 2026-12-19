import {
  CheckCircleOutlined,
  ClockCircleOutlined,
  DashboardOutlined,
  DatabaseOutlined,
  EnvironmentOutlined,
  ExclamationCircleOutlined,
  InfoCircleOutlined,
  LockOutlined,
  ReloadOutlined,
  UnlockOutlined,
  WarningOutlined
} from '@ant-design/icons'
import {
  Alert,
  Badge,
  Button,
  Card,
  Col,
  ConfigProvider,
  Empty,
  Layout,
  Popover,
  Row,
  Segmented,
  Select,
  Space,
  Spin,
  Statistic,
  Tag,
  Timeline,
  Typography,
  theme
} from 'antd'
import zhCN from 'antd/locale/zh_CN'
import { lazy, Suspense, useCallback, useEffect, useMemo, useRef, useState } from 'react'
import { createRoot } from 'react-dom/client'
import { reportStatus } from './reportStatus'
import { temperatureSeries, temperatureStats } from './temperature'
import './style.css'

const { Header, Content } = Layout
const { Text, Title } = Typography
const TemperatureChart = lazy(() => import('./TemperatureChart'))

const deviceId = (import.meta.env.VITE_DEVICE_ID ?? '').trim()
const api = deviceId ? `/api/v1/devices/${encodeURIComponent(deviceId)}` : ''
const refreshMs = 10_000
const fontFamily =
  '-apple-system, BlinkMacSystemFont, "SF Pro Text", "PingFang SC", "Hiragino Sans GB", "Microsoft YaHei", system-ui, sans-serif'

type Temperature = { status: 'valid' | 'failed' | 'not_due'; valueC: number | null }
type SampleRecord = {
  deviceId: string
  batchId: string
  bootId: string
  seq: number
  uptimeMs: number
  atMs: number | null
  temperature: Temperature
  door: 'open' | 'closed' | 'error'
  position: { source: 'simulated' | 'gps'; lat: number; lon: number } | null
  lowC: number
  highC: number
  alarm: 'unknown' | 'normal' | 'low' | 'high'
  storage: 'ok' | 'full' | 'error'
}
type EventRecord = {
  deviceId: string
  batchId: string
  bootId: string
  eventSeq: number
  atMs: number | null
  detail: { kind: string; [key: string]: unknown }
}
type Received<T> = { record: T; receivedAtMs: number; source: string }
type LatestResponse = {
  latest: Received<SampleRecord>
  lastValid: {
    bootId: string
    seq: number
    atMs: number | null
    valueC: number
    receivedAtMs: number
    source: string
  } | null
} | null
type Batch = {
  deviceId: string
  batchId: string
  status: 'active' | 'closed'
  endedAtMs: number | null
  startedAtMs: number | null
}
type ListResponse<T> = { items: Array<Received<T>>; nextCursor: string | null }

function usePrefersDark() {
  const [dark, setDark] = useState(
    () => typeof window !== 'undefined' && window.matchMedia('(prefers-color-scheme: dark)').matches
  )
  useEffect(() => {
    const query = window.matchMedia('(prefers-color-scheme: dark)')
    const onChange = (event: MediaQueryListEvent) => setDark(event.matches)
    query.addEventListener('change', onChange)
    return () => query.removeEventListener('change', onChange)
  }, [])
  return dark
}

function formatTime(ms: number | null | undefined, seconds = true) {
  if (ms == null) return '时间未校准'
  return new Intl.DateTimeFormat('zh-CN', {
    month: '2-digit',
    day: '2-digit',
    hour: '2-digit',
    minute: '2-digit',
    ...(seconds ? { second: '2-digit' } : {})
  }).format(ms)
}

function formatClock(ms: number | null | undefined) {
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

function formatCoordinate(lat: number, lon: number) {
  const ns = lat >= 0 ? 'N' : 'S'
  const ew = lon >= 0 ? 'E' : 'W'
  return `${Math.abs(lat).toFixed(3)}°${ns}, ${Math.abs(lon).toFixed(3)}°${ew}`
}

function tempLabel(temperature: Temperature) {
  if (temperature.status === 'valid' && temperature.valueC != null)
    return `${temperature.valueC.toFixed(1)} °C`
  return temperature.status === 'failed' ? '读取失败' : '—'
}

async function request<T>(path: string, signal?: AbortSignal): Promise<T> {
  const response = await fetch(`${api}${path}`, {
    headers: { Accept: 'application/json' },
    signal,
    cache: 'no-store'
  })
  if (!response.ok) {
    const body = (await response.json().catch(() => null)) as {
      error?: { message?: string }
    } | null
    throw new Error(body?.error?.message ?? '无法连接到服务，请稍后重试')
  }
  return response.json() as Promise<T>
}

function ReportStatus({ latest, failed }: { latest: LatestResponse; failed: boolean }) {
  const receivedAt = latest?.latest.receivedAtMs
  const [now, setNow] = useState(Date.now)
  useEffect(() => {
    const tick = () => setNow(Date.now())
    const timer = window.setInterval(tick, 1000)
    return () => window.clearInterval(timer)
  }, [])
  const age = receivedAt == null ? null : Math.max(0, Math.floor((now - receivedAt) / 1000))
  const [label, status] = reportStatus(now, receivedAt, latest?.latest.record.atMs, failed)
  return (
    <div className="sync-indicator" aria-live="polite">
      <Badge status={status} />
      <span className="sync-label">{label}</span>
      {age != null && (
        <span className="sync-age">
          上次接收 {age < 60 ? `${age} 秒` : `${Math.floor(age / 60)} 分钟`}前
        </span>
      )}
    </div>
  )
}

async function readHistory<T>(path: string, signal: AbortSignal) {
  const items: Received<T>[] = []
  let cursor: string | null = null
  do {
    const page: ListResponse<T> = await request(
      path + (cursor ? '&cursor=' + encodeURIComponent(cursor) : ''),
      signal
    )
    items.push(...page.items)
    cursor = page.nextCursor
  } while (cursor)
  return items.reverse()
}

function App() {
  const dark = usePrefersDark()
  const [minutes, setMinutes] = useState(3)
  const [view, setView] = useState('趋势')
  const [showAllAlerts, setShowAllAlerts] = useState(false)
  const pending = useRef<AbortController | null>(null)
  const cache = useRef<{ path: string; loaded: number; items: Received<SampleRecord>[] } | null>(
    null
  )
  const [windowEnd, setWindowEnd] = useState(0)
  const [latest, setLatest] = useState<LatestResponse>(null)
  const [batches, setBatches] = useState<Batch[]>([])
  const [selectedBatch, setSelectedBatch] = useState('')
  const [samples, setSamples] = useState<Array<Received<SampleRecord>>>([])
  const [alerts, setAlerts] = useState<Array<Received<EventRecord>>>([])
  const [error, setError] = useState('')
  const [loading, setLoading] = useState(true)
  const [refreshing, setRefreshing] = useState(false)
  const [updatedAt, setUpdatedAt] = useState<number | null>(null)

  const refresh = useCallback(async () => {
    pending.current?.abort()
    if (!api) {
      setError('尚未配置监控设备，请联系管理员完成绑定')
      setLoading(false)
      setRefreshing(false)
      return
    }
    const controller = new AbortController()
    pending.current = controller
    const { signal } = controller
    setRefreshing(true)
    try {
      const [nextLatest, nextBatches] = await Promise.all([
        request<LatestResponse>('/latest', signal),
        request<{ items: Batch[] }>('/batches?limit=100', signal)
      ])
      const nextBatch =
        nextBatches.items.find((batch) => batch.batchId === selectedBatch)?.batchId ??
        nextBatches.items.find((batch) => batch.batchId === 'board-diagnostics')?.batchId ??
        nextBatches.items[0]?.batchId ??
        ''
      if (signal.aborted) return
      setLatest(nextLatest)
      setBatches(nextBatches.items)
      if (selectedBatch !== nextBatch) setSelectedBatch(nextBatch)

      if (nextBatch) {
        const latestAt =
          nextBatches.items.find((b) => b.batchId === nextBatch)?.endedAtMs ??
          nextLatest?.latest.record.atMs
        const sampleTo = latestAt == null ? Date.now() + 1 : latestAt + 1
        const sampleFrom = Math.max(0, sampleTo - minutes * 60 * 1000)
        const alertTo = Date.now() + 1
        const alertFrom = alertTo - 6 * 60 * 60 * 1000
        const path = `/samples?batchId=${encodeURIComponent(nextBatch)}&fromMs=${sampleFrom}&toMs=${sampleTo}&limit=200`
        const [nextSamples, nextAlerts] = await Promise.all([
          cache.current?.path === path && Date.now() - cache.current.loaded < 60000
            ? cache.current.items
            : readHistory<SampleRecord>(path, signal),
          readHistory<EventRecord>(
            `/alerts?batchId=${encodeURIComponent(nextBatch)}&fromMs=${alertFrom}&toMs=${alertTo}&limit=50`,
            signal
          )
        ])
        if (signal.aborted) return
        if (cache.current?.items !== nextSamples)
          cache.current = { path, loaded: Date.now(), items: nextSamples }
        setWindowEnd(sampleTo - 1)
        setSamples(nextSamples)
        setAlerts(nextAlerts)
      } else {
        setSamples([])
        setAlerts([])
      }
      setUpdatedAt(Date.now())
      setError('')
    } catch (cause) {
      if (signal.aborted) return
      setError(cause instanceof Error ? cause.message : '无法读取设备数据')
    } finally {
      if (!signal.aborted) {
        pending.current = null
        setLoading(false)
        setRefreshing(false)
      }
    }
  }, [selectedBatch, minutes])

  useEffect(() => {
    void refresh()
    const timer = window.setInterval(() => {
      if (!pending.current) void refresh()
    }, refreshMs)
    return () => {
      pending.current?.abort()
      window.clearInterval(timer)
    }
  }, [refresh])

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
  const currentTemperature = record?.temperature
  const latestValid = currentTemperature?.status === 'valid'
  const displayedTemperature = latestValid
    ? (currentTemperature?.valueC ?? undefined)
    : latest?.lastValid?.valueC
  const chartData = useMemo(() => temperatureSeries(samples.map((item) => item.record)), [samples])
  const stats = useMemo(() => temperatureStats(samples.map((item) => item.record)), [samples])

  const eventNames: Record<string, string> = {
    temperature_low: '低温告警',
    temperature_high: '高温告警',
    temperature_recovered: '温度恢复正常',
    storage_full: '设备存储已满',
    storage_recovered: '设备存储已恢复'
  }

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

  const position = record?.position
  const positionText = position ? formatCoordinate(position.lat, position.lon) : null

  const visibleAlerts = showAllAlerts ? alerts : alerts.slice(0, 6)

  const handleManualRefresh = () => {
    cache.current = null
    void refresh()
  }

  return (
    <ConfigProvider
      locale={zhCN}
      theme={{
        algorithm: dark ? theme.darkAlgorithm : theme.defaultAlgorithm,
        token: {
          colorPrimary: dark ? '#0a84ff' : '#007aff',
          colorSuccess: dark ? '#30d158' : '#1f8a3b',
          colorWarning: dark ? '#ff9f0a' : '#c46b00',
          colorError: dark ? '#ff453a' : '#d93025',
          borderRadius: 12,
          colorBgLayout: dark ? '#000000' : '#f2f2f7',
          colorBgContainer: dark ? '#1c1c1e' : '#ffffff',
          fontFamily
        },
        components: {
          Layout: {
            bodyBg: dark ? '#000000' : '#f2f2f7',
            headerBg: 'transparent'
          }
        }
      }}
    >
      <Layout className="app-shell">
        <Header className="topbar">
          <span className="topbar-brand">冷链追踪</span>
          <ReportStatus latest={latest} failed={Boolean(error)} />
        </Header>

        <Content className="page-content">
          <div className="content-wrap" id="overview">
            <div className="page-heading">
              <div className="heading-main">
                <Title level={1} className="page-title">
                  设备监控
                </Title>
                {positionText && (
                  <div className="location-meta tabular-nums">
                    <EnvironmentOutlined aria-hidden="true" />
                    <span>{positionText}</span>
                    {position?.source === 'simulated' && (
                      <Tag className="location-tag" variant="filled">
                        模拟位置
                      </Tag>
                    )}
                  </div>
                )}
              </div>
              <Space className="heading-controls" wrap>
                <Select
                  aria-label="运输批次"
                  value={selectedBatch || undefined}
                  placeholder="选择运输批次"
                  loading={loading && batches.length === 0}
                  onChange={(value) => {
                    setSamples([])
                    setAlerts([])
                    setShowAllAlerts(false)
                    setLoading(true)
                    setSelectedBatch(value)
                  }}
                  options={batches.map((batch) => ({
                    value: batch.batchId,
                    label: `${batch.batchId} · ${batch.status === 'active' ? '进行中' : '已结束'}`
                  }))}
                  style={{ minWidth: 220 }}
                />
                <Button
                  type="primary"
                  icon={<ReloadOutlined />}
                  loading={refreshing}
                  onClick={handleManualRefresh}
                >
                  刷新
                </Button>
              </Space>
            </div>

            {error && (
              <Alert
                className="notice"
                type="warning"
                showIcon
                aria-live="polite"
                title="无法更新数据"
                description={`${error}，当前显示上次读取的记录`}
                action={
                  <Button size="small" onClick={handleManualRefresh} loading={refreshing}>
                    重试
                  </Button>
                }
              />
            )}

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
                    <span>当前温度</span>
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
                    {latestValid
                      ? `${formatClock(record?.atMs)} 读数`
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
                        <button
                          type="button"
                          className="foot-info-btn"
                          aria-label="查看设备会话信息"
                        >
                          <InfoCircleOutlined />
                        </button>
                      </Popover>
                    )}
                  </div>
                </Card>
              </Col>
            </Row>

            <Row gutter={[16, 16]} className="data-grid">
              <Col xs={24} xl={16}>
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
                      onChange={(value) => {
                        setLoading(true)
                        setWindowEnd(0)
                        setSamples([])
                        setMinutes(value)
                      }}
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
                      description={
                        error ? '暂时无法读取采样' : '暂无有效温度读数，可切换更长时间范围'
                      }
                    />
                  ) : (
                    <>
                      <div className="temp-summary">
                        {['最低', '平均', '最高', '合规率'].map((label, i) => (
                          <div key={label}>
                            <span>{label}</span>
                            <strong>
                              {i === 3
                                ? `${((100 * stats.normal) / stats.count).toFixed(1)}%`
                                : `${[stats.min, stats.mean, stats.max][i]?.toFixed(1)}°C`}
                            </strong>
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
                          {['低于下限', '合规', '高于上限'].map((name, i) => {
                            const count = [stats.low, stats.normal, stats.high][i]
                            const share = (count / stats.count) * 100
                            const barColor = ['var(--info)', 'var(--success)', 'var(--danger)'][i]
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
              </Col>
              <Col xs={24} xl={8}>
                <Card
                  id="alerts"
                  className="panel-card event-card"
                  variant="borderless"
                  title={<PanelTitle title="告警与事件" subtitle="近 6 小时" />}
                  extra={
                    alerts.length > 6 ? (
                      <Button
                        type="link"
                        size="small"
                        onClick={() => setShowAllAlerts((prev) => !prev)}
                      >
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
                        const color = kind.includes('recovered')
                          ? 'green'
                          : kind === 'temperature_low'
                            ? 'blue'
                            : 'red'
                        return {
                          color,
                          children: (
                            <div className="event-entry">
                              <strong>{eventNames[kind] ?? kind}</strong>
                              <Text type="secondary" className="tabular-nums">
                                {formatTime(event.atMs)}
                              </Text>
                            </div>
                          )
                        }
                      })}
                    />
                  ) : (
                    <Empty image={Empty.PRESENTED_IMAGE_SIMPLE} description="近 6 小时无告警" />
                  )}
                </Card>
              </Col>
            </Row>

            <Card
              id="samples"
              className="panel-card samples-card"
              variant="borderless"
              title={<PanelTitle title="近期采样" subtitle={selectedBatch || '暂无批次'} />}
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
                    const doorText =
                      sample.door === 'open'
                        ? '已打开'
                        : sample.door === 'closed'
                          ? '已关闭'
                          : '异常'
                    const storageTag =
                      sample.storage === 'ok'
                        ? { label: '正常', color: 'success' as const }
                        : sample.storage === 'full'
                          ? { label: '已满', color: 'warning' as const }
                          : { label: '异常', color: 'error' as const }
                    const tempAria =
                      sample.temperature.status === 'not_due' ? '未到测温周期' : undefined
                    return (
                      <div className="sample-row" key={`${sample.bootId}-${sample.seq}`}>
                        <span className="sample-time tabular-nums">{formatTime(sample.atMs)}</span>
                        <span
                          className={`sample-temp tabular-nums${sample.temperature.status === 'failed' ? ' sample-error' : sample.temperature.status === 'not_due' ? ' sample-muted' : ''}`}
                          title={tempAria}
                          aria-label={tempAria}
                        >
                          {tempLabel(sample.temperature)}
                        </span>
                        <span className="sample-door">{doorText}</span>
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
          </div>
        </Content>
      </Layout>
    </ConfigProvider>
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

createRoot(document.getElementById('root')!).render(<App />)
