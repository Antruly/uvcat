<script setup>
import { ref, reactive, computed, watch, onMounted, onBeforeUnmount, nextTick } from 'vue'
import { S, ensureOpen, toast, takeSchedulePrefill } from '../../../store'
import {
  txt, rawErr, fmtErr, listSchedules, addSchedule, removeSchedule, enableSchedule,
  runScheduleNow, listTaskRuns, clearTaskRuns, fetchSchemasRaw, fetchTransferTemplates
} from './schedule/scheduleApi'
import {
  isSqlConn, KIND_INFO, KIND_OPTIONS, KIND_SUPPORT_TEXT, kindLabel, fmtLocal, fmtInterval, apiName,
  connOptionLabel, findTaskConn, taskConnText, nativeHintFor, clampLimit,
  fmtSchedule, fmtNextRun, fmtRuns, UNIT_OPTIONS, WEEKDAY_OPTIONS
} from './schedule/scheduleHelpers'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

let alive = true

/* 真实接口证据标记（无 mock，仅记录最近一次调用的结果供探针核对） */
function mark(name, info) {
  try {
    window[name] = Object.assign({ at: Date.now() }, info || {})
  } catch (e) {}
}

function throwApi(j, fallback) {
  const msg = rawErr(j, fallback)
  const e = new Error(msg)
  if (j && j.__status) e.__status = j.__status
  throw e
}

/* ---------- 可用连接 ---------- */
const allConns = computed(() => {
  const list = (S.connections || []).filter(c => c && c.id)
  if (props.conn && props.conn.id && !list.some(c => c.id === props.conn.id)) {
    return list.concat([props.conn])
  }
  return list
})
const sqlConns = computed(() => allConns.value.filter(isSqlConn))

function findSqlConn(id) {
  if (!id) return null
  return sqlConns.value.find(c => c.id === id) || null
}

/* ---------- 页签 ---------- */
const activeTab = ref('tasks')
const busyCount = ref(0)
const topError = ref('')

function beginBusy() {
  busyCount.value++
}
function endBusy() {
  if (busyCount.value > 0) busyCount.value--
}

/* ---------- 任务列表 ---------- */
const tasksState = reactive({
  loaded: false,
  loading: false,
  seq: 0,
  elapsed: 0,
  tasks: [],
  error: ''
})
const runningIds = reactive({})
const rowBusy = reactive({})
let pollTimer = null
let pollId = null
let pollTries = 0

function findTask(id) {
  const key = txt(id)
  return (tasksState.tasks || []).find(x => x && txt(x.id) === key) || null
}
function isRowDisabled(id) {
  const key = txt(id)
  return !!runningIds[key] || !!rowBusy[key]
}
function syncRunTaskOptions() {
  if (runFilters.taskId && !(tasksState.tasks || []).some(x => x && txt(x.id) === runFilters.taskId)) {
    runFilters.taskId = ''
    if (activeTab.value === 'runs' && runsState.loaded) loadRuns(true)
  }
}

const taskStats = computed(() => {
  const list = tasksState.tasks || []
  const n = list.length
  let en = 0
  for (let i = 0; i < n; i++) {
    if (list[i] && list[i].enabled) en++
  }
  return { n, en, dis: n - en }
})

const taskStatText = computed(() => {
  if (tasksState.loading || (!tasksState.loaded && !tasksState.error)) return '加载中…'
  if (tasksState.error) return '加载失败'
  const s = taskStats.value
  return '共 ' + s.n + ' 个任务 · 启用 ' + s.en + ' · 停用 ' + s.dis + ' · 后端耗时 ' + (tasksState.elapsed || 0) + 'ms'
})

const shownTasks = computed(() => (tasksState.tasks || []).slice(0, 200))

async function loadTasks(force) {
  if (!force && (tasksState.loaded || tasksState.loading)) return
  tasksState.loading = true
  const my = ++tasksState.seq
  const t0 = Date.now()
  beginBusy()
  try {
    const j = await listSchedules()
    if (!alive || my !== tasksState.seq) return
    if (!(j && j.ok === true)) throwApi(j, '读取任务列表失败')
    tasksState.elapsed = Date.now() - t0
    tasksState.tasks = Array.isArray(j.tasks) ? j.tasks : []
    tasksState.loaded = true
    tasksState.loading = false
    tasksState.error = ''
    topError.value = ''
    mark('__uvLastScheduleTasks', {
      ok: true, count: tasksState.tasks.length, elapsed_ms: tasksState.elapsed,
      status: j && j.__status
    })
    syncRunTaskOptions()
  } catch (e) {
    if (!alive || my !== tasksState.seq) return
    tasksState.loading = false
    tasksState.error = fmtErr(e)
    topError.value = tasksState.error
    if (!tasksState.tasks.length) tasksState.loaded = false
    else tasksState.loaded = true
    mark('__uvLastScheduleTasks', {
      ok: false, error: tasksState.error,
      status: (e && e.__status) || 0
    })
    syncRunTaskOptions()
  } finally {
    endBusy()
  }
}

async function doEnable(id) {
  const task = findTask(id)
  if (!task) { toast('任务不存在', 'i-x'); return }
  const key = txt(task.id)
  const want = !task.enabled
  rowBusy[key] = true
  try {
    const j = await enableSchedule(key, want)
    if (!alive) return
    if (!(j && j.ok === true)) throwApi(j, '切换启用状态失败')
    topError.value = ''
    mark('__uvLastScheduleEnable', {
      ok: true, id: key, enabled: want, name: txt(task.name),
      status: j && j.__status
    })
    toast((want ? '已启用 ' : '已停用 ') + txt(task.name))
    await loadTasks(true)
  } catch (e) {
    if (!alive) return
    topError.value = fmtErr(e)
    mark('__uvLastScheduleEnable', {
      ok: false, id: key, enabled: want, error: topError.value,
      status: (e && e.__status) || 0
    })
  } finally {
    delete rowBusy[key]
  }
}

async function doDelete(id) {
  const task = findTask(id)
  if (!task) { toast('任务不存在', 'i-x'); return }
  const key = txt(task.id)
  const name = txt(task.name)
  const yes = await askConfirm({
    action: '删除定时任务',
    title: '删除定时任务',
    target: key + ' · ' + name,
    message: '删除后不再自动执行，已运行的备份文件不会被删除。',
    okText: '确认删除',
    danger: true
  })
  if (!yes || !alive) return
  rowBusy[key] = true
  try {
    const j = await removeSchedule(key)
    if (!alive) return
    if (!(j && j.ok === true)) throwApi(j, '删除任务失败')
    topError.value = ''
    mark('__uvLastScheduleDelete', {
      ok: true, id: key, name: name, removed: txt(j && j.removed) || key,
      status: j && j.__status
    })
    toast('已删除任务：' + name)
    await loadTasks(true)
  } catch (e) {
    if (!alive) return
    topError.value = fmtErr(e)
    mark('__uvLastScheduleDelete', {
      ok: false, id: key, name: name, error: topError.value,
      status: (e && e.__status) || 0
    })
  } finally {
    delete rowBusy[key]
  }
}

function stopPoll(releaseId) {
  if (pollTimer) { clearInterval(pollTimer); pollTimer = null }
  if (releaseId && pollId) delete runningIds[pollId]
  pollId = null
  pollTries = 0
}

function finishPoll(id) {
  if (pollTimer) { clearInterval(pollTimer); pollTimer = null }
  delete runningIds[id]
  if (pollId === id) pollId = null
  pollTries = 0
  loadTasks(true)
  // 运行历史只在当前页签可见时刷新；切到运行历史页签时会强制拉最新，
  // 避免先前的预加载把刚完成的定时/手动记录挡在缓存状态里。
  if (activeTab.value === 'runs') loadRuns(true)
}

