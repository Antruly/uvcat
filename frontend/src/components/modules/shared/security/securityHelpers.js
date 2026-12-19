/**
 * 「安全与审计」模块常量与纯函数（时间格式化、CSV 导出、guard 配置解析等）。
 */

export const SQL_KINDS = ['mysql', 'mariadb', 'postgres', 'postgresql', 'oracle', 'sqlserver', 'mssql', 'sqlite']

export const TYPE_NAME = {
  mysql: 'MySQL', mariadb: 'MariaDB', postgres: 'PostgreSQL', oracle: 'Oracle',
  sqlserver: 'SQL Server', sqlite: 'SQLite', redis: 'Redis', mongo: 'MongoDB'
}

export const TABS = [
  ['audit', '审计日志'],
  ['logs', '日志查询'],
  ['approvals', '危险操作审批'],
  ['privacy', '隐私模式'],
  ['skills', 'Skills'],
  ['guard', '危险拦截'],
  ['rbac', '用户与角色']
]

export const GUARD_RULES = [
  { key: 'guard_block_drop_database', dom: 'secGuardBlockDropDatabase', label: 'DROP DATABASE/SCHEMA 拦截' },
  { key: 'guard_block_delete_without_where', dom: 'secGuardBlockDeleteWithoutWhere', label: 'DELETE 无 WHERE 拦截' },
  { key: 'guard_block_update_without_where', dom: 'secGuardBlockUpdateWithoutWhere', label: 'UPDATE 无 WHERE 拦截' },
  { key: 'guard_block_truncate', dom: 'secGuardBlockTruncate', label: 'TRUNCATE 拦截' },
  { key: 'guard_block_system_settings', dom: 'secGuardBlockSystemSettings', label: '系统设置（SET GLOBAL / ALTER SYSTEM）拦截' }
]

export const DEFAULT_GUARD_CFG = {
  guard_enabled: false,
  guard_block_drop_database: true,
  guard_block_delete_without_where: true,
  guard_block_update_without_where: true,
  guard_block_truncate: true,
  guard_block_system_settings: true
}

export function pad2(n) {
  n = Number(n) || 0
  return (n < 10 ? '0' : '') + n
}

export function fmtDateObj(d) {
  return d.getFullYear() + '-' + pad2(d.getMonth() + 1) + '-' + pad2(d.getDate()) + ' ' +
    pad2(d.getHours()) + ':' + pad2(d.getMinutes()) + ':' + pad2(d.getSeconds())
}

export function fmtTs(v) {
  if (v === null || v === undefined || v === '') return '—'
  if (typeof v === 'number' || /^\d+$/.test(String(v))) {
    const n = Number(v)
    if (!isFinite(n) || n <= 0) return '—'
    const d = new Date(n)
    return isNaN(d.getTime()) ? '—' : fmtDateObj(d)
  }
  const s = String(v)
  const d2 = new Date(s)
  if (!isNaN(d2.getTime())) return fmtDateObj(d2)
  return s
}

export function fmtMs(ms) {
  const n = Number(ms)
  if (!isFinite(n) || n <= 0) return '—'
  const d = new Date(n)
  return isNaN(d.getTime()) ? '—' : fmtDateObj(d)
}

export function byteLen(s) {
  s = String(s == null ? '' : s)
  try { if (typeof TextEncoder !== 'undefined') return new TextEncoder().encode(s).length } catch (e) {}
  try { return new Blob([s]).size } catch (e) {}
  let n = 0
  for (let i = 0; i < s.length; i++) {
    const c = s.charCodeAt(i)
    if (c < 0x80) n += 1
    else if (c < 0x800) n += 2
    else if (c >= 0xD800 && c <= 0xDBFF && i + 1 < s.length) {
      const d = s.charCodeAt(i + 1)
      if (d >= 0xDC00 && d <= 0xDFFF) { n += 4; i++ } else n += 3
    } else n += 3
  }
  return n
}

export function isSqlConn(c) {
  return !!c && SQL_KINDS.includes(String(c.db || '').toLowerCase())
}

export function connLabel(c) {
  const eng = String((c && c.db) || '').toLowerCase()
  return String((c && (c.name || c.id)) || '') + ' · ' + (TYPE_NAME[eng] || eng)
}

export function normalizeAudit(e) {
  e = e || {}
  return {
    id: e.id,
    ts: e.ts,
    actor: String(e.actor == null ? '' : e.actor),
    actor_type: String(e.actor_type == null ? '' : e.actor_type),
    action: String(e.action == null ? '' : e.action),
    connection_id: String(e.connection_id == null ? '' : e.connection_id),
    schema: String(e.schema == null ? '' : e.schema),
    sql: String(e.sql == null ? '' : e.sql),
    ok: !!e.ok,
    code: String(e.code == null ? '' : e.code),
    error: String(e.error == null ? '' : e.error),
    elapsed_ms: e.elapsed_ms,
    detail: String(e.detail == null ? '' : e.detail)
  }
}

