/**
 * 前端权限门控（真实后端 GET /api/auth/me）
 *
 * - 拉取 /api/auth/me（AbortController 超时），把后端粗粒度权限展开为 51 项细粒度权限；
 * - auth_enabled:false 或 admin/DBA 视为全权限；
 * - 后端不可达时降级为全权限并标注来源，不抛出未捕获异常；
 * - 对模块卡片与关键按钮做 DOM 门控（无权限置灰/禁用 + title 提示），支持隐藏无权限功能；
 * - 演示身份仅用于本地降级演示（不是真实登录），不改变账号信息与后端返回来源。
 */
import { reactive } from 'vue'
import { authHeaders } from './api'

export const ALL = [
  'data.read', 'data.edit', 'query.execute', 'query.cancel', 'query.explain',
  'query.build', 'query.history', 'query.favorites', 'query.snippets',
  'meta.read', 'meta.ddl', 'search', 'complete',
  'ddl:create', 'ddl:alter', 'ddl:drop', 'ddl:maintenance',
  'export', 'import', 'backup', 'restore', 'mask', 'generate', 'profile', 'dictionary', 'bi.read',
  'sync.structure', 'sync.data', 'transfer', 'schedule', 'tasks.runs',
  'admin.monitor', 'admin.processes', 'admin.kill', 'admin.vars', 'admin.locks', 'admin.slow', 'admin.connections',
  'security.users', 'security.roles', 'audit.read', 'audit.clear', 'approvals', 'privacy',
  'skills.manage', 'api-keys.manage',
  'mcp.connect', 'mcp.query', 'mcp.approval', 'mcp.resources',
  'terminal.execute'
]

export const LABELS = {
  'data.read': '数据读取', 'data.edit': '数据编辑', 'query.execute': '执行 SQL',
  'query.cancel': '取消查询', 'query.explain': '执行计划', 'query.build': '查询构建器',
  'query.history': '查询历史', 'query.favorites': '收藏 SQL', 'query.snippets': '代码片段',
  'meta.read': '元数据读取', 'meta.ddl': '查看 DDL', 'search': '对象搜索', 'complete': 'SQL 补全',
  'ddl:create': 'DDL 新建', 'ddl:alter': 'DDL 修改', 'ddl:drop': 'DDL 删除', 'ddl:maintenance': '表维护',
  'export': '导出', 'import': '导入', 'backup': '备份', 'restore': '还原', 'mask': '数据脱敏',
  'generate': '数据生成', 'profile': '数据分析', 'dictionary': '数据字典',
  'sync.structure': '结构对比 / 同步', 'sync.data': '数据同步 / 传输', 'transfer': '跨库传输',
  'schedule': '任务调度', 'tasks.runs': '任务运行历史',
  'admin.monitor': '服务器监控', 'admin.processes': '进程列表', 'admin.kill': '结束会话',
  'admin.vars': '服务器变量', 'admin.locks': '锁等待', 'admin.slow': '慢查询', 'admin.connections': '连接管理',
  'security.users': '用户管理', 'security.roles': '角色权限管理', 'audit.read': '安全与审计',
  'audit.clear': '清空审计', 'approvals': '审批', 'privacy': '隐私模式',
  'skills.manage': 'Skills / MCP 管理', 'api-keys.manage': 'API Keys 管理',
  'terminal.execute': '终端命令窗口',
  'mcp.connect': 'MCP 连接', 'mcp.query': 'MCP 查询', 'mcp.approval': 'MCP 审批', 'mcp.resources': 'MCP 资源'
}

export const MOD_PERM = {
  'sync-struct': 'sync.structure', 'sync-data': 'sync.data', 'backup': 'backup', 'import': 'import', 'export': 'export',
  'schedule': 'schedule', 'monitor': 'admin.monitor', 'security': 'audit.read', 'bi': 'bi.read', 'dictionary': 'dictionary',
  'query-builder': 'query.build', 'masking': 'mask', 'generate': 'generate', 'profile': 'profile',
  'db-users': 'security.users', 'snippets': 'query.snippets', 'models': 'meta.read',
  'api-keys': 'api-keys.manage', 'mcp-skills': 'skills.manage', 'user-roles': 'security.roles',
  'tablespace': 'ddl:maintenance', 'events': 'schedule', 'triggers': 'ddl:alter',
  'terminal': 'terminal.execute', 'sqlcmd': 'query.execute', 'rediscli': 'query.execute', 'mongosh': 'query.execute'
}

