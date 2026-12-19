/**
 * PostgreSQL 设计表方言辅助：索引方法、默认值规范化、类型 / 自增判定、
 * ALTER TYPE 的 USING 需求判断。与后端 src/db/alter.cpp 的 PostgreSQL 分支对齐。
 */

/** 索引方法映射为 PostgreSQL CREATE INDEX 的 USING 名称 */
export function pgIndexMethodSQL(method) {
  const raw = String(method == null ? '' : method).trim().toLowerCase()
  if (!raw) return 'btree'
  if (raw === 'sp-gist' || raw === 'spgist' || raw === 'sp gist') return 'spgist'
  if (raw === 'btree' || raw === 'hash' || raw === 'gin' || raw === 'gist' || raw === 'brin') return raw
  return raw.replace(/[\s-]+/g, '')
}

/** 把后端目录 / 元数据里的索引方法规范成下拉选项里的写法（btree -> BTREE，gist -> GiST） */
export function pgCanonicalIndexMethod(method, options) {
  const raw = String(method == null ? '' : method).trim()
  if (!raw) return ''
  const list = Array.isArray(options) ? options : []
  const hit = list.find(x => String(x).toLowerCase() === raw.toLowerCase() ||
    pgIndexMethodSQL(x) === pgIndexMethodSQL(raw))
  if (hit) return String(hit)
  const map = { btree: 'BTREE', hash: 'HASH', gin: 'GIN', gist: 'GiST', brin: 'BRIN', spgist: 'SP-GiST', 'sp-gist': 'SP-GiST' }
  return map[pgIndexMethodSQL(raw)] || raw.toUpperCase()
}

/** 非 btree 方法需要应用后重建索引（后端 add_indexes 不支持指定 method） */
export function pgNeedsMethodRebuild(method) {
  return pgIndexMethodSQL(method) !== 'btree'
}

/** SERIAL / BIGSERIAL / SMALLSERIAL 类型判定 */
export function pgIsSerialType(type) {
  const s = String(type == null ? '' : type).trim().toLowerCase()
  return /^(smallserial|bigserial|serial)\b/.test(s)
}

/** 整数类型判定（GENERATED ... AS IDENTITY 只支持整数族） */
export function pgIsIntegerType(type) {
  const base = String(type == null ? '' : type).trim().toLowerCase()
    .replace(/\s*\(.*\)\s*$/, '')
    .replace(/^pg_catalog\./, '')
  return ['smallint', 'integer', 'int', 'int4', 'bigint', 'int8', 'serial', 'bigserial', 'smallserial'].includes(base)
}

/** PG 列自增语义：SERIAL/BIGSERIAL、identity、或 nextval(...) 默认值；
 *  GENERATED ALWAYS AS (...) STORED（extra = 'generated'）是生成列，不是自增。 */
export function pgIsAutoIncColumn(c) {
  if (!c) return false
  const type = String(c.column_type || c.data_type || c.type || '').toLowerCase()
  const extra = String(c.extra || '').toLowerCase()
  const dflt = String(c.default != null ? c.default : (c.def != null ? c.def : '')).toLowerCase()
  if (pgIsSerialType(type)) return true
  if (extra.includes('identity')) return true
  return /^nextval\s*\(/.test(dflt.trim())
}

/**
 * PostgreSQL 默认值规范化：
 * - nextval('...')、now()、带 ::type 强转、CURRENT_TIMESTAMP 等表达式保持原样；
 * - 数字、布尔、NULL 保持原样；
 * - 已带单引号的字面量保持原样；
 * - 其它裸字符串补单引号（'x'）。
 */
export function normalizePgDefault(v) {
  const s = String(v == null ? '' : v).trim()
  if (!s) return ''
  if (/^(NULL|TRUE|FALSE|CURRENT_TIMESTAMP(\(\d*\))?|CURRENT_DATE|CURRENT_TIME|LOCALTIME(\(\d*\))?|LOCALTIMESTAMP(\(\d*\))?|CURRENT_USER|SESSION_USER|CURRENT_SCHEMA|DEFAULT)$/i.test(s)) return s
  if (/^[-+]?(\d+(\.\d*)?|\.\d+)$/.test(s)) return s
  if (/^'(?:[^']|'')*'(?:\s*::[\s\S]+)?$/.test(s)) return s
  if (/^[A-Za-z_][A-Za-z0-9_.$]*\s*\([\s\S]*\)(?:\s*::[\s\S]+)?$/.test(s)) return s
  if (/^\([\s\S]*\)(?:\s*::[\s\S]+)?$/.test(s)) return s
  if (s.includes('::')) return s
  return "'" + s.replace(/'/g, "''") + "'"
}

/** 与后端 pg_widening_only 对齐：仅长度/精度放宽时可省略 USING */
export function pgWideningOnly(oldType, newType) {
  if (!newType) return true
  const parse = t => {
    const s = String(t == null ? '' : t).trim()
    const m = /^([^()]+?)\s*\((.*)\)$/.exec(s)
    if (!m) return null
    const base = m[1].trim().toUpperCase()
    const args = m[2].split(',')
    const a = Number(args[0])
    const b = args.length > 1 ? Number(args[1]) : -1
    if (!Number.isFinite(a) || !Number.isFinite(b)) return null
    return { base, a, b }
  }
  const o = parse(oldType), n = parse(newType)
  if (!o || !n) return false
  if (o.base !== n.base) return false
  if (o.a > n.a) return false
  if (o.b >= 0 && n.b >= 0 && o.b !== n.b) return false
  return true
}

export function pgNeedsUsing(oldType, newType) {
  if (!newType) return false
  return !pgWideningOnly(oldType, newType)
}
