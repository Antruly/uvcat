<script setup>
import { computed, reactive, ref, watch, onMounted, onBeforeUnmount, nextTick } from 'vue'
import { S, WS_MAX, activeConn, toggleTheme, togglePanel, panelVisible, toggleTopBtns, toggleConnBar, openQueryTab, openConnTab, switchConnection, wsSwitch, wsNew, wsDelete, wsApply, wsSave, connById, openModuleTab, locateNode, searchIndex, toast, loadConnections, loadHistory, toggleConnTree, toggleDbNode, openConnIds } from '../store'
import { rawFetch, api, enc } from '../api'
import { P } from '../perm'
import DbIcon from './DbIcon.vue'
import AccountDrawer from './AccountDrawer.vue'
import { lang, toggleLang, t } from '../i18n'

const connPop = ref(false)
const accountOpen = ref(false)
const avatarText = computed(() => {
  const u = String(P.me.username || P.user || 'uv').trim()
  return (u.length >= 2 ? u.slice(0, 2) : u).toUpperCase()
})
const avatarTitle = computed(() => '我的账号（个人信息 / 我的访问 Key）')
const wsMenuOpen = ref(false)
const popPos = reactive({ top: 0, left: 0 })
const wsPos = reactive({ top: 0, left: 0 })
const searchPos = reactive({ top: 0, left: 0, width: 0 })
const wsNewForm = reactive({ name: '', group: '默认', connId: '' })
const wsNewOpen = ref(false)
const wsInput = ref(null)
const fileInput = ref(null)

const curConn = computed(() => activeConn())
const wsCur = computed(() => S.ws ? (S.ws.list.find(w => w.id === S.ws.active) || S.ws.list[0]) : null)
const wsCount = computed(() => S.ws ? S.ws.list.length : 1)
const wsName = computed(() => wsCur.value ? wsCur.value.name : '主工作台')

function wsTabCount(w) {
  return (w.connTabs || []).reduce((a, c) => a + ((c.tabs || []).length), 0)
}
function wsConnCount(w) {
  return (w.connTabs || []).filter(c => c.connId !== '__sys__').length
}
const grouped = computed(() => {
  const g = {}
  if (!S.ws) return g
  S.ws.list.forEach(w => { const k = w.group || '默认'; (g[k] = g[k] || []).push(w) })
  return g
})

function toggleConnPop() {
  if (connPop.value) { connPop.value = false; return }
  const r = document.getElementById('connPill').getBoundingClientRect()
  popPos.top = r.bottom + 6; popPos.left = r.left
  wsMenuOpen.value = false
  connPop.value = true
}
function pickConn(c) {
  connPop.value = false
  openConnTab(c)
  toast('已切换连接：' + c.name)
}
function openModal(conn) { S.connModal.open = true; S.connModal.conn = conn || null }

function toggleWsMenu() {
  if (wsMenuOpen.value) { wsMenuOpen.value = false; return }
  const r = document.getElementById('wsPill').getBoundingClientRect()
  wsPos.top = r.bottom + 6
  wsPos.left = Math.max(8, Math.min(r.left, window.innerWidth - 380))
  wsMenuOpen.value = true
  connPop.value = false
}
function pickWs(id) {
  if (id === S.ws.active) { wsMenuOpen.value = false; return }
  wsMenuOpen.value = false
  wsSwitch(id)
}
function delWs(id, ev) {
  ev.stopPropagation()
  wsDelete(id)
}
function openWsNew() {
  if (S.ws.list.length >= WS_MAX) { toast('最多只能添加 ' + WS_MAX + ' 个工作台', 'i-x'); return }
  wsMenuOpen.value = false
  wsNewForm.name = '工作台 ' + (S.ws.list.length + 1)
  wsNewForm.group = '默认'
  wsNewForm.connId = curConn.value ? curConn.value.id : (S.connections[0] ? S.connections[0].id : '')
  wsNewOpen.value = true
  nextTick(() => { const el = document.getElementById('wsNewName'); if (el) el.focus() })
}
function confirmWsNew() {
  const w = wsNew(wsNewForm.name.trim() || ('工作台 ' + (S.ws.list.length + 1)), wsNewForm.group.trim() || '默认', wsNewForm.connId)
  if (w) wsNewOpen.value = false
}

/* ---------- global search ---------- */
const searchOpen = ref(false)
const remoteItems = ref([])
const searchLoading = ref(false)
const activeIdx = ref(0)
let searchSeq = 0
let searchTimer = null
const MAX_SEARCH = 10
const SEARCH_CATS = [
  { key: 'all', zh: '全部', en: 'All' },
  { key: 'object', zh: '对象', en: 'Objects' },
  { key: 'history', zh: '历史', en: 'History' },
  { key: 'snippet', zh: '片段', en: 'Snippets' },
  { key: 'backup', zh: '备份', en: 'Backups' }
]
const savedCat = localStorage.getItem('uvcat.searchCategory') || 'all'
const searchCategory = ref(SEARCH_CATS.some(c => c.key === savedCat) ? savedCat : 'all')
function onSearchCatChange() {
  try { localStorage.setItem('uvcat.searchCategory', searchCategory.value) } catch (e) {}
  if ((S.globalQuery || '').trim()) onSearchInput()
}

