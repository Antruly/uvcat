<script setup>
import { ref, reactive, computed, watch, onMounted, onBeforeUnmount } from 'vue'
import { S, activeConn, ensureOpen, toast } from '../../../store'
import {
  EXPORT_FORMATS, SQL_MODES, errText, buildSelectSQL, normalizeDelimiter,
  fetchSchemas, fetchObjects, fetchColumns, postExport, requestTableExportSQL,
  downloadBlob, downloadText, copyText, fmtSize
} from './export/exApi'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

const SQL_KINDS = ['mysql', 'mariadb', 'postgres', 'postgresql', 'sqlserver', 'oracle', 'sqlite']
function isSqlConn(c) {
  return !!c && SQL_KINDS.includes(String(c.db || '').toLowerCase())
}

const conns = computed(() => (S.connections || []).filter(isSqlConn))

function preferredConnId() {
  if (props.conn && isSqlConn(props.conn) && props.conn.id) return props.conn.id
  const act = activeConn()
  if (act && isSqlConn(act) && (conns.value.some(c => c.id === act.id))) return act.id
  return (conns.value[0] && conns.value[0].id) || ''
}

const selectedConnId = ref(preferredConnId())
const curConn = computed(() =>
  conns.value.find(c => c.id === selectedConnId.value) || conns.value[0] || null
)

/* ---------- 元数据状态 ---------- */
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
const tables = ref([])
const views = ref([])
const objectsLoading = ref(false)
const objectsError = ref('')
const objectKey = ref('') // t:<name> / v:<name>
const objectName = computed(() => objectKey.value.replace(/^[tv]:/, ''))
const objectType = computed(() => objectKey.value.startsWith('v:') ? 'view' : (objectKey.value.startsWith('t:') ? 'table' : ''))
const objectsCount = computed(() => tables.value.length + views.value.length)
const columns = ref([])
const selectedCols = ref([])
const colsLoading = ref(false)
const colsError = ref('')

let schemaSeq = 0
let objSeq = 0
let colSeq = 0
let previewSeq = 0
let previewTimer = null
let elapsedTimer = null

/* ---------- 导出选项 ---------- */
const format = ref('CSV')
const fmtLower = computed(() => format.value.toLowerCase())
const where = ref('')
const limit = ref('1000')
const bom = ref(true)
const delimiterMap = reactive({ CSV: ',', TXT: '\\t', TSV: '\\t' })
const delimiterValue = computed({
  get: () => delimiterMap[format.value] || '',
  set: v => { delimiterMap[format.value] = v }
})
const showDelimiter = computed(() => ['CSV', 'TXT', 'TSV'].includes(format.value))
const outputPath = ref('')
const batchEnabled = ref(false)
const batchRows = ref('1000')
const sqlUseTableExport = ref(false)
const sqlMode = ref('both')
const sqlDrop = ref(true)
const sqlPreviewOnly = ref(false)

/* ---------- 结果与进度 ---------- */
const busy = ref(false)
const elapsed = ref(0)
const result = reactive({ kind: '', title: '', file: '', meta: '', error: '' })
function clearResult() {
  result.kind = ''
  result.title = ''
  result.file = ''
  result.meta = ''
  result.error = ''
}
function setError(msg) {
  result.kind = 'err'
  result.error = String(msg || '操作失败')
  result.title = ''
  result.file = ''
  result.meta = ''
}
function markExport(ok, info) {
  try {
    window.__uvLastExport = Object.assign({ at: Date.now(), ok: !!ok }, info || {})
  } catch (e) {}
}

/* ---------- 预览 ---------- */
const previewText = ref('')
const previewError = ref('')
const previewLoading = ref(false)

const selectedOrdered = computed(() => {
  const sel = selectedCols.value
  return columns.value.filter(c => sel.includes(c.name)).map(c => c.name)
})

