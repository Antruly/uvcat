/**
 * 通用「Redis 命令窗口」的真实后端封装与纯函数（按 src/server.cpp 契约，无 mock）。
 *
 * 后端接口：
 *   POST /api/connections/open  { name, password? } -> { ok, connection_id }
 *   POST /api/disconnect        { connection_id } -> { ok }
 *   POST /api/query             { connection_id, sql: "GET key" }
 *       成功：{ ok, truncated, elapsed_ms, affected_rows, columns:[{name}], rows:[[value], ...] }
 *       错误：{ ok:false, error }（含 403 dangerous_sql 拦截原文）
 *   POST /api/cancel            { connection_id } -> Redis 后端无 session id，会如实返回错误
 *
 * 所有命令都直接交给 /api/query 交由 Redis 后端真实执行；危险命令只在前端先做二次确认，
 * 绝不绕过后端危险 SQL 拦截（FLUSH* / SHUTDOWN 等由后端 analyze_dangerous_sql 决定是否放行）。
 */
import { rawFetch } from '../../../../api'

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

export function formatErrorText(j, fallback) {
  if (j && j.error != null && j.error !== '') return String(j.error)
  if (j && j.__status) return (fallback || '请求失败') + '（HTTP ' + j.__status + '）'
  return fallback || '请求失败'
}

export function openRedisSession(name, password) {
  return apiCall('/api/connections/open', {
    method: 'POST',
    body: { name: name, password: password || '' }
  })
}

export function disconnectRedisSession(connectionId) {
  return apiCall('/api/disconnect', { method: 'POST', body: { connection_id: connectionId } })
}

export function queryRedis(connectionId, command) {
  return apiCall('/api/query', { method: 'POST', body: { connection_id: connectionId, sql: command } })
}

export function cancelRedisQuery(connectionId) {
  return apiCall('/api/cancel', { method: 'POST', body: { connection_id: connectionId } })
}

export function redisErrorLine(j, fallback) {
  if (j && j.error != null && j.error !== '') return '(error) ' + String(j.error)
  if (j && j.__status) return '(error) ' + (fallback || '请求失败') + '（HTTP ' + j.__status + '）'
  return '(error) ' + (fallback || '请求失败')
}

/**
 * 把 /api/query 的 Redis 返回转成参考页同款输出（单值直接输出，多值 x) 形式）。
 * 返回 { lines, values, meta }，values 为每行首列字符串（保留后端 \N 标记）。
 */
export function formatRedisResponse(j, cmd) {
  if (!j || j.ok === false) {
    return {
      lines: [redisErrorLine(j, '请求失败')],
      values: [],
      meta: { ok: false, ms: (j && typeof j.elapsed_ms === 'number') ? j.elapsed_ms : 0, rows: 0, command: cmd }
    }
  }
  const rows = Array.isArray(j.rows) ? j.rows : []
  const values = rows.map(function (r) {
    if (!r || r[0] == null) return ''
    return String(r[0])
  })
  const lines = []
  if (!values.length) {
    lines.push('(empty array)')
  } else if (values.length === 1) {
    const v = values[0]
    lines.push(v === '\\N' ? '(nil)' : v)
  } else {
    lines.push(values.map(function (v, i) {
      return (i + 1) + ') ' + (v === '\\N' ? '(nil)' : v)
    }).join('\n'))
  }
  return {
    lines: lines,
    values: values,
    meta: {
      ok: true,
      ms: (typeof j.elapsed_ms === 'number') ? j.elapsed_ms : 0,
      rows: values.length,
      command: cmd
    }
  }
}

/** 拆分 Redis 命令文本（支持单双引号，用于危险命令识别与补全） */
export function splitRedisArgs(line) {
  const out = []
  let cur = ''
  let quote = ''
  let has = false
  const s = String(line == null ? '' : line)
  for (let i = 0; i < s.length; i++) {
    const c = s[i]
    if (quote) {
      if (c === quote) quote = ''
      else if (c === '\\' && i + 1 < s.length) cur += s[++i]
      else cur += c
    } else if (c === '"' || c === "'") {
      quote = c
      has = true
    } else if (/\s/.test(c)) {
      if (cur.length || has) { out.push(cur); cur = ''; has = false }
    } else {
      cur += c
      has = true
    }
  }
  if (cur.length || has) out.push(cur)
  return out
}

/**
 * 危险命令判定（前端二次确认用；最终仍由后端安全检查决定是否执行）。
 * 返回 null 表示无需确认，否则返回 askConfirm 参数。
 */
