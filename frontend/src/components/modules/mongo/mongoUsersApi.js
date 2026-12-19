/**
 * MongoDB 用户模块的真实后端封装与纯函数（无 mock）。
 *
 * 真实接口契约（src/server.cpp）：
 *   POST /api/connections/open { name, password? } -> { ok, connection_id }
 *   GET  /api/meta/users?connection_id=...
 *   GET  /api/meta/user_details?connection_id=...
 *
 * 当前后端对 MongoDB 连接的 /api/meta/users 与 /api/meta/user_details 均返回
 * {"ok":false,"error":"该后端暂不支持元数据浏览"}（HTTP 200），且没有 MongoDB
 * 用户写入 / 改口令 / 删除路由。页面只展示真实接口返回；写操作如实禁用。
 */
import { rawFetch, enc } from '../../../api'

export { enc }

export const MONGO_DBS = ['admin', 'uvcat']
export const MONGO_CREATE_ROLES = ['read', 'readWrite', 'dbAdmin']
export const MONGO_ROLES = [
  'read', 'readWrite', 'dbAdmin', 'dbOwner', 'userAdmin',
  'clusterMonitor', 'clusterAdmin', 'backup', 'restore', 'root'
]

export const DEFAULT_CREATE_FORM = {
  name: '',
  password: '',
  db: 'admin',
  role: 'read'
}

export function txt(v) {
  return v == null ? '' : String(v)
}

export function isMongoConn(c) {
  const k = String((c && c.db) || '').toLowerCase()
  return k === 'mongo' || k === 'mongodb'
}

/** 与参考页 __uvApiCall 一致：解析 JSON 并保留 HTTP 状态 */
export async function apiCall(path, opts = {}) {
  let r
  try {
    r = await rawFetch(path, opts)
  } catch (e) {
    return { ok: false, error: (e && e.message) || '网络请求失败', __status: 0 }
  }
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

/** 保留后端错误原文与 HTTP 状态，用于错误条展示 */
export function apiErrText(j, endpoint, fallback) {
  const status = (j && j.__status) || 0
  let msg = (j && j.error != null && j.error !== '') ? String(j.error) : (fallback || '请求失败')
  if (status && !/HTTP\s+\d+/i.test(msg)) msg += '（HTTP ' + status + '）'
  const pre = endpoint ? endpoint + ' ' : ''
  if (j && j.ok === false) return pre + '返回 ok:false：' + msg
  return pre + msg
}

function splitRoles(v) {
  if (Array.isArray(v)) {
    return v.map(x => (typeof x === 'string' ? x : txt(x && (x.role || x.name)))).map(x => x.trim()).filter(Boolean)
  }
  if (typeof v === 'string' && v.trim()) {
    const s = v.trim()
    try {
      const j = JSON.parse(s)
      if (Array.isArray(j)) return splitRoles(j)
      if (j && typeof j === 'object') {
        if (j.roles) return splitRoles(j.roles)
        if (j.role) return splitRoles([j.role])
      }
    } catch (e) {}
    return s.split(/[\s,;]+/).map(x => x.replace(/^["']|["']$/g, '')).filter(Boolean)
  }
  return []
}

function parseAttrs(attributes) {
  const s = String(attributes || '').trim()
  if (!s) return { db: '', roles: [] }
  try {
    const j = JSON.parse(s)
    if (j && typeof j === 'object' && !Array.isArray(j)) {
      const db = txt(j.db || j.database || j.authDb || j.auth_db || j.authdb)
      const roles = splitRoles(j.roles || j.role || [])
      if (db || roles.length) return { db, roles }
    }
  } catch (e) {}
  const dbM = /(?:^|\s)db\s*[=:]\s*([^\s,;]+)/i.exec(s)
  const rolesM = /roles?\s*[=:]\s*(.+)$/i.exec(s)
  return {
    db: dbM ? dbM[1].replace(/^["']|["']$/g, '') : '',
    roles: rolesM ? splitRoles(rolesM[1]) : []
  }
}

/** 归一化 /api/meta/users 与 /api/meta/user_details 的真实返回 */
export function normalizeMongoUsers(usersRaw, detailsRaw) {
  const details = Array.isArray(detailsRaw) ? detailsRaw : []
  const byName = {}
  for (const d of details) {
    if (!d) continue
    const n = txt(d.name || d.user || d.username).trim()
    if (n) byName[n] = d
  }
  const out = []
  const seen = new Set()
  const push = (row, d) => {
    const name = txt(row && (row.user || row.name || row.username) || (d && (d.name || d.user))).trim()
    if (!name || seen.has(name)) return
    seen.add(name)
    const attrs = d ? parseAttrs(d.attributes) : { db: '', roles: [] }
    let db = txt(row && (row.db || row.database || row.authDb || row.auth_db || row.authdb))
    let roles = splitRoles(row && (row.roles || row.rolesList || row.role))
    if (!roles.length && row && row.privileges && !/^[a-z ]+$/i.test(txt(row.privileges))) {
      roles = splitRoles(row.privileges)
    }
    if (!db) db = attrs.db
    if (!roles.length) roles = attrs.roles
    if (!roles.length && row && Array.isArray(row.privileges)) roles = splitRoles(row.privileges)
    out.push({
      name,
      db: db || '',
      roles,
      attributes: txt(d && d.attributes),
      host: txt(d && d.host),
      created: txt(d && d.created),
      raw: row || d
    })
  }
  for (const row of (Array.isArray(usersRaw) ? usersRaw : [])) {
    if (!row) continue
    const name = txt(row.user || row.name || row.username).trim()
    push(row, byName[name] || null)
  }
  // 若 /api/meta/users 为空但 /api/meta/user_details 返回了真实用户，同样如实展示
  for (const d of details) {
    if (!d) continue
    const name = txt(d.name || d.user || d.username).trim()
    if (!name || seen.has(name)) continue
    push(null, d)
  }
  return out
}

/** 生成参考页样式的 MongoDB 用户 SQL 预览（口令永不回显） */
export function buildMongoSqlPreview(ctx) {
  const f = (ctx && ctx.createForm) || DEFAULT_CREATE_FORM
  const name = txt(f.name).trim() || 'new_app'
  const db = txt(f.db).trim() || 'uvcat'
  const role = txt(f.role).trim() || 'readWrite'
  const lines = ['use admin;']
  lines.push('db.createUser({ user: "' + name + '", pwd: "***", roles: [ { role: "' + role + '", db: "' + db + '" } ] });')
  const d = (ctx && ctx.draft) || { roles: {}, roleDb: 'uvcat' }
  const selected = txt(ctx && ctx.selectedName).trim() || '<user>'
  const roles = []
  for (const r of MONGO_ROLES) {
    if (d.roles && d.roles[r]) roles.push('{ role: "' + r + '", db: "' + (txt(d.roleDb).trim() || 'uvcat') + '" }')
  }
  lines.push('db.updateUser("' + selected + '", { roles: [ ' + roles.join(', ') + ' ] });')
  return lines.join('\n')
}
