/** MySQL / MariaDB 表空间、事件、触发器模块的纯函数与真实接口辅助 */
import { rawFetch } from '../../../api'

export const ENGINE_NAME = { mysql: 'MySQL', mariadb: 'MariaDB' }

export function isMySqlConn(c) {
  const k = String((c && (c.db || c.kind)) || '').toLowerCase()
  return k === 'mysql' || k === 'mariadb'
}

export function engineLabel(c) {
  const k = String((c && (c.db || c.kind)) || '').toLowerCase()
  return ENGINE_NAME[k] || 'MySQL'
}

/** 真实后端请求：解析 JSON 并保留 HTTP 状态码（__status）供错误原文展示。 */
export async function reqJson(path, opts = {}) {
  const r = await rawFetch(path, opts)
  let text = ''
  try { text = await r.text() } catch (e) { text = '' }
  let j
  try {
    j = text ? JSON.parse(text) : {}
  } catch (e) {
    j = { ok: false, error: '服务端返回非 JSON（HTTP ' + r.status + '）' }
  }
  if (!j || typeof j !== 'object') j = { ok: false, error: '服务端返回非对象 JSON（HTTP ' + r.status + '）' }
  if (!r.ok && j.ok === undefined) j.ok = false
  j.__status = r.status
  return j
}

export function errText(e) {
  if (e == null) return '操作失败'
  if (typeof e === 'string') return e
  if (e.message) return String(e.message)
  if (e.error) return String(e.error)
  return String(e)
}

/** 后端错误原文：优先原样返回 error / message，非 2xx 时保留 HTTP 状态码。 */
export function apiErr(j, fallback) {
  const st = j && j.__status ? Number(j.__status) : 0
  let msg = ''
  if (j && j.error != null && String(j.error) !== '') msg = String(j.error)
  else if (j && j.message != null && String(j.message) !== '') msg = String(j.message)
  if (!msg) {
    const base = fallback || '后端返回失败'
    return st >= 400 ? base + '（HTTP ' + st + '）' : base
  }
  if (st >= 400 && msg.indexOf('HTTP') < 0) msg += '（HTTP ' + st + '）'
  return msg
}

