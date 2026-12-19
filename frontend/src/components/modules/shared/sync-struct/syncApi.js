/**
 * 通用「结构对比」模块的后端接口与纯函数封装（按 src/server.cpp 真实契约，无 mock）。
 *
 * 后端接口：
 *   GET  /api/meta/schemas?connection_id=<id>
 *   POST /api/sync/structure
 *        { src_connection_id, dst_connection_id, src_schema, dst_schema,
 *          include_drops, apply }
 *   返回 { ok, changes, diffs:[{kind,table,column,source,target}],
 *          script, warnings:[], applied, failures:[] }
 *   结构差异由后端按 include_drops 决定是否包含 DROP 语句；
 *   其余对象（表/列/索引/外键/视图/例程/约束）后端始终一并比对。
 */
import { rawFetch, enc } from '../../../../api'

export const SQL_KINDS = ['mysql', 'mariadb', 'postgres', 'postgresql', 'sqlserver', 'mssql', 'oracle', 'sqlite']

export const TYPE_NAME = {
  mysql: 'MySQL', mariadb: 'MariaDB', postgres: 'PostgreSQL', postgresql: 'PostgreSQL',
  oracle: 'Oracle', sqlserver: 'SQL Server', mssql: 'SQL Server', sqlite: 'SQLite',
  redis: 'Redis', mongo: 'MongoDB', mongodb: 'MongoDB'
}

export const KIND_LABEL = {
  table_missing: '缺表', table_extra: '目标多表',
  column_missing: '缺列', column_extra: '多列',
  column_type_diff: '类型不同', column_null_diff: '可空性不同', column_default_diff: '默认值不同',
  index_missing: '缺索引', index_extra: '多索引',
  fk_missing: '缺外键', fk_extra: '多外键',
  view_missing: '缺视图', view_extra: '多视图', view_changed: '视图定义不同',
  routine_missing: '缺例程', routine_changed: '例程定义不同', routine_extra: '多例程',
  constraint_missing: '缺约束', constraint_extra: '多约束'
}

export const KIND_DESC = {
  table_missing: '目标库缺少此表，同步时生成 CREATE TABLE。',
  table_extra: '目标库多出此表，仅在勾选「包含 DROP」时生成 DROP TABLE。',
  column_missing: '目标表缺少此列，同步时生成 ADD COLUMN。',
  column_extra: '目标表多出此列，仅在勾选「包含 DROP」时生成 DROP COLUMN。',
  column_type_diff: '源与目标的列类型不同，同步时生成类型修改语句。',
  column_null_diff: '源与目标的列可空性不同，同步时生成可空性调整语句。',
  column_default_diff: '源与目标的列默认值不同。',
  index_missing: '目标表缺少此索引，同步时生成 CREATE INDEX。',
  index_extra: '目标表多出此索引，仅在勾选「包含 DROP」时生成 DROP INDEX。',
  fk_missing: '目标表缺少此外键。',
  fk_extra: '目标表多出此外键，仅在勾选「包含 DROP」时生成删除语句。',
  view_missing: '目标库缺少此视图，同步时生成创建视图语句。',
  view_extra: '目标库多出此视图，仅在勾选「包含 DROP」时生成 DROP VIEW。',
  view_changed: '源与目标的视图定义不同，同步时重建视图。',
  routine_missing: '目标库缺少此存储过程 / 函数，同步时生成创建语句。',
  routine_changed: '源与目标的例程定义不同，同步时重建例程。',
  routine_extra: '目标库多出此例程，仅在勾选「包含 DROP」时生成 DROP 语句。',
  constraint_missing: '目标表缺少此约束（主键 / 唯一 / 检查）。',
  constraint_extra: '目标表多出此约束，仅在勾选「包含 DROP」时生成删除语句。'
}

export const KIND_GROUP = {
  table_missing: 'table', table_extra: 'table',
  column_missing: 'column', column_extra: 'column',
  column_type_diff: 'column', column_null_diff: 'column', column_default_diff: 'column',
  index_missing: 'index', index_extra: 'index',
  fk_missing: 'fk', fk_extra: 'fk',
  view_missing: 'view', view_extra: 'view', view_changed: 'view',
  routine_missing: 'routine', routine_changed: 'routine', routine_extra: 'routine',
  constraint_missing: 'constraint', constraint_extra: 'constraint'
}

