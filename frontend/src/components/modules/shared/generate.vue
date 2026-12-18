<script setup>
import { reactive, computed, watch, onMounted, onBeforeUnmount } from 'vue'
import { S, ensureOpen, toast, askConfirm } from '../../../store'
import {
  GENS, PARAM_HINT, isSqlConn, connLabel,
  schemaNames, tableNames, defaultSchema, isIntStr,
  fmtErr, rawErr,
  fetchSchemas, fetchTables, fetchColumns,
  generateTable, listProfiles, saveProfile, deleteProfile,
  mapColumns, applyColumnSpec
} from './generate/generateApi'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

let alive = true
let started = false

/* ---------- 连接（仅 SQL 连接） ---------- */
const conns = computed(() => {
  const base = (S.connections || []).filter(c => c && c.id && isSqlConn(c))
  if (props.conn && props.conn.id && isSqlConn(props.conn) && !base.some(c => c.id === props.conn.id)) {
    return base.concat([props.conn])
  }
  return base
})

function findConn(id) {
  if (!id) return null
  return conns.value.find(c => c.id === id) || null
}

function pickConn() {
  const list = conns.value
  if (!list.length) return null
  if (props.conn && props.conn.id) {
    const f = list.find(c => c.id === props.conn.id)
    if (f) return f
  }
  if (S.curConnId) {
    const f = list.find(c => c.id === S.curConnId)
    if (f) return f
  }
  return list[0]
}

function makeState() {
  return {
    connId: '',
    schema: '',
    table: '',
    schemas: [],
    tables: [],
    cols: [],
    schemaState: 'loading', // loading | ready | error | empty
    tableState: 'idle',     // idle | loading | ready | error | empty
    colsState: 'idle',      // idle | loading | ready | error
    seqConn: 0,
    seqSchema: 0,
    seqTable: 0,
    seqRun: 0,
    busy: false,
    busyKind: '',
    profiles: [],
    profilesLoaded: false,
    profilesBusy: false,
    profilesState: 'loading', // loading | ready | error
    selectedProfile: '',
    pendingCols: null,
    pendingTable: '',
    metaErr: '',
    err: '',
    profErr: '',
    rows: '100',
    seed: '0',
    batch: '200',
    sampleLim: '10',
    truncate: false,
    useTx: true,
    coe: false,
    profileName: '',
    profileSaving: false,
    outState: 'idle', // idle | loading | error | result
    result: null
  }
}

/* 参考页把状态挂在 tab._gnReal 上，切换模块再回来时保留输入与选择 */
let st
try {
  if (props.tab && props.tab._gnReal && typeof props.tab._gnReal === 'object' &&
      'connId' in props.tab._gnReal && Array.isArray(props.tab._gnReal.schemas)) {
    st = props.tab._gnReal
  }
} catch (e) {}
if (!st) {
  st = reactive(makeState())
  try { if (props.tab) props.tab._gnReal = st } catch (e) {}
}

/* ---------- 占位文案 ---------- */
const schemaPlaceholder = computed(() => {
  if (st.schemaState === 'error') return '—'
  if (st.schemaState === 'empty') return '（无数据库）'
  if (st.schemaState === 'loading' || !st.schemas.length) return '加载中…'
  return ''
})

const tablePlaceholder = computed(() => {
  if (st.tableState === 'loading') return '加载中…'
  if (st.tableState === 'error') return '—'
  if (st.tableState === 'empty') return '（无表）'
  if (!st.schema) return '请先选择数据库'
  return ''
})

const colsPlaceholder = computed(() => {
  if (st.colsState === 'loading') return '加载列中…'
  if (st.colsState === 'error') return '加载失败'
  if (!st.table) return '请选择表'
  if (!st.cols.length) return '该表没有列'
  return ''
})

const colCountText = computed(() => st.cols.length ? ('共 ' + st.cols.length + ' 列') : '')

const profileSelectValue = computed(() => {
  if (st.profilesState === 'error') return ''
  if (st.profilesState === 'loading' && !st.profilesLoaded) return ''
  return st.selectedProfile
})

/* ---------- 错误设置 ---------- */
function setMetaErr(m) { st.metaErr = m || '' }
function setErr(m) { st.err = m || '' }
function setProfErr(m) { st.profErr = m || '' }

