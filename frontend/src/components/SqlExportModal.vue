<script setup>
import { computed, onBeforeUnmount, onMounted, ref, watch } from 'vue'
import { connById, ensureOpen, toast } from '../store'
import { api } from '../api'
import { fmtDateTime, pad2 } from '../format'
import { DESIGN_ENGINE_NAMES, normDesignEngine, designQTable } from '../design'
import { previewNotice } from './modules/shared/sqldump/sqldumpApi'

const props = defineProps({ opts: Object })
const emit = defineEmits(['close'])
const mode = ref('both')
const drop = ref(true)
const loading = ref(true)
const error = ref('')
const content = ref('')
const bytes = ref(0)
const rowCount = ref(0)
const tableCount = ref(0)
const previewRows = ref(12)
const previewInfo = ref({})
const generatedAt = ref('')
const filename = ref('')
const exporting = ref(false)
const copying = ref(false)
const copyBusy = ref(false)
let seq = 0

const MODES = [
  ['structure', '仅结构', '只导出 CREATE TABLE / 索引 / 注释'],
  ['both', '结构 + 数据', '建表语句 + INSERT 数据（默认）'],
  ['data', '仅数据', '只导出 INSERT 数据语句']
]
const conn = computed(() => connById(props.opts.connId))
const eng = computed(() => normDesignEngine(props.opts.engine || (conn.value && conn.value.db)))
const engName = computed(() => DESIGN_ENGINE_NAMES[eng.value] || eng.value)
const schema = computed(() => props.opts.dbName || props.opts.schema || (conn.value && conn.value.dbname) || '')
const table = computed(() => props.opts.table || '')
const targetLabel = computed(() => table.value || ('整个数据库 · ' + (props.opts.tables && props.opts.tables.length ? props.opts.tables.length + ' 张表' : '全部基表')))

function stamp() {
  const d = new Date()
  return d.getFullYear() + pad2(d.getMonth() + 1) + pad2(d.getDate()) + '_' + pad2(d.getHours()) + pad2(d.getMinutes()) + pad2(d.getSeconds())
}
function fileNameFor(sc, tb, md, at) {
  const base = tb || 'database'
  let st = stamp()
  if (at) {
    const s = String(at).replace(/[^0-9]/g, '')
    if (s.length >= 14) st = s.slice(0, 8) + '_' + s.slice(8, 14)
  }
  return String(sc || 'db').replace(/[^\w-]+/g, '_') + '_' + String(base).replace(/[^\w-]+/g, '_') + '_' + md + '_' + st + '.sql'
}

function bodyFor(preview) {
  const c0 = conn.value
  if (!c0) throw new Error('连接不存在')
  return ensureOpen(c0).then(cid => {
    const body = { connection_id: cid, schema: schema.value, mode: mode.value, drop: !!drop.value, preview: !!preview }
    if (table.value) body.tables = [table.value]
    else if (props.opts.tables && props.opts.tables.length) body.tables = props.opts.tables.slice()
    return api('/api/table/export_sql', { method: 'POST', body })
  })
}

async function request(preview) {
  const j = await bodyFor(preview)
  if (!j || j.ok === false) {
    const msg = (j && (j.error || j.message)) || '导出失败'
    const e = new Error(msg)
    e.code = j && j.code
    throw e
  }
  return j
}

function applyMeta(j, preview) {
  content.value = j.content || ''
  bytes.value = Number(j.bytes != null ? j.bytes : new Blob([content.value]).size)
  rowCount.value = Number(j.rows || 0)
  tableCount.value = Number(j.tables || 0)
  generatedAt.value = j.generated_at || fmtDateTime(Date.now())
  if (j.preview_rows_per_table) previewRows.value = Number(j.preview_rows_per_table)
  if (preview) {
    previewInfo.value = {
      preview_truncated: !!j.preview_truncated,
      preview_skipped_tables: j.preview_skipped_tables,
      preview_skipped_columns: j.preview_skipped_columns,
      preview_truncated_columns: j.preview_truncated_columns
    }
  }
  filename.value = fileNameFor(schema.value, table.value, mode.value, j.generated_at)
}

async function loadPreview() {
  const my = ++seq
  loading.value = true; error.value = ''; previewInfo.value = {}
  try {
    const j = await request(true)
    if (my !== seq) return
    applyMeta(j, true)
  } catch (e) {
    if (my !== seq) return
    error.value = e.message || String(e)
    content.value = ''
    bytes.value = 0
    rowCount.value = 0
    tableCount.value = 0
  } finally {
    if (my === seq) loading.value = false
  }
}

function triggerDownload(name, text) {
  const blob = new Blob([text], { type: 'text/sql;charset=utf-8' })
  const url = URL.createObjectURL(blob)
  const a = document.createElement('a')
  a.href = url; a.download = name; document.body.appendChild(a); a.click()
  setTimeout(() => { try { URL.revokeObjectURL(url) } catch (e) {} if (a.parentNode) a.parentNode.removeChild(a) }, 400)
  return blob.size
}

async function download() {
  if (exporting.value) return
  exporting.value = true; error.value = ''
  try {
    const j = await request(false)
    const text = j.content || ''
    const fn = fileNameFor(schema.value, table.value, mode.value, j.generated_at)
    const size = triggerDownload(fn, text)
    window.__uvLastSqlExport = { filename: fn, bytes: size, text, exportedAt: j.generated_at || fmtDateTime(Date.now()) }
    toast('已导出 SQL 文件：' + fn + '（' + (j.tables || 0) + ' 表 · ' + (j.rows || 0) + ' 行 · ' + size + ' 字节）', 'i-down')
  } catch (e) {
    error.value = e.message || String(e)
    toast('导出失败：' + error.value, 'i-x')
  } finally { exporting.value = false }
}

