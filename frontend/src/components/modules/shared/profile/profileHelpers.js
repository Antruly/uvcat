/** 通用「数据剖析」模块的常量与结果整形（与参考页真实化脚本一致） */
import { txt } from './profileApi'

export const SQL_KINDS = ['mysql', 'mariadb', 'postgres', 'sqlserver', 'oracle', 'sqlite']

export const PROFILE_KIND = 'mask'
export const PROFILE_TAG = 'profile_analysis'

export function isSqlConn(c) {
  return !!c && SQL_KINDS.indexOf(String(c.db || '').toLowerCase()) >= 0
}

export function pad2(n) {
  n = Number(n) || 0
  return (n < 10 ? '0' : '') + n
}

export function hhmmss(d) {
  d = d || new Date()
  return pad2(d.getHours()) + ':' + pad2(d.getMinutes()) + ':' + pad2(d.getSeconds())
}

export function fmtTime(ms) {
  const n = Number(ms)
  if (!isFinite(n) || n <= 0) return '—'
  const d = new Date(n)
  if (isNaN(d.getTime())) return '—'
  return d.getFullYear() + '-' + pad2(d.getMonth() + 1) + '-' + pad2(d.getDate()) + ' ' +
    pad2(d.getHours()) + ':' + pad2(d.getMinutes()) + ':' + pad2(d.getSeconds())
}

export function parseNonNegInt(raw) {
  const s = String(raw == null ? '' : raw).trim()
  if (!/^\d+$/.test(s)) return null
  const n = parseInt(s, 10)
  return isNaN(n) ? null : n
}

export function colMetaText(c) {
  const meta = []
  if (c && c.type) meta.push(txt(c.type))
  if (c && c.key) meta.push(txt(c.key))
  if (c && c.comment) meta.push(txt(c.comment))
  return meta.join(' · ')
}

export function topText(c) {
  const top = Array.isArray(c && c.top) ? c.top : []
  if (!top.length) return '—'
  return top.map(x => {
    const v = (x && x.value != null) ? String(x.value) : 'NULL'
    const ct = (x && x.count != null) ? String(x.count) : '0'
    return v + '×' + ct
  }).join(' · ')
}

export function minText(c) {
  return (c && c.has_min === true && c.min != null) ? String(c.min) : null
}

export function maxText(c) {
  return (c && c.has_max === true && c.max != null) ? String(c.max) : null
}

/** 将 /api/profile/table 响应整形为结果表所需字段（保持参考页展示规则） */
export function shapeProfileResult(j) {
  j = j || {}
  const cols = Array.isArray(j.columns) ? j.columns : []
  const rows = (j.rows == null) ? 0 : j.rows
  let nullCols = 0
  let lowCard = 0
  const shaped = cols.map(c => {
    c = c || {}
    if (Number(c.nulls) > 0) nullCols++
    if (Number(c.distinct) <= 10) lowCard++
    return {
      name: txt(c.name),
      data_type: txt(c.data_type),
      non_null: c.non_null == null ? 0 : c.non_null,
      nulls: c.nulls == null ? 0 : c.nulls,
      empty: c.empty == null ? 0 : c.empty,
      distinct: c.distinct == null ? 0 : c.distinct,
      unique: c.unique == null ? 0 : c.unique,
      min: minText(c),
      max: maxText(c),
      top: topText(c),
      error: (c.error != null && c.error !== '') ? String(c.error) : ''
    }
  })
  return {
    schema: txt(j.schema),
    table: txt(j.table),
    rows: rows,
    colCount: cols.length,
    nullCols: nullCols,
    lowCard: lowCard,
    elapsed: (j.elapsed_ms == null) ? '—' : String(j.elapsed_ms),
    columns: shaped
  }
}

/** 从 /api/profiles 返回列表中筛出本模块保存的表剖析 Profile */
export function profileSpecOf(item) {
  if (!item || typeof item !== 'object') return null
  let spec = item.spec
  if (typeof spec === 'string') {
    try { spec = JSON.parse(spec) } catch (e) { return null }
  }
  if (!spec || typeof spec !== 'object' || Array.isArray(spec)) return null
  return spec
}

export function isAnalysisProfile(item) {
  const spec = profileSpecOf(item)
  return !!spec && spec._uv_kind === PROFILE_TAG
}
