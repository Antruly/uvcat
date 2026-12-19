<script setup>
import { ref, reactive, computed, watch, onMounted, onBeforeUnmount } from 'vue'
import { S, ensureOpen, toast } from '../../../store'
import {
  apiErr, errText, isSqlServerConn,
  fetchSchemas, fetchTables, fetchTriggers, alterTrigger
} from './sqlserverApi'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

const TIMINGS = ['AFTER', 'INSTEAD OF', 'BEFORE']
const EVENTS = ['INSERT', 'UPDATE', 'DELETE']

let alive = true
let schemasSeq = 0
let tablesSeq = 0
let listSeq = 0
let formSeq = 0

/* ---------- 连接 ---------- */
const conns = computed(() => {
  const list = (S.connections || []).filter(isSqlServerConn)
  if (isSqlServerConn(props.conn) && !list.some(c => c.id === props.conn.id)) {
    return [props.conn, ...list]
  }
  return list
})
function findConn(id) {
  if (!id) return null
  return conns.value.find(c => c.id === id) ||
    (isSqlServerConn(props.conn) && props.conn.id === id ? props.conn : null) ||
    (S.connections || []).find(c => c.id === id && isSqlServerConn(c)) || null
}
const initialConnId = () => {
  if (isSqlServerConn(props.conn) && props.conn.id) return props.conn.id
  if (conns.value.some(c => c.id === S.curConnId)) return S.curConnId
  return (conns.value[0] && conns.value[0].id) || ''
}
const selectedConnId = ref(initialConnId())
const curConn = computed(() => findConn(selectedConnId.value) || (isSqlServerConn(props.conn) ? props.conn : null) || conns.value[0] || null)
const unsupported = computed(() => !!props.conn && !!props.conn.id && !isSqlServerConn(props.conn))

/* ---------- schema / 表 ---------- */
const schemas = ref([])
const schemasLoaded = ref(false)
const schemasLoading = ref(false)
const schemasErr = ref('')
const schema = ref('')
const tables = ref([])
const tablesLoading = ref(false)
const tablesErr = ref('')
const currentCid = ref('')

/* ---------- 列表 ---------- */
const rows = ref([])
const listLoading = ref(false)
const listLoaded = ref(false)
const listErr = ref('')
const elapsedMs = ref(0)
const bytes = ref(0)
const limit = ref(200)
const ddlName = ref('')
const actionErr = ref('')

/* ---------- 新建表单 ---------- */
const form = reactive({
  name: '', table: '', timing: 'AFTER', event: 'INSERT', statement: '', definition: ''
})
const formBusy = ref('')
const formErr = ref('')
const previewSql = ref('')

/* ---------- 删除弹窗 ---------- */
const modal = reactive({ open: false, target: '', error: '', busy: false })

function nowMs() {
  try { if (typeof performance !== 'undefined' && performance.now) return performance.now() } catch (e) {}
  return Date.now()
}
function byteLen(s) {
  try {
    if (typeof TextEncoder !== 'undefined') return new TextEncoder().encode(String(s || '')).length
  } catch (e) {}
  return String(s || '').length
}
function unsupportedErrorText(j, fallback) {
  const code = (j && j.code != null) ? String(j.code) : ''
  let msg = apiErr(j, fallback)
  if (code === 'unsupported') msg = '该后端不支持（unsupported）：' + msg
  return msg
}

function parseTiming(r) {
  const t = String((r && r.timing) || '').trim()
  if (t) return t
  const m = String((r && r.ddl) || (r && r.statement) || '').match(/\b(BEFORE|AFTER|INSTEAD\s+OF)\b/i)
  return m ? m[1].toUpperCase() : ''
}
function parseEvent(r) {
  const e = String((r && r.event) || '').trim()
  if (e) return e
  const m = String((r && r.ddl) || (r && r.statement) || '').match(/\b(INSERT|UPDATE|DELETE)\b/i)
  return m ? m[1].toUpperCase() : ''
}
function normalizeRow(r) {
  r = r || {}
  const name = String(r.name || '')
  const ddl = String(r.ddl || r.statement || '')
  return {
    name,
    table: String(r.table || ''),
    timing: parseTiming(r),
    event: parseEvent(r),
    statement: String(r.statement || ''),
    ddl,
    defText: ddl || String(r.statement || '')
  }
}
function truncateDef(text) {
  const s = String(text || '').replace(/\s+/g, ' ').trim()
  if (!s) return '—'
  return s.length > 60 ? s.slice(0, 60) + '…' : s
}

