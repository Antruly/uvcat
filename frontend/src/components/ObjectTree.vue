<script setup>
import { computed, nextTick, reactive, onMounted, onBeforeUnmount } from 'vue'
import {
  S, toggleConnTree, toggleDbNode, toggleGroup, selectTreeNode, openTableTab, openConnTab, openQueryTab, openModuleTab,
  setTreeCurContext, openDesignTab, openNewTableTab, openErTab, openSqlExport, openDdlModal, openCreateModal, openObjectDesign, askConfirm, refreshConnTree,
  connById, deleteConnection, loadConnections, toast, curWs, SYS_ID, ensureOpen
} from '../store'
import { api, enc } from '../api'
import { designQIdent, designQTable, normDesignEngine } from '../design'
import { can as permCan, why as permWhy } from '../perm'
import DbIcon from './DbIcon.vue'
import RoutineRunModal from './RoutineRunModal.vue'

const menu = reactive({ open: false, x: 0, y: 0, node: null, conn: null, dbName: '' })
const ren = reactive({ open: false, oldName: '', newName: '', node: null, conn: null, type: '', dbName: '', database: '', busy: false, error: '' })
const runDlg = reactive({ open: false, connId: '', schema: '', name: '', type: '' })
function openRoutineRunDialog(conn, schema, node) {
  if (!conn || !node) return
  if (!permCan('routine:execute')) { toast(permWhy('routine:execute'), 'i-x'); return }
  runDlg.connId = conn.id
  runDlg.schema = schema || ''
  runDlg.name = node.name || ''
  runDlg.type = String(node.routineType || '').toUpperCase()
  runDlg.open = true
}
const menuRef = reactive({ el: null })
const GROUP_LIMIT = 200
const FILTER_LIMIT = 400

const filterText = computed(() => (S.treeFilter || '').trim().toLowerCase())

function nodeMatches(node, f) {
  if (!f) return true
  if ((node.name || '').toLowerCase().includes(f)) return true
  if ((node.label || '').toLowerCase().includes(f)) return true
  if ((node.schema || '').toLowerCase().includes(f)) return true
  if ((node.comment || '').toLowerCase().includes(f)) return true
  if ((node.remarks || '').toLowerCase().includes(f)) return true
  if ((node.description || '').toLowerCase().includes(f)) return true
  if (node.children && node.children.some(c => nodeMatches(c, f))) return true
  return false
}
function allDbNodes(conn) {
  const arr = []
  ;(conn.children || []).forEach(x => {
    if (x.type === 'db') arr.push(x)
    else if (x.type === 'group') (x.children || []).forEach(c => { if (c.type === 'db') arr.push(c) })
  })
  return arr
}
function curDbName(conn) {
  if (S.treeCurDb && S.treeCurDb.connId === conn.id) return S.treeCurDb.dbName || S.treeCurDb.database || S.treeCurDb.name
  const d = allDbNodes(conn)[0]
  return d ? d.name : null
}
function iconFor(type) {
  const map = { db: ['i-db', 'ico-db'], table: ['i-tb', 'ico-tb'], view: ['i-vw', 'ico-vw'], fn: ['i-fn', 'ico-fn'], tr: ['i-tr', 'ico-tr'], ev: ['i-ev', 'ico-ev'], key: ['i-key', 'ico-ev'], tablespace: ['i-db', 'ico-db'] }
  return map[type] || ['i-tb', '']
}
function groupIconType(name) {
  if (/^系统数据库$/.test(name) || /^数据库$/.test(name)) return 'db'
  if (/^视图/.test(name)) return 'view'
  if (/^例程|存储过程|函数/.test(name)) return 'fn'
  if (/^触发器/.test(name)) return 'tr'
  if (/^事件/.test(name)) return 'ev'
  if (/^表空间/.test(name)) return 'tablespace'
  if (/^键/.test(name)) return 'key'
  return 'table'
}

const rows = computed(() => {
  const out = []
  const f = filterText.value
  let filteredTruncated = false
  const pushRows = (conn, node, depth, dbName, opts = {}) => {
    const rowDbName = node.type === 'db' ? node.name : dbName
    const key = conn.id + '|' + node.type + '|' + (node.database ? node.database + '.' : '') + (node.schema ? node.schema + '.' : '') + node.name
    out.push({ kind: 'node', node, conn, dbName: rowDbName, depth, key, isConn: node.type === 'connection', group: opts.group || node.type === 'group', type: opts.group ? 'group' : node.type })
    if (node.type === 'connection' && node._loading) { out.push({ kind: 'loading', depth: depth + 1 }); return }
    if (node.type === 'connection' && node._error) { out.push({ kind: 'error', text: node._error, depth: depth + 1 }); return }
    if (node.type === 'db' && node._loading) { out.push({ kind: 'loading', depth: depth + 1, conn, node }); return }
    if (node.type === 'db' && node._error) { out.push({ kind: 'error', text: node._error, depth: depth + 1, conn, node }); return }
    if (node.type === 'group') {
      if (node.open) {
        let kids = node.children || []
        const isKeys = conn.db === 'redis' && /^键/.test(node.name)
        const limit = isKeys ? 20 : GROUP_LIMIT
        if (!f && kids.length > limit && !node._showAll) {
          const total = kids.length
          kids = kids.slice(0, limit)
          kids.forEach(k => pushRows(conn, k, depth + 1, rowDbName))
          out.push({ kind: 'more', node, conn, depth: depth + 1, remaining: total - limit, total, label: '显示更多…（还有 ' + (total - limit) + ' 个，共 ' + total + ' 个' + (isKeys ? '键' : '对象') + '）' })
        } else {
          kids.forEach(k => pushRows(conn, k, depth + 1, rowDbName))
        }
      }
      return
    }
    if (node.children && (node.open || opts.forceOpen)) {
      node.children.forEach(c => {
        if (c.type === 'group') {
          if (f) {
            const kidsAll = (c.children || []).filter(k => nodeMatches(k, f))
            if (!kidsAll.length) return
            let kids = kidsAll
            if (kidsAll.length > FILTER_LIMIT) { kids = kidsAll.slice(0, FILTER_LIMIT); filteredTruncated = true }
            out.push({ kind: 'node', node: c, conn, dbName: rowDbName, depth: depth + 1.2, key: conn.id + '|group|' + c.name, group: true, type: 'group', _forceKids: kids })
            // 搜索不强制展开分组：保留用户当前收起/展开状态（点击分组行可切换）
            if (c.open) kids.forEach(k => pushRows(conn, k, depth + 2.2, rowDbName))
          } else {
            out.push({ kind: 'node', node: c, conn, dbName: rowDbName, depth: depth + 1.2, key: conn.id + '|group|' + c.name, group: true, type: 'group' })
            if (c.open) (c.children || []).forEach(k => pushRows(conn, k, depth + 2.2, rowDbName))
          }
        } else {
          if (f && !nodeMatches(c, f)) return
          pushRows(conn, c, depth + 1, rowDbName)
        }
      })
    }
  }

  S.connections.forEach(conn => {
    if (f) {
      // 未打开/未加载的连接不参与搜索，也不产生可定位的结果
      if (!conn || !conn._loaded) return
      const dbs = allDbNodes(conn)
      // 搜索只覆盖已经打开的库（_loaded：展开加载过对象）；没打开过的库不参与搜索。
      const openedDbs = dbs.filter(d => d && d._loaded)
      const connHit = (conn.name || '').toLowerCase().includes(f)
      const hitDbs = openedDbs.filter(d => nodeMatches(d, f))
      if (!connHit && !hitDbs.length) return
      out.push({ kind: 'node', node: conn, conn, dbName: null, depth: 0, key: conn.id + '|connection|' + conn.name, isConn: true, type: 'connection' })
      // 不强制展开：保留库/分组的 open 状态，搜索时也可点击收起/展开
      if (conn._loaded) (connHit ? openedDbs : hitDbs).forEach(d => pushRows(conn, d, 1, d.name))
      return
    }
    out.push({ kind: 'node', node: conn, conn, dbName: null, depth: 0, key: conn.id + '|connection|' + conn.name, isConn: true, type: 'connection' })
    if (conn._loading) out.push({ kind: 'loading', depth: 1 })
    else if (conn._error) out.push({ kind: 'error', text: conn._error, depth: 1 })
    else if (conn.open) {
      (conn.children || []).forEach(c => pushRows(conn, c, 1, c.type === 'db' ? c.name : (c.database || null)))
    }
  })
  if (filteredTruncated) out.push({ kind: 'note', depth: 0, text: '匹配项超过 ' + FILTER_LIMIT + ' 个，仅显示前 ' + FILTER_LIMIT + ' 个，请输入更精确的过滤条件' })
  return out
})

