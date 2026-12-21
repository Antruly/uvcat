/**
 * 通用「用户角色」模块的纯函数与权限分组定义。
 * 权限键与 src/server.cpp / src/db/security_store.cpp 的 valid_permission 保持一致。
 */

export const BUILTIN_ROLES = ['admin', 'real', 'masked']

export const PERMISSION_GROUPS = [
  {
    g: '数据与查询',
    items: [
      ['data:real', '数据读取'],
      ['data:edit', '数据编辑（插改删）'],
      ['routine:execute', '运行存储过程/函数']
    ]
  },
  {
    g: 'DDL 与对象',
    items: [
      ['ddl:create', 'DDL 新建（表/视图/例程）'],
      ['ddl:alter', 'DDL 修改（设计器/触发器/改名）'],
      ['ddl:drop', 'DDL 删除（表/库/对象）'],
      ['ddl:maintenance', '表维护 / 表空间 / 索引']
    ]
  },
  {
    g: '安全与治理',
    items: [
      ['mask:manage', '脱敏模板 / 隐私模式管理'],
      ['security:manage', '用户 / 角色 / 审计 / Skills 管理'],
      ['approval:request', '危险操作审批申请'],
      ['terminal.execute', '终端命令窗口'],
      ['system:storage', '资源清理（数据目录文件管理 / 清理）']
    ]
  }
]

export const ALL_PERMISSIONS = PERMISSION_GROUPS.reduce((out, gr) => {
  gr.items.forEach(it => { out.push(it[0]) })
  return out
}, [])

export const PERMISSION_LABELS = PERMISSION_GROUPS.reduce((map, gr) => {
  gr.items.forEach(it => { map[it[0]] = it[1] })
  return map
}, {})

/** 按后端 all_permissions 顺序/集合生成权限键列表（缺省时回退到内置 9 项） */
export function orderedPermissions(allPerms) {
  const arr = Array.isArray(allPerms) ? allPerms.filter(x => typeof x === 'string' && x) : []
  if (!arr.length) return ALL_PERMISSIONS.slice()
  const out = []
  const seen = {}
  const add = k => { if (k && !seen[k]) { seen[k] = 1; out.push(k) } }
  arr.forEach(add)
  ALL_PERMISSIONS.forEach(add)
  return out
}

/** 生成分组结构：保持参考布局的分组，同时容纳后端新增的未知权限键 */
export function permissionGroups(allPerms) {
  const order = orderedPermissions(allPerms)
  const known = {}
  ALL_PERMISSIONS.forEach(k => { known[k] = 1 })
  const groups = PERMISSION_GROUPS.map(gr => ({
    g: gr.g,
    items: gr.items.filter(it => order.includes(it[0])).map(it => [it[0], it[1]])
  })).filter(gr => gr.items.length)
  const extras = order.filter(k => !known[k])
  if (extras.length) {
    groups.push({
      g: '其他',
      items: extras.map(k => [k, PERMISSION_LABELS[k] || k])
    })
  }
  return groups
}

export function isBuiltinRole(role) {
  if (!role) return false
  return !!role.builtin || BUILTIN_ROLES.includes(String(role.name || ''))
}

export function normalizeRole(r) {
  r = r || {}
  const name = String(r.name || r.role || '').trim()
  const rawMask = r.enforce_mask !== undefined ? r.enforce_mask : r.enforceMask
  return {
    name,
    role: name,
    description: String(r.description || ''),
    permissions: Array.isArray(r.permissions)
      ? r.permissions.filter(p => typeof p === 'string' && p)
      : [],
    builtin: !!(r.builtin || BUILTIN_ROLES.includes(name)),
    enforce_mask: rawMask === undefined || rawMask === null ? undefined : !!rawMask
  }
}

/**
 * 后端强制脱敏判定：
 *   - 内置 masked 角色固定强制脱敏；
 *   - 其他角色没有 data:real 时，后端按「脱敏只读视图」处理（auth_has_perm 无 data:real）；
 *   - 若后端/参考数据显式给出 enforce_mask / enforceMask，优先采用显式值。
 */
export function roleEnforcesMask(role) {
  if (!role) return false
  if (role.enforce_mask !== undefined && role.enforce_mask !== null) return !!role.enforce_mask
  if (role.enforceMask !== undefined && role.enforceMask !== null) return !!role.enforceMask
  const name = String(role.name || '')
  if (name === 'masked') return true
  if (isBuiltinRole(role)) return false
  const perms = Array.isArray(role.permissions) ? role.permissions : []
  return !perms.includes('data:real')
}

export function normalizeUser(u) {
  u = u || {}
  return {
    username: String(u.username || ''),
    role: String(u.role || ''),
    enabled: !!u.enabled,
    permissions: Array.isArray(u.permissions)
      ? u.permissions.filter(p => typeof p === 'string' && p)
      : [],
    custom_permissions: !!u.custom_permissions,
    created_at_ms: Number(u.created_at_ms || 0) || 0,
    last_login_ms: Number(u.last_login_ms || 0) || 0,
    last_login: String(u.last_login || u.last || ''),
    has_token: !!u.has_token,
    has_password: !!u.has_password
  }
}

export function pad2(n) {
  n = Number(n) || 0
  return (n < 10 ? '0' : '') + n
}

export function fmtDateObj(d) {
  return d.getFullYear() + '-' + pad2(d.getMonth() + 1) + '-' + pad2(d.getDate()) + ' ' +
    pad2(d.getHours()) + ':' + pad2(d.getMinutes()) + ':' + pad2(d.getSeconds())
}

export function fmtTs(v) {
  if (v === null || v === undefined || v === '') return '—'
  if (typeof v === 'number' || /^\d+$/.test(String(v))) {
    const n = Number(v)
    if (!isFinite(n) || n <= 0) return '—'
    const d = new Date(n)
    return isNaN(d.getTime()) ? '—' : fmtDateObj(d)
  }
  const s = String(v)
  const d2 = new Date(s)
  if (!isNaN(d2.getTime())) return fmtDateObj(d2)
  return s
}

export function fmtPermissionList(perms) {
  const arr = Array.isArray(perms) ? perms : []
  return arr.length ? arr.join(', ') : '—'
}