/* ---------- 元数据加载 ---------- */
async function loadSchemas(opts = {}) {
  const seq = ++schemaSeq
  const c = curConn.value
  schemaError.value = ''
  tables.value = []
  views.value = []
  objectKey.value = ''
  objectsError.value = ''
  columns.value = []
  selectedCols.value = []
  colsError.value = ''
  previewText.value = ''
  previewError.value = ''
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
  if (seq === schemaSeq && schema.value) await loadObjects()
}

async function loadObjects() {
  const seq = ++objSeq
  const c = curConn.value
  const sch = schema.value
  objectKey.value = ''
  objectsError.value = ''
  columns.value = []
  selectedCols.value = []
  colsError.value = ''
  previewText.value = ''
  previewError.value = ''
  if (!c || !sch) {
    tables.value = []
    views.value = []
    objectsLoading.value = false
    return
  }
  objectsLoading.value = true
  try {
    const cid = await ensureOpen(c)
    if (seq !== objSeq) return
    const r = await fetchObjects(cid, sch)
    if (seq !== objSeq) return
    tables.value = r.tables
    views.value = r.views
    objectsError.value = r.tablesError || r.viewsError || ''
    if (r.tables.length) objectKey.value = 't:' + r.tables[0]
    else if (r.views.length) objectKey.value = 'v:' + r.views[0]
    else objectKey.value = ''
  } catch (e) {
    if (seq !== objSeq) return
    tables.value = []
    views.value = []
    objectKey.value = ''
    objectsError.value = errText(e)
  } finally {
    if (seq === objSeq) objectsLoading.value = false
  }
  if (seq === objSeq && objectKey.value) await loadColumns()
}

async function loadColumns() {
  const seq = ++colSeq
  const c = curConn.value
  const sch = schema.value
  const name = objectName.value
  columns.value = []
  selectedCols.value = []
  colsError.value = ''
  if (!c || !sch || !name) return
  colsLoading.value = true
  try {
    const cid = await ensureOpen(c)
    if (seq !== colSeq) return
    const arr = await fetchColumns(cid, sch, name)
    if (seq !== colSeq) return
    columns.value = arr
    selectedCols.value = arr.map(x => x.name)
  } catch (e) {
    if (seq !== colSeq) return
    columns.value = []
    selectedCols.value = []
    colsError.value = errText(e)
  } finally {
    if (seq === colSeq) colsLoading.value = false
  }
}

function onConnChange(e) {
  selectedConnId.value = e.target.value
  schemaTouched = false
  loadSchemas({ initial: false })
}
function onSchemaChange(e) {
  schemaTouched = true
  schema.value = e.target.value
  loadObjects()
}
function onObjectChange(e) {
  objectKey.value = e.target.value
  loadColumns()
}
function selectAllCols() { selectedCols.value = columns.value.map(c => c.name) }
function clearAllCols() { selectedCols.value = [] }

/* ---------- 请求构造 ---------- */
function parseNonNegInt(v, label) {
  const s = String(v == null ? '' : v).trim()
  if (s === '') return 0
  if (!/^\d+$/.test(s)) throw new Error(label + ' 必须是非负整数')
  const n = Number(s)
  if (!Number.isFinite(n) || n < 0) throw new Error(label + ' 必须是非负整数')
  return n
}

function buildRequest(cid, opts = {}) {
  const fmt = fmtLower.value
  const eng = curConn.value && curConn.value.db
  const lim = opts.preview ? 5 : parseNonNegInt(limit.value, 'LIMIT')
  const sql = buildSelectSQL({
    engine: eng,
    schema: schema.value,
    table: objectName.value,
    columns: selectedOrdered.value,
    where: where.value,
    limit: lim
  })
  const body = {
    connection_id: cid,
    sql,
    format: fmt,
    schema: schema.value,
    table: objectName.value,
    bom: bom.value
  }
  if (showDelimiter.value) {
    const fallback = fmt === 'csv' ? ',' : '\t'
    const d = normalizeDelimiter(delimiterValue.value, fallback)
    if (d) body.delimiter = d
  }
  if (fmt === 'xlsx' && !opts.preview && lim > 0) body.limit = lim
  if (!opts.preview) {
    const out = outputPath.value.trim()
    if (out) body.output_path = out
    if (batchEnabled.value) {
      body.batch_rows = parseNonNegInt(batchRows.value, 'batch_rows')
    }
  }
  return body
}

