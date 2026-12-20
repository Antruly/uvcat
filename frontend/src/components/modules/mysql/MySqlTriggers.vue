<script setup>
import { computed, reactive, ref, watch, onBeforeUnmount } from 'vue'
import { enc } from '../../../api'
import { S, ensureOpen, toast } from '../../../store'
import {
  isMySqlConn, errText, apiErr, reqJson, mysqlConnections, findMySqlConn,
  normalizeSchemaList, normalizeTrigger, truncateDef, dropTriggerSql, copyText
} from './mysqlObjects'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

let alive = true
let loadSeq = 0
let createPreviewTimer = null
let createPreviewSeq = 0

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

const triggers = ref([])
const tables = ref([])
const loading = ref(false)
const listError = ref('')
const actionError = ref('')
const lastSql = ref([])
const busy = ref('')

const createModal = reactive({
  open: false,
  name: '',
  table: '',
  timing: 'BEFORE',
  event: 'INSERT',
  statement: '',
  definition: '',
  error: '',
  busy: false,
  previewLoading: false,
  previewSql: '',
  previewError: ''
})

const defModal = reactive({
  open: false,
  name: '',
  row: null
})

const delModal = reactive({
  open: false,
  name: '',
  error: ''
})

/* ---------- 派生 ---------- */
const allTriggers = computed(() => triggers.value.map(normalizeTrigger))
const delSql = computed(() =>
  schemaSel.value && delModal.name ? dropTriggerSql(schemaSel.value, delModal.name) : ''
)

function setLastSql(j) {
  if (j && Array.isArray(j.sql)) lastSql.value = j.sql.slice()
  else if (j && j.sql) lastSql.value = [String(j.sql)]
}

/* ---------- 加载 ---------- */
async function loadTriggers(cid, schema, seq) {
  const j = await reqJson('/api/meta/triggers?' + enc({ connection_id: cid, schema }))
  if (!alive || seq !== loadSeq) return
  if (!j || j.ok === false) {
    triggers.value = []
    listError.value = apiErr(j, '读取触发器列表失败')
    return
  }
  triggers.value = Array.isArray(j.triggers) ? j.triggers : []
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
    triggers.value = []
    listError.value = '未选择 MySQL / MariaDB 连接'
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
    await loadSchemas(cid, seq, keepSchema)
    if (!alive || seq !== loadSeq) return
    if (!schemaSel.value) {
      triggers.value = []
      listError.value = schemasError.value || '没有可用的数据库 schema'
      return
    }
    await loadTriggers(cid, schemaSel.value, seq)
  } catch (e) {
    if (!alive || seq !== loadSeq) return
    triggers.value = []
    listError.value = errText(e)
  } finally {
    if (alive && seq === loadSeq) loading.value = false
  }
}

