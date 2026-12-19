<script setup>
import { ref, reactive, computed, watch, onMounted, onBeforeUnmount, nextTick } from 'vue'
import { S, activeConn, ensureOpen, toast } from '../../../store'
import {
  IMPORT_FORMATS, IMPORT_TABS, IMPORT_NOTES, errText,
  supportsJob, supportsAsync, importEndpoint,
  fetchSchemas, fetchTables, fetchColumns,
  decodeFileText, readFilePreviewText, readFileBase64,
  buildImportBody, postImport, getImportStatus, cancelImport,
  reportSummary, reportErrorText, reportErrors,
  parseDelimitedPreview, parseJsonPreview, truncateText,
  normalizeDelimiter, fmtSize
} from './import/imApi'
import JobPanel from './jobs/JobPanel.vue'
import { startJob, uploadJob } from './jobs/jobApi'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })
const jobsRef = ref(null)

const SQL_KINDS = ['mysql', 'mariadb', 'postgres', 'postgresql', 'sqlserver', 'oracle', 'sqlite']
function isSqlConn(c) {
  return !!c && SQL_KINDS.includes(String(c.db || '').toLowerCase())
}
const conns = computed(() => (S.connections || []).filter(isSqlConn))

function preferredConnId() {
  if (props.conn && isSqlConn(props.conn) && props.conn.id) return props.conn.id
  const act = activeConn()
  if (act && isSqlConn(act) && conns.value.some(c => c.id === act.id)) return act.id
  return (conns.value[0] && conns.value[0].id) || ''
}

const selectedConnId = ref(preferredConnId())
const curConn = computed(() =>
  conns.value.find(c => c.id === selectedConnId.value) || conns.value[0] || null
)

/* ---------- 目标库/表与元数据 ---------- */
let schemaTouched = false
function pickDefaultSchema(c, arr) {
  const names = Array.isArray(arr) ? arr : []
  if (!c) return ''
  try {
    if (S.treeCurDb && S.treeCurDb.connId === c.id && S.treeCurDb.name && names.indexOf(S.treeCurDb.name) >= 0) {
      return S.treeCurDb.name
    }
  } catch (e) {}
  const eng = String(c.db || '').toLowerCase()
  if (eng === 'sqlite' && names.indexOf('main') >= 0) return 'main'
  if (c.dbname && names.indexOf(c.dbname) >= 0) return c.dbname
  return names[0] || ''
}

const initialLoading = ref(false)
const schemaList = ref([])
const schema = ref('')
const schemasLoading = ref(false)
const schemaError = ref('')
const tableNames = ref([])
const tableNamesError = ref('')
const table = ref('')
const targetColumns = ref([])
const columnsLoading = ref(false)
const columnsError = ref('')

let schemaSeq = 0
let tablesSeq = 0
let colsSeq = 0
let colsTimer = null

async function loadSchemas(opts = {}) {
  const seq = ++schemaSeq
  const c = curConn.value
  schemaError.value = ''
  if (!c) {
    schemaList.value = []
    schema.value = ''
    initialLoading.value = false
    return
  }
  if (opts.initial) initialLoading.value = true
  schemasLoading.value = true
  try {
    const cid = await ensureOpen(c)
    if (seq !== schemaSeq) return
    const arr = await fetchSchemas(cid)
    if (seq !== schemaSeq) return
    schemaList.value = arr
    if (!schemaTouched || !arr.includes(schema.value)) schema.value = pickDefaultSchema(c, arr)
  } catch (e) {
    if (seq !== schemaSeq) return
    schemaList.value = []
    schema.value = ''
    schemaError.value = errText(e)
  } finally {
    if (seq === schemaSeq) {
      schemasLoading.value = false
      initialLoading.value = false
    }
  }
  if (seq === schemaSeq && schema.value) loadTableNames()
}

async function loadTableNames() {
  const seq = ++tablesSeq
  const c = curConn.value
  const sch = schema.value
  tableNames.value = []
  tableNamesError.value = ''
  if (!c || !sch) return
  try {
    const cid = await ensureOpen(c)
    if (seq !== tablesSeq) return
    const arr = await fetchTables(cid, sch)
    if (seq !== tablesSeq) return
    tableNamesError.value = ''
    tableNames.value = arr
  } catch (e) {
    if (seq !== tablesSeq) return
    tableNames.value = []
    tableNamesError.value = errText(e)
  }
}

async function loadTargetColumns() {
  const seq = ++colsSeq
  const c = curConn.value
  const sch = schema.value
  const tbl = table.value.trim()
  targetColumns.value = []
  columnsError.value = ''
  if (!c || !sch || !tbl) {
    columnsLoading.value = false
    return
  }
  columnsLoading.value = true
  try {
    const cid = await ensureOpen(c)
    if (seq !== colsSeq) return
    const arr = await fetchColumns(cid, sch, tbl)
    if (seq !== colsSeq) return
    targetColumns.value = arr
  } catch (e) {
    if (seq !== colsSeq) return
    targetColumns.value = []
    columnsError.value = errText(e)
  } finally {
    if (seq === colsSeq) columnsLoading.value = false
  }
}

watch([selectedConnId, schema, table], () => {
  if (colsTimer) clearTimeout(colsTimer)
  colsTimer = setTimeout(() => { colsTimer = null; loadTargetColumns() }, 320)
})

function onConnChange(e) {
  selectedConnId.value = e.target.value
  schemaTouched = false
  table.value = ''
  schema.value = ''
  targetColumns.value = []
  tableNames.value = []
  tableNamesError.value = ''
  schemaError.value = ''
  loadSchemas({ initial: false })
}
function onSchemaChange(e) {
  schemaTouched = true
  schema.value = e.target.value
  loadTableNames()
}

/* ---------- 导入选项 ---------- */
const format = ref('CSV')
const hasHeader = ref(true)
const strict = ref(false)
const asyncEnabled = ref(true)
const dryRun = ref(false)
const encoding = ref('UTF-8')
const chunkBytes = ref('1048576')
const batchRows = ref('1000')
const maxRows = ref('0')
const delimiterMap = reactive({ CSV: ',', TXT: '\\t' })
const delimiterValue = computed({
  get: () => delimiterMap[format.value] || '',
  set: v => { delimiterMap[format.value] = v }
})
const showDelimiter = computed(() => ['CSV', 'TXT'].includes(format.value))
const canAsync = computed(() => supportsAsync(format.value))
const asyncChecked = computed({
  get: () => canAsync.value && asyncEnabled.value,
  set: v => { if (canAsync.value) asyncEnabled.value = !!v }
})
const columnsText = ref('')

