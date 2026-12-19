/**
 * 通用「导出 SQL 文件」模块的真实后端封装与纯函数（按 src/server.cpp 契约，无 mock）。
 *
 * 后端接口：
 *   POST /api/connections/open      { name, password? } -> { ok, connection_id }
 *   GET  /api/meta/schemas?connection_id=<id>
 *   GET  /api/meta/tables?connection_id=<id>&schema=<schema>
 *   GET  /api/meta/columns?connection_id=<id>&schema=<schema>&table=<table>
 *   GET  /api/mongo/collections?connection_id=<id>&database=<database>
 *   POST /api/table/export_sql      { connection_id, schema, tables:[], mode,
 *                                     drop, preview }
 *   返回 { ok, engine, schema, mode, preview, generated_at, content, bytes,
 *          tables, rows, preview_rows_per_table?, preview_truncated?,
 *          preview_skipped_tables?, preview_skipped_columns?,
 *          preview_truncated_columns?, preview_max_bytes?, error? }
 *
 * rows = 本次响应 content 中实际输出的 INSERT 数据行数（预览时受每表 12 行、
 *   总字节预算与跳列影响；下载时为完整行数）。
 * 预览跳过二进制/LOB 列、在 SQL 层截断大文本列，总 content 预算 512 KiB；
 * 下载走 preview:false 拿完整文件内容。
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

export function asDate(v, fallback) {
  const fb = (fallback instanceof Date && !isNaN(fallback.getTime())) ? fallback : new Date()
  if (v instanceof Date) return isNaN(v.getTime()) ? fb : v
  if (v != null && v !== '') {
    const d = new Date(v)
    if (!isNaN(d.getTime())) return d
  }
  return fb
}

export function fmtDateTime(d) {
  d = asDate(d, new Date())
  return d.getFullYear() + '-' + pad2(d.getMonth() + 1) + '-' + pad2(d.getDate()) + ' ' +
    pad2(d.getHours()) + ':' + pad2(d.getMinutes()) + ':' + pad2(d.getSeconds())
}

export function stampOf(d) {
  d = asDate(d, new Date())
  return d.getFullYear() + pad2(d.getMonth() + 1) + pad2(d.getDate()) + '_' +
    pad2(d.getHours()) + pad2(d.getMinutes()) + pad2(d.getSeconds())
}

export function stamp() {
  return stampOf(new Date())
}

export function safePart(s) {
  return String(s == null ? '' : s).replace(/[^\w-]+/g, '_')
}

export function fileNameFor(schema, tables, mode, at) {
  const list = Array.isArray(tables) ? tables : []
  const part = list.length === 1 ? list[0] : 'database'
  const st = at ? stampOf(asDate(at, new Date())) : stamp()
  return safePart(schema || 'db') + '_' + safePart(part) + '_' + mode + '_' + st + '.sql'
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

/** 后端 error 字段原样返回；仅在响应没有 error 时用 HTTP 状态兜底 */
export function rawErr(j, fallback) {
  if (j && j.error != null && j.error !== '') return String(j.error)
  if (j && j.message != null && j.message !== '') return String(j.message)
  const status = (j && j.__status) ? j.__status : 0
  if (status) return fallback + '（HTTP ' + status + '）'
  return fallback
}

