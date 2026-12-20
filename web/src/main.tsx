import { ReloadOutlined } from '@ant-design/icons'
import { DeviceMetrics } from './DeviceMetrics'
import { AnalysisPanel, AlertsPanel, SamplesPanel } from './OverviewPanels'
import {
  Alert,
  Badge,
  Button,
  Col,
  ConfigProvider,
  Layout,
  Row,
  Select,
  Space,
  Tag,
  Typography,
  theme
} from 'antd'
import zhCN from 'antd/locale/zh_CN'
import { useEffect, useState } from 'react'
import { createRoot } from 'react-dom/client'
import { reportStatus } from './reportStatus'
import './style.css'

import { api, type LatestResponse } from './api'
import { useOverview } from './useOverview'
import { BatchControl } from './BatchControl'

const { Header, Content } = Layout
const { Title } = Typography

const fontFamily = 'system-ui, "Microsoft YaHei", sans-serif'

function usePrefersDark() {
  const [dark, setDark] = useState(() => window.matchMedia('(prefers-color-scheme: dark)').matches)
  useEffect(() => {
    const query = window.matchMedia('(prefers-color-scheme: dark)')
    const onChange = (event: MediaQueryListEvent) => setDark(event.matches)
    query.addEventListener('change', onChange)
    return () => query.removeEventListener('change', onChange)
  }, [])
  return dark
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

function App() {
  const dark = usePrefersDark()
  const [minutes, setMinutes] = useState(3)
  const [selectedBatch, setSelectedBatch] = useState('')
  const {
    batches,
    selected,
    latest,
    analysis,
    alerts,
    windowEnd,
    error,
    loading,
    refreshing,
    updatedAt,
    refresh,
    resetWindow
  } = useOverview(selectedBatch, minutes)
  const displayedBatch = selectedBatch || selected?.batchId
  const historical = selected?.status === 'closed'
  return (
    <ConfigProvider
      locale={zhCN}
      theme={{
        algorithm: dark ? theme.darkAlgorithm : theme.defaultAlgorithm,
        token: {
          colorPrimary: dark ? '#5a9aff' : '#165dc8',
          colorSuccess: dark ? '#55c98c' : '#1f8a3b',
          colorWarning: dark ? '#f5b14c' : '#c46b00',
          colorError: dark ? '#fb746c' : '#d93025',
          borderRadius: 12,
          colorBgLayout: dark ? '#000000' : '#f1f4f8',
          colorBgContainer: dark ? '#1c1c1e' : '#ffffff',
          fontFamily
        },
        components: {
          Layout: {
            bodyBg: dark ? '#000000' : '#f1f4f8',
            headerBg: 'transparent'
          }
        }
      }}
    >
      <Layout className="app-shell">
        <Header className="topbar">
          <span className="topbar-brand">冷链追踪</span>
          {historical ? (
            <Tag>历史批次 · {displayedBatch}</Tag>
          ) : (
            <ReportStatus latest={latest} failed={Boolean(error)} />
          )}
        </Header>

        <Content className="page-content">
          <div className="content-wrap" id="overview">
            <div className="page-heading">
              <Title level={1} className="page-title">
                设备监控
              </Title>
              <Space className="heading-controls" wrap>
                <Select
                  aria-label="运输批次"
                  value={displayedBatch}
                  allowClear
                  placeholder="选择运输批次"
                  loading={loading && batches.length === 0}
                  onChange={(value) => {
                    resetWindow('batch')
                    setSelectedBatch(value ?? '')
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
                  onClick={() => void refresh()}
                >
                  刷新
                </Button>
              </Space>
            </div>

            {api && <BatchControl refresh={() => void refresh()} />}
            {error && (
              <Alert
                className="notice"
                type="warning"
                showIcon
                aria-live="polite"
                title="无法更新数据"
                description={updatedAt ? `${error}，当前显示上次读取的记录` : error}
                action={
                  <Button size="small" onClick={() => void refresh()} loading={refreshing}>
                    重试
                  </Button>
                }
              />
            )}

            <DeviceMetrics latest={latest} alerts={alerts} historical={historical} />

            <Row gutter={[16, 16]} className="data-grid">
              <Col xs={24} xl={16}>
                <AnalysisPanel
                  analysis={analysis}
                  minutes={minutes}
                  windowEnd={windowEnd}
                  error={error}
                  loading={loading}
                  dark={dark}
                  onMinutesChange={(value) => {
                    resetWindow('duration')
                    setMinutes(value)
                  }}
                />
              </Col>
              <Col xs={24} xl={8}>
                <AlertsPanel
                  key={selectedBatch}
                  alerts={alerts}
                  loading={loading}
                  minutes={minutes}
                />
              </Col>
            </Row>

            <SamplesPanel
              samples={analysis.recent}
              displayedBatch={displayedBatch}
              updatedAt={updatedAt}
              loading={loading}
              minutes={minutes}
              error={error}
            />
          </div>
        </Content>
      </Layout>
    </ConfigProvider>
  )
}

createRoot(document.getElementById('root')!).render(<App />)
