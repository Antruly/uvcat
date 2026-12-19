<script setup>
import { ref, reactive, computed, watch, onMounted, onBeforeUnmount } from 'vue'
import { S, ensureOpen, toast } from '../../../store'
import {
  errText, apiErr, isPgConn, copyText, runSql,
  fetchSchemas, fetchTriggers, fetchTriggerStates, alterTrigger,
  pgTriggerCreateSql, pgTriggerEnableSql
} from './pgEngineApi'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

const connObj = computed(() => {
  if (props.conn && props.conn.id) return props.conn
  const cur = (S.connections || []).find(c => c.id === S.curConnId)
  if (cur) return cur
  return (S.connections || []).find(isPgConn) || null
})
const connName = computed(() => (connObj.value && connObj.value.name) || '未选择连接')
const unsupported = computed(() => !!connObj.value && !isPgConn(connObj.value))

const schemas = ref([])
const schema = ref('public')
const schemaWarning = ref('')
const currentCid = ref('')
const rows = ref([])
const stateMap = ref({})
const statusWarning = ref('')
const loading = ref(false)
const loadError = ref('')
const actionError = ref('')
const actionMsg = ref('')
const notice = ref('')

const formOpen = ref(false)
const creating = ref(false)
const formError = ref('')
const form = reactive({
  name: '', schema: 'public', table: '', timing: 'BEFORE', event: 'INSERT',
  fn: '', definition: ''
})

const previewIndex = ref(-1)
const busyAction = ref('')
const modal = reactive({ open: false, target: '', error: '', busy: false })

const TIMINGS = ['BEFORE', 'AFTER', 'INSTEAD OF']
const EVENTS = ['INSERT', 'UPDATE', 'DELETE', 'TRUNCATE']

let reqSeq = 0

function normalizeRow(r, map) {
  const name = String((r && r.name) || '')
  const table = String((r && r.table) || '')
  const key = table + '.' + name
  const st = (map && map[key]) || ''
  const ddl = String((r && (r.ddl || r.statement)) || '')
  const lv = /FOR\s+EACH\s+(ROW|STATEMENT)/i.exec(ddl)
  return {
    name,
    table,
    timing: String((r && r.timing) || ''),
    event: String((r && r.event) || ''),
    level: lv ? lv[1].toUpperCase() : 'ROW',
    statement: String((r && r.statement) || ''),
    ddl,
    status: st || '—',
    raw: r || {}
  }
}

function isEnabledStatus(st) {
  return st === 'ENABLE' || st === 'ALWAYS' || st === 'REPLICA'
}

function defPreview(ddl) {
  const s = String(ddl || '')
  return s.length > 46 ? s.slice(0, 46) + '…' : s
}

const previewSql = computed(() => {
  if (formOpen.value) return pgTriggerCreateSql(form)
  if (previewIndex.value >= 0 && rows.value[previewIndex.value]) {
    return rows.value[previewIndex.value].ddl || '—'
  }
  return ''
})
const sqlTitle = computed(() => {
  if (formOpen.value) return '新建触发器 · 生成的 SQL（PostgreSQL）'
  if (previewIndex.value >= 0 && rows.value[previewIndex.value]) {
    return '触发器 · ' + rows.value[previewIndex.value].name
  }
  return ''
})

async function fetchForSchema(cid, schemaName, seq) {
  const [tj, st] = await Promise.all([
    fetchTriggers(cid, schemaName),
    fetchTriggerStates(cid, schemaName)
  ])
  if (seq !== reqSeq) return
  if (!tj || tj.ok === false) throw new Error(apiErr(tj, '读取触发器列表失败'))
  stateMap.value = st.map || {}
  statusWarning.value = st.error ? ('触发器状态读取失败：' + st.error) : ''
  const list = Array.isArray(tj.triggers) ? tj.triggers : []
  rows.value = list.map(r => normalizeRow(r, st.map || {}))
  if (previewIndex.value >= rows.value.length) previewIndex.value = -1
}

