import { reactive } from 'vue'
import { api, enc, rawFetch, isExpiredPasswordError } from './api'
import { DB_TYPES, DB_ICONS, TYPE_NAME, dbType } from './dbicons'
import { fmtElapsed } from './format'
import * as TB from './table'
import { MOD_PERM, can as permCan, why as permWhy } from './perm'

export { DB_TYPES, DB_ICONS, TYPE_NAME, dbType }

export const MODS = [
  ['sync-struct', '结构对比', 'i-copy', '#8ea2ff'],
  ['sync-data', '数据同步', 'i-refresh', '#4ce3d0'],
  ['transfer', '数据传输', 'i-refresh', '#60a5fa'],
  ['backup', '备份与还原', 'i-down', '#ffb86b'],
  ['import', '导入向导', 'i-plus-tab', '#6ee7a8'],
  ['export', '导出', 'i-down', '#c18bff'],
  ['schedule', '任务调度', 'i-hist', '#ffd166'],
  ['monitor', '服务器监控', 'i-flask', '#ff7b8a'],
  ['api-keys', 'API Keys', 'i-key', '#f472b6'],
  ['mcp-skills', 'MCP / Skills', 'i-cat', '#8ea2ff'],
  ['security', '安全与审计', 'i-key', '#f472b6'],
  ['bi', 'BI 图表', 'i-tb', '#7dd3fc'],
  ['dictionary', '数据字典', 'i-tb', '#a3e635'],
  ['query-builder', '查询构建器', 'i-plan', '#7dd3fc'],
  ['masking', '数据脱敏', 'i-key', '#f472b6'],
  ['generate', '数据生成', 'i-plus-tab', '#6ee7a8'],
  ['profile', '数据剖析', 'i-flask', '#ffd166'],
  ['snippets', '代码片段', 'i-copy', '#c18bff'],
  ['models', '数据模型', 'i-db', '#8ea2ff'],
  ['db-users', '数据库用户', 'i-key', '#9b8cff'],
  ['user-roles', '用户角色', 'i-key', '#a78bfa'],
  ['tablespace', '表空间', 'i-db', '#7dd3fc'],
  ['events', '事件', 'i-ev', '#ffd166'],
  ['triggers', '触发器', 'i-tr', '#ff7b8a'],
  ['terminal', '终端命令窗口', 'i-proc', '#4ade80'],
  ['sqlcmd', 'SQL 命令窗口', 'i-play', '#34d399'],
  ['rediscli', 'Redis 命令窗口', 'i-db', '#ff7b8a'],
  ['mongosh', 'MongoDB 命令窗口', 'i-db', '#6ee7a8'],
  ['help-about', '帮助与关于', 'i-github', '#8ea2ff'],
  ['server-settings', '服务设置', 'i-key', '#38bdf8'],
  ['storage-cleaner', '资源清理', 'i-storage', '#34d399'],
  ['sqldump', '导出 SQL 文件', 'i-down', '#f59e0b']
]

export const SYS_MODS = ['user-roles', 'api-keys', 'mcp-skills', 'security', 'schedule', 'snippets', 'models', 'bi', 'terminal', 'server-settings', 'storage-cleaner', 'help-about']

export const DB_CAPS = {
  mysql: ['sync-struct', 'sync-data', 'transfer', 'backup', 'import', 'export', 'sqldump', 'monitor', 'dictionary', 'query-builder', 'masking', 'generate', 'profile', 'db-users', 'tablespace', 'events', 'triggers', 'sqlcmd', 'help-about'],
  mariadb: ['sync-struct', 'sync-data', 'transfer', 'backup', 'import', 'export', 'sqldump', 'monitor', 'dictionary', 'query-builder', 'masking', 'generate', 'profile', 'db-users', 'tablespace', 'events', 'triggers', 'sqlcmd', 'help-about'],
  postgres: ['sync-struct', 'sync-data', 'transfer', 'backup', 'import', 'export', 'sqldump', 'monitor', 'dictionary', 'query-builder', 'masking', 'generate', 'profile', 'db-users', 'tablespace', 'triggers', 'sqlcmd', 'help-about'],
  oracle: ['sync-struct', 'sync-data', 'transfer', 'backup', 'import', 'export', 'sqldump', 'monitor', 'dictionary', 'query-builder', 'masking', 'generate', 'profile', 'db-users', 'tablespace', 'triggers', 'sqlcmd', 'help-about'],
  sqlserver: ['sync-struct', 'sync-data', 'transfer', 'backup', 'import', 'export', 'sqldump', 'monitor', 'dictionary', 'query-builder', 'masking', 'generate', 'profile', 'db-users', 'tablespace', 'triggers', 'sqlcmd', 'help-about'],
  sqlite: ['sync-struct', 'sync-data', 'transfer', 'backup', 'import', 'export', 'sqldump', 'dictionary', 'query-builder', 'masking', 'generate', 'profile', 'triggers', 'sqlcmd', 'help-about'],
  redis: ['backup', 'import', 'export', 'sqldump', 'monitor', 'db-users', 'sync-data', 'rediscli', 'help-about'],
  mongo: ['sync-data', 'backup', 'import', 'export', 'sqldump', 'monitor', 'db-users', 'mongosh', 'help-about']
}

export const MOD_TITLE = {}
MODS.forEach(m => { MOD_TITLE[m[0]] = m[1] })
MOD_TITLE.redis = 'Redis 工作台'
MOD_TITLE.mongo = 'MongoDB 工作台'

const LAYOUT_DEFAULT = { objects: 'left', modules: 'top', history: 'right', details: 'right' }
const SIZE_DEFAULT = { left: 264, right: 300, top: 0, bottom: 0 }
const WS_KEY = 'uvcat.ws'
export const WS_MAX = 5
export const SYS_ID = '__sys__'

function readJson(key, fallback) {
  try { const v = JSON.parse(localStorage.getItem(key) || 'null'); return v == null ? fallback : v } catch (e) { return fallback }
}

function sanitizeTab(tab) {
  if (!tab || typeof tab !== 'object') return tab
  const out = {}
  const drop = ['_edits', '_delSet', '_selSet', '_cellMap', '_cellAnchor', '_colSels', '_rows',
    'result', 'error', 'ran', 'canceled', 'running', '_runToken', '_running', 'lastRun', 'explain', 'explainOpen',
    'rows', 'columns', '_drawnRows', '_origOrder', '_cellMap', '_rowAnchor', '_colSel', '_colAnchorCol']
  for (const k of Object.keys(tab)) {
    if (drop.includes(k) || (k[0] === '_' && k !== '__owner')) continue
    out[k] = tab[k]
  }
  if (out.pending !== undefined && !Array.isArray(out.pending)) delete out.pending
  return out
}

function normKind(k) {
  const s = String(k || 'mysql').toLowerCase()
  if (s === 'mongodb') return 'mongo'
  if (s === 'postgres' || s === 'postgresql') return 'postgres'
  if (s === 'mssql' || s === 'sqlserver') return 'sqlserver'
  if (s === 'mariadb') return 'mariadb'
  if (s === 'sqlite') return 'sqlite'
  if (s === 'redis') return 'redis'
  if (s === 'oracle') return 'oracle'
  return 'mysql'
}

export const S = reactive({
  ready: false,
  connections: [],
  curConnId: '',
  layout: Object.assign({}, LAYOUT_DEFAULT, readJson('uvcat.layout', {})),
  sizes: Object.assign({}, SIZE_DEFAULT, readJson('uvcat.sizes', {})),
  theme: localStorage.getItem('uvcat.theme') || 'dark',
  ws: null,
  restorePrompt: { open: false, busy: false, savedWs: '', savedTree: null, newInstance: '', oldInstance: '' },
  connBarHidden: localStorage.getItem('uvcat.connbar') === '0',
  rightDockCollapsed: localStorage.getItem('uvcat.rightDockCollapsed') === '1',
  leftDockCollapsed: localStorage.getItem('uvcat.leftDockCollapsed') === '1',
  topBtnsCollapsed: (() => {
    const v = localStorage.getItem('uvcat.topBtnsCollapsed')
    if (v === '1') return true
    if (v === '0') return false
    return typeof window !== 'undefined' && window.innerWidth < 1360
  })(),
  hidden: null,
  treeFilter: '',
  treeSel: '',
  treeCurDb: null,
  previewObj: null,
  previewCols: {},
  history: [],
  historyTotal: 0,
  connModal: { open: false, conn: null },
  pwdFix: { open: false, conn: null, msg: '' },
  wsNew: { open: false },
  sqlExport: { open: false, opts: null },
  ddlModal: { open: false, title: '', subtitle: '', content: '', error: '', loading: false, endpoint: '' },
  confirmModal: { open: false, title: '', msg: '', detail: '', target: '', action: '', okText: '确认', danger: true, ack: false, resolve: null },
  createModal: { open: false, connId: '', schema: '', mode: '', title: '' },
  objDesign: { open: false, connId: '', schema: '', type: '', name: '', loading: false, error: '', content: '', previewSql: '', previewError: '', applying: false, previewing: false },
  toasts: [],
  connPop: false,
  wsMenu: false,
  dockMenu: null,
  dragName: null,
  moduleMode: 'db',
  mobOpen: null,
  mobSheet: '',
  globalQuery: '',
  globalOpen: false,
  layoutRev: 0,
  cursor: 'Ln 1, Col 1',
  tx: { connId: '', autocommit: true, in_transaction: false, since_ms: 0, supported: true, loaded: false },
  txBusy: false
})

export function toast(msg, icon) {
  const id = Math.random().toString(36).slice(2)
  S.toasts.push({ id, msg, icon: icon || 'i-check' })
  setTimeout(() => { S.toasts = S.toasts.filter(x => x.id !== id) }, 2400)
}

/* ======================= theme ======================= */
export function setTheme(t) {
  S.theme = t === 'light' ? 'light' : 'dark'
  localStorage.setItem('uvcat.theme', S.theme)
  document.documentElement.dataset.theme = S.theme
}
export function toggleTheme() { setTheme(S.theme === 'dark' ? 'light' : 'dark') }

/* ======================= layout / docking ======================= */
function persistLayout() {
  try { localStorage.setItem('uvcat.layout', JSON.stringify(S.layout)) } catch (e) {}
}
export function applyLayout() {
  persistLayout()
  S.layoutRev++
}
export function panelVisible(name) {
  if (S.layout[name] === 'hidden') return false
  const z = S.layout[name]
  if (z === 'left' && S.leftDockCollapsed) return false
  if (z === 'right' && S.rightDockCollapsed) return false
  return true
}
export function togglePanel(name) {
  if (panelVisible(name)) {
    S.layout[name + 'Prev'] = S.layout[name]
    S.layout[name] = 'hidden'
    applyLayout()
    return
  }
  const z0 = S.layout[name] !== 'hidden' ? S.layout[name] : (S.layout[name + 'Prev'] || LAYOUT_DEFAULT[name] || 'left')
  if (S.layout[name] === 'hidden') S.layout[name] = z0
  if (z0 === 'left') toggleLeftDock(false)
  else if (z0 === 'right') toggleRightDock(false)
  applyLayout()
}
export function setPanelZone(name, zone) {
  if (zone === 'top' && name === 'history') { toast('历史面板不能停靠顶部', 'i-x'); return false }
  if (zone === 'hidden') { S.layout[name + 'Prev'] = S.layout[name]; S.layout[name] = 'hidden' } else {
    if (S.layout[name] === 'hidden') delete S.layout[name + 'Prev']
    S.layout[name] = zone
  }
  applyLayout()
  return true
}
export function resetLayout() {
  Object.keys(LAYOUT_DEFAULT).forEach(k => { S.layout[k] = LAYOUT_DEFAULT[k]; delete S.layout[k + 'Prev'] })
  applyLayout()
}
export function toggleRightDock(collapsed) {
  S.rightDockCollapsed = typeof collapsed === 'boolean' ? collapsed : !S.rightDockCollapsed
  try { localStorage.setItem('uvcat.rightDockCollapsed', S.rightDockCollapsed ? '1' : '0') } catch (e) {}
}
export function toggleLeftDock(collapsed) {
  S.leftDockCollapsed = typeof collapsed === 'boolean' ? collapsed : !S.leftDockCollapsed
  try { localStorage.setItem('uvcat.leftDockCollapsed', S.leftDockCollapsed ? '1' : '0') } catch (e) {}
}
export function toggleTopBtns(collapsed) {
  S.topBtnsCollapsed = typeof collapsed === 'boolean' ? collapsed : !S.topBtnsCollapsed
  try { localStorage.setItem('uvcat.topBtnsCollapsed', S.topBtnsCollapsed ? '1' : '0') } catch (e) {}
}
export function saveSizes() {
  try { localStorage.setItem('uvcat.sizes', JSON.stringify(S.sizes)) } catch (e) {}
}
export function zoneLabel(z) { return { left: '左侧', right: '右侧', top: '顶部', bottom: '底部' }[z] || z }
export function panelLabel(name) { return { objects: '对象树', modules: '功能菜单', history: '历史面板', details: '预览面板' }[name] || name }

/* ======================= connections ======================= */
export function connById(id) { return S.connections.find(c => c.id === id) }
export function activeConn() { return connById(S.curConnId) || S.connections[0] || null }

/** 任意连接/查询错误若为 MySQL 密码过期，弹出全局修改密码对话框。 */
export function notifyConnectionError(conn, msg) {
  if (!conn || !isExpiredPasswordError(msg)) return false
  const target = (conn.name && connById(conn.name)) || conn
  S.pwdFix = { open: true, conn: target, msg: String(msg || '') }
  return true
}