/* ---------- 文件与内联内容 ---------- */
const fileInput = ref(null)
const selectedFile = ref(null)
const inlineContent = ref('')
const dragging = ref(false)
const fileSliceText = ref('')
const fileSliceLoading = ref(false)
const fileSliceError = ref('')
let filePreviewSeq = 0

function isInlineSource() {
  return inlineContent.value.trim().length > 0
}
function useInlineNow() {
  // DBF 为二进制文件格式：存在已选文件时文件优先
  return isInlineSource() && !(format.value === 'DBF' && selectedFile.value)
}

const sourceName = computed(() => {
  if (useInlineNow()) return '内联内容'
  return selectedFile.value ? selectedFile.value.name : ''
})
const hasSource = computed(() => useInlineNow() || !!selectedFile.value)
const fileInfo = computed(() => {
  if (useInlineNow()) {
    const bytes = new TextEncoder().encode(inlineContent.value).length
    const lines = inlineContent.value.split(/\r?\n/).length
    let s = '内联内容 · ' + fmtSize(bytes) + ' · ' + lines + ' 行'
    if (selectedFile.value) s += '（已忽略文件 ' + selectedFile.value.name + '）'
    return s
  }
  if (selectedFile.value) return selectedFile.value.name + ' · ' + fmtSize(selectedFile.value.size)
  return '未选择文件'
})

async function loadFileSlice() {
  const seq = ++filePreviewSeq
  const f = selectedFile.value
  fileSliceText.value = ''
  fileSliceError.value = ''
  fileSliceLoading.value = false
  if (!f) return
  if (/\.dbf$/i.test(f.name || '')) return
  fileSliceLoading.value = true
  try {
    const t = await readFilePreviewText(f, encoding.value, 16384)
    if (seq !== filePreviewSeq) return
    fileSliceText.value = t
  } catch (e) {
    if (seq !== filePreviewSeq) return
    fileSliceError.value = errText(e)
  } finally {
    if (seq === filePreviewSeq) fileSliceLoading.value = false
  }
}
watch([selectedFile, encoding], () => { loadFileSlice() })

function pickFile() {
  if (importing.value) return
  if (fileInput.value) {
    fileInput.value.value = ''
    fileInput.value.click()
  }
}
function onFilePick(e) {
  const f = e.target.files && e.target.files[0]
  if (!f) return
  applyFile(f)
}
function applyFile(f) {
  if (importing.value) return
  selectedFile.value = f
  inlineContent.value = ''
  clearResult()
  const ext = String((f.name.split('.').pop() || '')).toLowerCase()
  const map = { csv: 'CSV', json: 'JSON', sql: 'SQL', xml: 'XML', txt: 'TXT', tsv: 'TXT', dbf: 'DBF' }
  if (map[ext]) format.value = map[ext]
  if (ext === 'tsv') delimiterMap.TXT = '\\t'
}
function onDropClick() {
  if (!importing.value) pickFile()
}
function onDragOver() {
  if (!importing.value) dragging.value = true
}
function onDragLeave() {
  dragging.value = false
}
function onDrop(e) {
  dragging.value = false
  if (importing.value) return
  const f = e.dataTransfer && e.dataTransfer.files && e.dataTransfer.files[0]
  if (f) applyFile(f)
}
function setFormat(f) {
  if (importing.value) return
  format.value = f
}

/* ---------- 格式提示 ---------- */
const formatHint = computed(() => {
  const f = format.value
  const hints = []
  if (f === 'CSV') {
    let d = ''
    try { d = normalizeDelimiter(delimiterValue.value, ',') } catch (e) { d = '' }
    if (d && d !== ',') hints.push('提示：后端 /api/import/csv 当前未解析 delimiter 字段，自定义分隔符可能不生效（仅 /api/import/txt 使用 delimiter）；默认逗号 CSV 不受影响。')
  }
  if (f === 'SQL') {
    hints.push('提示：/api/import/sql 忽略「目标库」选择，目标由脚本内 USE / schema.table 决定；strict、dry_run、batch_rows、max_rows 等按请求透传。')
  }
  if (!supportsJob(f)) {
    hints.push('该格式（' + f + '）通过统一持久任务 /api/jobs/start 后台执行，支持进度、暂停/继续/停止与记录查询。')
  }
  return hints.join(' ')
})

/* ---------- 预览 ---------- */
const preview = computed(() => {
  if (!hasSource.value) return { kind: 'note', text: '（选择文件或粘贴内容后显示前 3 行预览）' }
  const fmt = format.value
  if (fmt === 'DBF') {
    if (selectedFile.value) {
      const f = selectedFile.value
      return { kind: 'note', text: '（dBase III 二进制文件：' + f.name + ' · ' + fmtSize(f.size) + '；由 /api/import/dbf 解析导入）' }
    }
    return { kind: 'note', text: '（DBF 需选择二进制 .dbf 文件，不能使用内联文本；由 /api/import/dbf 解析导入）' }
  }
  const useInline = isInlineSource()
  if (!useInline && fileSliceLoading.value) return { kind: 'loading', text: '读取预览中…' }
  if (!useInline && fileSliceError.value) return { kind: 'error', text: fileSliceError.value }
  const raw = useInline ? inlineContent.value : fileSliceText.value
  if (!raw) return { kind: 'note', text: '（没有可预览的内容）' }
  if (fmt === 'CSV' || fmt === 'TXT') {
    let delim
    try {
      delim = normalizeDelimiter(delimiterValue.value, fmt === 'CSV' ? ',' : '\t')
    } catch (e) {
      return { kind: 'error', text: errText(e) }
    }
    try {
      const rows = parseDelimitedPreview(raw, delim, 5, !useInline)
      const clean = rows.filter(r => !(r.fields.length === 1 && r.fields[0] === ''))
      if (!clean.length) return { kind: 'note', text: '（内容为空）' }
      let headers
      let dataRows
      if (hasHeader.value) {
        headers = clean[0].fields
        dataRows = clean.slice(1, 4)
      } else {
        const maxLen = Math.max.apply(null, clean.map(r => r.fields.length))
        headers = []
        for (let i = 0; i < maxLen; i++) headers.push('列' + (i + 1))
        dataRows = clean.slice(0, 3)
      }
      return {
        kind: 'table',
        headers,
        rows: dataRows.map(r => headers.map((h, i) => r.fields[i] == null ? '' : r.fields[i]))
      }
    } catch (e) {
      return { kind: 'error', text: errText(e) }
    }
  }
  if (fmt === 'JSON') {
    const p = parseJsonPreview(raw, 3)
    if (p && p.headers.length) return { kind: 'table', headers: p.headers, rows: p.rows }
    return { kind: 'text', text: truncateText(raw, 4000).text }
  }
  return { kind: 'text', text: truncateText(raw, 4000).text }
})