function setLastGenerate(info) {
  try { window.__uvLastGenerate = info } catch (e) {}
}

/* ---------- 元数据加载 ---------- */
async function loadSchemasFor(connId) {
  const conn = findConn(connId)
  if (!conn) { setMetaErr('未找到连接'); return }
  const seq = ++st.seqConn
  ++st.seqSchema
  ++st.seqTable
  st.schemas = []
  st.schema = ''
  st.tables = []
  st.table = ''
  st.cols = []
  st.schemaState = 'loading'
  st.tableState = 'idle'
  st.colsState = 'idle'
  st.pendingCols = null
  st.pendingTable = ''
  setMetaErr('')
  try {
    const cid = String(await ensureOpen(conn))
    if (!alive || seq !== st.seqConn) return
    const j = await fetchSchemas(cid)
    if (!alive || seq !== st.seqConn) return
    if (!j || j.ok !== true) {
      setMetaErr('加载数据库列表失败：' + rawErr(j, '请求失败'))
      st.schemaState = 'error'
      return
    }
    const names = schemaNames(j.schemas)
    st.schemas = names
    if (!names.length) {
      st.schemaState = 'empty'
      return
    }
    st.schemaState = 'ready'
    const def = defaultSchema(conn, j.schemas, S.treeCurDb)
    st.schema = def
    await loadTablesFor()
  } catch (e) {
    if (!alive || seq !== st.seqConn) return
    setMetaErr('加载数据库列表失败：' + fmtErr(e))
    st.schemaState = 'error'
  }
}

async function loadTablesFor() {
  const conn = findConn(st.connId)
  if (!conn || !st.schema) return
  const schema = st.schema
  const seq = ++st.seqSchema
  ++st.seqTable
  st.tables = []
  st.table = ''
  st.cols = []
  st.tableState = 'loading'
  st.colsState = 'idle'
  setMetaErr('')
  try {
    const cid = String(await ensureOpen(conn))
    if (!alive || seq !== st.seqSchema) return
    const j = await fetchTables(cid, schema)
    if (!alive || seq !== st.seqSchema) return
    if (!j || j.ok !== true) {
      setMetaErr('加载表列表失败：' + rawErr(j, '请求失败'))
      st.tableState = 'error'
      return
    }
    const names = tableNames(j.tables)
    st.tables = names
    if (!names.length) {
      st.tableState = 'empty'
      if (st.pendingTable) {
        st.pendingCols = null
        st.pendingTable = ''
      }
      return
    }
    let pick = names[0]
    if (st.pendingTable) {
      if (names.indexOf(st.pendingTable) >= 0) {
        pick = st.pendingTable
      } else {
        const miss = st.pendingTable
        st.pendingCols = null
        st.pendingTable = ''
        setProfErr('Profile 中的表 ' + miss + ' 不存在')
      }
    }
    st.table = pick
    st.tableState = 'ready'
    await loadColsFor()
  } catch (e) {
    if (!alive || seq !== st.seqSchema) return
    setMetaErr('加载表列表失败：' + fmtErr(e))
    st.tableState = 'error'
  }
}

async function loadColsFor() {
  const conn = findConn(st.connId)
  if (!conn || !st.schema || !st.table) return
  const schema = st.schema
  const table = st.table
  const seq = ++st.seqTable
  st.cols = []
  st.colsState = 'loading'
  setErr('')
  try {
    const cid = String(await ensureOpen(conn))
    if (!alive || seq !== st.seqTable) return
    const j = await fetchColumns(cid, schema, table)
    if (!alive || seq !== st.seqTable) return
    if (!j || j.ok !== true) {
      setMetaErr('加载列失败：' + rawErr(j, '请求失败'))
      st.colsState = 'error'
      return
    }
    st.cols = mapColumns(j.columns)
    st.colsState = 'ready'
    if (st.pendingCols && (!st.pendingTable || st.pendingTable === table)) {
      applyLoadedCols(st.pendingCols)
    }
  } catch (e) {
    if (!alive || seq !== st.seqTable) return
    setMetaErr('加载列失败：' + fmtErr(e))
    st.colsState = 'error'
  }
}

function applyLoadedCols(colsSpec) {
  if (!Array.isArray(colsSpec)) return
  applyColumnSpec(st.cols, colsSpec)
  st.pendingCols = null
  st.pendingTable = ''
}

