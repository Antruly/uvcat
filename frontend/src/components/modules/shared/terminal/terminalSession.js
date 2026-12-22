/**
 * 终端命令窗口的会话辅助：
 * - 每个「工作台 + 连接」独立保留会话（当前目录、命令历史、输出与连接状态），
 *   内存 Map 之外同时写入 localStorage，标签切换 / 刷新后仍可恢复；
 * - 进程模式与参考页一致（独立进程（每窗口）/ 不选独立进程（当前工作台进程内）），
 *   仅用于展示与本地持久化，不伪造任何服务端执行结果；
 * - 提示符与参考页一致：<登录用户>@uvcat:<当前目录，家目录缩写为 ~>$。
 */

const PROC_MODE_KEY = 'uvcat.procMode'
const PROC_PIDS_KEY = 'uvcat.procPids'
const LOG_KINDS = { cmd: true, stdout: true, stderr: true, error: true, out: true, meta: true }

/** 与预览页 procMode 相同的本地持久化键。 */
export function readProcMode() {
  try { return localStorage.getItem(PROC_MODE_KEY) === 'shared' ? 'shared' : 'dedicated' } catch (e) { return 'dedicated' }
}

export function writeProcMode(mode) {
  const m = mode === 'shared' ? 'shared' : 'dedicated'
  try { localStorage.setItem(PROC_MODE_KEY, m) } catch (e) {}
  return m
}

function hashKey(s) {
  let h = 2166136261
  const str = String(s || '')
  for (let i = 0; i < str.length; i++) {
    h ^= str.charCodeAt(i)
    h = Math.imul(h, 16777619)
  }
  return Math.abs(h >>> 0)
}

/** 独立进程（每窗口）模式下的会话 PID（本地持久化，与参考页 uvcat.procPids 一致）。 */
export function pidFor(key) {
  try {
    const map = JSON.parse(localStorage.getItem(PROC_PIDS_KEY) || '{}') || {}
    if (!map[key]) {
      map[key] = 20000 + Math.floor(Math.random() * 40000)
      try { localStorage.setItem(PROC_PIDS_KEY, JSON.stringify(map)) } catch (e) {}
    }
    return map[key]
  } catch (e) {
    return 20000 + (hashKey(key) % 40000)
  }
}

/** 当前工作台进程 PID（与 store.js 初始化 / 持久化的工作台 pid 一致）。 */
export function workspacePid(ws) {
  if (ws && typeof ws.pid === 'number' && ws.pid > 0) return ws.pid
  return 12137
}

export function termStorageKey(userId, wsId, connId) {
  return 'uvcat.term.' + encodeURIComponent(String(userId || 'local')) + '.' +
    encodeURIComponent(String(wsId || 'ws')) + '.' + encodeURIComponent(String(connId || '__sys__'))
}

function sanitizeEntry(e) {
  if (!e || typeof e !== 'object' || !LOG_KINDS[e.kind]) return null
  const o = { kind: e.kind }
  if (typeof e.text === 'string') o.text = e.text
  if (typeof e.prompt === 'string') o.prompt = e.prompt
  if (e.ok !== undefined) o.ok = !!e.ok
  if (typeof e.exitCode === 'number') o.exitCode = e.exitCode
  if (typeof e.durationMs === 'number') o.durationMs = e.durationMs
  if (typeof e.code === 'string') o.code = e.code
  if (typeof e.status === 'number') o.status = e.status
  if (e.truncated) o.truncated = true
  return o
}

export function loadTermSession(key) {
  try {
    if (typeof localStorage === 'undefined' || !key) return null
    const raw = localStorage.getItem(key)
    if (!raw) return null
    const j = JSON.parse(raw)
    if (!j || typeof j !== 'object') return null
    const history = Array.isArray(j.history)
      ? j.history.filter(function (x) { return typeof x === 'string' }).slice(-200)
      : []
    const log = Array.isArray(j.log)
      ? j.log.map(sanitizeEntry).filter(Boolean).slice(-200)
      : []
    const last = sanitizeEntry(j.last && j.last.kind === 'meta' ? j.last : null)
    return {
      cwd: typeof j.cwd === 'string' ? j.cwd : '',
      home: typeof j.home === 'string' ? j.home : '',
      history: history,
      log: log,
      last: last,
      connected: j.connected !== false
    }
  } catch (e) {
    return null
  }
}

