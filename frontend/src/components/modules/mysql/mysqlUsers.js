/** MySQL / MariaDB 数据库用户模块的纯函数：数据归一化、权限对比、SQL 预览 */

export const GLOBAL_PRIVS = [
  'SELECT', 'INSERT', 'UPDATE', 'DELETE', 'CREATE', 'DROP',
  'RELOAD', 'PROCESS', 'SHOW DATABASES', 'SUPER', 'FILE', 'GRANT OPTION'
]

export const SCHEMA_PRIVS = [
  'SELECT', 'INSERT', 'UPDATE', 'DELETE', 'CREATE', 'DROP', 'ALTER', 'INDEX'
]

export const AUTH_PLUGINS = ['caching_sha2_password', 'mysql_native_password']

export const REQUIRE_OPTIONS = ['否', 'REQUIRE SSL', 'REQUIRE X509']

export const PASSWORD_EXPIRE_OPTIONS = ['永不过期', '90 天', '180 天']

export const DEFAULT_ACCOUNT = {
  require: '否',
  maxQueries: '0',
  maxConn: '0',
  expire: '永不过期'
}

export function userKey(user, host) {
  return String(user == null ? '' : user) + '\u0000' + String(host == null ? '' : host)
}

export function formatUserHost(user, host) {
  return "'" + (user == null ? '' : user) + "'@'" + (host == null ? '' : host) + "'"
}

export function stripQuotes(v) {
  let s = String(v == null ? '' : v).trim()
  if (s.length >= 2) {
    const a = s[0]
    const b = s[s.length - 1]
    if ((a === "'" && b === "'") || (a === '"' && b === '"') || (a === '`' && b === '`')) {
      return s.slice(1, -1).replace(/''/g, "'").replace(/``/g, '`')
    }
  }
  return s
}

export function normalizeUser(row) {
  const user = String((row && (row.user != null ? row.user : row.name)) || '')
  const host = String((row && row.host) || '')
  return {
    key: userKey(user, host),
    user,
    host,
    plugin: String((row && row.plugin) || ''),
    locked: !!(row && (row.privileges === 'locked' || row.locked === true)),
    raw: row || {}
  }
}

export function parseDetailAttributes(attributes) {
  const s = String(attributes || '')
  const m = s.match(/plugin=([^\s]+)/)
  return {
    plugin: m ? m[1] : '',
    locked: /\bLOCKED\b/.test(s)
  }
}

export function parseGrantee(p) {
  const raw = String((p && p.grantee) || '').trim()
  let host = p && p.host != null ? stripQuotes(p.host) : ''
  const at = raw.lastIndexOf('@')
  if (at >= 0) {
    const user = stripQuotes(raw.slice(0, at))
    const h = stripQuotes(raw.slice(at + 1))
    if (!host) host = h
    return { user, host }
  }
  return { user: stripQuotes(raw), host }
}

export function normalizeObjectName(obj) {
  const s = String(obj == null ? '' : obj).trim()
  if (!s || s === '全局' || s === '*.*') return s
  const dot = s.indexOf('.')
  if (dot < 0) return stripQuotes(s) + '.*'
  const db = stripQuotes(s.slice(0, dot))
  const rest = s.slice(dot + 1).trim()
  if (rest === '*') return db + '.*'
  return db + '.' + stripQuotes(rest)
}