async function loadAll() {
  const seq = ++reqSeq
  const c = connObj.value
  actionError.value = ''
  actionMsg.value = ''
  notice.value = ''
  loadError.value = ''
  formError.value = ''
  statusWarning.value = ''
  previewIndex.value = -1
  if (!c) {
    rows.value = []
    loadError.value = '没有可用的数据库连接'
    currentCid.value = ''
    loading.value = false
    return
  }
  if (!isPgConn(c)) {
    rows.value = []
    currentCid.value = ''
    loading.value = false
    return
  }
  loading.value = true
  try {
    const cid = await ensureOpen(c)
    if (seq !== reqSeq) return
    currentCid.value = cid
    schemaWarning.value = ''
    try {
      const sc = await fetchSchemas(cid)
      if (seq !== reqSeq) return
      if (sc.length) {
        schemas.value = sc
        if (!sc.includes(schema.value)) {
          schema.value = sc.includes('public') ? 'public' : sc[0]
        }
      } else if (!schemas.value.length) {
        schemas.value = []
      }
    } catch (e) {
      if (seq !== reqSeq) return
      schemaWarning.value = 'Schema 列表读取失败：' + errText(e)
    }
    await fetchForSchema(cid, schema.value || 'public', seq)
  } catch (e) {
    if (seq !== reqSeq) return
    rows.value = []
    loadError.value = errText(e)
  } finally {
    if (seq === reqSeq) loading.value = false
  }
}

async function reloadCurrent() {
  const seq = ++reqSeq
  const cid = currentCid.value
  const schemaName = schema.value || 'public'
  if (!cid) { await loadAll(); return }
  loading.value = true
  loadError.value = ''
  actionError.value = ''
  actionMsg.value = ''
  notice.value = ''
  statusWarning.value = ''
  try {
    await fetchForSchema(cid, schemaName, seq)
  } catch (e) {
    if (seq !== reqSeq) return
    rows.value = []
    loadError.value = errText(e)
  } finally {
    if (seq === reqSeq) loading.value = false
  }
}

function refresh() {
  actionError.value = ''
  actionMsg.value = ''
  notice.value = ''
  loadAll()
}

function onSchemaSelect(val) {
  if (!val || val === schema.value) return
  schema.value = val
  formOpen.value = false
  formError.value = ''
  previewIndex.value = -1
  reloadCurrent()
}

function toggleNew() {
  if (formOpen.value) {
    formOpen.value = false
    formError.value = ''
    return
  }
  formOpen.value = true
  previewIndex.value = -1
  form.schema = schema.value || 'public'
  form.name = ''
  form.table = ''
  form.timing = 'BEFORE'
  form.event = 'INSERT'
  form.fn = ''
  form.definition = ''
  formError.value = ''
  actionError.value = ''
  actionMsg.value = ''
  notice.value = ''
}

function cancelForm() {
  if (creating.value) return
  formOpen.value = false
  formError.value = ''
}

function viewDef(i) {
  formOpen.value = false
  formError.value = ''
  notice.value = ''
  previewIndex.value = i
}

async function copySql(text) {
  if (!text) return
  const ok = await copyText(text)
  if (ok) toast('已复制 SQL')
  else toast('复制失败', 'i-x')
}

async function doCreate() {
  if (creating.value) return
  formError.value = ''
  actionError.value = ''
  actionMsg.value = ''
  notice.value = ''
  const name = String(form.name || '').trim()
  const schemaName = String(form.schema || schema.value || 'public').trim() || 'public'
  if (!name) {
    formError.value = '请输入触发器名'
    toast('请输入触发器名', 'i-x')
    return
  }
  let definition = String(form.definition || '').trim()
  if (!definition) {
    if (!String(form.table || '').trim()) {
      formError.value = '请输入所在表（或直接填写完整定义）'
      toast(formError.value, 'i-x')
      return
    }
    if (!String(form.fn || '').trim()) {
      formError.value = '请输入触发器函数（例如 trigger_fn()，或直接填写完整定义）'
      toast(formError.value, 'i-x')
      return
    }
    definition = pgTriggerCreateSql({
      schema: schemaName,
      name,
      table: form.table,
      timing: form.timing,
      event: form.event,
      fn: form.fn,
      definition: ''
    })
  }
  if (!/^CREATE\s+/i.test(definition)) {
    formError.value = '触发器 definition 必须以 CREATE 开头'
    return
  }
  creating.value = true
  try {
    const cid = await ensureOpen(connObj.value)
    currentCid.value = cid
    const j = await alterTrigger(cid, {
      schema: schemaName,
      name,
      action: 'CREATE',
      definition,
      timing: form.timing,
      event: form.event,
      table: String(form.table || '').trim(),
      statement: ''
    })
    if (!j || j.ok !== true) throw new Error(apiErr(j, '创建触发器失败'))
    actionMsg.value = '已创建触发器：' + name +
      (Array.isArray(j.sql) && j.sql.length ? '（' + j.sql.join('; ') + '）' : '')
    formOpen.value = false
    form.name = ''
    form.table = ''
    form.fn = ''
    form.definition = ''
    toast('已创建触发器：' + name)
    if (schemaName !== schema.value) {
      if (!schemas.value.includes(schemaName)) schemas.value = schemas.value.concat([schemaName])
      schema.value = schemaName
    }
    await reloadCurrent()
    const idx = rows.value.findIndex(r => r.name === name)
    previewIndex.value = idx >= 0 ? idx : -1
  } catch (e) {
    formError.value = errText(e)
    toast('创建触发器失败：' + formError.value, 'i-x')
  } finally {
    creating.value = false
  }
}

