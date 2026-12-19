<script setup>
import { ref, reactive, computed, watch, nextTick, onMounted, onBeforeUnmount } from 'vue'
import { S, ensureOpen, toast } from '../../../store'
import {
  txt, fmtErr, rawErr,
  fetchCharts, fetchChart, saveChart, deleteChart,
  fetchDashboards, saveDashboard, deleteDashboard as apiDeleteDashboard,
  queryBi, fetchSchemaList, fetchTableList, fetchColumnList
} from './bi/biApi'
import {
  METRIC_FNS, WHERE_OPS, CHART_TYPES, SQL_DEFAULT,
  getLastBiConnId, setLastBiConnId, isSqlConn, fmtTime,
  specOf, chartSummary, widgetChartName,
  cellDisplay, colLabel, resultInfo, copySqlText
} from './bi/biHelpers'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

let alive = true
let inited = false
let listSeq = 0
let dashListSeq = 0
let chartRunSeq = 0
let dashRunSeq = 0
let buildRunSeq = 0
let buildSchemaSeq = 0
let buildTableSeq = 0
let buildColSeq = 0
let editSeq = 0

/* ---------- 连接（仅 SQL） ---------- */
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

function pickInitialConn() {
  const list = conns.value
  if (!list.length) return null
  const prev = getLastBiConnId()
  if (prev) {
    const f = list.find(c => c.id === prev)
    if (f) return f
  }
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

const initialChosen = pickInitialConn()
const lastConnId = ref(initialChosen ? initialChosen.id : '')
if (initialChosen) setLastBiConnId(initialChosen.id)

function getConn() {
  return findConn(lastConnId.value)
}

/* ---------- 页签 ---------- */
const activeTab = ref('charts')
function switchTab(name) {
  activeTab.value = name
  if (buildMeta.metaConnId !== null && lastConnId.value !== buildMeta.metaConnId) {
    editSeq++
    buildErr.value = ''
    loadBuildMetaChain()
  }
}

/* ---------- 二次确认弹窗（与参考页 uvConfirm 一致） ---------- */
const confirmState = reactive({
  open: false,
  action: '',
  title: '',
  target: '',
  message: '',
  detail: '',
  okText: '确认执行',
  danger: true,
  ack: false,
  resolve: null
})
const confirmAckEl = ref(null)

function showConfirm(opts) {
  opts = opts || {}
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
      try { if (confirmAckEl.value) confirmAckEl.value.focus() } catch (e) {}
    })
  })
}

function closeConfirm(yes) {
  const fn = confirmState.resolve
  confirmState.resolve = null
  confirmState.open = false
  if (fn) fn(!!yes)
}

/* ---------- 图表列表 ---------- */
const charts = reactive({ items: [], stat: '', err: '', loading: false, loaded: false })
const buildName = ref('图表 1')
const buildNameEdited = ref(false)
const runningMap = reactive({})
const deletingChart = ref('')

function findChartItem(name) {
  return (charts.items || []).find(c => c && txt(c.name) === name) || null
}

function chartTypeOf(c) {
  return txt(specOf(c).chart_type) || 'table'
}

function chartTitleOf(c) {
  return txt(specOf(c).title)
}

const chartsShown = computed(() => (charts.items || []).slice(0, 200))

async function loadCharts() {
  const my = ++listSeq
  charts.err = ''
  charts.stat = '加载中…'
  const t0 = Date.now()
  try {
    const j = (await fetchCharts()) || {}
    if (!alive || my !== listSeq) return
    charts.loaded = true
    if (j.ok !== true) {
      charts.items = []
      charts.stat = '加载失败'
      charts.err = rawErr(j, '加载图表失败')
      return
    }
    charts.items = Array.isArray(j.items) ? j.items : []
    const elapsed = Date.now() - t0
    charts.stat = '共 ' + charts.items.length + ' 个图表 · 耗时 ' + elapsed + 'ms'
    if (!buildNameEdited.value) buildName.value = '图表 ' + (charts.items.length + 1)
  } catch (e) {
    if (!alive || my !== listSeq) return
    charts.loaded = true
    charts.items = []
    charts.stat = '加载失败'
    charts.err = fmtErr(e)
  }
}

/* ---------- 图表运行 ---------- */
const chartRun = reactive({
  state: 'idle', // idle | loading | ok | err
  name: '',
  stats: '',
  error: '',
  errorSql: '',
  info: null,
  shown: 200
})

async function runSavedChart(name) {
  if (runningMap[name]) return
  const conn = getConn()
  if (!conn) { charts.err = '未选择有效连接'; return }
  const my = ++chartRunSeq
  const t0 = Date.now()
  runningMap[name] = true
  charts.err = ''
  chartRun.state = 'loading'
  const spec = specOf(findChartItem(name))
  const chartType = txt(spec.chart_type) || 'table'
  try {
    const cid = await ensureOpen(conn)
    const j = (await queryBi({ connection_id: cid, chart_name: name })) || {}
    if (!alive) return
    const frontMs = Date.now() - t0
    if (my !== chartRunSeq) return
    chartRun.name = name
    if (j.ok !== true) {
      const msg = rawErr(j, '查询失败')
      chartRun.state = 'err'
      chartRun.error = msg
      chartRun.errorSql = (j.sql != null) ? txt(j.sql) : ''
      return
    }
    const rows = Array.isArray(j.rows) ? j.rows : []
    const count = (j.count != null && isFinite(Number(j.count))) ? Number(j.count) : rows.length
    const elapsed = (j.elapsed_ms == null) ? '—' : String(j.elapsed_ms)
    chartRun.stats = count + ' 行 · 后端 ' + elapsed + 'ms · 前端 ' + frontMs + 'ms'
    chartRun.info = resultInfo(j, { compact: false, chartType: chartType, frontMs: frontMs, hideStats: true })
    chartRun.shown = Math.min(rows.length, 200)
    chartRun.error = ''
    chartRun.errorSql = ''
    chartRun.state = 'ok'
  } catch (e) {
    if (!alive) return
    const frontMs = Date.now() - t0
    if (my !== chartRunSeq) return
    chartRun.name = name
    chartRun.state = 'err'
    chartRun.error = fmtErr(e)
    chartRun.errorSql = ''
  } finally {
    delete runningMap[name]
  }
}

async function deleteSavedChart(name) {
  const yes = await showConfirm({
    action: '删除图表',
    title: '确认删除图表？',
    target: name,
    message: '将从服务端删除该图表，删除后不可恢复。',
    okText: '确认删除',
    danger: true
  })
  if (!yes || !alive) return
  deletingChart.value = name
  charts.err = ''
  try {
    const j = (await deleteChart(name)) || {}
    if (!alive) return
    deletingChart.value = ''
    if (j.ok !== true) {
      charts.err = rawErr(j, '删除图表失败')
      return
    }
    toast('已删除图表：' + name)
    loadCharts()
  } catch (e) {
    if (!alive) return
    deletingChart.value = ''
    charts.err = fmtErr(e)
  }
}

async function startEditChart(name) {
  const item = findChartItem(name)
  if (item && item.spec && typeof item.spec === 'object') {
    applyEditToBuilder(name, item.spec)
    return
  }
  try {
    const j = (await fetchChart(name)) || {}
    if (!alive) return
    if (j.ok !== true || !j.item) {
      charts.err = rawErr(j, '读取图表失败')
      return
    }
    applyEditToBuilder(name, specOf(j.item))
  } catch (e) {
    if (!alive) return
    charts.err = fmtErr(e)
  }
}

/* ---------- 新建图表（Builder） ---------- */
const buildTitle = ref('')
const buildType = ref('bar')
const extraChartTypes = ref([])
const buildMode = ref('struct')
const buildSql = ref(SQL_DEFAULT)
const buildOrderCol = ref('')
const buildOrderDir = ref('')
const buildLimit = ref('100')
const buildErr = ref('')
const buildRunning = ref(false)
const buildSaving = ref(false)

const buildMeta = reactive({
  schemas: [],
  tables: [],
  cols: [],
  schemaName: '',
  tableName: '',
  metaConnId: null,
  schemaStatus: 'loading',
  tableStatus: 'idle',
  metrics: [{ id: 1, fn: 'COUNT', column: '*', alias: 'n' }],
  wheres: [],
  groups: [],
  nextId: 2
})

const chartTypeOptions = computed(() => {
  const list = CHART_TYPES.slice()
  extraChartTypes.value.forEach(x => { if (indexOf(list, x) < 0) list.push(x) })
  return list
})

const buildSchemaPlaceholder = computed(() => {
  const st = buildMeta.schemaStatus
  if (st === 'loading') return '加载中…'
  if (st === 'error') return '（加载失败）'
  if (st === 'noconn') return '（无连接）'
  return buildMeta.schemas.length ? '' : '（无库/模式）'
})

const buildTablePlaceholder = computed(() => {
  const st = buildMeta.tableStatus
  if (st === 'loading') return '加载中…'
  if (st === 'error') return '（加载失败）'
  if (st === 'ready') return buildMeta.tables.length ? '' : '（无表）'
  return '请先选择数据库/模式'
})

function indexOf(arr, x) {
  for (let i = 0; i < arr.length; i++) if (arr[i] === x) return i
  return -1
}

const buildOut = reactive({
  state: 'idle', // idle | loading | ok | err
  error: '',
  errorSql: '',
  info: null,
  shown: 200,
  chartType: 'table'
})

function metricFnOptions(fn) {
  const fns = METRIC_FNS.slice()
  if (fn && indexOf(fns, fn) < 0) fns.push(fn)
  return fns
}

