import { expect, test } from 'vite-plus/test'
import { reportStatus } from '../web/src/reportStatus'

test('上报中断、积压数据到达及实时采样恢复', () => {
  expect(reportStatus(0)[0]).toBe('等待设备')
  expect(reportStatus(44999, 0)[0]).toBe('设备在线')
  expect(reportStatus(45000, 0)[0]).toBe('上报延迟')
  expect(reportStatus(90000, 0)[0]).toBe('设备离线')
  expect(reportStatus(137000, 136000, 30000)[0]).toBe('数据滞后')
  expect(reportStatus(140000, 139000, 135000)[0]).toBe('设备在线')
  expect(reportStatus(140000, 139000, 135000, true)[0]).toBe('状态未知')
})