function startPoll(id, prevLastRun) {
  if (pollTimer) { clearInterval(pollTimer); pollTimer = null }
  if (pollId && pollId !== id) delete runningIds[pollId]
  pollId = id
  pollTries = 0
  pollTimer = setInterval(async () => {
    if (!alive) { stopPoll(true); return }
    if (pollId !== id) return
    pollTries++
    const tries = pollTries
    const t0 = Date.now()
    try {
      const j = await listSchedules()
      if (!alive || pollId !== id) return
      if (!(j && j.ok === true)) throw new Error(rawErr(j, '轮询任务状态失败'))
      tasksState.elapsed = Date.now() - t0
      tasksState.tasks = Array.isArray(j.tasks) ? j.tasks : []
      syncRunTaskOptions()
      const t = findTask(id)
      const st = t ? txt(t.last_status) : ''
      const lr = t ? txt(t.last_run) : ''
      const changed = lr !== prevLastRun
      const doneStatus = (st === 'ok' || st === 'error' || st === 'skipped')
      if (!t || (st !== 'running' && (changed || doneStatus)) || tries >= 25) finishPoll(id)
    } catch (e) {
      if (!alive || pollId !== id) return
      stopPoll(true)
      topError.value = fmtErr(e)
    }
  }, 800)
}

async function doRun(id) {
  const task = findTask(id)
  if (!task) { toast('任务不存在', 'i-x'); return }
  const key = txt(task.id)
  if (runningIds[key]) return
  stopPoll(true)
  runningIds[key] = true
  const prevLastRun = txt(task.last_run)
  const name = txt(task.name)
  try {
    const j = await runScheduleNow(key)
    if (!alive) return
    if (!(j && j.ok === true)) throwApi(j, '触发执行失败')
    topError.value = ''
    mark('__uvLastScheduleRun', {
      ok: true, id: key, name: name, started: !!(j && j.started),
      status: j && j.__status
    })
    toast('已触发执行：' + name)
    startPoll(key, prevLastRun)
  } catch (e) {
    if (!alive) return
    delete runningIds[key]
    topError.value = fmtErr(e)
    mark('__uvLastScheduleRun', {
      ok: false, id: key, name: name, error: topError.value,
      status: (e && e.__status) || 0
    })
  }
}

/* ---------- 新建任务 ---------- */
const newLoaded = ref(false)
let newSchemaSeq = 0
let tplSeq = 0
const intervalInput = ref(null)

function initialKindFields() {
  return {
    sql: '',
    format: 'csv',
    table: '',
    file: '',
    hasHeader: true,
    targetConnId: '',
    targetSchema: '',
    includeDeletes: false,
    includeDrops: false,
    templateName: ''
  }
}

const newForm = reactive({
  name: '',
  kind: 'schema',
  connId: '',
  schema: '',
  schemaMode: 'input',
  schemaOptions: [],
  schemaLoading: false,
  schemaHint: '',
  scheduleMode: 'interval',
  intervalValue: '60',
  intervalUnit: 'second',
  runLimitMode: 'loop',
  runLimitCount: '3',
  weekdays: [1, 2, 3, 4, 5],
  weeklyTime: '03:00:00',
  weeklyMaxRuns: '',
  dateValue: '',
  dateTime: '03:00:00',
  enabled: true,
  outDir: '',
  formErr: '',
  adding: false,
  templateMode: 'input',
  templateNames: [],
  templateLoading: false,
  templateLoaded: false,
  templateHint: '',
  ...initialKindFields()
})

const selectedSourceConn = computed(() => findSqlConn(newForm.connId))
const targetConnList = computed(() => {
  const src = selectedSourceConn.value
  return sqlConns.value.filter(c => !src || c.id !== src.id)
})
const nativeHint = computed(() => nativeHintFor(selectedSourceConn.value))
const isSyncKind = computed(() => ['sync_structure', 'sync_data', 'transfer', 'transfer_template'].includes(newForm.kind))

function applyKindDefaults(kind) {
  Object.assign(newForm, {
    sql: '',
    format: kind === 'native' ? 'sql_dump' : 'csv',
    table: '',
    file: '',
    hasHeader: true,
    targetConnId: '',
    targetSchema: '',
    includeDeletes: false,
    includeDrops: false,
    templateName: ''
  })
  resetTemplateState()
}
function resetTemplateState() {
  tplSeq++
  newForm.templateMode = 'input'
  newForm.templateNames = []
  newForm.templateLoading = false
  newForm.templateLoaded = false
  newForm.templateHint = ''
  newForm.templateName = ''
}

function syncTargetConn() {
  if (!isSyncKind.value) return
  const list = targetConnList.value
  if (!list.some(c => c.id === newForm.targetConnId)) {
    newForm.targetConnId = list.length ? list[0].id : ''
  }
}

async function loadNewSchemas(conn, preferredSchema) {
  const my = ++newSchemaSeq
  const isSqlite = !!conn && String(conn.db || '').toLowerCase() === 'sqlite'
  const dbDefault = conn ? txt(conn.dbname || '') : ''
  const preferred = String(preferredSchema || '').trim()
  if (!conn) {
    newForm.schemaMode = 'input'
    newForm.schemaOptions = []
    newForm.schemaLoading = false
    newForm.schema = preferred
    newForm.schemaHint = ''
    return
  }
  newForm.schemaMode = 'select'
  newForm.schemaOptions = []
  newForm.schemaLoading = true
  newForm.schema = ''
  newForm.schemaHint = '加载库中…'
  try {
    const cidv = await ensureOpen(conn)
    if (!alive || my !== newSchemaSeq) return
    const j = await fetchSchemasRaw(cidv)
    if (!alive || my !== newSchemaSeq) return
    let arr = []
    if (Array.isArray(j)) arr = j
    else if (j && j.ok === false) throw new Error(rawErr(j, '读取库列表失败'))
    else arr = (j && (j.schemas || j.items)) || []
    if (!Array.isArray(arr)) arr = []
    const names = arr.map(x => (typeof x === 'string' ? x : (x && (x.name || x.schema || x.database)) || '')).filter(Boolean)
    if (!names.length) {
      newForm.schemaMode = 'input'
      newForm.schemaOptions = []
      newForm.schemaLoading = false
      newForm.schema = preferred || dbDefault
      newForm.schemaHint = ''
      return
    }
    let pick = ''
    if (preferred) {
      if (names.indexOf(preferred) >= 0) pick = preferred
      else {
        // 预填的库/模式不在服务端列表里时保留用户值，允许手工输入
        newForm.schemaMode = 'input'
        newForm.schemaOptions = names
        newForm.schemaLoading = false
        newForm.schema = preferred
        newForm.schemaHint = ''
        return
      }
    }
    if (!pick) {
      if (isSqlite && names.indexOf('main') >= 0) pick = 'main'
      else if (dbDefault && names.indexOf(dbDefault) >= 0) pick = dbDefault
      else pick = names[0]
    }
    newForm.schemaMode = 'select'
    newForm.schemaOptions = names
    newForm.schemaLoading = false
    newForm.schema = pick
    newForm.schemaHint = ''
  } catch (e) {
    if (!alive || my !== newSchemaSeq) return
    newForm.schemaMode = 'input'
    newForm.schemaOptions = []
    newForm.schemaLoading = false
    newForm.schema = preferred || dbDefault
    newForm.schemaHint = fmtErr(e)
  }
}

async function loadTemplates() {
  const my = ++tplSeq
  newForm.templateLoading = true
  newForm.templateMode = 'select'
  newForm.templateNames = []
  newForm.templateName = ''
  newForm.templateHint = '加载模板中…'
  try {
    const j = await fetchTransferTemplates()
    if (!alive || my !== tplSeq) return
    if (!(j && j.ok === true)) throw new Error(rawErr(j, '读取传输模板失败'))
    const arr = Array.isArray(j.templates) ? j.templates : []
    const names = arr.map(x => txt(x && x.name).trim()).filter(Boolean)
    newForm.templateLoading = false
    newForm.templateLoaded = true
    newForm.templateNames = names
    if (!names.length) {
      newForm.templateMode = 'input'
      newForm.templateName = ''
      newForm.templateHint = '暂无传输模板，请先在「数据同步 / 传输」中保存模板'
      return
    }
    newForm.templateMode = 'select'
    newForm.templateName = names[0]
    newForm.templateHint = ''
  } catch (e) {
    if (!alive || my !== tplSeq) return
    newForm.templateLoading = false
    newForm.templateLoaded = false
    newForm.templateNames = []
    newForm.templateMode = 'input'
    newForm.templateName = ''
    newForm.templateHint = '暂无传输模板，请先在「数据同步 / 传输」中保存模板（' + fmtErr(e) + '）'
  }
}

