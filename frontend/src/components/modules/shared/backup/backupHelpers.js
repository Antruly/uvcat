/** 通用「备份与还原」模块的纯函数与本地工具路径配置 */

export const TOOL_CFG_KEY = 'uvcat.toolPaths'

export const DEF_ARGS = {
  mysql: '--single-transaction --routines --triggers',
  mariadb: '--single-transaction --routines --triggers',
  postgres: '-Fc --no-owner',
  postgresql: '-Fc --no-owner'
}

export const INC_INFO = {
  mysql: { inc: true, note: 'binlog（--flush-logs + 定期归档 binlog）' },
  mariadb: { inc: true, note: 'binlog（--flush-logs + 归档 binlog）' },
  postgres: { inc: true, note: 'WAL 归档 / pg_basebackup 增量备份' },
  postgresql: { inc: true, note: 'WAL 归档 / pg_basebackup 增量备份' },
  oracle: { inc: true, note: 'RMAN LEVEL 1 增量备份' },
  sqlserver: { inc: true, note: 'BACKUP DATABASE … WITH DIFFERENTIAL / LOG（差异 / 事务日志）' },
  mssql: { inc: true, note: 'BACKUP DATABASE … WITH DIFFERENTIAL / LOG（差异 / 事务日志）' },
  mongo: { inc: true, note: '--oplog / 变更流（change stream）' },
  mongodb: { inc: true, note: '--oplog / 变更流（change stream）' },
  redis: { inc: false, note: '仅快照备份（RDB / AOF 由服务端配置决定，不支持增量）' },
  sqlite: { inc: false, note: '文件型数据库：仅全量文件快照，不支持增量' }
}

const CONN_META = {
  mysql: { label: 'MySQL', dump: 'mysqldump', restore: 'mysql', ext: 'sql', fmt: '' },
  mariadb: { label: 'MariaDB', dump: 'mysqldump', restore: 'mysql', ext: 'sql', fmt: '' },
  postgres: { label: 'PostgreSQL', dump: 'pg_dump', restore: 'pg_restore', ext: 'dump', fmt: 'pg_custom' },
  postgresql: { label: 'PostgreSQL', dump: 'pg_dump', restore: 'pg_restore', ext: 'dump', fmt: 'pg_custom' },
  oracle: { label: 'Oracle', dump: 'expdp', restore: 'impdp', ext: 'dmp', fmt: '' },
  sqlserver: { label: 'SQL Server', dump: 'tsql', restore: 'tsql', ext: 'bak', fmt: 'mssql_bak' },
  mssql: { label: 'SQL Server', dump: 'tsql', restore: 'tsql', ext: 'bak', fmt: 'mssql_bak' },
  mongo: { label: 'MongoDB', dump: 'mongodump', restore: 'mongorestore', ext: 'archive', fmt: 'mongo_archive' },
  mongodb: { label: 'MongoDB', dump: 'mongodump', restore: 'mongorestore', ext: 'archive', fmt: 'mongo_archive' },
  redis: { label: 'Redis', dump: 'redis-cli', restore: 'redis-cli', ext: 'rdb', fmt: '' },
  sqlite: { label: 'SQLite', dump: 'sqlite3', restore: 'sqlite3', ext: 'db', fmt: 'sqlite_file' }
}

export function connMeta(kind) {
  const k = String(kind || '').toLowerCase()
  return CONN_META[k] || CONN_META.mysql
}

export function engineOf(conn) {
  return String((conn && conn.db) || '').toLowerCase()
}

export function defArgsOf(eng) {
  return DEF_ARGS[String(eng || '').toLowerCase()] || ''
}

export function incInfoOf(eng) {
  return INC_INFO[String(eng || '').toLowerCase()] || INC_INFO.mysql
}

export function isSqlConn(conn) {
  const k = engineOf(conn)
  return k === 'mysql' || k === 'mariadb' || k === 'postgres' || k === 'postgresql' ||
    k === 'sqlserver' || k === 'mssql' || k === 'oracle' || k === 'sqlite'
}

export function isMongoConn(conn) {
  const k = engineOf(conn)
  return k === 'mongo' || k === 'mongodb'
}

export function isRedisConn(conn) {
  return engineOf(conn) === 'redis'
}

export function loadToolCfg() {
  try {
    const v = JSON.parse(localStorage.getItem(TOOL_CFG_KEY) || '{}')
    return v && typeof v === 'object' ? v : {}
  } catch (e) {
    return {}
  }
}

export function saveToolCfg(v) {
  try {
    localStorage.setItem(TOOL_CFG_KEY, JSON.stringify(v || {}))
  } catch (e) {}
}

export function defaultToolPath(tools, name) {
  const tdir = (tools && tools.tool_dir) || ''
  return tdir ? String(tdir).replace(/\/$/, '') + '/' + name : name
}

export function stamp() {
  const d = new Date()
  const p = n => (n < 10 ? '0' : '') + n
  return '' + d.getFullYear() + p(d.getMonth() + 1) + p(d.getDate()) +
    '-' + p(d.getHours()) + p(d.getMinutes()) + p(d.getSeconds())
}

export function safe(s) {
  return String(s || 'x').replace(/[^A-Za-z0-9_.-]+/g, '_').slice(0, 48) || 'x'
}

export function basename(path) {
  const s = String(path || '')
  const i = s.lastIndexOf('/')
  return i >= 0 ? s.slice(i + 1) : s
}