function stamp() {
  const d = new Date()
  const p = n => String(n).padStart(2, '0')
  return d.getFullYear() + p(d.getMonth() + 1) + p(d.getDate()) + '_' + p(d.getHours()) + p(d.getMinutes()) + p(d.getSeconds())
}
function sqlDumpName() {
  const s = String(schema.value || 'db').replace(/[^\w\-]+/g, '_')
  const t = String(objectName.value || 'database').replace(/[^\w\-]+/g, '_')
  return s + '_' + t + '_' + sqlMode.value + '_' + stamp() + '.sql'
}

/* ---------- 预览 ---------- */
function schedulePreview() {
  if (previewTimer) clearTimeout(previewTimer)
  previewTimer = setTimeout(() => { previewTimer = null; runPreview() }, 320)
}

async function runPreview() {
  const seq = ++previewSeq
  const c = curConn.value
  const sch = schema.value
  const name = objectName.value
  const fmt = format.value
  if (!c || !sch || !name) {
    previewText.value = ''
    previewError.value = ''
    previewLoading.value = false
    return
  }
  previewLoading.value = true
  previewError.value = ''
  try {
    if (fmt === 'SQL' && sqlUseTableExport.value) {
      if (objectType.value !== 'table') {
        throw new Error('视图不支持整表 SQL 导出（/api/table/export_sql 仅基表）')
      }
      const cid = await ensureOpen(c)
      if (seq !== previewSeq) return
      const j = await requestTableExportSQL({
        connection_id: cid, schema: sch, tables: [name],
        mode: sqlMode.value, drop: sqlDrop.value, preview: true
      })
      if (seq !== previewSeq) return
      const content = String(j.content || '')
      previewText.value = content || '（SQL 导出预览为空）'
    } else {
      const cid = await ensureOpen(c)
      if (seq !== previewSeq) return
      const body = buildRequest(cid, { preview: true })
      if (fmt === 'XLSX') {
        const r = await postExport('/api/export/xlsx', body, { binary: true, fallbackName: name + '.xlsx' })
        if (seq !== previewSeq) return
        previewText.value = '（二进制 xlsx：sheet1 · 列头 + 数据，实际 ' + r.bytes + ' 字节，由 /api/export/xlsx 生成）'
      } else if (fmt === 'DBF') {
        const r = await postExport('/api/export', body, { binary: true, fallbackName: name + '.dbf' })
        if (seq !== previewSeq) return
        previewText.value = '（dBase III：C/N/D/L 字段、定长记录、0x1A EOF；实际 ' + r.bytes + ' 字节）'
      } else {
        const r = await postExport('/api/export', body, { binary: true, fallbackName: name + '.' + fmtLower.value })
        if (seq !== previewSeq) return
        let txt = await r.blob.text()
        txt = txt.replace(/^﻿/, '')
        if (txt.length > 6000) txt = txt.slice(0, 6000) + '\n…（预览已截断）'
        previewText.value = txt || '（查询结果为空）'
      }
    }
  } catch (e) {
    if (seq !== previewSeq) return
    previewText.value = ''
    previewError.value = errText(e)
    try { window.__uvLastExportPreviewError = { at: Date.now(), format: format.value, error: previewError.value } } catch (err) {}
  } finally {
    if (seq === previewSeq) previewLoading.value = false
  }
}

