/**
 * 通用「服务器监控」模块的后端接口封装（按 src/server.cpp 真实契约，无 mock）。
 *
 *   GET  /api/admin/monitor          ?connection_id=&history=
 *   GET  /api/admin/monitor/history  ?connection_id=&limit=
 *   GET  /api/admin/processes        ?connection_id=&limit=
 *   POST /api/admin/kill_process     { connection_id, id }
 *   GET  /api/admin/variables        ?connection_id=&q=&limit=
 *   POST /api/admin/set_variable     { connection_id, name, value }
 *   GET  /api/admin/status           ?connection_id=&q=&limit=
 *   GET  /api/admin/locks            ?connection_id=&limit=
 *   GET  /api/admin/slow_queries     ?connection_id=&limit=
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

export function fmtErr(e) {
  if (e && e.message) return e.message
  if (typeof e === 'string') return e
  return String(e || '操作失败')
}

export function fetchMonitor(cid) {
  return apiCall('/api/admin/monitor?' + enc({ connection_id: cid }))
}

export function fetchMonitorHistory(cid, limit = 60) {
  return apiCall('/api/admin/monitor/history?' + enc({ connection_id: cid, limit }))
}

export function fetchProcesses(cid, limit = 200) {
  return apiCall('/api/admin/processes?' + enc({ connection_id: cid, limit }))
}

export function killProcess(cid, id) {
  return apiCall('/api/admin/kill_process', { method: 'POST', body: { connection_id: cid, id: String(id) } })
}

export function fetchVariables(cid, q = '', limit = 200) {
  return apiCall('/api/admin/variables?' + enc({ connection_id: cid, q: q || '', limit }))
}

export function setVariable(cid, name, value) {
  return apiCall('/api/admin/set_variable', { method: 'POST', body: { connection_id: cid, name, value } })
}

export function fetchStatus(cid, q = '', limit = 200) {
  return apiCall('/api/admin/status?' + enc({ connection_id: cid, q: q || '', limit }))
}

export function fetchLocks(cid, limit = 200) {
  return apiCall('/api/admin/locks?' + enc({ connection_id: cid, limit }))
}

export function fetchSlowQueries(cid, limit = 20) {
  return apiCall('/api/admin/slow_queries?' + enc({ connection_id: cid, limit }))
}
