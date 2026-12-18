<script setup>
import { ref, reactive, computed, watch, onMounted, onBeforeUnmount, nextTick } from 'vue'
import { S, ensureOpen, toast } from '../../../store'
import {
  txt, rawErr, fmtErr, fetchMonitor, fetchMonitorHistory, fetchProcesses, killProcess,
  fetchVariables, setVariable, fetchStatus, fetchLocks, fetchSlowQueries
} from './monitor/monitorApi'
import {
  fmtTime, fmtHms, dash, metricLabel, readLimit, historySummary, qpsSeries, sparkPoints
} from './monitor/monitorHelpers'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

let alive = true
const rootEl = ref(null)

const TABS = ['overview', 'proc', 'vars', 'status', 'locks', 'slow']
const TAB_DEFS = [
  { k: 'overview', label: '概览' },
  { k: 'proc', label: '进程列表' },
  { k: 'vars', label: '服务器变量' },
  { k: 'status', label: '状态' },
  { k: 'locks', label: '锁等待' },
  { k: 'slow', label: '慢查询 Top-N' }
]

/* ---------- 连接 ---------- */
const conns = computed(() => {
  const list = (S.connections || []).filter(c => c && c.id)
  if (props.conn && props.conn.id && !list.some(c => c.id === props.conn.id)) {
    return list.concat([props.conn])
  }
  return list
})
function findConn(id) {
  return conns.value.find(c => c.id === id) || null
}
function preferredConnId() {
  if (props.conn && props.conn.id && conns.value.some(c => c.id === props.conn.id)) return props.conn.id
  if (S.curConnId && conns.value.some(c => c.id === S.curConnId)) return S.curConnId
  return (conns.value[0] && conns.value[0].id) || ''
}
function connOption(c) {
  return txt(c && c.name) + ' · ' + txt(c && c.db)
}
const selectedConnId = ref(preferredConnId())

/* ---------- 页签与各页签状态 ---------- */
const activeTab = ref('overview')
const pending = ref(0)

function baseTab() {
  return { loaded: false, loading: false, seq: 0, connId: null, error: '' }
}

const overview = reactive({
  ...baseTab(),
  bodyLoading: true,
  stat: '加载中…',
  hasMetrics: false,
  metrics: [],
  backend: '',
  tsMs: 0,
  historyLoading: false,
  samples: [],
  historyBackend: '',
  historyErrorMsg: ''
})

const proc = reactive({
  ...baseTab(),
  bodyLoading: false,
  stat: '',
  items: [],
  count: 0,
  truncated: false,
  limit: '200',
  killingId: '',
  killed: {}
})

const vars = reactive({
  ...baseTab(),
  bodyLoading: false,
  stat: '',
  items: [],
  count: 0,
  total: 0,
  truncated: false,
  elapsed: 0,
  q: '',
  editing: -1,
  draft: null,
  rowErr: '',
  saving: false,
  note: ''
})

const status = reactive({
  ...baseTab(),
  bodyLoading: false,
  stat: '',
  items: [],
  count: 0,
  total: 0,
  truncated: false,
  elapsed: 0,
  q: ''
})

const locks = reactive({
  ...baseTab(),
  bodyLoading: false,
  stat: '',
  items: [],
  count: 0,
  truncated: false,
  backend: '',
  limit: '200'
})

const slow = reactive({
  ...baseTab(),
  bodyLoading: false,
  stat: '',
  statements: [],
  limit: '20',
  elapsed: 0
})

const tabStates = { overview, proc, vars, status, locks, slow }

function beginBusy() { pending.value++ }
function endBusy() { if (pending.value > 0) pending.value-- }

function clearTabData(tab) {
  if (tab === 'overview') {
    overview.metrics = []
    overview.hasMetrics = false
    overview.backend = ''
    overview.tsMs = 0
    overview.historyLoading = false
    overview.samples = []
    overview.historyBackend = ''
    overview.historyErrorMsg = ''
  } else if (tab === 'proc') {
    proc.items = []
    proc.count = 0
    proc.truncated = false
    proc.killingId = ''
    proc.killed = {}
  } else if (tab === 'vars') {
    vars.items = []
    vars.count = 0
    vars.total = 0
    vars.truncated = false
    vars.elapsed = 0
    vars.editing = -1
    vars.rowErr = ''
    vars.draft = null
    vars.note = ''
    vars.saving = false
  } else if (tab === 'status') {
    status.items = []
    status.count = 0
    status.total = 0
    status.truncated = false
    status.elapsed = 0
  } else if (tab === 'locks') {
    locks.items = []
    locks.count = 0
    locks.truncated = false
    locks.backend = ''
  } else if (tab === 'slow') {
    slow.statements = []
    slow.elapsed = 0
  }
}

function isStale(st, seq, connId) {
  return !alive || seq !== st.seq || connId !== selectedConnId.value
}