export function riskText(r) {
  const s = String(r == null ? '' : r)
  if (!s) return '—'
  const l = s.toLowerCase()
  if (l === 'high') return '高'
  if (l === 'medium' || l === 'med' || l === 'mid') return '中'
  if (l === 'low') return '低'
  return s
}

export function riskCls(r) {
  const s = String(r == null ? '' : r)
  if (!s) return 'n'
  const l = s.toLowerCase()
  if (l === 'high') return 'r'
  if (l === 'medium' || l === 'med' || l === 'mid') return 'y'
  if (l === 'low') return 'g'
  return 'n'
}

export function statusCls(st) {
  const s = String(st == null ? '' : st)
  if (s === 'pending') return 'y'
  if (s === 'approved') return 'sec-blue'
  if (s === 'executed') return 'sec-green'
  if (s === 'rejected') return 'n'
  if (s === 'failed') return 'r'
  return 'n'
}

export function actorCls(t) {
  const s = String(t == null ? '' : t)
  if (!s) return 'n'
  if (s === 'user') return 'g'
  if (s === 'api_key') return 'y'
  return 'n'
}

export function pickGuardCfg(src, fb) {
  src = src || {}
  fb = fb || {}
  const g = (src.guard && typeof src.guard === 'object') ? src.guard : src
  function pick(k, alt, defVal) {
    if (src[k] !== undefined && src[k] !== null) return !!src[k]
    if (g[k] !== undefined && g[k] !== null) return !!g[k]
    if (alt && g[alt] !== undefined && g[alt] !== null) return !!g[alt]
    if (alt && src[alt] !== undefined && src[alt] !== null) return !!src[alt]
    return !!defVal
  }
  return {
    guard_enabled: pick('guard_enabled', 'enabled', fb.guard_enabled),
    guard_block_drop_database: pick('guard_block_drop_database', 'block_drop_database', fb.guard_block_drop_database),
    guard_block_delete_without_where: pick('guard_block_delete_without_where', 'block_delete_without_where', fb.guard_block_delete_without_where),
    guard_block_update_without_where: pick('guard_block_update_without_where', 'block_update_without_where', fb.guard_block_update_without_where),
    guard_block_truncate: pick('guard_block_truncate', 'block_truncate', fb.guard_block_truncate),
    guard_block_system_settings: pick('guard_block_system_settings', 'block_system_settings', fb.guard_block_system_settings)
  }
}

export function buildAuditQuery(filters) {
  const f = filters || {}
  const parts = []
  const add = (k, v) => {
    if (v === undefined || v === null) return
    const s = String(v)
    if (s === '') return
    parts.push(encodeURIComponent(k) + '=' + encodeURIComponent(s))
  }
  add('actor', String(f.actor || '').trim())
  add('action', String(f.action || '').trim())
  add('connection_id', String(f.connection_id || '').trim())
  if (String(f.ok == null ? '' : f.ok) !== '') add('ok', f.ok)
  if (String(f.limit == null ? '' : f.limit) !== '') add('limit', f.limit)
  return parts.join('&')
}

function csvCell(v) {
  const s = v === null || v === undefined ? '' : String(v)
  if (/[",\r\n]/.test(s)) return '"' + s.replace(/"/g, '""') + '"'
  return s
}

export function auditEntriesToCsv(entries) {
  const cols = ['id', 'ts', 'actor', 'actor_type', 'action', 'connection_id', 'schema', 'sql', 'elapsed_ms', 'ok', 'code', 'error', 'detail']
  const lines = [cols.join(',')]
  ;(Array.isArray(entries) ? entries : []).forEach(e => {
    e = e || {}
    lines.push(cols.map(c => csvCell(e[c])).join(','))
  })
  return '﻿' + lines.join('\r\n') + '\r\n'
}

export function auditCsvFilename(now) {
  const d = now instanceof Date ? now : new Date()
  return 'audit-' + d.getFullYear() + pad2(d.getMonth() + 1) + pad2(d.getDate()) +
    '-' + pad2(d.getHours()) + pad2(d.getMinutes()) + pad2(d.getSeconds()) + '.csv'
}

export function downloadText(filename, text, mime) {
  const blob = new Blob([text], { type: mime || 'text/plain;charset=utf-8' })
  const url = URL.createObjectURL(blob)
  const a = document.createElement('a')
  a.href = url
  a.download = filename
  a.style.display = 'none'
  document.body.appendChild(a)
  a.click()
  if (a.parentNode) a.parentNode.removeChild(a)
  setTimeout(() => { try { URL.revokeObjectURL(url) } catch (e) {} }, 1000)
}
