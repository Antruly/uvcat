/**
 * 通用「BI 图表」模块的后端接口封装（按 src/server.cpp 真实契约，无 mock）。
 *
 *   GET  /api/bi/charts            ?name=
 *   POST /api/bi/charts            { name, spec }
 *   POST /api/bi/charts/delete     { name }
 *   GET  /api/bi/dashboards        ?name=
 *   POST /api/bi/dashboards        { name, spec }
 *   POST /api/bi/dashboards/delete { name }
 *   POST /api/bi/query             { connection_id, chart } 或 { connection_id, chart_name }
 *   GET  /api/meta/schemas|tables|columns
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

export function nameOf(x) {
  if (typeof x === 'string') return x
  if (!x || typeof x !== 'object') return ''
  return txt(x.name || x.table || x.view || x.object_name || x.column_name)
}

export async function fetchCharts() {
  return apiCall('/api/bi/charts', { method: 'GET' })
}

export async function fetchChart(name) {
  return apiCall('/api/bi/charts?name=' + encodeURIComponent(name), { method: 'GET' })
}

export async function saveChart(body) {
  return apiCall('/api/bi/charts', { method: 'POST', body: body })
}

export async function deleteChart(name) {
  return apiCall('/api/bi/charts/delete', { method: 'POST', body: { name: name } })
}

export async function fetchDashboards() {
  return apiCall('/api/bi/dashboards', { method: 'GET' })
}

export async function saveDashboard(body) {
  return apiCall('/api/bi/dashboards', { method: 'POST', body: body })
}

export async function deleteDashboard(name) {
  return apiCall('/api/bi/dashboards/delete', { method: 'POST', body: { name: name } })
}

export async function queryBi(body) {
  return apiCall('/api/bi/query', { method: 'POST', body: body })
}

export async function fetchSchemaList(connectionId, dbname) {
  const j = await apiCall('/api/meta/schemas?' + enc({ connection_id: connectionId }))
  if (Array.isArray(j)) return j.map(x => typeof x === 'string' ? x : ((x && (x.name || x.schema || x.database)) || '')).filter(Boolean)
  if (!j || j.ok === false) throw new Error(rawErr(j, '读取库列表失败'))
  let arr = j.schemas || j.items || []
  if (!Array.isArray(arr)) arr = []
  let out = arr.map(x => typeof x === 'string' ? x : ((x && (x.name || x.schema || x.database)) || '')).filter(Boolean)
  if (!out.length && dbname) out = [dbname]
  return out
}

export async function fetchTableList(connectionId, schema) {
  const j = await apiCall('/api/meta/tables?' + enc({ connection_id: connectionId, schema: schema }))
  if (Array.isArray(j)) return j.map(nameOf).filter(Boolean)
  if (!j || j.ok === false) throw new Error(rawErr(j, '读取表列表失败'))
  const arr = j.tables || j.items || []
  if (!Array.isArray(arr)) return []
  return arr.map(nameOf).filter(Boolean)
}

export async function fetchColumnList(connectionId, schema, table) {
  let j = await apiCall('/api/meta/columns?' + enc({ connection_id: connectionId, schema: schema, table: table }))
  if (Array.isArray(j)) j = { ok: true, columns: j }
  if (!j || j.ok === false) throw new Error(rawErr(j, '读取字段列表失败'))
  const arr = Array.isArray(j.columns) ? j.columns : (Array.isArray(j.items) ? j.items : [])
  return arr.map(c => {
    if (typeof c === 'string') return { name: c, type: '' }
    c = c || {}
    return {
      name: txt(c.name),
      type: txt(c.column_type || c.type || c.data_type)
    }
  }).filter(c => !!c.name)
}