function initNewTab(force) {
  newLoaded.value = true
  if (force) {
    newSchemaSeq++
    resetTemplateState()
  }
  const list = sqlConns.value
  const prev = newForm.connId
  if (!list.length) {
    newForm.connId = ''
  } else if (!prev || !list.some(c => c.id === prev)) {
    let pick = ''
    if (props.conn && list.some(c => c.id === props.conn.id)) pick = props.conn.id
    else if (S.curConnId && list.some(c => c.id === S.curConnId)) pick = S.curConnId
    newForm.connId = pick || list[0].id
  }
  applyKindDefaults(newForm.kind)
  loadNewSchemas(selectedSourceConn.value)
  syncTargetConn()
  if (newForm.kind === 'transfer_template') loadTemplates()
}

function onNewConnChange(e) {
  if (e && e.target) newForm.connId = e.target.value
  loadNewSchemas(selectedSourceConn.value)
  syncTargetConn()
}

function onKindChange(e) {
  if (e && e.target) newForm.kind = e.target.value
  resetTemplateState()
  applyKindDefaults(newForm.kind)
  syncTargetConn()
  if (newForm.kind === 'transfer_template') loadTemplates()
}

function normalizeTimeInput(raw) {
  const s = String(raw == null ? '' : raw).trim()
  const m = /^(\d{1,2}):(\d{1,2})(?::(\d{1,2}))?$/.exec(s)
  if (!m) return null
  const hh = Number(m[1]), mm = Number(m[2]), ss = m[3] == null ? 0 : Number(m[3])
  if (!(hh >= 0 && hh <= 23 && mm >= 0 && mm <= 59 && ss >= 0 && ss <= 59)) return null
  const p2 = n => (n < 10 ? '0' : '') + n
  return p2(hh) + ':' + p2(mm) + ':' + p2(ss)
}

function isValidDateInput(raw) {
  const m = /^(\d{4})-(\d{2})-(\d{2})$/.exec(String(raw || '').trim())
  if (!m) return false
  const y = Number(m[1]), mo = Number(m[2]), d = Number(m[3])
  if (y < 1970 || mo < 1 || mo > 12 || d < 1) return false
  const dt = new Date(y, mo - 1, d)
  return dt.getFullYear() === y && dt.getMonth() === mo - 1 && dt.getDate() === d
}

function validateScheduleFields() {
  const mode = newForm.scheduleMode
  if (mode === 'interval') {
    const raw = String(newForm.intervalValue == null ? '' : newForm.intervalValue).trim()
    const n = Number(raw)
    if (!/^\d+$/.test(raw) || !isFinite(n) || n < 1) return '间隔数值必须大于 0'
    if (!UNIT_OPTIONS.some(o => o[0] === newForm.intervalUnit)) return '间隔单位必须是 second / minute / hour / day'
    if (newForm.runLimitMode === 'count') {
      const c = String(newForm.runLimitCount == null ? '' : newForm.runLimitCount).trim()
      if (!/^\d+$/.test(c) || Number(c) < 1) return '执行次数必须为大于等于 1 的整数'
    }
    return ''
  }
  if (mode === 'weekly') {
    const wd = (Array.isArray(newForm.weekdays) ? newForm.weekdays : []).map(Number).filter(n => n >= 1 && n <= 7)
    if (!wd.length) return '每周模式至少选择一个星期'
    if (!normalizeTimeInput(newForm.weeklyTime)) return '时间格式必须为 HH:MM:SS（时 0-23，分/秒 0-59）'
    const m = String(newForm.weeklyMaxRuns == null ? '' : newForm.weeklyMaxRuns).trim()
    if (m !== '' && (!/^\d+$/.test(m) || Number(m) < 0)) return '执行次数不能小于 0'
    return ''
  }
  if (mode === 'date') {
    if (!isValidDateInput(newForm.dateValue)) return '日期格式必须为 YYYY-MM-DD 且日期合法'
    const tn = normalizeTimeInput(newForm.dateTime)
    if (!tn) return '时间格式必须为 HH:MM:SS（时 0-23，分/秒 0-59）'
    const p = String(newForm.dateValue).split('-').map(Number)
    const t = tn.split(':').map(Number)
    const dt = new Date(p[0], p[1] - 1, p[2], t[0], t[1], t[2])
    if (isNaN(dt.getTime())) return '日期时间无效'
    if (dt.getTime() <= Date.now()) return '指定日期时间不能早于当前时间（本地时区）'
    return ''
  }
  return 'mode 必须是 interval / weekly / date'
}

function applySchedulePayload(payload) {
  const mode = newForm.scheduleMode
  if (mode === 'interval') {
    payload.mode = 'interval'
    payload.interval_value = Number(String(newForm.intervalValue).trim())
    payload.interval_unit = newForm.intervalUnit
    if (newForm.runLimitMode === 'once') payload.max_runs = 1
    else if (newForm.runLimitMode === 'count') payload.max_runs = Number(String(newForm.runLimitCount).trim())
    else payload.max_runs = 0
    payload.interval_sec = payload.interval_value *
      ({ second: 1, minute: 60, hour: 3600, day: 86400 })[payload.interval_unit]
  } else if (mode === 'weekly') {
    payload.mode = 'weekly'
    payload.weekdays = Array.from(new Set(newForm.weekdays.map(Number).filter(n => n >= 1 && n <= 7))).sort((a, b) => a - b)
    payload.time = normalizeTimeInput(newForm.weeklyTime)
    const m = String(newForm.weeklyMaxRuns == null ? '' : newForm.weeklyMaxRuns).trim()
    payload.max_runs = m === '' ? 0 : Number(m)
  } else {
    payload.mode = 'date'
    payload.date = String(newForm.dateValue || '').trim()
    payload.time = normalizeTimeInput(newForm.dateTime)
    payload.max_runs = 1
  }
}

function buildPayload() {
  const kind = newForm.kind
  const conn = selectedSourceConn.value
  const payload = {
    name: String(newForm.name || '').trim(),
    kind: kind,
    connection_id: apiName(conn),
    schema: String(newForm.schema || '').trim(),
    enabled: !!newForm.enabled
  }
  applySchedulePayload(payload)
  const outDir = String(newForm.outDir || '').trim()
  if (outDir) payload.out_dir = outDir
  if (kind === 'query' || kind === 'export') {
    const sql = String(newForm.sql || '').trim()
    if (sql) payload.sql = sql
  }
  if (kind === 'export' || kind === 'import' || kind === 'native') {
    const fmtv = String(newForm.format || '').trim()
    if (fmtv) payload.format = fmtv
  }
  if (kind === 'export' || kind === 'import') {
    const table = String(newForm.table || '').trim()
    if (table) payload.table = table
  }
  if (kind === 'import') {
    const file = String(newForm.file || '').trim()
    if (file) payload.file = file
    payload.has_header = !!newForm.hasHeader
  }
  if (kind === 'sync_structure' || kind === 'sync_data' || kind === 'transfer' || kind === 'transfer_template') {
    const tgt = findSqlConn(newForm.targetConnId)
    const tname = apiName(tgt)
    if (tname) payload.target_connection_id = tname
    if (kind === 'transfer_template') {
      const tpl = String(newForm.templateName || '').trim()
      if (tpl) payload.template_name = tpl
    } else {
      const ts = String(newForm.targetSchema || '').trim()
      if (ts) payload.target_schema = ts
    }
  }
  if (kind === 'sync_data' || kind === 'transfer') {
    payload.include_deletes = !!newForm.includeDeletes
  }
  if (kind === 'sync_structure' || kind === 'transfer') {
    payload.include_drops = !!newForm.includeDrops
  }
  return payload
}

