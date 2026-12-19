/**
 * 导出共享模块：真实后端调用与 SQL/文件工具（无 mock）。
 * 后端契约（src/server.cpp）：
 *   POST /api/export         {connection_id, sql|schema+table, format, schema, table,
 *                             delimiter, bom, output_path, limit, max_rows, batch_rows}
 *   POST /api/export/xlsx    {connection_id, schema+table 或 sql, limit, columns}
 *   POST /api/table/export_sql {connection_id, schema, table|tables, mode, drop, preview}
 */
import { api, enc, fmtSize, rawFetch } from '../../../../api'

export const EXPORT_FORMATS = ['CSV', 'SQL', 'JSON', 'XLSX', 'XML', 'TXT', 'TSV', 'DBF']
export const SQL_MODES = [
  ['both', '结构 + 数据'],
  ['structure', '仅结构'],
  ['data', '仅数据']
]

export function errText(e) {
  if (e == null) return '操作失败'
  if (typeof e === 'string') return e
  if (e.message) return String(e.message)
  if (e.error) return String(e.error)
  return String(e)
}

export function apiErr(j, fallback) {
  if (j && j.error) return String(j.error)
  if (j && j.message) return String(j.message)
  return fallback || '后端返回失败'
}

export function normKind(k) {
  const s = String(k || '').toLowerCase()
  if (s === 'postgresql') return 'postgres'
  if (s === 'mongodb') return 'mongo'
  if (s === 'mssql') return 'sqlserver'
  return s || 'mysql'
}

