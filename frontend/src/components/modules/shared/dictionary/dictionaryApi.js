/**
 * 通用「数据字典」模块的后端接口封装（按 src/server.cpp 真实契约，无 mock）。
 *
 *   GET  /api/meta/schemas?connection_id=
 *   POST /api/dictionary { connection_id, schema, format, tables?, output_file?,
 *                          include_views, include_routines, include_triggers,
 *                          include_indexes, include_foreign_keys }
 *
 * 后端真实入口只有 POST /api/dictionary（没有 /api/dictionary/export）；
 * format 支持 markdown（md 别名）/ html / json / csv，output_file 写盘 0600。
 */
import { rawFetch, enc } from '../../../../api'

export const FORMATS = [
  { value: 'markdown', label: 'Markdown' },
  { value: 'html', label: 'HTML' },
  { value: 'json', label: 'JSON' },
  { value: 'csv', label: 'CSV' }
]

export function formatLabel(v) {
  const f = FORMATS.find(x => x.value === v)
  return f ? f.label : txt(v)
}

export function formatExt(v) {
  const s = String(v || '').toLowerCase()
  if (s === 'markdown' || s === 'md') return 'md'
  if (s === 'html') return 'html'
  if (s === 'json') return 'json'
  if (s === 'csv') return 'csv'
  return s || 'txt'
}

export function formatMime(v) {
  const s = String(v || '').toLowerCase()
  if (s === 'html') return 'text/html;charset=utf-8'
  if (s === 'json') return 'application/json;charset=utf-8'
  if (s === 'csv') return 'text/csv;charset=utf-8'
  return 'text/markdown;charset=utf-8'
}

/** tables 子集输入框：支持英文/中文逗号、顿号、分号与空白分隔，去重保序 */
export function parseTablesInput(s) {
  const out = []
  const seen = {}
  String(s == null ? '' : s).split(/[\s,，、;；]+/).forEach(x => {
    const name = x.trim()
    if (!name || seen[name]) return
    seen[name] = true
    out.push(name)
  })
  return out
}

/** 与参考页 __uvApiCall 一致：解析 JSON 并保留 HTTP 状态供错误原文展示 */
export async function apiCall(path, opts = {}) {
  const r = await rawFetch(path, opts)
  const text = await r.text()
  let j
  try {
    j = text ? JSON.parse(text) : {}
  } catch (e) {
    j = { ok: false, error: '服务端返回非 JSON（HTTP ' + r.status + '）' }
  }
  if (!r.ok && j && j.ok === undefined) j.ok = false
  if (j && typeof j === 'object') j.__status = r.status
  return j
}

export function txt(v) {
  return v == null ? '' : String(v)
}

export function num(v) {
  return (v == null || v === '') ? 0 : v
}

export function fmtErr(e) {
  if (e && e.message) return e.message
  if (typeof e === 'string') return e
  return String(e || '操作失败')
}

export function rawErr(j, fallback) {
  const status = (j && j.__status) ? j.__status : 0
  if (j && j.error != null && j.error !== '') {
    let e = String(j.error)
    if (status >= 400 && e.indexOf('HTTP ' + status) < 0) e += '（HTTP ' + status + '）'
    return e
  }
  if (status) return fallback + '（HTTP ' + status + '）'
  return fallback
}

export function errPrefix(code) {
  code = code ? String(code) : ''
  if (code === 'unsupported') return '该后端不支持（unsupported）：'
  if (code) return '[' + code + '] '
  return ''
}

export async function getSchemas(connectionId) {
  const j = await apiCall('/api/meta/schemas?' + enc({ connection_id: connectionId }))
  if (Array.isArray(j)) return j
  if (!j || j.ok === false) throw new Error(rawErr(j, '读取库列表失败'))
  let arr = j.schemas || j.items || []
  if (!Array.isArray(arr)) arr = []
  return arr.map(x => {
    return typeof x === 'string' ? x : ((x && (x.name || x.schema || x.database)) || '')
  }).filter(Boolean)
}

export function requestDictionary(body) {
  return apiCall('/api/dictionary', { method: 'POST', body })
}
