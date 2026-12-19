import {
  InboxOutlined,
  ReloadOutlined,
  SafetyCertificateOutlined,
  ThunderboltOutlined,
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
  Row,
  Select,
  Segmented,
  Space,
  Spin,
  Statistic,
  Tag,
  Timeline,
  Typography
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

function tempLabel(temperature: Temperature) {
  if (temperature.status === 'valid' && temperature.valueC != null)
    return `${temperature.valueC.toFixed(1)} °C`
  return temperature.status === 'failed' ? '读取失败' : '等待读数'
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
    throw new Error(body?.error?.message ?? `服务暂不可用（${response.status}）`)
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
    <div className="sync-indicator">
      <Badge status={status} />
      <span>{label}</span>
      {age != null && (
        <span>上次接收 {age < 60 ? age + ' 秒' : Math.floor(age / 60) + ' 分钟'}前</span>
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
  const [minutes, setMinutes] = useState(3)
  const [view, setView] = useState('趋势')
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
      setError('未配置设备 ID，请设置 VITE_DEVICE_ID（如 web/.env.local）')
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
    storage_full: '日志存储空间已满',
    storage_recovered: '日志存储空间已恢复'
  }

  function jumpTo(key: string) {
    document.getElementById(key)?.scrollIntoView({ behavior: 'smooth', block: 'start' })
  }

  return (
    <ConfigProvider
      locale={zhCN}
      theme={{
        token: {
          colorPrimary: '#2563eb',
          colorSuccess: '#124693',
          colorWarning: '#d18a28',
          colorError: '#cb5549',
          borderRadius: 12,
          colorBgLayout: '#f4f5f7',
          fontFamily: 'Inter, -apple-system, BlinkMacSystemFont, "Segoe UI", sans-serif'
        },
        components: {
          Layout: { bodyBg: '#f4f5f7', headerBg: '#f4f5f7' }
        }
      }}
    >
      <Layout className="app-shell">
        <Header className="topbar">
          <div className="topbar-title">
            <Text className="eyebrow">运输监控 / 设备总览</Text>
            <Title level={4}>冷链运行中心</Title>
          </div>
          <ReportStatus latest={latest} failed={Boolean(error)} />
        </Header>

        <Content className="page-content">
          <div className="content-wrap" id="overview">
            <div className="page-heading">
              <div>
                <Text className="eyebrow">实时追踪</Text>
                <Title level={2}>设备监控</Title>
                <Text type="secondary">查看温控状态、运输记录与设备健康情况。</Text>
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
                  onClick={() => {
                    cache.current = null
                    void refresh()
                  }}
                >
                  更新数据
                </Button>
              </Space>
            </div>

            {error && (
              <Alert
                className="notice"
                type="warning"
                showIcon
                title="数据暂未更新"
                description={`${error}。页面保留上次成功读取的记录。`}
              />
            )}

            {storage === 'full' && (
              <Alert
                className="notice"
                type="warning"
                showIcon
                icon={<WarningOutlined />}
                title="设备日志空间已满"
                description="未确认日志已保留。请检查网络与云端入库确认，积压期间可能缺少新样本。"
              />
            )}

            <Row gutter={[16, 16]} className="metric-grid">
              <Col xs={12} lg={6}>
                <Card className="metric-card" variant="borderless">
                  <div className="metric-heading">
                    <span>当前温度</span>
                    <span className="metric-icon primary">
                      <ThunderboltOutlined />
                    </span>
                  </div>
                  <Statistic
                    value={displayedTemperature ?? '暂无'}
                    styles={{ content: { color: latestValid ? '#122440' : '#747a83' } }}
                    formatter={(value) =>
                      typeof value === 'number' ? `${value.toFixed(1)} °C` : String(value)
                    }
                  />
                  <div className="metric-foot">
                    {latestValid
                      ? '最新有效测温'
                      : latest?.lastValid
                        ? `最近有效 · ${formatTime(latest.lastValid.atMs)}`
                        : '尚未取得有效测温'}
                  </div>
                </Card>
              </Col>
              <Col xs={12} lg={6}>
                <Card className="metric-card" variant="borderless">
                  <div className="metric-heading">
                    <span>温控状态</span>
                    <span className="metric-icon amber">
                      <SafetyCertificateOutlined />
                    </span>
                  </div>
                  <div className="metric-status">
                    {alarm === 'normal'
                      ? '范围正常'
                      : alarm === 'low'
                        ? '低温告警'
                        : alarm === 'high'
                          ? '高温告警'
                          : '等待读数'}
                  </div>
                  <div className="metric-foot">
                    设定范围 {record ? `${record.lowC}–${record.highC} °C` : '—'}
                  </div>
                </Card>
              </Col>
              <Col xs={12} lg={6}>
                <Card className="metric-card" variant="borderless">
                  <div className="metric-heading">
                    <span>门状态</span>
                    <span className="metric-icon blue">
                      <InboxOutlined />
                    </span>
                  </div>
                  <div className="metric-status">
                    {record?.door === 'open'
                      ? '已打开'
                      : record?.door === 'closed'
                        ? '已关闭'
                        : record
                          ? '传感器异常'
                          : '—'}
                  </div>
                  <div className="metric-foot">
                    {record?.position?.source === 'simulated' ? '模拟位置 · ' : ''}
                    {formatTime(record?.atMs)}
                  </div>
                </Card>
              </Col>
              <Col xs={12} lg={6}>
                <Card className="metric-card" variant="borderless">
                  <div className="metric-heading">
                    <span>设备存储</span>
                    <span className="metric-icon rose">
                      <InboxOutlined />
                    </span>
                  </div>
                  <div className="metric-status">
                    {storage === 'ok'
                      ? '运行正常'
                      : storage === 'full'
                        ? '空间已满'
                        : storage === 'error'
                          ? '读取异常'
                          : '—'}
                  </div>
                  <div className="metric-foot">设备启动 {record?.bootId.slice(0, 8) ?? '—'}</div>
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
                          ? formatTime(windowEnd - minutes * 60000) + ' – ' + formatTime(windowEnd)
                          : '按采样时间统计'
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
                    <span>
                      有效 {stats.count} · 失败 {stats.failed}
                    </span>
                  </div>
                  {loading ? (
                    <div className="panel-loading">
                      <Spin />
                    </div>
                  ) : !stats.count ? (
                    <Empty
                      className="chart-empty"
                      image={Empty.PRESENTED_IMAGE_SIMPLE}
                      description={
                        error ? '暂时无法读取采样' : '该时段没有有效温度，请尝试更长时段'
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
                                ? ((100 * stats.normal) / stats.count).toFixed(1) + '%'
                                : [stats.min, stats.mean, stats.max][i]?.toFixed(1) + '°C'}
                            </strong>
                          </div>
                        ))}
                      </div>
                      {view === '趋势' ? (
                        <>
                          <Suspense
                            fallback={
                              <div className="panel-loading">
                                <Spin />
                              </div>
                            }
                          >
                            <TemperatureChart
                              data={chartData}
                              startMs={windowEnd - minutes * 60000}
                              endMs={windowEnd}
                            />
                          </Suspense>
                          <div className="chart-legend">
                            <i />
                            温度读数<span>缺测或重启处断线 · °C</span>
                          </div>
                        </>
                      ) : (
                        <div className="temp-bands">
                          {['低于下限', '合规', '高于上限'].map((name, i) => {
                            const count = [stats.low, stats.normal, stats.high][i]
                            const share = (count / stats.count) * 100
                            return (
                              <div key={name}>
                                <div className="band-label">
                                  <strong>{name}</strong>
                                  <span>
                                    {count} 次 · {share.toFixed(1)}%
                                  </span>
                                </div>
                                <div className="band-track">
                                  <div
                                    style={{
                                      width: share + '%',
                                      background: ['#629cf6', '#2563eb', '#ea8726'][i]
                                    }}
                                  />
                                </div>
                              </div>
                            )
                          })}
                          <p>
                            按每次有效测温的上下限分类，含边界值。合规率按有效读数计算，不代表运输时长占比。
                          </p>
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
                    <Button type="link" size="small" onClick={() => jumpTo('alerts')}>
                      查看
                    </Button>
                  }
                >
                  {loading && alerts.length === 0 ? (
                    <div className="panel-loading">
                      <Spin />
                    </div>
                  ) : alerts.length ? (
                    <Timeline
                      className="event-timeline"
                      items={alerts.slice(0, 6).map(({ record: event }) => ({
                        color: event.detail.kind.includes('recovered') ? 'blue' : 'red',
                        children: (
                          <div className="event-entry">
                            <strong>{eventNames[event.detail.kind] ?? event.detail.kind}</strong>
                            <Text type="secondary">{formatTime(event.atMs)}</Text>
                          </div>
                        )
                      }))}
                    />
                  ) : (
                    <Empty
                      image={Empty.PRESENTED_IMAGE_SIMPLE}
                      description="所选时段没有告警事件"
                    />
                  )}
                </Card>
              </Col>
            </Row>

            <Card
              id="samples"
              className="panel-card samples-card"
              variant="borderless"
              title={<PanelTitle title="近期采样" subtitle={selectedBatch || '尚无运输批次'} />}
              extra={
                <Text type="secondary">
                  {updatedAt ? `更新于 ${formatTime(updatedAt)}` : '等待数据'}
                </Text>
              }
            >
              {loading && samples.length === 0 ? (
                <div className="panel-loading">
                  <Spin />
                </div>
              ) : samples.length ? (
                <div className="sample-table">
                  <div className="sample-row sample-header">
                    <span>采样时间</span>
                    <span>温度</span>
                    <span>门状态</span>
                    <span>存储</span>
                    <span>序号</span>
                  </div>
                  {samples.slice(0, 8).map(({ record: sample }) => (
                    <div className="sample-row" key={`${sample.bootId}-${sample.seq}`}>
                      <span>{formatTime(sample.atMs)}</span>
                      <span
                        className={sample.temperature.status === 'failed' ? 'sample-error' : ''}
                      >
                        {tempLabel(sample.temperature)}
                      </span>
                      <span>
                        {sample.door === 'open'
                          ? '已打开'
                          : sample.door === 'closed'
                            ? '已关闭'
                            : '异常'}
                      </span>
                      <span>
                        <Tag variant="filled" color={sample.storage === 'ok' ? 'blue' : 'orange'}>
                          {sample.storage === 'ok'
                            ? '正常'
                            : sample.storage === 'full'
                              ? '已满'
                              : '异常'}
                        </Tag>
                      </span>
                      <span className="sample-seq">{sample.seq}</span>
                    </div>
                  ))}
                </div>
              ) : (
                <Empty
                  image={Empty.PRESENTED_IMAGE_SIMPLE}
                  description={error ? '暂时无法读取采样' : `近 ${minutes} 分钟没有采样记录`}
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
