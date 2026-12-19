/**
 * 终端命令窗口的真实后端接口封装（无 mock）。
 *   GET  /api/auth/me            读取当前身份与权限（决定 terminal.execute 门控）
 *   POST /api/terminal/exec      { command, cwd?, timeout_ms? }
 *        -> { ok, stdout, stderr, exit_code, duration_ms, cwd, code?, error? }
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

export const QUICK_COMMANDS = ['pwd', 'whoami', 'ls', 'uname -a', 'uvcat --version', 'date']