async function reloadTriggers() {
  const c = curConn.value
  if (!c) return
  if (!schemaSel.value) {
    triggers.value = []
    listError.value = '没有可用的数据库 schema'
    return
  }
  const seq = ++loadSeq
  loading.value = true
  listError.value = ''
  try {
    const cid = await ensureOpen(c)
    if (!alive || seq !== loadSeq) return
    await loadTriggers(cid, schemaSel.value, seq)
  } catch (e) {
    if (!alive || seq !== loadSeq) return
    triggers.value = []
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

async function loadTablesForSchema() {
  const c = curConn.value
  if (!c || !schemaSel.value) { tables.value = []; return }
  try {
    const cid = await ensureOpen(c)
    const j = await reqJson('/api/meta/tables?' + enc({ connection_id: cid, schema: schemaSel.value }))
    if (!alive) return
    if (j && j.ok) {
      tables.value = (j.tables || [])
        .map(x => typeof x === 'string' ? x : ((x && x.name) || ''))
        .filter(Boolean)
    } else {
      tables.value = []
    }
  } catch (e) {
    tables.value = []
  }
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
  reloadTriggers()
})

function onSchemaChange(e) {
  const val = e && e.target ? e.target.value : ''
  if (!val || val === schemaSel.value) return
  schemaSel.value = val
  actionError.value = ''
  lastSql.value = []
  tables.value = []
  reloadTriggers()
}

function resetState() {
  schemas.value = []
  schemaSel.value = ''
  schemasError.value = ''
  triggers.value = []
  tables.value = []
  listError.value = ''
  actionError.value = ''
  lastSql.value = []
  createModal.open = false
  createModal.error = ''
  defModal.open = false
  defModal.row = null
  delModal.open = false
  delModal.error = ''
}

/* ---------- 行操作 ---------- */
function toggleTrigger(tr) {
  if (busy.value || loading.value) return
  actionError.value = 'MySQL / MariaDB 不支持单独禁用触发器：没有 ALTER TRIGGER ... DISABLE / ENABLE 语法；如需停用 ' +
    (tr && tr.name ? tr.name : '该触发器') + '，请删除后按需重建（当前未发送 SQL）。'
  lastSql.value = []
}

function openDef(tr) {
  if (busy.value) return
  actionError.value = ''
  defModal.row = tr
  defModal.name = tr.name
  defModal.open = true
}
function closeDef() {
  defModal.open = false
}

function openDelete(tr) {
  if (busy.value) return
  actionError.value = ''
  delModal.name = tr.name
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
    const j = await reqJson('/api/alter/trigger', {
      method: 'POST',
      body: { connection_id: cid, schema: schemaSel.value, name: delModal.name, action: 'drop' }
    })
    if (!alive) return
    setLastSql(j)
    if (!j || j.ok === false) {
      delModal.error = apiErr(j, '删除触发器失败')
      return
    }
    const nm = delModal.name
    delModal.open = false
    actionError.value = ''
    toast('触发器已删除：' + nm)
    await reloadTriggers()
  } catch (e) {
    if (!alive) return
    delModal.error = errText(e)
  } finally {
    if (alive) busy.value = ''
  }
}

/* ---------- 新建触发器 ---------- */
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
  createModal.table = ''
  createModal.timing = 'BEFORE'
  createModal.event = 'INSERT'
  createModal.statement = ''
  createModal.definition = ''
  createModal.error = ''
  createModal.busy = false
  loadTablesForSchema()
}
function closeCreate() {
  if (createModal.busy) return
  createModal.open = false
  createModal.error = ''
  clearCreatePreview()
}

function createPayload(cid) {
  const payload = {
    connection_id: cid,
    schema: schemaSel.value,
    name: String(createModal.name || '').trim(),
    action: 'create'
  }
  const def = String(createModal.definition || '').trim()
  if (def) {
    payload.definition = def
  } else {
    payload.timing = String(createModal.timing || '').trim()
    payload.event = String(createModal.event || '').trim()
    payload.table = String(createModal.table || '').trim()
    payload.statement = String(createModal.statement || '').trim()
  }
  return payload
}

async function requestCreatePreview() {
  createPreviewTimer = null
  if (!createModal.open) return
  const c = curConn.value
  if (!c) return
  const name = String(createModal.name || '').trim()
  const def = String(createModal.definition || '').trim()
  const table = String(createModal.table || '').trim()
  const statement = String(createModal.statement || '').trim()
  if (!name || (!def && (!table || !statement))) {
    createModal.previewLoading = false
    createModal.previewSql = ''
    createModal.previewError = ''
    return
  }
  const seq = ++createPreviewSeq
  createModal.previewLoading = true
  try {
    const cid = await ensureOpen(c)
    const payload = createPayload(cid)
    payload.preview = true
    const j = await reqJson('/api/alter/trigger', { method: 'POST', body: payload })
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
  () => [createModal.open, createModal.name, createModal.table, createModal.timing, createModal.event, createModal.statement, createModal.definition],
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
    const payload = createPayload(cid)
    const j = await reqJson('/api/alter/trigger', { method: 'POST', body: payload })
    if (!alive) return
    setLastSql(j)
    if (!j || j.ok === false) {
      createModal.error = apiErr(j, '创建触发器失败')
      return
    }
    const nm = payload.name
    createModal.open = false
    clearCreatePreview()
    toast('触发器已创建：' + nm)
    await reloadTriggers()
  } catch (e) {
    if (!alive) return
    createModal.error = errText(e)
  } finally {
    if (alive) createModal.busy = false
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
})

loadAll()
</script>

