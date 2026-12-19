<script setup>
import { ref, reactive, computed, watch, onMounted, onBeforeUnmount } from 'vue'
import { S, ensureOpen, toast } from '../../../store'
import {
  errText, apiErr, isOracleConn, oracleConnections, findOracleConn, upperName, copyText, querySql,
  fetchSchemas, fetchTables, fetchTriggers, alterTrigger,
  fetchTriggerCatalog, fetchTriggerSources, parseSchemaNames, parseTableNames,
  normalizeOracleTrigger, oracleTriggerPreviewSql, normalizeOracleTriggerDefinition,
  oracleTriggerEnableSql, oracleTriggerDropSql
} from './oracleApi'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

const TIMINGS = ['BEFORE', 'AFTER', 'INSTEAD OF']
const EVENTS = ['INSERT', 'UPDATE', 'DELETE']

/* ---------- 连接 ---------- */
const conns = computed(() => oracleConnections(S.connections || [], props.conn))
const initialConnId = () => {
  if (isOracleConn(props.conn) && props.conn.id) return props.conn.id
  const cur = (S.connections || []).find(c => c.id === S.curConnId)
  if (isOracleConn(cur)) return cur.id
  return (conns.value[0] && conns.value[0].id) || ''
}
const selectedConnId = ref(initialConnId())
const curConn = computed(() => findOracleConn(conns.value, props.conn, selectedConnId.value))
const connName = computed(() => (curConn.value && curConn.value.name) || '未选择连接')
const unsupported = computed(() => !!curConn.value && !isOracleConn(curConn.value))

/* ---------- 状态 ---------- */
let alive = true
let reqSeq = 0
let formSeq = 0
let actionSeq = 0

const schemas = ref([])
const schema = ref('')
const schemaWarning = ref('')
const currentCid = ref('')

const rows = ref([])
const tables = ref([])
const tablesLoading = ref(false)
const tablesError = ref('')
const loading = ref(false)
const listError = ref('')
const statusWarning = ref('')
const sourceWarning = ref('')
const elapsedMs = ref(0)
const bytes = ref(0)
const limit = ref(200)
const ddlName = ref('')

const actionError = ref('')
const actionMsg = ref('')
const notice = ref('')
const busyAction = ref('')

const formOpen = ref(false)
const form = reactive({
  name: '', table: '', timing: 'BEFORE', event: 'INSERT', statement: '', definition: ''
})
const formBusy = ref('')
const formError = ref('')
const previewSql = ref('')
const previewTitle = ref('')

const delModal = reactive({ open: false, name: '', error: '', busy: false })

/* ---------- 派生 ---------- */
const normalizedRows = computed(() => rows.value)
const visibleRows = computed(() => normalizedRows.value.slice(0, limit.value))
const selectedDdlRow = computed(() =>
  normalizedRows.value.find(r => r.name === ddlName.value) || null
)
const dropSqlPreview = computed(() =>
  (delModal.name && schema.value) ? oracleTriggerDropSql(schema.value, delModal.name) : ''
)

function defPreview(ddl) {
  const s = String(ddl || '').replace(/\s+/g, ' ')
  return s.length > 56 ? s.slice(0, 56) + '…' : (s || '—')
}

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

/* ---------- 数据加载 ---------- */
function chooseSchema(conn, names) {
  const connSchema = upperName(conn && conn.user)
  if (connSchema) {
    const hit = names.find(n => upperName(n) === connSchema)
    if (hit) return hit
  }
  return names[0] || ''
}

function makeSchemaOptions(conn, names) {
  const out = names.slice()
  const connSchema = upperName(conn && conn.user)
  if (connSchema && !out.some(n => upperName(n) === connSchema)) out.unshift(connSchema)
  return out
}

