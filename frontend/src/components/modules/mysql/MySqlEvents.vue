<script setup>
import { computed, reactive, ref, watch, onBeforeUnmount } from 'vue'
import { enc } from '../../../api'
import { S, ensureOpen, toast } from '../../../store'
import {
  isMySqlConn, engineLabel, errText, apiErr, reqJson, mysqlConnections, findMySqlConn,
  normalizeSchemaList, normalizeEvent, dropEventSql, copyText
} from './mysqlObjects'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

let alive = true
let loadSeq = 0
let createPreviewTimer = null
let createPreviewSeq = 0
let defPreviewTimer = null
let defPreviewSeq = 0

/* ---------- 连接 ---------- */
const conns = computed(() => mysqlConnections(S.connections || [], props.conn))
const initialConnId = () => {
  if (isMySqlConn(props.conn) && props.conn.id) return props.conn.id
  if (conns.value.some(c => c.id === S.curConnId)) return S.curConnId
  return (conns.value[0] && conns.value[0].id) || ''
}
const selectedConnId = ref(initialConnId())
const curConn = computed(() =>
  findMySqlConn(conns.value, S.connections || [], props.conn, selectedConnId.value) ||
  (isMySqlConn(props.conn) ? props.conn : null) ||
  conns.value[0] || null
)

/* ---------- 状态 ---------- */
const schemas = ref([])
const schemaSel = ref('')
const schemasError = ref('')

const events = ref([])
const loading = ref(false)
const listError = ref('')
const actionError = ref('')
const lastSql = ref([])
const busy = ref('')

const scheduler = reactive({
  loading: false,
  busy: false,
  value: '',
  error: '',
  sql: ''
})

const createModal = reactive({
  open: false,
  name: '',
  schedule: '',
  body: '',
  comment: '',
  enabled: true,
  error: '',
  busy: false,
  previewLoading: false,
  previewSql: '',
  previewError: ''
})

const defModal = reactive({
  open: false,
  name: '',
  ddl: '',
  original: '',
  error: '',
  busy: false,
  previewLoading: false,
  previewSql: '',
  previewError: ''
})

const delModal = reactive({
  open: false,
  name: '',
  error: ''
})

/* ---------- 派生 ---------- */
const allEvents = computed(() => events.value.map(normalizeEvent))
const isSchedulerOn = computed(() => String(scheduler.value || '').trim().toUpperCase() === 'ON')
const delSql = computed(() =>
  schemaSel.value && delModal.name ? dropEventSql(schemaSel.value, delModal.name) : ''
)

function setLastSql(j) {
  if (j && Array.isArray(j.sql)) lastSql.value = j.sql.slice()
  else if (j && j.sql) lastSql.value = [String(j.sql)]
}

/* ---------- 调度器 ---------- */
async function loadScheduler(cid) {
  scheduler.loading = true
  scheduler.error = ''
  try {
    const j = await reqJson('/api/admin/variables?' + enc({ connection_id: cid, q: 'event_scheduler' }))
    if (!alive) return
    if (!j || j.ok === false) {
      scheduler.value = ''
      scheduler.error = apiErr(j, '读取事件调度器状态失败')
      return
    }
    const items = Array.isArray(j.items) ? j.items : []
    const hit = items.find(x => String((x && x.name) || '').toLowerCase() === 'event_scheduler')
    if (!hit) {
      scheduler.value = ''
      scheduler.error = '后端 /api/admin/variables 未返回 event_scheduler 变量'
      return
    }
    scheduler.value = String(hit.value == null ? '' : hit.value)
  } catch (e) {
    if (!alive) return
    scheduler.value = ''
    scheduler.error = errText(e)
  } finally {
    if (alive) scheduler.loading = false
  }
}

