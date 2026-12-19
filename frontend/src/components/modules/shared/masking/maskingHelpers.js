/** 通用「数据脱敏」模块的常量、格式化与参数整形（与参考页真实化脚本一致） */
import { txt } from './maskingApi'

export const SQL_KINDS = ['mysql', 'mariadb', 'postgres', 'oracle', 'sqlserver', 'sqlite']

export const TYPE_NAME = {
  mysql: 'MySQL',
  mariadb: 'MariaDB',
  postgres: 'PostgreSQL',
  oracle: 'Oracle',
  sqlserver: 'SQL Server',
  sqlite: 'SQLite',
  redis: 'Redis',
  mongo: 'MongoDB'
}

export const TECHS = [
  ['substitution', '替换 substitution'],
  ['variance', '扰动 variance'],
  ['hashing', '哈希 hashing'],
  ['nulling', '置空 nulling'],
  ['shuffling', '重排 shuffling'],
  ['lookup', '查表 lookup']
]

export const DEFAULT_PARAMS = {
  substitution: '{"category":"string","preserve_first_chars":1,"mask_char":"*"}',
  variance: '{"percent":10}',
  hashing: '{"algorithm":"sha256","length":8}',
  nulling: '{"as_empty":false}',
  shuffling: '{}',
  lookup: '{"exact":true,"case_sensitive":false,"mapping":[{"from":"","to":""}]}'
}

export const TEMPLATE_CATEGORIES = [
  'plate', 'vin', 'idcard', 'phone', 'name', 'org', 'address', 'engine',
  'code', 'serial', 'ip', 'mac', 'email', 'secret', 'hex', 'text', 'json',
  'number', 'date'
]

export const RULE_TECHS = ['pseudonymize', 'nulling']

export const PROFILE_TAG_PROFILE = 'profile_analysis'
export const PROFILE_TAG_MASK = 'mask_table'

export function isSqlConn(c) {
  return !!c && SQL_KINDS.indexOf(String(c.db || '').toLowerCase()) >= 0
}

export function engineOf(c) {
  return String((c && c.db) || '').toLowerCase()
}

export function connLabel(c) {
  const e = engineOf(c)
  return txt(c && c.name) + ' · ' + (TYPE_NAME[e] || e)
}

export function schemaNames(list) {
  const out = []
  ;(list || []).forEach(s => {
    const n = (s && typeof s === 'object') ? txt(s.name) : txt(s)
    if (n) out.push(n)
  })
  return out
}

export function tableNames(list) {
  const out = []
  ;(list || []).forEach(s => {
    const n = (s && typeof s === 'object') ? txt(s.name) : txt(s)
    if (n) out.push(n)
  })
  return out
}

export function defaultSchema(conn, names, treeCurDb) {
  names = Array.isArray(names) ? names : schemaNames(names)
  if (!names.length) return ''
  try {
    if (treeCurDb && treeCurDb.connId === conn.id && treeCurDb.name &&
      names.indexOf(treeCurDb.name) >= 0) return treeCurDb.name
  } catch (e) {}
  const def = txt(conn && (conn.dbname || (conn._saved && conn._saved.database)))
  if (def && names.indexOf(def) >= 0) return def
  return names[0]
}

export function defaultTechFor(col) {
  const dt = String((col && (col.data_type || col.type)) || '').toLowerCase()
  if (/int|dec|num|float|double|real|money|serial/.test(dt)) return 'variance'
  if (/date|time/.test(dt)) return 'substitution'
  return 'substitution'
}

function pad2(n) {
  n = Number(n) || 0
  return (n < 10 ? '0' : '') + n
}

export function fmtTime(ms) {
  const n = Number(ms)
  if (!isFinite(n) || n <= 0) return '—'
  const d = new Date(n)
  if (isNaN(d.getTime())) return '—'
  return d.getFullYear() + '-' + pad2(d.getMonth() + 1) + '-' + pad2(d.getDate()) + ' ' +
    pad2(d.getHours()) + ':' + pad2(d.getMinutes()) + ':' + pad2(d.getSeconds())
}

export function fmtVal(v) {
  if (v === null || v === undefined) return 'NULL'
  if (typeof v === 'object') {
    try { return JSON.stringify(v) } catch (e) { return String(v) }
  }
  return String(v)
}

/** 把模板的 global_keywords 规范成逗号分隔文本 */
export function keywordsToText(list) {
  if (!Array.isArray(list)) return ''
  return list.map(x => {
    if (typeof x === 'string') return x
    if (x && typeof x === 'object') return txt(x.keyword)
    return ''
  }).filter(Boolean).join(', ')
}

/** 把逗号/空白分隔文本拆为关键词数组 */
export function parseKeywords(text) {
  return String(text == null ? '' : text).split(/[,，\s]+/)
    .map(x => x.trim()).filter(Boolean)
}

export function buildColumnPayload(cols) {
  const payload = []
  let onCount = 0
  for (let i = 0; i < (cols || []).length; i++) {
    const c = cols[i]
    if (!c || !c.on) continue
    onCount++
    const raw = txt(c.params || '{}').trim() || '{}'
    let parsed
    try {
      parsed = JSON.parse(raw)
    } catch (e) {
      throw new Error('列 ' + c.name + ' 的参数不是合法 JSON：' + (e && e.message ? e.message : String(e)))
    }
    if (!parsed || typeof parsed !== 'object' || Array.isArray(parsed)) {
      throw new Error('列 ' + c.name + ' 的参数必须是 JSON 对象')
    }
    parsed.name = c.name
    parsed.technique = c.technique
    payload.push(parsed)
  }
  if (!onCount) throw new Error('请至少勾选一列要脱敏的字段')
  return payload
}

/** 新增/编辑模板时同步 tables[].columns，保持与 rules 一致 */
export function syncTemplateTables(tables, rules, schema) {
  const out = Array.isArray(tables) ? JSON.parse(JSON.stringify(tables)) : []
  const map = {}
  ;(rules || []).forEach(r => {
    const key = (txt(r.table) + '\u001f' + txt(r.column)).toLowerCase()
    map[key] = r
  })
  const seen = {}
  ;(out || []).forEach(tb => {
    if (!tb || typeof tb !== 'object') return
    const tn = txt(tb.table)
    if (!tn) return
    seen[tn.toLowerCase()] = true
    if (!Array.isArray(tb.columns)) tb.columns = []
    ;(tb.columns || []).forEach(col => {
      if (!col || typeof col !== 'object') return
      const r = map[(tn + '\u001f' + txt(col.name)).toLowerCase()]
      if (r) {
        col.enabled = !!r.enabled
        if (r.category) col.category = r.category
        if (r.technique) col.technique = r.technique
        col.sensitive = true
      } else if (col.sensitive) {
        col.enabled = false
      }
    })
  })
  // 若规则包含现有 tables 里没有的表，补一个最小表条目
  ;(rules || []).forEach(r => {
    const tn = txt(r.table)
    if (!tn || seen[tn.toLowerCase()]) return
    seen[tn.toLowerCase()] = true
    const cols = []
    ;(rules || []).forEach(rr => {
      if (txt(rr.table).toLowerCase() !== tn.toLowerCase()) return
      cols.push({
        name: txt(rr.column),
        category: txt(rr.category),
        technique: txt(rr.technique),
        enabled: !!rr.enabled,
        sensitive: true,
        data_class: txt(rr.data_class),
        data_type: txt(rr.data_type),
        source: txt(rr.source),
        comment: txt(rr.comment)
      })
    })
    out.push({
      table: tn,
      schema: txt(r.schema) || txt(schema),
      record_columns: [],
      columns: cols
    })
  })
  return out
}
