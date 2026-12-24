<script setup>
import { computed, ref, watch, onMounted, onBeforeUnmount, nextTick, reactive } from 'vue'
import {
  S, boot, activeConn, connById, activeTabs, activeTabId, activeTab, setActiveTab, closeTab, closeOtherTabs,
  closeTabsSide, closeAllTabs, openQueryTab, openConnTab, runQueryTab, loadTableTab, openTableTab, curWs, ctxOf, SYS_ID,
  activateCtx, closeConnCtx, openModuleTab, setPanelZone, resetLayout, togglePanel, toggleRightDock, toggleLeftDock, toggleConnBar, applyLayout, saveSizes,
  zoneLabel, panelLabel, openDockMenuFor, wsSwitch, wsSave, loadHistory, loadConnections, toast, closeConnSessions,
  toggleConnTree, toggleDbNode, MOD_TITLE, DB_TYPES, TYPE_NAME,
  refreshTx, toggleTxReal, txBegin, txCommit, txRollback, resolveConfirm,
  acceptRestorePrompt, declineRestorePrompt
} from './store'
import { api } from './api'
import { P, refresh } from './perm'
import { startI18nDom } from './i18n'
import LoginPage from './components/LoginPage.vue'
import TopBar from './components/TopBar.vue'
import ObjectsPanel from './components/ObjectsPanel.vue'
import ModulesPanel from './components/ModulesPanel.vue'
import HistoryPanel from './components/HistoryPanel.vue'
import DetailsPanel from './components/DetailsPanel.vue'
import ConnModal from './components/ConnModal.vue'
import ChangePasswordModal from './components/ChangePasswordModal.vue'
import DbIcon from './components/DbIcon.vue'
import QueryPane from './components/QueryPane.vue'
import TablePane from './components/TablePane.vue'
import EngineFeatureHost from './components/EngineFeatureHost.vue'
import DesignPane from './components/DesignPane.vue'
import ErPane from './components/ErPane.vue'
import SqlExportModal from './components/SqlExportModal.vue'
import DdlModal from './components/DdlModal.vue'
import CreateObjectModal from './components/CreateObjectModal.vue'
import ObjectDesignPane from './components/ObjectDesignPane.vue'

const clock = ref('--:--:--')
let clockTimer = null
const mainReady = ref(false)
let mainStarted = false
let authReloading = false

const ws = computed(() => curWs())
const tabs = computed(() => { S.tabRev; return activeTabs() })
const activeId = computed(() => { S.tabRev; return activeTabId() })
const active = computed(() => { S.tabRev; return activeTab() })
const curConn = computed(() => activeConn())

const TAB_ICONS = { query: 'i-play', table: 'i-tb', module: 'i-proc', design: 'i-edit', objdesign: 'i-edit', er: 'i-plan' }
function tabIcon(t) { return TAB_ICONS[t.type] || 'i-proc' }
function tabClosable(t) { return t.closable !== false }

/* ---------- connection tabs ---------- */
const compactConn = ref(false)
const connTabsRef = ref(null)
const connTabCount = computed(() => (ws.value ? (ws.value.connTabs || []).length : 0))
function measureCompact() {
  const bar = connTabsRef.value
  if (!bar) return
  compactConn.value = false
  nextTick(() => {
    const b = connTabsRef.value
    if (!b) return
    const n = b.querySelectorAll('.ctab').length
    if (!n) { compactConn.value = false; return }
    compactConn.value = (b.clientWidth / n) < 92
  })
}
watch(() => [S.ws && S.ws.active, connTabCount.value, S.connBarHidden, S.layout.objects, S.layout.modules, S.layout.history, S.layout.details], measureCompact)
watch(connTabCount, measureCompact)

function closeConnModal() { S.connModal.open = false; S.connModal.conn = null }
const pwdFixConn = computed(() => S.pwdFix.conn || {})
function closePwdFix() { S.pwdFix = { open: false, conn: null, msg: '' } }
async function onPwdFixDone(newPass) {
  const conn = S.pwdFix.conn
  closePwdFix()
  if (!conn) return
  conn._password = newPass
  conn.has_password = true
  conn._cid = ''
  conn._opening = null
  conn._error = ''
  try { if (conn.name) localStorage.setItem('uvcat.pass.' + conn.name, 'saved') } catch (e) {}
  toast('密码已修改，请重试')
  try {
    conn._loaded = false
    conn.children = []
    if (conn.open) conn.open = false
    await toggleConnTree(conn)
  } catch (e) {}
}
function onConnTabClick(ctx, ev) {
  if (ev && ev.target.closest('.ct-x')) return
  activateCtx(ctx)
}
function connOfCtx(ctx) { return connById(ctx.connId) || { name: ctx.connId, db: 'mysql', kind: '' } }
function tabCountOfCtx(ctx) { return (ctx.tabs || []).length }

