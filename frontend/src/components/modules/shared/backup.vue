<script setup>
import { computed, reactive, ref, watch, nextTick, onMounted, onBeforeUnmount } from 'vue'
import { fmtSize } from '../../../api'
import { can as permCan, why as permWhy } from '../../../perm'
import { S, ensureOpen, toast, openModuleTab, takeBackupPrefill } from '../../../store'
import {
  connMeta, engineOf, defArgsOf, incInfoOf, isSqlConn, isMongoConn, isRedisConn,
  loadToolCfg, saveToolCfg, defaultToolPath, stamp, safe, basename, nativeRestoreFmt,
  fmtLabel, schemaFromItem, backupSchemaOf, backupEngineLabel, schemaSwitchSql,
  defaultSchema, errText, apiErr, errorDetailList,
  copyText, triggerBlobDownload
} from './backup/backupHelpers'
import {
  fetchBackupList, fetchBackupTools, writeUvb, writeNative, restoreUvb, restoreDir,
  importSql, deleteBackup, downloadBackupFetch, sqlStreamFetch, fetchSchemas,
  fetchTables, fetchMongoCollections, startBackupJob, fetchBackupJobs,
  fetchBackupJob, pauseBackupJob, resumeBackupJob, stopBackupJob, compressBackup,
  deleteBackupJob, fetchUploads, uploadBackupFile, deleteUpload,
  downloadUploadFetch
} from './backup/backupApi'
import JobPanel from './jobs/JobPanel.vue'
import { t, translateJobMessage } from '../../../i18n'
import { startJob } from './jobs/jobApi'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })
const restoreJobsRef = ref(null)

const canSchedule = computed(() => permCan('schedule'))
const scheduleDeniedTip = computed(() => canSchedule.value ? '' : permWhy('schedule'))

function openScheduleForBackup(forcedKind) {
  if (!canSchedule.value) { toast(permWhy('schedule'), 'i-x'); return }
  const c = curConn.value
  if (!c) { toast(t('没有可用的连接', 'No available connection'), 'i-x'); return }
  const schema = String(schemaInput.value || '').trim()
  if (!schema) { toast(t('请填写库 / 模式名', 'Enter the database / schema name'), 'i-x'); return }
  let kind = forcedKind
  if (!kind) kind = fmt.value === 'native' ? 'native' : 'schema'
  const prefill = {
    kind: kind,
    connectionId: c.id,
    connectionName: c.name,
    schema: schema,
    outDir: ''
  }
  if (kind === 'native') {
    const f = meta.value && meta.value.fmt
    if (f) prefill.format = f
  }
  openModuleTab('schedule', { prefill: prefill })
}

let alive = true
let loadListSeq = 0
let loadToolsSeq = 0
let tableSeq = 0
let schemaSeq = 0
let toolCheckSeq = 0
let toolCheckTimer = null

/* ---------- 连接 ---------- */
const allConns = computed(() => {
  const list = (S.connections || []).filter(c => c && c.id)
  if (props.conn && props.conn.id && !list.some(c => c.id === props.conn.id)) {
    return list.concat([props.conn])
  }
  return list
})
const conns = allConns
const sqlConns = computed(() => allConns.value.filter(isSqlConn))

function findConn(id) {
  if (!id) return null
  return conns.value.find(c => c.id === id) ||
    (props.conn && props.conn.id === id ? props.conn : null) ||
    (S.connections || []).find(c => c.id === id) || null
}

function initialConnId() {
  const list = conns.value
  if (props.conn && props.conn.id && list.some(c => c.id === props.conn.id)) return props.conn.id
  if (S.curConnId && list.some(c => c.id === S.curConnId)) return S.curConnId
  return (list[0] && list[0].id) || ''
}

const selectedConnId = ref(initialConnId())
const curConn = computed(() => findConn(selectedConnId.value) || conns.value[0] || null)
const meta = computed(() => connMeta(curConn.value && curConn.value.db))
const curEngine = computed(() => engineOf(curConn.value))
const incInfo = computed(() => incInfoOf(curEngine.value))
const incNote = computed(() => {
  const info = incInfo.value
  if (!info.inc) return info.note + '；备份类型仅全量可用'
  return '后端当前未实现增量备份（' + info.note + '）；备份类型仅全量可用'
})
const incOptionTitle = computed(() => {
  const info = incInfo.value
  return info.inc ? ('后端暂未实现增量备份：' + info.note) : (info.note || '该引擎不支持增量备份')
})

/* ---------- 表单 ---------- */
const fmt = ref('uvb')
const scope = ref('full')
const type = ref('full')
const schemaInput = ref(defaultSchema(curConn.value, S.treeCurDb))
let schemaDirty = false
const maxRows = ref('0')
const schemas = ref([])

/* ---------- 原生工具配置 ---------- */
const tools = ref({ ok: true, tool_dir: '', tools: {} })
const pathInput = ref('')
const rpathInput = ref('')
const argsInput = ref('')
const toolDirty = ref(false)
const dumpBadge = ref(false)
const restBadge = ref(false)

const toolDirTitle = computed(() => {
  const tdir = (tools.value && tools.value.tool_dir) || ''
  return tdir ? ('服务器工具目录 ' + tdir) : '服务器工具'
})

function savedCfgFor(connId) {
  const all = loadToolCfg()
  return all[connId] || {}
}

function applyToolConfig(skipBadges) {
  const c = curConn.value
  const m = meta.value
  const cfg = c ? savedCfgFor(c.id) : {}
  const eng = engineOf(c)
  pathInput.value = cfg.path != null ? String(cfg.path) : defaultToolPath(tools.value, m.dump)
  rpathInput.value = cfg.rpath != null ? String(cfg.rpath) : defaultToolPath(tools.value, m.restore)
  argsInput.value = cfg.args != null ? String(cfg.args) : defArgsOf(eng)
  toolDirty.value = false
  if (!skipBadges) updateToolBadges()
}

async function updateToolBadges() {
  const m = meta.value
  const dumpPath = String(pathInput.value || '').trim()
  const restPath = String(rpathInput.value || '').trim()
  const avail = (tools.value && tools.value.tools) || {}
  const tdir = (tools.value && tools.value.tool_dir) || ''
  const isDefault = p => !tdir || p === defaultToolPath(tools.value, String(p || '').split('/').pop())
  const dumpOk = !!avail[m.dump]
  const restOk = !!avail[m.restore]
  if (!dumpPath && !restPath) {
    dumpBadge.value = dumpOk
    restBadge.value = restOk
    return
  }
  const list = []
  if (dumpPath) list.push(dumpPath)
  if (restPath && restPath !== dumpPath) list.push(restPath)
  const seq = ++toolCheckSeq
  try {
    const j = await fetchBackupTools(list)
    if (!alive || seq !== toolCheckSeq) return
    const chk = (j && j.checks) || {}
    dumpBadge.value = typeof chk[dumpPath] === 'boolean' ? chk[dumpPath] : (isDefault(dumpPath) ? dumpOk : false)
    restBadge.value = typeof chk[restPath] === 'boolean' ? chk[restPath] : (isDefault(restPath) ? restOk : false)
  } catch (e) {
    if (!alive || seq !== toolCheckSeq) return
    dumpBadge.value = dumpOk
    restBadge.value = restOk
  }
}

async function loadTools() {
  const seq = ++loadToolsSeq
  try {
    const j = await fetchBackupTools()
    if (!alive || seq !== loadToolsSeq) return
    tools.value = (j && j.ok) ? j : { ok: true, tool_dir: '', tools: {} }
  } catch (e) {
    if (!alive || seq !== loadToolsSeq) return
    tools.value = { ok: true, tool_dir: '', tools: {} }
  }
  if (!alive || seq !== loadToolsSeq) return
  if (!toolDirty.value) applyToolConfig()
  else updateToolBadges()
}

function onPathInput() {
  toolDirty.value = true
  clearTimeout(toolCheckTimer)
  toolCheckTimer = setTimeout(() => {
    toolCheckTimer = null
    if (alive) updateToolBadges()
  }, 260)
}

function onArgsInput() {
  toolDirty.value = true
}

function saveTools() {
  const c = curConn.value
  if (!c) return
  const all = loadToolCfg()
  all[c.id] = {
    path: String(pathInput.value || '').trim(),
    rpath: String(rpathInput.value || '').trim(),
    args: String(argsInput.value || '')
  }
  saveToolCfg(all)
  toolDirty.value = false
  toast(t('已保存 ', 'Saved ') + c.name + t(' 的工具路径配置', ' tool path configuration'))
  updateToolBadges()
}

function resetTools() {
  const c = curConn.value
  if (!c) return
  const all = loadToolCfg()
  delete all[c.id]
  saveToolCfg(all)
  applyToolConfig()
  toast(t('已恢复默认工具路径', 'Restored default tool paths'))
}

/* ---------- 选定表 ---------- */
const tableCache = ref([])
const tablesLoaded = ref(false)
const tablesLoading = ref(false)
const tablesError = ref('')
const tablesErrorPrefix = ref('读取表失败：')
const tableFilter = ref('')
const selectedTables = reactive({})

const filteredTables = computed(() => {
  const q = String(tableFilter.value || '').trim().toLowerCase()
  const all = tableCache.value || []
  if (!q) return all
  return all.filter(x => String(x).toLowerCase().includes(q))
})
const shownTables = computed(() => filteredTables.value.slice(0, 150))
const tableCountText = computed(() => {
  const selectedCount = Object.keys(selectedTables).filter(k => selectedTables[k]).length
  const extra = filteredTables.value.length > shownTables.value.length ? '（显示前 150，可用过滤缩小）' : ''
  return '已选 ' + selectedCount + ' / 共 ' + tableCache.value.length + ' 张' + extra
})

function clearSelectedTables() {
  for (const k of Object.keys(selectedTables)) delete selectedTables[k]
}

function onTableCheck(name, checked) {
  if (checked) selectedTables[name] = true
  else delete selectedTables[name]
}

async function loadTables() {
  if (scope.value !== 'tables') return
  const c = curConn.value
  const seq = ++tableSeq
  tableCache.value = []
  tablesLoaded.value = false
  tablesError.value = ''
  tablesErrorPrefix.value = '读取表失败：'
  if (!c) { tablesLoading.value = false; return }
  if (isRedisConn(c)) {
    tablesLoading.value = false
    return
  }
  tablesLoading.value = true
  try {
    const cid = await ensureOpen(c)
    if (!alive || seq !== tableSeq) return
    if (isMongoConn(c)) {
      tablesErrorPrefix.value = '读取集合失败：'
      const j = await fetchMongoCollections(cid, String(schemaInput.value || '').trim())
      if (j && j.ok === false) throw new Error((j && j.error) || '读取集合失败')
      const arr = (j && j.collections) || []
      tableCache.value = arr.map(x => typeof x === 'string' ? x : (x && (x.name || x.collection)) || '').filter(Boolean)
    } else {
      const j = await fetchTables(cid, String(schemaInput.value || '').trim())
      if (!j || j.ok === false) throw new Error((j && j.error) || '读取表列表失败')
      const arr = j.tables || j.items || j.data || []
      tableCache.value = arr.map(x => typeof x === 'string' ? x : (x && (x.name || x.table)) || '').filter(Boolean)
    }
    if (!alive || seq !== tableSeq) return
    tablesLoaded.value = true
  } catch (e) {
    if (!alive || seq !== tableSeq) return
    tablesError.value = errText(e)
    tableCache.value = []
  } finally {
    if (alive && seq === tableSeq) tablesLoading.value = false
  }
}

/* ---------- Schema 列表 ---------- */
async function loadSchemas() {
  const c = curConn.value
  if (!c) return
  const seq = ++schemaSeq
  try {
    const cid = await ensureOpen(c)
    if (!alive || seq !== schemaSeq) return
    const j = await fetchSchemas(cid)
    if (!alive || seq !== schemaSeq) return
    if (j && j.ok !== false) {
      const arr = Array.isArray(j) ? j : (j.schemas || j.items || j.data || [])
      schemas.value = arr
        .map(x => typeof x === 'string' ? x : (x && (x.name || x.schema || x.database)) || '')
        .filter(Boolean)
      if (!schemaDirty) {
        schemaInput.value = defaultSchema(c, S.treeCurDb, schemas.value)
      }
    }
  } catch (e) {
    /* 仅作为输入建议；保留默认库名 */
  }
}

/* ---------- 最近备份 ---------- */
const backupDir = ref('')
const listItems = ref([])
const listLoading = ref(false)
const listLoaded = ref(false)
const listError = ref('')
const listFilter = ref('')
const highlightRel = ref('')

