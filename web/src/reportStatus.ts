// 常规批次跨度为 30 秒，这里预留传输与轮询延迟余量。
export function reportStatus(
  now: number,
  receivedAt?: number,
  sampledAt?: number | null,
  failed = false
) {
  if (failed) return ['状态未知', 'default'] as const
  if (receivedAt == null) return ['等待采样', 'default'] as const
  if (now - receivedAt >= 90_000) return ['采样中断', 'error'] as const
  if (now - receivedAt >= 45_000) return ['上报延迟', 'warning'] as const
  if (sampledAt != null && now - sampledAt >= 60_000) return ['数据滞后', 'warning'] as const
  return ['采样正常', 'success'] as const
}