function rowPad(row) {
  const d = row.depth
  if (row.kind === 'loading' || row.kind === 'error' || row.kind === 'note') return ((d + 1) * 13 + 14) + 'px'
  if (row.kind === 'more') return (d * 13 + 30) + 'px'
  return (row.depth * 13 + 6) + 'px'
}
function isSel(row) { return S.treeSel && S.treeSel === row.key }
function isConnOpen(conn) { const w = curWs(); return !!(w && (w.connTabs || []).some(x => x.connId === conn.id)) }

async function clickRow(row, ev) {
  if (row.kind === 'more') { row.node._showAll = true; return }
  if (row.kind !== 'node') return
  const { conn, node, dbName } = row
  if (row.group) {
    if (filterText.value) { row.node.open = !row.node.open; return }
    toggleGroup(row.node)
    return
  }
  if (node.type === 'connection') {
    if (ev && ev.target.closest && ev.target.closest('.row-act')) { S.connModal.open = true; S.connModal.conn = conn; return }
    const wasOpen = !!conn.open
    openConnTab(conn)
    if (wasOpen) { conn.open = false; return }
    await toggleConnTree(conn)
    toast('当前连接：' + conn.name)
    setTreeCurContext(conn, node, null)
    if (conn.db === 'redis') openModuleTab('redis', { conn, node, dbName: null })
    else if (conn.db === 'mongo') openModuleTab('mongo', { conn, node, dbName: null })
    return
  }
  if (node.type === 'db') {
    selectTreeNode(conn, node, node.name)
    await toggleDbNode(conn, node)
    return
  }
  if (node.type === 'group') { toggleGroup(node); return }
  selectTreeNode(conn, node, dbName)
  if (node.type === 'table' || node.type === 'view') {
    if (window.matchMedia && window.matchMedia('(max-width: 820px)').matches) {
      S.mobOpen = null
      const ctx = nodeCtx(conn, node, dbName)
      openTableTab(conn, ctx.schema, node.name, node.type, { database: ctx.database })
    }
  }
}
function dblclickRow(row) {
  if (row.kind !== 'node' || row.group) return
  const { conn, node, dbName } = row
  const ctx = nodeCtx(conn, node, dbName)
  if (node.type === 'table' || node.type === 'view') {
    if (conn.db === 'redis') return
    openTableTab(conn, ctx.schema, node.name, node.type, { database: ctx.database })
  } else if (node.type === 'fn') {
    openObjectDesign(conn, ctx.schema, 'fn', node.name, { database: ctx.database })
  } else if (node.type === 'tr') {
    openObjectDesign(conn, ctx.schema, 'tr', node.name, { database: ctx.database })
  }
}

/* ======================= 右键菜单 ======================= */
function showMenu(row, e) {
  if (row.kind !== 'node' || row.group) {
    if (row.kind !== 'node' || !row.node) return
  }
  e.preventDefault(); e.stopPropagation()
  menu.node = row.node; menu.conn = row.conn; menu.dbName = row.dbName
  // 右键节点本身即为当前上下文，不依赖此前左键选中的节点
  setTreeCurContext(row.conn, row.node, row.dbName)
  menu.x = Math.min(e.clientX, window.innerWidth - 230)
  menu.y = Math.min(e.clientY, window.innerHeight - 320)
  menu.open = true
  nextTick(() => {
    const el = document.getElementById('treeCtxMenu')
    if (!el) return
    const r = el.getBoundingClientRect()
    menu.x = Math.max(4, Math.min(menu.x, window.innerWidth - r.width - 6))
    menu.y = Math.max(4, Math.min(menu.y, window.innerHeight - r.height - 6))
  })
}
function closeMenu() { menu.open = false }
function onDocClick(e) { if (menu.open && !(e.target.closest && e.target.closest('.dock-menu'))) closeMenu() }
function onKey(e) { if (e.key === 'Escape') closeMenu() }
function onScroll() { if (menu.open) closeMenu() }

