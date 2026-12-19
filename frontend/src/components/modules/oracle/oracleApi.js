/** Oracle 数据库功能模块（db-users / tablespace / triggers）：真实后端调用与方言 SQL 工具（无 mock） */
import { rawFetch, enc, fmtSize } from '../../../api'

/** 真实后端请求：解析 JSON 并保留 HTTP 状态码（__status）供错误原文展示。 */
export async function reqJson(path, opts = {}) {
  const r = await rawFetch(path, opts)
  let text = ''
  try { text = await r.text() } catch (e) { text = '' }
  let j
  try {
    j = text ? JSON.parse(text) : {}
  } catch (e) {
    j = { ok: false, error: '服务端返回非 JSON（HTTP ' + r.status + '）' }
  }
  if (!j || typeof j !== 'object') j = { ok: false, error: '服务端返回非对象 JSON（HTTP ' + r.status + '）' }
  if (!r.ok && j.ok === undefined) j.ok = false
  j.__status = r.status
  return j
}

export function errText(e) {
  if (e == null) return '操作失败'
  if (typeof e === 'string') return e
  if (e.message) return String(e.message)
  if (e.error) return String(e.error)
  return String(e)
}

/** 后端错误原文：优先原样返回 error / message，非 2xx 时保留 HTTP 状态码。 */
export function apiErr(j, fallback) {
  const st = j && j.__status ? Number(j.__status) : 0
  let msg = ''
  if (j && j.error != null && String(j.error) !== '') msg = String(j.error)
  else if (j && j.message != null && String(j.message) !== '') msg = String(j.message)
  if (!msg) {
    const base = fallback || '后端返回失败'
    return st >= 400 ? base + '（HTTP ' + st + '）' : base
  }
  if (st >= 400 && msg.indexOf('HTTP') < 0) msg += '（HTTP ' + st + '）'
  return msg
}

export function isOracleConn(c) {
  return String((c && (c.db || c.kind)) || '').toLowerCase() === 'oracle'
}

export function oracleConnections(list, fallback) {
  const arr = (Array.isArray(list) ? list : []).filter(isOracleConn)
  if (isOracleConn(fallback) && fallback.id && !arr.some(c => c.id === fallback.id)) {
    return [fallback].concat(arr)
  }
  return arr
}

export function findOracleConn(connsList, fallback, id) {
  const list = Array.isArray(connsList) ? connsList : []
  if (id) {
    const hit = list.find(c => c.id === id)
    if (hit) return hit
    if (isOracleConn(fallback) && fallback.id === id) return fallback
  }
  return (isOracleConn(fallback) ? fallback : null) || list[0] || null
}

/** Oracle 无引号标识符自动大写；展示/生成默认 schema 时统一大写 */
export function upperName(s) {
  return String(s == null ? '' : s).trim().toUpperCase()
}

