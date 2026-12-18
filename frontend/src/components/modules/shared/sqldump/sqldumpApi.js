/**
 * 通用「导出 SQL 文件」模块的真实后端封装与纯函数（按 src/server.cpp 契约，无 mock）。
 *
 * 后端接口：
 *   POST /api/connections/open      { name, password? } -> { ok, connection_id }
 *   GET  /api/meta/schemas?connection_id=<id>
 *   GET  /api/meta/tables?connection_id=<id>&schema=<schema>
 *   POST /api/table/export_sql      { connection_id, schema, tables:[], mode,
 *                                     drop, preview }
 *   返回 { ok, engine, schema, mode, preview, generated_at, content, bytes,
 *          tables, rows, preview_rows_per_table?, error? }
 *
 * 预览返回每表最多 12 行数据；下载走 preview:false 拿完整文件内容。
 */
import { rawFetch, enc } from '../../../../api'

export const PREVIEW_MAX_ROWS = 12
export const PREVIEW_MAX_CHARS = 16000
export const PREVIEW_MAX_LINES = 160

export const SQL_KINDS = ['mysql', 'mariadb', 'postgres', 'postgresql', 'oracle', 'sqlserver', 'mssql', 'sqlite']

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

export const MODES = [
  ['structure', '仅结构', '只导出 CREATE TABLE / 索引 / 注释'],
  ['both', '结构 + 数据', '建表语句 + INSERT 数据（默认）'],
  ['data', '仅数据', '只导出 INSERT 数据语句']
]

export function txt(v) {
  return v == null ? '' : String(v)
}

export function pad2(n) {
  n = Number(n) || 0
  return (n < 10 ? '0' : '') + n
}

export function fmtDateTime(d) {
  if (!(d instanceof Date)) d = d ? new Date(d) : new Date()
  if (isNaN(d.getTime())) d = new Date()
  return d.getFullYear() + '-' + pad2(d.getMonth() + 1) + '-' + pad2(d.getDate()) + ' ' +
    pad2(d.getHours()) + ':' + pad2(d.getMinutes()) + ':' + pad2(d.getSeconds())
}

export function stamp() {
  const d = new Date()
  return d.getFullYear() + pad2(d.getMonth() + 1) + pad2(d.getDate()) + '_' +
    pad2(d.getHours()) + pad2(d.getMinutes()) + pad2(d.getSeconds())
}

export function safePart(s) {
  return String(s == null ? '' : s).replace(/[^\w-]+/g, '_')
}