export async function loadConnections() {
  const j = await api('/api/connections')
  if (!j || j.ok === false) throw new Error((j && j.error) || '读取连接失败')
  const list = j.connections || []
  const next = list.map(c => {
    const kind = normKind(c.kind)
    const old = S.connections.find(o => o.id === c.name)
    const node = old || { open: false, children: [], _loaded: false, _loading: false, _error: '' }
    node.id = c.name
    node.name = c.name
    node.group = c.group || ''
    node.color = c.color || ''
    node.db = kind
    node.label = TYPE_NAME[kind] || c.kind || kind
    node.kind = kind === 'sqlite'
      ? (TYPE_NAME[kind] + (c.database ? ' · ' + c.database : ''))
      : (TYPE_NAME[kind] + ' · ' + (c.host || '127.0.0.1') + (c.port ? ':' + c.port : ''))
    node.host = c.host || ''
    node.port = c.port || ''
    node.user = c.user || ''
    node.dbname = c.database || ''
    node.has_password = !!c.has_password
    node.auto_reconnect = !!c.auto_reconnect
    node.charset = c.charset || ''
    node.ssl_mode = c.ssl_mode || ''
    node.ssl_ca = c.ssl_ca || ''
    node.ssl_cert = c.ssl_cert || ''
    node.ssl_key = c.ssl_key || ''
    node.init_sql = c.init_sql || ''
    node.status = 'ok'
    node.type = 'connection'
    return node
  })
  S.connections = next
  if (!S.curConnId || !connById(S.curConnId)) S.curConnId = next[0] ? next[0].id : ''
}

export async function ensureOpen(conn) {
  if (!conn) throw new Error('未选择连接')
  if (conn._cid) return conn._cid
  if (conn._opening) return conn._opening
  conn._opening = (async () => {
    const body = { name: conn.name }
    const p = conn._password || localStorage.getItem('uvcat.pass.' + conn.name) || ''
    if (p) body.password = p
    const j = await api('/api/connections/open', { method: 'POST', body })
    if (!j || !j.ok || !j.connection_id) {
      const msg = (j && j.error) || '打开连接失败'
      notifyConnectionError(conn, msg)
      throw new Error(msg)
    }
    conn._cid = j.connection_id
    return conn._cid
  })()
  try { return await conn._opening } finally { conn._opening = null }
}

function clearSchemaCache(conn) {
  if (!conn) return
  if (S._schemaSync) delete S._schemaSync[conn.id]
  if (S._schemaCid) delete S._schemaCid[conn.id]
}

/** 判断接口错误是否属于连接/会话已断（可重连恢复），区别于普通 SQL 错误。 */
export function isDisconnectMessage(msg) {
  const s = String(msg || '').toLowerCase()
  if (!s) return false
  return /unknown connection|unknown_connection|disconnected|not connected|not open|连接没打开|没有打开|gone away|lost connection|server has gone away|server closed the connection|connection (was )?(closed|reset|refused|aborted|dropped)|broken pipe|unexpected eof|\beof\b|mysql.*(2006|2013|2014|2003|4031|1040|1053)|重连失败|连接已断|连接断开|连接失效|会话.*(断|失效)|未连接|无法连接|通信.*(断|失败)/i.test(s)
}

export function isDisconnectResponse(j) {
  if (!j || j.ok !== false) return false
  const code = String(j.code || '').toLowerCase()
  if (code === 'unknown_connection' || code === 'disconnected' || code === 'connection_lost' || code === 'ssh_tunnel_down') return true
  return isDisconnectMessage(j.error || j.message || '')
}

/** 会话断线恢复：先尝试 /api/reconnect 保持原 connection_id；uvcat 重启导致会话不存在时按保存的连接重开。 */
export async function recoverConnection(conn) {
  if (!conn) throw new Error('未选择连接')
  const oldCid = conn._cid || ''
  if (oldCid) {
    let j = null
    for (let attempt = 0; attempt < 3; attempt++) {
      try {
        j = await api('/api/reconnect', { method: 'POST', body: { connection_id: oldCid } })
      } catch (e) {
        throw e
      }
      if (j && j.ok) {
        clearSchemaCache(conn)
        return oldCid
      }
      if (j && j.code === 'reconnect_failed') {
        // 数据库刚重启时可能短暂连不上：稍等重试几次再报错
        if (attempt < 2) { await new Promise((resolve) => setTimeout(resolve, 400)); continue }
        const rmsg = (j && j.error) || '重新连接失败'
        notifyConnectionError(conn, rmsg)
        throw new Error(rmsg)
      }
      break
    }
    // unknown connection 等：后端会话已不存在，清掉旧 id 走重新打开
    try { await api('/api/disconnect', { method: 'POST', body: { connection_id: oldCid } }) } catch (e) {}
  }
  conn._cid = ''
  conn._opening = null
  clearSchemaCache(conn)
  return await ensureOpen(conn)
}

async function connGetJson(conn, path, params) {
  let cid = await ensureOpen(conn)
  const q = (id) => path + '?' + enc(Object.assign({ connection_id: id }, params || {}))
  let j = await api(q(cid))
  if (j && j.ok === false && isDisconnectResponse(j)) {
    cid = await recoverConnection(conn)
    j = await api(q(cid))
  }
  return { j, cid }
}

export function closeConnSessions() {
  S.connections.forEach(c => { c._cid = '' })
  S._schemaSync = {}
  S._schemaCid = {}
}

export async function testConnection(spec) {
  const j = await api('/api/connect', { method: 'POST', body: spec })
  if (j && j.ok && j.connection_id) {
    try { await api('/api/disconnect', { method: 'POST', body: { connection_id: j.connection_id } }) } catch (e) {}
  }
  return j || { ok: false, error: '无响应' }
}

export async function saveConnection(spec, editingName) {
  const path = editingName ? '/api/connections/update' : '/api/connections'
  const j = await api(path, { method: 'POST', body: spec })
  if (j && j.ok) await loadConnections()
  return j
}

export async function deleteConnection(name) {
  const j = await api('/api/connections/delete', { method: 'POST', body: { name } })
  if (j && j.ok) {
    S.connections = S.connections.filter(c => c.id !== name)
    if (S.curConnId === name) S.curConnId = S.connections[0] ? S.connections[0].id : ''
    // remove contexts referencing the deleted connection from all workspaces
    const ws = S.ws
    if (ws) {
      ws.list.forEach(w => {
        const before = w.connTabs.length
        w.connTabs = w.connTabs.filter(c => c.connId !== name)
        if (w.activeConn === name) w.activeConn = w.connTabs[0] ? w.connTabs[0].connId : SYS_ID
        if (w.connTabs.length !== before) ensureSysCtx(w)
      })
      if (S.hidden) buildHidden()
      wsSave()
    }
  }
  return j
}

/* ======================= object tree ======================= */
function capNames(kind) {
  return { mysql: 'MySQL', mariadb: 'MariaDB', postgres: 'PostgreSQL', oracle: 'Oracle', sqlserver: 'SQL Server', sqlite: 'SQLite', redis: 'Redis', mongo: 'MongoDB' }[kind] || kind
}

export async function toggleConnTree(conn) {
  if (conn.open) { conn.open = false; return }
  conn.open = true
  if (conn._loaded) return
  conn._loading = true; conn._error = ''
  try {
    await ensureOpen(conn)
    if (conn.db === 'mongo') {
      const dbName = conn.dbname || 'admin'
      conn.children = [{ type: 'db', name: dbName, open: false, children: null, _loaded: false }]
    } else if (conn.db === 'redis') {
      const dbName = 'db' + (conn.dbname || '0')
      conn.children = [{ type: 'db', name: dbName, open: false, children: null, _loaded: false }]
    } else if (conn.db === 'sqlserver') {
      const { j } = await connGetJson(conn, '/api/meta/databases')
      if (!j || j.ok === false) throw new Error((j && j.error) || '读取数据库列表失败')
      const dbs = (j.databases || []).map(x => typeof x === 'string' ? { name: x, is_system: false } : x).filter(x => x && x.name)
      const mkDb = d => ({ type: 'db', name: d.name, database: d.name, isSystem: !!d.is_system, state: d.state || '', open: false, children: null, _loaded: false })
      const sys = dbs.filter(d => d.is_system)
      const user = dbs.filter(d => !d.is_system)
      conn.children = []
      if (sys.length) conn.children.push({ type: 'group', name: '系统数据库', open: true, children: sys.map(mkDb) })
      conn.children.push({ type: 'group', name: '数据库', open: true, children: user.map(mkDb) })
    } else {
      const { j } = await connGetJson(conn, '/api/meta/schemas')
      if (!j || j.ok === false) throw new Error((j && j.error) || '读取数据库列表失败')
      const schemas = (j.schemas || []).map(x => typeof x === 'string' ? x : x.name).filter(Boolean)
      if (conn.dbname && schemas.includes(conn.dbname)) {
        schemas.sort((a, b) => (a === conn.dbname ? -1 : (b === conn.dbname ? 1 : 0)))
      }
      const rawSchemas = (j.schemas || [])
      conn.children = rawSchemas.map(x => {
        const o = (typeof x === 'string') ? { name: x } : x
        return { type: 'db', name: o.name, charset: o.charset || '', collation: o.collation || '', open: false, children: null, _loaded: false }
      }).filter(x => x.name)
    }
    conn._loaded = true
  } catch (e) {
    conn._error = e.message || String(e)
    notifyConnectionError(conn, conn._error)
    conn.open = false
  } finally { conn._loading = false }
}

function group(name, children) {
  return { type: 'group', name, count: children.length, open: false, children }
}

function objectComment(raw) {
  if (!raw || typeof raw !== 'object') return ''
  const v = raw.comment != null && raw.comment !== '' ? raw.comment
    : (raw.remarks != null && raw.remarks !== '' ? raw.remarks
      : (raw.description != null && raw.description !== '' ? raw.description : ''))
  return v == null ? '' : String(v)
}

export async function toggleDbNode(conn, dbNode) {
  if (dbNode.open) { dbNode.open = false; return }
  if (!dbNode._loaded) {
    dbNode._loading = true; dbNode._error = ''
    try {
      let cid = await ensureOpen(conn)
      if (conn.db === 'mongo') {
        const j = await api('/api/mongo/collections?' + enc({ connection_id: cid }))
        if (!j || j.ok === false) throw new Error((j && j.error) || '读取集合失败')
        const cols = (j.collections || []).map(x => typeof x === 'string' ? x : x.name).filter(Boolean)
        dbNode.children = [group('集合', cols.map(n => ({ type: 'table', name: n, mongo: true })))]
      } else if (conn.db === 'redis') {
        const j = await api('/api/redis/keys?' + enc({ connection_id: cid, count: 200 }))
        if (!j || j.ok === false) throw new Error((j && j.error) || '读取键失败')
        const keys = (j.keys || []).map(x => typeof x === 'string' ? x : x.key).filter(Boolean)
        dbNode.children = [group('键', keys.map(n => ({ type: 'key', name: n })))]
      } else if (conn.db === 'sqlserver') {
        const database = dbNode.database || dbNode.name
        const base = { connection_id: cid, database, schema: '' }
        const eps = ['tables', 'views', 'routines', 'triggers']
        const res = await Promise.all(eps.map(ep => api('/api/meta/' + ep + '?' + enc(base)).catch(e => ({ ok: false, error: e.message }))))
        const by = {}
        eps.forEach((ep, i) => { by[ep] = res[i] })
        const withCtx = (x, type, extra) => {
          const raw = (typeof x === 'string') ? { name: x } : (x || {})
          if (!raw.name) return null
          const schema = raw.schema || 'dbo'
          return Object.assign({ type, name: raw.name, schema, database, label: schema + '.' + raw.name, comment: objectComment(raw) }, extra ? extra(raw) : {})
        }
        // tables 里包含 BASE TABLE 与 VIEW：只保留基表
        const tableRows = (by.tables && by.tables.tables) || []
        const tables = tableRows.filter(x => typeof x === 'string' || !x.type || String(x.type).toUpperCase() === 'BASE TABLE')
          .map(x => withCtx(x, 'table')).filter(Boolean)
        const views = ((by.views && by.views.views) || []).map(x => withCtx(x, 'view', raw => ({ definition: raw.definition || '', updatable: raw.updatable || '' }))).filter(Boolean)
        const fns = ((by.routines && by.routines.routines) || []).map(x => withCtx(x, 'fn', raw => ({ routineType: raw.type || '', ddl: raw.ddl || '' }))).filter(Boolean)
        const trs = ((by.triggers && by.triggers.triggers) || []).map(x => withCtx(x, 'tr', raw => ({ table: raw.table || '', timing: raw.timing || '', event: raw.event || '', statement: raw.statement || '', ddl: raw.ddl || '' }))).filter(Boolean)
        dbNode.children = [
          group('表', tables), group('视图', views), group('存储过程', fns), group('触发器', trs)
        ]
      } else {
        const base = { connection_id: cid, schema: dbNode.name }
        let eps = ['tables', 'views', 'routines', 'triggers']
        if (conn.db === 'mysql' || conn.db === 'mariadb') eps.push('events')
        if (conn.db === 'sqlite') eps = ['tables', 'views', 'triggers']
        const loadAll = () => Promise.all(eps.map(ep => api('/api/meta/' + ep + '?' + enc(base)).catch(e => ({ ok: false, error: e.message }))))
        let res = await loadAll()
        if (res.some(x => x && x.ok === false && isDisconnectResponse(x))) {
          cid = await recoverConnection(conn)
          base.connection_id = cid
          res = await loadAll()
        }
        const by = {}
        eps.forEach((ep, i) => { by[ep] = res[i] })
        const groups = []
        const tableRows = (by.tables && by.tables.tables) || []
        const tables = tableRows.filter(x => typeof x === 'string' || !x.type || String(x.type).toUpperCase() === 'BASE TABLE')
          .map(x => typeof x === 'string' ? { type: 'table', name: x, comment: '' } : { type: 'table', name: x.name, comment: objectComment(x) })
          .filter(x => x.name)
        const viewRows = (by.views && by.views.views) || []
        const routineRows = (by.routines && by.routines.routines) || []
        const triggerRows = (by.triggers && by.triggers.triggers) || []
        const eventRows = (by.events && by.events.events) || []
        groups.push(group('表', tables))
        groups.push(group('视图', viewRows.map(x => typeof x === 'string' ? { type: 'view', name: x, comment: '' } : { type: 'view', name: x.name, comment: objectComment(x), definition: x.definition || '', updatable: x.updatable || '' })))
        if (conn.db !== 'sqlite') groups.push(group('存储过程', routineRows.map(x => typeof x === 'string' ? { type: 'fn', name: x, comment: '' } : { type: 'fn', name: x.name, comment: objectComment(x), routineType: x.type || '', ddl: x.ddl || '' })))
        groups.push(group('触发器', triggerRows.map(x => typeof x === 'string' ? { type: 'tr', name: x, comment: '' } : { type: 'tr', name: x.name, comment: objectComment(x), table: x.table || '', timing: x.timing || '', event: x.event || '', statement: x.statement || '', ddl: x.ddl || '' })))
        if (conn.db === 'mysql' || conn.db === 'mariadb') groups.push(group('事件', eventRows.map(x => typeof x === 'string' ? { type: 'ev', name: x, comment: '' } : { type: 'ev', name: x.name, status: x.status || '', ddl: x.ddl || '', body: x.body || '', comment: objectComment(x) })))
        dbNode.children = groups
      }
      dbNode._loaded = true
    } catch (e) {
      dbNode._error = e.message || String(e)
      notifyConnectionError(conn, dbNode._error)
    } finally { dbNode._loading = false }
  }
  dbNode.open = !dbNode.open
}

