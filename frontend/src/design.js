/**
 * 设计表方言工具：标识符引用、索引 DDL、字段变更 DDL、默认值、字段类型目录、
 * ALTER 计划构建。与效果参考页设计表逻辑对齐，并严格按后端 /api/alter/table
 * 的真实 plan 契约生成变更。
 */
import { reactive } from 'vue'
import { api } from './api'
import { normalizePgDefault, pgIndexMethodSQL, pgIsAutoIncColumn, pgIsSerialType, pgNeedsUsing } from './components/design/pg'
import { sqlserverIndexMethodSQL, sqlserverCommentSQL } from './components/design/sqlserver'

export const DESIGN_ENGINE_NAMES = { mysql: 'MySQL', mariadb: 'MariaDB', postgres: 'PostgreSQL', oracle: 'Oracle', sqlserver: 'SQL Server', sqlite: 'SQLite', mongo: 'MongoDB' }

export const DESIGN_INDEX_METHODS = {
  mysql: ['BTREE', 'HASH', 'FULLTEXT'],
  mariadb: ['BTREE', 'HASH', 'FULLTEXT'],
  postgres: ['BTREE', 'HASH', 'GIN', 'GiST', 'BRIN', 'SP-GiST'],
  oracle: ['BTREE', 'BITMAP'],
  sqlserver: ['NONCLUSTERED', 'CLUSTERED', 'COLUMNSTORE'],
  sqlite: ['BTREE'],
  mongo: ['ASC', 'DESC', 'HASHED', 'TEXT', '2DSPHERE']
}

export const DESIGN_INDEX_HINTS = {
  mysql: 'ALTER TABLE … ADD [UNIQUE] INDEX / DROP INDEX',
  mariadb: 'ALTER TABLE … ADD [UNIQUE] INDEX / DROP INDEX',
  postgres: 'CREATE [UNIQUE] INDEX … USING btree/hash/gin/gist；DROP INDEX',
  oracle: 'CREATE [UNIQUE|BITMAP] INDEX；DROP INDEX',
  sqlserver: 'CREATE [UNIQUE|CLUSTERED|NONCLUSTERED] INDEX；DROP INDEX … ON 表',
  sqlite: 'CREATE [UNIQUE] INDEX；DROP INDEX（不支持聚簇/类型）',
  mongo: 'createIndex({ 字段: 1|-1 }, { name, unique })；dropIndex(name)'
}

export const TYPE_BUILTIN = {
  mysql: { column_types: ['INT', 'BIGINT', 'SMALLINT', 'TINYINT', 'MEDIUMINT', 'DECIMAL(12,2)', 'DECIMAL(10,2)', 'FLOAT', 'DOUBLE', 'CHAR(12)', 'VARCHAR(32)', 'VARCHAR(64)', 'VARCHAR(128)', 'VARCHAR(255)', 'TEXT', 'MEDIUMTEXT', 'LONGTEXT', 'DATE', 'DATETIME', 'TIMESTAMP', 'TIME', 'YEAR', 'BOOLEAN', 'JSON', "ENUM('a','b')", "SET('a','b')", 'BINARY(16)', 'VARBINARY(255)', 'BLOB', 'BIT(1)'], index_types: ['BTREE', 'HASH', 'FULLTEXT'] },
  mariadb: { column_types: ['INT', 'BIGINT', 'SMALLINT', 'TINYINT', 'MEDIUMINT', 'DECIMAL(12,2)', 'DECIMAL(10,2)', 'FLOAT', 'DOUBLE', 'CHAR(12)', 'VARCHAR(32)', 'VARCHAR(64)', 'VARCHAR(128)', 'VARCHAR(255)', 'TEXT', 'MEDIUMTEXT', 'LONGTEXT', 'DATE', 'DATETIME', 'TIMESTAMP', 'TIME', 'YEAR', 'BOOLEAN', 'JSON', "ENUM('a','b')", "SET('a','b')", 'BINARY(16)', 'VARBINARY(255)', 'BLOB', 'BIT(1)'], index_types: ['BTREE', 'HASH', 'FULLTEXT'] },
  postgres: { column_types: ['SMALLINT', 'INTEGER', 'BIGINT', 'SERIAL', 'BIGSERIAL', 'NUMERIC(12,2)', 'REAL', 'DOUBLE PRECISION', 'CHAR(12)', 'VARCHAR(32)', 'VARCHAR(64)', 'VARCHAR(128)', 'VARCHAR(255)', 'TEXT', 'BOOLEAN', 'DATE', 'TIME', 'TIMESTAMP', 'TIMESTAMPTZ', 'UUID', 'JSON', 'JSONB', 'BYTEA', 'INET', 'CIDR'], index_types: ['BTREE', 'HASH', 'GIN', 'GiST', 'BRIN', 'SP-GiST'] },
  oracle: { column_types: ['NUMBER(10)', 'NUMBER(12,2)', 'FLOAT', 'BINARY_FLOAT', 'BINARY_DOUBLE', 'CHAR(12)', 'VARCHAR2(32)', 'VARCHAR2(64)', 'VARCHAR2(128)', 'VARCHAR2(255)', 'VARCHAR2(4000)', 'CLOB', 'NCLOB', 'BLOB', 'RAW(16)', 'DATE', 'TIMESTAMP', 'TIMESTAMP WITH TIME ZONE', 'INTERVAL DAY TO SECOND', 'ROWID'], index_types: ['BTREE', 'BITMAP'] },
  sqlserver: { column_types: ['BIT', 'TINYINT', 'SMALLINT', 'INT', 'BIGINT', 'DECIMAL(12,2)', 'NUMERIC(12,2)', 'MONEY', 'FLOAT', 'REAL', 'CHAR(12)', 'VARCHAR(32)', 'VARCHAR(64)', 'VARCHAR(128)', 'VARCHAR(255)', 'NVARCHAR(64)', 'NVARCHAR(128)', 'NVARCHAR(255)', 'NVARCHAR(MAX)', 'TEXT', 'NTEXT', 'DATE', 'TIME', 'DATETIME', 'DATETIME2', 'DATETIMEOFFSET', 'UNIQUEIDENTIFIER', 'VARBINARY(MAX)', 'XML'], index_types: ['NONCLUSTERED', 'CLUSTERED', 'COLUMNSTORE'] },
  sqlite: { column_types: ['INTEGER', 'BIGINT', 'SMALLINT', 'REAL', 'DOUBLE', 'NUMERIC', 'DECIMAL(12,2)', 'TEXT', 'VARCHAR(32)', 'VARCHAR(64)', 'VARCHAR(128)', 'VARCHAR(255)', 'CHAR(12)', 'BLOB', 'BOOLEAN', 'DATE', 'DATETIME', 'TIMESTAMP', 'JSON'], index_types: ['BTREE'] },
  mongo: { column_types: ['String', 'Int32', 'Int64', 'Double', 'Decimal128', 'Boolean', 'Date', 'ObjectId', 'Array', 'Object', 'Binary', 'Regex', 'Timestamp', 'Null'], index_types: ['ASC', 'DESC', 'HASHED', 'TEXT', '2DSPHERE'] }
}