async function copyPreview() {
  if (!previewText.value) return
  const ok = await copyText(previewText.value)
  if (ok) toast('已复制导出预览')
  else toast('复制失败', 'i-x')
}

/* ---------- 执行导出 ---------- */
function startElapsedTimer() {
  stopElapsedTimer()
  const t0 = Date.now()
  elapsed.value = 0
  elapsedTimer = setInterval(() => { elapsed.value = Date.now() - t0 }, 120)
}
function stopElapsedTimer() {
  if (elapsedTimer) { clearInterval(elapsedTimer); elapsedTimer = null }
}

async function doExport() {
  if (busy.value) return
  clearResult()
  const c = curConn.value
  const sch = schema.value
  const name = objectName.value
  const fmt = format.value
  if (!c || !sch || !name) {
    toast('请选择连接、数据库与表', 'i-x')
    return
  }
  const sqlDump = fmt === 'SQL' && sqlUseTableExport.value
  if (sqlDump && objectType.value !== 'table') {
    setError('视图不支持整表 SQL 导出（/api/table/export_sql 仅基表）')
    toast('导出失败：视图不支持整表 SQL 导出', 'i-x')
    return
  }
  const out = outputPath.value.trim()
  if (out && (fmt === 'XLSX' || sqlDump)) {
    setError('当前接口不支持 output_path，请清空「输出路径」后以下载方式导出')
    toast('导出失败：当前接口不支持 output_path', 'i-x')
    return
  }
  busy.value = true
  startElapsedTimer()
  try {
    if (sqlDump) {
      const cid = await ensureOpen(c)
      const previewOnly = sqlPreviewOnly.value
      const j = await requestTableExportSQL({
        connection_id: cid, schema: sch, tables: [name],
        mode: sqlMode.value, drop: sqlDrop.value, preview: previewOnly
      })
      const content = String(j.content || '')
      const bytes = (j.bytes != null) ? Number(j.bytes) : new Blob([content]).size
      if (previewOnly) {
        previewText.value = content.length > 6000 ? content.slice(0, 6000) + '\n…（预览已截断）' : content
        previewError.value = ''
        result.kind = 'ok'
        result.title = '预览完成'
        result.file = ''
        result.meta = (j.tables != null ? j.tables + ' 张表' : '0 张表') +
          ' · ' + (j.rows != null ? j.rows + ' 行' : '0 行') +
          ' · ' + fmtSize(bytes) + '（' + Number(bytes).toLocaleString() + ' 字节）'
        markExport(true, {
          kind: 'sql_preview', format: fmt, schema: sch, table: name,
          filename: '', bytes, rows: j.rows, tables: j.tables, mode: sqlMode.value
        })
        toast('SQL 预览已生成')
      } else {
        const fname = sqlDumpName()
        downloadText(fname, content)
        result.kind = 'ok'
        result.title = '导出完成'
        result.file = fname
        result.meta = (j.tables != null ? j.tables + ' 张表 · ' : '') +
          (j.rows != null ? j.rows + ' 行 · ' : '') +
          fmtSize(bytes) + '（已开始下载）' +
          (bytes >= 1024 ? ' · ' + Number(bytes).toLocaleString() + ' 字节' : '')
        markExport(true, {
          kind: 'download', format: fmt, schema: sch, table: name,
          filename: fname, bytes, rows: j.rows, tables: j.tables, mode: sqlMode.value
        })
        toast('导出完成：' + fname)
      }
    } else {
      const cid = await ensureOpen(c)
      const body = buildRequest(cid, { preview: false })
      const isXlsx = fmt === 'XLSX'
      const url = isXlsx ? '/api/export/xlsx' : '/api/export'
      const r = await postExport(url, body, {
        binary: true,
        expectJson: !!body.output_path,
        fallbackName: name + '.' + fmt.toLowerCase()
      })
      if (r.json) {
        const j = r.json
        const bytes = j.bytes != null ? Number(j.bytes) : 0
        result.kind = 'ok'
        result.title = '导出完成（服务端落盘）'
        result.file = j.output_path || ''
        result.meta = 'rows=' + (j.rows != null ? j.rows : '?') +
          ' · bytes=' + bytes + '（' + fmtSize(bytes) + '）' +
          ' · truncated=' + (j.truncated ? 'true' : 'false')
        markExport(true, {
          kind: 'output_path', format: fmt, schema: sch, table: name,
          filename: j.output_path || '', bytes, rows: j.rows,
          truncated: !!j.truncated, contentType: 'application/json'
        })
        toast('导出完成：' + (j.output_path || name))
      } else {
        downloadBlob(r.filename, r.blob)
        let meta = fmtSize(r.bytes) + '（已开始下载）'
        if (r.bytes >= 1024) meta += ' · ' + Number(r.bytes).toLocaleString() + ' 字节'
        if (r.truncated) meta += ' · 已截断（X-Uvcat-Truncated=true）'
        if (isXlsx && r.truncatedCells && r.truncatedCells !== '0') meta += ' · 截断单元格=' + r.truncatedCells
        result.kind = 'ok'
        result.title = '导出完成'
        result.file = r.filename
        result.meta = meta
        markExport(true, {
          kind: 'download', format: fmt, schema: sch, table: name,
          filename: r.filename, bytes: r.bytes, contentType: r.contentType || '',
          truncated: r.truncated, truncatedCells: r.truncatedCells || ''
        })
        toast('导出完成：' + r.filename)
      }
    }
  } catch (e) {
    const msg = errText(e)
    setError(msg)
    markExport(false, { format: fmt, schema: sch, table: name, error: msg, kind: 'error' })
    toast('导出失败：' + msg, 'i-x')
  } finally {
    stopElapsedTimer()
    busy.value = false
  }
}

