/**
 * 通用「查询构建器」模块的后端接口封装（按 src/server.cpp 真实契约，无 mock）。
 *
 *   GET  /api/meta/schemas?connection_id=<id>
 *   GET  /api/meta/tables?connection_id=<id>&schema=<schema>
 *   GET  /api/meta/columns?connection_id=<id>&schema=<schema>&table=<table>
 *   POST /api/query/build
 *        { connection_id, schema, tables:[{table,alias}],
 *          columns:[{table,column,function?,alias?}],
 *          joins:[{type,table:{table,alias},on:[{left,op,right}]}],
 *          where:[{column,op,value?,values?}], group_by:[], order_by:[{column,dir}],
 *          distinct, limit, offset, execute }
 *        返回 { ok, dialect, sql, columns?, rows?, elapsed_ms?, error? }
 *   POST /api/query
 *        { connection_id, sql }
 *        条件树含 OR 时 /api/query/build 的 where 只能表达 AND 列表，此时按方言在本地
 *        生成等价 SQL，再经真实 /api/query 校验 / 执行，返回同样的结果结构。
 */
import { rawFetch, enc } from '../../../../api'

export const SQL_KINDS = ['mysql', 'mariadb', 'postgres', 'sqlserver', 'oracle', 'sqlite']

export function isSqlConn(c) {
  return !!c && SQL_KINDS.indexOf(String(c.db || '').toLowerCase()) >= 0
}

export function txt(v) {
  return v == null ? '' : String(v)
}

/** 与参考页 __uvApiCall 一致：解析 JSON、保留 HTTP 状态与非 JSON 原始片段 */
export async function apiCall(path, opts = {}) {
  const r = await rawFetch(path, opts)
  const text = await r.text()
  let j
  try {
    j = text ? JSON.parse(text) : {}
  } catch (e) {
    const snippet = String(text == null ? '' : text).trim().slice(0, 200)
    j = { ok: false, error: '服务端返回非 JSON（HTTP ' + r.status + '）' + (snippet ? '：' + snippet : '') }
  }
  if (Array.isArray(j)) {
    j.__status = r.status
    return j
  }
  if (!j || typeof j !== 'object') {
    j = { ok: false, error: '服务端返回非对象 JSON（HTTP ' + r.status + '）' }
  }
  if (!r.ok && j.ok === undefined) j.ok = false
  j.__status = r.status
  return j
}

export function apiFailed(j) {
  if (!j) return true
  if (j.ok !== true) return true
  return typeof j.__status === 'number' && j.__status >= 400
}

export function fmtErr(e) {
  if (e && e.message) return e.message
  if (typeof e === 'string') return e
  return String(e || '操作失败')
}

export function errText(j, fallback) {
  const fb = fallback || '请求失败'
  if (Array.isArray(j)) return fb
  const status = (j && j.__status) ? Number(j.__status) : 0
  let msg = fb
  if (j) {
    if (j.error != null && j.error !== '') {
      msg = (typeof j.error === 'string') ? j.error : (j.error.message ? String(j.error.message) : String(j.error))
    } else if (j.message != null && j.message !== '') {
      msg = String(j.message)
    }
  }
  if (status >= 400 && String(msg).indexOf('HTTP') < 0) msg = String(msg) + '（HTTP ' + status + '）'
  return String(msg)
}

export function rawErr(j, fallback) {
  return errText(j, fallback || '操作失败')
}

function apiError(j, fallback) {
  const e = new Error(rawErr(j, fallback))
  if (j && j.__status) e.__status = j.__status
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
  if (apiFailed(j)) throw apiError(j, '读取库列表失败')
  let arr = j.schemas || j.items || []
  if (!Array.isArray(arr)) arr = []
  let out = arr.map(schemaNameOf).filter(Boolean)
  if (!out.length && dbname) out = [dbname]
  return out
}

export async function getTables(connectionId, schema) {
  const j = await apiCall('/api/meta/tables?' + enc({ connection_id: connectionId, schema: schema }))
  if (Array.isArray(j)) return j.map(tableNameOf).filter(Boolean)
  if (apiFailed(j)) throw apiError(j, '读取表列表失败')
  const arr = j.tables || j.items || []
  if (!Array.isArray(arr)) return []
  return arr.map(tableNameOf).filter(Boolean)
}

export async function getColumns(connectionId, schema, table) {
  const j = await apiCall('/api/meta/columns?' + enc({
    connection_id: connectionId,
    schema: schema,
    table: table
  }))
  if (apiFailed(j)) throw apiError(j, '读取字段列表失败')
  const arr = Array.isArray(j.columns) ? j.columns : (Array.isArray(j.items) ? j.items : [])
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

export function buildQuery(body) {
  return apiCall('/api/query/build', { method: 'POST', body })
}

/** 含 OR / 复杂条件树时的真实执行 / 校验入口（POST /api/query） */
export function executeSql(connectionId, sql) {
  return apiCall('/api/query', { method: 'POST', body: { connection_id: connectionId, sql: sql } })
}

/** 复制文本：优先 Clipboard API，降级 textarea + execCommand（与参考页 copyText 一致） */
export async function copyText(text) {
  const s = String(text == null ? '' : text)
  try {
    if (navigator.clipboard && navigator.clipboard.writeText) {
      await navigator.clipboard.writeText(s)
      return true
    }
  } catch (e) {}
  try {
    const ta = document.createElement('textarea')
    ta.value = s
    ta.setAttribute('readonly', '')
    ta.style.position = 'fixed'
    ta.style.left = '-9999px'
    ta.style.opacity = '0'
    document.body.appendChild(ta)
    ta.select()
    try { ta.setSelectionRange(0, ta.value.length) } catch (e) {}
    const ok = document.execCommand('copy')
    ta.remove()
    return !!ok
  } catch (e2) {
    return false
  }
}