/** 关键按钮门控映射（与参考原型一致，并覆盖编辑/删除/工作台等关键按钮） */
export const CTRL = {
  '#btnNewQuery': 'query.execute',
  '#btnRun': 'query.execute',
  '#smRun': 'query.execute',
  '#fpRun': 'query.execute',
  '#tabAdd': 'query.execute',
  '#wsPill': 'query.execute',
  '#wsAdd': 'query.execute',
  '#btnExplain': 'query.explain',
  '#btnSaveSnip': 'query.snippets',
  '#btnSnippets': 'query.snippets',
  '#btnExportRes': 'export',
  '#tbExport': 'export',
  '#tbAdd': 'data.edit',
  '#tbDel': 'data.edit',
  '#tbEditLock': 'data.edit',
  '#tbCommit': 'data.edit',
  '#tbRollback': 'data.edit',
  '#tbDesign': 'ddl:alter'
}

export const DEMO_USERS = [
  { user: 'admin', role: 'DBA', label: 'admin · DBA（全部权限）', desc: 'admin · DBA（全部权限）' },
  { user: 'analyst', role: 'analyst', label: 'analyst · 只读（查询 / 剖析 / 图表）', desc: 'analyst · 只读（查询 / 剖析 / 图表）' },
  { user: 'ci-deploy', role: 'data_writer', label: 'ci-deploy · data_writer（读写 / 导出 / 备份）', desc: 'ci-deploy · data_writer（读写 / 导出 / 备份）' },
  { user: 'auditor', role: 'auditor', label: 'auditor · 审计（只读 + 审计）', desc: 'auditor · 审计（只读 + 审计）' },
  { user: 'guest', role: 'guest', label: 'guest · 无权限（全部置灰）', desc: 'guest · 无权限（全部置灰）' }
]

const DEMO_ROLE = {}
DEMO_USERS.forEach(d => { DEMO_ROLE[d.user] = d.role })

const ALL_SET = new Set(ALL)

function fullPerms() {
  const out = {}
  ALL.forEach(k => { out[k] = true })
  return out
}

function permsFromList(list) {
  const out = {}
  ;(list || []).forEach(k => { if (ALL_SET.has(k)) out[k] = true })
  return out
}

const READ_EXPANSION = [
  'data.read', 'meta.read', 'meta.ddl', 'search', 'complete', 'query.execute', 'query.explain',
  'query.cancel', 'query.build', 'query.history', 'query.favorites', 'query.snippets',
  'dictionary', 'profile', 'bi.read', 'mcp.connect', 'mcp.query', 'mcp.resources'
]
const EDIT_EXPANSION = [
  'data.edit', 'ddl:maintenance', 'export', 'import', 'backup', 'restore', 'mask',
  'generate', 'sync.structure', 'sync.data', 'transfer', 'tasks.runs', 'approvals', 'mcp.approval'
]

function addAll(out, arr) {
  arr.forEach(k => { if (ALL_SET.has(k)) out[k] = true })
}

/** 把后端粗粒度权限（data:real / data:edit / ddl:* / security:manage ...）展开为 51 项细粒度权限 */
export function expandBackendPerms(raw) {
  if (!Array.isArray(raw)) return []
  const list = raw.map(p => String(p))
  const coarse = list.some(p => /^(data:|ddl:|mask:|security:|approval:|admin:|sync\.|backup$|restore$)/.test(p))
  if (!coarse) return list.filter(p => ALL_SET.has(p))
  const out = {}
  if (list.indexOf('data:real') >= 0) addAll(out, READ_EXPANSION)
  if (list.indexOf('data:edit') >= 0) addAll(out, EDIT_EXPANSION)
  if (list.indexOf('ddl:create') >= 0) out['ddl:create'] = true
  if (list.indexOf('ddl:alter') >= 0) out['ddl:alter'] = true
  if (list.indexOf('ddl:drop') >= 0) out['ddl:drop'] = true
  if (list.indexOf('ddl:maintenance') >= 0) out['ddl:maintenance'] = true
  if (list.indexOf('mask:manage') >= 0) { out['mask'] = true; out['privacy'] = true }
  if (list.indexOf('security:manage') >= 0) {
    addAll(out, ['security.users', 'security.roles', 'audit.read', 'audit.clear', 'api-keys.manage', 'skills.manage'])
  }
  if (list.indexOf('approval:request') >= 0) { out['approvals'] = true; out['mcp.approval'] = true }
  list.forEach(p => {
    if (p.indexOf(':') < 0 || /^[a-z]+\./.test(p)) {
      if (ALL_SET.has(p)) out[p] = true
    }
  })
  return Object.keys(out)
}