function lc(v) { return String(v == null ? '' : v).toLowerCase() }
function qScore(primary, q) {
  const p = lc(primary)
  if (!p) return 99
  if (p === q) return 0
  if (p.startsWith(q)) return 1
  if (p.includes(q)) return 2
  return 99
}
function typeLabel(type) {
  const m = {
    table: ['表', 'Table'], view: ['视图', 'View'], fn: ['存储过程', 'Routine'],
    tr: ['触发器', 'Trigger'], ev: ['事件', 'Event'], db: ['数据库', 'Database'],
    connection: ['连接', 'Connection']
  }[type]
  return m ? t(m[0], m[1]) : (type || '')
}
function catLabel(c) {
  if (c === 'history') return t('查询历史', 'Query history')
  if (c === 'snippet') return t('代码片段', 'Code snippets')
  if (c === 'backup') return t('备份文件', 'Backup files')
  return t('对象树', 'Objects')
}
function itemIcon(it) {
  if (it.category === 'history') return '#i-hist'
  if (it.category === 'snippet') return '#i-copy'
  if (it.category === 'backup') return '#i-down'
  const m = { table: '#i-tb', view: '#i-vw', fn: '#i-fn', tr: '#i-tr', ev: '#i-ev', db: '#i-db', connection: '#i-db' }
  return m[it.type] || '#i-tb'
}
function subtitleOf(it) {
  if (it.category === 'object') {
    if (it.type === 'connection') {
      const host = (it.host || '') + (it.port ? ':' + it.port : '')
      return [it.kind || it.connection_kind || '', host, it.database || ''].filter(Boolean).join(' · ')
    }
    if (it.type === 'db') return [it.connection_name || '', t('数据库', 'Database')].filter(Boolean).join(' · ')
    return [it.connection_name || '', it.database || it.db || '', typeLabel(it.type)].filter(Boolean).join(' · ')
  }
  if (it.category === 'history') {
    const parts = [t('历史', 'History')]
    if (it.ts) parts.push(it.ts)
    const c = it.connection_name || it.connection_id || ''
    if (c) parts.push(t('连接', 'Connection') + ' ' + c)
    if (it.database) parts.push(it.database)
    return parts.join(' · ')
  }
  if (it.category === 'snippet') {
    const parts = [t('代码片段', 'Code snippets')]
    if (it.label) parts.push(it.label)
    if (it.kind && it.kind !== 'all') parts.push(it.kind)
    if (it.builtin) parts.push(t('内置', 'Built-in'))
    return parts.join(' · ')
  }
  if (it.category === 'backup') {
    const parts = [t('备份', 'Backup')]
    if (it.connection_name) parts.push(it.connection_name)
    if (it.database) parts.push(it.database)
    if (it.format) parts.push(it.format)
    return parts.join(' · ')
  }
  return it.subtitle || ''
}
function normalizeItem(raw, source) {
  const category = raw.category || 'object'
  const type = raw.type || (category === 'history' ? 'history' : category === 'snippet' ? 'snippet' : category === 'backup' ? 'backup' : 'table')
  let title = raw.title || raw.name || raw.sql || ''
  if (category === 'object') title = raw.name || raw.title || ''
  if (category === 'history') title = raw.sql || raw.title || ''
  if (category === 'backup') title = raw.name || raw.title || ''
  let key
  if (category === 'object') key = 'object|' + type + '|' + (raw.connection_id || raw.connection_name || '') + '|' + (raw.database || '') + '|' + type + '|' + (raw.name || raw.title || '')
  else if (category === 'history') key = 'history|' + (raw.id != null ? raw.id : (raw.connection_id || '') + '|' + (raw.sql || '').slice(0, 80))
  else if (category === 'snippet') key = 'snippet|' + (raw.id || raw.name || '')
  else key = 'backup|' + (raw.rel || raw.name || '')
  return Object.assign({}, raw, {
    category, type, title, key, _source: source,
    comment: raw.comment || '',
    match_field: raw.match_field || (category === 'object' && raw.comment ? 'comment' : 'name')
  })
}
function scoreItem(it, q) {
  const primary = it.category === 'history' ? (it.sql || it.title) : (it.title || it.name || '')
  const pq = qScore(primary, q)
  let quality = 3
  let mf = it.match_field || 'name'
  if (pq <= 2) {
    quality = pq
    if (it.category === 'history') mf = 'sql'
    else if (it.category === 'backup') mf = 'name'
    else if (it.category === 'snippet') mf = 'name'
    else mf = 'name'
  } else if (it.match_field === 'comment' || it.match_field === 'remarks' || it.match_field === 'label' ||
             it.match_field === 'code' || it.match_field === 'placeholders' || it.match_field === 'kind' ||
             it.match_field === 'host' || it.match_field === 'database' || it.match_field === 'time' ||
             it.match_field === 'table' || it.match_field === 'format') {
    quality = 3
    mf = it.match_field
  } else {
    quality = 3
    mf = it.match_field || 'subtitle'
  }
  let weight = 0
  if (it.category === 'object') weight = it.type === 'connection' ? 1 : 0
  else if (it.category === 'history') weight = 2
  else if (it.category === 'snippet') weight = 3
  else if (it.category === 'backup') weight = 4
  let recency = 0
  if (it.category === 'history') recency = Number(it.id || 0)
  else if (it.category === 'backup') recency = Number(it.mtime_ms || 0)
  return Object.assign({}, it, { match_field: mf, _quality: quality, _weight: weight, _recency: recency })
}
function connIsOpened(c) {
  if (!c || !c.id) return false
  return !!c._loaded || openConnIds().includes(c.id)
}
function findDbNodeIn(c, dbName) {
  if (!c || !dbName) return null
  let hit = null
  ;(c.children || []).forEach(x => {
    if (x && x.type === 'db' && x.name === dbName) hit = x
    else if (x && x.type === 'group') (x.children || []).forEach(k => { if (!hit && k && k.type === 'db' && k.name === dbName) hit = k })
  })
  return hit
}
function localSearchItems(q) {
  const out = []
  // 已加载对象树里的表 / 视图 / 例程 / 触发器 / 事件（名称 + 注释）
  searchIndex().forEach(o => {
    const name = o.name || ''
    const comment = o.comment || ''
    const connName = o.conn ? o.conn.name : ''
    const nq = qScore(name, q)
    const cq = comment && lc(comment).includes(q)
    const dq = o.db && lc(o.db).includes(q)
    const connq = connName && lc(connName).includes(q)
    if (nq > 2 && !cq && !dq && !connq) return
    out.push(normalizeItem({
      category: 'object', type: o.type, name, title: name, comment,
      connection_id: o.conn ? o.conn.id : '', connection_name: connName,
      database: o.db || '', schema: o.schema || o.db || '',
      gtype: o.gtype || '', conn: o.conn || null, db: o.db || '',
      match_field: nq <= 2 ? 'name' : (cq ? 'comment' : (dq ? 'database' : 'connection'))
    }, 'local'))
  })
  // 连接与已加载的库节点
  ;(S.connections || []).forEach(c => {
    if (!c || !c.id) return
    // 没打开/没加载的连接不进入搜索结果，也不提供定位入口
    if (!connIsOpened(c)) return
    const connHay = [c.name, c.kind, c.label, c.host, c.dbname].filter(Boolean).join(' ')
    const nq = qScore(c.name || '', q)
    if (nq > 2 && !lc(connHay).includes(q)) return
    out.push(normalizeItem({
      category: 'object', type: 'connection', name: c.name, title: c.name,
      connection_id: c.id, connection_name: c.name,
      kind: c.kind || c.db || '', host: c.host || '', port: c.port || '',
      database: c.dbname || '', comment: '',
      conn: c, match_field: nq <= 2 ? 'name' : (lc(c.kind || '').includes(q) ? 'kind' : (lc(c.host || '').includes(q) ? 'host' : 'database'))
    }, 'local'))
    const dbs = []
    ;(c.children || []).forEach(x => {
      if (x && x.type === 'db') dbs.push(x)
      else if (x && x.type === 'group') (x.children || []).forEach(k => { if (k && k.type === 'db') dbs.push(k) })
    })
    dbs.forEach(d => {
      if (!d || !d._loaded) return
      const dn = d.name || ''
      if (!dn) return
      if (!lc(dn).includes(q) && !lc(c.name || '').includes(q)) return
      out.push(normalizeItem({
        category: 'object', type: 'db', name: dn, title: dn,
        connection_id: c.id, connection_name: c.name,
        database: dn, schema: dn, comment: '', conn: c,
        match_field: lc(dn).includes(q) ? 'name' : 'connection'
      }, 'local'))
    })
  })
  return out
}

