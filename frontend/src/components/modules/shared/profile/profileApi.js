/**
 * 通用「数据剖析」模块的后端接口封装（按 src/server.cpp 真实契约，无 mock）。
 *
 *   GET  /api/meta/schemas?connection_id=
 *   GET  /api/meta/tables?connection_id=&schema=
 *   GET  /api/meta/columns?connection_id=&schema=&table=
 *   POST /api/profile/table { connection_id, schema, table, columns,
 *                             where, sample_limit, top_n }
 *   GET  /api/profiles?kind=mask
 *   POST /api/profiles { kind:"mask", name, spec }
 *   POST /api/profiles/delete { kind:"mask", name }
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
    j = { ok: false, error: '服务端返回非 JSON（HTTP ' + r.status + '）：' + String(text || '').slice(0, 200) }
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

export function errPrefix(code) {
  code = code ? String(code) : ''
  if (code === 'unsupported') return '该后端不支持（unsupported）：'
  if (code && code !== 'failed') return '[' + code + '] '
  return ''
}

/** 将后端错误包装为带 HTTP 状态与 code 的 Error，供元数据加载原样展示 */
export function apiError(j, fallback) {
  const msg = rawErr(j, fallback)
  const e = new Error(msg)
  if (j && j.__status) e.__status = j.__status
  if (j && j.code) e.__code = String(j.code)
  return e
}

function schemaNameOf(x) {
  return typeof x === 'string' ? x : ((x && (x.name || x.schema || x.database)) || '')
}

function tableNameOf(x) {
  if (typeof x === 'string') return x
  if (!x || typeof x !== 'object') return ''
  return txt(x.name || x.table || x.view || x.object_name)
}

export async function getSchemas(connectionId, dbname) {
  const j = await apiCall('/api/meta/schemas?' + enc({ connection_id: connectionId }))
  if (Array.isArray(j)) return j.map(schemaNameOf).filter(Boolean)
  if (!j || j.ok === false) throw apiError(j, '读取库列表失败')
  let arr = j.schemas || j.items || []
  if (!Array.isArray(arr)) arr = []
  let out = arr.map(schemaNameOf).filter(Boolean)
  if (!out.length && dbname) out = [dbname]
  return out
}

export async function getTables(connectionId, schema) {
  const j = await apiCall('/api/meta/tables?' + enc({ connection_id: connectionId, schema: schema }))
  if (Array.isArray(j)) return j.map(tableNameOf).filter(Boolean)
  if (!j || j.ok === false) throw apiError(j, '读取表列表失败')
  const arr = j.tables || j.items || []
  if (!Array.isArray(arr)) return []
  return arr.map(tableNameOf).filter(Boolean)
}

export async function getColumns(connectionId, schema, table) {
  const j = await apiCall('/api/meta/columns?' + enc({ connection_id: connectionId, schema: schema, table: table }))
  if (!j || j.ok === false) throw apiError(j, '读取字段列表失败')
  let arr = Array.isArray(j.columns) ? j.columns : (Array.isArray(j.items) ? j.items : [])
  return arr.map(c => {
    if (typeof c === 'string') return { name: c, type: '', nullable: '', key: '', comment: '' }
    c = c || {}
    return {
      name: txt(c.name),
      type: txt(c.column_type || c.type || c.data_type),
      nullable: c.nullable,
      key: txt(c.key),
      comment: txt(c.comment)
    }
  }).filter(c => !!c.name)
}

export function profileTable(body) {
  return apiCall('/api/profile/table', { method: 'POST', body: body })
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