const recentItems = computed(() => {
  const c = curConn.value
  if (!c) return []
  const f = String(listFilter.value || '').trim().toLowerCase()
  if (f) {
    return (listItems.value || [])
      .filter(it => String((it && (it.name || it.rel)) || '').toLowerCase().includes(f))
      .slice(0, 80)
  }
  const prefix = safe(c.name) + '__'
  return (listItems.value || [])
    .filter(it => String((it && it.name) || '').startsWith(prefix))
    .slice(0, 80)
})

const recentSub = computed(() => {
  const c = curConn.value
  if (!c) return ''
  return c.name + ' · 模板按 ' + meta.value.label + ' 引擎共享，实例归当前连接'
})

async function loadList() {
  const seq = ++loadListSeq
  listLoading.value = true
  try {
    const j = await fetchBackupList()
    if (!alive || seq !== loadListSeq) return
    if (!j || j.ok === false) throw new Error((j && j.error) || '读取备份列表失败')
    backupDir.value = j.dir || backupDir.value
    listItems.value = Array.isArray(j.items) ? j.items : []
    listError.value = ''
    listLoaded.value = true
  } catch (e) {
    if (!alive || seq !== loadListSeq) return
    listError.value = '读取备份列表失败：' + errText(e)
  } finally {
    if (alive && seq === loadListSeq) listLoading.value = false
  }
}

/* ---------- 命令预览 ---------- */
const cmdPreview = computed(() => {
  const c = curConn.value
  if (!c) return '—'
  const m = meta.value
  const dir = String(backupDir.value || '服务端 backups/').replace(/\/$/, '')
  const schema = String(schemaInput.value || '').trim()
  const ts = stamp()
  const uvbPath = dir + '/' + safe(c.name) + '__' + safe(schema) + '__uvb__' + ts + '.uvbak'
  const natPath = dir + '/' + safe(c.name) + '__' + safe(schema) + '__native__' + ts + '.' + m.ext
  const dumpPath = String(pathInput.value || '').trim() || defaultToolPath(tools.value, m.dump)
  const args = String(argsInput.value || '').trim()
  const nat = dumpPath + (args ? ' ' + args : '') + ' → ' + natPath
  const uvb = 'uvcat backup write --format uvbak --connection ' + c.name + ' --out ' + uvbPath
  if (fmt.value === 'uvb') return uvb
  if (fmt.value === 'native') return nat
  return uvb + '\n' + nat
})

const effectiveScopeDb = computed(() => String(schemaInput.value || '').trim() || defaultSchema(curConn.value, S.treeCurDb))
const nativeFormatOptionText = computed(() => '原生工具备份（' + meta.value.dump + '）')
const fullScopeOptionText = computed(() => '整库（' + effectiveScopeDb.value + '）')

function recentEngine(it) {
  return backupEngineLabel(it, conns.value, curConn.value)
}
function recentSchema(it) {
  return backupSchemaOf(it) || '—'
}

/* ---------- 备份结果 ---------- */
const result = ref(null)
const backupBusy = ref(false)
const streamBusy = ref(false)
const downloading = ref([])

/* ---------- 服务端备份任务（持久化 / 进度 / 暂停继续停止 / 压缩） ---------- */
const jobs = ref([])
const jobsLoaded = ref(false)
const jobsError = ref('')
const jobsPolling = ref(false)
const jobActionBusy = ref({})
const jobDel = reactive({ open: false, item: null, deleteFile: false, busy: false, error: '' })
let jobsTimer = null
let jobsSeq = 0
let jobsInFlight = false
const seenJobStates = {}
const userJobIds = new Set()
let jobsListInitialized = false

function trackUserJob(j) {
  if (!j || !j.id) return
  userJobIds.add(j.id)
  if (j.state === 'done' || j.state === 'failed' || j.state === 'cancelled') {
    seenJobStates[j.id] = j.state
  }
}

const activeJobs = computed(() => (jobs.value || []).filter(j => j && (j.state === 'running' || j.state === 'paused')))
const activeCompressJobs = computed(() => activeJobs.value.filter(j => j && j.kind === 'compress'))
const displayJobs = computed(() => (jobs.value || []).slice(0, 30))

function jobKindLabel(k) {
  if (k === 'uvb') return 'UVBAK'
  if (k === 'native') return t('原生工具', 'Native tool')
  if (k === 'both') return t('UVBAK + 原生', 'UVBAK + Native')
  if (k === 'sql') return t('SQL 导出', 'SQL export')
  if (k === 'compress') return t('压缩 ZIP', 'ZIP archive')
  return k || t('备份', 'Backup')
}
function jobStateLabel(s) {
  if (s === 'running') return t('运行中', 'Running')
  if (s === 'paused') return t('已暂停', 'Paused')
  if (s === 'done') return t('已完成', 'Completed')
  if (s === 'failed') return t('失败', 'Failed')
  if (s === 'cancelled') return t('已取消', 'Cancelled')
  return s || t('未知', 'Unknown')
}
function jobStateClass(s) {
  if (s === 'running') return 'y'
  if (s === 'paused') return 'n'
  if (s === 'done') return 'g'
  if (s === 'failed') return 'r'
  return 'n'
}
function jobProgress(j) {
  const p = (j && j.progress) || {}
  return {
    percent: p.percent !== undefined ? p.percent : (j && j.percent !== undefined ? j.percent : -1),
    phase: p.phase || (j && j.phase) || '',
    message: p.message || (j && j.progress_message) || '',
    processed_bytes: Number(p.processed_bytes || (j && j.processed_bytes) || 0),
    total_bytes: Number(p.total_bytes || (j && j.total_bytes) || 0),
    tables_done: Number(p.tables_done || (j && j.tables_done) || 0),
    tables_total: Number(p.tables_total || (j && j.tables_total) || 0),
    rows_done: Number(p.rows_done || (j && j.rows_done) || 0),
    rows_total: Number(p.rows_total || (j && j.rows_total) || 0)
  }
}
function jobPercent(j) {
  const p = Number(jobProgress(j).percent)
  if (!isFinite(p) || p < 0) return -1
  return Math.max(0, Math.min(100, Math.round(p)))
}
function fmtJobTime(ms) {
  if (!ms) return '—'
  try {
    const d = new Date(Number(ms))
    const p = n => (n < 10 ? '0' : '') + n
    return p(d.getHours()) + ':' + p(d.getMinutes()) + ':' + p(d.getSeconds())
  } catch (e) { return '—' }
}
function jobProgressText(j) {
  const p = jobProgress(j)
  const pct = jobPercent(j)
  const bits = []
  if (j.state === 'paused') bits.push(t('已暂停', 'Paused'))
  else if (j.state === 'done') bits.push(t('已完成', 'Completed'))
  else if (j.kind === 'compress' && j.state === 'running') bits.push(t('正在压缩中', 'Compressing'))
  else if (j.state === 'running') bits.push(p.phase === 'preparing' ? t('准备中', 'Preparing') : t('正在备份', 'Backing up'))
  if (pct >= 0) bits.push(pct + '%')
  else if (j.state === 'running') bits.push(t('进行中', 'In progress'))
  if (p.processed_bytes > 0) {
    bits.push(p.total_bytes > 0 ? fmtSize(p.processed_bytes) + ' / ' + fmtSize(p.total_bytes) : t('已处理 ', 'Processed ') + fmtSize(p.processed_bytes))
  }
  if (p.tables_total > 0) bits.push(t('表 ', 'Tables ') + p.tables_done + '/' + p.tables_total)
  if (p.rows_total > 0) bits.push(t('行 ', 'Rows ') + p.rows_done + '/' + p.rows_total)
  if (p.message) bits.push(translateJobMessage(p.message))
  return bits.join(' · ')
}
function replaceJob(j) {
  if (!j || !j.id) return
  const list = jobs.value.slice()
  const idx = list.findIndex(x => x && x.id === j.id)
  if (idx >= 0) list[idx] = j
  else list.unshift(j)
  jobs.value = list
}
function onJobCompleted(j) {
  if (!j || j.kind === 'compress') return
  const items = (j.result && j.result.items) || []
  if (!items.length) return
  if (j.kind === 'sql') {
    const it = items[0]
    result.value = {
      mode: 'stream',
      status: 'ok',
      stream: {
        name: it.file, rel: it.rel || '', path: it.path || '',
        tables: Number(it.tables || 0), rows: Number(it.rows || 0),
        bytes: Number(it.bytes || 0), elapsed: Number(j.elapsed_ms || 0), maxRows: 0
      }
    }
  } else {
    result.value = {
      mode: 'backup',
      status: 'ok',
      items: items.map(it => ({
        kind: it.kind, file: it.file, path: it.path, rel: it.rel || '',
        bytes: Number(it.bytes || 0), objects: Number(it.objects || 0),
        rows: Number(it.rows || 0), warnings: Array.isArray(it.warnings) ? it.warnings : [],
        command: it.command || '', elapsed: Number(j.elapsed_ms || 0)
      }))
    }
  }
}
function applyJobsList(list) {
  jobs.value = Array.isArray(list) ? list : []
  if (!jobsListInitialized) {
    // 首次加载只记录历史任务状态，不对历史任务弹 toast
    jobsListInitialized = true
    for (const j of jobs.value) {
      if (j && j.id && (j.state === 'done' || j.state === 'failed' || j.state === 'cancelled')) {
        seenJobStates[j.id] = j.state
      }
    }
    return
  }
  for (const j of jobs.value) {
    if (!j || !j.id) continue
    if (j.state === 'done' || j.state === 'failed' || j.state === 'cancelled') {
      if (!seenJobStates[j.id]) {
        seenJobStates[j.id] = j.state
        const notify = userJobIds.has(j.id)
        if (j.state === 'done') {
          if (notify) {
            const files = (j.result && j.result.files) || []
            toast((j.kind === 'compress' ? t('压缩完成：', 'Compression finished: ') : t('备份完成：', 'Backup finished: ')) + (files.join(' / ') || j.job_id || j.id))
            onJobCompleted(j)
          }
        } else if (j.state === 'failed') {
          if (notify) {
            toast(t('任务失败：', 'Job failed: ') + translateJobMessage(j.error || j.id), 'i-x')
            if (j.kind !== 'compress') result.value = { mode: 'backup', status: 'err', text: translateJobMessage(j.error || '') || t('备份失败', 'Backup failed') }
          }
        } else if (j.state === 'cancelled') {
          if (notify) toast(t('任务已取消：', 'Job cancelled: ') + (j.job_id || j.id))
        }
        loadList()
      }
    }
  }
}
function scheduleJobsPoll() {
  clearTimeout(jobsTimer)
  jobsTimer = null
  if (!alive) return
  const active = activeJobs.value.length > 0
  let delay = 5000
  if (active) delay = (typeof document !== 'undefined' && document.hidden) ? 6000 : 1500
  jobsTimer = setTimeout(() => { if (alive) loadJobs(false) }, delay)
}
async function loadJobs(force) {
  if (jobsInFlight && !force) return
  jobsInFlight = true
  if (jobsPolling.value !== true) jobsPolling.value = true
  const seq = ++jobsSeq
  try {
    const j = await fetchBackupJobs()
    if (!alive || seq !== jobsSeq) return
    if (!j || j.ok === false) throw new Error((j && j.error) || '读取任务失败')
    jobsError.value = ''
    jobsLoaded.value = true
    applyJobsList(j.jobs)
  } catch (e) {
    if (!alive || seq !== jobsSeq) return
    jobsError.value = t('读取备份任务失败：', 'Failed to load backup jobs: ') + errText(e)
  } finally {
    if (seq === jobsSeq) {
      jobsInFlight = false
      jobsPolling.value = false
    }
    scheduleJobsPoll()
  }
}
function refreshJobsNow() {
  clearTimeout(jobsTimer)
  jobsTimer = null
  loadJobs(true)
}
function onVisibilityChange() {
  if (typeof document !== 'undefined' && !document.hidden) refreshJobsNow()
  else scheduleJobsPoll()
}
async function actOnJob(j, action) {
  if (!j || !j.id) return
  if (action === 'stop') {
    if (typeof window !== 'undefined' && !window.confirm(t('确认停止任务 ', 'Stop job ') + (j.connection || j.job_id || j.id) + t('？', '?'))) return
  }
  const key = j.id + ':' + action
  if (jobActionBusy.value[key]) return
  jobActionBusy.value = { ...jobActionBusy.value, [key]: true }
  try {
    const fn = action === 'pause' ? pauseBackupJob : (action === 'resume' ? resumeBackupJob : stopBackupJob)
    const jr = await fn(j.id)
    if (!jr || jr.ok === false) throw new Error(apiErr(jr, '任务操作失败'))
    if (jr.job) { replaceJob(jr.job); trackUserJob(jr.job) }
    if (action === 'pause') toast(t('已暂停任务', 'Job paused'))
    else if (action === 'resume') toast(t('已继续任务', 'Job resumed'))
    else { toast(t('已停止任务', 'Job stopped')); loadList() }
    refreshJobsNow()
  } catch (e) {
    if (alive) toast(t('操作失败：', 'Operation failed: ') + errText(e), 'i-x')
  } finally {
    const next = { ...jobActionBusy.value }
    delete next[key]
    jobActionBusy.value = next
  }
}
function isJobTerminal(j) {
  const st = j && j.state
  return st === 'done' || st === 'failed' || st === 'cancelled'
}
function openJobDelete(j) {
  if (!j || !j.id) return
  if (!isJobTerminal(j)) {
    toast(t('运行中或已暂停的任务不能删除，请先停止任务。', 'Running or paused jobs cannot be deleted. Stop the job first.'), 'i-x')
    return
  }
  jobDel.item = j
  // 完成任务默认保留备份文件；失败任务默认勾选清理产物
  jobDel.deleteFile = String(j.state || '') === 'failed'
  jobDel.busy = false
  jobDel.error = ''
  jobDel.open = true
}
function closeJobDelete() {
  if (jobDel.busy) return
  jobDel.open = false
  jobDel.item = null
  jobDel.error = ''
}
async function confirmJobDelete() {
  if (jobDel.busy || !jobDel.item) return
  const j = jobDel.item
  const key = j.id + ':delete'
  if (jobActionBusy.value[key]) return
  jobActionBusy.value = { ...jobActionBusy.value, [key]: true }
  jobDel.busy = true
  jobDel.error = ''
  try {
    const r = await deleteBackupJob(j.id, !!jobDel.deleteFile)
    if (!r || r.ok === false) throw new Error(apiErr(r, '删除失败'))
    toast(t('已删除任务', 'Job deleted') + '：' + (j.job_id || j.id))
    jobDel.open = false
    jobDel.item = null
    jobs.value = (jobs.value || []).filter(x => !x || x.id !== j.id)
    refreshJobsNow()
    loadList()
  } catch (e) {
    if (!alive) return
    const msg = t('删除失败：', 'Delete failed: ') + errText(e)
    jobDel.error = msg
    toast(msg, 'i-x')
  } finally {
    const next = { ...jobActionBusy.value }
    delete next[key]
    jobActionBusy.value = next
    if (alive) jobDel.busy = false
  }
}
function isCompressible(it) {
  if (!it) return false
  if (String(it.format || '') === 'dir') return false
  return !String(it.name || it.file || '').toLowerCase().endsWith('.zip')
}
function compressJobForItem(it) {
  const name = it && (it.rel || it.name)
  if (!name) return null
  return activeCompressJobs.value.find(j => {
    if (!j || j.kind !== 'compress') return false
    const inp = j.input_path ? basename(j.input_path) : ''
    return inp === name || inp === (it.name || '')
  }) || null
}
async function compressItem(it) {
  if (!it) return
  const body = { schema: (typeof recentSchema === 'function' ? recentSchema(it) : '') || '' }
  if (it.rel) body.rel = it.rel
  else if (it.path) body.path = it.path
  else if (it.name) body.rel = it.name
  else { toast(t('没有可压缩的文件', 'No file to compress'), 'i-x'); return }
  const c = curConn.value
  if (c) { body.connection_id = c.id; body.connection_name = c.name }
  try {
    const j = await compressBackup(body)
    if (!j || j.ok === false) throw new Error(apiErr(j, t('启动压缩任务失败', 'Failed to start compression job')))
    if (j.job) { replaceJob(j.job); trackUserJob(j.job) }
    refreshJobsNow()
    toast(t('已开始压缩：', 'Compression started: ') + (it.name || it.rel))
  } catch (e) {
    toast(t('压缩失败：', 'Compression failed: ') + errText(e), 'i-x')
  }
}
function compressResultItem(r) {
  if (!r) return
  return compressItem({ rel: r.rel || '', path: r.path || '', name: r.file || r.name, format: 'native' })
}