/* ---------- 组装请求体 ---------- */
function buildSpec() {
  if (!st.schema || !st.table) throw new Error('请先选择表')
  const rows = isIntStr(st.rows)
  if (rows === null) throw new Error('rows 必须是整数')
  if (rows < 1 || rows > 100000) throw new Error('rows 必须在 1..100000 之间')
  const seed = isIntStr(st.seed)
  if (seed === null) throw new Error('seed 必须是整数')
  if (seed < 0) throw new Error('seed 必须 >= 0')
  const batch = isIntStr(st.batch)
  if (batch === null) throw new Error('batch_size 必须是整数')
  if (batch < 1 || batch > 5000) throw new Error('batch_size 必须在 1..5000 之间')
  const sampleLim = isIntStr(st.sampleLim)
  if (sampleLim === null) throw new Error('sample_limit 必须是整数')
  if (sampleLim < 0 || sampleLim > 100) throw new Error('sample_limit 必须在 0..100 之间')
  const payload = []
  for (let i = 0; i < st.cols.length; i++) {
    const c = st.cols[i]
    const raw = String(c.params || '{}').trim() || '{}'
    let parsed
    try { parsed = JSON.parse(raw) } catch (e) {
      throw new Error('列 ' + c.name + ' 的参数不是合法 JSON：' + fmtErr(e))
    }
    if (!parsed || typeof parsed !== 'object' || Array.isArray(parsed)) {
      throw new Error('列 ' + c.name + ' 的参数不是合法 JSON：必须是 JSON 对象')
    }
    const npRaw = String(c.nullPercent == null ? '' : c.nullPercent)
    const np = npRaw.trim() === '' ? 0 : Number(npRaw)
    if (!isFinite(np) || np < 0 || np > 100) {
      throw new Error('列 ' + c.name + ' 的 null_percent 必须在 0..100 之间')
    }
    if (c.pk && np > 0) {
      throw new Error('列 ' + c.name + ' 是主键，null_percent 必须为 0')
    }
    const item = {}
    Object.keys(parsed).forEach(k => {
      if (k === 'name' || k === 'generator') return
      item[k] = parsed[k]
    })
    item.name = c.name
    item.generator = String(c.generator == null ? '' : c.generator)
    item.unique = !!c.unique
    item.null_percent = np
    payload.push(item)
  }
  return {
    schema: st.schema,
    table: st.table,
    rows: rows,
    seed: seed,
    batch_size: batch,
    sample_limit: sampleLim,
    truncate: !!st.truncate,
    use_transaction: !!st.useTx,
    continue_on_error: !!st.coe,
    columns: payload
  }
}

/* ---------- 预览 / 生成 ---------- */
function renderResult(j, dry, yms) {
  const colNames = Array.isArray(j.column_names) ? j.column_names.map(x => String(x == null ? '' : x)) : []
  const sample = Array.isArray(j.sample) ? j.sample : []
  let names = colNames
  if (!names.length && sample.length && sample[0] && typeof sample[0] === 'object') {
    names = Object.keys(sample[0])
  }
  const colCountVal = j.columns != null ? j.columns : names.length
  const rowsReq = j.rows_requested != null ? j.rows_requested : 0
  const rowsIns = j.rows_inserted != null ? j.rows_inserted : 0
  const el = j.elapsed_ms != null ? j.elapsed_ms : '?'
  const isDry = !!dry || !!j.dry_run
  st.result = {
    isDry: isDry,
    schemaTable: String(j.schema || st.schema || '') + '.' + String(j.table || st.table || ''),
    rowsRequested: String(rowsReq == null ? '' : rowsReq),
    rowsInserted: String(rowsIns == null ? '' : rowsIns),
    columns: String(colCountVal == null ? '' : colCountVal),
    elapsed: String(el),
    frontMs: String(yms),
    names: names,
    sample: sample,
    errors: Array.isArray(j.errors) ? j.errors.map(x => String(x == null ? '' : x)) : []
  }
  st.outState = 'result'
}