async function toggleTrigger(r) {
  if (!r || busyAction.value) return
  actionError.value = ''
  actionMsg.value = ''
  notice.value = ''
  const enable = r.status === 'DISABLE'
  const sqlText = pgTriggerEnableSql(schema.value || 'public', r.table, r.name, enable)
  busyAction.value = 'toggle:' + r.name
  try {
    const cid = currentCid.value || await ensureOpen(connObj.value)
    currentCid.value = cid
    await runSql(cid, sqlText)
    actionMsg.value = '已执行：' + sqlText
    toast((enable ? '已启用触发器：' : '已禁用触发器：') + r.name)
    await reloadCurrentKeepMsg()
  } catch (e) {
    actionError.value = errText(e)
    toast('修改触发器状态失败：' + actionError.value, 'i-x')
  } finally {
    busyAction.value = ''
  }
}

async function reloadCurrentKeepMsg() {
  const seq = ++reqSeq
  const cid = currentCid.value
  if (!cid) { await loadAll(); return }
  loading.value = true
  loadError.value = ''
  statusWarning.value = ''
  try {
    await fetchForSchema(cid, schema.value || 'public', seq)
  } catch (e) {
    if (seq !== reqSeq) return
    rows.value = []
    loadError.value = errText(e)
  } finally {
    if (seq === reqSeq) loading.value = false
  }
}

function openDelete(r) {
  if (!r) return
  modal.open = true
  modal.target = r.name
  modal.error = ''
  modal.busy = false
}

function closeModal() {
  if (modal.busy) return
  modal.open = false
}

async function confirmDelete() {
  if (modal.busy) return
  modal.busy = true
  modal.error = ''
  const target = modal.target
  try {
    const cid = currentCid.value || await ensureOpen(connObj.value)
    currentCid.value = cid
    const j = await alterTrigger(cid, {
      schema: schema.value || 'public',
      name: target,
      action: 'DROP'
    })
    if (!j || j.ok !== true) throw new Error(apiErr(j, '删除触发器失败'))
    modal.open = false
    modal.busy = false
    actionMsg.value = '已删除触发器：' + target +
      (Array.isArray(j.sql) && j.sql.length ? '（' + j.sql.join('; ') + '）' : '')
    if (previewIndex.value >= 0 && rows.value[previewIndex.value] && rows.value[previewIndex.value].name === target) {
      previewIndex.value = -1
    }
    toast('已删除触发器：' + target, 'i-tr')
    await reloadCurrentKeepMsg()
  } catch (e) {
    modal.error = errText(e)
    actionError.value = modal.error
    modal.busy = false
    toast('删除触发器失败：' + modal.error, 'i-x')
  }
}

function onKeydown(e) {
  if (e.key === 'Escape' && modal.open) {
    e.stopPropagation()
    closeModal()
  }
}

watch(() => connObj.value && connObj.value.id, (id, old) => {
  if (id !== old) {
    formOpen.value = false
    schemas.value = []
    schema.value = 'public'
    loadAll()
  }
})

onMounted(() => {
  document.addEventListener('keydown', onKeydown, true)
  loadAll()
})
onBeforeUnmount(() => {
  document.removeEventListener('keydown', onKeydown, true)
  reqSeq++
})
</script>

