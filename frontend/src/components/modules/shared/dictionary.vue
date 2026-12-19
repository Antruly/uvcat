<script setup>
import { ref, reactive, computed, watch, onMounted, onBeforeUnmount } from 'vue'
import { S, ensureOpen, toast } from '../../../store'
import {
  txt, num, fmtErr, rawErr, errPrefix, getSchemas, requestDictionary,
  FORMATS, formatLabel, formatExt, formatMime, parseTablesInput
} from './dictionary/dictionaryApi'
import {
  isSqlConn, objMatches, fieldMatches, buildData, stamp, downloadTextFile, copyToClipboard
} from './dictionary/dictionaryHelpers'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

let alive = true
let seq = 0
let exportSeq = 0
let genSeq = 0
let searchTimer = null
let tablesTimer = null

/* ---------- 连接列表（仅 SQL 连接） ---------- */
const conns = computed(() => {
  const base = (S.connections || []).filter(c => c && c.id && isSqlConn(c))
  if (props.conn && props.conn.id && isSqlConn(props.conn) && !base.some(c => c.id === props.conn.id)) {
    return base.concat([props.conn])
  }
  return base
})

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

function findConn(id) {
  if (!id) return null
  return conns.value.find(c => c.id === id) || null
}

const connId = ref((pickConn() || {}).id || '')

/* ---------- 表单与状态 ---------- */
const format = ref('markdown')
const tablesInput = ref('')
const outputFile = ref('')
const outputDirty = ref(false)
const includeViews = ref(true)
const includeRoutines = ref(true)
const includeTriggers = ref(true)
const includeIndexes = ref(true)
const includeForeignKeys = ref(true)

const schemas = ref([])
const schema = ref('')
let schemaTouched = false
const schemaStatus = ref('loading') // loading | ready | error | noconn
const loading = ref(false)
const generating = ref(false)
const exporting = ref(false)
const loadErr = ref('')
const genErr = ref('')
const genMsg = ref('')
const exportErr = ref('')

const previewContent = ref('')
const previewError = ref('')
const previewLoading = ref(true)
const previewMeta = reactive({ format: '', bytes: 0, elapsed_ms: 0, generated_at: '—', schema: '' })

const resultState = ref('loading') // loading | error | ready
const resultLoadingText = ref('加载中…')
const resultErrorPrefix = ref('')
const resultErrorMsg = ref('')

const doc = ref(null)
const objects = ref([])
const fields = ref([])
const selectedObj = ref('')
const search = ref('')
const searchInput = ref('')
const limit = ref(300)
const typeFilter = ref('all')
const groupMode = ref('flat')
const summary = ref('')
const meta = reactive({ generated_at: '—', bytes: '0' })

const schemaPlaceholder = computed(() => {
  if (schemaStatus.value === 'loading') return '加载中…'
  if (schemaStatus.value === 'error') return '（加载失败）'
  if (schemaStatus.value === 'noconn') return '（无连接）'
  return schemas.value.length ? '' : '（无库/模式）'
})

const filteredObjects = computed(() => {
  const q = String(search.value || '').trim().toLowerCase()
  return objects.value.filter(ob => {
    if (typeFilter.value === 'table' && ob.type === 'VIEW') return false
    if (typeFilter.value === 'view' && ob.type !== 'VIEW') return false
    return !q || objMatches(ob, q)
  })
})

const filteredFields = computed(() => {
  const q = String(search.value || '').trim().toLowerCase()
  const objType = {}
  objects.value.forEach(ob => { objType[ob.name] = ob.type })
  return fields.value.filter(f => {
    if (selectedObj.value && f.obj !== selectedObj.value) return false
    const ot = objType[f.obj] || f.objType || ''
    if (typeFilter.value === 'table' && ot === 'VIEW') return false
    if (typeFilter.value === 'view' && ot !== 'VIEW') return false
    if (!q) return true
    return fieldMatches(f, q)
  })
})

const shownFields = computed(() => filteredFields.value.slice(0, limit.value))
const remainingFields = computed(() => Math.max(0, filteredFields.value.length - shownFields.value.length))

const groupedFields = computed(() => {
  const map = new Map()
  for (const f of shownFields.value) {
    if (!map.has(f.obj)) map.set(f.obj, [])
    map.get(f.obj).push(f)
  }
  const out = []
  for (const [name, cols] of map.entries()) {
    const ob = objects.value.find(o => o.name === name)
    out.push({
      name,
      type: ob ? ob.type : '',
      engine: ob ? ob.engine : '',
      comment: ob ? ob.comment : '',
      columns: cols
    })
  }
  return out
})