/* ---------- 各页签加载器 ---------- */
async function workOverview(conn, stale) {
  overview.error = ''
  overview.bodyLoading = true
  overview.stat = '加载中…'
  overview.hasMetrics = false
  overview.metrics = []
  overview.historyLoading = false
  overview.samples = []
  overview.historyBackend = ''
  overview.historyErrorMsg = ''
  const c = await ensureOpen(conn)
  if (stale()) return
  const j = await fetchMonitor(c)
  if (stale()) return
  if (!(j && j.ok === true)) throw new Error(rawErr(j, '读取服务器监控指标失败'))
  const metrics = Array.isArray(j.metrics) ? j.metrics : []
  overview.metrics = metrics
  overview.backend = txt(j.backend)
  overview.tsMs = j.ts_ms || 0
  overview.hasMetrics = true
  overview.bodyLoading = false
  overview.stat = '后端：' + txt(j.backend || '—') + (j.ts_ms ? ' · 采集时间 ' + fmtTime(j.ts_ms) : '')
  overview.historyLoading = true
  try {
    const hj = await fetchMonitorHistory(c, 60)
    if (stale()) return
    if (!(hj && hj.ok === true)) {
      const msg = rawErr(hj, '读取历史采样失败')
      overview.error = msg
      overview.historyErrorMsg = msg
      overview.historyLoading = false
      return
    }
    overview.samples = Array.isArray(hj.samples) ? hj.samples : []
    overview.historyBackend = txt(hj.backend)
    overview.historyErrorMsg = ''
    overview.historyLoading = false
  } catch (e) {
    if (stale()) return
    const msg = fmtErr(e)
    overview.error = msg
    overview.historyErrorMsg = msg
    overview.historyLoading = false
  }
}

async function workProc(conn, stale) {
  proc.error = ''
  proc.bodyLoading = true
  proc.stat = '加载中…'
  proc.killingId = ''
  const limit = readLimit(proc.limit, 200, 1, 2000)
  proc.limit = String(limit)
  const c = await ensureOpen(conn)
  if (stale()) return
  const j = await fetchProcesses(c, limit)
  if (stale()) return
  if (!(j && j.ok === true)) throw new Error(rawErr(j, '读取进程列表失败'))
  const list = Array.isArray(j.processes) ? j.processes : []
  proc.items = list
  proc.killed = {}
  proc.count = j.count != null ? j.count : list.length
  proc.truncated = !!j.truncated
  proc.stat = 'count ' + proc.count + (proc.truncated ? ' · truncated 完整列表更长' : '')
  proc.bodyLoading = false
}

async function workVars(conn, stale) {
  vars.error = ''
  vars.bodyLoading = true
  vars.stat = '加载中…'
  vars.note = ''
  vars.editing = -1
  vars.rowErr = ''
  vars.draft = null
  const q = String(vars.q || '').trim()
  const c = await ensureOpen(conn)
  if (stale()) return
  const t0 = Date.now()
  const j = await fetchVariables(c, q, 200)
  if (stale()) return
  const ms = Date.now() - t0
  if (!(j && j.ok === true)) throw new Error(rawErr(j, '读取服务器变量失败'))
  const items = Array.isArray(j.items) ? j.items : []
  vars.items = items
  vars.count = j.count != null ? j.count : items.length
  vars.total = j.total != null ? j.total : vars.count
  vars.truncated = !!j.truncated
  vars.elapsed = ms
  vars.stat = '共 ' + vars.total + ' 个变量 · 显示 ' + vars.count + ' 个 · 后端耗时 ' + ms + 'ms' +
    (vars.truncated ? ' · 仅显示前 200 个，缩小 q 过滤' : '')
  vars.bodyLoading = false
}

async function workStatus(conn, stale) {
  status.error = ''
  status.bodyLoading = true
  status.stat = '加载中…'
  const q = String(status.q || '').trim()
  const c = await ensureOpen(conn)
  if (stale()) return
  const t0 = Date.now()
  const j = await fetchStatus(c, q, 200)
  if (stale()) return
  const ms = Date.now() - t0
  if (!(j && j.ok === true)) throw new Error(rawErr(j, '读取服务器状态失败'))
  const items = Array.isArray(j.items) ? j.items : []
  status.items = items
  status.count = j.count != null ? j.count : items.length
  status.total = j.total != null ? j.total : status.count
  status.truncated = !!j.truncated
  status.elapsed = ms
  status.stat = '共 ' + status.total + ' 个状态 · 显示 ' + status.count + ' 个 · 后端耗时 ' + ms + 'ms' +
    (status.truncated ? ' · 仅显示前 200 个，缩小 q 过滤' : '')
  status.bodyLoading = false
}

async function workLocks(conn, stale) {
  locks.error = ''
  locks.bodyLoading = true
  locks.stat = '加载中…'
  const limit = readLimit(locks.limit, 200, 1, 2000)
  locks.limit = String(limit)
  const c = await ensureOpen(conn)
  if (stale()) return
  const j = await fetchLocks(c, limit)
  if (stale()) return
  if (!(j && j.ok === true)) throw new Error(rawErr(j, '读取锁等待失败'))
  const list = Array.isArray(j.locks) ? j.locks : []
  locks.items = list
  locks.count = j.count != null ? j.count : list.length
  locks.truncated = !!j.truncated
  locks.backend = txt(j.backend)
  locks.stat = '锁/等待 ' + locks.count + ' 条' + (locks.truncated ? ' · 列表更长（truncated）' : '')
  locks.bodyLoading = false
}

async function workSlow(conn, stale) {
  slow.error = ''
  slow.bodyLoading = true
  slow.stat = '加载中…'
  const limit = readLimit(slow.limit, 20, 1, 200)
  slow.limit = String(limit)
  const c = await ensureOpen(conn)
  if (stale()) return
  const t0 = Date.now()
  const j = await fetchSlowQueries(c, limit)
  if (stale()) return
  const ms = Date.now() - t0
  if (!(j && j.ok === true)) throw new Error(rawErr(j, '读取慢查询失败'))
  const arr = Array.isArray(j.statements) ? j.statements : []
  slow.statements = arr
  slow.elapsed = ms
  slow.stat = 'Top ' + arr.length + ' 条 · 后端 ' + ms + 'ms'
  slow.bodyLoading = false
}

const WORKERS = {
  overview: workOverview,
  proc: workProc,
  vars: workVars,
  status: workStatus,
  locks: workLocks,
  slow: workSlow
}

