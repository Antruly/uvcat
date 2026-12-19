<script setup>
import { ref, reactive, computed, watch, onMounted, onBeforeUnmount, nextTick } from 'vue'
import { S, ensureOpen, toast } from '../../../store'
import {
  MODES, PREVIEW_MAX_ROWS,
  txt, asDate, fmtDateTime, fileNameFor, exportSql, annotatePreview,
  clipPreview, fmtErr, engineOf, engineName, connLabel, defaultSchema,
  isDumpConn, fetchSchemas, fetchTableList, fetchColumns,
  downloadText, copyText, previewNotice
} from './sqldump/sqldumpApi'
import JobPanel from './jobs/JobPanel.vue'
import { startJob, waitJob, downloadJob } from './jobs/jobApi'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })
const jobsRef = ref(null)

let alive = true
let started = false
let seqDbs = 0
let seqTables = 0
let seqPreview = 0
let colsSeq = 0

/* ---------- 连接（与参考页一致：不列出 Redis；MongoDB 保留以展示真实不支持错误） ---------- */
const conns = computed(() => {
  const base = (S.connections || []).filter(c => c && c.id && isDumpConn(c))
  if (props.conn && props.conn.id && isDumpConn(props.conn) && !base.some(c => c.id === props.conn.id)) {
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
  try {
    if (S.treeCurDb && S.treeCurDb.connId) {
      const f = list.find(c => c.id === S.treeCurDb.connId)
      if (f) return f
    }
  } catch (e) {}
  if (S.curConnId) {
    const f = list.find(c => c.id === S.curConnId)
    if (f) return f
  }
  return list[0]
}

/* ---------- 状态 ---------- */
const st = reactive({
  connId: '',
  schemas: [],
  schema: '',
  schemaState: 'idle', // idle | loading | ready | error | empty
  engineTag: 'SQL',
  tables: [],          // [{ name, rows, type, engine, comment, collection }]
  selTables: {},
  tableCols: {},       // { tableName: columnCount }
  tableLoading: false,
  tableError: '',
  mode: 'both',
  drop: true,
  preview: '',
  previewMeta: '',
  previewErr: '',
  downloading: false,
  copying: false,
  actionError: ''
})

const selectedTables = computed(() => st.tables.filter(t => !!st.selTables[t.name]).map(t => t.name))

const dbPlaceholder = computed(() => {
  if (st.schemaState === 'loading') return '加载中…'
  if (st.schemaState === 'error') return '—'
  if (st.schemaState === 'empty') return '（无库/模式）'
  if (!conns.value.length) return '—'
  return '—'
})

function tableMetaText(t) {
  const cols = st.tableCols[t.name]
  const colsTxt = (cols == null ? '—' : String(cols)) + ' 列'
  const rowsTxt = (t.rows == null ? '—' : String(t.rows)) + ' 行'
  return colsTxt + ' · ' + rowsTxt
}

function clearSelection() {
  for (const k of Object.keys(st.selTables)) delete st.selTables[k]
}

function selectTables(names) {
  clearSelection()
  ;(names || []).forEach(n => { st.selTables[n] = true })
}

function exportOpts() {
  const conn = findConn(st.connId)
  return {
    engine: conn ? engineOf(conn) : 'mysql',
    schema: st.schema,
    tables: selectedTables.value.slice(),
    mode: st.mode,
    drop: !!st.drop,
    conn: conn
  }
}

function resetTablesView() {
  st.tables = []
  clearSelection()
  st.tableCols = {}
  st.tableError = ''
  st.preview = ''
  st.previewMeta = ''
  st.previewErr = ''
  st.actionError = ''
}

/* ---------- 元数据：库列表 / 表列表 / 列数 ---------- */
async function loadColumnCounts(cid, schema, my, infos) {
  const token = ++colsSeq
  if (!infos || !infos.length) return
  const list = infos.filter(t => !t.collection)
  if (!list.length) return
  let idx = 0
  const runOne = async () => {
    while (idx < list.length) {
      if (!alive || token !== colsSeq || my !== seqTables) return
      const t = list[idx++]
      try {
        const cols = await fetchColumns(cid, schema, t.name)
        if (!alive || token !== colsSeq || my !== seqTables) return
        st.tableCols[t.name] = cols.length
      } catch (e) {
        /* 列数只用于列表展示，失败时保留「— 列」占位 */
      }
    }
  }
  const workers = Math.min(6, list.length)
  await Promise.all(Array.from({ length: workers }, runOne))
}

async function fillDbs(keepSchema) {
  const conn = findConn(st.connId)
  const prevSchema = st.schema
  const myDb = ++seqDbs
  ++seqTables
  ++seqPreview
  ++colsSeq
  st.schemas = []
  st.schema = ''
  st.schemaState = 'loading'
  st.engineTag = conn ? engineName(conn) : 'SQL'
  resetTablesView()
  st.tableLoading = true
  if (!conn) {
    st.schemaState = conns.value.length ? 'error' : 'idle'
    st.tableLoading = false
    if (conns.value.length) st.tableError = '未找到所选连接'
    return
  }
  try {
    const cid = txt(await ensureOpen(conn))
    if (!alive || myDb !== seqDbs) return
    const names = await fetchSchemas(cid, conn)
    if (!alive || myDb !== seqDbs) return
    st.schemas = names
    const def = keepSchema && prevSchema && names.indexOf(prevSchema) >= 0
      ? prevSchema
      : defaultSchema(conn, names, S.treeCurDb)
    st.schema = def
    st.schemaState = names.length ? 'ready' : 'empty'
    st.engineTag = engineName(conn)
    if (!names.length) {
      st.tableLoading = false
      return
    }
    await fillTables()
  } catch (e) {
    if (!alive || myDb !== seqDbs) return
    const msg = fmtErr(e)
    st.schemaState = 'error'
    st.tableLoading = false
    st.tableError = '读取数据库列表失败：' + msg
    st.tables = []
    clearSelection()
    st.tableCols = {}
    st.preview = ''
    st.previewMeta = ''
    st.previewErr = ''
  }
}

async function fillTables() {
  const conn = findConn(st.connId)
  const db = st.schema
  const my = ++seqTables
  ++seqPreview
  ++colsSeq
  st.tables = []
  clearSelection()
  st.tableCols = {}
  st.tableError = ''
  st.preview = ''
  st.previewMeta = ''
  st.previewErr = ''
  st.actionError = ''
  if (!conn || !db) {
    st.tableLoading = false
    return
  }
  st.tableLoading = true
  try {
    const cid = txt(await ensureOpen(conn))
    if (!alive || my !== seqTables || st.connId !== conn.id || st.schema !== db) return
    const infos = await fetchTableList(cid, conn, db)
    if (!alive || my !== seqTables || st.connId !== conn.id || st.schema !== db) return
    st.tableLoading = false
    st.tables = infos
    selectTables(infos.map(t => t.name))
    if (!infos.length) {
      st.preview = ''
      st.previewMeta = ''
      return
    }
    loadColumnCounts(cid, db, my, infos)
    await refreshPreview()
  } catch (e) {
    if (!alive || my !== seqTables) return
    st.tableLoading = false
    st.tables = []
    clearSelection()
    st.tableCols = {}
    st.tableError = '读取表列表失败：' + fmtErr(e)
    st.preview = ''
    st.previewMeta = ''
    st.previewErr = ''
  }
}

/* ---------- 预览 / 复制 / 下载 ---------- */
async function refreshPreview() {
  const o = exportOpts()
  const my = ++seqPreview
  const startedAt = new Date()
  st.actionError = ''
  st.previewErr = ''
  if (!o.conn || !o.tables.length || !o.schema) {
    st.preview = ''
    st.previewMeta = ''
    return
  }
  st.previewMeta = '正在从后台生成预览…'
  st.preview = '正在读取后台导出内容…'
  try {
    const cid = txt(await ensureOpen(o.conn))
    if (!alive || my !== seqPreview) return
    const j = await exportSql(cid, {
      schema: o.schema,
      tables: o.tables,
      mode: o.mode,
      drop: o.drop,
      preview: true
    })
    if (!alive || my !== seqPreview) return
    const full = txt(j.content)
    const maxRows = Number(j.preview_rows_per_table != null ? j.preview_rows_per_table : PREVIEW_MAX_ROWS)
    const annotated = annotatePreview(full, maxRows)
    const clipped = clipPreview(annotated)
    const when = asDate(j.generated_at, startedAt)
    const fn = fileNameFor(o.schema, o.tables, o.mode, when)
    const tableCount = Number(j.tables != null ? j.tables : o.tables.length) || 0
    const notice = previewNotice(j)
    st.preview = clipped.text
    st.previewMeta = '导出时间：' + fmtDateTime(when) + ' · ' + tableCount + ' 张表 · 预览 ' +
      clipped.lines + ' 行 / ' + clipped.bytes.toLocaleString() + ' 字节 · ' + fn +
      (notice ? ' · ' + notice : '')
  } catch (e) {
    if (!alive || my !== seqPreview) return
    const msg = fmtErr(e)
    st.previewErr = msg
    st.preview = ''
    st.previewMeta = '导出时间：' + fmtDateTime(startedAt) + ' · 后台导出失败：' + msg
    st.actionError = msg
  }
}

async function runTableSqlJob(modeLabel) {
  const o = exportOpts()
  if (!o.conn) {
    st.actionError = '未找到连接'
    toast('导出失败：未找到连接', 'i-x')
    return null
  }
  if (!o.tables.length) {
    toast('请至少选择一张表', 'i-x')
    return null
  }
  st.actionError = ''
  const cid = txt(await ensureOpen(o.conn))
  const j = await startJob({
    kind: 'export',
    subtype: 'table_sql',
    connection_id: cid,
    schema: o.schema,
    tables: o.tables,
    mode: o.mode,
    drop: !!o.drop,
    preview: false
  })
  if (!j || j.ok === false || !j.job_id) {
    throw new Error((j && (j.error || j.message)) || '启动导出任务失败')
  }
  await nextTick()
  if (jobsRef.value) jobsRef.value.refreshNow()
  toast(modeLabel + '任务已创建：' + j.job_id + '（后台执行中）')
  const fin = await waitJob(j.job_id, { timeout: 300000, interval: 300 })
  if (!fin || fin.state !== 'done') {
    const msg = (fin && fin.error) || ((fin && fin.result && fin.result.error) || '导出失败')
    throw new Error(msg)
  }
  const r = await downloadJob(j.job_id)
  if (!r.ok) throw new Error('下载导出结果失败（HTTP ' + r.status + '）')
  const blob = await r.blob()
  return { job: fin, blob, content: await blob.text() }
}

async function copySql() {
  if (st.copying) return
  const o = exportOpts()
  if (!o.conn) {
    st.actionError = '未找到连接'
    toast('复制失败：未找到连接', 'i-x')
    return
  }
  if (!o.tables.length) {
    toast('请至少选择一张表', 'i-x')
    return
  }
  st.copying = true
  st.actionError = ''
  try {
    const res = await runTableSqlJob('复制 SQL')
    if (!res) return
    const ok = await copyText(res.content)
    if (!ok) throw new Error('复制失败（浏览器不允许写入剪贴板）')
    toast('已复制完整 SQL 内容（' + res.content.length.toLocaleString() + ' 字符）', 'i-copy')
  } catch (e) {
    if (!alive) return
    const msg = fmtErr(e)
    st.actionError = msg
    toast('复制失败：' + msg, 'i-x')
  } finally {
    if (alive) st.copying = false
  }
}

async function download() {
  if (st.downloading) return
  const o = exportOpts()
  if (!o.tables.length) {
    toast('请至少选择一张表', 'i-x')
    return
  }
  if (!o.conn) {
    st.actionError = '未找到连接'
    toast('导出失败：未找到连接', 'i-x')
    return
  }
  st.downloading = true
  st.actionError = ''
  try {
    const res = await runTableSqlJob('导出 SQL')
    if (!res) return
    const { job, content } = res
    const when = asDate((job.finished_at_ms ? new Date(job.finished_at_ms) : new Date()), new Date())
    const fn = fileNameFor(o.schema, o.tables, o.mode, when)
    const info = downloadText(fn, content)
    if (info) {
      info.generatedAt = fmtDateTime(when)
      info.tables = Number((job.result && job.result.tables) || o.tables.length) || 0
      info.rows = Number((job.result && job.result.rows) || 0)
    }
    toast('已导出 SQL 文件：' + ((job.result && job.result.tables) != null ? job.result.tables : o.tables.length) + ' 张表 → ' + fn +
      '（' + fmtDateTime(when) + '）', 'i-down')
  } catch (e) {
    if (!alive) return
    const msg = fmtErr(e)
    st.actionError = msg
    toast('导出失败：' + msg, 'i-x')
  } finally {
    if (alive) st.downloading = false
  }
}

/* ---------- 交互 ---------- */
function onConnChange(val) {
  if (st.connId === val) return
  st.connId = val || ''
  fillDbs()
}

function onDbChange(val) {
  const next = val || ''
  if (st.schema === next) return
  st.schema = next
  fillTables()
}

function onModeChange(val) {
  const next = val || 'both'
  if (st.mode === next) return
  st.mode = next
  refreshPreview()
}

function onDropChange(checked) {
  const next = !!checked
  if (st.drop === next) return
  st.drop = next
  refreshPreview()
}

function onTableToggle(name, checked) {
  st.selTables[name] = !!checked
  refreshPreview()
}

function selectAll() {
  st.tables.forEach(t => { st.selTables[t.name] = true })
  refreshPreview()
}

function selectNone() {
  st.tables.forEach(t => { st.selTables[t.name] = false })
  refreshPreview()
}

function onRefresh() {
  if (!conns.value.length) return
  const c = findConn(st.connId) || pickConn()
  if (c && st.connId !== c.id) st.connId = c.id
  fillDbs(true)
  toast('已刷新导出预览', 'i-refresh')
}

function initPage() {
  if (started || !conns.value.length) return
  started = true
  const c = findConn(st.connId) || pickConn()
  if (!c) return
  st.connId = c.id
  fillDbs()
}

watch(() => conns.value.map(c => c.id).join('|'), () => {
  if (!alive) return
  if (!conns.value.length) {
    started = false
    st.connId = ''
    st.schemas = []
    st.schema = ''
    st.schemaState = 'idle'
    st.engineTag = 'SQL'
    st.tables = []
    st.selTables = {}
    st.tableCols = {}
    st.tableLoading = false
    st.tableError = ''
    st.preview = ''
    st.previewMeta = ''
    st.previewErr = ''
    st.actionError = ''
    ++seqDbs; ++seqTables; ++seqPreview; ++colsSeq
    return
  }
  if (!started) {
    initPage()
    return
  }
  if (!findConn(st.connId)) {
    started = false
    initPage()
  }
})

watch(() => (props.conn && props.conn.id) || '', (id) => {
  if (!alive || !started || !id) return
  if (st.connId === id || !findConn(id)) return
  st.connId = id
  fillDbs()
})

onMounted(() => {
  alive = true
  initPage()
})

onBeforeUnmount(() => {
  alive = false
  ++seqDbs
  ++seqTables
  ++seqPreview
  ++colsSeq
})
</script>

<template>
  <div class="pane active" role="tabpanel" :data-tab="tab && tab.id">
    <div class="pane-body">
      <div class="card">
        <div class="card-h">
          <svg class="ic" aria-hidden="true"><use href="#i-down"/></svg>导出 SQL 文件
          <span class="muted">数据库 / 表导出 · 结构 / 结构+数据 / 仅数据</span>
          <span class="spacer"></span>
          <span class="idx-engine" id="sqldEngineTag">{{ st.engineTag }}</span>
        </div>
        <div class="card-b">
          <div class="sqld-row">
            <label class="fld">连接
              <select class="inp" id="sqldConn" :value="st.connId" :disabled="!conns.length" @change="onConnChange($event.target.value)">
                <option v-if="!conns.length" value="">—</option>
                <option v-for="c in conns" :key="c.id" :value="c.id">{{ connLabel(c) }}</option>
              </select>
            </label>
            <label class="fld">数据库 / Schema
              <select class="inp" id="sqldDb" :value="st.schema" :disabled="!st.schemas.length" @change="onDbChange($event.target.value)">
                <option v-if="!st.schemas.length" value="">{{ dbPlaceholder }}</option>
                <option v-for="d in st.schemas" :key="d" :value="d">{{ d }}</option>
              </select>
            </label>
            <label class="fld">导出范围
              <select class="inp" id="sqldScope"><option value="db">整个数据库（选中的表）</option></select>
            </label>
          </div>
          <div class="sqld-sec-h">
            <span>选择表 / 集合</span>
            <span class="spacer"></span>
            <button class="btn ghost" type="button" id="sqldAll" @click="selectAll">全选</button>
            <button class="btn ghost" type="button" id="sqldNone" @click="selectNone">取消全选</button>
          </div>
          <div class="sqld-tables" id="sqldTables">
            <div v-if="!conns.length" class="sqld-empty">没有可导出的连接</div>
            <div v-else-if="st.tableLoading" class="sqld-empty">正在从后台读取表列表…</div>
            <div v-else-if="st.tableError" class="idx-error-box" id="sqldTablesError" style="grid-column:1/-1;margin-top:0">{{ st.tableError }}</div>
            <template v-else-if="st.tables.length">
              <label v-for="t in st.tables" :key="t.name" class="sqld-tbl" :class="{ on: !!st.selTables[t.name] }">
                <input type="checkbox" class="sqld-tbl-chk" :value="t.name" :checked="!!st.selTables[t.name]"
                       @change="onTableToggle(t.name, $event.target.checked)">
                <span class="nm mono">{{ t.name }}</span>
                <span class="sqld-tbl-meta">{{ tableMetaText(t) }}</span>
              </label>
            </template>
            <div v-else class="sqld-empty">当前数据库没有可导出的表或集合</div>
          </div>
          <div class="sqld-sec-h" style="margin-top:12px"><span>导出内容</span></div>
          <div class="sql-exp-opts" id="sqldModes">
            <label v-for="m in MODES" :key="m[0]" class="sql-exp-opt" :class="{ on: st.mode === m[0] }" :data-mode="m[0]">
              <input type="radio" name="sqldMode" :value="m[0]" :checked="st.mode === m[0]"
                     @change="onModeChange(m[0])">
              <span class="tx"><b>{{ m[1] }}</b><span>{{ m[2] }}</span></span>
            </label>
          </div>
          <label class="sw" style="margin-top:9px;font-size:12px">
            <input type="checkbox" id="sqldDrop" :checked="st.drop"
                   @change="onDropChange($event.target.checked)"><span>包含 DROP TABLE IF EXISTS（结构 / 结构+数据时生效）</span>
          </label>
          <div class="sql-exp-note">预览只生成前 12 行/表且最多 160 行 / 约 16 KB，避免大数据量卡顿；下载文件包含完整的结构 + 数据。</div>
          <div class="sqld-actions">
            <button class="btn ghost" type="button" id="sqldRefresh" :disabled="!conns.length" @click="onRefresh">
              <svg class="ic" aria-hidden="true"><use href="#i-refresh"/></svg>刷新预览
            </button>
            <span class="sqld-meta" id="sqldMeta">{{ st.previewMeta }}</span>
            <span class="spacer"></span>
            <button class="btn ghost" type="button" id="sqldCopy"
                    :disabled="st.copying || !selectedTables.length" @click="copySql">
              <svg class="ic" aria-hidden="true"><use href="#i-copy"/></svg>{{ st.copying ? '复制中…' : '复制 SQL' }}
            </button>
            <button class="btn run" type="button" id="sqldDownload"
                    :disabled="!selectedTables.length || st.downloading" @click="download">
              <template v-if="st.downloading"><span class="spin"></span>后台导出中…</template>
              <template v-else><svg class="ic" aria-hidden="true"><use href="#i-down"/></svg>下载 .sql 文件</template>
            </button>
          </div>
          <div v-if="st.actionError" class="idx-error-box" id="sqldError">导出失败：{{ st.actionError }}</div>
          <div class="sql-exp-preview" style="margin-top:10px"><pre id="sqldPreview">{{ st.preview }}</pre></div>
        </div>
      </div>
      <JobPanel ref="jobsRef" kind="export" title="导出任务记录" />
      <div class="card">
        <div class="card-h">
          <svg class="ic" aria-hidden="true"><use href="#i-plan"/></svg>导出说明
        </div>
        <div class="card-b sqld-help">
          <div><b>仅结构</b>：导出 CREATE TABLE、主键、索引与字段注释，适合迁移表结构或对比 DDL。</div>
          <div><b>结构 + 数据</b>：在建表语句后追加 INSERT 数据；对象树右键单个表导出时可直接下载。</div>
          <div><b>仅数据</b>：只导出 INSERT / insertMany 语句，适合补数据或同步部分记录。</div>
          <div><b>方言适配</b>：MySQL / MariaDB（反引号、AUTO_INCREMENT、COMMENT）、PostgreSQL / Oracle / SQL Server / SQLite 各自标识符与建表语法；MongoDB 导出 createCollection / createIndex / insertMany 脚本（.sql 文本）。</div>
        </div>
      </div>
    </div>
  </div>
</template>