async function fetchForSchema(cid, schemaName, seq) {
  const t0 = nowMs()
  const [tR, trR, catR, srcR] = await Promise.allSettled([
    fetchTables(cid, schemaName),
    fetchTriggers(cid, schemaName),
    fetchTriggerCatalog(cid, schemaName),
    fetchTriggerSources(cid, schemaName)
  ])
  if (!alive || seq !== reqSeq) return
  const elapsed = Math.max(0, Math.round(nowMs() - t0))
  tablesLoading.value = false
  if (tR.status === 'fulfilled' && tR.value && tR.value.ok !== false) {
    tables.value = parseTableNames(tR.value)
    tablesError.value = ''
  } else {
    const reason = tR.status === 'rejected' ? tR.reason : tR.value
    tables.value = []
    tablesError.value = apiErr(reason, errText(reason) || '读取表列表失败')
  }
  if (form.table && !tables.value.includes(form.table)) {
    form.table = tables.value[0] || ''
  } else if (!form.table && tables.value.length) {
    form.table = tables.value[0]
  }

  const catalogMap = {}
  if (catR.status === 'fulfilled' && catR.value && catR.value.ok !== false) {
    for (const c of catR.value.rows || []) {
      const nm = upperName(c.TRIGGER_NAME)
      if (nm) catalogMap[nm] = c
    }
    statusWarning.value = ''
  } else {
    const reason = catR.status === 'rejected' ? catR.reason : catR.value
    statusWarning.value = 'ALL_TRIGGERS 状态读取失败：' +
      apiErr(reason, errText(reason) || '读取触发器状态失败')
  }
  const sourceMap = {}
  if (srcR.status === 'fulfilled' && srcR.value && srcR.value.ok !== false) {
    for (const k of Object.keys(srcR.value.map || {})) sourceMap[upperName(k)] = srcR.value.map[k]
    sourceWarning.value = ''
  } else {
    const reason = srcR.status === 'rejected' ? srcR.reason : srcR.value
    sourceWarning.value = 'ALL_SOURCE 定义读取失败：' +
      apiErr(reason, errText(reason) || '读取触发器源码失败')
  }

  if (trR.status === 'fulfilled' && trR.value && trR.value.ok !== false) {
    const arr = Array.isArray(trR.value.triggers) ? trR.value.triggers : []
    rows.value = arr.map(r => {
      const nm = upperName(r && r.name)
      return normalizeOracleTrigger(r, catalogMap[nm] || {}, sourceMap[nm] || '', schemaName)
    })
    listError.value = ''
    elapsedMs.value = elapsed
    let ser = ''
    try { ser = JSON.stringify(trR.value) } catch (e) { ser = '' }
    bytes.value = byteLen(ser)
    limit.value = 200
    if (ddlName.value && !rows.value.some(r => r.name === ddlName.value)) ddlName.value = ''
  } else {
    const reason = trR.status === 'rejected' ? trR.reason : trR.value
    rows.value = []
    listError.value = apiErr(reason, '读取触发器列表失败')
    elapsedMs.value = elapsed
    bytes.value = 0
    ddlName.value = ''
  }
}

async function loadAll(opts = {}) {
  const seq = ++reqSeq
  const c = curConn.value
  if (!opts.keepMsg) {
    actionError.value = ''
    actionMsg.value = ''
    notice.value = ''
  }
  formError.value = ''
  listError.value = ''
  schemaWarning.value = ''
  statusWarning.value = ''
  sourceWarning.value = ''
  tablesError.value = ''
  ddlName.value = ''
  if (!c) {
    rows.value = []
    tables.value = []
    schemas.value = []
    schema.value = ''
    currentCid.value = ''
    listError.value = '没有可用的数据库连接'
    loading.value = false
    return
  }
  if (!isOracleConn(c)) {
    rows.value = []
    tables.value = []
    schemas.value = []
    schema.value = ''
    currentCid.value = ''
    loading.value = false
    return
  }
  loading.value = true
  try {
    const cid = await ensureOpen(c)
    if (!alive || seq !== reqSeq) return
    currentCid.value = cid
    let names = []
    let warn = ''
    try {
      const sj = await fetchSchemas(cid)
      if (!alive || seq !== reqSeq) return
      if (!sj || sj.ok === false) throw new Error(apiErr(sj, '读取 Schema 列表失败'))
      names = parseSchemaNames(sj)
    } catch (e) {
      if (!alive || seq !== reqSeq) return
      warn = 'Schema 列表读取失败：' + errText(e)
    }
    const options = makeSchemaOptions(c, names)
    schemas.value = options
    schemaWarning.value = warn
    let target = ''
    if (opts.keepSchema && schema.value) {
      const hit = options.find(n => upperName(n) === upperName(schema.value))
      if (hit) target = hit
    }
    if (!target) target = chooseSchema(c, options)
    schema.value = target
    if (!target) {
      rows.value = []
      tables.value = []
      tablesLoading.value = false
      listError.value = '该连接没有可用的 Schema'
      return
    }
    tablesLoading.value = true
    await fetchForSchema(cid, target, seq)
  } catch (e) {
    if (!alive || seq !== reqSeq) return
    rows.value = []
    tables.value = []
    listError.value = errText(e)
  } finally {
    if (alive && seq === reqSeq) loading.value = false
  }
}

async function reloadCurrent(opts = {}) {
  const seq = ++reqSeq
  const c = curConn.value
  if (!c) { await loadAll(opts); return }
  if (!opts.keepMsg) {
    actionError.value = ''
    actionMsg.value = ''
    notice.value = ''
  }
  formError.value = ''
  if (!schema.value) { await loadAll(opts); return }
  loading.value = true
  listError.value = ''
  statusWarning.value = ''
  sourceWarning.value = ''
  try {
    const cid = currentCid.value || await ensureOpen(c)
    if (!alive || seq !== reqSeq) return
    currentCid.value = cid
    tablesLoading.value = true
    await fetchForSchema(cid, schema.value, seq)
  } catch (e) {
    if (!alive || seq !== reqSeq) return
    rows.value = []
    listError.value = errText(e)
  } finally {
    if (alive && seq === reqSeq) loading.value = false
  }
}

