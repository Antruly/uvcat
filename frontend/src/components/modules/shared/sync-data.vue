<script setup>
import { reactive, computed, watch, nextTick, onBeforeUnmount } from 'vue'
import { S, ensureOpen, toast } from '../../../store'
import DbIcon from '../../DbIcon.vue'
import {
  txt, engineOf, isSqlConn, connLabel, schemaNames,
  fmtErr, rawErr, fetchSchemas, fetchTables, syncData
} from './sync-data/syncApi'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

let alive = true
let inited = false
let seqSrc = 0
let seqTgt = 0
let tblTimer = null

function mark(name, info) {
  try { window.__uvLastSync = { kind: name, ok: true, info: info || null, at: Date.now() } } catch (e) {}
}

/* ---------- 连接（仅 SQL 连接） ---------- */
const conns = computed(() => {
  const base = (S.connections || []).filter(c => c && c.id && isSqlConn(c))
  if (props.conn && props.conn.id && isSqlConn(props.conn) && !base.some(c => c.id === props.conn.id)) {
    return base.concat([props.conn])
  }
  return base
})
function findConn(id, list) {
  if (!id) return null
  const arr = list || conns.value
  for (let i = 0; i < arr.length; i++) if (arr[i] && arr[i].id === id) return arr[i]
  return null
}

/* ---------- 元数据缓存 ---------- */
const cache = reactive({
  schemas: {}, schemaErr: {}, schemaLoading: {},
  tables: {}, tablesErr: {}, tablesLoaded: {}
})
const connCid = {}
const schemaPromises = new Map()
const tablePromises = new Map()

/* ---------- 状态 ---------- */
const st = reactive({
  src: '', srcDb: '', tgt: '', tgtDb: '',
  selected: {}, selectedKey: '', tblFilter: '', tblFilterInput: '', tblShow: 100,
  conflict: 'update', includeDeletes: false, autoMap: true,
  maxRows: 100000, commitBatch: 500, where: '',
  diffBusy: false, applyBusy: false, errorMsg: '',
  plan: null, planStale: false, applied: null,
  sourceLoadErr: '', tgtLoadErr: ''
})

/* ---------- 确认弹窗 ---------- */
const confirmState = reactive({
  open: false, action: '', title: '', target: '', message: '',
  okText: '确认执行', danger: true, ack: false, resolve: null
})
function showConfirm(opts) {
  opts = opts || {}
  return new Promise(resolve => {
    if (confirmState.resolve) { const old = confirmState.resolve; confirmState.resolve = null; old(false) }
    confirmState.open = true
    confirmState.title = opts.title || ('确认' + (opts.action || '执行') + '？')
    confirmState.action = opts.action || ''
    confirmState.target = opts.target || ''
    confirmState.message = opts.message || '该操作会写入目标数据库，请确认后继续。'
    confirmState.okText = opts.okText || '确认执行'
    confirmState.danger = opts.danger !== false
    confirmState.ack = false
    confirmState.resolve = resolve
    nextTick(() => { try { const el = document.getElementById('sdCfAck'); if (el) el.focus() } catch (e) {} })
  })
}
function closeConfirm(yes) {
  const fn = confirmState.resolve
  confirmState.resolve = null
  confirmState.open = false
  if (fn) fn(!!yes)
}

/* ---------- 派生：连接与库 ---------- */
const srcConn = computed(() => findConn(st.src))
const tgtConn = computed(() => findConn(st.tgt))
const srcSchemas = computed(() => schemaNames(cache.schemas[st.src] || []))
const tgtSchemas = computed(() => schemaNames(cache.schemas[st.tgt] || []))

const srcDbOptions = computed(() => {
  if (!st.src) return [{ value: '', label: '—' }]
  if (cache.schemaLoading[st.src]) return [{ value: '', label: '加载中…' }]
  if (!cache.schemas[st.src] && cache.schemaErr[st.src]) return [{ value: '', label: '加载失败' }]
  const names = srcSchemas.value
  if (!names.length) return [{ value: '', label: '—' }]
  return names.map(n => ({ value: n, label: n }))
})
const tgtDbOptions = computed(() => {
  if (!st.tgt) return [{ value: '', label: '—' }]
  if (cache.schemaLoading[st.tgt]) return [{ value: '', label: '加载中…' }]
  if (!cache.schemas[st.tgt] && cache.schemaErr[st.tgt]) return [{ value: '', label: '加载失败' }]
  const names = tgtSchemas.value
  if (!names.length) return [{ value: '', label: '—' }]
  return names.map(n => ({ value: n, label: n }))
})

