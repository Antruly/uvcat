/** 通用「BI 图表」模块的常量、格式化、图表数据整形与复制工具（与参考页真实化脚本一致） */
import { toast } from '../../../../store'
import { txt } from './biApi'

export const SQL_KINDS = ['mysql', 'mariadb', 'postgres', 'sqlserver', 'oracle', 'sqlite']
export const METRIC_FNS = ['COUNT', 'SUM', 'AVG', 'MIN', 'MAX']
export const WHERE_OPS = ['=', '!=', '<>', '<', '<=', '>', '>=', 'LIKE', 'NOT LIKE', 'IS NULL', 'IS NOT NULL']
export const CHART_TYPES = ['bar', 'line', 'pie', 'table']
export const PALETTE = ['#4ce3d0', '#ffd166', '#ff7b8a', '#7dd3fc', '#a78bfa', '#34d399', '#f97316', '#e879f9', '#60a5fa', '#facc15', '#2dd4bf', '#fb7185', '#c084fc']
export const SQL_DEFAULT = 'SELECT status, COUNT(*) AS n FROM users GROUP BY status'

/* 参考页模块级 lastConnId：同一页面内切换模块后保留上次选择的连接 */
let lastBiConnId = null
export function getLastBiConnId() { return lastBiConnId }
export function setLastBiConnId(id) { lastBiConnId = id || null }

export function isSqlConn(c) {
  return !!c && SQL_KINDS.indexOf(String(c.db || '').toLowerCase()) >= 0
}

function pad2(n) {
  return (n < 10 ? '0' : '') + n
}

export function fmtTime(ms) {
  if (ms == null || ms === '') return '—'
  const n = Number(ms)
  if (!isFinite(n)) return '—'
  const d = new Date(n)
  if (isNaN(d.getTime())) return '—'
  return d.getFullYear() + '-' + pad2(d.getMonth() + 1) + '-' + pad2(d.getDate()) + ' ' +
    pad2(d.getHours()) + ':' + pad2(d.getMinutes()) + ':' + pad2(d.getSeconds())
}

export function specOf(item) {
  return (item && item.spec && typeof item.spec === 'object' && !Array.isArray(item.spec)) ? item.spec : {}
}

export function chartSummary(spec) {
  if (spec.sql != null && String(spec.sql) !== '') {
    return 'SQL 图表 · ' + String(spec.sql).slice(0, 80)
  }
  const schema = txt(spec.schema)
  const table = txt(spec.table)
  const gb = Array.isArray(spec.group_by) ? spec.group_by.map(txt).join(', ') : ''
  const mets = Array.isArray(spec.metrics) ? spec.metrics.map(m => {
    m = m || {}
    return txt(m.function) + '(' + (txt(m.column) || '*') + ')' + (m.alias ? ' AS ' + txt(m.alias) : '')
  }).join(', ') : ''
  return '库 ' + schema + ' · 表 ' + table + ' · 分组 ' + gb + ' · 指标 ' + mets
}

export function widgetChartName(w) {
  if (typeof w === 'string') return w
  if (!w || typeof w !== 'object') return ''
  return txt(w.chart || w.chart_name || w.name)
}

export function cellDisplay(v) {
  if (v === null || v === undefined) return '—'
  const s = String(v)
  if (s === '\\N') return '—'
  return s
}

export function colLabel(c) {
  return (c && typeof c === 'object') ? txt(c.name) : txt(c)
}

export function numericPoints(rows) {
  if (!rows.length) return null
  const pts = []
  for (let i = 0; i < rows.length; i++) {
    const row = rows[i] || []
    const num = Number(String(row[1]).replace(/,/g, ''))
    if (!isFinite(num)) return null
    pts.push({ label: cellDisplay(row[0]), raw: cellDisplay(row[1]), value: num })
  }
  return pts
}