const ctMenu = reactive({ open: false, x: 0, y: 0, ctx: null })
function showConnTabMenu(ev, ctx) {
  if (ctx.connId === SYS_ID) return
  ctMenu.open = true; ctMenu.x = Math.min(ev.clientX, window.innerWidth - 200); ctMenu.y = ev.clientY; ctMenu.ctx = ctx
}
function ctMenuCloseType(type) {
  const c = ctMenu.ctx; if (!c) return
  const w = ws.value; if (!w) return
  const list = (w.connTabs || []).filter(x => x.connId !== SYS_ID)
  const idx = list.findIndex(x => x.connId === c.connId)
  const others = list.filter(x => x.connId !== c.connId)
  let remove = []
  if (type === 'close') remove = [c.connId]
  else if (type === 'others') remove = others.map(x => x.connId)
  else if (type === 'right') remove = list.slice(idx + 1).map(x => x.connId)
  else if (type === 'left') remove = list.slice(0, idx).map(x => x.connId)
  else if (type === 'all') remove = list.map(x => x.connId)
  remove.forEach(id => closeConnCtx(id))
  ctMenu.open = false
}
const ctMenuCounts = computed(() => {
  const w = ws.value
  if (!w || !ctMenu.ctx) return { others: 0, right: 0, left: 0, all: 0 }
  const list = (w.connTabs || []).filter(x => x.connId !== SYS_ID)
  const i = list.findIndex(x => x.connId === ctMenu.ctx.connId)
  return { others: list.length - 1, right: list.length - i - 1, left: i, all: list.length }
})

/* ---------- document tabs ---------- */
const tabMenu = reactive({ open: false, x: 0, y: 0, tab: null })
function showTabMenu(ev, t) {
  tabMenu.open = true; tabMenu.x = Math.min(ev.clientX, window.innerWidth - 210); tabMenu.y = ev.clientY; tabMenu.tab = t
}
const tabMenuCounts = computed(() => {
  const arr = tabs.value || []
  const t = tabMenu.tab
  if (!t) return { others: 0, right: 0, left: 0, all: arr.length }
  const i = arr.findIndex(x => x.id === t.id)
  return { others: arr.length - 1, right: arr.length - i - 1, left: i, all: arr.length }
})
function tabMenuClose(type) {
  const t = tabMenu.tab; if (!t) return
  if (type === 'close') closeTab(t.id)
  else if (type === 'others') closeOtherTabs(t.id)
  else if (type === 'right') closeTabsSide(t.id, 'right')
  else if (type === 'left') closeTabsSide(t.id, 'left')
  else if (type === 'all') closeAllTabs()
  tabMenu.open = false
}

/* ---------- dock menu ---------- */
const ZONES = [['left', '停靠左侧'], ['top', '停靠顶部'], ['bottom', '停靠底部'], ['right', '停靠右侧'], ['hidden', '关闭面板']]
function menuSetZone(z) {
  const name = S.dockMenu && S.dockMenu.name
  if (!name) return
  if (setPanelZone(name, z)) toast('布局已保存')
  S.dockMenu = null
}
function menuReset() { resetLayout(); S.dockMenu = null; toast('已恢复默认布局') }
function closeMenusOnDoc(e) {
  if (S.dockMenu && !e.target.closest('.dock-menu') && !e.target.closest('.dock-menu-btn')) S.dockMenu = null
  if (tabMenu.open && !e.target.closest('.dock-menu')) tabMenu.open = false
  if (ctMenu.open && !e.target.closest('.dock-menu')) ctMenu.open = false
}
function onKey(e) {
  if (e.key === 'Escape') {
    if (S.confirmModal.open) { resolveConfirm(false); return }
    S.dockMenu = null; tabMenu.open = false; ctMenu.open = false; S.mobOpen = null; S.mobSheet = ''; S.globalOpen = false
  }
}

/* ---------- resize ---------- */
function startResize(zone, ev) {
  ev.preventDefault()
  const el = ev.currentTarget
  if (el) el.classList.add('dragging')
  document.body.style.cursor = (zone === 'left' || zone === 'right') ? 'col-resize' : 'row-resize'
  document.body.style.userSelect = 'none'
  document.body.classList.add('layout-resizing')
  const sx = ev.clientX, sy = ev.clientY
  const dk = el && el.parentElement
  const r = dk ? dk.getBoundingClientRect() : { width: S.sizes[zone], height: S.sizes[zone] }
  let raf = 0
  let lastE = null
  function apply(e2) {
    if (!e2) return
    if (zone === 'left') S.sizes.left = Math.max(170, Math.min(560, Math.round(r.width + (e2.clientX - sx))))
    else if (zone === 'right') S.sizes.right = Math.max(180, Math.min(560, Math.round(r.width - (e2.clientX - sx))))
    else if (zone === 'top') S.sizes.top = Math.max(42, Math.min(340, Math.round(r.height + (e2.clientY - sy))))
    else if (zone === 'bottom') S.sizes.bottom = Math.max(42, Math.min(340, Math.round(r.height - (e2.clientY - sy))))
  }
  function onMove(e2) {
    lastE = e2
    if (raf) return
    raf = requestAnimationFrame(() => { raf = 0; apply(lastE) })
  }
  function onUp() {
    if (raf) { cancelAnimationFrame(raf); raf = 0; apply(lastE) }
    document.removeEventListener('mousemove', onMove)
    document.removeEventListener('mouseup', onUp)
    if (el) el.classList.remove('dragging')
    document.body.style.cursor = ''
    document.body.style.userSelect = ''
    document.body.classList.remove('layout-resizing')
    saveSizes()
    window.dispatchEvent(new Event('uvcat-layout-resize-end'))
    toast('面板尺寸已保存')
  }
  document.addEventListener('mousemove', onMove)
  document.addEventListener('mouseup', onUp)
}

