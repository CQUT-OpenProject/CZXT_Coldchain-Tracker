import { defineConfig } from 'vite-plus'

export default defineConfig({
  fmt: {
    singleQuote: true,
    semi: false,
    trailingComma: 'none',
    ignorePatterns: ['android/**', 'firmware/**', 'pnpm-lock.yaml']
  },
  lint: {
    jsPlugins: [{ name: 'vite-plus', specifier: 'vite-plus/oxlint-plugin' }],
    rules: { 'vite-plus/prefer-vite-plus-imports': 'error' },
    overrides: [
      { files: ['worker/src/**/*.ts'], rules: { 'typescript/no-floating-promises': 'error' } }
    ],
    options: { typeAware: true, typeCheck: true }
  }
})
