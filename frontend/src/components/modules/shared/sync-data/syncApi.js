/**
 * 通用「数据同步传输」模块的后端接口与纯函数封装（按 src/server.cpp 真实契约，无 mock）。
 *
 * 后端接口：
 *   GET  /api/meta/schemas?connection_id=<id>
 *   GET  /api/meta/tables?connection_id=<id>&schema=<schema>
 *   POST /api/transfer/template
 *        { src_connection_id, dst_connection_id, src_schema, dst_schema,
 *          tables?, structure, data, create_tables, truncate, auto_map,
 *          conflict, verify_content, where?, max_rows, batch_rows,
 *          save_as?, description? }
 *   返回 { ok, template:{source_schema,target_schema,source_backend,target_backend,
 *          include_structure,include_data,auto_map,create_tables,truncate,
 *          mask_enabled,mask_salt,conflict,verify_content,verify_sample_rows,
 *          where,max_rows,batch_rows,warnings:[],tables:[{source_table,target_table,
 *          target_exists,create_table,primary_key,warnings:[],unmapped_source,
 *          unmapped_target,create_ddl,columns:[{source_column,target_column,
 *          source_type,target_type,auto_mapped,mask_category}]}]},
 *          summary:{tables_total,create_tables,existing_tables,columns_total,warnings_total},
 *          saved_as? }
 *   POST /api/transfer/apply
 *        { src_connection_id, dst_connection_id, template?, template_name?,
 *          structure, data, async?, verify?, ... }
 *        异步：返回 { ok, accepted:true, job_id, state:"running" }
 *   GET  /api/transfer/jobs
 *    GET  /api/transfer/status?id=<job_id>
 *    POST /api/transfer/cancel  { id }
 *    POST /api/transfer/resume  { id, src_connection_id?, dst_connection_id? }
 *   GET  /api/transfer/templates
 *   GET  /api/transfer/templates?name=<name>
 *   POST /api/transfer/templates  { name, description?, template }
 *   POST /api/transfer/templates/delete  { name }
 *
 * 另外保留底层数据同步接口封装（供同域调用）：
 *   POST /api/sync/data
 *   POST /api/sync/smart
 *   POST /api/sync/structure
 */
import { rawFetch, enc } from '../../../../api'

export const SQL_KINDS = [
  'mysql', 'mariadb', 'postgres', 'postgresql', 'sqlserver', 'mssql', 'oracle', 'sqlite'
]

export const TYPE_NAME = {
  mysql: 'MySQL',
  mariadb: 'MariaDB',
  postgres: 'PostgreSQL',
  postgresql: 'PostgreSQL',
  oracle: 'Oracle',
  sqlserver: 'SQL Server',
  mssql: 'SQL Server',
  sqlite: 'SQLite',
  redis: 'Redis',
  mongo: 'MongoDB',
  mongodb: 'MongoDB'
}

export function txt(v) {
  return v == null ? '' : String(v)
}

export function pad2(n) {
  n = Number(n) || 0
  return (n < 10 ? '0' : '') + n
}

export function engineOf(c) {
  return String((c && c.db) || '').toLowerCase()
}

export function isSqlConn(c) {
  return !!c && SQL_KINDS.includes(engineOf(c))
}

export function connLabel(c) {
  const eng = engineOf(c)
  return txt(c && (c.name || c._apiName || c.id)) + ' · ' + (TYPE_NAME[eng] || eng || '—')
}

export function schemaNames(list) {
  const out = []
  ;(list || []).forEach(s => {
    const n = (s && typeof s === 'object') ? txt(s.name) : txt(s)
    if (n) out.push(n)
  })
  return out
}

export function tableNames(list) {
  const out = []
  ;(list || []).forEach(s => {
    const n = (s && typeof s === 'object') ? txt(s.name) : txt(s)
    if (n) out.push(n)
  })
  return out
}