async function runTabLoad(tab, force) {
  const st = tabStates[tab]
  if (!st || !WORKERS[tab]) return
  if (st.loading && !force) return
  const mySeq = ++st.seq
  const myConnId = selectedConnId.value
  st.loading = true
  st.loaded = false
  const stale = () => isStale(st, mySeq, myConnId)
  const conn = findConn(myConnId)
  if (!conn) {
    clearTabData(tab)
    st.error = '连接不存在或已断开'
    st.stat = ''
    st.bodyLoading = false
    st.loading = false
    st.loaded = true
    st.connId = myConnId
    return
  }
  beginBusy()
  try {
    await WORKERS[tab](conn, stale)
    if (!stale()) {
      st.loading = false
      st.loaded = true
      st.connId = myConnId
    }
  } catch (e) {
    if (!stale()) {
      clearTabData(tab)
      st.error = fmtErr(e)
      st.stat = ''
      st.bodyLoading = false
      st.loading = false
      st.loaded = true
      st.connId = myConnId
    }
  } finally {
    endBusy()
  }
}

function activateTab(tab) {
  if (!TABS.includes(tab)) return
  activeTab.value = tab
  const st = tabStates[tab]
  if (!st.loaded || st.connId !== selectedConnId.value) runTabLoad(tab, false)
}

function onRefresh() {
  runTabLoad(activeTab.value, true)
}

function resetTabFlags() {
  for (const k of TABS) {
    const st = tabStates[k]
    st.seq++
    st.loading = false
    st.loaded = false
    st.connId = null
  }
}

/* ---------- 进程列表：结束会话 ---------- */
function isProcKilled(p) {
  return !!proc.killed[txt(p && p.id)]
}

async function askKill(p) {
  p = p || {}
  const id = txt(p.id)
  const user = txt(p.user)
  const host = txt(p.host)
  const yes = await askConfirm({
    action: '结束会话',
    title: '结束会话',
    target: 'id=' + id + ' · ' + (user || '—') + '@' + (host || '—'),
    message: '将向服务器发送 KILL 请求结束会话 ' + id + '（' + (user || '—') + '@' + (host || '—') + '），该会话上正在执行的语句会被中断。',
    okText: '确认结束',
    danger: true
  })
  if (!yes || !alive) return
  await execKill(id)
}

async function execKill(id) {
  const conn = findConn(selectedConnId.value)
  if (!conn) { toast('连接不存在', 'i-x'); return }
  const myConnId = selectedConnId.value
  proc.killingId = id
  proc.error = ''
  beginBusy()
  try {
    const c = await ensureOpen(conn)
    if (!alive) return
    const j = await killProcess(c, id)
    if (myConnId !== selectedConnId.value) return
    if (!(j && j.ok === true)) {
      const msg = rawErr(j, '结束进程失败')
      toast(msg, 'i-x')
      proc.error = msg
      return
    }
    toast('已结束会话 ' + id)
    proc.killed = { ...proc.killed, [id]: true }
  } catch (e) {
    if (myConnId !== selectedConnId.value || !alive) return
    const msg = fmtErr(e)
    toast(msg, 'i-x')
    proc.error = msg
  } finally {
    endBusy()
    if (proc.killingId === id) proc.killingId = ''
  }
}

/* ---------- 服务器变量：筛选与修改 ---------- */
function focusVarInput() {
  nextTick(() => {
    if (!alive || !rootEl.value) return
    const inp = rootEl.value.querySelector('#moVarEditInput')
    if (inp) {
      try { inp.focus(); inp.select() } catch (e) {}
    }
  })
}

function startEditVar(i) {
  if (!vars.items[i]) return
  vars.editing = i
  vars.rowErr = ''
  vars.draft = txt(vars.items[i].value)
  vars.error = ''
  focusVarInput()
}

function cancelEditVar() {
  vars.editing = -1
  vars.rowErr = ''
  vars.draft = null
  vars.error = ''
}

async function saveVar(i) {
  const it = vars.items[i]
  if (!it) return
  const newVal = vars.draft != null ? String(vars.draft) : txt(it.value)
  const name = txt(it.name)
  const conn = findConn(selectedConnId.value)
  if (!conn) { vars.error = '连接不存在'; toast('连接不存在', 'i-x'); return }
  const myConnId = selectedConnId.value
  if (vars.saving) return
  vars.saving = true
  vars.error = ''
  vars.rowErr = ''
  beginBusy()
  try {
    const c = await ensureOpen(conn)
    if (!alive) return
    const j = await setVariable(c, name, newVal)
    if (myConnId !== selectedConnId.value) return
    if (!(j && j.ok === true)) {
      const msg = rawErr(j, '修改变量失败')
      vars.rowErr = msg
      vars.draft = newVal
      vars.error = msg
      return
    }
    const saved = (j.value != null ? txt(j.value) : newVal)
    it.value = saved
    if (j.name != null && txt(j.name) !== '') it.name = txt(j.name)
    vars.editing = -1
    vars.rowErr = ''
    vars.draft = null
    vars.note = j.sql ? ('SQL: ' + txt(j.sql)) : ''
    toast('已修改 ' + name + ' = ' + saved)
  } catch (e) {
    if (myConnId !== selectedConnId.value || !alive) return
    const msg = fmtErr(e)
    vars.rowErr = msg
    vars.draft = newVal
    vars.error = msg
  } finally {
    if (alive) vars.saving = false
    endBusy()
  }
}