async function doGenerate(dry) {
  if (st.busy) return
  setErr('')
  const conn = findConn(st.connId)
  if (!conn) { setErr('未找到连接'); return }
  let spec
  try { spec = buildSpec() } catch (e) { setErr(fmtErr(e)); return }
  const seq = ++st.seqRun
  st.busy = true
  st.busyKind = dry ? 'preview' : 'run'
  st.outState = 'loading'
  st.result = null
  let t0 = 0
  try {
    const cid = String(await ensureOpen(conn))
    if (!alive || seq !== st.seqRun) return
    const body = {
      connection_id: cid,
      schema: spec.schema,
      table: spec.table,
      rows: spec.rows,
      seed: spec.seed,
      batch_size: spec.batch_size,
      sample_limit: spec.sample_limit,
      truncate: spec.truncate,
      use_transaction: spec.use_transaction,
      continue_on_error: spec.continue_on_error,
      dry_run: !!dry,
      columns: spec.columns
    }
    t0 = Date.now()
    const j = await generateTable(body)
    if (!alive || seq !== st.seqRun) return
    const yms = t0 ? (Date.now() - t0) : 0
    if (!j || j.ok !== true) {
      const msg = rawErr(j, '数据生成失败')
      setErr(msg)
      st.outState = 'error'
      st.result = null
      setLastGenerate({ ok: false, error: msg, at: Date.now() })
      toast('数据生成失败：' + msg.slice(0, 120), 'i-x')
      return
    }
    renderResult(j, dry, yms)
    const sample = Array.isArray(j.sample) ? j.sample : []
    const names = Array.isArray(j.column_names) ? j.column_names : []
    const colsNum = j.columns != null ? j.columns : names.length
    const isDry = !!dry || !!j.dry_run
    const last = {
      ok: true,
      rows_requested: j.rows_requested != null ? j.rows_requested : spec.rows,
      rows_inserted: j.rows_inserted != null ? j.rows_inserted : 0,
      dry_run: isDry,
      elapsed_ms: j.elapsed_ms,
      columns: colsNum,
      sample_rows: sample.length,
      at: Date.now()
    }
    setLastGenerate(last)
    toast((isDry ? '预览完成' : '数据生成完成') + '：请求 ' + String(last.rows_requested) +
      ' 行 / 写入 ' + String(last.rows_inserted) + ' 行', 'i-check')
  } catch (e) {
    if (!alive || seq !== st.seqRun) return
    const msg = fmtErr(e)
    setErr(msg)
    st.outState = 'error'
    st.result = null
    setLastGenerate({ ok: false, error: msg, at: Date.now() })
    toast('数据生成失败：' + msg.slice(0, 120), 'i-x')
  } finally {
    if (alive && seq === st.seqRun) {
      st.busy = false
      st.busyKind = ''
    }
  }
}

/* ---------- Profile 管理 ---------- */
function renderProfiles() {
  if (!st.profiles.length) {
    st.selectedProfile = ''
    return
  }
  const names = st.profiles.map(x => String((x && x.name) == null ? '' : x.name))
  if (names.indexOf(st.selectedProfile) < 0) st.selectedProfile = names[0] || ''
}

async function loadProfiles() {
  if (st.profilesBusy) return
  st.profilesBusy = true
  setProfErr('')
  try {
    const j = await listProfiles()
    if (!alive) return
    if (!j || j.ok !== true) {
      st.profilesState = 'error'
      setProfErr('加载 Profile 失败：' + rawErr(j, '请求失败'))
      return
    }
    st.profiles = Array.isArray(j.profiles) ? j.profiles : []
    st.profilesLoaded = true
    st.profilesState = 'ready'
    renderProfiles()
  } catch (e) {
    if (!alive) return
    st.profilesState = 'error'
    setProfErr('加载 Profile 失败：' + fmtErr(e))
  } finally {
    if (alive) st.profilesBusy = false
  }
}

async function onSaveProfile() {
  if (st.profileSaving) return
  const name = String(st.profileName || '').trim()
  if (!name) { setProfErr('请输入 Profile 名称'); return }
  let spec
  try { spec = buildSpec() } catch (e) { setProfErr(fmtErr(e)); return }
  st.profileSaving = true
  setProfErr('')
  try {
    const j = await saveProfile(name, spec)
    if (!alive) return
    if (!j || j.ok !== true) {
      const msg = rawErr(j, '保存 Profile 失败')
      setProfErr(msg)
      toast('保存 Profile 失败：' + msg.slice(0, 120), 'i-x')
      return
    }
    st.selectedProfile = String(j.name || name)
    toast('已保存 Profile：' + st.selectedProfile, 'i-check')
    loadProfiles()
  } catch (e) {
    if (!alive) return
    const msg = fmtErr(e)
    setProfErr(msg)
    toast('保存 Profile 失败：' + msg.slice(0, 120), 'i-x')
  } finally {
    if (alive) st.profileSaving = false
  }
}