export function toggleGroup(node) { node.open = !node.open }

export function treeContextOf(conn, node, dbName) {
  if (!conn || !node) return { connId: conn ? conn.id : '', name: '', database: '', dbName: '' }
  const eng = String(conn.db || '').toLowerCase()
  const isMssql = eng === 'sqlserver' || eng === 'mssql'
  const isSqlite = eng === 'sqlite'
  let name = ''
  let database = ''
  let outDbName = ''
  if (node.type === 'connection') {
    if (isMssql) {
      database = conn.dbname || 'master'
      name = 'dbo'
      outDbName = database
    } else if (isSqlite) {
      name = 'main'
      outDbName = 'main'
    } else {
      name = conn.dbname || ''
      outDbName = name
    }
  } else if (isMssql) {
    database = node.database || (node.type === 'db' ? node.name : '') || dbName || conn.dbname || 'master'
    name = node.schema || 'dbo'
    outDbName = database
  } else {
    if (node.type === 'db') {
      name = node.name || dbName || conn.dbname || (isSqlite ? 'main' : '')
      outDbName = name
    } else if (node.type === 'connection') {
      name = conn.dbname || (isSqlite ? 'main' : '')
      outDbName = name
    } else {
      const fallback = dbName || node.schema || node.database || conn.dbname || (isSqlite ? 'main' : '')
      name = node.schema || fallback
      outDbName = fallback || name
    }
  }
  return { connId: conn.id, name, database, dbName: outDbName }
}

const schemaPending = new Map()

/** 标签页自身的数据库：查询页默认空（仅从指定库打开/手动选择才填写），表页用表所属库。 */
export function resolveTabDatabase(conn, tab) {
  if (!conn || !tab) return ''
  if (tab.type === 'query') return String(tab.database || '')
  if (tab.type === 'table') return String(tab.db || tab.database || '')
  return String(tab.database || tab.db || '')
}

/** 真实执行 USE，并等待后端完成；MySQL/MariaDB 之外直接跳过。 */
export async function applySessionSchema(conn, target) {
  if (!conn) return { ok: false, error: '连接不存在' }
  const eng = String(conn.db || '').toLowerCase()
  if (eng !== 'mysql' && eng !== 'mariadb') return { ok: true, supported: false }
  const db = String(target || '').trim()
  if (!db) return { ok: false, code: 'no_database', error: '未选择数据库' }
  const cid = await ensureOpen(conn)
  S._schemaSync = S._schemaSync || {}
  S._schemaCid = S._schemaCid || {}
  if (S._schemaSync[conn.id] === db && S._schemaCid[conn.id] === cid) {
    return { ok: true, schema: db, supported: true }
  }
  const key = cid + '|' + db
  if (schemaPending.has(key)) return schemaPending.get(key)
  const p = (async () => {
    let cid0 = cid
    let j = await api('/api/connections/use', { method: 'POST', body: { connection_id: cid0, schema: db } })
    if ((!j || j.ok === false) && isDisconnectResponse(j)) {
      try {
        cid0 = await recoverConnection(conn)
        j = await api('/api/connections/use', { method: 'POST', body: { connection_id: cid0, schema: db } })
      } catch (e) {
        return { ok: false, error: String((e && e.message) || e) }
      }
    }
    if (j && j.ok !== false) {
      S._schemaSync[conn.id] = db
      S._schemaCid[conn.id] = cid0
      return j || { ok: true, schema: db, supported: true }
    }
    if (S._schemaSync[conn.id] === db) delete S._schemaSync[conn.id]
    return j || { ok: false, error: '切换数据库失败' }
  })().finally(() => { schemaPending.delete(key) })
  schemaPending.set(key, p)
  return p
}

export function syncSessionSchema(conn, ctx, force) {
  if (!conn || !ctx) return Promise.resolve({ ok: false, error: '未选择数据库' })
  const target = ctx.database && conn.db === 'sqlserver'
    ? ctx.database
    : (ctx.name || ctx.dbName || ctx.database || conn.dbname || '')
  if (!target) return Promise.resolve({ ok: false, code: 'no_database', error: '未选择数据库' })
  if (force) {
    S._schemaSync = S._schemaSync || {}
    delete S._schemaSync[conn.id]
  }
  return applySessionSchema(conn, target).catch(e => ({ ok: false, error: String((e && e.message) || e) }))
}
export function setTreeCurContext(conn, node, dbName) {
  const ctx = treeContextOf(conn, node, dbName)
  S.treeCurDb = ctx
  syncSessionSchema(conn, ctx)
  return ctx
}

export function selectTreeNode(conn, node, dbName) {
  const isMssql = conn && (conn.db === 'sqlserver' || conn.db === 'mssql')
  const ctx = setTreeCurContext(conn, node, dbName)
  const database = isMssql ? ctx.database : ''
  const schema = ctx.name
  S.treeSel = conn.id + '|' + node.type + '|' + (node.schema ? node.schema + '.' : '') + node.name
  S.previewObj = { type: node.type === 'connection' ? 'connection' : node.type, name: node.name, connId: conn.id, db: schema, database, schema, label: node.label, comment: node.comment || node.remarks || node.description || '' }
  if (node.type === 'table' || node.type === 'view') loadPreviewColumns(conn, schema, node.name, database)
}

export async function loadPreviewColumns(conn, dbName, name, database) {
  const key = conn.id + '|' + (database || '') + '|' + dbName + '|' + name
  if (S.previewCols[key]) return
  try {
    const cid = await ensureOpen(conn)
    const j = await api('/api/meta/columns?' + enc({ connection_id: cid, database: database || '', schema: dbName || '', table: name }))
    S.previewCols[key] = (j && (j.columns || [])) || []
  } catch (e) { S.previewCols[key] = [] }
}

/* ======================= query / table tabs ======================= */
export function curWs() {
  if (!S.ws || !S.ws.list.length) return null
  return S.ws.list.find(w => w.id === S.ws.active) || S.ws.list[0]
}
export function ctxOf(w, connId) { return (w.connTabs || []).find(x => x.connId === connId) }
export function curCtx() {
  const w = curWs(); if (!w) return null
  let c = ctxOf(w, w.activeConn)
  if (!c && w.connTabs.length) { c = w.connTabs[0]; w.activeConn = c.connId }
  return c || null
}
export function ensureCtx(w, connId) {
  let c = ctxOf(w, connId)
  if (!c) { c = { connId, tabs: [], activeTab: null }; w.connTabs.push(c) }
  return c
}
export function ensureSysCtx(w) { return ensureCtx(w, SYS_ID) }

function freshQuery(conn, database) {
  const id = 'q' + Date.now() + Math.floor(Math.random() * 1000)
  return {
    id, type: 'query', title: '查询', sql: '-- ' + (conn ? conn.name : '') + '\n',
    sqlInit: '-- ' + (conn ? conn.name : '') + '\n', ran: false, result: null, error: '',
    running: false, elapsed: 0, connId: conn ? conn.id : '', database: database ? String(database) : '',
    streaming: false,
    optInfo: true, optProfile: true, optStatus: true
  }
}
function nextQueryTitle(list) {
  const n = (list || []).filter(t => t.type === 'query').length + 1
  return '查询 ' + n
}

export function connBarHidden() { return S.connBarHidden }

export function buildHidden() {
  const w = curWs(); if (!w) { S.hidden = { tabs: [], activeTab: null }; return }
  const all = []
  w.connTabs.forEach(ctx => (ctx.tabs || []).forEach(t => { t.__owner = ctx.connId; all.push(t) }))
  const ac = ctxOf(w, w.activeConn)
  S.hidden = { tabs: all, activeTab: (ac && ac.activeTab && all.some(t => t.id === ac.activeTab)) ? ac.activeTab : (all[0] ? all[0].id : null) }
}

export function syncHidden() {
  if (!S.connBarHidden || !S.hidden) return
  const w = curWs(); if (!w) return
  const arr = S.hidden.tabs || []
  const byConn = {}, order = []
  arr.forEach(t => {
    const oid = t.__owner || activeConn()?.id || (w.connTabs[0] ? w.connTabs[0].connId : 'c1')
    if (!byConn[oid]) { byConn[oid] = []; order.push(oid) }
    byConn[oid].push(t)
  })
  const existing = {}
  w.connTabs.forEach(c => { existing[c.connId] = c })
  const newList = []
  w.connTabs.forEach(c => {
    c.tabs = byConn[c.connId] || []
    if (S.hidden.activeTab && c.tabs.some(t => t.id === S.hidden.activeTab)) c.activeTab = S.hidden.activeTab
    else if (!c.activeTab || !c.tabs.some(t => t.id === c.activeTab)) c.activeTab = c.tabs[0] ? c.tabs[0].id : null
    newList.push(c)
  })
  order.forEach(oid => {
    if (existing[oid]) return
    const tabs = byConn[oid]
    const act = (S.hidden.activeTab && tabs.some(t => t.id === S.hidden.activeTab)) ? S.hidden.activeTab : (tabs[0] ? tabs[0].id : null)
    newList.push({ connId: oid, tabs, activeTab: act })
  })
  w.connTabs = newList
  // keep system ctx last
  const sysIdx = newList.findIndex(c => c.connId === SYS_ID)
  if (sysIdx >= 0 && sysIdx !== newList.length - 1) newList.push(newList.splice(sysIdx, 1)[0])
  if (!ctxOf(w, w.activeConn) && newList.length) w.activeConn = newList[0].connId
  if (!newList.length) w.activeConn = null
}

export function activeTabs() {
  if (S.connBarHidden) { if (!S.hidden) buildHidden(); return S.hidden.tabs || [] }
  const c = curCtx(); return c ? (c.tabs || (c.tabs = [])) : []
}
export function activeTabId() {
  if (S.connBarHidden) { if (!S.hidden) buildHidden(); return S.hidden.activeTab }
  const c = curCtx(); return c ? c.activeTab : null
}
export function activeTab() {
  const list = activeTabs()
  const id = activeTabId()
  return list.find(t => t.id === id) || null
}

export function switchConnection(conn) {
  if (!conn) return
  S.curConnId = conn.id
}

export function setActiveTab(id) {
  const t = activeTabs().find(x => x.id === id)
  if (!t) return
  if (S.connBarHidden) {
    S.hidden.activeTab = id
    const w = curWs()
    const owner = t.__owner || (activeConn() ? activeConn().id : SYS_ID)
    if (owner === SYS_ID) {
      w.activeConn = SYS_ID
      ensureSysCtx(w).activeTab = id
    } else {
      const ctx = ensureCtx(w, owner)
      ctx.activeTab = id
      w.activeConn = owner
      const c = connById(owner); if (c) switchConnection(c)
    }
  } else {
    const ctx = curCtx(); if (ctx) ctx.activeTab = id
  }
  S.tabRev = (S.tabRev || 0) + 1
}

export function openConnTab(conn) {
  if (!conn) return
  const w = curWs(); if (!w) return
  const ctx = ensureCtx(w, conn.id)
  if (!ctx.tabs.length) {
    const q = freshQuery(conn); q.title = nextQueryTitle(ctx.tabs)
    ctx.tabs.push(q); ctx.activeTab = q.id
  }
  ensureSysCtx(w)
  activateCtx(ctx)
}

export function activateCtx(ctx) {
  if (!ctx) return
  const w = curWs(); w.activeConn = ctx.connId
  if (ctx.connId !== SYS_ID) {
    const c = connById(ctx.connId); if (c) switchConnection(c)
  }
  if (S.connBarHidden) S.hidden = null
  S.tabRev = (S.tabRev || 0) + 1
}

export function closeConnCtx(connId) {
  const w = curWs(); if (!w) return
  if (connId === SYS_ID) {
    const ctx = ctxOf(w, SYS_ID)
    if (ctx) { ctx.tabs = []; ctx.activeTab = null }
    if (S.connBarHidden) buildHidden()
    S.tabRev = (S.tabRev || 0) + 1
    wsSave()
    return
  }
  const i = w.connTabs.findIndex(c => c.connId === connId)
  if (i < 0) return
  w.connTabs = w.connTabs.filter(c => c.connId !== connId)
  // collapse tree subtree for closed connection
  const c = connById(connId); if (c) collapseSubtree(c)
  if (w.activeConn === connId) {
    const next = w.connTabs[Math.min(i, w.connTabs.length - 1)]
    if (next) { w.activeConn = next.connId; if (next.connId !== SYS_ID) { const nc = connById(next.connId); if (nc) switchConnection(nc) } }
    else w.activeConn = null
  }
  if (S.connBarHidden) buildHidden()
  S.tabRev = (S.tabRev || 0) + 1
  wsSave()
}

function collapseSubtree(node) {
  if (!node) return
  node.open = false
  ;(node.children || []).forEach(collapseSubtree)
}

