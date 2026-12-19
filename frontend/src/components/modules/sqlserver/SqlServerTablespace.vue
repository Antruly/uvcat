<script setup>
import { ref, reactive, computed, watch, onMounted, onBeforeUnmount } from 'vue'
import { S, ensureOpen, toast } from '../../../store'
import {
  apiErr, errText, formatBytes, isSqlServerConn, copyText,
  fetchTablespaces, createTablespace, fetchSchemas, fetchTables, runMaintenance,
  sqlserverDefaultFilePath, sqlserverTablespaceCreateSql, sqlserverTablespaceRowSql
} from './sqlserverApi'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

const ACTIONS = [
  ['analyze', '分析统计信息'],
  ['check', '检查表'],
  ['optimize', '优化表'],
  ['repair', '修复表'],
  ['vacuum', 'VACUUM'],
  ['reindex', '重建索引']
]

let alive = true
let listSeq = 0
let schemasSeq = 0
let tablesSeq = 0
let runSeq = 0
let createSeq = 0
let searchTimer = null

/* ---------- 连接 ---------- */
const conns = computed(() => {
  const list = (S.connections || []).filter(isSqlServerConn)
  if (isSqlServerConn(props.conn) && !list.some(c => c.id === props.conn.id)) {
    return [props.conn, ...list]
  }
  return list
})
function findConn(id) {
  if (!id) return null
  return conns.value.find(c => c.id === id) ||
    (isSqlServerConn(props.conn) && props.conn.id === id ? props.conn : null) ||
    (S.connections || []).find(c => c.id === id && isSqlServerConn(c)) || null
}
const initialConnId = () => {
  if (isSqlServerConn(props.conn) && props.conn.id) return props.conn.id
  if (conns.value.some(c => c.id === S.curConnId)) return S.curConnId
  return (conns.value[0] && conns.value[0].id) || ''
}
const selectedConnId = ref(initialConnId())
const curConn = computed(() => findConn(selectedConnId.value) || (isSqlServerConn(props.conn) ? props.conn : null) || conns.value[0] || null)
const unsupported = computed(() => !!props.conn && !!props.conn.id && !isSqlServerConn(props.conn))
const connName = computed(() => (curConn.value && curConn.value.name) || '未选择连接')
const dbName = computed(() => {
  const c = curConn.value || {}
  return c.dbname || c.database || 'master'
})

/* ---------- 当前页签 ---------- */
const activeTab = ref('list')

/* ---------- 表空间列表 ---------- */
const listRows = ref([])
const listSource = ref('')
const listLoading = ref(false)
const listLoaded = ref(false)
const listErr = ref('')
const listElapsedMs = ref(0)
const listBytes = ref(0)
const listUsedBackendMs = ref(false)
const searchInput = ref('')
const searchQ = ref('')
const renderLimit = ref(200)
const detailName = ref('')

function nowMs() {
  try { if (typeof performance !== 'undefined' && performance.now) return performance.now() } catch (e) {}
  return Date.now()
}
function byteLen(s) {
  try {
    if (typeof TextEncoder !== 'undefined') return new TextEncoder().encode(String(s || '')).length
  } catch (e) {}
  return String(s || '').length
}
function unsupportedErrorText(j, fallback) {
  const code = (j && j.code != null) ? String(j.code) : ''
  let msg = apiErr(j, fallback)
  if (code === 'unsupported') msg = '该后端不支持（unsupported）：' + msg
  return msg
}
function maintErrorText(j, fallback) {
  const code = (j && j.code != null) ? String(j.code) : ''
  let msg = apiErr(j, fallback)
  if (code === 'unsupported') msg = '该后端不支持（unsupported）：' + msg
  else if (code) msg = '[' + code + '] ' + msg
  return msg
}

function normalizeRow(r) {
  r = r || {}
  const name = String(r.name || '')
  const type = String(r.type || '')
  const hasSize = r.size_bytes != null && r.size_bytes !== '' && isFinite(Number(r.size_bytes))
  const sizeNum = hasSize ? Number(r.size_bytes) : null
  const hasUsed = r.used_bytes != null && r.used_bytes !== '' && isFinite(Number(r.used_bytes))
  const usedNum = hasUsed ? Number(r.used_bytes) : null
  let pct = null
  if (hasUsed) pct = (hasSize && sizeNum > 0) ? Math.round((usedNum / sizeNum) * 100) : 0
  const ae = r.autoextend
  let autoText = '—'
  if (ae === true || ae === 1 || ae === 'true') autoText = '是'
  else if (ae === false || ae === 0 || ae === 'false') autoText = '否'
  return {
    name,
    type: type || '—',
    sizeText: hasSize ? formatBytes(sizeNum) : '—',
    usedText: hasUsed ? formatBytes(usedNum) : '—',
    pct,
    autoText,
    raw: r
  }
}