function parseMaxRows() {
  const v = parseInt(String(maxRows.value == null ? '0' : maxRows.value), 10)
  return isFinite(v) && v > 0 ? Math.floor(v) : 0
}

async function backupOne(kind, c, cidv, schema, scopeVal, selected) {
  const m = connMeta(c.db)
  const dir = String(backupDir.value || '').replace(/\/$/, '')
  const ts = stamp()
  const connSafe = safe(c.name)
  const schemaSafe = safe(schema)
  const args = String(argsInput.value || '').trim()
  const t0 = Date.now()
  if (kind === 'uvb') {
    const path = dir + '/' + connSafe + '__' + schemaSafe + '__uvb__' + ts + '.uvbak'
    const body = {
      connection_id: cidv,
      schema,
      output_path: path,
      include_data: scopeVal !== 'structure',
      include_routines: true,
      tables: scopeVal === 'tables' ? selected : []
    }
    const j = await writeUvb(body)
    if (!j || j.ok === false) throw new Error(apiErr(j, 'UVBAK 备份失败'))
    const outPath = j.output_path || j.path || path
    return {
      kind: 'uvb',
      file: basename(outPath),
      path: outPath,
      bytes: Number(j.bytes || 0),
      objects: Number(j.objects || 0),
      rows: Number(j.rows || 0),
      warnings: Array.isArray(j.warnings) ? j.warnings : [],
      elapsed: Date.now() - t0
    }
  }
  const natPath = dir + '/' + connSafe + '__' + schemaSafe + '__native__' + ts + '.' + m.ext
  const nbody = {
    connection_id: cidv,
    schema,
    output: natPath,
    format: m.fmt,
    schema_part: true,
    data: scopeVal !== 'structure',
    tables: scopeVal === 'tables' ? selected : []
  }
  if (args) nbody.extra_opts = args
  const dumpTool = String(pathInput.value || '').trim()
  if (dumpTool) nbody.dump_tool = dumpTool
  const j = await writeNative(nbody)
  if (!j || j.ok === false) throw new Error(apiErr(j, '原生工具备份失败'))
  const outPath = j.output || natPath
  return {
    kind: 'native',
    file: basename(outPath),
    path: outPath,
    bytes: Number(j.bytes || 0),
    command: j.command || '',
    elapsed: Date.now() - t0
  }
}

function buildBackupJobBody(kind, c, cidv, schema, scopeVal, selected) {
  const m = connMeta(c.db)
  const dir = String(backupDir.value || '').replace(/\/$/, '')
  const ts = stamp()
  const connSafe = safe(c.name)
  const schemaSafe = safe(schema)
  const args = String(argsInput.value || '').trim()
  const body = {
    connection_id: cidv,
    connection_name: c.name,
    schema,
    kind,
    scope: scopeVal,
    tables: scopeVal === 'tables' ? selected : [],
    include_data: scopeVal !== 'structure',
    include_schema: true,
    include_routines: true,
    max_rows_per_table: parseMaxRows()
  }
  if (kind === 'uvb' || kind === 'both') {
    body.output_path = dir + '/' + connSafe + '__' + schemaSafe + '__uvb__' + ts + '.uvbak'
  }
  if (kind === 'native' || kind === 'both') {
    body.native_output = dir + '/' + connSafe + '__' + schemaSafe + '__native__' + ts + '.' + m.ext
    body.format = m.fmt || ''
    if (args) body.extra_opts = args
    const dumpTool = String(pathInput.value || '').trim()
    if (dumpTool) body.dump_tool = dumpTool
  }
  return body
}

async function startBackup() {
  if (backupBusy.value) return
  const c = curConn.value
  if (!c) { toast(t('没有可用的连接', 'No available connection'), 'i-x'); return }
  const schema = String(schemaInput.value || '').trim()
  const selected = Object.keys(selectedTables).filter(k => selectedTables[k])
  if (!schema) { toast(t('请填写库 / 模式名', 'Enter the database / schema name'), 'i-x'); return }
  if (scope.value === 'tables' && fmt.value !== 'uvb' && !tablesLoaded.value) {
    toast(t('表列表还没加载完', 'Table list is still loading'), 'i-x')
    return
  }
  if (scope.value === 'tables' && !selected.length) {
    toast(t('请至少勾选一张表', 'Select at least one table'), 'i-x')
    return
  }
  if (!backupDir.value) {
    toast(t('正在获取服务端备份目录，请稍候重试', 'Fetching the server backup directory, try again shortly'), 'i-x')
    loadList()
    return
  }
  if (parseMaxRows() > 0) {
    const msg = '当前后端 UVBAK / 原生备份接口不支持 max_rows_per_table；请将每表最大行数设为 0，或使用「导出 SQL（流式）」（该接口接收 max_rows_per_table，实际截断以服务端返回为准）。'
    result.value = { mode: 'backup', status: 'err', text: msg }
    toast(msg, 'i-x')
    return
  }
  backupBusy.value = true
  result.value = {
    mode: 'backup',
    status: 'progress',
    text: '已提交备份任务到服务端，后台执行中…'
  }
  try {
    const cidv = await ensureOpen(c)
    if (!alive) return
    const kind = fmt.value === 'both' ? 'both' : (fmt.value === 'native' ? 'native' : 'uvb')
    const body = buildBackupJobBody(kind, c, cidv, schema, scope.value, selected.slice())
    const j = await startBackupJob(body)
    if (!j || j.ok === false) throw new Error(apiErr(j, t('启动备份任务失败', 'Failed to start backup job')))
    if (j.job) { replaceJob(j.job); trackUserJob(j.job) }
    refreshJobsNow()
    toast(t('备份任务已创建：', 'Backup job created: ') + (j.job_id || ''))
  } catch (e) {
    if (!alive) return
    result.value = { mode: 'backup', status: 'err', text: errText(e) }
    toast(t('备份失败：', 'Backup failed: ') + errText(e), 'i-x')
  } finally {
    if (alive) backupBusy.value = false
  }
}

async function runSqlStream() {
  if (streamBusy.value || backupBusy.value) return
  const c = curConn.value
  if (!c) { toast(t('没有可用的连接', 'No available connection'), 'i-x'); return }
  const schema = String(schemaInput.value || '').trim()
  if (!schema) { toast(t('请填写库 / 模式名', 'Enter the database / schema name'), 'i-x'); return }
  if (scope.value === 'tables') {
    const msg = '流式 SQL 导出不支持按选定表筛选（/api/backup/sql_stream 仅支持整库）；请使用 UVBAK 或原生备份。'
    result.value = { mode: 'stream', status: 'err', text: msg }
    toast(msg, 'i-x')
    return
  }
  const mx = parseMaxRows()
  streamBusy.value = true
  result.value = { mode: 'stream', status: 'progress', text: '已提交 SQL 导出任务，服务端后台生成 .sql 文件…' }
  try {
    const cidv = await ensureOpen(c)
    if (!alive) return
    const j = await startBackupJob({
      connection_id: cidv,
      connection_name: c.name,
      schema,
      kind: 'sql',
      scope: scope.value,
      include_schema: true,
      include_data: scope.value !== 'structure',
      include_routines: true,
      max_rows_per_table: mx > 0 ? mx : 0
    })
    if (!j || j.ok === false) throw new Error(apiErr(j, t('SQL 导出任务启动失败', 'Failed to start SQL export job')))
    if (j.job) { replaceJob(j.job); trackUserJob(j.job) }
    refreshJobsNow()
    toast(t('SQL 导出任务已创建：', 'SQL export job created: ') + (j.job_id || ''))
  } catch (e) {
    if (!alive) return
    result.value = { mode: 'stream', status: 'err', text: errText(e) }
    toast(t('导出失败：', 'Export failed: ') + errText(e), 'i-x')
  } finally {
    if (alive) streamBusy.value = false
  }
}

/* ---------- 下载 ---------- */
function isDownloading(key) {
  return downloading.value.includes(key)
}

async function downloadEntry(item, key) {
  if (!item) return
  if (String(item.format || '') === 'dir') {
    toast(t('目录型备份请使用还原，不支持单文件下载', 'Directory backups must be restored; single-file download is not supported'), 'i-x')
    return
  }
  if (isDownloading(key)) return
  const rel = item.rel || item.name
  if (!rel) return
  downloading.value = downloading.value.concat([key])
  try {
    const res = await downloadBackupFetch(rel)
    const ct = (res.headers.get('content-type') || '').toLowerCase()
    if (!res.ok || ct.includes('application/json')) {
      const t = await res.text()
      let j = null
      try { j = JSON.parse(t) } catch (e) {}
      throw new Error((j && j.error) || t || ('HTTP ' + res.status))
    }
    const blob = await res.blob()
    if (!alive) return
    triggerBlobDownload(item.name || item.rel, blob)
    toast(t('已开始下载：', 'Download started: ') + (item.name || item.rel))
  } catch (e) {
    if (alive) toast(t('下载失败：', 'Download failed: ') + errText(e), 'i-x')
  } finally {
    if (alive) downloading.value = downloading.value.filter(k => k !== key)
  }
}

function downloadListEntry(it) {
  return downloadEntry(it, 'list:' + (it.rel || it.name))
}