function loadSchemas(conn) {
  if (!conn) return Promise.reject(new Error('缺少连接'))
  const key = conn.id
  if (cache.schemas[key]) return Promise.resolve(cache.schemas[key])
  if (schemaPromises.has(key)) return schemaPromises.get(key)
  cache.schemaLoading[key] = true
  const pr = (async () => {
    try {
      let cid = ''
      try { cid = txt(await ensureOpen(conn)) }
      catch (e) { const m = fmtErr(e); cache.schemaErr[key] = m; throw new Error(m) }
      if (!cid) { const m = '无法获取连接会话标识'; cache.schemaErr[key] = m; throw new Error(m) }
      connCid[key] = cid
      const j = await fetchSchemas(cid)
      if (j && j.ok === true) {
        const list = Array.isArray(j.schemas) ? j.schemas : []
        cache.schemas[key] = list
        cache.schemaErr[key] = ''
        return list
      }
      const msg = rawErr(j, '加载库列表失败')
      cache.schemaErr[key] = msg
      throw new Error(msg)
    } catch (e) {
      if (!cache.schemaErr[key]) cache.schemaErr[key] = fmtErr(e)
      throw e
    } finally {
      cache.schemaLoading[key] = false
      schemaPromises.delete(key)
    }
  })()
  schemaPromises.set(key, pr)
  return pr
}

function loadTables(conn, schema) {
  if (!conn || !schema) return Promise.resolve([])
  const key = conn.id + '|' + schema
  if (cache.tablesLoaded[key]) return Promise.resolve(cache.tables[key] || [])
  if (tablePromises.has(key)) return tablePromises.get(key)
  const cid = connCid[conn.id]
  if (!cid) return Promise.reject(new Error('连接尚未就绪'))
  const pr = (async () => {
    try {
      const j = await fetchTables(cid, schema)
      if (j && j.ok === true) {
        const list = Array.isArray(j.tables) ? j.tables : []
        cache.tables[key] = list
        cache.tablesLoaded[key] = true
        cache.tablesErr[key] = ''
        return list
      }
      const msg = rawErr(j, '加载表列表失败')
      cache.tablesErr[key] = msg
      throw new Error(msg)
    } catch (e) {
      if (!cache.tablesErr[key]) cache.tablesErr[key] = fmtErr(e)
      throw e
    } finally { tablePromises.delete(key) }
  })()
  tablePromises.set(key, pr)
  return pr
}

async function loadSource(initial) {
  const conn = findConn(st.src)
  if (!conn) { st.sourceLoadErr = ''; return }
  const seq = ++seqSrc
  st.sourceLoadErr = ''
  let list
  try { list = await loadSchemas(conn) }
  catch (e) { if (!alive || seq !== seqSrc) return; st.sourceLoadErr = fmtErr(e); return }
  if (!alive || seq !== seqSrc) return
  const names = schemaNames(list)
  let def = ''
  try {
    if (S.treeCurDb && S.treeCurDb.connId === conn.id && names.indexOf(S.treeCurDb.name) >= 0) def = S.treeCurDb.name
  } catch (e) {}
  if (!def) def = txt(conn.dbname || (conn._saved && conn._saved.database))
  if (names.indexOf(def) < 0) def = names[0] || ''
  if (initial || !st.srcDb || names.indexOf(st.srcDb) < 0) st.srcDb = def
  onSrcDbChange()
}

async function loadTarget(initial) {
  const conn = findConn(st.tgt)
  if (!conn) { st.tgtLoadErr = ''; return }
  const seq = ++seqTgt
  st.tgtLoadErr = ''
  let list
  try { list = await loadSchemas(conn) }
  catch (e) { if (!alive || seq !== seqTgt) return; st.tgtLoadErr = fmtErr(e); return }
  if (!alive || seq !== seqTgt) return
  const names = schemaNames(list)
  let def = ''
  const sc = srcConn.value
  if (sc && sc.id === conn.id && st.srcDb) {
    for (let i = 0; i < names.length; i++) if (names[i] !== st.srcDb) { def = names[i]; break }
  }
  if (!def) def = txt(conn.dbname || (conn._saved && conn._saved.database))
  if (names.indexOf(def) < 0) def = names[0] || ''
  if (initial || !st.tgtDb || names.indexOf(st.tgtDb) < 0) st.tgtDb = def
}

