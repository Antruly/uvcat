/**
 * 通用「代码片段」模块的真实后端封装与纯函数（按 src/server.cpp 契约，无 mock）。
 *
 * 后端接口：
 *   GET  /api/snippets?q=&kind=&label=&builtin=true|false
 *   GET  /api/snippets?id=<id>
 *   POST /api/snippets {id?, name, kind, label, remarks, code, placeholders[]}
 *   POST /api/snippets/delete {id}
 *   返回：{ ok, count, snippets:[{ id, name, kind, label, remarks, code,
 *          placeholders:[], builtin }] }
 */
import { rawFetch } from '../../../../api'

export const KIND_LABELS = {
  all: '通用', mysql: 'MySQL', mariadb: 'MariaDB', postgres: 'PostgreSQL', sqlite: 'SQLite',
  sqlserver: 'SQL Server', oracle: 'Oracle', redis: 'Redis', mongodb: 'MongoDB', snowflake: 'Snowflake'
}

export const KIND_OPTIONS = [
  ['all', '通用'], ['mysql', 'MySQL'], ['mariadb', 'MariaDB'], ['postgres', 'PostgreSQL'],
  ['sqlite', 'SQLite'], ['sqlserver', 'SQL Server'], ['oracle', 'Oracle'],
  ['redis', 'Redis'], ['mongodb', 'MongoDB'], ['snowflake', 'Snowflake']
]

export const DEFAULT_NEW_SQL = '-- 在此输入 SQL\nSELECT * FROM users LIMIT 100;'
export const PREVIEW_LIMIT = 1200
export const PAGE_STEP = 100

export function txt(v) {
  return v == null ? '' : String(v)
}

export function fmtErr(e) {
  if (e && e.message) return e.message
  if (typeof e === 'string') return e
  return String(e || '操作失败')
}

export function rawErr(j, fallback) {
  const status = (j && j.__status) ? j.__status : 0
  if (j && j.error != null && j.error !== '') {
    let e = String(j.error)
    if (status >= 400 && e.indexOf('HTTP ' + status) < 0) e += '（HTTP ' + status + '）'
    return e
  }
  if (status) return fallback + '（HTTP ' + status + '）'
  return fallback
}

export function kindLabel(k) {
  const key = txt(k).toLowerCase()
  return KIND_LABELS[key] || (key ? txt(k) : '通用')
}

export function byteLen(s) {
  try {
    if (typeof TextEncoder !== 'undefined') return new TextEncoder().encode(s).length
  } catch (e) {}
  return s.length
}

export function parsePlaceholders(v) {
  return txt(v).split(/[,，]/).map(x => x.trim()).filter(Boolean)
}

export function isBuiltinSnip(s) {
  return !!(s && (s.builtin === true || /^p-/.test(txt(s.id))))
}

export function previewCode(full) {
  const code = txt(full)
  if (code.length > PREVIEW_LIMIT) {
    return {
      text: code.slice(0, PREVIEW_LIMIT) + '\n…（已截断，完整 ' + byteLen(code) + ' 字节；插入/复制使用完整内容）',
      truncated: true
    }
  }
  return { text: code, truncated: false }
}

export function placeholdersOf(s) {
  if (!s) return []
  return Array.isArray(s.placeholders) ? s.placeholders.map(txt).filter(Boolean) : []
}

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

export function buildSnippetQuery(params = {}) {
  const parts = []
  const q = txt(params.q).trim()
  const kind = txt(params.kind)
  const builtin = params.builtin
  if (q) parts.push('q=' + encodeURIComponent(q))
  if (kind) parts.push('kind=' + encodeURIComponent(kind))
  if (builtin !== '' && builtin !== undefined && builtin !== null) {
    parts.push('builtin=' + encodeURIComponent(String(builtin)))
  }
  return parts.length ? '?' + parts.join('&') : ''
}

export function fetchSnippets(params = {}) {
  return apiCall('/api/snippets' + buildSnippetQuery(params))
}

export function fetchSnippet(id) {
  return apiCall('/api/snippets?id=' + encodeURIComponent(txt(id)))
}

export function saveSnippet(payload) {
  return apiCall('/api/snippets', { method: 'POST', body: payload })
}

export function deleteSnippet(id) {
  return apiCall('/api/snippets/delete', { method: 'POST', body: { id } })
}

export function mirrorSnippets(list) {
  try {
    const data = (Array.isArray(list) ? list : []).map(s => ({
      id: s.id,
      name: s.name,
      cat: kindLabel(s.kind),
      sql: txt(s.code)
    }))
    localStorage.setItem('uvcat.snippets', JSON.stringify(data))
  } catch (e) {}
}

export async function refreshSnippetMirror() {
  try {
    const j = await fetchSnippets({})
    if (j && j.ok === true && Array.isArray(j.snippets)) mirrorSnippets(j.snippets)
    return j
  } catch (e) {
    return { ok: false, error: fmtErr(e) }
  }
}

export async function copyText(text) {
  const value = txt(text)
  try {
    if (navigator.clipboard && navigator.clipboard.writeText) {
      await navigator.clipboard.writeText(value)
      return true
    }
  } catch (e) {}
  let ta = null
  try {
    ta = document.createElement('textarea')
    ta.value = value
    ta.style.position = 'fixed'
    ta.style.opacity = '0'
    document.body.appendChild(ta)
    ta.focus()
    ta.select()
    let ok = false
    try { ok = document.execCommand('copy') === true } catch (e) { ok = false }
    if (ta && ta.parentNode) ta.parentNode.removeChild(ta)
    return ok
  } catch (e) {
    try { if (ta && ta.parentNode) ta.parentNode.removeChild(ta) } catch (e2) {}
    return false
  }
}

export function currentQuerySQL() {
  try {
    const qa = document.querySelector('#panes .pane.active #sqlInput')
    if (qa && qa.value && qa.value.trim()) return qa.value
  } catch (e) {}
  return DEFAULT_NEW_SQL
}