async function toggleScheduler() {
  if (scheduler.loading || scheduler.busy) return
  const c = curConn.value
  if (!c) { scheduler.error = '未选择 MySQL / MariaDB 连接'; return }
  const target = isSchedulerOn.value ? 'OFF' : 'ON'
  scheduler.busy = true
  scheduler.error = ''
  actionError.value = ''
  try {
    const cid = await ensureOpen(c)
    const j = await reqJson('/api/admin/set_variable', {
      method: 'POST',
      body: { connection_id: cid, name: 'event_scheduler', value: target }
    })
    if (!alive) return
    if (j && j.sql) {
      scheduler.sql = String(j.sql)
      lastSql.value = [String(j.sql)]
    }
    if (!j || j.ok === false) {
      scheduler.error = apiErr(j, '修改事件调度器状态失败')
      return
    }
    toast('event_scheduler = ' + target + (j.note ? '（' + j.note + '）' : ''))
    await loadScheduler(cid)
  } catch (e) {
    if (!alive) return
    scheduler.error = errText(e)
  } finally {
    if (alive) scheduler.busy = false
  }
}

/* ---------- 加载 ---------- */
async function loadEvents(cid, schema, seq) {
  const j = await reqJson('/api/meta/events?' + enc({ connection_id: cid, schema }))
  if (!alive || seq !== loadSeq) return
  if (!j || j.ok === false) {
    events.value = []
    listError.value = apiErr(j, '读取事件列表失败')
    return
  }
  events.value = Array.isArray(j.events) ? j.events : []
  listError.value = ''
}

async function loadSchemas(cid, seq, keep) {
  const j = await reqJson('/api/meta/schemas?' + enc({ connection_id: cid }))
  if (!alive || seq !== loadSeq) return
  if (!j || j.ok === false) {
    schemas.value = []
    schemasError.value = apiErr(j, '读取数据库列表失败')
    schemaSel.value = ''
    return
  }
  schemasError.value = ''
  const names = normalizeSchemaList(j)
  schemas.value = names
  if (keep && names.includes(keep)) {
    schemaSel.value = keep
    return
  }
  const c = curConn.value
  const tc = (S.treeCurDb && c && S.treeCurDb.connId === c.id) ? (S.treeCurDb.name || '') : ''
  const dbn = c && c.dbname ? c.dbname : ''
  if (tc && names.includes(tc)) schemaSel.value = tc
  else if (dbn && names.includes(dbn)) schemaSel.value = dbn
  else if (names.includes('devdb')) schemaSel.value = 'devdb'
  else schemaSel.value = names[0] || ''
}

async function loadAll() {
  const c = curConn.value
  if (!c) {
    schemas.value = []
    schemaSel.value = ''
    events.value = []
    listError.value = '未选择 MySQL / MariaDB 连接'
    scheduler.value = ''
    scheduler.error = ''
    return
  }
  const seq = ++loadSeq
  loading.value = true
  listError.value = ''
  schemasError.value = ''
  const keepSchema = schemaSel.value
  try {
    const cid = await ensureOpen(c)
    if (!alive || seq !== loadSeq) return
    await Promise.all([loadScheduler(cid), loadSchemas(cid, seq, keepSchema)])
    if (!alive || seq !== loadSeq) return
    if (!schemaSel.value) {
      events.value = []
      listError.value = schemasError.value || '没有可用的数据库 schema'
      return
    }
    await loadEvents(cid, schemaSel.value, seq)
  } catch (e) {
    if (!alive || seq !== loadSeq) return
    events.value = []
    listError.value = errText(e)
    if (!scheduler.loading) {
      scheduler.value = ''
      scheduler.error = errText(e)
    }
  } finally {
    if (alive && seq === loadSeq) loading.value = false
  }
}

async function reloadEvents() {
  const c = curConn.value
  if (!c) return
  if (!schemaSel.value) {
    events.value = []
    listError.value = '没有可用的数据库 schema'
    return
  }
  const seq = ++loadSeq
  loading.value = true
  listError.value = ''
  try {
    const cid = await ensureOpen(c)
    if (!alive || seq !== loadSeq) return
    await loadEvents(cid, schemaSel.value, seq)
  } catch (e) {
    if (!alive || seq !== loadSeq) return
    events.value = []
    listError.value = errText(e)
  } finally {
    if (alive && seq === loadSeq) loading.value = false
  }
}

function refresh() {
  if (loading.value || busy.value) return
  actionError.value = ''
  loadAll()
}