function onSrcDbChange(val) {
  if (val !== undefined) st.srcDb = val || ''
  const conn = findConn(st.src)
  if (!conn) return
  st.sourceLoadErr = ''
  const key = conn.id + '|' + st.srcDb
  if (st.selectedKey !== key) {
    st.selectedKey = key; st.selected = {}; st.tblShow = 100
    st.tblFilter = ''; st.tblFilterInput = ''
    if (tblTimer) { clearTimeout(tblTimer); tblTimer = null }
  }
  markStale()
  if (st.srcDb) loadTables(conn, st.srcDb).catch(() => {})
}
function onSrcChange(val) {
  st.src = val || ''; st.srcDb = ''; st.selected = {}; st.selectedKey = ''
  markStale(); loadSource(true)
}
function onTgtChange(val) {
  st.tgt = val || ''; st.tgtDb = ''; st.tgtLoadErr = ''
  markStale(); loadTarget(true)
}
function onTgtDbChange(val) { st.tgtDb = val || ''; markStale() }
function onSwap() {
  if (!st.src || !st.tgt) return
  const a = st.src, ad = st.srcDb, b = st.tgt, bd = st.tgtDb
  st.src = b; st.srcDb = bd; st.tgt = a; st.tgtDb = ad
  st.selected = {}; st.selectedKey = ''
  st.tblFilter = ''; st.tblFilterInput = ''
  if (tblTimer) { clearTimeout(tblTimer); tblTimer = null }
  markStale(); loadSource(true); loadTarget(true)
}
function initConnections() {
  const list = conns.value
  if (!list.length) {
    st.src = ''; st.srcDb = ''; st.tgt = ''; st.tgtDb = ''
    st.selected = {}; st.selectedKey = ''
    return
  }
  let cur = null
  try { if (S.treeCurDb) cur = findConn(S.treeCurDb.connId, list) } catch (e) {}
  if (!cur && props.conn && props.conn.id) cur = findConn(props.conn.id, list)
  if (!cur && S.curConnId) cur = findConn(S.curConnId, list)
  if (!cur) cur = list[0]
  st.src = cur.id; st.srcDb = ''; st.selected = {}; st.selectedKey = ''
  let tgt = null
  for (let i = 0; i < list.length; i++) {
    if (list[i].id !== st.src && engineOf(list[i]) === engineOf(cur)) { tgt = list[i]; break }
  }
  if (!tgt) for (let j = 0; j < list.length; j++) if (list[j].id !== st.src) { tgt = list[j]; break }
  if (!tgt) tgt = cur
  st.tgt = tgt.id; st.tgtDb = ''
  inited = true
  st.sourceLoadErr = ''; st.tgtLoadErr = ''
  loadSource(true); loadTarget(true)
}

/* ---------- 表选择 ---------- */
const srcTables = computed(() => {
  if (!st.src || !st.srcDb) return []
  return cache.tables[st.src + '|' + st.srcDb] || []
})
const filteredTables = computed(() => {
  const q = String(st.tblFilter || '').trim().toLowerCase()
  const arr = srcTables.value || []
  if (!q) return arr
  return arr.filter(t => txt(t && t.name).toLowerCase().includes(q))
})
const tableShowLimit = computed(() => Math.max(100, Number(st.tblShow) || 100))
const shownTables = computed(() => filteredTables.value.slice(0, tableShowLimit.value))
const srcTablesLoaded = computed(() => {
  const key = st.src + '|' + st.srcDb
  return !!(key && cache.tablesLoaded[key])
})
const tableBoxError = computed(() => {
  const key = st.src + '|' + st.srcDb
  if (st.sourceLoadErr) return st.sourceLoadErr
  if (st.src && st.srcDb && key && cache.tablesErr[key]) return cache.tablesErr[key]
  return ''
})
const selectedTableList = computed(() => Object.keys(st.selected).filter(k => st.selected[k]))
const selectedCount = computed(() => selectedTableList.value.length)
const tblInfo = computed(() => {
  const total = filteredTables.value.length
  if (selectedCount.value) return '已选 ' + selectedCount.value + ' 张表' + (total ? '（筛选出 ' + total + ' 张）' : '')
  return '未勾选（默认比较整库 ' + total + ' 张表）'
})
function onTblQInput() {
  if (tblTimer) clearTimeout(tblTimer)
  const v = st.tblFilterInput
  tblTimer = setTimeout(() => { tblTimer = null; if (st) { st.tblFilter = v; st.tblShow = 100 } }, 200)
}
function onTableCheck(name, checked) { st.selected[name] = !!checked; markStale() }
function onTableMore() { st.tblShow = (st.tblShow || 100) + 100 }
function selectAllTables() {
  if (!st.srcDb) return
  const lim = st.tblShow || 100
  filteredTables.value.filter((x, i) => i < lim).forEach(x => { const nm = txt(x && x.name); if (nm) st.selected[nm] = true })
  markStale()
}
function clearSelected() { st.selected = {}; markStale() }