export function openQueryTab(conn, sql, opts) {
  if (!permCan('query.execute')) { toast(permWhy('query.execute'), 'i-x'); return }
  const w = curWs(); if (!w) return
  const target = conn || activeConn()
  if (!target) { toast('请先打开一个数据库连接', 'i-x'); return }
  const opt = opts || {}
  const owner = target.id
  if (S.connBarHidden) {
    ensureSysCtx(w)
    const ctx = ensureCtx(w, owner)
    const q = freshQuery(target, opt.database); q.title = nextQueryTitle(ctx.tabs); q.__owner = owner
    if (sql != null) { q.sql = sql; q.sqlInit = sql }
    ctx.tabs.push(q); ctx.activeTab = q.id
    if (!S.hidden) buildHidden()
    if (!S.hidden.tabs.find(x => x.id === q.id)) S.hidden.tabs.push(q)
    S.hidden.activeTab = q.id
    w.activeConn = owner
    switchConnection(target)
    S.tabRev = (S.tabRev || 0) + 1
    return S.hidden.tabs.find(x => x.id === q.id) || q
  }
  // 始终把标签放到目标连接自己的上下文里，不借用其它连接的当前标签列表
  const ctx = ctxOf(w, owner) || ensureCtx(w, owner)
  const q = freshQuery(target, opt.database); q.title = nextQueryTitle(ctx.tabs)
  if (sql != null) { q.sql = sql; q.sqlInit = sql }
  ctx.tabs.push(q); ctx.activeTab = q.id
  w.activeConn = owner
  switchConnection(target)
  S.tabRev = (S.tabRev || 0) + 1
  wsSave()
  return ctx.tabs[ctx.tabs.length - 1]
}

/** 在查询/命令窗口里切换连接：把该标签移到目标连接的标签列表并激活。 */
export function moveTabToConn(tab, newConnId) {
  if (!tab) return false
  const w = curWs(); if (!w) return false
  const newId = String(newConnId || '')
  const c = connById(newId)
  if (!c) return false
  const oldCtx = (w.connTabs || []).find(ctx => (ctx.tabs || []).some(t => t === tab || t.id === tab.id))
  if (oldCtx && oldCtx.connId === newId) return true
  if (oldCtx) {
    oldCtx.tabs = (oldCtx.tabs || []).filter(t => t !== tab && t.id !== tab.id)
    if (oldCtx.activeTab === tab.id) oldCtx.activeTab = oldCtx.tabs[0] ? oldCtx.tabs[0].id : null
  }
  let target = ctxOf(w, newId) || ensureCtx(w, newId)
  const conflict = (target.tabs || []).find(t => t !== tab && t.id === tab.id)
  if (conflict) {
    target.activeTab = conflict.id
    w.activeConn = newId
    switchConnection(c)
    S.tabRev = (S.tabRev || 0) + 1
    wsSave()
    return true
  }
  tab.connId = newId
  if (tab.type === 'query') {
    tab.database = ''
    tab.result = null; tab.error = ''; tab.ran = false; tab.running = false; tab.lastRun = null
  }
  if (tab.type === 'module') tab.__ctxRev = (tab.__ctxRev || 0) + 1
  target.tabs.push(tab); target.activeTab = tab.id
  w.activeConn = newId
  switchConnection(c)
  S.tabRev = (S.tabRev || 0) + 1
  wsSave()
  return true
}

/** 表 / 集合数据标签的初始状态（字段与参考前端 renderTablePane 的 t.* 对齐） */
function newTableTab(conn, dbName, name, kind, database) {
  return {
    id: 'tbl-' + Date.now() + '-' + Math.floor(Math.random() * 1000), type: 'table', title: name, name,
    connId: conn.id, db: dbName || '', database: database || '', engine: conn.db, kind: kind || 'table',
    rows: null, columns: [], loading: false, error: '', ran: false, elapsed: 0,
    limit: 1000, filter: { items: [] }, mode: null, sql: '', _sqlStale: true,
    pending: [], page: 1, total: 0, _paged: false, dataSource: 'table', querySql: '',
    _editUnlocked: false, _sortJ: null, _sortDir: null, _hasMore: false,
    _copyDelim: null, tbLastRun: null,
    _edits: new Map(), _delSet: new Set(), _selSet: new Set(), _cellMap: new Map(),
    _cellAnchor: null, _rowAnchor: null, _colSels: new Set(), _colSel: null, _colAnchorCol: null
  }
}

export function openTableTab(conn, dbName, name, kind, opts) {
  const w = curWs(); if (!w) return
  if (!conn) conn = activeConn()
  if (!conn) { toast('请先打开一个数据库连接', 'i-x'); return }
  opts = opts || {}
  const tabDb = (opts.database || '')
  const sameTab = t => t.type === 'table' && t.name === name && t.connId === conn.id && t.db === (dbName || '') && (t.database || '') === tabDb
  const activateExisting = (ctx, exist) => {
    if (opts.edit) exist._editUnlocked = true
    ctx.activeTab = exist.id
    if (!exist.rows && !exist.loading) loadTableTab(exist)
    return exist
  }
  if (S.connBarHidden) {
    const ctx = ensureCtx(w, conn.id)
    const existH = ctx.tabs.find(sameTab)
    if (existH) {
      activateExisting(ctx, existH)
      existH.__owner = conn.id
      if (!S.hidden) buildHidden()
      if (S.hidden && !S.hidden.tabs.find(x => x.id === existH.id)) S.hidden.tabs.push(existH)
      if (S.hidden) S.hidden.activeTab = existH.id
      w.activeConn = conn.id; switchConnection(conn)
      S.tabRev = (S.tabRev || 0) + 1; wsSave()
      return existH
    }
    const tab = newTableTab(conn, dbName, name, kind, tabDb); tab.__owner = conn.id
    if (opts.edit) tab._editUnlocked = true
    ctx.tabs.push(tab); ctx.activeTab = tab.id
    if (!S.hidden) buildHidden()
    if (!S.hidden.tabs.find(x => x.id === tab.id)) S.hidden.tabs.push(tab)
    S.hidden.activeTab = tab.id
    w.activeConn = conn.id; switchConnection(conn)
    S.tabRev = (S.tabRev || 0) + 1
    wsSave()
    loadTableTab(ctx.tabs[ctx.tabs.length - 1])
    return tab
  }
  if (w.activeConn === SYS_ID) {
    const ctx0 = ensureCtx(w, conn.id); w.activeConn = conn.id; switchConnection(conn)
  }
  const ctx = curCtx() || ensureCtx(w, conn.id)
  const exist = ctx.tabs.find(sameTab)
  if (exist) { activateExisting(ctx, exist); S.tabRev = (S.tabRev || 0) + 1; wsSave(); return exist }
  const tab = newTableTab(conn, dbName, name, kind, tabDb)
  if (opts.edit) tab._editUnlocked = true
  ctx.tabs.push(tab); ctx.activeTab = tab.id
  S.tabRev = (S.tabRev || 0) + 1
  wsSave()
  // 传入响应式代理（ctx 是 reactive 代理，ctx.tabs 取到的是代理数组），直接改原始对象不会触发视图更新
  loadTableTab(ctx.tabs[ctx.tabs.length - 1])
  return tab
}

/** 设计表标签：{type:'design', name, title:'设计表 · name', connId, engine, dbName} */
function newDesignTab(conn, dbName, name, database) {
  return {
    id: 'dsg-' + conn.id + '-' + (database ? database + '-' : '') + (dbName ? dbName + '-' : '') + name + '-' + Date.now(),
    type: 'design', title: '设计表 · ' + name, name,
    connId: conn.id, engine: conn.db, dbName: dbName || conn.dbname || '', database: database || ''
  }
}

export function openDesignTab(conn, dbName, name, opts) {
  const w = curWs(); if (!w) return
  if (!conn) conn = activeConn()
  if (!conn) { toast('请先打开一个数据库连接', 'i-x'); return }
  if (conn.db === 'redis') { toast('Redis 键没有表设计', 'i-x'); return }
  const database = (opts && opts.database) || (conn.db === 'sqlserver' ? (S.treeCurDb && S.treeCurDb.connId === conn.id ? (S.treeCurDb.database || '') : (conn.dbname || '')) : '')
  let schema = dbName || (S.treeCurDb && S.treeCurDb.connId === conn.id ? S.treeCurDb.name : '') || (conn.db === 'sqlserver' ? 'dbo' : (conn.dbname || ''))
  if (conn.db === 'sqlserver' && !schema) schema = 'dbo'
  const creating = !!(opts && opts.create)
  const same = t => (creating
    ? (t.type === 'design' && t._newTable && t.connId === conn.id && (t.dbName || '') === schema && (t.database || '') === database)
    : (t.type === 'design' && !t._newTable && t.name === name && t.connId === conn.id && (t.dbName || '') === schema && (t.database || '') === database))
  const ensureTab = ctx => {
    let tab = ctx.tabs.find(same)
    if (!tab) {
      tab = creating
        ? { id: 'dsg-new-' + conn.id + '-' + Date.now(), type: 'design', title: '设计表 · 新建', name: '', connId: conn.id, engine: conn.db, dbName: schema, database, _newTable: true }
        : newDesignTab(conn, schema, name, database)
      if (S.connBarHidden) tab.__owner = conn.id
      ctx.tabs.push(tab)
    }
    ctx.activeTab = tab.id
    return tab
  }
  if (S.connBarHidden) {
    const ctx = ensureCtx(w, conn.id)
    const tab = ensureTab(ctx)
    if (!S.hidden) buildHidden()
    if (!S.hidden.tabs.find(x => x.id === tab.id)) S.hidden.tabs.push(tab)
    S.hidden.activeTab = tab.id
    w.activeConn = conn.id; switchConnection(conn)
    S.tabRev = (S.tabRev || 0) + 1; wsSave()
    return tab
  }
  if (w.activeConn === SYS_ID) { ensureCtx(w, conn.id); w.activeConn = conn.id; switchConnection(conn) }
  const ctx = curCtx() || ensureCtx(w, conn.id)
  const tab = ensureTab(ctx)
  S.tabRev = (S.tabRev || 0) + 1; wsSave()
  return tab
}

export function openNewTableTab(conn, dbName, opts) {
  return openDesignTab(conn, dbName, '', Object.assign({ create: true }, opts || {}))
}

/** ER 图标签：按连接+schema 打开，真实读取 /api/meta/relations */
export function openErTab(conn, dbName) {
  const w = curWs(); if (!w) return
  if (!conn) conn = activeConn()
  if (!conn) { toast('请先打开一个数据库连接', 'i-x'); return }
  const schema = dbName || (S.treeCurDb && S.treeCurDb.connId === conn.id ? S.treeCurDb.name : '') || conn.dbname || ''
  const tid = 'er-' + conn.id + '-' + (schema || 'default')
  const mk = () => ({ id: tid, type: 'er', title: 'ER 图' + (schema ? ' · ' + schema : ''), closable: true, connId: conn.id, engine: conn.db, dbName: schema })
  if (S.connBarHidden) {
    const ctx = ensureCtx(w, conn.id)
    let tab = ctx.tabs.find(t => t.type === 'er' && t.connId === conn.id && (t.dbName || '') === schema)
    if (!tab) { tab = mk(); tab.__owner = conn.id; ctx.tabs.push(tab) }
    ctx.activeTab = tab.id
    if (!S.hidden) buildHidden()
    if (!S.hidden.tabs.find(x => x.id === tab.id)) S.hidden.tabs.push(tab)
    S.hidden.activeTab = tab.id
    w.activeConn = conn.id; switchConnection(conn)
    S.tabRev = (S.tabRev || 0) + 1; wsSave()
    return tab
  }
  if (w.activeConn === SYS_ID) { ensureCtx(w, conn.id); w.activeConn = conn.id; switchConnection(conn) }
  const ctx = curCtx() || ensureCtx(w, conn.id)
  let tab = ctx.tabs.find(t => t.type === 'er' && t.connId === conn.id && (t.dbName || '') === schema)
  if (!tab) { tab = mk(); ctx.tabs.push(tab) }
  ctx.activeTab = tab.id
  S.tabRev = (S.tabRev || 0) + 1; wsSave()
  return tab
}

/** 重新读取某连接 / 库的对象树（DDL / 新建 / 删除后刷新） */
export async function refreshConnTree(conn, dbName, opts) {
  if (!conn) return
  opts = opts || {}
  const wasOpen = conn.open || opts.forceOpen
  conn._loaded = false
  conn.children = []
  conn.open = false
  conn._error = ''
  await toggleConnTree(conn)
  if (!conn.open && !conn._error) conn.open = true
  let wantDb = dbName || conn.dbname || ''
  const collectDbs = () => {
    const arr = []
    ;(conn.children || []).forEach(x => {
      if (x.type === 'db') arr.push(x)
      else if (x.type === 'group') (x.children || []).forEach(c => { if (c.type === 'db') arr.push(c) })
    })
    return arr
  }
  const dbs = collectDbs()
  if (conn.db === 'sqlserver' && !dbs.some(x => x.name === wantDb)) {
    const cur = (S.treeCurDb && S.treeCurDb.connId === conn.id) ? S.treeCurDb.database : ''
    wantDb = cur && dbs.some(x => x.name === cur) ? cur : (dbs.some(x => x.name === conn.dbname) ? conn.dbname : (dbs[0] ? dbs[0].name : ''))
  }
  const dbNode = dbs.find(x => x.name === wantDb && typeof x.name === 'string' && !x.name.startsWith('__'))
  const anyDb = dbs[0]
  const target = dbNode || anyDb
  if (target && (wasOpen || opts.expand !== false)) {
    if (!target.open) await toggleDbNode(conn, target)
    const g = (target.children || []).find(x => x.type === 'group' && /^表|^集合/.test(x.name))
    if (g) g.open = true
    if (opts.expandObject) {
      const og = (target.children || []).find(x => x.type === 'group' && (x.children || []).some(k => k.name === opts.expandObject))
      if (og) { og.open = true; S.treeCurDb = { connId: conn.id, name: target.name } }
    }
  }
  S.tabRev = (S.tabRev || 0) + 1
}

export function openSqlExport(opts) {
  S.sqlExport = { open: true, opts: opts || {} }
}

