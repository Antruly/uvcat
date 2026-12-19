/** SQL Server 数据库功能模块（db-users / tablespace / triggers）：真实后端调用与方言辅助 */
import { api, enc, fmtSize } from '../../../api'

export function errText(e) {
  if (e == null) return '操作失败'
  if (typeof e === 'string') return e
  if (e.message) return String(e.message)
  if (e.error) return String(e.error)
  return String(e)
}

/** 从 api() 返回体中提取原始错误（优先后端 error 原文） */
export function apiErr(j, fallback) {
  if (j && j.error) return String(j.error)
  if (j && j.message) return String(j.message)
  return fallback || '后端返回失败'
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
  const j = await api('/api/query', { method: 'POST', body: { connection_id: cid, sql } })
  if (!j || j.ok === false) throw new Error(apiErr(j, '执行 SQL 失败'))
  return j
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

/* ---------- 用户 / 登录名 ---------- */

function detailFlags(attrText) {
  const text = String(attrText || '')
  return {
    disabled: /\bDISABLED\b/i.test(text),
    windows: /\bWINDOWS_(LOGIN|GROUP)\b/i.test(text),
    sqlLogin: /\bSQL_LOGIN\b/i.test(text)
  }
}

/**
 * 读取 SQL Server 登录名列表：
 * 主数据来自 GET /api/meta/users；后端当前对 SQL Server 返回空数组，
 * 此时回退到 GET /api/meta/user_details 的真实登录名（保持真实数据，不伪造）。
 */
export async function fetchSqlServerUsers(cid) {
  const [usersR, detailsR] = await Promise.allSettled([
    api('/api/meta/users?' + enc({ connection_id: cid })),
    api('/api/meta/user_details?' + enc({ connection_id: cid }))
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

  if (rawUsers.length) {
    rawUsers.forEach(u => {
      if (typeof u === 'string') {
        const nm = u
        if (!nm || seen[nm.toLowerCase()]) return
        seen[nm.toLowerCase()] = true
        const d = detailMap[nm.toLowerCase()] || {}
        const attr = d.attributes || ''
        roles.push({
          name: nm, host: '', attributes: attr, created: d.created || '',
          flags: detailFlags(attr), raw: { user: nm }
        })
        return
      }
      const nm = String(u.user || u.name || u.username || u.login || '')
      if (!nm || seen[nm.toLowerCase()]) return
      seen[nm.toLowerCase()] = true
      const d = detailMap[nm.toLowerCase()] || {}
      const attr = String(d.attributes || u.privileges || '')
      roles.push({
        name: nm,
        host: '',
        attributes: attr,
        created: String(d.created || ''),
        flags: detailFlags(attr),
        raw: u
      })
    })
  } else if (detailList.length) {
    usedFallback = true
    detailList.forEach(d => {
      const nm = d.name
      if (!nm || seen[nm.toLowerCase()]) return
      seen[nm.toLowerCase()] = true
      roles.push({
        name: nm, host: '', attributes: d.attributes, created: d.created,
        flags: detailFlags(d.attributes), raw: d
      })
    })
  }

  if (usedFallback) {
    warnings.unshift('后端 /api/meta/users 返回空列表（SQL Server 登录名列表尚未由该接口提供），已改用 /api/meta/user_details 读取真实登录名。')
  }

  return { roles, warnings, usedFallback }
}

/** 读取指定登录名的详情与数据库权限（真实接口） */
export async function fetchSqlServerUserDetail(cid, name) {
  const key = String(name || '').toLowerCase()
  const [detailsR, privsR] = await Promise.allSettled([
    api('/api/meta/user_details?' + enc({ connection_id: cid })),
    api('/api/meta/privileges?' + enc({ connection_id: cid, schema: 'dbo' }))
  ])
  const out = {
    detail: null,
    privileges: [],
    detailError: '',
    privError: ''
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
  if (privsR.status === 'fulfilled' && privsR.value && privsR.value.ok !== false) {
    const arr = Array.isArray(privsR.value.privileges) ? privsR.value.privileges : []
    out.privileges = arr
      .filter(p => p && String(p.grantee || '').toLowerCase() === key)
      .map(p => ({
        grantee: String(p.grantee || ''),
        host: String(p.host || ''),
        privilege: String(p.privilege || ''),
        object: String(p.object || ''),
        grantable: String(p.grantable || '')
      }))
  } else {
    const reason = privsR.status === 'rejected' ? privsR.reason : privsR.value
    out.privError = apiErr(reason, errText(reason))
  }
  return out
}

export async function createSqlServerUser(cid, name, password) {
  return api('/api/create/user', {
    method: 'POST',
    body: { connection_id: cid, name, password }
  })
}

export async function alterSqlServerUser(cid, user, payload) {
  return api('/api/user/alter', {
    method: 'POST',
    body: Object.assign({ connection_id: cid, user }, payload || {})
  })
}

/* ---------- 表空间（文件组） ---------- */

export async function fetchTablespaces(cid) {
  return api('/api/meta/tablespaces?' + enc({ connection_id: cid }))
}

export async function createTablespace(cid, name, path) {
  return api('/api/create/tablespace', {
    method: 'POST',
    body: { connection_id: cid, name, path }
  })
}

export async function fetchSchemas(cid) {
  const j = await api('/api/meta/schemas?' + enc({ connection_id: cid }))
  if (!j || j.ok === false) throw new Error(apiErr(j, '读取数据库/Schema 列表失败'))
  return parseStrings(j, ['schemas'])
}

export async function fetchTables(cid, schema) {
  const j = await api('/api/meta/tables?' + enc({ connection_id: cid, schema: schema || '' }))
  if (!j || j.ok === false) throw new Error(apiErr(j, '读取表列表失败'))
  return parseStrings(j, ['tables'])
}

export async function runMaintenance(cid, schema, table, action) {
  return api('/api/maintenance', {
    method: 'POST',
    body: { connection_id: cid, schema, table, action }
  })
}

export function sqlserverDefaultFilePath(name) {
  const nm = String(name || '').trim() || 'ts_new'
  return 'C:\\SQLData\\' + nm + '.ndf'
}

/** SQL Server 方言：表空间 = 文件组 + 数据文件（.ndf） */
export function sqlserverTablespaceCreateSql(dbName, name, path) {
  const nm = String(name || '').trim() || 'ts_new'
  const p = String(path || '').trim() || sqlserverDefaultFilePath(nm)
  const db = String(dbName || '').trim() || 'master'
  return '-- SQL Server 表空间即文件组（FILEGROUP）\n' +
    'ALTER DATABASE ' + qident(db) + ' ADD FILEGROUP ' + qident(nm) + ';\n' +
    'ALTER DATABASE ' + qident(db) + '\n' +
    'ADD FILE (\n' +
    "  NAME = N'" + (nm + '_file').replace(/'/g, "''") + "',\n" +
    "  FILENAME = N'" + p.replace(/'/g, "''") + "',\n" +
    '  SIZE = 64MB,\n' +
    '  FILEGROWTH = 16MB\n' +
    ') TO FILEGROUP ' + qident(nm) + ';\n\n' +
    '-- 查看：SELECT name, type_desc, physical_name FROM sys.database_files;'
}

export function sqlserverTablespaceRowSql(dbName, name) {
  const nm = String(name || '')
  const db = String(dbName || '').trim() || 'master'
  return '-- 文件组 / 文件 ' + nm + '（SQL Server）\n' +
    'SELECT fg.name AS filegroup_name, fg.type_desc, mf.name AS logical_name,\n' +
    '       mf.physical_name, mf.size * 8 / 1024 AS size_mb,\n' +
    "       FILEPROPERTY(mf.name, 'SpaceUsed') * 8 / 1024 AS used_mb,\n" +
    '       mf.growth, mf.is_percent_growth\n' +
    'FROM sys.filegroups fg\n' +
    'LEFT JOIN sys.database_files mf ON mf.data_space_id = fg.data_space_id\n' +
    'WHERE fg.name = ' + qlit(nm) + ';\n' +
    '-- 扩展数据文件：\n' +
    'ALTER DATABASE ' + qident(db) + ' MODIFY FILE (NAME = N\'' +
      nm.replace(/'/g, "''") + '\', SIZE = 256MB);'
}

/* ---------- 触发器 ---------- */

export async function fetchTriggers(cid, schema) {
  return api('/api/meta/triggers?' + enc({ connection_id: cid, schema: schema || '' }))
}

export async function alterTrigger(cid, payload) {
  return api('/api/alter/trigger', {
    method: 'POST',
    body: Object.assign({ connection_id: cid }, payload || {})
  })
}
