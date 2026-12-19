/**
 * 导入共享模块：真实后端调用、文件解码与预览工具（无 mock）。
 * 后端契约（src/server.cpp）：
 *   POST /api/import/csv   {connection_id, schema, table, csv, has_header, dry_run,
 *                           strict, async, import_id, chunk_bytes, batch_rows, max_rows}
 *   POST /api/import/sql   {connection_id, sql, dry_run, strict, async, import_id, ...}
 *   POST /api/import/json  {connection_id, schema, table, data, columns?, ...}
 *   POST /api/import/xml   {connection_id, schema, table, xml|data, columns?, has_header, ...}
 *   POST /api/import/txt   {connection_id, schema, table, text|data, delimiter, has_header, ...}
 *   POST /api/import/dbf   {connection_id, schema, table, data_base64}
 *   GET  /api/import/status?id=impN
 *   POST /api/import/cancel {id:"impN"}
 */
import { api, enc, fmtSize, rawFetch } from '../../../../api'

export const IMPORT_FORMATS = ['CSV', 'JSON', 'SQL', 'XML', 'TXT', 'DBF']
export const IMPORT_TABS = ['CSV', 'SQL', 'JSON', 'XML', 'TXT', 'DBF']

export const IMPORT_NOTES = {
  CSV: 'CSV：chunk 分块读 + batch_rows 多行 INSERT（execute_batch 只 prepare 一次）',
  SQL: 'SQL：逐语句执行，可混多语句',
  JSON: 'JSON：对象数组 / NDJSON / 连续对象流；缺键→NULL，布尔→1/0',
  XML: 'XML：<value column="…"> / 元素名 / 属性行；跳过坏行并报错',
  TXT: 'TXT：tab 分隔（可改 delimiter），复用 CSV 流式解析',
  DBF: 'DBF：dBase III C/N/D/L，列名大小写不敏感映射'
}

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

/** 该格式是否支持后端 ImportJob（async / import_id / status / cancel） */
export function supportsJob(fmt) {
  return ['CSV', 'SQL', 'JSON'].includes(String(fmt || '').toUpperCase())
}

/** 该格式后端是否解析 async 参数 */
export function supportsAsync(fmt) {
  return supportsJob(fmt)
}

export function importEndpoint(fmt) {
  const f = String(fmt || '').toLowerCase()
  return '/api/import/' + (['csv', 'sql', 'json', 'xml', 'txt', 'dbf'].includes(f) ? f : 'csv')
}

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

/* ---------- 元数据 ---------- */
export async function fetchSchemas(cid) {
  const j = await api('/api/meta/schemas?' + enc({ connection_id: cid }))
  if (!j || j.ok === false) throw new Error(apiErr(j, '读取库列表失败'))
  const arr = Array.isArray(j) ? j : (j.schemas || j.items || [])
  return arr
    .map(x => (typeof x === 'string' ? x : (x && (x.name || x.schema || x.database)) || ''))
    .filter(Boolean)
}

export async function fetchTables(cid, schema) {
  const j = await api('/api/meta/tables?' + enc({ connection_id: cid, schema: schema || '' }))
  if (!j || j.ok === false) throw new Error(apiErr(j, '读取表列表失败'))
  return (j.tables || j.items || j.data || [])
    .map(x => (typeof x === 'string' ? x : (x && (x.name || x.table_name)) || ''))
    .filter(Boolean)
}

export async function fetchColumns(cid, schema, table) {
  const j = await api('/api/meta/columns?' + enc({ connection_id: cid, schema: schema || '', table }))
  if (!j || j.ok === false) throw new Error(apiErr(j, '读取列信息失败'))
  return (j.columns || j.items || []).map(c => (typeof c === 'string' ? { name: c } : c)).filter(c => c && c.name)
}

/* ---------- 文件读取/解码 ---------- */
function stripBom(s) {
  return String(s == null ? '' : s).replace(/^﻿/, '')
}

export async function decodeFileText(file, encoding) {
  const encName = String(encoding || 'UTF-8').toLowerCase()
  if (encName === 'utf-8' || encName === 'utf8') {
    return stripBom(await file.text())
  }
  const ab = await file.arrayBuffer()
  let dec
  try {
    dec = new TextDecoder(encName === 'gbk' ? 'gbk' : encName)
  } catch (e) {
    throw new Error('浏览器不支持编码 ' + encoding + '：' + errText(e))
  }
  return stripBom(dec.decode(ab))
}