function downloadResultItem(r) {
  const rel = r.rel || r.file || r.name
  return downloadEntry({ rel, name: r.file || r.name || rel }, 'res:' + rel)
}

/* ---------- 列表操作：还原 / 删除 ---------- */
const restore = reactive({
  open: false,
  item: null,
  targetConnId: '',
  targetSchema: '',
  dryRun: false,
  overwrite: true,
  busy: false,
  running: false,
  result: null,
  submitted: '',
  error: ''
})

function openRestore(it) {
  if (!it) return
  const itemConn = curConn.value
  restore.item = it
  restore.targetConnId = selectedConnId.value || (conns.value[0] && conns.value[0].id) || ''
  const curSchema = String(schemaInput.value || '').trim()
  restore.targetSchema = curSchema || schemaFromItem(it) || defaultSchema(itemConn, S.treeCurDb)
  restore.dryRun = false
  restore.overwrite = true
  restore.busy = false
  restore.running = false
  restore.result = null
  restore.submitted = ''
  restore.error = ''
  restore.open = true
}

function closeRestore() {
  if (restore.busy) return
  restore.open = false
  restore.result = null
  restore.submitted = ''
  restore.error = ''
}

function normalizeRestoreResult(j, dry) {
  if (!j) return { ok: false, dry, summary: [], errors: ['无响应'] }
  const ok = !!j.ok
  const summary = []
  const keys = ['objects', 'rows', 'statements', 'executed', 'failed', 'skipped', 'bytes', 'elapsed_ms']
  for (const k of keys) {
    if (j[k] !== undefined && j[k] !== null) summary.push(k + '=' + j[k])
  }
  return { ok, dry, summary, errors: errorDetailList(j) }
}

async function startRestore() {
  if (restore.busy || !restore.item) return
  const it = restore.item
  const target = findConn(restore.targetConnId)
  const schema = String(restore.targetSchema || '').trim()
  if (!target || !schema) {
    restore.error = '请选择连接并填写目标库'
    restore.result = null
    return
  }
  const dry = !!restore.dryRun
  const over = !!restore.overwrite
  restore.busy = true
  restore.running = true
  restore.result = null
  restore.submitted = ''
  restore.error = ''
  try {
    const cidv = await ensureOpen(target)
    if (!alive) return
    if (it.format === 'uvb' || it.format === 'dir' || it.format === 'sql') {
      let body
      if (it.format === 'uvb') {
        body = {
          kind: 'restore', subtype: 'uvb', connection_id: cidv,
          rel: it.rel || it.name, target_schema: schema,
          dry_run: dry, overwrite: over
        }
      } else if (it.format === 'dir') {
        body = {
          kind: 'restore', subtype: 'dir', connection_id: cidv,
          dir: it.abs || it.path, target_schema: schema,
          dry_run: dry, overwrite: over
        }
      } else {
        body = {
          kind: 'restore', subtype: 'sql', connection_id: cidv,
          file: it.abs || it.path, target_schema: schema, dry_run: dry
        }
      }
      const jr = await startJob(body)
      if (!alive) return
      if (!jr || jr.ok === false || !jr.job_id) {
        throw new Error(apiErr(jr, '启动还原任务失败'))
      }
      restore.running = false
      restore.submitted = jr.job_id
      restore.result = { ok: true, dry, submitted: true, summary: ['job_id=' + jr.job_id], errors: [] }
      toast(t('已提交还原任务：', 'Restore job submitted: ') + jr.job_id)
      await nextTick()
      if (restoreJobsRef.value) restoreJobsRef.value.refreshNow()
      return
    }
    const nbody = {
      connection_id: cidv,
      schema,
      restore_from: it.abs || it.path,
      format: nativeRestoreFmt(it.name)
    }
    const tcfg = loadToolCfg()[target.id] || {}
    if (tcfg.rpath) nbody.restore_tool = tcfg.rpath
    const j = await writeNative(nbody)
    if (!alive) return
    const res = normalizeRestoreResult(j, dry)
    restore.result = res
    restore.running = false
    if (res.ok) {
      toast(dry ? t('校验通过：', 'Validation passed: ') + it.name : t('还原完成：', 'Restore completed: ') + it.name)
    } else {
      toast(t('还原失败：', 'Restore failed: ') + (res.errors[0] || it.name), 'i-x')
    }
  } catch (e) {
    if (!alive) return
    restore.running = false
    restore.error = '还原失败：' + errText(e)
    toast(t('还原失败：', 'Restore failed: ') + errText(e), 'i-x')
  } finally {
    if (alive) restore.busy = false
  }
}

const del = reactive({ open: false, item: null, busy: false, error: '' })

function openDelete(it) {
  if (!it) return
  del.item = it
  del.busy = false
  del.error = ''
  del.open = true
}

function closeDelete() {
  if (del.busy) return
  del.open = false
  del.item = null
  del.error = ''
}

async function confirmDelete() {
  if (del.busy || !del.item) return
  const it = del.item
  del.busy = true
  del.error = ''
  try {
    const j = await deleteBackup(it.rel || it.name)
    if (!j || j.ok === false) throw new Error(apiErr(j, '删除失败'))
    toast(t('已删除备份：', 'Backup deleted: ') + it.name)
    del.open = false
    del.item = null
    await loadList()
  } catch (e) {
    if (!alive) return
    del.error = '删除失败：' + errText(e)
  } finally {
    if (alive) del.busy = false
  }
}

/* ---------- 已上传文件（先上传到服务器，再选择还原） ---------- */
const filePicker = ref(null)
const formatNotice = reactive({ open: false, ext: '', kind: 'other' })
const uploads = ref([])
const uploadsLoading = ref(false)
const uploadsLoaded = ref(false)
const uploadsError = ref('')
let loadUploadsSeq = 0
const uploadBusy = ref(false)
const uploadingName = ref('')
// 「从备份还原…」入口的待处理状态：选文件后自动上传并进入还原确认
let pendingPickRestore = false
let pendingTarget = null

function clearPendingPickRestore() {
  pendingPickRestore = false
  pendingTarget = null
}

function uploadExt(it) {
  const n = String((it && it.name) || '')
  const i = n.lastIndexOf('.')
  return i < 0 ? '' : n.slice(i + 1).toLowerCase()
}
function uploadIsUvb(it) {
  const f = String((it && (it.format || it.kind)) || '').toLowerCase()
  const e = uploadExt(it)
  return f === 'uvb' || e === 'uvbak' || e === 'uvb' || e === 'nb3'
}
function uploadFmtLabel(it) {
  const e = uploadExt(it)
  if (e === 'nb3') return 'NB3'
  return uploadIsUvb(it) ? 'UVBAK' : 'SQL'
}

const upRestore = reactive({
  open: false,
  item: null,
  targetConnId: '',
  targetSchema: '',
  dryRun: false,
  overwrite: true,
  agreeRisk: false,
  busy: false,
  error: ''
})

const upDel = reactive({ open: false, item: null, busy: false, error: '' })

const uploadRestoreCmdPreview = computed(() => {
  const it = upRestore.item
  if (!it) return '—'
  const c = findConn(upRestore.targetConnId)
  const db = String(upRestore.targetSchema || '').trim() || '—'
  const base = (c ? c.name : '') + '/' + db
  const dry = upRestore.dryRun ? ' --dry-run' : ''
  return 'POST /api/jobs/start kind=restore subtype=' + (uploadIsUvb(it) ? 'uvb' : 'sql') +
    ' upload_id=' + it.id + ' target=' + base + dry
})

async function loadUploads() {
  if (!alive) return
  const seq = ++loadUploadsSeq
  uploadsLoading.value = true
  try {
    const j = await fetchUploads()
    if (!alive || seq !== loadUploadsSeq) return
    if (!j || j.ok === false) throw new Error((j && j.error) || '读取已上传文件失败')
    uploads.value = Array.isArray(j.uploads) ? j.uploads : []
    uploadsError.value = ''
    uploadsLoaded.value = true
  } catch (e) {
    if (!alive || seq !== loadUploadsSeq) return
    uploadsError.value = t('读取已上传文件失败：', 'Failed to load uploaded files: ') + errText(e)
  } finally {
    if (alive && seq === loadUploadsSeq) uploadsLoading.value = false
  }
}

function fmtUploadTime(it) {
  const ms = Number(it && (it.created_at_ms || 0))
  if (ms > 0) {
    try {
      const d = new Date(ms)
      const p = n => (n < 10 ? '0' : '') + n
      return d.getFullYear() + '-' + p(d.getMonth() + 1) + '-' + p(d.getDate()) +
        ' ' + p(d.getHours()) + ':' + p(d.getMinutes()) + ':' + p(d.getSeconds())
    } catch (e) {}
  }
  return (it && it.created_at) || '—'
}

function openRestoreUpload() {
  if (uploadBusy.value) return
  if (filePicker.value) {
    filePicker.value.value = ''
    filePicker.value.click()
  }
}

function closeFormatNotice() {
  formatNotice.open = false
}

async function onFilePicked(e) {
  const input = e && e.target
  const f = input && input.files && input.files[0]
  if (!f) {
    clearPendingPickRestore()
    return
  }
  const ext = (f.name.split('.').pop() || '').toLowerCase()
  const isSql = ext === 'sql'
  const isUvb = ext === 'uvbak' || ext === 'uvb' || ext === 'nb3'
  if (!isSql && !isUvb) {
    clearPendingPickRestore()
    formatNotice.ext = ext || '(无扩展名)'
    formatNotice.kind = 'other'
    formatNotice.open = true
    if (input) input.value = ''
    return
  }
  uploadBusy.value = true
  uploadingName.value = f.name
  try {
    const j = await uploadBackupFile(f, isUvb ? 'uvb' : 'sql')
    if (!alive) return
    if (!j || j.ok === false || !j.upload) throw new Error(apiErr(j, '上传失败'))
    const autoRestore = pendingPickRestore
    if (autoRestore) pendingPickRestore = false
    toast(t('已上传到服务器：', 'Uploaded to server: ') + (j.upload.name || f.name))
    await loadUploads()
    if (autoRestore) {
      const item = uploads.value.find(x => x && x.id === j.upload.id) || j.upload
      openUploadRestore(item)
    }
  } catch (err) {
    clearPendingPickRestore()
    if (alive) toast(t('上传失败：', 'Upload failed: ') + errText(err), 'i-x')
  } finally {
    if (alive) {
      uploadBusy.value = false
      uploadingName.value = ''
    }
    if (input) input.value = ''
  }
}

function onFilePickCancel() {
  clearPendingPickRestore()
}

function openUploadRestore(it) {
  if (!it) return
  const list = sqlConns.value
  const cur = curConn.value
  const pend = pendingTarget
  let target = (pend && pend.connId) ? (list.find(c => c.id === pend.connId) || null) : null
  if (!target) target = (cur && list.some(c => c.id === cur.id)) ? cur : (list[0] || null)
  pendingTarget = null
  if (!target) { toast(t('没有可用的 SQL 连接', 'No SQL connection available'), 'i-x'); return }
  upRestore.item = it
  upRestore.targetConnId = target.id
  upRestore.targetSchema = (pend && pend.schema) || defaultSchema(target, S.treeCurDb) || target.dbname || ''
  upRestore.dryRun = false
  upRestore.overwrite = true
  upRestore.agreeRisk = false
  upRestore.busy = false
  upRestore.error = ''
  upRestore.open = true
}

function onUploadRestoreConnChange() {
  const c = findConn(upRestore.targetConnId)
  upRestore.targetSchema = defaultSchema(c, S.treeCurDb) || (c && c.dbname) || ''
}

function closeUploadRestore() {
  if (upRestore.busy) return
  upRestore.open = false
  upRestore.item = null
  upRestore.agreeRisk = false
  upRestore.error = ''
}

async function submitUploadRestore() {
  if (upRestore.busy || !upRestore.item) return
  if (!upRestore.agreeRisk) {
    upRestore.error = t('请先勾选确认风险', 'Please confirm the risk first')
    return
  }
  const target = findConn(upRestore.targetConnId)
  const schema = String(upRestore.targetSchema || '').trim()
  if (!target || !schema) {
    upRestore.error = t('请选择连接并填写目标库', 'Choose a connection and enter the target database')
    return
  }
  upRestore.busy = true
  upRestore.error = ''
  try {
    const cidv = await ensureOpen(target)
    if (!alive) return
    const isUvb = uploadIsUvb(upRestore.item)
    const j = await startJob({
      kind: 'restore',
      subtype: isUvb ? 'uvb' : 'sql',
      connection_id: cidv,
      target_schema: schema,
      upload_id: upRestore.item.id,
      dry_run: !!upRestore.dryRun,
      overwrite: !!upRestore.overwrite
    })
    if (!alive) return
    if (!j || j.ok === false || !j.job_id) {
      throw new Error(apiErr(j, t('启动还原任务失败', 'Failed to start restore job')))
    }
    toast(t('已提交还原任务：', 'Restore job submitted: ') + j.job_id)
    upRestore.open = false
    upRestore.item = null
    await nextTick()
    if (restoreJobsRef.value) restoreJobsRef.value.refreshNow()
    loadUploads()
  } catch (e) {
    if (!alive) return
    upRestore.error = t('还原失败：', 'Restore failed: ') + errText(e)
    toast(t('还原失败：', 'Restore failed: ') + errText(e), 'i-x')
  } finally {
    if (alive) upRestore.busy = false
  }
}