const previewTitle = computed(() => {
  if (!hasSource.value) return ''
  const pv = preview.value
  if (pv && pv.kind === 'table') return sourceName.value + ' · 前 3 行'
  if (format.value === 'DBF') return sourceName.value + ' · 二进制'
  return sourceName.value
})

/* ---------- 字段映射预览 ---------- */
const previewHeaderNames = computed(() => {
  const pv = preview.value
  if (!pv || pv.kind !== 'table') return []
  return pv.headers || []
})
const mapItems = computed(() => {
  if (!['CSV', 'TXT', 'JSON'].includes(format.value)) return []
  const headers = previewHeaderNames.value
  const cols = targetColumns.value
  if (!headers.length || !cols.length) return []
  const byLower = new Map(cols.map(c => [String(c.name).toLowerCase(), c.name]))
  return headers.map(h => {
    const key = String(h).toLowerCase()
    return { from: h, to: byLower.get(key) || '', matched: byLower.has(key) }
  })
})
const unmatchedMapHeaders = computed(() => mapItems.value.filter(x => !x.matched).map(x => x.from))

/* ---------- 导入进度与结果 ---------- */
const importing = ref(false)
const importId = ref('')
const importAsync = ref(false)
const runFormat = ref('CSV')
const runSourceName = ref('')
const cancelLine = ref('')
const cancelBusy = ref(false)
const localElapsed = ref(0)
const progress = reactive({
  pct: 0, rows_read: 0, rows_written: 0, bytes_read: 0, total_bytes: 0,
  elapsed_ms: 0, skipped: 0, state: '', errors: [], error: '', cancel_requested: false
})
const result = reactive({
  kind: '', title: '', summary: '', meta: '', error: '', errors: [], errorsTotal: 0
})

let pollTimer = null
let elapsedTimer = null
let pollSeq = 0
let importingRun = 0

function clearResult() {
  result.kind = ''
  result.title = ''
  result.summary = ''
  result.meta = ''
  result.error = ''
  result.errors = []
  result.errorsTotal = 0
}
function clearProgress() {
  cancelLine.value = ''
  progress.pct = 0
  progress.rows_read = 0
  progress.rows_written = 0
  progress.bytes_read = 0
  progress.total_bytes = 0
  progress.elapsed_ms = 0
  progress.skipped = 0
  progress.state = ''
  progress.errors = []
  progress.error = ''
  progress.cancel_requested = false
}
function showError(msg) {
  result.kind = 'err'
  result.error = String(msg || '导入失败')
  result.title = ''
  result.summary = ''
  result.meta = ''
  result.errors = []
  result.errorsTotal = 0
}

function parseNonNegInt(v, label) {
  const s = String(v == null ? '' : v).trim()
  if (s === '') return 0
  if (!/^\d+$/.test(s)) throw new Error(label + ' 必须是非负整数')
  const n = Number(s)
  if (!Number.isFinite(n) || n < 0) throw new Error(label + ' 必须是非负整数')
  return n
}
function parsePosInt(v, label) {
  const n = parseNonNegInt(v, label)
  if (n <= 0) throw new Error(label + ' 必须大于 0')
  return n
}
function parseColumnsInput(s) {
  return String(s || '').split(',').map(x => x.trim()).filter(Boolean)
}

function stopPolling() {
  pollSeq++
  if (pollTimer) { clearTimeout(pollTimer); pollTimer = null }
}
function stopElapsed() {
  if (elapsedTimer) { clearInterval(elapsedTimer); elapsedTimer = null }
}

const progressLine = computed(() => {
  if (cancelLine.value) return cancelLine.value
  if (!importId.value && !importing.value) return ''
  const parts = []
  if (importId.value) parts.push('import_id=' + importId.value)
  parts.push(importAsync.value ? 'GET /api/import/status 轮询' : '同步执行')
  parts.push(progress.pct + '%')
  if (progress.state) parts.push('state=' + progress.state)
  if (progress.rows_read || progress.rows_written) {
    parts.push('rows_read=' + progress.rows_read + ' rows_written=' + progress.rows_written)
  }
  if (progress.total_bytes || progress.bytes_read) {
    parts.push('bytes_read=' + progress.bytes_read + '/' + progress.total_bytes)
  }
  const ms = progress.elapsed_ms || localElapsed.value
  if (ms) parts.push('elapsed=' + ms + 'ms')
  if (progress.skipped) parts.push('skipped=' + progress.skipped)
  return parts.join(' · ')
})

const showProgress = computed(() => importing.value || !!cancelLine.value || (!!importId.value && !!progress.state))

const cancelDisabled = computed(() =>
  !importing.value || !importId.value || !supportsJob(runFormat.value) || progress.cancel_requested || cancelBusy.value
)
const cancelTitle = computed(() => {
  if (!importing.value) return '没有正在执行的导入任务'
  if (!supportsJob(runFormat.value)) return '该格式后端不支持取消 / status（未返回 import_id）'
  if (progress.cancel_requested) return '已请求取消，等待块/批边界停止'
  return 'POST /api/import/cancel'
})

function applyStatus(sn) {
  progress.rows_read = Number(sn.rows_read || 0)
  progress.rows_written = Number(sn.rows_written || 0)
  progress.bytes_read = Number(sn.bytes_read || 0)
  progress.total_bytes = Number(sn.total_bytes || 0)
  progress.skipped = Number(sn.skipped || 0)
  progress.elapsed_ms = Number(sn.elapsed_ms || 0)
  progress.state = String(sn.state || '')
  progress.errors = Array.isArray(sn.errors) ? sn.errors : []
  progress.error = sn.error ? String(sn.error) : ''
  progress.cancel_requested = !!sn.cancel_requested
  if (sn.state === 'done' || sn.state === 'cancelled') progress.pct = 100
  else if (sn.state === 'failed') progress.pct = Math.min(100, progress.pct)
  else if (progress.total_bytes > 0) {
    const p = Math.floor(progress.bytes_read * 100 / progress.total_bytes)
    progress.pct = Math.max(0, Math.min(99, p))
  }
}