export function fileNameFor(schema, tables, mode) {
  const list = Array.isArray(tables) ? tables : []
  const part = list.length === 1 ? list[0] : 'database'
  return safePart(schema || 'db') + '_' + safePart(part) + '_' + mode + '_' + stamp() + '.sql'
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

export function fmtErr(e) {
  if (e && e.message) return e.message
  if (typeof e === 'string') return e
  return String(e || '操作失败')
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

export function normalizeEngine(c) {
  let e = String((c && c.db) || '').toLowerCase()
  if (e === 'mongodb') e = 'mongo'
  if (e === 'mssql') e = 'sqlserver'
  if (e === 'postgresql') e = 'postgres'
  return e || 'mysql'
}

export function engineOf(c) {
  return normalizeEngine(c)
}

export function engineName(c) {
  const e = normalizeEngine(c)
  return TYPE_NAME[e] || e
}

export function isSqlConn(c) {
  return !!c && SQL_KINDS.indexOf(normalizeEngine(c)) >= 0
}

export function isNoSqlEngine(c) {
  const e = normalizeEngine(c)
  return e === 'mongo' || e === 'redis'
}

export function connLabel(c) {
  return txt(c && (c.name || c.id)) + ' · ' + engineName(c)
}

export function schemaNames(list) {
  const out = []
  ;(list || []).forEach(s => {
    const n = (s && typeof s === 'object') ? txt(s.name || s.schema || s.database) : txt(s)
    if (n) out.push(n)
  })
  return out
}

export function tableNames(list) {
  const out = []
  ;(list || []).forEach(s => {
    const n = (s && typeof s === 'object')
      ? txt(s.name || s.table || s.view || s.object_name || s.collection)
      : txt(s)
    if (n) out.push(n)
  })
  return out
}

export function defaultSchema(conn, schemas, treeCurDb) {
  const names = schemaNames(schemas)
  if (!names.length) return ''
  try {
    if (treeCurDb && treeCurDb.connId === conn.id && treeCurDb.name &&
        names.indexOf(treeCurDb.name) >= 0) {
      return treeCurDb.name
    }
  } catch (e) {}
  const def = txt(conn && (conn.dbname || (conn._saved && conn._saved.database)))
  if (def && names.indexOf(def) >= 0) return def
  return names[0]
}

export async function fetchSchemas(connectionId, conn) {
  if (conn && normalizeEngine(conn) === 'mongo') {
    return [txt(conn.dbname) || 'admin']
  }
  const j = await apiCall('/api/meta/schemas?' + enc({ connection_id: connectionId }))
  if (Array.isArray(j)) return schemaNames(j)
  if (!j || j.ok !== true) throw new Error(rawErr(j, '读取数据库列表失败'))
  return schemaNames(j.schemas || j.items || [])
}

export async function fetchTables(connectionId, conn, schema) {
  if (conn && normalizeEngine(conn) === 'mongo') {
    const j = await apiCall('/api/mongo/collections?' + enc({
      connection_id: connectionId,
      database: schema
    }))
    if (!j || j.ok === false) throw new Error(rawErr(j, '读取集合列表失败'))
    return tableNames(j.collections || [])
  }
  const j = await apiCall('/api/meta/tables?' + enc({
    connection_id: connectionId,
    schema: schema
  }))
  if (!j || j.ok === false) throw new Error(rawErr(j, '读取表列表失败'))
  return tableNames(j.tables || j.items || j.data || [])
}

export async function exportSql(connectionId, opts) {
  opts = opts || {}
  const j = await apiCall('/api/table/export_sql', {
    method: 'POST',
    body: {
      connection_id: connectionId,
      schema: opts.schema,
      tables: opts.tables || [],
      mode: opts.mode || 'both',
      drop: !!opts.drop,
      preview: !!opts.preview
    }
  })
  if (!j || j.ok !== true) throw new Error(rawErr(j, '导出失败'))
  return j
}

/** 预览截断：最多 160 行 / 约 16 KB，与参考页一致 */
export function clipPreview(full) {
  const text = txt(full)
  const linesAll = text.split('\n').length
  let shown = text
  let truncated = false
  if (linesAll > PREVIEW_MAX_LINES) {
    shown = shown.split('\n').slice(0, PREVIEW_MAX_LINES).join('\n')
    truncated = true
  }
  if (shown.length > PREVIEW_MAX_CHARS) {
    shown = shown.slice(0, PREVIEW_MAX_CHARS)
    const cut = shown.lastIndexOf('\n')
    if (cut > 2000) shown = shown.slice(0, cut)
    truncated = true
  }
  if (truncated) {
    shown += '\n-- … 预览已截断（仅展示前 ' + PREVIEW_MAX_LINES + ' 行 / 约 ' +
      Math.round(PREVIEW_MAX_CHARS / 1000) + ' KB），完整内容请下载 .sql 文件'
  }
  return { text: shown, linesAll: linesAll, truncated: truncated }
}

export function downloadText(filename, text) {
  const content = String(text == null ? '' : text)
  const blob = new Blob([content], { type: 'text/sql;charset=utf-8' })
  const url = URL.createObjectURL(blob)
  const a = document.createElement('a')
  a.href = url
  a.download = filename
  a.style.display = 'none'
  document.body.appendChild(a)
  a.click()
  setTimeout(() => {
    try { URL.revokeObjectURL(url) } catch (e) {}
    if (a.parentNode) a.parentNode.removeChild(a)
  }, 400)
  const info = {
    filename: filename,
    bytes: blob.size,
    text: content,
    exportedAt: fmtDateTime(new Date())
  }
  try { window.__uvLastSqlExport = info } catch (e) {}
  return info
}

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
    ta.style.position = 'fixed'
    ta.style.opacity = '0'
    document.body.appendChild(ta)
    ta.select()
    const ok = document.execCommand('copy')
    ta.remove()
    return !!ok
  } catch (e2) {
    return false
  }
}