export function formatObjectForDisplay(obj) {
  const s = String(obj == null ? '' : obj).trim()
  if (!s || s === '全局' || s === '*.*') return '*.*'
  const quote = x => '`' + String(x).replace(/`/g, '``') + '`'
  const dot = s.indexOf('.')
  if (dot < 0) return quote(s) + '.*'
  const db = s.slice(0, dot)
  const rest = s.slice(dot + 1)
  return quote(db) + '.' + (rest === '*' ? '*' : quote(rest))
}

export function revokeObjectSql(obj) {
  const s = String(obj == null ? '' : obj).trim()
  if (!s || s === '*.*') return '*.*'
  return formatObjectForDisplay(s)
}

export function buildPrivilegeMap(list) {
  const map = {}
  const rows = Array.isArray(list) ? list : []
  for (const p of rows) {
    if (!p) continue
    const who = parseGrantee(p)
    const key = userKey(who.user, who.host)
    if (!map[key]) {
      map[key] = { global: new Set(), schemas: {}, grantOption: false, raw: [] }
    }
    const entry = map[key]
    const obj = normalizeObjectName(p.object)
    const priv = String(p.privilege || '').toUpperCase()
    const grantable = String(p.grantable || '').toUpperCase() === 'YES'
    if (obj === '全局' || obj === '*.*') {
      if (priv === 'GRANT OPTION') entry.grantOption = true
      else if (priv) entry.global.add(priv)
      if (grantable) entry.grantOption = true
    } else if (obj) {
      if (!entry.schemas[obj]) entry.schemas[obj] = new Set()
      if (priv) entry.schemas[obj].add(priv)
    }
    entry.raw.push(p)
  }
  return map
}

export function hasGlobalPriv(privMap, name) {
  if (!privMap) return false
  if (name === 'GRANT OPTION') return !!privMap.grantOption
  return privMap.global.has(name)
}

export function hasSchemaPriv(privMap, obj, name) {
  if (!privMap || !privMap.schemas[obj]) return false
  return privMap.schemas[obj].has(name)
}

export function collectSchemaObjects(privMap, connDb) {
  const set = new Set()
  const db = String(connDb || '').trim()
  if (db) set.add(db + '.*')
  if (privMap) {
    for (const k of Object.keys(privMap.schemas)) {
      if (k && k !== '全局' && k !== '*.*') set.add(k)
    }
  }
  const arr = Array.from(set)
  const first = db ? db + '.*' : ''
  arr.sort((a, b) => {
    if (a === first && b !== first) return -1
    if (b === first && a !== first) return 1
    return a.localeCompare(b)
  })
  return arr
}

export function dbLabelOfObject(obj) {
  const s = String(obj || '')
  if (s.endsWith('.*')) return s.slice(0, -2)
  const dot = s.indexOf('.')
  return dot >= 0 ? s.slice(0, dot) : s
}

function orderPrivileges(arr, preferred) {
  const set = new Set(arr)
  const out = []
  for (const p of preferred) {
    if (set.has(p)) { out.push(p); set.delete(p) }
  }
  for (const p of Array.from(set).sort()) out.push(p)
  return out
}

export function summarizeGrants(privMap) {
  if (!privMap) return '无显式授权'
  const parts = []
  const globalCore = GLOBAL_PRIVS.filter(p => p !== 'GRANT OPTION')
  const globalArr = Array.from(privMap.global)
  if (globalArr.length) {
    const allGlobal = globalCore.every(p => privMap.global.has(p)) || globalArr.length >= 20
    if (allGlobal) {
      parts.push('ALL PRIVILEGES' + (privMap.grantOption ? ' · GRANT OPTION' : ''))
    } else {
      const ordered = orderPrivileges(globalArr, globalCore)
      let s = ordered.slice(0, 6).join(', ')
      if (ordered.length > 6) s += ' 等 ' + ordered.length + ' 项'
      if (privMap.grantOption) s += ' · GRANT OPTION'
      parts.push(s)
    }
  } else if (privMap.grantOption) {
    parts.push('GRANT OPTION')
  }
  const objs = Object.keys(privMap.schemas).sort()
  for (const obj of objs) {
    const set = privMap.schemas[obj]
    const arr = Array.from(set)
    if (!arr.length) continue
    const ordered = orderPrivileges(arr, SCHEMA_PRIVS)
    const allSchema = SCHEMA_PRIVS.every(p => set.has(p))
    const text = allSchema ? 'ALL PRIVILEGES' : ordered.join(', ')
    parts.push(text + ' ON ' + formatObjectForDisplay(obj))
  }
  return parts.length ? parts.join(' · ') : '无显式授权'
}

export function buildPrivDraft(privMap, schemaObjects) {
  const global = {}
  for (const p of GLOBAL_PRIVS) global[p] = hasGlobalPriv(privMap, p)
  const schemas = {}
  for (const obj of schemaObjects || []) {
    const map = {}
    for (const p of SCHEMA_PRIVS) map[p] = hasSchemaPriv(privMap, obj, p)
    schemas[obj] = map
  }
  return { global, schemas }
}

export function diffPrivDraft(privMap, draft) {
  const ops = []
  const gDraft = (draft && draft.global) || {}
  const added = []
  const removed = []
  for (const p of GLOBAL_PRIVS) {
    if (p === 'GRANT OPTION') continue
    const was = hasGlobalPriv(privMap, p)
    const now = !!gDraft[p]
    if (now && !was) added.push(p)
    else if (!now && was) removed.push(p)
  }
  const wantGO = !!gDraft['GRANT OPTION']
  const hadGO = hasGlobalPriv(privMap, 'GRANT OPTION')
  if (added.length) {
    ops.push({ object: '*.*', revoke: false, privileges: added.join(', '), with_grant_option: wantGO })
  } else if (wantGO && !hadGO) {
    const cur = GLOBAL_PRIVS.filter(p => p !== 'GRANT OPTION' && gDraft[p])
    if (cur.length) {
      ops.push({ object: '*.*', revoke: false, privileges: cur.join(', '), with_grant_option: true })
    }
  }
  if (removed.length) {
    ops.push({ object: '*.*', revoke: true, privileges: removed.join(', '), with_grant_option: false })
  }
  if (!wantGO && hadGO) {
    ops.push({ object: '*.*', revoke: true, privileges: 'GRANT OPTION', with_grant_option: false })
  }
  const schemas = (draft && draft.schemas) || {}
  for (const obj of Object.keys(schemas)) {
    const d = schemas[obj] || {}
    const add = []
    const rem = []
    for (const p of SCHEMA_PRIVS) {
      const was = hasSchemaPriv(privMap, obj, p)
      const now = !!d[p]
      if (now && !was) add.push(p)
      else if (!now && was) rem.push(p)
    }
    if (add.length) ops.push({ object: obj, revoke: false, privileges: add.join(', '), with_grant_option: false })
    if (rem.length) ops.push({ object: obj, revoke: true, privileges: rem.join(', '), with_grant_option: false })
  }
  return ops
}

export function quoteSqlLiteral(value) {
  return "'" + String(value == null ? '' : value).replace(/\\/g, '\\\\').replace(/'/g, "''") + "'"
}

/** 自定义主机（非 %）用户的 GRANT / REVOKE SQL；后端 /api/meta/grant 对带 @host 的 grantee 会丢失 @，这里走 /api/query 精确执行。 */
export function buildGrantSql(user, host, privileges, object, revoke, withGrantOption) {
  const who = quoteSqlLiteral(user) + '@' + quoteSqlLiteral(host || '%')
  const obj = formatObjectForDisplay(object)
  if (revoke) return 'REVOKE ' + privileges + ' ON ' + obj + ' FROM ' + who
  return 'GRANT ' + privileges + ' ON ' + obj + ' TO ' + who +
    (withGrantOption ? ' WITH GRANT OPTION' : '')
}

export function buildAccountAttributes(account) {
  const a = account || DEFAULT_ACCOUNT
  const req = a.require === 'REQUIRE SSL'
    ? 'REQUIRE SSL'
    : a.require === 'REQUIRE X509'
      ? 'REQUIRE X509'
      : 'REQUIRE NONE'
  const q = String(a.maxQueries == null ? '' : a.maxQueries).trim()
  const c = String(a.maxConn == null ? '' : a.maxConn).trim()
  const maxQ = /^\d+$/.test(q) ? parseInt(q, 10) : 0
  const maxC = /^\d+$/.test(c) ? parseInt(c, 10) : 0
  const expire = a.expire === '90 天'
    ? 'PASSWORD EXPIRE INTERVAL 90 DAY'
    : a.expire === '180 天'
      ? 'PASSWORD EXPIRE INTERVAL 180 DAY'
      : 'PASSWORD EXPIRE NEVER'
  return [req, 'WITH MAX_QUERIES_PER_HOUR ' + maxQ, 'MAX_USER_CONNECTIONS ' + maxC, expire].join(' ')
}

export function maskSqlSecrets(sql) {
  let s = String(sql == null ? '' : sql)
  s = s.replace(/(IDENTIFIED(?:\s+WITH\s+\S+)?\s+BY\s+)'(?:[^'\\]|\\.|'')*'/gi, "$1'***'")
  s = s.replace(/(PASSWORD\s*=\s*)'(?:[^'\\]|\\.|'')*'/gi, "$1'***'")
  return s
}