/* ---------- drag guide ---------- */
const dragOver = ref('')
function onZoneOver(z, e) { e.preventDefault(); dragOver.value = z }
function onZoneLeave(z) { if (dragOver.value === z) dragOver.value = '' }
function dropZone(z) {
  const name = S.dragName
  if (!name) return
  if (setPanelZone(name, z)) toast(panelLabel(name) + '已停靠到' + zoneLabel(z))
  S.dragName = null; dragOver.value = ''
}
function onDockDragOver(z, e) {
  if (!S.dragName) return
  if (z === 'top' && S.dragName === 'history') return
  e.preventDefault(); dragOver.value = z
}
function onDockDrop(z, e) {
  e.preventDefault()
  if (!S.dragName) return
  if (z === 'top' && S.dragName === 'history') { toast('历史面板不能停靠顶部', 'i-x'); return }
  dropZone(z)
}
function onDockDragLeave(e) { if (!e.currentTarget.contains(e.relatedTarget)) dragOver.value = '' }

/* ---------- dock zone helpers ---------- */
function panelsInZone(z) {
  return ['objects', 'modules', 'history', 'details'].filter(n => S.layout[n] === z)
}
function dockHas(z) { return panelsInZone(z).length > 0 }
function dockMobOpen(z) { return !!S.mobOpen && panelsInZone(z).includes(S.mobOpen) }
function dockStyle(z) {
  if (z === 'left') return { width: (S.leftDockCollapsed ? 32 : S.sizes.left) + 'px' }
  if (z === 'right') return { width: (S.rightDockCollapsed ? 32 : S.sizes.right) + 'px' }
  if (z === 'top') return { height: S.sizes.top ? S.sizes.top + 'px' : '' }
  if (z === 'bottom') return { height: S.sizes.bottom ? S.sizes.bottom + 'px' : '' }
  return {}
}

/* ---------- status bar ---------- */
const txState = computed(() => {
  const c = curConn.value
  if (!c) return { autocommit: true, in_transaction: false }
  if (S.tx && S.tx.connId === c.id) return S.tx
  return { autocommit: c.db !== 'oracle', in_transaction: false }
})
const txOn = computed(() => txState.value.autocommit !== false)
const txInTx = computed(() => !!txState.value.in_transaction)
const showTxAct = computed(() => !txOn.value || txInTx.value)
watch(() => [curConn.value && curConn.value.id, S.ready], () => {
  if (S.ready && curConn.value) refreshTx(curConn.value)
})
function toggleTx() { toggleTxReal() }
function stamp() {
  const d = new Date()
  clock.value = [d.getHours(), d.getMinutes(), d.getSeconds()].map(n => String(n).padStart(2, '0')).join(':')
}

/* ---------- query / table helpers ---------- */
function runActiveTab() {
  const t = active.value
  if (t && t.type === 'query') runQueryTab(t)
  else if (t && t.type === 'table') loadTableTab(t)
}
function fmtCell(v) { return v === '\\N' || v === null || v === undefined ? 'NULL' : String(v) }
function isNull(v) { return v === '\\N' || v === null || v === undefined }
function switchConnOfTab(t) {
  // changing the connection on a query tab only updates the tab's connId
}
function moduleTitle(t) { return MOD_TITLE[t.mod] || t.title || t.mod }
function moduleDesc(t) { return '该功能模块将在后续计划项中按参考前端 100% 迁移；当前已完成真实前端壳层、连接管理与对象树。' }

/* ---------- mobile ---------- */
function mobNavClick(m) {
  if (m === 'objects' || m === 'modules') {
    S.mobSheet = ''
    S.mobOpen = (S.mobOpen === m) ? null : m
    return
  }
  S.mobOpen = null
  S.mobSheet = (S.mobSheet === m) ? '' : m
}
function closeMobile() { S.mobOpen = null; S.mobSheet = '' }
function mobTabPick(id) { setActiveTab(id); closeMobile() }
function mobTabClose(id) { closeTab(id) }
function mobNewQuery() { closeMobile(); openQueryTab(curConn.value) }
function mobCloseOthers() {
  const cur = activeId.value
  const arr = tabs.value.slice()
  arr.forEach(t => { if (t.id !== cur) closeTab(t.id) })
  closeMobile()
}
function mobTheme(t) {
  S.theme = t === 'light' ? 'light' : 'dark'
  localStorage.setItem('uvcat.theme', S.theme)
  document.documentElement.dataset.theme = S.theme
}
function mobWsSwitch(id) { closeMobile(); wsSwitch(id) }
function mobOpenHelp() { closeMobile(); openModuleTab('help-about') }

function onUnauthorized() {
  if (authReloading) return
  authReloading = true
  try {
    localStorage.removeItem('uvcat.token')
    localStorage.removeItem('uvcat.session')
    sessionStorage.removeItem('uvcat.token')
    sessionStorage.removeItem('uvcat.session')
  } catch (e) {}
  window.location.reload()
}

async function startMain() {
  if (mainStarted) return
  mainStarted = true
  await boot()
  mainReady.value = true
  stamp()
  clockTimer = setInterval(stamp, 1000)
  // periodic snapshot of workspace state
  window.__uvSaveTimer = setInterval(() => { if (S.ws) wsSave() }, 2000)
  nextTick(measureCompact)
  if (S.restorePrompt.open) return
  const curW = curWs()
  if (curW && curW.empty) return
  // 默认登录只加载第一个连接的数据库列表；不自动展开/打开任何数据库
  const c0 = activeConn()
  if (c0) {
    toggleConnTree(c0)
  }
}