export function saveTermSession(key, s) {
  if (!key || !s || typeof localStorage === 'undefined') return
  const empty = !s.cwd && !s.home && !(s.history && s.history.length) && !(s.log && s.log.length)
  if (empty) {
    // 空会话（如刚重置）不写入存储，避免留下空配置
    try { localStorage.removeItem(key) } catch (e) {}
    return
  }
  try {
    const log = (s.log || []).slice(-200).map(function (e) {
      if (!e || typeof e !== 'object') return null
      const o = Object.assign({}, e)
      if (typeof o.text === 'string' && o.text.length > 20000) {
        o.text = o.text.slice(0, 20000) + '\n…（输出过长，仅保留前 20000 字符）'
      }
      return o
    }).filter(Boolean)
    const payload = {
      cwd: s.cwd || '',
      home: s.home || '',
      history: (s.history || []).slice(-200),
      log: log,
      last: s.last && s.last.kind === 'meta' ? s.last : null,
      connected: s.connected !== false,
      savedAt: Date.now()
    }
    try {
      localStorage.setItem(key, JSON.stringify(payload))
    } catch (e) {
      // 输出过大导致超出配额时，退回只保留历史与目录
      payload.log = []
      try { localStorage.setItem(key, JSON.stringify(payload)) } catch (e2) {}
    }
  } catch (e) {}
}

const SAVE_TIMERS = new Map()

export function scheduleTermSave(s, delay) {
  if (!s || !s.storageKey) return
  const prev = SAVE_TIMERS.get(s.storageKey)
  if (prev) clearTimeout(prev)
  const t = setTimeout(function () {
    SAVE_TIMERS.delete(s.storageKey)
    saveTermSession(s.storageKey, s)
  }, typeof delay === 'number' ? delay : 250)
  SAVE_TIMERS.set(s.storageKey, t)
}

export function flushTermSave(s) {
  if (!s || !s.storageKey) return
  const prev = SAVE_TIMERS.get(s.storageKey)
  if (prev) { clearTimeout(prev); SAVE_TIMERS.delete(s.storageKey) }
  saveTermSession(s.storageKey, s)
}

export function clearTermSaved(s) {
  if (!s || !s.storageKey) return
  const prev = SAVE_TIMERS.get(s.storageKey)
  if (prev) { clearTimeout(prev); SAVE_TIMERS.delete(s.storageKey) }
  try { if (typeof localStorage !== 'undefined') localStorage.removeItem(s.storageKey) } catch (e) {}
}

/** 参考页提示符：<user>@uvcat:<cwd，家目录缩写为 ~>$ */
export function promptFor(user, cwd, home) {
  const u = user || 'local'
  let p = '~'
  if (cwd) {
    if (home && cwd === home) p = '~'
    else if (home && cwd.indexOf(home + '/') === 0) p = '~' + cwd.slice(home.length)
    else p = cwd
  }
  return u + '@uvcat:' + p + '$'
}

/** 仅由 cd 组成的命令：交给后端真实执行 `cd ... && pwd` 并更新会话目录。 */
export function isCdOnly(cmd) {
  return /^cd(?:\s+[^;&|<>`$()]*)?$/.test(String(cmd || '').trim())
}

export function isClearCmd(cmd) {
  return String(cmd || '').trim().toLowerCase() === 'clear'
}

export function isHelpCmd(cmd) {
  const c = String(cmd || '').trim()
  return /^(help|\?)$/i.test(c) || c === '\\?'
}

export function isHistoryCmd(cmd) {
  return /^history$/i.test(String(cmd || '').trim())
}

export function isReconnectCmd(cmd) {
  const c = String(cmd || '').trim()
  return c === '\\c' || /^reconnect$/i.test(c)
}

export function isDisconnectCmd(cmd) {
  const c = String(cmd || '').trim()
  return c === '\\q' || /^quit$/i.test(c)
}

export const TERMINAL_HELP_LINES = [
  '终端命令窗口（真实虚拟控制台 · 服务端本机 shell（Linux bash / Windows PowerShell） · POST /api/terminal/exec）可用命令：',
  '  help / ?                    显示本帮助',
  '  pwd / ls [-la] / whoami     执行真实系统命令（原样返回 stdout / stderr / 退出码）',
  '  cd <dir>                    切换当前目录（经 /api/terminal/exec 真实验证，并保留在本会话）',
  '  echo / date / uname / cat ...   任意 shell 命令经 POST /api/terminal/exec 真实执行',
  '  mysql / psql / redis-cli / mongosh / mysqldump / uvcat ...   由本机 shell 真实执行（未安装时返回真实 127 与 stderr）',
  '  history                     显示本会话命令历史（输入框 ↑ / ↓ 也可浏览）',
  '  clear                       清屏（快捷键 Ctrl+L）',
  '  \\q / quit                   断开终端会话（输入 \\c 或点击「重新连接」恢复）',
  '  \\c / reconnect              重新连接（经 POST /api/terminal/exec 真实校验）',
  '提示：终端默认仅 DBA / terminal.execute 授权；每个连接 / 工作台分别保留当前目录、命令历史与输出。'
]
