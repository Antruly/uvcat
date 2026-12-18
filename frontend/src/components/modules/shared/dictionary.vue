<script setup>
import { ref, reactive, computed, watch, onMounted, onBeforeUnmount } from 'vue'
import { S, ensureOpen, toast } from '../../../store'
import {
  txt, num, fmtErr, rawErr, errPrefix, getSchemas, requestDictionary
} from './dictionary/dictionaryApi'
import {
  isSqlConn, objMatches, fieldMatches, buildData, stamp, downloadTextFile
} from './dictionary/dictionaryHelpers'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

let alive = true
let seq = 0
let exportSeq = 0
let searchTimer = null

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
const includeViews = ref(true)
const includeRoutines = ref(true)
const includeTriggers = ref(true)
const includeIndexes = ref(true)
const includeForeignKeys = ref(true)

const schemas = ref([])
const schema = ref('')
const schemaStatus = ref('loading') // loading | ready | error | noconn
const loading = ref(false)
const exporting = ref(false)
const err = ref('')
const exportErr = ref('')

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
  return objects.value.filter(ob => !q || objMatches(ob, q))
})

const filteredFields = computed(() => {
  const q = String(search.value || '').trim().toLowerCase()
  return fields.value.filter(f => {
    if (selectedObj.value && f.obj !== selectedObj.value) return false
    if (!q) return true
    return fieldMatches(f, q)
  })
})

const shownFields = computed(() => filteredFields.value.slice(0, limit.value))
const remainingFields = computed(() => Math.max(0, filteredFields.value.length - shownFields.value.length))

const refreshLabel = computed(() => (loading.value ? '加载中…' : '刷新'))
const exportLabel = computed(() => (exporting.value ? '导出中…' : '导出 CSV'))

/* ---------- 工具 ---------- */
function clearSearchTimer() {
  if (searchTimer) {
    clearTimeout(searchTimer)
    searchTimer = null
  }
}