/* ---------- 选项与差异 ---------- */
function setErr(msg) { st.errorMsg = msg ? String(msg) : '' }
function markStale() { if (st.plan) st.planStale = true }
function readOpts() {
  return {
    conflict: st.conflict === 'delete_insert' ? 'delete_insert' : 'update',
    includeDeletes: !!st.includeDeletes,
    autoMap: !!st.autoMap,
    maxRows: Math.max(0, parseInt(String(st.maxRows || '0'), 10) || 0),
    commitBatch: Math.min(5000, Math.max(1, parseInt(String(st.commitBatch || '500'), 10) || 500)),
    where: String(st.where || '').trim()
  }
}
const planSummary = computed(() => {
  const p = st.plan
  if (!p) return ''
  return '比较 ' + txt(p.rows_compared || 0) + ' 行 · 新增 ' + txt(p.inserts || 0) +
    ' · 更新 ' + txt(p.updates || 0) + ' · 删除 ' + txt(p.deletes || 0) +
    (p.script_truncated ? ' · 脚本已截断' : '')
})
const planMeta = computed(() => {
  const p = st.plan
  if (!p) return ''
  return '冲突策略 ' + (st.conflict === 'delete_insert' ? 'delete_insert（先删后插）' : 'update（UPDATE 覆盖）') +
    ' · ' + (st.includeDeletes ? '同步删除目标多余行' : '不删除目标多余行') +
    ' · 自动列映射 ' + (st.autoMap ? '开启' : '关闭')
})
const planWarnings = computed(() => (st.plan && Array.isArray(st.plan.warnings) ? st.plan.warnings : []))
const planStats = computed(() => (st.plan && Array.isArray(st.plan.table_stats) ? st.plan.table_stats : []))
const planDiffs = computed(() => (st.plan && Array.isArray(st.plan.diffs) ? st.plan.diffs : []))
const planScript = computed(() => {
  const raw = st.plan && st.plan.script != null ? String(st.plan.script) : ''
  return raw || '-- 无差异，无需执行同步脚本'
})
const hasPlanDiff = computed(() => {
  const p = st.plan
  return !!(p && ((Number(p.inserts) || 0) + (Number(p.updates) || 0) + (Number(p.deletes) || 0) > 0))
})
const appliedSummary = computed(() => {
  const r = st.applied
  if (!r) return ''
  return '比较 ' + txt(r.rows_compared || 0) + ' 行 · 新增 ' + txt(r.inserts || 0) +
    ' · 更新 ' + txt(r.updates || 0) + ' · 删除 ' + txt(r.deletes || 0) +
    ' · ' + (r.applied ? '已执行' : '未执行')
})
const appliedFailures = computed(() => (st.applied && Array.isArray(st.applied.failures) ? st.applied.failures : []))
const staleText = computed(() => {
  if (!st.plan) return '请先点击「比对差异」生成差异结果与同步脚本'
  if (st.planStale) return '配置已变更或已执行，请重新比对差异'
  return '差异结果已生成，可执行同步脚本'
})

function joinVals(arr, maxLen) {
  if (!arr || !arr.length) return '—'
  let s = arr.map(v => txt(v == null ? '' : v)).join(' | ')
  const lim = maxLen || 120
  return s.length > lim ? s.slice(0, lim) + '…' : s
}
function fmtKey(k) { return txt(k).split('\x1f').join(', ') }
function diffLabel(kind) { return kind === 'insert' ? '新增' : kind === 'delete' ? '删除' : '更新' }

async function makeBody(apply) {
  const sc = findConn(st.src)
  const tc = findConn(st.tgt)
  if (!sc || !tc) throw new Error('请先选择源连接与目标连接')
  if (!st.srcDb || !st.tgtDb) throw new Error('请先选择源库与目标库')
  if (st.src === st.tgt && st.srcDb === st.tgtDb) throw new Error('源库与目标库相同，请选择不同的库或连接')
  const o = readOpts()
  const ids = await Promise.all([ensureOpen(sc), ensureOpen(tc)])
  const body = {
    src_connection_id: txt(ids[0]), dst_connection_id: txt(ids[1]),
    src_schema: st.srcDb, dst_schema: st.tgtDb,
    apply: !!apply, streaming: false,
    include_deletes: o.includeDeletes, conflict: o.conflict,
    auto_column_map: o.autoMap, max_rows: o.maxRows, commit_batch: o.commitBatch
  }
  if (selectedTableList.value.length) body.tables = selectedTableList.value.slice()
  if (o.where) body.where = o.where
  return body
}

