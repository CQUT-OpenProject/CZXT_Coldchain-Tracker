/*
 * 运输批次远程控制条：
 * - 每 5 秒轮询 /state 获取设备在线剩余时长、存储可写状态与最近操作回执；
 * - 只有设备在线、本地存储可写、且不存在未决操作（pending / uncertain）时才允许提交新指令；
 * - 提交时携带乐观锁 expectedVersion，防止多人并发操作或设备状态变化引起覆盖。
 */

import { ArrowRightOutlined } from '@ant-design/icons'
import { Button, Input, Modal } from 'antd'
import { useEffect, useState } from 'react'
import { ApiError, readState, submit, type DeviceState } from './api'

const RESERVED_BATCH_NAMES = ['board-diagnostics', 'host-diagnostics']

function getBatchValidationHint(name: string, currentBatchId: string | null | undefined) {
  if (!name) return ''
  if (RESERVED_BATCH_NAMES.includes(name)) return '该编号为系统诊断保留名称，请更换其他编号'
  if (currentBatchId && name === currentBatchId) return '新批次编号不能与当前在途批次相同'
  if (!/^[A-Za-z0-9_-]{1,24}$/.test(name)) return '请使用 1–24 位英文字母、数字、下划线或短横线'
  return ''
}

function renderOperationFeedback(lastOp: NonNullable<DeviceState['last']>) {
  const target = lastOp.batchId
  switch (lastOp.status) {
    case 'pending':
      return target ? (
        <>
          等待设备确认切换至 <code className="inline-code">{target}</code>
        </>
      ) : (
        '等待设备确认结束运输'
      )
    case 'uncertain':
      return target ? (
        <>
          切换至 <code className="inline-code">{target}</code> 状态待设备回报核实
        </>
      ) : (
        '结束运输状态待设备回报核实'
      )
    case 'applied':
      return target ? (
        <>
          设备已确认切换至 <code className="inline-code">{target}</code>
        </>
      ) : (
        '设备已确认结束运输'
      )
    case 'expired':
      return target ? (
        <>
          切换至 <code className="inline-code">{target}</code> 超时未生效
        </>
      ) : (
        '结束运输指令超时未生效'
      )
  }
}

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

  const validationHint = getBatchValidationHint(name, device?.batchId)
  const isBatchNameValid = Boolean(name) && !validationHint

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

  const feedbackNode = notice ? (
    <span>{notice}</span>
  ) : online && !device?.writable ? (
    <span>设备本地存储暂不可写，无法变更批次</span>
  ) : lastOp ? (
    renderOperationFeedback(lastOp)
  ) : null

  const onlineLabel = error || (online ? '设备在线' : '设备离线')

  return (
    <section className="trip-strip" aria-label="批次管理">
      <div className="trip-strip-main">
        <div className="trip-strip-status">
          <span className={`online-pill ${online ? 'is-online' : 'is-offline'}`}>
            <span className="online-dot" aria-hidden="true" />
            <span>{onlineLabel}</span>
          </span>

          <div className="trip-active-info">
            <span className="trip-active-caption">
              {!device ? '当前状态' : device.batchId ? '当前在途批次' : '运输状态'}
            </span>
            <strong className="trip-active-value">
              {!device ? '等待核实' : device.batchId ? device.batchId : '暂无进行中的运输'}
            </strong>
          </div>
        </div>

        <div className="trip-strip-controls">
          <Input
            className="trip-batch-input"
            value={name}
            disabled={!canSubmit}
            allowClear
            onChange={(e) => setName(e.target.value)}
            aria-label="新批次编号"
            maxLength={24}
            placeholder="输入新批次编号"
            aria-invalid={Boolean(validationHint)}
            status={validationHint ? 'error' : undefined}
          />
          <div className="trip-strip-actions">
            <Button
              disabled={!canSubmit || !isBatchNameValid}
              onClick={() => openConfirmModal(name)}
            >
              {device?.batchId ? '切换批次' : '开始运输'}
            </Button>
            {device?.batchId && (
              <Button danger disabled={!canSubmit} onClick={() => openConfirmModal(null)}>
                结束运输
              </Button>
            )}
          </div>
        </div>
      </div>

      {(feedbackNode || validationHint) && (
        <div className="trip-strip-footer">
          {feedbackNode && (
            <div role="status" className={`batch-feedback ${hasPendingOp ? 'is-pending' : ''}`}>
              {feedbackNode}
            </div>
          )}
          {validationHint && (
            <div role="alert" className="batch-validation-hint">
              {validationHint}
            </div>
          )}
        </div>
      )}

      <Modal
        title="确认变更运输批次"
        open={Boolean(confirm)}
        onOk={() => void applyBatchChange()}
        onCancel={() => {
          if (!busy) setConfirm(undefined)
        }}
        confirmLoading={busy}
        okButtonProps={{
          danger: confirm?.to === null,
          disabled: !canSubmit || device?.version !== confirm?.version
        }}
        okText="确认变更"
        cancelText="取消"
      >
        <div className="confirm-transition">
          <div className="confirm-node">
            <span>当前状态</span>
            <strong>{confirm?.from ?? '空闲'}</strong>
          </div>
          <ArrowRightOutlined className="confirm-arrow" aria-hidden="true" />
          <div className="confirm-node">
            <span>目标状态</span>
            <strong className={confirm?.to === null ? 'is-danger' : ''}>
              {confirm?.to ?? '结束运输'}
            </strong>
          </div>
        </div>
        <p className="confirm-hint">
          指令下发后，设备将封存当前日志卷并以 A/B 双区写入新状态，确认回报后正式生效。
        </p>
      </Modal>
    </section>
  )
}