const searchResults = computed(() => {
  const q = lc((S.globalQuery || '').trim())
  if (!q) return []
  const merged = []
  const seen = {}
  const push = (it, score) => {
    if (!it || seen[it.key]) return
    seen[it.key] = true
    merged.push(scoreItem(it, q))
  }
  localSearchItems(q).forEach(it => push(it))
  remoteItems.value.forEach(raw => {
    const it = normalizeItem(raw, 'remote')
    if (it && it.category === 'object') {
      const c = findConnForItem(it)
      if (!c || !connIsOpened(c)) return
      if (it.type === 'db') {
        const dbName = it.database || it.name || ''
        const dbNode = findDbNodeIn(c, dbName)
        if (!dbNode || !dbNode._loaded) return
      }
    }
    push(it)
  })
  merged.sort((a, b) => {
    if (a._quality !== b._quality) return a._quality - b._quality
    if (a._weight !== b._weight) return a._weight - b._weight
    if (a._recency !== b._recency) return b._recency - a._recency
    return a.key < b.key ? -1 : (a.key > b.key ? 1 : 0)
  })
  const cat = searchCategory.value
  const filtered = cat === 'all' ? merged : merged.filter(it => (it.category || 'object') === cat)
  return filtered.slice(0, MAX_SEARCH)
})

