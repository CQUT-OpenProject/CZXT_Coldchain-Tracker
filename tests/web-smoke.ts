// VITE_DEVICE_ID=demo-01 vp run dev 后执行。浏览器仅访问本机，拦截所有管理操作。
import assert from 'node:assert/strict'
import { chromium } from 'playwright'
import examples from '../docs/api/examples.json' with { type: 'json' }

const routes: Record<string, unknown> = examples
const browser = await chromium.launch({ channel: process.env.CHROME_CHANNEL || 'chrome' })
try {
  for (const [width, colorScheme] of [
    [1280, 'light'],
    [360, 'dark']
  ] as const) {
    const page = await browser.newPage({ viewport: { width, height: 900 }, colorScheme })
    const errors: string[] = []
    page.on('pageerror', (e) => errors.push(e.message))
    let online = false
    let sent = 0
    await page.route('**/api/**', (route) => {
      const req = route.request()
      const path = new URL(req.url()).pathname.split('/').pop() ?? ''
      assert(req.url().includes('/devices/demo-01/'))
      if (path === 'operations') {
        sent++
        const body = req.postDataJSON() as { batchId: string; expectedVersion: number }
        assert.equal(body.batchId, 'trip-02')
        assert.equal(body.expectedVersion, 1)
        return route.fulfill({
          status: 202,
          json: {
            ...body,
            status: 'pending',
            submitted: Date.now(),
            expiresAtMs: Date.now() + 40000,
            effectiveAtMs: null,
            sent: true
          }
        })
      }
      const json =
        path === 'state'
          ? {
              online,
              writable: online,
              version: 1,
              batchId: 'trip-01',
              remainingMs: online ? 25000 : 0,
              last: null
            }
          : path === 'batches'
            ? {
                items: [
                  {
                    batchId: 'trip-01',
                    deviceId: 'demo-01',
                    status: 'active',
                    startedAtMs: 1,
                    endedAtMs: null
                  }
                ],
                nextCursor: null
              }
            : routes[path]
      return route.fulfill({ json })
    })
    await page.goto('http://127.0.0.1:' + (process.env.WEB_TEST_PORT ?? '5173') + '/')
    await page.getByText('设备离线', { exact: true }).first().waitFor({ timeout: 10000 })
    const input = page.getByLabel('新批次编号')
    assert(await input.isDisabled())
    online = true
    await page.reload()
    await page.getByText('设备在线', { exact: true }).waitFor({ timeout: 10000 })
    await input.fill('trip-02')
    await page.getByRole('button', { name: '切换批次' }).click({ timeout: 5000 })
    assert.equal(sent, 0)
    await page.getByRole('button', { name: '确认变更' }).click({ timeout: 5000 })
    await page.getByRole('dialog').waitFor({ state: 'hidden' })
    assert.equal(sent, 1)
    assert.equal(await page.getByText('无法更新数据').count(), 0)
    assert.deepEqual(errors, [])
    assert(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth))
    await page.screenshot({ path: `build/web-${width}.png` })
    console.log(width, colorScheme, 'OK')
    await page.close()
  }
} finally {
  await browser.close()
}