<template>
  <div class="pane active" :data-tab="tab && tab.id">
    <div class="pane-body">
      <div class="card">
        <div class="card-h tr-head">
          <svg class="ic"><use href="#i-tr"/></svg>触发器
          <span class="muted mono">/api/meta/triggers · /api/alter/trigger</span>
          <span class="spacer"></span>
          <label class="field tr-sel-field">连接
            <select class="inp tr-sel" :value="selectedConnId" :disabled="loading || !!busy" @change="onConnChange">
              <option v-for="x in conns" :key="x.id" :value="x.id">{{ x.name }} · {{ x.db }}</option>
              <option v-if="curConn && !conns.some(x => x.id === curConn.id)" :value="curConn.id">{{ curConn.name }} · {{ curConn.db }}</option>
            </select>
          </label>
          <label class="field tr-sel-field">Schema
            <select class="inp tr-sel" :value="schemaSel" :disabled="loading || !!busy || !schemas.length" @change="onSchemaChange">
              <option v-if="!schemas.length" value="">{{ schemasError ? '读取失败' : '无可用 schema' }}</option>
              <option v-for="s in schemas" :key="s" :value="s">{{ s }}</option>
            </select>
          </label>
        </div>
      </div>

      <div class="card">
        <div class="card-h tr-list-head">
          <svg class="ic"><use href="#i-tr"/></svg>
          <span>触发器</span>
          <span class="muted">{{ curConn ? curConn.name : '未选择连接' }} · /api/meta/triggers</span>
          <span class="spacer"></span>
          <button class="btn ghost" :disabled="loading || !!busy" @click="refresh">
            <svg class="ic"><use href="#i-refresh"/></svg>刷新
          </button>
          <span class="badge g">{{ allTriggers.length }} 个</span>
          <button class="btn run" :disabled="loading || !!busy || !curConn || !schemaSel" @click="openCreate">
            <svg class="ic"><use href="#i-plus-tab"/></svg>新建触发器
          </button>
        </div>
        <div class="card-b" style="overflow-x:auto">
          <div v-if="actionError" class="tr-err">{{ actionError }}</div>

          <div v-if="loading && !allTriggers.length" class="empty tr-empty">
            <span class="spin"></span><span>正在加载触发器…</span>
          </div>
          <div v-else-if="listError" class="tr-err">{{ listError }}</div>
          <div v-else-if="!allTriggers.length" class="empty tr-empty">
            <svg class="ic"><use href="#i-tr"/></svg>
            <b>暂无触发器</b>
            <span>当前 schema 下没有 TRIGGER 对象，可点击「新建触发器」创建。</span>
          </div>
          <template v-else>
            <table class="mini tr-tbl">
              <thead>
                <tr>
                  <th>触发器名</th>
                  <th>所在表</th>
                  <th>时机</th>
                  <th>事件</th>
                  <th>状态</th>
                  <th>定义</th>
                  <th style="text-align:right">操作</th>
                </tr>
              </thead>
              <tbody>
                <tr v-for="r in allTriggers" :key="r.name">
                  <td><b class="mono">{{ r.name }}</b></td>
                  <td class="mono">{{ r.table || '—' }}</td>
                  <td>{{ r.timing || '—' }} <span class="dim">FOR EACH ROW</span></td>
                  <td class="mono">{{ r.event || '—' }}</td>
                  <td>
                    <span class="badge g" title="MySQL / MariaDB 触发器没有独立启停状态（后端未返回 status 字段）">{{ r.status }}</span>
                  </td>
                  <td class="mono dim tr-def-cell" :title="r.defText">{{ truncateDef(r.defText) }}</td>
                  <td style="text-align:right;white-space:nowrap">
                    <button
                      class="btn ghost tr-act"
                      :disabled="!!busy || loading || !schemaSel"
                      title="MySQL / MariaDB 不支持 ALTER TRIGGER ENABLE / DISABLE"
                      @click="toggleTrigger(r)"
                    >{{ r.statusEnabled ? '禁用' : '启用' }}</button>
                    <button class="btn ghost tr-act" :disabled="loading || !!busy || !schemaSel" @click="openDef(r)">查看定义</button>
                    <button class="btn ghost tr-act" :disabled="!!busy || loading || !schemaSel" @click="openDelete(r)">删除</button>
                  </td>
                </tr>
              </tbody>
            </table>
          </template>

          <div class="muted tr-note">
            「查看定义」显示后端 <span class="mono">/api/meta/triggers</span> 返回的完整 DDL（只读）；「删除」会先弹二次确认。
          </div>
          <div v-if="lastSql.length" class="tr-last">
            <div class="du-sec-t">最近操作 SQL</div>
            <pre class="bk-cmd mono">{{ lastSql.join('\n') }}</pre>
          </div>
        </div>
      </div>
    </div>

    <!-- 新建触发器弹窗 -->
    <div v-if="createModal.open" class="modal-backdrop" @click.self="closeCreate">
      <div class="modal" style="width:680px" role="dialog" aria-modal="true" aria-label="新建触发器">
        <div class="modal-h">
          <svg class="ic"><use href="#i-tr"/></svg>新建触发器
          <span class="muted mono">{{ schemaSel }}</span>
          <span class="spacer"></span>
          <button class="icon-btn" title="关闭" :disabled="createModal.busy" @click="closeCreate">
            <svg class="ic"><use href="#i-x"/></svg>
          </button>
        </div>
        <div class="modal-b">
          <div class="tr-form-grid">
            <label class="field">触发器名
              <input class="inp mono" v-model="createModal.name" placeholder="trg_users_audit" :disabled="createModal.busy">
            </label>
            <label class="field">所在表
              <input class="inp mono" v-model="createModal.table" list="trg-table-list" placeholder="users" :disabled="createModal.busy">
            </label>
            <label class="field">时机
              <select class="inp" v-model="createModal.timing" :disabled="createModal.busy">
                <option value="BEFORE">BEFORE</option>
                <option value="AFTER">AFTER</option>
              </select>
            </label>
            <label class="field">事件
              <select class="inp" v-model="createModal.event" :disabled="createModal.busy">
                <option value="INSERT">INSERT</option>
                <option value="UPDATE">UPDATE</option>
                <option value="DELETE">DELETE</option>
              </select>
            </label>
            <label class="field tr-span2">触发器体（statement）
              <textarea class="inp mono tr-ta" rows="3" v-model="createModal.statement" placeholder="SET NEW.v = IFNULL(NEW.v, 'x')" :disabled="createModal.busy"></textarea>
            </label>
            <label class="field tr-span2">完整定义（可选，填写后忽略上方结构化字段）
              <textarea class="inp mono tr-ta" rows="4" v-model="createModal.definition" placeholder="CREATE TRIGGER ..." :disabled="createModal.busy"></textarea>
            </label>
          </div>
          <datalist id="trg-table-list">
            <option v-for="t in tables" :key="t" :value="t" />
          </datalist>
          <div>
            <div class="du-sec-t">SQL 预览（真实后端 /api/alter/trigger · preview:true）</div>
            <div v-if="createModal.previewLoading" class="muted tr-hint"><span class="spin"></span> 生成预览中…</div>
            <pre v-else-if="createModal.previewSql" class="bk-cmd mono">{{ createModal.previewSql }}</pre>
            <div v-else-if="createModal.previewError" class="tr-err">{{ createModal.previewError }}</div>
            <div v-else class="muted tr-hint">填写触发器名、所在表与触发器体（或完整定义）后自动生成 SQL 预览。</div>
          </div>
          <div v-if="createModal.error" class="tr-err">{{ createModal.error }}</div>
        </div>
        <div class="modal-f">
          <button class="btn ghost" :disabled="createModal.busy" @click="closeCreate">取消</button>
          <span class="spacer"></span>
          <button class="btn run" :disabled="createModal.busy" @click="submitCreate">
            <svg class="ic"><use href="#i-check"/></svg>{{ createModal.busy ? '创建中…' : '创建触发器' }}
          </button>
        </div>
      </div>
    </div>

    <!-- 触发器定义弹窗（只读） -->
    <div v-if="defModal.open" class="modal-backdrop" @click.self="closeDef">
      <div class="modal" style="width:640px" role="dialog" aria-modal="true" aria-label="触发器定义">
        <div class="modal-h">
          <svg class="ic"><use href="#i-tr"/></svg>触发器定义 · <span class="mono">{{ defModal.name }}</span>
          <span class="spacer"></span>
          <button class="icon-btn" title="关闭" @click="closeDef">
            <svg class="ic"><use href="#i-x"/></svg>
          </button>
        </div>
        <div class="modal-b">
          <div class="muted" style="font-size:11.5px">
            后端 <span class="mono">/api/meta/triggers</span> 返回的 DDL（只读）
          </div>
          <pre class="bk-cmd mono tr-ddl">{{ defModal.row && defModal.row.ddl ? defModal.row.ddl : '（后端未返回 DDL）' }}</pre>
          <div v-if="defModal.row" class="muted mono tr-meta">
            {{ defModal.row.table || '—' }} · {{ defModal.row.timing || '—' }} {{ defModal.row.event || '—' }} FOR EACH ROW
          </div>
        </div>
        <div class="modal-f">
          <button class="btn ghost" @click="copySql(defModal.row ? defModal.row.ddl : '')">
            <svg class="ic"><use href="#i-copy"/></svg>复制 DDL
          </button>
          <span class="spacer"></span>
          <button class="btn ghost" @click="closeDef">关闭</button>
        </div>
      </div>
    </div>

    <!-- 删除确认弹窗 -->
    <div v-if="delModal.open" class="modal-backdrop" style="z-index:90" @click.self="closeDelete">
      <div class="modal" style="width:440px" role="alertdialog" aria-modal="true" aria-label="删除触发器确认">
        <div class="modal-h">
          <span>删除触发器？</span>
          <span class="spacer"></span>
          <button class="icon-btn" title="关闭" :disabled="busy === 'delete'" @click="closeDelete">
            <svg class="ic"><use href="#i-x"/></svg>
          </button>
        </div>
        <div class="modal-b">
          <div class="mono" style="font-weight:600">{{ delModal.name }}</div>
          <div class="muted" style="font-size:12px">
            将调用真实后端 <span class="mono">POST /api/alter/trigger</span>（action: drop），此操作不可撤销。
          </div>
          <pre class="bk-cmd mono">{{ delSql }}</pre>
          <div v-if="delModal.error" class="tr-err">{{ delModal.error }}</div>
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
.tr-head { flex-wrap: wrap; row-gap: 6px; }
.tr-sel-field { flex-direction: row; align-items: center; gap: 6px; margin: 0; }
.tr-sel { width: 170px; height: 28px; }
.tr-list-head { flex-wrap: wrap; row-gap: 6px; }
.tr-err {
  margin-top: 4px;
  font-size: 11.5px;
  line-height: 1.5;
  color: var(--danger);
  white-space: pre-wrap;
  word-break: break-word;
}
.tr-empty { min-height: 140px; padding: 16px 8px; }
.tr-tbl th, .tr-tbl td { white-space: nowrap; }
.tr-note { font-size: 12px; margin-top: 8px; }
.tr-last { margin-top: 10px; }
.tr-act { height: 24px; font-size: 11.5px; padding: 0 6px; }
.tr-def-cell {
  font-size: 11px;
  max-width: 260px;
  overflow: hidden;
  text-overflow: ellipsis;
  white-space: nowrap;
}
.tr-hint { font-size: 11.5px; display: flex; align-items: center; gap: 6px; }
.tr-form-grid {
  display: grid;
  grid-template-columns: repeat(2, minmax(0, 1fr));
  gap: 10px;
  align-items: end;
}
.tr-form-grid .inp { width: 100%; height: 28px; box-sizing: border-box; min-width: 0; }
.tr-span2 { grid-column: 1 / -1; }
.tr-ta {
  height: auto !important;
  min-height: 64px;
  padding: 7px 8px;
  line-height: 1.5;
  resize: vertical;
  font-size: 11.5px;
}
.tr-ddl { margin: 0; white-space: pre-wrap; word-break: break-word; }
.tr-meta { font-size: 11.5px; }
.btn:disabled { opacity: .5; cursor: not-allowed; }
@media (max-width: 700px) {
  .tr-sel-field { width: 100%; }
  .tr-sel { width: 100% !important; flex: 1; min-width: 0; }
  .tr-form-grid { grid-template-columns: 1fr; }
  .tr-span2 { grid-column: auto; }
  .tr-def-cell { max-width: 180px; }
}
</style>