const allRows = computed(() => (listRows.value || []).map(normalizeRow))
const filteredRows = computed(() => {
  const q = searchQ.value
  if (!q) return allRows.value
  return allRows.value.filter(r => {
    const hay = [r.name, r.type, r.autoText].join(' ').toLowerCase()
    return hay.includes(q)
  })
})
const visibleRows = computed(() => filteredRows.value.slice(0, renderLimit.value))
const hasMoreRows = computed(() => filteredRows.value.length > visibleRows.value.length)
const detailRow = computed(() => {
  if (!detailName.value) return null
  return allRows.value.find(r => r.name === detailName.value) || null
})
const detailSql = computed(() => detailRow.value ? sqlserverTablespaceRowSql(dbName.value, detailRow.value.name) : '')

function onSearchInput(e) {
  searchInput.value = e.target.value
  if (searchTimer) clearTimeout(searchTimer)
  searchTimer = setTimeout(() => {
    if (!alive) return
    searchQ.value = String(searchInput.value || '').trim().toLowerCase()
    renderLimit.value = 200
  }, 220)
}
function clearSearch() {
  if (searchTimer) { clearTimeout(searchTimer); searchTimer = null }
  searchInput.value = ''
  searchQ.value = ''
  renderLimit.value = 200
}
function showMoreRows() { renderLimit.value += 200 }
function toggleDetail(name) {
  detailName.value = detailName.value === name ? '' : name
}

async function loadList() {
  const conn = curConn.value
  if (!conn) return
  const seq = ++listSeq
  listLoading.value = true
  listLoaded.value = false
  listErr.value = ''
  const t0 = nowMs()
  try {
    const cid = await ensureOpen(conn)
    if (!alive || seq !== listSeq) return
    const j = await fetchTablespaces(cid)
    if (!alive || seq !== listSeq) return
    const elapsed = Math.max(0, Math.round(nowMs() - t0))
    const bytes = byteLen(JSON.stringify(j || {}))
    listLoading.value = false
    listLoaded.value = true
    listBytes.value = bytes
    if (j && j.ok === true) {
      let backendMs = null
      if (j.elapsed_ms != null && isFinite(Number(j.elapsed_ms))) backendMs = Number(j.elapsed_ms)
      else if (j.elapsedMs != null && isFinite(Number(j.elapsedMs))) backendMs = Number(j.elapsedMs)
      listUsedBackendMs.value = backendMs != null
      listElapsedMs.value = backendMs != null ? Math.max(0, Math.round(backendMs)) : elapsed
      listRows.value = Array.isArray(j.tablespaces) ? j.tablespaces : []
      listSource.value = String(j.source || '')
      listErr.value = ''
      clearSearch()
      if (detailName.value && !listRows.value.some(x => x && x.name === detailName.value)) detailName.value = ''
    } else {
      listUsedBackendMs.value = false
      listElapsedMs.value = elapsed
      listErr.value = unsupportedErrorText(j, '读取表空间失败')
      listRows.value = []
      listSource.value = ''
      detailName.value = ''
    }
  } catch (e) {
    if (!alive || seq !== listSeq) return
    listLoading.value = false
    listLoaded.value = true
    listElapsedMs.value = Math.max(0, Math.round(nowMs() - t0))
    listUsedBackendMs.value = false
    listBytes.value = 0
    listErr.value = errText(e)
    listRows.value = []
    listSource.value = ''
    detailName.value = ''
  }
}

/* ---------- 表维护 ---------- */
const maint = reactive({
  schemas: [], schemasLoaded: false, schemasLoading: false, schemasErr: '', schema: '',
  tables: [], tablesLoading: false, tablesErr: '', table: '',
  action: 'analyze', running: false, result: null, formErr: ''
})

function resetMaintResult() {
  runSeq++
  maint.running = false
  maint.result = null
  maint.formErr = ''
}