function startPolling(id, run) {
  stopPolling()
  const my = pollSeq
  let failCount = 0
  const pollFailed = (msg) => {
    failCount++
    if (importAsync.value && failCount >= 5) {
      finishWithError('查询导入进度失败：' + msg)
      return true
    }
    return false
  }
  const tick = async () => {
    if (my !== pollSeq || run !== importingRun) return
    try {
      const j = await getImportStatus(id)
      if (my !== pollSeq || run !== importingRun) return
      if (j && j.ok) {
        failCount = 0
        applyStatus(j)
        if (j.state === 'done' || j.state === 'failed' || j.state === 'cancelled') {
          if (importAsync.value) {
            finishFromStatus(j)
            return
          }
          stopPolling()
          return
        }
      } else {
        const msg = (j && (j.error || j.message)) || '读取导入状态失败'
        if (pollFailed(String(msg))) return
      }
    } catch (e) {
      if (pollFailed(errText(e))) return
    }
    if (my === pollSeq) pollTimer = setTimeout(tick, 260)
  }
  pollTimer = setTimeout(tick, 120)
}

function updateProgressFromReport(j) {
  if (!j) return
  progress.rows_read = Number(j.rows_read != null ? j.rows_read : progress.rows_read)
  if (j.rows != null) progress.rows_written = Number(j.rows)
  if (j.skipped != null) progress.skipped = Number(j.skipped)
  if (j.bytes_read != null) progress.bytes_read = Number(j.bytes_read)
  if (j.total_bytes != null) progress.total_bytes = Number(j.total_bytes)
  if (j.elapsed_ms != null) progress.elapsed_ms = Number(j.elapsed_ms)
  if (Array.isArray(j.errors)) progress.errors = j.errors
  if (j.error) progress.error = String(j.error)
  if (j.cancelled) progress.state = 'cancelled'
  else if (j.ok) progress.state = 'done'
  else if (j.error || j.first_error) progress.state = 'failed'
  if (progress.state === 'done' || progress.state === 'cancelled') progress.pct = 100
}

function buildMeta(j) {
  const parts = []
  if (j) {
    if (j.import_id) parts.push('import_id=' + j.import_id)
    if (j.elapsed_ms != null) parts.push('elapsed_ms=' + j.elapsed_ms)
    if (j.rows_read != null) parts.push('rows_read=' + j.rows_read)
    if (j.bytes_read != null) parts.push('bytes_read=' + j.bytes_read)
    if (j.total_bytes != null) parts.push('total_bytes=' + j.total_bytes)
  }
  return parts.join(' · ')
}

function refreshTree(conn) {
  if (!conn) return
  try {
    const list = conn.children || []
    list.forEach(node => {
      if (node && node.type === 'db') {
        node._loaded = false
        node.children = null
        node.open = false
      }
    })
  } catch (e) {}
}

function finishWithError(msg) {
  importingRun++
  stopPolling()
  stopElapsed()
  importing.value = false
  cancelBusy.value = false
  showError(msg)
  progress.state = 'failed'
  try {
    window.__uvLastImport = {
      at: Date.now(), ok: false, format: runFormat.value, source: runSourceName.value,
      dry_run: !!dryRun.value, error: String(msg || ''), cancelled: false
    }
  } catch (e) {}
  toast('导入失败：' + msg, 'i-x')
}

function finishFromReport(j, fmt, srcName) {
  importingRun++
  stopPolling()
  stopElapsed()
  importing.value = false
  cancelBusy.value = false
  clearResult()
  if (j && j.import_id) importId.value = String(j.import_id)
  if (j && j.ok === false && !j.import_id) importId.value = ''
  updateProgressFromReport(j)
  if (j && j.cancelled) {
    progress.state = 'cancelled'
    progress.pct = Math.min(100, Math.max(progress.pct || 0, 0))
    result.kind = 'cancelled'
    result.title = '已取消导入'
    result.summary = reportSummary(j).join(' ')
    result.meta = buildMeta(j)
    const er = reportErrors(j)
    result.errors = er.items
    result.errorsTotal = er.total
    if (!cancelLine.value) {
      cancelLine.value = 'POST /api/import/cancel → 已在块/批边界取消（已处理 ' + progress.pct + '%）'
    }
    try {
      window.__uvLastImport = {
        at: Date.now(), ok: false, cancelled: true, format: fmt, source: srcName,
        dry_run: !!dryRun.value, rows: j.rows, rows_read: j.rows_read, skipped: j.skipped,
        import_id: j.import_id || ''
      }
    } catch (e) {}
    toast('已取消导入', 'i-x')
    return
  }
  if (!j || j.ok === false) {
    const msg = reportErrorText(j)
    progress.state = 'failed'
    result.kind = 'err'
    result.error = msg
    result.summary = reportSummary(j || {}).join(' ')
    const er = reportErrors(j)
    result.errors = er.items
    result.errorsTotal = er.total
    try {
      window.__uvLastImport = {
        at: Date.now(), ok: false, cancelled: false, format: fmt, source: srcName,
        dry_run: !!dryRun.value, error: msg, summary: result.summary,
        errors: er.items.slice(0, 8), errorsTotal: er.total,
        import_id: (j && j.import_id) || ''
      }
    } catch (e) {}
    toast('导入失败：' + msg, 'i-x')
    return
  }
  progress.pct = 100
  progress.state = 'done'
  result.kind = 'ok'
  result.title = dryRun.value ? '校验完成（未写入）' : '导入完成'
  result.summary = reportSummary(j).join(' ')
  result.meta = buildMeta(j)
  const er = reportErrors(j)
  result.errors = er.items
  result.errorsTotal = er.total
  try {
    window.__uvLastImport = {
      at: Date.now(), ok: true, cancelled: false, format: fmt, source: srcName,
      dry_run: !!dryRun.value, rows: j.rows, rows_read: j.rows_read, skipped: j.skipped,
      elapsed_ms: j.elapsed_ms, import_id: j.import_id || '', summary: result.summary,
      meta: result.meta, errors: er.items.slice(0, 8), errorsTotal: er.total
    }
  } catch (e) {}
  toast((dryRun.value ? '校验完成：' : '导入完成：') + srcName)
  if (!dryRun.value) refreshTree(curConn.value)
}

