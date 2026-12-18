/**
 * 通用「API Keys」模块的后端接口封装（按 src/server.cpp 真实契约，无 mock）。
 *
 *   GET  /api/api-keys
 *   POST /api/api-keys            { name, enabled?, permissions?, allowed_connections?, allowed_schemas?, expires_at_ms? }
 *   POST /api/api-keys/rotate     { name }
 *   POST /api/api-keys/delete     { name }
 *   GET  /api/audit?actor=apikey:<name>&limit=&before_id=
 */
import { rawFetch, enc } from '../../../../api'

/** 与参考页 __uvApiCall 一致：解析 JSON 并保留 HTTP 状态供错误原文展示 */
export async function apiCall(path, opts = {}) {
  const r = await rawFetch(path, opts)
  const text = await r.text()
  let j
  try {
    j = text ? JSON.parse(text) : {}
  } catch (e) {
    j = { ok: false, error: '服务端返回非 JSON（HTTP ' + r.status + '）' }
  }
  if (!r.ok && j && j.ok === undefined) j.ok = false
  if (j && typeof j === 'object') j.__status = r.status
  return j
}

export function txt(v) {
  return v == null ? '' : String(v)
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

export function netErr(e) {
  return (e && e.message) ? String(e.message) : String(e || '网络错误')
}

export function fetchApiKeys() {
  return apiCall('/api/api-keys', { method: 'GET' })
}

export function createApiKey(body) {
  return apiCall('/api/api-keys', { method: 'POST', body })
}

export function rotateApiKey(name) {
  return apiCall('/api/api-keys/rotate', { method: 'POST', body: { name } })
}

export function deleteApiKey(name) {
  return apiCall('/api/api-keys/delete', { method: 'POST', body: { name } })
}

export function fetchApiKeyUsage(name, limit, beforeId) {
  const q = enc({ actor: 'apikey:' + name, limit: limit == null ? '100' : String(limit) })
  let url = '/api/audit?' + q
  if (beforeId !== undefined && beforeId !== null && beforeId !== '') {
    url += '&before_id=' + encodeURIComponent(beforeId)
  }
  return apiCall(url, { method: 'GET' })
}