export async function openDdlModal(conn, dbName, name, type, database) {
  const schema = dbName || (conn && conn.dbname) || ''
  const kind = type || 'table'
  const dbn = database || ''
  const labels = { table: '表', view: '视图', fn: '例程', tr: '触发器', ev: '事件', collection: '集合' }
  S.ddlModal = { open: true, title: name, subtitle: (conn ? conn.name : '') + ' · ' + (dbn ? dbn + '.' : '') + schema + ' · ' + (labels[kind] || kind), content: '', error: '', loading: true, endpoint: '' }
  try {
    const cid = await ensureOpen(conn)
    let j = null
    if (kind === 'table' || kind === 'view') {
      const endpoint = '/api/meta/ddl?' + enc({ connection_id: cid, database: dbn, schema, table: name })
      S.ddlModal.endpoint = endpoint
      j = await api(endpoint)
      if (j && j.ok !== false && j.ddl) { S.ddlModal.content = j.ddl; return }
      if (kind === 'table') {
        if (j && j.ok === false && j.error) {
          S.ddlModal.error = j.error
          notifyConnectionError(conn, j.error)
          return
        }
      }
    }
    // 例程 / 触发器 / 事件 / 视图：从对应元数据接口取真实 DDL/定义
    const epMap = { view: 'views', fn: 'routines', tr: 'triggers', ev: 'events' }
    const ep = epMap[kind]
    if (ep) {
      const endpoint = '/api/meta/' + ep + '?' + enc({ connection_id: cid, database: dbn, schema })
      S.ddlModal.endpoint = endpoint
      const mj = await api(endpoint)
      if (!mj || mj.ok === false) {
        S.ddlModal.error = (mj && mj.error) || '读取对象定义失败'
        notifyConnectionError(conn, S.ddlModal.error)
        return
      }
      const listKey = ep
      const list = mj[listKey] || []
      const hit = list.find(x => (typeof x === 'string' ? x : x.name) === name && (!database || !x.schema || x.schema === schema))
      if (!hit) { S.ddlModal.error = '未在 ' + endpoint + ' 返回列表中找到 ' + name; return }
      if (typeof hit === 'object') {
        if (hit.ddl) { S.ddlModal.content = hit.ddl; return }
        if (hit.definition && kind === 'view') { S.ddlModal.content = 'CREATE VIEW ' + schema + '.' + name + ' AS\n' + hit.definition; return }
        S.ddlModal.content = JSON.stringify(hit, null, 2); return
      }
    }
    S.ddlModal.error = (j && j.error) || '读取对象定义失败'
    notifyConnectionError(conn, S.ddlModal.error)
  } catch (e) {
    S.ddlModal.error = e.message || String(e)
    notifyConnectionError(conn, S.ddlModal.error)
  } finally {
    S.ddlModal.loading = false
  }
}

/** 敏感操作二次确认框：返回 Promise<boolean>，确认前需勾选确认项 */
export function askConfirm(opts) {
  return new Promise(resolve => {
    S.confirmModal = Object.assign({
      open: true, title: '确认操作', msg: '该操作属于敏感数据库操作，执行后可能无法撤销，请确认后继续。',
      detail: '', target: '', action: '', okText: '确认执行', danger: true, ack: false, resolve
    }, opts || {}, { resolve })
  })
}
export function resolveConfirm(ok) {
  const r = S.confirmModal.resolve
  S.confirmModal.open = false; S.confirmModal.resolve = null
  if (typeof r === 'function') r(!!ok)
}

export function openCreateModal(conn, schema, mode, presets) {
  S.createModal = { open: true, connId: conn ? conn.id : '', schema: schema || (conn ? conn.dbname : '') || '', database: (presets && presets.database) || '', mode: mode || 'database', title: '', presets: presets || {} }
}
export function closeCreateModal() { S.createModal.open = false }

export function openObjectDesignTab(conn, schema, objType, name, opts) {
  const w = curWs(); if (!w) return
  if (!conn) conn = activeConn()
  if (!conn) { toast('请先打开一个数据库连接', 'i-x'); return }
  const database = (opts && opts.database) || (conn.db === 'sqlserver' ? (S.treeCurDb && S.treeCurDb.connId === conn.id ? (S.treeCurDb.database || '') : (conn.dbname || '')) : '')
  const sch = schema || (S.treeCurDb && S.treeCurDb.connId === conn.id ? S.treeCurDb.name : '') || (conn.db === 'sqlserver' ? 'dbo' : (conn.dbname || ''))
  const labels = { view: '设计视图', fn: '设计存储过程', routine: '设计存储过程', tr: '设计触发器', ev: '设计事件' }
  const title = (labels[objType] || '设计对象') + ' · ' + name
  const same = t => t.type === 'objdesign' && t.objType === objType && t.name === name && t.connId === conn.id && (t.schema || '') === sch && (t.database || '') === database
  const ensureTab = ctx => {
    let tab = ctx.tabs.find(same)
    if (!tab) {
      tab = { id: 'odef-' + objType + '-' + conn.id + '-' + Date.now(), type: 'objdesign', objType, title, name, connId: conn.id, engine: conn.db, dbName: sch, schema: sch, database }
      if (S.connBarHidden) tab.__owner = conn.id
      ctx.tabs.push(tab)
    }
    ctx.activeTab = tab.id
    return tab
  }
  if (S.connBarHidden) {
    const ctx = ensureCtx(w, conn.id)
    const tab = ensureTab(ctx)
    if (!S.hidden) buildHidden()
    if (!S.hidden.tabs.find(x => x.id === tab.id)) S.hidden.tabs.push(tab)
    S.hidden.activeTab = tab.id
    w.activeConn = conn.id; switchConnection(conn)
    S.tabRev = (S.tabRev || 0) + 1; wsSave()
    return tab
  }
  if (w.activeConn === SYS_ID) { ensureCtx(w, conn.id); w.activeConn = conn.id; switchConnection(conn) }
  const ctx = curCtx() || ensureCtx(w, conn.id)
  const tab = ensureTab(ctx)
  S.tabRev = (S.tabRev || 0) + 1; wsSave()
  return tab
}

export function openObjectDesign(conn, schema, type, name, opts) {
  return openObjectDesignTab(conn, schema, type, name, opts)
}

function guessMongoType(docs, key) {
  for (const d of docs) {
    const v = d ? d[key] : null
    if (v === null || v === undefined) continue
    if (typeof v === 'number') return Number.isInteger(v) ? 'Int64' : 'Double'
    if (typeof v === 'boolean') return 'Boolean'
    if (typeof v === 'object') return Array.isArray(v) ? 'Array' : 'Object'
    if (key === '_id') return 'ObjectId'
    return 'String'
  }
  return 'String'
}

function startTableCount(tab, base, cid) {
  const token = (tab._countToken = (tab._countToken || 0) + 1)
  tab._countSql = base
  tab._countKnown = false
  tab._countPending = true
  tab._countErr = ''
  tab.total = null
  S.tabRev = (S.tabRev || 0) + 1
  ;(async () => {
    try {
      const j = await api('/api/query/count', { method: 'POST', body: { connection_id: cid, sql: base, schema: tab.db || '' } })
      if (tab._countToken !== token) return
      if (j && j.ok && j.total !== undefined && j.total !== null && j.total !== '') {
        tab.total = Number(j.total)
        tab._countKnown = true
      } else {
        tab._countErr = (j && j.error) || '统计行数失败'
      }
    } catch (e) {
      if (tab._countToken === token) tab._countErr = e.message || String(e)
    } finally {
      if (tab._countToken === token) {
        tab._countPending = false
        S.tabRev = (S.tabRev || 0) + 1
      }
    }
  })()
}

/**
 * 载入（或重载）表 / 集合数据。
 * opts: { page, count, fromSql, keepPage } —— 分页走 /api/query/page（按引擎包 SQL），
 * SQL 模式执行走 /api/query；每次都会补列元数据（类型 / 主键 / 注释）。
 */
export async function loadTableTab(tab, opts = {}) {
  if (!tab || tab.type !== 'table') return
  const conn = connById(tab.connId) || activeConn()
  if (!conn) { tab.error = '连接不存在'; return }
  const myToken = (tab._loadToken = (tab._loadToken || 0) + 1)
  tab.loading = true; tab.error = ''
  const started = performance.now()
  try {
    const cid = await ensureOpen(conn)
    const eng = TB.tableEngine(tab, conn)
    if ((conn.db === 'mysql' || conn.db === 'mariadb') && (tab.db || tab.database)) {
      try { await applySessionSchema(conn, tab.db || tab.database) } catch (e) {}
    }
    if (eng === 'mongo') {
      const mf = TB.mongoFilter(tab.filter, tab.columns || [])
      const mbody = { connection_id: cid, collection: tab.name, limit: 200 }
      if (mf && Object.keys(mf).length) mbody.filter = mf
      if (tab._sortJ !== undefined && tab._sortJ !== null && (tab.columns || [])[tab._sortJ]) {
        mbody.sort = { [tab.columns[tab._sortJ].name]: String(tab._sortDir || 'ASC').toUpperCase() === 'DESC' ? -1 : 1 }
      }
      const j = await api('/api/mongo/find', { method: 'POST', body: mbody })
      if (!j || j.ok === false) throw new Error((j && j.error) || '查询集合失败')
      const docs = j.documents || j.docs || []
      if (tab._loadToken !== myToken) return
      const keys = []
      docs.forEach(d => { if (d && typeof d === 'object') Object.keys(d).forEach(k => { if (!keys.includes(k)) keys.push(k) }) })
      if (!keys.length) keys.push('_id')
      if (!tab.columns || !tab.columns.length) {
        tab.columns = keys.map(k => ({ name: k, type: guessMongoType(docs, k), pk: k === '_id', comment: '' }))
      }
      tab.rows = docs.map(d => tab.columns.map(c => {
        const v = d ? d[c.name] : null
        if (v === null || v === undefined) return '\\N'
        if (typeof v === 'object') return JSON.stringify(v)
        return String(v)
      }))
      tab.total = tab.rows.length; tab.page = 1; tab._paged = false; tab.dataSource = 'table'
      tab.querySql = TB.mongoCommand(tab, conn)
      tab.ran = true
    } else {
      if (!tab.columns || !tab.columns.length) {
        const m = await api('/api/meta/columns?' + enc({ connection_id: cid, database: tab.database || '', schema: tab.db || '', table: tab.name }))
        if (m && m.ok && (m.columns || []).length) {
          const mapped = m.columns.map(c => ({
            name: c.name, type: c.column_type || c.data_type || '', pk: c.key === 'PRI' || c.key === 'PK' || c.key === 'pkey',
            comment: c.comment || '', nullable: !(c.nullable === 'NO' || c.nullable === 'N'),
            def: c.default || '', extra: c.extra || '', blob: TB.isBlobType(c.column_type || c.data_type)
          }))
          tab._metaCols = mapped
          tab.columns = mapped.map(c => Object.assign({}, c))
        }
      }
      if (opts.fromSql) {
        const j = await api('/api/query', { method: 'POST', body: { connection_id: cid, sql: opts.sql, schema: tab.db || '' } })
        if (tab._loadToken !== myToken) return
        if (!j || j.ok === false) throw new Error((j && j.error) || '查询失败')
        if (Array.isArray(j.columns) && j.columns.length) {
          const old = tab._metaCols || tab.columns || []
          tab.columns = j.columns.map(c => {
            const name = typeof c === 'string' ? c : c.name
            const hit = old.find(o => o.name === name)
            const type = typeof c === 'string' ? (hit ? hit.type : '') : (c.type_name || c.type || (hit ? hit.type : ''))
            return hit ? Object.assign({}, hit, { type }) : { name, type, pk: false, comment: '' }
          })
        }
        tab.rows = j.rows || []
        tab.total = tab.rows.length; tab.page = 1; tab._paged = false; tab.dataSource = 'sql'
        tab.querySql = opts.sql
        tab.ran = true
      } else {
        const page = Math.max(1, Number(opts.page || (opts.keepPage ? tab.page : 1)) || 1)
        const base = TB.baseSQL(tab, conn)
        const pageSize = TB.pageSizeOf(tab)
        const offset = (page - 1) * pageSize
        const j = await api('/api/query/page', { method: 'POST', body: {
          connection_id: cid, sql: base, schema: tab.db || '', limit: pageSize, offset, count: false } })
        if (!j || j.ok === false) throw new Error((j && j.error) || '查询失败')
        if (tab._loadToken !== myToken) return
        tab.rows = j.rows || []
        tab.page = page
        tab._hasMore = !!j.has_more
        // 首屏/筛选/刷新时异步统计总行数：不阻塞当前页数据渲染
        const needCount = page === 1 && (opts.count === true || tab._countSql !== base || (!tab._countKnown && !tab._countPending))
        if (needCount) startTableCount(tab, base, cid)
        tab._paged = true
        tab.dataSource = 'table'
        tab.querySql = TB.pagedSQL(tab, conn, page)
        // SQL 模式可能改过列集合；回到表模式时按结果列重建，元数据类型/注释/PK 从首次元数据合并回来
        if (Array.isArray(j.columns) && j.columns.length) {
          const meta = tab._metaCols || []
          const cur = tab.columns || []
          const want = j.columns.map(c => typeof c === 'string' ? c : c.name)
          const have = cur.map(c => c.name)
          if (want.length !== have.length || want.some((n, i) => n !== have[i])) {
            tab.columns = j.columns.map(c => {
              const name = typeof c === 'string' ? c : c.name
              const hit = meta.find(o => o.name === name) || cur.find(o => o.name === name)
              const t = (typeof c === 'string' ? '' : (c.type_name || c.type || ''))
              return hit ? Object.assign({}, hit, { type: hit.type || t })
                : { name, type: t, pk: false, comment: '', blob: TB.isBlobType(t) }
            })
          }
        } else if (!tab.columns.length) {
          tab.columns = []
        }
        tab.ran = true
      }
    }
  } catch (e) {
    if (conn && !opts._reconnected && isDisconnectMessage(e.message || e)) {
      try {
        await recoverConnection(conn)
        return await loadTableTab(tab, Object.assign({}, opts, { _reconnected: true }))
      } catch (e2) {}
    }
    tab.error = e.message || String(e)
    notifyConnectionError(conn, tab.error)
  } finally {
    tab.loading = false
    tab.elapsed = Math.round(performance.now() - started)
    S.tabRev = (S.tabRev || 0) + 1
  }
}