export function sqlQuote(engine, name) {
  const eng = normKind(engine)
  const n = String(name == null ? '' : name)
  if (eng === 'mysql' || eng === 'mariadb') return '`' + n.replace(/`/g, '``') + '`'
  if (eng === 'sqlserver') return '[' + n.replace(/]/g, ']]') + ']'
  if (eng === 'oracle') return '"' + n.replace(/"/g, '""').toUpperCase() + '"'
  return '"' + n.replace(/"/g, '""') + '"'
}

export function qualifiedTable(engine, schema, table) {
  const eng = normKind(engine)
  if (eng === 'sqlite') return sqlQuote(eng, table)
  return sqlQuote(eng, schema) + '.' + sqlQuote(eng, table)
}

/** 把用户输入的分隔符控件值还原成实际字符；非法时抛错（与后端校验一致） */
export function normalizeDelimiter(raw, fallback) {
  let s = raw == null ? '' : String(raw)
  if (s === '') s = fallback == null ? '' : String(fallback)
  if (s === '\\t') return '\t'
  if (s === '') return ''
  if (s.length !== 1 || s === '\r' || s === '\n' || s === '"' || s === '\0') {
    throw new Error('delimiter 必须是单个字符（不能是引号/换行）')
  }
  return s
}

/**
 * 构造导出 SELECT。columns 非空时按列名投影；limit>0 时按引擎方言下推。
 * WHERE 由用户原样填入（去掉结尾分号），与参考页一致。
 */
export function buildSelectSQL({ engine, schema, table, columns, where, limit }) {
  const eng = normKind(engine)
  const cols = (columns || []).filter(Boolean)
  const selectList = cols.length ? cols.map(c => sqlQuote(eng, c)).join(', ') : '*'
  const qtable = qualifiedTable(eng, schema, table)
  let sql = 'SELECT ' + selectList + ' FROM ' + qtable
  let w = String(where == null ? '' : where).trim().replace(/;+\s*$/, '')
  const lim = Number(limit)
  const hasLim = Number.isFinite(lim) && lim > 0
  if (eng === 'sqlserver') {
    if (hasLim) sql = sql.replace(/^SELECT\s+/, 'SELECT TOP ' + Math.floor(lim) + ' ')
    if (w) sql += ' WHERE ' + w
  } else if (eng === 'oracle') {
    if (w) sql += ' WHERE ' + w
    if (hasLim) sql += (w ? ' AND ' : ' WHERE ') + 'ROWNUM <= ' + Math.floor(lim)
  } else {
    if (w) sql += ' WHERE ' + w
    if (hasLim) sql += ' LIMIT ' + Math.floor(lim)
  }
  return sql
}

/* ---------- 元数据 ---------- */
export async function fetchSchemas(cid) {
  const j = await api('/api/meta/schemas?' + enc({ connection_id: cid }))
  if (!j || j.ok === false) throw new Error(apiErr(j, '读取库列表失败'))
  const arr = Array.isArray(j) ? j : (j.schemas || j.items || [])
  return arr
    .map(x => (typeof x === 'string' ? x : (x && (x.name || x.schema || x.database)) || ''))
    .filter(Boolean)
}

function nameOf(x) {
  if (typeof x === 'string') return x
  if (!x || typeof x !== 'object') return ''
  return x.name || x.table || x.view || x.object_name || x.table_name || ''
}

export async function fetchObjects(cid, schema) {
  const base = enc({ connection_id: cid, schema: schema || '' })
  const [tRes, vRes] = await Promise.allSettled([
    api('/api/meta/tables?' + base),
    api('/api/meta/views?' + base)
  ])
  const out = { tables: [], views: [], tablesError: '', viewsError: '' }
  if (tRes.status === 'fulfilled') {
    const j = tRes.value
    if (!j || j.ok === false) out.tablesError = apiErr(j, '读取表列表失败')
    else {
      const arr = j.tables || j.items || j.data || []
      for (const x of arr) {
        const nm = nameOf(x)
        if (!nm) continue
        const type = String((x && typeof x === 'object' && (x.type || x.table_type)) || '').toUpperCase()
        if (type.includes('VIEW')) out.views.push(nm)
        else out.tables.push(nm)
      }
    }
  } else {
    out.tablesError = errText(tRes.reason)
  }
  if (vRes.status === 'fulfilled') {
    const j = vRes.value
    if (!j || j.ok === false) out.viewsError = apiErr(j, '读取视图列表失败')
    else {
      for (const x of (j.views || j.items || j.data || [])) {
        const nm = nameOf(x)
        if (!nm) continue
        if (!out.tables.includes(nm) && !out.views.includes(nm)) out.views.push(nm)
      }
    }
  } else {
    out.viewsError = errText(vRes.reason)
  }
  return out
}

export async function fetchColumns(cid, schema, table) {
  const j = await api('/api/meta/columns?' + enc({ connection_id: cid, schema: schema || '', table }))
  if (!j || j.ok === false) throw new Error(apiErr(j, '读取列信息失败'))
  return (j.columns || j.items || []).map(c => (typeof c === 'string' ? { name: c } : c)).filter(c => c && c.name)
}

/* ---------- 导出请求 ---------- */
function parseFilename(cd, fallback) {
  if (!cd) return fallback
  const m = /filename\*?=(?:UTF-8'')?"?([^";]+)"?/i.exec(cd)
  if (!m) return fallback
  try { return decodeURIComponent(m[1]) } catch (e) { return m[1] }
}

/** 按 Content-Type 解析后端错误响应：JSON 优先取 error/message，否则返回原文 */
function errorFromResponseText(text, status, ct) {
  const raw = String(text || '')
  if (ct.indexOf('json') >= 0) {
    try {
      const j = raw ? JSON.parse(raw) : null
      if (j && typeof j === 'object') {
        const msg = j.error || j.message || j.stderr
        if (msg != null && String(msg) !== '') return String(msg)
      }
    } catch (e) {}
  }
  return raw || ('HTTP ' + status)
}

