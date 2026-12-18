import { defineConfig } from 'vite'
import vue from '@vitejs/plugin-vue'
import path from 'node:path'

export default defineConfig({
  plugins: [vue()],
  base: '/static/',
  server: {
    port: 5173,
    proxy: {
      '/api': 'http://127.0.0.1:8730',
      '/mcp': 'http://127.0.0.1:8730'
    }
  },
  build: {
    outDir: path.resolve(__dirname, '../web'),
    emptyOutDir: true
  }
})
