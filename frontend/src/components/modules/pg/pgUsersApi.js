/** PostgreSQL 数据库用户模块：真实后端调用与数据整理（无 mock） */
import { rawFetch, enc } from '../../../api'

export const ATTR_KEYS = ['LOGIN', 'SUPERUSER', 'CREATEDB', 'CREATEROLE', 'INHERIT', 'REPLICATION', 'BYPASSRLS']
export const DB_PRIVS = ['CONNECT', 'CREATE', 'TEMPORARY']
export const SCHEMA_PRIVS = ['USAGE', 'CREATE']
export const TABLE_PRIVS = ['SELECT', 'INSERT', 'UPDATE', 'DELETE', 'TRUNCATE', 'REFERENCES', 'TRIGGER']

/** 与参考页 __uvApiCall 一致：解析 JSON 并保留 HTTP 状态供错误原文展示 */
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

export function errText(e) {
  if (e == null) return '操作失败'
  if (typeof e === 'string') return e
  if (e.__status && (e.error || e.message)) return apiErr(e)
  if (e.message) return String(e.message)
  if (e.error) return String(e.error)
  return String(e)
}

/** 从 apiCall() 返回体中提取原始错误（优先后端 error 原文，保留 HTTP 状态） */
export function apiErr(j, fallback) {
  const status = (j && j.__status) ? j.__status : 0
  const withStatus = (msg) => {
    let e = String(msg)
    if (status >= 400 && e.indexOf('HTTP') < 0) e += '（HTTP ' + status + '）'
    return e
  }
  if (j && j.error) return withStatus(j.error)
  if (j && j.message) return withStatus(j.message)
  const base = fallback || '后端返回失败'
  return status >= 400 ? withStatus(base) : base
}

export function parseBool(v) {
  if (v === true || v === 1) return true
  const s = String(v == null ? '' : v).trim().toLowerCase()
  return s === 'true' || s === 't' || s === '1' || s === 'yes' || s === 'y'
}

