import { resolve } from 'node:path'
import { cloudflare } from '@cloudflare/vite-plugin'
import react from '@vitejs/plugin-react'
import { defineConfig } from 'vite-plus'

export default defineConfig({
  plugins: [
    react(),
    cloudflare({
      configPath: resolve(process.env.COLDCHAIN_CONFIG || 'wrangler.jsonc'),
      remoteBindings: false,
      persistState: { path: resolve('.wrangler/state') }
    }),
    {
      name: 'exclude-local-worker-secrets',
      enforce: 'post',
      generateBundle: {
        order: 'post',
        handler(_, bundle) {
          delete bundle['.dev.vars']
        }
      }
    }
  ],
  build: {
    rolldownOptions: {
      output: {
        codeSplitting: {
          groups: [
            { name: 'react', test: /\/node_modules\/(react|react-dom|scheduler)\// },
            { name: 'validation', test: /\/node_modules\/zod\// },
            { name: 'controls', test: /\/node_modules\/@rc-component\// },
            { name: 'design', test: /\/node_modules\/(antd|@ant-design)\// }
          ]
        }
      }
    }
  },
  server: { host: '127.0.0.1' }
})