function finishFromStatus(sn) {
  const rep = {
    ok: sn.state === 'done',
    rows: sn.rows_written,
    rows_read: sn.rows_read,
    skipped: sn.skipped,
    elapsed_ms: sn.elapsed_ms,
    bytes_read: sn.bytes_read,
    total_bytes: sn.total_bytes,
    errors: sn.errors || [],
    cancelled: sn.state === 'cancelled',
    error: sn.error || '',
    import_id: sn.import_id
  }
  finishFromReport(rep, runFormat.value, runSourceName.value)
}

function startElapsed() {
  stopElapsed()
  const t0 = Date.now()
  localElapsed.value = 0
  elapsedTimer = setInterval(() => {
    if (importing.value) localElapsed.value = Date.now() - t0
  }, 150)
}

async function startImport() {
  if (importing.value) return
  clearResult()
  clearProgress()
  const c = curConn.value
  const sch = schema.value
  const tbl = table.value.trim()
  const fmt = format.value
  if (!c || (!sch && fmt !== 'SQL')) {
    toast('请选择连接与目标库', 'i-x')
    return
  }
  const useInline = useInlineNow()
  if (!useInline && !selectedFile.value) {
    toast('请先选择导入文件', 'i-x')
    return
  }
  if (fmt !== 'SQL' && !tbl) {
    toast('导入 ' + fmt + ' 需要填写目标表名', 'i-x')
    return
  }
  if (fmt === 'DBF' && !selectedFile.value) {
    const msg = 'DBF 需选择二进制 .dbf 文件，不支持内联文本输入'
    showError(msg)
    toast('导入失败：' + msg, 'i-x')
    return
  }
  let chunk
  let batch
  let maxR
  let delim = ''
  try {
    chunk = parsePosInt(chunkBytes.value, 'chunk_bytes')
    batch = parseNonNegInt(batchRows.value, 'batch_rows')
    maxR = parseNonNegInt(maxRows.value, 'max_rows')
    if (showDelimiter.value) {
      delim = normalizeDelimiter(delimiterValue.value, fmt === 'TXT' ? '\t' : ',')
    }
  } catch (e) {
    showError(errText(e))
    toast('导入失败：' + errText(e), 'i-x')
    return
  }
  const cols = parseColumnsInput(columnsText.value)
  const srcName = useInline ? '内联内容' : selectedFile.value.name
  const run = ++importingRun
  runFormat.value = fmt
  runSourceName.value = srcName
  importId.value = ''
  importing.value = true
  progress.state = 'running'
  localElapsed.value = 0
  startElapsed()
  cancelBusy.value = false
  try {
    const cid = await ensureOpen(c)
    if (run !== importingRun) return
    const subtype = fmt.toLowerCase()
    const encName = String(encoding.value || 'UTF-8').toLowerCase()
    const useUpload = !useInline && selectedFile.value &&
      (fmt === 'DBF' || encName === 'utf-8' || encName === 'utf8')
    let j
    if (useUpload) {
      const q = {
        kind: 'import',
        subtype,
        connection_id: cid,
        schema: sch,
        table: tbl,
        dry_run: dryRun.value ? 'true' : 'false',
        strict: strict.value ? 'true' : 'false',
        has_header: hasHeader.value ? 'true' : 'false',
        stop_on_error: 'true',
        batch_rows: String(batch),
        max_rows: String(maxR),
        chunk_bytes: String(chunk),
        filename: selectedFile.value.name
      }
      if (delim) q.delimiter = delim
      if (cols.length) q.columns = cols.join(',')
      j = await uploadJob(q, selectedFile.value)
    } else {
      let text = ''
      if (useInline) {
        text = inlineContent.value.replace(/^\uFEFF/, '')
      } else {
        text = await decodeFileText(selectedFile.value, encoding.value)
      }
      if (run !== importingRun) return
      const body = {
        kind: 'import',
        subtype,
        connection_id: cid,
        schema: sch,
        table: tbl,
        dry_run: !!dryRun.value,
        strict: !!strict.value,
        stop_on_error: true,
        has_header: !!hasHeader.value,
        null_as_empty: false,
        batch_rows: batch,
        max_rows: maxR,
        chunk_bytes: chunk,
        filename: useInline ? 'inline.' + subtype : selectedFile.value.name
      }
      if (delim) body.delimiter = delim
      if (cols.length) body.columns = cols
      if (fmt === 'SQL') body.sql = text
      else if (fmt === 'CSV') body.csv = text
      else if (fmt === 'JSON') body.data = text
      else if (fmt === 'XML') body.xml = text
      else if (fmt === 'TXT') body.text = text
      j = await startJob(body)
    }
    if (run !== importingRun) return
    if (!j || j.ok === false || !j.job_id) {
      throw new Error((j && (j.error || j.message)) || '启动导入任务失败')
    }
    importingRun++
    stopPolling()
    stopElapsed()
    importing.value = false
    cancelBusy.value = false
    clearProgress()
    progress.state = 'submitted'
    result.kind = 'ok'
    result.title = '已提交导入任务'
    result.summary = 'job_id=' + j.job_id
    result.meta = srcName + ' · 后台执行，进度与记录见下方「导入任务记录」，刷新页面不会丢失'
    result.errors = []
    result.errorsTotal = 0
    try {
      window.__uvLastImport = {
        at: Date.now(), ok: true, submitted: true, job_id: j.job_id,
        format: fmt, source: srcName, dry_run: !!dryRun.value
      }
    } catch (e) {}
    toast('已提交导入任务：' + j.job_id)
    await nextTick()
    if (jobsRef.value) jobsRef.value.refreshNow()
  } catch (e) {
    if (run !== importingRun) return
    finishWithError(errText(e))
  }
}

async function cancelRunning() {
  if (cancelDisabled.value) return
  cancelBusy.value = true
  try {
    const j = await cancelImport(importId.value)
    if (!j || j.ok === false) {
      const msg = (j && j.error) || '取消失败'
      cancelLine.value = 'POST /api/import/cancel 失败：' + msg
      toast('取消失败：' + msg, 'i-x')
      cancelBusy.value = false
      return
    }
    progress.cancel_requested = true
    cancelLine.value = 'POST /api/import/cancel → 已在块/批边界取消（已处理 ' + progress.pct + '%）'
    toast('已取消导入', 'i-x')
  } catch (e) {
    const msg = errText(e)
    cancelLine.value = 'POST /api/import/cancel 失败：' + msg
    toast('取消失败：' + msg, 'i-x')
  } finally {
    cancelBusy.value = false
  }
}

