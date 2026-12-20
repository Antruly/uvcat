/* 表 / 集合数据网格：筛选 SQL 生成、方言、复制文本、显示设置（与参考前端对齐） */
import { isNumCol } from './format'

export const FILTER_OPS = ['=', '<>', '<', '>', '<=', '>=', '包含', '不包含', '从开始包含', '从结束包含', '从开始不包含', '从结束不包含', 'IN', 'NOT IN', 'BETWEEN', '不介于', 'IS NULL', 'IS NOT NULL', '是空', '不是空']
export const FILTER_OP_LABELS = {
  '=': '等于（=）',
  '<>': '不等于（<>）',
  '<': '小于（<）',
  '>': '大于（>）',
  '<=': '小于等于（<=）',
  '>=': '大于等于（>=）',
  '包含': '包含（LIKE）',
  '不包含': '不包含（NOT LIKE）',
  '从开始包含': "从开始包含（LIKE 'x%'）",
  '从结束包含': "从结束包含（LIKE '%x'）",
  '从开始不包含': "从开始不包含（NOT LIKE 'x%'）",
  '从结束不包含': "从结束不包含（NOT LIKE '%x'）",
  'IN': '在列表（IN）',
  'NOT IN': '不在列表（NOT IN）',
  'BETWEEN': '介于（BETWEEN）',
  '不介于': '不介于（NOT BETWEEN）',
  'IS NULL': '是 NULL（IS NULL）',
  'IS NOT NULL': '不是 NULL（IS NOT NULL）',
  '是空': "是空（= ''）",
  '不是空': "不是空（<> ''）"
}
export function normalizeFilterOp(op) {
  const k = String(op == null ? '=' : op).trim().toUpperCase()
  if (k === 'LIKE') return '包含'
  if (k === 'NOT LIKE') return '不包含'
  if (k === 'NOT BETWEEN') return '不介于'
  if (k === '!=') return '<>'
  return k || '='
}
export function filterOpLabel(op) {
  const k = normalizeFilterOp(op)
  return FILTER_OP_LABELS[k] || k
}
export const PAGE_SIZE = 1000

export const DISPLAY_DEFAULTS = { comments: true, types: true, pk: true, sort: true, rowno: true, compact: false }
export const DISPLAY_ITEMS = [
  { key: 'comments', label: '列注释', desc: '在列名下方显示字段注释' },
  { key: 'types', label: '列字段类型', desc: '显示 VARCHAR(64) 等字段类型' },
  { key: 'pk', label: '主键标记', desc: '高亮主键列并显示 PK 标签' },
  { key: 'sort', label: '排序角标', desc: '列头右上角显示 ↕ 排序按钮' },
  { key: 'rowno', label: '行号列（#）', desc: '最左侧行号与点击全选列' },
  { key: 'compact', label: '紧凑行高', desc: '缩小表格行高，显示更多数据' }
]

export function displayPrefs() {
  const o = Object.assign({}, DISPLAY_DEFAULTS)
  try {
    const raw = localStorage.getItem('uvcat.displayPrefs')
    if (raw) {
      const j = JSON.parse(raw)
      if (j && typeof j === 'object') {
        for (const k of Object.keys(DISPLAY_DEFAULTS)) if (k in j) o[k] = !!j[k]
      }
    } else if (localStorage.getItem('uvcat.colComments') === '0') {
      o.comments = false
    }
  } catch (e) {}
  return o
}
export function saveDisplayPrefs(o) {
  try { localStorage.setItem('uvcat.displayPrefs', JSON.stringify(o)) } catch (e) {}
}

