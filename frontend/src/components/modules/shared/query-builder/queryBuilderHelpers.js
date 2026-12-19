/**
 * 通用「查询构建器」模块的纯函数：
 *   - 条件树 / 选择列 / JOIN / 排序 / 分页 → POST /api/query/build 请求体
 *   - 按后端 build_query_sql 相同规则生成实时 SQL 预览（方言 quote / LIMIT·TOP·ROWNUM）
 *   - 条件树 / 结果整形辅助
 */
import { txt } from './queryBuilderApi'

export const WHERE_OPS = [
  '=', '!=', '>', '>=', '<', '<=',
  'LIKE', 'NOT LIKE', 'IN', 'NOT IN',
  'IS NULL', 'IS NOT NULL', 'BETWEEN'
]

export const JOIN_OPS = ['=', '!=', '<', '<=', '>', '>=']
export const JOIN_TYPES = ['', 'INNER', 'LEFT', 'RIGHT']
export const AGG_OPTIONS = ['', 'COUNT', 'SUM', 'AVG', 'MIN', 'MAX']
export const RESULT_ROW_LIMIT = 200

const SQL_KINDS = ['mysql', 'mariadb', 'postgres', 'sqlserver', 'oracle', 'sqlite']

export function normalizeEngine(c) {
  let e = String((c && c.db) || '').toLowerCase()
  if (e === 'postgresql') e = 'postgres'
  if (e === 'mssql') e = 'sqlserver'
  return SQL_KINDS.indexOf(e) >= 0 ? e : 'mysql'
}

export function engineOf(conn) {
  return normalizeEngine(conn)
}

export function placeholderForOp(op) {
  if (op === 'IS NULL' || op === 'IS NOT NULL') return '无需输入'
  if (op === 'IN' || op === 'NOT IN') return '多个值用英文逗号分隔'
  if (op === 'BETWEEN') return '两个值用英文逗号分隔，如 1,10'
  return '值'
}

export function parseScalar(raw) {
  const s = String(raw == null ? '' : raw).trim()
  if (/^[+-]?(?:\d+\.?\d*|\.\d+)(?:[eE][+-]?\d+)?$/.test(s)) {
    const n = Number(s)
    if (isFinite(n)) return n
  }
  if (s === 'true') return true
  if (s === 'false') return false
  if (s === 'null') return null
  return s
}

export function splitValues(raw) {
  return String(raw == null ? '' : raw)
    .split(',')
    .map(x => x.trim())
    .filter(x => x !== '')
}

export function nonNegInt(raw) {
  const s = String(raw == null ? '' : raw).trim()
  if (s === '') return 0
  const n = parseInt(s, 10)
  if (isNaN(n) || n < 0) return 0
  return n
}

/* ---------- 条件树 ---------- */
export function newCond(field) {
  return { kind: 'cond', enabled: true, conn: 'AND', field: field || '', op: '=', value: '' }
}

export function newGroup(field) {
  return { kind: 'group', enabled: true, conn: 'AND', items: [newCond(field)] }
}

export function fixConditionFields(nodes, allowed) {
  if (!Array.isArray(nodes)) return
  for (const n of nodes) {
    if (!n) continue
    if (n.kind === 'group') {
      fixConditionFields(n.items || [], allowed)
      continue
    }
    if (n.field && !allowed[n.field]) n.field = ''
    if (!n.op) n.op = '='
    if (n.conn !== 'OR') n.conn = 'AND'
    if (n.value == null) n.value = ''
  }
}

export function enabledCondCount(nodes) {
  let n = 0
  for (const it of (nodes || [])) {
    if (!it || it.enabled === false) continue
    if (it.kind === 'group') n += enabledCondCount(it.items || [])
    else if (it.field) n++
  }
  return n
}

/**
 * 条件树是否含 OR（后端 /api/query/build 的 where 仅支持 AND 列表）。
 * 含 OR 时前端按方言生成等价 SQL 并经 POST /api/query 校验 / 执行。
 */
export function hasActiveCondition(nodes) {
  for (const it of (nodes || [])) {
    if (!it || it.enabled === false) continue
    if (it.kind === 'group') {
      if (hasActiveCondition(it.items || [])) return true
    } else if (it.field) {
      return true
    }
  }
  return false
}

