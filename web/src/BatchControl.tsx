import { Button, Input, Modal, Space, Tag } from 'antd'
import { useState, useEffect } from 'react'
import { submit, readState, type DeviceState } from './api'

export function BatchControl({ refresh }: { refresh: () => void }) {
  const [device, setDevice] = useState<DeviceState>()
  const [now, setNow] = useState(Date.now)
  const [name, setName] = useState('')
  const [error, setError] = useState('')
  const [notice, setNotice] = useState('')
  const [busy, setBusy] = useState(false)
  const [poll, setPoll] = useState(0)
  const [confirm, setConfirm] = useState<{
    from: string | null
    to: string | null
    version: number
  }>()
  useEffect(() => {
    const clock = window.setInterval(() => setNow(Date.now()), 1000)
    return () => window.clearInterval(clock)
  }, [])
  useEffect(() => {
    const controller = new AbortController()
    let timer: number
    async function load() {
      try {
        const next = await readState(
          AbortSignal.any([controller.signal, AbortSignal.timeout(8000)])
        )
        if (controller.signal.aborted) return
        if (next.last?.status === 'applied' || next.last?.status === 'expired') setNotice('')
        setDevice(next)
        setError('')
      } catch {
        if (controller.signal.aborted) return
        setDevice(undefined)
        setError('无法核实设备状态')
      }
      timer = window.setTimeout(() => void load(), 5000)
    }
    void load()
    return () => {
      controller.abort()
      window.clearTimeout(timer)
    }
  }, [poll])
  const online = device?.online && now < device.until
  const last = device?.last
  const waiting = last?.status === 'pending' || last?.status === 'uncertain'
  const enabled = online && device?.writable && !waiting && !busy
  const valid =
    /^[A-Za-z0-9_-]{1,24}$/.test(name) &&
    !['board-diagnostics', 'host-diagnostics', device?.batchId].includes(name)
  const choose = (to: string | null) => {
    if (device && enabled) setConfirm({ from: device.batchId, to, version: device.version })
  }
  async function apply() {
    if (!enabled || !confirm || device?.version !== confirm.version || Date.now() >= device.until)
      return
    setBusy(true)
    setNotice('')
    try {
      const response = await submit(confirm.version, confirm.to)
      setName('')
      setNotice(response.sent === false ? '下发结果未知，请等待设备回报' : '')
      refresh()
    } catch (e) {
      setNotice(
        e instanceof Error && e.name === 'Error' ? e.message : '操作结果未知，请先核实设备状态'
      )
    } finally {
      setBusy(false)
      setConfirm(undefined)
      setDevice(undefined)
      setPoll((p) => p + 1)
    }
  }
  const status =
    last &&
    {
      pending: '等待设备确认',
      uncertain: '状态待核实',
      applied: '设备已确认',
      expired: '操作未生效'
    }[last.status]
  return (
    <section className="batch-control" aria-label="批次管理">
      <div>
        <Space wrap>
          <Tag color={online ? 'success' : 'default'}>
            {error || (online ? '设备在线' : '设备离线')}
          </Tag>
          <strong>
            {device
              ? device.batchId
                ? '运输中 · ' + device.batchId
                : '暂无进行中的运输'
              : '设备状态未知'}
          </strong>
        </Space>
        <div role="status" className="batch-feedback">
          {notice ||
            (online && !device?.writable
              ? '设备存储暂不可写'
              : status
                ? status + ' · ' + (last?.batchId ?? '结束运输')
                : '仅在线可操作，变更对所有访客生效')}
        </div>
      </div>
      <Space wrap>
        <Input
          value={name}
          disabled={!enabled}
          onChange={(e) => setName(e.target.value)}
          aria-label="新批次编号"
          maxLength={24}
          placeholder="新批次编号"
          title="使用 1–24 位英文字母、数字、下划线或短横线"
          aria-invalid={Boolean(name && !valid)}
          status={name && !valid ? 'error' : undefined}
        />
        <Button disabled={!enabled || !valid} onClick={() => choose(name)}>
          {device?.batchId ? '切换批次' : '开始运输'}
        </Button>
        {device?.batchId && (
          <Button danger disabled={!enabled} onClick={() => choose(null)}>
            结束运输
          </Button>
        )}
      </Space>
      <Modal
        title="确认变更运输批次"
        open={!!confirm}
        onOk={() => void apply()}
        onCancel={() => {
          if (!busy) setConfirm(undefined)
        }}
        confirmLoading={busy}
        okButtonProps={{ disabled: !enabled || device?.version !== confirm?.version }}
        okText="确认变更"
        cancelText="取消"
      >
        <p>
          {confirm?.from ?? '空闲'} → {confirm?.to ?? '结束运输'}
        </p>
        <p>所有访客都会看到本次变更。设备将在下一个 30 秒采样窗口切换，断线后不会自动重试。</p>
      </Modal>
    </section>
  )
}
