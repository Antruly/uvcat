<script setup>
import { computed, reactive, ref, onMounted, onBeforeUnmount, nextTick } from 'vue'
import { S, WS_MAX, activeConn, toggleTheme, togglePanel, toggleConnBar, openQueryTab, openConnTab, switchConnection, wsSwitch, wsNew, wsDelete, wsApply, wsSave, connById, openModuleTab, locateNode, searchIndex, toast, loadConnections, loadHistory } from '../store'
import { rawFetch, api } from '../api'
import { P } from '../perm'
import DbIcon from './DbIcon.vue'
import AccountDrawer from './AccountDrawer.vue'
import { lang, toggleLang } from '../i18n'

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
const searchResults = computed(() => {
  const q = (S.globalQuery || '').trim().toLowerCase()
  if (!q) return []
  return searchIndex().filter(o => o.name.toLowerCase().includes(q) || o.db.toLowerCase().includes(q) || o.conn.name.toLowerCase().includes(q)).slice(0, 60)
})
function onSearchInput() {
  if (!S.globalQuery.trim()) { searchOpen.value = false; return }
  const el = document.getElementById('globalSearch')
  if (el) {
    const r = el.getBoundingClientRect()
    searchPos.top = r.bottom + 6
    searchPos.left = Math.max(8, Math.min(r.left, window.innerWidth - 420))
    searchPos.width = Math.min(520, Math.max(320, r.width))
  }
  searchOpen.value = true
}
function openSearchResult(o) {
  searchOpen.value = false
  locateNode(o.conn, o.db, o.gtype, o.name, o.type)
  toast('已打开并定位：' + (o.type === 'table' ? '表' : o.type === 'view' ? '视图' : '对象') + ' ' + o.name + '（' + o.db + '）')
}
function onSearchKey(e) {
  if (e.key === 'Enter') {
    const q = (S.globalQuery || '').trim()
    if (!q) return
    if (searchResults.value.length) openSearchResult(searchResults.value[0])
    else { S.treeFilter = q; toast('未在已打开的连接中找到匹配 "' + q + '"', 'i-search') }
  } else if (e.key === 'Escape') { searchOpen.value = false; e.target.blur() }
}
function focusSearch() { const el = document.getElementById('globalSearch'); if (el) el.focus() }
function onGlobalKey(e) {
  if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === 'k') { e.preventDefault(); focusSearch() }
  else if (e.key === 'Escape') { connPop.value = false; wsMenuOpen.value = false; searchOpen.value = false; wsNewOpen.value = false }
}
function onDocClick(e) {
  if (connPop.value && !e.target.closest('.conn-pop') && !e.target.closest('#connPill')) connPop.value = false
  if (wsMenuOpen.value && !e.target.closest('#wsMenu') && !e.target.closest('#wsPill')) wsMenuOpen.value = false
  if (searchOpen.value && !e.target.closest('.os-pop') && !e.target.closest('#globalSearch')) searchOpen.value = false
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
function onItemSearch(o) { openSearchResult(o) }

onMounted(() => {
  document.addEventListener('click', onDocClick)
  document.addEventListener('keydown', onGlobalKey)
})
onBeforeUnmount(() => {
  document.removeEventListener('click', onDocClick)
  document.removeEventListener('keydown', onGlobalKey)
})
</script>

<template>
  <header class="topbar">
    <div class="brand">
      <svg class="brand-svg" role="img" aria-label="uvcat" viewBox="-50 -40 740 620"><use href="#brand-logo"/></svg>
      <span class="brand-name">uvcat</span>
      <span class="brand-ver">v0.1.0</span>
    </div>
    <div class="conn-pill" id="connPill" title="切换连接" role="button" tabindex="0" @click.stop="toggleConnPop">
      <DbIcon :kind="curConn ? curConn.db : 'mysql'" id="connIco" />
      <span class="conn-name" id="connName">{{ curConn ? curConn.name : '未连接' }}</span>
      <span class="conn-sub" id="connSub">{{ curConn ? curConn.kind : '点击选择连接' }}</span>
      <svg class="ic" style="width:12px;height:12px"><use href="#i-chev"/></svg>
    </div>
    <div class="search">
      <svg class="ic" style="width:14px;height:14px"><use href="#i-search"/></svg>
      <input id="globalSearch" v-model="S.globalQuery" placeholder="搜索表、列、SQL…" aria-label="搜索" autocomplete="off"
             @input="onSearchInput" @focus="onSearchInput" @keydown="onSearchKey">
      <kbd>⌘K</kbd>
    </div>
    <button class="tb-btn ws-btn" id="wsPill" title="工作台：切换 / 新建（最多 5 个）" @click.stop="toggleWsMenu">
      <svg class="ic"><use href="#i-cat"/></svg><span id="wsName">{{ wsName }}</span><span class="ws-cnt" id="wsCnt">{{ wsCount }}/{{ WS_MAX }}</span>
      <svg class="ic" style="width:11px;height:11px"><use href="#i-chev"/></svg>
    </button>
    <span class="tb-btn srv-host-pill" id="srvHostPill" title="工作台与命令窗口全部在服务端运行并绑定登录用户；关闭浏览器不影响执行，重新登录自动恢复。新建工作台 = 单独的工作进程">服务端托管</span>
    <button class="tb-btn primary" id="btnNewQuery" @click="newQuery"><svg class="ic" style="width:14px;height:14px"><use href="#i-plus"/></svg>新建查询</button>
    <button class="tb-btn" :class="{ on: !S.connBarHidden }" id="btnConnBar" :aria-pressed="!S.connBarHidden" title="显示 / 隐藏 连接标签栏" @click="toggleConnBar"><svg class="ic"><use href="#i-tb"/></svg>连接标签</button>
    <button class="tb-btn" :class="{ on: S.layout.objects !== 'hidden' }" id="btnObjects" aria-pressed="true" title="显示 / 隐藏 对象面板" @click="togglePanel('objects')"><svg class="ic"><use href="#i-db"/></svg>对象</button>
    <button class="tb-btn" :class="{ on: S.layout.modules !== 'hidden' }" id="btnModules" aria-pressed="true" title="显示 / 隐藏 功能面板" @click="togglePanel('modules')"><svg class="ic"><use href="#i-proc"/></svg>功能</button>
    <button class="tb-btn" :class="{ on: S.layout.history !== 'hidden' }" id="btnHistory" aria-pressed="true" title="显示 / 隐藏 查询历史面板" @click="togglePanel('history')"><svg class="ic"><use href="#i-hist"/></svg>历史</button>
    <button class="tb-btn" :class="{ on: S.layout.details !== 'hidden' }" id="btnDetails" aria-pressed="true" title="显示 / 隐藏 预览面板（当前表 / 视图的注释、行数、创建时间、列结构等）" @click="togglePanel('details')"><svg class="ic"><use href="#i-plan"/></svg>预览</button>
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
  <div v-if="searchOpen" class="os-pop" :style="{ top: searchPos.top + 'px', left: searchPos.left + 'px', width: searchPos.width + 'px' }" @mousedown.prevent>
    <div style="padding:6px 10px;font:600 10.5px var(--font-mono);color:var(--fg-dim);border-bottom:1px solid var(--border-soft)">
      全局搜索 · 已打开的 {{ S.connections.filter(c => (S.ws ? (S.ws.list.find(w => w.id === S.ws.active)?.connTabs || []) : []).some(x => x.connId === c.id)).length }} 个连接 / 全部库 · {{ searchResults.length }} 个匹配
    </div>
    <button v-for="(o, i) in searchResults" :key="i" class="os-item" @click="onItemSearch(o)" style="display:flex;align-items:center;gap:8px;width:100%;padding:7px 10px;border:0;background:transparent;color:var(--fg);text-align:left;font-size:12px;cursor:pointer">
      <DbIcon :kind="o.conn.db" />
      <span style="font-weight:600">{{ o.conn.name }}</span>
      <span style="color:var(--fg-dim)">›</span>
      <span style="color:var(--fg-muted)">{{ o.db }}</span>
      <span style="color:var(--fg-dim)">›</span>
      <span style="color:var(--fg-dim);font-size:11px">{{ o.gtype }}</span>
      <span style="font-family:var(--font-mono);margin-left:2px">{{ o.name }}</span>
    </button>
    <div v-if="!searchResults.length" style="padding:14px 12px;color:var(--fg-dim);font-size:12px">没有匹配的对象（仅搜索当前工作台已打开的连接）</div>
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
