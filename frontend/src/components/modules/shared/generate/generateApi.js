/**
 * 通用「数据生成」模块的真实后端封装与纯函数（按 src/server.cpp 契约，无 mock）。
 *
 * 后端接口：
 *   GET  /api/meta/schemas?connection_id=<id>
 *   GET  /api/meta/tables?connection_id=<id>&schema=<schema>
 *   GET  /api/meta/columns?connection_id=<id>&schema=<schema>&table=<table>
 *   POST /api/generate/table
 *        { connection_id, schema, table, rows, seed, batch_size, sample_limit,
 *          truncate, use_transaction, continue_on_error, dry_run,
 *          columns:[{ name, generator, unique, null_percent, ...生成器参数 }] }
 *   返回 { ok, schema, table, dry_run, elapsed_ms, rows_requested,
 *          rows_inserted, columns, column_names, errors:[], sample:[{...}],
 *          error?, code? }
 *   GET  /api/profiles?kind=generate
 *   POST /api/profiles { kind:"generate", name, spec }
 *   POST /api/profiles/delete { kind:"generate", name }
 */
import { rawFetch, enc } from '../../../../api'

export const SQL_KINDS = ['mysql', 'mariadb', 'postgres', 'postgresql', 'oracle', 'sqlserver', 'mssql', 'sqlite']

export const TYPE_NAME = {
  mysql: 'MySQL',
  mariadb: 'MariaDB',
  postgres: 'PostgreSQL',
  postgresql: 'PostgreSQL',
  oracle: 'Oracle',
  sqlserver: 'SQL Server',
  mssql: 'SQL Server',
  sqlite: 'SQLite',
  redis: 'Redis',
  mongo: 'MongoDB',
  mongodb: 'MongoDB'
}

export const GENS = [
  'sequence', 'number', 'decimal', 'string', 'uuid', 'name', 'full_name',
  'first_name', 'last_name', 'email', 'phone', 'city', 'country', 'company',
  'date', 'time', 'datetime', 'boolean', 'enum', 'ip', 'mac', 'credit_card',
  'constant'
]

export const PARAM_HINT = '参数示例（JSON 对象）：sequence {"start":1,"step":1}；number {"min":0,"max":100}；decimal {"min":0,"max":1000,"decimals":2}；string {"length":8,"charset":"alnum"}（charset: alpha|alnum|digits|hex|lower|ascii）；uuid {}；name / full_name / first_name / last_name / email / phone / city / country / company / ip / mac / credit_card {}；date / time / datetime {"start_date":"2020-01-01","end_date":"2025-12-31"}；boolean {"style":"bool"}（style: int|bool）；enum {"values":["a","b"]}；constant {"value":"x"}。通用参数：null_percent（0..100，主键不可 >0）、unique（bool）、case_convert（""/lower/upper/proper）。'

export const PROFILE_KIND = 'generate'
export const PROFILE_SPEC_KEYS = ['name', 'generator', 'unique', 'null_percent']

export function txt(v) {
  return v == null ? '' : String(v)
}

export function normalizeEngine(c) {
  let e = String((c && c.db) || '').toLowerCase()
  if (e === 'mongodb') e = 'mongo'
  if (e === 'mssql') e = 'sqlserver'
  if (e === 'postgresql') e = 'postgres'
  return e || 'mysql'
}

export function engineOf(c) {
  return normalizeEngine(c)
}

export function isSqlConn(c) {
  return !!c && SQL_KINDS.indexOf(normalizeEngine(c)) >= 0
}

export function connLabel(c) {
  const eng = normalizeEngine(c)
  return txt(c && (c.name || c.id)) + ' · ' + (TYPE_NAME[eng] || eng)
}

export function schemaNames(list) {
  const out = []
  ;(list || []).forEach(s => {
    const n = (s && typeof s === 'object') ? txt(s.name || s.schema || s.database) : txt(s)
    if (n) out.push(n)
  })
  return out
}

export function tableNames(list) {
  const out = []
  ;(list || []).forEach(s => {
    const n = (s && typeof s === 'object')
      ? txt(s.name || s.table || s.view || s.object_name || s.collection)
      : txt(s)
    if (n) out.push(n)
  })
  return out
}

