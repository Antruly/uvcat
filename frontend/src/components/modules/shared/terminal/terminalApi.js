/**
 * 终端命令窗口的真实后端接口封装（无 mock）。
 *   GET  /api/auth/me            读取当前身份与权限（决定 terminal.execute 门控）
 *   POST /api/terminal/exec      { command, cwd?, timeout_ms? }
 *        -> { ok, stdout, stderr, exit_code, duration_ms, cwd, code?, error?,
 *             stdout_truncated?, stderr_truncated? }
 */
import { authHeaders } from '../../../../api'

export async function reqJson(path, opts = {}) {
  const headers = authHeaders({ Accept: 'application/json', ...(opts.headers || {}) })
  const init = { method: opts.method || 'GET', headers, credentials: 'same-origin' }
  if (opts.body !== undefined) {
    headers['Content-Type'] = 'application/json'
    init.body = typeof opts.body === 'string' ? opts.body : JSON.stringify(opts.body)
  }
  let r
  try {
    r = await fetch(path, init)
  } catch (e) {
    return { ok: false, __status: 0, __network: true, error: (e && e.message) ? e.message : String(e || '网络请求失败') }
  }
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

export function fetchMe() {
  return reqJson('/api/auth/me')
}

export function execCommand(command, cwd, timeoutMs) {
  const body = { command }
  if (cwd) body.cwd = cwd
  if (timeoutMs) body.timeout_ms = timeoutMs
  return reqJson('/api/terminal/exec', { method: 'POST', body })
}

/** 后端错误原文：优先原样返回 j.error，其次 message，最后带 HTTP 状态。 */
export function rawErr(j, fallback) {
  if (j && j.__network && j.error) return String(j.error)
  if (j && j.error != null && j.error !== '') return String(j.error)
  if (j && j.message != null && j.message !== '') return String(j.message)
  const st = j && j.__status ? j.__status : 0
  if (st) return (fallback || '请求失败') + '（HTTP ' + st + '）'
  return fallback || '请求失败'
}

export function errText(e) {
  if (e && e.message) return e.message
  if (typeof e === 'string') return e
  return String(e || '操作失败')
}

/** 与参考页一致的快捷 chips（除 clear 外点击后填入输入框，回车后经真实后端执行）。 */
export const QUICK_COMMANDS = [
  'help', 'whoami', 'pwd', 'ls -la', "mysql -e 'SELECT 1'", 'mysqldump --version',
  'redis-cli PING', 'uvcat --version', 'date', 'clear'
]

/** 参考页卡片头的连接摘要（引擎提示）：仅用于展示当前连接，不参与命令执行。 */
export function engineHint(conn) {
  const kind = conn && conn.db ? String(conn.db).toLowerCase() : ''
  const db = conn ? (conn.dbname || conn.database || '') : ''
  switch (kind) {
    case 'postgres':
      return 'psql 16 · PostgreSQL 16.3' + (db ? ' · ' + db : '')
    case 'oracle':
      return 'sqlplus 19c · Oracle 19c' + (db ? ' · ' + db : '')
    case 'sqlserver':
      return 'sqlcmd 16 · SQL Server 2022' + (db ? ' · ' + db : '')
    case 'redis':
      return 'redis-cli 7.2 · Redis 7 · ' + (db ? (/^db/i.test(db) ? db : 'db' + db) : 'db0')
    case 'mongo':
      return 'mongosh 2.2 · MongoDB 7' + (db ? ' · ' + db : '')
    case 'sqlite':
      return 'sqlite3 3.46 · ' + (db || 'local.db')
    case 'mariadb':
      return 'mysql 8.0.42 · MariaDB' + (db ? ' · ' + db : '')
    default:
      return 'mysql 8.0.42 · MySQL 8.4' + (db ? ' · ' + db : ' · devdb')
  }
}

/** 复制到剪贴板：优先 navigator.clipboard，不可用时回退 execCommand（同参考页 copyText）。 */
export async function copyText(text) {
  const s = String(text == null ? '' : text)
  try {
    if (typeof navigator !== 'undefined' && navigator.clipboard && navigator.clipboard.writeText) {
      await navigator.clipboard.writeText(s)
      return true
    }
  } catch (e) {}
  try {
    const ta = document.createElement('textarea')
    ta.value = s
    ta.style.position = 'fixed'
    ta.style.left = '-9999px'
    ta.style.opacity = '0'
    document.body.appendChild(ta)
    ta.select()
    const ok = document.execCommand('copy')
    ta.remove()
    return !!ok
  } catch (e) {
    return false
  }
}