/* ---------- 连接 / Schema ---------- */
function onConnChange(e) {
  const id = e && e.target ? e.target.value : ''
  if (!id || id === selectedConnId.value) return
  selectedConnId.value = id
}
watch(selectedConnId, (id, old) => {
  if (!id || id === old) return
  resetState()
  loadAll()
})
watch(() => props.conn && props.conn.id, id => {
  if (id && isMySqlConn(props.conn) && id !== selectedConnId.value) selectedConnId.value = id
})
watch(() => (S.treeCurDb && curConn.value && S.treeCurDb.connId === curConn.value.id) ? S.treeCurDb.name : '', (nm) => {
  if (!nm || nm === schemaSel.value || !schemas.value.includes(nm) || loading.value || busy.value) return
  schemaSel.value = nm
  actionError.value = ''
  reloadEvents()
})

function onSchemaChange(e) {
  const val = e && e.target ? e.target.value : ''
  if (!val || val === schemaSel.value) return
  schemaSel.value = val
  actionError.value = ''
  lastSql.value = []
  reloadEvents()
}

function resetState() {
  schemas.value = []
  schemaSel.value = ''
  schemasError.value = ''
  events.value = []
  listError.value = ''
  actionError.value = ''
  lastSql.value = []
  scheduler.value = ''
  scheduler.error = ''
  scheduler.sql = ''
  createModal.open = false
  createModal.error = ''
  defModal.open = false
  defModal.error = ''
  delModal.open = false
  delModal.error = ''
}

/* ---------- 行操作 ---------- */
async function toggleEvent(ev) {
  if (busy.value) return
  const c = curConn.value
  if (!c) { actionError.value = '未选择 MySQL / MariaDB 连接'; return }
  if (!schemaSel.value) { actionError.value = '未选择数据库 schema'; return }
  const action = ev.statusEnabled ? 'disable' : 'enable'
  actionError.value = ''
  busy.value = 'toggle:' + ev.name
  try {
    const cid = await ensureOpen(c)
    const j = await reqJson('/api/alter/event', {
      method: 'POST',
      body: { connection_id: cid, schema: schemaSel.value, name: ev.name, action }
    })
    if (!alive) return
    setLastSql(j)
    if (!j || j.ok === false) {
      actionError.value = apiErr(j, '修改事件状态失败')
      return
    }
    toast('事件已' + (ev.statusEnabled ? '禁用' : '启用') + '：' + ev.name)
    await reloadEvents()
  } catch (e) {
    if (!alive) return
    actionError.value = errText(e)
  } finally {
    if (alive) busy.value = ''
  }
}

function openDelete(ev) {
  if (busy.value) return
  actionError.value = ''
  delModal.name = ev.name
  delModal.error = ''
  delModal.open = true
}
function closeDelete() {
  if (busy.value === 'delete') return
  delModal.open = false
  delModal.error = ''
}
async function confirmDelete() {
  if (busy.value) return
  const c = curConn.value
  if (!c) { delModal.error = '未选择 MySQL / MariaDB 连接'; return }
  if (!schemaSel.value) { delModal.error = '未选择数据库 schema'; return }
  delModal.error = ''
  busy.value = 'delete'
  try {
    const cid = await ensureOpen(c)
    const j = await reqJson('/api/alter/event', {
      method: 'POST',
      body: { connection_id: cid, schema: schemaSel.value, name: delModal.name, action: 'drop' }
    })
    if (!alive) return
    setLastSql(j)
    if (!j || j.ok === false) {
      delModal.error = apiErr(j, '删除事件失败')
      return
    }
    const nm = delModal.name
    delModal.open = false
    actionError.value = ''
    toast('事件已删除：' + nm)
    await reloadEvents()
  } catch (e) {
    if (!alive) return
    delModal.error = errText(e)
  } finally {
    if (alive) busy.value = ''
  }
}

/* ---------- 新建事件 ---------- */
function clearCreatePreview() {
  createPreviewSeq++
  if (createPreviewTimer) { clearTimeout(createPreviewTimer); createPreviewTimer = null }
  createModal.previewLoading = false
  createModal.previewSql = ''
  createModal.previewError = ''
}

function openCreate() {
  if (busy.value || loading.value || !curConn.value || !schemaSel.value) return
  actionError.value = ''
  clearCreatePreview()
  createModal.open = true
  createModal.name = ''
  createModal.schedule = ''
  createModal.body = ''
  createModal.comment = ''
  createModal.enabled = true
  createModal.error = ''
  createModal.busy = false
}
function closeCreate() {
  if (createModal.busy) return
  createModal.open = false
  createModal.error = ''
  clearCreatePreview()
}