export function oident(s) {
  return '"' + String(s == null ? '' : s).replace(/"/g, '""') + '"'
}

export function olit(s) {
  return "'" + String(s == null ? '' : s).replace(/'/g, "''") + "'"
}

export function qtable(schema, name) {
  const n = String(name == null ? '' : name)
  const s = String(schema == null ? '' : schema)
  return s ? oident(s) + '.' + oident(n) : oident(n)
}

export function maskSqlSecrets(sql) {
  return String(sql || '')
    .replace(/(IDENTIFIED\s+BY\s+)(?:"(?:[^"]|"")*"|'(?:[^']|'')*')/gi, '$1"***"')
    .replace(/(PASSWORD\s*=?\s*)(N?'(?:[^']|'')*')/gi, "$1'***'")
}

export async function copyText(text) {
  let ok = false
  try {
    if (navigator.clipboard && navigator.clipboard.writeText) {
      await navigator.clipboard.writeText(text)
      ok = true
    }
  } catch (e) { ok = false }
  if (!ok) {
    try {
      const ta = document.createElement('textarea')
      ta.value = text
      ta.style.position = 'fixed'
      ta.style.left = '-9999px'
      document.body.appendChild(ta)
      ta.select()
      ok = document.execCommand('copy')
      ta.remove()
    } catch (e) { ok = false }
  }
  return ok
}

/* ---------- /api/query 真实查询辅助 ---------- */

export async function querySql(cid, sql) {
  return reqJson('/api/query', { method: 'POST', body: { connection_id: cid, sql } })
}

export function queryRows(j) {
  if (!j || j.ok === false || !Array.isArray(j.rows)) return []
  const cols = (Array.isArray(j.columns) ? j.columns : [])
    .map(c => String((c && c.name) || '').toUpperCase())
  const out = []
  for (const row of j.rows) {
    const o = {}
    for (let i = 0; i < cols.length; ++i) {
      let v = row && row[i] != null ? row[i] : ''
      if (v === '\\N') v = ''
      o[cols[i]] = v
    }
    out.push(o)
  }
  return out
}

export async function fetchQueryRows(cid, sql) {
  const j = await querySql(cid, sql)
  if (!j || j.ok === false) throw new Error(apiErr(j, 'SQL 查询失败'))
  return queryRows(j)
}

/* ---------- 数据库用户 ---------- */
export async function fetchUsers(cid) {
  return reqJson('/api/meta/users?' + enc({ connection_id: cid }))
}

export async function fetchUserDetails(cid) {
  return reqJson('/api/meta/user_details?' + enc({ connection_id: cid }))
}

export async function createUser(cid, name, password) {
  return reqJson('/api/create/user', {
    method: 'POST',
    body: { connection_id: cid, name, password }
  })
}

export async function alterUser(cid, user, payload) {
  return reqJson('/api/user/alter', {
    method: 'POST',
    body: Object.assign({ connection_id: cid, user }, payload || {})
  })
}

export function validateOracleUsername(raw) {
  const nm = upperName(raw)
  if (!nm) return '请输入用户名'
  if (!/^[A-Z][A-Z0-9_$#]{0,63}$/.test(nm)) {
    return 'Oracle 用户名需以字母开头，仅包含字母、数字、_、$、#，最长 64 位'
  }
  return ''
}

export function validateOraclePassword(pwd) {
  const s = String(pwd == null ? '' : pwd)
  if (!s) return '请输入口令'
  if (s.length < 4) return '口令至少 4 位'
  if (s.length > 128) return '口令最长 128 位'
  if (/[\r\n]/.test(s)) return '口令不能包含换行符'
  return ''
}

export function normalizeQuota(v) {
  const s = String(v == null ? '' : v).trim()
  if (!s) return ''
  return s.toUpperCase().replace(/\s+/g, '')
}

export function isValidQuota(v) {
  const s = normalizeQuota(v)
  return !s || /^(UNLIMITED|\d+[KMG]?)$/.test(s)
}

export function oracleCreateUserSql(name, opts) {
  const nm = upperName(name)
  if (!nm) return ''
  const o = opts || {}
  const ts = upperName(o.defaultTablespace)
  const quota = isValidQuota(o.quota) ? normalizeQuota(o.quota) : ''
  let sql = 'CREATE USER ' + oident(nm) + ' IDENTIFIED BY "***";'
  if (ts) {
    sql += '\nALTER USER ' + oident(nm) + ' DEFAULT TABLESPACE ' + oident(ts)
    if (quota) sql += ' QUOTA ' + quota + ' ON ' + oident(ts)
    sql += ';'
  } else if (quota) {
    sql += '\n-- 配额需配合默认表空间：ALTER USER ' + oident(nm) + ' QUOTA ' + quota + ' ON "USERS";'
  }
  return sql
}

export function oracleAlterUserSql(name, kind) {
  const nm = upperName(name)
  if (!nm) return '-- 选择用户后可预览 ALTER USER / DROP USER SQL'
  if (kind === 'password') return 'ALTER USER ' + oident(nm) + ' IDENTIFIED BY "***";'
  if (kind === 'drop') return 'DROP USER ' + oident(nm) + ' CASCADE;'
  if (kind) {
    const clause = String(kind).trim().replace(/;\s*$/, '')
    return 'ALTER USER ' + oident(nm) + ' ' + clause + ';'
  }
  return '-- 选择用户后可预览 ALTER USER / DROP USER SQL'
}

export function oracleSystemGrantSql(user, privileges, revoke) {
  const nm = upperName(user)
  const privs = (Array.isArray(privileges) ? privileges : [privileges])
    .map(p => String(p || '').trim()).filter(Boolean)
  if (!nm || !privs.length) return ''
  return (revoke ? 'REVOKE ' : 'GRANT ') + privs.join(', ') +
    (revoke ? ' FROM ' : ' TO ') + oident(nm)
}

export function oracleRoleGrantSql(user, roles, revoke) {
  const nm = upperName(user)
  const list = (Array.isArray(roles) ? roles : [roles])
    .map(r => upperName(r)).filter(Boolean)
  if (!nm || !list.length) return ''
  return (revoke ? 'REVOKE ' : 'GRANT ') + list.map(oident).join(', ') +
    (revoke ? ' FROM ' : ' TO ') + oident(nm)
}

export function oracleObjectGrantSql(user, owner, table, privileges, revoke) {
  const nm = upperName(user)
  const ow = upperName(owner)
  // Oracle 双引号标识符区分大小写：表名保留调用方/数据字典中的真实大小写
  const tb = String(table == null ? '' : table).trim()
  const privs = (Array.isArray(privileges) ? privileges : [privileges])
    .map(p => String(p || '').trim().toUpperCase()).filter(Boolean)
  if (!nm || !ow || !tb || !privs.length) return ''
  return (revoke ? 'REVOKE ' : 'GRANT ') + privs.join(', ') +
    ' ON ' + oident(ow) + '.' + oident(tb) +
    (revoke ? ' FROM ' : ' TO ') + oident(nm)
}

export function formatQuotaBytes(maxBytes) {
  if (maxBytes === undefined || maxBytes === null || maxBytes === '') return ''
  const n = Number(maxBytes)
  if (!Number.isFinite(n)) return String(maxBytes)
  if (n < 0) return 'UNLIMITED'
  if (n === 0) return '0'
  const gb = 1024 * 1024 * 1024
  const mb = 1024 * 1024
  if (n % gb === 0) return (n / gb) + 'G'
  if (n % mb === 0) return (n / mb) + 'M'
  return fmtSize(n).replace(/\s+/g, '')
}

export function normalizeAccountStatusKey(raw) {
  const s = String(raw || '').trim().toUpperCase()
  if (!s) return 'OPEN'
  if (s === 'OPEN' || s === 'OPENING') return 'OPEN'
  if (s === 'LOCKED' || s === 'LOCKED(TIMED)') return 'LOCKED'
  if (s.includes('EXPIRED') && s.includes('LOCKED')) return 'EXPIRED & LOCKED'
  if (s.includes('PASSWORD')) return 'PASSWORD EXPIRED'
  if (s.includes('EXPIRED')) return 'EXPIRED'
  return s
}

export function accountStatusClause(key) {
  const k = normalizeAccountStatusKey(key)
  if (k === 'OPEN') return 'ACCOUNT UNLOCK'
  if (k === 'LOCKED') return 'ACCOUNT LOCK'
  if (k === 'EXPIRED') return 'PASSWORD EXPIRE'
  if (k === 'PASSWORD EXPIRED') return 'PASSWORD EXPIRE'
  if (k === 'EXPIRED & LOCKED') return 'ACCOUNT LOCK PASSWORD EXPIRE'
  return ''
}

/* 查询真实用户元数据（默认表空间 / 临时表空间 / PROFILE / 账户状态） */
export async function fetchOracleUserCatalog(cid) {
  const sql =
    'SELECT username, default_tablespace, temporary_tablespace, profile, account_status ' +
    'FROM dba_users ORDER BY username'
  let j = await querySql(cid, sql)
  let fallbackErr = ''
  if (!j || j.ok === false) {
    fallbackErr = apiErr(j, '读取 DBA_USERS 失败')
    j = await querySql(cid, 'SELECT username FROM all_users ORDER BY username')
    if (!j || j.ok === false) throw new Error(fallbackErr || apiErr(j, '读取 ALL_USERS 失败'))
  }
  const rows = queryRows(j)
  const map = {}
  for (const r of rows) {
    const nm = upperName(r.USERNAME)
    if (!nm) continue
    map[nm] = {
      username: nm,
      default_tablespace: upperName(r.DEFAULT_TABLESPACE),
      temporary_tablespace: upperName(r.TEMPORARY_TABLESPACE),
      profile: upperName(r.PROFILE),
      account_status: String(r.ACCOUNT_STATUS || '').trim()
    }
  }
  return { map, warning: fallbackErr }
}

export async function fetchOracleUserQuotas(cid) {
  const j = await querySql(cid,
    'SELECT username, tablespace_name, max_bytes FROM dba_ts_quotas ' +
    'ORDER BY username, tablespace_name')
  if (!j || j.ok === false) return { map: {}, error: apiErr(j, '读取 DBA_TS_QUOTAS 失败') }
  const map = {}
  for (const r of queryRows(j)) {
    const u = upperName(r.USERNAME)
    const ts = upperName(r.TABLESPACE_NAME)
    if (!u || !ts) continue
    if (!map[u]) map[u] = {}
    map[u][ts] = r.MAX_BYTES
  }
  return { map, error: '' }
}

export async function fetchOracleProfiles(cid) {
  const j = await querySql(cid, 'SELECT DISTINCT profile FROM dba_profiles ORDER BY profile')
  if (!j || j.ok === false) return { list: [], error: apiErr(j, '读取 DBA_PROFILES 失败') }
  const list = []
  for (const r of queryRows(j)) {
    const p = upperName(r.PROFILE)
    if (p && !list.includes(p)) list.push(p)
  }
  return { list, error: '' }
}

export async function fetchOracleUserPrivileges(cid, user) {
  const u = upperName(user)
  const lit = olit(u)
  const [sR, rR, oR] = await Promise.allSettled([
    querySql(cid, 'SELECT privilege, admin_option FROM dba_sys_privs WHERE grantee = ' + lit + ' ORDER BY privilege'),
    querySql(cid, 'SELECT granted_role, admin_option, default_role FROM dba_role_privs WHERE grantee = ' + lit + ' ORDER BY granted_role'),
    querySql(cid, 'SELECT owner, table_name, privilege, grantable FROM dba_tab_privs WHERE grantee = ' + lit + ' ORDER BY owner, table_name, privilege')
  ])
  const out = { sys: [], roles: [], objects: [], errors: {} }
  if (sR.status === 'fulfilled' && sR.value && sR.value.ok !== false) {
    out.sys = queryRows(sR.value).map(r => ({
      privilege: String(r.PRIVILEGE || '').trim(),
      admin: String(r.ADMIN_OPTION || '').trim()
    })).filter(x => x.privilege)
  } else {
    const reason = sR.status === 'rejected' ? sR.reason : sR.value
    out.errors.sys = apiErr(reason, errText(reason) || '读取 DBA_SYS_PRIVS 失败')
  }
  if (rR.status === 'fulfilled' && rR.value && rR.value.ok !== false) {
    out.roles = queryRows(rR.value).map(r => ({
      role: upperName(r.GRANTED_ROLE),
      admin: String(r.ADMIN_OPTION || '').trim(),
      isDefault: String(r.DEFAULT_ROLE || '').trim()
    })).filter(x => x.role)
  } else {
    const reason = rR.status === 'rejected' ? rR.reason : rR.value
    out.errors.roles = apiErr(reason, errText(reason) || '读取 DBA_ROLE_PRIVS 失败')
  }
  if (oR.status === 'fulfilled' && oR.value && oR.value.ok !== false) {
    out.objects = queryRows(oR.value).map(r => ({
      owner: upperName(r.OWNER),
      table: String(r.TABLE_NAME || '').trim(),
      privilege: String(r.PRIVILEGE || '').trim().toUpperCase(),
      grantable: String(r.GRANTABLE || '').trim()
    })).filter(x => x.owner && x.table && x.privilege)
  } else {
    const reason = oR.status === 'rejected' ? oR.reason : oR.value
    out.errors.objects = apiErr(reason, errText(reason) || '读取 DBA_TAB_PRIVS 失败')
  }
  return out
}

/* ---------- 表空间 ---------- */

export async function fetchTablespaces(cid) {
  return reqJson('/api/meta/tablespaces?' + enc({ connection_id: cid }))
}

export async function createTablespace(cid, name, path) {
  return reqJson('/api/create/tablespace', {
    method: 'POST',
    body: { connection_id: cid, name, path }
  })
}

export async function queryExecute(cid, sql) {
  return querySql(cid, sql)
}

export async function runSql(cid, sql) {
  const j = await querySql(cid, sql)
  if (!j || j.ok === false) throw new Error(apiErr(j, '执行 SQL 失败'))
  return j
}

export function formatBytes(n) {
  return fmtSize(n == null || n === '' ? 0 : n)
}

export function tablespaceTypeInfo(row) {
  const r = row || {}
  const name = upperName(r.name)
  const raw = upperName(r.type || r.contents)
  const contents = upperName(r.contents || r.type)
  if (/^(SYSTEM|SYSAUX)$/.test(name) || contents === 'SYSTEM' || raw === 'SYSTEM') {
    return { label: '系统', badge: 'y' }
  }
  if (contents === 'TEMPORARY' || raw === 'TEMPORARY' || /^TEMP/.test(name)) {
    return { label: '临时', badge: 'n' }
  }
  if (contents === 'UNDO' || raw === 'UNDO') {
    return { label: '撤销', badge: 'y' }
  }
  if (raw === 'PERMANENT' || contents === 'PERMANENT') return { label: '用户', badge: 'g' }
  return { label: raw || contents || '—', badge: 'n' }
}

/** 读取 DBA_DATA_FILES / DBA_TEMP_FILES / DBA_TABLESPACES 补齐文件路径与状态 */
export async function fetchOracleTablespaceMeta(cid) {
  const [dR, tR, sR] = await Promise.allSettled([
    querySql(cid, 'SELECT tablespace_name, file_name, bytes, autoextensible, status FROM dba_data_files ORDER BY tablespace_name, file_id'),
    querySql(cid, 'SELECT tablespace_name, file_name, bytes, autoextensible, status FROM dba_temp_files ORDER BY tablespace_name, file_id'),
    querySql(cid, 'SELECT tablespace_name, status, contents FROM dba_tablespaces ORDER BY tablespace_name')
  ])
  const map = {}
  const errors = []
  function entry(nm) {
    if (!map[nm]) map[nm] = { files: [], status: '', contents: '' }
    return map[nm]
  }
  function absorb(res, label) {
    if (res.status === 'fulfilled' && res.value && res.value.ok !== false) {
      for (const r of queryRows(res.value)) {
        const nm = upperName(r.TABLESPACE_NAME)
        if (!nm) continue
        const e = entry(nm)
        const fn = String(r.FILE_NAME || '').trim()
        if (fn) e.files.push({
          file: fn,
          bytes: Number(r.BYTES || 0),
          autoextensible: String(r.AUTOEXTENSIBLE || '').trim(),
          status: String(r.STATUS || '').trim()
        })
      }
      return
    }
    const reason = res.status === 'rejected' ? res.reason : res.value
    errors.push(label + '：' + apiErr(reason, errText(reason) || '读取失败'))
  }
  absorb(dR, 'DBA_DATA_FILES')
  absorb(tR, 'DBA_TEMP_FILES')
  if (sR.status === 'fulfilled' && sR.value && sR.value.ok !== false) {
    for (const r of queryRows(sR.value)) {
      const nm = upperName(r.TABLESPACE_NAME)
      if (!nm) continue
      const e = entry(nm)
      e.status = String(r.STATUS || '').trim()
      e.contents = upperName(r.CONTENTS)
    }
  } else {
    const reason = sR.status === 'rejected' ? sR.reason : sR.value
    errors.push('DBA_TABLESPACES：' + apiErr(reason, errText(reason) || '读取失败'))
  }
  return { map, error: errors.join('；') }
}

export function normalizeTablespace(r, extra) {
  const row = r || {}
  const ex = extra || {}
  const hasSize = row.size_bytes !== undefined && row.size_bytes !== null && row.size_bytes !== ''
  const size = hasSize ? Number(row.size_bytes) : 0
  const hasUsed = row.used_bytes !== undefined && row.used_bytes !== null && row.used_bytes !== ''
  const used = hasUsed ? Number(row.used_bytes) : null
  const pct = hasSize && hasUsed && size > 0
    ? Math.max(0, Math.min(100, Math.round((used / size) * 100)))
    : null
  const files = Array.isArray(ex.files) ? ex.files : []
  const fileNames = files.map(f => f.file).filter(Boolean)
  const firstFile = fileNames[0] || ''
  const fileText = firstFile
    ? (fileNames.length > 1 ? firstFile + ' (+' + (fileNames.length - 1) + ')' : firstFile)
    : '—'
  const status = String(ex.status || '').trim() ||
    (files[0] && String(files[0].status || '').trim()) || ''
  const statusText = status || '—'
  const statusBadge = /^(ONLINE|AVAILABLE)$/i.test(status) ? 'g' : (status ? 'n' : 'n')
  const typeRaw = String(row.type || ex.contents || '').trim()
  const ti = tablespaceTypeInfo({
    name: row.name,
    type: typeRaw,
    contents: ex.contents || typeRaw
  })
  const autoext = typeof row.autoextend === 'boolean'
    ? row.autoextend
    : files.some(f => /^YES$/i.test(String(f.autoextensible || '')))
  return {
    name: String(row.name || ''),
    type: typeRaw,
    typeLabel: ti.label,
    typeBadge: ti.badge,
    contents: ex.contents || typeRaw,
    files,
    file: firstFile,
    fileText,
    fileTitle: fileNames.join('\n'),
    sizeBytes: Number.isFinite(size) ? size : 0,
    sizeText: hasSize && Number.isFinite(size) ? formatBytes(size) : '—',
    used: used != null && Number.isFinite(used) ? used : null,
    usedText: hasUsed && Number.isFinite(used) ? formatBytes(used) : '—',
    pct,
    autoextend: !!autoext,
    autoText: autoext ? '是' : '否',
    status: statusText,
    statusRaw: status,
    statusBadge,
    raw: row
  }
}

export function isOracleSystemTablespace(row) {
  const n = upperName(row && row.name)
  const t = upperName((row && row.type) || (row && row.contents))
  return /^(SYSTEM|SYSAUX|TEMP|UNDO)/.test(n) || /^(TEMPORARY|UNDO)$/.test(t)
}

export function oracleTablespaceCreateSql(name, path, sizeMB, auto) {
  const nm = String(name || '').trim() || 'ts_new'
  const pth = String(path || '').trim() ||
    ('/opt/oracle/oradata/ORCL/' + (String(name || '').trim() || 'ts_new') + '.dbf')
  const sz = String(sizeMB || '64').replace(/[^\d]/g, '') || '64'
  const ae = auto === false ? 'OFF' : 'ON NEXT 16M MAXSIZE UNLIMITED'
  return 'CREATE TABLESPACE ' + nm + '\n' +
    "  DATAFILE '" + pth.replace(/'/g, "''") + "'\n" +
    '  SIZE ' + sz + 'M\n' +
    '  AUTOEXTEND ' + ae + '\n' +
    '  ONLINE;\n\n' +
    '-- 创建后可将用户默认表空间指向它\n' +
    '-- ALTER USER DEV DEFAULT TABLESPACE ' + nm + ';'
}

export function oracleTablespaceRowSql(name) {
  const nm = String(name || '').trim()
  const low = nm.toLowerCase() || 'ts_new'
  return '-- 表空间 ' + nm + '\n' +
    "SELECT tablespace_name, file_name, bytes/1024/1024 AS mb, autoextensible FROM dba_data_files WHERE tablespace_name = '" + nm.replace(/'/g, "''") + "';\n" +
    '-- 扩展数据文件：\n' +
    "ALTER TABLESPACE " + nm + " ADD DATAFILE '/opt/oracle/oradata/ORCL/" + low + "02.dbf' SIZE 256M AUTOEXTEND ON NEXT 16M MAXSIZE UNLIMITED;"
}

export function oracleTablespaceExtendSql(name, path, sizeMB) {
  const nm = String(name || '').trim()
  const low = nm.toLowerCase() || 'ts_new'
  const pth = String(path || '').trim() || ('/opt/oracle/oradata/ORCL/' + low + '02.dbf')
  const sz = String(sizeMB || '256').replace(/[^\d]/g, '') || '256'
  return 'ALTER TABLESPACE ' + nm + ' ADD DATAFILE ' + olit(pth) +
    ' SIZE ' + sz + 'M AUTOEXTEND ON NEXT 16M MAXSIZE UNLIMITED;'
}

export function oracleTablespaceDefaultSql(name) {
  const nm = String(name || '').trim()
  return 'ALTER DATABASE DEFAULT TABLESPACE ' + nm + ';'
}

export function oracleTablespaceDropSql(name) {
  const nm = String(name || '').trim()
  return 'DROP TABLESPACE ' + nm + ' INCLUDING CONTENTS AND DATAFILES;'
}

/* ---------- Schema ---------- */
export function parseSchemaNames(j) {
  const arr = Array.isArray(j) ? j : ((j && (j.schemas || j.items)) || [])
  if (!Array.isArray(arr)) return []
  const out = []
  const seen = {}
  arr.forEach(x => {
    const nm = typeof x === 'string' ? x : ((x && (x.name || x.schema || x.database || x.table_schema)) || '')
    const s = String(nm || '').trim()
    if (s && !seen[s]) { seen[s] = true; out.push(s) }
  })
  return out
}

export async function fetchSchemas(cid) {
  return reqJson('/api/meta/schemas?' + enc({ connection_id: cid }))
}

export async function fetchTables(cid, schema) {
  return reqJson('/api/meta/tables?' + enc({ connection_id: cid, schema: schema || '' }))
}

export function parseTableNames(j) {
  const arr = (j && (j.tables || j.items)) || []
  if (!Array.isArray(arr)) return []
  const out = []
  const seen = {}
  arr.forEach(x => {
    const nm = typeof x === 'string' ? x : ((x && (x.name || x.table || x.table_name)) || '')
    const s = String(nm || '').trim()
    if (s && !seen[s]) { seen[s] = true; out.push(s) }
  })
  return out
}

/* ---------- 触发器 ---------- */
export async function fetchTriggers(cid, schema) {
  return reqJson('/api/meta/triggers?' + enc({ connection_id: cid, schema: schema || '' }))
}

export async function alterTrigger(cid, payload) {
  return reqJson('/api/alter/trigger', {
    method: 'POST',
    body: Object.assign({ connection_id: cid }, payload || {})
  })
}

export async function fetchTriggerCatalog(cid, schema) {
  const sch = olit(upperName(schema))
  const j = await querySql(cid,
    'SELECT owner, trigger_name, trigger_type, triggering_event, table_owner, table_name, status, trigger_body ' +
    'FROM all_triggers WHERE owner = ' + sch + ' ORDER BY trigger_name')
  if (!j || j.ok === false) {
    return { ok: false, rows: [], error: apiErr(j, '读取 ALL_TRIGGERS 失败') }
  }
  return { ok: true, rows: queryRows(j), error: '' }
}

export async function fetchTriggerSources(cid, schema) {
  const sch = olit(upperName(schema))
  const j = await querySql(cid,
    'SELECT name, line, text FROM all_source ' +
    'WHERE owner = ' + sch + " AND type = 'TRIGGER' ORDER BY name, line")
  if (!j || j.ok === false) {
    return { ok: false, map: {}, error: apiErr(j, '读取 ALL_SOURCE 失败') }
  }
  const byName = {}
  for (const r of queryRows(j)) {
    const nm = upperName(r.NAME)
    if (!nm) continue
    if (!byName[nm]) byName[nm] = []
    byName[nm].push({ line: Number(r.LINE || 0), text: String(r.TEXT || '') })
  }
  const map = {}
  for (const nm of Object.keys(byName)) {
    const lines = byName[nm].sort((a, b) => a.line - b.line)
    let acc = ''
    for (const ln of lines) {
      if (!ln.text) continue
      if (acc && !acc.endsWith('\n')) acc += '\n'
      acc += ln.text
    }
    map[nm] = acc.replace(/\s+$/, '')
  }
  return { ok: true, map, error: '' }
}

export function parseTriggerTiming(raw) {
  const s = String(raw || '').trim().toUpperCase()
  if (!s) return { timing: '', level: '', levelText: '' }
  const m = /^(INSTEAD\s+OF|BEFORE|AFTER)\s*(.*)$/.exec(s)
  let timing = s
  let rest = ''
  if (m) { timing = m[1]; rest = m[2].trim() }
  let level = ''
  let levelText = ''
  if (/EACH\s+ROW/.test(rest)) { level = 'EACH ROW'; levelText = 'FOR EACH ROW' }
  else if (/EACH\s+STATEMENT/.test(rest)) { level = 'EACH STATEMENT'; levelText = 'FOR EACH STATEMENT' }
  else if (/STATEMENT/.test(rest)) { level = 'STATEMENT'; levelText = 'FOR EACH STATEMENT' }
  else if (/EVENT/.test(rest)) { level = 'EVENT'; levelText = 'EVENT' }
  else if (rest) { level = rest; levelText = rest }
  else if (/^INSTEAD\s+OF$/.test(timing)) { level = 'EACH ROW'; levelText = 'FOR EACH ROW' }
  return { timing, level, levelText }
}

export function normalizeOracleTriggerDefinition(raw) {
  let s = String(raw || '').trim()
  if (!s) return ''
  if (/^CREATE\s+OR\s+REPLACE\b/i.test(s)) return s
  if (/^CREATE\s+TRIGGER\b/i.test(s)) return s.replace(/^CREATE\s+TRIGGER\b/i, 'CREATE OR REPLACE TRIGGER')
  if (/^CREATE\s+/i.test(s)) return s.replace(/^CREATE\s+/i, 'CREATE OR REPLACE ')
  return s
}

export function oracleTriggerFallbackDdl(schema, name, row) {
  const s = upperName(schema)
  const n = String(name == null ? '' : name).trim()
  if (!s || !n) return ''
  const r = row || {}
  const tt = parseTriggerTiming(r.timing || r.trigger_type || r.TRIGGER_TYPE)
  const event = String(r.event || r.triggering_event || r.TRIGGERING_EVENT || '').trim().toUpperCase() || 'INSERT'
  const table = String(r.table || r.table_name || r.TABLE_NAME || '').trim()
  const body = String(r.statement || r.trigger_body || r.TRIGGER_BODY || '').trim()
  let head = 'CREATE OR REPLACE TRIGGER ' + qtable(s, n) + ' ' + (tt.timing || 'BEFORE') + ' ' + event
  head += table ? ' ON ' + qtable(s, table) : ' ON DATABASE'
  if (tt.level === 'EACH ROW') head += ' FOR EACH ROW'
  else if (tt.level === 'EACH STATEMENT' || tt.level === 'STATEMENT') head += ' FOR EACH STATEMENT'
  return body ? head + '\n' + body : head + '\nBEGIN NULL; END;'
}

export function oracleTriggerDdlFromSource(schema, name, sourceText, fallbackRow) {
  const s = upperName(schema)
  const n = String(name == null ? '' : name).trim()
  let src = String(sourceText || '').trim()
  if (src) {
    const trigHead = /^\s*TRIGGER\s+(?:"(?:[^"]|"")*"|[A-Za-z0-9_$#]+)(?:\s*\.\s*(?:"(?:[^"]|"")*"|[A-Za-z0-9_$#]+))?/i
    if (trigHead.test(src)) {
      src = src.replace(trigHead, 'TRIGGER ' + qtable(s, n))
    }
    const up = src.toUpperCase()
    if (up.startsWith('CREATE OR REPLACE ')) return src
    if (up.startsWith('CREATE ')) return 'CREATE OR REPLACE ' + src.replace(/^CREATE\s+/i, '')
    return 'CREATE OR REPLACE ' + src
  }
  return oracleTriggerFallbackDdl(s, n, fallbackRow)
}

export function normalizeOracleTrigger(metaRow, catalogRow, sourceText, schema) {
  const m = metaRow || {}
  const c = catalogRow || {}
  const name = String(c.TRIGGER_NAME || m.name || '').trim()
  const table = String(c.TABLE_NAME || m.table || '').trim()
  const triggerType = String(c.TRIGGER_TYPE || m.timing || '').trim()
  const tt = parseTriggerTiming(triggerType)
  const event = String(c.TRIGGERING_EVENT || m.event || '').trim().toUpperCase()
  const statusRaw = String(c.STATUS || '').trim()
  const su = statusRaw.toUpperCase()
  const status = su === 'ENABLED' ? 'ENABLE' : (su === 'DISABLED' ? 'DISABLE' : (statusRaw || '—'))
  const statement = String(c.TRIGGER_BODY || m.statement || '').trim()
  const ddl = oracleTriggerDdlFromSource(schema, name, sourceText, {
    ...m,
    timing: triggerType,
    event,
    table,
    statement
  })
  return {
    name,
    table,
    timing: tt.timing || triggerType || '—',
    timingLevel: tt.levelText || '',
    event: event || '—',
    status,
    statusRaw,
    enabled: status === 'ENABLE',
    disabled: status === 'DISABLE',
    statement,
    ddl,
    defText: ddl,
    raw: m,
    catalog: c
  }
}

export function oracleTriggerPreviewSql(fields) {
  const f = fields || {}
  const def = normalizeOracleTriggerDefinition(f.definition)
  if (def) return def
  const schema = upperName(f.schema) || 'SYSTEM'
  const name = upperName(f.name) || 'TRG_NEW'
  const table = String(f.table == null ? '' : f.table).trim() || 'TABLE_NAME'
  const timing = String(f.timing || 'BEFORE').trim().toUpperCase() || 'BEFORE'
  const event = String(f.event || 'INSERT').trim().toUpperCase() || 'INSERT'
  const stmt = String(f.statement || '').trim() || 'NULL;'
  return 'CREATE OR REPLACE TRIGGER ' + qtable(schema, name) +
    ' ' + timing + ' ' + event + ' ON ' + qtable(schema, table) +
    ' FOR EACH ROW\n' + stmt
}

export function oracleTriggerEnableSql(schema, name, enable) {
  return 'ALTER TRIGGER ' + qtable(upperName(schema), String(name == null ? '' : name).trim()) +
    (enable ? ' ENABLE' : ' DISABLE')
}

export function oracleTriggerDropSql(schema, name) {
  return 'DROP TRIGGER ' + qtable(upperName(schema), String(name == null ? '' : name).trim())
}

/** 兼容旧导出名 */
export function oracleTablespaceDefaultSqlCompat(name) {
  return oracleTablespaceDefaultSql(name)
}