const ddlRow = computed(() => {
  if (!ddlName.value) return null
  return rows.value.find(r => r.name === ddlName.value) || null
})
const visibleRows = computed(() => rows.value.slice(0, limit.value))
const hasMoreRows = computed(() => rows.value.length > visibleRows.value.length)
const refreshDisabled = computed(() => schemasLoading.value || listLoading.value)

function blankForm() {
  form.name = ''
  form.table = tables.value[0] || ''
  form.timing = 'AFTER'
  form.event = 'INSERT'
  form.statement = ''
  form.definition = ''
}

async function loadTables(schemaName) {
  if (!schemaName) { tables.value = []; tablesErr.value = ''; form.table = ''; return }
  const conn = curConn.value
  if (!conn) return
  const seq = ++tablesSeq
  tablesLoading.value = true
  tablesErr.value = ''
  tables.value = []
  try {
    const cid = currentCid.value || await ensureOpen(conn)
    if (!alive || seq !== tablesSeq) return
    currentCid.value = cid
    const names = await fetchTables(cid, schemaName)
    if (!alive || seq !== tablesSeq) return
    tablesLoading.value = false
    tables.value = names
    tablesErr.value = ''
    if (!form.table || !names.includes(form.table)) form.table = names[0] || ''
  } catch (e) {
    if (!alive || seq !== tablesSeq) return
    tablesLoading.value = false
    tablesErr.value = errText(e)
    tables.value = []
    if (!tables.value.includes(form.table)) form.table = ''
  }
}

async function loadList(schemaName) {
  const schemaUsed = schemaName != null ? schemaName : schema.value
  if (!schemaUsed) {
    listLoaded.value = true
    listLoading.value = false
    listErr.value = ''
    rows.value = []
    return
  }
  const conn = curConn.value
  if (!conn) return
  const seq = ++listSeq
  listLoading.value = true
  listLoaded.value = false
  listErr.value = ''
  rows.value = []
  limit.value = 200
  ddlName.value = ''
  actionErr.value = ''
  const t0 = nowMs()
  try {
    const cid = currentCid.value || await ensureOpen(conn)
    if (!alive || seq !== listSeq) return
    currentCid.value = cid
    const j = await fetchTriggers(cid, schemaUsed)
    if (!alive || seq !== listSeq) return
    const elapsed = Math.max(0, Math.round(nowMs() - t0))
    const b = byteLen(JSON.stringify(j || {}))
    listLoading.value = false
    listLoaded.value = true
    elapsedMs.value = elapsed
    bytes.value = b
    if (j && j.ok === true) {
      const arr = Array.isArray(j.triggers) ? j.triggers : []
      rows.value = arr.map(normalizeRow)
      listErr.value = ''
      limit.value = 200
      ddlName.value = ''
    } else {
      listErr.value = unsupportedErrorText(j, '读取触发器列表失败')
      rows.value = []
    }
  } catch (e) {
    if (!alive || seq !== listSeq) return
    listLoading.value = false
    listLoaded.value = true
    elapsedMs.value = Math.max(0, Math.round(nowMs() - t0))
    bytes.value = 0
    listErr.value = errText(e)
    rows.value = []
  }
}

async function loadSchemas(opts) {
  opts = opts || {}
  const conn = curConn.value
  if (!conn) return
  const seq = ++schemasSeq
  tablesSeq++
  listSeq++
  const schemaBefore = schema.value
  schemasLoading.value = true
  schemasErr.value = ''
  tablesLoading.value = false
  tablesErr.value = ''
  tables.value = []
  if (!opts.keepSchema) schema.value = ''
  listLoading.value = false
  listLoaded.value = false
  listErr.value = ''
  rows.value = []
  ddlName.value = ''
  actionErr.value = ''
  try {
    const cid = await ensureOpen(conn)
    if (!alive || seq !== schemasSeq) return
    currentCid.value = cid
    const names = await fetchSchemas(cid)
    if (!alive || seq !== schemasSeq) return
    schemasLoading.value = false
    schemasLoaded.value = true
    schemas.value = names
    schemasErr.value = ''
    let selected = ''
    if (opts.keepSchema && schemaBefore && names.includes(schemaBefore)) selected = schemaBefore
    else if (names.includes('dbo')) selected = 'dbo'
    else {
      const dbn = String((conn && (conn.dbname || conn.database)) || '').trim()
      if (dbn && names.includes(dbn)) selected = dbn
      else selected = names[0] || ''
    }
    schema.value = selected
    formErr.value = ''
    previewSql.value = ''
    if (selected) {
      await Promise.all([loadTables(selected), loadList(selected)])
    } else {
      tables.value = []
      tablesLoading.value = false
      tablesErr.value = ''
      listLoading.value = false
      listLoaded.value = true
      listErr.value = ''
      rows.value = []
      elapsedMs.value = 0
      bytes.value = 0
    }
  } catch (e) {
    if (!alive || seq !== schemasSeq) return
    const msg = errText(e)
    schemasLoading.value = false
    schemasLoaded.value = true
    schemasErr.value = msg
    schemas.value = []
    schema.value = ''
    tables.value = []
    tablesLoading.value = false
    tablesErr.value = ''
    listLoading.value = false
    listLoaded.value = false
    listErr.value = msg
    rows.value = []
  }
}