function metricColOptions(row) {
  const opts = [{ value: '*', label: '*' }]
  const names = buildMeta.cols.map(c => c.name)
  names.forEach(n => opts.push({ value: n, label: n }))
  if (row.column && row.column !== '*' && indexOf(names, row.column) < 0) {
    opts.push({ value: row.column, label: row.column })
  }
  return opts
}

function whereColOptions(row) {
  const names = buildMeta.cols.map(c => c.name)
  const opts = names.map(n => ({ value: n, label: n }))
  if (row.column && indexOf(names, row.column) < 0) {
    opts.push({ value: row.column, label: row.column })
  }
  if (!opts.length) opts.push({ value: '', label: '（请选择列）' })
  return opts
}

function whereOpOptions(op) {
  const ops = WHERE_OPS.slice()
  if (op && indexOf(ops, op) < 0) ops.push(op)
  return ops
}

function isNullOp(op) {
  return op === 'IS NULL' || op === 'IS NOT NULL'
}

function addMetricRow(preset) {
  preset = preset || {}
  const fn = txt(preset.fn != null ? preset.fn : preset.function) || 'COUNT'
  let col
  if (preset.column != null && preset.column !== '') col = String(preset.column)
  else if (fn === 'COUNT') col = '*'
  else col = buildMeta.cols[0] ? buildMeta.cols[0].name : '*'
  const alias = preset.alias != null ? String(preset.alias) : ''
  buildMeta.metrics.push({ id: buildMeta.nextId++, fn: fn, column: col, alias: alias })
}

function removeMetric(idx) {
  buildMeta.metrics.splice(idx, 1)
}

function onMetricFnChange(row, ev) {
  const fn = (ev && ev.target) ? ev.target.value : row.fn
  if (fn !== 'COUNT') {
    if (!row.column || row.column === '*') {
      row.column = buildMeta.cols[0] ? buildMeta.cols[0].name : '*'
    }
  }
}

function addWhereRow(preset) {
  preset = preset || {}
  const op = (preset.op != null && preset.op !== '') ? String(preset.op) : '='
  const col = (preset.column != null && preset.column !== '')
    ? String(preset.column)
    : (buildMeta.cols[0] ? buildMeta.cols[0].name : '')
  const value = preset.value != null ? String(preset.value) : ''
  buildMeta.wheres.push({ id: buildMeta.nextId++, column: col, op: op, value: value })
}

function removeWhere(idx) {
  buildMeta.wheres.splice(idx, 1)
}

function onGroupToggle(name, checked) {
  const i = buildMeta.groups.indexOf(name)
  if (checked) {
    if (i < 0) buildMeta.groups.push(name)
  } else if (i >= 0) {
    buildMeta.groups.splice(i, 1)
  }
}

function collectGroups() {
  const names = buildMeta.cols.slice(0, 200).map(c => c.name)
  return names.filter(n => buildMeta.groups.indexOf(n) >= 0)
}

function applyGroupsToCols(presetGroups, cols) {
  const existing = cols.slice(0, 200).map(c => c.name)
  let names
  if (presetGroups !== undefined) {
    names = Array.isArray(presetGroups) ? presetGroups.map(txt).filter(Boolean) : []
  } else {
    names = buildMeta.groups.slice()
  }
  buildMeta.groups = names.filter(n => existing.indexOf(n) >= 0)
}

function syncColumnStates() {
  const names = buildMeta.cols.map(c => c.name)
  buildMeta.metrics.forEach(m => {
    if (!m.column) m.column = '*'
  })
  buildMeta.wheres.forEach(w => {
    if (!w.column) w.column = names[0] || ''
  })
}

function resetBuildMetaLists() {
  buildMeta.tables = []
  buildMeta.cols = []
  buildMeta.tableName = ''
  buildMeta.groups = []
  buildMeta.tableStatus = 'idle'
}

function loadBuildSchemas(pickSchema) {
  const conn = getConn()
  const my = ++buildSchemaSeq
  buildTableSeq++
  buildColSeq++
  buildMeta.metaConnId = lastConnId.value
  buildMeta.schemas = []
  buildMeta.schemaName = ''
  buildMeta.schemaStatus = 'loading'
  resetBuildMetaLists()
  if (!conn) {
    buildMeta.schemaStatus = 'noconn'
    return Promise.resolve(null)
  }
  return (async () => {
    try {
      const cid = await ensureOpen(conn)
      const arr = await fetchSchemaList(cid, conn.dbname)
      if (!alive || my !== buildSchemaSeq) return null
      buildMeta.schemas = Array.isArray(arr) ? arr.slice() : []
      if (pickSchema != null && pickSchema !== '' && buildMeta.schemas.indexOf(pickSchema) < 0) {
        buildMeta.schemas.push(pickSchema)
      }
      let def = ''
      if (pickSchema != null && pickSchema !== '' && buildMeta.schemas.indexOf(pickSchema) >= 0) def = pickSchema
      else if (conn.dbname && buildMeta.schemas.indexOf(conn.dbname) >= 0) def = conn.dbname
      else if (buildMeta.schemas.length) def = buildMeta.schemas[0]
      buildMeta.schemaName = def
      buildMeta.schemaStatus = 'ready'
      return def
    } catch (e) {
      if (!alive || my !== buildSchemaSeq) return null
      buildMeta.schemas = []
      buildMeta.schemaName = ''
      buildMeta.schemaStatus = 'error'
      const msg = fmtErr(e)
      buildErr.value = msg
      toast('读取库列表失败：' + msg, 'i-x')
      return null
    }
  })()
}

function loadBuildTables(pickTable) {
  const conn = getConn()
  const schema = buildMeta.schemaName
  const my = ++buildTableSeq
  buildColSeq++
  buildMeta.tables = []
  buildMeta.cols = []
  buildMeta.tableName = ''
  buildMeta.groups = []
  buildMeta.tableStatus = 'loading'
  if (!conn || !schema) {
    buildMeta.tableStatus = 'idle'
    return Promise.resolve(null)
  }
  return (async () => {
    try {
      const cid = await ensureOpen(conn)
      const names = await fetchTableList(cid, schema)
      if (!alive || my !== buildTableSeq) return null
      buildMeta.tables = Array.isArray(names) ? names.slice() : []
      if (pickTable != null && pickTable !== '' && buildMeta.tables.indexOf(pickTable) < 0) {
        buildMeta.tables.push(pickTable)
      }
      let def = ''
      if (pickTable != null && pickTable !== '' && buildMeta.tables.indexOf(pickTable) >= 0) def = pickTable
      else if (buildMeta.tables.length) def = buildMeta.tables[0]
      buildMeta.tableName = def
      buildMeta.tableStatus = 'ready'
      return def
    } catch (e) {
      if (!alive || my !== buildTableSeq) return null
      buildMeta.tables = []
      buildMeta.tableName = ''
      buildMeta.tableStatus = 'error'
      const msg = fmtErr(e)
      buildErr.value = msg
      toast('读取表列表失败：' + msg, 'i-x')
      return null
    }
  })()
}

function loadBuildColumns(presetGroups) {
  const conn = getConn()
  const schema = buildMeta.schemaName
  const table = buildMeta.tableName
  const my = ++buildColSeq
  buildMeta.cols = []
  if (!conn || !schema || !table) {
    buildMeta.groups = []
    return Promise.resolve(null)
  }
  return (async () => {
    try {
      const cid = await ensureOpen(conn)
      const cols = await fetchColumnList(cid, schema, table)
      if (!alive || my !== buildColSeq) return null
      buildMeta.cols = cols
      applyGroupsToCols(presetGroups, cols)
      syncColumnStates()
      return cols
    } catch (e) {
      if (!alive || my !== buildColSeq) return null
      buildMeta.cols = []
      buildMeta.groups = []
      const msg = fmtErr(e)
      buildErr.value = msg
      toast('读取字段列表失败：' + msg, 'i-x')
      return null
    }
  })()
}

function loadBuildMetaChain(pickSchema, pickTable) {
  return loadBuildSchemas(pickSchema).then(sch => {
    if (sch == null) return null
    return loadBuildTables(pickTable).then(tb => {
      if (tb == null) return null
      return loadBuildColumns([])
    })
  })
}

function applyStructSpecToForm(spec) {
  const groupsArr = Array.isArray(spec.group_by) ? spec.group_by.map(txt).filter(Boolean) : []
  applyGroupsToCols(groupsArr, buildMeta.cols)
  buildMeta.metrics = []
  const mets = Array.isArray(spec.metrics) ? spec.metrics : []
  mets.forEach(m => {
    m = m || {}
    addMetricRow({ fn: m.function, column: m.column, alias: m.alias })
  })
  buildMeta.wheres = []
  const ws = Array.isArray(spec.where) ? spec.where : []
  ws.forEach(w => {
    w = w || {}
    addWhereRow({ column: w.column, op: w.op, value: w.value })
  })
  const ords = Array.isArray(spec.order_by) ? spec.order_by : []
  if (ords.length && ords[0]) {
    buildOrderCol.value = txt(ords[0].column)
    const dir = txt(ords[0].dir).toUpperCase()
    buildOrderDir.value = (dir === 'ASC' || dir === 'DESC') ? dir : 'DESC'
  } else {
    buildOrderCol.value = ''
    buildOrderDir.value = ''
  }
  buildLimit.value = (spec.limit != null && isFinite(Number(spec.limit))) ? String(spec.limit) : '100'
}