async function copySql() {
  if (copying.value) return
  copying.value = true; error.value = ''
  let txt = ''
  try {
    const j = await request(false)
    txt = j.content || ''
    filename.value = fileNameFor(schema.value, table.value, mode.value, j.generated_at)
  } catch (e) {
    error.value = e.message || String(e)
    toast('导出失败：' + error.value, 'i-x')
    copying.value = false
    return
  }
  try {
    if (navigator.clipboard && navigator.clipboard.writeText) await navigator.clipboard.writeText(txt)
    else {
      const ta = document.createElement('textarea'); ta.value = txt; ta.style.position = 'fixed'; ta.style.opacity = '0'
      document.body.appendChild(ta); ta.select(); document.execCommand('copy'); ta.remove()
    }
    toast('已复制完整 SQL 内容（' + txt.length.toLocaleString() + ' 字符）', 'i-copy')
  } catch (e) {
    error.value = '复制失败：' + (e.message || String(e))
    toast(error.value, 'i-x')
  } finally { copying.value = false }
}

const previewLines = computed(() => (content.value ? content.value.split('\n').length : 0))
const metaText = computed(() => {
  if (loading.value && !content.value) return '正在从后台生成预览…'
  if (error.value && !content.value) return '生成失败：' + error.value
  const notice = previewNotice(previewInfo.value)
  return '导出时间：' + (generatedAt.value || '—') + ' · 文件：' + (filename.value || '—') +
    ' · 预览 ' + previewLines.value + ' 行 / ' + Number(bytes.value).toLocaleString() + ' 字节' +
    ' · ' + tableCount.value + ' 表 · ' + rowCount.value + ' 行（响应输出行数；预览每表最多 ' +
    previewRows.value + ' 行，下载为完整文件）' + (notice ? ' · ' + notice : '')
})
const previewError = computed(() => error.value)

function onKey(e) { if (e.key === 'Escape') emit('close') }
onMounted(() => { document.addEventListener('keydown', onKey); loadPreview() })
onBeforeUnmount(() => { document.removeEventListener('keydown', onKey); seq++ })
watch([mode, drop], loadPreview)
</script>

<template>
  <div class="idx-modal" id="sqlExpModal" @click.self="emit('close')">
    <div class="idx-modal-card sql-exp-card" role="dialog" aria-modal="true" aria-label="导出 SQL 文件">
      <div class="idx-modal-hd">
        <svg class="ic"><use href="#i-down"/></svg><span>导出 SQL 文件</span>
        <span class="muted" style="font-weight:400;font-size:11.5px">{{ engName }} · {{ schema }} · {{ targetLabel }}</span>
        <button class="dm-close" type="button" id="sqlExpClose" aria-label="关闭" @click="emit('close')"><svg class="ic"><use href="#i-x"/></svg></button>
      </div>
      <div class="idx-modal-b">
        <div class="sql-exp-label">导出内容</div>
        <div class="sql-exp-opts" id="sqlExpModes">
          <label v-for="m in MODES" :key="m[0]" class="sql-exp-opt" :class="{ on: mode === m[0] }" :data-mode="m[0]">
            <input type="radio" name="sqlExpOneMode" :value="m[0]" v-model="mode">
            <span class="tx"><b>{{ m[1] }}</b><span>{{ m[2] }}</span></span>
          </label>
        </div>
        <label class="sw" style="margin-top:10px;font-size:12px">
          <input type="checkbox" id="sqlExpDrop" v-model="drop"><span>包含 DROP TABLE IF EXISTS（重建表前先删除）</span>
        </label>
        <div class="sql-exp-note">预览由后台 /api/table/export_sql 生成：预览每表最多 {{ previewRows }} 行 / 约 16 KB；下载文件包含完整结构与数据。</div>
        <div class="sql-exp-meta" id="sqlExpMeta">{{ metaText }}</div>
        <div v-if="previewError" class="idx-error-box" id="sqlExpError">导出失败：{{ previewError }}</div>
        <div class="sql-exp-preview">
          <pre id="sqlExpPreview">{{ loading && !content ? '正在从后台生成预览…' : (error && !content ? '' : content) }}</pre>
        </div>
      </div>
      <div class="idx-modal-ft">
        <span class="idx-modal-tip">导出为 .sql 文件，按 {{ engName }} 方言由后台生成 · POST /api/table/export_sql</span>
        <button class="btn ghost" type="button" id="sqlExpCancel" @click="emit('close')">取消</button>
        <button class="btn ghost" type="button" id="sqlExpCopy" :disabled="copying || loading || !!error" :class="{ 'is-running': copying }" @click="copySql"><svg class="ic"><use href="#i-copy"/></svg>{{ copying ? '复制中…' : '复制 SQL' }}</button>
        <button class="btn run" type="button" id="sqlExpDownload" :disabled="exporting || loading || !!error" :class="{ 'is-running': exporting }" @click="download">
          <svg class="ic"><use href="#i-down"/></svg>{{ exporting ? '导出中…' : '下载 .sql 文件' }}
        </button>
      </div>
    </div>
  </div>
</template>