async function loadSchemas(opts) {
  opts = opts || {}
  const conn = curConn.value
  if (!conn) return
  const prevSchema = maint.schema
  const prevTable = maint.table
  const seq = ++schemasSeq
  tablesSeq++
  maint.schemasLoading = true
  maint.schemasErr = ''
  maint.tablesLoading = false
  maint.tablesErr = ''
  maint.tables = []
  maint.table = ''
  try {
    const cid = await ensureOpen(conn)
    if (!alive || seq !== schemasSeq) return
    const names = await fetchSchemas(cid)
    if (!alive || seq !== schemasSeq) return
    maint.schemasLoading = false
    maint.schemasLoaded = true
    maint.schemas = names
    maint.schemasErr = ''
    let prefer = ''
    if (opts.keep && prevSchema && names.includes(prevSchema)) prefer = prevSchema
    if (!prefer) {
      const dbn = String((conn && (conn.dbname || conn.database)) || '').trim()
      if (names.includes('dbo')) prefer = 'dbo'
      else if (dbn && names.includes(dbn)) prefer = dbn
      else prefer = names[0] || ''
    }
    maint.schema = prefer
    if (prefer) await loadTables(prefer, { keepTable: opts.keepTable ? prevTable : '' })
    else { maint.tables = []; maint.table = '' }
  } catch (e) {
    if (!alive || seq !== schemasSeq) return
    maint.schemasLoading = false
    maint.schemasLoaded = true
    maint.schemasErr = errText(e)
    maint.schemas = []
    maint.schema = ''
    maint.tables = []
    maint.table = ''
    maint.tablesErr = ''
  }
}

async function loadTables(schema, opts) {
  opts = opts || {}
  const conn = curConn.value
  if (!conn || !schema) return
  const seq = ++tablesSeq
  maint.tablesLoading = true
  maint.tablesErr = ''
  maint.tables = []
  maint.table = ''
  try {
    const cid = await ensureOpen(conn)
    if (!alive || seq !== tablesSeq) return
    const names = await fetchTables(cid, schema)
    if (!alive || seq !== tablesSeq) return
    maint.tablesLoading = false
    maint.tables = names
    maint.tablesErr = ''
    const keep = opts.keepTable && names.includes(opts.keepTable) ? opts.keepTable : ''
    maint.table = keep || names[0] || ''
  } catch (e) {
    if (!alive || seq !== tablesSeq) return
    maint.tablesLoading = false
    maint.tablesErr = errText(e)
    maint.tables = []
    maint.table = ''
  }
}

function onMaintSchemaChange(val) {
  if (maint.schemasLoading) return
  const schema = val || ''
  if (schema === maint.schema) return
  maint.schema = schema
  maint.table = ''
  resetMaintResult()
  loadTables(schema, {})
}
function onMaintTableChange(val) {
  if (maint.tablesLoading) return
  maint.table = val || ''
  resetMaintResult()
}

function cellText(v) {
  if (v === null || v === undefined) return 'NULL'
  if (typeof v === 'object') {
    try { return JSON.stringify(v) } catch (e) { return String(v) }
  }
  return String(v)
}
function columnLabels(cols) {
  return (Array.isArray(cols) ? cols : []).map(c => {
    if (c && typeof c === 'object') return String(c.name || c.field || c.label || c.type || '')
    return String(c || '')
  })
}
function resultCell(row, labels, i) {
  if (Array.isArray(row)) return row[i]
  if (row && typeof row === 'object') return row[labels[i]]
  return undefined
}

const resultLabels = computed(() => {
  const r = maint.result
  if (!r || !r.ok) return []
  let labels = columnLabels(r.columns)
  if (!labels.length && Array.isArray(r.rows) && r.rows.length) {
    const first = r.rows[0]
    if (Array.isArray(first)) labels = first.map((_, i) => 'col' + (i + 1))
    else if (first && typeof first === 'object') labels = Object.keys(first)
  }
  return labels
})

async function doRunMaintenance() {
  if (maint.running) return
  const schema = maint.schema
  const table = maint.table
  const action = maint.action || 'analyze'
  maint.formErr = ''
  maint.result = null
  if (!schema || !table) {
    maint.formErr = '请选择数据库/Schema 和表'
    return
  }
  const conn = curConn.value
  if (!conn) { maint.formErr = '未选择连接'; return }
  const seq = ++runSeq
  maint.running = true
  const t0 = nowMs()
  try {
    const cid = await ensureOpen(conn)
    if (!alive || seq !== runSeq) return
    const j = await runMaintenance(cid, schema, table, action)
    if (!alive || seq !== runSeq) return
    const elapsed = Math.max(0, Math.round(nowMs() - t0))
    maint.running = false
    if (j && j.ok === true) {
      const rawCols = Array.isArray(j.columns) ? j.columns : []
      const rawRows = Array.isArray(j.rows) ? j.rows : []
      maint.result = {
        ok: true,
        sql: String(j.sql || ''),
        columns: rawCols,
        rows: rawRows.slice(0, 200),
        rowCount: rawRows.length,
        schema: String(j.schema || schema),
        table: String(j.table || table),
        action: String(j.action || action),
        elapsedMs: elapsed,
        error: ''
      }
    } else {
      maint.result = {
        ok: false,
        sql: String((j && j.sql) || ''),
        error: maintErrorText(j, '执行表维护失败'),
        schema: String((j && j.schema) || schema),
        table: String((j && j.table) || table),
        action: String((j && j.action) || action),
        elapsedMs: elapsed
      }
    }
  } catch (e) {
    if (!alive || seq !== runSeq) return
    maint.running = false
    maint.result = {
      ok: false,
      sql: '',
      error: errText(e),
      schema,
      table,
      action,
      elapsedMs: Math.max(0, Math.round(nowMs() - t0))
    }
  }
}