function resetView() {
  clearSearchTimer()
  doc.value = null
  objects.value = []
  fields.value = []
  selectedObj.value = ''
  search.value = ''
  searchInput.value = ''
  limit.value = 300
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

function payload(connectionId, sch, format) {
  return {
    connection_id: connectionId,
    schema: sch,
    format: format,
    include_views: !!includeViews.value,
    include_routines: !!includeRoutines.value,
    include_triggers: !!includeTriggers.value,
    include_indexes: !!includeIndexes.value,
    include_foreign_keys: !!includeForeignKeys.value
  }
}

function renderResult(j, d) {
  const data = buildData(d)
  objects.value = data.objects
  fields.value = data.fields
  selectedObj.value = ''
  search.value = ''
  searchInput.value = ''
  limit.value = 300
  clearSearchTimer()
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
  resetView()
  err.value = ''
  exportErr.value = ''
  schemas.value = []
  schema.value = ''
  schemaStatus.value = 'loading'
  loading.value = true
  renderResultLoading()
  if (!conn) {
    loading.value = false
    schemaStatus.value = 'noconn'
    err.value = '未选择有效连接'
    renderResultError('', '未选择有效连接')
    return
  }
  try {
    const cid = await ensureOpen(conn)
    const arr = await getSchemas(cid)
    if (!alive || my !== seq) return
    schemas.value = Array.isArray(arr) ? arr : []
    let def = ''
    try {
      const curDb = S.treeCurDb
      if (curDb && curDb.connId === conn.id && schemas.value.indexOf(curDb.name) >= 0) {
        def = curDb.name
      }
    } catch (e) {}
    if (!def && conn.dbname && schemas.value.indexOf(conn.dbname) >= 0) def = conn.dbname
    if (!def && schemas.value.length) def = schemas.value[0]
    schema.value = def
    schemaStatus.value = 'ready'
    if (def) {
      loadDictionary()
    } else {
      loading.value = false
      renderResultError('', '当前连接没有可用的数据库 / Schema')
    }
  } catch (e) {
    if (!alive || my !== seq) return
    loading.value = false
    schemas.value = []
    schema.value = ''
    schemaStatus.value = 'error'
    const msg = fmtErr(e)
    err.value = msg
    renderResultError('', msg)
  }
}

async function loadDictionary() {
  const conn = findConn(connId.value)
  const sch = schema.value
  if (!conn || !sch) {
    loading.value = false
    resetView()
    renderResultLoading()
    return
  }
  const my = ++seq
  resetView()
  err.value = ''
  exportErr.value = ''
  loading.value = true
  renderResultLoading()
  try {
    const cid = await ensureOpen(conn)
    const j = (await requestDictionary(payload(cid, sch, 'json'))) || {}
    if (!alive || my !== seq) return
    loading.value = false
    if (j.ok !== true) {
      const prefix = errPrefix(j.code)
      const msg = rawErr(j, '加载数据字典失败')
      err.value = msg
      renderResultError(prefix, msg)
      return
    }
    let d = null
    try {
      d = (typeof j.content === 'string') ? JSON.parse(j.content) : j.content
    } catch (e) {
      const pmsg = '解析数据字典 JSON 失败：' + fmtErr(e)
      err.value = pmsg
      renderResultError('', pmsg)
      return
    }
    if (!d || typeof d !== 'object') {
      const emsg = '数据字典返回内容为空或格式错误'
      err.value = emsg
      renderResultError('', emsg)
      return
    }
    doc.value = d
    renderResult(j, d)
  } catch (e) {
    if (!alive || my !== seq) return
    loading.value = false
    const msg = fmtErr(e)
    err.value = msg
    renderResultError('', msg)
  }
}

async function exportCsv() {
  if (exporting.value) return
  const conn = findConn(connId.value)
  const sch = schema.value
  if (!conn || !sch) {
    const nmsg = '请先选择有效的连接与数据库 / Schema'
    err.value = nmsg
    exportErr.value = nmsg
    toast('导出 CSV 失败：' + nmsg, 'i-x')
    return
  }
  const my = ++exportSeq
  exporting.value = true
  err.value = ''
  exportErr.value = ''
  try {
    const cid = await ensureOpen(conn)
    const j = (await requestDictionary(payload(cid, sch, 'csv'))) || {}
    if (!alive || my !== exportSeq) return
    if (j.ok !== true) {
      exporting.value = false
      const prefix = errPrefix(j.code)
      const msg = rawErr(j, '导出 CSV 失败')
      err.value = msg
      exportErr.value = prefix + msg
      toast('导出 CSV 失败：' + prefix + msg, 'i-x')
      return
    }
    const content = (typeof j.content === 'string') ? j.content : (j.content == null ? '' : String(j.content))
    const filename = String(sch) + '_dictionary_' + stamp(new Date()) + '.csv'
    try {
      downloadTextFile(filename, content, 'text/csv;charset=utf-8')
    } catch (e) {
      exporting.value = false
      const dmsg = '生成下载文件失败：' + fmtErr(e)
      err.value = dmsg
      exportErr.value = dmsg
      toast('导出 CSV 失败：' + dmsg, 'i-x')
      return
    }
    window.__uvLastDictExport = { filename: filename, bytes: content.length, content: content }
    exporting.value = false
    exportErr.value = ''
    toast('已导出 CSV：' + filename + '（' + content.length + ' 字节）', 'i-down')
  } catch (e) {
    if (!alive || my !== exportSeq) return
    exporting.value = false
    const msg = fmtErr(e)
    err.value = msg
    exportErr.value = msg
    toast('导出 CSV 失败：' + msg, 'i-x')
  }
}

/* ---------- 事件 ---------- */
function onConnChange(ev) {
  connId.value = ev && ev.target ? ev.target.value : ''
  loadSchemas()
}

function onSchemaChange(ev) {
  schema.value = ev && ev.target ? ev.target.value : ''
  selectedObj.value = ''
  limit.value = 300
  loadDictionary()
}

function onRefresh() {
  if (loading.value) return
  if (schema.value) loadDictionary()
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
    search.value = searchInput.value
    limit.value = 300
  }, 220)
}

function showMore() {
  limit.value += 300
}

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
})
</script>

