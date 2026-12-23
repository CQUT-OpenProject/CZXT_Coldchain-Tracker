/*
 * 监控看板数据轮询 Hook：
 * - 每 10 秒自动刷新所选批次与统计时长下的最新概览数据；
 * - 使用 AbortController 取消过期请求，避免快速切换批次/时间范围时旧响应覆盖新视图。
 */

import { useState, useEffect, useCallback, useRef } from 'react'
import { api, readOverview, emptyOverview } from './api'

const REFRESH_INTERVAL_MS = 10_000

export function useOverview(selectedBatch: string, minutes: number) {
  const pendingRequest = useRef<AbortController | null>(null)
  const [data, setData] = useState(emptyOverview)
  const [error, setError] = useState('')
  const [loading, setLoading] = useState(true)
  const [refreshing, setRefreshing] = useState(false)
  const [updatedAt, setUpdatedAt] = useState<number | null>(null)

  const refresh = useCallback(async () => {
    pendingRequest.current?.abort()
    if (!api) {
      setError('尚未配置监控设备，请联系管理员完成绑定')
      setLoading(false)
      setRefreshing(false)
      return
    }

    const controller = new AbortController()
    pendingRequest.current = controller
    const { signal } = controller
    setRefreshing(true)

    try {
      const next = await readOverview(selectedBatch, minutes, signal)
      if (signal.aborted) return
      setData(next)
      setUpdatedAt(Date.now())
      setError('')
    } catch (cause) {
      if (signal.aborted) return
      setError(cause instanceof Error ? cause.message : '无法读取设备数据')
    } finally {
      if (!signal.aborted) {
        pendingRequest.current = null
        setLoading(false)
        setRefreshing(false)
      }
    }
  }, [selectedBatch, minutes])

  useEffect(() => {
    void refresh()
    const timer = window.setInterval(() => {
      // 上一次请求仍在途时跳过本次定时触发，避免请求堆积
      if (!pendingRequest.current) void refresh()
    }, REFRESH_INTERVAL_MS)
    return () => {
      pendingRequest.current?.abort()
      window.clearInterval(timer)
    }
  }, [refresh])

  // 切换批次或统计时长时清空旧窗口曲线并进入加载态，同时保留批次下拉列表选项
  function resetWindow(change: 'batch' | 'duration') {
    pendingRequest.current?.abort()
    setLoading(true)
    setData((previous) => ({
      ...emptyOverview,
      batches: previous.batches,
      selected: change === 'batch' ? undefined : previous.selected,
      latest: change === 'batch' ? null : previous.latest
    }))
    setUpdatedAt(null)
    setError('')
  }

  return { ...data, error, loading, refreshing, updatedAt, refresh, resetWindow }
}
