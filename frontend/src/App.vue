<script setup>
import { ref, reactive, computed, onMounted, onBeforeUnmount } from 'vue'
import { api, enc } from './api'

const connections = ref([])
const expanded = reactive({})
const children = reactive({})
const tabs = ref([])
const activeTab = ref('')
const activeModuleKey = ref('')
const showObjects = ref(true)
const showModules = ref(true)
const theme = ref('dark')
const toasts = ref([])
const clock = ref('--:--:--')
let clockTimer = null

const MODULES = [
  ['backup', '备份与还原', 'i-down', '#ffb86b'],
  ['sync-struct', '结构对比', 'i-copy', '#8ea2ff'],
  ['sync-data', '数据同步传输', 'i-refresh', '#4ce3d0'],
  ['import', '导入向导', 'i-plus-tab', '#6ee7a8'],
  ['export', '导出', 'i-down', '#c18bff'],
  ['schedule', '任务调度', 'i-hist', '#ffd166'],
  ['monitor', '服务器监控', 'i-flask', '#ff7b7b'],
  ['security', '安全与审计', 'i-key', '#f472b6'],
  ['bi', 'BI 图表', 'i-tb', '#7dd3fc'],
  ['dictionary', '数据字典', 'i-tb', '#a3e635'],
  ['query-builder', '查询构建器', 'i-plan', '#7dd3fc'],
  ['masking', '数据脱敏', 'i-key', '#f472b6'],
  ['generate', '数据生成', 'i-plus-tab', '#6ee7a8'],
  ['profile', '数据剖析', 'i-flask', '#ffd166'],
  ['snippets', '代码片段', 'i-copy', '#c18bff'],
  ['models', '数据模型', 'i-db', '#8ea2ff'],
  ['user-roles', '用户角色', 'i-key', '#a78bfa'],
  ['db-users', '数据库用户', 'i-key', '#9b8cff'],
  ['redis', 'Redis 工作台', 'i-db', '#ff7b8a'],
  ['mongo', 'MongoDB 工作台', 'i-db', '#6ee7a8'],
  ['sqlcmd', 'SQL 命令窗口', 'i-play', '#34d399'],
  ['rediscli', 'Redis 命令窗口', 'i-db', '#ff7b8a'],
  ['mongosh', 'MongoDB 命令窗口', 'i-db', '#6ee7a8'],
  ['api-keys', 'API Keys', 'i-key', '#f472b6'],
  ['mcp-skills', 'MCP / Skills', 'i-key', '#a78bfa'],
  ['tablespace', '表空间', 'i-db', '#7dd3fc'],
  ['events', '事件', 'i-ev', '#ffd166'],
  ['triggers', '触发器', 'i-tr', '#ff7b8a'],
  ['sqldump', '导出 SQL 文件', 'i-down', '#f59e0b'],
  ['terminal', '终端命令窗口', 'i-proc', '#4ade80'],
  ['help-about', '帮助与关于', 'i-github', '#8ea2ff']
]

const currentConnId = ref('')
const activeConn = computed(() => connections.value.find(c => c.id === currentConnId.value) || connections.value[0] || null)
const activeTabObj = computed(() => tabs.value.find(x => x.id === activeTab.value) || null)
const activeQuery = computed(() => (activeTabObj.value && activeTabObj.value.type === 'query') ? activeTabObj.value : null)
const connPillText = computed(() => activeConn.value ? activeConn.value.name : '未连接')
const connPillSub = computed(() => activeConn.value ? `${activeConn.value.db} · ${activeConn.value.host || '127.0.0.1'}:${activeConn.value.port || ''}` : '点击选择连接')

function toast(msg, icon) {
  const id = Math.random().toString(36).slice(2)
  toasts.value.push({ id, msg, icon: icon || 'i-check' })
  setTimeout(() => { toasts.value = toasts.value.filter(x => x.id !== id) }, 2600)
}

async function loadConnections() {
  try {
    const j = await api('/api/connections')
    connections.value = (j && j.connections) || []
    if (!currentConnId.value && connections.value.length) currentConnId.value = connections.value[0].id
  } catch (e) { toast('读取连接失败：' + e.message, 'i-x') }
}

async function ensureOpen(conn) {
  if (!conn || conn._cid) return conn && conn._cid
  const j = await api('/api/connections/open', { method: 'POST', body: { name: conn.name, password: conn._password || '' } })
  if (!j || !j.ok) throw new Error((j && j.error) || '打开连接失败')
  conn._cid = j.connection_id
  return conn._cid
}

