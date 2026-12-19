import { defineConfig } from 'vite'
import vue from '@vitejs/plugin-vue'
import path from 'node:path'
import fs from 'node:fs'

// 参考效果页只保留在仓库（design-system/uvcat/preview.html）与 public 源码中，不进入构建产物/发布包。
function omitReferenceHtml() {
  return {
    name: 'omit-reference-html',
    closeBundle() {
      const out = path.resolve(__dirname, '../web')
      for (const f of ['reference.html']) {
        try { fs.rmSync(path.join(out, f), { force: true }) } catch {}
      }
    }
  }
}

export default defineConfig({
  plugins: [vue(), omitReferenceHtml()],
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
