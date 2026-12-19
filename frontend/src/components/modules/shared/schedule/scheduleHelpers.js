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


export const UNIT_OPTIONS = [
  ['second', '秒'],
  ['minute', '分钟'],
  ['hour', '小时'],
  ['day', '天']
]

export const WEEKDAY_OPTIONS = [
  [1, '周一'],
  [2, '周二'],
  [3, '周三'],
  [4, '周四'],
  [5, '周五'],
  [6, '周六'],
  [7, '周日']
]

export function unitLabel(u) {
  const hit = UNIT_OPTIONS.find(o => o[0] === String(u || ''))
  return hit ? hit[1] : String(u || '')
}

export function weekdayLabel(n) {
  const hit = WEEKDAY_OPTIONS.find(o => o[0] === Number(n))
  return hit ? hit[1] : String(n)
}

/** 任务列表里的调度摘要 */
export function fmtSchedule(t) {
  if (!t) return '—'
  const mode = txt(t.mode) || 'interval'
  if (mode === 'interval') {
    const val = Number(t.interval_value)
    const unit = unitLabel(t.interval_unit)
    const max = Number(t.max_runs || 0)
    let s = (isFinite(val) && val > 0 && unit)
      ? ('每 ' + val + ' ' + unit)
      : fmtInterval(t.interval_sec)
    if (max <= 0) s += '，循环'
    else if (max === 1) s += '，仅一次'
    else s += '，' + max + ' 次'
    return s
  }
  if (mode === 'weekly') {
    const wd = Array.isArray(t.weekdays)
      ? t.weekdays.map(Number).filter(n => n >= 1 && n <= 7).sort((a, b) => a - b)
      : []
    const max = Number(t.max_runs || 0)
    const wdText = wd.length
      ? wd.map(n => weekdayLabel(n).replace(/^周/, '')).join('/')
      : '—'
    let s = '每周' + wdText + ' ' + (txt(t.time) || '—')
    if (max <= 0) s += '，循环'
    else s += '，' + max + ' 次'
    return s
  }
  if (mode === 'date') {
    return (txt(t.date) || '—') + ' ' + (txt(t.time) || '—') + '，一次'
  }
  return '—'
}

export function taskCompleted(t) {
  if (!t) return false
  if (t.completed === true) return true
  const max = Number(t.max_runs || 0)
  return max > 0 && Number(t.runs_done || 0) >= max
}

/** 下一次执行时间（本地时间展示；已完成/停用显示对应文案） */
export function fmtNextRun(t) {
  if (!t) return '—'
  if (taskCompleted(t)) return '已完成'
  if (!t.enabled) return '—'
  if (!t.next_run) return '—'
  return fmtLocal(t.next_run)
}

/** 已执行 / 剩余次数 */
export function fmtRuns(t) {
  if (!t) return '—'
  const done = Number(t.runs_done || 0)
  const max = Number(t.max_runs || 0)
  if (max <= 0) return done + ' / 无限'
  return done + ' / ' + max + '（剩 ' + Math.max(0, max - done) + '）'
}