function createPreviewPayload(cid) {
  const payload = {
    connection_id: cid,
    schema: schemaSel.value,
    name: String(createModal.name || '').trim(),
    action: 'create',
    schedule: String(createModal.schedule || '').trim(),
    body: String(createModal.body || '').trim(),
    enabled: !!createModal.enabled
  }
  const comment = String(createModal.comment || '').trim()
  if (comment) payload.comment = comment
  return payload
}

async function requestCreatePreview() {
  createPreviewTimer = null
  if (!createModal.open) return
  const c = curConn.value
  if (!c) return
  const name = String(createModal.name || '').trim()
  const schedule = String(createModal.schedule || '').trim()
  const body = String(createModal.body || '').trim()
  if (!name || !schedule || !body) {
    createModal.previewLoading = false
    createModal.previewSql = ''
    createModal.previewError = ''
    return
  }
  const seq = ++createPreviewSeq
  createModal.previewLoading = true
  try {
    const cid = await ensureOpen(c)
    const payload = createPreviewPayload(cid)
    payload.preview = true
    const j = await reqJson('/api/alter/event', { method: 'POST', body: payload })
    if (!alive || seq !== createPreviewSeq || !createModal.open) return
    if (!j || j.ok === false) {
      createModal.previewSql = ''
      createModal.previewError = apiErr(j, '生成 SQL 预览失败')
      return
    }
    createModal.previewError = ''
    createModal.previewSql = Array.isArray(j.sql) ? j.sql.join('\n') : String(j.sql || '')
  } catch (e) {
    if (alive && seq === createPreviewSeq) {
      createModal.previewSql = ''
      createModal.previewError = errText(e)
    }
  } finally {
    if (alive && seq === createPreviewSeq) createModal.previewLoading = false
  }
}

watch(
  () => [createModal.open, createModal.name, createModal.schedule, createModal.body, createModal.comment, createModal.enabled],
  () => {
    if (!createModal.open) return
    if (createPreviewTimer) clearTimeout(createPreviewTimer)
    createPreviewTimer = setTimeout(requestCreatePreview, 320)
  }
)

async function submitCreate() {
  if (createModal.busy) return
  const c = curConn.value
  if (!c) { createModal.error = '未选择 MySQL / MariaDB 连接'; return }
  if (!schemaSel.value) { createModal.error = '未选择数据库 schema'; return }
  createModal.error = ''
  createModal.busy = true
  try {
    const cid = await ensureOpen(c)
    const payload = createPreviewPayload(cid)
    const j = await reqJson('/api/alter/event', { method: 'POST', body: payload })
    if (!alive) return
    setLastSql(j)
    if (!j || j.ok === false) {
      createModal.error = apiErr(j, '创建事件失败')
      return
    }
    const nm = payload.name
    createModal.open = false
    clearCreatePreview()
    toast('事件已创建：' + nm)
    await reloadEvents()
  } catch (e) {
    if (!alive) return
    createModal.error = errText(e)
  } finally {
    if (alive) createModal.busy = false
  }
}

/* ---------- 查看 / 修改事件定义 ---------- */
function clearDefPreview() {
  defPreviewSeq++
  if (defPreviewTimer) { clearTimeout(defPreviewTimer); defPreviewTimer = null }
  defModal.previewLoading = false
  defModal.previewSql = ''
  defModal.previewError = ''
}

function openDef(ev) {
  if (busy.value) return
  actionError.value = ''
  clearDefPreview()
  defModal.open = true
  defModal.name = ev.name
  defModal.ddl = ev.ddl || ''
  defModal.original = ev.ddl || ''
  defModal.error = ''
  defModal.busy = false
}
function closeDef() {
  if (defModal.busy) return
  defModal.open = false
  defModal.error = ''
  clearDefPreview()
}

