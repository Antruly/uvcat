import { api, rawFetch } from './api'
import { ensureOpen, connById, activeConn, toast } from './store'
import { fmtSize } from './api'

/* ---------- SQL highlighting (same tokenizer as reference) ---------- */
const KW = /\b(SELECT|FROM|WHERE|ORDER|BY|LIMIT|OFFSET|INSERT|INTO|VALUES|UPDATE|SET|DELETE|JOIN|LEFT|RIGHT|INNER|OUTER|ON|AND|OR|NOT|NULL|IS|AS|GROUP|HAVING|COUNT|SUM|AVG|MAX|MIN|CREATE|TABLE|VIEW|INDEX|PRIMARY|KEY|FOREIGN|REFERENCES|ALTER|ADD|DROP|COLUMN|DEFAULT|CONSTRAINT|UNION|ALL|DISTINCT|CASE|WHEN|THEN|ELSE|END|EXPLAIN|BEGIN|COMMIT|ROLLBACK)\b/i

export function escHtml(s) {
  return String(s == null ? '' : s).replace(/[&<>"']/g, c => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]))
}

function esc3(s) { return String(s == null ? '' : s).replace(/[&<>]/g, c => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;' }[c])) }

export function highlightSQL(src) {
  const text = esc3(String(src == null ? '' : src))
  return text.replace(/(--[^\n]*)|('(?:[^']|'')*'|"(?:[^"]|"")*")|(\b\d+(?:\.\d+)?\b)|(\b[A-Za-z_][\w]*\b)/g, (m, com, str, num, word, offset) => {
    if (com) return '<span class="t-com">' + com + '</span>'
    if (str) return '<span class="t-str">' + str + '</span>'
    if (num) return '<span class="t-num">' + num + '</span>'
    if (KW.test(word)) {
      const fnCall = /^\s*\(/.test(text.slice(offset + word.length))
      return '<span class="' + (fnCall ? 't-fn' : 't-kw') + '">' + word + '</span>'
    }
    return word
  })
}

/* ---------- simple formatter (reference behaviour) ---------- */
export function formatSQL(sql) {
  return String(sql == null ? '' : sql)
    .replace(/\s+FROM\s+/i, '\nFROM ')
    .replace(/\s+WHERE\s+/i, '\nWHERE ')
    .replace(/\s+ORDER BY\s+/i, '\nORDER BY ')
    .replace(/\s+LIMIT\s+/i, '\nLIMIT ')
}

/* ---------- explain ---------- */
export async function fetchExplain(conn, sql) {
  const cid = await ensureOpen(conn)
  return api('/api/explain', { method: 'POST', body: { connection_id: cid, sql } })
}

/* ---------- export query result as CSV (server-streamed blob) ---------- */
function parseFilename(cd, fallback) {
  if (!cd) return fallback
  const m = /filename\*?=(?:UTF-8'')?"?([^";]+)"?/i.exec(cd)
  return m ? decodeURIComponent(m[1]) : fallback
}

export async function exportResultCsv(conn, sql, format) {
  const fmt = format || 'csv'
  const cid = await ensureOpen(conn)
  const resp = await rawFetch('/api/export', { method: 'POST', body: { connection_id: cid, sql, format: fmt } })
  const ctype = resp.headers.get('Content-Type') || ''
  if (ctype.includes('application/json')) {
    const j = await resp.json()
    if (j && j.ok === false) return { ok: false, error: j.error || '导出失败' }
  }
  if (!resp.ok) {
    let msg = '导出失败（HTTP ' + resp.status + '）'
    try { const t = await resp.text(); const j = JSON.parse(t); if (j && j.error) msg = j.error } catch (e) {}
    return { ok: false, error: msg }
  }
  const blob = await resp.blob()
  const cd = resp.headers.get('Content-Disposition') || ''
  const filename = parseFilename(cd, 'query_result.' + fmt)
  const url = URL.createObjectURL(blob)
  const a = document.createElement('a')
  a.href = url; a.download = filename
  document.body.appendChild(a); a.click(); a.remove()
  setTimeout(() => URL.revokeObjectURL(url), 4000)
  return { ok: true, filename, bytes: blob.size, sizeText: fmtSize(blob.size) }
}

/* ---------- snippets (real backend /api/snippets) ---------- */
export const SNIP_CATS = ['通用', 'MySQL', 'MariaDB', 'PostgreSQL', 'SQLite', 'SQL Server', 'Oracle', 'Redis', 'MongoDB']
const CAT_KIND = {
  '通用': 'all', 'MySQL': 'mysql', 'MariaDB': 'mariadb', 'PostgreSQL': 'postgres',
  'SQLite': 'sqlite', 'SQL Server': 'sqlserver', 'Oracle': 'oracle', 'Redis': 'redis', 'MongoDB': 'mongodb'
}
const KIND_CAT = {}
Object.keys(CAT_KIND).forEach(k => { KIND_CAT[CAT_KIND[k]] = k })
export function catToKind(cat) { return CAT_KIND[cat] || 'all' }
export function kindToCat(kind) { return KIND_CAT[String(kind || 'all').toLowerCase()] || (kind || '通用') }

export async function listSnippets() {
  const j = await api('/api/snippets')
  if (!j || j.ok === false) throw new Error((j && j.error) || '读取片段失败')
  return j.snippets || []
}

export async function saveSnippet(payload) {
  return api('/api/snippets', { method: 'POST', body: payload })
}

export async function deleteSnippet(id) {
  return api('/api/snippets/delete', { method: 'POST', body: { id } })
}

export async function copyText(text) {
  try {
    if (navigator.clipboard && navigator.clipboard.writeText) {
      await navigator.clipboard.writeText(text)
      toast('已复制片段 SQL')
      return true
    }
  } catch (e) {}
  try {
    const ta = document.createElement('textarea')
    ta.value = text; ta.style.position = 'fixed'; ta.style.left = '-9999px'
    document.body.appendChild(ta); ta.select()
    document.execCommand('copy'); ta.remove()
    toast('已复制片段 SQL')
    return true
  } catch (e) { toast('复制失败', 'i-x'); return false }
}

export function connOfTab(tab) {
  return (tab && tab.connId && connById(tab.connId)) || activeConn()
}