async function downloadUpload(it) {
  if (!it || !it.id) return
  const key = 'up:' + it.id
  if (isDownloading(key)) return
  downloading.value = downloading.value.concat([key])
  try {
    const res = await downloadUploadFetch(it.id)
    const ct = (res.headers.get('content-type') || '').toLowerCase()
    if (!res.ok || ct.includes('application/json')) {
      const text = await res.text()
      let j = null
      try { j = JSON.parse(text) } catch (e) {}
      throw new Error((j && j.error) || text || ('HTTP ' + res.status))
    }
    const blob = await res.blob()
    if (!alive) return
    const name = it.name || it.file_name || it.id
    triggerBlobDownload(name, blob)
    toast(t('已开始下载：', 'Download started: ') + name)
  } catch (e) {
    if (alive) toast(t('下载失败：', 'Download failed: ') + errText(e), 'i-x')
  } finally {
    if (alive) downloading.value = downloading.value.filter(k => k !== key)
  }
}

function openUploadDelete(it) {
  if (!it) return
  upDel.item = it
  upDel.busy = false
  upDel.error = ''
  upDel.open = true
}

function closeUploadDelete() {
  if (upDel.busy) return
  upDel.open = false
  upDel.item = null
  upDel.error = ''
}

async function confirmUploadDelete() {
  if (upDel.busy || !upDel.item) return
  const it = upDel.item
  upDel.busy = true
  upDel.error = ''
  try {
    const j = await deleteUpload(it.id)
    if (!j || j.ok === false) throw new Error(apiErr(j, '删除失败'))
    toast(t('已删除上传文件：', 'Uploaded file deleted: ') + (it.name || it.id))
    upDel.open = false
    upDel.item = null
    await loadUploads()
  } catch (e) {
    if (!alive) return
    const msg = t('删除失败：', 'Delete failed: ') + errText(e)
    upDel.error = msg
    toast(msg, 'i-x')
  } finally {
    if (alive) upDel.busy = false
  }
}

function onRestoreJobFinished() {
  if (alive) loadUploads()
}

/* ---------- 事件 ---------- */
function onConnSelect(e) {
  const id = e && e.target ? e.target.value : ''
  if (!id || id === selectedConnId.value) return
  selectedConnId.value = id
  resetConnView()
}

function applyPrefill() {
  const p = takeBackupPrefill()
  if (!p) return
  listFilter.value = String((p && (p.filter || p.highlight || p.name)) || '')
  highlightRel.value = String((p && (p.highlight || p.filter || p.name)) || '')
  if (p && p.connection_name) {
    const hit = conns.value.find(c => c && (c.name === p.connection_name || safe(c.name) === safe(p.connection_name)))
    if (hit && hit.id !== selectedConnId.value) { selectedConnId.value = hit.id; resetConnView() }
  }
  nextTick(() => { const el = document.getElementById('bkRecent'); if (el && el.scrollIntoView) try { el.scrollIntoView({ block: 'nearest' }) } catch (e) {} })
  pendingTarget = null
  if (p && (p.targetConnId || p.targetSchema)) {
    pendingTarget = {
      connId: p.targetConnId ? String(p.targetConnId) : '',
      schema: p.targetSchema ? String(p.targetSchema) : ''
    }
  }
  if (p && p.pick === true) pendingPickRestore = true
  if (p && p.focus === 'restore') {
    nextTick(() => {
      const el = document.getElementById('bkUploads')
      if (el && el.scrollIntoView) try { el.scrollIntoView({ block: 'start' }) } catch (e) {}
      if (p.pick === true) {
        setTimeout(() => {
          if (!alive || !pendingPickRestore) return
          openRestoreUpload()
        }, 0)
      }
    })
  }
}

function resetConnView() {
  const c = curConn.value
  schemaDirty = false
  schemaInput.value = defaultSchema(c, S.treeCurDb)
  maxRows.value = '0'
  clearSelectedTables()
  tableCache.value = []
  tablesLoaded.value = false
  tablesLoading.value = false
  tablesError.value = ''
  tableFilter.value = ''
  result.value = null
  schemas.value = []
  applyToolConfig(true)
  loadSchemas()
  loadTools()
  loadList()
  if (scope.value === 'tables') loadTables()
}

function onFmtChange(e) {
  fmt.value = e.target.value
}

function onScopeSelect(e) {
  scope.value = e.target.value
  if (scope.value === 'tables') loadTables()
}

function onTypeChange(e) {
  type.value = e.target.value
}

function onSchemaCommit() {
  clearSelectedTables()
  if (scope.value === 'tables') loadTables()
}

async function copyCommand() {
  const ok = await copyText(cmdPreview.value)
  toast(ok ? t('已复制到剪贴板', 'Copied to clipboard') : t('复制失败', 'Copy failed'), ok ? '' : 'i-x')
}

watch(() => props.conn && props.conn.id, id => {
  if (id && conns.value.some(c => c.id === id) && id !== selectedConnId.value) {
    selectedConnId.value = id
    resetConnView()
  }
})

watch(() => conns.value.map(c => c.id).join('|'), () => {
  if (!conns.value.length) return
  if (!selectedConnId.value || !conns.value.some(c => c.id === selectedConnId.value)) {
    selectedConnId.value = conns.value[0].id
    resetConnView()
  }
})

onMounted(() => {
  if (typeof document !== 'undefined') document.addEventListener('visibilitychange', onVisibilityChange)
  loadJobs()
  loadUploads()
  if (!conns.value.length) return
  if (!selectedConnId.value) selectedConnId.value = conns.value[0].id
  applyToolConfig()
  applyPrefill()
  loadTools()
  loadList()
  loadSchemas()
  if (scope.value === 'tables') loadTables()
})

watch(() => props.tab && props.tab.__ctxRev, () => { if (alive) applyPrefill() })

onBeforeUnmount(() => {
  alive = false
  clearTimeout(jobsTimer)
  jobsTimer = null
  if (typeof document !== 'undefined') document.removeEventListener('visibilitychange', onVisibilityChange)
  clearTimeout(toolCheckTimer)
  toolCheckTimer = null
})
</script>

