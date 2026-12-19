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

/** 从指标快照里按候选名依次查找非空值 */
export function metricValue(metrics, names) {
  const list = Array.isArray(metrics) ? metrics : []
  for (const nm of names) {
    const f = list.find(m => m && txt(m.name).toLowerCase() === String(nm).toLowerCase())
    if (f && txt(f.value) !== '') return txt(f.value)
  }
  return ''
}

/** 秒数格式化为「N 天 N 小时 / N 小时 N 分钟 / N 分钟 N 秒」 */
export function formatUptime(value) {
  const n = Number(value)
  if (!isFinite(n) || n < 0) return ''
  const sec = Math.floor(n)
  const d = Math.floor(sec / 86400)
  const h = Math.floor((sec % 86400) / 3600)
  const m = Math.floor((sec % 3600) / 60)
  const s = sec % 60
  if (d > 0) return d + ' 天 ' + h + ' 小时'
  if (h > 0) return h + ' 小时 ' + m + ' 分钟'
  if (m > 0) return m + ' 分钟 ' + s + ' 秒'
  return s + ' 秒'
}

/** 参考页「关键指标」六行（按真实指标映射，缺失时为 —） */
export function keyMetricRows(metrics) {
  const m = Array.isArray(metrics) ? metrics : []
  const up = metricValue(m, ['uptime_seconds'])
  return [
    { name: 'uptime', value: up !== '' ? formatUptime(up) : '' },
    { name: 'Threads_connected', value: metricValue(m, ['threads_connected', 'connections_current', 'connections_total', 'connections_active']) },
    { name: 'Threads_running', value: metricValue(m, ['threads_running', 'connections_active', 'requests_running']) },
    { name: 'Innodb_buffer_pool_reads', value: metricValue(m, ['innodb_buffer_pool_reads']) },
    { name: 'Slow_queries', value: metricValue(m, ['slow_queries']) },
    { name: 'Aborted_connects', value: metricValue(m, ['aborted_connects']) }
  ]
}

/** 概览四张 KPI 卡片（QPS / 连接数 / 慢查询 / 锁等待） */
export function overviewKpis(metrics, locksWaiting) {
  const m = Array.isArray(metrics) ? metrics : []
  const qps = metricValue(m, ['qps', 'instantaneous_ops_per_sec', 'ops_per_sec'])
  const conns = metricValue(m, ['threads_connected', 'connections_current', 'connections_total', 'connections_active'])
  const slow = metricValue(m, ['slow_queries'])
  let locks = metricValue(m, ['locks_waiting'])
  if (locks === '' && locksWaiting != null && String(locksWaiting) !== '') locks = String(locksWaiting)
  return [
    { value: qps, label: 'QPS（1m）', cls: '' },
    { value: conns, label: '连接数', cls: '' },
    { value: slow, label: '慢查询（24h）', cls: slow !== '' && Number(slow) > 0 ? 'warn' : '' },
    { value: locks, label: '锁等待', cls: locks !== '' && Number(locks) > 0 ? 'warn' : '' }
  ]
}

/** 毫秒转秒（保留 1 位小数），空值/非数字返回 — */
export function msToSec(v) {
  if (v == null || v === '') return '—'
  const n = Number(v)
  if (!isFinite(n)) return '—'
  return (n / 1000).toFixed(1)
}

/** 锁类型展示：lock_type (mode) */
export function lockTypeText(l) {
  if (!l) return ''
  const t = txt(l.lock_type)
  const m = txt(l.mode)
  if (t && m) return t + ' (' + m + ')'
  return t || m
}