export const typeCatalogCache = reactive({})

/** MySQL / MariaDB 类型目录补充项：后台 /api/meta/datatypes 当前未列出 SET */
const MY_TYPE_SUPPLEMENT = ["SET('a','b')"]

function supplementMyTypes(engine, list) {
  if (engine !== 'mysql' && engine !== 'mariadb') return list
  const out = list.slice()
  const seen = new Set(out.map(x => String(x).toLowerCase()))
  MY_TYPE_SUPPLEMENT.forEach(t => {
    if (!seen.has(t.toLowerCase())) { out.push(t); seen.add(t.toLowerCase()) }
  })
  return out
}

/** 后台类型目录：GET /api/meta/datatypes?engine=，失败回退内置表并标记 source */
export function typeCatalog(eng) {
  const e = normDesignEngine(eng)
  const builtin = TYPE_BUILTIN[e] || TYPE_BUILTIN.mysql
  if (!typeCatalogCache[e]) {
    typeCatalogCache[e] = {
      engine: e,
      column_types: supplementMyTypes(e, builtin.column_types.slice()),
      index_types: builtin.index_types.slice(),
      source: 'builtin', status: 'loading',
      endpoint: '/api/meta/datatypes?engine=' + encodeURIComponent(e)
    }
    const entry = typeCatalogCache[e]
    api(entry.endpoint).then(j => {
      const cols = j && (j.column_types || j.data_types || j.types)
      if (j && j.ok !== false && Array.isArray(cols) && cols.length) {
        entry.column_types = supplementMyTypes(e, cols.map(String))
        if (Array.isArray(j.index_types) && j.index_types.length) entry.index_types = j.index_types.map(String)
        entry.source = 'api'
      } else {
        entry.source = 'builtin'
      }
      entry.status = 'ready'
    }).catch(() => { entry.source = 'builtin'; entry.status = 'ready' })
  }
  return typeCatalogCache[e]
}

export function normDesignEngine(e) {
  let s = String(e || 'mysql').toLowerCase()
  if (s === 'mongodb') s = 'mongo'
  if (s === 'mssql') s = 'sqlserver'
  if (s === 'postgresql') s = 'postgres'
  if (!TYPE_BUILTIN[s]) s = 'mysql'
  return s
}

export function deepCopy(o) { return JSON.parse(JSON.stringify(o)) }

