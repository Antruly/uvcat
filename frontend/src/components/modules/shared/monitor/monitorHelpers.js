/** 通用「服务器监控」模块的纯函数与格式化工具 */
import { txt } from './monitorApi'

export function pad2(n) {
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

export function fmtHms(ms) {
  if (ms == null || ms === '') return '—'
  const n = Number(ms)
  if (!isFinite(n)) return '—'
  const d = new Date(n)
  if (isNaN(d.getTime())) return '—'
  return pad2(d.getHours()) + ':' + pad2(d.getMinutes()) + ':' + pad2(d.getSeconds())
}

export function dash(v) {
  return (v == null || v === '') ? '—' : String(v)
}

export function metricLabel(name) {
  const s = txt(name)
  return s ? s.replace(/_/g, ' ') : '—'
}

export function readLimit(raw, def, min, max) {
  let n = parseInt(raw, 10)
  if (!isFinite(n)) n = def
  if (n < min) n = min
  if (n > max) n = max
  return n
}

/** 历史采样行摘要：前 3 个指标 name=value，多出的以 … 省略 */
export function historySummary(sample) {
  const mets = Array.isArray(sample && sample.metrics) ? sample.metrics : []
  const parts = mets.slice(0, 3).map(m => {
    m = m || {}
    return txt(m.name) + '=' + txt(m.value)
  })
  let summary = parts.join(' ')
  if (mets.length > 3) summary += ' …'
  return summary
}

/** 从历史采样中提取 QPS / OPS 数值序列（真实数据，不补点不造数） */
export function qpsSeries(samples) {
  const list = Array.isArray(samples) ? samples.slice(-20) : []
  const wanted = ['qps', 'instantaneous_ops_per_sec', 'ops_per_sec']
  const values = []
  let metricName = ''
  for (const s of list) {
    const mets = Array.isArray(s && s.metrics) ? s.metrics : []
    let chosen = null
    for (const nm of wanted) {
      const f = mets.find(m => m && txt(m.name).toLowerCase() === nm)
      if (f) {
        const raw = txt(f.value).trim()
        const num = Number(raw)
        if (raw !== '' && isFinite(num)) {
          chosen = num
          metricName = txt(f.name)
          break
        }
      }
    }
    if (chosen != null) values.push(chosen)
  }
  return { values, name: metricName }
}

/** 与参考页 spark() 相同的坐标映射（viewBox 240 x h） */
export function sparkPoints(pts, h = 90) {
  if (!Array.isArray(pts) || pts.length < 2) return ''
  const w = 240
  const mx = Math.max.apply(null, pts)
  const mn = Math.min.apply(null, pts)
  return pts.map((v, i) => {
    const x = (i / (pts.length - 1) * w).toFixed(1)
    const y = (h - 4 - ((v - mn) / ((mx - mn) || 1)) * (h - 10)).toFixed(1)
    return x + ',' + y
  }).join(' ')
}