function onLoadProfile() {
  const name = st.selectedProfile
  if (!name) { setProfErr('请选择要载入的 Profile'); return }
  let prof = null
  for (let i = 0; i < st.profiles.length; i++) {
    if (st.profiles[i] && String(st.profiles[i].name == null ? '' : st.profiles[i].name) === name) {
      prof = st.profiles[i]
      break
    }
  }
  if (!prof) { setProfErr('未找到 Profile：' + name); return }
  let spec = prof.spec
  if (typeof spec === 'string') {
    try { spec = JSON.parse(spec) } catch (e) {
      setProfErr('Profile 内容不是合法 JSON：' + fmtErr(e))
      return
    }
  }
  if (!spec || typeof spec !== 'object' || Array.isArray(spec)) {
    setProfErr('Profile 内容格式无效')
    return
  }
  setProfErr('')
  setErr('')
  if (spec.rows != null) st.rows = String(spec.rows)
  if (spec.seed != null) st.seed = String(spec.seed)
  if (spec.batch_size != null) st.batch = String(spec.batch_size)
  if (spec.sample_limit != null) st.sampleLim = String(spec.sample_limit)
  st.truncate = !!spec.truncate
  st.useTx = spec.use_transaction != null ? !!spec.use_transaction : true
  st.coe = !!spec.continue_on_error
  st.selectedProfile = name
  const savedCols = Array.isArray(spec.columns) ? spec.columns : []
  const wantSchema = spec.schema == null ? '' : String(spec.schema)
  const wantTable = spec.table == null ? '' : String(spec.table)
  if (wantSchema && wantSchema !== st.schema && st.schemas.indexOf(wantSchema) >= 0) {
    st.pendingCols = savedCols
    st.pendingTable = wantTable
    st.schema = wantSchema
    loadTablesFor()
  } else if (wantTable && wantTable !== st.table && st.tables.indexOf(wantTable) >= 0) {
    st.pendingCols = savedCols
    st.pendingTable = wantTable
    st.table = wantTable
    loadColsFor()
  } else {
    st.pendingCols = savedCols
    st.pendingTable = ''
    applyLoadedCols(savedCols)
  }
  toast('已载入 Profile：' + name, 'i-check')
}

async function onDeleteProfile() {
  const name = st.selectedProfile
  if (!name) { setProfErr('请选择要删除的 Profile'); return }
  let yes = false
  try {
    const message = '将删除已保存的数据生成 Profile：' + name + '，不可撤销。'
    yes = await askConfirm({
      action: '删除生成 Profile',
      title: '确认删除 Profile？',
      target: name,
      msg: message,
      message: message,
      okText: '确认删除',
      danger: true
    })
  } catch (e) {
    yes = false
  }
  if (!yes || !alive) return
  setProfErr('')
  try {
    const j = await deleteProfile(name)
    if (!alive) return
    if (!j || j.ok !== true) {
      const msg = rawErr(j, '删除 Profile 失败')
      setProfErr(msg)
      toast('删除 Profile 失败：' + msg.slice(0, 120), 'i-x')
      return
    }
    toast('已删除 Profile：' + name, 'i-check')
    if (st.selectedProfile === name) st.selectedProfile = ''
    loadProfiles()
  } catch (e) {
    if (!alive) return
    const msg = fmtErr(e)
    setProfErr(msg)
    toast('删除 Profile 失败：' + msg.slice(0, 120), 'i-x')
  }
}

/* ---------- 交互 ---------- */
function onConnChange(val) {
  st.connId = val || ''
  st.pendingCols = null
  st.pendingTable = ''
  loadSchemasFor(st.connId)
}

function onSchemaChange(val) {
  st.schema = val || ''
  st.pendingCols = null
  st.pendingTable = ''
  loadTablesFor()
}

function onTableChange(val) {
  st.table = val || ''
  st.pendingCols = null
  st.pendingTable = ''
  loadColsFor()
}

function onReload() {
  const c = findConn(st.connId)
  if (c) loadSchemasFor(st.connId)
  else setMetaErr('未找到连接')
}