const previewText = computed(() => {
  if (previewContent.value) return previewContent.value
  if (previewLoading.value) return '正在加载数据字典预览…'
  if (previewError.value) return ''
  return '（选择连接、数据库与格式后自动生成预览）'
})

const previewMetaText = computed(() => {
  if (previewLoading.value) return '加载中…'
  if (previewError.value) return formatLabel(format.value) + ' · 失败'
  return formatLabel(format.value) + ' · 文档 ' + String(num(previewMeta.bytes)) +
    ' 字节 · 耗时 ' + String(num(previewMeta.elapsed_ms)) + 'ms'
})

const refreshLabel = computed(() => (loading.value ? '加载中…' : '刷新'))
const exportLabel = computed(() => (exporting.value ? '导出中…' : ('导出 ' + formatLabel(format.value))))
const genLabel = computed(() => (generating.value ? '生成中…' : '生成并写盘（0600）'))

/* ---------- 工具 ---------- */
function clearSearchTimer() {
  if (searchTimer) {
    clearTimeout(searchTimer)
    searchTimer = null
  }
}

function clearTablesTimer() {
  if (tablesTimer) {
    clearTimeout(tablesTimer)
    tablesTimer = null
  }
}

function clearFilters() {
  clearSearchTimer()
  search.value = ''
  searchInput.value = ''
  selectedObj.value = ''
  limit.value = 300
  typeFilter.value = 'all'
  groupMode.value = 'flat'
}

function resetStructured() {
  doc.value = null
  objects.value = []
  fields.value = []
  limit.value = 300
}

function clearActionMessages() {
  genErr.value = ''
  genMsg.value = ''
  exportErr.value = ''
}

function applyDefaultOutput(sch) {
  if (!outputDirty.value) {
    outputFile.value = sch ? ('out/' + sch + '_dictionary') : ''
  }
}

function renderResultLoading(text) {
  resultState.value = 'loading'
  resultLoadingText.value = text || '正在加载数据字典…'
}

function renderResultError(prefix, msg) {
  resultState.value = 'error'
  resultErrorPrefix.value = prefix || ''
  resultErrorMsg.value = msg || ''
}

function payload(connectionId, sch, fmt, extra) {
  const body = {
    connection_id: connectionId,
    schema: sch,
    format: fmt,
    include_views: !!includeViews.value,
    include_routines: !!includeRoutines.value,
    include_triggers: !!includeTriggers.value,
    include_indexes: !!includeIndexes.value,
    include_foreign_keys: !!includeForeignKeys.value
  }
  const tables = parseTablesInput(tablesInput.value)
  if (tables.length) body.tables = tables
  if (extra && extra.output_file) body.output_file = extra.output_file
  return body
}

function renderResult(j, d) {
  const data = buildData(d)
  objects.value = data.objects
  fields.value = data.fields
  if (selectedObj.value && !data.objects.some(o => o.name === selectedObj.value)) {
    selectedObj.value = ''
  }
  limit.value = 300
  summary.value = '表 ' + String(num(j.tables)) +
    ' · 视图 ' + String(num(j.views)) +
    ' · 例程 ' + String(num(j.routines)) +
    ' · 触发器 ' + String(num(j.triggers)) +
    ' · 列 ' + String(num(j.columns)) +
    ' · 索引 ' + String(num(j.indexes)) +
    ' · 外键 ' + String(num(j.foreign_keys)) +
    ' · 耗时 ' + String(num(j.elapsed_ms)) + 'ms' +
    ' · 文档 ' + String(num(j.bytes)) + ' 字节'
  meta.generated_at = txt(d.generated_at) || '—'
  meta.bytes = String(num(j.bytes))
  resultState.value = 'ready'
}