async function doDiff() {
  if (st.diffBusy) return
  setErr(''); st.diffBusy = true
  try {
    const body = await makeBody(false)
    const j = await syncData(body)
    if (!alive) return
    st.diffBusy = false
    if (!j || j.ok !== true) {
      const msg = rawErr(j, '比对数据差异失败')
      setErr(msg); toast('比对失败：' + msg.slice(0, 120), 'i-x'); return
    }
    st.plan = j; st.planStale = false; st.applied = null
    mark('diff', { rows_compared: j.rows_compared, inserts: j.inserts, updates: j.updates, deletes: j.deletes })
    toast('比对完成：新增 ' + txt(j.inserts || 0) + ' · 更新 ' + txt(j.updates || 0) + ' · 删除 ' + txt(j.deletes || 0), 'i-check')
  } catch (e) {
    if (!alive) return
    st.diffBusy = false
    const msg = fmtErr(e); setErr(msg); toast('比对失败：' + msg.slice(0, 120), 'i-x')
  }
}

async function doApply() {
  if (st.applyBusy) return
  if (!st.plan || st.planStale) {
    const msg = st.planStale ? '配置已变更或已执行，请重新比对差异' : '请先比对数据差异'
    setErr(msg); toast(msg, 'i-x'); return
  }
  const sc = findConn(st.src), tc = findConn(st.tgt)
  if (!sc || !tc) { setErr('请先选择源连接与目标连接'); return }
  const p = st.plan
  const yes = await showConfirm({
    action: '执行数据同步脚本', title: '确认执行同步脚本？',
    target: txt(sc.name) + '.' + st.srcDb + ' → ' + txt(tc.name) + '.' + st.tgtDb,
    message: '将按当前差异结果执行同步（新增 ' + txt(p.inserts || 0) + ' / 更新 ' + txt(p.updates || 0) +
      ' / 删除 ' + txt(p.deletes || 0) + ' 行），会修改目标库数据，请确认。',
    okText: '确认执行同步', danger: true
  })
  if (!yes || !alive) return
  st.applyBusy = true; setErr('')
  try {
    const body = await makeBody(true)
    const j = await syncData(body)
    if (!alive) return
    st.applyBusy = false; st.applied = j || {}; st.planStale = true
    if (!j || j.ok !== true) {
      const msg = rawErr(j, '执行数据同步失败')
      setErr(msg); toast('执行同步失败：' + msg.slice(0, 120), 'i-x'); return
    }
    mark('apply', { rows_compared: j.rows_compared, inserts: j.inserts, updates: j.updates, deletes: j.deletes, applied: j.applied })
    toast('同步完成：新增 ' + txt(j.inserts || 0) + ' · 更新 ' + txt(j.updates || 0) + ' · 删除 ' + txt(j.deletes || 0), 'i-check')
  } catch (e) {
    if (!alive) return
    st.applyBusy = false
    const msg = fmtErr(e); setErr(msg); toast('执行同步失败：' + msg.slice(0, 120), 'i-x')
  }
}

watch(() => conns.value.map(c => c.id).join('|'), () => {
  if (!alive) return
  if (!conns.value.length) {
    inited = false; st.src = ''; st.srcDb = ''; st.tgt = ''; st.tgtDb = ''
    st.selected = {}; st.selectedKey = ''; return
  }
  if (!inited || !findConn(st.src) || !findConn(st.tgt)) initConnections()
})
onBeforeUnmount(() => {
  alive = false
  if (tblTimer) { clearTimeout(tblTimer); tblTimer = null }
  if (confirmState.open) closeConfirm(false)
})
initConnections()
</script>