function applyEditToBuilder(name, spec) {
  spec = spec || {}
  switchTab('build')
  buildNameEdited.value = true
  buildName.value = name
  buildTitle.value = txt(spec.title)
  let ct = txt(spec.chart_type) || 'bar'
  if (CHART_TYPES.indexOf(ct) < 0 && extraChartTypes.value.indexOf(ct) < 0) {
    extraChartTypes.value = extraChartTypes.value.concat([ct])
  }
  buildType.value = ct
  buildErr.value = ''
  const my = ++editSeq
  if (spec.sql != null && String(spec.sql) !== '') {
    buildMode.value = 'sql'
    buildSql.value = String(spec.sql)
    return
  }
  buildMode.value = 'struct'
  const targetSchema = spec.schema != null ? String(spec.schema) : ''
  const targetTable = spec.table != null ? String(spec.table) : ''
  const conn = getConn()
  if (!conn) {
    buildErr.value = '未选择有效连接'
    return
  }
  loadBuildSchemas(targetSchema).then(sch => {
    if (my !== editSeq) return
    if (sch == null) return
    return loadBuildTables(targetTable).then(tb => {
      if (my !== editSeq) return
      if (tb == null) return
      return loadBuildColumns().then(cols => {
        if (my !== editSeq) return
        if (cols == null) return
        applyStructSpecToForm(spec)
      })
    })
  })
}

function collectBuildSpec() {
  const chartType = buildType.value || 'bar'
  const title = String(buildTitle.value || '').trim()
  if (buildMode.value === 'sql') {
    const sql = buildSql.value
    if (!sql || !sql.trim()) return { error: '请填写 SQL' }
    return { spec: { title: title, chart_type: chartType, sql: sql } }
  }
  const schema = buildMeta.schemaName || ''
  const table = buildMeta.tableName || ''
  if (!String(table).trim()) return { error: '请选择数据表' }
  const groups = collectGroups()
  const metrics = []
  for (const row of buildMeta.metrics) {
    const fn = row.fn
    const col = row.column
    const alias = String(row.alias || '').trim()
    if (fn !== 'COUNT' && (!col || col === '*')) {
      return { error: '指标 ' + fn + ' 必须选择列' }
    }
    const m = { function: fn }
    if (fn === 'COUNT' && (!col || col === '*')) {
      /* COUNT 可省略 column */
    } else {
      if (!col || col === '*') return { error: '指标 ' + fn + ' 必须选择列' }
      m.column = col
    }
    if (alias) m.alias = alias
    metrics.push(m)
  }
  if (!groups.length && !metrics.length) {
    return { error: '请至少选择一个分组字段或指标' }
  }
  const wheres = []
  for (const wr of buildMeta.wheres) {
    const wcol = wr.column
    const wop = wr.op
    if (!wcol) return { error: '请选择过滤字段' }
    const w = { column: wcol, op: wop }
    if (wop !== 'IS NULL' && wop !== 'IS NOT NULL') {
      w.value = wr.value
    }
    wheres.push(w)
  }
  const orderCol = String(buildOrderCol.value || '').trim()
  const orderDir = buildOrderDir.value
  const spec = {
    title: title,
    chart_type: chartType,
    schema: schema,
    table: table,
    group_by: groups,
    metrics: metrics,
    where: wheres
  }
  if (orderCol && orderDir) {
    spec.order_by = [{ column: orderCol, dir: orderDir }]
  }
  const limitRaw = txt(buildLimit.value).trim()
  if (!/^\d+$/.test(limitRaw)) return { error: 'limit 必须是 1..5000 的整数' }
  const limit = parseInt(limitRaw, 10)
  if (!(limit >= 1 && limit <= 5000)) return { error: 'limit 必须是 1..5000 的整数' }
  spec.limit = limit
  return { spec: spec }
}

async function runBuildQuery() {
  if (buildRunning.value) return
  buildErr.value = ''
  const collected = collectBuildSpec()
  if (collected.error) {
    buildErr.value = collected.error
    return
  }
  const conn = getConn()
  if (!conn) {
    buildErr.value = '未选择有效连接'
    return
  }
  const my = ++buildRunSeq
  const t0 = Date.now()
  buildRunning.value = true
  buildOut.state = 'loading'
  try {
    const cid = await ensureOpen(conn)
    const j = (await queryBi({ connection_id: cid, chart: collected.spec })) || {}
    if (!alive) return
    if (my !== buildRunSeq) return
    buildRunning.value = false
    const frontMs = Date.now() - t0
    if (j.ok !== true) {
      const msg = rawErr(j, '查询失败')
      buildErr.value = msg
      buildOut.state = 'err'
      buildOut.error = msg
      buildOut.errorSql = (j.sql != null) ? txt(j.sql) : ''
      return
    }
    const opts = { compact: false, chartType: collected.spec.chart_type || 'table', frontMs: frontMs }
    buildOut.info = resultInfo(j, opts)
    buildOut.chartType = opts.chartType
    buildOut.shown = Math.min((Array.isArray(j.rows) ? j.rows.length : 0), 200)
    buildOut.error = ''
    buildOut.errorSql = ''
    buildOut.state = 'ok'
  } catch (e) {
    if (!alive) return
    if (my !== buildRunSeq) return
    buildRunning.value = false
    const msg = fmtErr(e)
    buildErr.value = msg
    buildOut.state = 'err'
    buildOut.error = msg
    buildOut.errorSql = ''
  }
}

async function saveBuildChart() {
  if (buildSaving.value) return
  buildErr.value = ''
  const name = String(buildName.value || '').trim()
  if (!name) {
    buildErr.value = '请填写图表名称'
    return
  }
  const collected = collectBuildSpec()
  if (collected.error) {
    buildErr.value = collected.error
    return
  }
  buildSaving.value = true
  try {
    const j = (await saveChart({ name: name, spec: collected.spec })) || {}
    if (!alive) return
    buildSaving.value = false
    if (j.ok !== true) {
      buildErr.value = rawErr(j, '保存图表失败')
      return
    }
    buildErr.value = ''
    toast('已保存图表：' + (j.name || name))
    loadCharts()
  } catch (e) {
    if (!alive) return
    buildSaving.value = false
    buildErr.value = fmtErr(e)
  }
}

/* ---------- 仪表板列表 ---------- */
const dash = reactive({ items: [], stat: '', err: '', loading: false, loaded: false })
const dashRun = reactive({
  open: false,
  running: false,
  name: '',
  total: 0,
  truncated: false,
  frontMs: null,
  widgets: []
})
const dashRunningName = ref('')
const deletingDash = ref('')

const dashRunTitle = computed(() => {
  if (!dashRun.open) return ''
  return '仪表板 ' + dashRun.name + ' · ' + dashRun.total + ' 个图表 · ' +
    (dashRun.running ? '加载中…' : ('前端 ' + dashRun.frontMs + 'ms'))
})

function findDashItem(name) {
  return (dash.items || []).find(d => d && txt(d.name) === name) || null
}

const dashShown = computed(() => (dash.items || []).slice(0, 200))

async function loadDashboards() {
  const my = ++dashListSeq
  dash.err = ''
  dash.stat = '加载中…'
  const t0 = Date.now()
  try {
    const j = (await fetchDashboards()) || {}
    if (!alive || my !== dashListSeq) return
    dash.loaded = true
    if (j.ok !== true) {
      dash.items = []
      dash.stat = '加载失败'
      dash.err = rawErr(j, '加载仪表板失败')
      return
    }
    dash.items = Array.isArray(j.items) ? j.items : []
    const elapsed = Date.now() - t0
    dash.stat = '共 ' + dash.items.length + ' 个仪表板 · 耗时 ' + elapsed + 'ms'
  } catch (e) {
    if (!alive || my !== dashListSeq) return
    dash.loaded = true
    dash.items = []
    dash.stat = '加载失败'
    dash.err = fmtErr(e)
  }
}

function runDashboard(name) {
  if (dashRun.running) return
  const item = findDashItem(name)
  const spec = specOf(item)
  const rawWidgets = Array.isArray(spec.widgets) ? spec.widgets : []
  const widgetsRaw = rawWidgets.slice(0, 8)
  const truncated = rawWidgets.length > 8
  const conn = getConn()
  if (!item) { dash.err = '仪表板不存在'; return }
  if (!conn) { dash.err = '未选择有效连接'; return }
  const my = ++dashRunSeq
  const t0 = Date.now()
  dashRunningName.value = name
  dash.err = ''
  dashRun.open = true
  dashRun.running = true
  dashRun.name = name
  dashRun.total = widgetsRaw.length
  dashRun.truncated = truncated
  dashRun.frontMs = null
  dashRun.widgets = widgetsRaw.map(w => ({
    chart: widgetChartName(w),
    state: 'loading',
    info: null,
    error: '',
    errorSql: '',
    chartType: 'table',
    frontMs: 0
  }))
  const recs = dashRun.widgets
  if (!recs.length) {
    if (alive && my === dashRunSeq) {
      dashRun.frontMs = Date.now() - t0
      dashRun.running = false
      dashRunningName.value = ''
    }
    return
  }
  let idx = 0
  let done = 0
  let active = 0

  async function loadWidgetTask(i) {
    const rec = recs[i]
    const chartName = rec.chart
    const wT0 = Date.now()
    try {
      if (!chartName) {
        if (!alive || my !== dashRunSeq) return
        rec.state = 'err'
        rec.error = '图表不存在'
        rec.errorSql = ''
        return
      }
      const j = (await fetchChart(chartName)) || {}
      if (!alive || my !== dashRunSeq) return
      if (j.ok !== true || !j.item) {
        const err = new Error(rawErr(j, '读取图表失败'))
        if (j.__status === 404 || j.code === 'bi_not_found') err.__notFound = true
        throw err
      }
      const wspec = specOf(j.item)
      const cid = await ensureOpen(conn)
      const r = (await queryBi({ connection_id: cid, chart_name: chartName })) || {}
      if (!alive || my !== dashRunSeq) return
      if (r.ok !== true) {
        rec.state = 'err'
        rec.error = rawErr(r, '查询失败')
        rec.errorSql = ''
      } else {
        const opts = { compact: true, chartType: txt(wspec.chart_type) || 'table', frontMs: Date.now() - wT0 }
        rec.info = resultInfo(r, opts)
        rec.chartType = opts.chartType
        rec.state = 'ok'
        rec.error = ''
        rec.errorSql = ''
      }
    } catch (e) {
      if (!alive || my !== dashRunSeq) return
      rec.state = 'err'
      rec.error = (e && e.__notFound) ? '图表不存在' : fmtErr(e)
      rec.errorSql = ''
    }
  }

  function step() {
    if (!alive || my !== dashRunSeq) return
    while (active < 3 && idx < recs.length) {
      const i = idx++
      active++
      loadWidgetTask(i).then(() => {
        active--
        done++
        if (!alive || my !== dashRunSeq) return
        if (done >= recs.length) {
          dashRun.frontMs = Date.now() - t0
          dashRun.running = false
          dashRunningName.value = ''
        } else {
          step()
        }
      })
    }
  }
  step()
}