/* ---------- 监听 ---------- */
watch(() => props.conn && props.conn.id, (id, old) => {
  if (!id || id === old) return
  if (conns.value.some(c => c.id === id) && selectedConnId.value !== id) {
    selectedConnId.value = id
    schemaTouched = false
    loadSchemas({ initial: false })
  }
})

watch(conns, (list) => {
  if (!list.length) {
    selectedConnId.value = ''
    schemaList.value = []
    schema.value = ''
    tables.value = []
    views.value = []
    objectKey.value = ''
    columns.value = []
    selectedCols.value = []
    previewText.value = ''
    previewError.value = ''
    initialLoading.value = false
    return
  }
  if (!list.some(c => c.id === selectedConnId.value)) {
    selectedConnId.value = (props.conn && list.some(c => c.id === props.conn.id)) ? props.conn.id : list[0].id
    schemaTouched = false
    loadSchemas({ initial: true })
  }
})

watch(
  () => [
    selectedConnId.value,
    schema.value,
    objectKey.value,
    format.value,
    selectedOrdered.value.join('\u0001'),
    where.value,
    delimiterMap[format.value],
    sqlUseTableExport.value,
    sqlMode.value,
    sqlDrop.value
  ],
  () => { schedulePreview() }
)

onMounted(() => {
  if (conns.value.length) {
    if (!conns.value.some(c => c.id === selectedConnId.value)) selectedConnId.value = preferredConnId()
    loadSchemas({ initial: true })
  }
})

onBeforeUnmount(() => {
  if (previewTimer) { clearTimeout(previewTimer); previewTimer = null }
  stopElapsedTimer()
  previewSeq++
  schemaSeq++
  objSeq++
  colSeq++
})
</script>

