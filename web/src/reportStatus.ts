// A normal batch spans 30 seconds. Allow for delivery and polling latency.
export function reportStatus(
  now: number,
  receivedAt?: number,
  sampledAt?: number | null,
  failed = false
) {
  if (failed) return ['状态未知', 'default'] as const
  if (receivedAt == null) return ['等待设备', 'default'] as const
  if (now - receivedAt >= 90_000) return ['设备离线', 'error'] as const
  if (now - receivedAt >= 45_000) return ['上报延迟', 'warning'] as const
  if (sampledAt != null && now - sampledAt >= 60_000) return ['数据滞后', 'warning'] as const
  return ['设备在线', 'success'] as const
}