const searchGroups = computed(() => {
  const map = {}
  const order = []
  searchResults.value.forEach(it => {
    const c = it.category || 'object'
    if (!map[c]) { map[c] = []; order.push(c) }
    map[c].push(it)
  })
  let idx = 0
  return order.map(c => ({
    category: c,
    label: catLabel(c),
    rows: map[c].map(item => ({ item, idx: idx++ }))
  }))
})
const flatDisplayed = computed(() => {
  const out = []
  searchGroups.value.forEach(g => g.rows.forEach(r => out.push(r.item)))
  return out
})
watch(searchResults, list => { if (activeIdx.value >= list.length) activeIdx.value = 0 })

function highlightParts(text, query) {
  const src = String(text == null ? '' : text)
  const q = lc((query || '').trim())
  if (!q) return [{ t: src, hit: false }]
  const low = lc(src)
  const out = []
  let i = 0
  while (i < src.length) {
    const j = low.indexOf(q, i)
    if (j < 0) { out.push({ t: src.slice(i), hit: false }); break }
    if (j > i) out.push({ t: src.slice(i, j), hit: false })
    out.push({ t: src.slice(j, j + q.length), hit: true })
    i = j + q.length
  }
  return out
}
function positionSearchPop() {
  const el = document.getElementById('globalSearch')
  if (!el) return
  const r = el.getBoundingClientRect()
  searchPos.top = r.bottom + 6
  searchPos.left = Math.max(8, Math.min(r.left, window.innerWidth - 420))
  searchPos.width = Math.min(520, Math.max(320, r.width))
}
function closeSearch() {
  searchOpen.value = false
  if (searchTimer != null) { clearTimeout(searchTimer); searchTimer = null }
  searchSeq++
  searchLoading.value = false
}
function onSearchInput() {
  const q = (S.globalQuery || '').trim()
  const my = ++searchSeq
  if (searchTimer != null) { clearTimeout(searchTimer); searchTimer = null }
  if (!q) {
    searchOpen.value = false
    remoteItems.value = []
    searchLoading.value = false
    return
  }
  positionSearchPop()
  searchOpen.value = true
  activeIdx.value = 0
  remoteItems.value = []
  searchLoading.value = true
  searchTimer = setTimeout(async () => {
    searchTimer = null
    try {
      const j = await api('/api/quick_search?' + enc({ q, limit: MAX_SEARCH, category: searchCategory.value }))
      if (my !== searchSeq) return
      remoteItems.value = (j && j.ok !== false && Array.isArray(j.items)) ? j.items : []
    } catch (e) {
      if (my === searchSeq) remoteItems.value = []
    } finally {
      if (my === searchSeq) searchLoading.value = false
    }
  }, 150)
}
function findConnForItem(it) {
  if (it.conn && S.connections.includes(it.conn)) return it.conn
  const ids = [it.connection_id, it.connectionId, it.connection_name]
  for (const id of ids) {
    if (!id) continue
    const hit = S.connections.find(c => c.id === id || c.name === id)
    if (hit) return hit
  }
  return null
}
function scrollActiveIntoView() {
  nextTick(() => {
    const el = document.querySelector('#globalSearchPop .os-item.on')
    if (el && el.scrollIntoView) { try { el.scrollIntoView({ block: 'nearest' }) } catch (e) {} }
  })
}
async function openSearchResult(it) {
  if (!it) return
  closeSearch()
  if (it.category === 'object') {
    const oc = findConnForItem(it)
    if (oc && !connIsOpened(oc)) {
      toast(t('连接尚未打开，不执行定位', 'Connection is not open; locate skipped'), 'i-x')
      return
    }
    if (it.type === 'connection') {
      const c = findConnForItem(it)
      if (!c) { toast(t('连接不可用', 'Connection unavailable'), 'i-x'); return }
      openConnTab(c)
      if (!c.open) await toggleConnTree(c)
      toast(t('已打开连接：', 'Opened connection: ') + c.name)
      return
    }
    if (it.type === 'db') {
      const c = findConnForItem(it)
      if (!c) { toast(t('连接不可用', 'Connection unavailable'), 'i-x'); return }
      openConnTab(c)
      if (!c.open) await toggleConnTree(c)
      const dbName = it.database || it.name
      let dbNode = null
      ;(c.children || []).forEach(x => {
        if (x.type === 'db' && x.name === dbName) dbNode = x
        else if (x.type === 'group') (x.children || []).forEach(k => { if (!dbNode && k.type === 'db' && k.name === dbName) dbNode = k })
      })
      if (dbNode) {
        if (!dbNode._loaded || !dbNode.open) await toggleDbNode(c, dbNode)
        S.treeCurDb = { connId: c.id, name: dbName, database: c.db === 'sqlserver' ? dbName : '', dbName }
        S.treeSel = c.id + '|db|' + dbName
        toast(t('已打开数据库：', 'Opened database: ') + dbName)
      } else {
        toast(t('数据库节点尚未加载：', 'Database node is not loaded: ') + dbName)
      }
      return
    }
    const c = findConnForItem(it)
    if (!c) { toast(t('对象所属连接不可用', 'Connection for this object is unavailable'), 'i-x'); return }
    const dbName = it.database || it.schema || ''
    const gtype = it.gtype || groupLabelForType(it.type)
    locateNode(c, dbName, gtype, it.name || it.title, it.type)
    toast(t('已打开并定位：', 'Opened and located: ') + typeLabel(it.type) + ' ' + (it.name || it.title) + (dbName ? '（' + dbName + '）' : ''))
    return
  }
  if (it.category === 'history') {
    const c = findConnForItem(it) || activeConn()
    if (!c) { toast(t('请先打开一个数据库连接', 'Open a database connection first'), 'i-x'); return }
    openQueryTab(c, it.sql || it.title || '')
    toast(t('已填入历史 SQL', 'History SQL loaded'))
    return
  }
  if (it.category === 'snippet') {
    const c = activeConn() || S.connections[0] || null
    if (c) {
      openQueryTab(c, it.code || '')
      toast(t('已填入片段：', 'Snippet loaded: ') + (it.name || it.title || ''))
    } else {
      openModuleTab('snippets')
      toast(t('已打开代码片段面板', 'Opened code snippets'))
    }
    return
  }
  if (it.category === 'backup') {
    const c = findConnForItem(it)
    openModuleTab('backup', {
      conn: c || undefined,
      prefill: {
        filter: it.name || it.title || '',
        highlight: it.name || it.title || '',
        connection_name: it.connection_name || ''
      }
    })
    toast(t('已打开备份文件所在面板：', 'Opened backup panel for: ') + (it.name || it.title || ''))
  }
}
function groupLabelForType(type) {
  return { table: '表', view: '视图', fn: '存储过程', tr: '触发器', ev: '事件' }[type] || ''
}
function onItemSearch(it) { openSearchResult(it) }
function onSearchKey(e) {
  if (e.key === 'ArrowDown') {
    e.preventDefault()
    const n = flatDisplayed.value.length
    if (n) { activeIdx.value = (activeIdx.value + 1) % n; scrollActiveIntoView() }
  } else if (e.key === 'ArrowUp') {
    e.preventDefault()
    const n = flatDisplayed.value.length
    if (n) { activeIdx.value = (activeIdx.value - 1 + n) % n; scrollActiveIntoView() }
  } else if (e.key === 'Enter') {
    e.preventDefault()
    const list = flatDisplayed.value
    if (list.length) openSearchResult(list[Math.min(activeIdx.value, list.length - 1)])
  } else if (e.key === 'Escape') {
    closeSearch()
    if (e.target && e.target.blur) e.target.blur()
  }
}
function focusSearch() { const el = document.getElementById('globalSearch'); if (el) el.focus() }
function onGlobalKey(e) {
  if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === 'k') { e.preventDefault(); focusSearch() }
  else if (e.key === 'Escape') { connPop.value = false; wsMenuOpen.value = false; closeSearch(); wsNewOpen.value = false }
}
function onDocClick(e) {
  if (connPop.value && !e.target.closest('.conn-pop') && !e.target.closest('#connPill')) connPop.value = false
  if (wsMenuOpen.value && !e.target.closest('#wsMenu') && !e.target.closest('#wsPill')) wsMenuOpen.value = false
  if (searchOpen.value && !e.target.closest('.os-pop') && !e.target.closest('#globalSearch')) closeSearch()
}