function initPage() {
  if (!alive || !conns.value.length) return
  const chosen = findConn(st.connId) || pickConn()
  if (!chosen) return
  st.connId = chosen.id
  started = true
  loadSchemasFor(st.connId)
  if (st.profiles.length) renderProfiles()
  loadProfiles()
}

watch(() => conns.value.map(c => c.id).join('|'), () => {
  if (!alive || !conns.value.length) return
  if (!started) {
    initPage()
    return
  }
  if (st.connId && !findConn(st.connId)) {
    const chosen = pickConn()
    if (chosen) {
      st.connId = chosen.id
      loadSchemasFor(st.connId)
    }
  }
})

onMounted(() => {
  alive = true
  st.metaErr = ''
  st.err = ''
  st.profErr = ''
  st.outState = 'idle'
  st.result = null
  st.busy = false
  st.busyKind = ''
  if (st.profilesState === 'error') st.profilesState = st.profiles.length ? 'ready' : 'loading'
  initPage()
})

onBeforeUnmount(() => {
  alive = false
  started = false
  st.seqConn++
  st.seqSchema++
  st.seqTable++
  st.seqRun++
  st.busy = false
  st.busyKind = ''
  st.profilesBusy = false
  st.profileSaving = false
  if (st.outState === 'loading') st.outState = 'idle'
})
</script>

