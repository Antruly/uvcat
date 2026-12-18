/**
 * 通用「数据字典」模块的后端接口封装（按 src/server.cpp 真实契约，无 mock）。
 *
 *   GET  /api/meta/schemas?connection_id=
 *   POST /api/dictionary { connection_id, schema, format, tables?, output_file?,
 *                          include_views, include_routines, include_triggers,
 *                          include_indexes, include_foreign_keys }
 */
import { rawFetch, enc } from '../../../../api'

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