/* ---------- 加载 ---------- */
async function loadSchemas() {
  const conn = findConn(connId.value)
  const my = ++seq
  const prevSchema = schemaTouched ? schema.value : ''
  clearFilters()
  clearTablesTimer()
  resetStructured()
  clearActionMessages()
  schemas.value = []
  schema.value = ''
  schemaStatus.value = 'loading'
  loading.value = true
  previewLoading.value = true
  previewContent.value = ''
  previewError.value = ''
  previewMeta.format = ''
  previewMeta.bytes = 0
  previewMeta.elapsed_ms = 0
  previewMeta.generated_at = '—'
  loadErr.value = ''
  renderResultLoading('正在加载数据字典…')
  if (!conn) {
    loading.value = false
    previewLoading.value = false
    schemaStatus.value = 'noconn'
    loadErr.value = '未选择有效连接'
    previewError.value = '未选择有效连接'
    renderResultError('', '未选择有效连接')
    return
  }
  try {
    const cid = await ensureOpen(conn)
    const arr = await getSchemas(cid)
    if (!alive || my !== seq) return
    schemas.value = Array.isArray(arr) ? arr : []
    let def = ''
    if (schemaTouched && prevSchema && schemas.value.indexOf(prevSchema) >= 0) def = prevSchema
    if (!def) {
      try {
        const curDb = S.treeCurDb
        if (curDb && curDb.connId === conn.id && schemas.value.indexOf(curDb.name) >= 0) {
          def = curDb.name
        }
      } catch (e) {}
    }
    if (!def && conn.dbname && schemas.value.indexOf(conn.dbname) >= 0) def = conn.dbname
    if (!def && schemas.value.length) def = schemas.value[0]
    schema.value = def
    schemaStatus.value = 'ready'
    applyDefaultOutput(def)
    if (def) {
      loadAll()
    } else {
      loading.value = false
      previewLoading.value = false
      const emsg = '当前连接没有可用的数据库 / Schema'
      loadErr.value = emsg
      previewError.value = emsg
      renderResultError('', emsg)
    }
  } catch (e) {
    if (!alive || my !== seq) return
    loading.value = false
    previewLoading.value = false
    schemas.value = []
    schema.value = ''
    schemaStatus.value = 'error'
    const msg = fmtErr(e)
    loadErr.value = msg
    previewError.value = msg
    renderResultError('', msg)
  }
}

async function loadAll() {
  const conn = findConn(connId.value)
  const sch = schema.value
  if (!conn || !sch) {
    loading.value = false
    previewLoading.value = false
    resetStructured()
    return
  }
  const my = ++seq
  resetStructured()
  loadErr.value = ''
  clearActionMessages()
  loading.value = true
  previewLoading.value = true
  previewContent.value = ''
  previewError.value = ''
  renderResultLoading('正在加载数据字典…')
  try {
    const cid = await ensureOpen(conn)
    if (!alive || my !== seq) return
    const fmt = format.value
    const pPreview = requestDictionary(payload(cid, sch, fmt))
    const pStruct = (fmt === 'json') ? pPreview : requestDictionary(payload(cid, sch, 'json'))
    const [rp, rs] = await Promise.allSettled([pPreview, pStruct])
    if (!alive || my !== seq) return

    /* 预览（参考页所选格式的真实内容） */
    if (rp.status === 'rejected') {
      const msg = fmtErr(rp.reason)
      previewError.value = msg
      loadErr.value = msg
    } else {
      const jp = rp.value || {}
      previewMeta.format = txt(jp.format) || fmt
      previewMeta.schema = txt(jp.schema) || sch
      previewMeta.bytes = num(jp.bytes)
      previewMeta.elapsed_ms = num(jp.elapsed_ms)
      previewMeta.generated_at = txt(jp.generated_at) || '—'
      if (jp.ok !== true) {
        const prefix = errPrefix(jp.code)
        const msg = prefix + rawErr(jp, '加载数据字典失败')
        previewError.value = msg
        if (!loadErr.value) loadErr.value = msg
      } else {
        previewContent.value = (typeof jp.content === 'string')
          ? jp.content
          : (jp.content == null ? '' : String(jp.content))
        try {
          window.__uvLastDictPreview = {
            at: Date.now(), ok: true, format: fmt, schema: sch,
            bytes: previewContent.value.length,
            server_bytes: num(jp.bytes), elapsed_ms: num(jp.elapsed_ms)
          }
        } catch (e) {}
      }
    }

    /* 结构化对象/列展示始终取 format=json，失败原文同样展示 */
    if (rs.status === 'rejected') {
      const msg = fmtErr(rs.reason)
      renderResultError('', msg)
      try { window.__uvLastDictPreview = { at: Date.now(), ok: false, format: fmt, schema: sch, error: msg } } catch (e) {}
    } else {
      const js = rs.value || {}
      if (js.ok !== true) {
        const prefix = errPrefix(js.code)
        const msg = rawErr(js, '加载数据字典失败')
        renderResultError(prefix, msg)
      } else {
        let d = null
        let parsed = true
        try {
          d = (typeof js.content === 'string') ? JSON.parse(js.content) : js.content
        } catch (e) {
          parsed = false
          const pmsg = '解析数据字典 JSON 失败：' + fmtErr(e)
          renderResultError('', pmsg)
        }
        if (parsed) {
          if (!d || typeof d !== 'object') {
            renderResultError('', '数据字典返回内容为空或格式错误')
          } else {
            doc.value = d
            renderResult(js, d)
          }
        }
      }
    }
  } catch (e) {
    if (!alive || my !== seq) return
    const msg = fmtErr(e)
    loadErr.value = msg
    previewError.value = msg
    renderResultError('', msg)
  } finally {
    if (alive && my === seq) {
      loading.value = false
      previewLoading.value = false
    }
  }
}

