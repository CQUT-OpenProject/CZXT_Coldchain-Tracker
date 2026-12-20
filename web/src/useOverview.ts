import { useState, useEffect, useCallback, useRef } from 'react'
import { api, readOverview, emptyOverview } from './api'
const refreshMs = 10_000
export function useOverview(selectedBatch: string, minutes: number) {
  const pending = useRef<AbortController | null>(null)
  const [data, setData] = useState(emptyOverview)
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
      const data = await readOverview(selectedBatch, minutes, signal)
      if (signal.aborted) return
      setData(data)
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

  function resetWindow(change: 'batch' | 'duration') {
    pending.current?.abort()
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