export const FILTER_GROUPS = [
  { key: 'all', label: '全部' },
  { key: 'table', label: '表' },
  { key: 'column', label: '列' },
  { key: 'index', label: '索引' },
  { key: 'fk', label: '外键' },
  { key: 'view', label: '视图' },
  { key: 'routine', label: '例程' },
  { key: 'constraint', label: '约束' },
  { key: 'other', label: '其他' }
]

export function txt(v) {
  return v == null ? '' : String(v)
}

export function engineOf(c) {
  return String((c && c.db) || '').toLowerCase()
}

export function isSqlConn(c) {
  return !!c && SQL_KINDS.includes(engineOf(c))
}

export function sameEngine(a, b) {
  return !!a && !!b && engineOf(a) === engineOf(b)
}

export function connLabel(c) {
  const eng = engineOf(c)
  let s = txt(c && (c.name || c._apiName || c.id)) + ' · ' + (TYPE_NAME[eng] || eng || '—')
  if (c && c.status && c.status !== 'ok') s += '（未连接）'
  if (c && !isSqlConn(c)) s += '（不支持结构对比）'
  return s
}

export function schemaNames(list) {
  const out = [];
  (list || []).forEach(s => {
    const n = (s && typeof s === 'object') ? txt(s.name || s.schema || s.database) : txt(s)
    if (n) out.push(n)
  })
  return out
}

export function defaultSrcDb(conn, schemas, treeCurDb) {
  const names = schemaNames(schemas)
  if (!names.length) return ''
  try {
    if (treeCurDb && treeCurDb.connId === conn.id && treeCurDb.name &&
        names.indexOf(treeCurDb.name) >= 0) {
      return treeCurDb.name
    }
  } catch (e) {}
  const def = txt(conn.dbname || (conn._saved && conn._saved.database))
  if (def && names.indexOf(def) >= 0) return def
  return names[0]
}

export function defaultTgtDb(conn, schemas, srcDb) {
  const names = schemaNames(schemas)
  if (!names.length) return ''
  const def = txt(conn.dbname || (conn._saved && conn._saved.database))
  if (def && names.indexOf(def) >= 0 && def !== srcDb) return def
  for (let i = 0; i < names.length; i++) {
    if (names[i] !== srcDb) return names[i]
  }
  return names[0]
}

export function kindGroup(kind) {
  return KIND_GROUP[txt(kind)] || 'other'
}

export function kindCls(kind, label) {
  const k = txt(kind)
  if (/_extra$/.test(k) || txt(label).indexOf('多') >= 0) return 'n'
  if (k === 'table_missing' || k === 'view_missing') return 'r'
  return 'y'
}

/** 行高亮：目标缺对象 / 定义变更 / 目标多出对象三类 */
export function kindRowCls(kind) {
  const k = txt(kind)
  if (/_extra$/.test(k)) return 'ss-row-extra'
  if (/(_diff|_changed)$/.test(k)) return 'ss-row-changed'
  return 'ss-row-missing'
}

export function cellVal(v) {
  if (v == null || v === '') return '—'
  if (typeof v === 'object') {
    try { return JSON.stringify(v) } catch (e) { return String(v) }
  }
  return String(v)
}

export function pad2(n) {
  n = Number(n) || 0
  return (n < 10 ? '0' : '') + n
}

function toDate(d) {
  if (d instanceof Date) return isNaN(d.getTime()) ? null : d
  if (typeof d === 'number' || typeof d === 'string') {
    const dt = new Date(d)
    return isNaN(dt.getTime()) ? null : dt
  }
  return null
}

export function fmtTime(d) {
  const dt = toDate(d)
  if (!dt) return '—'
  return dt.getFullYear() + '-' + pad2(dt.getMonth() + 1) + '-' + pad2(dt.getDate()) + ' ' +
    pad2(dt.getHours()) + ':' + pad2(dt.getMinutes()) + ':' + pad2(dt.getSeconds())
}

export function fmtHms(d) {
  const dt = toDate(d)
  if (!dt) return '—'
  return pad2(dt.getHours()) + ':' + pad2(dt.getMinutes()) + ':' + pad2(dt.getSeconds())
}

export function fmtErr(e) {
  if (e && e.message) return e.message
  if (typeof e === 'string') return e
  return String(e || '操作失败')
}

