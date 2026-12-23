/*
 * 顶栏采样新鲜度状态判定：
 * 设备常规上报周期为 30 秒，此处预留网络传输与前端 10 秒轮询余量：
 * - >= 90 秒未收到新包 -> 采样中断（error）
 * - >= 45 秒未收到新包 -> 上报延迟（warning）
 * - 采样发生时刻滞后当前 >= 60 秒 -> 数据滞后（warning，例如断网补传历史卷时）
 */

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