/* ---------- 引擎 / 标识符 ---------- */
export function normEngine(e) {
  const s = String(e || '').toLowerCase()
  if (s === 'mongodb') return 'mongo'
  if (s === 'mssql') return 'sqlserver'
  if (s === 'postgresql') return 'postgres'
  return s || 'mysql'
}
export function tableEngine(tab, conn) {
  return normEngine((tab && tab.engine) || (conn && conn.db) || 'mysql')
}
export function qi(eng, name) {
  const s = String(name == null ? '' : name)
  if (eng === 'mysql' || eng === 'mariadb') return '`' + s.replace(/`/g, '``') + '`'
  if (eng === 'sqlserver') return '[' + s.replace(/]/g, ']]') + ']'
  return '"' + s.replace(/"/g, '""') + '"'
}
export function schemaOf(tab, conn) {
  if (tab && tab.db) return tab.db
  const e = tableEngine(tab, conn)
  if (e === 'sqlite') return 'main'
  if (conn && conn.dbname) return conn.dbname
  return ''
}
export function tableRef(tab, conn) {
  const eng = tableEngine(tab, conn)
  const schema = schemaOf(tab, conn)
  if (eng === 'sqlite' || !schema) return qi(eng, tab.name)
  if (eng === 'sqlserver' && tab && tab.database) {
    return qi(eng, tab.database) + '.' + qi(eng, schema) + '.' + qi(eng, tab.name)
  }
  return qi(eng, schema) + '.' + qi(eng, tab.name)
}
export function mongoColl(tab, conn) {
  const dbn = schemaOf(tab, conn)
  const coll = JSON.stringify(String(tab.name))
  return dbn ? 'db.getSiblingDB(' + JSON.stringify(dbn) + ').getCollection(' + coll + ')' : 'db.getCollection(' + coll + ')'
}

export function isBlobType(t) {
  const s = String(t || '').toLowerCase()
  if (!s) return false
  if (/^varchar|^char|^nvarchar|^nchar|^text|^longtext|^mediumtext|^tinytext|^string/.test(s)) return false
  return /blob|bytea|binary|image|raw|clob/.test(s)
}
export function hasBlobCols(tab) { return (tab.columns || []).some(c => c.blob) }

export function selectList(tab, conn) {
  if (!hasBlobCols(tab)) return '*'
  const eng = tableEngine(tab, conn)
  return tab.columns.map(c => c.blob ? "'[BLOB]' AS " + qi(eng, c.name) : qi(eng, c.name)).join(', ')
}

/* ---------- 筛选条件树 -> SQL ---------- */
export function quoteSqlVal(v, col, eng) {
  const s = String(v == null ? '' : v).trim()
  if (isNumCol(col) && /^-?\d+(\.\d+)?$/.test(s)) return s
  const q = s.replace(/'/g, "''")
  return (eng === 'sqlserver' ? "N'" : "'") + q + "'"
}
function likePattern(raw, op) {
  const s = String(raw == null ? '' : raw).trim()
  if (op === '从开始包含' || op === '从开始不包含') return s.endsWith('%') ? s : s + '%'
  if (op === '从结束包含' || op === '从结束不包含') return s.startsWith('%') ? s : '%' + s
  let p = s
  if (!p.startsWith('%')) p = '%' + p
  if (!p.endsWith('%')) p = p + '%'
  return p
}
export function condSQL(c, cols, eng) {
  const col = (cols || []).find(x => x.name === c.field) || { name: c.field, type: '' }
  const f = qi(eng || 'mysql', c.field)
  const op = normalizeFilterOp(c.op)
  if (op === 'IS NULL' || op === 'IS NOT NULL') return f + ' ' + op
  if (op === '是空' || op === '不是空') {
    if (normEngine(eng) === 'oracle') return f + (op === '是空' ? ' IS NULL' : ' IS NOT NULL')
    return f + (op === '是空' ? ' = ' : ' <> ') + quoteSqlVal('', { name: col.name, type: 'VARCHAR' }, eng)
  }
  if (op === 'IN' || op === 'NOT IN') {
    const parts = String(c.value || '').split(',').map(s => s.trim()).filter(Boolean)
    if (!parts.length) return null
    return f + ' ' + op + ' (' + parts.map(p => quoteSqlVal(p, col, eng)).join(', ') + ')'
  }
  if (op === 'BETWEEN' || op === '不介于') {
    const p = String(c.value || '').split(',').map(s => s.trim())
    if (p.length < 2) return null
    return f + (op === '不介于' ? ' NOT BETWEEN ' : ' BETWEEN ') + quoteSqlVal(p[0], col, eng) + ' AND ' + quoteSqlVal(p[1], col, eng)
  }
  if (c.value === undefined || c.value === null || String(c.value).trim() === '') return null
  if (['包含', '不包含', '从开始包含', '从结束包含', '从开始不包含', '从结束不包含'].includes(op)) {
    const pat = likePattern(c.value, op)
    const neg = ['不包含', '从开始不包含', '从结束不包含'].includes(op)
    return f + ' ' + (neg ? 'NOT LIKE' : 'LIKE') + ' ' + quoteSqlVal(pat, { name: col.name, type: 'VARCHAR' }, eng)
  }
  return f + ' ' + op + ' ' + quoteSqlVal(c.value, col, eng)
}
export function whereSQL(node, cols, eng) {
  const parts = []
  for (const it of ((node && node.items) || [])) {
    if (it.enabled === false) continue
    let s = null
    if (it.kind === 'cond') s = condSQL(it, cols, eng)
    else { const inner = whereSQL(it, cols, eng); if (inner) s = '(' + inner + ')' }
    if (!s) continue
    if (parts.length) parts.push(String(it.conn || 'AND').toUpperCase() + ' ' + s)
    else parts.push(s)
  }
  return parts.join(' ')
}
export function countEnabled(node) {
  let n = 0
  for (const it of ((node && node.items) || [])) {
    if (it.enabled === false) continue
    if (it.kind === 'cond') n++
    else n += countEnabled(it)
  }
  return n
}
export function evalCond(c, cols, row) {
  const idx = cols.findIndex(x => x.name === c.field)
  const v = idx >= 0 ? row[idx] : null
  const col = cols[idx] || { type: '' }
  const op = normalizeFilterOp(c.op)
  const nul = v === '\\N' || v === null || v === undefined
  if (op === 'IS NULL') return nul
  if (op === 'IS NOT NULL') return !nul
  if (op === '是空') return !nul && String(v) === ''
  if (op === '不是空') return !nul && String(v) !== ''
  const raw = String(c.value == null ? '' : c.value).trim()
  if (raw === '') return true
  if (['包含', '不包含', '从开始包含', '从结束包含', '从开始不包含', '从结束不包含'].includes(op)) {
    const pat = likePattern(raw, op).replace(/[.+^${}()|[\]\\]/g, '\\$&').replace(/%/g, '.*').replace(/_/g, '.')
    const ok = new RegExp('^' + pat + '$', 'i').test(String(v == null ? '' : v))
    return ['不包含', '从开始不包含', '从结束不包含'].includes(op) ? !ok : ok
  }
  if (op === 'IN' || op === 'NOT IN') {
    const list = raw.split(',').map(s => s.trim())
    const has = list.includes(String(v))
    return op === 'IN' ? has : !has
  }
  if (op === 'BETWEEN' || op === '不介于') {
    const p = raw.split(',').map(s => Number(s.trim()))
    const n = Number(v)
    const ok = !isNaN(n) && n >= p[0] && n <= p[1]
    return op === '不介于' ? !ok : ok
  }
  const numeric = isNumCol(col) && !isNaN(Number(raw)) && !nul && !isNaN(Number(v))
  const a = numeric ? Number(v) : String(v == null ? '' : v)
  const b = numeric ? Number(raw) : raw
  switch (op) {
    case '=': return a === b
    case '<>': case '!=': return a !== b
    case '<': return a < b
    case '>': return a > b
    case '<=': return a <= b
    case '>=': return a >= b
    default: return true
  }
}
export function evalTree(node, cols, row) {
  let result = null
  for (const it of ((node && node.items) || [])) {
    if (it.enabled === false) continue
    const ok = it.kind === 'cond' ? evalCond(it, cols, row) : evalTree(it, cols, row)
    if (result === null) result = ok
    else result = String(it.conn || 'AND').toUpperCase() === 'OR' ? (result || ok) : (result && ok)
  }
  return result === null ? true : result
}

/* ---------- SQL 生成（参考页口径：SELECT * FROM `db`.`t` WHERE … LIMIT 0, N;） ---------- */
function sortClause(tab, conn) {
  const eng = tableEngine(tab, conn)
  if (tab._sortJ === undefined || tab._sortJ === null) return ''
  const c = (tab.columns || [])[tab._sortJ]
  if (!c) return ''
  return qi(eng, c.name) + ' ' + (tab._sortDir || 'ASC')
}
function mongoScalar(raw, col) {
  const s = String(raw == null ? '' : raw).trim()
  const ty = String((col && col.type) || '')
  if (/Bool/i.test(ty)) return s === 'true' || s === '1' || s === 'True'
  if (/Int|Long|Double|Decimal|Number/i.test(ty) && s !== '' && !isNaN(Number(s))) return Number(s)
  if (/^[\[{]/.test(s)) { try { return JSON.parse(s) } catch (e) {} }
  return s
}
function mongoRegexFromLike(pat) {
  let out = ''
  for (const ch of String(pat == null ? '' : pat)) {
    if (ch === '%') out += '.*'
    else if (ch === '_') out += '.'
    else if (/[.*+?^${}()|[\]\\]/.test(ch)) out += '\\' + ch
    else out += ch
  }
  return '^' + out + '$'
}
function mongoCond(c, cols) {
  const col = (cols || []).find(x => x.name === c.field) || { name: c.field, type: '' }
  const f = String(c.field || '')
  if (!f) return null
  const op = normalizeFilterOp(c.op)
  if (op === 'IS NULL') return { [f]: null }
  if (op === 'IS NOT NULL') return { [f]: { $exists: true, $ne: null } }
  if (op === '是空') return { [f]: '' }
  if (op === '不是空') return { [f]: { $exists: true, $nin: ['', null] } }
  if (op === 'IN' || op === 'NOT IN') {
    const parts = String(c.value || '').split(',').map(s => s.trim()).filter(Boolean)
    if (!parts.length) return null
    const vals = parts.map(p => mongoScalar(p, col))
    return { [f]: op === 'IN' ? { $in: vals } : { $nin: vals } }
  }
  if (op === 'BETWEEN' || op === '不介于') {
    const p = String(c.value || '').split(',').map(s => s.trim())
    if (p.length < 2) return null
    const cond = { $gte: mongoScalar(p[0], col), $lte: mongoScalar(p[1], col) }
    return { [f]: op === '不介于' ? { $not: cond } : cond }
  }
  if (c.value === undefined || c.value === null || String(c.value).trim() === '') return null
  if (['包含', '不包含', '从开始包含', '从结束包含', '从开始不包含', '从结束不包含'].includes(op)) {
    const pat = likePattern(c.value, op)
    const rx = mongoRegexFromLike(pat)
    const neg = ['不包含', '从开始不包含', '从结束不包含'].includes(op)
    return { [f]: neg ? { $not: { $regex: rx, $options: 'i' } } : { $regex: rx, $options: 'i' } }
  }
  const v = mongoScalar(c.value, col)
  const M = { '=': '$eq', '<>': '$ne', '!=': '$ne', '<': '$lt', '<=': '$lte', '>': '$gt', '>=': '$gte' }
  if (M[op]) return { [f]: { [M[op]]: v } }
  return { [f]: v }
}
export function mongoFilter(node, cols) {
  const items = []
  for (const it of ((node && node.items) || [])) {
    if (it.enabled === false) continue
    let doc = null
    if (it.kind === 'cond') doc = mongoCond(it, cols)
    else { const inner = mongoFilter(it, cols); if (inner && Object.keys(inner).length) doc = inner }
    if (!doc) continue
    items.push({ conn: String(it.conn || 'AND').toUpperCase(), doc })
  }
  if (!items.length) return {}
  let acc = items[0].doc
  for (let i = 1; i < items.length; i++) {
    acc = items[i].conn === 'OR' ? { $or: [acc, items[i].doc] } : { $and: [acc, items[i].doc] }
  }
  return acc
}
export function mongoCommand(tab, conn) {
  const lim = Number(tab.limit)
  const filter = mongoFilter(tab.filter, tab.columns || [])
  const fstr = JSON.stringify(filter)
  let q = mongoColl(tab, conn) + '.find(' + (fstr === '{}' ? '{}' : fstr) + ')'
  if (tab._sortJ !== undefined && tab._sortJ !== null && (tab.columns || [])[tab._sortJ]) {
    q += '.sort({ ' + JSON.stringify(tab.columns[tab._sortJ].name) + ': ' + (String(tab._sortDir || 'ASC').toUpperCase() === 'DESC' ? -1 : 1) + ' })'
  }
  if (!isNaN(lim) && lim > 0) q += '.limit(' + lim + ')'
  return q + ';'
}
export function pageSizeOf(tab) {
  const lim = Number(tab && tab.limit)
  if (isNaN(lim) || lim <= 0) return PAGE_SIZE
  return Math.max(1, Math.floor(lim))
}
function pageOffsetOf(tab, ps) {
  const pg = Math.max(1, Number(tab && tab.page) || 1)
  return (pg - 1) * ps
}
export function pagedSQL(tab, conn, page) {
  const eng = tableEngine(tab, conn)
  if (eng === 'mongo') return mongoCommand(tab, conn)
  const base = baseSQL(tab, conn)
  const ps = pageSizeOf(tab)
  const pg = Math.max(1, Number(page || (tab && tab.page) || 1) || 1)
  const off = (pg - 1) * ps
  if (eng === 'mysql' || eng === 'mariadb') return base + '\nLIMIT ' + off + ', ' + ps + ';'
  if (eng === 'postgres' || eng === 'sqlite') return base + '\nLIMIT ' + ps + ' OFFSET ' + off + ';'
  if (eng === 'sqlserver') return base + '\nOFFSET ' + off + ' ROWS FETCH NEXT ' + ps + ' ROWS ONLY;'
  if (eng === 'oracle') return base + '\nOFFSET ' + off + ' ROWS FETCH NEXT ' + ps + ' ROWS ONLY;'
  return base + ';'
}
export function fullSQL(tab, conn) {
  const eng = tableEngine(tab, conn)
  if (eng === 'mongo') return mongoCommand(tab, conn)
  const ps = pageSizeOf(tab)
  const off = pageOffsetOf(tab, ps)
  const where = whereSQL(tab.filter, tab.columns, eng)
  const isSsrTop = eng === 'sqlserver' && off === 0
  let sql = 'SELECT ' + (isSsrTop ? 'TOP (' + ps + ') ' : '') + selectList(tab, conn) + ' FROM ' + tableRef(tab, conn)
  let w = where
  if (eng === 'oracle' && off === 0) w = w ? '(' + w + ') AND ROWNUM <= ' + ps : 'ROWNUM <= ' + ps
  if (w) sql += '\nWHERE ' + w
  if (eng === 'mysql' || eng === 'mariadb') sql += '\nLIMIT ' + off + ', ' + ps
  else if (eng === 'postgres' || eng === 'sqlite') sql += '\nLIMIT ' + ps + ' OFFSET ' + off
  else if (eng === 'sqlserver' && off > 0) {
    const pk = (tab.columns || []).find(c => c.pk) || (tab.columns || [])[0]
    if (pk) sql += '\nORDER BY ' + qi(eng, pk.name) + ' ASC'
    sql += '\nOFFSET ' + off + ' ROWS FETCH NEXT ' + ps + ' ROWS ONLY'
  } else if (eng === 'oracle' && off > 0) {
    sql += '\nOFFSET ' + off + ' ROWS FETCH NEXT ' + ps + ' ROWS ONLY'
  }
  return sql + ';'
}
export function displaySQL(tab, conn) {
  const eng = tableEngine(tab, conn)
  if (eng === 'mongo') return mongoCommand(tab, conn)
  const ob = sortClause(tab, conn)
  if (!ob) return fullSQL(tab, conn)
  const ps = pageSizeOf(tab)
  const off = pageOffsetOf(tab, ps)
  const where = whereSQL(tab.filter, tab.columns, eng)
  const isSsrTop = eng === 'sqlserver' && off === 0
  let sql = 'SELECT ' + (isSsrTop ? 'TOP (' + ps + ') ' : '') + selectList(tab, conn) + ' FROM ' + tableRef(tab, conn)
  let w = where
  if (eng === 'oracle' && off === 0) w = w ? '(' + w + ') AND ROWNUM <= ' + ps : 'ROWNUM <= ' + ps
  if (w) sql += '\nWHERE ' + w
  sql += '\nORDER BY ' + ob
  if (eng === 'mysql' || eng === 'mariadb') sql += '\nLIMIT ' + off + ', ' + ps
  else if (eng === 'postgres' || eng === 'sqlite') sql += '\nLIMIT ' + ps + ' OFFSET ' + off
  else if (eng === 'sqlserver' && off > 0) sql += '\nOFFSET ' + off + ' ROWS FETCH NEXT ' + ps + ' ROWS ONLY'
  else if (eng === 'oracle' && off > 0) sql += '\nOFFSET ' + off + ' ROWS FETCH NEXT ' + ps + ' ROWS ONLY'
  return sql + ';'
}
export function generatedSQL(tab, conn) { return displaySQL(tab, conn) }

/* 供 /api/query/page 使用：不带 LIMIT/OFFSET（分页由后端按引擎包），SQL Server 强制 ORDER BY */
export function baseSQL(tab, conn) {
  const eng = tableEngine(tab, conn)
  if (eng === 'mongo') return mongoCommand(tab, conn)
  const where = whereSQL(tab.filter, tab.columns, eng)
  let sql = 'SELECT ' + selectList(tab, conn) + ' FROM ' + tableRef(tab, conn)
  if (where) sql += ' WHERE ' + where
  let ob = sortClause(tab, conn)
  if (!ob && eng === 'sqlserver') {
    const pk = (tab.columns || []).find(c => c.pk) || (tab.columns || [])[0]
    if (pk) ob = qi(eng, pk.name) + ' ASC'
  }
  if (ob) sql += ' ORDER BY ' + ob
  return sql
}

export function blobSQL(tab, conn, colName) {
  const eng = tableEngine(tab, conn)
  if (eng === 'mongo') return ''
  const where = whereSQL(tab.filter, tab.columns, eng)
  let sql = 'SELECT ' + qi(eng, colName) + ' FROM ' + tableRef(tab, conn)
  if (where) sql += ' WHERE ' + where
  let ob = sortClause(tab, conn)
  if (!ob && eng === 'sqlserver') {
    const pk = (tab.columns || []).find(c => c.pk) || (tab.columns || [])[0]
    if (pk) ob = qi(eng, pk.name) + ' ASC'
  }
  if (ob) sql += ' ORDER BY ' + ob
  return sql
}

/* ---------- 单元格展示 ---------- */
export function isNullCell(v) { return v === '\\N' || v === null || v === undefined }
export function cellKind(c, v) {
  if (isNullCell(v)) return 'nul'
  if (isNumCol(c) && /^-?\d+(\.\d+)?$/.test(String(v).trim())) return 'num'
  return ''
}
export function statusClass(v) {
  return (v === 'active' || v === 'paid') ? 'g' : (v === 'pending' ? 'y' : 'n')
}
export function colCommentText(tab, c) {
  if (c && c.comment) return String(c.comment)
  return ''
}

/* ---------- 复制 / 粘贴文本 ---------- */
export function delimKey(tab) {
  try { return tab._copyDelim || localStorage.getItem('uvcat.copyDelim') || 'tab' } catch (e) { return 'tab' }
}
export function delimChar(tab) {
  return ({ tab: '\t', comma: ',', pipe: '|', semi: ';' })[delimKey(tab)] || '\t'
}
export function delimLabel(tab) {
  return ({ tab: 'Tab', comma: '逗号 ,', pipe: '竖线 |', semi: '分号 ;' })[delimKey(tab)] || 'Tab'
}
function sqlStrVal(v, engine) {
  const s = String(v == null ? '' : v).replace(/'/g, "''")
  return engine === 'sqlserver' ? "N'" + s + "'" : "'" + s + "'"
}
function sqlValOf(v, col, engine) {
  if (isNullCell(v)) return 'NULL'
  const ct = String((col && col.type) || '')
  const sv = String(v).trim()
  if (/BOOL|BIT/i.test(ct)) {
    const low = sv.toLowerCase()
    const truthy = (low === 'true' || low === '1' || low === 't')
    if (engine === 'postgres' || engine === 'sqlite') return truthy ? 'TRUE' : 'FALSE'
    return truthy ? '1' : '0'
  }
  if (typeof v === 'number' || (isNumCol(col) && /^-?\d+(\.\d+)?$/.test(sv))) return sv
  if (engine === 'oracle' && /DATE|TIMESTAMP/i.test(ct) && /^\d{4}-\d{2}-\d{2}( \d{2}:\d{2}:\d{2})?$/.test(sv)) {
    const fmt = sv.indexOf(' ') > 0 ? 'YYYY-MM-DD HH24:MI:SS' : 'YYYY-MM-DD'
    return "TO_DATE('" + sv.replace(/'/g, "''") + "', '" + fmt + "')"
  }
  return sqlStrVal(v, engine)
}
function jsKeyName(k) { return /^[A-Za-z_$][A-Za-z0-9_$]*$/.test(String(k)) ? String(k) : JSON.stringify(String(k)) }
function mongoValOf(v, col) {
  if (isNullCell(v)) return 'null'
  if (typeof v === 'number') return String(v)
  if (typeof v === 'boolean') return v ? 'true' : 'false'
  if (isNumCol(col) && /^-?\d+(\.\d+)?$/.test(String(v).trim())) return String(v).trim()
  return JSON.stringify(String(v))
}
function mongoDoc(r, cols) {
  const parts = []
  cols.forEach((c, j) => { parts.push(jsKeyName(c.name) + ': ' + mongoValOf(r[j], c)) })
  return '{ ' + parts.join(', ') + ' }'
}
export function rowsText(tab, conn, rows, mode, withHeader) {
  const d = delimChar(tab)
  const cols = tab.columns || []
  const clean = v => String(v == null ? '' : (v === '\\N' ? '' : v)).replace(/\t/g, ' ').replace(/\r?\n/g, ' ')
  if (mode === 'header') return cols.map(c => c.name).join(d)
  if (mode === 'data') {
    const lines = []
    if (withHeader) lines.push(cols.map(c => c.name).join(d))
    rows.forEach(r => { lines.push(cols.map((c, j) => clean(r[j])).join(d)) })
    return lines.join('\n')
  }
  const eng = tableEngine(tab, conn)
  const schema = schemaOf(tab, conn) || ''
  const tb = tab.name
  const pkIdx = Math.max(0, cols.findIndex(c => c.pk || c.name === '_id'))
  if (eng === 'mongo') {
    const coll = mongoColl(tab, conn)
    if (mode === 'insert') return rows.map(r => coll + '.insertOne(' + mongoDoc(r, cols) + ');').join('\n')
    if (mode === 'update') {
      return rows.map(r => {
        const filt = '{ ' + jsKeyName(cols[pkIdx].name) + ': ' + mongoValOf(r[pkIdx], cols[pkIdx]) + ' }'
        const sets = []
        cols.forEach((c, j) => { if (j !== pkIdx) sets.push(jsKeyName(c.name) + ': ' + mongoValOf(r[j], c)) })
        return coll + '.updateOne(' + filt + ', { $set: { ' + sets.join(', ') + ' } });'
      }).join('\n')
    }
    return ''
  }
  const tbl = (eng === 'sqlite' || !schema) ? qi(eng, tb) : qi(eng, schema) + '.' + qi(eng, tb)
  if (mode === 'insert') {
    return rows.map(r => 'INSERT INTO ' + tbl + ' (' + cols.map(c => qi(eng, c.name)).join(', ') + ') VALUES (' + cols.map((c, j) => sqlValOf(r[j], c, eng)).join(', ') + ');').join('\n')
  }
  if (mode === 'update') {
    return rows.map(r => {
      const sets = cols.map((c, j) => j === pkIdx ? null : qi(eng, c.name) + ' = ' + sqlValOf(r[j], c, eng)).filter(Boolean).join(', ')
      return 'UPDATE ' + tbl + ' SET ' + sets + ' WHERE ' + qi(eng, cols[pkIdx].name) + ' = ' + sqlValOf(r[pkIdx], cols[pkIdx], eng) + ';'
    }).join('\n')
  }
  return ''
}

export function parseClipboard(cols, text) {
  const lines = String(text || '').replace(/\r/g, '').split('\n').filter(l => l.length > 0)
  if (!lines.length) return []
  let delim = '\t'
  if (text.indexOf('\t') >= 0) delim = '\t'
  else if (text.indexOf(',') >= 0) delim = ','
  else if (text.indexOf(';') >= 0) delim = ';'
  else if (text.indexOf('|') >= 0) delim = '|'
  const raw = lines.map(l => l.split(delim).map(s => {
    s = s.trim()
    if (/^".*"$/.test(s)) s = s.slice(1, -1).replace(/""/g, '"')
    return s
  }))
  const nameToIdx = {}
  cols.forEach((c, i) => { nameToIdx[String(c.name).toLowerCase()] = i })
  const head = raw[0].map(s => s.toLowerCase())
  const matched = head.filter(h => nameToIdx[h] !== undefined).length
  const hasHeader = matched >= Math.max(1, Math.ceil(head.length / 2))
  const start = hasHeader ? 1 : 0
  const ai = autoIncIdx(cols)
  const out = []
  for (let r = start; r < raw.length; r++) {
    const values = new Array(cols.length).fill('')
    if (hasHeader) raw[r].forEach((v, ci) => { const col = nameToIdx[head[ci]]; if (col !== undefined) values[col] = v })
    else raw[r].forEach((v, ci) => { if (ci < values.length) values[ci] = v })
    if (ai >= 0) values[ai] = ''
    out.push(values)
  }
  return out
}
export function autoCol(c, eng) {
  if (/auto_increment|serial|identity|autoincrement/i.test(String(c.extra || '') + ' ' + String(c.def || ''))) return true
  if (c.pk && /serial/i.test(String(c.type || ''))) return true
  if (eng === 'sqlite' && c.pk && /^integer$/i.test(String(c.type || '').trim())) return true
  return false
}
export function autoIncIdx(cols, eng) { return (cols || []).findIndex(c => autoCol(c, eng)) }

/* 主键列与值（供 /api/edit/batch 定位行） */
export function pkCols(cols) { return (cols || []).filter(c => c.pk) }
export function keyValues(cols, row) {
  const kc = pkCols(cols)
  return {
    key_columns: kc.map(c => c.name),
    key_values: kc.map(c => { const j = cols.indexOf(c); const v = row[j]; return isNullCell(v) ? '' : String(v) })
  }
}

export function fmtBytes(n) {
  n = Number(n || 0)
  if (n < 1024) return n + ' B'
  if (n < 1024 * 1024) return (n / 1024).toFixed(1) + ' KB'
  if (n < 1024 * 1024 * 1024) return (n / 1024 / 1024).toFixed(2) + ' MB'
  return (n / 1024 / 1024 / 1024).toFixed(2) + ' GB'
}
