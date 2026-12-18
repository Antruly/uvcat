/** PostgreSQL 表空间 / 事件 / 触发器模块：真实后端调用与通用工具（无 mock） */
import { api, enc, fmtSize } from '../../../api'

export function errText(e) {
  if (e == null) return '操作失败'
  if (typeof e === 'string') return e
  if (e.message) return String(e.message)
  if (e.error) return String(e.error)
  return String(e)
}

/** 从 api() 返回体中提取原始错误（优先后端 error 原文） */
export function apiErr(j, fallback) {
  if (j && j.error) return String(j.error)
  if (j && j.message) return String(j.message)
  return fallback || '后端返回失败'
}

export function qident(s) {
  return '"' + String(s == null ? '' : s).replace(/"/g, '""') + '"'
}

export function qlit(s) {
  return "'" + String(s == null ? '' : s).replace(/'/g, "''") + "'"
}

export function formatBytes(n) {
  return fmtSize(n == null || n === '' ? 0 : n)
}

export function isPgConn(c) {
  const k = String((c && c.db) || '').toLowerCase()
  return k === 'postgres' || k === 'postgresql'
}

/** 执行真实 SQL（用于后端没有专用路由的 PostgreSQL 维护语句） */
export async function runSql(cid, sql) {
  const j = await api('/api/query', { method: 'POST', body: { connection_id: cid, sql } })
  if (!j || j.ok === false) throw new Error(apiErr(j, '执行 SQL 失败'))
  return j
}

export async function copyText(text) {
  let ok = false
  try {
    if (navigator.clipboard && navigator.clipboard.writeText) {
      await navigator.clipboard.writeText(text)
      ok = true
    }
  } catch (e) { ok = false }
  if (!ok) {
    try {
      const ta = document.createElement('textarea')
      ta.value = text
      ta.style.position = 'fixed'
      ta.style.left = '-9999px'
      document.body.appendChild(ta)
      ta.select()
      ok = document.execCommand('copy')
      ta.remove()
    } catch (e) { ok = false }
  }
  return ok
}

/* ---------- 表空间 ---------- */
export async function fetchTablespaces(cid) {
  return api('/api/meta/tablespaces?' + enc({ connection_id: cid }))
}

export async function createTablespace(cid, name, path) {
  return api('/api/create/tablespace', {
    method: 'POST',
    body: { connection_id: cid, name, path }
  })
}

/* ---------- schema ---------- */
export async function fetchSchemas(cid) {
  const j = await api('/api/meta/schemas?' + enc({ connection_id: cid }))
  if (!j || j.ok === false) throw new Error(apiErr(j, '读取 Schema 列表失败'))
  const arr = Array.isArray(j.schemas) ? j.schemas : []
  return arr.map(x => (typeof x === 'string' ? x : (x && (x.name || x.schema)) || '')).filter(Boolean)
}

/* ---------- 触发器 ---------- */
export async function fetchTriggers(cid, schema) {
  return api('/api/meta/triggers?' + enc({ connection_id: cid, schema: schema || '' }))
}

/**
 * 触发器启停状态：/api/meta/triggers 不返回 tgenabled，用真实 SQL 补充读取。
 * 失败时不阻断列表，由调用方降级展示。
 */
export async function fetchTriggerStates(cid, schema) {
  const sql =
    'SELECT t.tgname, t.tgenabled, c.relname ' +
    'FROM pg_trigger t JOIN pg_class c ON c.oid = t.tgrelid ' +
    'JOIN pg_namespace n ON n.oid = c.relnamespace ' +
    'WHERE NOT t.tgisinternal AND n.nspname = ' + qlit(schema || 'public')
  try {
    const j = await runSql(cid, sql)
    const cols = (j.columns || []).map(c => (typeof c === 'string' ? c : (c && c.name) || ''))
    const map = {}
    ;(j.rows || []).forEach(r => {
      const o = {}
      cols.forEach((c, i) => { if (c) o[c] = r[i] })
      const key = String(o.relname || '') + '.' + String(o.tgname || '')
      const v = String(o.tgenabled || '')
      map[key] = v === 'D' ? 'DISABLE' : (v === 'O' ? 'ENABLE' : (v === 'A' ? 'ALWAYS' : (v === 'R' ? 'REPLICA' : v)))
    })
    return { map, error: '' }
  } catch (e) {
    return { map: {}, error: errText(e) }
  }
}

export async function alterTrigger(cid, payload) {
  return api('/api/alter/trigger', {
    method: 'POST',
    body: Object.assign({ connection_id: cid }, payload || {})
  })
}

/* ---------- 事件 ---------- */
export async function fetchEvents(cid, schema) {
  return api('/api/meta/events?' + enc({ connection_id: cid, schema: schema || '' }))
}

export async function alterEvent(cid, payload) {
  return api('/api/alter/event', {
    method: 'POST',
    body: Object.assign({ connection_id: cid }, payload || {})
  })
}

/* ---------- PostgreSQL 方言 SQL 预览 ---------- */
export function pgTablespaceCreateSql(name, path, dbName) {
  const nm = String(name || '').trim() || 'ts_new'
  const loc = String(path || '').trim() || ('/ssd/pg/' + nm)
  const db = String(dbName || '').trim() || 'postgres'
  return 'CREATE TABLESPACE ' + qident(nm) + '\n' +
    "  LOCATION '" + loc.replace(/'/g, "''") + "';\n\n" +
    '-- 可选：将该表空间设为数据库默认\n' +
    '-- ALTER DATABASE ' + db + ' SET TABLESPACE = ' + nm + ';\n' +
    '-- 需要超级用户权限，且目录必须为空、属主为 postgres。'
}

export function pgTablespaceRowSql(name) {
  const nm = String(name || '')
  return '-- 表空间 ' + nm + '\n' +
    'CHECKPOINT;\n' +
    'SELECT spcname, pg_tablespace_location(oid) AS location FROM pg_tablespace WHERE spcname = ' + qlit(nm) + ';\n' +
    '-- 扩展（替换目录）：\n' +
    '-- ALTER TABLESPACE ' + nm + ' SET (seq_page_cost = 1.1);'
}

export function pgTriggerCreateSql(fields) {
  const schema = String((fields && fields.schema) || 'public').trim() || 'public'
  const name = String((fields && fields.name) || '').trim() || 'trg_new'
  const table = String((fields && fields.table) || '').trim()
  const timing = String((fields && fields.timing) || 'BEFORE').trim() || 'BEFORE'
  const event = String((fields && fields.event) || 'INSERT').trim() || 'INSERT'
  const fn = String((fields && fields.fn) || '').trim() || 'trigger_function()'
  const full = String((fields && fields.definition) || '').trim()
  if (full) return full
  // PostgreSQL 的 CREATE TRIGGER 语法中触发器名不带 schema 限定（由 ON 的表所属 schema 决定）
  return 'CREATE TRIGGER ' + qident(name) + '\n' +
    '  ' + timing + ' ' + event + ' ON ' + qident(schema) + '.' + qident(table || 'table_name') + '\n' +
    '  FOR EACH ROW\n' +
    '  EXECUTE FUNCTION ' + fn + ';'
}

export function pgTriggerEnableSql(schema, table, name, enable) {
  return 'ALTER TABLE ' + qident(schema || 'public') + '.' + qident(table) + ' ' +
    (enable ? 'ENABLE' : 'DISABLE') + ' TRIGGER ' + qident(name) + ';'
}

export function pgTablespaceDefaultSql(dbName, name) {
  return 'ALTER DATABASE ' + qident(dbName || 'postgres') + ' SET TABLESPACE ' + qident(name) + ';'
}

export function pgTablespaceDropSql(name) {
  return 'DROP TABLESPACE ' + qident(name) + ';'
}