function refresh() {
  if (refreshDisabled.value) return
  actionErr.value = ''
  loadSchemas({ keepSchema: true })
}

function onSchemaChange(val) {
  if (!val || val === schema.value) return
  schema.value = val
  ddlName.value = ''
  limit.value = 200
  actionErr.value = ''
  formErr.value = ''
  previewSql.value = ''
  loadTables(val)
  loadList(val)
}

function onConnChange(id) {
  if (!id || id === selectedConnId.value) return
  selectedConnId.value = id
  currentCid.value = ''
  schemasSeq++
  tablesSeq++
  listSeq++
  formSeq++
  schemas.value = []
  schemasLoaded.value = false
  schemasLoading.value = false
  schemasErr.value = ''
  schema.value = ''
  tables.value = []
  tablesLoading.value = false
  tablesErr.value = ''
  rows.value = []
  listLoading.value = false
  listLoaded.value = false
  listErr.value = ''
  elapsedMs.value = 0
  bytes.value = 0
  limit.value = 200
  ddlName.value = ''
  actionErr.value = ''
  formBusy.value = ''
  formErr.value = ''
  previewSql.value = ''
  blankForm()
  loadSchemas()
}

async function submitForm(isPreview) {
  if (formBusy.value) return
  formErr.value = ''
  if (isPreview) previewSql.value = ''
  const name = String(form.name || '').trim()
  if (!name) { formErr.value = '请填写触发器名称'; return }
  const def = String(form.definition || '').trim()
  const table = String(form.table || '').trim()
  const stmt = String(form.statement || '')
  const timing = String(form.timing || 'AFTER').trim() || 'AFTER'
  const event = String(form.event || 'INSERT').trim() || 'INSERT'
  if (def) {
    if (!/^CREATE\s+/i.test(def)) { formErr.value = '完整定义必须以 CREATE 开头'; return }
  } else {
    if (!table) { formErr.value = '请选择所在表（或填写完整定义）'; return }
    if (!stmt.trim()) { formErr.value = '请填写语句（或填写完整定义）'; return }
  }
  const conn = curConn.value
  if (!conn) { formErr.value = '没有可用的 SQL Server 连接'; return }
  if (!schema.value) { formErr.value = '请选择数据库'; return }
  const schemaUsed = schema.value
  const seq = ++formSeq
  formBusy.value = isPreview ? 'preview' : 'create'
  try {
    const cid = currentCid.value || await ensureOpen(conn)
    if (!alive || seq !== formSeq) return
    currentCid.value = cid
    const payload = { schema: schemaUsed, name, action: 'create' }
    if (def) {
      payload.definition = def
    } else {
      payload.timing = timing
      payload.event = event
      payload.table = table
      payload.statement = stmt
    }
    payload.preview = !!isPreview
    const j = await alterTrigger(cid, payload)
    if (!alive || seq !== formSeq) return
    formBusy.value = ''
    if (j && j.ok === true) {
      const sqlArr = Array.isArray(j.sql) ? j.sql : (j.sql != null ? [j.sql] : [])
      if (isPreview) {
        formErr.value = ''
        previewSql.value = String(sqlArr[0] || '')
      } else {
        formErr.value = ''
        previewSql.value = ''
        toast('已创建触发器：' + name)
        blankForm()
        await loadList(schema.value)
      }
    } else {
      const msg = apiErr(j, isPreview ? '预览触发器失败' : '创建触发器失败')
      formErr.value = msg
      previewSql.value = ''
      if (!isPreview) toast('创建触发器失败：' + msg, 'i-x')
    }
  } catch (e) {
    if (!alive || seq !== formSeq) return
    const msg = errText(e)
    formBusy.value = ''
    formErr.value = msg
    previewSql.value = ''
    if (!isPreview) toast('创建触发器失败：' + msg, 'i-x')
  } finally {
    if (alive && seq === formSeq) formBusy.value = ''
  }
}