<template>
  <div class="pane active" :data-tab="tab && tab.id">
    <div class="pane-body">
      <div v-if="!conns.length" class="muted">没有可用的 SQL 连接</div>
      <template v-else>
        <div class="card" style="margin-bottom:12px">
          <div class="card-h">
            <svg class="ic" aria-hidden="true"><use href="#i-tb"/></svg>数据字典
            <span class="muted">POST /api/dictionary</span>
            <span class="spacer"></span>
          </div>
          <div class="card-b">
            <div class="muted" style="font-size:12px">真实 POST /api/dictionary · 仅 SQL 连接（Redis / MongoDB 不支持）</div>
          </div>
        </div>

        <div class="dc-grid" style="display:grid;grid-template-columns:minmax(240px,300px) minmax(0,1fr);gap:12px;align-items:start">
          <div class="card">
            <div class="card-h">
              <svg class="ic" aria-hidden="true"><use href="#i-db"/></svg>连接与库
              <span class="spacer"></span>
              <span class="muted">GET /api/meta/schemas</span>
            </div>
            <div class="card-b" style="display:flex;flex-direction:column;gap:8px">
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
              <div style="display:flex;flex-direction:column;gap:4px">
                <label class="sw"><input type="checkbox" id="dcRealViews" v-model="includeViews" @change="loadDictionary"> 视图（include_views）</label>
                <label class="sw"><input type="checkbox" id="dcRealRoutines" v-model="includeRoutines" @change="loadDictionary"> 存储过程/函数（include_routines）</label>
                <label class="sw"><input type="checkbox" id="dcRealTriggers" v-model="includeTriggers" @change="loadDictionary"> 触发器（include_triggers）</label>
                <label class="sw"><input type="checkbox" id="dcRealIndexes" v-model="includeIndexes" @change="loadDictionary"> 索引（include_indexes）</label>
                <label class="sw"><input type="checkbox" id="dcRealFKs" v-model="includeForeignKeys" @change="loadDictionary"> 外键（include_foreign_keys）</label>
              </div>
              <div id="dcRealErr" class="mono" style="color:var(--danger);font-size:12px;white-space:pre-wrap">{{ err }}</div>
            </div>
          </div>

          <div class="card">
            <div class="card-h">
              <svg class="ic" aria-hidden="true"><use href="#i-tb"/></svg>结果
              <span class="spacer"></span>
              <button type="button" class="btn ghost" id="dcRealRefresh" :disabled="loading" @click="onRefresh">
                <svg class="ic" aria-hidden="true"><use href="#i-refresh"/></svg>{{ refreshLabel }}
              </button>
              <button type="button" class="btn ghost" id="dcRealExport" :disabled="loading || exporting" @click="exportCsv">
                <svg class="ic" aria-hidden="true"><use href="#i-down"/></svg>{{ exportLabel }}
              </button>
            </div>
            <div class="card-b">
              <div id="dcRealExportErr" class="mono" style="color:var(--danger);font-size:12px;white-space:pre-wrap;margin-bottom:8px">{{ exportErr }}</div>
              <div id="dcRealResult">
                <div v-if="resultState === 'loading'" class="muted" style="font-size:12px">{{ resultLoadingText }}</div>
                <div v-else-if="resultState === 'error'" class="mono" style="color:var(--danger);font-size:12px;white-space:pre-wrap;line-height:1.6">{{ resultErrorPrefix + resultErrorMsg }}</div>
                <template v-else>
                  <div id="dcRealSummary" class="mono" style="font-size:12px;margin-bottom:4px">{{ summary }}</div>
                  <div id="dcRealMeta" class="muted" style="font-size:12px;margin-bottom:8px">生成时间 {{ meta.generated_at }} · 文档 {{ meta.bytes }} 字节</div>
                  <div style="display:flex;gap:8px;align-items:center;flex-wrap:wrap;margin-bottom:8px">
                    <input
                      id="dcRealSearch" class="inp" placeholder="搜索对象名 / 列名 / 注释 / 类型"
                      style="flex:1;min-width:180px" :value="searchInput" @input="onSearchInput">
                    <span id="dcRealObjCount" class="muted" style="font-size:12px">对象 {{ filteredObjects.length }}</span>
                    <span id="dcRealFieldCount" class="muted" style="font-size:12px">字段 {{ filteredFields.length }} / {{ fields.length }}</span>
                  </div>
                  <div class="muted" style="font-size:12px;margin:6px 0 4px">对象（表 / 视图），点击一行按该对象筛选字段</div>
                  <div style="overflow-x:auto">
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
                      </tbody>
                    </table>
                  </div>
                  <div class="muted" style="font-size:12px;margin:10px 0 4px">字段</div>
                  <div style="overflow-x:auto">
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
                  <div id="dcRealFieldEmpty" class="muted" style="font-size:12px;margin-top:6px" v-show="filteredFields.length === 0">当前没有匹配的字段</div>
                  <div id="dcRealMore" style="margin-top:8px">
                    <button v-if="remainingFields > 0" type="button" class="btn ghost" @click="showMore">显示更多（剩余 {{ remainingFields }} 行）</button>
                  </div>
                </template>
              </div>
            </div>
          </div>
        </div>
      </template>
    </div>
  </div>
</template>

<style>
.dc-grid{display:grid;grid-template-columns:minmax(240px,300px) minmax(0,1fr);gap:12px;align-items:start}
@media (max-width:820px){
  .dc-grid{grid-template-columns:1fr!important}
}
</style>
