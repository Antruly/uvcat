/**
 * 通用「数据脱敏」模块的后端接口封装（按 src/server.cpp 真实契约，无 mock）。
 *
 *   GET  /api/meta/schemas|tables|columns
 *   GET  /api/mask/templates?name=
 *   POST /api/mask/templates { name, description, spec } / { name, spec }
 *   POST /api/mask/templates/activate { name }
 *   POST /api/mask/templates/delete { name }
 *   POST /api/mask/templates/scan { connection_id, schema, tables?, global_keywords?,
 *                                   save?, activate?, name?, description? }
 *   POST /api/mask/table   { connection_id, schema, table, columns, where?,
 *                            dry_run, use_transaction, continue_on_error,
 *                            max_rows, sample_limit }
 *   POST /api/mask/database { connection_id, schema, tables?, salt?, dry_run,
 *                             use_transaction, continue_on_error, auto_rules,
 *                             max_rows, sample_limit }
 *   POST /api/mask/transfer { source, target, columns?, where?, truncate, dry_run,
 *                             seed, batch_size, sample_limit, use_transaction,
 *                             continue_on_error, max_rows }
 *   GET  /api/privacy
 *   POST /api/privacy { enabled, template }
 *   GET  /api/profiles?kind=mask
 *   POST /api/profiles { kind, name, spec }
 *   POST /api/profiles/delete { kind, name }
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

function schemaNameOf(x) {
  if (typeof x === 'string') return x
  if (!x || typeof x !== 'object') return ''
  return txt(x.name || x.schema || x.database)
}

function tableNameOf(x) {
  if (typeof x === 'string') return x
  if (!x || typeof x !== 'object') return ''
  return txt(x.name || x.table || x.view || x.object_name)
}

export async function getSchemas(connectionId) {
  const j = await apiCall('/api/meta/schemas?' + enc({ connection_id: connectionId }))
  if (Array.isArray(j)) return j.map(schemaNameOf).filter(Boolean)
  if (!j || j.ok === false) throw new Error(rawErr(j, '读取库列表失败'))
  const arr = j.schemas || j.items || []
  return (Array.isArray(arr) ? arr : []).map(schemaNameOf).filter(Boolean)
}

export async function getTables(connectionId, schema) {
  const j = await apiCall('/api/meta/tables?' + enc({ connection_id: connectionId, schema: schema }))
  if (Array.isArray(j)) return j.map(tableNameOf).filter(Boolean)
  if (!j || j.ok === false) throw new Error(rawErr(j, '读取表列表失败'))
  const arr = j.tables || j.items || []
  return (Array.isArray(arr) ? arr : []).map(tableNameOf).filter(Boolean)
}

export async function getColumns(connectionId, schema, table) {
  let j = await apiCall('/api/meta/columns?' + enc({ connection_id: connectionId, schema: schema, table: table }))
  if (Array.isArray(j)) j = { ok: true, columns: j }
  if (!j || j.ok === false) throw new Error(rawErr(j, '读取字段列表失败'))
  const arr = Array.isArray(j.columns) ? j.columns : (Array.isArray(j.items) ? j.items : [])
  return arr.map(c => {
    if (typeof c === 'string') {
      return { name: c, data_type: '', column_type: '', type: '', nullable: '', key: '', comment: '' }
    }
    c = c || {}
    return {
      name: txt(c.name),
      data_type: txt(c.data_type),
      column_type: txt(c.column_type),
      type: txt(c.column_type || c.type || c.data_type),
      nullable: c.nullable == null ? '' : String(c.nullable),
      key: txt(c.key),
      comment: txt(c.comment)
    }
  }).filter(c => !!c.name)
}

export function fetchTemplates() {
  return apiCall('/api/mask/templates')
}

export function fetchTemplate(name) {
  return apiCall('/api/mask/templates?' + enc({ name: name }))
}

export function saveTemplate(body) {
  return apiCall('/api/mask/templates', { method: 'POST', body: body })
}

export function activateTemplate(name) {
  return apiCall('/api/mask/templates/activate', { method: 'POST', body: { name: name } })
}

export function deleteTemplate(name) {
  return apiCall('/api/mask/templates/delete', { method: 'POST', body: { name: name } })
}

export function scanTemplates(body) {
  return apiCall('/api/mask/templates/scan', { method: 'POST', body: body })
}

export function maskTable(body) {
  return apiCall('/api/mask/table', { method: 'POST', body: body })
}

export function maskDatabase(body) {
  return apiCall('/api/mask/database', { method: 'POST', body: body })
}

export function maskTransfer(body) {
  return apiCall('/api/mask/transfer', { method: 'POST', body: body })
}

export function fetchSecurityRoles() {
  return apiCall('/api/security/roles')
}

export function fetchPrivacy() {
  return apiCall('/api/privacy')
}

export function savePrivacy(body) {
  return apiCall('/api/privacy', { method: 'POST', body: body })
}

export function listProfiles(kind) {
  return apiCall('/api/profiles?' + enc({ kind: kind }))
}

export function saveProfile(kind, name, spec) {
  return apiCall('/api/profiles', { method: 'POST', body: { kind: kind, name: name, spec: spec } })
}

export function deleteProfile(kind, name) {
  return apiCall('/api/profiles/delete', { method: 'POST', body: { kind: kind, name: name } })
}