/* ---------- 状态：复制 ---------- */
async function copyPlain(text) {
  try {
    if (navigator.clipboard && navigator.clipboard.writeText) {
      await navigator.clipboard.writeText(text)
      toast('已复制到剪贴板')
      return
    }
  } catch (e) {}
  try {
    const ta = document.createElement('textarea')
    ta.value = text
    ta.style.position = 'fixed'
    ta.style.opacity = '0'
    document.body.appendChild(ta)
    ta.focus()
    ta.select()
    const ok = document.execCommand('copy')
    ta.remove()
    toast(ok ? '已复制到剪贴板' : '已复制')
  } catch (e2) {
    toast('复制失败', 'i-x')
  }
}

function copyStatus(it) {
  if (!it) return
  copyPlain(txt(it.name) + ' = ' + txt(it.value))
}

/* ---------- 筛选输入防抖 ---------- */
let varTimer = null
let statTimer = null

function onVarQueryInput() {
  if (varTimer) clearTimeout(varTimer)
  vars.loaded = false
  varTimer = setTimeout(() => {
    varTimer = null
    if (!alive) return
    if (activeTab.value !== 'vars') return
    runTabLoad('vars', true)
  }, 220)
}

function onStatQueryInput() {
  if (statTimer) clearTimeout(statTimer)
  status.loaded = false
  statTimer = setTimeout(() => {
    statTimer = null
    if (!alive) return
    if (activeTab.value !== 'status') return
    runTabLoad('status', true)
  }, 220)
}

/* ---------- 连接切换 ---------- */
function onConnChange(e) {
  const id = e && e.target ? e.target.value : e
  if (!findConn(id)) return
  selectedConnId.value = id
  if (varTimer) { clearTimeout(varTimer); varTimer = null }
  if (statTimer) { clearTimeout(statTimer); statTimer = null }
  resetTabFlags()
  runTabLoad(activeTab.value, true)
}

/* ---------- 计算视图数据 ---------- */
const recentSamples = computed(() => (overview.samples || []).slice(-20))
const qpsChart = computed(() => {
  const s = qpsSeries(overview.samples || [])
  return { values: s.values, name: s.name, points: sparkPoints(s.values, 90) }
})
const procShown = computed(() => (proc.items || []).slice(0, 200))
const varsShown = computed(() => (vars.items || []).slice(0, 200))
const statusShown = computed(() => (status.items || []).slice(0, 200))
const locksShown = computed(() => (locks.items || []).slice(0, 200))
const slowShown = computed(() => (slow.statements || []).slice(0, 200))
const slowHasMax = computed(() => slowShown.value.some(s => s && s.max_ms != null))
const slowHasRows = computed(() => slowShown.value.some(s => s && s.rows_sent != null))

const historySummaryText = computed(() => {
  const total = (overview.samples || []).length
  const recent = recentSamples.value.length
  return '共 ' + total + ' 条采样' +
    (total > recent ? ' · 显示最近 ' + recent + ' 条' : '') +
    ' · 后端 ' + (overview.historyBackend || '—')
})

const errBoxStyle = {
  color: 'var(--danger)',
  fontSize: '12px',
  whiteSpace: 'pre-wrap',
  marginBottom: '8px'
}

/* ---------- 二次确认弹窗（与参考页 uvConfirm 相同结构） ---------- */
const confirmState = reactive({
  open: false,
  title: '',
  action: '',
  target: '',
  message: '',
  detail: '',
  okText: '',
  danger: true,
  ack: false,
  resolve: null
})

function askConfirm(opts = {}) {
  return new Promise(resolve => {
    if (confirmState.resolve) {
      const old = confirmState.resolve
      confirmState.resolve = null
      old(false)
    }
    confirmState.open = true
    confirmState.title = opts.title || ('确认' + (opts.action || '执行') + '？')
    confirmState.action = opts.action || ''
    confirmState.target = opts.target || ''
    confirmState.message = opts.message || '该操作属于敏感数据库操作，执行后可能无法撤销，请确认后继续。'
    confirmState.detail = opts.detail || ''
    confirmState.okText = opts.okText || '确认执行'
    confirmState.danger = opts.danger !== false
    confirmState.ack = false
    confirmState.resolve = resolve
    nextTick(() => {
      try {
        const ack = document.getElementById('cfAck')
        if (ack) ack.focus()
      } catch (e) {}
    })
  })
}

function closeConfirm(yes) {
  const res = confirmState.resolve
  confirmState.resolve = null
  confirmState.open = false
  if (res) res(!!yes)
}

function onKey(e) {
  if (e.key === 'Escape' && confirmState.open) {
    e.preventDefault()
    closeConfirm(false)
  }
}

/* ---------- 监听与生命周期 ---------- */
watch(conns, (list) => {
  if (!list.length) {
    selectedConnId.value = ''
    resetTabFlags()
    return
  }
  if (!list.some(c => c.id === selectedConnId.value)) {
    selectedConnId.value = preferredConnId()
    resetTabFlags()
    runTabLoad(activeTab.value, true)
  }
})

watch(() => props.conn && props.conn.id, (id) => {
  if (id && conns.value.some(c => c.id === id) && id !== selectedConnId.value) {
    selectedConnId.value = id
    if (varTimer) { clearTimeout(varTimer); varTimer = null }
    if (statTimer) { clearTimeout(statTimer); statTimer = null }
    resetTabFlags()
    runTabLoad(activeTab.value, true)
  }
})

onMounted(() => {
  window.addEventListener('keydown', onKey, true)
  if (conns.value.length) runTabLoad('overview', false)
})

