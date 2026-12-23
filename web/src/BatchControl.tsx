/*
 * 运输批次远程控制条：
 * - 每 5 秒轮询 /state 获取设备在线剩余时长、存储可写状态与最近操作回执；
 * - 只有设备在线、本地存储可写、且不存在未决操作（pending / uncertain）时才允许提交新指令；
 * - 提交时携带乐观锁 expectedVersion，防止多人并发操作或设备状态变化引起覆盖。
 */

import { Button, Input, Modal, Space, Tag } from 'antd'
import { useState, useEffect } from 'react'
import { ApiError, submit, readState, type DeviceState } from './api'

const OPERATION_STATUS_LABELS = {
  pending: '等待设备确认',
  uncertain: '状态待核实',
  applied: '设备已确认',
  expired: '操作未生效'
} as const

export function BatchControl({ refresh }: { refresh: () => void }) {
  const [device, setDevice] = useState<DeviceState>()
  const [now, setNow] = useState(Date.now)
  const [name, setName] = useState('')
  const [error, setError] = useState('')
  const [notice, setNotice] = useState('')
  const [busy, setBusy] = useState(false)
  const [pollTrigger, setPollTrigger] = useState(0)
  const [confirm, setConfirm] = useState<{
    from: string | null
    to: string | null
    version: number
  }>()

  // 每秒推进本地时钟，用于实时判定 device.until 在线有效期是否到期
  useEffect(() => {
    const clock = window.setInterval(() => setNow(Date.now()), 1000)
    return () => window.clearInterval(clock)
  }, [])

  // 每 5 秒轮询一次设备在线状态；卸载或主动提交后通过 AbortController 取消在途请求
  useEffect(() => {
    const controller = new AbortController()
    let timer: number

    async function loadState() {
      try {
        const next = await readState(
          AbortSignal.any([controller.signal, AbortSignal.timeout(8000)])
        )
        if (controller.signal.aborted) return
        if (next.last?.status === 'applied' || next.last?.status === 'expired') setNotice('')
        setDevice(next)
        setError('')
      } catch (cause) {
        if (controller.signal.aborted) return
        setDevice(undefined)
        setError(cause instanceof ApiError ? cause.message : '无法核实设备状态')
      }
      timer = window.setTimeout(() => void loadState(), 5000)
    }

    void loadState()
    return () => {
      controller.abort()
      window.clearTimeout(timer)
    }
  }, [pollTrigger])

  const online = Boolean(device?.online) && now < (device?.until ?? 0)
  const lastOp = device?.last
  const hasPendingOp = lastOp?.status === 'pending' || lastOp?.status === 'uncertain'
  const canSubmit = online && Boolean(device?.writable) && !hasPendingOp && !busy

  const isBatchNameValid =
    /^[A-Za-z0-9_-]{1,24}$/.test(name) &&
    !['board-diagnostics', 'host-diagnostics', device?.batchId].includes(name)

  const openConfirmModal = (targetBatch: string | null) => {
    if (device && canSubmit) {
      setConfirm({ from: device.batchId, to: targetBatch, version: device.version })
    }
  }

  async function applyBatchChange() {
    if (
      !canSubmit ||
      !confirm ||
      device?.version !== confirm.version ||
      Date.now() >= device.until
    ) {
      return
    }
    setBusy(true)
    setNotice('')
    try {
      const response = await submit(confirm.version, confirm.to)
      setName('')
      setNotice(response.sent === false ? '下发结果未知，请等待设备回报' : '')
      refresh()
    } catch (cause) {
      setNotice(cause instanceof ApiError ? cause.message : '操作结果未知，请先核实设备状态')
    } finally {
      setBusy(false)
      setConfirm(undefined)
      setDevice(undefined)
      setPollTrigger((count) => count + 1)
    }
  }

  const lastStatusText = lastOp ? OPERATION_STATUS_LABELS[lastOp.status] : ''
  const feedback =
    notice ||
    (online && !device?.writable
      ? '设备存储暂不可写'
      : lastStatusText
        ? `${lastStatusText} · ${lastOp?.batchId ?? '结束运输'}`
        : '')

  const tripHeading = !device
    ? '设备状态未知'
    : device.batchId
      ? `运输中 · ${device.batchId}`
      : '暂无进行中的运输'

  return (
    <section className="batch-control" aria-label="批次管理">
      <div>
        <Space wrap>
          <Tag color={online ? 'success' : 'default'}>
            {error || (online ? '设备在线' : '设备离线')}
          </Tag>
          <strong>{tripHeading}</strong>
        </Space>
        {feedback && (
          <div role="status" className="batch-feedback">
            {feedback}
          </div>
        )}
      </div>
      <Space wrap>
        <Input
          value={name}
          disabled={!canSubmit}
          onChange={(e) => setName(e.target.value)}
          aria-label="新批次编号"
          maxLength={24}
          placeholder="新批次编号"
          title="使用 1–24 位英文字母、数字、下划线或短横线"
          aria-invalid={Boolean(name && !isBatchNameValid)}
          status={name && !isBatchNameValid ? 'error' : undefined}
        />
        <Button disabled={!canSubmit || !isBatchNameValid} onClick={() => openConfirmModal(name)}>
          {device?.batchId ? '切换批次' : '开始运输'}
        </Button>
        {device?.batchId && (
          <Button danger disabled={!canSubmit} onClick={() => openConfirmModal(null)}>
            结束运输
          </Button>
        )}
      </Space>
      <Modal
        title="确认变更运输批次"
        open={Boolean(confirm)}
        onOk={() => void applyBatchChange()}
        onCancel={() => {
          if (!busy) setConfirm(undefined)
        }}
        confirmLoading={busy}
        okButtonProps={{ disabled: !canSubmit || device?.version !== confirm?.version }}
        okText="确认变更"
        cancelText="取消"
      >
        <p>
          {confirm?.from ?? '空闲'} → {confirm?.to ?? '结束运输'}
        </p>
      </Modal>
    </section>
  )
}