function refresh() {
  if (loading.value || formBusy.value) return
  actionError.value = ''
  actionMsg.value = ''
  notice.value = ''
  formError.value = ''
  previewSql.value = ''
  previewTitle.value = ''
  loadAll({ keepSchema: true, keepMsg: true })
}

function onConnChange(ev) {
  const id = ev && ev.target ? ev.target.value : ''
  if (!id || id === selectedConnId.value) return
  selectedConnId.value = id
}

function resetConnState() {
  schemas.value = []
  schema.value = ''
  schemaWarning.value = ''
  rows.value = []
  tables.value = []
  tablesError.value = ''
  tablesLoading.value = false
  listError.value = ''
  statusWarning.value = ''
  sourceWarning.value = ''
  ddlName.value = ''
  actionError.value = ''
  actionMsg.value = ''
  notice.value = ''
  formError.value = ''
  previewSql.value = ''
  previewTitle.value = ''
  formOpen.value = false
  form.name = ''
  form.table = ''
  form.timing = 'BEFORE'
  form.event = 'INSERT'
  form.statement = ''
  form.definition = ''
  delModal.open = false
  delModal.error = ''
}

watch(selectedConnId, (id, old) => {
  if (!id || id === old) return
  resetConnState()
  loadAll()
})

watch(() => props.conn && props.conn.id, id => {
  if (id && isOracleConn(props.conn) && id !== selectedConnId.value) selectedConnId.value = id
})

function onSchemaSelect(val) {
  if (!val || val === schema.value) return
  schema.value = val
  ddlName.value = ''
  actionError.value = ''
  actionMsg.value = ''
  notice.value = ''
  formError.value = ''
  previewSql.value = ''
  previewTitle.value = ''
  form.table = ''
  reloadCurrent({ keepMsg: true })
}

/* ---------- 查看定义 ---------- */
function toggleDdl(row) {
  if (!row) return
  ddlName.value = row.name
  notice.value = ''
}

async function copySql(text) {
  if (!text) return
  const ok = await copyText(text)
  if (ok) toast('已复制 SQL')
  else toast('复制失败', 'i-x')
}

/* ---------- 新建触发器 ---------- */
function toggleNew() {
  if (formBusy.value) return
  if (formOpen.value) {
    formOpen.value = false
    formError.value = ''
    return
  }
  formOpen.value = true
  form.name = ''
  form.table = tables.value[0] || ''
  form.timing = 'BEFORE'
  form.event = 'INSERT'
  form.statement = ''
  form.definition = ''
  formError.value = ''
  previewSql.value = ''
  previewTitle.value = ''
  actionError.value = ''
  actionMsg.value = ''
  notice.value = ''
}

function cancelForm() {
  if (formBusy.value) return
  formOpen.value = false
  formError.value = ''
}