function toggleDdl(row) {
  if (!row) return
  ddlName.value = ddlName.value === row.name ? '' : row.name
}

function openDelete(row) {
  if (!row || !schema.value) return
  modal.open = true
  modal.target = row.name
  modal.error = ''
  modal.busy = false
}
function closeDelete() {
  if (modal.busy) return
  modal.open = false
}
async function confirmDelete() {
  if (modal.busy) return
  const conn = curConn.value
  if (!conn || !schema.value) return
  const schemaUsed = schema.value
  const target = modal.target
  modal.busy = true
  modal.error = ''
  actionErr.value = ''
  try {
    const cid = currentCid.value || await ensureOpen(conn)
    if (!alive) return
    currentCid.value = cid
    const j = await alterTrigger(cid, { schema: schemaUsed, name: target, action: 'drop' })
    if (!alive) return
    if (!j || j.ok !== true) throw new Error(apiErr(j, '删除触发器失败'))
    modal.open = false
    modal.busy = false
    actionErr.value = ''
    if (ddlName.value === target) ddlName.value = ''
    toast('已删除触发器：' + target, 'i-tr')
    await loadList(schemaUsed)
  } catch (e) {
    if (!alive) return
    modal.error = errText(e)
    actionErr.value = modal.error
    modal.busy = false
    toast('删除触发器失败：' + modal.error, 'i-x')
  }
}

function onKeydown(e) {
  if (e.key === 'Escape' && modal.open) {
    e.stopPropagation()
    closeDelete()
  }
}

watch(() => props.conn && props.conn.id, id => {
  if (!id || id === selectedConnId.value) return
  if (isSqlServerConn(props.conn)) onConnChange(id)
})

onMounted(() => {
  document.addEventListener('keydown', onKeydown, true)
  loadSchemas()
})
onBeforeUnmount(() => {
  alive = false
  document.removeEventListener('keydown', onKeydown, true)
  schemasSeq++
  tablesSeq++
  listSeq++
  formSeq++
})
</script>