<template>
  <div class="pane active" role="tabpanel" :data-tab="tab && tab.id">
    <div class="pane-body">
      <div v-if="!conns.length" class="muted">没有可用的 SQL 连接</div>
      <template v-else>
        <div class="muted" style="font-size:12px;margin-bottom:8px">真实 POST /api/generate/table · GET/POST /api/profiles · 仅 SQL 连接（Redis / MongoDB 不支持数据生成）</div>
        <div class="card">
          <div class="card-h">
            <svg class="ic" aria-hidden="true"><use href="#i-plus-tab"/></svg>数据生成
            <span class="muted">POST /api/generate/table</span>
            <span class="spacer"></span>
            <span class="muted">仅 SQL 引擎</span>
          </div>
          <div class="card-b">
            <div style="display:flex;gap:10px;flex-wrap:wrap;align-items:flex-end">
              <label class="field">连接
                <select id="gnConn" class="inp" style="min-width:190px;max-width:100%" :value="st.connId"
                        @change="onConnChange($event.target.value)">
                  <option v-for="c in conns" :key="c.id" :value="c.id">{{ connLabel(c) }}</option>
                </select>
              </label>
              <label class="field">数据库 / 模式
                <select id="gnSchema" class="inp" style="min-width:150px;max-width:100%" :value="st.schema"
                        :disabled="!st.schemas.length" @change="onSchemaChange($event.target.value)">
                  <option v-if="!st.schemas.length" value="">{{ schemaPlaceholder }}</option>
                  <option v-for="s in st.schemas" :key="s" :value="s">{{ s }}</option>
                </select>
              </label>
              <label class="field">表
                <select id="gnTable" class="inp" style="min-width:170px;max-width:100%" :value="st.table"
                        :disabled="!st.tables.length" @change="onTableChange($event.target.value)">
                  <option v-if="!st.tables.length" value="">{{ tablePlaceholder }}</option>
                  <option v-for="t in st.tables" :key="t" :value="t">{{ t }}</option>
                </select>
              </label>
              <button type="button" class="btn ghost" id="gnReload" @click="onReload">
                <svg class="ic" aria-hidden="true"><use href="#i-refresh"/></svg>刷新元数据
              </button>
            </div>
            <div id="gnMetaErr" class="gn-err" :class="{ on: !!st.metaErr }">{{ st.metaErr }}</div>
          </div>
        </div>
        <div class="card" style="margin-top:12px">
          <div class="card-h">
            <svg class="ic" aria-hidden="true"><use href="#i-key"/></svg>列配置
            <span class="muted">GET /api/meta/columns</span>
            <span class="spacer"></span>
            <span id="gnColCount" class="muted">{{ colCountText }}</span>
          </div>
          <div class="card-b">
            <div class="gn-colwrap">
              <table class="mini gn-cols">
                <thead>
                  <tr>
                    <th>列名</th>
                    <th>类型</th>
                    <th style="width:200px">生成器</th>
                    <th>参数（JSON）</th>
                    <th style="width:56px;text-align:center">唯一</th>
                    <th style="width:110px">null_percent</th>
                  </tr>
                </thead>
                <tbody id="gnColsBody">
                  <tr v-if="colsPlaceholder"><td colspan="6" class="muted">{{ colsPlaceholder }}</td></tr>
                  <template v-else>
                    <tr v-for="(c, idx) in st.cols" :key="c.name + ':' + idx" :data-idx="idx">
                      <td class="mono">
                        {{ c.name }}<span v-if="c.pk" class="muted" style="font-size:10px"> PK</span>
                      </td>
                      <td class="mono dim" style="font-size:11px">{{ c.type || c.data_type || '' }}</td>
                      <td>
                        <select class="inp gn-gen" style="width:100%" v-model="c.generator">
                          <option value="">auto（按类型/列名）</option>
                          <option v-for="g in GENS" :key="g" :value="g">{{ g }}</option>
                        </select>
                      </td>
                      <td><input class="inp gn-params" v-model="c.params" spellcheck="false"></td>
                      <td style="text-align:center"><input type="checkbox" class="gn-unique" v-model="c.unique"></td>
                      <td><input class="inp gn-nullpct" type="number" min="0" max="100" step="1" v-model="c.nullPercent" style="width:74px"></td>
                    </tr>
                  </template>
                </tbody>
              </table>
            </div>
            <div class="muted" style="font-size:11px;margin-top:6px">{{ PARAM_HINT }}</div>
          </div>
        </div>
        <div class="card" style="margin-top:12px">
          <div class="card-h">
            <svg class="ic" aria-hidden="true"><use href="#i-play"/></svg>生成选项与执行
            <span class="spacer"></span>
            <span class="muted">seed 可复现随机数据</span>
          </div>
          <div class="card-b">
            <div class="gn-opts">
              <label class="field">rows<input class="inp" id="gnRows" type="number" min="1" max="100000" step="1" v-model="st.rows" style="width:110px"></label>
              <label class="field">seed<input class="inp" id="gnSeed" type="number" min="0" step="1" v-model="st.seed" style="width:96px"></label>
              <label class="field">batch_size<input class="inp" id="gnBatch" type="number" min="1" max="5000" step="1" v-model="st.batch" style="width:100px"></label>
              <label class="field">sample_limit<input class="inp" id="gnSampleLim" type="number" min="0" max="100" step="1" v-model="st.sampleLim" style="width:96px"></label>
              <label class="sw"><input type="checkbox" id="gnTruncate" v-model="st.truncate">truncate 先清空</label>
              <label class="sw"><input type="checkbox" id="gnTx" v-model="st.useTx">use_transaction</label>
              <label class="sw"><input type="checkbox" id="gnCoe" v-model="st.coe">continue_on_error</label>
            </div>
            <div class="gn-profs">
              <label class="field">已保存 Profile
                <select id="gnProfiles" class="inp" style="min-width:170px;max-width:100%" :value="profileSelectValue"
                        @change="st.selectedProfile = $event.target.value">
                  <option v-if="st.profilesState === 'loading' && !st.profilesLoaded" value="">加载中…</option>
                  <option v-else-if="st.profilesState === 'error'" value="">加载失败</option>
                  <option v-else-if="!st.profiles.length" value="">（暂无 Profile）</option>
                  <template v-else>
                    <option v-for="(p, pi) in st.profiles" :key="(p && p.name) || pi" :value="p && p.name">{{ p && p.name }}</option>
                  </template>
                </select>
              </label>
              <button type="button" class="btn ghost" id="gnProfLoad" @click="onLoadProfile">载入</button>
              <button type="button" class="btn ghost" id="gnProfDel" @click="onDeleteProfile">删除</button>
              <label class="field">Profile 名称
                <input class="inp" id="gnProfName" placeholder="如 gen_users_fake" autocomplete="off"
                       v-model="st.profileName" style="width:170px">
              </label>
              <button type="button" class="btn ghost" id="gnSaveProf" :disabled="st.profileSaving" @click="onSaveProfile">
                <template v-if="st.profileSaving"><span class="spin"></span>保存中…</template>
                <template v-else><svg class="ic" aria-hidden="true"><use href="#i-copy"/></svg>保存 Profile…</template>
              </button>
            </div>
            <div id="gnProfErr" class="gn-err" :class="{ on: !!st.profErr }">{{ st.profErr }}</div>
            <div id="gnErr" class="gn-err" :class="{ on: !!st.err }">{{ st.err }}</div>
            <div class="preview-actions">
              <button type="button" class="btn ghost" id="gnPreview" :disabled="st.busy" @click="doGenerate(true)">
                <template v-if="st.busy && st.busyKind === 'preview'"><span class="spin"></span>预览中…</template>
                <template v-else><svg class="ic" aria-hidden="true"><use href="#i-play"/></svg>预览样本（dry_run）</template>
              </button>
              <button type="button" class="btn run" id="gnRun" :disabled="st.busy" @click="doGenerate(false)">
                <template v-if="st.busy && st.busyKind === 'run'"><span class="spin"></span>生成中…</template>
                <template v-else><svg class="ic" aria-hidden="true"><use href="#i-plus-tab"/></svg>生成数据（写库）</template>
              </button>
            </div>
            <div id="gnOut" class="gn-out">
              <template v-if="st.outState === 'result' && st.result">
                <div class="gn-summary">
                  <b>{{ st.result.isDry ? 'dry_run（未写库）' : '已写入' }}</b> · {{ st.result.schemaTable }} · 请求 {{ st.result.rowsRequested }} 行 / 实际写入 {{ st.result.rowsInserted }} 行 · {{ st.result.columns }} 列 · 后端耗时 {{ st.result.elapsed }} ms · 前端 {{ st.result.frontMs }} ms
                </div>
                <div v-if="st.result.sample.length && st.result.names.length" class="gn-tblwrap">
                  <table class="mini">
                    <thead>
                      <tr>
                        <th v-for="n in st.result.names" :key="n" class="mono">{{ n }}</th>
                      </tr>
                    </thead>
                    <tbody>
                      <tr v-for="(r, ri) in st.result.sample" :key="ri">
                        <td v-for="n in st.result.names" :key="n" :class="r && r[n] != null ? 'mono' : 'dim'">{{ r && r[n] != null ? String(r[n]) : 'NULL' }}</td>
                      </tr>
                    </tbody>
                  </table>
                </div>
                <div v-else-if="!st.result.sample.length" class="muted" style="font-size:12px">样本为空（sample_limit=0 或后端未返回样本行）。</div>
                <div v-if="st.result.errors.length" class="gn-warn">
                  <b>后端返回 {{ st.result.errors.length }} 条错误：</b>
                  <div v-for="(er, ei) in st.result.errors" :key="ei">{{ er }}</div>
                </div>
              </template>
              <div v-else-if="st.outState === 'loading'" class="muted" style="font-size:12px">请求中…</div>
              <div v-else-if="st.outState === 'error'" class="muted" style="font-size:12px">生成失败，未渲染样本。</div>
              <div v-else class="muted" style="font-size:12px">请选择表并点击「预览样本（dry_run）」或「生成数据（写库）」。</div>
            </div>
          </div>
        </div>
      </template>
    </div>
  </div>