export function hasOrLogic(nodes) {
  let seen = false
  for (const it of (nodes || [])) {
    if (!it || it.enabled === false) continue
    const active = it.kind === 'group' ? hasActiveCondition(it.items) : !!it.field
    if (!active) continue
    if (seen && String(it.conn || 'AND').toUpperCase() === 'OR') return true
    seen = true
    if (it.kind === 'group' && hasOrLogic(it.items || [])) return true
  }
  return false
}

/** 把启用的条件按顺序展平为后端 where 数组（AND 列表） */
export function collectConditions(nodes, out) {
  out = out || []
  for (const it of (nodes || [])) {
    if (!it || it.enabled === false) continue
    if (it.kind === 'group') {
      collectConditions(it.items || [], out)
      continue
    }
    if (!it.field) continue
    out.push(condPayload(it))
  }
  return out
}

function condPayload(node) {
  const op = String(node.op || '=').toUpperCase()
  const cond = { column: 't.' + node.field, op: op }
  if (op === 'IS NULL' || op === 'IS NOT NULL') return cond
  if (op === 'IN' || op === 'NOT IN' || op === 'BETWEEN') {
    cond.values = splitValues(node.value).map(parseScalar)
    return cond
  }
  cond.value = parseScalar(node.value)
  return cond
}

/* ---------- 请求体 ---------- */
export function selectedColumnItems(st) {
  if (st.star) return []
  const out = []
  const cols = Array.isArray(st.cols) ? st.cols : []
  const state = st.colState || {}
  for (const c of cols) {
    const cs = state[c.name] || {}
    const agg = cs.agg || ''
    if (!cs.on && !agg) continue
    const item = { table: 't', column: c.name }
    if (agg) {
      item.function = agg
      item.alias = agg.toLowerCase() + '_' + c.name
    }
    out.push(item)
  }
  return out
}

export function buildPayload(st, connectionId, execute) {
  const cols = selectedColumnItems(st)
  const joins = []
  if (st.joinType) {
    const on = []
    if (st.joinLeft && st.joinRight) {
      on.push({
        left: 't.' + st.joinLeft,
        op: st.joinOp || '=',
        right: 'j.' + st.joinRight
      })
    }
    joins.push({
      type: st.joinType,
      table: { table: st.joinTable || '', alias: 'j' },
      on: on
    })
  }
  const where = collectConditions(st.where)
  const group = st.group ? ['t.' + st.group] : []
  const order = st.orderCol
    ? [{ column: 't.' + st.orderCol, dir: st.orderDir === 'DESC' ? 'DESC' : 'ASC' }]
    : []
  return {
    connection_id: connectionId,
    schema: st.schema || '',
    tables: [{ table: st.table || '', alias: 't' }],
    columns: cols,
    joins: joins,
    where: where,
    group_by: group,
    order_by: order,
    distinct: !!st.distinct,
    limit: nonNegInt(st.limit),
    offset: nonNegInt(st.offset),
    execute: !!execute
  }
}