async function deleteSavedDashboard(name) {
  const yes = await showConfirm({
    action: '删除仪表板',
    title: '确认删除仪表板？',
    target: name,
    message: '将从服务端删除该仪表板，删除后不可恢复。',
    okText: '确认删除',
    danger: true
  })
  if (!yes || !alive) return
  deletingDash.value = name
  dash.err = ''
  try {
    const j = (await apiDeleteDashboard(name)) || {}
    if (!alive) return
    deletingDash.value = ''
    if (j.ok !== true) {
      dash.err = rawErr(j, '删除仪表板失败')
      return
    }
    toast('已删除仪表板：' + name)
    loadDashboards()
  } catch (e) {
    if (!alive) return
    deletingDash.value = ''
    dash.err = fmtErr(e)
  }
}

/* ---------- 新建仪表板弹窗 ---------- */
const dashModal = reactive({
  open: false,
  name: '',
  title: '',
  charts: [],
  chartsLoading: false,
  chartLoadErr: '',
  selectedOrder: [],
  err: '',
  creating: false,
  seq: 0
})
const dashNameInputEl = ref(null)

const dashModalCreateDisabled = computed(() => {
  return dashModal.creating || dashModal.chartsLoading || !!dashModal.chartLoadErr || !dashModal.charts.length
})

function openDashModal() {
  const defaultName = '仪表板 ' + ((dash.items || []).length + 1)
  const my = ++dashModal.seq
  dashModal.open = true
  dashModal.name = defaultName
  dashModal.title = ''
  dashModal.charts = []
  dashModal.chartsLoading = true
  dashModal.chartLoadErr = ''
  dashModal.selectedOrder = []
  dashModal.err = ''
  dashModal.creating = false
  nextTick(() => {
    try { if (dashNameInputEl.value) dashNameInputEl.value.focus() } catch (e) {}
  })
  fetchCharts().then(j => {
    if (!alive || !dashModal.open || my !== dashModal.seq) return
    j = j || {}
    dashModal.chartsLoading = false
    if (j.ok !== true) {
      const msg = rawErr(j, '加载图表失败')
      dashModal.charts = []
      dashModal.chartLoadErr = msg
      dashModal.err = msg
      return
    }
    dashModal.charts = Array.isArray(j.items) ? j.items : []
  }).catch(e => {
    if (!alive || !dashModal.open || my !== dashModal.seq) return
    dashModal.chartsLoading = false
    const msg = fmtErr(e)
    dashModal.charts = []
    dashModal.chartLoadErr = msg
    dashModal.err = msg
  })
}

function closeDashModal() {
  dashModal.open = false
  dashModal.creating = false
}

function onDashChartToggle(nm, checked) {
  const arr = dashModal.selectedOrder.slice()
  if (checked) {
    if (arr.indexOf(nm) < 0) arr.push(nm)
  } else {
    dashModal.selectedOrder = arr.filter(x => x !== nm)
    dashModal.err = ''
    return
  }
  dashModal.selectedOrder = arr
  dashModal.err = ''
}

async function createDashboard() {
  if (!dashModal.open || dashModalCreateDisabled.value) return
  const nm = String(dashModal.name || '').trim()
  if (!nm) {
    dashModal.err = '请填写仪表板名称'
    nextTick(() => {
      try { if (dashNameInputEl.value) dashNameInputEl.value.focus() } catch (e) {}
    })
    return
  }
  if (!dashModal.selectedOrder.length) {
    dashModal.err = '请至少选择一个图表'
    return
  }
  const title = String(dashModal.title || '').trim()
  const widgets = dashModal.selectedOrder.map((chart, i) => {
    return { chart: chart, x: 0, y: i * 4, w: 6, h: 4 }
  })
  const payload = { name: nm, spec: { title: title, widgets: widgets } }
  const my = dashModal.seq
  dashModal.err = ''
  dashModal.creating = true
  try {
    const j = (await saveDashboard(payload)) || {}
    if (!alive || !dashModal.open || my !== dashModal.seq) return
    if (j.ok !== true) {
      dashModal.creating = false
      dashModal.err = rawErr(j, '创建仪表板失败')
      return
    }
    const savedName = j.name || nm
    closeDashModal()
    toast('已创建仪表板：' + savedName)
    loadDashboards()
  } catch (e) {
    if (!alive || !dashModal.open || my !== dashModal.seq) return
    dashModal.creating = false
    dashModal.err = fmtErr(e)
  }
}

/* ---------- 连接切换 ---------- */
function onConnChange(src, ev) {
  const val = ev && ev.target ? ev.target.value : ''
  lastConnId.value = val
  setLastBiConnId(val)
  if (src === 'build') {
    editSeq++
    buildErr.value = ''
    loadBuildMetaChain()
  } else if (lastConnId.value !== buildMeta.metaConnId) {
    editSeq++
    buildErr.value = ''
    loadBuildMetaChain()
  }
}

function onBuildSchemaChange(ev) {
  buildMeta.schemaName = ev && ev.target ? ev.target.value : ''
  editSeq++
  buildErr.value = ''
  loadBuildTables().then(tb => {
    if (tb != null) return loadBuildColumns([])
  })
}

function onBuildTableChange(ev) {
  buildMeta.tableName = ev && ev.target ? ev.target.value : ''
  editSeq++
  buildErr.value = ''
  loadBuildColumns([])
}

function onAddMetric() {
  addMetricRow({ fn: 'SUM', column: buildMeta.cols[0] ? buildMeta.cols[0].name : '', alias: 's' })
}

function onAddWhere() {
  addWhereRow({ column: buildMeta.cols[0] ? buildMeta.cols[0].name : '', op: '=' })
}

/* ---------- 键盘关闭弹窗 ---------- */
function onWindowKeydown(e) {
  if (e.key !== 'Escape') return
  if (confirmState.open) {
    e.preventDefault()
    closeConfirm(false)
    return
  }
  if (dashModal.open) {
    e.preventDefault()
    closeDashModal()
  }
}

/* ---------- 初始化 ---------- */
function initAll() {
  if (inited) return
  inited = true
  switchTab('charts')
  loadCharts()
  loadDashboards()
  loadBuildMetaChain()
}

watch(() => conns.value.map(c => c.id).join('|'), () => {
  if (!alive) return
  if (!conns.value.length) {
    /* 连接被清空后再次加载时按首次进入重建列表与元数据 */
    inited = false
    return
  }
  if (!inited) {
    const c = pickInitialConn()
    if (c) {
      lastConnId.value = c.id
      setLastBiConnId(c.id)
    }
    initAll()
    return
  }
  if (!findConn(lastConnId.value)) {
    const c = pickInitialConn()
    if (c) {
      lastConnId.value = c.id
      setLastBiConnId(c.id)
    }
    editSeq++
    buildErr.value = ''
    loadBuildMetaChain()
  }
})

onMounted(() => {
  alive = true
  window.addEventListener('keydown', onWindowKeydown)
  if (conns.value.length) initAll()
})

onBeforeUnmount(() => {
  alive = false
  window.removeEventListener('keydown', onWindowKeydown)
})
</script>