<template>
  <div class="pane active" :data-tab="tab && tab.id" role="tabpanel">
    <div class="pane-body">
      <div v-if="initialLoading" class="muted">加载中…</div>

      <template v-else-if="conns.length">
        <div class="card">
          <div class="card-h">
            <svg class="ic"><use href="#i-down"/></svg>导出
            <span class="muted">POST /api/export · /api/export/xlsx</span>
            <span class="spacer"></span>
            <span class="muted">{{ schema || '—' }} · {{ objectName || '—' }}</span>
          </div>
          <div class="card-b">
            <div class="ex-row">
              <label class="field">连接
                <select class="inp" id="exConn" :value="selectedConnId" :disabled="busy" @change="onConnChange">
                  <option v-for="c in conns" :key="c.id" :value="c.id">{{ c.name }} · {{ c.db }}</option>
                </select>
              </label>
              <label class="field">数据库
                <select class="inp" id="exSchema" :value="schema" :disabled="schemasLoading || busy" @change="onSchemaChange">
                  <option v-if="schemasLoading" value="">加载中…</option>
                  <option v-else-if="!schemaList.length" value="">{{ schemaError || '无' }}</option>
                  <option v-for="x in schemaList" :key="x" :value="x">{{ x }}</option>
                </select>
              </label>
              <label class="field">表 / 视图
                <select class="inp" id="exTable" :value="objectKey" :disabled="objectsLoading || busy" @change="onObjectChange">
                  <option v-if="objectsLoading" value="">加载中…</option>
                  <option v-else-if="!objectsCount" value="">{{ objectsError || '无表' }}</option>
                  <optgroup v-if="tables.length" label="表">
                    <option v-for="n in tables" :key="'t:' + n" :value="'t:' + n">{{ n }}</option>
                  </optgroup>
                  <optgroup v-if="views.length" label="视图">
                    <option v-for="n in views" :key="'v:' + n" :value="'v:' + n">{{ n }}</option>
                  </optgroup>
                </select>
              </label>
              <label class="field">格式
                <select class="inp" id="exFmt" v-model="format" :disabled="busy">
                  <option v-for="f in EXPORT_FORMATS" :key="f" :value="f">{{ f }}</option>
                </select>
              </label>
            </div>

            <div class="ex-row" style="margin-top:10px">
              <label class="field ex-where">筛选条件 WHERE（可选）
                <input class="inp" id="exWhere" v-model="where" placeholder="例如 status = 1 或 created_at > '2026-01-01'">
              </label>
              <label class="field">行数上限
                <input class="inp" id="exLimit" v-model="limit" style="width:120px" inputmode="numeric" placeholder="1000">
              </label>
              <label class="sw"><input type="checkbox" id="exBom" v-model="bom">CSV BOM</label>
              <label class="field" id="exDelimWrap" v-show="showDelimiter">分隔符
                <input class="inp" v-model="delimiterValue" style="width:110px" placeholder="默认 , 或 \t">
              </label>
              <label class="field">输出路径（output_path，可选）
                <input class="inp" id="exOut" v-model="outputPath" style="width:190px" placeholder="留空则浏览器下载">
              </label>
              <label class="sw" title="后端 /api/export 始终输出列头"><input type="checkbox" id="exHdr" :checked="true" disabled>表头</label>
              <label class="sw" title="按 batch_rows 分批读取/写出"><input type="checkbox" id="exBatch" v-model="batchEnabled">分批（batch_rows）</label>
              <label v-if="batchEnabled" class="field">batch_rows
                <input class="inp" id="exBatchRows" v-model="batchRows" style="width:100px" inputmode="numeric">
              </label>
            </div>

            <div v-if="objectsError && objectsCount" class="ex-hint" style="color:var(--warn)">视图/表列表读取提示：{{ objectsError }}</div>
            <div v-if="schemaError" class="ex-hint" style="color:var(--bad, var(--danger))">读取库列表失败：{{ schemaError }}</div>

            <div class="ex-sec">
              <span>列选择
                <span class="muted">（{{ columns.length ? selectedOrdered.length + ' / ' + columns.length + ' 列' : (colsLoading ? '加载中…' : '未读取到列') }}；未选 = 全部列 *）</span>
              </span>
              <span class="spacer"></span>
              <button class="btn ghost ex-mini" type="button" :disabled="!columns.length || busy" @click="selectAllCols">全选</button>
              <button class="btn ghost ex-mini" type="button" :disabled="!columns.length || busy" @click="clearAllCols">清空</button>
            </div>
            <div v-if="colsError" class="ex-hint" style="color:var(--bad, var(--danger))">读取列信息失败：{{ colsError }}</div>
            <div v-if="columns.length" id="exCols" class="ex-cols">
              <label v-for="col in columns" :key="col.name" class="ex-col">
                <input type="checkbox" :value="col.name" v-model="selectedCols" :disabled="busy">
                <span class="mono">{{ col.name }}</span>
                <span v-if="col.column_type || col.data_type" class="ex-col-type">{{ col.column_type || col.data_type }}</span>
              </label>
            </div>
            <div v-else-if="!colsLoading && objectName && !colsError" class="ex-hint muted">未读取到列（可能对象不存在或无列权限）</div>

            <div v-if="format === 'SQL'" class="ex-sqlopts">
              <div class="ex-sec" style="margin-bottom:6px"><span>SQL 导出选项</span></div>
              <div class="ex-row">
                <label class="sw"><input type="checkbox" id="exSqlTable" v-model="sqlUseTableExport">整表结构/数据导出（/api/table/export_sql）</label>
                <template v-if="sqlUseTableExport">
                  <label class="field">导出内容
                    <select class="inp" id="exSqlMode" v-model="sqlMode">
                      <option v-for="m in SQL_MODES" :key="m[0]" :value="m[0]">{{ m[1] }}</option>
                    </select>
                  </label>
                  <label class="sw"><input type="checkbox" id="exSqlDrop" v-model="sqlDrop">DROP TABLE</label>
                  <label class="sw"><input type="checkbox" id="exSqlPreview" v-model="sqlPreviewOnly">仅预览（前 12 行/表，不下载）</label>
                </template>
              </div>
              <div class="muted ex-hint">
                不勾选：POST /api/export format=sql 逐行输出 INSERT（应用列选择 / WHERE / LIMIT）；勾选：POST /api/table/export_sql 输出整表结构/数据 SQL 文件（仅基表，忽略列选择 / WHERE / LIMIT，不支持 output_path）。
              </div>
            </div>

            <div id="exMsg" class="ex-msg">
              <div v-if="busy" class="ex-busy">
                <span class="muted">正在导出 {{ objectName || '…' }} 为 {{ format }} …</span>
                <span v-if="elapsed" class="muted">{{ (elapsed / 1000).toFixed(1) }}s</span>
                <div class="bar ex-bar"><i></i></div>
              </div>
              <template v-else-if="result.kind === 'ok'">
                <span style="color:var(--good, var(--accent))">{{ result.title }}</span>{{ ' ' }}<span v-if="result.file" class="mono">{{ result.file }}</span><span v-if="result.meta"> · {{ result.meta }}</span>
              </template>
              <span v-else-if="result.kind === 'err'" style="color:var(--bad, var(--danger))">导出失败：{{ result.error }}</span>
            </div>
          </div>
        </div>

        <div class="card">
          <div class="card-h">
            <svg class="ic"><use href="#i-tb"/></svg>预览（前 5 行）
            <span v-if="previewLoading" class="muted">加载中…</span>
            <span class="spacer"></span>
            <span class="muted">{{ format === 'SQL' && sqlUseTableExport ? '整表 SQL 结构导出预览（/api/table/export_sql）' : (format === 'XLSX' ? '实时 /api/export/xlsx 前 5 行' : '实时 /api/export 前 5 行') }}</span>
          </div>
          <div class="card-b">
            <div v-if="previewError" class="ex-prev-err mono" style="color:var(--bad, var(--danger))">预览失败：{{ previewError }}</div>
            <pre class="mono ex-pre" id="exPre">{{ previewText || (previewLoading ? '正在加载预览…' : '（选择连接、数据库与表后自动预览前 5 行）') }}</pre>
          </div>
          <div class="preview-actions ex-actions">
            <button class="btn ghost" id="exCopy" type="button" :disabled="!previewText || busy" @click="copyPreview">
              <svg class="ic"><use href="#i-copy"/></svg>复制预览
            </button>
            <button class="btn ghost" type="button" :disabled="previewLoading || busy" @click="runPreview">
              <svg class="ic"><use href="#i-refresh"/></svg>刷新预览
            </button>
            <button class="btn run" id="exGo" type="button" :disabled="busy" :class="{ disabled: busy }" @click="doExport">
              <svg class="ic"><use href="#i-down"/></svg>导出
            </button>
          </div>
        </div>
      </template>

      <div v-else class="card">
        <div class="card-b">当前没有已接入后台的 SQL 连接，无法导出。</div>
      </div>
    </div>
  </div>