export async function readFilePreviewText(file, encoding, limit = 16384) {
  const encName = String(encoding || 'UTF-8').toLowerCase()
  const truncated = file.size > limit
  const slice = file.slice(0, limit)
  let text
  if (encName === 'utf-8' || encName === 'utf8') {
    text = await slice.text()
  } else {
    const ab = await slice.arrayBuffer()
    let dec
    try {
      dec = new TextDecoder(encName === 'gbk' ? 'gbk' : encName)
    } catch (e) {
      throw new Error('浏览器不支持编码 ' + encoding + '：' + errText(e))
    }
    text = dec.decode(ab)
  }
  text = stripBom(text)
  if (truncated) {
    const cut = text.lastIndexOf('\n')
    if (cut > 0) text = text.slice(0, cut)
  }
  return text
}

export function readFileBase64(file) {
  return new Promise((resolve, reject) => {
    const fr = new FileReader()
    fr.onload = () => {
      const s = String(fr.result || '')
      const i = s.indexOf(',')
      resolve(i >= 0 ? s.slice(i + 1) : s)
    }
    fr.onerror = () => reject(new Error((fr.error && fr.error.message) || '读取文件失败'))
    fr.readAsDataURL(file)
  })
}

/* ---------- 请求体构造 ---------- */
export function buildImportBody(fmt, p) {
  const f = String(fmt || '').toUpperCase()
  const base = {
    connection_id: p.connection_id,
    dry_run: !!p.dry_run,
    strict: !!p.strict,
    batch_rows: p.batch_rows,
    max_rows: p.max_rows,
    chunk_bytes: p.chunk_bytes
  }
  if (p.async && supportsAsync(f)) base.async = true
  if (p.import_id && supportsJob(f)) base.import_id = p.import_id
  if (f === 'SQL') {
    return Object.assign(base, {
      sql: p.text || '',
      stop_on_error: true
    })
  }
  Object.assign(base, { schema: p.schema, table: p.table })
  if (f === 'CSV') {
    const b = Object.assign(base, {
      csv: p.text || '',
      has_header: !!p.has_header,
      null_as_empty: false,
      stop_on_error: true
    })
    if (p.delimiter) b.delimiter = p.delimiter
    return b
  }
  if (f === 'JSON') {
    const b = Object.assign(base, {
      data: p.text || '',
      stop_on_error: true
    })
    if (p.columns && p.columns.length) b.columns = p.columns
    return b
  }
  if (f === 'XML') {
    const b = Object.assign(base, {
      xml: p.text || '',
      has_header: !!p.has_header,
      null_as_empty: false
    })
    if (p.columns && p.columns.length) b.columns = p.columns
    return b
  }
  if (f === 'TXT') {
    return Object.assign(base, {
      text: p.text || '',
      delimiter: p.delimiter || '\t',
      has_header: !!p.has_header,
      null_as_empty: false
    })
  }
  // DBF
  return {
    connection_id: p.connection_id,
    schema: p.schema,
    table: p.table,
    data_base64: p.b64 || '',
    dry_run: !!p.dry_run,
    strict: !!p.strict,
    batch_rows: p.batch_rows,
    max_rows: p.max_rows
  }
}

/* ---------- HTTP ---------- */
async function parseResponse(r) {
  const text = await r.text()
  let j = null
  try { j = text ? JSON.parse(text) : {} } catch (e) { j = null }
  if (!j || typeof j !== 'object' || Array.isArray(j)) {
    const msg = text || ('HTTP ' + r.status)
    return { ok: false, raw: true, __status: r.status, error: msg, text }
  }
  if (!r.ok && j.ok === undefined) j.ok = false
  j.__status = r.status
  return j
}

export async function postImport(path, body) {
  let r
  try {
    r = await rawFetch(path, { method: 'POST', body })
  } catch (e) {
    throw new Error(errText(e))
  }
  return parseResponse(r)
}

export async function getImportStatus(id) {
  let r
  try {
    r = await rawFetch('/api/import/status?' + enc({ id }))
  } catch (e) {
    throw new Error(errText(e))
  }
  return parseResponse(r)
}

export async function cancelImport(id) {
  let r
  try {
    r = await rawFetch('/api/import/cancel', { method: 'POST', body: { id } })
  } catch (e) {
    throw new Error(errText(e))
  }
  return parseResponse(r)
}

/* ---------- 结果格式化 ---------- */
export function reportSummary(j) {
  const keys = ['rows', 'inserted', 'skipped', 'failed', 'executed', 'statements']
  const parts = []
  for (const k of keys) {
    if (j && j[k] !== undefined && j[k] !== null) parts.push(k + '=' + j[k])
  }
  return parts
}

export function reportErrorText(j) {
  if (!j) return '导入失败'
  if (j.error) return String(j.error)
  if (j.first_error) return String(j.first_error)
  const errs = Array.isArray(j.errors) ? j.errors : []
  for (const x of errs) {
    const s = errorItemText(x)
    if (s) return s
  }
  return '导入失败'
}