<template>
  <div class="pane active" :data-tab="tab && tab.id">
    <div class="pane-body">
      <div id="bkWrap">
        <div v-if="!conns.length" class="card">
          <div class="card-b">当前没有已接入后台的连接，无法备份。</div>
        </div>

        <template v-else>
          <div class="bk-row">
            <div class="card">
              <div class="card-h">
                <svg class="ic"><use href="#i-down"/></svg>
                <span class="bk-ttl">备份与还原</span>
                <span class="spacer"></span>
                <label class="bk-conn">连接
                  <select class="inp" id="bkConn" :value="selectedConnId" @change="onConnSelect">
                    <option v-for="x in conns" :key="x.id" :value="x.id">
                      {{ x.name }} · {{ connMeta(x.db).label }}
                    </option>
                  </select>
                </label>
                <span class="spacer"></span>
                <button class="btn ghost" id="bkRestoreUp" :disabled="backupBusy || uploadBusy" @click="openRestoreUpload">
                  <svg class="ic"><use href="#i-plus"/></svg>{{ uploadBusy ? t('上传中…', 'Uploading…') : t('上传备份文件', 'Upload backup file') }}
                </button>
                <span v-if="uploadBusy" class="muted" id="bkUploading" style="font-size:11.5px">{{ t('正在上传', 'Uploading') }} {{ uploadingName }}…</span>
                <button
                  class="btn ghost"
                  id="bkSchedule"
                  :disabled="!canSchedule || backupBusy || streamBusy"
                  :title="scheduleDeniedTip || '在任务调度中按当前格式/连接/库创建定时备份'"
                  @click="openScheduleForBackup('')"
                >
                  <svg class="ic"><use href="#i-hist"/></svg>定时备份…
                </button>
              </div>
              <div class="card-b">
                <div class="bk-form">
                  <label class="field bk-span2">备份格式
                    <select class="inp" id="bkFmt" :value="fmt" :disabled="backupBusy || streamBusy" @change="onFmtChange">
                      <option value="uvb">UVBAK（.uvbak 自有格式，跨版本可读）</option>
                      <option value="native">{{ nativeFormatOptionText }}</option>
                      <option value="both">两者都做（UVBAK + 原生）</option>
                    </select>
                  </label>
                  <label class="field">备份范围
                    <select class="inp" id="bkScope" :value="scope" :disabled="backupBusy" @change="onScopeSelect">
                      <option value="full">{{ fullScopeOptionText }}</option>
                      <option value="tables">选定表…</option>
                      <option value="structure">仅结构（无数据）</option>
                    </select>
                  </label>
                  <label class="field">备份类型
                    <select class="inp" id="bkType" :value="type" :disabled="backupBusy" @change="onTypeChange">
                      <option value="full">全量</option>
                      <option value="inc" disabled :title="incOptionTitle">增量（暂不支持）</option>
                    </select>
                  </label>
                  <label class="field">库 / 模式
                    <input
                      class="inp"
                      id="bkSchema"
                      v-model="schemaInput"
                      list="bkSchemaList"
                      :disabled="backupBusy || streamBusy"
                      @input="schemaDirty = true"
                      @change="onSchemaCommit"
                    >
                    <datalist id="bkSchemaList">
                      <option v-for="s in schemas" :key="s" :value="s" />
                    </datalist>
                  </label>
                  <label class="field" title="每表最大行数（0 = 不限制；仅传给 /api/backup/sql_stream，UVBAK / 原生备份接口不支持该字段）">
                    每表最大行数
                    <input
                      class="inp"
                      id="bkMaxRows"
                      type="number"
                      min="0"
                      step="1"
                      v-model="maxRows"
                      :disabled="backupBusy || streamBusy"
                      placeholder="0"
                    >
                  </label>
                </div>

                <div v-show="scope === 'tables'" id="bkTableBox" style="margin-top:8px">
                  <div style="display:flex;gap:8px;align-items:center;flex-wrap:wrap">
                    <span class="muted">选定表（可多选）</span>
                    <input
                      class="inp"
                      id="bkTableFilter"
                      v-model="tableFilter"
                      placeholder="过滤表名…"
                      style="width:200px;height:28px"
                    >
                    <span class="muted" id="bkTableCount">{{ tableCountText }}</span>
                  </div>
                  <div
                    id="bkTableList"
                    class="bk-table-pick"
                    style="max-height:160px;overflow:auto;margin-top:6px;border:1px solid var(--border);border-radius:8px;padding:6px"
                  >
                    <span v-if="isRedisConn(curConn)" class="muted">Redis 不支持按表选择备份</span>
                    <span v-else-if="tablesError" style="color:var(--danger)">{{ tablesErrorPrefix }}{{ tablesError }}</span>
                    <span v-else-if="tablesLoading" class="muted">加载表中…</span>
                    <span v-else-if="!tableCache.length" class="muted">该连接/库下没有可列出的表</span>
                    <template v-else>
                      <label
                        v-for="n in shownTables"
                        :key="n"
                        class="mono"
                        style="display:inline-flex;align-items:center;gap:4px;margin:3px 10px 3px 0;font-size:12px"
                      >
                        <input
                          type="checkbox"
                          class="bkTblCk"
                          :value="n"
                          :checked="!!selectedTables[n]"
                          @change="onTableCheck(n, $event.target.checked)"
                        >{{ n }}
                      </label>
                    </template>
                  </div>
                </div>

                <div class="bk-note warn" id="bkTypeNote">
                  <b>仅支持全量</b><span id="bkIncNote">{{ incNote }}</span>
                </div>

                <div class="du-sub">将执行的命令预览</div>
                <pre class="bk-cmd mono" id="bkCmd">{{ cmdPreview }}</pre>

                <div class="muted bk-hint">
                  UVBAK 为自有格式（跨版本、跨平台可读，可还原到任意同类库）；原生备份用于对接服务器现有的运维工具链；两者都做时分别落盘两份。文件默认保存在服务器
                  <span class="mono" id="bkDirLabel">{{ backupDir || 'backups/' }}</span>，完成后可在右下列表中可选下载，不强制下载到本机。
                </div>

                <div class="bk-actions">
                  <button class="btn run" id="bkGo" :disabled="backupBusy || streamBusy" @click="startBackup">
                    <svg class="ic"><use href="#i-play"/></svg>{{ backupBusy ? '正在备份…' : '开始备份' }}
                  </button>
                  <button class="btn ghost" id="bkCopy" :disabled="backupBusy" @click="copyCommand">
                    <svg class="ic"><use href="#i-copy"/></svg>复制命令
                  </button>
                  <button
                    class="btn ghost"
                    id="bkStream"
                    :disabled="backupBusy || streamBusy"
                    title="调用 /api/backup/sql_stream 导出 .sql 并下载（传递 max_rows_per_table）"
                    @click="runSqlStream"
                  >
                    <svg class="ic"><use href="#i-down"/></svg>{{ streamBusy ? '流式导出中…' : '导出 SQL（流式）' }}
                  </button>
                  <button
                    class="btn ghost"
                    id="bkScheduleSql"
                    :disabled="!canSchedule || backupBusy || streamBusy"
                    :title="scheduleDeniedTip || '在任务调度中创建流式 SQL 导出定时任务（dump_sql）'"
                    @click="openScheduleForBackup('dump_sql')"
                  >
                    <svg class="ic"><use href="#i-hist"/></svg>定时导出 SQL…
                  </button>
                </div>

                <div id="bkResult" style="margin-top:10px">
                  <div v-if="result" class="card" style="box-shadow:none;border:1px solid var(--border)">
                    <div class="card-b" style="padding:10px 12px">
                      <div v-if="result.status === 'progress'" class="muted">
                        <span class="spin" style="display:inline-block;vertical-align:-2px;margin-right:6px"></span>{{ result.text }}
                      </div>

                      <div v-else-if="result.status === 'err'" style="color:var(--danger)">
                        <b>{{ result.mode === 'stream' ? '导出失败：' : '备份失败：' }}</b>{{ result.text }}
                      </div>

                      <template v-else-if="result.status === 'ok' && result.mode === 'backup'">
                        <b style="color:var(--accent)">备份完成（已保存到服务器）</b>
                        <div style="margin-top:6px">
                          <template v-for="(r, i) in result.items" :key="i">
                            <div class="mono" style="font-size:12px;margin:4px 0">
                              {{ r.kind === 'uvb' ? 'UVBAK' : '原生' }}：{{ r.file }} · {{ fmtSize(r.bytes) }}
                              <template v-if="r.kind === 'uvb'"> · {{ r.objects }} 对象 · {{ r.rows }} 行</template>
                              <template v-if="r.elapsed != null"> · 耗时 {{ r.elapsed }} ms</template>
                              <template v-if="r.warnings && r.warnings.length">
                                · <span style="color:var(--warn)">警告：{{ r.warnings.join('；') }}</span>
                              </template>
                              <button
                                class="btn ghost"
                                :disabled="isDownloading('res:' + r.file)"
                                @click="downloadResultItem(r)"
                              >
                                <svg class="ic"><use href="#i-down"/></svg>下载
                              </button>
                              <button
                                v-if="isCompressible(r)"
                                class="btn ghost"
                                @click="compressResultItem(r)"
                              >
                                压缩 ZIP
                              </button>
                            </div>
                            <div v-if="r.command" class="mono dim" style="font-size:11.5px;margin:-2px 0 4px">{{ r.command }}</div>
                          </template>
                        </div>
                        <div class="muted" style="font-size:12px">
                          文件已落盘，仅在点击「下载」时才传输到浏览器。路径：<span class="mono">{{ result.items.map(r => r.path).join(' ; ') }}</span>
                        </div>
                      </template>

                      <div v-else-if="result.status === 'ok' && result.mode === 'stream'" style="color:var(--accent)">
                        <b>SQL 流式导出完成</b>
                        <span class="mono" style="color:var(--fg);font-size:12px;margin-left:6px">
                          {{ result.stream.name }} · {{ result.stream.tables }} 张表 · {{ result.stream.rows }} 行 ·
                          {{ fmtSize(result.stream.bytes) }} · 耗时 {{ result.stream.elapsed }} ms<template v-if="result.stream.maxRows > 0"> · 请求 max_rows_per_table={{ result.stream.maxRows }}（实际行数以服务端返回为准）</template>
                        </span>
                        <button
                          v-if="result.stream.rel"
                          class="btn ghost"
                          :disabled="isDownloading('res:' + result.stream.rel)"
                          @click="downloadResultItem(result.stream)"
                        >
                          <svg class="ic"><use href="#i-down"/></svg>下载
                        </button>
                        <button
                          v-if="isCompressible({ name: result.stream.name })"
                          class="btn ghost"
                          @click="compressResultItem(result.stream)"
                        >
                          压缩 ZIP
                        </button>
                      </div>
                    </div>
                  </div>
                </div>
              </div>
            </div>

            <div class="card">
              <div class="card-h">
                <svg class="ic"><use href="#i-edit"/></svg>
                <span class="bk-ttl">原生备份工具路径</span>
                <span class="muted" id="bkToolDir" :title="toolDirTitle">服务器上的 {{ meta.label }} 工具</span>
              </div>
              <div class="card-b">
                <div class="bk-tools" id="bkToolBadges">
                  <span class="badge n">{{ meta.dump }}</span>
                  <span class="badge n">{{ meta.restore }}</span>
                  <span class="muted">按连接保存 · /api/backup/native</span>
                </div>
                <div class="bk-form bk-1col">
                  <label class="field">备份工具路径（<span class="bkDumpLabel">{{ meta.dump }}</span>）
                    <div class="bk-pathrow">
                      <input
                        class="inp"
                        id="bkPath"
                        v-model="pathInput"
                        :disabled="backupBusy || streamBusy"
                        @input="onPathInput"
                      >
                      <span id="bkPathBadge"><span class="badge" :class="dumpBadge ? 'g' : 'r'">{{ dumpBadge ? '已找到' : '未找到' }}</span></span>
                    </div>
                  </label>
                  <label class="field">还原工具路径（<span class="bkRPathLabel">{{ meta.restore }}</span>）
                    <div class="bk-pathrow">
                      <input
                        class="inp"
                        id="bkRPath"
                        v-model="rpathInput"
                        :disabled="backupBusy || streamBusy"
                        @input="onPathInput"
                      >
                      <span id="bkRPathBadge"><span class="badge" :class="restBadge ? 'g' : 'r'">{{ restBadge ? '已找到' : '未找到' }}</span></span>
                    </div>
                  </label>
                  <label class="field">额外参数
                    <input
                      class="inp"
                      id="bkArgs"
                      v-model="argsInput"
                      placeholder="例如 --skip-lock-tables"
                      :disabled="backupBusy || streamBusy"
                      @input="onArgsInput"
                    >
                  </label>
                </div>
                <div class="bk-actions">
                  <button class="btn run" id="bkSave" :disabled="backupBusy || streamBusy" @click="saveTools">
                    <svg class="ic"><use href="#i-check"/></svg>保存工具路径
                  </button>
                  <button class="btn ghost" id="bkReset" :disabled="backupBusy || streamBusy" @click="resetTools">
                    <svg class="ic"><use href="#i-refresh"/></svg>恢复默认路径
                  </button>
                </div>
              </div>
            </div>
          </div>

          <div class="card bk-jobs" id="bkJobs">
            <div class="card-h bk-recent-head">
              <svg class="ic"><use href="#i-hist"/></svg>
              <span class="bk-ttl">{{ t('备份任务', 'Backup jobs') }}</span>
              <span class="muted">{{ activeJobs.length ? (activeJobs.length + t(' 个进行中', ' active')) : t('无进行中任务', 'No active jobs') }}</span>
              <span class="spacer"></span>
              <button class="btn ghost" :disabled="jobsPolling" title="刷新任务列表" @click="refreshJobsNow()">
                <svg class="ic"><use href="#i-refresh"/></svg>{{ jobsPolling ? t('刷新中…', 'Refreshing…') : t('刷新', 'Refresh') }}
              </button>
            </div>
            <div class="card-b" id="bkJobList">
              <div v-if="jobsError" style="color:var(--danger)">{{ jobsError }}</div>
              <div v-if="!displayJobs.length" class="muted">{{ t('当前没有备份/压缩任务；点击「开始备份」后任务会显示在这里，刷新页面也不会丢失。', 'No backup/compression jobs yet. Jobs appear here after you start a backup and survive a page refresh.') }}</div>
              <div v-for="j in displayJobs" :key="j.id" class="bk-job" :data-job-id="j.id" :data-job-state="j.state">
                <div class="bk-job-head">
                  <span class="badge" :class="j.kind === 'compress' ? 'n' : 'y'">{{ jobKindLabel(j.kind) }}</span>
                  <b>{{ j.connection || j.schema || j.job_id || j.id }}</b>
                  <span v-if="j.schema" class="muted">{{ j.schema }}</span>
                  <span class="badge" :class="jobStateClass(j.state)">{{ jobStateLabel(j.state) }}</span>
                  <span class="spacer"></span>
                  <span class="muted mono" style="font-size:11px">{{ t('开始', 'Started') }} {{ fmtJobTime(j.started_at_ms) }}<template v-if="j.elapsed_ms"> · {{ (j.elapsed_ms / 1000).toFixed(1) }}s</template></span>
                  <template v-if="j.state === 'running' || j.state === 'paused'">
                    <button class="btn ghost" :disabled="!!jobActionBusy[j.id + ':pause'] || j.state !== 'running'" @click="actOnJob(j, 'pause')">{{ t('暂停', 'Pause') }}</button>
                    <button class="btn ghost" :disabled="!!jobActionBusy[j.id + ':resume'] || j.state !== 'paused'" @click="actOnJob(j, 'resume')">{{ t('继续', 'Resume') }}</button>
                    <button class="btn ghost" :disabled="!!jobActionBusy[j.id + ':stop']" @click="actOnJob(j, 'stop')">{{ t('停止', 'Stop') }}</button>
                  </template>
                  <button
                    class="btn ghost bk-job-delete"
                    :disabled="!isJobTerminal(j) || !!jobActionBusy[j.id + ':delete']"
                    :title="isJobTerminal(j) ? t('删除任务记录（可选择是否同时删除备份文件，默认保留）', 'Delete the job record (optionally delete generated backup files; kept by default)') : t('运行中或已暂停的任务不能删除，请先停止任务。', 'Running or paused jobs cannot be deleted. Stop the job first.')"
                    @click="openJobDelete(j)"
                  >
                    <svg class="ic"><use href="#i-tr"/></svg>{{ t('删除', 'Delete') }}
                  </button>
                </div>
                <div class="bk-progress" :class="{ indet: jobPercent(j) < 0 && j.state === 'running' }">
                  <div class="bk-progress-bar" :style="jobPercent(j) >= 0 ? { width: jobPercent(j) + '%' } : {}"></div>
                </div>
                <div class="bk-job-meta muted">
                  <span data-no-i18n>{{ jobProgressText(j) }}</span>
                  <span v-if="j.error" style="color:var(--danger)" data-no-i18n> · {{ translateJobMessage(j.error) }}</span>
                </div>
                <div v-if="j.state === 'done' && j.result && (j.result.items || []).length" class="bk-job-files">
                  <template v-for="(it, idx) in j.result.items" :key="idx">
                    <span class="mono" style="font-size:11.5px">{{ it.file }} · {{ fmtSize(it.bytes || 0) }}</span>
                    <button v-if="it.rel" class="btn ghost" @click="downloadResultItem(it)">{{ t('下载', 'Download') }}</button>
                    <button v-if="isCompressible(it)" class="btn ghost" @click="compressItem(it)">{{ t('压缩 ZIP', 'Compress ZIP') }}</button>
                  </template>
                </div>
              </div>
            </div>
          </div>

          <JobPanel ref="restoreJobsRef" kind="restore" title="还原任务记录" @finished="onRestoreJobFinished" />

          <div class="card bk-uploads" id="bkUploads">
            <div class="card-h bk-recent-head">
              <svg class="ic"><use href="#i-hist"/></svg>
              <span class="bk-ttl">{{ t('已上传文件', 'Uploaded files') }}</span>
              <span class="muted" id="bkUploadsSub">{{ uploads.length ? (uploads.length + t(' 个文件', ' files') + ' · ' + t('上传后选择文件还原', 'choose a file to restore')) : t('上传后在此选择还原', 'Choose a file here to restore') }}</span>
              <span class="spacer"></span>
              <button class="btn ghost" id="bkUploadsAdd" :disabled="backupBusy || uploadBusy" @click="openRestoreUpload">
                <svg class="ic"><use href="#i-plus"/></svg>{{ uploadBusy ? t('上传中…', 'Uploading…') : t('上传备份文件', 'Upload backup file') }}
              </button>
              <button class="btn ghost" id="bkUploadsRefresh" :disabled="uploadsLoading" :title="t('刷新已上传文件', 'Refresh uploaded files')" @click="loadUploads()">
                <svg class="ic"><use href="#i-refresh"/></svg>{{ uploadsLoading ? t('刷新中…', 'Refreshing…') : t('刷新', 'Refresh') }}
              </button>
            </div>
            <div class="card-b" style="overflow-x:auto" id="bkUploadsBody">
              <div v-if="uploadsLoading && !uploadsLoaded" class="muted">{{ t('加载中…', 'Loading…') }}</div>
              <span v-else-if="uploadsError" style="color:var(--danger)">{{ uploadsError }}</span>
              <div v-else-if="!uploads.length" id="bkUploadsEmpty" style="display:flex;align-items:center;gap:10px;flex-wrap:wrap">
                <span class="muted">{{ t('请先上传备份文件到服务器，再选择还原（支持 .sql / .uvbak / .nb3；上传只保存，不会自动开始还原）', 'Upload a backup file to the server first, then choose it to restore (.sql / .uvbak / .nb3 supported; uploading only saves the file and does not start a restore)') }}</span>
                <button class="btn ghost" id="bkUploadsEmptyAdd" :disabled="backupBusy || uploadBusy" @click="openRestoreUpload">
                  <svg class="ic"><use href="#i-plus"/></svg>{{ uploadBusy ? t('上传中…', 'Uploading…') : t('上传备份文件', 'Upload backup file') }}
                </button>
              </div>
              <table v-else class="mini">
                <thead>
                  <tr>
                    <th>{{ t('文件', 'File') }}</th><th>{{ t('格式', 'Format') }}</th><th>{{ t('大小', 'Size') }}</th><th>{{ t('上传时间', 'Uploaded at') }}</th><th>{{ t('状态', 'Status') }}</th>
                    <th style="text-align:right">{{ t('操作', 'Actions') }}</th>
                  </tr>
                </thead>
                <tbody>
                  <tr v-for="up in uploads" :key="up.id" class="bk-upload-row" :data-upload-id="up.id">
                    <td class="mono">
                      <div>{{ up.name }}</div>
                      <div class="muted bk-file-meta">{{ up.id }}</div>
                    </td>
                    <td><span class="badge" :class="uploadIsUvb(up) ? 'y' : 'n'">{{ uploadFmtLabel(up) }}</span></td>
                    <td class="mono">{{ fmtSize(up.size) }}</td>
                    <td class="mono dim">{{ fmtUploadTime(up) }}</td>
                    <td>
                      <span v-if="up.in_use" class="badge y">{{ t('还原中', 'Restoring') }}</span>
                      <span v-else class="badge g">{{ t('已上传', 'Uploaded') }}</span>
                    </td>
                    <td style="text-align:right;white-space:nowrap">
                      <button class="btn ghost bk-up-restore" :disabled="!sqlConns.length" @click="openUploadRestore(up)">{{ t('还原', 'Restore') }}</button>
                      <button class="btn ghost bk-up-download" :disabled="isDownloading('up:' + up.id)" @click="downloadUpload(up)">{{ t('查看/下载', 'View / Download') }}</button>
                      <button class="btn ghost bk-up-delete" @click="openUploadDelete(up)">{{ t('删除', 'Delete') }}</button>
                    </td>
                  </tr>
                </tbody>
              </table>
            </div>
          </div>

          <div class="card bk-recent">
            <div class="card-h bk-recent-head">
              <svg class="ic"><use href="#i-hist"/></svg>
              <span class="bk-ttl">最近备份</span>
              <span class="muted" id="bkRecentSub">{{ recentSub }}</span>
              <input class="inp" v-model="listFilter" id="bkRecentFilter" placeholder="按文件名筛选…" aria-label="按文件名筛选备份" style="max-width:180px;height:26px;font-size:11.5px">
              <span class="spacer"></span>
              <button class="btn ghost" id="bkRefresh" :disabled="listLoading" title="刷新备份列表" @click="loadList()">
                <svg class="ic"><use href="#i-refresh"/></svg>{{ listLoading ? '刷新中…' : '刷新' }}
              </button>
              <span class="muted mono" id="bkListDir" style="display:none">{{ backupDir }}</span>
            </div>
            <div class="card-b" style="overflow-x:auto" id="bkRecent">
              <div v-if="listLoading && !listLoaded" class="muted">加载中…</div>
              <span v-else-if="listError" style="color:var(--danger)">{{ listError }}</span>
              <span v-else-if="!recentItems.length && listFilter" class="muted">没有匹配该筛选条件的备份文件</span>
              <span v-else-if="!recentItems.length" class="muted">当前连接还没有服务器端备份；点击「开始备份」后文件会保存在服务器上。</span>
              <table v-else class="mini">
                <thead>
                  <tr>
                    <th>文件</th><th>格式</th><th>类型</th><th>大小</th><th>时间</th><th>状态</th>
                    <th style="text-align:right">操作</th>
                  </tr>
                </thead>
                <tbody>
                  <tr v-for="it in recentItems" :key="it.rel || it.name" :class="{ 'bk-hit': highlightRel && (it.name === highlightRel || it.rel === highlightRel) }" :style="highlightRel && (it.name === highlightRel || it.rel === highlightRel) ? { background: 'var(--accent-soft)' } : null">
                    <td class="mono" :title="it.abs || it.rel">
                      <div>{{ it.name }}</div>
                      <div class="muted bk-file-meta">{{ recentEngine(it) }} · {{ recentSchema(it) }}</div>
                      <div v-if="compressJobForItem(it)" class="muted bk-file-meta">
                        正在压缩中{{ jobPercent(compressJobForItem(it)) >= 0 ? ' ' + jobPercent(compressJobForItem(it)) + '%' : '' }}
                        · {{ fmtSize(jobProgress(compressJobForItem(it)).processed_bytes || 0) }}
                      </div>
                    </td>
                    <td><span class="badge" :class="it.format === 'uvb' ? 'y' : 'n'">{{ fmtLabel(it.format) }}</span></td>
                    <td>全量</td>
                    <td class="mono">{{ fmtSize(it.size) }}</td>
                    <td class="mono dim">{{ it.mtime }}</td>
                    <td><span class="badge g">成功</span></td>
                    <td style="text-align:right;white-space:nowrap">
                      <button class="btn ghost" @click="openRestore(it)">还原</button>
                      <button
                        v-if="it.format !== 'dir'"
                        class="btn ghost"
                        :disabled="isDownloading('list:' + (it.rel || it.name))"
                        @click="downloadListEntry(it)"
                      >下载</button>
                      <button
                        v-if="isCompressible(it)"
                        class="btn ghost"
                        :disabled="!!compressJobForItem(it)"
                        @click="compressItem(it)"
                      >{{ compressJobForItem(it) ? '正在压缩中…' : '压缩 ZIP' }}</button>
                      <button class="btn ghost" @click="openDelete(it)">删除</button>
                    </td>
                  </tr>
                </tbody>
              </table>
            </div>
          </div>
        </template>
      </div>
    </div>

    <input
      id="bkFilePicker"
      ref="filePicker"
      type="file"
      accept=".sql,.uvbak,.nb3,text/plain"
      style="display:none"
      @change="onFilePicked"
      @cancel="onFilePickCancel"
    >

    <Teleport to="body">
      <!-- 还原备份弹窗 -->
      <div v-if="restore.open" class="modal-backdrop" style="z-index:280" @click.self="closeRestore">
        <div class="modal" style="width:720px" role="dialog" aria-modal="true">
          <div class="modal-h">
            <span class="cf-ico"><svg class="ic"><use href="#i-refresh"/></svg></span>
            <span>还原备份 · {{ restore.item && restore.item.name }}</span>
            <span class="spacer"></span>
            <button class="icon-btn" title="关闭" :disabled="restore.busy" @click="closeRestore">
              <svg class="ic"><use href="#i-x"/></svg>
            </button>
          </div>
          <div class="modal-b" id="brBody" style="max-height:74vh;overflow:auto">
            <div class="cf-target" style="margin-bottom:8px">
              {{ restore.item && restore.item.name }} · {{ fmtLabel(restore.item && restore.item.format) }} ·
              {{ fmtSize(restore.item && restore.item.size) }} · {{ restore.item && restore.item.mtime }}
            </div>
            <div class="bk-form bk-modal-form" style="grid-template-columns:repeat(2,minmax(0,1fr))">
              <label class="field">{{ t('目标连接', 'Target connection') }}
                <select class="inp" id="brConn" v-model="restore.targetConnId" :disabled="restore.busy">
                  <option v-for="x in conns" :key="x.id" :value="x.id">{{ x.name }}</option>
                </select>
              </label>
              <label class="field">{{ t('目标库 / 模式', 'Target schema / database') }}
                <input class="inp" id="brSchema" v-model="restore.targetSchema" :disabled="restore.busy">
              </label>
            </div>
            <div style="display:flex;gap:12px;flex-wrap:wrap;margin:8px 0">
              <label class="sw"><input type="checkbox" id="brDry" v-model="restore.dryRun" :disabled="restore.busy">仅校验（dry-run）</label>
              <label class="sw"><input type="checkbox" id="brOver" v-model="restore.overwrite" :disabled="restore.busy">覆盖同名对象</label>
            </div>
            <div id="brMsg" class="mono" style="font-size:12px;margin-top:8px">
              <span v-if="restore.running" class="muted">正在提交还原任务 {{ restore.item && restore.item.name }} …</span>
              <span v-else-if="restore.submitted" style="color:var(--accent)">已提交还原任务：{{ restore.submitted }}（后台执行中，进度与记录见页面「还原任务记录」，刷新页面不会丢失）</span>
              <template v-else-if="restore.result">
                <span :style="{ color: restore.result.ok ? 'var(--accent)' : 'var(--danger)' }">
                  {{ restore.result.ok ? (restore.result.dry ? '校验通过（未写入）' : '还原完成') : '还原失败' }}
                </span>
                <span class="mono" style="margin-left:6px"> {{ restore.result.summary.join(' ') }}</span>
                <div
                  v-for="(line, idx) in restore.result.errors"
                  :key="idx"
                  style="color:var(--danger);font-size:11.5px;word-break:break-word;margin-top:3px"
                >{{ line }}</div>
              </template>
              <span v-else-if="restore.error" style="color:var(--danger)">{{ restore.error }}</span>
            </div>
          </div>
          <div class="modal-f">
            <span class="muted" style="font-size:11.5px">
              .uvbak / 目录 / .sql 通过 POST /api/jobs/start 提交持久化还原任务；native 走 /api/backup/native
            </span>
            <span class="spacer"></span>
            <button class="btn ghost" id="brCancel" :disabled="restore.busy" @click="closeRestore">取消</button>
            <button class="btn run" id="brGo" :disabled="restore.busy" @click="startRestore">
              <svg class="ic"><use href="#i-play"/></svg>{{ restore.busy ? '还原中…' : '开始还原' }}
            </button>
          </div>
        </div>
      </div>

      <!-- 删除确认弹窗 -->
      <div v-if="del.open" class="modal-backdrop" style="z-index:280" @click.self="closeDelete">
        <div class="modal" style="width:460px" role="dialog" aria-modal="true">
          <div class="modal-h">
            <span class="cf-ico"><svg class="ic"><use href="#i-tr"/></svg></span>
            <span>删除备份</span>
            <span class="spacer"></span>
            <button class="icon-btn" title="关闭" :disabled="del.busy" @click="closeDelete">
              <svg class="ic"><use href="#i-x"/></svg>
            </button>
          </div>
          <div class="modal-b">
            <div>确认删除服务器上的备份 <b class="mono">{{ del.item && del.item.name }}</b>？</div>
            <div class="muted" style="margin-top:8px;font-size:12px">删除后不可恢复。</div>
            <div id="bdMsg" class="mono" style="font-size:12px;margin-top:8px">
              <span v-if="del.error" style="color:var(--danger)">{{ del.error }}</span>
            </div>
          </div>
          <div class="modal-f">
            <span class="spacer"></span>
            <button class="btn ghost" id="bdCancel" :disabled="del.busy" @click="closeDelete">取消</button>
            <button class="btn run" id="bdGo" :disabled="del.busy" @click="confirmDelete">
              <svg class="ic"><use href="#i-tr"/></svg>{{ del.busy ? '删除中…' : '确认删除' }}
            </button>
          </div>
        </div>
      </div>

      <!-- 散件格式提示 -->
      <div v-if="formatNotice.open" class="modal-backdrop" style="z-index:280" @click.self="closeFormatNotice">
        <div class="modal" style="width:560px" role="dialog" aria-modal="true">
          <div class="modal-h">
            <span class="cf-ico"><svg class="ic"><use href="#i-x"/></svg></span>
            <span>散件备份格式</span>
            <span class="spacer"></span>
            <button class="icon-btn" title="关闭" @click="closeFormatNotice">
              <svg class="ic"><use href="#i-x"/></svg>
            </button>
          </div>
          <div class="modal-b">
            <div class="muted" style="line-height:1.7">
              当前「上传备份文件」支持 <b>.sql / .uvbak / .nb3</b> 备份文件。<br>
              上传的文件是 <span class="mono">.{{ formatNotice.ext }}</span>，请转换为受支持的格式后再上传。
            </div>
          </div>
          <div class="modal-f">
            <span class="spacer"></span>
            <button class="btn run" id="rsOk" @click="closeFormatNotice">知道了</button>
          </div>
        </div>
      </div>

      <!-- 还原已上传文件弹窗 -->
      <div v-if="upRestore.open" class="modal-backdrop" style="z-index:280" @click.self="closeUploadRestore">
        <div class="modal" style="width:680px" role="dialog" aria-modal="true">
          <div class="modal-h">
            <span class="cf-ico"><svg class="ic"><use href="#i-refresh"/></svg></span>
            <span>{{ t('还原已上传文件', 'Restore uploaded file') }}</span>
            <span class="spacer"></span>
            <button class="icon-btn" :title="t('关闭', 'Close')" :disabled="upRestore.busy" @click="closeUploadRestore">
              <svg class="ic"><use href="#i-x"/></svg>
            </button>
          </div>
          <div class="modal-b" style="max-height:74vh;overflow:auto">
            <div class="cf-target" style="margin-bottom:8px">
              {{ upRestore.item && upRestore.item.name }} · {{ fmtSize(upRestore.item && upRestore.item.size) }} · {{ t('服务器端已上传文件', 'server-side uploaded file') }} · {{ uploadFmtLabel(upRestore.item) }}
            </div>
            <div class="bk-form bk-modal-form" style="grid-template-columns:repeat(2,minmax(0,1fr));margin-bottom:8px">
              <label class="field">{{ t('目标连接', 'Target connection') }}
                <select class="inp" id="bkUpRsConn" v-model="upRestore.targetConnId" :disabled="upRestore.busy" @change="onUploadRestoreConnChange">
                  <option v-for="x in sqlConns" :key="x.id" :value="x.id">{{ x.name }} · {{ x.db }}</option>
                </select>
              </label>
              <label class="field">{{ t('目标库 / 模式', 'Target schema / database') }}
                <input class="inp" id="bkUpRsSchema" v-model="upRestore.targetSchema" :disabled="upRestore.busy">
              </label>
            </div>
            <div style="display:flex;gap:12px;flex-wrap:wrap;margin:0 0 8px">
              <label class="sw"><input type="checkbox" id="bkUpRsOver" v-model="upRestore.overwrite" :disabled="upRestore.busy">{{ t('覆盖已存在对象', 'Overwrite existing objects') }}</label>
              <label class="sw"><input type="checkbox" id="bkUpRsDry" v-model="upRestore.dryRun" :disabled="upRestore.busy">{{ t('仅校验不写入（dry-run）', 'Validate only (dry-run)') }}</label>
            </div>
            <label class="sw" style="display:flex;align-items:flex-start;gap:8px;padding:10px 12px;margin:0 0 10px;border:1px solid var(--danger);border-radius:8px;background:rgba(220,38,38,.06);color:var(--fg);line-height:1.6">
              <input type="checkbox" id="bkUpRsRisk" v-model="upRestore.agreeRisk" :disabled="upRestore.busy" style="margin-top:3px">
              <span>{{ t('我已了解风险：还原会向目标库写入并可能覆盖/删除现有对象与数据，请确认已做好备份', 'I understand the risk: restore writes to the target database and may overwrite or delete existing objects and data; ensure you have a backup') }}</span>
            </label>
            <div class="du-sec-t">{{ t('命令预览', 'Command preview') }}</div>
            <pre class="bk-cmd mono">{{ uploadRestoreCmdPreview }}</pre>
            <div id="bkUpRsMsg" class="mono" style="font-size:12px;margin-top:10px">
              <span v-if="upRestore.error" style="color:var(--danger)">{{ upRestore.error }}</span>
              <template v-else>
                <span class="muted">{{ t('服务器将直接读取已上传文件执行持久化还原任务（后台执行，可暂停/停止，刷新不丢）。', 'The server reads the uploaded file directly and runs a persistent restore job in the background (pausable/stoppable, survives refresh).') }}</span>
                <div v-if="!upRestore.agreeRisk" class="muted" style="margin-top:4px">{{ t('请先勾选确认风险', 'Please confirm the risk first') }}</div>
              </template>
            </div>
          </div>
          <div class="modal-f">
            <span class="muted" style="font-size:11.5px">{{ t('通过 POST /api/jobs/start 提交：kind=restore、subtype=', 'Submitted via POST /api/jobs/start: kind=restore, subtype=') }}{{ uploadIsUvb(upRestore.item) ? 'uvb' : 'sql' }}{{ t('、upload_id', ', upload_id') }}</span>
            <span class="spacer"></span>
            <button class="btn ghost" id="bkUpRsCancel" :disabled="upRestore.busy" @click="closeUploadRestore">{{ t('取消', 'Cancel') }}</button>
            <button class="btn run" id="bkUpRsGo" :disabled="upRestore.busy || !upRestore.agreeRisk" @click="submitUploadRestore">
              <svg class="ic"><use href="#i-play"/></svg>{{ upRestore.busy ? t('提交中…', 'Submitting…') : t('开始还原', 'Start restore') }}
            </button>
          </div>
        </div>
      </div>

      <!-- 删除备份/压缩任务确认 -->
      <div v-if="jobDel.open" class="modal-backdrop" id="bkJobDelModal" style="z-index:280" @click.self="closeJobDelete">
        <div class="modal" style="width:480px" role="dialog" aria-modal="true">
          <div class="modal-h">
            <span class="cf-ico danger"><svg class="ic"><use href="#i-tr"/></svg></span>
            <span>{{ t('删除任务记录', 'Delete job record') }}</span>
            <span class="spacer"></span>
            <button class="icon-btn" :title="t('关闭', 'Close')" :disabled="jobDel.busy" @click="closeJobDelete">
              <svg class="ic"><use href="#i-x"/></svg>
            </button>
          </div>
          <div class="modal-b" style="gap:10px">
            <div>
              {{ t('确认删除该任务记录？', 'Delete this job record?') }}
              <b class="mono">{{ (jobDel.item && (jobDel.item.connection || jobDel.item.job_id || jobDel.item.id)) || '' }}</b>
            </div>
            <div v-if="jobDel.item && jobDel.item.state === 'done' && jobDel.item.result && (jobDel.item.result.items || []).length" class="muted" style="font-size:12px">
              <div>{{ t('该任务生成的备份文件：', 'Backup files generated by this job:') }}</div>
              <div v-for="(it, idx) in jobDel.item.result.items" :key="idx" class="mono">{{ it.file }}</div>
            </div>
            <label class="sw" style="display:flex;align-items:center;gap:8px;cursor:pointer">
              <input type="checkbox" id="bkJobDelFile" v-model="jobDel.deleteFile" :disabled="jobDel.busy">
              <span>{{ t('同时删除任务生成的备份/产物文件', 'Also delete generated backup/artifact files') }}</span>
            </label>
            <div class="muted" style="font-size:12px;line-height:1.6">
              <template v-if="jobDel.deleteFile">
                {{ t('将删除任务记录并删除其生成的产物文件（压缩包/备份文件）；不会删除原始源文件。', 'The job record and its generated artifact files (zip/backup) will be deleted; the original source file is kept.') }}
              </template>
              <template v-else>
                {{ t('仅删除任务记录，服务器上的备份文件会保留，可继续在「最近备份」中查看、下载或还原。', 'Only the job record is deleted; generated backup files on the server are kept for download or restore.') }}
              </template>
            </div>
            <div id="bkJobDelMsg" class="mono" style="font-size:12px;min-height:16px">
              <span v-if="jobDel.error" style="color:var(--danger)">{{ jobDel.error }}</span>
            </div>
          </div>
          <div class="modal-f">
            <span class="spacer"></span>
            <button class="btn ghost" id="bkJobDelCancel" :disabled="jobDel.busy" @click="closeJobDelete">{{ t('取消', 'Cancel') }}</button>
            <button class="btn run" id="bkJobDelGo" :disabled="jobDel.busy" @click="confirmJobDelete">
              <svg class="ic"><use href="#i-tr"/></svg>{{ jobDel.busy ? t('删除中…', 'Deleting…') : t('确认删除', 'Confirm delete') }}
            </button>
          </div>
        </div>
      </div>

      <!-- 删除已上传文件确认 -->
      <div v-if="upDel.open" class="modal-backdrop" style="z-index:280" @click.self="closeUploadDelete">
        <div class="modal" style="width:460px" role="dialog" aria-modal="true">
          <div class="modal-h">
            <span class="cf-ico"><svg class="ic"><use href="#i-tr"/></svg></span>
            <span>{{ t('删除已上传文件', 'Delete uploaded file') }}</span>
            <span class="spacer"></span>
            <button class="icon-btn" :title="t('关闭', 'Close')" :disabled="upDel.busy" @click="closeUploadDelete">
              <svg class="ic"><use href="#i-x"/></svg>
            </button>
          </div>
          <div class="modal-b">
            <div>{{ t('确认删除服务器上的已上传文件', 'Delete the uploaded file on the server') }} <b class="mono">{{ upDel.item && upDel.item.name }}</b>？</div>
            <div class="muted" style="margin-top:8px;font-size:12px">{{ t('删除后不可恢复；历史还原任务记录仍会保留。', 'This cannot be undone; restore job history is kept.') }}</div>
            <div id="bkUpDelMsg" class="mono" style="font-size:12px;margin-top:8px">
              <span v-if="upDel.error" style="color:var(--danger)">{{ upDel.error }}</span>
            </div>
          </div>
          <div class="modal-f">
            <span class="spacer"></span>
            <button class="btn ghost" id="bkUpDelCancel" :disabled="upDel.busy" @click="closeUploadDelete">{{ t('取消', 'Cancel') }}</button>
            <button class="btn run" id="bkUpDelGo" :disabled="upDel.busy" @click="confirmUploadDelete">
              <svg class="ic"><use href="#i-tr"/></svg>{{ upDel.busy ? t('删除中…', 'Deleting…') : t('确认删除', 'Confirm delete') }}
            </button>
          </div>
        </div>
      </div>
    </Teleport>
  </div>