export function buildSqlPreview(ctx) {
  const c = ctx || {}
  const lines = []
  const f = c.createForm || {}
  const name = String(f.name || '').trim()
  if (name) {
    const host = String(f.host || '').trim() || '%'
    const plugin = f.plugin || 'caching_sha2_password'
    lines.push(
      'CREATE USER IF NOT EXISTS ' + quoteSqlLiteral(name) + '@' + quoteSqlLiteral(host) +
      ' IDENTIFIED WITH ' + plugin + " BY '***';"
    )
  }
  if (c.selectedUser) {
    const who = quoteSqlLiteral(c.selectedUser) + '@' + quoteSqlLiteral(c.selectedHost || '%')
    for (const op of c.ops || []) {
      const obj = formatObjectForDisplay(op.object)
      if (op.revoke) {
        lines.push('REVOKE ' + op.privileges + ' ON ' + obj + ' FROM ' + who + ';')
      } else {
        lines.push(
          'GRANT ' + op.privileges + ' ON ' + obj + ' TO ' + who +
          (op.with_grant_option ? ' WITH GRANT OPTION' : '') + ';'
        )
      }
    }
    if (c.accountDirty && c.accountSql) {
      lines.push('ALTER USER ' + who + ' ' + c.accountSql + ';')
    }
  }
  if (!lines.length && Array.isArray(c.lastSql) && c.lastSql.length) {
    for (const s of c.lastSql) if (s) lines.push(maskSqlSecrets(s).replace(/;?\s*$/, ';'))
  }
  if (!lines.length) {
    lines.push('-- 填写新建表单、修改账号限制或勾选权限后，这里实时预览将执行的 SQL')
  }
  return lines.join('\n')
}