<template>
  <div class="pane active" :data-tab="tab && tab.id">
    <div class="pane-body">
      <div v-if="!conns.length" class="muted">没有可用的 SQL 连接</div>
      <template v-else>
        <div class="card">
          <div class="card-h">
            <svg class="ic" aria-hidden="true"><use href="#i-tb"/></svg>BI 图表
            <span class="muted">GET/POST /api/bi/charts · /api/bi/dashboards · POST /api/bi/query</span>
            <span class="spacer"></span>
            <button type="button" class="tb-btn" :class="{ on: activeTab === 'charts' }" data-bi-tab="charts" @click="switchTab('charts')">图表</button>
            <button type="button" class="tb-btn" :class="{ on: activeTab === 'build' }" data-bi-tab="build" @click="switchTab('build')">新建图表</button>
            <button type="button" class="tb-btn" :class="{ on: activeTab === 'dash' }" data-bi-tab="dash" @click="switchTab('dash')">仪表板</button>
          </div>
          <div class="card-b" style="padding-top:8px;padding-bottom:8px">
            <div class="muted" style="font-size:12px">真实 GET/POST /api/bi/charts|dashboards · POST /api/bi/query · 仅 SQL 连接（Redis / MongoDB 不支持）</div>
          </div>
        </div>

        <!-- ================= 图表 ================= -->
        <div class="bi-real-sec" id="biSecCharts" style="margin-top:12px" v-show="activeTab === 'charts'">
          <div class="card">
            <div class="card-h">
              <svg class="ic" aria-hidden="true"><use href="#i-tb"/></svg>图表
              <span class="muted">GET /api/bi/charts</span>
              <span class="spacer"></span>
              <button type="button" class="btn ghost" id="biRealRefresh" @click="loadCharts">
                <svg class="ic" aria-hidden="true"><use href="#i-refresh"/></svg>刷新
              </button>
              <button type="button" class="btn ghost" id="biRealNew" @click="switchTab('build')">
                <svg class="ic" aria-hidden="true"><use href="#i-plus"/></svg>新建图表
              </button>
            </div>
            <div class="card-b">
              <div style="display:flex;gap:8px;align-items:center;margin-bottom:8px">
                <label class="field" style="flex-direction:row;align-items:center;gap:6px">连接
                  <select id="biRealConn" class="inp" style="min-width:220px" :value="lastConnId" @change="onConnChange('real', $event)">
                    <option v-for="c in conns" :key="c.id" :value="c.id">{{ c.name }} · {{ c.db }}</option>
                  </select>
                </label>
              </div>
              <div id="biRealStat" class="muted" style="font-size:12px;margin-bottom:8px">{{ charts.stat }}</div>
              <div id="biRealErr" class="mono" :style="{ display: charts.err ? 'block' : 'none', color: 'var(--danger)', fontSize: '12px', whiteSpace: 'pre-wrap', marginBottom: '8px' }">{{ charts.err }}</div>
              <div id="biRealList">
                <div v-if="charts.loaded && !charts.items.length" class="empty">还没有保存的图表，点「新建图表」创建第一个</div>
                <template v-else>
                  <div v-for="c in chartsShown" :key="c.name" class="card" style="margin-bottom:8px">
                    <div class="card-h" style="flex-wrap:wrap;gap:6px">
                      <b>{{ txt(c.name) }}</b>
                      <span class="badge y">{{ chartTypeOf(c) }}</span>
                      <span v-if="chartTitleOf(c)" class="muted">{{ chartTitleOf(c) }}</span>
                      <span class="spacer"></span>
                      <span class="muted">{{ fmtTime(c && c.updated_at_ms) }}</span>
                    </div>
                    <div class="card-b">
                      <div class="muted" style="font-size:12px;margin-bottom:8px">{{ chartSummary(specOf(c)) }}</div>
                      <div class="preview-actions" style="padding:0;border:0">
                        <button type="button" class="btn run" data-bi-act="run" :data-bi-name="txt(c.name)" :disabled="!!runningMap[c.name]" @click="runSavedChart(txt(c.name))">
                          <template v-if="runningMap[c.name]">运行中…</template>
                          <template v-else><svg class="ic" aria-hidden="true"><use href="#i-play"/></svg>运行</template>
                        </button>
                        <button type="button" class="btn ghost" data-bi-act="edit" :data-bi-name="txt(c.name)" @click="startEditChart(txt(c.name))">
                          <svg class="ic" aria-hidden="true"><use href="#i-edit"/></svg>编辑
                        </button>
                        <button type="button" class="btn ghost" data-bi-act="del" :data-bi-name="txt(c.name)" :disabled="deletingChart === txt(c.name)" @click="deleteSavedChart(txt(c.name))">
                          <svg class="ic" aria-hidden="true"><use href="#i-tr"/></svg>删除
                        </button>
                      </div>
                    </div>
                  </div>
                  <div v-if="charts.items.length > 200" class="muted" style="font-size:12px;margin-top:4px">仅显示前 200 个</div>
                </template>
              </div>
              <div id="biRealOut" style="margin-top:12px">
                <template v-if="chartRun.state === 'loading'">
                  <div class="muted" style="font-size:12px">运行中…</div>
                </template>
                <template v-else-if="chartRun.state === 'ok' || chartRun.state === 'err'">
                  <div class="card">
                    <div class="card-h">
                      <svg class="ic" aria-hidden="true"><use href="#i-tb"/></svg>图表 {{ chartRun.name }}<template v-if="chartRun.state === 'ok'"> · {{ chartRun.stats }}</template>
                    </div>
                    <div class="card-b">
                      <template v-if="chartRun.state === 'err'">
                        <div class="mono" style="color:var(--danger);font-size:12px;white-space:pre-wrap;line-height:1.6">{{ chartRun.error }}</div>
                        <pre v-if="chartRun.errorSql" class="mono" style="white-space:pre-wrap;font-size:12px;max-height:120px;overflow:auto;margin:8px 0 0">{{ chartRun.errorSql }}</pre>
                      </template>
                      <template v-else-if="chartRun.info">
                        <div v-if="chartRun.info.chart && chartRun.info.chart.type === 'bar'" class="bi-chart" style="display:flex;flex-direction:column;gap:4px;margin:8px 0">
                          <div v-for="(p, idx) in chartRun.info.chart.bars" :key="idx" style="display:flex;align-items:center;gap:8px">
                            <span class="mono" style="width:110px;flex:0 0 110px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;font-size:11px" :title="p.label">{{ p.label }}</span>
                            <div style="flex:1;height:12px;background:var(--muted);border-radius:3px;overflow:hidden"><div :style="{ height: '100%', width: p.pct + '%', background: 'var(--accent)', borderRadius: '3px' }"></div></div>
                            <span class="mono" style="width:64px;text-align:right;font-size:11px">{{ p.raw }}</span>
                          </div>
                          <div v-if="chartRun.info.chart.truncated" class="muted" style="font-size:11px">仅绘制前 40 项</div>
                        </div>
                        <div v-if="chartRun.info.chart && chartRun.info.chart.type === 'line'" style="margin:8px 0">
                          <svg viewBox="0 0 320 80" style="width:100%;max-width:520px;height:96px;display:block" preserveAspectRatio="none">
                            <polyline fill="none" stroke="var(--accent)" stroke-width="2" :points="chartRun.info.chart.points"/>
                            <circle v-for="(c, idx) in chartRun.info.chart.dots" :key="idx" :cx="c[0]" :cy="c[1]" r="2" fill="var(--accent)"/>
                          </svg>
                          <div class="muted" style="font-size:11px;display:flex;justify-content:space-between;max-width:520px">
                            <span>最小 {{ chartRun.info.chart.min }}</span><span>最大 {{ chartRun.info.chart.max }}</span>
                          </div>
                          <div v-if="chartRun.info.chart.truncated" class="muted" style="font-size:11px">仅绘制前 40 项</div>
                        </div>
                        <div v-if="chartRun.info.chart && chartRun.info.chart.type === 'pie'" style="display:flex;align-items:center;gap:12px;margin:8px 0;flex-wrap:wrap">
                          <svg viewBox="0 0 120 120" style="width:110px;height:110px;flex:0 0 110px;display:block">
                            <template v-for="seg in chartRun.info.chart.segments" :key="seg.key">
                              <circle v-if="seg.full" cx="60" cy="60" r="48" :fill="seg.color"/>
                              <path v-else :d="seg.d" :fill="seg.color"/>
                            </template>
                            <circle cx="60" cy="60" r="26" fill="var(--card)"/>
                          </svg>
                          <div style="display:flex;flex-direction:column;gap:2px;min-width:0">
                            <div v-for="(it, idx) in chartRun.info.chart.legend" :key="idx" class="mono" style="font-size:11px;display:flex;align-items:center;gap:5px">
                              <span :style="{ display: 'inline-block', width: '8px', height: '8px', borderRadius: '2px', background: it.color }"></span>
                              <span style="overflow:hidden;text-overflow:ellipsis;white-space:nowrap;max-width:150px" :title="it.label">{{ it.label }}</span>
                              × {{ it.raw }}
                            </div>
                          </div>
                        </div>
                        <div v-if="chartRun.info.cols.length" class="bi-res-table-wrap" style="overflow-x:auto">
                          <table class="mini">
                            <thead><tr><th v-for="(c, ci) in chartRun.info.cols" :key="ci">{{ colLabel(c) }}</th></tr></thead>
                            <tbody class="bi-res-tbody">
                              <tr v-for="(row, ri) in chartRun.info.rows.slice(0, chartRun.shown)" :key="ri">
                                <td v-for="(c, ci) in chartRun.info.cols" :key="ci" class="mono" style="max-width:260px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap" :title="cellDisplay(row[ci])">{{ cellDisplay(row[ci]) }}</td>
                              </tr>
                            </tbody>
                          </table>
                          <div class="bi-res-more-wrap" style="margin-top:6px">
                            <button v-if="chartRun.info.rows.length > chartRun.shown" type="button" class="btn ghost bi-res-more" @click="chartRun.shown += 200">显示更多（剩余 {{ chartRun.info.rows.length - chartRun.shown }} 行）</button>
                          </div>
                        </div>
                        <div v-else class="muted" style="font-size:12px">无列信息</div>
                        <div v-if="chartRun.info.sql" class="bi-res-sql" style="margin-top:10px">
                          <div style="display:flex;align-items:center;gap:8px;margin-bottom:4px">
                            <span class="muted" style="font-size:12px">SQL</span><span class="spacer"></span>
                            <button type="button" class="btn ghost" data-bi-copy-sql @click="copySqlText(chartRun.info.sql)">
                              <svg class="ic" aria-hidden="true"><use href="#i-copy"/></svg>复制 SQL
                            </button>
                          </div>
                          <pre class="mono" style="white-space:pre-wrap;font-size:12px;max-height:120px;overflow:auto;margin:0">{{ chartRun.info.sql }}</pre>
                        </div>
                      </template>
                    </div>
                  </div>
                </template>
              </div>
            </div>
          </div>
        </div>

        <!-- ================= 新建图表 ================= -->
        <div class="bi-real-sec" id="biSecBuild" style="margin-top:12px" v-show="activeTab === 'build'">
          <div class="split2">
            <div class="card">
              <div class="card-h">
                <svg class="ic" aria-hidden="true"><use href="#i-db"/></svg>数据源与指标
                <span class="spacer"></span>
                <span class="muted">GET /api/meta/* · POST /api/bi/query</span>
              </div>
              <div class="card-b" style="display:flex;flex-direction:column;gap:8px">
                <label class="field">连接
                  <select id="biBuildConn" class="inp" :value="lastConnId" @change="onConnChange('build', $event)">
                    <option v-for="c in conns" :key="c.id" :value="c.id">{{ c.name }} · {{ c.db }}</option>
                  </select>
                </label>
                <label class="field">数据库 / 模式
                  <select id="biBuildSchema" class="inp" :value="buildMeta.schemaName" @change="onBuildSchemaChange">
                    <option v-if="!buildMeta.schemas.length" value="">{{ buildSchemaPlaceholder }}</option>
                    <option v-for="s in buildMeta.schemas" :key="s" :value="s">{{ s }}</option>
                  </select>
                </label>
                <label class="field">表
                  <select id="biBuildTable" class="inp" :value="buildMeta.tableName" @change="onBuildTableChange">
                    <option v-if="!buildMeta.tables.length" value="">{{ buildTablePlaceholder }}</option>
                    <option v-for="t in buildMeta.tables" :key="t" :value="t">{{ t }}</option>
                  </select>
                </label>
                <label class="field">模式
                  <select id="biBuildMode" class="inp" v-model="buildMode">
                    <option value="struct">结构化</option>
                    <option value="sql">SQL</option>
                  </select>
                </label>
                <div id="biBuildStruct" style="display:flex;flex-direction:column;gap:10px" v-show="buildMode === 'struct'">
                  <div>
                    <div class="muted" style="font-size:12px;margin-bottom:4px">分组字段（多选）</div>
                    <div id="biBuildGroups" style="max-height:110px;overflow:auto;border:1px solid var(--border);border-radius:6px;padding:4px 8px">
                      <div v-if="!buildMeta.cols.length" class="muted" style="font-size:12px">{{ buildMeta.tableName ? '暂无字段' : '请先选择表' }}</div>
                      <template v-else>
                        <label v-for="c in buildMeta.cols.slice(0, 200)" :key="c.name" class="bi-grp" style="display:flex;align-items:center;gap:6px;padding:2px 0;cursor:pointer">
                          <input type="checkbox" class="bi-grp-cb" :value="c.name" :checked="buildMeta.groups.indexOf(c.name) >= 0" @change="onGroupToggle(c.name, $event.target.checked)">
                          <span class="mono" style="font-size:12px">{{ c.name }}</span>
                          <span v-if="c.type" class="muted" style="font-size:11px">{{ c.type }}</span>
                        </label>
                        <div v-if="buildMeta.cols.length > 200" class="muted" style="font-size:11px;margin-top:4px">仅显示前 200 列</div>
                      </template>
                    </div>
                  </div>
                  <div>
                    <div class="muted" style="font-size:12px;margin-bottom:4px">指标</div>
                    <div id="biBuildMetrics">
                      <div v-for="(row, idx) in buildMeta.metrics" :key="row.id" class="bi-metric-row" style="display:flex;gap:6px;align-items:center;margin-bottom:6px">
                        <select class="inp bi-m-fn" style="width:86px" v-model="row.fn" @change="onMetricFnChange(row, $event)">
                          <option v-for="f in metricFnOptions(row.fn)" :key="f" :value="f">{{ f }}</option>
                        </select>
                        <select class="inp bi-m-col" style="flex:1;min-width:0" v-model="row.column">
                          <option v-for="opt in metricColOptions(row)" :key="opt.value" :value="opt.value">{{ opt.label }}</option>
                        </select>
                        <input class="inp bi-m-alias" style="width:90px" placeholder="别名" v-model="row.alias">
                        <button type="button" class="btn ghost bi-m-del" data-confirmed="1" @click="removeMetric(idx)">删除</button>
                      </div>
                    </div>
                    <button type="button" class="btn ghost" id="biBuildAddMetric" style="padding:0 8px;height:24px" @click="onAddMetric">+ 添加指标</button>
                  </div>
                  <div>
                    <div class="muted" style="font-size:12px;margin-bottom:4px">过滤（可选）</div>
                    <div id="biBuildWheres">
                      <div v-for="(row, idx) in buildMeta.wheres" :key="row.id" class="bi-where-row" style="display:flex;gap:6px;align-items:center;margin-bottom:6px">
                        <select class="inp bi-w-col" style="flex:1;min-width:0" v-model="row.column">
                          <option v-for="opt in whereColOptions(row)" :key="opt.value" :value="opt.value">{{ opt.label }}</option>
                        </select>
                        <select class="inp bi-w-op" style="width:112px" v-model="row.op">
                          <option v-for="o in whereOpOptions(row.op)" :key="o" :value="o">{{ o }}</option>
                        </select>
                        <input class="inp bi-w-val" style="flex:1;min-width:0" placeholder="值" v-model="row.value" :disabled="isNullOp(row.op)" :style="{ display: isNullOp(row.op) ? 'none' : '' }">
                        <button type="button" class="btn ghost bi-w-del" data-confirmed="1" @click="removeWhere(idx)">删除</button>
                      </div>
                    </div>
                    <button type="button" class="btn ghost" id="biBuildAddWhere" style="padding:0 8px;height:24px" @click="onAddWhere">+ 添加过滤</button>
                  </div>
                  <div>
                    <div class="muted" style="font-size:12px;margin-bottom:4px">排序（可选）</div>
                    <div style="display:flex;gap:6px;align-items:center">
                      <input class="inp" id="biBuildOrderCol" placeholder="列名或指标别名，如 total" style="flex:1;min-width:0" v-model="buildOrderCol">
                      <select class="inp" id="biBuildOrderDir" style="width:110px" v-model="buildOrderDir">
                        <option value="">不排序</option>
                        <option value="DESC">DESC</option>
                        <option value="ASC">ASC</option>
                      </select>
                    </div>
                  </div>
                  <label class="field">limit（1..5000）
                    <input class="inp" id="biBuildLimit" type="number" min="1" max="5000" value="100" v-model="buildLimit">
                  </label>
                </div>
                <div id="biBuildSqlWrap" v-show="buildMode === 'sql'">
                  <textarea id="biBuildSql" class="inp mono" rows="8" spellcheck="false" style="width:100%;height:auto;padding:8px;white-space:pre" v-model="buildSql"></textarea>
                  <div class="muted" style="font-size:11px;margin-top:4px">SQL 原样执行（不会被自动加 LIMIT），连接/库由上方选择决定</div>
                </div>
              </div>
            </div>

            <div class="card">
              <div class="card-h">
                <svg class="ic" aria-hidden="true"><use href="#i-tb"/></svg>图表与保存
                <span class="spacer"></span>
                <span class="muted">POST /api/bi/charts</span>
              </div>
              <div class="card-b" style="display:flex;flex-direction:column;gap:8px">
                <label class="field">保存名称
                  <input class="inp" id="biBuildName" v-model="buildName" @input="buildNameEdited = true">
                </label>
                <label class="field">图表标题
                  <input class="inp" id="biBuildTitle" placeholder="可选" v-model="buildTitle">
                </label>
                <label class="field">图表类型
                  <select class="inp" id="biBuildType" v-model="buildType">
                    <option v-for="ct in chartTypeOptions" :key="ct" :value="ct">{{ ct }}</option>
                  </select>
                </label>
                <div class="preview-actions" style="padding:0;border:0;justify-content:flex-start">
                  <button type="button" class="btn run" id="biBuildRun" :disabled="buildRunning" @click="runBuildQuery">
                    <template v-if="buildRunning">查询中…</template>
                    <template v-else><svg class="ic" aria-hidden="true"><use href="#i-play"/></svg>查询并预览</template>
                  </button>
                  <button type="button" class="btn ghost" id="biBuildSave" :disabled="buildSaving" @click="saveBuildChart">
                    <template v-if="buildSaving">保存中…</template>
                    <template v-else><svg class="ic" aria-hidden="true"><use href="#i-check"/></svg>保存图表</template>
                  </button>
                </div>
                <div id="biBuildErr" class="mono" :style="{ display: buildErr ? 'block' : 'none', color: 'var(--danger)', fontSize: '12px', whiteSpace: 'pre-wrap' }">{{ buildErr }}</div>
              </div>
            </div>
          </div>

          <div class="card" style="margin-top:12px">
            <div class="card-h">
              <svg class="ic" aria-hidden="true"><use href="#i-tb"/></svg>结果预览
            </div>
            <div class="card-b">
              <div id="biBuildOut">
                <div v-if="buildOut.state === 'idle'" class="muted" style="font-size:12px">设置好数据源与指标后点击「查询并预览」</div>
                <div v-else-if="buildOut.state === 'loading'" class="muted" style="font-size:12px">查询中…</div>
                <template v-else-if="buildOut.state === 'err'">
                  <div class="mono" style="color:var(--danger);font-size:12px;white-space:pre-wrap;line-height:1.6">{{ buildOut.error }}</div>
                  <pre v-if="buildOut.errorSql" class="mono" style="white-space:pre-wrap;font-size:12px;max-height:120px;overflow:auto;margin:8px 0 0">{{ buildOut.errorSql }}</pre>
                </template>
                <template v-else-if="buildOut.info">
                  <div class="muted bi-res-stats" style="font-size:12px;margin-bottom:6px">{{ buildOut.info.count }} 行 · 后端 {{ buildOut.info.elapsed }}ms · 前端 {{ buildOut.info.frontMs }}ms</div>
                  <div v-if="buildOut.info.chart && buildOut.info.chart.type === 'bar'" class="bi-chart" style="display:flex;flex-direction:column;gap:4px;margin:8px 0">
                    <div v-for="(p, idx) in buildOut.info.chart.bars" :key="idx" style="display:flex;align-items:center;gap:8px">
                      <span class="mono" style="width:110px;flex:0 0 110px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;font-size:11px" :title="p.label">{{ p.label }}</span>
                      <div style="flex:1;height:12px;background:var(--muted);border-radius:3px;overflow:hidden"><div :style="{ height: '100%', width: p.pct + '%', background: 'var(--accent)', borderRadius: '3px' }"></div></div>
                      <span class="mono" style="width:64px;text-align:right;font-size:11px">{{ p.raw }}</span>
                    </div>
                    <div v-if="buildOut.info.chart.truncated" class="muted" style="font-size:11px">仅绘制前 40 项</div>
                  </div>
                  <div v-if="buildOut.info.chart && buildOut.info.chart.type === 'line'" style="margin:8px 0">
                    <svg viewBox="0 0 320 80" style="width:100%;max-width:520px;height:96px;display:block" preserveAspectRatio="none">
                      <polyline fill="none" stroke="var(--accent)" stroke-width="2" :points="buildOut.info.chart.points"/>
                      <circle v-for="(c, idx) in buildOut.info.chart.dots" :key="idx" :cx="c[0]" :cy="c[1]" r="2" fill="var(--accent)"/>
                    </svg>
                    <div class="muted" style="font-size:11px;display:flex;justify-content:space-between;max-width:520px">
                      <span>最小 {{ buildOut.info.chart.min }}</span><span>最大 {{ buildOut.info.chart.max }}</span>
                    </div>
                    <div v-if="buildOut.info.chart.truncated" class="muted" style="font-size:11px">仅绘制前 40 项</div>
                  </div>
                  <div v-if="buildOut.info.chart && buildOut.info.chart.type === 'pie'" style="display:flex;align-items:center;gap:12px;margin:8px 0;flex-wrap:wrap">
                    <svg viewBox="0 0 120 120" style="width:110px;height:110px;flex:0 0 110px;display:block">
                      <template v-for="seg in buildOut.info.chart.segments" :key="seg.key">
                        <circle v-if="seg.full" cx="60" cy="60" r="48" :fill="seg.color"/>
                        <path v-else :d="seg.d" :fill="seg.color"/>
                      </template>
                      <circle cx="60" cy="60" r="26" fill="var(--card)"/>
                    </svg>
                    <div style="display:flex;flex-direction:column;gap:2px;min-width:0">
                      <div v-for="(it, idx) in buildOut.info.chart.legend" :key="idx" class="mono" style="font-size:11px;display:flex;align-items:center;gap:5px">
                        <span :style="{ display: 'inline-block', width: '8px', height: '8px', borderRadius: '2px', background: it.color }"></span>
                        <span style="overflow:hidden;text-overflow:ellipsis;white-space:nowrap;max-width:150px" :title="it.label">{{ it.label }}</span>
                        × {{ it.raw }}
                      </div>
                    </div>
                  </div>
                  <div v-if="buildOut.info.cols.length" class="bi-res-table-wrap" style="overflow-x:auto">
                    <table class="mini">
                      <thead><tr><th v-for="(c, ci) in buildOut.info.cols" :key="ci">{{ colLabel(c) }}</th></tr></thead>
                      <tbody class="bi-res-tbody">
                        <tr v-for="(row, ri) in buildOut.info.rows.slice(0, buildOut.shown)" :key="ri">
                          <td v-for="(c, ci) in buildOut.info.cols" :key="ci" class="mono" style="max-width:260px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap" :title="cellDisplay(row[ci])">{{ cellDisplay(row[ci]) }}</td>
                        </tr>
                      </tbody>
                    </table>
                    <div class="bi-res-more-wrap" style="margin-top:6px">
                      <button v-if="buildOut.info.rows.length > buildOut.shown" type="button" class="btn ghost bi-res-more" @click="buildOut.shown += 200">显示更多（剩余 {{ buildOut.info.rows.length - buildOut.shown }} 行）</button>
                    </div>
                  </div>
                  <div v-else class="muted" style="font-size:12px">无列信息</div>
                  <div v-if="buildOut.info.sql" class="bi-res-sql" style="margin-top:10px">
                    <div style="display:flex;align-items:center;gap:8px;margin-bottom:4px">
                      <span class="muted" style="font-size:12px">SQL</span><span class="spacer"></span>
                      <button type="button" class="btn ghost" data-bi-copy-sql @click="copySqlText(buildOut.info.sql)">
                        <svg class="ic" aria-hidden="true"><use href="#i-copy"/></svg>复制 SQL
                      </button>
                    </div>
                    <pre class="mono" style="white-space:pre-wrap;font-size:12px;max-height:120px;overflow:auto;margin:0">{{ buildOut.info.sql }}</pre>
                  </div>
                </template>
              </div>
            </div>
          </div>
        </div>

        <!-- ================= 仪表板 ================= -->
        <div class="bi-real-sec" id="biSecDash" style="margin-top:12px" v-show="activeTab === 'dash'">
          <div class="card">
            <div class="card-h">
              <svg class="ic" aria-hidden="true"><use href="#i-tb"/></svg>仪表板
              <span class="muted">GET/POST /api/bi/dashboards</span>
              <span class="spacer"></span>
              <button type="button" class="btn ghost" id="biDashRefresh" @click="loadDashboards">
                <svg class="ic" aria-hidden="true"><use href="#i-refresh"/></svg>刷新
              </button>
              <button type="button" class="btn ghost" id="biDashNew" @click="openDashModal">
                <svg class="ic" aria-hidden="true"><use href="#i-plus"/></svg>新建仪表板
              </button>
            </div>
            <div class="card-b">
              <div style="display:flex;gap:8px;align-items:center;margin-bottom:8px">
                <label class="field" style="flex-direction:row;align-items:center;gap:6px">连接
                  <select id="biDashConn" class="inp" style="min-width:220px" :value="lastConnId" @change="onConnChange('dash', $event)">
                    <option v-for="c in conns" :key="c.id" :value="c.id">{{ c.name }} · {{ c.db }}</option>
                  </select>
                </label>
              </div>
              <div id="biDashStat" class="muted" style="font-size:12px;margin-bottom:8px">{{ dash.stat }}</div>
              <div id="biDashErr" class="mono" :style="{ display: dash.err ? 'block' : 'none', color: 'var(--danger)', fontSize: '12px', whiteSpace: 'pre-wrap', marginBottom: '8px' }">{{ dash.err }}</div>
              <div id="biDashList">
                <div v-if="dash.loaded && !dash.items.length" class="empty">还没有仪表板</div>
                <template v-else>
                  <div v-for="d in dashShown" :key="d.name" class="card" style="margin-bottom:8px">
                    <div class="card-h" style="flex-wrap:wrap;gap:6px">
                      <b>{{ txt(d.name) }}</b>
                      <span v-if="txt(specOf(d).title)" class="muted">{{ txt(specOf(d).title) }}</span>
                      <span class="badge n">{{ Array.isArray(specOf(d).widgets) ? specOf(d).widgets.length : 0 }} 个图表</span>
                      <span class="spacer"></span>
                      <span class="muted">{{ fmtTime(d && d.updated_at_ms) }}</span>
                    </div>
                    <div class="card-b">
                      <div class="preview-actions" style="padding:0;border:0">
                        <button type="button" class="btn run" data-bi-act="dash-run" :data-bi-name="txt(d.name)" :disabled="dashRun.running" @click="runDashboard(txt(d.name))">
                          <template v-if="dashRun.running && dashRunningName === txt(d.name)">加载中…</template>
                          <template v-else><svg class="ic" aria-hidden="true"><use href="#i-play"/></svg>加载图表</template>
                        </button>
                        <button type="button" class="btn ghost" data-bi-act="dash-del" :data-bi-name="txt(d.name)" :disabled="deletingDash === txt(d.name)" @click="deleteSavedDashboard(txt(d.name))">
                          <svg class="ic" aria-hidden="true"><use href="#i-tr"/></svg>删除
                        </button>
                      </div>
                    </div>
                  </div>
                  <div v-if="dash.items.length > 200" class="muted" style="font-size:12px;margin-top:4px">仅显示前 200 个</div>
                </template>
              </div>
              <div id="biDashOut" style="margin-top:12px">
                <div v-if="dashRun.open" class="card">
                  <div class="card-h">
                    <svg class="ic" aria-hidden="true"><use href="#i-tb"/></svg><span id="biDashRunTitle">{{ dashRunTitle }}</span>
                  </div>
                  <div class="card-b">
                    <div v-if="dashRun.truncated" class="muted" style="font-size:12px;margin-bottom:8px">仅加载前 8 个图表</div>
                    <div id="biDashGrid" style="display:grid;grid-template-columns:repeat(auto-fit,minmax(280px,1fr));gap:12px">
                      <div v-if="!dashRun.widgets.length" class="muted" style="font-size:12px">该仪表板没有图表</div>
                      <div v-for="(rec, idx) in dashRun.widgets" :key="idx" class="card">
                        <div class="card-h"><b>{{ rec.chart || ('图表 ' + (idx + 1)) }}</b></div>
                        <div class="card-b">
                          <template v-if="rec.state === 'loading'">
                            <div class="muted" style="font-size:12px">加载中…</div>
                          </template>
                          <template v-else-if="rec.state === 'err'">
                            <div class="mono" style="color:var(--danger);font-size:12px;white-space:pre-wrap;line-height:1.6">{{ rec.error }}</div>
                            <pre v-if="rec.errorSql" class="mono" style="white-space:pre-wrap;font-size:12px;max-height:120px;overflow:auto;margin:8px 0 0">{{ rec.errorSql }}</pre>
                          </template>
                          <template v-else-if="rec.info">
                            <div class="muted bi-res-stats" style="font-size:12px;margin-bottom:6px">{{ rec.info.count }} 行 · 后端 {{ rec.info.elapsed }}ms · 前端 {{ rec.info.frontMs }}ms</div>
                            <div v-if="rec.info.chart && rec.info.chart.type === 'bar'" class="bi-chart" style="display:flex;flex-direction:column;gap:4px;margin:8px 0">
                              <div v-for="(p, bi) in rec.info.chart.bars" :key="bi" style="display:flex;align-items:center;gap:8px">
                                <span class="mono" style="width:110px;flex:0 0 110px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;font-size:11px" :title="p.label">{{ p.label }}</span>
                                <div style="flex:1;height:12px;background:var(--muted);border-radius:3px;overflow:hidden"><div :style="{ height: '100%', width: p.pct + '%', background: 'var(--accent)', borderRadius: '3px' }"></div></div>
                                <span class="mono" style="width:64px;text-align:right;font-size:11px">{{ p.raw }}</span>
                              </div>
                              <div v-if="rec.info.chart.truncated" class="muted" style="font-size:11px">仅绘制前 40 项</div>
                            </div>
                            <div v-if="rec.info.chart && rec.info.chart.type === 'line'" style="margin:8px 0">
                              <svg viewBox="0 0 320 80" style="width:100%;max-width:520px;height:96px;display:block" preserveAspectRatio="none">
                                <polyline fill="none" stroke="var(--accent)" stroke-width="2" :points="rec.info.chart.points"/>
                                <circle v-for="(c, ci) in rec.info.chart.dots" :key="ci" :cx="c[0]" :cy="c[1]" r="2" fill="var(--accent)"/>
                              </svg>
                              <div class="muted" style="font-size:11px;display:flex;justify-content:space-between;max-width:520px">
                                <span>最小 {{ rec.info.chart.min }}</span><span>最大 {{ rec.info.chart.max }}</span>
                              </div>
                              <div v-if="rec.info.chart.truncated" class="muted" style="font-size:11px">仅绘制前 40 项</div>
                            </div>
                            <div v-if="rec.info.chart && rec.info.chart.type === 'pie'" style="display:flex;align-items:center;gap:12px;margin:8px 0;flex-wrap:wrap">
                              <svg viewBox="0 0 120 120" style="width:110px;height:110px;flex:0 0 110px;display:block">
                                <template v-for="seg in rec.info.chart.segments" :key="seg.key">
                                  <circle v-if="seg.full" cx="60" cy="60" r="48" :fill="seg.color"/>
                                  <path v-else :d="seg.d" :fill="seg.color"/>
                                </template>
                                <circle cx="60" cy="60" r="26" fill="var(--card)"/>
                              </svg>
                              <div style="display:flex;flex-direction:column;gap:2px;min-width:0">
                                <div v-for="(it, li) in rec.info.chart.legend" :key="li" class="mono" style="font-size:11px;display:flex;align-items:center;gap:5px">
                                  <span :style="{ display: 'inline-block', width: '8px', height: '8px', borderRadius: '2px', background: it.color }"></span>
                                  <span style="overflow:hidden;text-overflow:ellipsis;white-space:nowrap;max-width:150px" :title="it.label">{{ it.label }}</span>
                                  × {{ it.raw }}
                                </div>
                              </div>
                            </div>
                            <div v-if="rec.info.cols.length" class="bi-res-table-wrap" style="overflow-x:auto">
                              <table class="mini">
                                <thead><tr><th v-for="(c, ci) in rec.info.cols" :key="ci">{{ colLabel(c) }}</th></tr></thead>
                                <tbody class="bi-res-tbody">
                                  <tr v-for="(row, ri) in rec.info.rows.slice(0, 50)" :key="ri">
                                    <td v-for="(c, ci) in rec.info.cols" :key="ci" class="mono" style="max-width:260px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap" :title="cellDisplay(row[ci])">{{ cellDisplay(row[ci]) }}</td>
                                  </tr>
                                </tbody>
                              </table>
                              <div v-if="rec.info.rows.length > 50" class="muted" style="font-size:11px;margin-top:4px">仅显示前 50 行</div>
                            </div>
                            <div v-else class="muted" style="font-size:12px">无列信息</div>
                          </template>
                        </div>
                      </div>
                    </div>
                  </div>
                </div>
              </div>
            </div>
          </div>
        </div>
      </template>
    </div>

    <!-- ================= 删除确认弹窗 ================= -->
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
            <input type="checkbox" id="cfAck" ref="confirmAckEl" v-model="confirmState.ack">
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

    <!-- ================= 新建仪表板弹窗 ================= -->
    <div v-if="dashModal.open" class="modal-backdrop" style="z-index:420" tabindex="-1" @click.self="closeDashModal">
      <div class="modal" style="width:480px" role="dialog" aria-modal="true" aria-label="新建仪表板">
        <div class="modal-h">
          <svg class="ic" aria-hidden="true"><use href="#i-plus"/></svg>新建仪表板
          <span class="spacer"></span>
          <button type="button" class="icon-btn" id="biDashMX" title="关闭" @click="closeDashModal">
            <svg class="ic" aria-hidden="true"><use href="#i-x"/></svg>
          </button>
        </div>
        <div class="modal-b">
          <label class="field">名称
            <input class="inp" id="biDashMName" ref="dashNameInputEl" v-model="dashModal.name" maxlength="120">
          </label>
          <label class="field">标题
            <input class="inp" id="biDashMTitle" placeholder="可选" v-model="dashModal.title">
          </label>
          <div class="field">图表（可多选）
            <div id="biDashMCharts" style="max-height:200px;overflow:auto;border:1px solid var(--border);border-radius:6px;padding:6px">
              <div v-if="dashModal.chartsLoading" class="muted" style="font-size:12px">加载中…</div>
              <div v-else-if="dashModal.chartLoadErr" class="muted" style="font-size:12px">加载图表失败</div>
              <div v-else-if="!dashModal.charts.length" class="muted" style="font-size:12px">请先在「新建图表」保存图表</div>
              <template v-else>
                <label v-for="c in dashModal.charts" :key="txt(c && c.name)" class="bi-dash-mchart" style="display:flex;align-items:center;gap:6px;padding:3px 0;cursor:pointer">
                  <input
                    type="checkbox" class="bi-dash-mcb" :value="txt(c && c.name)"
                    :checked="dashModal.selectedOrder.indexOf(txt(c && c.name)) >= 0"
                    @change="onDashChartToggle(txt(c && c.name), $event.target.checked)">
                  <span class="mono" style="font-size:12px;flex:1;min-width:0;overflow:hidden;text-overflow:ellipsis;white-space:nowrap">{{ txt(c && c.name) }}</span>
                  <span v-if="txt(specOf(c).title)" class="muted" style="font-size:11px">{{ txt(specOf(c).title) }}</span>
                  <span class="badge y">{{ txt(specOf(c).chart_type) || 'table' }}</span>
                </label>
              </template>
            </div>
          </div>
          <div id="biDashMErr" class="mono" :style="{ display: dashModal.err ? 'block' : 'none', color: 'var(--danger)', fontSize: '12px', whiteSpace: 'pre-wrap' }">{{ dashModal.err }}</div>
        </div>
        <div class="modal-f">
          <button type="button" class="btn ghost" id="biDashMCancel" @click="closeDashModal">取消</button>
          <span class="spacer"></span>
          <button type="button" class="btn run" id="biDashMCreate" :disabled="dashModalCreateDisabled" @click="createDashboard">
            <template v-if="dashModal.creating">保存中…</template>
            <template v-else><svg class="ic" aria-hidden="true"><use href="#i-check"/></svg><span>创建仪表板</span></template>
          </button>
        </div>
      </div>
    </div>
  </div>
</template>

<style>
.bi-real-sec{min-width:0}
.bi-res-table-wrap{overflow-x:auto}
.bi-metric-row .inp,.bi-where-row .inp{min-width:0}
.bi-dash-mchart{min-width:0}
@media (max-width:820px){
  #biSecBuild .split2{grid-template-columns:1fr}
  .bi-metric-row,.bi-where-row{flex-wrap:wrap}
  .bi-metric-row .bi-m-fn{flex:0 0 86px}
  .bi-metric-row .bi-m-col,.bi-where-row .bi-w-col{flex:1 1 110px!important}
  .bi-metric-row .bi-m-alias{flex:1 1 80px;width:auto!important;min-width:70px}
  .bi-where-row .bi-w-op{flex:0 0 96px;width:96px!important}
  .bi-where-row .bi-w-val{flex:1 1 100px!important;min-width:90px!important}
  .bi-metric-row .bi-m-del,.bi-where-row .bi-w-del{flex:0 0 auto}
  .bi-res-table-wrap table.mini{display:table!important;white-space:nowrap}
  .bi-res-table-wrap{overflow-x:auto;-webkit-overflow-scrolling:touch}
}
</style>