/** 与参考页 __uvApiCall 一致：解析 JSON 并保留 HTTP 状态供错误原文展示 */
export async function apiCall(path, opts = {}) {
  const r = await rawFetch(path, opts)
  const text = await r.text()
  let j
  try {
    j = text ? JSON.parse(text) : {}
  } catch (e) {
    const brief = String(text || '').trim().slice(0, 300)
    j = { ok: false, error: '服务端返回非 JSON（HTTP ' + r.status + '）' + (brief ? '：' + brief : '') }
  }
  if (!r.ok && j && j.ok === undefined) j.ok = false
  if (j && typeof j === 'object') j.__status = r.status
  return j
}

export function rawErr(j, fallback) {
  const status = (j && j.__status) ? j.__status : 0
  if (j && j.error != null && j.error !== '') {
    let e = String(j.error)
    if (status >= 400 && e.indexOf('HTTP') < 0) e += '（HTTP ' + status + '）'
    return e
  }
  if (status) return fallback + '（HTTP ' + status + '）'
  return fallback
}

export async function fetchSchemas(connectionId) {
  const j = await apiCall('/api/meta/schemas?' + enc({ connection_id: connectionId }))
  if (Array.isArray(j)) return schemaNames(j)
  if (!j || j.ok !== true) throw new Error(rawErr(j, '加载库列表失败'))
  return schemaNames(j.schemas || j.items || j.data || [])
}

export function syncStructure(body) {
  return apiCall('/api/sync/structure', { method: 'POST', body })
}

export function safeName(s) {
  return String(s == null ? '' : s).replace(/[^\w\-]+/g, '_') || 'db'
}

export async function copyText(text) {
  const s = String(text == null ? '' : text)
  try {
    if (navigator.clipboard && navigator.clipboard.writeText) {
      await navigator.clipboard.writeText(s)
      return true
    }
  } catch (e) {}
  try {
    const ta = document.createElement('textarea')
    ta.value = s
    ta.style.position = 'fixed'
    ta.style.opacity = '0'
    document.body.appendChild(ta)
    ta.select()
    const ok = document.execCommand('copy')
    ta.remove()
    return !!ok
  } catch (e2) {
    return false
  }
}

export function downloadText(filename, text, mime) {
  const blob = new Blob([String(text == null ? '' : text)], { type: mime || 'text/plain;charset=utf-8' })
  const url = URL.createObjectURL(blob)
  const a = document.createElement('a')
  a.href = url
  a.download = filename
  a.style.display = 'none'
  document.body.appendChild(a)
  a.click()
  setTimeout(() => {
    try { URL.revokeObjectURL(url) } catch (e) {}
    if (a.parentNode) a.parentNode.removeChild(a)
  }, 400)
  return { filename, bytes: blob.size }
}

function escHtml(v) {
  return String(v == null ? '' : v).replace(/[&<>"']/g, c => ({
    '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;'
  }[c]))
}

function mdCell(v) {
  return cellVal(v).replace(/\|/g, '\\|').replace(/\r?\n/g, '<br>')
}

function reportHeader(ctx) {
  const c = ctx || {}
  const lines = [
    ['源', (c.srcName || '—') + '.' + (c.srcDb || '—')],
    ['目标', (c.tgtName || '—') + '.' + (c.tgtDb || '—')],
    ['引擎', c.engine || '—'],
    ['比对时间', fmtTime(c.at)],
    ['差异总数', String(c.changes == null ? '—' : c.changes)],
    ['比对耗时', c.elapsedMs != null ? c.elapsedMs + 'ms' : '—'],
    ['选项', c.drops ? '包含 DROP（删除目标库多出的对象）' : '不包含 DROP']
  ]
  return lines
}

/** 依据后端真实比对结果生成 Markdown 报告（纯客户端拼装，无 mock 数据） */
export function buildMarkdownReport(j, ctx) {
  const c = ctx || {}
  const diffs = (j && Array.isArray(j.diffs)) ? j.diffs : []
  const warnings = (j && Array.isArray(j.warnings)) ? j.warnings : []
  const script = (j && j.script != null) ? String(j.script) : ''
  const out = []
  out.push('# 结构对比报告')
  out.push('')
  reportHeader(c).forEach(r => out.push('- **' + r[0] + '**：' + r[1]))
  out.push('')
  out.push('## 差异明细（共 ' + diffs.length + ' 处）')
  out.push('')
  out.push('| 类别 | 表 | 对象 | 源侧 | 目标侧 |')
  out.push('| --- | --- | --- | --- | --- |')
  diffs.forEach(d0 => {
    const d = d0 || {}
    const label = KIND_LABEL[txt(d.kind)] || txt(d.kind) || '差异'
    const obj = txt(d.column) || txt(d.object) || txt(d.name) || '—'
    out.push('| ' + [
      mdCell(label),
      mdCell(d.table || '—'),
      mdCell(obj),
      mdCell(d.source),
      mdCell(d.target)
    ].join(' | ') + ' |')
  })
  if (warnings.length) {
    out.push('')
    out.push('## 警告')
    out.push('')
    warnings.forEach(w => out.push('- ' + txt(w)))
  }
  out.push('')
  out.push('## 同步 SQL 预览')
  out.push('')
  out.push('```sql')
  out.push(script || '-- 无变更')
  out.push('```')
  out.push('')
  return out.join('\n')
}