/* ---------- 监听 ---------- */
watch(() => props.conn && props.conn.id, (id, old) => {
  if (!id || id === old) return
  if (conns.value.some(c => c.id === id) && selectedConnId.value !== id) {
    selectedConnId.value = id
    schemaTouched = false
    table.value = ''
    schema.value = ''
    loadSchemas({ initial: false })
  }
})

watch(conns, (list) => {
  if (!list.length) {
    selectedConnId.value = ''
    schemaList.value = []
    schema.value = ''
    schemaError.value = ''
    tableNames.value = []
    initialLoading.value = false
    return
  }
  if (!list.some(c => c.id === selectedConnId.value)) {
    selectedConnId.value = (props.conn && list.some(c => c.id === props.conn.id)) ? props.conn.id : list[0].id
    schemaTouched = false
    loadSchemas({ initial: true })
  }
})

onMounted(() => {
  if (conns.value.length) {
    if (!conns.value.some(c => c.id === selectedConnId.value)) selectedConnId.value = preferredConnId()
    loadSchemas({ initial: true })
  }
})

onBeforeUnmount(() => {
  if (colsTimer) { clearTimeout(colsTimer); colsTimer = null }
  stopPolling()
  stopElapsed()
  filePreviewSeq++
  schemaSeq++
  tablesSeq++
  colsSeq++
  importingRun++
})
</script>

