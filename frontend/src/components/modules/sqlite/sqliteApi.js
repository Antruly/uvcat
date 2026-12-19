/** SQLite 数据库功能模块（db-users / triggers）：真实后端调用与 SQLite 方言辅助（无 mock） */
import { rawFetch, enc } from '../../../api'

/** 解析 JSON 并保留 HTTP 状态，供错误原文展示（与参考页 __uvApiCall 一致） */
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

export function errText(e) {
  if (e == null) return '操作失败'
  if (typeof e === 'string') return e
  if (e.__status && (e.error || e.message)) return apiErr(e)
  if (e.message) return String(e.message)
  if (e.error) return String(e.error)
  return String(e)
}

/** 从 apiCall() 返回体中提取原始错误（优先原样返回后端 error 原文，保留 HTTP 状态） */
export function apiErr(j, fallback) {
  const status = (j && j.__status) ? j.__status : 0
  const withStatus = msg => {
    let e = String(msg)
    if (status >= 400 && e.indexOf('（HTTP ' + status + '）') < 0) {
      e += '（HTTP ' + status + '）'
    }
    return e
  }
  if (j && j.error != null && j.error !== '') {
    if (typeof j.error === 'string') return withStatus(j.error)
    if (j.error.message) return withStatus(j.error.message)
    try { return withStatus(JSON.stringify(j.error)) } catch (e) { return withStatus(String(j.error)) }
  }
  if (j && j.message != null && j.message !== '') return withStatus(j.message)
  const base = fallback || '后端返回失败'
  return status >= 400 ? withStatus(base) : base
}

/** 元数据错误：unsupported 明确标注，并保留 HTTP 状态 */
export function metaErr(j, fallback) {
  const code = (j && j.code != null) ? String(j.code) : ''
  let msg = apiErr(j, fallback)
  if (code === 'unsupported' && msg.indexOf('该后端不支持（unsupported）') < 0) {
    msg = '该后端不支持（unsupported）：' + msg
  }
  return msg
}

export function isSqliteConn(c) {
  return String((c && (c.db || c.kind)) || '').toLowerCase() === 'sqlite'
}

export function sqliteConnections(list, fallback) {
  const arr = (Array.isArray(list) ? list : []).filter(isSqliteConn)
  if (isSqliteConn(fallback) && fallback.id && !arr.some(c => c.id === fallback.id)) {
    return [fallback].concat(arr)
  }
  return arr
}

export function findSqliteConn(connsList, fallback, id) {
  const list = Array.isArray(connsList) ? connsList : []
  if (id) {
    const hit = list.find(c => c.id === id)
    if (hit) return hit
    if (isSqliteConn(fallback) && fallback.id === id) return fallback
  }
  return (isSqliteConn(fallback) ? fallback : null) || list[0] || null
}

/** SQLite 标识符双引号转义 */
export function qident(s) {
  return '"' + String(s == null ? '' : s).replace(/"/g, '""') + '"'
}

/** 解析返回体中的名称列表（兼容字符串数组与对象数组） */
export function parseNames(j, keys) {
  let arr = []
  for (const k of keys || []) {
    if (j && Array.isArray(j[k])) { arr = j[k]; break }
  }
  const out = []
  const seen = {}
  arr.forEach(x => {
    const nm = typeof x === 'string'
      ? x
      : (x && (x.name || x.table || x.table_name || x.schema || x.database)) || ''
    const s = String(nm || '').trim()
    if (s && !seen[s]) { seen[s] = true; out.push(s) }
  })
  return out
}

/** 从 SQLite 触发器记录/DDL 中解析时机（后端 SQLite 列表未填 timing/event 字段） */
export function parseTiming(row) {
  const t = String((row && row.timing) || '').trim()
  if (t) return t
  const ddl = String((row && row.ddl) || (row && row.statement) || '')
  const m = ddl.match(/\b(BEFORE|AFTER|INSTEAD\s+OF)\s+(?:INSERT|UPDATE|DELETE)\b/i) ||
    ddl.match(/\b(BEFORE|AFTER|INSTEAD\s+OF)\b/i)
  return m ? m[1].toUpperCase() : ''
}

export function parseEvent(row) {
  const e = String((row && row.event) || '').trim()
  if (e) return e
  const ddl = String((row && row.ddl) || (row && row.statement) || '')
  const m = ddl.match(/\b(?:BEFORE|AFTER|INSTEAD\s+OF)\s+(INSERT|UPDATE|DELETE)\b/i) ||
    ddl.match(/\b(INSERT|UPDATE|DELETE)\b/i)
  return m ? m[1].toUpperCase() : ''
}

export function normalizeTriggerRow(r) {
  const row = r || {}
  const name = String(row.name || '')
  const ddl = String(row.ddl || row.statement || '')
  return {
    name,
    table: String(row.table || ''),
    timing: parseTiming(row),
    event: parseEvent(row),
    statement: String(row.statement || ''),
    ddl,
    defText: ddl || String(row.statement || '')
  }
}

/* ---------- 元数据 ---------- */
export async function fetchUsers(cid) {
  return apiCall('/api/meta/users?' + enc({ connection_id: cid }))
}

export async function fetchSchemas(cid) {
  const j = await apiCall('/api/meta/schemas?' + enc({ connection_id: cid }))
  if (!j || j.ok === false) throw new Error(metaErr(j, '读取数据库列表失败'))
  return parseNames(j, ['schemas'])
}

export async function fetchTables(cid, schema) {
  const j = await apiCall('/api/meta/tables?' + enc({ connection_id: cid, schema: schema || 'main' }))
  if (!j || j.ok === false) throw new Error(apiErr(j, '读取表列表失败'))
  return parseNames(j, ['tables'])
}

export async function fetchTriggers(cid, schema) {
  return apiCall('/api/meta/triggers?' + enc({ connection_id: cid, schema: schema || 'main' }))
}

export async function alterTrigger(cid, payload) {
  return apiCall('/api/alter/trigger', {
    method: 'POST',
    body: Object.assign({ connection_id: cid }, payload || {})
  })
}