export function qident(s) {
  return '"' + String(s == null ? '' : s).replace(/"/g, '""') + '"'
}

export function qlit(s) {
  return "'" + String(s == null ? '' : s).replace(/'/g, "''") + "'"
}

export function blankAttrs() {
  return {
    LOGIN: true, SUPERUSER: false, CREATEDB: false, CREATEROLE: false,
    INHERIT: true, REPLICATION: false, BYPASSRLS: false
  }
}

export function blankTablePrivs() {
  const o = {}
  TABLE_PRIVS.forEach(p => { o[p] = false })
  return o
}

export function blankPriv() {
  const db = {}
  DB_PRIVS.forEach(p => { db[p] = false })
  const schema = {}
  SCHEMA_PRIVS.forEach(p => { schema[p] = false })
  return { db, schema, tables: {}, defaultPriv: false }
}

export function cloneAttrs(a) {
  const out = {}
  ATTR_KEYS.forEach(k => { out[k] = !!(a && a[k]) })
  return out
}

export function clonePriv(p) {
  const tables = {}
  const src = (p && p.tables) || {}
  Object.keys(src).forEach(k => { tables[k] = Object.assign({}, src[k]) })
  return {
    db: Object.assign({}, p && p.db),
    schema: Object.assign({}, p && p.schema),
    tables,
    defaultPriv: !!(p && p.defaultPriv)
  }
}

export function attrsToSql(a) {
  return [
    a.LOGIN ? 'LOGIN' : 'NOLOGIN',
    a.SUPERUSER ? 'SUPERUSER' : 'NOSUPERUSER',
    a.CREATEDB ? 'CREATEDB' : 'NOCREATEDB',
    a.CREATEROLE ? 'CREATEROLE' : 'NOCREATEROLE',
    a.INHERIT ? 'INHERIT' : 'NOINHERIT',
    a.REPLICATION ? 'REPLICATION' : 'NOREPLICATION',
    a.BYPASSRLS ? 'BYPASSRLS' : 'NOBYPASSRLS'
  ].join(' ')
}

/** 执行真实 SQL（用于角色成员关系、默认权限等 PostgreSQL 专用语句） */
export async function runSql(cid, sql) {
  const j = await apiCall('/api/query', { method: 'POST', body: { connection_id: cid, sql } })
  if (!j || j.ok === false) throw new Error(apiErr(j, '执行 SQL 失败'))
  return j
}

function rowObjects(j) {
  const cols = (j && j.columns ? j.columns : []).map(c => (typeof c === 'string' ? c : (c && (c.name || c.label)) || ''))
  const rows = (j && j.rows) || []
  return rows.map(r => {
    if (!Array.isArray(r)) return r || {}
    const o = {}
    cols.forEach((c, i) => { if (c) o[c] = r[i] })
    return o
  })
}

function parseSchemas(j) {
  const arr = Array.isArray(j) ? j : ((j && (j.schemas || j.items)) || [])
  if (!Array.isArray(arr)) return []
  return arr.map(x => {
    if (typeof x === 'string') return x
    return (x && (x.name || x.schema || x.database)) || ''
  }).filter(Boolean)
}

function flagsFromText(attrText, u) {
  const text = String(attrText || '')
  const plugin = String((u && u.plugin) || '').toLowerCase()
  const priv = String((u && u.privileges) || '').toLowerCase()
  return {
    LOGIN: /\bLOGIN\b/.test(text) || priv === 'login',
    SUPERUSER: /\bSUPERUSER\b/.test(text) || plugin === 'superuser',
    CREATEDB: /\bCREATEDB\b/.test(text) || plugin === 'createdb',
    CREATEROLE: /\bCREATEROLE\b/.test(text) || plugin === 'createrole',
    INHERIT: /\bNOINHERIT\b/.test(text) ? false : true,
    REPLICATION: /\bREPLICATION\b/.test(text),
    BYPASSRLS: /\bBYPASSRLS\b/.test(text)
  }
}

/**
 * 读取 PostgreSQL 角色列表：
 * 主数据来自 GET /api/meta/users + /api/meta/user_details，
 * 用 pg_roles 补充 INHERIT / REPLICATION / BYPASSRLS / 连接限制 等字段；
 * 同时返回当前库名与 schema 列表。
 */
export async function fetchRoles(cid) {
  const sqlRoles =
    "SELECT rolname, rolsuper, rolinherit, rolcreaterole, rolcreatedb, rolcanlogin, " +
    "rolreplication, rolbypassrls, rolconnlimit " +
    "FROM pg_roles WHERE rolname NOT LIKE 'pg\\_%' ORDER BY rolname"
  const jobs = [
    apiCall('/api/meta/users?' + enc({ connection_id: cid })),
    apiCall('/api/meta/user_details?' + enc({ connection_id: cid })),
    apiCall('/api/meta/schemas?' + enc({ connection_id: cid })),
    runSql(cid, sqlRoles),
    runSql(cid, 'SELECT current_database() AS db')
  ]
  const settled = await Promise.allSettled(jobs)
  const [usersR, detailsR, schemasR, pgR, dbR] = settled
  const warnings = []

  if (usersR.status === 'rejected') throw new Error(errText(usersR.reason))
  const uj = usersR.value
  if (!uj || uj.ok === false) throw new Error(apiErr(uj, '读取用户失败'))

  const users = Array.isArray(uj.users) ? uj.users : (Array.isArray(uj.items) ? uj.items : [])

  const detailMap = {}
  if (detailsR.status === 'fulfilled' && detailsR.value && detailsR.value.ok !== false) {
    const arr = detailsR.value.users || detailsR.value.items || []
    if (Array.isArray(arr)) {
      arr.forEach(d => {
        const nm = d && (d.name || d.user || d.username)
        if (nm) detailMap[nm] = d
      })
    }
  } else {
    const reason = detailsR.status === 'rejected' ? detailsR.reason : detailsR.value
    warnings.push('/api/meta/user_details：' + apiErr(reason, errText(reason)))
  }

  let pgMap = {}
  if (pgR.status === 'fulfilled' && pgR.value && pgR.value.ok !== false) {
    rowObjects(pgR.value).forEach(o => {
      const nm = o.rolname
      if (!nm) return
      pgMap[nm] = {
        flags: {
          LOGIN: parseBool(o.rolcanlogin),
          SUPERUSER: parseBool(o.rolsuper),
          CREATEDB: parseBool(o.rolcreatedb),
          CREATEROLE: parseBool(o.rolcreaterole),
          INHERIT: parseBool(o.rolinherit),
          REPLICATION: parseBool(o.rolreplication),
          BYPASSRLS: parseBool(o.rolbypassrls)
        },
        connLimit: o.rolconnlimit == null || o.rolconnlimit === '' ? -1 : Number(o.rolconnlimit)
      }
    })
  } else {
    const reason = pgR.status === 'rejected' ? pgR.reason : pgR.value
    warnings.push('pg_roles：' + apiErr(reason, errText(reason)))
  }

  let schemas = []
  if (schemasR.status === 'fulfilled' && schemasR.value && schemasR.value.ok !== false) {
    schemas = parseSchemas(schemasR.value)
  } else {
    const reason = schemasR.status === 'rejected' ? schemasR.reason : schemasR.value
    warnings.push('/api/meta/schemas：' + apiErr(reason, errText(reason)))
  }

  let currentDb = ''
  if (dbR.status === 'fulfilled' && dbR.value && dbR.value.ok !== false) {
    const rows = rowObjects(dbR.value)
    if (rows.length && rows[0].db) currentDb = String(rows[0].db)
  } else {
    const reason = dbR.status === 'rejected' ? dbR.reason : dbR.value
    warnings.push('current_database：' + apiErr(reason, errText(reason)))
  }

  const roles = []
  const seen = {}
  users.forEach(u => {
    if (typeof u === 'string') {
      const nm = u
      if (!nm || seen[nm]) return
      seen[nm] = true
      const d = detailMap[nm] || {}
      const f = pgMap[nm] ? pgMap[nm].flags : flagsFromText(d.attributes, {})
      roles.push({
        name: nm, host: '', plugin: '', privileges: '',
        attributes: d.attributes || '', connLimit: pgMap[nm] ? pgMap[nm].connLimit : -1,
        flags: f
      })
      return
    }
    const nm = String(u.user || u.name || u.username || u.login || '')
    if (!nm || seen[nm]) return
    seen[nm] = true
    const d = detailMap[nm] || {}
    const f = pgMap[nm] ? pgMap[nm].flags : flagsFromText(d.attributes, u)
    roles.push({
      name: nm,
      host: String(u.host || ''),
      plugin: String(u.plugin || ''),
      privileges: String(u.privileges || ''),
      attributes: String(d.attributes || ''),
      connLimit: pgMap[nm] ? pgMap[nm].connLimit : -1,
      flags: f
    })
  })

  return { roles, currentDb, schemas, warnings }
}

/**
 * 读取选中角色在指定 schema 下的实时权限状态：
 * - 表/视图列表：GET /api/meta/tables
 * - 表级授权：GET /api/meta/privileges（过滤 grantee）
 * - 数据库 / Schema / 默认权限：真实 SQL has_*_privilege 与 pg_default_acl
 */
export async function fetchSchemaData(cid, role, schema) {
  const schemaName = schema || 'public'
  const roleLit = qlit(role)
  const schemaLit = qlit(schemaName)
  const flagSql =
    "SELECT " +
    "has_database_privilege(" + roleLit + ", current_database(), 'CONNECT') AS db_connect, " +
    "has_database_privilege(" + roleLit + ", current_database(), 'CREATE') AS db_create, " +
    "has_database_privilege(" + roleLit + ", current_database(), 'TEMPORARY') AS db_temp, " +
    "has_schema_privilege(" + roleLit + ", " + schemaLit + ", 'USAGE') AS schema_usage, " +
    "has_schema_privilege(" + roleLit + ", " + schemaLit + ", 'CREATE') AS schema_create, " +
    "EXISTS (SELECT 1 FROM pg_default_acl d " +
    "JOIN pg_namespace n ON n.oid = d.defaclnamespace " +
    "CROSS JOIN LATERAL aclexplode(d.defaclacl) e " +
    "WHERE n.nspname = " + schemaLit + " AND d.defaclobjtype = 'r' " +
    "AND e.grantee = (SELECT oid FROM pg_roles WHERE rolname = " + roleLit + ") " +
    "AND e.privilege_type = 'SELECT') AS default_select"
  const settled = await Promise.allSettled([
    apiCall('/api/meta/tables?' + enc({ connection_id: cid, schema: schemaName })),
    apiCall('/api/meta/privileges?' + enc({ connection_id: cid, schema: schemaName })),
    runSql(cid, flagSql)
  ])
  const [tablesR, privsR, flagR] = settled
  const out = {
    tables: [],
    tablePrivs: {},
    dbPriv: { CONNECT: false, CREATE: false, TEMPORARY: false },
    schemaPriv: { USAGE: false, CREATE: false },
    defaultPriv: false,
    grantCount: 0,
    tablesError: '',
    privError: '',
    flagError: ''
  }

  const tableNames = []
  const tableSet = {}
  if (tablesR.status === 'fulfilled' && tablesR.value && tablesR.value.ok !== false) {
    const arr = tablesR.value.tables || tablesR.value.items || []
    if (Array.isArray(arr)) {
      arr.forEach(x => {
        const nm = typeof x === 'string' ? x : (x && x.name)
        if (!nm || tableSet[nm]) return
        tableSet[nm] = true
        tableNames.push({ name: nm, type: typeof x === 'object' && x ? String(x.type || '') : '' })
      })
    }
  } else {
    const reason = tablesR.status === 'rejected' ? tablesR.reason : tablesR.value
    out.tablesError = apiErr(reason, errText(reason))
  }

  const onlyRole = []
  if (privsR.status === 'fulfilled' && privsR.value && privsR.value.ok !== false) {
    const arr = privsR.value.privileges || []
    if (Array.isArray(arr)) {
      arr.forEach(p => {
        if (p && String(p.grantee || '') === role) onlyRole.push(p)
      })
    }
  } else {
    const reason = privsR.status === 'rejected' ? privsR.reason : privsR.value
    out.privError = apiErr(reason, errText(reason))
  }
  out.grantCount = onlyRole.length

  const prefix = schemaName + '.'
  onlyRole.forEach(x => {
    let obj = String(x.object || '')
    if (obj.indexOf('.') >= 0) {
      if (obj.indexOf(prefix) === 0) obj = obj.slice(prefix.length)
      else obj = obj.slice(obj.indexOf('.') + 1)
    }
    if (!obj) return
    if (!tableSet[obj]) {
      tableSet[obj] = true
      tableNames.push({ name: obj, type: '' })
    }
    if (!out.tablePrivs[obj]) out.tablePrivs[obj] = blankTablePrivs()
    const p = String(x.privilege || '').toUpperCase()
    if (Object.prototype.hasOwnProperty.call(out.tablePrivs[obj], p)) out.tablePrivs[obj][p] = true
  })

  out.tables = tableNames
  out.tables.forEach(t => {
    if (!out.tablePrivs[t.name]) out.tablePrivs[t.name] = blankTablePrivs()
  })

  if (flagR.status === 'fulfilled' && flagR.value && flagR.value.ok !== false) {
    const rows = rowObjects(flagR.value)
    const o = rows[0] || {}
    out.dbPriv = {
      CONNECT: parseBool(o.db_connect),
      CREATE: parseBool(o.db_create),
      TEMPORARY: parseBool(o.db_temp)
    }
    out.schemaPriv = {
      USAGE: parseBool(o.schema_usage),
      CREATE: parseBool(o.schema_create)
    }
    out.defaultPriv = parseBool(o.default_select)
  } else {
    const reason = flagR.status === 'rejected' ? flagR.reason : flagR.value
    out.flagError = apiErr(reason, errText(reason))
  }

  return out
}

export async function createPgUser(cid, name, password) {
  return apiCall('/api/create/user', { method: 'POST', body: { connection_id: cid, name, password } })
}

export async function alterPgUser(cid, user, payload) {
  return apiCall('/api/user/alter', { method: 'POST', body: Object.assign({ connection_id: cid, user }, payload || {}) })
}

export async function grantPgPrivilege(cid, grantee, privileges, object, revoke) {
  const body = { connection_id: cid, grantee, privileges, object }
  if (revoke) body.revoke = true
  return apiCall('/api/meta/grant', { method: 'POST', body })
}