export function describeRedisDanger(cmd, dbn) {
  const args = splitRedisArgs(cmd)
  if (!args.length) return null
  const head = args[0].toUpperCase()
  const target = 'db' + (dbn || 0)
  if (head === 'FLUSHDB') {
    return {
      title: '确认执行 FLUSHDB？',
      msg: 'FLUSHDB 会删除当前 Redis 库（' + target + '）中的全部键，且不可恢复。',
      detail: '命令：' + String(cmd),
      action: 'FLUSHDB',
      okText: '确认清空当前库',
      danger: true
    }
  }
  if (head === 'FLUSHALL') {
    return {
      title: '确认执行 FLUSHALL？',
      msg: 'FLUSHALL 会删除 Redis 所有数据库中的全部键，且不可恢复。',
      detail: '命令：' + String(cmd),
      action: 'FLUSHALL',
      okText: '确认清空全部库',
      danger: true
    }
  }
  if (head === 'KEYS') {
    const pat = args.length > 1 ? args[1] : '*'
    if (pat === '*' || pat === '') {
      return {
        title: '确认执行 KEYS *？',
        msg: 'KEYS * 会遍历当前库的全部键，键数量大时可能阻塞 Redis 服务；建议改用 SCAN 0 MATCH * COUNT 20。',
        detail: '命令：' + String(cmd),
        action: 'KEYS *',
        okText: '确认遍历全部键',
        danger: false
      }
    }
    return null
  }
  if (head === 'SHUTDOWN') {
    return {
      title: '确认执行 SHUTDOWN？',
      msg: 'SHUTDOWN 会关闭 Redis 服务进程，可能影响所有客户端。',
      detail: '命令：' + String(cmd),
      action: 'SHUTDOWN',
      okText: '确认关闭 Redis',
      danger: true
    }
  }
  if (head === 'CONFIG' && args.length > 1 && /^(SET|REWRITE|RESETSTAT)$/i.test(args[1])) {
    return {
      title: '确认执行 CONFIG ' + args[1].toUpperCase() + '？',
      msg: '该命令会修改 Redis 服务端配置或统计状态，可能影响运行中的服务。',
      detail: '命令：' + String(cmd),
      action: 'CONFIG ' + args[1].toUpperCase(),
      okText: '确认执行',
      danger: true
    }
  }
  if (head === 'DEBUG') {
    return {
      title: '确认执行 DEBUG？',
      msg: 'DEBUG 是高风险调试命令，可能影响服务稳定性或数据。',
      detail: '命令：' + String(cmd),
      action: 'DEBUG',
      okText: '确认执行',
      danger: true
    }
  }
  return null
}

/* ---------- 已知键提取（用于 SET/KEYS/SCAN 后的补全） ---------- */
export function keysFromRedisResponse(cmd, values) {
  const args = splitRedisArgs(cmd)
  if (!args.length) return { add: [], del: [], reset: false }
  const head = args[0].toUpperCase()
  const add = []
  const del = []
  if (head === 'SELECT') return { add: [], del: [], reset: true }
  if (head === 'DEL' || head === 'UNLINK') {
    for (let i = 1; i < args.length; i++) del.push(args[i])
    return { add: [], del: del, reset: false }
  }
  if (head === 'SET' && args.length > 1) {
    add.push(args[1])
    return { add: add, del: [], reset: false }
  }
  if (head === 'KEYS') {
    ;(values || []).forEach(function (v) {
      const s = String(v == null ? '' : v)
      if (!s || s === '[]' || s === '\\N') return
      if (s.charAt(0) === '[' && s.charAt(s.length - 1) === ']') {
        s.slice(1, -1).split(', ').forEach(function (k) {
          const x = k.replace(/^"|"$/g, '').trim()
          if (x && !/^nil$/i.test(x)) add.push(x)
        })
        return
      }
      add.push(s.replace(/^"|"$/g, ''))
    })
    return { add: add, del: [], reset: false }
  }
  if (head === 'SCAN') {
    ;(values || []).forEach(function (v) {
      const s = String(v == null ? '' : v)
      if (s.charAt(0) !== '[' || s.charAt(s.length - 1) !== ']') return
      s.slice(1, -1).split(', ').forEach(function (k) {
        const x = k.replace(/^"|"$/g, '').trim()
        if (x && !/^nil$/i.test(x)) add.push(x)
      })
    })
    return { add: add, del: [], reset: false }
  }
  return { add: [], del: [], reset: false }
}