function demoPerms(user) {
  if (!user) return fullPerms()
  if (user === 'guest') return {}
  const out = {}
  if (user === 'admin') return fullPerms()
  addAll(out, READ_EXPANSION)
  if (user === 'ci-deploy') addAll(out, EDIT_EXPANSION)
  if (user === 'auditor') out['audit.read'] = true
  return out
}

function readHideDenied() {
  try { return localStorage.getItem('uvcat.hideDenied') === '1' } catch (e) { return false }
}

export const P = reactive({
  ready: false,
  loading: false,
  error: '',
  auth_enabled: null,
  authenticated: false,
  user: 'local',
  role: '',
  me: { username: '', role: '', auth_enabled: null, authenticated: false, permissions: [], ok: false, source: '' },
  rawPermissions: [],
  expandedPermissions: [],
  demo: '',
  perms: fullPerms(),
  backendSource: '尚未读取 /api/auth/me（暂按全权限放行）',
  source: '尚未读取 /api/auth/me（暂按全权限放行）',
  hideDenied: readHideDenied(),
  labels: LABELS,
  MOD_PERM,
  all: ALL.slice(),
  can,
  why,
  refresh,
  apply,
  setDemo,
  setHideDenied
})

let basePerms = fullPerms()

export function can(key) {
  if (!key) return true
  if (Array.isArray(key)) return key.some(x => !!P.perms[x])
  return !!P.perms[key]
}

export function why(key) {
  const arr = Array.isArray(key) ? key : [key]
  return '无权限：需要 ' + arr.map(x => LABELS[x] ? (LABELS[x] + '（' + x + '）') : x).join(' 或 ')
}

function recomputeEffective() {
  if (P.demo && DEMO_ROLE[P.demo]) {
    P.perms = demoPerms(P.demo)
    P.source = '本地演示身份（非真实登录）：' + P.demo + ' / ' + DEMO_ROLE[P.demo]
  } else {
    P.perms = Object.assign({}, basePerms)
    P.source = P.backendSource
  }
}

export function setDemo(user) {
  P.demo = (user && DEMO_ROLE[user]) ? user : ''
  recomputeEffective()
  apply()
}

export function setHideDenied(on) {
  P.hideDenied = !!on
  try { localStorage.setItem('uvcat.hideDenied', P.hideDenied ? '1' : '0') } catch (e) {}
  apply()
}

function isFullIdentity(username, role) {
  const u = String(username || '')
  const r = String(role || '')
  return /^admin$/i.test(u) || /^(dba|admin)$/i.test(r)
}

function setBackendState(j) {
  const authEnabled = j && j.auth_enabled === false ? false : (j && j.auth_enabled === true ? true : null)
  const nested = j && j.user && typeof j.user === 'object' ? j.user : null
  let rawPerms = null
  if (j && Array.isArray(j.permissions)) rawPerms = j.permissions
  else if (j && Array.isArray(j.perms)) rawPerms = j.perms
  else if (nested && Array.isArray(nested.permissions)) rawPerms = nested.permissions
  const username = String((j && (j.username || (nested && nested.username))) || 'local')
  const role = String((j && (j.role || (nested && nested.role))) || '')
  const authenticated = !!(j && j.authenticated !== false)
  const rawList = rawPerms ? rawPerms.map(x => String(x)) : []
  let expanded
  if (authEnabled === false) expanded = ALL.slice()
  else if (isFullIdentity(username, role)) expanded = ALL.slice()
  else if (rawPerms === null) expanded = authenticated ? [] : []
  else expanded = expandBackendPerms(rawList)
  basePerms = permsFromList(expanded)
  if (expanded.length === ALL.length && (authEnabled === false || isFullIdentity(username, role))) basePerms = fullPerms()
  P.auth_enabled = authEnabled
  P.authenticated = authenticated
  P.user = username
  P.role = role
  P.me = { username, role, auth_enabled: authEnabled, authenticated, permissions: rawList, ok: !!(j && j.ok !== false), source: 'GET /api/auth/me' }
  P.rawPermissions = rawList
  P.expandedPermissions = expanded.slice()
  P.error = ''
  P.backendSource = authEnabled === false
    ? 'GET /api/auth/me（真实后端 · auth_enabled:false，本地免认证全权限）'
    : 'GET /api/auth/me（真实后端）'
  recomputeEffective()
}

