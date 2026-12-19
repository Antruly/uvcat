/** 通用「任务调度」模块的纯函数与格式化工具 */
import { txt } from './scheduleApi'

/** 与参考页一致的 SQL 连接判定（store.js 已归一化引擎名） */
export function isSqlConn(conn) {
  return !!conn && ['mysql', 'mariadb', 'postgres', 'postgresql', 'sqlserver', 'mssql', 'oracle', 'sqlite'].includes(String(conn.db || '').toLowerCase())
}

export const KIND_INFO = {
  schema: { label: '整库备份', cls: 'y' },
  dump_sql: { label: 'SQL 导出', cls: 'y' },
  native: { label: '原生工具备份', cls: 'y' },
  query: { label: '查询', cls: 'g' },
  export: { label: '导出文件', cls: 'g' },
  import: { label: '导入文件', cls: 'g' },
  sync_structure: { label: '结构同步', cls: 'n' },
  sync_data: { label: '数据同步', cls: 'n' },
  transfer: { label: '传输', cls: 'n' },
  transfer_template: { label: '模板传输', cls: 'n' }
}

export const KIND_OPTIONS = [
  ['schema', '整库备份'],
  ['dump_sql', 'SQL 导出'],
  ['native', '原生工具备份'],
  ['query', '查询'],
  ['export', '导出文件'],
  ['import', '导入文件'],
  ['sync_structure', '结构同步'],
  ['sync_data', '数据同步'],
  ['transfer', '传输'],
  ['transfer_template', '模板传输']
]

/** 参考页头部「kind 支持 ...」提示，与后端 /api/schedule/add 接受的值一致 */
export const KIND_SUPPORT_TEXT = 'kind 支持 ' + KIND_OPTIONS.map(o => o[0]).join(' / ')

export function kindInfo(kind) {
  return KIND_INFO[txt(kind)] || null
}

export function kindLabel(kind) {
  const info = KIND_INFO[txt(kind)]
  return info ? info.label : ''
}

export function pad2(n) {
  return (n < 10 ? '0' : '') + n
}

export function fmtTime(s) {
  if (s == null || s === '') return '—'
  let d
  if (s instanceof Date) d = s
  else if (typeof s === 'number' || /^\d+$/.test(String(s))) {
    const n = Number(s)
    if (!isFinite(n)) return '—'
    d = new Date(n < 1e12 ? n * 1000 : n)
  } else {
    d = new Date(s)
  }
  if (!d || isNaN(d.getTime())) return '—'
  return d.getFullYear() + '-' + pad2(d.getMonth() + 1) + '-' + pad2(d.getDate()) + ' ' +
    pad2(d.getHours()) + ':' + pad2(d.getMinutes()) + ':' + pad2(d.getSeconds())
}

export function fmtLocal(iso) {
  if (!iso) return '—'
  const s = String(iso).trim()
  if (!s) return '—'
  let s2 = s.replace(' ', 'T')
  if (/^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}(\.\d+)?$/.test(s2)) s2 += 'Z'
  const d = new Date(s2)
  if (isNaN(d.getTime())) return s
  return fmtTime(d)
}

export function fmtInterval(sec) {
  const n = Number(sec)
  if (!isFinite(n) || n <= 0) return '—'
  if (n % 60 === 0) return '每 ' + (n / 60) + ' 分钟'
  return '每 ' + n + ' 秒'
}

export function apiName(conn) {
  if (!conn) return ''
  return txt(conn.name || conn.id || '')
}

export function connOptionLabel(c) {
  return txt(c && c.name) + ' · ' + txt(c && c.db)
}

/**
 * 按任务响应里的 connection {kind, host, port, user, database} 匹配已保存的 SQL 连接。
 * 与参考页 findTaskConn 判定一致。
 */
export function findTaskConn(taskConn, allConns) {
  const c = taskConn || {}
  const kind = txt(c.kind).toLowerCase()
  const db = txt(c.database).toLowerCase()
  const host = txt(c.host).toLowerCase()
  let port = txt(c.port).toLowerCase()
  if (port === '0') port = ''
  const user = txt(c.user).toLowerCase()
  const list = allConns || []
  for (let i = 0; i < list.length; i++) {
    const x = list[i]
    if (!x) continue
    if (txt(x.db).toLowerCase() !== kind) continue
    const xdb = txt(x.dbname || '').toLowerCase()
    if (xdb !== db) continue
    if (kind === 'sqlite') return x
    const xh = txt(x.host).toLowerCase()
    let xp = txt(x.port).toLowerCase()
    if (xp === '0') xp = ''
    const xu = txt(x.user).toLowerCase()
    if (xh === host && xp === port && xu === user) return x
  }
  return null
}

export function taskConnText(c) {
  c = c || {}
  const kind = txt(c.kind)
  if (kind.toLowerCase() === 'sqlite') {
    return 'sqlite · ' + (txt(c.database) || '—')
  }
  const hp = txt(c.host) + (c.port != null && txt(c.port) !== '' ? ':' + txt(c.port) : '')
  return (kind || '—') + ' · ' + (txt(c.user) || '—') + '@' + (hp || '—') + '/' + (txt(c.database) || '—')
}

export function nativeHintFor(conn) {
  const k = conn ? String(conn.db || '').toLowerCase() : ''
  if (k === 'postgres') return '当前连接：PostgreSQL，推荐 pg_custom（也可选 sql_dump）'
  if (k === 'sqlserver') return '当前连接：SQL Server，推荐 mssql_bak'
  if (k === 'sqlite') return '当前连接：SQLite，推荐 sqlite_file'
  if (k === 'mysql' || k === 'mariadb') return '当前连接：MySQL / MariaDB，推荐 sql_dump'
  return '默认 sql_dump；PostgreSQL 可用 pg_custom，SQL Server 用 mssql_bak，SQLite 用 sqlite_file'
}

export function clampLimit(v) {
  const n = parseInt(v, 10)
  if (!isFinite(n)) return 50
  if (n < 1) return 1
  if (n > 200) return 200
  return n
}
