/**
 * 通用「任务调度」模块的后端接口封装（按 src/server.cpp 真实契约，无 mock）。
 *
 *   GET  /api/schedule/list
 *   POST /api/schedule/add     { name, kind, connection_id, schema, interval_sec, enabled, ... }
 *   POST /api/schedule/remove  { id }
 *   POST /api/schedule/enable  { id, enabled }
 *   POST /api/schedule/run_now { id }
 *   GET  /api/tasks/runs       ?task_id=&status=&source=&limit=&before_id=&offset=
 *   POST /api/tasks/runs/clear {}
 *   GET  /api/meta/schemas     ?connection_id=
 *   GET  /api/transfer/templates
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
  if (!r.ok && j && typeof j === 'object' && j.ok === undefined) j.ok = false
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

export function listSchedules() {
  return apiCall('/api/schedule/list')
}

export function addSchedule(body) {
  return apiCall('/api/schedule/add', { method: 'POST', body })
}

export function removeSchedule(id) {
  return apiCall('/api/schedule/remove', { method: 'POST', body: { id } })
}

export function enableSchedule(id, enabled) {
  return apiCall('/api/schedule/enable', { method: 'POST', body: { id, enabled: !!enabled } })
}

export function runScheduleNow(id) {
  return apiCall('/api/schedule/run_now', { method: 'POST', body: { id } })
}

export function listTaskRuns(params) {
  const q = enc(params || {})
  return apiCall('/api/tasks/runs' + (q ? '?' + q : ''))
}

export function clearTaskRuns() {
  return apiCall('/api/tasks/runs/clear', { method: 'POST', body: {} })
}

export function fetchSchemasRaw(cid) {
  return apiCall('/api/meta/schemas?' + enc({ connection_id: cid }))
}

export function fetchTransferTemplates() {
  return apiCall('/api/transfer/templates')
}