/* ---------- Tab 补全 ---------- */
export const REDIS_COMMANDS = [
  'PING', 'DBSIZE', 'INFO', 'SELECT', 'KEYS', 'SCAN', 'TYPE', 'TTL', 'PTTL',
  'EXPIRE', 'PEXPIRE', 'PERSIST', 'DEL', 'UNLINK', 'EXISTS', 'GET', 'SET',
  'MGET', 'MSET', 'INCR', 'DECR', 'HGET', 'HGETALL', 'HSET', 'HDEL',
  'LRANGE', 'LPUSH', 'RPUSH', 'SMEMBERS', 'SADD', 'SREM', 'ZRANGE', 'ZADD',
  'CONFIG', 'CLIENT', 'FLUSHDB', 'FLUSHALL', 'QUIT', 'HELP', 'CLEAR', 'RECONNECT'
]

const REDIS_INFO_SECTIONS = ['server', 'clients', 'memory', 'persistence', 'stats', 'replication', 'cpu', 'commandstats', 'keyspace', 'all', 'default']

function keyArgCommands() {
  return {
    GET: true, SET: true, TYPE: true, TTL: true, PTTL: true, EXPIRE: true, PEXPIRE: true,
    PERSIST: true, DEL: true, UNLINK: true, EXISTS: true, MGET: true, INCR: true, DECR: true,
    HGET: true, HGETALL: true, HSET: true, HDEL: true, LRANGE: true, LPUSH: true, RPUSH: true,
    SMEMBERS: true, SADD: true, SREM: true, ZRANGE: true, ZADD: true, RENAME: true
  }
}

function dedupe(list) {
  const seen = {}
  const out = []
  ;(list || []).forEach(function (x) {
    if (!x) return
    const k = String(x).toLowerCase()
    if (seen[k]) return
    seen[k] = true
    out.push(String(x))
  })
  return out
}

export function completeRedisInput(input, ctx, cursor) {
  ctx = ctx || {}
  const val = String(input == null ? '' : input)
  const pos = (typeof cursor === 'number') ? Math.max(0, Math.min(cursor, val.length)) : val.length
  const pre = val.slice(0, pos)
  const after = val.slice(pos)
  const m = pre.match(/(\S*)$/)
  const token = m ? m[1] : ''
  const before = pre.slice(0, pre.length - token.length)
  const lowTok = token.toLowerCase()
  const wordsBefore = before.trim() ? before.trim().split(/\s+/) : []

  if (!wordsBefore.length) {
    if (!token) return { before: before, token: token, after: after, candidates: [], kind: 'cmd' }
    const list = REDIS_COMMANDS.filter(function (c) { return c.toLowerCase().indexOf(lowTok) === 0 })
    return { before: before, token: token, after: after, candidates: list, kind: 'cmd' }
  }
  const cmd = wordsBefore[0].toUpperCase()
  const argIndex = wordsBefore.length - 1
  const filters = function (list) {
    return dedupe(list).filter(function (c) { return String(c).toLowerCase().indexOf(lowTok) === 0 })
  }
  if (argIndex === 0 && (keyArgCommands()[cmd] || cmd === 'KEYS')) {
    if (cmd === 'KEYS') return { before: before, token: token, after: after, candidates: [], kind: 'key' }
    return { before: before, token: token, after: after, candidates: filters(ctx.keys || []), kind: 'key' }
  }
  if ((cmd === 'DEL' || cmd === 'UNLINK' || cmd === 'MGET' || cmd === 'EXISTS') && argIndex >= 0) {
    return { before: before, token: token, after: after, candidates: filters(ctx.keys || []), kind: 'key' }
  }
  if (cmd === 'SELECT' && argIndex === 0) {
    const nums = []
    for (let i = 0; i < 16; i++) nums.push(String(i))
    return { before: before, token: token, after: after, candidates: filters(nums), kind: 'arg' }
  }
  if (cmd === 'INFO' && argIndex === 0) {
    return { before: before, token: token, after: after, candidates: filters(REDIS_INFO_SECTIONS), kind: 'arg' }
  }
  if (cmd === 'CONFIG' && argIndex === 0) {
    return { before: before, token: token, after: after, candidates: filters(['GET', 'SET', 'REWRITE', 'RESETSTAT']), kind: 'arg' }
  }
  return { before: before, token: token, after: after, candidates: [], kind: 'arg' }
}

/* ---------- 复制辅助（clipboard 不可用时回退 execCommand） ---------- */
export async function copyToClipboard(text) {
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
    ta.style.position = 'fixed'
    ta.style.left = '-9999px'
    ta.style.opacity = '0'
    document.body.appendChild(ta)
    ta.select()
    const ok = document.execCommand('copy')
    ta.remove()
    return !!ok
  } catch (e) {
    return false
  }
}

/* ---------- 可确认列表 ---------- */
export const REDIS_QUICK = ['PING', 'DBSIZE', 'INFO server', 'SCAN 0 MATCH * COUNT 20', 'KEYS *', 'SELECT 1', 'help', 'clear']