/**
 * 发送导出请求：
 * - binary=false 或返回 application/json 时解析 JSON（output_path 落盘 / export_sql）；
 * - 流式下载按 Content-Type 判断：
 *     * 非 2xx：application/json 解析 error/message 原文，否则展示响应原文；
 *     * 2xx 且 Content-Type 为 JSON：可能是错误 JSON（如 {ok:false,error}）或
 *       format=json 的正常下载（数组）。前者抛错并展示后端原文，后者按 Blob 返回。
 * - 其余二进制响应读取 Blob 与 Content-Disposition / X-Uvcat-Truncated。
 * 失败一律抛出后端 error 原文（无 error 时回退响应原文 / HTTP 状态）。
 */
export async function postExport(url, body, opts = {}) {
  const binary = opts.binary !== false
  const expectJson = !!opts.expectJson
  let r
  try {
    r = await rawFetch(url, { method: 'POST', body })
  } catch (e) {
    throw new Error(errText(e))
  }
  const ct = (r.headers.get('content-type') || '').toLowerCase()
  const isJsonCt = ct.indexOf('json') >= 0
  const fallback = opts.fallbackName || 'export'
  const cd = r.headers.get('content-disposition') || ''

  if (!r.ok) {
    const text = await r.text()
    throw new Error(errorFromResponseText(text, r.status, ct))
  }

  // 控制面响应（output_path 落盘 / export_sql）：总是按 JSON 解析
  if (!binary || expectJson) {
    const text = await r.text()
    let j = null
    try { j = text ? JSON.parse(text) : {} } catch (e) { j = null }
    if (!j || typeof j !== 'object' || Array.isArray(j)) {
      throw new Error(text || ('HTTP ' + r.status))
    }
    if (j.ok === false) {
      throw new Error(j.error || j.message || text || ('HTTP ' + r.status))
    }
    return {
      json: j,
      status: r.status,
      filename: j.output_path ? String(j.output_path).split('/').pop() : ''
    }
  }

  // 下载路径：Content-Type 为 JSON 时先甄别是否错误 JSON（format=json 的正常导出是数组）
  if (isJsonCt) {
    const text = await r.text()
    let j = null
    try { j = text ? JSON.parse(text) : null } catch (e) { j = null }
    if (j && typeof j === 'object' && !Array.isArray(j) &&
        (j.ok === false || (j.ok === undefined && (j.error || j.message)))) {
      throw new Error(String(j.error || j.message || text || ('HTTP ' + r.status)))
    }
    const blob = new Blob([text], { type: r.headers.get('content-type') || 'application/json; charset=utf-8' })
    return {
      blob,
      filename: parseFilename(cd, fallback),
      bytes: blob.size,
      truncated: String(r.headers.get('x-uvcat-truncated') || '').toLowerCase() === 'true',
      truncatedCells: r.headers.get('x-uvcat-truncated-cells') || '',
      contentType: ct
    }
  }

  const blob = await r.blob()
  return {
    blob,
    filename: parseFilename(cd, fallback),
    bytes: blob.size,
    truncated: String(r.headers.get('x-uvcat-truncated') || '').toLowerCase() === 'true',
    truncatedCells: r.headers.get('x-uvcat-truncated-cells') || '',
    contentType: ct
  }
}

export async function requestTableExportSQL(payload) {
  const r = await postExport('/api/table/export_sql', payload, { binary: false })
  return r.json
}

export function downloadBlob(name, blob) {
  const url = URL.createObjectURL(blob)
  const a = document.createElement('a')
  a.href = url
  a.download = name || 'export'
  document.body.appendChild(a)
  a.click()
  setTimeout(() => { URL.revokeObjectURL(url); a.remove() }, 1000)
}

export function downloadText(name, text) {
  downloadBlob(name, new Blob([text], { type: 'text/plain;charset=utf-8' }))
}

export async function copyText(text) {
  const s = String(text == null ? '' : text)
  if (!s) return false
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
    ta.style.left = '-9999px'
    document.body.appendChild(ta)
    ta.select()
    const ok = document.execCommand('copy')
    ta.remove()
    return ok
  } catch (e) { return false }
}

export { fmtSize }
