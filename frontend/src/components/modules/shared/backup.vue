<script setup>
import { computed, reactive, ref, watch, onMounted, onBeforeUnmount } from 'vue'
import { fmtSize } from '../../../api'
import { S, ensureOpen, toast } from '../../../store'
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
  fetchTables, fetchMongoCollections
} from './backup/backupApi'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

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
  toast('已保存 ' + c.name + ' 的工具路径配置')
  updateToolBadges()
}

function resetTools() {
  const c = curConn.value
  if (!c) return
  const all = loadToolCfg()
  delete all[c.id]
  saveToolCfg(all)
  applyToolConfig()
  toast('已恢复默认工具路径')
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

const recentItems = computed(() => {
  const c = curConn.value
  if (!c) return []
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
  const uvb = 'uvcat backup write --format uvb --connection ' + c.name + ' --out ' + uvbPath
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
    if (!j || j.ok === false) throw new Error(apiErr(j, 'UVB 备份失败'))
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

async function startBackup() {
  if (backupBusy.value) return
  const c = curConn.value
  if (!c) { toast('没有可用的连接', 'i-x'); return }
  const schema = String(schemaInput.value || '').trim()
  const selected = Object.keys(selectedTables).filter(k => selectedTables[k])
  if (!schema) { toast('请填写库 / 模式名', 'i-x'); return }
  if (scope.value === 'tables' && fmt.value !== 'uvb' && !tablesLoaded.value) {
    toast('表列表还没加载完', 'i-x')
    return
  }
  if (scope.value === 'tables' && !selected.length) {
    toast('请至少勾选一张表', 'i-x')
    return
  }
  if (!backupDir.value) {
    toast('正在获取服务端备份目录，请稍候重试', 'i-x')
    loadList()
    return
  }
  if (parseMaxRows() > 0) {
    const msg = '当前后端 UVB / 原生备份接口不支持 max_rows_per_table；请将每表最大行数设为 0，或使用「导出 SQL（流式）」（该接口接收 max_rows_per_table，实际截断以服务端返回为准）。'
    result.value = { mode: 'backup', status: 'err', text: msg }
    toast(msg, 'i-x')
    return
  }
  backupBusy.value = true
  result.value = {
    mode: 'backup',
    status: 'progress',
    text: '正在执行备份 → 服务器 ' + backupDir.value + '（不自动下载）…'
  }
  try {
    const cidv = await ensureOpen(c)
    if (!alive) return
    const first = fmt.value === 'native' ? 'native' : 'uvb'
    const selectedArg = selected.slice()
    const results = []
    if (fmt.value === 'both') {
      results.push(await backupOne(first, c, cidv, schema, scope.value, selectedArg))
      if (!alive) return
      result.value = {
        mode: 'backup',
        status: 'progress',
        text: 'UVB 完成，正在执行原生备份 → 服务器 ' + backupDir.value + '（不自动下载）…'
      }
      results.push(await backupOne('native', c, cidv, schema, scope.value, selectedArg))
    } else {
      results.push(await backupOne(first, c, cidv, schema, scope.value, selectedArg))
    }
    if (!alive) return
    result.value = { mode: 'backup', status: 'ok', items: results }
    toast('备份完成：' + results.map(r => r.file).join(' / '))
    await loadList()
  } catch (e) {
    if (!alive) return
    result.value = { mode: 'backup', status: 'err', text: errText(e) }
    toast('备份失败：' + errText(e), 'i-x')
  } finally {
    if (alive) backupBusy.value = false
  }
}

async function runSqlStream() {
  if (streamBusy.value || backupBusy.value) return
  const c = curConn.value
  if (!c) { toast('没有可用的连接', 'i-x'); return }
  const schema = String(schemaInput.value || '').trim()
  if (!schema) { toast('请填写库 / 模式名', 'i-x'); return }
  if (scope.value === 'tables') {
    const msg = '流式 SQL 导出不支持按选定表筛选（/api/backup/sql_stream 仅支持整库）；请使用 UVB 或原生备份。'
    result.value = { mode: 'stream', status: 'err', text: msg }
    toast(msg, 'i-x')
    return
  }
  if (backupDir.value === '' && listLoading.value) {
    /* 不影响导出 */
  }
  const mx = parseMaxRows()
  streamBusy.value = true
  result.value = { mode: 'stream', status: 'progress', text: '正在流式导出 SQL → 浏览器下载（服务端不落盘）…' }
  const t0 = Date.now()
  try {
    const cidv = await ensureOpen(c)
    if (!alive) return
    const res = await sqlStreamFetch({
      connection_id: cidv,
      schema,
      include_schema: true,
      include_data: scope.value !== 'structure',
      max_rows_per_table: mx > 0 ? mx : 0
    })
    const ct = (res.headers.get('content-type') || '').toLowerCase()
    if (!res.ok || ct.includes('application/json')) {
      const t = await res.text()
      let j = null
      try { j = JSON.parse(t) } catch (e) {}
      throw new Error((j && (j.error || j.stderr)) || t || ('HTTP ' + res.status))
    }
    const tables = parseInt(res.headers.get('X-Uvcat-Tables') || '0', 10) || 0
    const rows = parseInt(res.headers.get('X-Uvcat-Rows') || '0', 10) || 0
    const rawBytes = parseInt(res.headers.get('X-Uvcat-Bytes') || '0', 10) || 0
    const blob = await res.blob()
    if (!alive) return
    const bytes = rawBytes || blob.size || 0
    const name = 'backup_' + safe(c.name) + '_' + safe(schema) + '_' + stamp() + '.sql'
    triggerBlobDownload(name, blob)
    result.value = {
      mode: 'stream',
      status: 'ok',
      stream: { name, tables, rows, bytes, elapsed: Date.now() - t0, maxRows: mx }
    }
    toast('流式导出完成：' + name)
  } catch (e) {
    if (!alive) return
    result.value = { mode: 'stream', status: 'err', text: errText(e) }
    toast('导出失败：' + errText(e), 'i-x')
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
    toast('目录型备份请使用还原，不支持单文件下载', 'i-x')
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
    toast('已开始下载：' + (item.name || item.rel))
  } catch (e) {
    if (alive) toast('下载失败：' + errText(e), 'i-x')
  } finally {
    if (alive) downloading.value = downloading.value.filter(k => k !== key)
  }
}

function downloadListEntry(it) {
  return downloadEntry(it, 'list:' + (it.rel || it.name))
}

function downloadResultItem(r) {
  return downloadEntry({ rel: r.file, name: r.file }, 'res:' + r.file)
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
  restore.error = ''
  restore.open = true
}

function closeRestore() {
  if (restore.busy) return
  restore.open = false
  restore.result = null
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
  restore.error = ''
  try {
    const cidv = await ensureOpen(target)
    if (!alive) return
    let j
    if (it.format === 'uvb') {
      j = await restoreUvb({
        connection_id: cidv,
        rel: it.rel || it.name,
        target_schema: schema,
        dry_run: dry,
        overwrite: over
      })
    } else if (it.format === 'dir') {
      j = await restoreDir({
        connection_id: cidv,
        dir: it.abs || it.path,
        target_schema: schema,
        overwrite: over,
        dry_run: dry
      })
    } else if (it.format === 'sql') {
      j = await importSql({
        connection_id: cidv,
        file: it.abs || it.path,
        dry_run: dry
      })
    } else {
      const nbody = {
        connection_id: cidv,
        schema,
        restore_from: it.abs || it.path,
        format: nativeRestoreFmt(it.name)
      }
      const tcfg = loadToolCfg()[target.id] || {}
      if (tcfg.rpath) nbody.restore_tool = tcfg.rpath
      j = await writeNative(nbody)
    }
    if (!alive) return
    const res = normalizeRestoreResult(j, dry)
    restore.result = res
    restore.running = false
    if (res.ok) {
      toast(dry ? '校验通过：' + it.name : '还原完成：' + it.name)
    } else {
      toast('还原失败：' + (res.errors[0] || it.name), 'i-x')
    }
  } catch (e) {
    if (!alive) return
    restore.running = false
    restore.error = '还原失败：' + errText(e)
    toast('还原失败：' + errText(e), 'i-x')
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
    toast('已删除备份：' + it.name, 'i-x')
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

/* ---------- 上传还原 SQL ---------- */
const filePicker = ref(null)
const formatNotice = reactive({ open: false, ext: '', kind: 'other' })
const upload = reactive({
  open: false,
  fileName: '',
  fileSize: 0,
  lineCount: 0,
  sqlText: '',
  preview: '',
  targetConnId: '',
  targetSchema: '',
  dryRun: false,
  busy: false,
  running: false,
  result: null,
  error: ''
})

const uploadCmdPreview = computed(() => {
  if (!upload.fileName) return '—'
  const c = findConn(upload.targetConnId)
  const eng = engineOf(c)
  const db = String(upload.targetSchema || '').trim() || (c && defaultSchema(c, S.treeCurDb)) || ''
  const base = (c ? c.name : '') + '/' + db
  const dry = upload.dryRun ? ' --dry-run' : ''
  if (eng === 'mysql' || eng === 'mariadb') {
    return 'mysql ' + db + ' < ' + upload.fileName + ' --target ' + base + ' --overwrite' + dry
  }
  if (eng === 'postgres' || eng === 'postgresql') {
    return 'psql ' + db + ' < ' + upload.fileName + ' --target ' + base + ' --overwrite' + dry
  }
  if (eng === 'sqlserver' || eng === 'mssql') {
    return 'tsql -d ' + db + ' < ' + upload.fileName + ' --target ' + base + ' --overwrite' + dry
  }
  return 'POST /api/import/sql connection_id=' + (c ? c.id : '') +
    ' schema=' + db + ' dry_run=' + (upload.dryRun ? 'true' : 'false')
})

function onUploadConnChange() {
  const c = findConn(upload.targetConnId)
  upload.targetSchema = defaultSchema(c, S.treeCurDb)
}

function openRestoreUpload() {
  if (filePicker.value) {
    filePicker.value.value = ''
    filePicker.value.click()
  }
}

function closeFormatNotice() {
  formatNotice.open = false
}

function closeUpload() {
  if (upload.busy) return
  upload.open = false
  upload.result = null
  upload.error = ''
  upload.sqlText = ''
  upload.preview = ''
}

async function onFilePicked(e) {
  const input = e && e.target
  const f = input && input.files && input.files[0]
  if (!f) return
  const ext = (f.name.split('.').pop() || '').toLowerCase()
  if (ext !== 'sql') {
    formatNotice.ext = ext || '(无扩展名)'
    formatNotice.kind = (ext === 'uvbak' || ext === 'uvb') ? 'uvb' : 'other'
    formatNotice.open = true
    if (input) input.value = ''
    return
  }
  try {
    const text = await f.text()
    if (!alive) return
    const list = sqlConns.value
    const cur = curConn.value
    const target = (cur && list.some(c => c.id === cur.id)) ? cur : (list[0] || null)
    if (!target) { toast('没有可用的 SQL 连接', 'i-x'); return }
    upload.fileName = f.name
    upload.fileSize = f.size || 0
    upload.lineCount = text.split(/\r?\n/).length
    upload.sqlText = text
    upload.preview = text.split(/\r?\n/).slice(0, 40).join('\n')
    upload.targetConnId = target.id
    upload.targetSchema = defaultSchema(target, S.treeCurDb) || target.dbname || ''
    upload.dryRun = false
    upload.busy = false
    upload.running = false
    upload.result = null
    upload.error = ''
    upload.open = true
  } catch (err) {
    if (alive) toast('读取文件失败：' + errText(err), 'i-x')
  } finally {
    if (input) input.value = ''
  }
}

function normalizeImportResult(j, dry) {
  if (!j) return { ok: false, dry, summary: [], errors: ['无响应'] }
  const ok = !!j.ok
  const summary = []
  for (const k of ['executed', 'rows', 'skipped', 'failed', 'elapsed_ms']) {
    if (j[k] !== undefined && j[k] !== null) summary.push(k + '=' + j[k])
  }
  return { ok, dry, summary, errors: errorDetailList(j) }
}

async function startUploadRestore() {
  if (upload.busy) return
  const c = findConn(upload.targetConnId)
  if (!c) { upload.error = '请选择连接'; return }
  upload.busy = true
  upload.running = true
  upload.result = null
  upload.error = ''
  try {
    const cidv = await ensureOpen(c)
    if (!alive) return
    const targetSchema = String(upload.targetSchema || '').trim()
    const prefix = (targetSchema && targetSchema !== defaultSchema(c))
      ? schemaSwitchSql(c, targetSchema)
      : ''
    const payload = {
      connection_id: cidv,
      sql: prefix + upload.sqlText,
      dry_run: !!upload.dryRun
    }
    if (targetSchema) payload.schema = targetSchema
    const j = await importSql(payload)
    if (!alive) return
    const res = normalizeImportResult(j, !!upload.dryRun)
    upload.result = res
    upload.running = false
    if (res.ok) {
      toast(upload.dryRun ? '校验通过：' + upload.fileName : '还原完成：' + upload.fileName)
    } else {
      toast('还原失败：' + (res.errors[0] || upload.fileName), 'i-x')
    }
  } catch (e) {
    if (!alive) return
    upload.running = false
    upload.error = '还原失败：' + errText(e)
    toast('还原失败：' + errText(e), 'i-x')
  } finally {
    if (alive) upload.busy = false
  }
}

/* ---------- 事件 ---------- */
function onConnSelect(e) {
  const id = e && e.target ? e.target.value : ''
  if (!id || id === selectedConnId.value) return
  selectedConnId.value = id
  resetConnView()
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
  toast(ok ? '已复制到剪贴板' : '复制失败', ok ? '' : 'i-x')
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
  if (!conns.value.length) return
  if (!selectedConnId.value) selectedConnId.value = conns.value[0].id
  applyToolConfig()
  loadTools()
  loadList()
  loadSchemas()
  if (scope.value === 'tables') loadTables()
})

onBeforeUnmount(() => {
  alive = false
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
                <button class="btn ghost" id="bkRestoreUp" :disabled="backupBusy" @click="openRestoreUpload">
                  <svg class="ic"><use href="#i-refresh"/></svg>还原备份文件（上传）…
                </button>
              </div>
              <div class="card-b">
                <div class="bk-form">
                  <label class="field bk-span2">备份格式
                    <select class="inp" id="bkFmt" :value="fmt" :disabled="backupBusy || streamBusy" @change="onFmtChange">
                      <option value="uvb">UVB（.uvbak 自有格式，跨版本可读）</option>
                      <option value="native">{{ nativeFormatOptionText }}</option>
                      <option value="both">两者都做（UVB + 原生）</option>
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
                  <label class="field" title="每表最大行数（0 = 不限制；仅传给 /api/backup/sql_stream，UVB / 原生备份接口不支持该字段）">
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
                  UVB 为自有格式（跨版本、跨平台可读，可还原到任意同类库）；原生备份用于对接服务器现有的运维工具链；两者都做时分别落盘两份。文件默认保存在服务器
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
                              {{ r.kind === 'uvb' ? 'UVB' : '原生' }}：{{ r.file }} · {{ fmtSize(r.bytes) }}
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
                          {{ fmtSize(result.stream.bytes) }} · 耗时 {{ result.stream.elapsed }} ms<template v-if="result.stream.maxRows > 0"> · 请求 max_rows_per_table={{ result.stream.maxRows }}（实际行数以服务端返回为准）</template>（已开始下载）
                        </span>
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

          <div class="card bk-recent">
            <div class="card-h bk-recent-head">
              <svg class="ic"><use href="#i-hist"/></svg>
              <span class="bk-ttl">最近备份</span>
              <span class="muted" id="bkRecentSub">{{ recentSub }}</span>
              <span class="spacer"></span>
              <button class="btn ghost" id="bkRefresh" :disabled="listLoading" title="刷新备份列表" @click="loadList()">
                <svg class="ic"><use href="#i-refresh"/></svg>{{ listLoading ? '刷新中…' : '刷新' }}
              </button>
              <span class="muted mono" id="bkListDir" style="display:none">{{ backupDir }}</span>
            </div>
            <div class="card-b" style="overflow-x:auto" id="bkRecent">
              <div v-if="listLoading && !listLoaded" class="muted">加载中…</div>
              <span v-else-if="listError" style="color:var(--danger)">{{ listError }}</span>
              <span v-else-if="!recentItems.length" class="muted">当前连接还没有服务器端备份；点击「开始备份」后文件会保存在服务器上。</span>
              <table v-else class="mini">
                <thead>
                  <tr>
                    <th>文件</th><th>格式</th><th>类型</th><th>大小</th><th>时间</th><th>状态</th>
                    <th style="text-align:right">操作</th>
                  </tr>
                </thead>
                <tbody>
                  <tr v-for="it in recentItems" :key="it.rel || it.name">
                    <td class="mono" :title="it.abs || it.rel">
                      <div>{{ it.name }}</div>
                      <div class="muted bk-file-meta">{{ recentEngine(it) }} · {{ recentSchema(it) }}</div>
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
      ref="filePicker"
      type="file"
      accept=".uvbak,.uvb,.sql,.bak,.dump,.gz,.zip,.rdb,.db,text/plain,application/octet-stream"
      style="display:none"
      @change="onFilePicked"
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
              <label class="field">目标连接
                <select class="inp" id="brConn" v-model="restore.targetConnId" :disabled="restore.busy">
                  <option v-for="x in conns" :key="x.id" :value="x.id">{{ x.name }}</option>
                </select>
              </label>
              <label class="field">目标库 / 模式
                <input class="inp" id="brSchema" v-model="restore.targetSchema" :disabled="restore.busy">
              </label>
            </div>
            <div style="display:flex;gap:12px;flex-wrap:wrap;margin:8px 0">
              <label class="sw"><input type="checkbox" id="brDry" v-model="restore.dryRun" :disabled="restore.busy">仅校验（dry-run）</label>
              <label class="sw"><input type="checkbox" id="brOver" v-model="restore.overwrite" :disabled="restore.busy">覆盖同名对象</label>
            </div>
            <div id="brMsg" class="mono" style="font-size:12px;margin-top:8px">
              <span v-if="restore.running" class="muted">正在还原 {{ restore.item && restore.item.name }} …</span>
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
              调用真实还原接口（.uvbak → /api/backup/uvb/restore，native → /api/backup/native，.sql → /api/import/sql）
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
            <div v-if="formatNotice.kind === 'uvb'" class="muted" style="line-height:1.7">
              <b>.uvbak / .uvb</b> 是服务端备份格式（真实接口 <span class="mono">/api/backup/uvb/restore</span> 按服务器文件路径读取），当前上传通道只接受 <b>.sql</b> 文本。<br>
              请把文件放到服务器备份目录 <span class="mono">{{ backupDir || 'backups/' }}</span> 后刷新「最近备份」，在列表中选择该文件点击「还原」。
            </div>
            <div v-else class="muted" style="line-height:1.7">
              当前真实还原通道接受 <b>.sql</b> 文本备份（由「备份数据库」导出或 mysqldump/pg_dump 生成）。<br>
              上传的文件是 <span class="mono">.{{ formatNotice.ext }}</span>。请先用 SQL 工具转换为 .sql 后再还原。
            </div>
          </div>
          <div class="modal-f">
            <span class="spacer"></span>
            <button class="btn run" id="rsOk" @click="closeFormatNotice">知道了</button>
          </div>
        </div>
      </div>

      <!-- 上传 SQL 还原弹窗 -->
      <div v-if="upload.open" class="modal-backdrop" style="z-index:280" @click.self="closeUpload">
        <div class="modal" style="width:720px" role="dialog" aria-modal="true">
          <div class="modal-h">
            <span class="cf-ico"><svg class="ic"><use href="#i-refresh"/></svg></span>
            <span>还原备份文件</span>
            <span class="spacer"></span>
            <button class="icon-btn" title="关闭" :disabled="upload.busy" @click="closeUpload">
              <svg class="ic"><use href="#i-x"/></svg>
            </button>
          </div>
          <div class="modal-b" style="max-height:74vh;overflow:auto">
            <div class="cf-target" style="margin-bottom:8px">
              {{ upload.fileName }} · {{ fmtSize(upload.fileSize) }} · {{ upload.lineCount }} 行 · SQL 文本
            </div>
            <div class="bk-form bk-modal-form" style="grid-template-columns:repeat(2,minmax(0,1fr));margin-bottom:8px">
              <label class="field">目标连接
                <select class="inp" id="rsConn" v-model="upload.targetConnId" :disabled="upload.busy" @change="onUploadConnChange">
                  <option v-for="x in sqlConns" :key="x.id" :value="x.id">{{ x.name }} · {{ x.db }}</option>
                </select>
              </label>
              <label class="field">目标库
                <input class="inp" id="rsSchema" v-model="upload.targetSchema" :disabled="upload.busy">
              </label>
            </div>
            <div style="display:flex;gap:12px;flex-wrap:wrap;margin:0 0 8px">
              <label class="sw" title="当前 /api/import/sql 按 SQL 脚本内容执行，覆盖行为由脚本自身决定">
                <input type="checkbox" id="rsOver" :checked="true" disabled>覆盖已存在对象
              </label>
              <label class="sw" title="当前 /api/import/sql 按 SQL 脚本内容执行，数据还原由脚本自身决定">
                <input type="checkbox" id="rsData" :checked="true" disabled>还原数据
              </label>
              <label class="sw"><input type="checkbox" id="rsDry" v-model="upload.dryRun" :disabled="upload.busy">仅校验不写入（dry-run）</label>
            </div>
            <div class="du-sec-t">命令预览</div>
            <pre class="bk-cmd mono">{{ uploadCmdPreview }}</pre>
            <div class="du-sec-t" style="margin-top:8px">SQL 预览（前 40 行）</div>
            <pre class="bk-cmd mono" style="max-height:160px;overflow:auto">{{ upload.preview }}</pre>
            <div id="rsMsg" class="mono" style="font-size:12px;margin-top:10px">
              <span v-if="upload.running" class="muted">正在还原 {{ upload.fileName }} …</span>
              <template v-else-if="upload.result">
                <span :style="{ color: upload.result.ok ? 'var(--accent)' : 'var(--danger)' }">
                  {{ upload.result.ok ? (upload.result.dry ? '校验通过（dry-run，未写入）' : '还原完成') : '还原失败' }}
                </span>
                <span class="mono" style="margin-left:6px"> {{ upload.result.summary.join(' ') }}</span>
                <div
                  v-for="(line, idx) in upload.result.errors"
                  :key="idx"
                  style="color:var(--danger);font-size:11.5px;word-break:break-word;margin-top:3px"
                >{{ line }}</div>
              </template>
              <span v-else-if="upload.error" style="color:var(--danger)">{{ upload.error }}</span>
            </div>
          </div>
          <div class="modal-f">
            <span class="muted" style="font-size:11.5px">真实调用 POST /api/import/sql 执行上传文件（按脚本内容覆盖/写入）；上传的备份文件仅用于目标实例还原</span>
            <span class="spacer"></span>
            <button class="btn ghost" id="rsCancel" :disabled="upload.busy" @click="closeUpload">取消</button>
            <button class="btn run" id="rsGo" :disabled="upload.busy" @click="startUploadRestore">
              <svg class="ic"><use href="#i-play"/></svg>{{ upload.busy ? '还原中…' : '开始还原' }}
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
