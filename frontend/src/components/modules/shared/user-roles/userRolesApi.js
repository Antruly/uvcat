/**
 * 通用「用户角色」模块的后端接口封装（按 src/server.cpp 真实契约，无 mock）。
 *   GET  /api/security/status
 *   GET  /api/auth/me
 *   GET  /api/security/users   POST /api/security/users   POST /api/security/users/delete
 *   GET  /api/security/roles   POST /api/security/roles   POST /api/security/roles/delete
 *   POST /api/security/password
 *   POST /api/auth/logout
 */
import { authHeaders } from '../../../../api'

export async function reqJson(path, opts = {}) {
  const headers = authHeaders({ Accept: 'application/json', ...(opts.headers || {}) })
  const init = { method: opts.method || 'GET', headers, credentials: 'same-origin' }
  if (opts.body !== undefined) {
    headers['Content-Type'] = 'application/json'
    init.body = typeof opts.body === 'string' ? opts.body : JSON.stringify(opts.body)
  }
  const r = await fetch(path, init)
  const text = await r.text()
  let j
  try {
    j = text ? JSON.parse(text) : {}
  } catch (e) {
    const snippet = String(text || '').slice(0, 200)
    j = { ok: false, error: '服务端返回非 JSON（HTTP ' + r.status + '）' + (snippet ? '：' + snippet : '') }
  }
  if (!j || typeof j !== 'object') j = { ok: false, error: '服务端返回非对象 JSON（HTTP ' + r.status + '）' }
  if (!r.ok && j.ok === undefined) j.ok = false
  j.__status = r.status
  return j
}

export function rawErr(j, fallback) {
  const status = (j && j.__status) ? j.__status : 0
  if (j && j.error != null && j.error !== '') {
    let e = String(j.error)
    if (status >= 400 && e.indexOf('HTTP') < 0) e += '（HTTP ' + status + '）'
    return e
  }
  if (j && j.message != null && j.message !== '') {
    let e = String(j.message)
    if (status >= 400 && e.indexOf('HTTP') < 0) e += '（HTTP ' + status + '）'
    return e
  }
  if (status) return fallback + '（HTTP ' + status + '）'
  return fallback
}

export function fmtErr(e) {
  if (e && e.message) return e.message
  if (typeof e === 'string') return e
  return String(e || '操作失败')
}

export function fetchStatus() {
  return reqJson('/api/security/status')
}

export function fetchMe() {
  return reqJson('/api/auth/me')
}

export function fetchUsers() {
  return reqJson('/api/security/users')
}

export function saveUser(body) {
  return reqJson('/api/security/users', { method: 'POST', body })
}

export function deleteUser(username) {
  return reqJson('/api/security/users/delete', { method: 'POST', body: { username } })
}

export function fetchRoles() {
  return reqJson('/api/security/roles')
}

export function saveRole(body) {
  return reqJson('/api/security/roles', { method: 'POST', body })
}

export function deleteRole(name) {
  return reqJson('/api/security/roles/delete', { method: 'POST', body: { name } })
}

export function saveSecurityConfig(body) {
  return reqJson('/api/security/config', { method: 'POST', body })
}

export function changePassword(old_password, new_password) {
  return reqJson('/api/security/password', { method: 'POST', body: { old_password, new_password } })
}

export function logout() {
  return reqJson('/api/auth/logout', { method: 'POST', body: {} })
}