onBeforeUnmount(() => {
  alive = false
  window.removeEventListener('keydown', onKey, true)
  if (varTimer) { clearTimeout(varTimer); varTimer = null }
  if (statTimer) { clearTimeout(statTimer); statTimer = null }
  if (confirmState.resolve) {
    const res = confirmState.resolve
    confirmState.resolve = null
    confirmState.open = false
    res(false)
  }
})
</script>

<template>
  <div ref="rootEl" class="pane active" :data-tab="tab && tab.id" role="tabpanel">
    <div class="pane-body">
      <div v-if="!conns.length" class="muted">没有可用连接</div>
      <template v-else>
        <div class="card">
          <div class="card-h">
            <svg class="ic" aria-hidden="true"><use href="#i-flask"/></svg>服务器监控
            <span class="muted">GET /api/admin/monitor|history|processes|variables|status|locks|slow_queries · POST /api/admin/kill_process|set_variable</span>
            <span class="spacer"></span>
            <select id="moRealConn" class="inp" style="min-width:200px;max-width:280px" :value="selectedConnId" @change="onConnChange">
              <option v-for="c in conns" :key="c.id" :value="c.id">{{ connOption(c) }}</option>
            </select>
            <button type="button" class="btn ghost" id="moRealRefresh" :disabled="pending > 0" @click="onRefresh">
              <svg class="ic" aria-hidden="true"><use href="#i-refresh"/></svg>刷新
            </button>
          </div>
          <div class="card-b" style="padding-top:8px;padding-bottom:8px">
            <div class="muted" style="font-size:12px">真实数据来自后端 /api/admin/* · 不支持的后端如实显示后端错误</div>
          </div>
        </div>

        <div style="display:flex;gap:6px;flex-wrap:wrap;margin:12px 0 10px">
          <button
            v-for="tb in TAB_DEFS"
            :key="tb.k"
            type="button"
            class="tb-btn"
            :class="{ on: activeTab === tb.k }"
            :data-mo-tab="tb.k"
            @click="activateTab(tb.k)"
          >{{ tb.label }}</button>
        </div>

        <!-- 概览 -->
        <div class="mo-real-sec" data-mo-sec="overview" v-show="activeTab === 'overview'">
          <div id="moOvErr" class="mono" :style="errBoxStyle" v-show="overview.error">{{ overview.error }}</div>
          <div id="moOvStat" class="muted" style="font-size:12px;margin-bottom:8px">{{ overview.stat }}</div>
          <div id="moOvBody">
            <div v-if="overview.bodyLoading" class="muted" style="font-size:12px">加载中…</div>
            <template v-else-if="overview.hasMetrics">
              <div v-if="overview.metrics.slice(0, 6).length" class="kpis">
                <div v-for="(m, idx) in overview.metrics.slice(0, 6)" :key="idx" class="kpi">
                  <div class="v">{{ txt(m && m.value) === '' ? '—' : txt(m && m.value) }}</div>
                  <div class="l">{{ metricLabel(m && m.name) }}</div>
                </div>
              </div>
              <div class="card" style="margin-top:12px">
                <div class="card-h">
                  <svg class="ic" aria-hidden="true"><use href="#i-tb"/></svg>全部指标
                  <span class="muted">{{ overview.metrics.length }} 项 · 后端 {{ overview.backend || '—' }}</span>
                </div>
                <div class="card-b">
                  <template v-if="overview.metrics.length">
                    <div style="overflow-x:auto">
                      <table class="mini">
                        <thead><tr><th>指标名</th><th>值</th></tr></thead>
                        <tbody>
                          <tr v-for="(m, idx) in overview.metrics.slice(0, 200)" :key="idx">
                            <td class="mono">{{ txt(m && m.name) }}</td>
                            <td class="mono">{{ txt(m && m.value) }}</td>
                          </tr>
                        </tbody>
                      </table>
                    </div>
                    <div v-if="overview.metrics.length > 200" class="muted" style="font-size:11px;margin-top:6px">仅显示前 200 项（共 {{ overview.metrics.length }} 项）</div>
                  </template>
                  <div v-else class="empty" style="padding:16px">无监控指标</div>
                </div>
              </div>
              <div class="card" style="margin-top:12px">
                <div class="card-h">
                  <svg class="ic" aria-hidden="true"><use href="#i-hist"/></svg>QPS 历史采样
                  <span class="muted">GET /api/admin/monitor/history</span>
                </div>
                <div class="card-b">
                  <div id="moOvHistOut">
                    <div v-if="overview.historyLoading" class="muted" style="font-size:12px">加载中…</div>
                    <div v-else-if="overview.historyErrorMsg" class="mono" style="color:var(--danger);font-size:12px;white-space:pre-wrap">{{ overview.historyErrorMsg }}</div>
                    <template v-else>
                      <div v-if="!overview.samples.length" class="empty" style="padding:16px">暂无历史采样，点击「刷新」采集一次</div>
                      <template v-else>
                        <div class="muted" style="font-size:12px;margin-bottom:6px">{{ historySummaryText }}</div>
                        <div v-if="qpsChart.values.length >= 2" style="margin-bottom:8px">
                          <svg viewBox="0 0 240 90" style="width:100%;height:90px" aria-label="QPS 历史采样图表">
                            <polyline fill="none" stroke="#4ce3d0" stroke-width="2" :points="qpsChart.points"/>
                          </svg>
                          <div class="muted" style="font-size:11px;margin-top:4px">最近 {{ qpsChart.values.length }} 次采样 · {{ qpsChart.name }} 趋势</div>
                        </div>
                        <div style="overflow-x:auto">
                          <table class="mini">
                            <thead><tr><th>时间</th><th>指标摘要</th></tr></thead>
                            <tbody>
                              <tr v-for="(s, idx) in recentSamples" :key="idx">
                                <td class="mono" :title="fmtTime(s && s.ts_ms)">{{ fmtHms(s && s.ts_ms) }}</td>
                                <td class="mono" style="max-width:520px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap" :title="historySummary(s)">{{ historySummary(s) || '—' }}</td>
                              </tr>
                            </tbody>
                          </table>
                        </div>
                      </template>
                    </template>
                  </div>
                </div>
              </div>
            </template>
          </div>
        </div>

        <!-- 进程列表 -->
        <div class="mo-real-sec" data-mo-sec="proc" v-show="activeTab === 'proc'">
          <div class="card">
            <div class="card-h">
              <svg class="ic" aria-hidden="true"><use href="#i-proc"/></svg>进程列表
              <span class="muted">GET /api/admin/processes · POST /api/admin/kill_process</span>
            </div>
            <div class="card-b">
              <div style="display:flex;gap:8px;align-items:center;flex-wrap:wrap;margin-bottom:8px">
                <label class="field" style="flex-direction:row;align-items:center;gap:6px">limit
                  <input class="inp" id="moProcLimit" type="number" min="1" max="2000" value="200" style="width:96px" v-model="proc.limit">
                </label>
                <button type="button" class="btn ghost" id="moProcLoad" @click="runTabLoad('proc', true)">
                  <svg class="ic" aria-hidden="true"><use href="#i-play"/></svg>查询
                </button>
                <span id="moProcStat" class="muted" style="font-size:12px">{{ proc.stat }}</span>
              </div>
              <div id="moProcErr" class="mono" :style="errBoxStyle" v-show="proc.error">{{ proc.error }}</div>
              <div id="moProcBody">
                <div v-if="proc.bodyLoading" class="muted" style="font-size:12px">加载中…</div>
                <template v-else-if="!proc.error || proc.items.length">
                  <div v-if="!proc.items.length" class="empty" style="padding:18px">当前没有会话</div>
                  <div v-else style="overflow-x:auto">
                    <table class="mini">
                      <thead>
                        <tr><th>id</th><th>user</th><th>host</th><th>database</th><th>command</th><th>time(s)</th><th>sql</th><th></th></tr>
                      </thead>
                      <tbody>
                        <tr v-for="(p, idx) in procShown" :key="txt(p && p.id) + ':' + idx" :style="isProcKilled(p) ? { opacity: 0.55 } : null">
                          <td class="mono">{{ txt(p && p.id) || '—' }}</td>
                          <td class="mono">{{ txt(p && p.user) || '—' }}</td>
                          <td class="mono dim">{{ txt(p && p.host) || '—' }}</td>
                          <td class="mono">{{ txt(p && p.database) || '—' }}</td>
                          <td>
                            <span v-if="txt(p && p.command)" class="badge" :class="/^query$/i.test(txt(p && p.command)) ? 'y' : 'n'">{{ txt(p && p.command) }}</span>
                            <template v-else>—</template>
                          </td>
                          <td class="mono">{{ txt(p && p.time_sec) === '' ? '—' : txt(p && p.time_sec) }}</td>
                          <td class="mono" style="max-width:260px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap" :title="txt(p && p.sql)">{{ txt(p && p.sql) || '—' }}</td>
                          <td class="right">
                            <template v-if="p && p.is_self">
                              <span class="muted" style="font-size:11px">自己的连接</span>
                            </template>
                            <template v-else-if="isProcKilled(p)">
                              <span class="muted" style="font-size:11px">已结束</span>
                            </template>
                            <template v-else>
                              <button
                                type="button"
                                class="btn ghost"
                                :data-mo-kill="txt(p && p.id)"
                                :disabled="proc.killingId === txt(p && p.id)"
                                @click="askKill(p)"
                              >{{ proc.killingId === txt(p && p.id) ? '结束中…' : '结束进程' }}</button>
                            </template>
                          </td>
                        </tr>
                      </tbody>
                    </table>
                  </div>
                </template>
              </div>
            </div>
          </div>
        </div>

        <!-- 服务器变量 -->
        <div class="mo-real-sec" data-mo-sec="vars" v-show="activeTab === 'vars'">
          <div class="card">
            <div class="card-h">
              <svg class="ic" aria-hidden="true"><use href="#i-edit"/></svg>服务器变量
              <span class="muted">GET /api/admin/variables · POST /api/admin/set_variable</span>
            </div>
            <div class="card-b">
              <div style="display:flex;gap:8px;align-items:center;flex-wrap:wrap;margin-bottom:8px">
                <input class="inp" id="moVarQ" v-model="vars.q" placeholder="过滤变量名（输入 220ms 后查询后端）" style="flex:1;min-width:220px;max-width:360px" @input="onVarQueryInput">
                <span id="moVarStat" class="muted" style="font-size:12px">{{ vars.stat }}</span>
              </div>
              <div id="moVarErr" class="mono" :style="errBoxStyle" v-show="vars.error">{{ vars.error }}</div>
              <div id="moVarBody">
                <div v-if="vars.bodyLoading" class="muted" style="font-size:12px">加载中…</div>
                <template v-else-if="!vars.error || vars.items.length">
                  <div v-if="!vars.items.length" class="empty" style="padding:18px">没有匹配的变量</div>
                  <div v-else style="overflow-x:auto">
                    <table class="mini">
                      <thead><tr><th>变量名</th><th>值</th><th>作用域</th><th></th></tr></thead>
                      <tbody>
                        <template v-for="(it, idx) in varsShown" :key="idx">
                          <tr v-if="vars.editing === idx" :data-var-idx="idx">
                            <td class="mono">{{ txt(it && it.name) }}</td>
                            <td><input class="inp mono" id="moVarEditInput" v-model="vars.draft" style="width:100%;min-width:160px"></td>
                            <td class="mono dim">{{ txt(it && it.scope) || '—' }}</td>
                            <td class="right" style="white-space:nowrap">
                              <button type="button" class="btn ghost" :disabled="vars.saving" @click="saveVar(idx)">{{ vars.saving ? '保存中…' : '保存' }}</button>
                              <button type="button" class="btn ghost" @click="cancelEditVar">取消</button>
                            </td>
                          </tr>
                          <template v-if="vars.editing === idx && vars.rowErr">
                            <tr><td colspan="4" class="mono" style="color:var(--danger);font-size:11px;white-space:pre-wrap">{{ vars.rowErr }}</td></tr>
                          </template>
                          <tr v-if="vars.editing !== idx">
                            <td class="mono">{{ txt(it && it.name) }}</td>
                            <td class="mono" style="max-width:220px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap" :title="txt(it && it.value)">{{ txt(it && it.value) }}</td>
                            <td class="mono dim">{{ txt(it && it.scope) || '—' }}</td>
                            <td class="right"><button type="button" class="btn ghost" @click="startEditVar(idx)">修改</button></td>
                          </tr>
                        </template>
                      </tbody>
                    </table>
                  </div>
                </template>
              </div>
              <div id="moVarNote" class="muted mono" style="font-size:11px;margin-top:6px">{{ vars.note }}</div>
            </div>
          </div>
        </div>

        <!-- 状态 -->
        <div class="mo-real-sec" data-mo-sec="status" v-show="activeTab === 'status'">
          <div class="card">
            <div class="card-h">
              <svg class="ic" aria-hidden="true"><use href="#i-proc"/></svg>服务器状态
              <span class="muted">GET /api/admin/status</span>
            </div>
            <div class="card-b">
              <div style="display:flex;gap:8px;align-items:center;flex-wrap:wrap;margin-bottom:8px">
                <input class="inp" id="moStatQ" v-model="status.q" placeholder="过滤状态名（输入 220ms 后查询后端）" style="flex:1;min-width:220px;max-width:360px" @input="onStatQueryInput">
                <span id="moStatStat" class="muted" style="font-size:12px">{{ status.stat }}</span>
              </div>
              <div id="moStatErr" class="mono" :style="errBoxStyle" v-show="status.error">{{ status.error }}</div>
              <div id="moStatBody">
                <div v-if="status.bodyLoading" class="muted" style="font-size:12px">加载中…</div>
                <template v-else-if="!status.error || status.items.length">
                  <div v-if="!status.items.length" class="empty" style="padding:18px">没有匹配的状态</div>
                  <div v-else style="overflow-x:auto">
                    <table class="mini">
                      <thead><tr><th>状态名</th><th>值</th><th></th></tr></thead>
                      <tbody>
                        <tr v-for="(it, idx) in statusShown" :key="txt(it && it.name) + ':' + idx">
                          <td class="mono">{{ txt(it && it.name) }}</td>
                          <td class="mono" style="max-width:260px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap" :title="txt(it && it.value)">{{ txt(it && it.value) }}</td>
                          <td class="right"><button type="button" class="btn ghost" :data-stat-copy="idx" @click="copyStatus(it)">复制</button></td>
                        </tr>
                      </tbody>
                    </table>
                  </div>
                </template>
              </div>
            </div>
          </div>
        </div>

        <!-- 锁等待 -->
        <div class="mo-real-sec" data-mo-sec="locks" v-show="activeTab === 'locks'">
          <div class="card">
            <div class="card-h">
              <svg class="ic" aria-hidden="true"><use href="#i-key"/></svg>锁等待
              <span class="muted">GET /api/admin/locks</span>
            </div>
            <div class="card-b">
              <div style="display:flex;gap:8px;align-items:center;flex-wrap:wrap;margin-bottom:8px">
                <label class="field" style="flex-direction:row;align-items:center;gap:6px">limit
                  <input class="inp" id="moLockLimit" type="number" min="1" max="2000" value="200" style="width:96px" v-model="locks.limit">
                </label>
                <button type="button" class="btn ghost" id="moLockLoad" @click="runTabLoad('locks', true)">
                  <svg class="ic" aria-hidden="true"><use href="#i-play"/></svg>查询
                </button>
                <span id="moLockStat" class="muted" style="font-size:12px">{{ locks.stat }}</span>
              </div>
              <div id="moLockErr" class="mono" :style="errBoxStyle" v-show="locks.error">{{ locks.error }}</div>
              <div id="moLockBody">
                <div v-if="locks.bodyLoading" class="muted" style="font-size:12px">加载中…</div>
                <template v-else-if="!locks.error || locks.items.length">
                  <div v-if="!locks.items.length" class="empty" style="padding:18px">当前没有锁 / 等待记录（{{ locks.backend || '—' }}）</div>
                  <div v-else style="overflow-x:auto">
                    <table class="mini">
                      <thead>
                        <tr>
                          <th>pid</th><th>user</th><th>database</th><th>relation</th><th>lock_type</th><th>mode</th><th>status</th><th>granted</th><th>blocking_pid</th><th>duration_ms</th><th>query</th>
                        </tr>
                      </thead>
                      <tbody>
                        <tr v-for="(l, idx) in locksShown" :key="idx">
                          <td class="mono">{{ dash(l && l.pid) }}</td>
                          <td class="mono">{{ dash(l && l.user) }}</td>
                          <td class="mono">{{ dash(l && l.database) }}</td>
                          <td class="mono">{{ dash(l && l.relation) }}</td>
                          <td class="mono">{{ dash(l && l.lock_type) }}</td>
                          <td class="mono">{{ dash(l && l.mode) }}</td>
                          <td>{{ dash(l && l.status) }}</td>
                          <td>
                            <span class="badge" :class="l && l.granted ? 'g' : 'r'">{{ l && l.granted ? '已授予' : '等待中' }}</span>
                          </td>
                          <td class="mono">{{ dash(l && l.blocking_pid) }}</td>
                          <td class="mono">{{ dash(l && l.duration_ms) }}</td>
                          <td class="mono" style="max-width:260px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap" :title="txt(l && l.query)">{{ txt(l && l.query) || '—' }}</td>
                        </tr>
                      </tbody>
                    </table>
                  </div>
                </template>
              </div>
            </div>
          </div>
        </div>

        <!-- 慢查询 -->
        <div class="mo-real-sec" data-mo-sec="slow" v-show="activeTab === 'slow'">
          <div class="card">
            <div class="card-h">
              <svg class="ic" aria-hidden="true"><use href="#i-hist"/></svg>慢查询 Top-N
              <span class="muted">GET /api/admin/slow_queries</span>
            </div>
            <div class="card-b">
              <div style="display:flex;gap:8px;align-items:center;flex-wrap:wrap;margin-bottom:8px">
                <label class="field" style="flex-direction:row;align-items:center;gap:6px">limit
                  <input class="inp" id="moSlowLimit" type="number" min="1" max="200" value="20" style="width:96px" v-model="slow.limit">
                </label>
                <button type="button" class="btn ghost" id="moSlowLoad" @click="runTabLoad('slow', true)">
                  <svg class="ic" aria-hidden="true"><use href="#i-play"/></svg>查询
                </button>
                <span id="moSlowStat" class="muted" style="font-size:12px">{{ slow.stat }}</span>
              </div>
              <div id="moSlowErr" class="mono" :style="errBoxStyle" v-show="slow.error">{{ slow.error }}</div>
              <div id="moSlowBody">
                <div v-if="slow.bodyLoading" class="muted" style="font-size:12px">加载中…</div>
                <template v-else-if="!slow.error || slow.statements.length">
                  <div v-if="!slow.statements.length" class="empty" style="padding:18px">暂无慢查询数据</div>
                  <div v-else style="overflow-x:auto">
                    <table class="mini">
                      <thead>
                        <tr>
                          <th>#</th><th>calls</th><th>mean_ms</th><th>total_ms</th>
                          <th v-if="slowHasMax">max_ms</th>
                          <th v-if="slowHasRows">rows_sent</th>
                          <th>query_sample</th><th>digest</th>
                        </tr>
                      </thead>
                      <tbody>
                        <tr v-for="(s, idx) in slowShown" :key="idx">
                          <td class="mono">{{ idx + 1 }}</td>
                          <td class="mono">{{ dash(s && s.calls) }}</td>
                          <td class="mono">{{ dash(s && s.mean_ms) }}</td>
                          <td class="mono">{{ dash(s && s.total_ms) }}</td>
                          <td v-if="slowHasMax" class="mono">{{ dash(s && s.max_ms) }}</td>
                          <td v-if="slowHasRows" class="mono">{{ dash(s && s.rows_sent) }}</td>
                          <td class="mono" style="max-width:360px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap" :title="txt(s && s.query_sample)">{{ txt(s && s.query_sample) || '—' }}</td>
                          <td class="mono" :title="txt(s && s.digest)">{{ txt(s && s.digest) ? (txt(s.digest).length > 12 ? txt(s.digest).slice(0, 12) : txt(s.digest)) : '—' }}</td>
                        </tr>
                      </tbody>
                    </table>
                  </div>
                </template>
              </div>
            </div>
          </div>
        </div>

        <!-- 二次确认弹窗 -->
        <div v-if="confirmState.open" class="modal-backdrop" id="confirmModal" style="z-index:260" @click.self="closeConfirm(false)">
          <div class="modal" style="width:450px" role="alertdialog" aria-modal="true" :aria-label="confirmState.title">
            <div class="modal-h">
              <span class="cf-ico" :class="confirmState.danger ? 'danger' : 'warn'">
                <svg class="ic" aria-hidden="true"><use :href="confirmState.danger ? '#i-tr' : '#i-plan'"/></svg>
              </span>
              <span>{{ confirmState.title }}</span>
              <span class="spacer"></span>
              <button type="button" class="icon-btn" id="cfX" title="关闭" @click="closeConfirm(false)">
                <svg class="ic" aria-hidden="true"><use href="#i-x"/></svg>
              </button>
            </div>
            <div class="modal-b">
              <div v-if="confirmState.target" class="cf-target">{{ confirmState.target }}</div>
              <div class="cf-msg">{{ confirmState.message }}</div>
              <div v-if="confirmState.detail" class="cf-detail mono">{{ confirmState.detail }}</div>
              <label class="cf-ack">
                <input type="checkbox" id="cfAck" v-model="confirmState.ack">
                我已确认要对以上对象执行「{{ confirmState.action }}」，并了解其影响
              </label>
            </div>
            <div class="modal-f">
              <button type="button" class="btn ghost" id="cfCancel" @click="closeConfirm(false)">取消</button>
              <span class="spacer"></span>
              <button type="button" class="btn danger" id="cfOk" :disabled="!confirmState.ack" @click="closeConfirm(true)">
                <svg class="ic" aria-hidden="true"><use href="#i-check"/></svg><span>{{ confirmState.okText }}</span>
              </button>
            </div>
          </div>
        </div>
      </template>
    </div>
  </div>
</template>