async function requestDefPreview() {
  defPreviewTimer = null
  if (!defModal.open) return
  const c = curConn.value
  if (!c) return
  const definition = String(defModal.ddl || '').trim()
  if (!definition) {
    defModal.previewLoading = false
    defModal.previewSql = ''
    defModal.previewError = ''
    return
  }
  const seq = ++defPreviewSeq
  defModal.previewLoading = true
  try {
    const cid = await ensureOpen(c)
    const j = await reqJson('/api/alter/event', {
      method: 'POST',
      body: {
        connection_id: cid,
        schema: schemaSel.value,
        name: defModal.name,
        definition,
        preview: true
      }
    })
    if (!alive || seq !== defPreviewSeq || !defModal.open) return
    if (!j || j.ok === false) {
      defModal.previewSql = ''
      defModal.previewError = apiErr(j, '生成 ALTER SQL 预览失败')
      return
    }
    defModal.previewError = ''
    defModal.previewSql = Array.isArray(j.sql) ? j.sql.join('\n') : String(j.sql || '')
  } catch (e) {
    if (alive && seq === defPreviewSeq) {
      defModal.previewSql = ''
      defModal.previewError = errText(e)
    }
  } finally {
    if (alive && seq === defPreviewSeq) defModal.previewLoading = false
  }
}

watch(
  () => [defModal.open, defModal.ddl, defModal.name],
  () => {
    if (!defModal.open) return
    if (defPreviewTimer) clearTimeout(defPreviewTimer)
    defPreviewTimer = setTimeout(requestDefPreview, 320)
  }
)

async function saveDef() {
  if (defModal.busy) return
  const c = curConn.value
  if (!c) { defModal.error = '未选择 MySQL / MariaDB 连接'; return }
  if (!schemaSel.value) { defModal.error = '未选择数据库 schema'; return }
  defModal.error = ''
  defModal.busy = true
  try {
    const cid = await ensureOpen(c)
    const j = await reqJson('/api/alter/event', {
      method: 'POST',
      body: {
        connection_id: cid,
        schema: schemaSel.value,
        name: defModal.name,
        definition: String(defModal.ddl || '').trim()
      }
    })
    if (!alive) return
    setLastSql(j)
    if (!j || j.ok === false) {
      defModal.error = apiErr(j, '修改事件定义失败')
      return
    }
    const nm = defModal.name
    defModal.open = false
    clearDefPreview()
    toast('事件定义已更新：' + nm)
    await reloadEvents()
  } catch (e) {
    if (!alive) return
    defModal.error = errText(e)
  } finally {
    if (alive) defModal.busy = false
  }
}

async function copySql(text) {
  if (!text) return
  const ok = await copyText(text)
  toast(ok ? '已复制到剪贴板' : '复制失败', ok ? '' : 'i-x')
}

onBeforeUnmount(() => {
  alive = false
  if (createPreviewTimer) { clearTimeout(createPreviewTimer); createPreviewTimer = null }
  if (defPreviewTimer) { clearTimeout(defPreviewTimer); defPreviewTimer = null }
})

loadAll()
</script>