<template>
  <div class="pane active" :data-tab="tab && tab.id" role="tabpanel">
    <div class="pane-body">
      <div v-if="initialLoading" class="muted">加载中…</div>

      <template v-else-if="conns.length">
        <div class="card">
          <div class="card-h">
            <svg class="ic"><use href="#i-plus-tab"/></svg>导入
            <span class="muted">持久任务 /api/jobs/start · /api/jobs/upload · 刷新不丢</span>
            <span class="spacer"></span>
            <span class="muted">服务端后台任务 + 进度/暂停/停止</span>
          </div>
          <div class="card-b">
            <div class="im-tabs">
              <button
                v-for="f in IMPORT_TABS" :key="f" type="button"
                class="btn ghost im-tab" :class="{ run: format === f, disabled: importing }"
                :data-f="f" :disabled="importing" @click="setFormat(f)"
              >{{ f }}</button>
            </div>

            <div class="im-row">
              <label class="field">连接
                <select class="inp im-conn-select" id="imConn" :value="selectedConnId" :disabled="importing" @change="onConnChange">
                  <option v-for="c in conns" :key="c.id" :value="c.id">{{ c.name }} · {{ c.db }}</option>
                </select>
              </label>
              <label class="field">目标库
                <select class="inp im-schema-select" id="imSchema" :value="schema" :disabled="schemasLoading || importing" @change="onSchemaChange">
                  <option v-if="schemasLoading" value="">加载中…</option>
                  <option v-else-if="!schemaList.length" value="">{{ schemaError || '无' }}</option>
                  <option v-for="x in schemaList" :key="x" :value="x">{{ x }}</option>
                </select>
              </label>
              <label class="field">目标表
                <input
                  class="inp im-table-input" id="imTable" v-model="table" :disabled="importing"
                  placeholder="CSV/JSON/XML/TXT/DBF 必填" list="imTableList"
                >
              </label>
              <datalist id="imTableList">
                <option v-for="n in tableNames" :key="n" :value="n" />
              </datalist>
              <label class="field">格式
                <select class="inp im-fmt-select" id="imFmt" v-model="format" :disabled="importing">
                  <option v-for="f in IMPORT_FORMATS" :key="f" :value="f">{{ f }}</option>
                </select>
              </label>
            </div>
            <div v-if="schemaError" class="im-hint" style="color:var(--bad, var(--danger))">读取库列表失败：{{ schemaError }}</div>
            <div v-if="tableNamesError" class="im-hint" style="color:var(--warn)">读取表列表失败：{{ tableNamesError }}</div>

            <div
              class="drop im-drop" id="imDrop" :class="{ over: dragging }"
              @click="onDropClick" @dragover.prevent="onDragOver" @dragenter.prevent="onDragOver"
              @dragleave.prevent="onDragLeave" @drop.prevent="onDrop"
            >
              <b>拖拽文件到这里</b> 或
              <button class="btn ghost im-pick-btn" id="imPick" type="button" :disabled="importing" @click.stop="pickFile">
                <svg class="ic"><use href="#i-plus-tab"/></svg>选择文件
              </button>
              <div id="imFile" class="muted im-file-info">{{ fileInfo }}</div>
            </div>
            <input
              ref="fileInput" class="im-file-input" type="file"
              accept=".csv,.json,.sql,.xml,.txt,.tsv,.dbf,text/*,application/json,application/sql"
              @change="onFilePick"
            >

            <div class="im-row" style="margin-top:10px">
              <label class="field">编码
                <select class="inp" id="imEncoding" v-model="encoding" :disabled="importing">
                  <option value="UTF-8">UTF-8</option>
                  <option value="GBK">GBK</option>
                </select>
              </label>
              <label class="field">chunk_bytes
                <input class="inp" id="imChunk" v-model="chunkBytes" :disabled="importing" style="width:110px" inputmode="numeric">
              </label>
              <label class="field">batch_rows
                <input class="inp" id="imBatch" v-model="batchRows" :disabled="importing" style="width:90px" inputmode="numeric">
              </label>
              <label class="field" id="imDelimWrap" v-show="showDelimiter">分隔符（delimiter，TXT/CSV 可留空）
                <input class="inp" id="imDelim" v-model="delimiterValue" :disabled="importing" placeholder="默认 , 或 \t" style="width:170px">
              </label>
              <label class="field">max_rows
                <input class="inp" id="imMaxRows" v-model="maxRows" :disabled="importing" style="width:80px" inputmode="numeric">
              </label>
              <label class="field" title="后端 /api/import/* 固定 INSERT，不支持 conflict/upsert/skip/replace 参数">冲突策略
                <select class="inp" id="imConflict" disabled>
                  <option>默认 INSERT（冲突报错/跳过）</option>
                </select>
              </label>
            </div>

            <div class="im-checks">
              <label class="sw" id="imHdr">
                <input type="checkbox" id="imHeader" v-model="hasHeader" :disabled="importing">首行作为表头 <span class="im-k">has_header</span>
              </label>
              <label class="sw"><input type="checkbox" id="imStrict" v-model="strict" :disabled="importing">strict（失败回滚整次）</label>
              <label class="sw" :title="canAsync ? '异步：立即返回 import_id，GET /api/import/status 轮询' : '该格式后端仅同步执行（未解析 async）'">
                <input type="checkbox" id="imAsync" v-model="asyncChecked" :disabled="importing || !canAsync">async
              </label>
              <label class="sw"><input type="checkbox" id="imDry" v-model="dryRun" :disabled="importing">仅校验（dry-run / dry_run）</label>
            </div>

            <div id="imNote" class="muted im-note">{{ IMPORT_NOTES[format] }}</div>
            <div v-if="formatHint" class="im-hint" style="color:var(--warn)">{{ formatHint }}</div>

            <div class="im-content">
              <div class="im-sec-h">或直接粘贴内容 <span class="muted">（优先于文件；UTF-8 文本）</span></div>
              <textarea
                class="inp im-ta" id="imContent" v-model="inlineContent" :disabled="importing"
                rows="3" placeholder="可直接粘贴 CSV / SQL / JSON / XML / TXT 文本内容…"
              ></textarea>
            </div>

            <div v-if="format !== 'SQL' && format !== 'DBF'" class="im-map">
              <div class="im-sec-h">字段映射
                <span class="muted">{{ format === 'CSV' || format === 'TXT' ? '按表头列名自动匹配目标表列' : 'columns 可选列顺序/子集' }}</span>
              </div>
              <template v-if="format === 'CSV' || format === 'TXT'">
                <div v-if="columnsError" class="im-hint" style="color:var(--bad, var(--danger))">读取目标表列失败：{{ columnsError }}</div>
                <template v-else-if="targetColumns.length">
                  <div v-if="mapItems.length" class="im-chips">
                    <span v-for="item in mapItems" :key="item.from" class="im-chip" :class="item.matched ? 'ok' : 'bad'">
                      <span class="mono">{{ item.from }}</span> → <span class="mono">{{ item.to || '未匹配' }}</span>
                    </span>
                  </div>
                  <div v-else class="muted im-hint">目标表列：{{ targetColumns.map(c => c.name).join(', ') }}；选择文件或粘贴内容后按表头自动映射。</div>
                  <div v-if="unmatchedMapHeaders.length" class="im-hint" style="color:var(--bad, var(--danger))">
                    CSV 表头列不存在：{{ unmatchedMapHeaders.join(', ') }}（后端会按此行报错；请修改表头或目标表）
                  </div>
                  <div class="muted im-hint">共 {{ targetColumns.length }} 个目标列；后端按表头列名（大小写不敏感）映射，不支持自定义改名映射。</div>
                </template>
                <div v-else-if="!table.trim()" class="muted im-hint">填写目标表后读取目标列并显示自动字段映射。</div>
                <div v-else class="muted im-hint">{{ columnsLoading ? '读取目标表列…' : '未读取到目标表列（表可能不存在）' }}</div>
              </template>
              <template v-else>
                <template v-if="format === 'JSON'">
                  <div v-if="columnsError" class="im-hint" style="color:var(--bad, var(--danger))">读取目标表列失败：{{ columnsError }}</div>
                  <template v-else-if="targetColumns.length">
                    <div v-if="mapItems.length" class="im-chips">
                      <span v-for="item in mapItems" :key="item.from" class="im-chip" :class="item.matched ? 'ok' : 'bad'">
                        <span class="mono">{{ item.from }}</span> → <span class="mono">{{ item.to || '未匹配' }}</span>
                      </span>
                    </div>
                    <div v-else class="muted im-hint">目标表列：{{ targetColumns.map(c => c.name).join(', ') }}；粘贴/选择 JSON 后按首条记录键名自动匹配。</div>
                    <div v-if="unmatchedMapHeaders.length" class="im-hint" style="color:var(--bad, var(--danger))">
                      JSON 字段在目标表中不存在：{{ unmatchedMapHeaders.join(', ') }}（后端会报错；可调整数据或目标表）
                    </div>
                  </template>
                  <div v-else-if="!table.trim()" class="muted im-hint">填写目标表后读取目标列并显示自动字段映射。</div>
                </template>
                <div v-if="format === 'XML' && columnsError" class="im-hint" style="color:var(--bad, var(--danger))">读取目标表列失败：{{ columnsError }}</div>
                <label class="field im-cols-field">columns（可选，逗号分隔列顺序/子集）
                  <input class="inp" v-model="columnsText" :disabled="importing" placeholder="例如 id,name,email">
                </label>
                <div class="muted im-hint">columns 指定目标表列顺序/子集（须存在于目标表）；JSON 按同名键取值（缺键→NULL），XML 按 column/元素名取值；不填时按首条记录键名自动匹配目标表列。</div>
              </template>
            </div>

            <div class="preview-actions im-actions">
              <button class="btn ghost" id="imCancel" type="button" :disabled="cancelDisabled" :title="cancelTitle" @click="cancelRunning">
                <svg class="ic"><use href="#i-x"/></svg>取消导入
              </button>
              <button class="btn run" id="imGo" type="button" :disabled="importing" :class="{ disabled: importing }" @click="startImport">
                <svg class="ic"><use href="#i-play"/></svg>开始导入
              </button>
            </div>

            <div id="imProg" v-show="showProgress" style="margin-top:10px">
              <div class="bar im-bar"><i :style="{ width: (progress.pct || 0) + '%' }"></i></div>
              <div class="mono im-pct" id="imPct">{{ progressLine }}</div>
            </div>

            <div id="imMsg" class="mono im-msg">
              <template v-if="result.kind === 'ok'">
                <span style="color:var(--good, var(--accent))">{{ result.title }}</span>{{ ' ' }}<span v-if="result.summary" class="mono">{{ result.summary }}</span>
                <div v-if="result.meta" class="muted im-meta">{{ result.meta }}</div>
                <div v-if="result.errors.length" style="color:var(--bad, var(--danger));margin-top:6px">
                  {{ result.errors.join('；') }}<span v-if="result.errorsTotal > result.errors.length"> …（共 {{ result.errorsTotal }} 条）</span>
                </div>
              </template>
              <template v-else-if="result.kind === 'cancelled'">
                <span class="muted">{{ result.title }}</span>{{ ' ' }}<span v-if="result.summary" class="mono">{{ result.summary }}</span>
                <div v-if="result.meta" class="muted im-meta">{{ result.meta }}</div>
              </template>
              <template v-else-if="result.kind === 'err'">
                <span style="color:var(--bad, var(--danger))">导入失败：{{ result.error }}</span>
                <div v-if="result.summary" class="mono im-meta">{{ result.summary }}</div>
                <div v-if="result.errors.length" style="color:var(--bad, var(--danger));margin-top:6px">
                  {{ result.errors.join('；') }}<span v-if="result.errorsTotal > result.errors.length"> …（共 {{ result.errorsTotal }} 条）</span>
                </div>
              </template>
            </div>
          </div>
        </div>

        <JobPanel ref="jobsRef" kind="import" title="导入任务记录" />

        <div class="card">
          <div class="card-h">
            <svg class="ic"><use href="#i-tb"/></svg>预览
            <span class="muted">{{ previewTitle || '前 3 行' }}</span>
            <span class="spacer"></span>
            <span class="muted">{{ format }}</span>
          </div>
          <div class="card-b">
            <div v-if="preview.kind === 'loading'" class="muted">读取预览中…</div>
            <div v-else-if="preview.kind === 'error'" class="mono" style="color:var(--bad, var(--danger))">预览失败：{{ preview.text }}</div>
            <div v-else-if="preview.kind === 'table'" class="im-prev-wrap">
              <table class="mini">
                <thead><tr><th v-for="(h, hi) in preview.headers" :key="hi">{{ h }}</th></tr></thead>
                <tbody>
                  <tr v-for="(r, ri) in preview.rows" :key="ri">
                    <td v-for="(c, ci) in r" :key="ci" class="mono">{{ c }}</td>
                  </tr>
                  <tr v-if="!preview.rows.length">
                    <td :colspan="preview.headers.length || 1" class="muted">（没有数据行）</td>
                  </tr>
                </tbody>
              </table>
            </div>
            <pre v-else-if="preview.kind === 'text'" class="mono im-pre">{{ preview.text }}</pre>
            <div v-else class="muted mono">{{ preview.text }}</div>
          </div>
        </div>
      </template>

      <div v-else class="card">
        <div class="card-b">当前没有已接入后台的 SQL 连接，无法导入。</div>
      </div>
    </div>
  </div>