/* ---------- 方言与执行助手 ---------- */
const DB_CAPS = {
  mysql: { sql: true, tables: true, views: true, procedures: true, triggers: true, events: true, extensions: false, newDb: true },
  mariadb: { sql: true, tables: true, views: true, procedures: true, triggers: true, events: true, extensions: false, newDb: true },
  postgres: { sql: true, tables: true, views: true, procedures: true, triggers: true, events: false, extensions: true, newDb: true },
  oracle: { sql: true, tables: true, views: true, procedures: true, triggers: true, events: false, extensions: false, newDb: true },
  sqlserver: { sql: true, tables: true, views: true, procedures: true, triggers: true, events: false, extensions: false, newDb: true },
  sqlite: { sql: true, tables: true, views: true, procedures: false, triggers: true, events: false, extensions: false, newDb: false },
  redis: { redis: true, newDb: false },
  mongo: { mongo: true, collections: true, newDb: true }
}
function engOf(conn) {
  const raw = String((conn && conn.db) || 'mysql').toLowerCase()
  // Redis 不是 SQL 设计方言，normDesignEngine 会把它归一化成 mysql，导致右键菜单落进 SQL 分支
  if (raw === 'redis') return 'redis'
  return normDesignEngine(raw)
}
function capsOf(conn) { return DB_CAPS[engOf(conn)] || DB_CAPS.mysql }
function qid(eng, n) { return designQIdent(eng, n) }
function qtable(eng, schema, table) {
  if (eng === 'sqlite') return qid(eng, table)
  if (eng === 'mongo') return (schema ? 'db.getSiblingDB(' + JSON.stringify(schema) + ')' : 'db') + '.getCollection(' + JSON.stringify(table) + ')'
  return designQTable(eng, schema, table)
}
function defaultSchema(conn, dbName) {
  return dbName || (S.treeCurDb && S.treeCurDb.connId === conn.id ? S.treeCurDb.name : '') || conn.dbname || ''
}
function nodeCtx(conn, node, dbName) {
  if (engOf(conn) === 'sqlserver') {
    const database = (node && node.database) || (node && node.type === 'db' ? node.name : '') || dbName || conn.dbname || 'master'
    let schema = (node && node.schema) || ''
    if (!schema && S.treeCurDb && S.treeCurDb.connId === conn.id && (S.treeCurDb.database || '') === database) schema = S.treeCurDb.name || ''
    if (!schema) schema = 'dbo'
    return { database, schema }
  }
  return { database: '', schema: defaultSchema(conn, dbName) }
}
function sqlTableRef(conn, schema, name, database) {
  const eng = engOf(conn)
  if (eng === 'sqlite') return qid(eng, name)
  if (eng === 'mongo' || eng === 'redis') return qtable(eng, schema, name)
  if (eng === 'sqlserver' && database) return qid(eng, database) + '.' + qid(eng, schema || 'dbo') + '.' + qid(eng, name)
  return qtable(eng, schema, name)
}
function engineOfTab(conn) { return engOf(conn) }
function openSql(conn, dbName, name, database) {
  const eng = engOf(conn)
  const s = defaultSchema(conn, dbName)
  const dbOpt = { database: eng === 'sqlserver' ? (database || '') : (s || '') }
  if (eng === 'mongo') return openQueryTab(conn, qtable('mongo', s, name) + '.find({}).limit(1000);', dbOpt)
  const t = eng === 'sqlserver' ? sqlTableRef(conn, s, name, database) : qtable(eng, s, name)
  if (eng === 'mysql' || eng === 'mariadb') return openQueryTab(conn, 'SELECT * FROM ' + t + '\nLIMIT 0, 1000;', dbOpt)
  if (eng === 'postgres' || eng === 'sqlite') return openQueryTab(conn, 'SELECT * FROM ' + t + '\nLIMIT 1000;', dbOpt)
  if (eng === 'sqlserver') return openQueryTab(conn, 'SELECT TOP 1000 * FROM ' + t + ';', dbOpt)
  return openQueryTab(conn, 'SELECT * FROM ' + t + ' FETCH FIRST 1000 ROWS ONLY;', dbOpt)
}
async function execSql(conn, sql) {
  const cid = await ensureOpen(conn)
  const j = await api('/api/query', { method: 'POST', body: { connection_id: cid, sql } })
  if (!j || j.ok === false) throw new Error(((j && j.code) ? '[' + j.code + '] ' : '') + ((j && j.error) || '执行失败'))
  return j
}
async function execSqlList(conn, list) {
  let last = null
  for (const sql of list) {
    try { last = await execSql(conn, sql) }
    catch (e) { throw new Error((e.message || String(e)) + ' · SQL: ' + sql) }
  }
  return last
}
async function copyText(txt, label) {
  try {
    if (navigator.clipboard && navigator.clipboard.writeText) await navigator.clipboard.writeText(txt)
    else {
      const ta = document.createElement('textarea'); ta.value = txt; ta.style.position = 'fixed'; ta.style.opacity = '0'
      document.body.appendChild(ta); ta.select(); document.execCommand('copy'); ta.remove()
    }
    toast((label || '已复制') + '：' + txt)
  } catch (e) { toast('复制失败：' + (e.message || String(e)), 'i-x') }
}
async function objOp(conn, op, kind, schema, name, extra, database) {
  const cid = await ensureOpen(conn)
  return api('/api/object/op', { method: 'POST', body: Object.assign({ connection_id: cid, op, kind, schema, name, database: database || '' }, extra || {}) })
}
function kindOfNode(node) {
  if (node.type === 'view') return 'view'
  if (node.type === 'fn') return String(node.routineType || '').toUpperCase() === 'FUNCTION' ? 'function' : 'procedure'
  if (node.type === 'table') return 'table'
  return 'table'
}
function nounOf(conn, type) {
  if (type === 'table') return engOf(conn) === 'mongo' ? '集合' : '表'
  return { view: '视图', fn: '程序', tr: '触发器', ev: '事件', tablespace: '表空间', db: '数据库', key: '键' }[type] || '对象'
}
function closeTabsForObject(conn, schema, name) {
  const w = curWs(); if (!w) return
  ;(w.connTabs || []).forEach(ctx => {
    if (ctx.connId !== conn.id) return
    const before = (ctx.tabs || []).length
    ctx.tabs = (ctx.tabs || []).filter(t => !((t.type === 'table' || t.type === 'design' || t.type === 'er') && t.name === name && ((t.db || t.dbName || '') === schema || t.type === 'er')))
    if (ctx.activeTab && !ctx.tabs.some(t => t.id === ctx.activeTab)) ctx.activeTab = ctx.tabs[0] ? ctx.tabs[0].id : null
    if (ctx.tabs.length !== before) S.tabRev = (S.tabRev || 0) + 1
  })
  if (S.hidden) buildHiddenSafe()
}
function closeTabsForDb(conn, dbName) {
  const w = curWs(); if (!w) return
  ;(w.connTabs || []).forEach(ctx => {
    if (ctx.connId !== conn.id && ctx.connId !== SYS_ID) return
    const before = (ctx.tabs || []).length
    ctx.tabs = (ctx.tabs || []).filter(t => {
      if (t.type === 'table') return t.db !== dbName
      if (t.type === 'design') return t.dbName !== dbName
      if (t.type === 'er') return t.dbName !== dbName || t.connId !== conn.id
      return true
    })
    if (ctx.activeTab && !ctx.tabs.some(t => t.id === ctx.activeTab)) ctx.activeTab = ctx.tabs[0] ? ctx.tabs[0].id : null
    if (ctx.tabs.length !== before) S.tabRev = (S.tabRev || 0) + 1
  })
}
function buildHiddenSafe() {
  const w = curWs(); if (!w) return
  const all = []
  w.connTabs.forEach(ctx => (ctx.tabs || []).forEach(t => { t.__owner = ctx.connId; all.push(t) }))
  const ac = (w.connTabs || []).find(c => c.connId === w.activeConn)
  S.hidden = { tabs: all, activeTab: (ac && ac.activeTab && all.some(t => t.id === ac.activeTab)) ? ac.activeTab : (all[0] ? all[0].id : null) }
}