/* ---------- 操作：复制 / 导出 / 生成并写盘 ---------- */
async function copyPreview() {
  if (!previewContent.value) return
  const ok = await copyToClipboard(previewContent.value)
  if (!alive) return
  if (ok) {
    try {
      window.__uvLastDictCopy = {
        at: Date.now(), ok: true, format: format.value, schema: schema.value,
        bytes: previewContent.value.length
      }
    } catch (e) {}
    toast('已复制数据字典内容')
  } else {
    toast('复制失败：浏览器不允许写入剪贴板', 'i-x')
  }
}

async function exportDoc() {
  if (exporting.value || generating.value) return
  const conn = findConn(connId.value)
  const sch = schema.value
  if (!conn || !sch) {
    const nmsg = '请先选择有效的连接与数据库 / Schema'
    exportErr.value = nmsg
    toast('导出失败：' + nmsg, 'i-x')
    try { window.__uvLastDictExport = { at: Date.now(), ok: false, error: nmsg } } catch (e) {}
    return
  }
  const my = ++exportSeq
  const fmt = format.value
  exporting.value = true
  exportErr.value = ''
  try {
    const cid = await ensureOpen(conn)
    const j = (await requestDictionary(payload(cid, sch, fmt))) || {}
    if (!alive || my !== exportSeq) return
    if (j.ok !== true) {
      const prefix = errPrefix(j.code)
      const msg = prefix + rawErr(j, '导出失败')
      exportErr.value = msg
      toast('导出失败：' + msg, 'i-x')
      try {
        window.__uvLastDictExport = { at: Date.now(), ok: false, format: fmt, schema: sch, error: msg, code: txt(j.code) }
      } catch (e) {}
      return
    }
    const content = (typeof j.content === 'string') ? j.content : (j.content == null ? '' : String(j.content))
    const filename = String(sch) + '_dictionary_' + stamp(new Date()) + '.' + formatExt(fmt)
    try {
      downloadTextFile(filename, content, formatMime(fmt))
    } catch (e) {
      const dmsg = '生成下载文件失败：' + fmtErr(e)
      exportErr.value = dmsg
      toast('导出失败：' + dmsg, 'i-x')
      try { window.__uvLastDictExport = { at: Date.now(), ok: false, format: fmt, schema: sch, error: dmsg } } catch (err) {}
      return
    }
    exportErr.value = ''
    try {
      window.__uvLastDictExport = {
        at: Date.now(), ok: true, format: fmt, schema: sch,
        filename, bytes: content.length, content,
        server_bytes: num(j.bytes), elapsed_ms: num(j.elapsed_ms),
        tables: num(j.tables), columns: num(j.columns)
      }
    } catch (e) {}
    toast('已导出 ' + formatLabel(fmt) + '：' + filename + '（' + content.length + ' 字节）', 'i-down')
  } catch (e) {
    if (!alive || my !== exportSeq) return
    const msg = fmtErr(e)
    exportErr.value = msg
    toast('导出失败：' + msg, 'i-x')
    try { window.__uvLastDictExport = { at: Date.now(), ok: false, format: fmt, schema: sch, error: msg } } catch (err) {}
  } finally {
    if (alive && my === exportSeq) exporting.value = false
  }
}