export function quoteIdent(name) {
  return '`' + String(name == null ? '' : name).replace(/`/g, '``') + '`'
}

export function quoteLiteral(value) {
  const s = String(value == null ? '' : value)
  let out = "'"
  for (const ch of s) {
    if (ch === "'") out += "\\'"
    else if (ch === '\\') out += '\\\\'
    else if (ch === '\n') out += '\\n'
    else if (ch === '\r') out += '\\r'
    else if (ch === '\0') out += '\\0'
    else out += ch
  }
  return out + "'"
}

export function qtable(schema, name) {
  if (!schema) return quoteIdent(name)
  return quoteIdent(schema) + '.' + quoteIdent(name)
}

export function fmtBytes(n) {
  if (n == null || n === '') return '—'
  const v = Number(n)
  if (!Number.isFinite(v)) return '—'
  if (v < 1024) return v + ' B'
  if (v < 1024 * 1024) return (v / 1024).toFixed(1) + ' KB'
  if (v < 1024 * 1024 * 1024) return (v / 1024 / 1024).toFixed(1) + ' MB'
  return (v / 1024 / 1024 / 1024).toFixed(2) + ' GB'
}

export function mysqlConnections(all, current) {
  const list = (all || []).filter(isMySqlConn)
  if (isMySqlConn(current) && !list.some(c => c.id === current.id)) return [current, ...list]
  return list
}

export function findMySqlConn(conns, all, current, id) {
  if (!id) return null
  return (conns || []).find(c => c.id === id) ||
    (current && current.id === id ? current : null) ||
    (all || []).find(c => c.id === id) ||
    null
}

export function normalizeSchemaList(j) {
  const arr = Array.isArray(j) ? j : ((j && (j.schemas || j.items)) || [])
  if (!Array.isArray(arr)) return []
  return arr.map(x => {
    if (typeof x === 'string') return x
    return (x && (x.name || x.schema || x.database)) || ''
  }).filter(Boolean)
}

/* ---------- 表空间 ---------- */

/** 表空间类型标签：把后端 SPACE_TYPE 映射为参考页的「系统 / 用户 / 临时」。 */
export function tablespaceTypeLabel(type) {
  const s = String(type || '').trim()
  const low = s.toLowerCase()
  if (!s) return ''
  if (low === 'system') return '系统'
  if (low === 'undo' || low === 'temporary' || low === 'temp') return '临时'
  if (low === 'general' || low === 'single' || low === 'user') return '用户'
  return s
}

export function tablespaceStatusText(rawStatus) {
  const s = String(rawStatus || '').trim()
  if (!s) return '在线'
  if (s.toUpperCase() === 'NORMAL') return '在线'
  return s
}

export function normalizeTablespace(row, fileInfo) {
  const r = row || {}
  const fi = fileInfo || {}
  const hasSize = r.size_bytes !== undefined && r.size_bytes !== null && r.size_bytes !== ''
  const size = hasSize ? Number(r.size_bytes) : 0
  const hasUsed = r.used_bytes !== undefined && r.used_bytes !== null && r.used_bytes !== ''
  const used = hasUsed ? Number(r.used_bytes) : null
  const pct = (hasUsed && size > 0)
    ? Math.max(0, Math.min(100, Math.round((used / size) * 100)))
    : null
  const type = String(r.type || '')
  const file = String(fi.file || '')
  const statusRaw = String(fi.status || '')
  const statusText = tablespaceStatusText(statusRaw)
  return {
    name: String(r.name || ''),
    type,
    typeText: tablespaceTypeLabel(type),
    file,
    fileText: file || '—',
    size: Number.isFinite(size) ? size : 0,
    used: used != null && Number.isFinite(used) ? used : null,
    pct,
    sizeText: hasSize ? fmtBytes(size) : '—',
    usedText: hasUsed ? fmtBytes(used) : '—',
    autoText: r.autoextend ? '是' : '否',
    autoextend: !!r.autoextend,
    statusText,
    statusBadge: (!statusRaw || statusRaw.toUpperCase() === 'NORMAL') ? 'g' : 'n',
    statusRaw,
    raw: r
  }
}

export function tablespaceTypeBadge(type) {
  const s = String(type || '').toLowerCase()
  if (s === 'system') return 'y'
  if (s === 'undo' || s === 'temporary' || s === 'temp') return 'n'
  return 'g'
}

export function createTablespaceSql(name, path, engine) {
  const nm = String(name || '').trim() || 'ts_new'
  const eng = String(engine || '').trim().toLowerCase()
  const qn = quoteIdent(nm)
  const file = quoteLiteral(path)
  const nextFile = quoteLiteral(nm + '_02.ibd')
  const head = 'CREATE TABLESPACE ' + qn + '\n  ADD DATAFILE ' + file
  if (eng === 'mariadb') {
    return head + '\n  ENGINE = InnoDB;\n\n' +
      '-- 如需扩容，可追加数据文件：\n' +
      '-- ALTER TABLESPACE ' + qn + ' ADD DATAFILE ' + nextFile + ';\n' +
      '-- 查看：SELECT * FROM INFORMATION_SCHEMA.INNODB_SYS_TABLESPACES WHERE NAME = ' + quoteLiteral(nm) + ';'
  }
  return head + '\n  FILE_BLOCK_SIZE = 16384\n  ENGINE = InnoDB;\n\n' +
    '-- 自动扩展由数据文件选项控制；如需扩容：\n' +
    '-- ALTER TABLESPACE ' + qn + ' ADD DATAFILE ' + nextFile + ';\n' +
    '-- 查看：SELECT * FROM INFORMATION_SCHEMA.INNODB_TABLESPACES WHERE NAME = ' + quoteLiteral(nm) + ';'
}

export function inspectTablespaceSql(name, engine) {
  const nm = String(name || '')
  const eng = String(engine || '').trim().toLowerCase()
  const ext = quoteLiteral(nm + '_02.ibd')
  if (eng === 'mariadb') {
    return '-- 表空间 ' + nm + '\n' +
      'SELECT NAME, SPACE_TYPE, FILE_SIZE, ALLOCATED_SIZE, AUTOEXTEND_SIZE\n' +
      '  FROM INFORMATION_SCHEMA.INNODB_SYS_TABLESPACES\n' +
      ' WHERE NAME = ' + quoteLiteral(nm) + ';\n' +
      '-- 扩展数据文件（执行结果以后端返回为准）：\n' +
      'ALTER TABLESPACE ' + quoteIdent(nm) + ' ADD DATAFILE ' + ext + ';\n' +
      '-- 数据文件位置：\n' +
      'SELECT TABLESPACE_NAME, FILE_NAME, STATUS\n' +
      '  FROM INFORMATION_SCHEMA.FILES\n' +
      ' WHERE TABLESPACE_NAME = ' + quoteLiteral(nm) + ';'
  }
  return '-- 表空间 ' + nm + '\n' +
    'SELECT NAME, SPACE_TYPE, FILE_SIZE, ALLOCATED_SIZE, AUTOEXTEND_SIZE, STATE\n' +
    '  FROM INFORMATION_SCHEMA.INNODB_TABLESPACES\n' +
    ' WHERE NAME = ' + quoteLiteral(nm) + ';\n' +
    '-- 扩展数据文件（MySQL 8.4 通用表空间可能不支持在线 ADD DATAFILE，执行结果以后端返回为准）：\n' +
    'ALTER TABLESPACE ' + quoteIdent(nm) + ' ADD DATAFILE ' + ext + ';\n' +
    '-- 数据文件位置：\n' +
    'SELECT TABLESPACE_NAME, FILE_NAME, STATUS\n' +
    '  FROM INFORMATION_SCHEMA.FILES\n' +
    ' WHERE TABLESPACE_NAME = ' + quoteLiteral(nm) + ';'
}

export function alterTablespaceAddFileSql(name, path) {
  return 'ALTER TABLESPACE ' + quoteIdent(name) + ' ADD DATAFILE ' + quoteLiteral(path)
}

export function dropTablespaceSql(name) {
  return 'DROP TABLESPACE ' + quoteIdent(name)
}

/* ---------- 事件 ---------- */

export function cleanTime(v) {
  const s = String(v == null ? '' : v).trim()
  if (!s || /^0000-00-00/.test(s)) return ''
  return s
}

export function eventScheduleText(ev) {
  const e = ev || {}
  const execAt = cleanTime(e.execute_at)
  if (execAt) return "AT '" + execAt + "'"
  const parts = []
  const iv = String(e.interval_value == null ? '' : e.interval_value).trim()
  const field = String(e.interval_field == null ? '' : e.interval_field).trim()
  if (iv && field) parts.push('EVERY ' + iv + ' ' + field)
  else if (iv) parts.push('EVERY ' + iv)
  const starts = cleanTime(e.starts)
  if (starts) parts.push("STARTS '" + starts + "'")
  const ends = cleanTime(e.ends)
  if (ends) parts.push("ENDS '" + ends + "'")
  if (parts.length) return parts.join(' ')
  const m = String(e.ddl || '').match(/ON\s+SCHEDULE\s+([\s\S]*?)(?:\s+ON\s+COMPLETION|\s+ENABLE|\s+DISABLE|\s+COMMENT|\s+DO\b)/i)
  return m ? m[1].trim() : ''
}

export function normalizeEvent(ev) {
  const e = ev || {}
  const statusRaw = String(e.status || '').trim()
  const statusUpper = statusRaw.toUpperCase()
  const enabled = statusUpper === 'ENABLED' || statusUpper === 'ENABLE'
  const disabled = statusUpper === 'DISABLED' || statusUpper === 'DISABLE' ||
    statusUpper === 'SLAVESIDE_DISABLED'
  const statusText = enabled ? 'ENABLE' : (disabled ? 'DISABLE' : (statusRaw || '—'))
  return {
    name: String(e.name || ''),
    schedule: eventScheduleText(e) || '—',
    status: statusText,
    rawStatus: statusRaw,
    statusEnabled: enabled,
    statusBadge: enabled ? 'g' : 'n',
    lastExecuted: cleanTime(e.last_executed) || '—',
    nextExecuted: cleanTime(e.execute_at) || '—',
    ddl: String(e.ddl || ''),
    body: String(e.body || ''),
    comment: String(e.comment || ''),
    starts: cleanTime(e.starts),
    ends: cleanTime(e.ends),
    intervalValue: String(e.interval_value == null ? '' : e.interval_value),
    intervalField: String(e.interval_field || ''),
    executeAt: cleanTime(e.execute_at),
    raw: e
  }
}

export function dropEventSql(schema, name) {
  return 'DROP EVENT ' + qtable(schema, name)
}

/* ---------- 触发器 ---------- */

export function normalizeTrigger(tr) {
  const t = tr || {}
  const ddl = String(t.ddl || '')
  return {
    name: String(t.name || ''),
    table: String(t.table || ''),
    timing: String(t.timing || ''),
    event: String(t.event || ''),
    statement: String(t.statement || ''),
    ddl,
    defText: ddl || t.statement || '',
    status: 'ENABLE',
    statusEnabled: true,
    raw: t
  }
}

export function truncateDef(s, n) {
  const limit = n == null ? 46 : n
  const str = String(s == null ? '' : s)
  return str.length > limit ? str.slice(0, limit) + '…' : str
}

export function dropTriggerSql(schema, name) {
  return 'DROP TRIGGER IF EXISTS ' + qtable(schema, name)
}

/* ---------- 剪贴板 ---------- */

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
    ta.remove()
    return ok
  } catch (e) {
    return false
  }
}
