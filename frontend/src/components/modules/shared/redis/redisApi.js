/**
 * 通用「Redis 工作台」的真实后端封装与纯函数（按 src/server.cpp 契约，无 mock）。
 *
 * 后端接口：
 *   POST /api/connections/open  { name, password? } -> { ok, connection_id }
 *   POST /api/connect           { kind:"redis", host, port, user, password, database }
 *   GET  /api/redis/keys?connection_id=&pattern=*&cursor=0&count=100&type=
 *   GET  /api/redis/key?connection_id=&key=&limit=1000
 *   POST /api/redis/key/write   { connection_id, op, key, ... }
 *
 * 每次 /api/redis/keys|key|key/write 都由后端按连接配置建临时 Redis 连接；
 * 切换 db 时用 /api/connect 建临时会话指向指定 database（不修改已保存连接）。
 */
import { rawFetch, enc } from '../../../../api'

export const REDIS_TYPES = ['string', 'hash', 'list', 'set', 'zset', 'stream']
export const CREATE_TYPES = ['string', 'hash', 'list', 'set', 'zset']
export const DB_OPTIONS = Array.from({ length: 16 }, function (_, i) { return String(i) })

export function txt(v) {
  return v == null ? '' : String(v)
}

export function fmtErr(e) {
  if (e && e.message) return e.message
  if (typeof e === 'string') return e
  return String(e || '操作失败')
}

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

export function rawErr(j, fallback) {
  const status = (j && j.__status) ? j.__status : 0
  if (j && j.error != null && j.error !== '') {
    let e = String(j.error)
    if (status >= 400 && e.indexOf('HTTP') < 0) e += '（HTTP ' + status + '）'
    return e
  }
  if (status) return (fallback || '请求失败') + '（HTTP ' + status + '）'
  return fallback || '请求失败'
}

/** 归一化 db 编号：支持 "0" / "db0" / 数字，范围外回到 "0" */
export function normalizeDbValue(v) {
  const s = String(v == null ? '' : v).trim()
  if (!s) return '0'
  let n = NaN
  const m = /^db\s*(\d+)$/i.exec(s)
  if (m) n = parseInt(m[1], 10)
  else if (/^\d+$/.test(s)) n = parseInt(s, 10)
  if (!Number.isFinite(n) || n < 0 || n > 15) return '0'
  return String(n)
}

/** 解析对象树里的 db 名称（"db2" / "2"），无法解析时返回空串 */
export function parseTreeDbValue(v) {
  const s = String(v == null ? '' : v).trim()
  if (!s) return ''
  const m = /^db\s*(\d+)$/i.exec(s)
  const n = m ? parseInt(m[1], 10) : (/^\d+$/.test(s) ? parseInt(s, 10) : NaN)
  if (!Number.isFinite(n) || n < 0 || n > 15) return ''
  return String(n)
}

export function dbLabel(db) {
  return 'db' + normalizeDbValue(db)
}

export function patternOf(q) {
  const p = String(q == null ? '' : q).trim()
  if (!p) return '*'
  if (p.indexOf('*') < 0 && p.indexOf('?') < 0) return '*' + p + '*'
  return p
}

export function ttlNumberStrict(v) {
  if (typeof v === 'number') {
    if (!Number.isFinite(v)) return NaN
    return Math.trunc(v)
  }
  const s = String(v == null ? '' : v).trim()
  if (s === '') return NaN
  if (!/^-?\d+$/.test(s)) return NaN
  return parseInt(s, 10)
}

export function ttlNumberOrMinus1(v) {
  const n = ttlNumberStrict(v)
  return Number.isNaN(n) ? -1 : n
}

export function linesOf(raw) {
  return String(raw == null ? '' : raw)
    .split(/\r?\n/)
    .map(function (x) { return x.trim() })
    .filter(function (x) { return x !== '' })
}