<template>
  <div class="pane active" :data-tab="tab && tab.id">
    <div class="pane-body">
      <div class="card">
        <div class="card-h ev-head">
          <svg class="ic"><use href="#i-ev"/></svg>事件
          <span class="muted mono">/api/meta/events · /api/alter/event</span>
          <span class="spacer"></span>
          <label class="field ev-sel-field">连接
            <select class="inp ev-sel" :value="selectedConnId" :disabled="loading || !!busy" @change="onConnChange">
              <option v-for="x in conns" :key="x.id" :value="x.id">{{ x.name }} · {{ x.db }}</option>
              <option v-if="curConn && !conns.some(x => x.id === curConn.id)" :value="curConn.id">{{ curConn.name }} · {{ curConn.db }}</option>
            </select>
          </label>
          <label class="field ev-sel-field">Schema
            <select class="inp ev-sel" :value="schemaSel" :disabled="loading || !!busy || !schemas.length" @change="onSchemaChange">
              <option v-if="!schemas.length" value="">{{ schemasError ? '读取失败' : '无可用 schema' }}</option>
              <option v-for="s in schemas" :key="s" :value="s">{{ s }}</option>
            </select>
          </label>
        </div>
      </div>

      <div class="card">
        <div class="card-h ev-sched-card">
          <svg class="ic"><use href="#i-ev"/></svg>
          <span>事件调度器</span>
          <span class="muted">event_scheduler · /api/admin/variables</span>
          <span class="spacer"></span>
          <span v-if="scheduler.loading" class="badge n">读取中…</span>
          <span v-else-if="isSchedulerOn" class="badge g">运行中 ON</span>
          <span v-else class="badge n">已关闭 {{ scheduler.value || 'OFF' }}</span>
          <button
            class="btn ghost ev-sched-btn"
            :disabled="scheduler.loading || scheduler.busy || !curConn"
            @click="toggleScheduler"
          >{{ scheduler.busy ? '执行中…' : (isSchedulerOn ? '关闭调度器' : '开启调度器') }}</button>
        </div>
        <div v-if="scheduler.error" class="card-b">
          <div class="ev-err">{{ scheduler.error }}</div>
        </div>
      </div>

      <div class="card">
        <div class="card-h ev-list-head">
          <svg class="ic"><use href="#i-ev"/></svg>
          <span>事件列表</span>
          <span class="spacer"></span>
          <button class="btn ghost" :disabled="loading || !!busy" @click="refresh">
            <svg class="ic"><use href="#i-refresh"/></svg>刷新
          </button>
          <span class="badge g">{{ allEvents.length }} 个</span>
          <button class="btn run" :disabled="loading || !!busy || !curConn || !schemaSel" @click="openCreate">
            <svg class="ic"><use href="#i-plus-tab"/></svg>新建事件
          </button>
        </div>
        <div class="card-b" style="overflow-x:auto">
          <div v-if="actionError" class="ev-err">{{ actionError }}</div>

          <div v-if="loading && !allEvents.length" class="empty ev-empty">
            <span class="spin"></span><span>正在加载事件…</span>
          </div>
          <div v-else-if="listError" class="ev-err">{{ listError }}</div>
          <div v-else-if="!allEvents.length" class="empty ev-empty">
            <svg class="ic"><use href="#i-ev"/></svg>
            <b>暂无事件</b>
            <span>当前 schema 下没有 EVENT 对象，可点击「新建事件」创建。</span>
          </div>
          <template v-else>
            <table class="mini ev-tbl">
              <thead>
                <tr>
                  <th>事件名</th>
                  <th>调度计划</th>
                  <th>状态</th>
                  <th>上次执行</th>
                  <th>下次执行</th>
                  <th style="text-align:right">操作</th>
                </tr>
              </thead>
              <tbody>
                <tr v-for="r in allEvents" :key="r.name">
                  <td><b class="mono">{{ r.name }}</b></td>
                  <td class="mono ev-sched" :title="r.schedule">{{ r.schedule }}</td>
                  <td><span class="badge" :class="r.statusBadge" :title="r.rawStatus">{{ r.status }}</span></td>
                  <td class="mono dim">{{ r.lastExecuted }}</td>
                  <td class="mono dim" :title="r.nextExecuted === '—' ? '后端 /api/meta/events 未返回下次执行时间' : '执行时间'">{{ r.nextExecuted }}</td>
                  <td style="text-align:right;white-space:nowrap">
                    <button class="btn ghost ev-act" :disabled="!!busy || loading || !schemaSel" @click="toggleEvent(r)">
                      {{ r.statusEnabled ? '禁用' : '启用' }}
                    </button>
                    <button class="btn ghost ev-act" :disabled="loading || !!busy || !schemaSel" @click="openDef(r)">查看定义</button>
                    <button class="btn ghost ev-act" :disabled="!!busy || loading || !schemaSel" @click="openDelete(r)">删除</button>
                  </td>
                </tr>
              </tbody>
            </table>
          </template>

          <div class="muted ev-note">
            仅 MySQL / MariaDB 支持事件（EVENT）；事件按定义自动调度执行，修改后由调度器即时生效。
            周期事件的下次执行时间后端 /api/meta/events 未返回，表中显示 —。
          </div>
          <div v-if="lastSql.length" class="ev-last">
            <div class="du-sec-t">最近操作 SQL</div>
            <pre class="bk-cmd mono">{{ lastSql.join('\n') }}</pre>
          </div>
        </div>
      </div>
    </div>

    <!-- 新建事件弹窗 -->
    <div v-if="createModal.open" class="modal-backdrop" @click.self="closeCreate">
      <div class="modal" style="width:620px" role="dialog" aria-modal="true" aria-label="新建事件">
        <div class="modal-h">
          <svg class="ic"><use href="#i-ev"/></svg>新建事件
          <span class="muted mono">{{ schemaSel }}</span>
          <span class="spacer"></span>
          <button class="icon-btn" title="关闭" :disabled="createModal.busy" @click="closeCreate">
            <svg class="ic"><use href="#i-x"/></svg>
          </button>
        </div>
        <div class="modal-b">
          <div class="ev-form-grid">
            <label class="field">事件名
              <input class="inp mono" v-model="createModal.name" placeholder="ev_daily_cleanup" :disabled="createModal.busy">
            </label>
            <label class="field ev-span2">调度计划（ON SCHEDULE）
              <input class="inp mono" v-model="createModal.schedule" placeholder="EVERY 1 DAY STARTS CURRENT_TIMESTAMP + INTERVAL 1 DAY" :disabled="createModal.busy">
            </label>
            <label class="field ev-span2">事件体（DO）
              <textarea class="inp mono ev-ta" rows="3" v-model="createModal.body" placeholder="SELECT 1" :disabled="createModal.busy"></textarea>
            </label>
            <label class="field">注释（COMMENT，可选）
              <input class="inp" v-model="createModal.comment" placeholder="可选说明" :disabled="createModal.busy">
            </label>
            <label class="ur-check ev-enable">
              <input type="checkbox" v-model="createModal.enabled" :disabled="createModal.busy">创建后启用（ENABLE）
            </label>
          </div>
          <div>
            <div class="du-sec-t">SQL 预览（真实后端 /api/alter/event · preview:true）</div>
            <div v-if="createModal.previewLoading" class="muted ev-hint"><span class="spin"></span> 生成预览中…</div>
            <pre v-else-if="createModal.previewSql" class="bk-cmd mono">{{ createModal.previewSql }}</pre>
            <div v-else-if="createModal.previewError" class="ev-err">{{ createModal.previewError }}</div>
            <div v-else class="muted ev-hint">填写事件名、调度计划与事件体后自动生成 SQL 预览。</div>
          </div>
          <div v-if="createModal.error" class="ev-err">{{ createModal.error }}</div>
        </div>
        <div class="modal-f">
          <button class="btn ghost" :disabled="createModal.busy" @click="closeCreate">取消</button>
          <span class="spacer"></span>
          <button class="btn run" :disabled="createModal.busy" @click="submitCreate">
            <svg class="ic"><use href="#i-check"/></svg>{{ createModal.busy ? '创建中…' : '创建事件' }}
          </button>
        </div>
      </div>
    </div>

    <!-- 事件定义弹窗 -->
    <div v-if="defModal.open" class="modal-backdrop" @click.self="closeDef">
      <div class="modal" style="width:680px" role="dialog" aria-modal="true" aria-label="事件定义">
        <div class="modal-h">
          <svg class="ic"><use href="#i-edit"/></svg>事件定义 · <span class="mono">{{ defModal.name }}</span>
          <span class="spacer"></span>
          <button class="icon-btn" title="关闭" :disabled="defModal.busy" @click="closeDef">
            <svg class="ic"><use href="#i-x"/></svg>
          </button>
        </div>
        <div class="modal-b">
          <label class="field">DDL（来自 /api/meta/events 的 ddl 字段，可编辑后保存）
            <textarea class="inp mono ev-ta" rows="8" v-model="defModal.ddl" :disabled="defModal.busy"></textarea>
          </label>
          <div>
            <div class="du-sec-t">将执行的 SQL 预览（/api/alter/event · preview:true）</div>
            <div v-if="defModal.previewLoading" class="muted ev-hint"><span class="spin"></span> 生成预览中…</div>
            <pre v-else-if="defModal.previewSql" class="bk-cmd mono">{{ defModal.previewSql }}</pre>
            <div v-else-if="defModal.previewError" class="ev-err">{{ defModal.previewError }}</div>
            <div v-else class="muted ev-hint">编辑上方 DDL 后自动生成 ALTER EVENT 预览。</div>
          </div>
          <div v-if="defModal.error" class="ev-err">{{ defModal.error }}</div>
        </div>
        <div class="modal-f">
          <button class="btn ghost" :disabled="defModal.busy" @click="copySql(defModal.ddl)">
            <svg class="ic"><use href="#i-copy"/></svg>复制 DDL
          </button>
          <span class="spacer"></span>
          <button class="btn ghost" :disabled="defModal.busy" @click="closeDef">关闭</button>
          <button class="btn run" :disabled="defModal.busy" @click="saveDef">
            <svg class="ic"><use href="#i-check"/></svg>{{ defModal.busy ? '保存中…' : '保存修改' }}
          </button>
        </div>
      </div>
    </div>

    <!-- 删除确认弹窗 -->
    <div v-if="delModal.open" class="modal-backdrop" style="z-index:90" @click.self="closeDelete">
      <div class="modal" style="width:440px" role="alertdialog" aria-modal="true" aria-label="删除事件确认">
        <div class="modal-h">
          <span>删除事件？</span>
          <span class="spacer"></span>
          <button class="icon-btn" title="关闭" :disabled="busy === 'delete'" @click="closeDelete">
            <svg class="ic"><use href="#i-x"/></svg>
          </button>
        </div>
        <div class="modal-b">
          <div class="mono" style="font-weight:600">{{ delModal.name }}</div>
          <div class="muted" style="font-size:12px">
            将调用真实后端 <span class="mono">POST /api/alter/event</span>（action: drop），此操作不可撤销。
          </div>
          <pre class="bk-cmd mono">{{ delSql }}</pre>
          <div v-if="delModal.error" class="ev-err">{{ delModal.error }}</div>
        </div>
        <div class="modal-f">
          <button class="btn ghost" :disabled="busy === 'delete'" @click="closeDelete">取消</button>
          <span class="spacer"></span>
          <button class="btn danger" :disabled="busy === 'delete'" @click="confirmDelete">
            <svg class="ic"><use href="#i-tr"/></svg>{{ busy === 'delete' ? '删除中…' : '确认删除' }}
          </button>
        </div>
      </div>
    </div>
  </div>
