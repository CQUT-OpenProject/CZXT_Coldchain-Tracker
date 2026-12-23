/*
 * 冷链追踪监控页面应用入口（浏览器与 Android WebView 共用）。
 *
 * 页面结构：
 * - 吸顶工具栏：品牌识别 + 结构化批次选择器 + 采样新鲜度/历史只读状态 + 刷新操作
 * - 关键系统警示与非对称 1+3 医疗温控主视窗（DeviceMetrics）：核心温度量规主卡 + 温控/门磁/存储状态矩阵
 * - 实时运输批次控制台（BatchControl）：设备在线状态、在途批次、自然语言回执与变更指令
 * - 主工作台：温度趋势/分布分析画布（AnalysisPanel）+ 含实测温度的告警检查器（AlertsPanel）
 * - 追溯证据台：逐秒采样明细表与跨重启会话分界（SamplesPanel）
 */

import { HistoryOutlined, ReloadOutlined } from '@ant-design/icons'
import { Alert, Badge, Button, Col, ConfigProvider, Layout, Row, Select, theme } from 'antd'
import zhCN from 'antd/locale/zh_CN'
import { useEffect, useState } from 'react'
import { createRoot } from 'react-dom/client'
import { api, type Batch, type LatestResponse } from './api'
import { BatchControl } from './BatchControl'
import { DeviceMetrics } from './DeviceMetrics'
import { AnalysisPanel, AlertsPanel, SamplesPanel } from './OverviewPanels'
import { reportStatus } from './reportStatus'
import { useOverview } from './useOverview'
import './style.css'

const { Header, Content } = Layout

const fontFamily = 'system-ui, "Microsoft YaHei", sans-serif'

// 跟随系统明暗色偏好自动切换 Ant Design 主题算法
function usePrefersDark() {
  const [dark, setDark] = useState(() => window.matchMedia('(prefers-color-scheme: dark)').matches)
  useEffect(() => {
    const mediaQuery = window.matchMedia('(prefers-color-scheme: dark)')
    const onChange = (event: MediaQueryListEvent) => setDark(event.matches)
    mediaQuery.addEventListener('change', onChange)
    return () => mediaQuery.removeEventListener('change', onChange)
  }, [])
  return dark
}

// 医疗冷链精简识别图标（线性温度计 + 晶格意向）
function BrandMark() {
  return (
    <span className="brand-mark" aria-hidden="true">
      <svg viewBox="0 0 20 20" width="16" height="16" fill="none">
        <path
          d="M10 2.5a2 2 0 0 0-2 2v7.05a3.5 3.5 0 1 0 4 0V4.5a2 2 0 0 0-2-2Z"
          stroke="currentColor"
          strokeWidth="1.7"
          strokeLinecap="round"
          strokeLinejoin="round"
        />
        <circle cx="10" cy="14.2" r="1.6" fill="currentColor" />
        <path d="M10 8.2v4.6" stroke="currentColor" strokeWidth="1.7" strokeLinecap="round" />
      </svg>
    </span>
  )
}

// 顶栏实时上报状态指示器：每秒更新“上次接收 X 秒前”并结合采样时间判断新鲜度
function ReportStatus({ latest, failed }: { latest: LatestResponse; failed: boolean }) {
  const receivedAt = latest?.latest.receivedAtMs
  const [now, setNow] = useState(Date.now)
  useEffect(() => {
    const tick = () => setNow(Date.now())
    const timer = window.setInterval(tick, 1000)
    return () => window.clearInterval(timer)
  }, [])

  const ageSec = receivedAt == null ? null : Math.max(0, Math.floor((now - receivedAt) / 1000))
  const [label, status] = reportStatus(now, receivedAt, latest?.latest.record.atMs, failed)

  return (
    <div className={`sync-pill sync-pill-${status}`} aria-live="polite">
      <Badge status={status} />
      <span className="sync-label">{label}</span>
      {ageSec != null && (
        <span className="sync-age tabular-nums">
          {ageSec < 60 ? `${ageSec} 秒前` : `${Math.floor(ageSec / 60)} 分钟前`}
        </span>
      )}
    </div>
  )
}

function BatchOptionRow({ batch }: { batch: Batch }) {
  const active = batch.status === 'active'
  return (
    <span className="batch-option-row">
      <span className="batch-option-id">{batch.batchId}</span>
      <span className={`batch-option-state ${active ? 'is-active' : 'is-closed'}`}>
        {active && <span className="batch-option-dot" aria-hidden="true" />}
        {active ? '进行中' : '已结束'}
      </span>
    </span>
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
  const batchById = new Map(batches.map((b) => [b.batchId, b]))

  // 从当前批次真实采样记录中提取温控上下限，供图表合规带与采样表高亮共用
  const thresholdSource = latest?.latest.record ?? analysis.recent[0]?.record
  const lowC = thresholdSource?.lowC
  const highC = thresholdSource?.highC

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
          colorBgElevated: dark ? '#2c2c2e' : '#ffffff',
          fontFamily
        },
        components: {
          Layout: {
            bodyBg: dark ? '#000000' : '#f1f4f8',
            headerBg: 'transparent'
          },
          Segmented: {
            trackBg: dark ? '#2c2c2e' : '#e9e9ef',
            itemSelectedBg: dark ? '#3a3a3c' : '#ffffff'
          }
        }
      }}
    >
      <Layout className="app-shell">
        <Header className="topbar">
          <div className="topbar-inner">
            <div className="topbar-leading">
              <div className="topbar-brand-group">
                <BrandMark />
                <span className="topbar-brand">冷链追踪</span>
              </div>
              <Select
                className="topbar-batch-select"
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
                  label: batch.batchId
                }))}
                optionRender={(option) => {
                  const batch = batchById.get(String(option.value))
                  return batch ? <BatchOptionRow batch={batch} /> : option.label
                }}
                labelRender={(item) => {
                  const batch = batchById.get(String(item.value))
                  return batch ? <BatchOptionRow batch={batch} /> : item.label
                }}
              />
            </div>

            <div className="topbar-trailing">
              {historical ? (
                <span className="sync-pill sync-pill-historical">
                  <HistoryOutlined aria-hidden="true" />
                  <span className="sync-label">历史只读</span>
                </span>
              ) : (
                <ReportStatus latest={latest} failed={Boolean(error)} />
              )}
              <Button
                type="primary"
                className="topbar-refresh"
                icon={<ReloadOutlined />}
                loading={refreshing}
                onClick={() => void refresh()}
              >
                刷新
              </Button>
            </div>
          </div>
        </Header>

        <Content className="page-content">
          <main className="content-wrap" id="overview" aria-label="冷链温控监测工作台">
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

            {api && <BatchControl refresh={() => void refresh()} />}

            <Row gutter={[16, 16]} className="data-grid">
              <Col xs={24} xl={16}>
                <AnalysisPanel
                  analysis={analysis}
                  minutes={minutes}
                  windowEnd={windowEnd}
                  lowC={lowC}
                  highC={highC}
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
              batch={selected}
              displayedBatch={displayedBatch}
              updatedAt={updatedAt}
              loading={loading}
              minutes={minutes}
              error={error}
            />
          </main>
        </Content>
      </Layout>
    </ConfigProvider>
  )
}

createRoot(document.getElementById('root')!).render(<App />)