export function buildChartModel(res, chartType) {
  res = res || {}
  const cols = Array.isArray(res.columns) ? res.columns : []
  const rows = Array.isArray(res.rows) ? res.rows : []
  const ct = txt(chartType || 'table').toLowerCase()
  if (!((ct === 'bar' || ct === 'line' || ct === 'pie') && cols.length >= 2 && rows.length > 0)) return null
  const pts = numericPoints(rows)
  if (!pts) return null
  if (ct === 'bar') {
    const shownRaw = pts.slice(0, 40)
    let maxAbs = 0
    shownRaw.forEach(p => { maxAbs = Math.max(maxAbs, Math.abs(p.value)) })
    const bars = shownRaw.map(p => ({
      label: p.label,
      raw: p.raw,
      value: p.value,
      pct: maxAbs > 0 ? Math.max(1, Math.round(Math.abs(p.value) / maxAbs * 100)) : 0
    }))
    return { type: 'bar', bars: bars, truncated: pts.length > 40 }
  }
  if (ct === 'line') {
    const shown = pts.slice(0, 40)
    const vals = shown.map(p => p.value)
    const min = Math.min.apply(null, vals)
    const max = Math.max.apply(null, vals)
    const span = max - min
    const W = 320, H = 80, padX = 8, padY = 10
    const dots = shown.map((p, i) => {
      const x = shown.length === 1 ? W / 2 : padX + i * (W - 2 * padX) / (shown.length - 1)
      const y = span === 0 ? H / 2 : H - padY - ((p.value - min) / span) * (H - 2 * padY)
      return [Math.round(x * 10) / 10, Math.round(y * 10) / 10]
    })
    return {
      type: 'line',
      points: dots.map(c => c[0] + ',' + c[1]).join(' '),
      dots: dots,
      min: min,
      max: max,
      truncated: pts.length > 40
    }
  }
  /* pie */
  const items = []
  let i
  for (i = 0; i < pts.length && i < 12; i++) {
    items.push({ label: pts[i].label, raw: pts[i].raw, value: pts[i].value })
  }
  if (pts.length > 12) {
    let rest = 0
    for (i = 12; i < pts.length; i++) rest += pts[i].value
    if (rest !== 0) items.push({ label: '其他', raw: String(rest), value: rest })
  }
  let total = 0
  let bad = false
  items.forEach(it => {
    if (!isFinite(it.value) || it.value < 0) bad = true
    total += it.value
  })
  if (bad || total <= 0) return null
  const cx = 60, cy = 60, r = 48
  let start = -Math.PI / 2
  const segments = []
  items.forEach((it, idx) => {
    const color = PALETTE[idx % PALETTE.length]
    const frac = it.value / total
    const end = start + frac * Math.PI * 2
    if (frac >= 0.999999) {
      segments.push({ key: idx, full: true, color: color })
    } else if (frac > 0) {
      const x1 = cx + r * Math.cos(start)
      const y1 = cy + r * Math.sin(start)
      const x2 = cx + r * Math.cos(end)
      const y2 = cy + r * Math.sin(end)
      const large = (end - start) > Math.PI ? 1 : 0
      segments.push({
        key: idx,
        full: false,
        color: color,
        d: 'M ' + cx + ' ' + cy + ' L ' + x1.toFixed(2) + ' ' + y1.toFixed(2) +
          ' A ' + r + ' ' + r + ' 0 ' + large + ' 1 ' + x2.toFixed(2) + ' ' + y2.toFixed(2) + ' Z'
      })
    }
    start = end
  })
  const legend = items.slice(0, 12).map((it, idx) => ({
    label: it.label,
    raw: it.raw,
    color: PALETTE[idx % PALETTE.length]
  }))
  return { type: 'pie', segments: segments, legend: legend }
}

export function resultInfo(res, opts) {
  res = res || {}
  opts = opts || {}
  const cols = Array.isArray(res.columns) ? res.columns : []
  const rows = Array.isArray(res.rows) ? res.rows : []
  const compact = !!opts.compact
  const count = (res.count != null && isFinite(Number(res.count))) ? Number(res.count) : rows.length
  const elapsed = (res.elapsed_ms == null) ? '—' : String(res.elapsed_ms)
  const frontMs = (opts.frontMs == null) ? 0 : opts.frontMs
  const maxRows = compact ? 50 : 200
  const chart = buildChartModel(res, opts.chartType || 'table')
  return {
    cols: cols,
    rows: rows,
    count: count,
    elapsed: elapsed,
    frontMs: frontMs,
    maxRows: maxRows,
    compact: compact,
    chart: chart,
    sql: (res.sql != null && res.sql !== '') ? txt(res.sql) : ''
  }
}

export function copySqlText(s) {
  const val = txt(s)
  function fallback() {
    try {
      const ta = document.createElement('textarea')
      ta.value = val
      ta.setAttribute('readonly', '')
      ta.style.position = 'fixed'
      ta.style.left = '-9999px'
      ta.style.opacity = '0'
      document.body.appendChild(ta)
      ta.select()
      try { ta.setSelectionRange(0, ta.value.length) } catch (e) {}
      const ok = document.execCommand('copy')
      ta.remove()
      toast(ok ? '已复制 SQL' : '复制失败', ok ? 'i-check' : 'i-x')
    } catch (e) {
      toast('复制失败', 'i-x')
    }
  }
  try {
    if (typeof window.copyText === 'function') {
      window.copyText(val)
      return
    }
  } catch (e) {}
  try {
    if (navigator.clipboard && navigator.clipboard.writeText) {
      Promise.resolve(navigator.clipboard.writeText(val)).then(
        () => toast('已复制 SQL', 'i-check'),
        fallback
      )
      return
    }
  } catch (e) {}
  fallback()
}