async function submitForm(isPreview) {
  if (formBusy.value) return
  formError.value = ''
  if (!isPreview) {
    actionError.value = ''
    actionMsg.value = ''
    notice.value = ''
  }
  const rawName = upperName(form.name)
  if (!rawName) {
    formError.value = '请填写触发器名称'
    if (!isPreview) toast(formError.value, 'i-x')
    return
  }
  if (!/^[A-Z][A-Z0-9_$#]{0,63}$/.test(rawName)) {
    formError.value = 'Oracle 触发器名称需以字母开头，仅包含字母、数字、_、$、#，最长 64 位'
    if (!isPreview) toast(formError.value, 'i-x')
    return
  }
  const rawDef = String(form.definition || '').trim()
  const def = rawDef ? normalizeOracleTriggerDefinition(rawDef) : ''
  const table = String(form.table || '').trim()
  const stmt = String(form.statement || '')
  const timing = String(form.timing || '').trim().toUpperCase() || 'BEFORE'
  const event = String(form.event || '').trim().toUpperCase() || 'INSERT'
  if (def) {
    if (!/^CREATE\s+/i.test(def)) {
      formError.value = '完整定义必须以 CREATE 开头'
      if (!isPreview) toast(formError.value, 'i-x')
      return
    }
  } else {
    if (!table) {
      formError.value = '请选择所在表（或填写完整定义）'
      if (!isPreview) toast(formError.value, 'i-x')
      return
    }
    if (!stmt.trim()) {
      formError.value = '请填写语句（或填写完整定义）'
      if (!isPreview) toast(formError.value, 'i-x')
      return
    }
  }
  const sch = upperName(schema.value)
  if (!sch) { formError.value = '请选择 Schema'; return }
  const c = curConn.value
  if (!c) { formError.value = '没有可用的 Oracle 连接'; return }
  const seq = ++formSeq
  formBusy.value = isPreview ? 'preview' : 'create'
  if (isPreview) {
    previewSql.value = ''
    previewTitle.value = ''
  }
  try {
    const cid = currentCid.value || await ensureOpen(c)
    if (!alive || seq !== formSeq) return
    currentCid.value = cid
    const payload = { schema: sch, name: rawName, action: 'create' }
    if (def) {
      payload.definition = def
    } else {
      payload.timing = timing
      payload.event = event
      payload.table = table
      payload.statement = stmt
    }
    if (isPreview) payload.preview = true
    const j = await alterTrigger(cid, payload)
    if (!alive || seq !== formSeq) return
    if (j && j.ok === true) {
      const sqlArr = Array.isArray(j.sql) ? j.sql : (j.sql != null ? [String(j.sql)] : [])
      const sqlText = sqlArr.join('\n') || oracleTriggerPreviewSql({
        schema: sch, name: rawName, table, timing, event, statement: stmt, definition: def
      })
      if (isPreview) {
        previewSql.value = sqlText
        previewTitle.value = 'SQL 预览 · ' + rawName
        formError.value = ''
      } else {
        previewSql.value = sqlText
        previewTitle.value = '已创建触发器 · ' + rawName
        formOpen.value = false
        form.name = ''
        form.statement = ''
        form.definition = ''
        formError.value = ''
        actionMsg.value = '已创建触发器：' + rawName
        toast('已创建触发器：' + rawName)
        await reloadCurrent({ keepMsg: true })
        if (rows.value.some(r => r.name === rawName)) ddlName.value = rawName
      }
    } else {
      const msg = apiErr(j, isPreview ? '预览触发器失败' : '创建触发器失败')
      formError.value = msg
      if (!isPreview) toast('创建触发器失败：' + msg, 'i-x')
    }
  } catch (e) {
    if (!alive || seq !== formSeq) return
    formError.value = errText(e)
    if (!isPreview) toast('创建触发器失败：' + formError.value, 'i-x')
  } finally {
    if (alive && seq === formSeq) formBusy.value = ''
  }
}

/* ---------- 启停触发器 ---------- */
async function toggleTrigger(row) {
  if (!row || busyAction.value || delModal.busy) return
  actionError.value = ''
  actionMsg.value = ''
  notice.value = ''
  if (row.status !== 'ENABLE' && row.status !== 'DISABLE') {
    actionError.value = '触发器启停状态未读取，暂不可切换：' + row.name
    return
  }
  const enable = row.status === 'DISABLE'
  const sqlText = oracleTriggerEnableSql(schema.value, row.name, enable)
  const c = curConn.value
  if (!c) { actionError.value = '没有可用的 Oracle 连接'; return }
  const seq = ++actionSeq
  busyAction.value = 'toggle:' + row.name
  try {
    const cid = currentCid.value || await ensureOpen(c)
    if (!alive || seq !== actionSeq) return
    currentCid.value = cid
    const j = await querySql(cid, sqlText)
    if (!alive || seq !== actionSeq) return
    if (!j || j.ok === false) {
      actionError.value = apiErr(j, '修改触发器状态失败：' + sqlText)
      toast('修改触发器状态失败：' + actionError.value, 'i-x')
      return
    }
    actionMsg.value = '已执行：' + sqlText
    toast((enable ? '已启用触发器：' : '已禁用触发器：') + row.name)
    await reloadCurrent({ keepMsg: true })
  } catch (e) {
    if (!alive || seq !== actionSeq) return
    actionError.value = errText(e)
    toast('修改触发器状态失败：' + actionError.value, 'i-x')
  } finally {
    if (alive) busyAction.value = ''
  }
}

/* ---------- 删除触发器 ---------- */
function openDelete(row) {
  if (!row || !row.name || busyAction.value) return
  delModal.name = row.name
  delModal.error = ''
  delModal.busy = false
  delModal.open = true
}
function closeDelete() {
  if (delModal.busy) return
  delModal.open = false
}
async function confirmDelete() {
  if (delModal.busy) return
  const c = curConn.value
  if (!c) { delModal.error = '没有可用的 Oracle 连接'; return }
  if (!schema.value) { delModal.error = '未选择 Schema'; return }
  const name = delModal.name
  const seq = ++actionSeq
  delModal.busy = true
  delModal.error = ''
  actionError.value = ''
  try {
    const cid = currentCid.value || await ensureOpen(c)
    if (!alive || seq !== actionSeq) return
    currentCid.value = cid
    const j = await alterTrigger(cid, { schema: schema.value, name, action: 'drop' })
    if (!alive || seq !== actionSeq) return
    if (!j || j.ok !== true) {
      const msg = apiErr(j, '删除触发器失败')
      delModal.error = msg
      actionError.value = msg
      toast('删除触发器失败：' + msg, 'i-x')
      return
    }
    const sqlArr = Array.isArray(j.sql) ? j.sql : (j.sql != null ? [String(j.sql)] : [])
    const doneSql = sqlArr.join('\n')
    delModal.open = false
    delModal.busy = false
    if (ddlName.value === name) ddlName.value = ''
    actionMsg.value = '已删除触发器：' + name + (doneSql ? '（' + doneSql + '）' : '')
    toast('已删除触发器：' + name, 'i-tr')
    await reloadCurrent({ keepMsg: true })
  } catch (e) {
    if (!alive || seq !== actionSeq) return
    delModal.error = errText(e)
    actionError.value = delModal.error
    toast('删除触发器失败：' + delModal.error, 'i-x')
  } finally {
    if (alive) delModal.busy = false
  }
}

function onKeydown(e) {
  if (e.key !== 'Escape') return
  if (delModal.open) e.stopPropagation()
  if (delModal.open) closeDelete()
}

onMounted(() => {
  document.addEventListener('keydown', onKeydown, true)
  loadAll()
})
onBeforeUnmount(() => {
  alive = false
  reqSeq++
  formSeq++
  actionSeq++
  document.removeEventListener('keydown', onKeydown, true)
})
</script>

<template>
  <div class="pane active oracle-trg-pane" :data-tab="tab && tab.id" role="tabpanel">
    <div class="pane-body">
      <div v-if="unsupported" class="card">
        <div class="card-h">
          <svg class="ic"><use href="#i-tr"/></svg>
          <span class="bk-ttl">触发器</span>
          <span class="muted mono">Oracle 触发器</span>
        </div>
        <div class="card-b">
          <div class="du-empty">
            <svg class="ic"><use href="#i-tr"/></svg>
            <b>当前连接不是 Oracle</b>
            <span>本模块仅实现 Oracle 触发器页面，请在顶部切换到 Oracle 连接。</span>
          </div>
        </div>
      </div>

      <template v-else>
        <div class="card">
          <div class="card-h trg-head">
            <svg class="ic"><use href="#i-tr"/></svg>
            <span class="bk-ttl">触发器</span>
            <span class="muted mono trg-meta">{{ connName }} · /api/meta/triggers · /api/alter/trigger · ALL_TRIGGERS / ALL_SOURCE</span>
            <span class="spacer"></span>
            <label class="field trg-conn-field">连接
              <select class="inp trg-conn-select" :value="selectedConnId"
                      :disabled="loading || !!formBusy || delModal.busy" @change="onConnChange">
                <option v-for="c in conns" :key="c.id" :value="c.id">{{ c.name }} · Oracle</option>
                <option v-if="curConn && !conns.some(c => c.id === curConn.id)" :value="curConn.id">{{ curConn.name }} · Oracle</option>
              </select>
            </label>
            <label class="field trg-schema-field">Schema
              <select class="inp trg-schema-select" :value="schema"
                      :disabled="loading || !schemas.length" @change="onSchemaSelect($event.target.value)">
                <option v-if="!schemas.length" value="">{{ loading ? '加载中…' : '—' }}</option>
                <option v-for="s in schemas" :key="s" :value="s">{{ s }}</option>
              </select>
            </label>
            <span class="badge" :class="rows.length ? 'g' : 'n'">{{ rows.length }} 个</span>
            <button class="btn ghost" type="button" :disabled="loading || !!formBusy" title="刷新触发器列表" @click="refresh">
              <svg class="ic" :class="{ 'trg-rot': loading }"><use href="#i-refresh"/></svg>刷新
            </button>
            <button class="btn run" type="button" :disabled="loading || !!formBusy" @click="toggleNew">
              <svg class="ic"><use href="#i-plus-tab"/></svg>新建触发器
            </button>
          </div>

          <div v-if="formOpen" class="card-b trg-form-panel">
            <div class="du-sec-t trg-form-title">新建触发器（Oracle，Schema：{{ schema || '—' }}）</div>
            <div class="bk-form trg-form-grid">
              <label class="field">触发器名称
                <input class="inp mono" type="text" v-model="form.name" placeholder="TRG_USERS_AUDIT"
                       :disabled="!!formBusy" autocomplete="off">
              </label>
              <label class="field">所在表
                <select class="inp mono" v-model="form.table" :disabled="!!formBusy || tablesLoading">
                  <option v-if="tablesLoading" value="">加载中…</option>
                  <option v-else-if="!tables.length" value="">（没有表）</option>
                  <option v-else v-for="t in tables" :key="t" :value="t">{{ t }}</option>
                </select>
              </label>
              <label class="field">时机
                <select class="inp mono" v-model="form.timing" :disabled="!!formBusy">
                  <option v-for="t in TIMINGS" :key="t" :value="t">{{ t }}</option>
                </select>
              </label>
              <label class="field">事件
                <select class="inp mono" v-model="form.event" :disabled="!!formBusy">
                  <option v-for="ev in EVENTS" :key="ev" :value="ev">{{ ev }}</option>
                </select>
              </label>
              <label class="field trg-span4">语句（FOR EACH ROW 之后）
                <textarea class="inp mono trg-textarea" rows="3" v-model="form.statement"
                          placeholder="BEGIN NULL; END;" spellcheck="false" :disabled="!!formBusy"></textarea>
              </label>
              <label class="field trg-span4">完整定义（可选，填写后忽略上面的字段；Oracle 方言 CREATE OR REPLACE TRIGGER "OWNER"."NAME" …）
                <textarea class="inp mono trg-textarea" rows="3" v-model="form.definition"
                          placeholder='CREATE OR REPLACE TRIGGER "UVDETX"."TRG_NAME" BEFORE INSERT ON "UVDETX"."TABLE_NAME" FOR EACH ROW BEGIN NULL; END;'
                          spellcheck="false" :disabled="!!formBusy"></textarea>
              </label>
            </div>
            <div class="du-note trg-hint">
              <template v-if="tablesError">读取表列表失败：{{ tablesError }}</template>
              <template v-else>
                字段会按 Oracle 方言由后端生成 <span class="mono">CREATE OR REPLACE TRIGGER "OWNER"."NAME" …</span>；
                也可填写完整定义覆盖字段，提交到 <span class="mono">POST /api/alter/trigger（action=create）</span>。
              </template>
            </div>
            <div v-if="formError" class="du-error">{{ formError }}</div>
            <div class="bk-actions trg-form-actions">
              <button class="btn ghost" type="button" :disabled="!!formBusy" @click="submitForm(true)">
                <svg class="ic"><use href="#i-plan"/></svg>{{ formBusy === 'preview' ? '预览中…' : '预览 SQL' }}
              </button>
              <button class="btn run" type="button" :disabled="!!formBusy || !schema" @click="submitForm(false)">
                <svg class="ic"><use href="#i-check"/></svg>{{ formBusy === 'create' ? '创建中…' : '创建触发器' }}
              </button>
              <button class="btn ghost" type="button" :disabled="!!formBusy" @click="cancelForm">取消</button>
            </div>
            <div v-if="previewSql" class="trg-preview-wrap">
              <div class="trg-preview-h">
                <span class="du-sec-t" style="margin:0">{{ previewTitle || 'SQL 预览' }}</span>
                <span class="spacer"></span>
                <button class="btn ghost trg-mini-btn" type="button" @click="copySql(previewSql)">
                  <svg class="ic"><use href="#i-copy"/></svg>复制
                </button>
              </div>
              <pre class="mono oracle-sql-pre" id="trgPreview">{{ previewSql }}</pre>
            </div>
          </div>

          <div class="card-b trg-list-wrap">
            <div v-if="loading && !rows.length" class="du-empty">
              <span class="spin"></span><span>读取触发器中…</span>
            </div>
            <div v-else-if="listError" class="du-error">{{ listError }}</div>
            <template v-else>
              <div class="trg-sum-row">
                <span class="muted trg-sum">共 {{ rows.length }} 个触发器 · 前端 {{ elapsedMs }} ms · schema {{ schema || '—' }} · 响应 {{ bytes }} 字节</span>
                <span class="spacer"></span>
                <span class="muted mono trg-owner">OWNER = {{ schema || '—' }}</span>
              </div>
              <div v-if="schemaWarning" class="du-warn">{{ schemaWarning }}</div>
              <div v-if="statusWarning" class="du-warn">{{ statusWarning }}</div>
              <div v-if="sourceWarning" class="du-warn">{{ sourceWarning }}</div>

              <div v-if="selectedDdlRow" class="trg-ddl-box">
                <div class="trg-ddl-h">
                  <span class="du-sec-t" style="margin:0">DDL · <span class="mono">{{ selectedDdlRow.name }}</span></span>
                  <span class="muted mono">{{ selectedDdlRow.timing }} {{ selectedDdlRow.event }} · {{ selectedDdlRow.status }}</span>
                  <span class="spacer"></span>
                  <button class="btn ghost trg-mini-btn" type="button" @click="copySql(selectedDdlRow.defText)">
                    <svg class="ic"><use href="#i-copy"/></svg>复制
                  </button>
                </div>
                <pre class="mono oracle-sql-pre trg-ddl-pre" id="trgDdl">{{ selectedDdlRow.defText }}</pre>
              </div>

              <div class="trg-table-wrap">
                <table class="mini trg-table">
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
                    <tr v-if="!rows.length">
                      <td colspan="7">
                        <div class="du-empty trg-empty">
                          <svg class="ic"><use href="#i-tr"/></svg>
                          <b>暂无触发器</b>
                          <span>Schema <span class="mono">{{ schema || '—' }}</span> 下没有触发器；可切换 Schema 或点击「新建触发器」。</span>
                        </div>
                      </td>
                    </tr>
                    <tr v-for="r in visibleRows" :key="r.name + '@' + r.table">
                      <td><b class="mono">{{ r.name }}</b></td>
                      <td class="mono">{{ r.table || '—' }}</td>
                      <td>{{ r.timing }} <span v-if="r.timingLevel" class="dim">{{ r.timingLevel }}</span></td>
                      <td class="mono">{{ r.event }}</td>
                      <td>
                        <span class="badge" :class="r.enabled ? 'g' : 'n'" :title="r.statusRaw || ''">{{ r.status }}</span>
                      </td>
                      <td class="mono dim trg-def-cell" :title="r.defText">{{ defPreview(r.defText) }}</td>
                      <td class="trg-actions">
                        <button class="btn ghost" type="button"
                                :disabled="!!busyAction || delModal.open || r.status === '—'"
                                :title="r.status === '—' ? '触发器启停状态未读取，暂不可切换' : 'ALTER TRIGGER … ENABLE/DISABLE'"
                                @click="toggleTrigger(r)">
                          {{ r.status === 'DISABLE' ? '启用' : '禁用' }}
                        </button>
                        <button class="btn ghost" type="button" :disabled="!!busyAction || delModal.open" @click="toggleDdl(r)">查看定义</button>
                        <button class="btn ghost" type="button" :disabled="!!busyAction || delModal.open" @click="openDelete(r)">删除</button>
                      </td>
                    </tr>
                  </tbody>
                </table>
              </div>
              <div v-if="rows.length > visibleRows.length" class="trg-more">
                <span class="muted">显示前 {{ visibleRows.length }} / {{ rows.length }} 条</span>
                <button class="btn ghost trg-mini-btn" type="button" @click="limit += 200">显示更多（+200）</button>
              </div>
              <div class="du-note trg-foot-note">
                列表来自 <span class="mono">GET /api/meta/triggers</span>，启停状态与完整 DDL 来自 <span class="mono">ALL_TRIGGERS / ALL_SOURCE</span>；
                启停通过 <span class="mono">POST /api/query</span> 执行 <span class="mono">ALTER TRIGGER "OWNER"."NAME" ENABLE|DISABLE</span>，删除会先弹二次确认并通过 <span class="mono">POST /api/alter/trigger（action=drop）</span> 执行。
              </div>
              <div v-if="notice" class="du-warn">{{ notice }}</div>
              <div v-if="actionMsg" class="du-ok">{{ actionMsg }}</div>
              <div v-if="actionError" class="du-error">{{ actionError }}</div>
            </template>
          </div>
        </div>
      </template>
    </div>

    <div v-if="delModal.open" class="modal-backdrop" style="z-index:90" @click.self="closeDelete">
      <div class="modal" style="width:min(500px,96vw)" role="alertdialog" aria-modal="true" aria-label="确认删除触发器">
        <div class="modal-h">
          <svg class="ic" style="color:var(--danger)"><use href="#i-tr"/></svg>确认删除触发器？
          <span class="spacer"></span>
          <button class="icon-btn" type="button" title="关闭" :disabled="delModal.busy" @click="closeDelete">
            <svg class="ic"><use href="#i-x"/></svg>
          </button>
        </div>
        <div class="modal-b">
          <div>
            将删除触发器 <b class="mono">{{ delModal.name }}</b>（Schema：<span class="mono">{{ schema }}</span>）。
          </div>
          <pre class="bk-cmd mono trg-modal-sql">{{ dropSqlPreview }}</pre>
          <div class="du-note" style="margin:0">
            调用 <span class="mono">POST /api/alter/trigger（action=drop）</span>；后端返回的错误会在此原样显示。
          </div>
          <div v-if="delModal.error" class="du-error">{{ delModal.error }}</div>
        </div>
        <div class="modal-f">
          <span class="spacer"></span>
          <button class="btn ghost" type="button" :disabled="delModal.busy" @click="closeDelete">取消</button>
          <button class="btn danger" type="button" :disabled="delModal.busy" @click="confirmDelete">
            <svg class="ic"><use href="#i-tr"/></svg>{{ delModal.busy ? '删除中…' : '确认删除' }}
          </button>
        </div>
      </div>
    </div>
  </div>
</template>

<style scoped>
.oracle-trg-pane { min-width: 0; max-width: 100%; }
.oracle-trg-pane .card { min-width: 0; max-width: 100%; }
.trg-head { flex-wrap: wrap; row-gap: 6px; }
.trg-meta { overflow: hidden; text-overflow: ellipsis; white-space: nowrap; max-width: 100%; }
.trg-conn-field, .trg-schema-field { flex-direction: row; align-items: center; gap: 6px; margin: 0; white-space: nowrap; }
.trg-conn-select { width: 170px; height: 28px; min-width: 0; }
.trg-schema-select { width: 140px; height: 28px; min-width: 0; }
.trg-form-panel { border-bottom: 1px solid var(--border-soft); background: color-mix(in srgb, var(--accent) 4%, transparent); }
.trg-form-title { margin-bottom: 8px; }
.trg-form-grid { grid-template-columns: repeat(4, minmax(0, 1fr)); align-items: end; }
.trg-form-grid .trg-span4 { grid-column: 1 / -1; }
.trg-form-grid .inp { width: 100%; height: 28px; box-sizing: border-box; min-width: 0; }
.trg-textarea { height: auto; min-height: 68px; padding: 6px 8px; line-height: 1.5; resize: vertical; }
.trg-hint { margin-top: 8px; margin-bottom: 0; }
.trg-form-actions { margin-top: 10px; }
.trg-preview-wrap { margin-top: 10px; }
.trg-preview-h { display: flex; align-items: center; gap: 8px; margin-bottom: 6px; }
.trg-list-wrap { min-width: 0; }
.trg-sum-row { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; margin-bottom: 8px; }
.trg-sum { font-size: 12px; }
.trg-owner { font-size: 11px; }
.trg-ddl-box { margin-bottom: 10px; padding: 10px; border: 1px solid var(--border-soft); border-radius: 8px; background: var(--bg); }
.trg-ddl-h { display: flex; align-items: center; gap: 8px; margin-bottom: 6px; flex-wrap: wrap; }
.trg-table-wrap { overflow-x: auto; max-width: 100%; -webkit-overflow-scrolling: touch; }
.trg-table { min-width: 820px; width: 100%; }
.trg-table td, .trg-table th { white-space: nowrap; padding-left: 5px; padding-right: 5px; }
.trg-def-cell { font-size: 11px; max-width: 260px; overflow: hidden; text-overflow: ellipsis; }
.trg-actions { text-align: right; white-space: nowrap; }
.trg-actions .btn { padding: 0 6px; height: 24px; font-size: 11px; margin-left: 4px; }
.trg-actions .btn:disabled { opacity: .4; cursor: not-allowed; }
.trg-empty { padding: 20px 8px; }
.trg-more { display: flex; align-items: center; gap: 8px; margin-top: 8px; font-size: 11.5px; }
.trg-mini-btn { height: 24px; font-size: 11px; padding: 0 7px; }
.trg-foot-note { font-size: 12px; margin-top: 8px; margin-bottom: 0; }
.trg-modal-sql { margin: 8px 0 0; white-space: pre-wrap; word-break: break-word; font-size: 11.5px; background: var(--bg); border: 1px solid var(--border-soft); border-radius: 8px; padding: 8px; }
.oracle-sql-pre { margin: 0; white-space: pre-wrap; word-break: break-word; font-size: 11.5px; line-height: 1.55; background: var(--bg); border: 1px solid var(--border-soft); border-radius: 8px; padding: 8px; max-height: 360px; overflow: auto; }
.trg-ddl-pre { max-height: 300px; }
.du-empty { display: flex; flex-direction: column; align-items: center; justify-content: center; gap: 6px; padding: 26px 12px; color: var(--fg-muted); text-align: center; font-size: 12px; }
.du-empty .ic { width: 26px; height: 26px; color: var(--fg-dim); }
.du-empty b { color: var(--fg); font-size: 12.5px; }
.du-sec-t { font: 600 11px var(--font-mono); letter-spacing: .02em; color: var(--fg-dim); margin-bottom: 7px; }
.du-note { font-size: 11.5px; color: var(--fg-dim); line-height: 1.45; margin-top: 8px; margin-bottom: 0; }
.du-error { margin-top: 8px; padding: 7px 9px; border-radius: var(--r-sm); background: color-mix(in srgb, var(--danger) 12%, transparent); border: 1px solid color-mix(in srgb, var(--danger) 35%, transparent); color: var(--danger); font-size: 12px; white-space: pre-wrap; word-break: break-word; }
.du-ok { margin-top: 8px; padding: 7px 9px; border-radius: var(--r-sm); background: var(--accent-soft); border: 1px solid color-mix(in srgb, var(--accent) 35%, transparent); color: var(--accent); font-size: 12px; white-space: pre-wrap; word-break: break-word; line-height: 1.5; }
.du-warn { margin-top: 8px; padding: 7px 9px; border-radius: var(--r-sm); background: color-mix(in srgb, var(--warn) 12%, transparent); border: 1px solid color-mix(in srgb, var(--warn) 35%, transparent); color: var(--warn); font-size: 12px; white-space: pre-wrap; word-break: break-word; }
.btn.danger { background: var(--danger); color: #fff; border-color: transparent; font-weight: 600; }
.btn.danger:hover { filter: brightness(1.06); }
.btn.danger:disabled { opacity: .45; cursor: not-allowed; }
.btn:disabled { opacity: .5; cursor: not-allowed; }
.trg-rot { animation: trg-spin .8s linear infinite; }
@keyframes trg-spin { to { transform: rotate(360deg); } }

@media (max-width: 900px) {
  .trg-form-grid { grid-template-columns: repeat(2, minmax(0, 1fr)); }
  .trg-form-grid .trg-span4 { grid-column: 1 / -1; }
}
@media (max-width: 640px) {
  .trg-head { align-items: flex-start; }
  .trg-conn-field, .trg-schema-field { width: 100%; }
  .trg-conn-select, .trg-schema-select { flex: 1; width: auto; min-width: 0; }
  .trg-head .btn.run { width: 100%; justify-content: center; }
  .trg-form-grid { grid-template-columns: 1fr; }
  .trg-form-grid .trg-span4 { grid-column: auto; }
  .trg-form-actions .btn { flex: 1; justify-content: center; }
  .trg-actions .btn { height: 28px; }
  .trg-table { min-width: 820px; }
}
</style>