async function generateAndWrite() {
  if (generating.value || exporting.value) return
  const conn = findConn(connId.value)
  const sch = schema.value
  const fmt = format.value
  const out = String(outputFile.value || '').trim()
  genErr.value = ''
  genMsg.value = ''
  exportErr.value = ''
  const fail = (msg, extra) => {
    genErr.value = msg
    toast('生成数据字典失败：' + msg, 'i-x')
    try {
      window.__uvLastDictGenerate = Object.assign({ at: Date.now(), ok: false, format: fmt, schema: sch, output_file: out, error: msg }, extra || {})
    } catch (e) {}
  }
  if (!conn || !sch) { fail('请先选择有效的连接与数据库 / Schema'); return }
  if (!out) { fail('请填写 output_file（服务端写盘路径，写入权限 0600）'); return }
  const my = ++genSeq
  generating.value = true
  try {
    const cid = await ensureOpen(conn)
    const j = (await requestDictionary(payload(cid, sch, fmt, { output_file: out }))) || {}
    if (!alive || my !== genSeq) return
    if (j.ok !== true) {
      const prefix = errPrefix(j.code)
      const msg = prefix + rawErr(j, '生成数据字典失败')
      fail(msg, { code: txt(j.code), elapsed_ms: num(j.elapsed_ms) })
      return
    }
    const written = txt(j.output_file) || out
    genMsg.value = '已写入 ' + written + '（0600 · 文档 ' + String(num(j.bytes)) +
      ' 字节 · 耗时 ' + String(num(j.elapsed_ms)) + 'ms）'
    try {
      window.__uvLastDictGenerate = {
        at: Date.now(), ok: true, format: fmt, schema: sch,
        output_file: written, bytes: num(j.bytes), elapsed_ms: num(j.elapsed_ms),
        tables: num(j.tables), views: num(j.views), routines: num(j.routines),
        triggers: num(j.triggers), columns: num(j.columns),
        indexes: num(j.indexes), foreign_keys: num(j.foreign_keys)
      }
    } catch (e) {}
    toast('数据字典已写入：' + written, 'i-check')
  } catch (e) {
    if (!alive || my !== genSeq) return
    fail(fmtErr(e))
  } finally {
    if (alive && my === genSeq) generating.value = false
  }
}

/* ---------- 事件 ---------- */
function onConnChange(ev) {
  connId.value = ev && ev.target ? ev.target.value : ''
  schemaTouched = false
  outputDirty.value = false
  loadSchemas()
}

function onSchemaChange(ev) {
  schemaTouched = true
  schema.value = ev && ev.target ? ev.target.value : ''
  clearTablesTimer()
  clearFilters()
  applyDefaultOutput(schema.value)
  loadAll()
}

function onRefresh() {
  if (loading.value || generating.value || exporting.value) return
  clearActionMessages()
  if (schema.value) loadAll()
  else loadSchemas()
}

function toggleObj(name) {
  selectedObj.value = (selectedObj.value === name) ? '' : name
  limit.value = 300
}

function onSearchInput(ev) {
  searchInput.value = ev && ev.target ? ev.target.value : ''
  clearSearchTimer()
  searchTimer = setTimeout(() => {
    searchTimer = null
    if (!alive) return
    const rawQ = searchInput.value
    search.value = rawQ
    const q = rawQ.trim().toLowerCase()
    if (selectedObj.value) {
      const ob = objects.value.find(o => o.name === selectedObj.value)
      if (!ob || (q && !objMatches(ob, q))) selectedObj.value = ''
    }
    limit.value = 300
  }, 220)
}

function showMore() {
  limit.value += 300
}

watch([format, includeIndexes, includeForeignKeys, includeViews, includeRoutines, includeTriggers], () => {
  if (alive && schema.value && schemaStatus.value === 'ready') loadAll()
})

watch(tablesInput, () => {
  clearTablesTimer()
  tablesTimer = setTimeout(() => {
    tablesTimer = null
    if (alive && schema.value && schemaStatus.value === 'ready') loadAll()
  }, 350)
})

watch(() => conns.value.map(c => c.id).join('|'), () => {
  if (alive && !connId.value && conns.value.length) {
    const c = pickConn()
    if (c) {
      connId.value = c.id
      loadSchemas()
    }
  }
})

onMounted(() => {
  alive = true
  if (conns.value.length && connId.value) loadSchemas()
  else if (conns.value.length) {
    const c = pickConn()
    if (c) {
      connId.value = c.id
      loadSchemas()
    }
  }
})

onBeforeUnmount(() => {
  alive = false
  clearSearchTimer()
  clearTablesTimer()
})
</script>