/* ---------- import / export connection config ---------- */
async function exportConfig() {
  try {
    const r = await rawFetch('/api/connections/export')
    if (!r.ok) { toast('导出失败：HTTP ' + r.status, 'i-x'); return }
    const blob = await r.blob()
    const cd = r.headers.get('Content-Disposition') || ''
    const m = /filename="?([^";]+)"?/.exec(cd)
    const fn = m ? m[1] : 'uvcat-connections.json'
    const url = URL.createObjectURL(blob)
    const a = document.createElement('a')
    a.href = url; a.download = fn; document.body.appendChild(a); a.click(); a.remove()
    setTimeout(() => URL.revokeObjectURL(url), 1000)
    toast('已导出连接配置：' + fn + '（' + blob.size + ' 字节）')
  } catch (e) { toast('导出失败：' + (e.message || e), 'i-x') }
}
function pickImport() { connPop.value = false; if (fileInput.value) { fileInput.value.value = ''; fileInput.value.click() } }
async function onImportFile(e) {
  const f = e.target.files && e.target.files[0]
  if (!f) return
  try {
    const text = await f.text()
    let data
    try { data = JSON.parse(text) } catch (err) { toast('导入失败：文件不是合法 JSON', 'i-x'); return }
    const j = await api('/api/connections/import', { method: 'POST', body: { data, mode: 'merge' } })
    if (!j || j.ok === false) { toast('导入失败：' + ((j && j.error) || '未知错误'), 'i-x'); return }
    await loadConnections()
    toast('已导入连接配置：' + (j.imported != null ? j.imported : (j.count || 0)) + ' 条（合并模式）')
  } catch (err) { toast('导入失败：' + (err.message || err), 'i-x') }
}