async function toggleConn(conn) {
  if (expanded[conn.id]) { expanded[conn.id] = false; return }
  expanded[conn.id] = true
  if (children[conn.id]) return
  children[conn.id] = { loading: true, schemas: [] }
  try {
    const cid = await ensureOpen(conn)
    const j = await api('/api/meta/schemas?' + enc({ connection_id: cid }))
    children[conn.id] = { loading: false, schemas: ((j && j.schemas) || []).map(x => typeof x === 'string' ? x : x.name) }
  } catch (e) { children[conn.id] = { loading: false, error: e.message || String(e) } }
}

async function toggleSchema(conn, schema) {
  const key = conn.id + ':' + schema
  if (expanded[key]) { expanded[key] = false; return }
  expanded[key] = true
  if (children[key]) return
  children[key] = { loading: true, tables: [] }
  try {
    const cid = await ensureOpen(conn)
    const j = await api('/api/meta/tables?' + enc({ connection_id: cid, schema }))
    children[key] = { loading: false, tables: (j.tables || []).map(t => t.name || t) }
  } catch (e) { children[key] = { loading: false, error: e.message || String(e) } }
}

function selectConn(conn) {
  currentConnId.value = conn.id
}

function openModule(key, title, color) {
  let t = tabs.value.find(x => x.id === 'mod-' + key)
  if (!t) {
    t = { id: 'mod-' + key, type: 'module', title, color: color || '#94a3b8' }
    tabs.value.push(t)
  }
  activeTab.value = t.id
  activeModuleKey.value = key
}

function openQuery(conn, sql) {
  const id = 'query-' + Date.now()
  const t = reactive({ id, type: 'query', title: '查询 ' + (tabs.value.filter(x => x.type === 'query').length + 1), connId: conn ? conn.id : currentConnId.value, sql: sql || 'SELECT 1', result: null, error: '', running: false, elapsed: 0 })
  tabs.value.push(t)
  activeTab.value = id
  return t
}

async function runQuery(t) {
  if (!t || t.running) return
  t.running = true; t.error = ''
  try {
    const conn = connections.value.find(c => c.id === t.connId) || activeConn.value
    if (!conn) throw new Error('请选择连接')
    const cid = await ensureOpen(conn)
    const started = performance.now()
    const j = await api('/api/query', { method: 'POST', body: { connection_id: cid, sql: t.sql } })
    t.elapsed = Math.round(performance.now() - started)
    if (!j || !j.ok) { t.result = null; t.error = (j && j.error) || '查询失败'; return }
    t.result = j
  } catch (e) { t.error = e.message || String(e) } finally { t.running = false }
}

function closeTab(id) {
  tabs.value = tabs.value.filter(x => x.id !== id)
  if (activeTab.value === id) activeTab.value = tabs.value.length ? tabs.value[tabs.value.length - 1].id : ''
}
function switchTab(t) { activeTab.value = t.id; activeModuleKey.value = t.type === 'module' ? t.id.replace('mod-', '') : '' }
function toggleTheme() {
  theme.value = theme.value === 'dark' ? 'light' : 'dark'
  document.documentElement.setAttribute('data-theme', theme.value)
}
function fmtVal(v) { return v === '\\N' || v === null || v === undefined ? 'NULL' : String(v) }
function openRef() { window.open('/static/reference.html', '_blank') }

onMounted(async () => {
  document.documentElement.setAttribute('data-theme', theme.value)
  await loadConnections()
  if (connections.value.length) currentConnId.value = connections.value[0].id
  openQuery(activeConn.value, 'SELECT 1 AS ready;')
  const upd = () => { const d = new Date(); clock.value = d.toTimeString().slice(0, 8) }
  upd(); clockTimer = setInterval(upd, 1000)
})
onBeforeUnmount(() => { if (clockTimer) clearInterval(clockTimer) })
</script>