<template>
  <div class="pane active" role="tabpanel" :data-tab="tab && tab.id">
    <div class="pane-body">
      <div class="card">
        <div class="card-h">
          <svg class="ic" aria-hidden="true"><use href="#i-refresh" /></svg>数据同步
          <span class="muted">POST /api/sync/data · 先比对差异，再执行同步脚本 · 仅 SQL 引擎</span>
          <span class="spacer"></span>
          <span class="muted">源 → 目标（只同步差异，不覆盖未变化行）</span>
        </div>
        <div class="card-b">
          <div style="display:flex;gap:10px;flex-wrap:wrap;align-items:flex-end">
            <label class="field">源连接
              <span class="sd-conn-wrap">
                <DbIcon v-if="srcConn" :kind="srcConn.db || 'mysql'" />
                <select id="sdSrc" class="sd-conn-sel" :value="st.src" @change="onSrcChange($event.target.value)">
                  <option v-if="!conns.length" value="">没有可用的 SQL 连接</option>
                  <option v-for="c in conns" :key="c.id" :value="c.id">{{ connLabel(c) }}</option>
                </select>
              </span>
            </label>
            <label class="field">源库
              <select id="sdSrcDb" style="min-width:140px;max-width:100%" :value="st.srcDb" @change="onSrcDbChange($event.target.value)">
                <option v-for="o in srcDbOptions" :key="o.value + '|' + o.label" :value="o.value">{{ o.label }}</option>
              </select>
            </label>
            <button type="button" class="btn ghost" id="sdSwap" @click="onSwap">⇄ 交换</button>
            <label class="field">目标连接
              <span class="sd-conn-wrap">
                <DbIcon v-if="tgtConn" :kind="tgtConn.db || 'mysql'" />
                <select id="sdTgt" class="sd-conn-sel" :value="st.tgt" @change="onTgtChange($event.target.value)">
                  <option v-if="!conns.length" value="">没有可用的 SQL 连接</option>
                  <option v-for="c in conns" :key="c.id" :value="c.id">{{ connLabel(c) }}</option>
                </select>
              </span>
            </label>
            <label class="field">目标库
              <select id="sdTgtDb" style="min-width:140px;max-width:100%" :value="st.tgtDb" @change="onTgtDbChange($event.target.value)">
                <option v-for="o in tgtDbOptions" :key="o.value + '|' + o.label" :value="o.value">{{ o.label }}</option>
              </select>
            </label>
          </div>
          <div v-if="st.sourceLoadErr" class="sd-err mono" style="margin:6px 0 0">源库加载失败：{{ st.sourceLoadErr }}</div>
          <div v-if="st.tgtLoadErr" class="sd-err mono" style="margin:6px 0 0">目标库加载失败：{{ st.tgtLoadErr }}</div>

          <div style="margin-top:10px;display:flex;gap:8px;align-items:center;flex-wrap:wrap">
            <span style="font-size:12px;font-weight:600">表选择</span>
            <input id="sdTblQ" class="inp" v-model="st.tblFilterInput" @input="onTblQInput" placeholder="筛选表名…" autocomplete="off" style="width:170px">
            <button type="button" class="btn ghost" id="sdTblAll" @click="selectAllTables">全选当前</button>
            <button type="button" class="btn ghost" id="sdTblNone" @click="clearSelected">全不选</button>
            <span id="sdTblInfo" class="muted" style="font-size:12px">{{ tblInfo }}</span>
          </div>
          <div id="sdTables" class="sd-tables">
            <div v-if="tableBoxError" class="sd-err" style="grid-column:1/-1">{{ tableBoxError }}</div>
            <div v-else-if="!srcConn || !st.srcDb" class="muted">请先选择源连接与源库</div>
            <div v-else-if="!srcTablesLoaded" class="muted">表列表加载中…</div>
            <template v-else>
              <label v-for="row in shownTables" :key="row.name" class="sd-tbl">
                <input type="checkbox" :data-tname="row.name" :checked="!!st.selected[row.name]" @change="onTableCheck(row.name, $event.target.checked)">
                <span :title="txt(row.name)">{{ txt(row.name) }}</span>
                <span class="dim">{{ (row.rows != null && row.rows !== '') ? txt(row.rows) + ' 行' : '' }}</span>
              </label>
              <button v-if="filteredTables.length > shownTables.length" type="button" class="btn ghost" id="sdTblMore" style="grid-column:1/-1" @click="onTableMore">
                显示更多（剩余 {{ filteredTables.length - shownTables.length }}）
              </button>
              <div v-if="!filteredTables.length" class="muted" style="grid-column:1/-1">没有匹配的表</div>
            </template>
          </div>
          <div class="muted" style="font-size:11px">不勾选 = 比较整库全部表；勾选后仅比较所选表（目标表名与源表名需一致，可先用结构同步/数据传输准备目标表）</div>

          <div class="sd-opts">
            <label class="field">冲突处理（同主键值不同）
              <select id="sdOptConflict" class="inp" v-model="st.conflict" @change="markStale">
                <option value="update">update（生成 UPDATE 覆盖差异）</option>
                <option value="delete_insert">delete_insert（先删后插）</option>
              </select>
            </label>
            <label class="sw"><input type="checkbox" id="sdOptDeletes" v-model="st.includeDeletes" @change="markStale"> 同步删除目标多余行（include_deletes）</label>
            <label class="sw"><input type="checkbox" id="sdOptAutoMap" v-model="st.autoMap" @change="markStale"> 自动列映射（auto_column_map）</label>
            <label class="field">where 过滤
              <input id="sdWhere" class="inp" v-model="st.where" @input="markStale" @change="markStale" placeholder="不要带分号" autocomplete="off" style="width:170px">
            </label>
            <label class="field">最大比较行数
              <input id="sdMaxRows" class="inp" type="number" min="0" v-model="st.maxRows" @input="markStale" @change="markStale" style="width:110px" title="每表最多比较多少行，0 = 不限">
            </label>
            <label class="field">每批提交
              <input id="sdCommitBatch" class="inp" type="number" min="1" max="5000" v-model="st.commitBatch" @input="markStale" @change="markStale" style="width:90px">
            </label>
          </div>

          <div style="display:flex;gap:8px;margin-top:10px;align-items:center;flex-wrap:wrap">
            <button type="button" class="btn run" id="sdDiff" :disabled="st.diffBusy" @click="doDiff">
              <template v-if="st.diffBusy"><span class="spin"></span>比对中…</template>
              <template v-else><svg class="ic" aria-hidden="true"><use href="#i-plan" /></svg><span>比对差异</span></template>
            </button>
            <button type="button" class="btn run" id="sdApply" :disabled="st.applyBusy || !st.plan || st.planStale || !hasPlanDiff" @click="doApply">
              <template v-if="st.applyBusy"><span class="spin"></span>执行中…</template>
              <template v-else><svg class="ic" aria-hidden="true"><use href="#i-play" /></svg><span>执行同步脚本</span></template>
            </button>
            <span id="sdStale" class="muted" style="font-size:12px">{{ staleText }}</span>
          </div>
          <div id="sdErr" class="sd-err mono" v-show="!!st.errorMsg">{{ st.errorMsg }}</div>

          <div id="sdDiffBox" style="margin-top:12px">
            <div v-if="st.plan" class="card">
              <div class="card-h">
                <svg class="ic" aria-hidden="true"><use href="#i-tb" /></svg>差异比对结果
                <span class="muted">POST /api/sync/data（apply=false）</span>
                <span class="spacer"></span>
                <span v-if="!hasPlanDiff" class="badge g">无差异</span>
                <span v-else class="badge y">存在差异</span>
              </div>
              <div class="card-b">
                <div class="sd-summary mono">{{ planSummary }}</div>
                <div class="sd-summary mono">{{ planMeta }}</div>
                <div v-if="planWarnings.length" class="sd-summary" style="color:var(--warn, #f59e0b)">
                  警告：{{ planWarnings.slice(0, 8).join('；') }}<template v-if="planWarnings.length > 8"> 等 {{ planWarnings.length }} 条</template>
                </div>
                <div v-if="planStats.length" class="sd-tblwrap">
                  <table class="mini">
                    <thead><tr><th>表</th><th>比较行</th><th>新增</th><th>更新</th><th>删除</th></tr></thead>
                    <tbody>
                      <tr v-for="s in planStats" :key="s.table">
                        <td class="mono">{{ s.table }}</td><td class="mono">{{ txt(s.compared) }}</td>
                        <td class="mono">{{ txt(s.inserts) }}</td><td class="mono">{{ txt(s.updates) }}</td>
                        <td class="mono">{{ txt(s.deletes) }}</td>
                      </tr>
                    </tbody>
                  </table>
                </div>
                <div v-if="planDiffs.length" style="margin-top:10px">
                  <div class="muted" style="font-size:12px;margin-bottom:4px">
                    差异样本（共 {{ txt(st.plan.diffs_total != null ? st.plan.diffs_total : planDiffs.length) }} 条，显示前 {{ planDiffs.length }} 条<template v-if="st.plan.diffs_truncated">，其余请执行或查看脚本</template>）
                  </div>
                  <div class="sd-tblwrap">
                    <table class="mini">
                      <thead><tr><th>类型</th><th>表</th><th>主键</th><th>源值</th><th>目标值</th></tr></thead>
                      <tbody>
                        <tr v-for="(d, idx) in planDiffs" :key="idx">
                          <td><span class="badge" :class="d.kind === 'insert' ? 'g' : (d.kind === 'delete' ? 'n' : 'y')">{{ diffLabel(d.kind) }}</span></td>
                          <td class="mono">{{ d.table }}</td>
                          <td class="mono">{{ fmtKey(d.key) }}</td>
                          <td class="mono" style="max-width:280px;overflow:hidden;text-overflow:ellipsis" :title="joinVals(d.values, 1000)">{{ joinVals(d.values) }}</td>
                          <td class="mono" style="max-width:280px;overflow:hidden;text-overflow:ellipsis" :title="joinVals(d.old_values, 1000)">{{ joinVals(d.old_values) }}</td>
                        </tr>
                      </tbody>
                    </table>
                  </div>
                </div>
                <div style="margin-top:10px">
                  <div class="muted" style="font-size:12px;margin-bottom:4px">待执行同步脚本<template v-if="st.plan.script_truncated">（脚本过大已截断）</template></div>
                  <pre class="sd-ddl" id="sdScript">{{ planScript }}</pre>
                </div>
              </div>
            </div>
            <div v-if="st.applied" class="card" style="margin-top:10px">
              <div class="card-h">
                <svg class="ic" aria-hidden="true"><use href="#i-check" /></svg>同步执行结果
                <span class="spacer"></span>
                <span class="badge" :class="st.applied.applied ? 'g' : 'n'">{{ st.applied.applied ? '已执行' : '未执行' }}</span>
              </div>
              <div class="card-b">
                <div class="sd-summary mono">{{ appliedSummary }}</div>
                <div v-if="appliedFailures.length" class="sd-err">失败 {{ appliedFailures.length }} 项：{{ appliedFailures.slice(0, 8).join('；') }}</div>
                <div v-else-if="st.applied.applied" class="sd-summary" style="color:var(--ok, #22c55e)">同步脚本已执行完成，请重新比对确认差异已消除。</div>
              </div>
            </div>
          </div>
        </div>
      </div>
    </div>

    <div v-if="confirmState.open" class="modal-mask" id="sdConfirmMask" @click.self="closeConfirm(false)">
      <div class="modal" style="width:450px" role="alertdialog" aria-modal="true" :aria-label="confirmState.title">
        <div class="modal-h">
          <span class="cf-ico" :class="confirmState.danger ? 'danger' : 'warn'">
            <svg class="ic" aria-hidden="true"><use :href="confirmState.danger ? '#i-tr' : '#i-plan'" /></svg>
          </span>
          <span>{{ confirmState.title }}</span>
          <span class="spacer"></span>
          <button type="button" class="icon-btn" id="sdCfX" title="关闭" @click="closeConfirm(false)">
            <svg class="ic" aria-hidden="true"><use href="#i-x" /></svg>
          </button>
        </div>
        <div class="modal-b">
          <div v-if="confirmState.target" class="cf-target">{{ confirmState.target }}</div>
          <div class="cf-msg">{{ confirmState.message }}</div>
          <label class="cf-ack">
            <input type="checkbox" id="sdCfAck" v-model="confirmState.ack">
            我已确认要对以上对象执行「{{ confirmState.action }}」，并了解其影响
          </label>
        </div>
        <div class="modal-f">
          <button type="button" class="btn ghost" id="sdCfCancel" @click="closeConfirm(false)">取消</button>
          <span class="spacer"></span>
          <button type="button" class="btn danger" id="sdCfOk" :disabled="!confirmState.ack" @click="closeConfirm(true)">
            <svg class="ic" aria-hidden="true"><use href="#i-check" /></svg><span>{{ confirmState.okText }}</span>
          </button>
        </div>
      </div>
    </div>
  </div>