<template>
  <div class="pane active trg-pane" role="tabpanel">
    <div class="pane-body">
      <div v-if="unsupported" class="card">
        <div class="card-h">
          <svg class="ic"><use href="#i-tr"/></svg>
          <span class="bk-ttl">触发器</span>
          <span class="muted mono">PostgreSQL 触发器</span>
        </div>
        <div class="card-b">
          <div class="du-empty">
            <svg class="ic"><use href="#i-tr"/></svg>
            <b>当前连接不是 PostgreSQL</b>
            <span>本模块仅实现 PostgreSQL 触发器页面，请在顶部切换到 PostgreSQL 连接。</span>
          </div>
        </div>
      </div>

      <template v-else>
        <div class="card">
          <div class="card-h trg-head">
            <svg class="ic"><use href="#i-tr"/></svg>
            <span class="bk-ttl">触发器</span>
            <span class="muted mono trg-meta">{{ connName }} · /api/meta/triggers</span>
            <span class="spacer"></span>
            <label class="field trg-schema-field">Schema
              <select class="inp" :value="schema" :disabled="loading && !rows.length" @change="onSchemaSelect($event.target.value)">
                <option v-if="!schemas.length" :value="schema">{{ schema || 'public' }}</option>
                <option v-for="s in schemas" :key="s" :value="s">{{ s }}</option>
              </select>
            </label>
            <span class="badge g">{{ rows.length }} 个</span>
            <button class="btn run" type="button" @click="toggleNew">
              <svg class="ic"><use href="#i-plus-tab"/></svg>新建触发器
            </button>
          </div>

          <div v-if="formOpen" class="card-b trg-form-panel">
            <div class="du-sec-t trg-form-title">新建触发器（PostgreSQL，属于 {{ connName }}）</div>
            <div class="bk-form trg-form-grid">
              <label class="field">触发器名
                <input class="inp" type="text" v-model="form.name" placeholder="trg_audit"
                       :disabled="creating" @keyup.enter="doCreate">
              </label>
              <label class="field">Schema
                <input class="inp mono" type="text" v-model="form.schema" list="trgSchemaList" :disabled="creating" placeholder="public">
                <datalist id="trgSchemaList">
                  <option v-for="s in schemas" :key="s" :value="s"></option>
                </datalist>
              </label>
              <label class="field trg-span2">所在表
                <input class="inp mono" type="text" v-model="form.table" placeholder="users" :disabled="creating">
              </label>
              <label class="field">时机
                <select class="inp" v-model="form.timing" :disabled="creating">
                  <option v-for="t in TIMINGS" :key="t" :value="t">{{ t }}</option>
                </select>
              </label>
              <label class="field">事件
                <select class="inp" v-model="form.event" :disabled="creating">
                  <option v-for="ev in EVENTS" :key="ev" :value="ev">{{ ev }}</option>
                </select>
              </label>
              <label class="field trg-span2">触发器函数
                <input class="inp mono" type="text" v-model="form.fn" placeholder="trigger_fn()" :disabled="creating">
              </label>
              <label class="field trg-span4">完整定义（可选，覆盖上面字段）
                <textarea class="inp mono trg-def-inp" rows="4" v-model="form.definition" :disabled="creating"
                          placeholder="CREATE TRIGGER ... BEFORE INSERT ON ... FOR EACH ROW EXECUTE FUNCTION trigger_fn()"></textarea>
              </label>
            </div>
            <div class="bk-actions">
              <button class="btn run" type="button" :disabled="creating" @click="doCreate">
                <svg class="ic"><use href="#i-check"/></svg>{{ creating ? '创建中…' : '执行创建' }}
              </button>
              <button class="btn ghost" type="button" :disabled="!previewSql" @click="copySql(previewSql)">
                <svg class="ic"><use href="#i-copy"/></svg>复制 SQL
              </button>
              <button class="btn ghost" type="button" :disabled="creating" @click="cancelForm">取消</button>
            </div>
            <div v-if="formError" class="du-error">{{ formError }}</div>
            <div class="du-note trg-form-note">
              PostgreSQL 触发器需要 <span class="mono">CREATE TRIGGER … EXECUTE FUNCTION &lt;trigger_function&gt;()</span>；
              留空「完整定义」时由字段生成，提交到 POST /api/alter/trigger（action=CREATE）。
            </div>
          </div>

          <div class="card-b trg-table-wrap">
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
                <tr v-if="loading && !rows.length">
                  <td colspan="7">
                    <div class="du-empty"><span class="spin"></span><span>读取触发器中…</span></div>
                  </td>
                </tr>
                <tr v-else-if="loadError">
                  <td colspan="7"><div class="du-error">{{ loadError }}</div></td>
                </tr>
                <tr v-else-if="!rows.length">
                  <td colspan="7">
                    <div class="du-empty">
                      <svg class="ic"><use href="#i-tr"/></svg>
                      <b>当前 Schema 暂无触发器</b>
                      <span>后端 /api/meta/triggers 返回空列表。</span>
                    </div>
                  </td>
                </tr>
                <template v-else>
                  <tr v-for="(r, idx) in rows" :key="r.name + '@' + r.table">
                    <td><b class="mono">{{ r.name }}</b></td>
                    <td class="mono">{{ r.table }}</td>
                    <td>{{ r.timing }} <span class="dim">FOR EACH {{ r.level }}</span></td>
                    <td class="mono">{{ r.event }}</td>
                    <td>
                      <span class="badge" :class="isEnabledStatus(r.status) ? 'g' : 'n'">{{ r.status }}</span>
                    </td>
                    <td class="mono dim trg-def-cell" :title="r.ddl">{{ defPreview(r.ddl) }}</td>
                    <td class="trg-actions">
                      <button class="btn ghost" type="button"
                              :disabled="!!busyAction || r.status === '—'"
                              :title="r.status === '—' ? '触发器启停状态未读取，暂不可切换' : ''"
                              @click="toggleTrigger(r)">
                        {{ r.status === 'DISABLE' ? '启用' : '禁用' }}
                      </button>
                      <button class="btn ghost" type="button" @click="viewDef(idx)">查看定义</button>
                      <button class="btn ghost" type="button" :disabled="!!busyAction" @click="openDelete(r)">删除</button>
                    </td>
                  </tr>
                </template>
              </tbody>
            </table>
            <div class="du-note trg-foot-note">
              点击对象树里的「触发器」分组节点可在右侧预览面板查看定义；「删除」会先弹二次确认。
            </div>
            <div v-if="schemaWarning" class="du-warn">{{ schemaWarning }}</div>
            <div v-if="statusWarning" class="du-warn">{{ statusWarning }}</div>
            <div v-if="notice" class="du-warn">{{ notice }}</div>
            <div v-if="actionMsg" class="du-ok">{{ actionMsg }}</div>
            <div v-if="actionError" class="du-error">{{ actionError }}</div>
          </div>
        </div>

        <div v-if="previewSql" class="card trg-sql-card">
          <div class="card-h">
            <svg class="ic"><use href="#i-copy"/></svg>
            <span class="bk-ttl">DDL 预览</span>
            <span class="muted mono">{{ sqlTitle }}</span>
            <span class="spacer"></span>
            <button class="btn ghost" type="button" @click="copySql(previewSql)">
              <svg class="ic"><use href="#i-copy"/></svg>复制
            </button>
          </div>
          <div class="card-b">
            <pre class="bk-cmd mono">{{ previewSql }}</pre>
          </div>
        </div>
      </template>
    </div>

    <div v-if="modal.open" class="modal-backdrop" @click.self="closeModal">
      <div class="modal" style="width:min(460px,96vw)" role="dialog" aria-modal="true" aria-label="确认删除触发器">
        <div class="modal-h">
          <svg class="ic" style="color:var(--danger)"><use href="#i-tr"/></svg>确认删除触发器？
          <span class="spacer"></span>
          <button class="icon-btn" type="button" title="关闭" :disabled="modal.busy" @click="closeModal">
            <svg class="ic"><use href="#i-x"/></svg>
          </button>
        </div>
        <div class="modal-b">
          <div>将删除触发器 <b class="mono">{{ modal.target }}</b>（DROP TRIGGER，Schema：{{ schema || 'public' }}）。</div>
          <div class="du-note">该操作调用 POST /api/alter/trigger（action=DROP）；后端返回的错误会在此原样显示。</div>
          <div v-if="modal.error" class="du-error">{{ modal.error }}</div>
        </div>
        <div class="modal-f">
          <span class="spacer"></span>
          <button class="btn ghost" type="button" :disabled="modal.busy" @click="closeModal">取消</button>
          <button class="btn danger" type="button" :disabled="modal.busy" @click="confirmDelete">
            <svg class="ic"><use href="#i-tr"/></svg>{{ modal.busy ? '删除中…' : '确认删除' }}
          </button>
        </div>
      </div>
    </div>
  </div>