/* ---------- 重命名弹窗 ---------- */
function openRename(node, conn, dbName, database) {
  ren.open = true
  ren.database = database || ''
  ren.oldName = node.name; ren.newName = node.name
  ren.node = node; ren.conn = conn; ren.type = node.type; ren.dbName = dbName || defaultSchema(conn, dbName)
  ren.busy = false; ren.error = ''
  setTimeout(() => { const el = document.getElementById('renInp'); if (el) { el.focus(); el.select() } }, 30)
}
function closeRename() { if (!ren.busy) { ren.open = false; ren.error = '' } }
async function doRename() {
  if (ren.busy) return
  const nv = String(ren.newName || '').trim()
  const old = ren.oldName
  ren.error = ''
  if (!nv) { ren.error = '名称不能为空'; return }
  if (nv === old) { closeRename(); return }
  const conn = ren.conn
  const schema = ren.dbName || defaultSchema(conn, ren.dbName)
  if (ren.type === 'tr' || ren.type === 'ev' || ren.type === 'tablespace') {
    ren.error = '后端对象操作接口不支持重命名' + nounOf(conn, ren.type) + '；请在新查询页执行对应的 ALTER 语句'
    return
  }
  ren.busy = true
  try {
    const kind = kindOfNode(ren.node)
    let j = await objOp(conn, 'rename', kind, schema, old, { new_name: nv }, ren.database || '')
    if (!j || j.ok === false) {
      ren.error = ((j && j.code) ? '[' + j.code + '] ' : '') + ((j && (j.error || j.message)) || '重命名失败')
      toast('重命名失败：' + ren.error, 'i-x')
      return
    }
    // 同步已打开的表 / 设计标签
    const w = curWs()
    if (w) {
      (w.connTabs || []).forEach(ctx => (ctx.tabs || []).forEach(t => {
        if ((t.type === 'table' || t.type === 'design') && t.name === old && t.connId === conn.id && ((t.db || t.dbName || '') === schema || !schema)) {
          t.name = nv; t.title = (t.type === 'design' ? '设计表 · ' : '') + nv
          if (t.type === 'table') { t._metaCols = null }
        }
      }))
    }
    if (S.previewObj && S.previewObj.name === old && S.previewObj.connId === conn.id) S.previewObj.name = nv
    ren.open = false
    toast('已重命名' + nounOf(conn, ren.type) + '：' + old + ' → ' + nv + (j.sql ? '（' + j.sql + '）' : ''), 'i-check')
    await refreshConnTree(conn, engOf(conn) === 'sqlserver' ? (ren.database || schema) : schema, { forceOpen: true, expandObject: ren.type === 'table' ? nv : '' })
  } catch (e) {
    ren.error = e.message || String(e)
    toast('重命名失败：' + ren.error, 'i-x')
  } finally { ren.busy = false }
}

/* ---------- 表 / 对象操作 ---------- */
function confirmOpts(action, conn, schema, name, detail) {
  return {
    title: '确认' + action + '？', target: (conn ? conn.name + ' · ' : '') + (schema ? schema + '.' : '') + name,
    msg: '该操作属于敏感数据库操作，执行后可能无法撤销，请确认对象无误后继续。',
    detail: detail || '', action, okText: '确认' + action, danger: true
  }
}
async function doTruncate(node, conn, schema, database) {
  const eng = engOf(conn)
  const target = sqlTableRef(conn, schema, node.name, database)
  const ok = await askConfirm(confirmOpts('清空表', conn, schema, node.name, '将执行 DELETE FROM ' + target + '，表内所有数据会被删除且无法回滚。'))
  if (!ok) return
  try {
    const j = await objOp(conn, 'truncate', 'table', schema, node.name, null, database)
    if (!j || j.ok === false) { toast('清空失败：' + (((j && j.code) ? '[' + j.code + '] ' : '') + ((j && j.error) || '未知错误')), 'i-x'); return }
    toast('已清空表：' + node.name + (j.sql ? '（' + j.sql + '）' : ''), 'i-x')
    await refreshConnTree(conn, eng === 'sqlserver' ? database : schema, { forceOpen: true })
  } catch (e) { toast('清空失败：' + (e.message || String(e)), 'i-x') }
}
async function doDrop(node, conn, schema, kindOverride, database) {
  const eng = engOf(conn)
  const kind = kindOverride || kindOfNode(node)
  const label = nounOf(conn, node.type)
  const detailMap = {
    table: '将执行 DROP ' + (eng === 'mongo' ? 'COLLECTION ' : 'TABLE ') + qtable(eng, schema, node.name) + '，表结构与全部数据会删除。',
    view: '将执行 DROP VIEW ' + qtable(eng, schema, node.name) + '。',
    procedure: '将执行 DROP PROCEDURE ' + qtable(eng, schema, node.name) + '。',
    function: '将执行 DROP FUNCTION ' + qtable(eng, schema, node.name) + '。',
    tr: '将通过 POST /api/alter/trigger（action=drop）删除触发器 ' + node.name + '。',
    ev: '将通过 POST /api/alter/event（action=drop）删除事件 ' + node.name + '。',
    tablespace: '将执行 DROP TABLESPACE ' + qid(eng, node.name) + '。'
  }
  const ok = await askConfirm(confirmOpts('删除' + label, conn, schema, node.name, detailMap[kind] || ('将删除' + label + ' ' + node.name + '。')))
  if (!ok) return
  try {
    let j = null
    const cid = await ensureOpen(conn)
    if (eng === 'mongo' && node.type === 'table') {
      j = await api('/api/mongo/collection', { method: 'POST', body: { connection_id: cid, collection: node.name, action: 'drop' } })
    } else if (node.type === 'tr') {
      j = await api('/api/alter/trigger', { method: 'POST', body: { connection_id: cid, schema, name: node.name, action: 'drop' } })
    } else if (node.type === 'ev') {
      j = await api('/api/alter/event', { method: 'POST', body: { connection_id: cid, schema, name: node.name, action: 'drop' } })
    } else if (node.type === 'tablespace') {
      j = await api('/api/query', { method: 'POST', body: { connection_id: cid, sql: 'DROP TABLESPACE ' + qid(eng, node.name) } })
    } else {
      j = await objOp(conn, 'drop', kind, schema, node.name, { cascade: false }, database)
    }
    if (!j || j.ok === false) { toast('删除失败：' + (((j && j.code) ? '[' + j.code + '] ' : '') + ((j && j.error) || '未知错误')), 'i-x'); return }
    const sqlText = j.sql ? (Array.isArray(j.sql) ? j.sql.join(' ') : j.sql) : ''
    toast('已删除' + label + '：' + node.name + (sqlText ? '（' + sqlText + '）' : ''), 'i-x')
    closeTabsForObject(conn, schema, node.name)
    await refreshConnTree(conn, eng === 'sqlserver' ? database : schema, { forceOpen: true })
  } catch (e) { toast('删除失败：' + (e.message || String(e)), 'i-x') }
}
async function doDropDb(dbNode, conn) {
  const eng = engOf(conn)
  const db = dbNode.name
  const ok = await askConfirm(confirmOpts('删除数据库', conn, '', db, (eng === 'postgres' ? '将执行 DROP SCHEMA ' : '将执行 DROP DATABASE ') + qid(eng, db) + '，库内所有对象与数据都会删除且无法恢复。'))
  if (!ok) return
  try {
    const j = await objOp(conn, 'drop', 'database', '', db)
    if (!j || j.ok === false) { toast('删除失败：' + (((j && j.code) ? '[' + j.code + '] ' : '') + ((j && j.error) || '未知错误')), 'i-x'); return }
    toast('已删除数据库：' + db + (j.sql ? '（' + j.sql + '）' : ''), 'i-x')
    closeTabsForDb(conn, db)
    await refreshConnTree(conn, '', { forceOpen: true })
  } catch (e) { toast('删除失败：' + (e.message || String(e)), 'i-x') }
}
async function doClearRedis(conn) {
  const ok = await askConfirm({ title: '清空当前 Redis 库？', target: conn.name, msg: '将执行 FLUSHDB，当前连接库内的全部键会被删除且无法回滚。', detail: 'SQL/命令：FLUSHDB', action: '清空当前库', okText: '确认清空', danger: true })
  if (!ok) return
  try {
    await execSql(conn, 'FLUSHDB')
    toast('已清空 Redis 当前库', 'i-x')
    await refreshConnTree(conn, '', { forceOpen: true })
  } catch (e) { toast('清空失败：' + (e.message || String(e)), 'i-x') }
}
async function duplicateTable(node, conn, schema, database) {
  const eng = engOf(conn)
  const tb = node.name
  if (eng === 'mongo' || eng === 'redis') { toast('当前引擎不支持通过 SQL 复制对象', 'i-x'); return }
  const d = new Date(), p2 = n => String(n).padStart(2, '0')
  let nn = tb + '_' + d.getFullYear() + p2(d.getMonth() + 1) + p2(d.getDate()) + '_' + p2(d.getHours()) + p2(d.getMinutes()) + p2(d.getSeconds())
  const T = sqlTableRef(conn, schema, tb, database), N = sqlTableRef(conn, schema, nn, database)
  let sqls
  if (eng === 'mysql' || eng === 'mariadb') sqls = ['CREATE TABLE ' + N + ' LIKE ' + T, 'INSERT INTO ' + N + ' SELECT * FROM ' + T]
  else if (eng === 'postgres') sqls = ['CREATE TABLE ' + N + ' (LIKE ' + T + ' INCLUDING ALL)', 'INSERT INTO ' + N + ' SELECT * FROM ' + T]
  else if (eng === 'sqlite') sqls = ['CREATE TABLE ' + N + ' AS SELECT * FROM ' + T]
  else if (eng === 'oracle') sqls = ['CREATE TABLE ' + N + ' AS SELECT * FROM ' + T]
  else if (eng === 'sqlserver') sqls = ['SELECT * INTO ' + N + ' FROM ' + T]
  else { toast('当前引擎不支持复制表', 'i-x'); return }
  try {
    await execSqlList(conn, sqls)
    toast('已复制表 ' + tb + ' → ' + nn + '（结构 + 数据）', 'i-copy')
    await refreshConnTree(conn, eng === 'sqlserver' ? database : schema, { forceOpen: true, expandObject: nn })
    openTableTab(conn, schema, nn, 'table', { database: database || '' })
  } catch (e) { toast('复制失败：' + (e.message || String(e)), 'i-x') }
}
async function executeDbQuery(conn, sql) {
  try { await execSql(conn, sql); toast('执行成功') } catch (e) { toast('执行失败：' + (e.message || String(e)), 'i-x') }
}