function degrade(msg) {
  basePerms = fullPerms()
  P.error = msg
  P.auth_enabled = null
  P.authenticated = false
  P.user = '—'
  P.role = '—'
  P.me = { username: '—', role: '—', auth_enabled: null, authenticated: false, permissions: [], ok: false, source: msg }
  P.rawPermissions = []
  P.expandedPermissions = ALL.slice()
  P.backendSource = msg
  recomputeEffective()
}

let inflight = null

export function refresh() {
  if (inflight) return inflight
  inflight = doRefresh().finally(() => { inflight = null })
  return inflight
}

async function doRefresh() {
  P.loading = true
  let ctl = null
  let timer = null
  try {
    let init = { method: 'GET', headers: authHeaders(), credentials: 'same-origin' }
    if (typeof AbortController !== 'undefined') {
      ctl = new AbortController()
      init.signal = ctl.signal
      timer = setTimeout(() => { try { ctl.abort() } catch (e) {} }, 2500)
    }
    let r
    try {
      r = await fetch('/api/auth/me', init)
    } catch (e) {
      const timedOut = e && e.name === 'AbortError'
      degrade('降级：GET /api/auth/me 不可达（' + (timedOut ? '请求超时' : ((e && e.message) || String(e))) + '），已按全权限放行')
      return P
    }
    let text = ''
    try { text = await r.text() } catch (e) {}
    let j = null
    try { j = text ? JSON.parse(text) : null } catch (e) {}
    if (!r.ok || !j || typeof j !== 'object') {
      degrade('降级：GET /api/auth/me 返回异常（HTTP ' + r.status + '），已按全权限放行')
      return P
    }
    setBackendState(j)
    return P
  } catch (e) {
    degrade('降级：GET /api/auth/me 异常（' + ((e && e.message) || String(e)) + '），已按全权限放行')
    return P
  } finally {
    if (timer) clearTimeout(timer)
    P.loading = false
    P.ready = true
    apply()
  }
}

/* ======================= DOM gating ======================= */
let observer = null
let scheduled = false
let notifier = null

export function setNotifier(fn) { notifier = typeof fn === 'function' ? fn : null }

function notify(msg) {
  if (typeof notifier === 'function') {
    try { notifier(msg, 'i-x') } catch (e) {}
  }
}

function applyControl(el, k) {
  if (!el || !k) return
  const ok = can(k)
  el.dataset.perm = k
  if (!ok) {
    if (!el.dataset.permBaseDisabled) {
      el.dataset.permBaseDisabled = ('disabled' in el && el.disabled) ? '1' : '0'
      el.dataset.permBaseTitle = el.getAttribute('title') || ''
    }
    el.classList.add('perm-denied')
    if ('disabled' in el) el.disabled = true
    el.setAttribute('aria-disabled', 'true')
    el.title = why(k)
  } else {
    el.classList.remove('perm-denied')
    if (el.dataset.permBaseDisabled) {
      if ('disabled' in el) el.disabled = el.dataset.permBaseDisabled === '1'
      delete el.dataset.permBaseDisabled
    }
    if (el.dataset.permBaseTitle) {
      el.title = el.dataset.permBaseTitle
      delete el.dataset.permBaseTitle
    } else if (el.getAttribute('title') === why(k)) {
      el.removeAttribute('title')
    }
    el.setAttribute('aria-disabled', 'false')
  }
}