async function submitAdd() {
  if (newForm.adding) return
  newForm.formErr = ''
  const schedErr = validateScheduleFields()
  if (schedErr) {
    newForm.formErr = schedErr
    try { if (intervalInput.value) intervalInput.value.focus() } catch (e) {}
    return
  }
  const payload = buildPayload()
  newForm.adding = true
  try {
    const j = await addSchedule(payload)
    if (!alive) return
    if (!(j && j.ok === true)) throwApi(j, '创建任务失败')
    newForm.formErr = ''
    const nm = payload.name || ((payload.kind || '') + '-' + (payload.schema || ''))
    mark('__uvLastScheduleAdd', {
      ok: true, id: txt(j && j.id), name: payload.name, kind: payload.kind,
      schema: payload.schema, connection_id: payload.connection_id,
      mode: payload.mode, interval_sec: payload.interval_sec,
      interval_value: payload.interval_value, interval_unit: payload.interval_unit,
      max_runs: payload.max_runs, weekdays: payload.weekdays, time: payload.time,
      date: payload.date, enabled: payload.enabled,
      status: j && j.__status
    })
    toast('已创建任务：' + (nm || txt(j.id)))
    switchTab('tasks', true)
  } catch (e) {
    if (!alive) return
    const msg = fmtErr(e)
    newForm.formErr = msg
    mark('__uvLastScheduleAdd', {
      ok: false, name: payload.name, kind: payload.kind, schema: payload.schema,
      error: msg, status: (e && e.__status) || 0
    })
    try { toast(msg, 'i-x') } catch (_) {}
  } finally {
    if (alive) newForm.adding = false
  }
}

function resetScheduleFields() {
  newForm.scheduleMode = 'interval'
  newForm.intervalValue = '60'
  newForm.intervalUnit = 'second'
  newForm.runLimitMode = 'loop'
  newForm.runLimitCount = '3'
  newForm.weekdays = [1, 2, 3, 4, 5]
  newForm.weeklyTime = '03:00:00'
  newForm.weeklyMaxRuns = ''
  newForm.dateValue = ''
  newForm.dateTime = '03:00:00'
}

function resetForm() {
  if (newForm.adding) return
  newForm.name = ''
  newForm.kind = 'schema'
  newForm.enabled = true
  newForm.outDir = ''
  newForm.formErr = ''
  resetScheduleFields()
  applyKindDefaults('schema')
  loadNewSchemas(selectedSourceConn.value)
}

/* ---------- 预填上下文（从备份页跳转进入，仅消费一次） ---------- */
let pendingPrefill = null

function resetKindForPrefill(kind) {
  newForm.kind = ['schema', 'native', 'dump_sql'].includes(kind) ? kind : 'schema'
  newForm.name = ''
  newForm.connId = ''
  newForm.schema = ''
  newForm.outDir = ''
  newForm.schemaOptions = []
  newForm.schemaLoading = false
  newForm.schemaHint = ''
  newSchemaSeq++
  applyKindDefaults(newForm.kind)
  resetScheduleFields()
  newForm.formErr = ''
  newForm.enabled = true
}

function applyPrefill(p) {
  if (!p) return false
  const wantConn = txt(p.connectionId || p.connectionName || '').trim()
  if (wantConn && !sqlConns.value.length) {
    pendingPrefill = p
    return false
  }
  newLoaded.value = true
  activeTab.value = 'new'
  resetKindForPrefill(p.kind)
  if (newForm.kind === 'native' && p.format) newForm.format = txt(p.format)
  let cid = ''
  if (p.connectionId && sqlConns.value.some(c => c.id === p.connectionId)) {
    cid = p.connectionId
  } else if (p.connectionName) {
    const hit = sqlConns.value.find(c => txt(c.name) === txt(p.connectionName))
    if (hit) cid = hit.id
  }
  if (cid) newForm.connId = cid
  else if (!newForm.connId && sqlConns.value.length) {
    const pick = (props.conn && sqlConns.value.some(c => c.id === props.conn.id))
      ? props.conn.id
      : (S.curConnId && sqlConns.value.some(c => c.id === S.curConnId) ? S.curConnId : sqlConns.value[0].id)
    newForm.connId = pick
  }
  newForm.outDir = p.outDir ? txt(p.outDir) : ''
  const targetSchema = txt(p.schema || p.dbName || '').trim()
  newForm.schema = targetSchema
  loadNewSchemas(selectedSourceConn.value, targetSchema)
  syncTargetConn()
  return true
}

function tryConsumePrefill() {
  const p = takeSchedulePrefill()
  if (!p) return false
  return applyPrefill(p)
}

/* ---------- 运行历史 ---------- */
const runsState = reactive({
  loaded: false,
  loading: false,
  moreLoading: false,
  lastFailed: false,
  seq: 0,
  runs: [],
  total: 0,
  hasMore: false,
  nextBefore: 0,
  elapsed: 0,
  error: '',
  clearing: false
})
const runFilters = reactive({
  status: '',
  source: '',
  taskId: '',
  limit: '50',
  q: ''
})
const runFilterActive = ref('')
let runFilterTimer = null

const runTaskOptions = computed(() => (tasksState.tasks || []).map(x => ({
  id: txt(x && x.id),
  label: txt(x && x.name) + ' (' + txt(x && x.id) + ')'
})))

const filteredRuns = computed(() => {
  const q = String(runFilterActive.value || '').trim().toLowerCase()
  const all = Array.isArray(runsState.runs) ? runsState.runs : []
  if (!q) return all
  return all.filter(r => {
    if (!r) return false
    const hay = [txt(r.task_name), txt(r.kind), txt(r.output), txt(r.error), txt(r.schema)].join('\n').toLowerCase()
    return hay.indexOf(q) >= 0
  })
})

const shownRuns = computed(() => filteredRuns.value.slice(0, 200))

const runStatText = computed(() => {
  if (runsState.loading && !runsState.moreLoading) return '加载中…'
  if (!runsState.loaded && !runsState.lastFailed) return '尚未加载'
  let stat = '共 ' + (runsState.total || 0) + ' 条历史 · 当前显示 ' + shownRuns.value.length + ' 条 · 后端耗时 ' + (runsState.elapsed || 0) + 'ms'
  if (runsState.hasMore && (runsState.runs || []).length < 200) stat += ' · 还有更多'
  return stat
})

const runMoreCapped = computed(() => (runsState.runs || []).length >= 200)
const runCanMore = computed(() =>
  !!runsState.hasMore && runsState.nextBefore > 0 && !runMoreCapped.value && !runsState.loading
)

function runFilterParams() {
  const o = {}
  if (runFilters.status) o.status = runFilters.status
  if (runFilters.source) o.source = runFilters.source
  if (runFilters.taskId) o.task_id = runFilters.taskId
  o.limit = clampLimit(runFilters.limit)
  return o
}

async function loadRuns(force, more) {
  const isMore = !!more
  if (isMore) {
    if (runsState.loading) return
    if (!runsState.hasMore || !runsState.nextBefore || (runsState.runs || []).length >= 200) return
  } else if (!force && (runsState.loaded || runsState.loading)) {
    return
  }
  const my = ++runsState.seq
  runsState.loading = true
  runsState.moreLoading = isMore
  const params = runFilterParams()
  if (isMore) params.before_id = runsState.nextBefore
  const t0 = Date.now()
  beginBusy()
  try {
    const j = await listTaskRuns(params)
    if (!alive || my !== runsState.seq) return
    if (!(j && j.ok === true)) throwApi(j, '读取运行历史失败')
    const elapsed = Date.now() - t0
    const list = Array.isArray(j.runs) ? j.runs : []
    runsState.runs = isMore
      ? runsState.runs.concat(list).slice(0, 200)
      : list.slice(0, 200)
    runsState.elapsed = elapsed
    runsState.total = (j.total != null) ? Number(j.total) : runsState.runs.length
    runsState.hasMore = !!j.has_more && list.length > 0 && runsState.runs.length < 200
    runsState.nextBefore = (j.next_before_id != null) ? Number(j.next_before_id) : 0
    runsState.lastFailed = false
    runsState.loaded = true
    runsState.loading = false
    runsState.moreLoading = false
    runsState.error = ''
    mark('__uvLastScheduleRuns', {
      ok: true, count: list.length, shown: runsState.runs.length,
      total: runsState.total, has_more: runsState.hasMore,
      elapsed_ms: elapsed, params: params, status: j && j.__status
    })
  } catch (e) {
    if (!alive || my !== runsState.seq) return
    runsState.loading = false
    runsState.moreLoading = false
    runsState.lastFailed = true
    runsState.error = fmtErr(e)
    mark('__uvLastScheduleRuns', {
      ok: false, error: runsState.error, params: params,
      status: (e && e.__status) || 0
    })
    if (!isMore) {
      runsState.runs = []
      runsState.total = 0
      runsState.hasMore = false
      runsState.nextBefore = 0
      runsState.loaded = false
    }
  } finally {
    endBusy()
  }
}