/* ---------- 菜单项 ---------- */
function menuItems() {
  const node = menu.node, conn = menu.conn, dbName = menu.dbName
  if (!node || !conn) return []
  const items = []
  const act = (label, icon, fn, disabled, extra) => items.push(Object.assign({ label, icon, fn, disabled: !!disabled }, extra || {}))
  const sep = () => items.push({ sep: true })
  const eng = engOf(conn)
  const _ctx = nodeCtx(conn, node, dbName)
  const schema = _ctx.schema
  const database = _ctx.database
  const openMod = (key) => openModuleTab(key, { conn, node, dbName, schema, database })
  const caps = capsOf(conn)
  const dbOfNode = (type) => {
    if (node.type === 'db') return node.name
    if (dbName) return dbName
    return eng === 'mysql' || eng === 'mariadb' ? '' : (conn.dbname || '')
  }

  if (node.type === 'table') {
    const noun = eng === 'mongo' ? '集合' : '表'
    act('打开' + noun + '（前 1000 行）', 'i-tb', () => openTableTab(conn, schema, node.name, 'table', { database }))
    if (!caps.redis) act('编辑' + noun + '（解锁编辑）', 'i-edit', () => openTableTab(conn, schema, node.name, 'table', { edit: true, database }))
    act('在查询页打开', 'i-play', () => openSql(conn, schema, node.name, database))
    act('设计表…', 'i-edit', () => openDesignTab(conn, schema, node.name, { database }))
    act('查看 DDL', 'i-copy', () => openDdlModal(conn, schema, node.name, 'table', database))
    act('查看 ER 关系图', 'i-plan', () => openErTab(conn, schema))
    sep()
    act('导出 CSV…', 'i-down', () => openMod('export'))
    act('导出 SQL 文件…', 'i-down', () => openSqlExport({ connId: conn.id, engine: conn.db, dbName: schema, database, table: node.name }))
    act('导入数据到表…', 'i-plus', () => openMod('import'))
    act('备份表…', 'i-down', () => openMod('backup'))
    sep()
    act('重命名…', 'i-edit', () => openRename(node, conn, schema, database))
    if (!caps.redis && node.type === 'table' && eng !== 'mongo') act('清空表 TRUNCATE', 'i-tr', () => doTruncate(node, conn, schema, database))
    act('删除' + noun + ' DROP', 'i-x', () => doDrop(node, conn, schema, null, database), false, { danger: true })
    sep()
    if (eng !== 'mongo' && eng !== 'redis') act('复制表（结构 + 数据）', 'i-copy', () => duplicateTable(node, conn, schema, database))
    act('复制' + noun + '名', 'i-copy', () => copyText(node.name))
  } else if (node.type === 'view') {
    act('打开视图', 'i-vw', () => openTableTab(conn, schema, node.name, 'view', { database }))
    act('在查询页打开', 'i-play', () => openSql(conn, schema, node.name, database))
    act('设计视图…', 'i-edit', () => openObjectDesign(conn, schema, 'view', node.name, { database }))
    act('查看定义 DDL', 'i-copy', () => openDdlModal(conn, schema, node.name, 'view', database))
    act('导出…', 'i-down', () => openMod('export'))
    act('导出 SQL 文件…', 'i-down', () => openSqlExport({ connId: conn.id, engine: conn.db, dbName: schema, database, table: node.name }))
    sep()
    act('重命名…', 'i-edit', () => openRename(node, conn, schema, database))
    act('删除视图 DROP', 'i-x', () => doDrop(node, conn, schema, 'view', database), false, { danger: true })
  } else if (node.type === 'fn') {
    const isFn = String(node.routineType || '').toUpperCase() === 'FUNCTION'
    act('运行…', 'i-play', () => openRoutineRunDialog(conn, schema, node), !permCan('routine:execute'), { title: permCan('routine:execute') ? '输入参数并运行，查看返回结果' : permWhy('routine:execute') })
    act('查看定义', 'i-copy', () => openDdlModal(conn, schema, node.name, 'fn', database))
    act('设计（ALTER）…', 'i-edit', () => openObjectDesign(conn, schema, 'fn', node.name, { database }))
    act('在查询页打开', 'i-play', () => openQueryTab(conn, (isFn ? 'SELECT ' : 'CALL ') + (eng === 'sqlserver' ? sqlTableRef(conn, schema, node.name, database) : qtable(eng, schema, node.name)) + '();', { database: eng === 'sqlserver' ? (database || '') : (schema || '') }))
    sep()
    act('重命名…', 'i-edit', () => openRename(node, conn, schema, database))
    act('删除 DROP', 'i-x', () => doDrop(node, conn, schema, kindOfNode(node), database), false, { danger: true })
  } else if (node.type === 'tr') {
    act('查看定义', 'i-copy', () => openDdlModal(conn, schema, node.name, 'tr', database))
    act('设计（ALTER）…', 'i-edit', () => openObjectDesign(conn, schema, 'tr', node.name, { database }))
    sep()
    act('删除 DROP', 'i-x', () => doDrop(node, conn, schema, 'tr', database), false, { danger: true })
  } else if (node.type === 'ev') {
    act('查看定义', 'i-copy', () => openDdlModal(conn, schema, node.name, 'ev', database))
    act('设计（ALTER）…', 'i-edit', () => openObjectDesign(conn, schema, 'ev', node.name, { database }))
    sep()
    act('删除 DROP', 'i-x', () => doDrop(node, conn, schema, 'ev', database), false, { danger: true })
  } else if (node.type === 'tablespace') {
    act('扩展数据文件…', 'i-plus', () => openQueryTab(conn, 'ALTER TABLESPACE ' + qid(eng, node.name) + ' ADD DATAFILE '))
    sep()
    act('删除表空间 DROP', 'i-x', () => doDrop(node, conn, schema, 'tablespace'), false, { danger: true })
    sep()
    act('刷新', 'i-refresh', () => refreshConnTree(conn, eng === 'sqlserver' ? database : schema, { forceOpen: true }))
  } else if (node.type === 'key') {
    act('打开键浏览器', 'i-key', () => openMod('redis'))
    act('在查询页打开', 'i-play', () => openQueryTab(conn, 'GET ' + JSON.stringify(node.name)))
    act('复制键名', 'i-copy', () => copyText(node.name))
    sep()
    act('刷新', 'i-refresh', () => refreshConnTree(conn, eng === 'sqlserver' ? database : schema, { forceOpen: true }))
  } else if (node.type === 'db') {
    const db = node.name
    if (eng === 'redis') {
      act('打开键浏览器', 'i-key', () => openMod('redis'))
      act('清空当前库 FLUSHDB', 'i-tr', () => doClearRedis(conn), false, { danger: true })
      sep()
      act('刷新', 'i-refresh', () => refreshConnTree(conn, '', { forceOpen: true }))
      return items
    }
    if (eng === 'mongo') {
      act('新建集合…', 'i-plus', () => openCreateModal(conn, db, 'collection'))
      act('在此库新建查询', 'i-play', () => openQueryTab(conn, 'db.getSiblingDB(' + JSON.stringify(db) + ').getCollectionNames()', { database: db }))
      act('打开 MongoDB 命令窗口（' + db + '）', 'i-play', () => { try { window.__uvMongoCmdPendingDb = db } catch (e) {} openMod('mongosh') })
      act('查看 ER 关系图', 'i-plan', () => openErTab(conn, db))
      sep()
      act('刷新', 'i-refresh', () => refreshConnTree(conn, db, { forceOpen: true }))
      act('删除数据库…', 'i-x', () => doDropDb({ name: db }, conn), false, { danger: true })
      return items
    }
    act('新建表…', 'i-tb', () => openNewTableTab(conn, eng === 'sqlserver' ? 'dbo' : db, eng === 'sqlserver' ? { database: db } : undefined), !caps.sql)
    act('新建视图…', 'i-vw', () => openCreateModal(conn, eng === 'sqlserver' ? 'dbo' : db, 'view', eng === 'sqlserver' ? { database: db } : undefined), !caps.views)
    act('新建存储过程…', 'i-fn', () => openCreateModal(conn, eng === 'sqlserver' ? 'dbo' : db, 'routine', eng === 'sqlserver' ? { database: db } : undefined), !caps.procedures)
    act('新建触发器…', 'i-tr', () => openCreateModal(conn, eng === 'sqlserver' ? 'dbo' : db, 'trigger', eng === 'sqlserver' ? { database: db } : undefined), !caps.triggers)
    if (caps.events) act('新建事件…', 'i-ev', () => openCreateModal(conn, db, 'event'))
    if (eng === 'postgres') {
      sep()
      act('安装扩展（插件）…', 'i-key', () => openCreateModal(conn, db, 'extension'))
      act('新建 Schema…', 'i-plus', () => openCreateModal(conn, db, 'schema'))
      act('新建序列…', 'i-plus', () => openCreateModal(conn, db, 'sequence'))
    }
    sep()
    act('查看 ER 关系图', 'i-plan', () => openErTab(conn, db))
    act('新建查询', 'i-play', () => openQueryTab(conn, 'SELECT * FROM ' + (eng === 'sqlserver' ? qid(eng, db) + '.' : qtable(eng, db, '')) + ';', { database: db }))
    act('打开 SQL 命令窗口（' + db + '）', 'i-play', () => openModuleTab('sqlcmd', { conn, database: db }))
    act('备份/还原 此库…', 'i-down', () => openMod('backup'))
    act('从备份还原…', 'i-hist', () => openModuleTab('backup', { conn, node, dbName: db, schema: db, database, prefill: { focus: 'restore', pick: true, targetConnId: conn.id, targetSchema: db } }))
    act('导出 SQL（结构+数据）…', 'i-copy', () => openSqlExport({ connId: conn.id, engine: conn.db, dbName: db }))
    act('导入向导…', 'i-plus', () => openMod('import'))
    act('数据字典…', 'i-tb', () => openMod('dictionary'))
    act('结构对比…', 'i-copy', () => openMod('sync-struct'))
    act('数据同步…', 'i-refresh', () => openMod('sync-data'))
    act('数据传输…', 'i-refresh', () => openMod('transfer'))
    sep()
    act('刷新', 'i-refresh', () => refreshConnTree(conn, db, { forceOpen: true }))
    act('删除数据库…', 'i-x', () => doDropDb(node, conn), false, { danger: true })
  } else if (node.type === 'group') {
    const g = node.name
    const gtype = groupIconType(g)
    if (gtype === 'table') act('新建表…', 'i-tb', () => openNewTableTab(conn, schema, eng === 'sqlserver' ? { database } : undefined), !caps.tables || caps.redis)
    else if (gtype === 'view') act('新建视图…', 'i-vw', () => openCreateModal(conn, schema, 'view', eng === 'sqlserver' ? { database } : undefined), !caps.views)
    else if (gtype === 'fn') act('新建存储过程…', 'i-fn', () => openCreateModal(conn, schema, 'routine', eng === 'sqlserver' ? { database } : undefined), !caps.procedures)
    else if (gtype === 'tr') act('新建触发器…', 'i-tr', () => openCreateModal(conn, schema, 'trigger', eng === 'sqlserver' ? { database } : undefined), !caps.triggers)
    else if (gtype === 'ev') act('新建事件…', 'i-ev', () => openCreateModal(conn, schema, 'event'), !caps.events)
    else if (gtype === 'tablespace') act('新建表空间…', 'i-db', () => openCreateModal(conn, schema, 'tablespace'))
    if (gtype === 'table' || gtype === 'tr' || gtype === 'ev') act('查看 ER 关系图', 'i-plan', () => openErTab(conn, schema))
    act('刷新', 'i-refresh', () => refreshConnTree(conn, eng === 'sqlserver' ? database : schema, { forceOpen: true }))
  } else if (node.type === 'connection') {
    if (eng === 'redis') {
      act('打开键浏览器', 'i-key', () => openMod('redis'))
      act('打开 Redis 命令窗口', 'i-play', () => openMod('rediscli'))
      act('备份 RDB…', 'i-down', () => openMod('backup'))
      act('导入 / 导出…', 'i-copy', () => openMod('export'))
    } else if (eng === 'mongo') {
      act('打开集合工作台', 'i-db', () => { try { if (S.treeCurDb && S.treeCurDb.connId === conn.id && S.treeCurDb.name) window.__uvMongoPendingDb = S.treeCurDb.name } catch (e) {} openMod('mongo') })
      act('打开 MongoDB 命令窗口', 'i-play', () => { try { window.__uvMongoCmdPendingDb = S.treeCurDb && S.treeCurDb.connId === conn.id ? S.treeCurDb.name : (conn.dbname || '') } catch (e) {} openMod('mongosh') })
      sep()
      act('备份 (mongodump)…', 'i-down', () => openMod('backup'))
    } else {
      act('新建查询', 'i-play', () => openQueryTab(conn, '-- ' + conn.name + '\n'))
      act('打开 SQL 命令窗口', 'i-play', () => openModuleTab('sqlcmd', { conn }))
      act('新建数据库…', 'i-db', () => openCreateModal(conn, '', 'database'), !caps.newDb)
      if (eng === 'postgres') act('安装扩展 / 插件…', 'i-key', () => openCreateModal(conn, conn.dbname || '', 'extension'))
      act('查看 ER 关系图', 'i-plan', () => openErTab(conn, conn.dbname || ''))
      sep()
      act('备份/还原 数据库…', 'i-down', () => openMod('backup'))
      act('从备份还原…', 'i-hist', () => openModuleTab('backup', { conn, prefill: { focus: 'restore', pick: true, targetConnId: conn.id } }))
      act('导入向导…', 'i-plus', () => openMod('import'))
      act('导出…', 'i-copy', () => openMod('export'))
      act('导出 SQL 文件…', 'i-copy', () => openSqlExport({ connId: conn.id, engine: conn.db, dbName: conn.dbname || '' }))
      act('结构对比…', 'i-copy', () => openMod('sync-struct'))
      act('数据同步…', 'i-refresh', () => openMod('sync-data'))
      act('数据传输…', 'i-refresh', () => openMod('transfer'))
    }
    if (isConnOpen(conn)) {
      sep()
      act('关闭连接标签', 'i-x', () => {
        const w = curWs()
        if (w) { w.connTabs = w.connTabs.filter(c => c.connId !== conn.id); if (w.activeConn === conn.id) w.activeConn = w.connTabs[0] ? w.connTabs[0].connId : SYS_ID }
        toast('已关闭连接标签：' + conn.name)
      })
    }
    sep()
    act('刷新', 'i-refresh', async () => { await refreshConnTree(conn, conn.dbname || '', { forceOpen: true }); toast('已刷新对象列表') })
    act('编辑连接…', 'i-edit', () => { S.connModal.open = true; S.connModal.conn = conn })
    act('复制连接', 'i-copy', async () => {
      try {
        const body = { name: conn.name + '-copy', kind: conn.db, host: conn.host, port: Number(conn.port) || 0, user: conn.user, database: conn.dbname, password: '', save_password: false }
        const j = await api('/api/connections', { method: 'POST', body })
        if (j && j.ok) { await loadConnections(); toast('已复制连接：' + body.name) } else toast('复制失败：' + ((j && j.error) || ''), 'i-x')
      } catch (e) { toast('复制失败：' + (e.message || String(e)), 'i-x') }
    })
    act('删除连接', 'i-x', async () => {
      const ok = await askConfirm({ title: '删除连接？', target: conn.name, msg: '将从已保存连接中删除 ' + conn.name + '（不会删除数据库里的数据）。', detail: 'DELETE POST /api/connections/delete', action: '删除连接', okText: '确认删除', danger: true })
      if (!ok) return
      const j = await deleteConnection(conn.name)
      if (j && j.ok) toast('已删除连接：' + conn.name, 'i-x')
      else toast('删除失败：' + ((j && j.error) || ''), 'i-x')
    })
  }
  return items
}
function menuTitle() {
  const n = menu.node; if (!n) return ''
  if (n.type === 'connection') return (menu.conn ? menu.conn.db + ' · ' : '') + n.name
  if (n.type === 'db') return (menu.conn ? menu.conn.name + ' · ' : '') + n.name
  if (n.type === 'group') return (menu.dbName || (menu.conn && menu.conn.name) || '') + ' · ' + n.name
  const ctx = menu.conn ? nodeCtx(menu.conn, n, menu.dbName) : { database: '', schema: menu.dbName || '' }
  const pre = ctx.database ? ctx.database + '.' : ''
  return (menu.conn ? menu.conn.name + ' · ' : '') + pre + (ctx.schema ? ctx.schema + '.' : '') + n.name
}
function runItem(it) {
  closeMenu()
  if (it && typeof it.fn === 'function') {
    try {
      const r = it.fn()
      if (r && r.then) r.catch(e => toast('操作失败：' + (e.message || String(e)), 'i-x'))
    } catch (e) { toast('操作失败：' + (e.message || String(e)), 'i-x') }
  }
}

