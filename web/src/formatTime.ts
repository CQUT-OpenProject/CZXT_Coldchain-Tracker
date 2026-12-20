export function formatTime(ms: number | null) {
  if (ms == null) return '时间未校准'
  return new Intl.DateTimeFormat('zh-CN', {
    month: '2-digit',
    day: '2-digit',
    hour: '2-digit',
    minute: '2-digit',
    second: '2-digit'
  }).format(ms)
}