function errorItemText(x) {
  if (x == null) return ''
  if (typeof x === 'string') return x
  if (typeof x === 'object') {
    const reason = x.reason || x.message || x.error
    if (reason) {
      const line = (x.line != null ? x.line : x.line_no)
      return (line != null ? '第 ' + line + ' 行：' : '') + String(reason)
    }
    try { return JSON.stringify(x) } catch (e) { return String(x) }
  }
  return String(x)
}

export function reportErrors(j, limit = 4) {
  const list = []
  if (j && Array.isArray(j.errors)) {
    for (const x of j.errors) {
      const s = errorItemText(x)
      if (s) list.push(s)
    }
  }
  if (j && j.first_error) {
    const fe = String(j.first_error)
    if (!list.some(s => s.includes(fe))) list.unshift(fe)
  }
  const shown = limit > 0 ? list.slice(0, limit) : list
  return { items: shown, total: list.length }
}

/* ---------- 预览解析 ---------- */
/**
 * RFC 4180 风格行列解析（仅用于界面预览）。
 * allowIncomplete=true 时，切片末尾未闭合的引号/行会被丢弃而不是抛错。
 */
export function parseDelimitedPreview(text, delimiter, maxRows = 4, allowIncomplete = false) {
  const src = stripBom(text)
  const delim = delimiter || ','
  const rows = []
  let field = ''
  let row = []
  let inQuotes = false
  let i = 0
  let line = 1
  let rowLine = 1
  let any = false
  const pushField = () => { row.push(field); field = ''; any = true }
  const pushRow = () => { pushField(); rows.push({ line: rowLine, fields: row }); row = []; any = false; rowLine = line + 1 }
  while (i < src.length && rows.length < maxRows) {
    const c = src[i]
    if (inQuotes) {
      if (c === '"') {
        if (src[i + 1] === '"') { field += '"'; i += 2; continue }
        inQuotes = false
        i++
        continue
      }
      if (c === '\n') line++
      field += c
      i++
      continue
    }
    if (c === '"') { inQuotes = true; any = true; i++; continue }
    if (c === delim) { pushField(); i++; continue }
    if (c === '\r') {
      if (src[i + 1] === '\n') i++
      line++
      pushRow()
      i++
      continue
    }
    if (c === '\n') { line++; pushRow(); i++; continue }
    field += c
    i++
  }
  if (inQuotes) {
    if (!allowIncomplete && rows.length < maxRows) {
      throw new Error('第 ' + rowLine + ' 行引号未闭合')
    }
    return rows
  }
  if (rows.length < maxRows && (any || field.length || row.length)) pushRow()
  return rows
}

function rowsFromObjects(objs) {
  const headers = []
  const lowerSeen = new Set()
  for (const o of objs) {
    if (!o || typeof o !== 'object' || Array.isArray(o)) continue
    for (const k of Object.keys(o)) {
      const lk = k.toLowerCase()
      if (!lowerSeen.has(lk)) { lowerSeen.add(lk); headers.push(k) }
    }
  }
  const rows = objs.map(o => {
    if (!o || typeof o !== 'object' || Array.isArray(o)) return headers.map(() => '')
    return headers.map(h => {
      if (!(h in o)) return ''
      const v = o[h]
      if (v === null || v === undefined) return ''
      if (typeof v === 'object') {
        try { return JSON.stringify(v) } catch (e) { return String(v) }
      }
      return String(v)
    })
  })
  return { headers, rows }
}

export function parseJsonPreview(text, maxRows = 3) {
  const t = String(text == null ? '' : text).trim()
  if (!t) return null
  try {
    const doc = JSON.parse(t)
    if (Array.isArray(doc)) return rowsFromObjects(doc.slice(0, maxRows))
    if (doc && typeof doc === 'object') return rowsFromObjects([doc])
    return null
  } catch (e) {}
  const lines = t.split(/\r?\n/).map(x => x.trim()).filter(Boolean).slice(0, maxRows)
  const objs = []
  for (const ln of lines) {
    try {
      const v = JSON.parse(ln)
      if (!v || typeof v !== 'object' || Array.isArray(v)) return null
      objs.push(v)
    } catch (e) { return null }
  }
  return objs.length ? rowsFromObjects(objs) : null
}

export function truncateText(text, max = 4000) {
  const s = String(text == null ? '' : text)
  if (s.length <= max) return { text: s, truncated: false }
  return { text: s.slice(0, max) + '\n…（预览已截断）', truncated: true }
}

export { fmtSize }