<template>
  <div class="pane active trg-pane" role="tabpanel">
    <div class="pane-body">
      <div v-if="unsupported" class="card">
        <div class="card-h">
          <svg class="ic"><use href="#i-tr"/></svg>
          <span class="bk-ttl">触发器</span>
          <span class="muted mono">SQL Server 触发器</span>
        </div>
        <div class="card-b">
          <div class="trg-empty">
            <svg class="ic"><use href="#i-tr"/></svg>
            <b>当前连接不是 SQL Server</b>
            <span>本模块仅实现 SQL Server 触发器页面，请在顶部切换到 SQL Server 连接。</span>
          </div>
        </div>
      </div>

      <div v-else class="trg-wrap">
        <div class="card">
          <div class="card-h trg-head">
            <svg class="ic"><use href="#i-tr"/></svg>
            <span class="bk-ttl">触发器</span>
            <span class="muted mono trg-api">/api/meta/triggers · /api/alter/trigger</span>
            <span class="spacer"></span>
            <label class="field trg-sel-field">
              <span class="muted trg-sel-lbl">连接</span>
              <select class="inp trg-conn-sel" :value="selectedConnId" :disabled="schemasLoading || listLoading"
                      @change="onConnChange($event.target.value)">
                <option v-for="c in conns" :key="c.id" :value="c.id">{{ c.name }} · SQL Server</option>
              </select>
            </label>
            <label class="field trg-sel-field">
              <span class="muted trg-sel-lbl">库</span>
              <select class="inp trg-schema-sel" :value="schema" :disabled="schemasLoading || !schemas.length"
                      @change="onSchemaChange($event.target.value)">
                <option v-if="!schemas.length" value="">{{ schemasLoading ? '加载中…' : '—' }}</option>
                <option v-for="s in schemas" :key="s" :value="s">{{ s }}</option>
              </select>
            </label>
            <button type="button" class="btn ghost trg-topbtn" :disabled="refreshDisabled" @click="refresh">
              <svg class="ic" :class="{ 'trg-rot': schemasLoading || listLoading }"><use href="#i-refresh"/></svg><span>刷新</span>
            </button>
          </div>

          <div class="card-b trg-body">
            <!-- 触发器列表 -->
            <div class="trg-list-area">
              <div v-if="listLoading || schemasLoading || (!schemasLoaded && !schemasErr)" class="card">
                <div class="card-b">
                  <div class="muted trg-loading">加载中…</div>
                </div>
              </div>
              <div v-else-if="listErr" class="card">
                <div class="card-h">
                  <svg class="ic"><use href="#i-tr"/></svg>触发器列表
                  <span class="spacer"></span><span class="badge n">0 个</span>
                </div>
                <div class="card-b">
                  <div class="trg-err" id="trgListErr">{{ listErr }}</div>
                </div>
              </div>
              <div v-else-if="!schema" class="card">
                <div class="card-b">
                  <div class="muted trg-loading">该连接没有可用的数据库</div>
                </div>
              </div>
              <div v-else-if="!listLoaded" class="card">
                <div class="card-b">
                  <div class="muted trg-loading">加载中…</div>
                </div>
              </div>
              <div v-else class="card">
                <div class="card-h">
                  <svg class="ic"><use href="#i-tr"/></svg>触发器列表
                  <span class="spacer"></span>
                  <span class="badge trg-badge" :class="rows.length ? 'g' : 'n'">{{ rows.length }} 个</span>
                </div>
                <div class="card-b">
                  <div class="muted trg-sum">
                    共 {{ rows.length }} 个触发器 · 前端 {{ elapsedMs }} ms · schema {{ schema || '' }} · 响应 {{ bytes }} 字节
                  </div>
                  <div class="trg-err" id="trgListActionErr">{{ actionErr }}</div>
                  <pre v-if="ddlRow" id="trgDdlPanel" class="mono trg-ddl">{{ ddlRow.defText }}</pre>
                  <div class="trg-table-wrap">
                    <table class="mini">
                      <thead>
                        <tr>
                          <th>触发器名</th>
                          <th>所在表</th>
                          <th>时机</th>
                          <th>事件</th>
                          <th>定义</th>
                          <th class="right">操作</th>
                        </tr>
                      </thead>
                      <tbody>
                        <tr v-if="!rows.length">
                          <td colspan="6" class="dim trg-none">暂无触发器</td>
                        </tr>
                        <tr v-for="r in visibleRows" :key="r.name">
                          <td class="mono"><strong>{{ r.name }}</strong></td>
                          <td class="mono">{{ r.table || '—' }}</td>
                          <td class="mono">{{ r.timing || '—' }}</td>
                          <td class="mono">{{ r.event || '—' }}</td>
                          <td class="mono dim trg-def-cell" :title="r.defText">{{ truncateDef(r.defText) }}</td>
                          <td class="right">
                            <div class="trg-acts">
                              <button type="button" class="btn ghost" @click="toggleDdl(r)">查看定义</button>
                              <button type="button" class="btn ghost" :disabled="modal.busy" @click="openDelete(r)">删除</button>
                            </div>
                          </td>
                        </tr>
                      </tbody>
                    </table>
                  </div>
                  <div v-if="hasMoreRows" class="trg-more-row">
                    <button type="button" class="btn ghost" @click="limit += 200">
                      显示更多（剩余 {{ rows.length - visibleRows.length }} 个）
                    </button>
                  </div>
                </div>
              </div>
            </div>

            <!-- 新建触发器 -->
            <div class="trg-form-area">
              <div class="card">
                <div class="card-h">
                  <svg class="ic"><use href="#i-edit"/></svg><span>新建触发器</span>
                  <span class="muted">POST /api/alter/trigger</span>
                </div>
                <div class="card-b">
                  <div class="trg-grid">
                    <label class="trg-field">触发器名称
                      <input class="inp mono" type="text" v-model="form.name" placeholder="trg_users_audit"
                             autocomplete="off" :disabled="!!formBusy">
                    </label>
                    <label class="trg-field">所在表
                      <select class="inp mono" v-model="form.table" :disabled="tablesLoading || !!formBusy">
                        <option v-if="tablesLoading" value="">加载中…</option>
                        <option v-else-if="!tables.length" value="">（没有表）</option>
                        <option v-for="t in tables" :key="t" :value="t">{{ t }}</option>
                      </select>
                    </label>
                    <label class="trg-field">时机
                      <select class="inp mono" v-model="form.timing" :disabled="!!formBusy">
                        <option v-for="t in TIMINGS" :key="t" :value="t">{{ t }}</option>
                      </select>
                    </label>
                    <label class="trg-field">事件
                      <select class="inp mono" v-model="form.event" :disabled="!!formBusy">
                        <option v-for="ev in EVENTS" :key="ev" :value="ev">{{ ev }}</option>
                      </select>
                    </label>
                    <label class="trg-field full">语句（AS 之后）
                      <textarea class="inp mono trg-textarea" rows="3" v-model="form.statement"
                                placeholder="BEGIN SET NOCOUNT ON; END" spellcheck="false" :disabled="!!formBusy"></textarea>
                    </label>
                    <label class="trg-field full">完整定义（可选，填写后忽略上面的字段；SQL Server 创建触发器可直接填完整 CREATE TRIGGER）
                      <textarea class="inp mono trg-textarea" rows="3" v-model="form.definition"
                                placeholder="CREATE TRIGGER [dbo].[trg_users_audit] ON [dbo].[users] AFTER INSERT AS BEGIN ... END"
                                spellcheck="false" :disabled="!!formBusy"></textarea>
                    </label>
                  </div>
                  <div class="trg-hint">
                    <template v-if="tablesErr">读取表列表失败：{{ tablesErr }}</template>
                    <template v-else>
                      字段会按当前引擎方言由后端生成 CREATE TRIGGER（SQL Server 语法：ON 表 &lt;时机&gt; &lt;事件&gt; AS 语句；仅支持 AFTER / INSTEAD OF 与 INSERT / UPDATE / DELETE；选择 BEFORE 时由后端返回原始错误）。
                    </template>
                  </div>
                  <div class="trg-err" id="trgFormErr">{{ formErr }}</div>
                  <div class="trg-actions">
                    <button type="button" class="btn ghost" id="trgNewPreview" :disabled="!!formBusy" @click="submitForm(true)">
                      <svg class="ic"><use href="#i-plan"/></svg>
                      <span>{{ formBusy === 'preview' ? '预览中…' : '预览 SQL' }}</span>
                    </button>
                    <button type="button" class="btn run" id="trgNewCreate" :disabled="!!formBusy" @click="submitForm(false)">
                      <svg class="ic"><use href="#i-check"/></svg>
                      <span>{{ formBusy === 'create' ? '创建中…' : '创建触发器' }}</span>
                    </button>
                  </div>
                  <pre v-if="previewSql" id="trgSqlPreview" class="mono trg-sql">{{ previewSql }}</pre>
                </div>
              </div>
            </div>
          </div>
        </div>
      </div>
    </div>

    <div v-if="modal.open" class="modal-backdrop" @click.self="closeDelete">
      <div class="modal" style="width:min(460px,96vw)" role="alertdialog" aria-modal="true" aria-label="确认删除触发器">
        <div class="modal-h">
          <svg class="ic" style="color:var(--danger)"><use href="#i-tr"/></svg>确认删除触发器？
          <span class="spacer"></span>
          <button class="icon-btn" type="button" title="关闭" :disabled="modal.busy" @click="closeDelete">
            <svg class="ic"><use href="#i-x"/></svg>
          </button>
        </div>
        <div class="modal-b">
          <div>将删除触发器 <b class="mono">{{ schema }} · {{ modal.target }}</b>（DROP TRIGGER）。删除后无法恢复。</div>
          <div class="trg-note">若后端拒绝删除，错误原文会显示在此。</div>
          <div v-if="modal.error" class="trg-err">{{ modal.error }}</div>
        </div>
        <div class="modal-f">
          <span class="spacer"></span>
          <button class="btn ghost" type="button" :disabled="modal.busy" @click="closeDelete">取消</button>
          <button class="btn danger" type="button" :disabled="modal.busy" @click="confirmDelete">
            <svg class="ic"><use href="#i-tr"/></svg>{{ modal.busy ? '删除中…' : '确认删除' }}
          </button>
        </div>
      </div>
    </div>
  </div>