function onRunStatusChange(e) { if (e && e.target) runFilters.status = e.target.value; loadRuns(true) }
function onRunSourceChange(e) { if (e && e.target) runFilters.source = e.target.value; loadRuns(true) }
function onRunTaskChange(e) { if (e && e.target) runFilters.taskId = e.target.value; loadRuns(true) }
function onRunLimitChange(e) {
  if (e && e.target) runFilters.limit = e.target.value
  const v = clampLimit(runFilters.limit)
  runFilters.limit = String(v)
  loadRuns(true)
}
function onRunQInput() {
  if (runFilterTimer) clearTimeout(runFilterTimer)
  runFilterTimer = setTimeout(() => {
    runFilterTimer = null
    if (!alive) return
    runFilterActive.value = runFilters.q
  }, 220)
}

async function clearRuns() {
  if (runsState.clearing) return
  const yes = await askConfirm({
    action: '清空运行历史',
    title: '清空运行历史',
    target: '全部任务运行历史',
    message: '将清空全部任务的运行历史记录，此操作不可恢复。',
    okText: '确认清空',
    danger: true
  })
  if (!yes || !alive) return
  runsState.clearing = true
  runsState.error = ''
  try {
    const j = await clearTaskRuns()
    if (!alive) return
    if (!(j && j.ok === true)) throwApi(j, '清空运行历史失败')
    runsState.error = ''
    mark('__uvLastScheduleRunsClear', {
      ok: true, cleared: j && j.cleared !== false, total: j && j.total,
      status: j && j.__status
    })
    toast('已清空运行历史')
    runsState.runs = []
    runsState.total = 0
    runsState.hasMore = false
    runsState.nextBefore = 0
    runsState.elapsed = 0
    runsState.lastFailed = false
    runsState.loaded = true
    loadRuns(true)
  } catch (e) {
    if (!alive) return
    runsState.error = fmtErr(e)
    mark('__uvLastScheduleRunsClear', {
      ok: false, error: runsState.error, status: (e && e.__status) || 0
    })
  } finally {
    if (alive) runsState.clearing = false
  }
}

/* ---------- 页签与刷新 ---------- */
function switchTab(name, force) {
  if (name !== 'tasks' && name !== 'new' && name !== 'runs') name = 'tasks'
  activeTab.value = name
  if (name === 'tasks') {
    if (force || (!tasksState.loaded && !tasksState.loading)) loadTasks(!!force)
  } else if (name === 'new') {
    if (force || !newLoaded.value) initNewTab(!!force)
  } else if (name === 'runs') {
    if (force) {
      loadRuns(true)
    } else if (runsState.loaded) {
      // 每次进入运行历史都拉最新（包含定时任务新写入的记录）
      if (!runsState.loading) loadRuns(true)
    } else if (!runsState.loading) {
      loadRuns(false)
    }
  }
}

