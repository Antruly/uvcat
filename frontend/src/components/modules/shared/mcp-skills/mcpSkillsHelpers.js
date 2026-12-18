/** 通用「MCP / Skills」模块的常量与纯函数（格式化、JSON-RPC 配置、结果处理、剪贴板） */
import { toast } from '../../../../store'

export function txt(v) {
  return v == null ? '' : String(v)
}

export function pad2(n) {
  n = Number(n) || 0
  return (n < 10 ? '0' : '') + n
}

export function fmtMs(ms) {
  const n = Number(ms)
  if (!isFinite(n) || n <= 0) return '—'
  const d = new Date(n)
  if (isNaN(d.getTime())) return '—'
  return d.getFullYear() + '-' + pad2(d.getMonth() + 1) + '-' + pad2(d.getDate()) + ' ' +
    pad2(d.getHours()) + ':' + pad2(d.getMinutes()) + ':' + pad2(d.getSeconds())
}

export function fmtTs(ts) {
  if (ts === null || ts === undefined || ts === '') return '—'
  if (typeof ts === 'number' || /^\d+$/.test(String(ts))) return fmtMs(ts)
  const s = String(ts)
  const d = new Date(s)
  if (!isNaN(d.getTime())) return fmtMs(d.getTime())
  const d2 = new Date(s.replace(' ', 'T'))
  if (!isNaN(d2.getTime())) return fmtMs(d2.getTime())
  return s
}

export function cellText(v) {
  if (v === null || v === undefined) return 'NULL'
  if (typeof v === 'object') return JSON.stringify(v)
  return String(v)
}

export function byteSize(text) {
  const s = txt(text)
  try { return new Blob([s]).size } catch (e) { return s.length }
}

export function emptyUploadFields() {
  return { name: '', title: '', desc: '', content: '' }
}

export function buildCfg(key, origin) {
  const o = (typeof origin === 'string' && origin) ? origin : ((typeof location !== 'undefined' && location.origin) ? location.origin : '')
  const k = txt(key).trim()
  const bearer = k ? (k.slice(0, 10) + '…') : 'uvc_your_api_key'
  const obj = {
    mcpServers: {
      uvcat: {
        type: 'http',
        url: o + '/mcp',
        headers: { Authorization: 'Bearer ' + bearer }
      }
    }
  }
  return JSON.stringify(obj, null, 2)
}

export function effectiveStructured(o) {
  if (!o) return null
  if (o.structured && typeof o.structured === 'object') return o.structured
  if (o.text) {
    try {
      const pv = JSON.parse(o.text)
      if (pv && typeof pv === 'object' && (Array.isArray(pv.rows) || Array.isArray(pv.columns))) return pv
    } catch (e) {}
  }
  return null
}

export function modalText(text) {
  const raw = txt(text)
  const truncated = raw.length > 20000
  let shown = truncated ? raw.slice(0, 20000) : raw
  if (!shown) shown = '（空）'
  if (truncated) shown += '\n…（已截断，全文共 ' + raw.length + ' 字符）'
  return shown
}

/** 与参考页 copyText 一致：优先 clipboard，不可用时退回 execCommand */
export function copyText(text) {
  const val = txt(text)
  function fallback() {
    try {
      const ta = document.createElement('textarea')
      ta.value = val
      ta.style.position = 'fixed'
      ta.style.opacity = '0'
      document.body.appendChild(ta)
      ta.select()
      const ok = document.execCommand('copy')
      ta.remove()
      toast(ok ? '已复制到剪贴板' : ('已复制：' + val.slice(0, 40)))
    } catch (e) {
      toast('已复制：' + val.slice(0, 40))
    }
  }
  try {
    if (navigator.clipboard && navigator.clipboard.writeText) {
      navigator.clipboard.writeText(val).then(() => toast('已复制到剪贴板'), fallback)
      return
    }
  } catch (e) {}
  fallback()
}
