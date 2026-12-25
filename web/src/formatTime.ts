const fullTimeFormat = new Intl.DateTimeFormat('zh-CN', {
  month: '2-digit',
  day: '2-digit',
  hour: '2-digit',
  minute: '2-digit',
  second: '2-digit'
})

export const timeFormat = new Intl.DateTimeFormat('zh-CN', {
  hour: '2-digit',
  minute: '2-digit',
  second: '2-digit',
  hourCycle: 'h23'
})

export const shortTimeFormat = new Intl.DateTimeFormat('zh-CN', {
  hour: '2-digit',
  minute: '2-digit',
  hourCycle: 'h23'
})

export const dateFormat = new Intl.DateTimeFormat('zh-CN', { month: '2-digit', day: '2-digit' })

export function formatTime(ms: number | null) {
  return ms == null ? '时间未校准' : fullTimeFormat.format(ms)
}

export function formatClock(ms: number | null) {
  if (ms == null) return '时间未校准'
  const date = new Date(ms)
  const today = new Date()
  const sameDay =
    date.getFullYear() === today.getFullYear() &&
    date.getMonth() === today.getMonth() &&
    date.getDate() === today.getDate()
  return sameDay ? timeFormat.format(date) : fullTimeFormat.format(ms)
}

export function getTempZone(valueC: number, lowC: number, highC: number) {
  if (valueC < lowC) return { label: '低温超限', tone: 'info' } as const
  if (valueC > highC) return { label: '高温超限', tone: 'danger' } as const
  return { label: '合规区间', tone: 'success' } as const
}