export function nativeRestoreFmt(name) {
  const s = String(name || '')
  const i = s.lastIndexOf('.')
  const ext = (i >= 0 ? s.slice(i + 1) : '').toLowerCase()
  if (ext === 'dump') return 'pg_custom'
  if (ext === 'bak') return 'mssql_bak'
  if (ext === 'db') return 'sqlite_file'
  if (ext === 'archive') return 'mongo_archive'
  return ''
}

export function fmtLabel(f) {
  if (f === 'uvb') return '.uvbak'
  if (f === 'native') return 'native'
  if (f === 'sql') return '.sql'
  return '目录'
}

export function backupNameParts(name) {
  const s = String(name || '')
  const a = s.split('__')
  if (a.length >= 4) {
    return { conn: a[0], schema: a[1], kind: a[2], rest: a.slice(3).join('__') }
  }
  return { conn: '', schema: '', kind: '', rest: '' }
}

export function backupSchemaOf(it) {
  const p = backupNameParts(it && it.name)
  return p.schema || ''
}

export function backupEngineLabel(it, conns, fallbackConn) {
  const p = backupNameParts(it && it.name)
  if (!p.conn) return fallbackConn ? connMeta(fallbackConn.db).label : '—'
  if (fallbackConn && safe(fallbackConn.name) === p.conn) return connMeta(fallbackConn.db).label
  const hit = (conns || []).find(c => c && safe(c.name) === p.conn)
  return hit ? connMeta(hit.db).label : '—'
}

export function schemaFromItem(it) {
  const p = backupNameParts(it && it.name)
  if (p.schema) return p.schema
  const a = String((it && it.name) || '').split('__')
  return a.length >= 2 ? a[1] : ''
}

/** 上传 SQL 还原时切换到目标库（后端 /api/import/sql 按当前会话库执行） */
export function schemaSwitchSql(conn, schema) {
  const s = String(schema || '').trim()
  if (!s) return ''
  const k = engineOf(conn)
  if (k === 'mysql' || k === 'mariadb') {
    return 'USE `' + s.replace(/`/g, '``') + '`;\n'
  }
  if (k === 'postgres' || k === 'postgresql') {
    return 'SET search_path TO "' + s.replace(/"/g, '""') + '";\n'
  }
  if (k === 'sqlserver' || k === 'mssql') {
    return 'USE [' + s.replace(/]/g, ']]') + '];\n'
  }
  return ''
}

export function defaultSchema(c, treeCurDb, names) {
  if (!c) return ''
  const list = Array.isArray(names) ? names : null
  const inList = n => !!(n && (!list || list.indexOf(n) >= 0))
  try {
    if (treeCurDb && treeCurDb.connId === c.id && treeCurDb.name && inList(treeCurDb.name)) {
      return treeCurDb.name
    }
  } catch (e) {}
  const eng = String(c.db || '').toLowerCase()
  if (eng === 'sqlite') {
    if (list && list.length) {
      if (list.indexOf('main') >= 0) return 'main'
      if (c.dbname && list.indexOf(c.dbname) >= 0) return c.dbname
      return list[0]
    }
    return 'main'
  }
  const def = c.dbname || ''
  if (def && inList(def)) return def
  return (list && list.length) ? list[0] : ''
}

export function errText(e) {
  if (e == null) return '操作失败'
  if (typeof e === 'string') return e
  if (e.message) return String(e.message)
  if (e.error) return String(e.error)
  return String(e)
}

export function apiErr(j, fallback) {
  if (j && j.error != null && String(j.error) !== '') return String(j.error)
  if (j && j.stderr != null && String(j.stderr) !== '') return String(j.stderr)
  if (j && j.first_error != null && String(j.first_error) !== '') return String(j.first_error)
  if (j && j.message != null && String(j.message) !== '') return String(j.message)
  return fallback || '后端返回失败'
}

export function errorDetailList(j) {
  if (!j) return []
  const out = []
  if (j.error != null && String(j.error) !== '') out.push(String(j.error))
  if (j.stderr != null && String(j.stderr) !== '') out.push(String(j.stderr))
  if (j.first_error != null && String(j.first_error) !== '') out.push(String(j.first_error))
  const errs = j.errors == null ? [] : (Array.isArray(j.errors) ? j.errors : [j.errors])
  for (const e of errs.slice(0, 8)) {
    if (e == null) continue
    if (typeof e === 'string') out.push(e)
    else if (typeof e === 'object') out.push(String(e.reason || e.error || JSON.stringify(e)))
    else out.push(String(e))
  }
  if (Array.isArray(j.conflicts) && j.conflicts.length) {
    out.push(j.conflicts.slice(0, 8).map(x => typeof x === 'string' ? x : JSON.stringify(x)).join('；'))
  }
  return out
}

export async function copyText(text) {
  const val = String(text == null ? '' : text)
  try {
    if (navigator.clipboard && navigator.clipboard.writeText) {
      await navigator.clipboard.writeText(val)
      return true
    }
  } catch (e) {}
  try {
    const ta = document.createElement('textarea')
    ta.value = val
    ta.style.position = 'fixed'
    ta.style.left = '-9999px'
    document.body.appendChild(ta)
    ta.select()
    const ok = document.execCommand('copy')
    document.body.removeChild(ta)
    return ok
  } catch (e) {
    return false
  }
}

export function triggerBlobDownload(name, blob) {
  const a = document.createElement('a')
  const u = URL.createObjectURL(blob)
  a.href = u
  a.download = name || 'download.bin'
  document.body.appendChild(a)
  a.click()
  setTimeout(() => {
    URL.revokeObjectURL(u)
    a.remove()
  }, 1000)
}