function onRefresh() {
  if (busyCount.value > 0) return
  if (activeTab.value === 'new') {
    loadTasks(true)
    initNewTab(true)
  } else if (activeTab.value === 'runs') {
    loadTasks(true)
    loadRuns(true)
  } else {
    loadTasks(true)
  }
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
watch(() => sqlConns.value.map(c => c.id).join('\u0001'), () => {
  if (pendingPrefill && sqlConns.value.length) {
    const p = pendingPrefill
    pendingPrefill = null
    applyPrefill(p)
    return
  }
  if (!newLoaded.value) return
  const list = sqlConns.value
  if (!list.length) {
    if (newForm.connId) {
      newForm.connId = ''
      loadNewSchemas(null)
    }
  } else if (!newForm.connId || !list.some(c => c.id === newForm.connId)) {
    let pick = ''
    if (props.conn && list.some(c => c.id === props.conn.id)) pick = props.conn.id
    else if (S.curConnId && list.some(c => c.id === S.curConnId)) pick = S.curConnId
    else pick = list[0].id
    newForm.connId = pick
    loadNewSchemas(selectedSourceConn.value)
  }
  syncTargetConn()
})

onMounted(() => {
  window.addEventListener('keydown', onKey, true)
  const consumed = tryConsumePrefill()
  if (!consumed && !pendingPrefill && activeTab.value !== 'new') switchTab('tasks')
})

// 调度标签页已存在时，store.openModuleTab 再次写入预填并递增 __ctxRev。
// flush: 'post' 确保若宿主按 __ctxRev 重新挂载，旧实例已卸载不会抢先消费预填。
watch(() => props.tab && props.tab.__ctxRev, () => {
  if (!alive) return
  const p = takeSchedulePrefill()
  if (p) applyPrefill(p)
}, { flush: 'post' })

onBeforeUnmount(() => {
  alive = false
  pendingPrefill = null
  window.removeEventListener('keydown', onKey, true)
  stopPoll(false)
  if (runFilterTimer) { clearTimeout(runFilterTimer); runFilterTimer = null }
  newSchemaSeq++
  tplSeq++
  if (confirmState.resolve) {
    const res = confirmState.resolve
    confirmState.resolve = null
    confirmState.open = false
    res(false)
  }
})
</script>

<template>
  <div class="pane active" :data-tab="tab && tab.id" role="tabpanel">
    <div class="pane-body">
      <div class="card">
        <div class="card-h">
          <svg class="ic" aria-hidden="true"><use href="#i-hist"/></svg>任务调度
          <span class="muted">GET /api/schedule/list · POST /api/schedule/add|remove|enable|run_now · GET /api/tasks/runs|clear</span>
          <span class="spacer"></span>
          <button type="button" class="btn ghost" id="schRefresh" :disabled="busyCount > 0" @click="onRefresh">
            <svg class="ic" aria-hidden="true"><use href="#i-refresh"/></svg>{{ busyCount > 0 ? '刷新中…' : '刷新' }}
          </button>
        </div>
        <div class="card-b" style="padding-top:8px;padding-bottom:8px">
          <div class="muted" style="font-size:12px">真实数据来自后端 /api/schedule/* 与 /api/tasks/runs</div>
        </div>
      </div>

      <div style="display:flex;gap:6px;flex-wrap:wrap;margin:12px 0 10px">
        <button type="button" class="tb-btn" :class="{ on: activeTab === 'tasks' }" data-sch-tab="tasks" @click="switchTab('tasks')">任务列表</button>
        <button type="button" class="tb-btn" :class="{ on: activeTab === 'new' }" data-sch-tab="new" @click="switchTab('new')">新建任务</button>
        <button type="button" class="tb-btn" :class="{ on: activeTab === 'runs' }" data-sch-tab="runs" @click="switchTab('runs')">运行历史</button>
      </div>

      <div id="schErr" class="mono" :style="{ color: 'var(--danger)', whiteSpace: 'pre-wrap', wordBreak: 'break-word', overflowWrap: 'anywhere', display: topError ? 'block' : 'none', fontSize: '12px', marginBottom: '8px' }">{{ topError }}</div>

      <!-- 任务列表 -->
      <div class="sch-sec" data-sch-sec="tasks" v-show="activeTab === 'tasks'">
        <div class="card">
          <div class="card-h">
            <svg class="ic" aria-hidden="true"><use href="#i-hist"/></svg><span class="sch-ttl">定时任务</span>
            <span class="muted">GET /api/schedule/list · {{ KIND_SUPPORT_TEXT }} · 支持间隔 / 每周固定时间 / 指定日期时间（服务器本地时区）</span>
          </div>
          <div class="card-b">
            <div id="schTaskStat" class="muted" style="font-size:12px;margin-bottom:8px">{{ taskStatText }}</div>
            <div id="schTaskBody">
              <div v-if="!tasksState.loaded && !tasksState.error" class="muted" style="font-size:12px">加载中…</div>
              <template v-else-if="!tasksState.tasks.length">
                <div v-if="tasksState.error" class="muted" style="font-size:12px">加载失败</div>
                <div v-else class="empty" style="padding:18px">暂无定时任务，切到「新建任务」创建</div>
              </template>
              <template v-else>
                <div class="sch-scroll">
                  <table class="mini sch-table">
                    <thead>
                      <tr>
                        <th>id</th><th>名称</th><th>类型</th><th>连接</th><th>schema</th><th>调度</th><th>下次执行</th><th>执行次数</th><th>启用</th><th>上次运行</th><th>上次结果</th><th>操作</th>
                      </tr>
                    </thead>
                    <tbody>
                      <tr v-for="x in shownTasks" :key="txt(x && x.id)">
                        <td class="mono">{{ txt(x && x.id) || '—' }}</td>
                        <td class="sch-wrap">{{ txt(x && x.name) || '—' }}</td>
                        <td>
                          <span :title="txt(x && x.kind) + (kindLabel(x && x.kind) ? ' · ' + kindLabel(x && x.kind) : '')">
                            <span class="badge" :class="(KIND_INFO[txt(x && x.kind)] && KIND_INFO[txt(x && x.kind)].cls) || 'n'">{{ txt(x && x.kind) || '—' }}</span>{{ ' ' }}<span v-if="kindLabel(x && x.kind)" class="muted" style="font-size:11px">{{ kindLabel(x && x.kind) }}</span>
                          </span>
                        </td>
                        <td class="sch-wrap">
                          <template v-if="findTaskConn(x && x.connection, allConns)">
                            <b>{{ txt(findTaskConn(x && x.connection, allConns).name) }}</b>{{ ' ' }}<span class="muted">· {{ txt(x && x.connection && x.connection.kind) || txt(findTaskConn(x && x.connection, allConns).db) }}</span>
                          </template>
                          <span v-else-if="String((x && x.connection && x.connection.kind) || '').toLowerCase() === 'sqlite'" class="mono">sqlite · {{ txt(x && x.connection && x.connection.database) || '—' }}</span>
                          <span v-else class="mono">{{ taskConnText(x && x.connection) }}</span>
                        </td>
                        <td class="mono">{{ txt(x && x.schema) || '—' }}</td>
                        <td class="sch-wrap mono" :title="fmtSchedule(x)">{{ fmtSchedule(x) }}</td>
                        <td class="mono">{{ fmtNextRun(x) }}</td>
                        <td class="mono">
                          {{ fmtRuns(x) }}
                          <span v-if="x && x.completed" class="badge g" style="margin-left:4px">已完成</span>
                        </td>
                        <td>
                          <span v-if="x && x.enabled" class="badge g">启用</span>
                          <span v-else class="badge n">{{ x && x.completed ? '已完成' : '停用' }}</span>
                        </td>
                        <td class="mono">{{ fmtLocal(x && x.last_run) }}</td>
                        <td>
                          <template v-if="x && x.last_status === 'ok'"><span class="badge g">成功</span></template>
                          <template v-else-if="x && x.last_status === 'error'"><span class="badge r">失败</span></template>
                          <template v-else-if="x && x.last_status === 'running'"><span class="badge y sch-running">运行中</span></template>
                          <template v-else-if="x && x.last_status === 'skipped'"><span class="badge n">跳过</span></template>
                          <template v-else-if="x && x.last_status"><span class="badge n">{{ txt(x.last_status) }}</span></template>
                          <template v-else>—</template>
                          <div
                            v-if="x && x.last_error"
                            class="mono"
                            style="color:var(--danger);font-size:11px;max-width:260px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;margin-top:2px"
                            :title="txt(x.last_error)"
                          >{{ txt(x.last_error) }}</div>
                        </td>
                        <td class="right" style="white-space:nowrap">
                          <button
                            type="button"
                            class="btn ghost"
                            data-sch-enable="1"
                            :data-id="txt(x && x.id)"
                            :disabled="isRowDisabled(x && x.id)"
                            @click="doEnable(x && x.id)"
                          >{{ x && x.enabled ? '停用' : '启用' }}</button>
                          <button
                            type="button"
                            class="btn ghost"
                            data-sch-run="1"
                            :data-id="txt(x && x.id)"
                            :disabled="isRowDisabled(x && x.id)"
                            @click="doRun(x && x.id)"
                          >{{ runningIds[txt(x && x.id)] ? '执行中…' : '立即执行' }}</button>
                          <button
                            type="button"
                            class="btn ghost"
                            data-sch-del="1"
                            :data-id="txt(x && x.id)"
                            :disabled="isRowDisabled(x && x.id)"
                            @click="doDelete(x && x.id)"
                          >删除</button>
                        </td>
                      </tr>
                    </tbody>
                  </table>
                </div>
                <div v-if="tasksState.tasks.length > 200" class="muted" style="font-size:12px;margin-top:8px">仅显示前 200 个任务（共 {{ tasksState.tasks.length }} 个）</div>
              </template>
            </div>
          </div>
        </div>
      </div>

      <!-- 新建任务 -->
      <div class="sch-sec" data-sch-sec="new" v-show="activeTab === 'new'">
        <div class="card">
          <div class="card-h">
            <svg class="ic" aria-hidden="true"><use href="#i-plus"/></svg><span class="sch-ttl">新建定时任务</span>
            <span class="muted">POST /api/schedule/add</span>
          </div>
          <div class="card-b">
            <div class="sch-grid2">
              <label class="field">名称
                <input class="inp" id="schTaskName" v-model="newForm.name" placeholder="例如：夜间同步 users（留空由后端按 kind-schema 生成）">
              </label>
              <label class="field">类型
                <select class="inp" id="schTaskKind" v-model="newForm.kind" @change="onKindChange">
                  <option v-for="o in KIND_OPTIONS" :key="o[0]" :value="o[0]">{{ o[0] + ' — ' + o[1] }}</option>
                </select>
              </label>
              <label class="field">连接
                <select class="inp" id="schConn" v-model="newForm.connId" @change="onNewConnChange">
                  <option v-if="!sqlConns.length" value="">没有可用的 SQL 连接</option>
                  <option v-for="c in sqlConns" :key="c.id" :value="c.id">{{ connOptionLabel(c) }}</option>
                </select>
              </label>
              <div class="field">schema
                <div id="schSchemaWrap">
                  <select v-if="newForm.schemaMode === 'select'" class="inp" id="schSchema" v-model="newForm.schema" :disabled="newForm.schemaLoading">
                    <template v-if="newForm.schemaLoading"><option value="">加载库中…</option></template>
                    <template v-else><option v-for="n in newForm.schemaOptions" :key="n" :value="n">{{ n }}</option></template>
                  </select>
                  <input v-else class="inp" id="schSchema" v-model="newForm.schema" placeholder="schema">
                </div>
                <div id="schSchemaHint" style="color:var(--fg-muted);font-size:11px;white-space:pre-wrap">{{ newForm.schemaHint }}</div>
              </div>
              <label class="field">调度方式
                <select class="inp" id="schMode" v-model="newForm.scheduleMode">
                  <option value="interval">间隔</option>
                  <option value="weekly">每周固定时间</option>
                  <option value="date">指定日期时间</option>
                </select>
              </label>
              <template v-if="newForm.scheduleMode === 'interval'">
                <label class="field">间隔
                  <div style="display:flex;gap:6px">
                    <input class="inp" id="schInterval" ref="intervalInput" type="number" min="1" step="1" v-model="newForm.intervalValue" style="flex:1;min-width:0">
                    <select class="inp" id="schIntervalUnit" v-model="newForm.intervalUnit" style="width:96px">
                      <option v-for="u in UNIT_OPTIONS" :key="u[0]" :value="u[0]">{{ u[1] }}</option>
                    </select>
                  </div>
                </label>
                <label class="field">执行方式
                  <select class="inp" id="schRunLimit" v-model="newForm.runLimitMode">
                    <option value="loop">循环（无限）</option>
                    <option value="count">执行 N 次</option>
                    <option value="once">仅一次</option>
                  </select>
                </label>
                <label v-if="newForm.runLimitMode === 'count'" class="field">执行次数
                  <input class="inp" id="schRunLimitCount" type="number" min="1" step="1" v-model="newForm.runLimitCount">
                </label>
              </template>
              <template v-else-if="newForm.scheduleMode === 'weekly'">
                <div class="field" style="grid-column:1/-1">星期（可多选）
                  <div id="schWeekdays" style="display:flex;gap:10px;flex-wrap:wrap;padding:4px 0">
                    <label v-for="d in WEEKDAY_OPTIONS" :key="d[0]" class="sw" style="gap:4px">
                      <input type="checkbox" :id="'schWeekday' + d[0]" :value="d[0]" v-model="newForm.weekdays"> {{ d[1] }}
                    </label>
                  </div>
                </div>
                <label class="field">时间（时:分:秒）
                  <input class="inp" id="schWeeklyTime" v-model="newForm.weeklyTime" placeholder="03:30:00">
                </label>
                <label class="field">次数上限（留空 = 循环）
                  <input class="inp" id="schWeeklyMaxRuns" type="number" min="0" step="1" v-model="newForm.weeklyMaxRuns" placeholder="留空/0 = 无限">
                </label>
              </template>
              <template v-else>
                <label class="field">日期（年-月-日）
                  <input class="inp" id="schDate" type="date" v-model="newForm.dateValue">
                </label>
                <label class="field">时间（时:分:秒）
                  <input class="inp" id="schDateTime" v-model="newForm.dateTime" placeholder="08:00:00">
                </label>
                <div class="muted" style="grid-column:1/-1;font-size:11px">一次性执行：到点执行一次后标记已完成并停用，不再调度。</div>
              </template>
              <div class="muted" style="grid-column:1/-1;font-size:11px">时间按服务器本地时区解释；定时触发成功/失败均消耗一次计划次数，「立即执行」不消耗计划次数。</div>
              <div class="field">立即启用
                <div style="height:28px;display:flex;align-items:center">
                  <label class="sw"><input type="checkbox" id="schEnabled" v-model="newForm.enabled"> 启用（取消勾选即停用）</label>
                </div>
              </div>
              <label class="field" style="grid-column:1/-1">输出目录
                <input class="inp" id="schOutDir" v-model="newForm.outDir" placeholder="留空由后端生成（<data-dir>/backup-<schema> 或 schedule-<kind>-<schema>）">
              </label>
            </div>

            <div id="schKindFields" class="sch-grid2" style="margin-top:10px">
              <template v-if="newForm.kind === 'query'">
                <label class="field" style="grid-column:1/-1">SQL
                  <textarea class="inp mono" id="schSql" rows="4" spellcheck="false" v-model="newForm.sql" placeholder="SELECT COUNT(*) FROM users"></textarea>
                </label>
              </template>
              <template v-else-if="newForm.kind === 'export'">
                <label class="field" style="grid-column:1/-1">SQL
                  <textarea class="inp mono" id="schSql" rows="4" spellcheck="false" v-model="newForm.sql" placeholder="SELECT * FROM users"></textarea>
                </label>
                <label class="field">格式
                  <select class="inp" id="schFormat" v-model="newForm.format">
                    <option v-for="f in ['csv','json','xml','sql','txt','tsv']" :key="f" :value="f">{{ f }}</option>
                  </select>
                </label>
                <label class="field">表名
                  <input class="inp" id="schTable" v-model="newForm.table" placeholder="format=sql 时必填">
                </label>
              </template>
              <template v-else-if="newForm.kind === 'import'">
                <label class="field" style="grid-column:1/-1">服务端文件路径
                  <input class="inp mono" id="schFile" v-model="newForm.file" placeholder="/tmp/xxx.csv">
                </label>
                <label class="field">格式
                  <select class="inp" id="schFormat" v-model="newForm.format">
                    <option v-for="f in ['csv','json','xml','sql','txt']" :key="f" :value="f">{{ f }}</option>
                  </select>
                </label>
                <label class="field">表名
                  <input class="inp" id="schTable" v-model="newForm.table" placeholder="format != sql 时必填">
                </label>
                <div class="field" style="grid-column:1/-1">
                  <label class="sw"><input type="checkbox" id="schHasHeader" v-model="newForm.hasHeader"> has_header（首行是列名）</label>
                </div>
              </template>
              <template v-else-if="newForm.kind === 'native'">
                <label class="field">格式
                  <select class="inp" id="schFormat" v-model="newForm.format">
                    <option value="sql_dump">sql_dump（逻辑 SQL 转储）</option>
                    <option value="pg_custom">pg_custom（PostgreSQL 自定义格式）</option>
                    <option value="mssql_bak">mssql_bak（SQL Server 备份）</option>
                    <option value="sqlite_file">sqlite_file（SQLite 文件）</option>
                  </select>
                </label>
                <div class="field">引擎提示
                  <div id="schNativeHint" class="muted" style="font-size:12px">{{ nativeHint }}</div>
                </div>
              </template>
              <template v-else-if="newForm.kind === 'schema' || newForm.kind === 'dump_sql'">
                <div class="muted" style="grid-column:1/-1;font-size:12px">整库备份到输出目录</div>
              </template>
              <template v-else-if="newForm.kind === 'sync_structure' || newForm.kind === 'sync_data' || newForm.kind === 'transfer'">
                <label class="field">目标连接
                  <select class="inp" id="schTargetConn" v-model="newForm.targetConnId">
                    <option v-if="!targetConnList.length" value="">（无可选 SQL 连接）</option>
                    <option v-for="c in targetConnList" :key="c.id" :value="c.id">{{ connOptionLabel(c) }}</option>
                  </select>
                </label>
                <label class="field">目标 schema
                  <input class="inp" id="schTargetSchema" v-model="newForm.targetSchema" placeholder="留空=目标连接 database">
                </label>
                <div class="field" style="grid-column:1/-1;flex-direction:row;align-items:center;gap:14px;flex-wrap:wrap">
                  <label v-if="newForm.kind === 'sync_data' || newForm.kind === 'transfer'" class="sw">
                    <input type="checkbox" id="schIncludeDeletes" v-model="newForm.includeDeletes"> include_deletes（同步删除）
                  </label>
                  <label v-if="newForm.kind === 'sync_structure' || newForm.kind === 'transfer'" class="sw">
                    <input type="checkbox" id="schIncludeDrops" v-model="newForm.includeDrops"> include_drops（包含 DROP）
                  </label>
                </div>
                <div class="muted" style="grid-column:1/-1;font-size:11px">后端按当前 schema 全量同步/传输（无单表过滤字段）</div>
              </template>
              <template v-else-if="newForm.kind === 'transfer_template'">
                <label class="field">目标连接
                  <select class="inp" id="schTargetConn" v-model="newForm.targetConnId">
                    <option v-if="!targetConnList.length" value="">（无可选 SQL 连接）</option>
                    <option v-for="c in targetConnList" :key="c.id" :value="c.id">{{ connOptionLabel(c) }}</option>
                  </select>
                </label>
                <div class="field">模板名
                  <div id="schTemplateWrap">
                    <select v-if="newForm.templateLoading" class="inp" id="schTemplate" disabled>
                      <option value="">加载模板中…</option>
                    </select>
                    <select v-else-if="newForm.templateMode === 'select'" class="inp" id="schTemplate" v-model="newForm.templateName">
                      <option v-for="n in newForm.templateNames" :key="n" :value="n">{{ n }}</option>
                    </select>
                    <input v-else class="inp" id="schTemplate" v-model="newForm.templateName" placeholder="手填模板名">
                  </div>
                  <div id="schTemplateHint" class="muted" style="font-size:11px;white-space:pre-wrap">{{ newForm.templateHint }}</div>
                </div>
              </template>
            </div>

            <div
              id="schFormErr"
              class="mono"
              :style="{ color: 'var(--danger)', whiteSpace: 'pre-wrap', wordBreak: 'break-word', overflowWrap: 'anywhere', display: newForm.formErr ? 'block' : 'none', fontSize: '12px', marginTop: '10px' }"
            >{{ newForm.formErr }}</div>

            <div style="display:flex;gap:8px;align-items:center;margin-top:10px">
              <button type="button" class="btn run" id="schAdd" :disabled="newForm.adding" @click="submitAdd">
                <template v-if="!newForm.adding">
                  <svg class="ic" aria-hidden="true"><use href="#i-check"/></svg><span>保存任务</span>
                </template>
                <template v-else>保存中…</template>
              </button>
              <button type="button" class="btn ghost" id="schReset" @click="resetForm">重置</button>
            </div>
          </div>
        </div>
      </div>

      <!-- 运行历史 -->
      <div class="sch-sec" data-sch-sec="runs" v-show="activeTab === 'runs'">
        <div class="card">
          <div class="card-h">
            <svg class="ic" aria-hidden="true"><use href="#i-hist"/></svg><span class="sch-ttl">运行历史</span>
            <span class="muted">GET /api/tasks/runs · POST /api/tasks/runs/clear</span>
          </div>
          <div class="card-b">
            <div class="sch-filters">
              <label class="field">状态
                <select class="inp" id="schRunStatus" v-model="runFilters.status" @change="onRunStatusChange">
                  <option value="">全部状态</option>
                  <option value="ok">成功</option>
                  <option value="error">失败</option>
                  <option value="skipped">跳过</option>
                </select>
              </label>
              <label class="field">来源
                <select class="inp" id="schRunSource" v-model="runFilters.source" @change="onRunSourceChange">
                  <option value="">全部来源</option>
                  <option value="timer">定时</option>
                  <option value="manual">手动</option>
                </select>
              </label>
              <label class="field">任务
                <select class="inp" id="schRunTask" v-model="runFilters.taskId" @change="onRunTaskChange">
                  <option value="">全部任务</option>
                  <option v-for="o in runTaskOptions" :key="o.id" :value="o.id">{{ o.label }}</option>
                </select>
              </label>
              <label class="field">每页
                <input class="inp" id="schRunLimit" type="number" min="1" max="200" value="50" style="width:84px" v-model="runFilters.limit" @change="onRunLimitChange">
              </label>
              <label class="field sch-filter-q">搜索
                <input class="inp" id="schRunQ" v-model="runFilters.q" placeholder="本地过滤已加载记录（任务名/输出/错误）" @input="onRunQInput">
              </label>
              <button type="button" class="btn ghost" id="schRunClear" :disabled="runsState.clearing" @click="clearRuns">清空记录</button>
            </div>

            <div
              id="schRunErr"
              class="mono"
              :style="{ color: 'var(--danger)', whiteSpace: 'pre-wrap', wordBreak: 'break-word', overflowWrap: 'anywhere', display: runsState.error ? 'block' : 'none', fontSize: '12px', marginBottom: '8px' }"
            >{{ runsState.error }}</div>
            <div id="schRunStat" class="muted" style="font-size:12px;margin-bottom:8px">{{ runStatText }}</div>

            <div id="schRunBody">
              <div v-if="runsState.loading && !runsState.loaded && !runsState.runs.length" class="muted" style="font-size:12px">加载中…</div>
              <template v-else>
                <template v-if="!runsState.runs.length">
                  <div v-if="runsState.lastFailed" class="muted" style="font-size:12px">加载失败</div>
                  <div v-else class="empty" style="padding:18px">暂无运行记录（触发一次「立即执行」后这里会出现记录）</div>
                </template>
                <div v-else-if="!shownRuns.length" class="empty" style="padding:18px">没有匹配的已加载记录</div>
                <div v-else class="sch-scroll">
                  <table class="mini sch-table">
                    <thead>
                      <tr>
                        <th>时间</th><th>任务</th><th>类型</th><th>库</th><th>来源</th><th>状态</th><th>耗时</th><th>输出 / 错误</th>
                      </tr>
                    </thead>
                    <tbody>
                      <tr v-for="(r, idx) in shownRuns" :key="(r && r.id) || idx">
                        <td class="mono" :title="txt(r && r.ts)">{{ fmtLocal(r && r.ts) }}</td>
                        <td class="sch-wrap">{{ txt(r && r.task_name) || txt(r && r.task_id) || '—' }}</td>
                        <td>
                          <span :title="txt(r && r.kind) + (kindLabel(r && r.kind) ? ' · ' + kindLabel(r && r.kind) : '')">
                            <span class="badge" :class="(KIND_INFO[txt(r && r.kind)] && KIND_INFO[txt(r && r.kind)].cls) || 'n'">{{ txt(r && r.kind) || '—' }}</span>{{ ' ' }}<span v-if="kindLabel(r && r.kind)" class="muted" style="font-size:11px">{{ kindLabel(r && r.kind) }}</span>
                          </span>
                        </td>
                        <td class="mono">{{ txt(r && r.schema) || '—' }}</td>
                        <td>
                          <span class="badge" :class="txt(r && r.source) === 'manual' ? 'y' : 'n'">{{ txt(r && r.source) === 'manual' ? '手动' : '定时' }}</span>
                        </td>
                        <td>
                          <span v-if="txt(r && r.status) === 'ok'" class="badge g">成功</span>
                          <span v-else-if="txt(r && r.status) === 'error'" class="badge r">失败</span>
                          <span v-else-if="txt(r && r.status) === 'skipped'" class="badge n">跳过</span>
                          <span v-else-if="txt(r && r.status)" class="badge n">{{ txt(r && r.status) }}</span>
                          <template v-else>—</template>
                        </td>
                        <td class="mono">{{ (isFinite(Number(r && r.duration_ms)) && Number(r && r.duration_ms) >= 0) ? Number(r.duration_ms) : 0 }} ms</td>
                        <td>
                          <span
                            v-if="txt(r && r.error)"
                            class="mono"
                            style="color:var(--danger);display:inline-block;max-width:360px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;vertical-align:bottom"
                            :title="txt(r && r.error)"
                          >{{ txt(r && r.error) }}</span>
                          <span
                            v-else-if="txt(r && r.output)"
                            class="mono"
                            style="display:inline-block;max-width:360px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;vertical-align:bottom"
                            :title="txt(r && r.output)"
                          >{{ txt(r && r.output) }}</span>
                          <template v-else>—</template>
                        </td>
                      </tr>
                    </tbody>
                  </table>
                </div>
              </template>
            </div>

            <div style="display:flex;gap:8px;align-items:center;margin-top:8px;flex-wrap:wrap">
              <button type="button" class="btn ghost" id="schRunMore" :disabled="runsState.moreLoading || !runCanMore" @click="loadRuns(false, true)">{{ runsState.moreLoading ? '加载中…' : '下一页（更早）' }}</button>
              <span id="schRunMoreHint" class="muted" style="font-size:11px">{{ runMoreCapped ? '已显示最近 200 条，请用筛选缩小范围' : '' }}</span>
            </div>
            <div class="muted" style="font-size:12px;margin-top:8px">落盘 task_runs.jsonl（0600，超 8 MiB 自动压实）· 记录 ts / duration_ms / status / source / output / error</div>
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
    </div>
  </div>
</template>

<style scoped>
.sch-ttl{white-space:nowrap;flex:none}
.card-h .muted{min-width:0;overflow-wrap:anywhere}
.sch-table th,.sch-table td{white-space:nowrap}
.sch-table .badge{white-space:nowrap}
.sch-table td.sch-wrap{white-space:normal;min-width:110px;max-width:240px;overflow-wrap:anywhere}
.sch-grid2{display:grid;grid-template-columns:1fr 1fr;gap:10px}
.sch-grid2 .field{min-width:0}
.sch-grid2 .inp{width:100%;min-width:0}
.sch-grid2 textarea.inp{height:auto;min-height:72px;padding:8px;white-space:pre;font:12.5px/1.55 var(--font-mono)}
.sch-scroll{overflow-x:auto;-webkit-overflow-scrolling:touch;min-width:0}
.sch-filters{display:flex;gap:8px;align-items:flex-end;flex-wrap:wrap;margin-bottom:8px}
.sch-filters .field{min-width:0}
.sch-filter-q{flex:1;min-width:200px}
.sch-running{animation:schPulse 1s infinite alternate}
@keyframes schPulse{from{opacity:1}to{opacity:.45}}
@media(max-width:720px){
  .sch-grid2{grid-template-columns:1fr!important}
  .sch-filter-q{min-width:0;flex:1 1 100%}
  .sch-filters .btn{flex:1 1 100%}
}
@media (prefers-reduced-motion:reduce){.sch-running{animation:none}}
</style>