export function fmtTime(ms) {
  const n = Number(ms)
  if (!isFinite(n) || n <= 0) return '—'
  const d = new Date(n)
  if (isNaN(d.getTime())) return '—'
  return d.getFullYear() + '-' + pad2(d.getMonth() + 1) + '-' + pad2(d.getDate()) + ' ' +
    pad2(d.getHours()) + ':' + pad2(d.getMinutes()) + ':' + pad2(d.getSeconds())
}

export function fmtElapsed(ms) {
  const n = Number(ms) || 0
  if (n < 1000) return Math.round(n) + ' ms'
  return (n / 1000).toFixed(1) + ' s'
}

export function fmtErr(e) {
  if (e && e.message) return e.message
  if (typeof e === 'string') return e
  return String(e || '操作失败')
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

export function rawErr(j, fallback) {
  const status = (j && j.__status) ? j.__status : 0
  if (j && j.error != null && j.error !== '') {
    let e = String(j.error)
    if (status >= 400 && e.indexOf('HTTP') < 0) e += '（HTTP ' + status + '）'
    return e
  }
  if (status) return fallback + '（HTTP ' + status + '）'
  return fallback
}

export function stateColor(st) {
  if (st === 'running') return 'y'
  if (st === 'done') return 'g'
  if (st === 'failed') return 'n'
  return 'n'
}

export function stateLabel(st) {
  if (st === 'running') return '运行中'
  if (st === 'done') return '已完成'
  if (st === 'failed') return '失败'
  if (st === 'cancelled') return '已取消'
  return txt(st || '未知')
}

export function fetchSchemas(connectionId) {
  return apiCall('/api/meta/schemas?' + enc({ connection_id: connectionId }))
}

export function fetchTables(connectionId, schema) {
  return apiCall('/api/meta/tables?' + enc({ connection_id: connectionId, schema: schema }))
}

export function buildTransferTemplate(body) {
  return apiCall('/api/transfer/template', { method: 'POST', body: body })
}

export function applyTransfer(body) {
  return apiCall('/api/transfer/apply', { method: 'POST', body: body })
}

export function listJobs() {
  return apiCall('/api/transfer/jobs')
}

export function jobStatus(id) {
  return apiCall('/api/transfer/status?id=' + encodeURIComponent(txt(id)))
}

export function cancelJob(id) {
  return apiCall('/api/transfer/cancel', { method: 'POST', body: { id: id } })
}

export function resumeJob(id, extra) {
  const body = { id: id }
  if (extra && extra.src_connection_id) body.src_connection_id = extra.src_connection_id
  if (extra && extra.dst_connection_id) body.dst_connection_id = extra.dst_connection_id
  return apiCall('/api/transfer/resume', { method: 'POST', body: body })
}

export function listTemplates() {
  return apiCall('/api/transfer/templates')
}

export function getTemplate(name) {
  return apiCall('/api/transfer/templates?name=' + encodeURIComponent(txt(name)))
}

export function saveTemplate(name, description, template) {
  return apiCall('/api/transfer/templates', {
    method: 'POST',
    body: { name: name, description: description || '', template: template }
  })
}

export function deleteTemplate(name) {
  return apiCall('/api/transfer/templates/delete', { method: 'POST', body: { name: name } })
}

/** 同步执行跨库传输（POST /api/transfer） */
export function runTransfer(body) {
  return apiCall('/api/transfer', { method: 'POST', body: body })
}

/** 数据同步（POST /api/sync/data，真实后端契约） */
export function syncData(body) {
  return apiCall('/api/sync/data', { method: 'POST', body: body })
}

/** 智能同步（POST /api/sync/smart，结构 + 数据自动同步） */
export function syncSmart(body) {
  return apiCall('/api/sync/smart', { method: 'POST', body: body })
}

/** 结构同步（POST /api/sync/structure，辅助接口） */
export function syncStructure(body) {
  return apiCall('/api/sync/structure', { method: 'POST', body: body })
}