<template>
  <div class="pane active" :data-tab="tab && tab.id" role="tabpanel">
    <div class="pane-body">
      <div v-if="!conns.length" class="card">
        <div class="card-h">
          <svg class="ic" aria-hidden="true"><use href="#i-tb"/></svg>数据字典
          <span class="muted">POST /api/dictionary</span>
          <span class="spacer"></span>
        </div>
        <div class="card-b muted" style="font-size:12px">没有可用的 SQL 连接（数据字典仅支持 MySQL / MariaDB / PostgreSQL / Oracle / SQL Server / SQLite；Redis / MongoDB 不支持）</div>
      </div>

      <template v-else>
        <div class="card">
          <div class="card-h">
            <svg class="ic" aria-hidden="true"><use href="#i-tb"/></svg>数据字典
            <span class="muted">POST /api/dictionary</span>
            <span class="spacer"></span>
            <span class="muted">{{ schema || '—' }}</span>
          </div>
          <div class="card-b">
            <div class="dc-row">
              <label class="field">连接
                <select id="dcRealConn" class="inp" :value="connId" @change="onConnChange">
                  <option v-for="c in conns" :key="c.id" :value="c.id">{{ c.name }} · {{ c.db }}</option>
                </select>
              </label>
              <label class="field">数据库 / Schema
                <select id="dcRealSchema" class="inp" :value="schema" @change="onSchemaChange">
                  <option v-if="!schemas.length" value="">{{ schemaPlaceholder }}</option>
                  <option v-for="s in schemas" :key="s" :value="s">{{ s }}</option>
                </select>
              </label>
              <label class="field">格式
                <select id="dcFmt" class="inp" v-model="format">
                  <option v-for="f in FORMATS" :key="f.value" :value="f.value">{{ f.label }}</option>
                </select>
              </label>
              <label class="field">tables 子集
                <input id="dcTables" class="inp dc-tables" v-model="tablesInput" placeholder="users, orders（留空=全部）">
              </label>
              <label class="field">output_file
                <input id="dcOut" class="inp dc-out" v-model="outputFile" placeholder="out/devdb_dictionary" @input="outputDirty = true">
              </label>
            </div>
            <div class="dc-row dc-opts">
              <label class="sw" title="POST /api/dictionary include_indexes"><input type="checkbox" id="dcRealIndexes" v-model="includeIndexes">索引</label>
              <label class="sw" title="POST /api/dictionary include_foreign_keys"><input type="checkbox" id="dcRealFKs" v-model="includeForeignKeys">外键</label>
              <label class="sw" title="后端始终输出列注释与默认值（无独立开关）"><input type="checkbox" id="dcComments" :checked="true" disabled>注释/默认值</label>
              <label class="sw" title="POST /api/dictionary include_views"><input type="checkbox" id="dcRealViews" v-model="includeViews">视图</label>
              <label class="sw" title="POST /api/dictionary include_routines"><input type="checkbox" id="dcRealRoutines" v-model="includeRoutines">例程</label>
              <label class="sw" title="POST /api/dictionary include_triggers"><input type="checkbox" id="dcRealTriggers" v-model="includeTriggers">触发器</label>
            </div>
            <div id="dcRealErr" class="mono dc-err" v-show="loadErr" style="margin-top:8px">{{ loadErr }}</div>
            <div class="muted dc-hint">真实接口 POST /api/dictionary · GET /api/meta/schemas；仅 SQL 连接有效（Redis / MongoDB 不支持）。注释/默认值始终随列输出，索引/外键/视图/例程/触发器对应 include_* 参数。</div>

            <div class="card" style="margin-top:12px">
              <div class="card-h">
                <svg class="ic" aria-hidden="true"><use href="#i-copy"/></svg>预览
                <span class="spacer"></span>
                <span class="muted" id="dcPreviewMeta">{{ previewMetaText }}</span>
              </div>
              <div class="card-b">
                <div v-if="previewError" id="dcPreviewErr" class="mono dc-err" style="margin-bottom:8px">{{ previewError }}</div>
                <pre class="mono dc-pre" id="dcPre">{{ previewText }}</pre>
              </div>
            </div>
            <div class="preview-actions dc-actions">
              <button type="button" class="btn ghost" id="dcCopy" :disabled="!previewContent || previewLoading || generating || exporting" @click="copyPreview">
                <svg class="ic" aria-hidden="true"><use href="#i-copy"/></svg>复制
              </button>
              <button type="button" class="btn ghost" id="dcRealExport" :disabled="exporting || generating" :class="{ disabled: exporting || generating }" @click="exportDoc">
                <svg class="ic" aria-hidden="true"><use href="#i-down"/></svg>{{ exportLabel }}
              </button>
              <button type="button" class="btn ghost" id="dcRealRefresh" :disabled="loading || generating || exporting" @click="onRefresh">
                <svg class="ic" aria-hidden="true"><use href="#i-refresh"/></svg>{{ refreshLabel }}
              </button>
              <button type="button" class="btn run" id="dcGo" :disabled="generating || exporting" :class="{ disabled: generating || exporting }" @click="generateAndWrite">
                <svg class="ic" aria-hidden="true"><use href="#i-check"/></svg>{{ genLabel }}
              </button>
            </div>
            <div class="dc-msg">
              <div id="dcGenErr" class="mono dc-err" v-show="genErr">{{ genErr }}</div>
              <div id="dcGenMsg" class="mono dc-ok" v-show="genMsg">{{ genMsg }}</div>
              <div id="dcRealExportErr" class="mono dc-err" v-show="exportErr">{{ exportErr }}</div>
            </div>
          </div>
        </div>

        <div class="card">
          <div class="card-h">
            <svg class="ic" aria-hidden="true"><use href="#i-tb"/></svg>对象与列
            <span class="spacer"></span>
            <span class="muted" v-if="resultState === 'ready'">搜索 / 筛选 / 分组</span>
          </div>
          <div class="card-b" id="dcRealResult">
            <div v-if="resultState === 'loading'" class="muted" style="font-size:12px">{{ resultLoadingText }}</div>
            <div v-else-if="resultState === 'error'" id="dcResultErr" class="mono dc-err">{{ resultErrorPrefix + resultErrorMsg }}</div>
            <template v-else>
              <div id="dcRealSummary" class="mono dc-summary">{{ summary }}</div>
              <div id="dcRealMeta" class="muted" style="font-size:12px;margin-bottom:8px">生成时间 {{ meta.generated_at }} · 文档 {{ meta.bytes }} 字节</div>
              <div class="dc-toolbar">
                <input id="dcRealSearch" class="inp" placeholder="搜索对象名 / 列名 / 注释 / 类型" style="flex:1 1 200px;min-width:160px" :value="searchInput" @input="onSearchInput">
                <label class="field dc-inline-field">类型
                  <select id="dcTypeFilter" class="inp" v-model="typeFilter">
                    <option value="all">全部</option>
                    <option value="table">表</option>
                    <option value="view">视图</option>
                  </select>
                </label>
                <label class="field dc-inline-field">分组
                  <select id="dcGroup" class="inp" v-model="groupMode">
                    <option value="flat">不分组</option>
                    <option value="object">按对象分组</option>
                  </select>
                </label>
                <span id="dcRealObjCount" class="muted" style="font-size:12px">对象 {{ filteredObjects.length }}</span>
                <span id="dcRealFieldCount" class="muted" style="font-size:12px">字段 {{ filteredFields.length }} / {{ fields.length }}</span>
              </div>
              <div class="muted" style="font-size:12px;margin:6px 0 4px">对象（表 / 视图），点击一行按该对象筛选字段</div>
              <div class="dc-tablewrap">
                <table class="mini" id="dcRealObjTable">
                  <thead><tr><th>对象名</th><th>类型</th><th>引擎</th><th>列数</th><th>注释</th></tr></thead>
                  <tbody id="dcRealObjBody">
                    <tr
                      v-for="ob in filteredObjects"
                      :key="ob.name"
                      :data-obj="ob.name"
                      :class="{ on: selectedObj === ob.name }"
                      style="cursor:pointer"
                      :style="selectedObj === ob.name ? { background: 'var(--accent-soft)' } : null"
                      @click="toggleObj(ob.name)">
                      <td class="mono">{{ ob.name }}</td>
                      <td class="mono">{{ ob.type }}</td>
                      <td class="mono dim">{{ ob.engine || '—' }}</td>
                      <td class="mono">{{ String(ob.columns.length) }}</td>
                      <td>{{ ob.comment || '' }}</td>
                    </tr>
                    <tr v-if="filteredObjects.length === 0">
                      <td colspan="5" class="muted">当前没有匹配的对象</td>
                    </tr>
                  </tbody>
                </table>
              </div>

              <div class="muted" style="font-size:12px;margin:10px 0 4px">字段（{{ shownFields.length }} / {{ filteredFields.length }}）</div>
              <template v-if="groupMode === 'object'">
                <div v-if="filteredFields.length === 0" id="dcRealFieldEmpty" class="muted dc-empty">当前没有匹配的字段</div>
                <div v-for="g in groupedFields" :key="'grp-' + g.name" class="dc-group" :data-group="g.name">
                  <div class="dc-group-h">
                    <span class="mono">{{ g.name }}</span>
                    <span class="mono dim">{{ g.type }}</span>
                    <span v-if="g.engine" class="mono dim">{{ g.engine }}</span>
                    <span class="muted">{{ g.columns.length }} 列</span>
                    <span v-if="g.comment">{{ g.comment }}</span>
                  </div>
                  <div class="dc-tablewrap">
                    <table class="mini">
                      <thead><tr><th>对象</th><th>列名</th><th>类型</th><th>可空</th><th>键</th><th>默认值</th><th>额外</th><th>注释</th></tr></thead>
                      <tbody>
                        <tr v-for="(f, idx) in g.columns" :key="g.name + '|' + f.name + '|' + idx">
                          <td class="mono">{{ f.obj }}</td>
                          <td class="mono">{{ f.name }}</td>
                          <td class="mono dim">{{ f.type }}</td>
                          <td class="mono">{{ f.nullable }}</td>
                          <td class="mono">{{ f.key }}</td>
                          <td class="mono">{{ f.def }}</td>
                          <td class="mono">{{ f.extra }}</td>
                          <td>{{ f.comment }}</td>
                        </tr>
                      </tbody>
                    </table>
                  </div>
                </div>
              </template>
              <template v-else>
                <div class="dc-tablewrap">
                  <table class="mini" id="dcRealFieldTable">
                    <thead><tr><th>对象</th><th>列名</th><th>类型</th><th>可空</th><th>键</th><th>默认值</th><th>额外</th><th>注释</th></tr></thead>
                    <tbody id="dcRealFieldBody">
                      <tr v-for="(f, idx) in shownFields" :key="f.obj + '|' + f.name + '|' + idx">
                        <td class="mono">{{ f.obj }}</td>
                        <td class="mono">{{ f.name }}</td>
                        <td class="mono dim">{{ f.type }}</td>
                        <td class="mono">{{ f.nullable }}</td>
                        <td class="mono">{{ f.key }}</td>
                        <td class="mono">{{ f.def }}</td>
                        <td class="mono">{{ f.extra }}</td>
                        <td>{{ f.comment }}</td>
                      </tr>
                    </tbody>
                  </table>
                </div>
                <div id="dcRealFieldEmpty" class="muted dc-empty" v-show="filteredFields.length === 0">当前没有匹配的字段</div>
              </template>

              <div id="dcRealMore" style="margin-top:8px">
                <button v-if="remainingFields > 0" type="button" class="btn ghost" @click="showMore">显示更多（剩余 {{ remainingFields }} 行）</button>
              </div>
            </template>
          </div>
        </div>
      </template>
    </div>
  </div>
