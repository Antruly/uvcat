export function fmtElapsed(ms) {
  ms = Math.max(0, Math.round(ms || 0))
  if (ms < 1000) return ms + ' ms'
  return (ms / 1000).toFixed(2) + ' s'
}

export function pad2(n) { return String(n).padStart(2, '0') }

export function fmtClock(ts) {
  const d = new Date(ts || Date.now())
  return pad2(d.getHours()) + ':' + pad2(d.getMinutes()) + ':' + pad2(d.getSeconds())
}

export function fmtFull(ts) {
  const d = new Date(ts || Date.now())
  return d.getFullYear() + '-' + pad2(d.getMonth() + 1) + '-' + pad2(d.getDate()) + ' ' +
    pad2(d.getHours()) + ':' + pad2(d.getMinutes()) + ':' + pad2(d.getSeconds())
}

export function fmtDateTime(ts) {
  if (typeof ts === 'number') return fmtFull(ts)
  const d = new Date(ts)
  if (isNaN(d.getTime())) return String(ts || '')
  return fmtFull(d.getTime())
}

export function isNullVal(v) { return v === null || v === undefined || v === '\\N' }

export function isNumCol(col) {
  const t = String((col && (col.type || col.type_name)) || '').toLowerCase()
  return /int|decimal|numeric|float|double|real|number|serial|money/.test(t)
}