</template>

<style scoped>
.trg-wrap { min-width: 0; max-width: 100%; }
.trg-wrap * { box-sizing: border-box; }
.trg-wrap .card { min-width: 0; max-width: 100%; }
.trg-head { flex-wrap: wrap; gap: 8px; row-gap: 6px; }
.trg-api { overflow: hidden; text-overflow: ellipsis; white-space: nowrap; max-width: 100%; }
.trg-sel-field { flex-direction: row; align-items: center; gap: 6px; margin: 0; min-width: 0; max-width: 100%; }
.trg-sel-lbl { font-size: 11.5px; white-space: nowrap; }
.trg-conn-sel { min-width: 180px; max-width: 100%; }
.trg-schema-sel { min-width: 120px; max-width: 100%; }
.trg-topbtn { white-space: nowrap; }
.trg-rot { animation: trg-spin .8s linear infinite; }
@keyframes trg-spin { to { transform: rotate(360deg); } }
.trg-body { min-width: 0; }
.trg-list-area { min-width: 0; margin-bottom: 12px; }
.trg-form-area { min-width: 0; }
.trg-loading { padding: 10px 4px; }
.trg-sum { font-size: 12px; margin-bottom: 8px; }
.trg-badge { white-space: nowrap; }
.trg-err { color: var(--danger); font-size: 12px; white-space: pre-wrap; word-break: break-word; margin: 6px 0; font-family: inherit; }
.trg-err:empty { display: none; }
.trg-note { font-size: 11.5px; color: var(--fg-dim); line-height: 1.45; margin: 8px 0; }
.trg-none { text-align: center; padding: 14px; }
.trg-table-wrap { overflow-x: auto; max-width: 100%; -webkit-overflow-scrolling: touch; }
.trg-table-wrap table.mini { min-width: 820px; width: 100%; }
.trg-acts { display: flex; gap: 4px; flex-wrap: nowrap; justify-content: flex-end; }
.trg-acts .btn { padding: 2px 7px; font-size: 11.5px; white-space: nowrap; height: 24px; }
.trg-def-cell { font-size: 11px; max-width: 260px; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
.trg-more-row { margin-top: 8px; }
.trg-ddl { margin: 0 0 10px; white-space: pre-wrap; word-break: break-word; font-size: 11.5px; background: var(--bg); border: 1px solid var(--border-soft); border-radius: 8px; padding: 8px; font-family: var(--font-mono); max-height: 360px; overflow: auto; max-width: 100%; }
.trg-grid { display: flex; flex-wrap: wrap; gap: 10px; }
.trg-field { display: flex; flex-direction: column; gap: 4px; font-size: 12px; min-width: 0; flex: 1 1 200px; max-width: 100%; }
.trg-field.full { flex: 1 1 100%; }
.trg-field .inp { width: 100%; min-width: 0; max-width: 100%; }
.trg-textarea { height: auto; min-height: 70px; padding: 6px 8px; resize: vertical; line-height: 1.45; }
.trg-hint { font-size: 11.5px; margin-top: 8px; color: var(--fg-dim); line-height: 1.45; }
.trg-actions { display: flex; gap: 6px; flex-wrap: wrap; margin-top: 10px; }
.trg-sql { margin: 8px 0 0; white-space: pre-wrap; word-break: break-word; font-size: 11.5px; background: var(--bg); border: 1px solid var(--border-soft); border-radius: 8px; padding: 8px; font-family: var(--font-mono); max-height: 360px; overflow: auto; max-width: 100%; }
.trg-empty { display: flex; flex-direction: column; align-items: center; justify-content: center; gap: 6px; padding: 26px 12px; color: var(--fg-muted); text-align: center; font-size: 12px; }
.trg-empty .ic { width: 26px; height: 26px; color: var(--fg-dim); }
.trg-empty b { color: var(--fg); font-size: 12.5px; }
.btn.danger { background: var(--danger); color: #fff; border-color: transparent; font-weight: 600; }
.btn.danger:hover { filter: brightness(1.06); }
.btn.danger:disabled { opacity: .45; cursor: not-allowed; }

@media (max-width: 640px) {
  .trg-head { align-items: flex-start; }
  .trg-sel-field { width: 100%; }
  .trg-conn-sel, .trg-schema-sel { flex: 1; min-width: 0; width: auto; }
  .trg-grid { flex-direction: column; }
  .trg-field { flex: 1 1 auto; width: 100%; }
  .trg-acts .btn { height: 28px; }
}
</style>