async function runQueryStreamOnce(tab, opts, sql, token, conn, isMysql, dbForRun, useDb, cid, retried) {
  const startedAt = tab.startedAt || Date.now()
  let resultObj = null
  let ok = false
  const ac = new AbortController()
  tab._streamAbort = ac
  const body = { connection_id: cid, sql }
  if (dbForRun) body.schema = dbForRun
  const ensureResult = () => {
    if (resultObj && tab.result === resultObj) return resultObj
    if (tab.result && tab.result.streaming && resultObj && tab.result.rows === resultObj.rows) {
      resultObj = tab.result
      return resultObj
    }
    if (tab.result && tab.result.streaming_done) {
      const exist = tab.result
      resultObj = exist
      return resultObj
    }
    if (tab.result && resultObj && tab.result !== resultObj) {
      resultObj = tab.result
      return resultObj
    }
    const obj = {
      columns: [], rows: [], elapsed_ms: 0, truncated: false, affected_rows: 0,
      multi: 0, total: 0, at: Date.now(), ms: 0, sql,
      selected: !!opts.selected, len: opts.len || 0,
      streaming: true, streaming_done: false
    }
    tab.result = obj
    resultObj = tab.result
    tab.error = ''
    tab.ran = true
    return resultObj
  }
  let fatal = ''
  try {
    const resp = await rawFetch('/api/query/stream', { method: 'POST', body, signal: ac.signal })
    if (!resp.ok) {
      let j = {}
      try { j = await resp.json() } catch (e) {}
      throw new Error(j.error || ('流式查询失败（HTTP ' + resp.status + '）'))
    }
    if (!resp.body || !resp.body.getReader) throw new Error('当前浏览器不支持流式响应')
    const reader = resp.body.getReader()
    const dec = new TextDecoder()
    let buf = ''
    while (true) {
      const rd = await reader.read()
      if (rd.done) break
      if (tab._runToken !== token) { try { ac.abort() } catch (e) {} break }
      buf += dec.decode(rd.value, { stream: true })
      let nl = -1
      while ((nl = buf.indexOf('\n')) >= 0) {
        const line = buf.slice(0, nl).trim()
        buf = buf.slice(nl + 1)
        if (!line) continue
        let ev = null
        try { ev = JSON.parse(line) } catch (e) { continue }
        if (!ev || !ev.t) continue
        if (ev.t === 'meta') {
          const cols = (ev.columns || []).map(c => (typeof c === 'string') ? { name: c, type: '' } : c)
          const obj = {
            columns: cols, rows: [], elapsed_ms: 0, truncated: false, affected_rows: 0,
            multi: 0, total: 0, at: Date.now(), ms: 0, sql,
            selected: !!opts.selected, len: opts.len || 0,
            streaming: true, streaming_done: false
          }
          tab.result = obj
          resultObj = tab.result
          tab.error = ''
          tab.ran = true
        } else if (ev.t === 'rows') {
          const r = ensureResult()
          const arr = ev.rows || []
          if (arr.length) {
            for (let i = 0; i < arr.length; i++) r.rows.push(arr[i])
            r.total = r.rows.length
          }
        } else if (ev.t === 'done') {
          const r = ensureResult()
          r.streaming = false
          r.streaming_done = true
          r.elapsed_ms = Number(ev.elapsed_ms || 0)
          r.ms = r.elapsed_ms || Math.max(0, Date.now() - startedAt)
          r.affected_rows = Number(ev.affected_rows || 0)
          r.total = r.rows.length
          tab.ran = true
          ok = ev.ok !== false
          tab.lastRun = { at: Date.now(), ms: r.ms, ok, canceled: false }
        } else if (ev.t === 'error') {
          fatal = ev.error || ev.code || '流式查询失败'
          if (resultObj && resultObj.rows.length) {
            resultObj.streaming = false
            resultObj.streaming_done = true
            resultObj.error = fatal
            resultObj.ms = Math.max(0, Date.now() - startedAt)
            tab.ran = true
            ok = false
            tab.lastRun = { at: Date.now(), ms: resultObj.ms, ok: false, canceled: false }
            notifyConnectionError(conn, fatal)
            fatal = ''
          }
        }
      }
    }
    if (fatal) throw new Error(fatal)
    if (tab._runToken !== token) return false
    if (!resultObj) {
      const r = ensureResult()
      r.streaming = false
      r.streaming_done = true
      r.elapsed_ms = Math.max(0, Date.now() - startedAt)
      r.ms = r.elapsed_ms
      tab.lastRun = { at: Date.now(), ms: r.ms, ok: true, canceled: false }
      ok = true
    } else {
      resultObj.streaming = false
      resultObj.streaming_done = true
      if (!tab.lastRun) {
        resultObj.ms = resultObj.ms || Math.max(0, Date.now() - startedAt)
        tab.lastRun = { at: Date.now(), ms: resultObj.ms, ok: true, canceled: false }
      }
    }
  } catch (e) {
    if (tab._runToken !== token) return false
    if (e && e.name === 'AbortError') return false
    const msg = (e && e.message) || String(e)
    const hasRows = !!(resultObj && resultObj.rows && resultObj.rows.length)
    if (!retried && !hasRows && isDisconnectMessage(msg)) {
      try {
        let ncid = await recoverConnection(conn)
        if (useDb && isMysql) {
          if (S._schemaSync) delete S._schemaSync[conn.id]
          if (S._schemaCid) delete S._schemaCid[conn.id]
          try { await applySessionSchema(conn, useDb) } catch (e2) {}
          ncid = await ensureOpen(conn)
        }
        return await runQueryStreamOnce(tab, opts, sql, token, conn, isMysql, dbForRun, useDb, ncid, true)
      } catch (e2) {}
    }
    if (hasRows) {
      resultObj.streaming = false
      resultObj.streaming_done = true
      resultObj.error = msg
      resultObj.ms = Math.max(0, Date.now() - startedAt)
      tab.ran = true
      ok = false
      tab.lastRun = { at: Date.now(), ms: resultObj.ms, ok: false, canceled: false }
      notifyConnectionError(conn, msg)
      return false
    }
    throw e
  } finally {
    if (tab._streamAbort === ac) tab._streamAbort = null
    if (resultObj) { resultObj.streaming = false; resultObj.streaming_done = true }
  }
  return ok
}

export async function runQueryTab(tab, opts = {}) {
  if (!tab || tab.running) return
  if (!permCan('query.execute')) { toast(permWhy('query.execute'), 'i-x'); return false }
  const sql = String(opts.sql != null ? opts.sql : (tab.sql || '')).trim()
  if (!sql) { toast('SQL 为空', 'i-x'); return }
  const token = (tab._runToken || 0) + 1
  tab._runToken = token
  tab.running = true
  tab.error = ''
  tab.canceled = false
  tab.startedAt = Date.now()
  let ms = 0
  let ok = false
  let connRef = null
  try {
    const conn = connById(tab.connId) || activeConn()
    connRef = conn
    if (!conn) throw new Error('请选择连接')
    const engNow = String(conn.db || '').toLowerCase()
    const isMysql = engNow === 'mysql' || engNow === 'mariadb'
    let dbForRun = resolveTabDatabase(conn, tab)
    const treeDb = (S.treeCurDb && S.treeCurDb.connId === conn.id)
      ? String(S.treeCurDb.database || S.treeCurDb.dbName || S.treeCurDb.name || '') : ''
    const useDb = dbForRun || (isMysql ? (treeDb || conn.dbname || '') : '')
    if (useDb && !dbForRun && isMysql) {
      dbForRun = useDb
      if (tab.type === 'query') tab.database = useDb
    } else if (dbForRun && tab.type === 'query') {
      tab.database = dbForRun
    }
    if (useDb && isMysql) {
      try { await applySessionSchema(conn, useDb) } catch (e) {}
    }
    let cid = await ensureOpen(conn)
    if (tab.streaming) {
      ok = await runQueryStreamOnce(tab, opts, sql, token, conn, isMysql, dbForRun, useDb, cid, false)
      return ok
    }
    const t0 = performance.now()
    const makeBody = () => {
      const b = { connection_id: cid, sql }
      if (dbForRun) b.schema = dbForRun
      return b
    }
    let j = await api('/api/query', { method: 'POST', body: makeBody() })
    if ((!j || j.ok === false) && isDisconnectResponse(j)) {
      // MySQL 服务重启/网络中断后旧会话已失效：自动重连、按所选数据库 USE 后重试一次
      try {
        cid = await recoverConnection(conn)
        if (useDb && isMysql) {
          try { await applySessionSchema(conn, useDb) } catch (e) {}
          cid = await ensureOpen(conn)
        }
        j = await api('/api/query', { method: 'POST', body: makeBody() })
      } catch (e) {
        j = { ok: false, error: (e && e.message) || String(e) }
      }
    }
    if (tab._runToken !== token) return
    ms = Math.max(0, Math.round(performance.now() - t0))
    if (!j || j.ok === false) {
      tab.result = null
      tab.error = (j && (j.error || j.code)) || '查询失败'
      notifyConnectionError(conn, tab.error)
      tab.ran = true
      tab.lastRun = { at: Date.now(), ms, ok: false, canceled: false }
    } else {
      ok = true
      tab.error = ''
      const cols = (j.columns || []).map(c => (typeof c === 'string') ? { name: c, type: '' } : c)
      const normSet = (s) => ({
        columns: (s.columns || []).map(c => (typeof c === 'string') ? { name: c, type: '' } : c),
        rows: s.rows || [],
        elapsed_ms: s.elapsed_ms != null ? s.elapsed_ms : ms,
        truncated: !!s.truncated,
        affected_rows: s.affected_rows || 0,
        sql
      })
      const topSet = normSet({
        columns: cols, rows: j.rows || [], elapsed_ms: j.elapsed_ms, truncated: j.truncated,
        affected_rows: j.affected_rows || 0
      })
      const sets = (Array.isArray(j.results) && j.results.length)
        ? j.results.map(normSet)
        : [topSet]
      tab.result = {
        columns: topSet.columns,
        rows: topSet.rows,
        elapsed_ms: j.elapsed_ms != null ? j.elapsed_ms : ms,
        truncated: !!j.truncated,
        affected_rows: j.affected_rows || 0,
        multi: (j.results && j.results.length) || 0,
        total: j.total || 0,
        sets,
        at: Date.now(),
        ms,
        sql,
        selected: !!opts.selected,
        len: opts.len || 0
      }
      tab.ran = true
      tab.lastRun = { at: Date.now(), ms, ok: true, canceled: false }
    }
  } catch (e) {
    if (tab._runToken !== token) return
    tab.result = null
    tab.error = e.message || String(e)
    notifyConnectionError(connRef, tab.error)
    tab.ran = true
    ms = Math.max(0, Date.now() - (tab.startedAt || Date.now()))
    tab.lastRun = { at: Date.now(), ms, ok: false, canceled: false }
  } finally {
    if (tab._runToken === token) {
      tab.running = false
      tab.elapsed = Math.max(0, Math.round(Date.now() - (tab.startedAt || Date.now())))
      loadHistory()
    }
  }
  return ok
}

export async function stopQueryTab(tab) {
  if (!tab || !tab.running) return
  const ms = Math.max(0, Date.now() - (tab.startedAt || Date.now()))
  const streaming = !!(tab._streamAbort || (tab.result && tab.result.streaming))
  if (tab._streamAbort) {
    try { tab._streamAbort.abort() } catch (e) {}
    tab._streamAbort = null
  }
  tab._runToken = (tab._runToken || 0) + 1
  tab.running = false
  tab.canceled = true
  if (streaming && tab.result) {
    // 流式查询停止后保留已经取回的（部分）结果，便于查看已显示的行
    tab.result.streaming = false
    tab.result.streaming_done = true
    tab.result.ms = ms
    tab.ran = true
    tab.error = ''
    tab.lastRun = { at: Date.now(), ms, ok: false, canceled: true }
  } else {
    tab.ran = false
    tab.result = null
    tab.error = ''
    tab.lastRun = { at: Date.now(), ms, ok: false, canceled: true }
  }
  try {
    const conn = connById(tab.connId) || activeConn()
    if (conn) {
      const cid = await ensureOpen(conn)
      await api('/api/cancel', { method: 'POST', body: { connection_id: cid } })
    }
  } catch (e) {}
  loadHistory()
  toast('已停止查询 · 用时 ' + fmtElapsed(ms))
}

/* 一次性预填上下文：backup.vue 跳转 schedule 时写入，schedule.vue 挂载后消费一次即清，
 * 不进入 localStorage/工作区持久化，避免重新从菜单打开时被旧预填污染。 */
let schedulePrefill = null
export function takeSchedulePrefill() {
  const p = schedulePrefill
  schedulePrefill = null
  return p
}

/* 备份模块一次性预填（全局搜索定位备份文件） */
let backupPrefill = null
export function takeBackupPrefill() {
  const p = backupPrefill
  backupPrefill = null
  return p
}