/* ---------- 方言引用（与后端 MetadataProvider::quote_ident/quote_literal 对齐） ---------- */
export function quoteIdent(engine, id) {
  const s = txt(id)
  if (engine === 'mysql' || engine === 'mariadb') {
    return '`' + s.replace(/`/g, '``') + '`'
  }
  if (engine === 'sqlserver') {
    return '[' + s.replace(/\]/g, ']]') + ']'
  }
  return '"' + s.replace(/"/g, '""') + '"'
}

export function quoteLiteral(engine, value) {
  const s = txt(value)
  if (engine === 'mysql' || engine === 'mariadb') {
    let out = "'"
    for (const ch of s) {
      if (ch === "'") out += "\\'"
      else if (ch === '\\') out += '\\\\'
      else if (ch === '\n') out += '\\n'
      else if (ch === '\r') out += '\\r'
      else if (ch === '\0') out += '\\0'
      else out += ch
    }
    return out + "'"
  }
  if (engine === 'sqlserver') {
    return "N'" + s.replace(/'/g, "''") + "'"
  }
  return "'" + s.replace(/'/g, "''") + "'"
}

function literalSql(engine, value, allowNull) {
  if (value === null || value === undefined) {
    if (allowNull) return { sql: 'NULL' }
    return { error: 'NULL 只能用 IS NULL / IS NOT NULL' }
  }
  if (typeof value === 'number') {
    if (!isFinite(value)) return { error: '非法数字字面量: ' + String(value) }
    return { sql: String(value) }
  }
  if (typeof value === 'boolean') {
    if (engine === 'postgres' || engine === 'mysql' || engine === 'mariadb') {
      return { sql: value ? 'TRUE' : 'FALSE' }
    }
    return { sql: value ? '1' : '0' }
  }
  return { sql: quoteLiteral(engine, String(value)) }
}

function conditionSql(node, engine, q) {
  if (!node.field) return { sql: '' }
  const col = q('t') + '.' + q(node.field)
  const op = String(node.op || '=').toUpperCase()
  if (op === 'IS NULL' || op === 'IS NOT NULL') return { sql: col + ' ' + op }
  if (op === 'IN' || op === 'NOT IN') {
    const vals = splitValues(node.value).map(parseScalar)
    if (!vals.length) return { error: op + ' 需要非空 values' }
    const lits = []
    for (const v of vals) {
      const f = literalSql(engine, v, true)
      if (f.error) return f
      lits.push(f.sql)
    }
    return { sql: col + ' ' + op + ' (' + lits.join(', ') + ')' }
  }
  if (op === 'BETWEEN') {
    const vals = splitValues(node.value).map(parseScalar)
    if (vals.length !== 2) return { error: 'BETWEEN 需要两个值' }
    const a = literalSql(engine, vals[0], true)
    if (a.error) return a
    const b = literalSql(engine, vals[1], true)
    if (b.error) return b
    return { sql: col + ' BETWEEN ' + a.sql + ' AND ' + b.sql }
  }
  const allowed = ['=', '!=', '<>', '<', '<=', '>', '>=', 'LIKE', 'NOT LIKE']
  if (allowed.indexOf(op) < 0) return { error: '不支持的操作符: ' + (node.op || '') }
  const f = literalSql(engine, parseScalar(node.value), false)
  if (f.error) return f
  return { sql: col + ' ' + op + ' ' + f.sql }
}

function whereExpr(nodes, engine, q) {
  const parts = []
  for (const it of (nodes || [])) {
    if (!it || it.enabled === false) continue
    if (it.kind === 'group') {
      const inner = whereExpr(it.items || [], engine, q)
      if (inner.error) return inner
      if (!inner.sql) continue
      parts.push({ conn: it.conn, sql: '(' + inner.sql + ')' })
    } else {
      const one = conditionSql(it, engine, q)
      if (one.error) return one
      if (!one.sql) continue
      parts.push({ conn: it.conn, sql: one.sql })
    }
  }
  if (!parts.length) return { sql: '' }
  let out = parts[0].sql
  for (let i = 1; i < parts.length; i++) {
    const conn = String(parts[i].conn || 'AND').toUpperCase() === 'OR' ? 'OR' : 'AND'
    out += ' ' + conn + ' ' + parts[i].sql
  }
  return { sql: out }
}

function tableRef(q, schema, table, alias) {
  let o = ''
  if (schema) o += q(schema) + '.'
  o += q(table) + ' ' + q(alias)
  return o
}

/**
 * 本地实时 SQL 预览：规则逐项对齐 src/db/query_builder.cpp 的 build_query_sql。
 * 返回 { sql, error }；复杂条件（OR / 分组）由本地条件树求值，后端 /api/query/build 返回的 SQL 优先展示。
 */
export function buildLocalSql(st, engine) {
  const q = id => quoteIdent(engine, id)
  const fail = msg => ({ sql: '', error: msg })
  if (!st.table) return { sql: '', error: '' }

  const lim = nonNegInt(st.limit)
  const off = nonNegInt(st.offset)
  if (lim > 1000000 || off > 1000000) return fail('limit / offset 不能超过 1000000')
  if (off > 0 && lim === 0) return fail('offset > 0 时必须同时给出 limit')
  if (engine === 'sqlserver' && off > 0 && !st.orderCol) {
    return fail('SQL Server 的 OFFSET 分页需要 ORDER BY')
  }

  let joinSql = ''
  if (st.joinType) {
    const jt = String(st.joinType).toUpperCase()
    if (!st.joinTable) return fail('joins[0].table.table 不能为空')
    if (!st.joinLeft || !st.joinRight) return fail(jt + ' JOIN 需要 ON 条件')
    if (['INNER', 'LEFT', 'RIGHT', 'FULL', 'CROSS'].indexOf(jt) < 0) {
      return fail('不支持的 JOIN 类型: ' + st.joinType)
    }
    const jop = String(st.joinOp || '=').toUpperCase()
    if (['=', '!=', '<', '<=', '>', '>='].indexOf(jop) < 0) {
      return fail('JOIN ON 不支持的操作符: ' + st.joinOp)
    }
    const left = q('t') + '.' + q(st.joinLeft)
    const right = q('j') + '.' + q(st.joinRight)
    if (jt === 'INNER') joinSql += ' JOIN '
    else joinSql += ' ' + jt + ' JOIN '
    joinSql += tableRef(q, st.schema, st.joinTable, 'j') + ' ON ' + left + ' ' + jop + ' ' + right
  }

  const colItems = selectedColumnItems(st)
  let selSql = '*'
  if (colItems.length) {
    const parts = []
    for (const c of colItems) {
      let item
      if (c.function) {
        const fn = String(c.function).toUpperCase()
        if (['COUNT', 'SUM', 'AVG', 'MIN', 'MAX'].indexOf(fn) < 0) {
          return fail('未知聚合函数: ' + c.function + '（支持 COUNT/SUM/AVG/MIN/MAX）')
        }
        item = fn + '(' + q('t') + '.' + q(c.column) + ')'
      } else {
        item = q('t') + '.' + q(c.column)
      }
      if (c.alias) item += ' AS ' + q(c.alias)
      parts.push(item)
    }
    selSql = parts.join(', ')
  }

  let out = 'SELECT '
  if (st.distinct) out += 'DISTINCT '
  if (engine === 'sqlserver' && off === 0 && lim > 0) out += 'TOP (' + lim + ') '
  out += selSql + ' FROM ' + tableRef(q, st.schema, st.table, 't') + joinSql

  const w = whereExpr(st.where, engine, q)
  if (w.error) return fail(w.error)
  if (w.sql) out += ' WHERE ' + w.sql

  if (st.group) out += ' GROUP BY ' + q('t') + '.' + q(st.group)
  if (st.orderCol) {
    const dir = st.orderDir === 'DESC' ? 'DESC' : 'ASC'
    out += ' ORDER BY ' + q('t') + '.' + q(st.orderCol) + ' ' + dir
  }

  if (engine === 'sqlserver') {
    if (off > 0) {
      out += ' OFFSET ' + off + ' ROWS FETCH NEXT ' + lim + ' ROWS ONLY'
    }
  } else if (engine === 'oracle') {
    if (off > 0) {
      out += ' OFFSET ' + off + ' ROWS'
      if (lim > 0) out += ' FETCH NEXT ' + lim + ' ROWS ONLY'
    } else if (lim > 0) {
      out = 'SELECT * FROM (' + out + ') uv_qb WHERE ROWNUM <= ' + lim
    }
  } else {
    if (lim > 0) out += ' LIMIT ' + lim
    if (off > 0) out += ' OFFSET ' + off
  }

  return { sql: out, error: '' }
}

/* ---------- 执行结果 ---------- */
export function shapeResult(j) {
  j = j || {}
  const cols = Array.isArray(j.columns) ? j.columns : []
  const names = cols.map(c => (typeof c === 'string' ? c : txt(c && c.name)))
  const rows = Array.isArray(j.rows) ? j.rows : []
  const shown = rows.slice(0, RESULT_ROW_LIMIT)
  return {
    dialect: txt(j.dialect),
    columns: names,
    rows: shown,
    totalRows: rows.length,
    truncated: rows.length > shown.length || !!j.truncated,
    elapsed: (j.elapsed_ms == null) ? '' : String(j.elapsed_ms) + ' ms'
  }
}

export function cellDisplay(v) {
  if (v === null || v === undefined || v === '\\N') return { text: 'NULL', isNull: true }
  if (typeof v === 'object') return { text: JSON.stringify(v), isNull: false }
  return { text: String(v), isNull: false }
}

export function metaText(c) {
  const meta = []
  if (c && c.type) meta.push(txt(c.type))
  if (c && c.key) meta.push(txt(c.key))
  if (c && c.comment) meta.push(txt(c.comment))
  return meta.join(' · ')
}