export function normalizeEngine(c) {
  let e = String((c && (c.db || c.kind)) || '').toLowerCase()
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

/** 参考页 hasAnyTable 不列出 Redis；MongoDB 保留（后端会返回真实的不支持错误） */
export function isDumpConn(c) {
  if (!c) return false
  return isSqlConn(c) || normalizeEngine(c) === 'mongo'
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

function parseRows(v) {
  if (v == null || v === '') return null
  const n = Number(v)
  if (!isFinite(n) || n < 0) return null
  return Math.trunc(n)
}

/** 读取真实表/集合列表（仅基表，过滤视图；保留元数据行数估算） */
export async function fetchTableList(connectionId, conn, schema) {
  if (conn && normalizeEngine(conn) === 'mongo') {
    const j = await apiCall('/api/mongo/collections?' + enc({
      connection_id: connectionId,
      database: schema
    }))
    if (!j || j.ok === false) throw new Error(rawErr(j, '读取集合列表失败'))
    const out = []
    const seen = {}
    tableNames(j.collections || []).forEach(n => {
      if (!seen[n]) { seen[n] = true; out.push({ name: n, rows: null, type: 'COLLECTION', collection: true }) }
    })
    return out
  }
  const j = await apiCall('/api/meta/tables?' + enc({
    connection_id: connectionId,
    schema: schema
  }))
  if (!j || j.ok === false) throw new Error(rawErr(j, '读取表列表失败'))
  const raw = Array.isArray(j) ? j : (j.tables || j.items || j.data || [])
  const out = []
  const seen = {}
  ;(raw || []).forEach(x => {
    const isObj = x && typeof x === 'object'
    const n = isObj
      ? txt(x.name || x.table || x.object_name)
      : txt(x)
    if (!n || seen[n]) return
    const type = isObj ? txt(x.type).toUpperCase() : ''
    if (type && type !== 'BASE TABLE' && type !== 'TABLE') return
    seen[n] = true
    out.push({
      name: n,
      rows: isObj ? parseRows(x.rows != null ? x.rows : (x.rows_estimate != null ? x.rows_estimate : x.count)) : null,
      type: type || 'BASE TABLE',
      engine: isObj ? txt(x.engine) : '',
      comment: isObj ? txt(x.comment) : '',
      collection: false
    })
  })
  return out
}

/** 兼容旧导出：只返回表/集合名称 */
export async function fetchTables(connectionId, conn, schema) {
  const list = await fetchTableList(connectionId, conn, schema)
  return list.map(t => t.name)
}

export async function fetchColumns(connectionId, schema, table) {
  const j = await apiCall('/api/meta/columns?' + enc({
    connection_id: connectionId,
    schema: schema,
    table: table
  }))
  if (!j || j.ok === false) throw new Error(rawErr(j, '读取列信息失败'))
  const arr = j.columns || j.items || []
  return Array.isArray(arr) ? arr : []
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

/** 预览边界提示：把后端的跳列 / 文本截断 / 总量截断信息拼成一行说明 */
export function previewNotice(j) {
  if (!j || typeof j !== 'object') return ''
  const parts = []
  const skippedCols = Array.isArray(j.preview_skipped_columns) ? j.preview_skipped_columns : []
  const truncCols = Array.isArray(j.preview_truncated_columns) ? j.preview_truncated_columns : []
  if (skippedCols.length) {
    const tables = {}
    skippedCols.forEach(x => {
      const s = String(x == null ? '' : x)
      const i = s.lastIndexOf('.')
      const t = i > 0 ? s.slice(0, i) : s
      if (t) tables[t] = true
    })
    const n = Object.keys(tables).length
    parts.push('已跳过 ' + skippedCols.length + ' 个二进制/大字段列' +
      (n ? '（' + n + ' 张表）' : ''))
  }
  if (truncCols.length) {
    parts.push('已截断 ' + truncCols.length + ' 个大文本列（最多 256 字符）')
  }
  if (j.preview_truncated) {
    const n = Number(j.preview_skipped_tables || 0) || 0
    parts.push('预览已截断' + (n > 0 ? '（剩余 ' + n + ' 张表未展示）' : '') +
      '，下载为完整文件')
  }
  return parts.join(' · ')
}

/**
 * 预览里的每表 12 行截断提示：与参考页一致，在达到预览行数上限的表数据后追加注释。
 * 后端预览用 LIMIT 12 取数，不返回单表总行数，因此只在计数达到上限时提示。
 */
export function annotatePreview(full, maxRows) {
  const text = txt(full)
  const limit = Number(maxRows) || 0
  if (limit <= 0) return text
  const lines = text.split('\n')
  const out = []
  let cur = ''
  let cnt = 0
  const flush = () => {
    if (cur && cnt >= limit) {
      out.push('-- … 预览已截断：该表仅展示前 ' + limit + ' 行；下载文件包含完整数据')
    }
    cur = ''
    cnt = 0
  }
  const re = /^INSERT INTO (.+?) \(/
  for (let i = 0; i < lines.length; i++) {
    const line = lines[i]
    const m = re.exec(line)
    if (m) {
      const key = m[1]
      if (cur && key !== cur) flush()
      if (!cur) cur = key
      cnt++
      out.push(line)
    } else {
      if (cur) flush()
      out.push(line)
    }
  }
  flush()
  return out.join('\n')
}

function byteLen(s) {
  try {
    return new Blob([s]).size
  } catch (e) {
    try { return new TextEncoder().encode(s).length } catch (e2) { return String(s).length }
  }
}

/** 预览截断：最多 160 行 / 约 16 KB，与参考页一致 */
export function clipPreview(full) {
  const text = txt(full)
  const all = text.split('\n')
  let shown = text
  let truncated = false
  if (all.length > PREVIEW_MAX_LINES) {
    shown = all.slice(0, PREVIEW_MAX_LINES).join('\n')
    truncated = true
  }
  if (shown.length > PREVIEW_MAX_CHARS) {
    shown = shown.slice(0, PREVIEW_MAX_CHARS)
    const cut = shown.lastIndexOf('\n')
    if (cut > 2000) shown = shown.slice(0, cut)
    truncated = true
  }
  if (truncated) {
    shown += '\n-- … 预览已截断（最多显示 ' + PREVIEW_MAX_LINES + ' 行 / 约 ' +
      Math.round(PREVIEW_MAX_CHARS / 1000) + ' KB），完整 SQL 请点击「下载 .sql 文件」'
  }
  return {
    text: shown,
    lines: shown.split('\n').length,
    bytes: byteLen(shown),
    linesAll: all.length,
    bytesAll: byteLen(text),
    truncated: truncated
  }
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
