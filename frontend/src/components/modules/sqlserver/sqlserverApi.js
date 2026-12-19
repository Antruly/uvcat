/** SQL Server 数据库功能模块（db-users / tablespace / triggers）：真实后端调用与方言辅助 */
import { rawFetch, enc, fmtSize } from '../../../api'

/** 解析 JSON 并保留 HTTP 状态，供错误原文展示（与参考页 __uvApiCall 一致） */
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

export function isSqlServerConn(c) {
  const k = String((c && c.db) || '').toLowerCase()
  return k === 'sqlserver' || k === 'mssql'
}

export function qident(s) {
  return '[' + String(s == null ? '' : s).replace(/\]/g, ']]') + ']'
}

export function qlit(s) {
  return "N'" + String(s == null ? '' : s).replace(/'/g, "''") + "'"
}

export function maskSqlServerPassword(sql) {
  return String(sql || '').replace(/(PASSWORD\s*=\s*)(?:N)?'(?:[^']|'')*'/gi, "$1N'***'")
}

export function formatBytes(n) {
  return fmtSize(n == null || n === '' ? 0 : n)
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

/** 执行真实 SQL（用于 /api/maintenance 未覆盖的维护语句） */
export async function runSql(cid, sql) {
  const j = await apiCall('/api/query', { method: 'POST', body: { connection_id: cid, sql } })
  if (!j || j.ok === false) throw new Error(apiErr(j, '执行 SQL 失败'))
  return j
}

function toObjects(columns, rows) {
  const names = (Array.isArray(columns) ? columns : []).map(c =>
    typeof c === 'string' ? c : String((c && c.name) || ''))
  return (Array.isArray(rows) ? rows : []).map(row => {
    const o = {}
    if (Array.isArray(row)) {
      names.forEach((n, i) => { if (n) o[n] = row[i] })
    } else if (row && typeof row === 'object') {
      Object.assign(o, row)
    }
    return o
  })
}

/** /api/query 单语句或多语句返回统一成结果集数组 */
export function queryResultSets(j) {
  if (j && Array.isArray(j.results)) {
    return j.results.map(r => ({
      columns: Array.isArray(r && r.columns) ? r.columns : [],
      rows: Array.isArray(r && r.rows) ? r.rows : []
    }))
  }
  return [{
    columns: Array.isArray(j && j.columns) ? j.columns : [],
    rows: Array.isArray(j && j.rows) ? j.rows : []
  }]
}

export function resultRows(j, index = 0) {
  const sets = queryResultSets(j)
  const s = sets[index] || { columns: [], rows: [] }
  return toObjects(s.columns, s.rows)
}

function firstRows(j, index = 0) {
  const sets = queryResultSets(j)
  const s = sets[index] || { columns: [], rows: [] }
  return s.rows || []
}

function parseStrings(j, keys) {
  let arr = []
  for (const k of keys) {
    if (j && Array.isArray(j[k])) { arr = j[k]; break }
  }
  const out = []
  const seen = {}
  arr.forEach(x => {
    const nm = typeof x === 'string'
      ? x
      : (x && (x.name || x.schema || x.database || x.table_schema || x.table || x.table_name)) || ''
    const s = String(nm || '')
    if (s && !seen[s]) { seen[s] = true; out.push(s) }
  })
  return out
}

/* ---------- 数据库上下文（USE / sys.databases） ---------- */

export async function fetchDatabases(cid) {
  const j = await runSql(cid,
    "SELECT name FROM sys.databases WHERE state_desc = 'ONLINE' ORDER BY name")
  return resultRows(j).map(r => String(r.name || '')).filter(Boolean)
}

export async function fetchCurrentDatabase(cid) {
  const j = await runSql(cid, 'SELECT DB_NAME() AS db')
  const rows = resultRows(j)
  return rows.length ? String(rows[0].db || '') : ''
}

export async function switchDatabase(cid, db) {
  if (!db) return null
  return runSql(cid, 'USE ' + qident(db))
}

/* ---------- 用户 / 登录名 ---------- */

function detailFlags(attrText) {
  const text = String(attrText || '')
  return {
    disabled: /\bDISABLED\b/i.test(text),
    windows: /\bWINDOWS_(LOGIN|GROUP)\b/i.test(text),
    sqlLogin: /\bSQL_LOGIN\b/i.test(text)
  }
}

export function authLabel(attrText) {
  const text = String(attrText || '')
  if (/\bWINDOWS_LOGIN\b/i.test(text)) return 'Windows 登录'
  if (/\bWINDOWS_GROUP\b/i.test(text)) return 'Windows 组'
  if (/\bSQL_LOGIN\b/i.test(text)) return 'SQL Server 认证'
  if (/\bCERTIFICATE\b/i.test(text)) return '证书登录'
  if (/\bEXTERNAL\b/i.test(text)) return '外部登录'
  return text || '—'
}

/** 读取全部登录名的状态、默认库与服务器角色（真实 sys.server_principals） */
export async function fetchLoginStates(cid) {
  const sql =
    "SELECT sp.name, sp.is_disabled, ISNULL(sp.default_database_name,'') AS default_db " +
    'FROM sys.server_principals sp ' +
    "WHERE sp.type IN ('S','U','G') AND sp.name NOT LIKE '##%' ORDER BY sp.name;\n" +
    'SELECT p.name AS login_name, r.name AS role_name ' +
    'FROM sys.server_role_members m ' +
    'JOIN sys.server_principals r ON r.principal_id = m.role_principal_id ' +
    'JOIN sys.server_principals p ON p.principal_id = m.member_principal_id ' +
    'ORDER BY p.name, r.name'
  try {
    const j = await runSql(cid, sql)
    const sets = queryResultSets(j)
    const baseRows = toObjects(sets[0] && sets[0].columns, sets[0] && sets[0].rows)
    const roleRows = toObjects(sets[1] && sets[1].columns, sets[1] && sets[1].rows)
    const map = {}
    baseRows.forEach(r => {
      const nm = String(r.name || '')
      if (!nm) return
      const dis = r.is_disabled
      map[nm.toLowerCase()] = {
        name: nm,
        disabled: dis === true || String(dis).toLowerCase() === 'true' || String(dis) === '1',
        defaultDb: String(r.default_db || ''),
        roles: []
      }
    })
    roleRows.forEach(r => {
      const k = String(r.login_name || '').toLowerCase()
      if (!k) return
      if (!map[k]) map[k] = { name: String(r.login_name || ''), disabled: false, defaultDb: '', roles: [] }
      const rn = String(r.role_name || '')
      if (rn && !map[k].roles.includes(rn)) map[k].roles.push(rn)
    })
    return { map, error: '' }
  } catch (e) {
    return { map: {}, error: errText(e) }
  }
}

/**
 * 读取 SQL Server 登录名列表：
 * 主数据来自 GET /api/meta/users；后端当前对 SQL Server 返回空数组，
 * 此时回退到 GET /api/meta/user_details 的真实登录名（保持真实数据，不伪造）。
 */
export async function fetchSqlServerUsers(cid) {
  const [usersR, detailsR] = await Promise.allSettled([
    apiCall('/api/meta/users?' + enc({ connection_id: cid })),
    apiCall('/api/meta/user_details?' + enc({ connection_id: cid }))
  ])
  const warnings = []
  if (usersR.status === 'rejected') throw new Error(errText(usersR.reason))
  const uj = usersR.value
  if (!uj || uj.ok === false) throw new Error(apiErr(uj, '读取用户失败'))

  const detailMap = {}
  const detailList = []
  if (detailsR.status === 'fulfilled' && detailsR.value && detailsR.value.ok !== false) {
    const arr = Array.isArray(detailsR.value.users) ? detailsR.value.users : []
    arr.forEach(d => {
      if (!d) return
      const nm = String(d.name || d.user || d.username || '')
      if (!nm) return
      const item = {
        name: nm,
        host: String(d.host || ''),
        attributes: String(d.attributes || ''),
        created: String(d.created || '')
      }
      detailList.push(item)
      detailMap[nm.toLowerCase()] = item
    })
  } else {
    const reason = detailsR.status === 'rejected' ? detailsR.reason : detailsR.value
    warnings.push('/api/meta/user_details：' + apiErr(reason, errText(reason)))
  }

  const rawUsers = Array.isArray(uj.users) ? uj.users : (Array.isArray(uj.items) ? uj.items : [])
  const roles = []
  const seen = {}
  let usedFallback = false
  const usersApiEmpty = rawUsers.length === 0

  function pushRole(nm, attr, created, raw, u) {
    if (!nm || seen[nm.toLowerCase()]) return
    seen[nm.toLowerCase()] = true
    roles.push({
      name: nm,
      host: '',
      attributes: attr,
      created: created || '',
      flags: detailFlags(attr),
      serverRoles: [],
      defaultDb: '',
      disabled: /\bDISABLED\b/i.test(attr),
      raw: raw,
      apiUser: u || null
    })
  }

  if (rawUsers.length) {
    rawUsers.forEach(u => {
      if (typeof u === 'string') {
        const d = detailMap[u.toLowerCase()] || {}
        pushRole(u, d.attributes || '', d.created || '', { user: u }, null)
        return
      }
      const nm = String(u.user || u.name || u.username || u.login || '')
      const d = detailMap[nm.toLowerCase()] || {}
      const attr = String(d.attributes || u.privileges || '')
      pushRole(nm, attr, d.created || '', u, u)
    })
  } else if (detailList.length) {
    usedFallback = true
    detailList.forEach(d => {
      pushRole(d.name, d.attributes, d.created, d, null)
    })
  }

  if (usedFallback) {
    warnings.unshift('后端 /api/meta/users 返回空列表（SQL Server 登录名列表尚未由该接口提供），已改用 /api/meta/user_details 读取真实登录名。')
  }

  // 补充真实登录名状态 / 默认库 / 服务器角色（失败不阻断列表）
  try {
    const st = await fetchLoginStates(cid)
    if (st.error) {
      warnings.push('登录名状态 / 服务器角色读取失败：' + st.error)
    } else {
      roles.forEach(r => {
        const s = st.map[r.name.toLowerCase()]
        if (!s) return
        r.disabled = s.disabled
        r.defaultDb = s.defaultDb || ''
        r.serverRoles = s.roles.slice()
        if (s.disabled && !/\bDISABLED\b/i.test(r.attributes)) {
          r.attributes = ('DISABLED ' + r.attributes).trim()
        }
        r.flags = detailFlags(r.attributes)
      })
    }
  } catch (e) {
    warnings.push('登录名状态 / 服务器角色读取失败：' + errText(e))
  }

  return { roles, warnings, usedFallback, usersApiEmpty }
}

/** 读取单个登录名的真实上下文：状态、服务器角色、数据库映射、数据库角色、架构权限、权限明细 */
export async function fetchLoginContext(cid, login, schema) {
  const nm = qlit(login)
  const sch = qlit(schema || 'dbo')
  const sql =
    'SELECT sp.is_disabled, ISNULL(sp.default_database_name, \'\') AS default_db ' +
    'FROM sys.server_principals sp WHERE sp.name = ' + nm + ';\n' +
    'SELECT r.name FROM sys.server_role_members m ' +
    'JOIN sys.server_principals r ON r.principal_id = m.role_principal_id ' +
    'JOIN sys.server_principals p ON p.principal_id = m.member_principal_id ' +
    'WHERE p.name = ' + nm + ' ORDER BY r.name;\n' +
    'SELECT dp.name FROM sys.database_principals dp ' +
    'WHERE dp.sid = (SELECT sid FROM sys.server_principals WHERE name = ' + nm + ') ' +
    'ORDER BY dp.name;\n' +
    'SELECT r.name FROM sys.database_role_members m ' +
    'JOIN sys.database_principals r ON r.principal_id = m.role_principal_id ' +
    'JOIN sys.database_principals u ON u.principal_id = m.member_principal_id ' +
    'WHERE u.sid = (SELECT sid FROM sys.server_principals WHERE name = ' + nm + ') ' +
    'ORDER BY r.name;\n' +
    'SELECT pm.permission_name, pm.class_desc, pm.state_desc ' +
    'FROM sys.database_permissions pm ' +
    'WHERE pm.grantee_principal_id IN (SELECT dp.principal_id FROM sys.database_principals dp ' +
    '  WHERE dp.sid = (SELECT sid FROM sys.server_principals WHERE name = ' + nm + ')) ' +
    '  AND pm.class = 3 AND pm.major_id = SCHEMA_ID(' + sch + ') AND pm.state IN (\'G\',\'W\') ' +
    'ORDER BY pm.permission_name;\n' +
    'SELECT dp.name AS grantee, pm.permission_name, pm.class_desc, pm.state_desc, ' +
    '  CASE WHEN pm.class = 3 THEN \'SCHEMA::\' + QUOTENAME(SCHEMA_NAME(pm.major_id)) ' +
    '       WHEN pm.class = 1 THEN \'OBJECT::\' + QUOTENAME(OBJECT_SCHEMA_NAME(pm.major_id)) + \'.\' + QUOTENAME(OBJECT_NAME(pm.major_id)) ' +
    '       WHEN pm.class = 0 THEN \'DATABASE\' ' +
    '       ELSE pm.class_desc END AS obj, ' +
    '  CASE WHEN pm.state = \'W\' THEN \'YES\' ELSE \'NO\' END AS grantable ' +
    'FROM sys.database_permissions pm ' +
    'JOIN sys.database_principals dp ON dp.principal_id = pm.grantee_principal_id ' +
    'WHERE dp.sid = (SELECT sid FROM sys.server_principals WHERE name = ' + nm + ') ' +
    'ORDER BY pm.permission_name, obj'
  const j = await runSql(cid, sql)
  const sets = queryResultSets(j)
  const objs = idx => toObjects(sets[idx] && sets[idx].columns, sets[idx] && sets[idx].rows)
  const stateRows = objs(0)
  const stRow = stateRows[0] || {}
  const dis = stRow.is_disabled
  const serverRoles = objs(1).map(r => String(r.name || '')).filter(Boolean)
  const dbUsers = objs(2).map(r => String(r.name || '')).filter(Boolean)
  const dbRoles = objs(3).map(r => String(r.name || '')).filter(Boolean)
  const schemaPerms = objs(4).map(r => ({
    privilege: String(r.permission_name || ''),
    classDesc: String(r.class_desc || ''),
    state: String(r.state_desc || '')
  }))
  const privileges = objs(5).map(r => ({
    grantee: String(r.grantee || ''),
    privilege: String(r.permission_name || ''),
    object: String(r.obj || ''),
    grantable: String(r.grantable || 'NO'),
    classDesc: String(r.class_desc || ''),
    state: String(r.state_desc || '')
  }))
  return {
    disabled: dis === true || String(dis).toLowerCase() === 'true' || String(dis) === '1',
    defaultDb: String(stRow.default_db || ''),
    serverRoles,
    dbUser: dbUsers[0] || '',
    dbUsers,
    dbRoles,
    schemaPrivs: schemaPerms,
    privileges
  }
}

/** 读取指定登录名的详情与数据库权限（真实接口） */
export async function fetchSqlServerUserDetail(cid, name, opts) {
  const schema = (opts && opts.schema) || 'dbo'
  const key = String(name || '').toLowerCase()
  const [detailsR, privsR] = await Promise.allSettled([
    apiCall('/api/meta/user_details?' + enc({ connection_id: cid })),
    apiCall('/api/meta/privileges?' + enc({ connection_id: cid, schema }))
  ])
  const out = {
    detail: null,
    privileges: [],
    detailError: '',
    privError: '',
    context: null,
    contextError: ''
  }
  if (detailsR.status === 'fulfilled' && detailsR.value && detailsR.value.ok !== false) {
    const arr = Array.isArray(detailsR.value.users) ? detailsR.value.users : []
    for (const d of arr) {
      if (d && String(d.name || '').toLowerCase() === key) {
        out.detail = {
          name: String(d.name || ''),
          host: String(d.host || ''),
          attributes: String(d.attributes || ''),
          created: String(d.created || '')
        }
        break
      }
    }
  } else {
    const reason = detailsR.status === 'rejected' ? detailsR.reason : detailsR.value
    out.detailError = apiErr(reason, errText(reason))
  }

  // 权限列表：优先 /api/meta/privileges（真实接口），按映射数据库用户或登录名过滤
  let endpointPrivs = []
  if (privsR.status === 'fulfilled' && privsR.value && privsR.value.ok !== false) {
    const arr = Array.isArray(privsR.value.privileges) ? privsR.value.privileges : []
    endpointPrivs = arr.map(p => ({
      grantee: String((p && p.grantee) || ''),
      host: String((p && p.host) || ''),
      privilege: String((p && p.privilege) || ''),
      object: String((p && p.object) || ''),
      grantable: String((p && p.grantable) || ''),
      classDesc: '',
      state: ''
    }))
  } else {
    const reason = privsR.status === 'rejected' ? privsR.reason : privsR.value
    out.privError = apiErr(reason, errText(reason))
  }

  // 真实上下文（服务器角色 / 映射 / 数据库角色 / 架构权限 / 详细权限）
  try {
    out.context = await fetchLoginContext(cid, name, schema)
  } catch (e) {
    out.contextError = errText(e)
  }

  if (out.context) {
    const mapped = String(out.context.dbUser || '')
    if (out.context.privileges && out.context.privileges.length) {
      out.privileges = out.context.privileges
    } else {
      // 用详细查询无结果时退回 /api/meta/privileges 的真实行；匹配映射用户或登录名
      const matchNames = []
      if (mapped) matchNames.push(mapped.toLowerCase())
      matchNames.push(key)
      out.privileges = endpointPrivs.filter(p => matchNames.includes(String(p.grantee || '').toLowerCase()))
    }
  } else {
    out.privileges = endpointPrivs.filter(p => String(p.grantee || '').toLowerCase() === key)
  }
  return out
}

export async function createSqlServerUser(cid, name, password) {
  return apiCall('/api/create/user', {
    method: 'POST',
    body: { connection_id: cid, name, password }
  })
}

export async function createSqlServerWindowsLogin(cid, name) {
  return runSql(cid, 'CREATE LOGIN ' + qident(name) + ' FROM WINDOWS')
}

export async function alterSqlServerUser(cid, user, payload) {
  return apiCall('/api/user/alter', {
    method: 'POST',
    body: Object.assign({ connection_id: cid, user }, payload || {})
  })
}

export async function createDatabaseUserMapping(cid, dbUser, login) {
  return runSql(cid, 'CREATE USER ' + qident(dbUser) + ' FOR LOGIN ' + qident(login))
}

export async function alterServerRoleMember(cid, login, role, add) {
  return runSql(cid, 'ALTER SERVER ROLE ' + qident(role) + (add ? ' ADD' : ' DROP') + ' MEMBER ' + qident(login))
}

export async function alterDatabaseRoleMember(cid, dbUser, role, add) {
  return runSql(cid, 'ALTER ROLE ' + qident(role) + (add ? ' ADD' : ' DROP') + ' MEMBER ' + qident(dbUser))
}

export async function grantSqlServerPrivilege(cid, grantee, privileges, object, revoke, withGrantOption) {
  return apiCall('/api/meta/grant', {
    method: 'POST',
    body: {
      connection_id: cid,
      grantee,
      privileges,
      object,
      revoke: !!revoke,
      with_grant_option: !!withGrantOption
    }
  })
}

/* ---------- 表空间（文件组 / 数据文件） ---------- */

export async function fetchTablespaces(cid) {
  return apiCall('/api/meta/tablespaces?' + enc({ connection_id: cid }))
}

/**
 * 真实读取 sys.filegroups 与 sys.database_files：
 * 返回每个数据文件所属文件组、逻辑名、物理路径、大小、已用、增长与状态。
 */
export async function fetchTablespaceFiles(cid) {
  const sql =
    'SELECT ISNULL(fg.name, \'\') AS filegroup_name, ' +
    '  ISNULL(fg.type_desc, \'\') AS filegroup_type, ' +
    '  mf.name AS logical_name, mf.type_desc, mf.physical_name, ' +
    '  CAST(mf.size AS bigint) * 8192 AS size_bytes, ' +
    '  CAST(ISNULL(FILEPROPERTY(mf.name, \'SpaceUsed\'), 0) AS bigint) * 8192 AS used_bytes, ' +
    '  mf.growth, mf.is_percent_growth, mf.state_desc, mf.file_id, mf.max_size ' +
    'FROM sys.database_files mf ' +
    'LEFT JOIN sys.filegroups fg ON fg.data_space_id = mf.data_space_id ' +
    'ORDER BY mf.file_id'
  try {
    const j = await runSql(cid, sql)
    const files = resultRows(j).map(r => {
      const isPct = r.is_percent_growth === true || String(r.is_percent_growth).toLowerCase() === 'true' || String(r.is_percent_growth) === '1'
      const growth = Number(r.growth || 0)
      return {
        fileGroup: String(r.filegroup_name || ''),
        fileGroupType: String(r.filegroup_type || ''),
        logicalName: String(r.logical_name || ''),
        typeDesc: String(r.type_desc || ''),
        physicalName: String(r.physical_name || ''),
        sizeBytes: Number(r.size_bytes || 0),
        usedBytes: Number(r.used_bytes || 0),
        growth,
        isPercentGrowth: isPct,
        growthText: growth <= 0 ? '不自动增长' : (isPct ? (growth + '%') : ((growth * 8 / 1024) + ' MB')),
        stateDesc: String(r.state_desc || ''),
        fileId: Number(r.file_id || 0)
      }
    })
    return { files, error: '' }
  } catch (e) {
    return { files: [], error: errText(e) }
  }
}

export async function createTablespace(cid, name, path) {
  return apiCall('/api/create/tablespace', {
    method: 'POST',
    body: { connection_id: cid, name, path }
  })
}

export async function fetchSchemas(cid) {
  const j = await apiCall('/api/meta/schemas?' + enc({ connection_id: cid }))
  if (!j || j.ok === false) throw new Error(apiErr(j, '读取数据库/Schema 列表失败'))
  return parseStrings(j, ['schemas'])
}

export async function fetchTables(cid, schema) {
  const j = await apiCall('/api/meta/tables?' + enc({ connection_id: cid, schema: schema || '' }))
  if (!j || j.ok === false) throw new Error(apiErr(j, '读取表列表失败'))
  return parseStrings(j, ['tables'])
}

export async function runMaintenance(cid, schema, table, action) {
  return apiCall('/api/maintenance', {
    method: 'POST',
    body: { connection_id: cid, schema, table, action }
  })
}

export function sqlserverDefaultFilePath(name) {
  const nm = String(name || '').trim() || 'ts_new'
  return 'C:\\SQLData\\' + nm + '.ndf'
}

/** SQL Server 方言：表空间 = 文件组 + 数据文件（.ndf） */
export function sqlserverTablespaceCreateSql(dbName, name, path, sizeMb, autoGrow) {
  const nm = String(name || '').trim() || 'ts_new'
  const p = String(path || '').trim() || sqlserverDefaultFilePath(nm)
  const db = String(dbName || '').trim() || 'master'
  const sz = Number(sizeMb) > 0 ? Number(sizeMb) : 64
  const grow = autoGrow === false ? '0' : '16MB'
  return '-- SQL Server 表空间即文件组（FILEGROUP）\n' +
    'ALTER DATABASE ' + qident(db) + ' ADD FILEGROUP ' + qident(nm) + ';\n' +
    'ALTER DATABASE ' + qident(db) + '\n' +
    'ADD FILE (\n' +
    "  NAME = N'" + (nm + '_file').replace(/'/g, "''") + "',\n" +
    "  FILENAME = N'" + p.replace(/'/g, "''") + "',\n" +
    '  SIZE = ' + sz + 'MB,\n' +
    '  FILEGROWTH = ' + grow + '\n' +
    ') TO FILEGROUP ' + qident(nm) + ';\n\n' +
    '-- 查看：SELECT name, type_desc, physical_name FROM sys.database_files;'
}

export function sqlserverTablespaceRowSql(dbName, name, file) {
  const nm = String(name || '')
  const db = String(dbName || '').trim() || 'master'
  const logical = (file && file.logicalName) || (nm + '_file')
  const lines = [
    '-- 文件组 / 文件 ' + nm + '（SQL Server）',
    'SELECT fg.name AS filegroup_name, fg.type_desc, mf.name AS logical_name,',
    '       mf.physical_name, mf.size * 8 / 1024 AS size_mb,',
    "       FILEPROPERTY(mf.name, 'SpaceUsed') * 8 / 1024 AS used_mb,",
    '       mf.growth, mf.is_percent_growth',
    'FROM sys.filegroups fg',
    'LEFT JOIN sys.database_files mf ON mf.data_space_id = fg.data_space_id',
    'WHERE fg.name = ' + qlit(nm) + ';',
    '-- 扩展数据文件：',
    'ALTER DATABASE ' + qident(db) + ' MODIFY FILE (NAME = N\'' +
      String(logical).replace(/'/g, "''") + "', SIZE = 256MB);"
  ]
  return lines.join('\n')
}

export function sqlserverTablespaceExtendSql(dbName, logicalName, sizeMb) {
  const db = String(dbName || '').trim() || 'master'
  const sz = Number(sizeMb) > 0 ? Math.round(Number(sizeMb)) : 64
  return 'ALTER DATABASE ' + qident(db) + ' MODIFY FILE (NAME = N\'' +
    String(logicalName || '').replace(/'/g, "''") + "', SIZE = " + sz + 'MB);'
}

export function sqlserverTablespaceDropSql(dbName, filegroup, files) {
  const db = String(dbName || '').trim() || 'master'
  const list = Array.isArray(files) ? files : []
  const lines = []
  list.forEach(f => {
    if (f && f.logicalName) {
      lines.push('ALTER DATABASE ' + qident(db) + ' REMOVE FILE ' + qident(f.logicalName) + ';')
    }
  })
  lines.push('ALTER DATABASE ' + qident(db) + ' REMOVE FILEGROUP ' + qident(filegroup) + ';')
  return lines.join('\n')
}

/* ---------- 触发器 ---------- */

export async function fetchTriggers(cid, schema) {
  return apiCall('/api/meta/triggers?' + enc({ connection_id: cid, schema: schema || '' }))
}

/**
 * 触发器启停状态与定义：/api/meta/triggers 不返回 is_disabled，
 * 这里通过真实 /api/query 读取 sys.triggers + sys.sql_modules；失败不阻断列表。
 */
export async function fetchTriggerStates(cid, schema) {
  const sql =
    'SELECT tr.name, tr.is_disabled, tr.is_instead_of_trigger, ' +
    "  ISNULL(m.definition, '') AS definition, " +
    "  ISNULL(OBJECT_NAME(tr.parent_id), '') AS table_name " +
    'FROM sys.triggers tr ' +
    'JOIN sys.objects o ON o.object_id = tr.parent_id ' +
    'JOIN sys.schemas s ON s.schema_id = o.schema_id ' +
    'LEFT JOIN sys.sql_modules m ON m.object_id = tr.object_id ' +
    'WHERE tr.parent_class = 1 AND s.name = ' + qlit(schema || 'dbo') + ' ' +
    'ORDER BY tr.name'
  try {
    const j = await runSql(cid, sql)
    const map = {}
    resultRows(j).forEach(r => {
      const nm = String(r.name || '')
      if (!nm) return
      const dis = r.is_disabled
      const inst = r.is_instead_of_trigger
      map[nm.toLowerCase()] = {
        disabled: dis === true || String(dis).toLowerCase() === 'true' || String(dis) === '1',
        insteadOf: inst === true || String(inst).toLowerCase() === 'true' || String(inst) === '1',
        definition: String(r.definition || ''),
        table: String(r.table_name || '')
      }
    })
    return { map, error: '' }
  } catch (e) {
    return { map: {}, error: errText(e) }
  }
}

export async function alterTrigger(cid, payload) {
  return apiCall('/api/alter/trigger', {
    method: 'POST',
    body: Object.assign({ connection_id: cid }, payload || {})
  })
}

export function sqlserverTriggerToggleSql(schema, table, name, enable) {
  return (enable ? 'ENABLE' : 'DISABLE') + ' TRIGGER ' +
    qident(schema || 'dbo') + '.' + qident(name) +
    ' ON ' + qident(schema || 'dbo') + '.' + qident(table) + ';'
}