export function openModuleTab(key, opts) {
  const need = MOD_PERM[key]
  if (need && !permCan(need)) { toast(permWhy(need), 'i-x'); return }
  const w = curWs(); if (!w) return
  const title = MOD_TITLE[key] || key
  const isSys = SYS_MODS.includes(key)
  let owner
  let conn = null
  if (isSys) {
    owner = SYS_ID
  } else {
    let c = null
    if (opts && opts.conn) {
      c = typeof opts.conn === 'string' ? connById(opts.conn) : (connById(opts.conn.id) || opts.conn)
    }
    if (!c && opts && opts.connId) c = connById(opts.connId)
    if (!c) c = activeConn()
    if (!c) { toast('请先打开一个数据库连接', 'i-x'); return }
    conn = c
    owner = c.id
    if (opts && (opts.node || opts.dbName || opts.schema)) {
      if (opts.node) setTreeCurContext(conn, opts.node, opts.dbName || '')
      else {
        const nm = opts.schema || opts.dbName || ''
        S.treeCurDb = { connId: conn.id, name: nm, database: opts.database || '', dbName: opts.dbName || nm }
      }
    }
  }
  const ctx = ensureCtx(w, owner)
  let tab = (ctx.tabs || []).find(t => t.id === 'mod-' + key)
  if (!tab) {
    tab = { id: 'mod-' + key, type: 'module', mod: key, title, closable: true }
    ctx.tabs.push(tab)
  }
  if (!isSys) tab.connId = owner
  if (key === 'sqlcmd') {
    try {
      if (opts && opts.database) {
        window.__uvSqlCmdPendingDb = String(opts.database)
        window.__uvSqlCmdResetDb = false
      } else {
        window.__uvSqlCmdPendingDb = ''
        window.__uvSqlCmdResetDb = true
      }
    } catch (e) {}
  }
  if (isSys && key === 'schedule' && opts && opts.prefill) {
    schedulePrefill = opts.prefill
    tab.__ctxRev = (tab.__ctxRev || 0) + 1
  }
  if (key === 'backup' && opts && opts.prefill) {
    backupPrefill = opts.prefill
    tab.__ctxRev = (tab.__ctxRev || 0) + 1
  }
  if (!isSys && opts && (opts.conn || opts.node || opts.dbName || opts.schema || opts.database)) {
    tab.__ctxRev = (tab.__ctxRev || 0) + 1
  }
  ctx.activeTab = tab.id
  if (S.connBarHidden) {
    tab.__owner = owner
    if (!S.hidden) buildHidden()
    if (!S.hidden.tabs.find(x => x.id === tab.id)) S.hidden.tabs.push(tab)
    S.hidden.activeTab = tab.id
    if (conn) { w.activeConn = owner; switchConnection(conn) }
    else w.activeConn = SYS_ID
  } else {
    w.activeConn = owner
    if (conn) switchConnection(conn)
  }
  S.tabRev = (S.tabRev || 0) + 1
  wsSave()
}

export function closeTab(id) {
  const w = curWs(); if (!w) return
  if (S.connBarHidden) {
    const arr = S.hidden.tabs
    const i = arr.findIndex(t => t.id === id)
    if (i < 0) return
    arr.splice(i, 1)
    if (S.hidden.activeTab === id) {
      const n = arr[Math.min(i, arr.length - 1)]
      S.hidden.activeTab = n ? n.id : null
    }
    syncHidden()
    if (S.hidden.activeTab) {
      const cur = arr.find(t => t.id === S.hidden.activeTab)
      if (cur && cur.__owner && cur.__owner !== SYS_ID) {
        w.activeConn = cur.__owner
        const c = connById(cur.__owner); if (c) switchConnection(c)
      }
    }
    S.tabRev = (S.tabRev || 0) + 1
    wsSave()
    return
  }
  const ctx = curCtx(); if (!ctx) return
  const i = (ctx.tabs || []).findIndex(t => t.id === id)
  if (i < 0) return
  ctx.tabs.splice(i, 1)
  if (ctx.activeTab === id) {
    const n = ctx.tabs[Math.min(i, ctx.tabs.length - 1)]
    ctx.activeTab = n ? n.id : null
  }
  S.tabRev = (S.tabRev || 0) + 1
  wsSave()
}

export function closeOtherTabs(id) {
  const w = curWs(); if (!w) return
  const list = activeTabs()
  for (let i = list.length - 1; i >= 0; i--) {
    if (list[i].id !== id) closeTab(list[i].id)
  }
}
export function closeTabsSide(id, side) {
  const list = activeTabs()
  const idx = list.findIndex(t => t.id === id)
  if (idx < 0) return
  const ids = side === 'right' ? list.slice(idx + 1).map(t => t.id) : list.slice(0, idx).map(t => t.id)
  ids.forEach(cid => closeTab(cid))
}
export function closeAllTabs() {
  const list = activeTabs().slice()
  list.forEach(t => closeTab(t.id))
}

/* ======================= workspaces ======================= */
function normalizeWorkspace(w) {
  if (!Array.isArray(w.connTabs)) {
    w.connTabs = [{ connId: w.connId || (activeConn() ? activeConn().id : 'c1'), tabs: w.tabs || [], activeTab: w.activeTab || null }]
    w.activeConn = w.connTabs[0].connId
  }
  delete w.tabs; delete w.activeTab; delete w.connId
  w.connTabs.forEach(ctx => {
    ctx.tabs = (ctx.tabs || []).map(sanitizeTab)
    if (ctx.tabs.length && !ctx.tabs.some(t => t.id === ctx.activeTab)) ctx.activeTab = ctx.tabs[0].id
  })
  if (!w.connTabs.some(c => c.connId === SYS_ID)) w.connTabs.push({ connId: SYS_ID, tabs: [], activeTab: null })
  if (!w.activeConn && w.connTabs.length) w.activeConn = w.connTabs[0].connId
  return w
}

export function initWorkspaces() {
  let saved = readJson(WS_KEY, null)
  if (!saved || !Array.isArray(saved.list) || !saved.list.length) {
    const c = activeConn()
    const q = freshQuery(c); q.title = '查询 1'
    saved = {
      active: 'ws-main',
      list: [{
        id: 'ws-main', name: '主工作台', group: '默认', pid: 12137,
        connTabs: [{ connId: c ? c.id : 'c1', tabs: [q], activeTab: q.id }, { connId: SYS_ID, tabs: [], activeTab: null }],
        activeConn: c ? c.id : 'c1'
      }]
    }
  }
  saved.list = saved.list.map(normalizeWorkspace)
  // drop persisted contexts whose connection no longer exists (e.g. stale reference-page state)
  const known = new Set(S.connections.map(c => c.id))
  saved.list.forEach(w => {
    w.connTabs = (w.connTabs || []).filter(c => c.connId === SYS_ID || known.has(c.connId))
    if (!w.connTabs.some(c => c.connId === SYS_ID)) w.connTabs.push({ connId: SYS_ID, tabs: [], activeTab: null })
    if (!w.connTabs.some(c => c.connId === w.activeConn)) w.activeConn = w.connTabs[0] ? w.connTabs[0].connId : SYS_ID
    if (w.id === 'ws-main' && !w.empty && !w.connTabs.some(c => c.connId !== SYS_ID)) {
      const c = activeConn()
      if (c) {
        const q = freshQuery(c); q.title = '查询 1'
        w.connTabs.unshift({ connId: c.id, tabs: [q], activeTab: q.id })
        w.activeConn = c.id
      }
    }
  })
  if (!saved.list.some(w => w.id === 'ws-main')) {
    const c = activeConn()
    const q = freshQuery(c); q.title = '查询 1'
    saved.list.unshift({ id: 'ws-main', name: '主工作台', group: '默认', pid: 12137, connTabs: [{ connId: c ? c.id : 'c1', tabs: [q], activeTab: q.id }, { connId: SYS_ID, tabs: [], activeTab: null }], activeConn: c ? c.id : 'c1' })
  }
  if (!saved.list.some(w => w.id === saved.active)) saved.active = saved.list[0].id
  S.ws = saved
  if (S.connBarHidden) buildHidden()
  wsApply(true)
}

function collectOpenTreeNodes() {
  const conns = []
  const dbs = []
  const groups = []
  const walk = (c, nodes, dbName) => {
    (nodes || []).forEach(n => {
      if (!n) return
      if (n.type === 'db') {
        if (n.open) dbs.push({ conn: c.id, db: n.name })
        walk(c, n.children, n.name)
      } else if (n.type === 'group') {
        if (n.open && dbName) groups.push({ conn: c.id, db: dbName, group: n.name })
        walk(c, n.children, dbName)
      }
    })
  }
  S.connections.forEach(c => {
    if (c.open) conns.push(c.id)
    walk(c, c.children, '')
  })
  return {
    conns,
    dbs,
    groups,
    treeCurDb: S.treeCurDb ? JSON.parse(JSON.stringify(S.treeCurDb)) : null,
    treeSel: S.treeSel || '',
    treeFilter: S.treeFilter || ''
  }
}
export function saveTreeSnapshot() {
  try { localStorage.setItem('uvcat.treeSnapshot', JSON.stringify(collectOpenTreeNodes())) } catch (e) {}
}
export function wsSave() {
  if (!S.ws) return
  if (S.restorePrompt && S.restorePrompt.open) return
  if (S.connBarHidden && S.hidden) syncHidden()
  try {
    const out = {
      active: S.ws.active,
      list: S.ws.list.map(w => {
        const cw = {}
        for (const k of Object.keys(w)) { if (k !== 'connTabs' && k !== 'empty') cw[k] = w[k] }
        const hasContent = (w.connTabs || []).some(ctx => ctx.connId !== SYS_ID && (ctx.tabs || []).length)
        if (!hasContent) cw.empty = true
        cw.connTabs = (w.connTabs || []).map(ctx => {
          const cc = {}
          for (const k of Object.keys(ctx)) { if (k !== 'tabs') cc[k] = ctx[k] }
          cc.tabs = (ctx.tabs || []).map(sanitizeTab)
          return cc
        })
        return cw
      })
    }
    localStorage.setItem(WS_KEY, JSON.stringify(out))
  } catch (e) {}
  saveTreeSnapshot()
}

export function wsApply(silent) {
  const w = curWs(); if (!w) return
  if (S.connBarHidden) buildHidden()
  const ctx = ctxOf(w, w.activeConn) || w.connTabs[0]
  if (ctx && ctx.connId !== SYS_ID) {
    const c = connById(ctx.connId); if (c) switchConnection(c)
  }
  S.tabRev = (S.tabRev || 0) + 1
  if (!silent) wsSave()
}

export function wsSwitch(id) {
  if (!S.ws || id === S.ws.active) return
  if (S.connBarHidden && S.hidden) syncHidden()
  const next = S.ws.list.find(w => w.id === id)
  if (!next) return
  S.ws.active = id
  wsApply()
  toast('已切换到工作台：' + next.name + '（工作进程 PID ' + (next.pid || 12137) + '）')
}

export function wsNew(name, group, connId) {
  if (!S.ws) return null
  if (S.ws.list.length >= WS_MAX) { toast('最多只能添加 ' + WS_MAX + ' 个工作台', 'i-x'); return null }
  const id = 'ws-' + Date.now().toString(36)
  const conn = connById(connId) || activeConn()
  const q = freshQuery(conn); q.title = '查询 1'
  const pid = 21000 + Math.floor(Math.random() * 7000)
  const w = {
    id, name: name || ('工作台 ' + (S.ws.list.length + 1)), group: group || '默认', pid,
    connTabs: [{ connId: conn ? conn.id : connId, tabs: [q], activeTab: q.id }, { connId: SYS_ID, tabs: [], activeTab: null }],
    activeConn: conn ? conn.id : connId
  }
  S.ws.list.push(w)
  S.ws.active = id
  wsApply()
  toast('已创建并切换到工作台：' + w.name + '（已启动独立工作进程 PID ' + pid + '）')
  return w
}

export function wsDelete(id) {
  if (id === 'ws-main') return
  S.ws.list = S.ws.list.filter(w => w.id !== id)
  if (S.ws.active === id) { S.ws.active = 'ws-main'; wsApply() }
  wsSave()
  toast('已删除工作台', 'i-x')
}

export function toggleConnBar() {
  const wasHidden = S.connBarHidden
  if (!wasHidden) {
    buildHidden()
    S.connBarHidden = true
    try { localStorage.setItem('uvcat.connbar', '0') } catch (e) {}
    toast('已收起连接标签栏：当前工作台合并显示全部查询标签')
  } else {
    syncHidden()
    S.connBarHidden = false
    try { localStorage.setItem('uvcat.connbar', '1') } catch (e) {}
    S.hidden = null
    const w = curWs()
    const c = w && w.activeConn ? connById(w.activeConn) : null
    if (c) switchConnection(c)
    toast('已展开连接标签栏：标签按数据库连接分组')
  }
  wsSave()
  S.tabRev = (S.tabRev || 0) + 1
}

/* ======================= history / global search ======================= */
export async function loadHistory() {
  try {
    const j = await api('/api/history?limit=50')
    if (j && j.ok !== false) {
      S.history = j.items || []
      S.historyTotal = j.total || S.history.length
    }
  } catch (e) {}
}

export async function clearHistory() {
  try {
    const j = await api('/api/history/clear', { method: 'POST', body: {} })
    if (j && j.ok) { S.history = []; S.historyTotal = 0; toast('历史已清空') } else toast((j && j.error) || '清空失败', 'i-x')
  } catch (e) { toast('清空失败：' + e.message, 'i-x') }
}

export function openConnIds() {
  const w = curWs(); if (!w) return []
  return (w.connTabs || []).filter(c => c.connId !== SYS_ID).map(c => c.connId)
}

export function searchIndex() {
  const out = []
  const ids = openConnIds()
  S.connections.forEach(conn => {
    // 已打开连接的树 + 其它已加载（_loaded）的连接树都参与本地搜索
    if (!ids.includes(conn.id) && !conn._loaded) return
    const dbNodes = []
    ;(conn.children || []).forEach(x => {
      if (x.type === 'db') dbNodes.push(x)
      else if (x.type === 'group') (x.children || []).forEach(c => { if (c.type === 'db') dbNodes.push(c) })
    })
    dbNodes.forEach(dbNode => {
      ;(dbNode.children || []).forEach(g => {
        if (g.type === 'group') {
          ;(g.children || []).forEach(k => {
            if (k.type === 'table' || k.type === 'view' || k.type === 'fn' || k.type === 'tr' || k.type === 'ev') {
              out.push({ conn, db: dbNode.name, gtype: g.name, type: k.type, name: k.name, schema: k.schema || dbNode.schema || '', comment: objectComment(k), database: k.database || dbNode.database || '' })
            }
          })
        }
      })
    })
  })
  return out
}

