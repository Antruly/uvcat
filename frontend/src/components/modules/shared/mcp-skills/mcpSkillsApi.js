/**
 * 通用「MCP / Skills」模块的后端接口封装（按 src/server.cpp 真实契约，无 mock）。
 *
 *   GET  /api/skills                  ?name=&include_content=1
 *   POST /api/skills/install          { name } 或 { name, title, description, content, enabled }
 *   POST /api/skills/upload           { name, title?, description?, version?, content, enabled? }
 *   POST /api/skills/enable           { name, enabled }
 *   POST /api/skills/delete           { name }
 *   GET  /api/skills/download         ?name=
 *   GET  /api/audit?action=mcp_query&limit=30
 *   POST /api/api-keys                { name, permissions } 生成/删除测试 Key
 *   POST /api/api-keys/delete         { name }
 *   POST /mcp                         JSON-RPC 2.0（需 Authorization: Bearer <API Key>）
 */
import { rawFetch, authHeaders, enc } from '../../../../api'

/** 与参考页 __uvApiCall 一致：解析 JSON 并保留 HTTP 状态供错误原文展示 */
export async function apiCall(path, opts = {}) {
  const r = await rawFetch(path, opts)
  const text = await r.text()
  let j
  try {
    j = text ? JSON.parse(text) : {}
  } catch (e) {
    const raw = String(text || '').slice(0, 300)
    j = { ok: false, error: '服务端返回非 JSON（HTTP ' + r.status + '）' + (raw ? '：' + raw : '') }
  }
  if (!r.ok && j && j.ok === undefined) j.ok = false
  if (j && typeof j === 'object') j.__status = r.status
  return j
}

export function txt(v) {
  return v == null ? '' : String(v)
}

export function netErr(e) {
  return (e && e.message) ? String(e.message) : String(e || '网络错误')
}

export function apiErr(j) {
  return !j || j.ok === false || (typeof j.__status === 'number' && j.__status >= 400)
}

export function errText(j, fallback) {
  let msg = fallback || '请求失败'
  if (j) {
    if (j.error) {
      if (typeof j.error === 'string') msg = j.error
      else if (j.error.message) msg = String(j.error.message)
      else msg = String(j.error)
    } else if (j.message) {
      msg = String(j.message)
    }
    if (j.__status !== undefined && j.__status !== null && String(msg).indexOf('（HTTP ' + j.__status + '）') < 0) {
      msg = String(msg) + '（HTTP ' + j.__status + '）'
    }
  }
  return String(msg)
}

export function rpcError(j, fallback) {
  const status = j && j.__status
  let msg = fallback || '请求失败'
  if (j && j.error) {
    if (typeof j.error === 'string') {
      msg = j.error
    } else {
      const code = (j.error.code !== undefined && j.error.code !== null) ? j.error.code : '?'
      msg = 'JSON-RPC ' + code + ': ' + (j.error.message || '未知错误')
    }
  } else if (j && j.__parseError) {
    msg = '服务端返回非 JSON（HTTP ' + (status || '?') + '）'
  } else if (j && j.__raw) {
    msg = String(j.__raw).slice(0, 200)
  }
  if (status && status !== 200 && String(msg).indexOf('HTTP ' + status) < 0) msg += '（HTTP ' + status + '）'
  return String(msg)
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

export async function downloadSkill(name) {
  const headers = authHeaders()
  const r = await fetch('/api/skills/download?name=' + encodeURIComponent(name), {
    method: 'GET',
    headers,
    credentials: 'same-origin'
  })
  const body = await r.text()
  if (!r.ok) {
    let j = null
    try { j = body ? JSON.parse(body) : {} } catch (e) {}
    if (!j || typeof j !== 'object') j = {}
    j.__status = r.status
    throw new Error(errText(j, '下载技能失败'))
  }
  return body
}

/* ---------- MCP 审计 ---------- */
export function fetchMcpAudit() {
  return apiCall('/api/audit?action=mcp_query&limit=30', { method: 'GET' })
}

/* ---------- 测试 API Key ---------- */
export function createApiKey(body) {
  return apiCall('/api/api-keys', { method: 'POST', body })
}

export function deleteApiKey(name) {
  return apiCall('/api/api-keys/delete', { method: 'POST', body: { name } })
}

/* ---------- MCP JSON-RPC（POST /mcp） ---------- */
export async function mcpPost(body, key) {
  const headers = { 'Content-Type': 'application/json', Accept: 'application/json' }
  const k = txt(key).trim()
  if (k) headers.Authorization = 'Bearer ' + k
  const r = await fetch('/mcp', {
    method: 'POST',
    headers,
    credentials: 'same-origin',
    body: JSON.stringify(body)
  })
  const text = await r.text()
  let j = null
  try { j = text ? JSON.parse(text) : {} } catch (e) { j = { __raw: text, __parseError: true } }
  if (!j || typeof j !== 'object') j = {}
  j.__status = r.status
  j.__rawText = text
  return j
}

export function fetchSkillsEncoded(name) {
  return enc({ name })
}