/* ---------- 新建表空间 ---------- */
const create = reactive({ name: '', path: '', busy: false, err: '', result: null })
const createDefaultPath = computed(() => sqlserverDefaultFilePath(create.name))
const createSqlPreview = computed(() => sqlserverTablespaceCreateSql(dbName.value, create.name, String(create.path || '').trim() || createDefaultPath.value))

async function doCreate() {
  if (create.busy) return
  create.err = ''
  create.result = null
  const name = String(create.name || '').trim()
  const path = String(create.path || '').trim()
  if (!name || !path) {
    create.err = '请填写表空间名和数据文件路径'
    return
  }
  const conn = curConn.value
  if (!conn) { create.err = '未选择连接'; return }
  const seq = ++createSeq
  create.busy = true
  const t0 = nowMs()
  try {
    const cid = await ensureOpen(conn)
    if (!alive || seq !== createSeq) return
    const j = await createTablespace(cid, name, path)
    if (!alive || seq !== createSeq) return
    const elapsed = Math.max(0, Math.round(nowMs() - t0))
    create.busy = false
    if (j && j.ok === true) {
      const sql = String(j.sql || '') || createSqlPreview.value
      create.result = { ok: true, sql, elapsedMs: elapsed, error: '', name, path }
      create.err = ''
      listSeq++
      listLoading.value = false
      listLoaded.value = false
      listRows.value = []
      listErr.value = ''
      listSource.value = ''
      toast('已创建表空间：' + name)
    } else {
      const msg = apiErr(j, '创建表空间失败')
      const failSql = String((j && j.sql) || '')
      create.err = msg
      create.result = { ok: false, sql: failSql, elapsedMs: elapsed, error: msg, name, path }
    }
  } catch (e) {
    if (!alive || seq !== createSeq) return
    create.busy = false
    const msg = errText(e)
    create.err = msg
    create.result = { ok: false, sql: '', elapsedMs: Math.max(0, Math.round(nowMs() - t0)), error: msg, name, path }
  }
}

/* ---------- 页签 / 刷新 / 连接 ---------- */
function ensureTabLoaded() {
  if (activeTab.value === 'list') {
    if (!listLoaded.value && !listLoading.value) loadList()
  } else if (activeTab.value === 'maint') {
    if (!maint.schemasLoaded && !maint.schemasLoading) loadSchemas()
  }
}
function switchTab(tab) {
  if (tab !== 'list' && tab !== 'maint' && tab !== 'create') return
  if (activeTab.value === tab) return
  activeTab.value = tab
  ensureTabLoaded()
}
const refreshDisabled = computed(() => {
  if (activeTab.value === 'list') return listLoading.value
  if (activeTab.value === 'maint') return maint.schemasLoading || maint.tablesLoading
  return create.busy || listLoading.value
})
function doRefresh() {
  if (activeTab.value === 'list') {
    if (!listLoading.value) loadList()
  } else if (activeTab.value === 'maint') {
    if (!maint.schemasLoading && !maint.tablesLoading) loadSchemas({ keep: true, keepTable: true })
  } else if (!create.busy && !listLoading.value) {
    loadList()
  }
}
function clearDetailSearch() {
  if (searchTimer) { clearTimeout(searchTimer); searchTimer = null }
  searchInput.value = ''
  searchQ.value = ''
  renderLimit.value = 200
  detailName.value = ''
}
function resetConnState() {
  listSeq++
  listLoading.value = false
  listLoaded.value = false
  listErr.value = ''
  listRows.value = []
  listSource.value = ''
  listElapsedMs.value = 0
  listBytes.value = 0
  listUsedBackendMs.value = false
  clearDetailSearch()
  schemasSeq++
  tablesSeq++
  runSeq++
  maint.schemasLoaded = false
  maint.schemasLoading = false
  maint.schemasErr = ''
  maint.schemas = []
  maint.schema = ''
  maint.tablesLoading = false
  maint.tablesErr = ''
  maint.tables = []
  maint.table = ''
  maint.running = false
  maint.result = null
  maint.formErr = ''
  createSeq++
  create.busy = false
  create.result = null
  create.err = ''
}
function onConnChange(id) {
  if (!id || id === selectedConnId.value) return
  selectedConnId.value = id
  resetConnState()
  ensureTabLoaded()
}
async function copySql(text) {
  if (!text) return
  const ok = await copyText(text)
  if (ok) toast('已复制 SQL')
  else toast('复制失败', 'i-x')
}

