export function token() {
  try {
    return localStorage.getItem('uvcat.token') || sessionStorage.getItem('uvcat.token') || ''
  } catch (e) {
    return ''
  }
}

import { getLang } from './i18n'

export function authHeaders(extra = {}) {
  const h = {
    Accept: 'application/json',
    'Accept-Language': getLang() === 'en' ? 'en-US,en;q=0.9' : 'zh-CN,zh;q=0.9',
    ...extra
  }
  const tk = token()
  if (tk) h.Authorization = 'Bearer ' + tk
  return h
}

export async function api(path, opts = {}) {
  const headers = authHeaders(opts.headers || {})
  const init = { method: opts.method || 'GET', headers, credentials: 'same-origin' }
  if (opts.body !== undefined) {
    headers['Content-Type'] = 'application/json'
    init.body = typeof opts.body === 'string' ? opts.body : JSON.stringify(opts.body)
  }
  const r = await fetch(path, init)
  const text = await r.text()
  let j = {}
  try { j = text ? JSON.parse(text) : {} } catch (e) { j = { ok: false, error: '服务端返回非 JSON（HTTP ' + r.status + '）' } }
  if (!r.ok && j.ok === undefined) j.ok = false
  if (r.status === 401 && j && j.code === 'unauthorized') {
    try {
      localStorage.removeItem('uvcat.token')
      localStorage.removeItem('uvcat.session')
      sessionStorage.removeItem('uvcat.token')
      sessionStorage.removeItem('uvcat.session')
    } catch (e) {}
    try { if (typeof window !== 'undefined') window.dispatchEvent(new CustomEvent('uvcat:unauthorized')) } catch (e) {}
  }
  return j
}

export async function rawFetch(path, opts = {}) {
  const headers = authHeaders(opts.headers || {})
  const init = { method: opts.method || 'GET', headers, credentials: 'same-origin' }
  if (opts.signal) init.signal = opts.signal
  if (opts.body !== undefined) {
    headers['Content-Type'] = 'application/json'
    init.body = typeof opts.body === 'string' ? opts.body : JSON.stringify(opts.body)
  }
  return fetch(path, init)
}

export function enc(o) {
  return Object.keys(o).map(k => encodeURIComponent(k) + '=' + encodeURIComponent(o[k])).join('&')
}

export function fmtSize(n) {
  n = Number(n || 0)
  if (n < 1024) return n + ' B'
  if (n < 1024 * 1024) return (n / 1024).toFixed(1) + ' KB'
  if (n < 1024 * 1024 * 1024) return (n / 1024 / 1024).toFixed(1) + ' MB'
  return (n / 1024 / 1024 / 1024).toFixed(2) + ' GB'
}