function newQuery() { openQueryTab(curConn.value) }
function openSys(key) { openModuleTab(key) }

onMounted(() => {
  document.addEventListener('click', onDocClick)
  document.addEventListener('keydown', onGlobalKey)
})
onBeforeUnmount(() => {
  document.removeEventListener('click', onDocClick)
  document.removeEventListener('keydown', onGlobalKey)
  if (searchTimer != null) clearTimeout(searchTimer)
})
</script>

<template>
  <header class="topbar">
    <div class="brand">
      <svg class="brand-svg" role="img" aria-label="uvcat" viewBox="-50 -40 740 620"><use href="#brand-logo"/></svg>
      <span class="brand-name">uvcat</span>
      <span class="brand-ver">v0.3.3</span>
    </div>
    <div class="conn-pill" id="connPill" title="切换连接" role="button" tabindex="0" @click.stop="toggleConnPop">
      <DbIcon :kind="curConn ? curConn.db : 'mysql'" id="connIco" />
      <span class="conn-name" id="connName">{{ curConn ? curConn.name : '未连接' }}</span>
      <span class="conn-sub" id="connSub">{{ curConn ? curConn.kind : '点击选择连接' }}</span>
      <svg class="ic" style="width:12px;height:12px"><use href="#i-chev"/></svg>
    </div>
    <div class="search">
      <svg class="ic" style="width:14px;height:14px"><use href="#i-search"/></svg>
      <input id="globalSearch" v-model="S.globalQuery" :placeholder="t('搜索表、注释、历史、片段、备份…', 'Search tables, comments, history, snippets, backups…')" :aria-label="t('搜索', 'Search')" autocomplete="off"
             @input="onSearchInput" @focus="onSearchInput" @keydown="onSearchKey">
      <select class="search-cat" id="searchCat" v-model="searchCategory" @change="onSearchCatChange" :title="t('搜索分类', 'Search category')" :aria-label="t('搜索分类', 'Search category')">
        <option v-for="c in SEARCH_CATS" :key="c.key" :value="c.key">{{ t(c.zh, c.en) }}</option>
      </select>
    </div>
    <button class="tb-btn ws-btn" id="wsPill" title="工作台：切换 / 新建（最多 5 个）" @click.stop="toggleWsMenu">
      <svg class="ic"><use href="#i-cat"/></svg><span id="wsName">{{ wsName }}</span><span class="ws-cnt" id="wsCnt">{{ wsCount }}/{{ WS_MAX }}</span>
      <svg class="ic" style="width:11px;height:11px"><use href="#i-chev"/></svg>
    </button>
    <span class="tb-btn srv-host-pill" id="srvHostPill" title="工作台与命令窗口全部在服务端运行并绑定登录用户；关闭浏览器不影响执行，重新登录自动恢复。新建工作台 = 单独的工作进程">服务端托管</span>
    <button class="tb-btn primary" id="btnNewQuery" @click="newQuery"><svg class="ic" style="width:14px;height:14px"><use href="#i-plus"/></svg>新建查询</button>
    <button class="tb-btn tb-group-toggle" id="btnFoldPanels" type="button"
            :title="S.topBtnsCollapsed ? '展开面板按钮组（连接标签 / 对象 / 功能 / 历史 / 预览）' : '收起面板按钮组（连接标签 / 对象 / 功能 / 历史 / 预览）'"
            :aria-label="S.topBtnsCollapsed ? '展开面板按钮组' : '收起面板按钮组'"
            :aria-expanded="S.topBtnsCollapsed ? 'false' : 'true'" @click="toggleTopBtns()">
      <svg class="ic tb-fold-ic" :style="{ transform: S.topBtnsCollapsed ? 'none' : 'rotate(180deg)' }"><use href="#i-chev"/></svg>
    </button>
    <div class="tb-panel-btns" v-show="!S.topBtnsCollapsed">
      <button class="tb-btn" :class="{ on: !S.connBarHidden }" id="btnConnBar" :aria-pressed="!S.connBarHidden ? 'true' : 'false'" title="展开 / 收起 连接标签栏" @click="toggleConnBar"><svg class="ic"><use href="#i-tb"/></svg>连接标签</button>
      <button class="tb-btn" :class="{ on: panelVisible('objects') }" id="btnObjects" :aria-pressed="panelVisible('objects') ? 'true' : 'false'" title="显示 / 隐藏 对象面板" @click="togglePanel('objects')"><svg class="ic"><use href="#i-db"/></svg>对象</button>
      <button class="tb-btn" :class="{ on: panelVisible('modules') }" id="btnModules" :aria-pressed="panelVisible('modules') ? 'true' : 'false'" title="显示 / 隐藏 功能面板" @click="togglePanel('modules')"><svg class="ic"><use href="#i-proc"/></svg>功能</button>
      <button class="tb-btn" :class="{ on: panelVisible('history') }" id="btnHistory" :aria-pressed="panelVisible('history') ? 'true' : 'false'" title="显示 / 隐藏 查询历史面板" @click="togglePanel('history')"><svg class="ic"><use href="#i-hist"/></svg>历史</button>
      <button class="tb-btn" :class="{ on: panelVisible('details') }" id="btnDetails" :aria-pressed="panelVisible('details') ? 'true' : 'false'" title="显示 / 隐藏 预览面板（当前表 / 视图的注释、行数、创建时间、列结构等）" @click="togglePanel('details')"><svg class="ic"><use href="#i-plan"/></svg>预览</button>
    </div>
    <button class="tb-btn" id="btnHelpAbout" aria-label="帮助与关于" title="帮助与关于（说明文档 · GitHub · Star · 版本更新）" style="width:32px;padding:0;justify-content:center;flex:0 0 auto" @click="openSys('help-about')">
      <span style="font-weight:700;font-size:14px;line-height:1">?</span>
    </button>
    <button class="tb-btn" id="btnLang" data-no-i18n :title="lang === 'zh' ? 'Switch to English' : '切换中文'" :aria-label="lang === 'zh' ? 'Switch to English' : '切换中文'" style="padding:0 8px;min-width:34px;justify-content:center" @click="toggleLang">
      <span style="font-weight:650;font-size:11.5px;letter-spacing:.2px">{{ lang === 'zh' ? 'EN' : '中文' }}</span>
    </button>
    <button class="tb-btn" id="btnTheme" aria-label="切换深浅色" @click="toggleTheme">
      <svg class="ic" id="themeIcon"><use :href="S.theme === 'dark' ? '#i-sun' : '#i-moon'"/></svg>
    </button>
    <span class="avatar" id="btnAccount" role="button" tabindex="0" :title="avatarTitle" :aria-label="avatarTitle"
          @click.stop="accountOpen = true" @keydown.enter.prevent="accountOpen = true" @keydown.space.prevent="accountOpen = true">{{ avatarText }}</span>
  </header>

  <AccountDrawer v-if="accountOpen" @close="accountOpen = false" />

  <!-- hidden file input for connection config import -->
  <input ref="fileInput" type="file" accept=".json,application/json" style="display:none" @change="onImportFile">

  <div v-if="connPop" class="conn-pop" role="menu" :style="{ top: popPos.top + 'px', left: popPos.left + 'px' }" @click.stop>
    <button v-for="c in S.connections" :key="c.id" role="menuitem" :data-id="c.id" @click="pickConn(c)">
      <DbIcon :kind="c.db" /><span class="nm">{{ c.name }}</span><span class="kd">{{ c.kind }}</span>
    </button>
    <hr style="border:0;border-top:1px solid var(--border-soft);margin:4px 0">
    <button role="menuitem" @click="connPop = false; openModal();"><svg class="ic"><use href="#i-plus"/></svg><span>新建连接…</span></button>
    <button role="menuitem" @click="exportConfig()"><svg class="ic"><use href="#i-down"/></svg><span>导出连接配置</span></button>
    <button role="menuitem" @click="pickImport()"><svg class="ic"><use href="#i-plus-tab"/></svg><span>导入连接配置…</span></button>
  </div>

  <div v-if="wsMenuOpen" id="wsMenu" :style="{ left: wsPos.left + 'px', top: wsPos.top + 'px' }" @click.stop>
    <div class="ws-group">工作台 · 最多 {{ WS_MAX }} 个 · 服务端托管 · 每个工作台 = 独立工作进程</div>
    <template v-for="(items, gname) in grouped" :key="gname">
      <div class="ws-group">▸ {{ gname }}（{{ items.length }}）</div>
      <button v-for="w in items" :key="w.id" class="ws-item" :class="{ on: w.id === S.ws.active }" :data-ws="w.id" @click="pickWs(w.id)">
        <svg class="ic"><use :href="w.id === S.ws.active ? '#i-check' : '#i-cat'"/></svg>
        <span>{{ w.name }}</span>
        <span class="ws-sub">{{ wsConnCount(w) }} 个连接 · {{ wsTabCount(w) }} 个标签 · PID {{ w.pid || 12000 }}</span>
        <span v-if="w.id !== 'ws-main'" class="ws-x" :data-del="w.id" title="删除工作台" @click="delWs(w.id, $event)">✕</span>
      </button>
    </template>
    <hr>
    <button class="ws-item ws-add" id="wsAdd" :disabled="wsCount >= WS_MAX" @click="openWsNew">
      <svg class="ic"><use href="#i-plus"/></svg>
      <span>{{ wsCount >= WS_MAX ? '已达上限（5/5）' : '新建工作台…' }}</span>
    </button>
    <div class="ws-srv-note">工作台、命令窗口与运行中的会话全部在服务端并绑定登录用户：关闭浏览器不影响执行，重新登录后自动恢复；新建工作台 = 启动单独的工作进程；命令窗口可选独立进程，不选独立进程时运行在当前工作台进程内。</div>
  </div>

  <!-- global search results -->
  <div v-if="searchOpen" id="globalSearchPop" class="os-pop" :style="{ top: searchPos.top + 'px', left: searchPos.left + 'px', width: searchPos.width + 'px' }" role="listbox" :aria-label="t('全局搜索', 'Global search')" @mousedown.prevent>
    <div class="os-head">
      <span><b>{{ t('全局搜索', 'Global search') }}</b> · {{ t('最多', 'Up to') }} 10 {{ t('条', 'items') }} · {{ t('匹配', 'matches') }} {{ searchResults.length }}<template v-if="searchLoading"> · …</template></span>
      <span class="os-keys">↑↓ Enter Esc</span>
    </div>
    <template v-if="searchResults.length">
      <template v-for="g in searchGroups" :key="g.category">
        <div class="os-group" :data-category="g.category">{{ g.label }}</div>
        <button v-for="row in g.rows" :key="row.item.key" class="os-item" :class="{ on: row.idx === activeIdx }" type="button"
                role="option" :aria-selected="row.idx === activeIdx" :data-category="g.category" :data-type="row.item.type"
                @mouseenter="activeIdx = row.idx" @click="onItemSearch(row.item)">
          <svg class="ic"><use :href="itemIcon(row.item)"/></svg>
          <span class="os-main">
            <span class="os-line1">
              <span class="os-name"><template v-for="(part, pi) in highlightParts(row.item.title, S.globalQuery)" :key="pi"><mark v-if="part.hit" class="os-hl">{{ part.t }}</mark><template v-else>{{ part.t }}</template></template></span>
              <span v-if="row.item.match_field === 'comment'" class="os-tag">{{ t('注释匹配', 'Comment match') }}</span>
            </span>
            <span class="os-sub">{{ subtitleOf(row.item) }}</span>
            <span v-if="row.item.match_field === 'comment' && row.item.comment" class="os-comment">
              <template v-for="(part, pi) in highlightParts(row.item.comment, S.globalQuery)" :key="pi"><mark v-if="part.hit" class="os-hl">{{ part.t }}</mark><template v-else>{{ part.t }}</template></template>
            </span>
          </span>
        </button>
      </template>
    </template>
    <div v-else class="os-empty">{{ searchLoading ? t('搜索中…', 'Searching…') : t('没有找到匹配内容', 'No matching results') }}</div>
  </div>

  <!-- ws new modal -->
  <div v-if="wsNewOpen" class="modal-backdrop" id="wsNewModal" @click.self="wsNewOpen = false">
    <div class="modal" style="width:430px" role="dialog" aria-modal="true">
      <div class="modal-h">
        <span>新建工作台</span><span class="spacer"></span>
        <button class="icon-btn" id="wsNewClose" @click="wsNewOpen = false"><svg class="ic"><use href="#i-x"/></svg></button>
      </div>
      <div class="modal-b">
        <div class="cm-grid">
          <label class="field">名称<input class="inp" id="wsNewName" v-model="wsNewForm.name"></label>
          <label class="field">分组
            <input class="inp" id="wsNewGroup" list="wsGroupList" v-model="wsNewForm.group">
            <datalist id="wsGroupList"><option value="默认"></option><option value="开发"></option><option value="测试"></option><option value="生产"></option></datalist>
          </label>
          <label class="field" style="grid-column:1/-1">初始连接实例
            <select id="wsNewConn" v-model="wsNewForm.connId">
              <option v-for="c in S.connections.filter(x => x.status === 'ok')" :key="c.id" :value="c.id">{{ c.name }} · {{ c.kind }}</option>
            </select>
          </label>
        </div>
        <div class="muted" style="font-size:11.5px;margin-top:8px">每个工作台 = 一个单独的工作进程（独立连接标签页、查询/表标签、命令窗口）；服务端持久化并绑定当前登录用户，关闭浏览器不影响运行，重新登录自动恢复；最多 {{ WS_MAX }} 个。</div>
      </div>
      <div class="modal-f">
        <button class="btn ghost" id="wsNewCancel" @click="wsNewOpen = false">取消</button>
        <span class="spacer"></span>
        <button class="btn run" id="wsNewOk" @click="confirmWsNew"><svg class="ic"><use href="#i-check"/></svg>创建并切换</button>
      </div>
    </div>
  </div>

</template>