watch(() => props.conn && props.conn.id, id => {
  if (!id || id === selectedConnId.value) return
  if (isSqlServerConn(props.conn)) {
    selectedConnId.value = id
    resetConnState()
    ensureTabLoaded()
  }
})

onMounted(() => {
  ensureTabLoaded()
})
onBeforeUnmount(() => {
  alive = false
  if (searchTimer) { clearTimeout(searchTimer); searchTimer = null }
  listSeq++
  schemasSeq++
  tablesSeq++
  runSeq++
  createSeq++
})
</script>

<template>
  <div class="pane active ts-pane" role="tabpanel">
    <div class="pane-body">
      <div v-if="unsupported" class="card">
        <div class="card-h">
          <svg class="ic"><use href="#i-db"/></svg>
          <span class="bk-ttl">表空间</span>
          <span class="muted mono">SQL Server 文件组</span>
        </div>
        <div class="card-b">
          <div class="ts-empty">
            <svg class="ic"><use href="#i-db"/></svg>
            <b>当前连接不是 SQL Server</b>
            <span>本模块仅实现 SQL Server 文件组与表维护页面，请在顶部切换到 SQL Server 连接。</span>
          </div>
        </div>
      </div>

      <div v-else class="card ts-wrap">
        <div class="card-h ts-head">
          <svg class="ic"><use href="#i-db"/></svg>
          <span class="bk-ttl">表空间与表维护</span>
          <span class="muted mono ts-api">/api/meta/tablespaces · /api/maintenance</span>
          <span class="spacer"></span>
          <label class="field ts-conn-field">
            <span class="muted ts-lbl">连接</span>
            <select class="inp ts-conn-sel" :value="selectedConnId"
                    :disabled="listLoading || maint.schemasLoading || maint.tablesLoading || create.busy"
                    @change="onConnChange($event.target.value)">
              <option v-for="c in conns" :key="c.id" :value="c.id">{{ c.name }} · SQL Server</option>
            </select>
          </label>
          <button type="button" class="btn ghost ts-refresh" :disabled="refreshDisabled" @click="doRefresh">
            <svg class="ic" :class="{ spin: activeTab === 'list' && listLoading }"><use href="#i-refresh"/></svg>
            <span>刷新</span>
          </button>
        </div>

        <div class="card-b">
          <div class="ts-tabs">
            <button type="button" class="btn ghost ts-tab" :class="{ on: activeTab === 'list' }" @click="switchTab('list')">表空间列表</button>
            <button type="button" class="btn ghost ts-tab" :class="{ on: activeTab === 'maint' }" @click="switchTab('maint')">表维护</button>
            <button type="button" class="btn ghost ts-tab" :class="{ on: activeTab === 'create' }" @click="switchTab('create')">新建表空间</button>
          </div>

          <!-- 表空间列表 -->
          <div v-if="activeTab === 'list'">
            <div v-if="listLoading" class="muted ts-loading">加载中…</div>
            <template v-else-if="listErr">
              <div class="ts-err" id="tsListErr">{{ listErr }}</div>
              <div class="muted ts-sub">
                前端耗时 {{ listElapsedMs }} ms<template v-if="listBytes"> · 响应 {{ listBytes }} 字节</template>
              </div>
            </template>
            <div v-else-if="!listLoaded" class="muted ts-loading">加载中…</div>
            <template v-else>
              <div class="muted ts-sum">
                共 {{ allRows.length }} 个表空间 · 来源 {{ listSource || '—' }} ·
                {{ listUsedBackendMs ? '后端耗时' : '前端耗时' }} {{ listElapsedMs }} ms · 响应 {{ listBytes }} 字节
              </div>
              <div class="ts-tools">
                <input class="inp ts-search" :value="searchInput" placeholder="搜索表空间名称 / 类型"
                       aria-label="搜索表空间名称或类型" @input="onSearchInput">
                <span v-if="searchQ" class="muted ts-meta">筛选后 {{ filteredRows.length }} 个</span>
              </div>
              <div v-if="hasMoreRows" class="ts-more-row">
                <span class="muted ts-sub">显示前 {{ visibleRows.length }} / {{ filteredRows.length }} 条</span>
                <button type="button" class="btn ghost" @click="showMoreRows">显示更多（+200）</button>
              </div>
              <div class="ts-table-wrap">
                <table class="mini ts-table">
                  <thead>
                    <tr>
                      <th>名称</th>
                      <th>类型</th>
                      <th>大小</th>
                      <th>已用</th>
                      <th style="width:150px">使用率</th>
                      <th>自动扩展</th>
                    </tr>
                  </thead>
                  <tbody>
                    <tr v-if="!visibleRows.length">
                      <td colspan="6" class="dim ts-none">{{ searchQ ? '没有匹配的表空间' : '暂无表空间' }}</td>
                    </tr>
                    <tr v-for="r in visibleRows" :key="r.name" :class="{ 'ts-row-on': r.name === detailName }">
                      <td>
                        <button type="button" class="ts-name-link mono" title="点击查看文件组详情" @click="toggleDetail(r.name)">
                          <b>{{ r.name }}</b>
                        </button>
                      </td>
                      <td>{{ r.type }}</td>
                      <td class="mono">{{ r.sizeText }}</td>
                      <td class="mono">{{ r.usedText }}</td>
                      <td>
                        <div v-if="r.pct != null" class="ts-usage">
                          <div class="bar" style="flex:1"><i :style="{ width: Math.max(0, Math.min(100, r.pct)) + '%' }"></i></div>
                          <span class="dim mono ts-pct">{{ r.pct }}%</span>
                        </div>
                        <span v-else class="dim">—</span>
                      </td>
                      <td>{{ r.autoText }}</td>
                    </tr>
                  </tbody>
                </table>
              </div>

              <div v-if="detailRow" class="ts-detail">
                <div class="ts-detail-h">
                  <span class="bk-ttl">文件组详情 · <span class="mono">{{ detailRow.name }}</span></span>
                  <span class="muted mono">sys.filegroups · {{ dbName }}</span>
                  <span class="spacer"></span>
                  <button type="button" class="btn ghost" @click="copySql(detailSql)">
                    <svg class="ic"><use href="#i-copy"/></svg>复制 SQL
                  </button>
                  <button type="button" class="btn ghost" @click="detailName = ''">收起</button>
                </div>
                <dl class="ts-detail-dl">
                  <dt>名称</dt><dd class="mono">{{ detailRow.name }}</dd>
                  <dt>类型</dt><dd class="mono">{{ detailRow.type }}</dd>
                  <dt>大小</dt><dd class="mono">{{ detailRow.sizeText }}</dd>
                  <dt>已用</dt><dd class="mono">{{ detailRow.usedText }}</dd>
                  <dt>使用率</dt><dd class="mono">{{ detailRow.pct == null ? '—' : detailRow.pct + '%' }}</dd>
                  <dt>自动扩展</dt><dd>{{ detailRow.autoText }}</dd>
                  <dt>来源</dt><dd class="mono">{{ listSource || '—' }}</dd>
                </dl>
                <pre class="mono ts-sql">{{ detailSql }}</pre>
              </div>
            </template>
          </div>

          <!-- 表维护 -->
          <div v-else-if="activeTab === 'maint'">
            <div class="ts-grid">
              <label class="field">库 / Schema
                <select class="inp" :value="maint.schema" :disabled="maint.schemasLoading"
                        @change="onMaintSchemaChange($event.target.value)">
                  <option v-if="maint.schemasLoading" value="">加载中…</option>
                  <option v-else-if="!maint.schemas.length" value="">（无）</option>
                  <option v-for="s in maint.schemas" :key="s" :value="s">{{ s }}</option>
                </select>
              </label>
              <label class="field">表
                <select class="inp" :value="maint.table" :disabled="maint.tablesLoading || !maint.tables.length"
                        @change="onMaintTableChange($event.target.value)">
                  <option v-if="maint.tablesLoading" value="">加载中…</option>
                  <option v-else-if="!maint.tables.length" value="">（无）</option>
                  <option v-for="t in maint.tables" :key="t" :value="t">{{ t }}</option>
                </select>
              </label>
              <label class="field">动作
                <select class="inp" v-model="maint.action" :disabled="maint.running">
                  <option v-for="a in ACTIONS" :key="a[0]" :value="a[0]">{{ a[0] }}（{{ a[1] }}）</option>
                </select>
              </label>
              <button type="button" class="btn run ts-run-btn" :disabled="maint.running" @click="doRunMaintenance">
                <span v-if="maint.running" class="spin"></span>
                <svg v-else class="ic"><use href="#i-play"/></svg>
                {{ maint.running ? '执行中…' : '执行维护' }}
              </button>
            </div>
            <div class="muted ts-hint">动作支持因引擎而异，由后端按方言校验；不支持的组合会返回后端原文</div>
            <div v-if="maint.schemasErr || maint.tablesErr" class="ts-err" id="tsMTableErr">
              {{ [maint.schemasErr, maint.tablesErr].filter(Boolean).join('\n') }}
            </div>
            <div v-if="maint.formErr" class="ts-err" id="tsMFormErr">{{ maint.formErr }}</div>

            <div v-if="maint.result" class="ts-result">
              <template v-if="maint.result.ok">
                <div class="ts-result-head">
                  <span class="badge g">执行成功</span>
                  <span class="mono">{{ maint.result.schema }}.{{ maint.result.table }}</span>
                  <span>动作：<span class="mono">{{ maint.result.action }}</span></span>
                  <span class="muted">前端耗时 {{ maint.result.elapsedMs }} ms</span>
                </div>
                <pre v-if="maint.result.sql" class="mono ts-sql">{{ maint.result.sql }}</pre>
                <div v-if="resultLabels.length && maint.result.rows.length" class="ts-result-table">
                  <table class="mini">
                    <thead>
                      <tr><th v-for="l in resultLabels" :key="l">{{ l || '—' }}</th></tr>
                    </thead>
                    <tbody>
                      <tr v-for="(row, ri) in maint.result.rows" :key="ri">
                        <td v-for="(l, ci) in resultLabels" :key="ci" class="mono ts-cell">{{ cellText(resultCell(row, resultLabels, ci)) }}</td>
                      </tr>
                    </tbody>
                  </table>
                  <div v-if="maint.result.rowCount > maint.result.rows.length" class="muted ts-sub">
                    共 {{ maint.result.rowCount }} 行，仅显示前 {{ maint.result.rows.length }} 行
                  </div>
                </div>
                <div v-else class="muted ts-sub">语句已执行成功（后端未返回结果行）</div>
              </template>
              <template v-else>
                <div class="ts-err" id="tsMRunErr">{{ maint.result.error }}</div>
                <pre v-if="maint.result.sql" class="mono ts-sql">{{ maint.result.sql }}</pre>
                <div class="muted ts-sub">前端耗时 {{ maint.result.elapsedMs || 0 }} ms</div>
              </template>
            </div>
          </div>

          <!-- 新建表空间 -->
          <div v-else>
            <div class="muted ts-create-note">
              真实调用 <span class="mono">POST /api/create/tablespace {connection_id, name, path}</span>；
              该接口后端当前仅支持 MySQL 方言（SQL Server 会返回后端原文「表空间语法是 MySQL 专有形式」）。
              下方 SQL 预览为 SQL Server 文件组方言（ALTER DATABASE … ADD FILEGROUP … ADD FILE … TO FILEGROUP）。
            </div>
            <div class="ts-grid ts-create-grid">
              <label class="field">表空间名
                <input class="inp mono" type="text" v-model="create.name" placeholder="ts_report" :disabled="create.busy">
              </label>
              <label class="field">数据文件路径
                <input class="inp mono" type="text" v-model="create.path" :placeholder="createDefaultPath" :disabled="create.busy">
              </label>
              <button type="button" class="btn run ts-run-btn" :disabled="create.busy" @click="doCreate">
                <span v-if="create.busy" class="spin"></span>
                <svg v-else class="ic"><use href="#i-check"/></svg>
                {{ create.busy ? '创建中…' : '执行创建' }}
              </button>
            </div>
            <div class="muted ts-preview-lbl">SQL 预览</div>
            <pre class="mono ts-sql" id="tsCSqlPreview">{{ createSqlPreview }}</pre>
            <div v-if="create.err" class="ts-err" id="tsCCreateErr">{{ create.err }}</div>
            <div v-if="create.result && create.result.ok" class="ts-result">
              <div class="ts-result-head">
                <span class="badge g">创建成功</span>
                <span class="mono">{{ create.result.name }}</span>
                <span class="muted">前端耗时 {{ create.result.elapsedMs }} ms</span>
              </div>
              <pre class="mono ts-sql">{{ create.result.sql }}</pre>
            </div>
            <div v-else-if="create.result && !create.result.ok && create.result.sql" class="ts-result">
              <pre class="mono ts-sql">{{ create.result.sql }}</pre>
            </div>
          </div>
        </div>
      </div>
    </div>
  </div>