export function quoteArg(v) {
  return "'" + txt(v).replace(/'/g, "\\'") + "'"
}

/** 内部数据对象：{ k, ty, ttl, v }；string v:string，hash/zset v:[[member,value]]，list/set v:[string]，stream v:[{id,text}] */
export function cmdOf(d) {
  if (!d) return ''
  const k = txt(d.k)
  const ty = txt(d.ty)
  const ttl = ttlNumberOrMinus1(d.ttl)
  const expireLine = ttl > 0 ? '\nEXPIRE ' + k + ' ' + ttl : ''
  if (ty === 'string') {
    return 'SET ' + k + ' ' + quoteArg(d.v == null ? '' : d.v) + (ttl > 0 ? ' EX ' + ttl : '')
  }
  if (ty === 'hash' || ty === 'zset') {
    const rows = Array.isArray(d.v) ? d.v : []
    const parts = []
    rows.forEach(function (r) {
      if (!r) return
      const name = txt(r[0])
      if (name === '') return
      if (ty === 'hash') parts.push(name + ' ' + quoteArg(r[1] == null ? '' : r[1]))
      else parts.push(txt(r[1] == null || r[1] === '' ? '0' : r[1]) + ' ' + quoteArg(name))
    })
    const head = (ty === 'hash' ? 'HSET ' : 'ZADD ') + k
    return 'DEL ' + k + '\n' + head + (parts.length ? ' ' + parts.join(' ') : '') + expireLine
  }
  if (ty === 'list' || ty === 'set') {
    const items = Array.isArray(d.v) ? d.v : []
    const parts = items.map(function (x) { return quoteArg(x) })
    const head = (ty === 'list' ? 'RPUSH ' : 'SADD ') + k
    return 'DEL ' + k + '\n' + head + (parts.length ? ' ' + parts.join(' ') : '') + expireLine
  }
  if (ty === 'stream') {
    const entries = Array.isArray(d.v) ? d.v : []
    let fields = 'field value'
    if (entries.length) {
      const first = entries[0]
      if (first && typeof first === 'object' && !Array.isArray(first)) fields = txt(first.text) || 'field value'
      else if (Array.isArray(first) && first.length > 1) fields = txt(first[1]) || 'field value'
    }
    return 'XADD ' + k + ' * ' + fields
  }
  return ''
}

/** 把 /api/redis/key 的返回解析成内部数据对象 */
export function parseKeyData(j, key) {
  const ty = txt(j && j.type)
  const rawTtl = j && j.ttl
  const ttl = (typeof rawTtl === 'number') ? Math.trunc(rawTtl) : (Number.isFinite(parseInt(rawTtl, 10)) ? parseInt(rawTtl, 10) : -1)
  const exists = !!(j && j.exists !== false && ty && ty !== 'none')
  const d = {
    k: txt((j && j.key) || key),
    ty: ty === 'none' ? '' : ty,
    ttl: ttl,
    exists: exists,
    total: Number(j && j.total) || 0,
    truncated: !!(j && j.truncated),
    v: []
  }
  if (!exists) return d
  if (ty === 'string') {
    d.v = (j && j.value != null) ? String(j.value) : ''
  } else if (ty === 'hash' || ty === 'zset') {
    d.v = (j && Array.isArray(j.pairs) ? j.pairs : []).map(function (p) {
      return [txt(p && p.field), txt(p && p.value)]
    })
  } else if (ty === 'list' || ty === 'set') {
    d.v = (j && Array.isArray(j.items) ? j.items : []).map(function (x) { return txt(x) })
  } else if (ty === 'stream') {
    d.v = (j && Array.isArray(j.entries) ? j.entries : []).map(function (e) {
      const fields = (e && Array.isArray(e.fields) ? e.fields : []).map(function (f) {
        return txt(f && f.field) + '=' + txt(f && f.value)
      }).join(' ')
      return { id: txt(e && e.id), text: fields }
    })
  }
  return d
}

/** 解析新建键文本域的初始值，返回与 cmdOf 相同的内部数据对象 */
export function parseCreateValue(ty, raw) {
  if (ty === 'string') return txt(raw)
  const lines = linesOf(raw)
  if (ty === 'hash') {
    return lines.map(function (l) {
      const i = l.indexOf('=')
      if (i < 0) return [l, '']
      return [l.slice(0, i), l.slice(i + 1)]
    })
  }
  if (ty === 'zset') {
    return lines.map(function (l) {
      const i = l.lastIndexOf(':')
      if (i < 0) return [l, '0']
      return [l.slice(0, i), l.slice(i + 1)]
    })
  }
  return lines.slice()
}

export function buildCreateDraft(k, ty, ttl, raw) {
  return { k: txt(k), ty: ty, ttl: ttl, v: parseCreateValue(ty, raw) }
}

/** 新建键写入序列（按 /api/redis/key/write 契约） */
export function createWriteOps(draft, ttlNum) {
  const ops = []
  const k = txt(draft && draft.k)
  const ty = txt(draft && draft.ty)
  const ttl = Number.isFinite(ttlNum) ? ttlNum : -1
  if (!k) return ops
  const exp = function () {
    if (ttl > 0) ops.push({ op: 'expire', key: k, ttl: ttl })
  }
  if (ty === 'string') {
    ops.push({ op: 'set', key: k, value: txt(draft.v), ttl: ttl > 0 ? ttl : 0 })
    return ops
  }
  if (ty === 'hash') {
    ;(Array.isArray(draft.v) ? draft.v : []).forEach(function (r) {
      if (!r || txt(r[0]) === '') return
      ops.push({ op: 'hset', key: k, field: txt(r[0]), value: txt(r[1]) })
    })
    exp()
    return ops
  }
  if (ty === 'list') {
    ops.push({ op: 'del', key: k })
    ;(Array.isArray(draft.v) ? draft.v : []).forEach(function (v) {
      ops.push({ op: 'rpush', key: k, value: txt(v) })
    })
    exp()
    return ops
  }
  if (ty === 'set') {
    ops.push({ op: 'del', key: k })
    const members = (Array.isArray(draft.v) ? draft.v : []).map(txt)
    if (members.length) ops.push({ op: 'sadd', key: k, members: members })
    exp()
    return ops
  }
  if (ty === 'zset') {
    ops.push({ op: 'del', key: k })
    ;(Array.isArray(draft.v) ? draft.v : []).forEach(function (r) {
      if (!r || txt(r[0]) === '') return
      ops.push({
        op: 'zadd',
        key: k,
        member: txt(r[0]),
        score: txt(r[1] == null || r[1] === '' ? '0' : r[1])
      })
    })
    exp()
    return ops
  }
  return ops
}

/** 保存已有键的写入序列；hash/list/set/zset 用 DEL 后重建，与参考页一致 */
export function saveWriteOps(d, ttlNum) {
  const ops = []
  if (!d) return ops
  const k = txt(d.k)
  const ty = txt(d.ty)
  const ttl = Number.isFinite(ttlNum) ? ttlNum : -1
  if (!k) return ops
  const exp = function () {
    if (ttl > 0) ops.push({ op: 'expire', key: k, ttl: ttl })
  }
  if (ty === 'string') {
    ops.push({ op: 'set', key: k, value: txt(d.v), ttl: ttl > 0 ? ttl : 0 })
    return ops
  }
  if (ty === 'hash') {
    ops.push({ op: 'del', key: k })
    ;(Array.isArray(d.v) ? d.v : []).forEach(function (r) {
      if (!r || txt(r[0]) === '') return
      ops.push({ op: 'hset', key: k, field: txt(r[0]), value: txt(r[1]) })
    })
    exp()
    return ops
  }
  if (ty === 'zset') {
    ops.push({ op: 'del', key: k })
    ;(Array.isArray(d.v) ? d.v : []).forEach(function (r) {
      if (!r || txt(r[0]) === '') return
      ops.push({
        op: 'zadd',
        key: k,
        member: txt(r[0]),
        score: txt(r[1] == null || r[1] === '' ? '0' : r[1])
      })
    })
    exp()
    return ops
  }
  if (ty === 'list') {
    ops.push({ op: 'del', key: k })
    ;(Array.isArray(d.v) ? d.v : []).forEach(function (v) {
      ops.push({ op: 'rpush', key: k, value: txt(v) })
    })
    exp()
    return ops
  }
  if (ty === 'set') {
    ops.push({ op: 'del', key: k })
    const members = (Array.isArray(d.v) ? d.v : []).map(txt).filter(function (v) { return v !== '' })
    if (members.length) ops.push({ op: 'sadd', key: k, members: members })
    exp()
    return ops
  }
  return ops
}

/* ---------- 真实接口 ---------- */
export function fetchKeys(connectionId, opts = {}) {
  const q = {
    connection_id: connectionId,
    pattern: opts.pattern || '*',
    cursor: opts.cursor || '0',
    count: opts.count == null ? 200 : opts.count,
    type: opts.type || ''
  }
  return apiCall('/api/redis/keys?' + enc(q))
}

export function fetchKey(connectionId, key, limit) {
  return apiCall('/api/redis/key?' + enc({
    connection_id: connectionId,
    key: key,
    limit: limit == null ? 1000 : limit
  }))
}

export function writeKey(connectionId, op) {
  return apiCall('/api/redis/key/write', {
    method: 'POST',
    body: Object.assign({ connection_id: connectionId }, op)
  })
}

export function openDerivedRedis(conn, db) {
  let storedPass = ''
  try {
    if (conn && conn.name) storedPass = localStorage.getItem('uvcat.pass.' + conn.name) || ''
  } catch (e) {}
  const body = {
    kind: 'redis',
    host: (conn && conn.host) || '127.0.0.1',
    port: Number(conn && conn.port) || 6379,
    user: (conn && conn.user) || '',
    password: (conn && (conn._password || conn.password)) || storedPass,
    database: String(normalizeDbValue(db))
  }
  return apiCall('/api/connect', { method: 'POST', body: body })
}

export function disconnectSession(connectionId) {
  return apiCall('/api/disconnect', { method: 'POST', body: { connection_id: connectionId } })
}

export async function copyText(text) {
  const s = String(text == null ? '' : text)
  try {
    if (navigator.clipboard && navigator.clipboard.writeText) {
      await navigator.clipboard.writeText(s)
      return true
    }
  } catch (e) {}
  try {
    const ta = document.createElement('textarea')
    ta.value = s
    ta.setAttribute('readonly', '')
    ta.style.position = 'fixed'
    ta.style.top = '-9999px'
    ta.style.opacity = '0'
    document.body.appendChild(ta)
    ta.focus()
    ta.select()
    try { ta.setSelectionRange(0, ta.value.length) } catch (e) {}
    const ok = document.execCommand('copy')
    if (ta.parentNode) ta.parentNode.removeChild(ta)
    return !!ok
  } catch (e) {
    return false
  }
}