export function designQIdent(eng, name) {
  const n = String(name == null ? '' : name)
  if (eng === 'mysql' || eng === 'mariadb') return '`' + n.replace(/`/g, '``') + '`'
  if (eng === 'sqlserver') return '[' + n.replace(/]/g, ']]') + ']'
  if (eng === 'oracle') return '"' + n.replace(/"/g, '""').toUpperCase() + '"'
  return '"' + n.replace(/"/g, '""') + '"'
}

export function designQTable(eng, schema, table) {
  if (eng === 'sqlite') return designQIdent(eng, table)
  if (eng === 'mongo') {
    const base = schema ? 'db.getSiblingDB(' + JSON.stringify(schema) + ')' : 'db'
    return base + '.getCollection(' + JSON.stringify(table) + ')'
  }
  return designQIdent(eng, schema) + '.' + designQIdent(eng, table)
}

export function indexCreateSQL(eng, schema, table, idx) {
  const cols = idx.cols || []
  const m = String(idx.method || '').toUpperCase()
  const u = idx.unique ? 'UNIQUE ' : ''
  const colList = cols.map(c => designQIdent(eng, c)).join(', ')
  if (eng === 'mongo') {
    const dir = m === 'DESC' ? '-1' : m === 'HASHED' ? "'hashed'" : m === 'TEXT' ? "'text'" : m === '2DSPHERE' ? "'2dsphere'" : '1'
    const keyObj = cols.map(c => JSON.stringify(c) + ': ' + dir).join(', ')
    return designQTable(eng, schema, table) + '.createIndex({ ' + keyObj + ' }, { name: ' + JSON.stringify(idx.name) + (idx.unique ? ', unique: true' : '') + ' });'
  }
  if (eng === 'mysql' || eng === 'mariadb') {
    const kind = m === 'FULLTEXT' ? 'FULLTEXT ' : ''
    const using = (m && m !== 'FULLTEXT') ? (' USING ' + m) : ''
    return 'ALTER TABLE ' + designQTable(eng, schema, table) + ' ADD ' + u + kind + 'INDEX ' + designQIdent(eng, idx.name) + ' (' + colList + ')' + using + ';'
  }
  if (eng === 'postgres') {
    const us = ' USING ' + pgIndexMethodSQL(m)
    return 'CREATE ' + u + 'INDEX ' + designQIdent(eng, idx.name) + ' ON ' + designQTable(eng, schema, table) + us + ' (' + colList + ');'
  }
  if (eng === 'oracle') {
    const pre = m === 'BITMAP' ? 'BITMAP ' : ''
    return 'CREATE ' + u + pre + 'INDEX ' + designQIdent(eng, schema) + '.' + designQIdent(eng, idx.name) + ' ON ' + designQTable(eng, schema, table) + ' (' + colList + ');'
  }
  if (eng === 'sqlserver') {
    const mm = sqlserverIndexMethodSQL(m)
    return 'CREATE ' + u + mm + 'INDEX ' + designQIdent(eng, idx.name) + ' ON ' + designQTable(eng, schema, table) + ' (' + colList + ');'
  }
  return 'CREATE ' + u + 'INDEX ' + designQIdent(eng, idx.name) + ' ON ' + designQTable(eng, schema, table) + ' (' + colList + ');'
}

export function indexDropSQL(eng, schema, table, idx) {
  if (eng === 'mongo') return designQTable(eng, schema, table) + '.dropIndex(' + JSON.stringify(idx.name) + ');'
  if (eng === 'mysql' || eng === 'mariadb') return 'ALTER TABLE ' + designQTable(eng, schema, table) + ' DROP INDEX ' + designQIdent(eng, idx.name) + ';'
  if (eng === 'postgres' || eng === 'oracle') return 'DROP INDEX ' + designQIdent(eng, schema) + '.' + designQIdent(eng, idx.name) + ';'
  if (eng === 'sqlserver') return 'DROP INDEX ' + designQIdent(eng, idx.name) + ' ON ' + designQTable(eng, schema, table) + ';'
  return 'DROP INDEX ' + designQIdent(eng, idx.name) + ';'
}

export function designSqlStr(v) { return "'" + String(v == null ? '' : v).replace(/'/g, "''") + "'" }

/** 外键新增方言 SQL（MySQL/MariaDB: ON DELETE 在 ON UPDATE 之前） */
export function foreignKeyAddSQL(eng, schema, table, fk) {
  const T = designQTable(eng, schema, table)
  const q = n => designQIdent(eng, n)
  const ref = designQTable(eng, fk.ref_schema || schema, fk.ref_table)
  const cols = (fk.columns || []).map(q).join(', ')
  const refCols = (fk.ref_columns || []).map(q).join(', ')
  let sql = 'ALTER TABLE ' + T + ' ADD CONSTRAINT ' + q(fk.name) + ' FOREIGN KEY (' + cols + ') REFERENCES ' + ref + ' (' + refCols + ')'
  if (eng === 'mysql' || eng === 'mariadb') {
    if (fk.on_delete) sql += ' ON DELETE ' + fk.on_delete
    if (fk.on_update) sql += ' ON UPDATE ' + fk.on_update
  } else {
    if (fk.on_update) sql += ' ON UPDATE ' + fk.on_update
    if (fk.on_delete) sql += ' ON DELETE ' + fk.on_delete
  }
  return sql + ';'
}

export function foreignKeyDropSQL(eng, schema, table, name) {
  const T = designQTable(eng, schema, table)
  const q = designQIdent(eng, name)
  if (eng === 'mysql' || eng === 'mariadb') return 'ALTER TABLE ' + T + ' DROP FOREIGN KEY ' + q + ';'
  return 'ALTER TABLE ' + T + ' DROP CONSTRAINT ' + q + ';'
}

/** 拆分字段类型为 { base, len }：VARCHAR(255) -> VARCHAR / 255；ENUM('a','b') -> ENUM / 'a','b' */
export function splitColType(t) {
  const s = String(t == null ? '' : t).trim()
  const m = /^([^()]+?)\s*\((.*)\)\s*$/.exec(s)
  if (m) return { base: m[1].trim(), len: m[2].trim() }
  return { base: s, len: '' }
}
export function joinColType(base, len) {
  const b = String(base == null ? '' : base).trim()
  const l = String(len == null ? '' : len).trim()
  if (!b) return b
  if (!l) return b
  return b + '(' + l + ')'
}

/** MySQL 类型解析：提取 UNSIGNED / ZEROFILL 并把类型名转大写（引号内字面量保持原样） */
export function parseMyType(t) {
  const s = String(t == null ? '' : t).trim()
  let out = ''
  let buf = ''
  let inQuote = false
  let unsigned = false
  let zerofill = false
  const flush = () => {
    if (!buf) return
    const up = buf.toUpperCase()
    if (up === 'UNSIGNED') unsigned = true
    else if (up === 'ZEROFILL') zerofill = true
    else out += up
    buf = ''
  }
  for (let i = 0; i < s.length; i++) {
    const ch = s[i]
    if (inQuote) {
      out += ch
      if (ch === "'") {
        if (s[i + 1] === "'") { out += "'"; i++ } else inQuote = false
      }
      continue
    }
    if (ch === "'") { flush(); inQuote = true; out += ch; continue }
    if (/[A-Za-z0-9_]/.test(ch)) { buf += ch; continue }
    flush()
    if (/\s/.test(ch)) {
      const last = out.slice(-1)
      if (out && !/\s$/.test(out) && last !== '(' && last !== ',') out += ' '
      continue
    }
    if (ch === '(') { out = out.replace(/\s+$/, '') + '('; continue }
    if (ch === ',') { out = out.replace(/\s+$/, '') + ','; continue }
    if (ch === ')') { out = out.replace(/\s+$/, '') + ')'; continue }
    out += ch
  }
  flush()
  return { type: out.trim(), unsigned, zerofill }
}

export function upperMyType(t) { return parseMyType(t).type }

export function formatMyType(type, unsigned, zerofill) {
  const p = parseMyType(type)
  let s = p.type
  if (unsigned || p.unsigned) s += ' UNSIGNED'
  if (zerofill || p.zerofill) s += ' ZEROFILL'
  return s
}

/** MySQL 默认值规范化：关键字/表达式/数字/已加引号保持，裸字符串补单引号 */
export function normalizeMyDefault(v) {
  const s = String(v == null ? '' : v).trim()
  if (!s) return ''
  if (/^(NULL|CURRENT_TIMESTAMP(\(\d*\))?|CURRENT_DATE|CURRENT_TIME|LOCALTIME(\(\d*\))?|LOCALTIMESTAMP(\(\d*\))?|TRUE|FALSE)$/i.test(s)) return s.toUpperCase()
  if (/^'(?:[^']|'')*'$/.test(s)) return s
  if (/^[-+]?\d+(\.\d+)?$/.test(s)) return s
  if (/^[A-Za-z_][A-Za-z0-9_]*\s*\([\s\S]*\)$/.test(s)) return s
  if (/^\([\s\S]*\)$/.test(s)) return s
  return "'" + s.replace(/'/g, "''") + "'"
}

export function colTypeFor(eng, t) {
  let s = String(t == null ? '' : t).trim()
  if (eng === 'oracle') s = s.replace(/^VARCHAR\b/i, 'VARCHAR2').toUpperCase()
  if (eng === 'sqlserver') s = s.toUpperCase()
  return s
}

export function colNorm(eng, c) {
  const c0 = c || {}
  let def = String(c0.def == null ? '' : c0.def).trim()
  let autoInc = !!c0.autoInc
  if (!autoInc && /^AUTO_INCREMENT$/i.test(def)) { autoInc = true; def = '' }
  if (eng === 'mysql' || eng === 'mariadb') {
    const parsed = parseMyType(colTypeFor(eng, c0.type))
    const unsigned = !!(c0.unsigned || parsed.unsigned)
    const zerofill = !!(c0.zerofill || parsed.zerofill)
    if (!autoInc) def = normalizeMyDefault(def)
    return {
      name: String(c0.name || '').trim(),
      type: parsed.type,
      notNull: !!c0.notNull,
      def,
      comment: String(c0.comment || '').trim(),
      pk: !!c0.pk,
      autoInc,
      unsigned,
      zerofill,
      charset: String(c0.charset || '').trim(),
      collation: String(c0.collation || '').trim()
    }
  }
  if (eng === 'postgres') {
    const type = colTypeFor(eng, c0.type)
    if (!autoInc && pgIsAutoIncColumn({ ...c0, type, def })) autoInc = true
    if (!autoInc) def = normalizePgDefault(def)
    return {
      name: String(c0.name || '').trim(),
      type,
      notNull: !!c0.notNull,
      def,
      comment: String(c0.comment || '').trim(),
      pk: !!c0.pk,
      autoInc,
      charset: String(c0.charset || '').trim(),
      collation: String(c0.collation || '').trim()
    }
  }
  if (eng === 'oracle' && /^NULL$/i.test(def)) def = ''
  if (/AUTO_INCREMENT/i.test(def) && eng !== 'mysql' && eng !== 'mariadb') autoInc = true
  return {
    name: String(c0.name || '').trim(),
    type: colTypeFor(eng, c0.type),
    notNull: !!c0.notNull,
    def,
    comment: String(c0.comment || '').trim(),
    pk: !!c0.pk,
    autoInc,
    charset: String(c0.charset || '').trim(),
    collation: String(c0.collation || '').trim()
  }
}

export function colDefParts(eng, c) {
  const parts = []
  if (c.notNull && !c.autoInc) parts.push('NOT NULL')
  if (c.def && !c.autoInc) parts.push('DEFAULT ' + c.def)
  if (eng === 'mysql' || eng === 'mariadb') {
    if (c.autoInc) parts.push('AUTO_INCREMENT')
    if (c.comment) parts.push('COMMENT ' + designSqlStr(c.comment))
  }
  return parts.join(' ')
}

/** 字段类型 + MySQL 字符集/排序规则/UNSIGNED/ZEROFILL（仅 mysql/mariadb 输出） */
export function colEffectiveType(eng, c) {
  const n = colNorm(eng, c)
  let t = n.type
  if (eng === 'mysql' || eng === 'mariadb') {
    if (n.unsigned) t += ' UNSIGNED'
    if (n.zerofill) t += ' ZEROFILL'
    if (n.charset) t += ' CHARACTER SET ' + n.charset
    if (n.collation) t += ' COLLATE ' + n.collation
  }
  return t
}

/** 字段变更方言预览 SQL（与参考页 columnDiffSQL 对齐；opts.renames 仅用于 MySQL 重命名列） */
export function columnDiffSQL(eng, schema, table, oldCols, newCols, opts) {
  const oldN = oldCols.map(c => colNorm(eng, c))
  const newN = newCols.map(c => colNorm(eng, c))
  const oldMap = {}, newMap = {}
  oldN.forEach(c => { oldMap[c.name] = c })
  newN.forEach(c => { newMap[c.name] = c })
  const T = designQTable(eng, schema, table)
  if (eng === 'mongo') {
    const lines = []
    oldN.forEach(o => { if (!newMap[o.name]) lines.push(designQTable(eng, schema, table) + '.updateMany({}, { $unset: { ' + JSON.stringify(o.name) + ': "" } });') })
    newN.forEach(n => {
      if (!oldMap[n.name]) lines.push(designQTable(eng, schema, table) + '.updateMany({}, { $set: { ' + JSON.stringify(n.name) + ': null } }); // 新增字段')
    })
    return lines.join('\n')
  }
  if (eng === 'mysql' || eng === 'mariadb') {
    const renames = (opts && opts.renames) || {}
    const renamedTo = {}
    Object.keys(renames).forEach(o => { const nn = renames[o]; if (nn && nn !== o) renamedTo[nn] = o })
    const clauses = []
    oldN.forEach(o => {
      if (!newMap[o.name]) {
        const nn = renames[o.name]
        if (nn && newMap[nn]) return
        clauses.push('DROP COLUMN ' + designQIdent(eng, o.name))
      }
    })
    newN.forEach(n => {
      const from = renamedTo[n.name]
      if (from && oldMap[from]) {
        const defstr = colDefParts(eng, n)
        clauses.push('CHANGE COLUMN ' + designQIdent(eng, from) + ' ' + designQIdent(eng, n.name) + ' ' + colEffectiveType(eng, n) + (defstr ? ' ' + defstr : ''))
        return
      }
      const o = oldMap[n.name]
      const defstr = colDefParts(eng, n)
      if (o) {
        if (JSON.stringify(o) !== JSON.stringify(n)) clauses.push('MODIFY COLUMN ' + designQIdent(eng, n.name) + ' ' + colEffectiveType(eng, n) + (defstr ? ' ' + defstr : ''))
      } else {
        clauses.push('ADD COLUMN ' + designQIdent(eng, n.name) + ' ' + colEffectiveType(eng, n) + (defstr ? ' ' + defstr : ''))
      }
    })
    if (!clauses.length) return ''
    return 'ALTER TABLE ' + T + '\n  ' + clauses.join(',\n  ') + ';'
  }
  if (eng === 'postgres') {
    const out = []
    const qn = n => designQIdent(eng, n)
    oldN.forEach(o => { if (!newMap[o.name]) out.push('ALTER TABLE ' + T + ' DROP COLUMN ' + qn(o.name) + ';') })
    newN.forEach(n => {
      const o = oldMap[n.name]
      if (o) {
        if (o.type !== n.type) {
          let sql = 'ALTER TABLE ' + T + ' ALTER COLUMN ' + qn(n.name) + ' TYPE ' + n.type
          if (pgNeedsUsing(o.type, n.type)) sql += ' USING ' + qn(n.name) + '::' + n.type
          out.push(sql + ';')
        }
        if (o.notNull !== n.notNull) out.push('ALTER TABLE ' + T + ' ALTER COLUMN ' + qn(n.name) + (n.notNull ? ' SET NOT NULL;' : ' DROP NOT NULL;'))
        if (o.def !== n.def) out.push('ALTER TABLE ' + T + ' ALTER COLUMN ' + qn(n.name) + (n.def ? ' SET DEFAULT ' + n.def + ';' : ' DROP DEFAULT;'))
        if (o.comment !== n.comment) out.push('COMMENT ON COLUMN ' + T + '.' + qn(n.name) + ' IS ' + (n.comment ? designSqlStr(n.comment) : 'NULL') + ';')
      } else {
        const parts = [n.type]
        if (n.autoInc && !pgIsSerialType(n.type)) parts.push('GENERATED BY DEFAULT AS IDENTITY')
        if (n.notNull) parts.push('NOT NULL')
        if (n.def && !n.autoInc) parts.push('DEFAULT ' + n.def)
        out.push('ALTER TABLE ' + T + ' ADD COLUMN ' + qn(n.name) + ' ' + parts.join(' ') + ';')
        if (n.comment) out.push('COMMENT ON COLUMN ' + T + '.' + qn(n.name) + ' IS ' + designSqlStr(n.comment) + ';')
      }
    })
    return out.join('\n')
  }
  if (eng === 'oracle') {
    const out2 = []
    const qn = n => designQIdent(eng, n)
    const commentSql = (name, cmt) => 'COMMENT ON COLUMN ' + T + '.' + qn(name) + ' IS ' + designSqlStr(cmt) + ';'
    oldN.forEach(o => { if (!newMap[o.name]) out2.push('ALTER TABLE ' + T + ' DROP COLUMN ' + qn(o.name) + ';') })
    newN.forEach(n => {
      const o = oldMap[n.name]
      if (o) {
        const typeChanged = o.type !== n.type
        const nullChanged = o.notNull !== n.notNull
        const defChanged = o.def !== n.def
        if (typeChanged || nullChanged || (defChanged && n.def)) {
          const parts = [qn(n.name), n.type]
          if (defChanged && n.def) parts.push('DEFAULT ' + n.def)
          // Oracle 对「已是 NOT NULL 再写 NOT NULL」报 ORA-01442；只在可空性真的变化时追加
          if (nullChanged) parts.push(n.notNull ? 'NOT NULL' : 'NULL')
          out2.push('ALTER TABLE ' + T + ' MODIFY (' + parts.join(' ') + ');')
        }
        if (defChanged && !n.def) {
          out2.push('ALTER TABLE ' + T + ' MODIFY (' + qn(n.name) + ' ' + n.type + ' DEFAULT NULL);')
        }
        if (o.comment !== n.comment) out2.push(commentSql(n.name, n.comment))
      } else {
        const parts = [qn(n.name), n.type]
        if (n.def) parts.push('DEFAULT ' + n.def)
        if (n.notNull) parts.push('NOT NULL')
        out2.push('ALTER TABLE ' + T + ' ADD (' + parts.join(' ') + ');')
        if (n.comment) out2.push(commentSql(n.name, n.comment))
      }
    })
    return out2.join('\n')
  }
  if (eng === 'sqlserver') {
    const out3 = []
    const qn = n => designQIdent(eng, n)
    oldN.forEach(o => { if (!newMap[o.name]) out3.push('ALTER TABLE ' + T + ' DROP COLUMN ' + qn(o.name) + ';') })
    newN.forEach(n => {
      const o = oldMap[n.name]
      if (o) {
        if (o.type !== n.type || o.notNull !== n.notNull) out3.push('ALTER TABLE ' + T + ' ALTER COLUMN ' + qn(n.name) + ' ' + n.type + ' ' + (n.notNull ? 'NOT NULL' : 'NULL') + ';')
        if (o.def !== n.def) out3.push('-- 默认值变更：' + qn(n.name) + (n.def ? ' DEFAULT ' + n.def : ' DROP DEFAULT') + '（后端 /api/alter/table 不支持通过 ALTER COLUMN 修改默认值，需要 DROP/ADD CONSTRAINT）')
        if (o.comment !== n.comment) {
          const cs = sqlserverCommentSQL(schema, table, n.name, n.comment, !!o.comment)
          if (cs) out3.push(cs)
        }
      } else {
        const parts3 = [n.type, n.notNull ? 'NOT NULL' : 'NULL']
        if (n.def) parts3.push('DEFAULT ' + n.def)
        out3.push('ALTER TABLE ' + T + ' ADD ' + qn(n.name) + ' ' + parts3.join(' ') + ';')
        if (n.comment) {
          const cs = sqlserverCommentSQL(schema, table, n.name, n.comment, false)
          if (cs) out3.push(cs)
        }
      }
    })
    return out3.join('\n')
  }
  const out4 = []
  oldN.forEach(o => { if (!newMap[o.name]) out4.push('-- SQLite 删除字段 ' + designQIdent(eng, o.name) + ' 需要重建表（新建表 → 拷贝数据 → 替换）') })
  newN.forEach(n => {
    const o = oldMap[n.name]
    if (o) {
      if (JSON.stringify(o) !== JSON.stringify(n)) out4.push('-- SQLite 修改字段 ' + n.name + ' 的类型/可空/默认值/注释需重建表（新建表 → 拷贝数据 → 替换）')
    } else {
      const parts4 = [n.type]
      if (n.notNull) parts4.push('NOT NULL')
      if (n.def) parts4.push('DEFAULT ' + n.def)
      out4.push('ALTER TABLE ' + T + ' ADD COLUMN ' + designQIdent(eng, n.name) + ' ' + parts4.join(' ') + ';')
    }
  })
  return out4.join('\n')
}

export function idxEqual(a, b) {
  return !!(a && b) && a.name === b.name && !!a.unique === !!b.unique &&
    String(a.method || '').toLowerCase() === String(b.method || '').toLowerCase() &&
    (a.cols || []).join('\u0001') === (b.cols || []).join('\u0001')
}

export function fkEqual(a, b) {
  if (!a || !b) return false
  const norm = x => ({
    name: String(x.name || '').trim(),
    columns: (x.columns || []).map(String),
    ref_schema: String(x.ref_schema || '').trim(),
    ref_table: String(x.ref_table || '').trim(),
    ref_columns: (x.ref_columns || []).map(String),
    on_update: String(x.on_update || '').toUpperCase().trim(),
    on_delete: String(x.on_delete || '').toUpperCase().trim()
  })
  return JSON.stringify(norm(a)) === JSON.stringify(norm(b))
}

export function designStateKey(eng, schema, table) { return eng + '|' + schema + '|' + table }

/** 列设计状态：{ initial, current }，按 eng|schema|table 缓存 */
export const colsStore = reactive({})
/** 索引设计状态：{ initial, current } */
export const idxStore = reactive({})
/** 外键设计状态：{ initial, current } */
export const fkStore = reactive({})
/** 每个表的附加设计元数据：主键约束名、初始 DDL 等 */
export const designMeta = reactive({})

export function ensureColsState(key, initCols) {
  if (!colsStore[key]) colsStore[key] = { initial: deepCopy(initCols), current: deepCopy(initCols) }
  return colsStore[key]
}
export function ensureIdxState(key, initIdx) {
  if (!idxStore[key]) idxStore[key] = { initial: deepCopy(initIdx), current: deepCopy(initIdx) }
  return idxStore[key]
}
export function ensureFkState(key, initFks) {
  if (!fkStore[key]) fkStore[key] = { initial: deepCopy(initFks), current: deepCopy(initFks) }
  return fkStore[key]
}
export function resetDesignStates(key, cols, idxs, fks) {
  colsStore[key] = { initial: deepCopy(cols), current: deepCopy(cols) }
  idxStore[key] = { initial: deepCopy(idxs), current: deepCopy(idxs) }
  fkStore[key] = { initial: deepCopy(fks || []), current: deepCopy(fks || []) }
}

/** 按真实 /api/alter/table 的 plan 契约构建变更计划。
 *  renames: { 旧列名: 新列名 } 由组件记录，先通过 RENAME COLUMN 执行，
 *  计划里的初始结构按改名后的名字对齐，从而不把改名当成删列+加列。
 */
export function buildAlterPlan(eng, schema, table, initCols, curCols, initIdx, curIdx, initFks, curFks, opts) {
  opts = opts || {}
  const renames = opts.renames || {}
  const primaryName = opts.primaryName || ''
  const mapName = n => (Object.prototype.hasOwnProperty.call(renames, n) ? renames[n] : n)
  const normCols = list => (list || []).map(c => colNorm(eng, c))
  let oldCols = normCols(initCols)
  const newCols = normCols(curCols)
  // 初始列改名映射
  oldCols.forEach(c => { if (Object.prototype.hasOwnProperty.call(renames, c.name)) c.name = renames[c.name] })
  const oldColMap = {}, newColMap = {}
  oldCols.forEach(c => { oldColMap[c.name] = c })
  newCols.forEach(c => { newColMap[c.name] = c })

  const plan = {
    add_columns: [], drop_columns: [], modify_columns: [],
    add_indexes: [], drop_indexes: [],
    add_foreign_keys: [], drop_foreign_keys: [],
    add_constraints: [], drop_constraints: [], column_comments: []
  }
  const newComments = []
  const postSql = []
  const errors = []

  // 字段删除 / 修改 / 新增
  oldCols.forEach(o => { if (!newColMap[o.name]) plan.drop_columns.push(o.name) })
  newCols.forEach(n => {
    const o = oldColMap[n.name]
    if (!o) {
      const item = { name: n.name, type: colEffectiveType(eng, n), nullable: !n.notNull }
      if (eng === 'postgres') {
        if (n.autoInc && !pgIsSerialType(n.type)) item.auto_increment = true
        else if (n.def) item.default = n.def
      } else if (n.autoInc) item.auto_increment = true
      else if (n.def) item.default = n.def
      plan.add_columns.push(item)
      if (n.comment) newComments.push({ name: n.name, comment: n.comment })
      return
    }
    let typeChanged = o.type !== n.type || o.charset !== n.charset || o.collation !== n.collation ||
      !!o.unsigned !== !!n.unsigned || !!o.zerofill !== !!n.zerofill
    if (eng === 'postgres') {
      if (o.collation !== n.collation) errors.push('字段 ' + n.name + ' 的排序规则无法通过 /api/alter/table 修改')
      typeChanged = o.type !== n.type || o.charset !== n.charset
    }
    const nullChanged = o.notNull !== n.notNull
    const defChanged = o.def !== n.def
    if (n.autoInc !== o.autoInc) {
      // 后端 /api/alter/table 的 modify_columns 不支持切换 AUTO_INCREMENT；只在用户改动时报错提示
      errors.push('字段 ' + n.name + ' 的自增属性无法通过 ALTER 接口修改（仅支持新增字段时设置自增）')
    }
    const defClear = defChanged && !n.def
    if (eng === 'oracle' && defClear) {
      // Oracle 后端 MODIFY 不会清除默认值（空 default 被忽略）；应用后通过真实查询 MODIFY ... DEFAULT NULL
      postSql.push('ALTER TABLE ' + designQTable(eng, schema, table) + ' MODIFY (' +
        designQIdent(eng, n.name) + ' ' + colEffectiveType(eng, n) + ' DEFAULT NULL);')
    }
    if (typeChanged || nullChanged || (defChanged && !(eng === 'oracle' && defClear))) {
      if (eng === 'postgres') {
        // PostgreSQL 只下发改动的属性，避免后端生成无意义的 TYPE / SET NOT NULL / DROP NOT NULL
        const item = { name: n.name }
        if (typeChanged) item.type = colEffectiveType(eng, n)
        if (nullChanged) item.nullable = !n.notNull
        if (defChanged) item.default = n.def || ''
        plan.modify_columns.push(item)
      } else {
        const item = { name: n.name, type: colEffectiveType(eng, n), nullable: !n.notNull }
        if (defChanged && !(eng === 'oracle' && defClear)) item.default = n.def || ''
        plan.modify_columns.push(item)
      }
    }
    if (o.comment !== n.comment) newComments.push({ name: n.name, comment: n.comment })
  })

  // 主键变更：初始列 pk 集合 vs 当前列 pk 集合（按当前列顺序）
  const oldPk = oldCols.filter(c => c.pk).map(c => c.name)
  const newPk = newCols.filter(c => c.pk).map(c => c.name)
  const pkChanged = oldPk.join('\u0001') !== newPk.join('\u0001')
  if (pkChanged) {
    if (oldPk.length) {
      const dropName = primaryName || (eng === 'postgres' ? (table + '_pkey') : (eng === 'oracle' ? (String(table).toUpperCase() + '_PK') : 'PRIMARY'))
      plan.drop_constraints.push(dropName)
    }
    if (newPk.length) {
      // 后端 add_constraints 校验会把当前索引/外键名都视为已占用（即使同一 plan 里先 drop），
      // 因此替换主键时给新主键约束使用一个不冲突的内部名称；MySQL 忽略该名称，其它方言会保留它。
      let addName
      if (eng === 'mysql' || eng === 'mariadb') {
        addName = oldPk.length ? 'PRIMARY__uvcat_new' : 'PRIMARY'
      } else {
        const base = eng === 'oracle'
          ? String(primaryName || (String(table).toUpperCase() + '_PK')).toUpperCase()
          : (primaryName || (table + '_pkey'))
        addName = oldPk.length ? (base + '_uvcat_new') : base
      }
      plan.add_constraints.push({ kind: 'primary_key', name: addName, columns: newPk })
    }
  }

  // 索引变更（不含主键）
  const convIdx = (list, map) => (list || []).filter(x => !x.primary).map(x => ({
    name: x.name, cols: (x.cols || []).map(c => map ? mapName(c) : c),
    unique: !!x.unique, method: x.method || ''
  }))
  const oldIdx = convIdx(initIdx, true), newIdx = convIdx(curIdx, false)
  const oldIdxMap = {}, newIdxMap = {}
  oldIdx.forEach(x => { oldIdxMap[x.name] = x })
  newIdx.forEach(x => { newIdxMap[x.name] = x })
  const indexItem = x => {
    const item = {
      name: eng === 'oracle' ? String(x.name).toUpperCase() : x.name,
      columns: x.cols, unique: !!x.unique
    }
    if (eng === 'postgres' || eng === 'oracle' || eng === 'sqlserver') item.method = x.method || ''
    return item
  }
  oldIdx.forEach(o => {
    const now = newIdxMap[o.name]
    if (!now) plan.drop_indexes.push(o.name)
    else if (!idxEqual(o, now)) {
      plan.drop_indexes.push(o.name)
      plan.add_indexes.push(indexItem(now))
    }
  })
  newIdx.forEach(n => {
    if (!oldIdxMap[n.name]) {
      plan.add_indexes.push(indexItem(n))
    }
  })

  // 外键变更
  const normFks = list => (list || []).map(f => ({
    name: String(f.name || ''), columns: (f.columns || []).map(c => mapName(c)),
    ref_schema: f.ref_schema || '', ref_table: f.ref_table || '', ref_columns: f.ref_columns || [],
    on_update: String(f.on_update || '').toUpperCase().trim(), on_delete: String(f.on_delete || '').toUpperCase().trim()
  }))
  const oldFks = normFks(initFks), newFks = (curFks || []).map(f => ({
    name: String(f.name || ''), columns: (f.columns || []).slice(),
    ref_schema: f.ref_schema || '', ref_table: f.ref_table || '', ref_columns: (f.ref_columns || []).slice(),
    on_update: String(f.on_update || '').toUpperCase().trim(), on_delete: String(f.on_delete || '').toUpperCase().trim()
  }))
  const oldFkMap = {}, newFkMap = {}
  oldFks.forEach(f => { oldFkMap[f.name] = f })
  newFks.forEach(f => { newFkMap[f.name] = f })
  oldFks.forEach(o => {
    const now = newFkMap[o.name]
    if (!now) plan.drop_foreign_keys.push(o.name)
    else if (!fkEqual(o, now)) {
      plan.drop_foreign_keys.push(o.name)
      plan.add_foreign_keys.push({
        name: now.name, columns: now.columns, ref_schema: now.ref_schema,
        ref_table: now.ref_table, ref_columns: now.ref_columns,
        on_update: now.on_update, on_delete: now.on_delete
      })
    }
  })
  newFks.forEach(n => {
    if (!oldFkMap[n.name]) plan.add_foreign_keys.push({
      name: n.name, columns: n.columns, ref_schema: n.ref_schema,
      ref_table: n.ref_table, ref_columns: n.ref_columns,
      on_update: n.on_update, on_delete: n.on_delete
    })
  })

  // 清理空数组键，保持请求体简洁
  const out = {}
  Object.keys(plan).forEach(k => { if (plan[k].length) out[k] = plan[k] })

  // 重命名 SQL（后端 ALTER plan 不支持列重命名，通过 /api/query 先执行）
  const renameSql = []
  Object.keys(renames).forEach(oldName => {
    const nn = renames[oldName]
    if (!nn || nn === oldName) return
    const T = designQTable(eng, schema, table)
    if (eng === 'sqlserver') {
      const qual = designQIdent(eng, schema || 'dbo') + '.' + designQIdent(eng, table) + '.' + designQIdent(eng, oldName)
      renameSql.push('EXEC sp_rename N' + designSqlStr(qual) + ', N' + designSqlStr(nn) + ", N'COLUMN';")
    } else if (eng === 'mysql' || eng === 'mariadb' || eng === 'postgres' || eng === 'oracle' || eng === 'sqlite') {
      renameSql.push('ALTER TABLE ' + T + ' RENAME COLUMN ' + designQIdent(eng, oldName) + ' TO ' + designQIdent(eng, nn) + ';')
    }
  })

  const planCount = Object.keys(out).reduce((n, k) => n + out[k].length, 0)
  return { plan: out, renameSql, newComments, postSql, errors, count: planCount + renameSql.length + newComments.length + postSql.length }
}

export function isAutoValue(v) {
  return /^(CURRENT_TIMESTAMP(\(\d*\))?|CURRENT_DATE|CURRENT_TIME|NULL)$/i.test(String(v || '').trim())
}
