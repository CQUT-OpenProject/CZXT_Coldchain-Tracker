import { expect, test } from 'vite-plus/test'
import app from '../worker/src/index'

test('Hono returns 404 for an unregistered path', async () => {
  const response = await app.request('/__unregistered__')
  expect(response.status).toBe(404)
})
