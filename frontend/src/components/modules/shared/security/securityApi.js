/**
 * 「安全与审计」模块后端接口封装（按 src/server.cpp 真实契约，无 mock）。
 * 审计：GET /api/audit · POST /api/audit/replay · POST /api/audit/clear
 * 审批：GET /api/approvals · POST /api/approvals/{request,approve,reject,execute}
 * 隐私：GET/POST /api/privacy · GET /api/mask/templates
 * 技能：GET /api/skills · /api/skills/{install,upload,enable,delete,download}
 * 拦截：GET /api/security/status · POST /api/security/config
 * 本地 RBAC：/api/security/{users,users/delete,roles,roles/delete,password} · /api/auth/logout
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
    j = { ok: false, error: '服务端返回非 JSON（HTTP ' + r.status + '）' }
  }
  if (!j || typeof j !== 'object') j = { ok: false, error: '服务端返回非对象 JSON（HTTP ' + r.status + '）' }
  if (!r.ok && j.ok === undefined) j.ok = false
  j.__status = r.status
  return j
}

export function apiCall(path, opts = {}) {
  try {
    return reqJson(path, opts)
  } catch (e) {
    return Promise.reject(e)
  }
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

export async function fetchText(path) {
  const headers = { ...authHeaders() }
  delete headers.Accept
  const r = await fetch(path, { method: 'GET', headers, credentials: 'same-origin' })
  const body = await r.text()
  if (r.ok) return body
  let msg = body ? body.trim() : ''
  try {
    const j = JSON.parse(body)
    if (j && j.error) msg = String(j.error)
  } catch (e) {}
  if (!msg) msg = '请求失败'
  if (r.status >= 400 && msg.indexOf('HTTP') < 0) msg += '（HTTP ' + r.status + '）'
  const err = new Error(msg)
  err.__http = r.status
  throw err
}

/* ---------- 审计 ---------- */
export function fetchAudit(params) {
  const qs = params || ''
  return apiCall('/api/audit' + (qs ? ('?' + qs) : ''), { method: 'GET' })
}

export function replayAudit(body) {
  return apiCall('/api/audit/replay', { method: 'POST', body })
}

export function clearAudit() {
  return apiCall('/api/audit/clear', { method: 'POST', body: {} })
}

/* ---------- 审批 ---------- */
export function fetchApprovals(status) {
  const qs = status ? ('?status=' + encodeURIComponent(status)) : ''
  return apiCall('/api/approvals' + qs, { method: 'GET' })
}

export function requestApproval(body) {
  return apiCall('/api/approvals/request', { method: 'POST', body })
}

export function approveApproval(body) {
  return apiCall('/api/approvals/approve', { method: 'POST', body })
}

export function rejectApproval(body) {
  return apiCall('/api/approvals/reject', { method: 'POST', body })
}

export function executeApproval(body) {
  return apiCall('/api/approvals/execute', { method: 'POST', body })
}

/* ---------- 隐私模式 ---------- */
export function fetchPrivacy() {
  return apiCall('/api/privacy', { method: 'GET' })
}

export function savePrivacy(body) {
  return apiCall('/api/privacy', { method: 'POST', body })
}

export function fetchMaskTemplates() {
  return apiCall('/api/mask/templates', { method: 'GET' })
}

/* ---------- Skills ---------- */
export function fetchSkills() {
  return apiCall('/api/skills', { method: 'GET' })
}

export function fetchSkill(name) {
  return apiCall('/api/skills?name=' + encodeURIComponent(name) + '&include_content=1', { method: 'GET' })
}

export function installSkill(name) {
  return apiCall('/api/skills/install', { method: 'POST', body: { name } })
}

export function uploadSkill(body) {
  return apiCall('/api/skills/upload', { method: 'POST', body })
}

export function enableSkill(name, enabled) {
  return apiCall('/api/skills/enable', { method: 'POST', body: { name, enabled: !!enabled } })
}

export function deleteSkill(name) {
  return apiCall('/api/skills/delete', { method: 'POST', body: { name } })
}

export function downloadSkill(name) {
  return fetchText('/api/skills/download?name=' + encodeURIComponent(name))
}

/* ---------- 危险拦截 ---------- */
export function fetchSecurityStatus() {
  return apiCall('/api/security/status', { method: 'GET' })
}

export function saveSecurityConfig(body) {
  return apiCall('/api/security/config', { method: 'POST', body })
}

/* ---------- 本地 RBAC（security 页签入口） ---------- */
export function fetchSecurityUsers() {
  return apiCall('/api/security/users', { method: 'GET' })
}

export function saveSecurityUser(body) {
  return apiCall('/api/security/users', { method: 'POST', body })
}

export function deleteSecurityUser(username) {
  return apiCall('/api/security/users/delete', { method: 'POST', body: { username } })
}

export function fetchSecurityRoles() {
  return apiCall('/api/security/roles', { method: 'GET' })
}

export function saveSecurityRole(body) {
  return apiCall('/api/security/roles', { method: 'POST', body })
}

export function deleteSecurityRole(name) {
  return apiCall('/api/security/roles/delete', { method: 'POST', body: { name } })
}

export function changePassword(old_password, new_password) {
  return apiCall('/api/security/password', { method: 'POST', body: { old_password, new_password } })
}

export function logout() {
  return apiCall('/api/auth/logout', { method: 'POST', body: {} })
}