<template>
  <div id="uvcatVueApp">
    <header class="topbar">
      <div class="brand">
        <svg class="brand-svg" role="img" aria-label="uvcat" viewBox="-50 -40 740 620"><use href="#brand-logo"/></svg>
        <span class="brand-name">uvcat</span>
        <span class="brand-ver">Vue3</span>
      </div>
      <div class="conn-pill" id="connPill" role="button" tabindex="0" @click="selectConn(activeConn)">
        <span class="db-ico k-mysql"></span>
        <span class="conn-name">{{ connPillText }}</span>
        <span class="conn-sub">{{ connPillSub }}</span>
        <svg class="ic" style="width:12px;height:12px"><use href="#i-chev"/></svg>
      </div>
      <div class="search">
        <svg class="ic" style="width:14px;height:14px"><use href="#i-search"/></svg>
        <input id="globalSearch" placeholder="搜索表、列、SQL…" aria-label="搜索">
        <kbd>⌘K</kbd>
      </div>
      <button class="tb-btn ws-btn" title="工作台"><svg class="ic"><use href="#i-cat"/></svg><span>主工作台</span><span class="ws-cnt">1/5</span></button>
      <span class="tb-btn srv-host-pill">服务端托管</span>
      <button class="tb-btn primary" @click="openQuery(activeConn)"><svg class="ic" style="width:14px;height:14px"><use href="#i-plus"/></svg>新建查询</button>
      <button class="tb-btn" :class="{ on: showObjects }" @click="showObjects = !showObjects">对象</button>
      <button class="tb-btn" :class="{ on: showModules }" @click="showModules = !showModules">功能</button>
      <button class="tb-btn" title="参考效果页" @click="openRef">参考页</button>
      <button class="tb-btn" aria-label="切换深浅色" @click="toggleTheme"><svg class="ic"><use href="#i-sun"/></svg></button>
      <span class="avatar" title="zhuweiye">ZW</span>
    </header>

    <div class="shell">
      <div class="center">
        <main class="main">
          <div class="conn-tabs" id="connTabs" role="tablist">
            <span class="ctab ctab-sys active">系统</span>
            <span v-for="c in connections" :key="c.id" class="ctab" :class="{ active: currentConnId === c.id }" @click="selectConn(c)">{{ c.name }}</span>
          </div>
          <div class="tabs" id="tabs" role="tablist">
            <div v-for="t in tabs" :key="t.id" class="tab" :class="{ active: activeTab === t.id }" @click="switchTab(t)">
              <span>{{ t.title }}</span>
              <button class="icon-btn" title="关闭" @click.stop="closeTab(t.id)">
                <svg class="ic" style="width:12px;height:12px"><use href="#i-x"/></svg>
              </button>
            </div>
          </div>
          <div class="panes" id="panes">
            <template v-if="activeQuery">
              <div class="pane active">
                <div class="toolbar">
                  <select class="inp" v-model="activeQuery.connId" style="width:180px">
                    <option v-for="c in connections" :key="c.id" :value="c.id">{{ c.name }} · {{ c.db }}</option>
                  </select>
                  <button class="btn run" :disabled="activeQuery.running" @click="runQuery(activeQuery)">
                    <svg class="ic"><use href="#i-play"/></svg>{{ activeQuery.running ? '执行中…' : '运行' }}
                  </button>
                  <span class="muted" v-if="activeQuery.elapsed">{{ activeQuery.elapsed }} ms</span>
                </div>
                <textarea class="sql-editor" v-model="activeQuery.sql" spellcheck="false" style="height:120px;width:100%;font-family:var(--font-mono);background:var(--bg-soft);color:var(--fg);border:1px solid var(--border);border-radius:6px;padding:10px"></textarea>
                <div v-if="activeQuery.error" class="err-box" style="padding:10px;color:var(--bad)">{{ activeQuery.error }}</div>
                <div v-if="activeQuery.result" style="overflow:auto;margin-top:10px">
                  <div class="muted" style="margin-bottom:4px">{{ (activeQuery.result.rows || []).length }} 行 · {{ activeQuery.result.elapsed_ms }} ms</div>
                  <table class="mini">
                    <thead><tr><th v-for="col in activeQuery.result.columns" :key="col.name">{{ col.name }}</th></tr></thead>
                    <tbody>
                      <tr v-for="(row, ri) in (activeQuery.result.rows || []).slice(0, 500)" :key="ri">
                        <td v-for="(v, ci) in row" :key="ci" :class="{ dim: fmtVal(v) === 'NULL' }">{{ fmtVal(v) }}</td>
                      </tr>
                    </tbody>
                  </table>
                </div>
              </div>
            </template>
            <template v-else-if="activeModuleKey">
              <div class="pane active">
                <div class="card" style="margin:16px">
                  <div class="card-h">
                    <svg class="ic"><use href="#i-proc"/></svg>
                    <span class="bk-ttl">{{ (MODULES.find(m => m[0] === activeModuleKey) || [])[1] || activeModuleKey }}</span>
                    <span class="muted">Vue3 模块迁移中 · 功能以参考页为准</span>
                    <span class="spacer"></span>
                    <button class="btn ghost" @click="openRef">打开参考页对照</button>
                  </div>
                  <div class="card-b">
                    <p class="muted">当前为 Vue3 真实前端骨架，模块将按 <code>docs/WEB-VUE3-PLAN.md</code> 逐个迁移；参考效果页保留在 <code>design-system/uvcat/preview.html</code>（运行时路径 <code>/reference.html</code>）。</p>
                  </div>
                </div>
              </div>
            </template>
          </div>
        </main>
      </div>
      <aside class="dock dock-right" id="dockRight">
        <section class="panel" v-show="showObjects">
          <div class="panel-head"><span class="side-title">对象</span><span class="spacer"></span><button class="icon-btn" title="刷新" @click="loadConnections"><svg class="ic" style="width:14px;height:14px"><use href="#i-refresh"/></svg></button></div>
          <div class="panel-body">
            <div class="filter"><svg class="ic" style="width:13px;height:13px"><use href="#i-search"/></svg><input placeholder="过滤表 / 视图 / 例程"></div>
            <div class="tree" id="tree" role="tree">
              <div v-for="c in connections" :key="c.id">
                <div class="tree-row" :data-type="'connection'" @click="toggleConn(c)">
                  <span class="tw">{{ expanded[c.id] ? '▾' : '▸' }}</span>
                  <span class="db-ico k-mysql"></span>
                  <span>{{ c.name }}</span>
                  <span class="muted" style="margin-left:auto;font-size:11px">{{ c.db }}</span>
                </div>
                <template v-if="expanded[c.id] && children[c.id]">
                  <div v-if="children[c.id].loading" class="tree-row muted">加载中…</div>
                  <div v-else-if="children[c.id].error" class="tree-row" style="color:var(--bad)">{{ children[c.id].error }}</div>
                  <div v-for="s in children[c.id].schemas" :key="s" class="tree-row" :style="{ paddingLeft: '22px' }" @click="toggleSchema(c, s)">
                    <span class="tw">{{ expanded[c.id + ':' + s] ? '▾' : '▸' }}</span>
                    <svg class="ic" style="width:13px;height:13px"><use href="#i-db"/></svg>
                    <span>{{ s }}</span>
                  </div>
                  <template v-if="expanded[c.id + ':' + children[c.id].schemas?.[0]]"></template>
                  <template v-for="s in children[c.id].schemas" :key="'t-' + s">
                    <template v-if="expanded[c.id + ':' + s] && children[c.id + ':' + s]">
                      <div v-for="t in (children[c.id + ':' + s].tables || [])" :key="t" class="tree-row" :style="{ paddingLeft: '42px' }" @click="openQuery(c, 'SELECT * FROM ' + s + '.' + t)">{{ t }}</div>
                    </template>
                  </template>
                </template>
              </div>
            </div>
          </div>
        </section>
        <section class="panel" v-show="showModules">
          <div class="panel-head"><span class="side-title">功能</span></div>
          <div class="panel-body">
            <div class="side-mods" id="modList">
              <button v-for="m in MODULES" :key="m[0]" class="mod-btn" :style="{ '--mc': m[3] }" @click="openModule(m[0], m[1], m[3])">
                <svg class="ic"><use :href="'#' + m[2]"/></svg><span>{{ m[1] }}</span>
              </button>
            </div>
          </div>
        </section>
      </aside>
    </div>

    <footer class="statusbar">
      <span class="ok">● 已连接</span>
      <span>{{ activeConn ? activeConn.name + ' / ' + (activeConn.dbname || '') : '未连接' }}</span>
      <span class="right"><span>UTF-8</span><span id="stClock">{{ clock }}</span></span>
    </footer>
    <div class="toasts" id="toasts" aria-live="polite">
      <div v-for="t in toasts" :key="t.id" class="toast"><svg class="ic"><use :href="'#' + t.icon"/></svg><span>{{ t.msg }}</span></div>
    </div>
  </div>
</template>