function applyModules() {
  const host = document.getElementById('modList')
  if (!host) return
  const buttons = host.querySelectorAll('.mod-btn')
  buttons.forEach(b => {
    const k = MOD_PERM[b.dataset.mod]
    if (!k) {
      b.classList.remove('perm-denied')
      delete b.dataset.perm
      if (b.dataset.permBaseDisabled) {
        b.disabled = b.dataset.permBaseDisabled === '1'
        delete b.dataset.permBaseDisabled
      }
      if (b.dataset.permBaseTitle) {
        if (b.dataset.permBaseTitle) b.title = b.dataset.permBaseTitle
        delete b.dataset.permBaseTitle
      }
      b.removeAttribute('aria-disabled')
      return
    }
    const ok = can(k)
    b.dataset.perm = k
    if (!ok) {
      if (!b.dataset.permBaseDisabled) {
        b.dataset.permBaseDisabled = b.disabled ? '1' : '0'
        b.dataset.permBaseTitle = b.getAttribute('title') || ''
      }
      b.classList.add('perm-denied')
      b.disabled = true
      b.setAttribute('aria-disabled', 'true')
      b.title = why(k) + ' · 请联系管理员在「用户角色」中授权'
    } else {
      b.classList.remove('perm-denied')
      b.setAttribute('aria-disabled', 'false')
      if (b.dataset.permBaseDisabled) {
        b.disabled = b.dataset.permBaseDisabled === '1'
        delete b.dataset.permBaseDisabled
      }
      if (b.dataset.permBaseTitle) {
        if (b.dataset.permBaseTitle) b.title = b.dataset.permBaseTitle
        delete b.dataset.permBaseTitle
      }
      b.title = '需要权限：' + (LABELS[k] || k) + '（已授权）'
    }
  })
  const hide = !!P.hideDenied
  let note = host.querySelector('.mod-empty')
  const visible = host.querySelectorAll('.mod-btn:not(.perm-denied)').length
  const total = buttons.length
  if (hide && total > 0 && visible === 0) {
    if (!note) {
      note = document.createElement('div')
      note.className = 'muted mod-empty'
      note.style.cssText = 'padding:10px 8px;font-size:12px;grid-column:1/-1'
      host.appendChild(note)
    }
    note.textContent = '当前身份在该分组没有可用功能（权限不足，已按设置隐藏无权限卡片）'
  } else if (note) {
    note.remove()
  }
  if (host.classList.contains('grid-wrap')) {
    const n = Math.max(1, hide ? visible : total)
    const cols = Math.ceil(n / 2)
    host.style.gridTemplateColumns = 'repeat(' + cols + ', minmax(0, 1fr))'
    host.style.maxWidth = (cols * 152) + 'px'
    host.style.width = '100%'
  }
}

function applyControls() {
  const selectors = Object.keys(CTRL)
  selectors.forEach(sel => {
    document.querySelectorAll(sel).forEach(el => applyControl(el, CTRL[sel]))
  })
  document.querySelectorAll('[data-perm]').forEach(el => {
    let isCtrl = false
    try {
      for (let i = 0; i < selectors.length; i++) {
        if (el.matches && el.matches(selectors[i])) { isCtrl = true; break }
      }
    } catch (e) {}
    if (isCtrl) return
    if (el.closest && el.closest('#modList')) return
    applyControl(el, el.dataset.perm)
  })
}

function pauseObserver() {
  if (observer) { try { observer.disconnect() } catch (e) {} }
}
function resumeObserver() {
  if (observer) {
    try {
      observer.observe(document.body, {
        childList: true,
        subtree: true,
        attributes: true,
        attributeFilter: ['class', 'disabled', 'title', 'data-mod', 'data-perm']
      })
    } catch (e) {}
  }
}

export function apply() {
  if (typeof document === 'undefined' || !document.body) return
  pauseObserver()
  try {
    document.body.classList.toggle('hide-denied', !!P.hideDenied)
    applyModules()
    applyControls()
  } catch (e) {
  } finally {
    resumeObserver()
  }
}

function scheduleApply() {
  if (scheduled) return
  scheduled = true
  const run = () => {
    scheduled = false
    apply()
    if (typeof window !== 'undefined') {
      try { window.dispatchEvent(new CustomEvent('uvcat:perm-applied')) } catch (e) {}
    }
  }
  if (typeof requestAnimationFrame === 'function') requestAnimationFrame(run)
  else setTimeout(run, 30)
}

function onCaptureClick(e) {
  const t = e.target && e.target.closest ? e.target.closest('.perm-denied[data-perm], #modList .mod-btn.perm-denied') : null
  if (!t) return
  const k = t.dataset.perm || MOD_PERM[t.dataset.mod]
  if (k && !can(k)) {
    e.preventDefault()
    e.stopImmediatePropagation()
    e.stopPropagation()
    notify(why(k))
  }
}

function onCaptureKeydown(e) {
  if ((e.ctrlKey || e.metaKey) && e.key === 'Enter' && !can('query.execute')) {
    e.preventDefault()
    e.stopImmediatePropagation()
    e.stopPropagation()
    notify(why('query.execute'))
  }
}

let started = false

export function startGating() {
  if (started || typeof document === 'undefined') return
  started = true
  if (typeof MutationObserver !== 'undefined' && document.body) {
    observer = new MutationObserver(scheduleApply)
    resumeObserver()
  }
  document.addEventListener('click', onCaptureClick, true)
  document.addEventListener('keydown', onCaptureKeydown, true)
  apply()
}