</template>

<style scoped>
.ex-row{display:flex;gap:10px;flex-wrap:wrap;align-items:flex-end}
.ex-row .field{min-width:0}
.ex-row .ex-where{flex:1 1 300px;min-width:280px}
.ex-row .field select,.ex-row .field input{box-sizing:border-box}
.ex-hint{font-size:11.5px;line-height:1.5;margin-top:6px;word-break:break-word}
.ex-mini{height:24px;padding:0 8px;font-size:11px}
.ex-sec{display:flex;align-items:center;gap:8px;flex-wrap:wrap;font-size:12px;font-weight:600;color:var(--fg-muted);margin:12px 0 6px}
.ex-sec .muted{font-weight:400;font-size:11.5px}
.ex-cols{display:flex;flex-wrap:wrap;gap:6px 10px;padding:8px 10px;border:1px solid var(--border-soft);border-radius:var(--r-md);background:var(--muted-2);max-height:150px;overflow:auto}
.ex-col{display:inline-flex;align-items:center;gap:5px;font-size:11.5px;color:var(--fg-muted);min-width:0;cursor:pointer}
.ex-col input{accent-color:var(--accent);flex:none;margin:0}
.ex-col-type{font:10px var(--font-mono);color:var(--fg-dim)}
.ex-sqlopts{margin-top:12px;padding-top:10px;border-top:1px solid var(--border-soft)}
.ex-msg{font-family:var(--font-mono);font-size:12px;margin-top:10px;line-height:1.55;word-break:break-word;white-space:pre-wrap}
.ex-msg:empty{display:none}
.ex-busy{display:flex;flex-direction:column;gap:5px}
.ex-bar{min-width:0;width:100%;max-width:320px}
.ex-bar i{width:35%;animation:exIndet 1.1s ease-in-out infinite}
@keyframes exIndet{0%{margin-left:0}50%{margin-left:65%}100%{margin-left:0}}
.ex-pre{margin:0;white-space:pre-wrap;font-size:12px;font-family:var(--font-mono);max-height:280px;overflow:auto;word-break:break-word}
.ex-prev-err{margin-bottom:8px;font-size:12px;line-height:1.5;word-break:break-word}
@media (max-width:720px){
  .ex-row{gap:8px}
  .ex-row .field,.ex-row .ex-where{flex:1 1 100%;min-width:0;width:100%}
  .ex-row .field .inp,.ex-row .ex-where .inp{width:100%!important}
  .ex-row .btn.run{width:100%;justify-content:center;min-height:40px}
  .ex-actions{flex-wrap:wrap;gap:6px}
  .ex-actions .btn{flex:1 1 auto;justify-content:center;min-height:38px}
  .ex-actions .btn.run{flex:1 1 100%;min-height:40px}
  .ex-sec{gap:6px}
  .ex-sec .spacer{display:none}
  .ex-col{font-size:12px;padding:2px 0}
}
</style>
