/**
 * Redis ACL 用户模块的真实后端封装与纯函数（无 mock）。
 *
 * 真实接口契约（src/server.cpp）：
 *   POST /api/connections/open { name, password? } -> { ok, connection_id }
 *   GET  /api/meta/users?connection_id=...
 *   GET  /api/meta/user_details?connection_id=...
 *
 * 当前后端对 Redis 连接的 /api/meta/users 与 /api/meta/user_details 均返回
 * {"ok":false,"error":"该后端暂不支持元数据浏览"}（HTTP 200），且没有 Redis ACL
 * 用户写入 / 断开连接 / 删除路由。页面只展示真实接口返回；写操作如实禁用。
 */
import { rawFetch, enc } from '../../../api'

export { enc }

export const REDIS_SWITCH_LABELS = ['on', 'nopass', 'resetpass', '+@all']
export const REDIS_CATEGORIES = [
  '+@string', '+@hash', '+@list', '+@set', '+@zset', '+@stream', '+@keyspace',
  '+@read', '+@write', '+@dangerous', '+@admin', '+@connection'
]
export const REDIS_COMMANDS = [
  '+GET', '+MGET', '+SET', '+DEL', '+KEYS', '+SCAN', '+FLUSHALL', '+CONFIG'
]

export const DEFAULT_CREATE_FORM = {
  name: '',
  password: '',
  keys: '~app:*',
  commands: '+@read +@string'
}

export function txt(v) {
  return v == null ? '' : String(v)
}

export function isRedisConn(c) {
  return !!c && String(c.db || '').toLowerCase() === 'redis'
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

function defaultRedisDraft() {
  const categories = {}
  for (const c of REDIS_CATEGORIES) {
    categories[c] = ['+@string', '+@hash', '+@read', '+@connection'].includes(c)
  }
  const commands = {}
  for (const c of REDIS_COMMANDS) {
    commands[c] = ['+GET', '+MGET', '+SET', '+SCAN'].includes(c)
  }
  return {
    on: true,
    nopass: false,
    resetpass: false,
    all: false,
    keys: '~session:* ~cache:*',
    newPassword: '',
    categories,
    commands
  }
}

/** 解析 Redis ACL 规则文本（on / nopass / ~pattern / +@category / +GET 等） */
export function parseAclRule(rule, name) {
  const d = defaultRedisDraft()
  const tokens = String(rule || '').trim().split(/\s+/).filter(Boolean)
  if (!tokens.length) {
    if (String(name || '').toLowerCase() === 'default') {
      d.nopass = true
      d.all = true
    }
    return d
  }
  const lower = tokens.map(t => t.toLowerCase())
  const has = x => lower.includes(x)
  d.on = has('on')
  d.nopass = has('nopass') || (String(name || '').toLowerCase() === 'default' && has('nopass'))
  d.resetpass = has('resetpass')
  d.all = has('+@all') || has('allcommands')
  const keys = tokens.filter(t => t.startsWith('~') || t.startsWith('%'))
  d.keys = keys.join(' ')
  for (const c of REDIS_CATEGORIES) {
    const key = c.toLowerCase()
    d.categories[c] = has(key) || d.all
  }
  for (const c of REDIS_COMMANDS) {
    const key = c.toLowerCase()
    const neg = '-' + key.slice(1)
    if (has(key)) d.commands[c] = true
    else if (has(neg)) d.commands[c] = false
    else d.commands[c] = d.all
  }
  return d
}

/** 归一化 /api/meta/users 与 /api/meta/user_details 的真实返回 */
export function normalizeRedisUsers(usersRaw, detailsRaw) {
  const details = Array.isArray(detailsRaw) ? detailsRaw : []
  const byName = {}
  for (const d of details) {
    if (!d) continue
    const n = txt(d.name || d.user || d.username).trim()
    if (n) byName[n] = d
  }
  const out = []
  const seen = new Set()
  for (const row of (Array.isArray(usersRaw) ? usersRaw : [])) {
    if (!row) continue
    const name = txt(row.user || row.name || row.username).trim()
    if (!name || seen.has(name)) continue
    seen.add(name)
    const d = byName[name] || {}
    const rule = txt(row.rule || row.summary || row.privileges || row.attributes || d.attributes || row.plugin)
    out.push({
      name,
      rule,
      attributes: txt(d.attributes || row.attributes || row.privileges),
      host: txt(d.host || row.host),
      created: txt(d.created),
      raw: row
    })
  }
  // 若 /api/meta/users 为空但 /api/meta/user_details 返回了真实用户，同样如实展示
  for (const d of details) {
    if (!d) continue
    const name = txt(d.name || d.user || d.username).trim()
    if (!name || seen.has(name)) continue
    seen.add(name)
    out.push({
      name,
      rule: txt(d.attributes),
      attributes: txt(d.attributes),
      host: txt(d.host),
      created: txt(d.created),
      raw: d
    })
  }
  return out
}

/** 生成参考页样式的 Redis ACL SQL 预览（口令永不回显） */
export function buildRedisSqlPreview(ctx) {
  const f = (ctx && ctx.createForm) || DEFAULT_CREATE_FORM
  const name = txt(f.name).trim() || 'svc_reader'
  const keys = txt(f.keys).trim()
  const cmds = txt(f.commands).trim()
  const createParts = ['ACL SETUSER ' + name, 'on', '>***']
  if (keys) createParts.push(keys)
  if (cmds) createParts.push(cmds)
  createParts.push('-@dangerous;')
  const lines = [createParts.join(' ')]

  const d = (ctx && ctx.draft) || defaultRedisDraft()
  const selected = txt(ctx && ctx.selectedName).trim() || '<user>'
  const parts = ['ACL SETUSER ' + selected]
  const sw = []
  if (d.on) sw.push('on')
  if (d.nopass) sw.push('nopass')
  if (d.resetpass) sw.push('resetpass')
  if (d.all) sw.push('+@all')
  if (sw.length) parts.push(sw.join(' '))
  if (!d.resetpass) parts.push('>***')
  const dk = txt(d.keys).trim()
  if (dk) parts.push(dk)
  for (const c of REDIS_CATEGORIES) {
    if (d.categories && d.categories[c]) parts.push(c)
  }
  for (const c of REDIS_COMMANDS) {
    if (d.commands && d.commands[c]) parts.push(c)
  }
  if (!(d.categories && d.categories['+@dangerous']) && !d.all) parts.push('-@dangerous')
  lines.push(parts.join(' ') + ';')
  lines.push('ACL SAVE;')
  return lines.join('\n')
}