export function defaultSchema(conn, schemas, treeCurDb) {
  const names = schemaNames(schemas)
  if (!names.length) return ''
  try {
    if (treeCurDb && treeCurDb.connId === conn.id && treeCurDb.name &&
        names.indexOf(treeCurDb.name) >= 0) {
      return treeCurDb.name
    }
  } catch (e) {}
  const def = txt(conn && (conn.dbname || (conn._saved && conn._saved.database)))
  if (def && names.indexOf(def) >= 0) return def
  return names[0]
}

export function isIntStr(raw) {
  const s = txt(raw).trim()
  if (!/^-?\d+$/.test(s)) return null
  const n = Number(s)
  if (!isFinite(n) || Math.floor(n) !== n) return null
  return n
}

export async function apiCall(path, opts = {}) {
  const r = await rawFetch(path, opts)
  const text = await r.text()
  let j
  try {
    j = text ? JSON.parse(text) : {}
  } catch (e) {
    j = { ok: false, error: '服务端返回非 JSON（HTTP ' + r.status + '）' }
  }
  if (!r.ok && j && j.ok === undefined) j.ok = false
  if (j && typeof j === 'object') j.__status = r.status
  return j
}

export function fmtErr(e) {
  if (e && e.message) return e.message
  if (typeof e === 'string') return e
  return String(e || '操作失败')
}

export function rawErr(j, fallback) {
  const status = (j && j.__status) ? j.__status : 0
  if (j && j.error != null && j.error !== '') {
    let e = String(j.error)
    if (status >= 400 && e.indexOf('HTTP') < 0) e += '（HTTP ' + status + '）'
    return e
  }
  if (status) return fallback + '（HTTP ' + status + '）'
  return fallback
}

export function fetchSchemas(connectionId) {
  return apiCall('/api/meta/schemas?' + enc({ connection_id: connectionId }))
}

export function fetchTables(connectionId, schema) {
  return apiCall('/api/meta/tables?' + enc({ connection_id: connectionId, schema: schema }))
}

export function fetchColumns(connectionId, schema, table) {
  return apiCall('/api/meta/columns?' + enc({
    connection_id: connectionId,
    schema: schema,
    table: table
  }))
}

export function generateTable(body) {
  return apiCall('/api/generate/table', { method: 'POST', body: body })
}

export function listProfiles() {
  return apiCall('/api/profiles?' + enc({ kind: PROFILE_KIND }))
}

export function saveProfile(name, spec) {
  return apiCall('/api/profiles', {
    method: 'POST',
    body: { kind: PROFILE_KIND, name: name, spec: spec }
  })
}

export function deleteProfile(name) {
  return apiCall('/api/profiles/delete', {
    method: 'POST',
    body: { kind: PROFILE_KIND, name: name }
  })
}

/** 将 /api/meta/columns 返回映射为参考页列状态 */
export function mapColumns(raw) {
  return (Array.isArray(raw) ? raw : []).map(c => {
    c = c || {}
    return {
      name: txt(c.name),
      type: txt(c.column_type || c.data_type || c.type || ''),
      data_type: txt(c.data_type || ''),
      nullable: c.nullable,
      pk: String(c.key || '').toUpperCase() === 'PRI',
      generator: '',
      params: '{}',
      unique: false,
      nullPercent: '0'
    }
  }).filter(c => !!c.name)
}

/** Profile 中的 columns 规格应用到当前列配置 */
export function applyColumnSpec(cols, colsSpec) {
  if (!Array.isArray(colsSpec) || !Array.isArray(cols)) return false
  const byName = {}
  colsSpec.forEach(x => {
    if (x && x.name != null) byName[txt(x.name)] = x
  })
  cols.forEach(c => {
    const sp = byName[c.name]
    if (!sp) return
    if (sp.generator != null) {
      const g = txt(sp.generator)
      c.generator = (g === '' || GENS.indexOf(g) >= 0) ? g : ''
    }
    c.unique = !!sp.unique
    if (sp.null_percent != null) {
      const np = Number(sp.null_percent)
      c.nullPercent = isFinite(np) ? String(np) : txt(sp.null_percent)
    } else {
      c.nullPercent = '0'
    }
    const params = {}
    Object.keys(sp).forEach(k => {
      if (PROFILE_SPEC_KEYS.indexOf(k) >= 0) return
      params[k] = sp[k]
    })
    try { c.params = JSON.stringify(params) } catch (e) { c.params = '{}' }
  })
  return true
}