export function locateNode(conn, dbName, gtype, name, type) {
  openConnTab(conn)
  if (!conn.open) conn.open = true
  let dbNode = null
  ;(conn.children || []).forEach(x => {
    if (x.type === 'db' && x.name === dbName) dbNode = x
    else if (x.type === 'group') (x.children || []).forEach(c => { if (!dbNode && c.type === 'db' && c.name === dbName) dbNode = c })
  })
  if (dbNode) {
    dbNode.open = true
    const g = (dbNode.children || []).find(x => x.type === 'group' && x.name === gtype)
    if (g) g.open = true
  }
  S.treeCurDb = { connId: conn.id, name: conn.db === 'sqlserver' ? 'dbo' : dbName, database: conn.db === 'sqlserver' ? dbName : '' }
  S.treeSel = conn.id + '|' + type + '|' + name
  S.previewObj = { type, name, connId: conn.id, db: conn.db === 'sqlserver' ? 'dbo' : dbName, database: conn.db === 'sqlserver' ? dbName : '' }
  S.treeFilter = ''
  S.globalQuery = ''
  if (type === 'table') openTableTab(conn, conn.db === 'sqlserver' ? 'dbo' : dbName, name, 'table', conn.db === 'sqlserver' ? { database: dbName } : undefined)
}

/* ======================= transactions (real /api/tx/*) ======================= */
export async function refreshTx(conn) {
  const c = conn || activeConn()
  if (!c) return
  try {
    const cid = await ensureOpen(c)
    const j = await api('/api/tx/status?' + enc({ connection_id: cid }))
    if (!j || j.ok === false) {
      S.tx = { connId: c.id, autocommit: true, in_transaction: false, since_ms: 0, supported: false, loaded: true }
      return
    }
    S.tx = {
      connId: c.id,
      autocommit: j.autocommit !== false,
      in_transaction: !!j.in_transaction,
      since_ms: j.since_ms || 0,
      supported: true,
      loaded: true
    }
  } catch (e) {
    S.tx = { connId: c.id, autocommit: true, in_transaction: false, since_ms: 0, supported: false, loaded: true }
  }
}

async function txCall(path, body) {
  const c = activeConn(); if (!c) return null
  const cid = await ensureOpen(c)
  return api(path, { method: 'POST', body: Object.assign({ connection_id: cid }, body || {}) })
}

export async function toggleTxReal() {
  if (S.txBusy) return
  const c = activeConn(); if (!c) { toast('请先打开一个连接', 'i-x'); return }
  S.txBusy = true
  try {
    const cid = await ensureOpen(c)
    const st = await api('/api/tx/status?' + enc({ connection_id: cid }))
    if (!st || st.ok === false) { toast((st && st.error) || '该后端不支持会话级事务', 'i-x'); return }
    const auto = st.autocommit !== false
    if (auto) {
      const r1 = await api('/api/tx/autocommit', { method: 'POST', body: { connection_id: cid, enabled: false } })
      if (!r1 || r1.ok === false) { toast((r1 && r1.error) || '切换事务模式失败', 'i-x'); return }
      const r2 = await api('/api/tx/begin', { method: 'POST', body: { connection_id: cid } })
      await refreshTx(c)
      toast(r2 && r2.ok === false ? ((r2.error) || '开启事务失败') : '已切换为手动提交（事务已开始，需提交/回滚）', r2 && r2.ok === false ? 'i-x' : undefined)
    } else {
      if (st.in_transaction) await api('/api/tx/rollback', { method: 'POST', body: { connection_id: cid } })
      const r = await api('/api/tx/autocommit', { method: 'POST', body: { connection_id: cid, enabled: true } })
      if (!r || r.ok === false) { toast((r && r.error) || '切换事务模式失败', 'i-x'); return }
      await refreshTx(c)
      toast('已切换为自动提交')
    }
  } catch (e) { toast('事务切换失败：' + (e.message || e), 'i-x') }
  finally { S.txBusy = false }
}

export async function txBegin() {
  if (S.txBusy) return
  const c = activeConn(); if (!c) return
  S.txBusy = true
  try {
    const cid = await ensureOpen(c)
    if (!S.tx.loaded || S.tx.connId !== c.id) await refreshTx(c)
    if (S.tx.autocommit) {
      const r0 = await api('/api/tx/autocommit', { method: 'POST', body: { connection_id: cid, enabled: false } })
      if (!r0 || r0.ok === false) { toast((r0 && r0.error) || '关闭自动提交失败', 'i-x'); return }
    }
    const r = await api('/api/tx/begin', { method: 'POST', body: { connection_id: cid } })
    await refreshTx(c)
    if (r && r.ok === false) toast((r.error) || '开启事务失败', 'i-x')
    else toast('事务已开始')
  } catch (e) { toast('开启事务失败：' + (e.message || e), 'i-x') }
  finally { S.txBusy = false }
}

export async function txCommit() {
  if (S.txBusy) return
  S.txBusy = true
  try {
    const r = await txCall('/api/tx/commit')
    await refreshTx()
    if (r && r.ok === false) toast((r.error) || '提交失败', 'i-x')
    else toast('事务已提交')
  } catch (e) { toast('提交失败：' + (e.message || e), 'i-x') }
  finally { S.txBusy = false }
}

export async function txRollback() {
  if (S.txBusy) return
  S.txBusy = true
  try {
    const r = await txCall('/api/tx/rollback')
    await refreshTx()
    if (r && r.ok === false) toast((r.error) || '回滚失败', 'i-x')
    else toast('事务已回滚')
  } catch (e) { toast('回滚失败：' + (e.message || e), 'i-x') }
  finally { S.txBusy = false }
}

/* ======================= boot / 服务端重启恢复提示 ======================= */
function emptyWorkspaceObject() {
  return {
    active: 'ws-main',
    list: [{
      id: 'ws-main', name: '主工作台', group: '默认', pid: 12137,
      connTabs: [{ connId: SYS_ID, tabs: [], activeTab: null }],
      activeConn: SYS_ID, empty: true
    }]
  }
}
function resetConnectionTreeRuntime() {
  S.connections.forEach(c => {
    c._cid = ''
    c.open = false
    c._loaded = false
    c._loading = false
    c._error = ''
    c.children = []
  })
  S.treeCurDb = null
  S.treeSel = ''
  S.previewObj = null
  S.previewCols = {}
}
function workspaceHasRestorable(rawWs, treeSnap) {
  let tabs = 0
  let explicitEmpty = false
  try {
    const p = rawWs ? JSON.parse(rawWs) : null
    if (p && Array.isArray(p.list)) {
      p.list.forEach(w => {
        if (w && w.empty) explicitEmpty = true
        ;(w.connTabs || []).forEach(ctx => { tabs += (ctx.tabs || []).length })
      })
      if (p.list.length && !p.list.some(w => !w.empty)) explicitEmpty = true
    }
  } catch (e) {}
  if (tabs === 0 && explicitEmpty) return false
  const treeHas = !!(treeSnap && ((treeSnap.conns || []).length || (treeSnap.dbs || []).length || (treeSnap.groups || []).length))
  return tabs > 0 || treeHas
}
function findDbNode(nodes, name) {
  for (const n of (nodes || [])) {
    if (!n) continue
    if (n.type === 'db' && n.name === name) return n
    if (n.children) { const hit = findDbNode(n.children, name); if (hit) return hit }
  }
  return null
}
async function restoreTreeSnapshot(snap) {
  if (!snap) return
  const connIds = new Set()
  ;(snap.conns || []).forEach(id => connIds.add(id))
  ;(snap.dbs || []).forEach(it => { if (it && it.conn) connIds.add(it.conn) })
  ;(snap.groups || []).forEach(it => { if (it && it.conn) connIds.add(it.conn) })
  const w = curWs()
  if (w) (w.connTabs || []).forEach(ctx => { if (ctx.connId && ctx.connId !== SYS_ID) connIds.add(ctx.connId) })
  for (const id of connIds) {
    const c = connById(id)
    if (!c) continue
    try { await ensureOpen(c) } catch (e) {}
    if (!c.open) { try { await toggleConnTree(c) } catch (e) {} }
  }
  for (const it of (snap.dbs || [])) {
    const c = connById(it.conn)
    if (!c) continue
    const node = findDbNode(c.children, it.db)
    if (!node) continue
    try { if (!node.open || !node._loaded) await toggleDbNode(c, node) } catch (e) {}
  }
  for (const it of (snap.groups || [])) {
    const c = connById(it.conn)
    if (!c) continue
    const node = findDbNode(c.children, it.db)
    if (!node) continue
    const grp = (node.children || []).find(x => x && x.type === 'group' && x.name === it.group)
    if (grp) grp.open = true
  }
  if (snap.treeFilter) S.treeFilter = snap.treeFilter
  if (snap.treeCurDb && snap.treeCurDb.connId) {
    const c = connById(snap.treeCurDb.connId)
    if (c) {
      S.treeCurDb = Object.assign({}, snap.treeCurDb)
      if (snap.treeSel) S.treeSel = snap.treeSel
      await syncSessionSchema(c, S.treeCurDb, true)
    }
  }
  // 恢复每个连接当前窗口所用数据库（树快照缺失时用活动标签页 / 表标签的库兜底）
  const wNow = curWs()
  if (wNow) {
    for (const ctx of (wNow.connTabs || [])) {
      if (!ctx || !ctx.connId || ctx.connId === SYS_ID) continue
      const c = connById(ctx.connId)
      if (!c) continue
      const active = (ctx.tabs || []).find(t => t.id === ctx.activeTab) || (ctx.tabs || [])[0]
      if (!active) continue
      if (active.type === 'query') {
        const qdb = String(active.database || '')
        if (qdb) await applySessionSchema(c, qdb).catch(() => ({}))
        else if ((c.db === 'mysql' || c.db === 'mariadb') && c.dbname) await applySessionSchema(c, c.dbname).catch(() => ({}))
        continue
      }
      const tabDb = String(active.db || active.database || active.schema || '')
      const targetDb = tabDb || c.dbname || ''
      if (!targetDb) continue
      const treeIsThis = S.treeCurDb && S.treeCurDb.connId === c.id
      if (!treeIsThis) {
        S.treeCurDb = { connId: c.id, name: c.db === 'sqlserver' ? 'dbo' : targetDb, database: c.db === 'sqlserver' ? targetDb : '', dbName: targetDb }
      }
      await applySessionSchema(c, targetDb).catch(() => ({}))
    }
  }
  S.tabRev = (S.tabRev || 0) + 1
}
export async function acceptRestorePrompt() {
  const rp = S.restorePrompt
  if (!rp || !rp.open || rp.busy) return
  rp.busy = true
  const savedWs = rp.savedWs
  const savedTree = rp.savedTree
  const newInst = rp.newInstance
  try {
    if (savedWs) { try { localStorage.setItem(WS_KEY, savedWs) } catch (e) {} }
    rp.open = false; rp.busy = false
    try { if (newInst) localStorage.setItem('uvcat.serverInstance', newInst) } catch (e) {}
    initWorkspaces()
    await restoreTreeSnapshot(savedTree)
    wsSave()
    toast('已重新连接并恢复上次未保存的窗口与对象树连接')
  } catch (e) {
    rp.busy = false; rp.open = false
    toast('恢复失败：' + (e.message || e), 'i-x')
  } finally {
    rp.busy = false
    rp.savedWs = ''; rp.savedTree = null
  }
}
export function declineRestorePrompt() {
  const rp = S.restorePrompt
  if (!rp || !rp.open) return
  const newInst = rp.newInstance
  try { localStorage.removeItem('uvcat.treeSnapshot') } catch (e) {}
  try { if (newInst) localStorage.setItem('uvcat.serverInstance', newInst) } catch (e) {}
  rp.open = false; rp.busy = false; rp.savedWs = ''; rp.savedTree = null
  closeConnSessions()
  resetConnectionTreeRuntime()
  S.ws = emptyWorkspaceObject()
  S.hidden = null
  S.mobOpen = null
  S.tabRev = (S.tabRev || 0) + 1
  wsSave()
  toast('已关闭上次的窗口与连接，未恢复')
}

export async function boot() {
  document.documentElement.dataset.theme = S.theme
  try {
    await loadConnections()
  } catch (e) { toast('读取连接失败：' + (e.message || e), 'i-x') }
  let curInst = ''
  try {
    const h = await api('/api/health')
    curInst = (h && h.instance_id) || ''
  } catch (e) {}
  let prevInst = ''
  try { prevInst = localStorage.getItem('uvcat.serverInstance') || '' } catch (e) {}
  let rawWs = ''
  try { rawWs = localStorage.getItem(WS_KEY) || '' } catch (e) {}
  const treeSnap = readJson('uvcat.treeSnapshot', null)
  if (curInst && prevInst && prevInst !== curInst && workspaceHasRestorable(rawWs, treeSnap)) {
    S.restorePrompt.open = true
    S.restorePrompt.busy = false
    S.restorePrompt.savedWs = rawWs
    S.restorePrompt.savedTree = treeSnap
    S.restorePrompt.newInstance = curInst
    S.restorePrompt.oldInstance = prevInst
    closeConnSessions()
    resetConnectionTreeRuntime()
    S.ws = emptyWorkspaceObject()
    S.hidden = null
    S.tabRev = (S.tabRev || 0) + 1
  } else {
    if (curInst) { try { localStorage.setItem('uvcat.serverInstance', curInst) } catch (e) {} }
    initWorkspaces()
  }
  loadHistory()
  S.ready = true
}

/* ======================= panel head helpers ======================= */
export function openDockMenuFor(name, ev) {
  const btn = ev.currentTarget || ev.target
  const r = btn.getBoundingClientRect()
  S.dockMenu = { name, top: r.bottom + 4, left: Math.max(8, Math.min(r.left, window.innerWidth - 190)) }
}
export function startDrag(name, e) {
  S.dragName = name
  if (e && e.dataTransfer) {
    e.dataTransfer.effectAllowed = 'move'
    try { e.dataTransfer.setData('text/plain', name) } catch (_) {}
  }
}
export function endDrag() { S.dragName = null }