</template>

<style>
.sd-conn-wrap{display:inline-flex;align-items:center;gap:6px;height:28px;min-width:190px;max-width:100%;padding-left:7px;border-radius:var(--r-sm);border:1px solid var(--border);background:var(--bg);box-sizing:border-box}
.sd-conn-wrap:focus-within{border-color:var(--accent)}
.sd-conn-wrap .db-ico{width:16px;height:16px;flex:none}
.sd-conn-wrap .db-ico svg{width:15px;height:15px}
.sd-conn-wrap select.sd-conn-sel{flex:1;min-width:0;width:100%;height:26px;border:0;background:transparent;padding:0 6px 0 0;outline:none;color:var(--fg);font-size:12px}
.sd-tables{display:grid;grid-template-columns:repeat(auto-fill,minmax(180px,1fr));gap:2px 10px;max-height:190px;overflow:auto;border:1px solid var(--border);border-radius:8px;padding:8px;margin:6px 0;background:var(--bg)}
.sd-tables label.sd-tbl{display:flex;gap:6px;align-items:center;font-size:12px;padding:2px 4px;border-radius:6px;cursor:pointer;min-width:0}
.sd-tables label.sd-tbl:hover{background:var(--hover, rgba(148,163,184,.12))}
.sd-tables label.sd-tbl span:first-of-type{overflow:hidden;text-overflow:ellipsis;white-space:nowrap;flex:1;min-width:0}
.sd-opts{display:flex;gap:10px;flex-wrap:wrap;align-items:flex-end;margin-top:10px}
.sd-opts .field{min-width:110px}
.sd-err{color:var(--danger);font-size:12px;white-space:pre-wrap;margin:8px 0}
.sd-tblwrap{overflow:auto;max-width:100%}
.sd-ddl{max-height:260px;overflow:auto;font:12px/1.55 var(--font-mono);white-space:pre;background:var(--bg);border:1px solid var(--border);border-radius:8px;padding:8px;margin:0}
.sd-summary{font-size:12px;color:var(--fg-muted);margin-bottom:8px}
[data-theme="light"] .sd-tables label.sd-tbl:hover{background:rgba(15,23,42,.06)}
@media(max-width:640px){.sd-tables{grid-template-columns:1fr 1fr}.sd-ddl{max-height:180px}}
</style>