</template>

<style scoped>
.trg-head { flex-wrap: wrap; row-gap: 6px; }
.trg-meta { overflow: hidden; text-overflow: ellipsis; white-space: nowrap; max-width: 100%; }
.trg-schema-field { flex-direction: row; align-items: center; gap: 6px; margin: 0; white-space: nowrap; }
.trg-schema-field select { width: 180px; height: 28px; }
.trg-form-panel { border-bottom: 1px solid var(--border-soft); background: color-mix(in srgb, var(--accent) 4%, transparent); }
.trg-form-title { margin-bottom: 8px; }
.trg-form-grid { grid-template-columns: repeat(4, minmax(0, 1fr)); align-items: end; }
.trg-form-grid .trg-span2 { grid-column: span 2; }
.trg-form-grid .trg-span4 { grid-column: 1 / -1; }
.trg-def-inp { height: auto; min-height: 76px; padding: 6px 8px; line-height: 1.5; resize: vertical; }
.trg-form-note { margin-top: 8px; margin-bottom: 0; }
.trg-table-wrap { overflow-x: auto; }
.trg-table { min-width: 760px; }
.trg-table td, .trg-table th { white-space: nowrap; padding-left: 5px; padding-right: 5px; }
.trg-def-cell { font-size: 11px; max-width: 150px; overflow: hidden; text-overflow: ellipsis; }
.trg-actions { text-align: right; white-space: nowrap; }
.trg-actions .btn { padding: 0 5px; height: 24px; font-size: 11px; }
.trg-actions .btn:disabled { opacity: .4; cursor: not-allowed; }
.trg-foot-note { font-size: 12px; margin-top: 8px; margin-bottom: 0; }
.trg-sql-card .bk-cmd { margin: 0; }
.du-sec-t { font: 600 11px var(--font-mono); letter-spacing: .02em; color: var(--fg-dim); margin-bottom: 7px; }
.du-empty { display: flex; flex-direction: column; align-items: center; justify-content: center; gap: 6px; padding: 26px 12px; color: var(--fg-muted); text-align: center; font-size: 12px; }
.du-empty .ic { width: 26px; height: 26px; color: var(--fg-dim); }
.du-empty b { color: var(--fg); font-size: 12.5px; }
.du-note { font-size: 11.5px; color: var(--fg-dim); line-height: 1.45; margin-bottom: 8px; }
.du-error { margin-top: 8px; padding: 7px 9px; border-radius: var(--r-sm); background: color-mix(in srgb, var(--danger) 12%, transparent); border: 1px solid color-mix(in srgb, var(--danger) 35%, transparent); color: var(--danger); font-size: 12px; white-space: pre-wrap; word-break: break-word; }
.du-ok { margin-top: 8px; padding: 7px 9px; border-radius: var(--r-sm); background: var(--accent-soft); border: 1px solid color-mix(in srgb, var(--accent) 35%, transparent); color: var(--accent); font-size: 12px; white-space: pre-wrap; word-break: break-word; line-height: 1.5; }
.du-warn { margin-top: 8px; padding: 7px 9px; border-radius: var(--r-sm); background: color-mix(in srgb, var(--warn) 12%, transparent); border: 1px solid color-mix(in srgb, var(--warn) 35%, transparent); color: var(--warn); font-size: 12px; white-space: pre-wrap; word-break: break-word; }
.btn.danger { background: var(--danger); color: #fff; border-color: transparent; font-weight: 600; }
.btn.danger:hover { filter: brightness(1.06); }
.btn.danger:disabled { opacity: .45; cursor: not-allowed; }

@media (max-width: 900px) {
  .trg-form-grid { grid-template-columns: repeat(2, minmax(0, 1fr)); }
  .trg-form-grid .trg-span4 { grid-column: 1 / -1; }
}
@media (max-width: 640px) {
  .trg-head { align-items: flex-start; }
  .trg-schema-field { width: 100%; }
  .trg-schema-field select { flex: 1; width: auto; min-width: 0; }
  .trg-head .btn.run { width: 100%; justify-content: center; }
  .trg-form-grid { grid-template-columns: 1fr; }
  .trg-form-grid .trg-span2, .trg-form-grid .trg-span4 { grid-column: auto; }
  .trg-actions .btn { height: 28px; }
  .trg-table { min-width: 760px; }
}
</style>