</template>

<style scoped>
#bkWrap .card-h .bk-conn select {
  width: 196px;
  margin: 0;
}
.bk-recent-head {
  gap: 6px;
}
.bk-recent-head .muted {
  overflow: hidden;
  text-overflow: ellipsis;
  min-width: 0;
}
.bk-modal-form {
  align-items: end;
}
.bk-file-meta {
  font-size: 10.5px;
  font-weight: 400;
  margin-top: 2px;
}
.bk-job {
  border-top: 1px solid var(--border);
  padding: 10px 0;
}
.bk-job:first-child {
  border-top: none;
}
.bk-job-head {
  display: flex;
  align-items: center;
  gap: 8px;
  flex-wrap: wrap;
}
.bk-job-meta {
  font-size: 12px;
  margin-top: 4px;
  word-break: break-word;
}
.bk-job-delete .ic { width: 13px; height: 13px; margin-right: 3px; }
.bk-job-files {
  display: flex;
  gap: 8px;
  flex-wrap: wrap;
  align-items: center;
  margin-top: 6px;
}
.bk-progress {
  height: 8px;
  background: var(--border);
  border-radius: 999px;
  overflow: hidden;
  margin-top: 6px;
  position: relative;
}
.bk-progress-bar {
  height: 100%;
  background: var(--accent);
  border-radius: 999px;
  transition: width .25s ease;
}
.bk-progress.indet .bk-progress-bar {
  position: absolute;
  width: 35%;
  animation: bkIndet 1.2s linear infinite;
}
@keyframes bkIndet {
  0% { left: -35%; }
  100% { left: 100%; }
}
.bk-result-detail {
  color: var(--danger);
  font-size: 11.5px;
  word-break: break-word;
  margin-top: 3px;
}
.btn:disabled {
  opacity: .5;
  cursor: not-allowed;
}
#bkTableList input[type="checkbox"] {
  accent-color: var(--accent);
}
@media (max-width: 820px) {
  #bkWrap .card-h {
    white-space: normal;
    flex-wrap: wrap;
    row-gap: 6px;
    height: auto;
  }
  #bkWrap .card-h .bk-conn {
    flex-wrap: wrap;
    white-space: normal;
    max-width: 100%;
  }
  #bkWrap .card-h .bk-conn select {
    width: 100%;
    max-width: 100%;
  }
  .bk-form {
    grid-template-columns: 1fr;
  }
  .bk-form .bk-span2 {
    grid-column: auto;
  }
  .bk-actions .btn {
    flex: 1 1 auto;
    justify-content: center;
  }
  .bk-pathrow {
    flex-wrap: wrap;
  }
  .bk-modal-form {
    grid-template-columns: 1fr !important;
  }
}
</style>