</template>

<style scoped>
.ev-head { flex-wrap: wrap; row-gap: 6px; }
.ev-sel-field { flex-direction: row; align-items: center; gap: 6px; margin: 0; }
.ev-sel { width: 170px; height: 28px; }
.ev-sched-card { flex-wrap: wrap; row-gap: 6px; }
.ev-sched-btn { margin-left: 8px; }
.ev-list-head { flex-wrap: wrap; row-gap: 6px; }
.ev-err {
  margin-top: 4px;
  font-size: 11.5px;
  line-height: 1.5;
  color: var(--danger);
  white-space: pre-wrap;
  word-break: break-word;
}
.ev-empty { min-height: 140px; padding: 16px 8px; }
.ev-tbl th, .ev-tbl td { white-space: nowrap; }
.ev-tbl .ev-sched { white-space: normal; }
.ev-note { font-size: 12px; margin-top: 8px; }
.ev-last { margin-top: 10px; }
.ev-act { height: 24px; font-size: 11.5px; padding: 0 6px; }
.ev-sched { font-size: 11px; white-space: normal; min-width: 180px; }
.ev-hint { font-size: 11.5px; display: flex; align-items: center; gap: 6px; }
.ev-form-grid {
  display: grid;
  grid-template-columns: repeat(2, minmax(0, 1fr));
  gap: 10px;
  align-items: end;
}
.ev-form-grid .inp { width: 100%; height: 28px; box-sizing: border-box; min-width: 0; }
.ev-span2 { grid-column: 1 / -1; }
.ev-enable { margin-top: 0; }
.ev-ta {
  height: auto !important;
  min-height: 70px;
  padding: 7px 8px;
  line-height: 1.5;
  resize: vertical;
  font-size: 11.5px;
}
.btn:disabled { opacity: .5; cursor: not-allowed; }
@media (max-width: 700px) {
  .ev-sel-field { width: 100%; }
  .ev-sel { width: 100% !important; flex: 1; min-width: 0; }
  .ev-form-grid { grid-template-columns: 1fr; }
  .ev-span2 { grid-column: auto; }
  .ev-sched-btn { margin-left: 0; }
}
</style>
