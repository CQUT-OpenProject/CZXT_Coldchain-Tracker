declare module '*.css'

interface ImportMetaEnv {
  readonly VITE_DEVICE_ID?: string
}

interface ImportMeta {
  readonly env: ImportMetaEnv
}