/** 依据后端真实比对结果生成独立 HTML 报告（纯客户端拼装，无 mock 数据） */
export function buildHtmlReport(j, ctx) {
  const c = ctx || {}
  const diffs = (j && Array.isArray(j.diffs)) ? j.diffs : []
  const warnings = (j && Array.isArray(j.warnings)) ? j.warnings : []
  const script = (j && j.script != null) ? String(j.script) : ''
  const metaRows = reportHeader(c).map(r =>
    '<tr><th>' + escHtml(r[0]) + '</th><td>' + escHtml(r[1]) + '</td></tr>').join('')
  const diffRows = diffs.map(d0 => {
    const d = d0 || {}
    const label = KIND_LABEL[txt(d.kind)] || txt(d.kind) || '差异'
    const obj = txt(d.column) || txt(d.object) || txt(d.name) || '—'
    const rowCls = kindRowCls(d.kind)
    return '<tr class="' + rowCls + '">' +
      '<td><span class="badge">' + escHtml(label) + '</span> <small>' + escHtml(txt(d.kind)) + '</small></td>' +
      '<td class="mono">' + escHtml(txt(d.table) || '—') + '</td>' +
      '<td class="mono">' + escHtml(obj) + '</td>' +
      '<td class="mono">' + escHtml(cellVal(d.source)) + '</td>' +
      '<td class="mono">' + escHtml(cellVal(d.target)) + '</td></tr>'
  }).join('')
  const warnHtml = warnings.length
    ? '<h2>警告</h2><ul>' + warnings.map(w => '<li>' + escHtml(txt(w)) + '</li>').join('') + '</ul>'
    : ''
  return '<!doctype html>\n<html lang="zh-CN"><head><meta charset="utf-8">' +
    '<meta name="viewport" content="width=device-width,initial-scale=1">' +
    '<title>结构对比报告 - ' + escHtml((c.srcName || '') + '.' + (c.srcDb || '')) + '</title>' +
    '<style>' +
      'body{font-family:system-ui,-apple-system,"Segoe UI",sans-serif;margin:24px;color:#1f2433;background:#fff;line-height:1.55}' +
      'h1{font-size:20px;margin:0 0 12px}h2{font-size:15px;margin:20px 0 8px}' +
      'table{border-collapse:collapse;width:100%;font-size:12px;margin-top:8px}' +
      'th,td{border:1px solid #d5dae8;padding:6px 8px;text-align:left;vertical-align:top}' +
      'th{background:#f3f5fb}tr.ss-row-missing td{background:#fff7e8}tr.ss-row-extra td{background:#fff0f2}tr.ss-row-changed td{background:#eef3ff}' +
      '.mono{font-family:ui-monospace,SFMono-Regular,Menlo,Consolas,monospace}' +
      '.badge{display:inline-block;border:1px solid #c8cee0;border-radius:99px;padding:1px 8px;font-weight:600}' +
      '.meta{max-width:720px}.meta th{width:110px}' +
      'pre{background:#0f172a;color:#e6ecff;padding:12px;border-radius:8px;overflow:auto;font:12px/1.55 ui-monospace,monospace;white-space:pre}' +
    '</style></head><body>' +
    '<h1>结构对比报告</h1>' +
    '<table class="meta">' + metaRows + '</table>' +
    '<h2>差异明细（共 ' + diffs.length + ' 处）</h2>' +
    '<table><thead><tr><th>类别</th><th>表</th><th>对象</th><th>源侧</th><th>目标侧</th></tr></thead><tbody>' +
    (diffRows || '<tr><td colspan="5">无差异</td></tr>') +
    '</tbody></table>' + warnHtml +
    '<h2>同步 SQL 预览</h2><pre>' + escHtml(script || '-- 无变更') + '</pre>' +
    '</body></html>'
}