function onLoggedIn() { startMain() }

watch(() => [P.ready, P.needLogin, P.authenticated], () => {
  if (P.ready && !P.needLogin && P.authenticated) startMain()
})

onMounted(async () => {
  startI18nDom()
  document.addEventListener('click', closeMenusOnDoc)
  document.addEventListener('keydown', onKey)
  window.addEventListener('resize', measureCompact)
  window.addEventListener('beforeunload', wsSave)
  window.addEventListener('uvcat:unauthorized', onUnauthorized)
  await refresh()
  if (P.needLogin) return
  await startMain()
})
onBeforeUnmount(() => {
  document.removeEventListener('click', closeMenusOnDoc)
  document.removeEventListener('keydown', onKey)
  window.removeEventListener('resize', measureCompact)
  window.removeEventListener('beforeunload', wsSave)
  window.removeEventListener('uvcat:unauthorized', onUnauthorized)
  if (clockTimer) clearInterval(clockTimer)
  if (window.__uvSaveTimer) clearInterval(window.__uvSaveTimer)
})
</script>

<template>
  <LoginPage v-if="P.needLogin" @logged-in="onLoggedIn" />
  <template v-else-if="mainReady">
  <TopBar />

  <div class="shell">
    <aside class="dock dock-left" id="dockLeft" data-zone="left" aria-label="左侧停靠区"
           :class="{ 'no-panel': !dockHas('left'), 'mob-open': dockMobOpen('left'), 'dock-collapsed': S.leftDockCollapsed }"
           :style="dockStyle('left')" @dragover="onDockDragOver('left', $event)" @dragleave="onDockDragLeave" @drop="onDockDrop('left', $event)">
      <button v-if="S.leftDockCollapsed" class="dock-rail-btn" id="btnExpandLeft" type="button"
              title="展开对象栏（向右展开）" aria-label="展开对象栏" aria-expanded="false" @click="toggleLeftDock(false)">
        <svg class="ic dock-rail-arrow"><use href="#i-chev"/></svg>
        <span class="dock-rail-label">对象</span>
      </button>
      <template v-else>
        <ObjectsPanel v-if="S.layout.objects === 'left'" />
        <ModulesPanel v-if="S.layout.modules === 'left'" />
        <HistoryPanel v-if="S.layout.history === 'left'" />
        <DetailsPanel v-if="S.layout.details === 'left'" />
        <button class="dock-fold-btn" id="btnCollapseLeft" type="button" title="收起对象栏" aria-label="收起对象栏" aria-expanded="true" @click="toggleLeftDock(true)">
          <svg class="ic" style="transform:rotate(180deg)"><use href="#i-chev"/></svg>
        </button>
        <div class="dock-rz rz-left" title="拖动调整大小（自动保存）" @mousedown="startResize('left', $event)"></div>
      </template>
    </aside>

    <div class="center">
      <div class="dock dock-top" id="dockTop" data-zone="top" aria-label="顶部停靠区"
           :class="{ 'no-panel': !dockHas('top'), 'mob-open': dockMobOpen('top') }"
           :style="dockStyle('top')" @dragover="onDockDragOver('top', $event)" @dragleave="onDockDragLeave" @drop="onDockDrop('top', $event)">
        <ObjectsPanel v-if="S.layout.objects === 'top'" />
        <ModulesPanel v-if="S.layout.modules === 'top'" />
        <HistoryPanel v-if="S.layout.history === 'top'" />
        <DetailsPanel v-if="S.layout.details === 'top'" />
        <div class="dock-rz rz-top" title="拖动调整大小（自动保存）" @mousedown="startResize('top', $event)"></div>
      </div>

      <main class="main">
        <button v-if="S.connBarHidden" class="conn-rail" id="btnExpandConnBar" type="button"
                title="展开连接标签栏" aria-label="展开连接标签栏" aria-expanded="false" @click="toggleConnBar()">
          <svg class="ic"><use href="#i-chev"/></svg>
          <span>连接标签已收起</span>
          <span class="conn-rail-sub">点击展开 · {{ ws ? ws.connTabs.length : 0 }} 个连接 · 标签已合并到下方标签栏</span>
        </button>
        <div class="conn-tabs" id="connTabs" ref="connTabsRef" role="tablist" aria-label="数据库连接实例"
             :class="{ hidden: S.connBarHidden, compact: compactConn }">
          <template v-if="ws">
            <template v-for="ctx in ws.connTabs" :key="ctx.connId">
              <button v-if="ctx.connId === SYS_ID" class="ctab ctab-sys" :class="{ active: ws.activeConn === SYS_ID }" role="tab" :data-ct="SYS_ID" title="系统 · 全局功能"
                      @click="onConnTabClick(ctx, $event)">
                <svg class="ic ct-ic"><use href="#i-key"/></svg><span class="ct-name">系统</span>
                <span class="ct-x" title="关闭系统标签内的全部页面" @click.stop="closeConnCtx(SYS_ID); toast('已关闭全部系统标签')"><svg class="ic"><use href="#i-x"/></svg></span>
              </button>
              <button v-else class="ctab" :class="{ active: ws.activeConn === ctx.connId }" role="tab" :data-ct="ctx.connId"
                      :title="(connOfCtx(ctx).name || ctx.connId) + ' · 点击切换连接（下方标签随之切换）'"
                      @click="onConnTabClick(ctx, $event)" @contextmenu.prevent="showConnTabMenu($event, ctx)">
                <DbIcon :kind="connOfCtx(ctx).db || 'mysql'" cls="ct-ic" />
                <span class="ct-name">{{ connOfCtx(ctx).name || ctx.connId }}</span>
                <span class="ct-x" title="关闭连接标签" @click.stop="closeConnCtx(ctx.connId)"><svg class="ic"><use href="#i-x"/></svg></span>
              </button>
            </template>
          </template>
        </div>

        <div class="tabs" id="tabs" role="tablist">
          <button v-for="t in tabs" :key="t.id" class="tab" :class="{ active: activeId === t.id }" role="tab" :data-id="t.id"
                  @click="setActiveTab(t.id)" @contextmenu.prevent="showTabMenu($event, t)">
            <svg class="ic"><use :href="'#' + tabIcon(t)"/></svg>
            <span>{{ t.title || t.name }}</span>
            <span v-if="tabClosable(t)" class="x" title="关闭" @click.stop="closeTab(t.id)"><svg class="ic"><use href="#i-x"/></svg></span>
          </button>
          <button class="tab-new" title="新建查询" id="tabAdd" @click="openQueryTab(curConn)"><svg class="ic"><use href="#i-plus"/></svg></button>
        </div>

        <div class="panes" id="panes" style="flex:1;min-height:0;display:flex;flex-direction:column">
          <template v-if="active">
            <!-- query tab -->
            <QueryPane v-if="active.type === 'query'" :key="active.id" :tab="active" />

            <!-- table data tab -->
            <TablePane v-else-if="active.type === 'table'" :key="active.id" :tab="active" />

            <!-- design table tab -->
            <DesignPane v-else-if="active.type === 'design'" :key="active.id" :tab="active" @close="closeTab(active.id)" />

            <!-- object design tab (view / routine / trigger / event) -->
            <ObjectDesignPane v-else-if="active.type === 'objdesign'" :key="active.id" :tab="active" @close="closeTab(active.id)" />

            <!-- ER diagram tab -->
            <ErPane v-else-if="active.type === 'er'" :key="active.id" :tab="active" @close="closeTab(active.id)" />

            <!-- module tab: engine-specific registry + generic placeholder -->
            <EngineFeatureHost v-else :key="active.id" :tab="active" />
          </template>
          <div v-else class="pane-empty" style="flex:1;display:flex;flex-direction:column;align-items:center;justify-content:center;gap:8px;color:var(--fg-muted)">
            <svg class="ic" style="width:26px;height:26px;color:var(--fg-dim)"><use href="#i-plan"/></svg>
            <div style="font-size:13px">还没有打开的标签页</div>
            <div style="font-size:11.5px;color:var(--fg-dim)">点击「新建查询」或从左侧对象树打开表 / 视图</div>
          </div>
        </div>
      </main>

      <div class="dock dock-bottom" id="dockBottom" data-zone="bottom" aria-label="底部停靠区"
           :class="{ 'no-panel': !dockHas('bottom'), 'mob-open': dockMobOpen('bottom') }"
           :style="dockStyle('bottom')" @dragover="onDockDragOver('bottom', $event)" @dragleave="onDockDragLeave" @drop="onDockDrop('bottom', $event)">
        <ObjectsPanel v-if="S.layout.objects === 'bottom'" />
        <ModulesPanel v-if="S.layout.modules === 'bottom'" />
        <HistoryPanel v-if="S.layout.history === 'bottom'" />
        <DetailsPanel v-if="S.layout.details === 'bottom'" />
        <div class="dock-rz rz-bottom" title="拖动调整大小（自动保存）" @mousedown="startResize('bottom', $event)"></div>
      </div>
    </div>

    <aside class="dock dock-right" id="dockRight" data-zone="right" aria-label="右侧停靠区"
           :class="{ 'no-panel': !dockHas('right'), 'mob-open': dockMobOpen('right'), 'dock-collapsed': S.rightDockCollapsed }"
           :style="dockStyle('right')" @dragover="onDockDragOver('right', $event)" @dragleave="onDockDragLeave" @drop="onDockDrop('right', $event)">
      <button v-if="S.rightDockCollapsed" class="dock-rail-btn" id="btnExpandViews" type="button"
              title="展开视图（向左展开）" aria-label="展开视图" aria-expanded="false" @click="toggleRightDock(false)">
        <svg class="ic dock-rail-arrow"><use href="#i-chev"/></svg>
        <span class="dock-rail-label">视图</span>
      </button>
      <template v-else>
        <ObjectsPanel v-if="S.layout.objects === 'right'" />
        <ModulesPanel v-if="S.layout.modules === 'right'" />
        <HistoryPanel v-if="S.layout.history === 'right'" />
        <DetailsPanel v-if="S.layout.details === 'right'" />
        <button class="dock-fold-btn" id="btnCollapseViews" type="button" title="收起视图栏" aria-label="收起视图栏" aria-expanded="true" @click="toggleRightDock(true)">
          <svg class="ic"><use href="#i-chev"/></svg>
        </button>
        <div class="dock-rz rz-right" title="拖动调整大小（自动保存）" @mousedown="startResize('right', $event)"></div>
      </template>
    </aside>
  </div>

  <footer class="statusbar">
    <span class="ok">● 已连接</span>
    <span id="stConn">{{ curConn ? curConn.name + ' / ' + (curConn.dbname || '') : '未连接' }}</span>
    <span id="stTx" role="button" tabindex="0" title="点击切换 自动提交 / 手动提交" @click="toggleTx">事务：{{ txOn ? '自动提交' : '手动提交' }}</span>
    <span id="stTxAct" :style="{ display: showTxAct ? 'flex' : 'none', alignItems: 'center', gap: '6px' }">
      <button v-if="!txOn && !txInTx" id="stBegin" class="st-btn ok" title="开始事务" @click="txBegin">开始事务</button>
      <button id="stCommit" class="st-btn ok" title="提交当前事务" :disabled="!txInTx" @click="txCommit">提交</button>
      <button id="stRollback" class="st-btn no" title="回滚当前事务" :disabled="!txInTx" @click="txRollback">回滚</button>
      <span id="stPending" class="dim">{{ txInTx ? '事务已开启' : '' }}</span>
    </span>
    <span class="right">
      <span id="stCursor">{{ S.cursor || 'Ln 1, Col 1' }}</span>
      <span>UTF-8</span>
      <span id="stClock">{{ clock }}</span>
    </span>
  </footer>

  <div class="toasts" id="toasts" aria-live="polite">
    <div v-for="t in S.toasts" :key="t.id" class="toast">
      <svg class="ic"><use :href="'#' + t.icon"/></svg><span>{{ t.msg }}</span>
    </div>
  </div>

  <!-- drag guide -->
  <div v-if="S.dragName" id="dragGuide">
    <div v-if="S.dragName !== 'history'" class="dg-zone dg-top" :class="{ over: dragOver === 'top' }" @dragover="onZoneOver('top', $event)" @dragleave="onZoneLeave('top')" @drop.prevent.stop="dropZone('top')"><span class="dg-lb">停靠到顶部</span></div>
    <div class="dg-zone dg-bottom" :class="{ over: dragOver === 'bottom' }" @dragover="onZoneOver('bottom', $event)" @dragleave="onZoneLeave('bottom')" @drop.prevent.stop="dropZone('bottom')"><span class="dg-lb">停靠到底部</span></div>
    <div class="dg-zone dg-left" :class="{ over: dragOver === 'left' }" @dragover="onZoneOver('left', $event)" @dragleave="onZoneLeave('left')" @drop.prevent.stop="dropZone('left')"><span class="dg-lb">停靠到左侧</span></div>
    <div class="dg-zone dg-right" :class="{ over: dragOver === 'right' }" @dragover="onZoneOver('right', $event)" @dragleave="onZoneLeave('right')" @drop.prevent.stop="dropZone('right')"><span class="dg-lb">停靠到右侧</span></div>
  </div>

  <!-- dock menu -->
  <div v-if="S.dockMenu" class="dock-menu" role="menu" :style="{ left: S.dockMenu.left + 'px', top: S.dockMenu.top + 'px' }" @click.stop>
    <button v-for="z in ZONES" :key="z[0]" role="menuitem" :data-z="z[0]" :class="{ on: S.layout[S.dockMenu.name] === z[0] }" @click="menuSetZone(z[0])">
      {{ z[1] }}<span class="k">{{ S.layout[S.dockMenu.name] === z[0] ? '✓' : '' }}</span>
    </button>
    <hr><button role="menuitem" @click="menuReset">恢复默认布局</button>
  </div>

  <!-- tab context menu -->
  <div v-if="tabMenu.open" class="dock-menu" role="menu" :style="{ left: tabMenu.x + 'px', top: tabMenu.y + 'px' }" @click.stop>
    <div class="menu-title">{{ tabMenu.tab ? (tabMenu.tab.title || tabMenu.tab.name) : '' }}</div>
    <button @click="tabMenuClose('close')">关闭</button>
    <button :disabled="!tabMenuCounts.others" @click="tabMenuClose('others')">关闭其他 {{ tabMenuCounts.others }}</button>
    <button :disabled="!tabMenuCounts.right" @click="tabMenuClose('right')">关闭右侧 {{ tabMenuCounts.right }}</button>
    <button :disabled="!tabMenuCounts.left" @click="tabMenuClose('left')">关闭左侧 {{ tabMenuCounts.left }}</button>
    <button @click="tabMenuClose('all')">全部关闭 {{ tabMenuCounts.all }}</button>
  </div>

  <!-- conn tab context menu -->
  <div v-if="ctMenu.open" class="dock-menu" role="menu" :style="{ left: ctMenu.x + 'px', top: ctMenu.y + 'px' }" @click.stop>
    <div class="menu-title">{{ ctMenu.ctx ? (connOfCtx(ctMenu.ctx).name || ctMenu.ctx.connId) : '' }}</div>
    <button @click="ctMenuCloseType('close')">关闭</button>
    <button :disabled="!ctMenuCounts.others" @click="ctMenuCloseType('others')">关闭其他 {{ ctMenuCounts.others }}</button>
    <button :disabled="!ctMenuCounts.right" @click="ctMenuCloseType('right')">关闭右侧 {{ ctMenuCounts.right }}</button>
    <button :disabled="!ctMenuCounts.left" @click="ctMenuCloseType('left')">关闭左侧 {{ ctMenuCounts.left }}</button>
    <button @click="ctMenuCloseType('all')">全部关闭 {{ ctMenuCounts.all }}</button>
  </div>

  <!-- mobile backdrop / sheets -->
  <div class="mob-backdrop" :class="{ on: !!(S.mobOpen || S.mobSheet) }" @click="closeMobile"></div>
  <div class="mob-sheet" :class="{ on: !!S.mobSheet }">
    <div class="mob-sheet-h">
      <span id="mobSheetTitle">{{ S.mobSheet === 'tabs' ? ('标签页（' + tabs.length + '）') : S.mobSheet === 'snippets' ? '代码片段' : '菜单' }}</span>
      <button class="mob-close" id="mobSheetClose" @click="closeMobile">×</button>
    </div>
    <div class="mob-sheet-b" id="mobSheetBody">
      <template v-if="S.mobSheet === 'tabs'">
        <div class="mob-tabs-list">
          <div v-if="!tabs.length" class="empty">没有打开的标签</div>
          <div v-for="t in tabs" :key="t.id" class="mob-tab-item" :class="{ on: activeId === t.id }" @click="mobTabPick(t.id)">
            <svg class="ic"><use :href="'#' + tabIcon(t)"/></svg>
            <button class="tt" @click.stop="mobTabPick(t.id)">{{ t.title || t.name || t.type }}</button>
            <span class="ttype">{{ t.type === 'query' ? '查询' : t.type === 'table' ? '表/集合' : '功能' }}</span>
            <button class="tclose" aria-label="关闭标签" @click.stop="mobTabClose(t.id)"><svg class="ic"><use href="#i-x"/></svg></button>
          </div>
        </div>
        <button class="mob-primary-btn" id="mobNewQ" @click="mobNewQuery"><svg class="ic"><use href="#i-plus"/></svg>新建查询</button>
        <button v-if="tabs.length > 1" class="mob-ghost-btn" id="mobCloseOthers" @click="mobCloseOthers">关闭其他标签</button>
      </template>
      <template v-else-if="S.mobSheet === 'snippets'">
        <div class="empty" style="padding:18px;text-align:center;color:var(--fg-dim)">还没有保存的片段（代码片段模块将在后续计划项中迁移）</div>
        <button class="mob-primary-btn" @click="closeMobile(); openModuleTab('snippets')"><svg class="ic"><use href="#i-copy"/></svg>打开代码片段功能</button>
      </template>
      <template v-else-if="S.mobSheet === 'menu'">
        <div class="mob-sec-title">面板与快捷操作</div>
        <div class="mob-menu-grid">
          <button @click="closeMobile(); openQueryTab(curConn)"><svg class="ic"><use href="#i-plus"/></svg>新建查询</button>
          <button @click="mobNavClick('objects')"><svg class="ic"><use href="#i-db"/></svg>数据库对象</button>
          <button @click="mobNavClick('modules')"><svg class="ic"><use href="#i-proc"/></svg>功能菜单</button>
          <button @click="closeMobile(); S.mobOpen='history'"><svg class="ic"><use href="#i-hist"/></svg>查询历史</button>
          <button @click="closeMobile(); S.mobOpen='details'"><svg class="ic"><use href="#i-plan"/></svg>对象预览</button>
          <button @click="closeMobile(); openConnTab(curConn)"><svg class="ic"><use href="#i-key"/></svg>切换连接</button>
          <button @click="S.mobSheet='snippets'"><svg class="ic"><use href="#i-copy"/></svg>代码片段</button>
          <button @click="mobOpenHelp"><svg class="ic"><use href="#i-plan"/></svg>帮助与关于</button>
        </div>
        <div class="mob-sec-title">界面主题</div>
        <div class="mob-theme-chips">
          <button :class="{ on: S.theme === 'light' }" @click="mobTheme('light')">亮色</button>
          <button :class="{ on: S.theme === 'dark' }" @click="mobTheme('dark')">暗色</button>
        </div>
        <template v-if="S.ws && S.ws.list.length">
          <div class="mob-sec-title">工作台（{{ S.ws.list.length }}/5）</div>
          <div class="mob-ws-list">
            <button v-for="w in S.ws.list" :key="w.id" class="mob-ws-item" :class="{ on: w.id === S.ws.active }" @click="mobWsSwitch(w.id)">
              <svg class="ic"><use href="#i-cat"/></svg><span>{{ w.name }}</span><span class="ws-pid">PID {{ w.pid || '—' }}</span>
            </button>
          </div>
        </template>
        <div class="mob-sec-title">说明</div>
        <div class="muted" style="font-size:12px;line-height:1.7">移动端：底部导航切换「对象 / 功能 / 片段 / 标签 / 菜单」；顶部标签栏可横向滑动，标签页列表也可在「标签」中切换。</div>
      </template>
    </div>
  </div>

  <nav class="mob-nav" id="mobNav" aria-label="移动端快捷导航">
    <button data-mob="objects" aria-label="对象" :class="{ on: S.mobOpen === 'objects' }" @click="mobNavClick('objects')"><svg class="ic"><use href="#i-db"/></svg><span>对象</span></button>
    <button data-mob="modules" aria-label="功能" :class="{ on: S.mobOpen === 'modules' }" @click="mobNavClick('modules')"><svg class="ic"><use href="#i-proc"/></svg><span>功能</span></button>
    <button data-mob="snippets" aria-label="片段" :class="{ on: S.mobSheet === 'snippets' }" @click="mobNavClick('snippets')"><svg class="ic"><use href="#i-copy"/></svg><span>片段</span></button>
    <button data-mob="tabs" aria-label="标签页" :class="{ on: S.mobSheet === 'tabs' }" @click="mobNavClick('tabs')"><svg class="ic"><use href="#i-tb"/></svg><span>标签</span><span class="mb-badge" v-if="tabs.length">{{ tabs.length }}</span></button>
    <button data-mob="menu" aria-label="菜单" :class="{ on: S.mobSheet === 'menu' }" @click="mobNavClick('menu')"><svg class="ic"><use href="#i-plan"/></svg><span>菜单</span></button>
  </nav>

  <ConnModal v-if="S.connModal.open" :conn="S.connModal.conn" @close="closeConnModal" />
  <ChangePasswordModal
    v-if="S.pwdFix.open"
    :kind="pwdFixConn.db || 'mysql'"
    :host="pwdFixConn.host || '127.0.0.1'"
    :port="pwdFixConn.port || 3306"
    :user="pwdFixConn.user || ''"
    :old-password="pwdFixConn._password || ''"
    :database="pwdFixConn.dbname || ''"
    :connection-name="pwdFixConn.name || pwdFixConn.id || ''"
    :save-password="!!pwdFixConn.has_password"
    @close="closePwdFix"
    @done="onPwdFixDone"
  />

  <SqlExportModal v-if="S.sqlExport.open" :opts="S.sqlExport.opts || {}" @close="S.sqlExport.open = false" />
  <DdlModal v-if="S.ddlModal.open" />
  <CreateObjectModal v-if="S.createModal.open" />

  <div v-if="S.confirmModal.open" class="modal-backdrop" id="uvConfirmModal" style="z-index:260" @click.self="resolveConfirm(false)">
    <div class="modal" style="width:450px" role="alertdialog" aria-modal="true" :aria-label="S.confirmModal.title">
      <div class="modal-h">
        <span class="cf-ico" :class="S.confirmModal.danger ? 'danger' : 'warn'"><svg class="ic"><use :href="S.confirmModal.danger ? '#i-tr' : '#i-plan'"/></svg></span>
        <span>{{ S.confirmModal.title }}</span>
        <span class="spacer"></span>
        <button class="icon-btn" id="cfX" title="关闭" @click="resolveConfirm(false)"><svg class="ic"><use href="#i-x"/></svg></button>
      </div>
      <div class="modal-b">
        <div v-if="S.confirmModal.target" class="cf-target">{{ S.confirmModal.target }}</div>
        <div class="cf-msg">{{ S.confirmModal.msg }}</div>
        <div v-if="S.confirmModal.detail" class="cf-detail mono">{{ S.confirmModal.detail }}</div>
        <label class="cf-ack">
          <input type="checkbox" id="cfAck" v-model="S.confirmModal.ack">
          <span>我已确认要对以上对象执行「{{ S.confirmModal.action || S.confirmModal.okText }}」，并了解其影响</span>
        </label>
      </div>
      <div class="modal-f">
        <button class="btn ghost" id="cfCancel" @click="resolveConfirm(false)">取消</button>
        <span class="spacer"></span>
        <button class="btn danger" id="cfOk" :disabled="!S.confirmModal.ack" @click="resolveConfirm(true)">
          <svg class="ic"><use href="#i-check"/></svg><span>{{ S.confirmModal.okText }}</span>
        </button>
      </div>
    </div>
  </div>

  <div v-if="S.restorePrompt.open" class="modal-backdrop" id="restorePromptModal" style="z-index:320">
    <div class="modal" style="width:480px" role="dialog" aria-modal="true" aria-label="服务端已重启">
      <div class="modal-h">
        <span class="cf-ico warn"><svg class="ic"><use href="#i-refresh"/></svg></span>
        <span>服务端已重启</span>
        <span class="spacer"></span>
      </div>
      <div class="modal-b">
        <div class="cf-msg">检测到服务端已重启，上次未保存的窗口和对象树连接已全部停止关闭。是否重新连接并恢复？</div>
        <div class="cf-detail" style="font-size:12px;line-height:1.7">点是：重新连接并恢复所有工作台标签页与对象树连接；点否：全部关闭，不再恢复。</div>
      </div>
      <div class="modal-f">
        <button class="btn ghost" id="restoreNo" :disabled="S.restorePrompt.busy" @click="declineRestorePrompt">否，全部关闭</button>
        <span class="spacer"></span>
        <button class="btn run" id="restoreYes" :disabled="S.restorePrompt.busy" @click="acceptRestorePrompt">
          <span v-if="S.restorePrompt.busy" class="spin"></span><svg v-else class="ic"><use href="#i-check"/></svg>是，重新连接恢复
        </button>
      </div>
    </div>
  </div>
  </template>
  <div v-else class="boot-splash" id="bootSplash">
    <div class="boot-spin"></div>
    <div class="boot-text">uvcat</div>
  </div>
</template>