onMounted(() => {
  document.addEventListener('click', onDocClick)
  document.addEventListener('keydown', onKey)
  window.addEventListener('scroll', onScroll, true)
})
onBeforeUnmount(() => {
  document.removeEventListener('click', onDocClick)
  document.removeEventListener('keydown', onKey)
  window.removeEventListener('scroll', onScroll, true)
})
</script>

<template>
  <div class="tree" id="tree" role="tree" aria-label="数据库对象">
    <template v-for="(row, idx) in rows" :key="row.key || (row.kind + idx)">
      <div v-if="row.kind === 'loading'" class="tree-row muted" :style="{ paddingLeft: rowPad(row) }">加载中…</div>
      <div v-else-if="row.kind === 'error'" class="tree-row" :style="{ paddingLeft: rowPad(row), color: 'var(--bad)' }">{{ row.text }}</div>
      <div v-else-if="row.kind === 'note'" class="tree-row muted" :style="{ paddingLeft: rowPad(row) }">{{ row.text }}</div>
      <div v-else-if="row.kind === 'more'" class="tree-row tree-more" :style="{ paddingLeft: rowPad(row) }" @click="clickRow(row)">
        <span class="chev"></span><span class="label" style="color:var(--accent)">{{ row.label }}</span>
      </div>
      <div v-else class="tree-row" :class="{ conn: row.isConn, 'is-open': row.isConn && isConnOpen(row.conn), sel: isSel(row) }"
           :data-name="row.node.name" :data-type="row.type" :data-db="row.dbName || ''" :data-schema="row.node.schema || ''" :data-database="row.node.database || ''" :data-conn="row.conn.id"
           :style="{ paddingLeft: rowPad(row) }" :title="row.group ? '' : (row.node.type === 'table' || row.node.type === 'view' ? '单击选中并预览；双击打开；右键更多操作' : '')"
           @click="clickRow(row, $event)" @dblclick="dblclickRow(row)" @contextmenu="showMenu(row, $event)">
        <span class="chev" :class="{ open: row.group ? (row._forceOpen || row.node.open) : row.node.open }">
          <svg v-if="row.group || (row.node.children && row.node.children.length) || row.isConn" class="ic" style="width:12px;height:12px"><use href="#i-chev"/></svg>
        </span>
        <DbIcon v-if="row.isConn" :kind="row.conn.db" />
        <svg v-else class="ic" :class="iconFor(row.group ? groupIconType(row.node.name) : row.node.type)[1]">
          <use :href="'#' + iconFor(row.group ? groupIconType(row.node.name) : row.node.type)[0]"/>
        </svg>
        <span class="label" :title="row.isConn ? (row.node.kind || row.node.name) : (row.node.comment || '')" :style="row.group ? { color: 'var(--fg-muted)' } : null">{{ row.isConn ? row.node.name : (row.node.label || row.node.name) }}</span>
        <span v-if="row.isConn" class="conn-engine">{{ row.node.label }}</span>
        <span v-if="row.group" class="cnt">{{ (row._forceKids || row.node.children || []).length }}</span>
        <span v-else-if="row.node.count" class="cnt">{{ row.node.count }}</span>
        <button v-if="row.isConn" class="row-act" data-act="edit" title="编辑连接" aria-label="编辑连接" @click.stop="S.connModal.open = true; S.connModal.conn = row.conn">
          <svg class="ic"><use href="#i-edit"/></svg>
        </button>
      </div>
    </template>
    <div v-if="!rows.length" class="muted" style="padding:18px 10px;font-size:12px;text-align:center">没有匹配的对象</div>

    <div v-if="menu.open" id="treeCtxMenu" class="dock-menu" role="menu" :style="{ left: menu.x + 'px', top: menu.y + 'px', minWidth: '210px', maxHeight: '80vh', overflow: 'auto' }" @click.stop>
      <div class="menu-title">{{ menuTitle() }}</div>
      <template v-for="(it, i) in menuItems()" :key="i">
        <hr v-if="it.sep">
        <button v-else role="menuitem" :data-i="i" :disabled="it.disabled" :title="it.title || ''" :style="it.danger ? { color: 'var(--danger)' } : null" @click="runItem(it)">
          <svg v-if="it.icon" class="ic"><use :href="'#' + it.icon"/></svg>{{ it.label }}
        </button>
      </template>
    </div>

    <div v-if="ren.open" class="modal-backdrop" id="renModal" style="z-index:260" @click.self="closeRename">
      <div class="modal" style="width:450px" role="dialog" aria-modal="true" aria-label="重命名">
        <div class="modal-h">
          <span class="cf-ico warn"><svg class="ic"><use href="#i-edit"/></svg></span>
          <span>重命名{{ nounOf(ren.conn, ren.type) }}？</span>
          <span class="spacer"></span>
          <button class="icon-btn" id="renX" title="关闭" @click="closeRename"><svg class="ic"><use href="#i-x"/></svg></button>
        </div>
        <div class="modal-b">
          <div class="cf-target">{{ ren.conn ? ren.conn.name : '' }} · {{ ren.oldName }}  →  <span id="renNewShow">{{ ren.newName || ren.oldName }}</span></div>
          <label class="field">新名称
            <input class="inp mono" id="renInp" v-model="ren.newName" autocomplete="off" spellcheck="false"
                   @input="ren.error = ''" @keydown.enter.prevent="doRename" @keydown.esc.prevent="closeRename">
          </label>
          <div class="cf-msg" style="margin-top:8px">重命名会立即修改数据库对象名（RENAME TABLE / ALTER … RENAME），依赖旧名称的 SQL、视图或程序需要同步修改。</div>
          <div v-if="ren.error" class="idx-error-box" id="renError" style="margin-top:8px">重命名失败：{{ ren.error }}</div>
        </div>
        <div class="modal-f">
          <button class="btn ghost" id="renCancel" :disabled="ren.busy" @click="closeRename">取消</button>
          <span class="spacer"></span>
          <button class="btn run" id="renOk" :disabled="ren.busy || !ren.newName || ren.newName.trim() === ren.oldName" :class="{ 'is-running': ren.busy }" @click="doRename">
            <svg class="ic"><use href="#i-check"/></svg>{{ ren.busy ? '重命名中…' : '确认重命名' }}
          </button>
        </div>
      </div>
    </div>

    <RoutineRunModal
      :open="runDlg.open"
      :conn-id="runDlg.connId"
      :schema="runDlg.schema"
      :name="runDlg.name"
      :type="runDlg.type"
      @close="runDlg.open = false"
    />
  </div>
</template>
