/** Oracle 数据库功能模块（db-users / tablespace / triggers）：真实后端调用与方言 SQL 工具（无 mock） */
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

export function isOracleConn(c) {
  return String((c && (c.db || c.kind)) || '').toLowerCase() === 'oracle'
}

export function oracleConnections(list, fallback) {
  const arr = (Array.isArray(list) ? list : []).filter(isOracleConn)
  if (isOracleConn(fallback) && fallback.id && !arr.some(c => c.id === fallback.id)) {
    return [fallback].concat(arr)
  }
  return arr
}

export function findOracleConn(connsList, fallback, id) {
  const list = Array.isArray(connsList) ? connsList : []
  if (id) {
    const hit = list.find(c => c.id === id)
    if (hit) return hit
    if (isOracleConn(fallback) && fallback.id === id) return fallback
  }
  return (isOracleConn(fallback) ? fallback : null) || list[0] || null
}

/** Oracle 无引号标识符自动大写；展示/生成默认 schema 时统一大写 */
export function upperName(s) {
  return String(s == null ? '' : s).trim().toUpperCase()
}

export function oident(s) {
  return '"' + String(s == null ? '' : s).replace(/"/g, '""') + '"'
}

export function olit(s) {
  return "'" + String(s == null ? '' : s).replace(/'/g, "''") + "'"
}

export function maskSqlSecrets(sql) {
  return String(sql || '')
    .replace(/(IDENTIFIED\s+BY\s+)(?:"(?:[^"]|"")*"|'(?:[^']|'')*')/gi, '$1"***"')
    .replace(/(PASSWORD\s*=?\s*)(N?'(?:[^']|'')*')/gi, "$1'***'")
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

/* ---------- 数据库用户 ---------- */
export async function fetchUsers(cid) {
  return api('/api/meta/users?' + enc({ connection_id: cid }))
}

export async function fetchUserDetails(cid) {
  return api('/api/meta/user_details?' + enc({ connection_id: cid }))
}

export async function createUser(cid, name, password) {
  return api('/api/create/user', {
    method: 'POST',
    body: { connection_id: cid, name, password }
  })
}

export async function alterUser(cid, user, payload) {
  return api('/api/user/alter', {
    method: 'POST',
    body: Object.assign({ connection_id: cid, user }, payload || {})
  })
}

export function oracleCreateUserSql(name) {
  const nm = upperName(name) || 'APP_USER'
  return 'CREATE USER ' + oident(nm) + ' IDENTIFIED BY "***";\n' +
    '-- Oracle 用户即 Schema，无 host 概念；如需登录请按需授权：\n' +
    '-- GRANT CONNECT, RESOURCE TO ' + oident(nm) + ';'
}

export function oracleAlterUserSql(name, kind) {
  const nm = upperName(name) || 'APP_USER'
  if (kind === 'password') return 'ALTER USER ' + oident(nm) + ' IDENTIFIED BY "***";'
  if (kind === 'drop') return 'DROP USER ' + oident(nm) + ' CASCADE;'
  if (kind) return 'ALTER USER ' + oident(nm) + ' ' + kind + ';'
  return '-- 选择用户后可预览 ALTER USER / DROP USER SQL'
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

export async function runSql(cid, sql) {
  const j = await api('/api/query', { method: 'POST', body: { connection_id: cid, sql } })
  if (!j || j.ok === false) throw new Error(apiErr(j, '执行 SQL 失败'))
  return j
}

export function formatBytes(n) {
  return fmtSize(n == null || n === '' ? 0 : n)
}

export function normalizeTablespace(r) {
  const row = r || {}
  const hasSize = row.size_bytes !== undefined && row.size_bytes !== null && row.size_bytes !== ''
  const size = hasSize ? Number(row.size_bytes) : 0
  const hasUsed = row.used_bytes !== undefined && row.used_bytes !== null && row.used_bytes !== ''
  const used = hasUsed ? Number(row.used_bytes) : null
  const pct = hasSize && hasUsed && size > 0
    ? Math.max(0, Math.min(100, Math.round((used / size) * 100)))
    : null
  const type = String(row.type || '')
  const tUp = type.toUpperCase()
  let typeLabel = type || '—'
  let badge = 'n'
  if (tUp === 'PERMANENT') { typeLabel = 'PERMANENT'; badge = 'g' }
  else if (tUp === 'TEMPORARY') { typeLabel = 'TEMPORARY'; badge = 'y' }
  else if (tUp === 'UNDO') { typeLabel = 'UNDO'; badge = 'y' }
  return {
    name: String(row.name || ''),
    type,
    typeLabel,
    typeBadge: badge,
    sizeBytes: Number.isFinite(size) ? size : 0,
    sizeText: hasSize && Number.isFinite(size) ? formatBytes(size) : '—',
    used: used != null && Number.isFinite(used) ? used : null,
    usedText: hasUsed && Number.isFinite(used) ? formatBytes(used) : '—',
    pct,
    autoextend: !!row.autoextend,
    autoText: row.autoextend ? '是' : '否',
    raw: row
  }
}

export function isOracleSystemTablespace(row) {
  const n = String((row && row.name) || '').toUpperCase()
  const t = String((row && row.type) || '').toUpperCase()
  return /^(SYSTEM|SYSAUX|TEMP|UNDO|USERS$)/.test(n) ||
    /^(TEMPORARY|UNDO)$/.test(t)
}

export function oracleTablespaceCreateSql(name, path, sizeMB, auto) {
  const nm = String(name || '').trim() || 'TS_NEW'
  const pth = String(path || '').trim() || ('/opt/oracle/oradata/ORCL/' + nm.toLowerCase() + '.dbf')
  const sz = String(sizeMB || '64').replace(/[^\d]/g, '') || '64'
  const ae = auto === false ? 'OFF' : 'ON NEXT 16M MAXSIZE UNLIMITED'
  return 'CREATE TABLESPACE ' + nm + '\n' +
    "  DATAFILE '" + pth.replace(/'/g, "''") + "'\n" +
    '  SIZE ' + sz + 'M\n' +
    '  AUTOEXTEND ' + ae + '\n' +
    '  ONLINE;\n\n' +
    '-- 创建后可将用户默认表空间指向它\n' +
    '-- ALTER USER DEV DEFAULT TABLESPACE ' + nm + ';'
}

export function oracleTablespaceRowSql(name) {
  const nm = String(name || '').trim()
  const low = nm.toLowerCase() || 'ts_new'
  return '-- 表空间 ' + nm + '\n' +
    "SELECT tablespace_name, file_name, bytes/1024/1024 AS mb, autoextensible FROM dba_data_files WHERE tablespace_name = '" + nm.replace(/'/g, "''") + "';\n" +
    '-- 扩展数据文件：\n' +
    "ALTER TABLESPACE " + nm + " ADD DATAFILE '/opt/oracle/oradata/ORCL/" + low + "02.dbf' SIZE 256M AUTOEXTEND ON NEXT 16M MAXSIZE UNLIMITED;"
}

export function oracleTablespaceExtendSql(name) {
  const nm = String(name || '').trim()
  const low = nm.toLowerCase() || 'ts_new'
  return "ALTER TABLESPACE " + nm + " ADD DATAFILE '/opt/oracle/oradata/ORCL/" + low + "02.dbf' SIZE 256M AUTOEXTEND ON NEXT 16M MAXSIZE UNLIMITED;"
}

export function oracleTablespaceDefaultSql(name) {
  const nm = String(name || '').trim()
  return 'ALTER DATABASE DEFAULT TABLESPACE ' + nm + ';'
}

export function oracleTablespaceDropSql(name) {
  const nm = String(name || '').trim()
  return 'DROP TABLESPACE ' + nm + ' INCLUDING CONTENTS AND DATAFILES;'
}

/* ---------- Schema ---------- */
export function parseSchemaNames(j) {
  const arr = Array.isArray(j) ? j : ((j && (j.schemas || j.items)) || [])
  if (!Array.isArray(arr)) return []
  const out = []
  const seen = {}
  arr.forEach(x => {
    const nm = typeof x === 'string' ? x : ((x && (x.name || x.schema || x.database || x.table_schema)) || '')
    const s = String(nm || '').trim()
    if (s && !seen[s]) { seen[s] = true; out.push(s) }
  })
  return out
}

export async function fetchSchemas(cid) {
  return api('/api/meta/schemas?' + enc({ connection_id: cid }))
}

export async function fetchTables(cid, schema) {
  return api('/api/meta/tables?' + enc({ connection_id: cid, schema: schema || '' }))
}

export function parseTableNames(j) {
  const arr = (j && (j.tables || j.items)) || []
  if (!Array.isArray(arr)) return []
  const out = []
  const seen = {}
  arr.forEach(x => {
    const nm = typeof x === 'string' ? x : ((x && (x.name || x.table || x.table_name)) || '')
    const s = String(nm || '').trim()
    if (s && !seen[s]) { seen[s] = true; out.push(s) }
  })
  return out
}

/* ---------- 触发器 ---------- */
export async function fetchTriggers(cid, schema) {
  return api('/api/meta/triggers?' + enc({ connection_id: cid, schema: schema || '' }))
}

export async function alterTrigger(cid, payload) {
  return api('/api/alter/trigger', {
    method: 'POST',
    body: Object.assign({ connection_id: cid }, payload || {})
  })
}

export function oracleTriggerPreviewSql(fields) {
  const schema = String((fields && fields.schema) || 'SYSTEM').trim().toUpperCase()
  const name = String((fields && fields.name) || 'TRG_NEW').trim()
  const def = String((fields && fields.definition) || '').trim()
  if (def) return def
  const table = String((fields && fields.table) || '').trim() || 'TABLE_NAME'
  const timing = String((fields && fields.timing) || 'BEFORE').trim() || 'BEFORE'
  const event = String((fields && fields.event) || 'INSERT').trim() || 'INSERT'
  const stmt = String((fields && fields.statement) || '').trim() || 'NULL;'
  return 'CREATE OR REPLACE TRIGGER ' + oident(schema) + '.' + oident(name) +
    ' ' + timing + ' ' + event + ' ON ' + oident(schema) + '.' + oident(table) +
    ' FOR EACH ROW\n' + stmt
}