</template>

<style scoped>
.im-tabs{display:flex;gap:6px;flex-wrap:wrap;margin-bottom:10px}
.im-tab{height:28px}
.im-tab.run{background:#3f66f0;color:#fff;border-color:transparent;font-weight:600}
.im-tab.disabled{opacity:.55}
.im-row{display:flex;gap:10px;flex-wrap:wrap;align-items:flex-end}
.im-row .field{min-width:0}
.im-row .field select,.im-row .field input{box-sizing:border-box}
.im-conn-select,.im-schema-select{width:160px}
.im-fmt-select{width:92px}
.im-table-input{width:210px}
.im-checks{display:flex;gap:10px 14px;flex-wrap:wrap;align-items:center;margin-top:10px}
.im-k{font:10px var(--font-mono);color:var(--fg-dim);opacity:.85}
.im-drop{margin-top:10px;cursor:pointer;user-select:none}
.im-drop.over{border-color:var(--accent);background:var(--accent-soft)}
.im-drop-hint{color:var(--accent)}
.im-pick-btn{height:28px;margin-left:4px;vertical-align:middle}
.im-file-info{margin-top:6px;font-size:12px;word-break:break-all}
.im-file-input{display:none}
.im-note{font-size:12px;margin-top:8px;line-height:1.5}
.im-hint{font-size:11.5px;line-height:1.55;margin-top:6px;word-break:break-word}
.im-content{margin-top:12px;padding-top:10px;border-top:1px solid var(--border-soft)}
.im-sec-h{display:flex;align-items:center;gap:6px;flex-wrap:wrap;font-size:12px;font-weight:600;color:var(--fg-muted);margin-bottom:6px}
.im-sec-h .muted{font-weight:400;font-size:11.5px}
.im-ta{width:100%;height:auto;min-height:70px;padding:7px 9px;font:12px/1.55 var(--font-mono);resize:vertical;box-sizing:border-box}
.im-map{margin-top:10px;padding-top:10px;border-top:1px solid var(--border-soft)}
.im-cols-field{max-width:420px}
.im-chips{display:flex;flex-wrap:wrap;gap:5px 7px;margin-bottom:4px}
.im-chip{display:inline-flex;align-items:center;gap:4px;font-size:11px;padding:2px 7px;border-radius:99px;border:1px solid var(--border);background:var(--bg);color:var(--fg-muted);max-width:100%;word-break:break-all}
.im-chip.ok{border-color:color-mix(in srgb,var(--accent) 45%,var(--border));color:var(--fg)}
.im-chip.bad{border-color:color-mix(in srgb,var(--danger) 55%,var(--border));color:var(--bad, var(--danger))}
.im-actions{padding:10px 0 0;border-top:0;border-bottom:0;justify-content:flex-start;flex-wrap:wrap}
.im-bar{height:6px}
.im-pct{font-size:12px;margin-top:4px;line-height:1.5;word-break:break-word}
.im-msg{font-size:12px;margin-top:10px;line-height:1.55;word-break:break-word;white-space:pre-wrap}
.im-msg:empty{display:none}
.im-meta{font-size:11px;margin-top:3px;word-break:break-word}
.im-prev-wrap{overflow:auto;max-height:220px;-webkit-overflow-scrolling:touch}
.im-pre{margin:0;padding:10px 11px;background:var(--muted-2);border-radius:var(--r-md);font:12px/1.6 var(--font-mono);white-space:pre-wrap;word-break:break-word;max-height:220px;overflow:auto}
@media (max-width:720px){
  .im-row{gap:8px}
  .im-row .field{flex:1 1 100%;min-width:0;width:100%}
  .im-row .field .inp{width:100%!important}
  .im-row .btn{min-height:38px}
  .im-row .btn.run{width:100%;justify-content:center}
  .im-pick-btn{min-height:34px}
  .im-actions .btn{flex:1 1 auto;justify-content:center;min-height:38px}
  .im-tabs .btn{flex:1 1 auto;min-height:34px;justify-content:center}
  .im-checks{gap:8px 12px}
  .im-cols-field{max-width:none}
  .im-prev-wrap table.mini{min-width:max-content}
}
</style>