</template>

<style scoped>
.dc-row{display:flex;gap:10px;flex-wrap:wrap;align-items:flex-end}
.dc-row .field{min-width:0}
.dc-row .field select,.dc-row .field input{box-sizing:border-box}
.dc-tables{width:200px}
.dc-out{width:210px}
.dc-opts{align-items:center;gap:6px 12px;margin-top:10px}
.dc-hint{font-size:11.5px;line-height:1.5;margin-top:8px;word-break:break-word}
.dc-pre{margin:0;white-space:pre-wrap;font-size:12px;font-family:var(--font-mono);max-height:360px;overflow:auto;word-break:break-word}
.dc-err{color:var(--danger);font-size:12px;white-space:pre-wrap;line-height:1.6;word-break:break-word}
.dc-ok{color:var(--accent);font-size:12px;white-space:pre-wrap;line-height:1.6;word-break:break-word}
.dc-actions{flex-wrap:wrap}
.dc-actions .btn:disabled{opacity:.45;cursor:not-allowed}
.dc-msg{margin-top:8px;display:flex;flex-direction:column;gap:4px}
.dc-summary{font-size:12px;margin-bottom:4px;word-break:break-word}
.dc-toolbar{display:flex;gap:8px;align-items:center;flex-wrap:wrap;margin-bottom:8px}
.dc-inline-field{flex-direction:row!important;align-items:center;gap:5px!important;font-size:11.5px;white-space:nowrap}
.dc-inline-field .inp{height:28px}
.dc-tablewrap{overflow-x:auto;max-width:100%}
.dc-empty{padding:8px 0;font-size:12px}
.dc-group{margin-top:10px;border:1px solid var(--border-soft);border-radius:var(--r-md);overflow:hidden;min-width:0}
.dc-group-h{display:flex;align-items:center;gap:8px;flex-wrap:wrap;padding:6px 8px;background:var(--muted-2);font-size:12px;word-break:break-word}
@media (max-width:720px){
  .dc-row{gap:8px}
  .dc-row .field{flex:1 1 100%;width:100%;min-width:0}
  .dc-row .field .inp,.dc-row .dc-tables,.dc-row .dc-out{width:100%!important}
  .dc-opts{gap:6px 10px}
  .dc-actions{gap:6px}
  .dc-actions .btn{flex:1 1 auto;justify-content:center;min-height:38px}
  .dc-actions .btn.run{flex:1 1 100%;min-height:40px}
  .dc-toolbar .inp{flex:1 1 100%;width:100%;min-width:0}
  .dc-toolbar input#dcRealSearch{min-width:0;width:100%}
  .dc-inline-field{flex:1 1 100%;width:100%}
  .dc-inline-field .inp{flex:1;width:100%;min-width:0}
  .dc-group-h{font-size:11.5px}
}
</style>