</template>

<style>
.gn-colwrap{overflow:auto;max-width:100%}
.gn-cols{min-width:760px}
.gn-cols .gn-params{width:100%;min-width:180px;font-family:var(--font-mono);font-size:11px}
.gn-cols .gn-gen{min-width:150px}
.gn-opts{display:flex;gap:10px;flex-wrap:wrap;align-items:flex-end;margin-top:10px}
.gn-opts .field{min-width:100px}
.gn-profs{display:flex;gap:10px;flex-wrap:wrap;align-items:flex-end;margin-top:10px;padding-top:10px;border-top:1px solid var(--border-soft)}
.gn-profs .field{min-width:120px}
.gn-err{color:var(--danger);font-size:12px;white-space:pre-wrap;display:none;margin:8px 0}
.gn-err.on{display:block}
.gn-out{margin-top:10px}
.gn-summary{font-size:12px;color:var(--fg-muted);margin:6px 0}
.gn-tblwrap{overflow:auto;max-width:100%}
.gn-warn{color:var(--warn);background:color-mix(in srgb,var(--warn) 12%,transparent);border:1px solid color-mix(in srgb,var(--warn) 35%,transparent);border-radius:8px;padding:8px;margin-top:8px;font-size:12px;white-space:pre-wrap;word-break:break-word}
</style>