</template>

<style scoped>
.ts-head { flex-wrap: wrap; gap: 8px; row-gap: 6px; }
.ts-api { overflow: hidden; text-overflow: ellipsis; white-space: nowrap; max-width: 100%; }
.ts-conn-field { flex-direction: row; align-items: center; gap: 6px; margin: 0; min-width: 0; max-width: 100%; }
.ts-lbl { font-size: 11.5px; white-space: nowrap; }
.ts-conn-sel { min-width: 220px; max-width: 100%; }
.ts-tabs { display: flex; gap: 6px; flex-wrap: wrap; margin-bottom: 10px; }
.ts-tab.on { background: var(--accent-soft); border-color: var(--accent); color: var(--fg); }
.ts-loading { padding: 10px 4px; }
.ts-err { color: var(--danger); font-size: 12px; white-space: pre-wrap; word-break: break-word; margin: 6px 0; font-family: inherit; }
.ts-sum { font-size: 12px; margin-bottom: 8px; }
.ts-sub { font-size: 11.5px; margin-top: 4px; }
.ts-tools { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; margin-bottom: 8px; }
.ts-search { max-width: 280px; width: 100%; min-width: 0; }
.ts-meta { font-size: 11.5px; }
.ts-more-row { display: flex; align-items: center; gap: 8px; margin-bottom: 6px; flex-wrap: wrap; }
.ts-table-wrap { overflow-x: auto; max-width: 100%; }
.ts-table { min-width: 620px; width: 100%; }
.ts-none { text-align: center; padding: 14px; }
.ts-name-link { border: 0; background: transparent; padding: 0; color: var(--fg); font: inherit; cursor: pointer; text-align: left; }
.ts-name-link:hover { color: var(--accent); text-decoration: underline; }
.ts-usage { display: flex; align-items: center; gap: 6px; }
.ts-pct { font-size: 10.5px; }
.ts-row-on td { background: var(--accent-soft); }
.ts-detail { margin-top: 12px; padding: 10px 12px; border: 1px solid var(--border-soft); border-radius: var(--r-md); background: var(--muted-2); }
.ts-detail-h { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; margin-bottom: 8px; }
.ts-detail-dl { display: grid; grid-template-columns: 84px minmax(0, 1fr); gap: 3px 10px; margin: 0 0 8px; font-size: 12px; }
.ts-detail-dl dt { color: var(--fg-dim); }
.ts-detail-dl dd { margin: 0; word-break: break-word; }
.ts-sql { margin: 6px 0 0; white-space: pre-wrap; word-break: break-word; font-size: 11.5px; background: var(--bg); border: 1px solid var(--border-soft); border-radius: 8px; padding: 8px; font-family: var(--font-mono); max-height: 420px; overflow: auto; max-width: 100%; }
.ts-grid { display: grid; grid-template-columns: repeat(auto-fit, minmax(200px, 1fr)); gap: 8px; align-items: end; }
.ts-run-btn { justify-content: center; }
.ts-hint { font-size: 11.5px; margin-top: 6px; }
.ts-result { margin-top: 12px; }
.ts-result-head { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; margin-bottom: 6px; }
.ts-result-table { overflow: auto; max-height: 360px; margin-top: 8px; max-width: 100%; }
.ts-result-table table { min-width: 320px; }
.ts-cell { font-size: 11.5px; }
.ts-create-note { font-size: 12px; margin-bottom: 10px; line-height: 1.5; }
.ts-create-grid { grid-template-columns: repeat(auto-fit, minmax(220px, 1fr)); }
.ts-preview-lbl { font-size: 11.5px; margin: 10px 0 4px; }
.ts-empty { display: flex; flex-direction: column; align-items: center; justify-content: center; gap: 6px; padding: 26px 12px; color: var(--fg-muted); text-align: center; font-size: 12px; }
.ts-empty .ic { width: 26px; height: 26px; color: var(--fg-dim); }
.ts-empty b { color: var(--fg); font-size: 12.5px; }

@media (max-width: 640px) {
  .ts-head { align-items: flex-start; }
  .ts-conn-field { width: 100%; }
  .ts-conn-sel { flex: 1; min-width: 0; width: auto; }
  .ts-grid { grid-template-columns: 1fr; }
  .ts-search { max-width: none; }
  .ts-tabs .btn { flex: 1 1 auto; justify-content: center; }
  .ts-table { min-width: 560px; }
  .ts-detail-dl { grid-template-columns: 72px minmax(0, 1fr); }
}
</style>
