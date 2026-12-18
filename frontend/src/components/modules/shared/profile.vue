<script setup>
import { ref, reactive, computed, watch, nextTick, onMounted, onBeforeUnmount } from 'vue'
import { S, ensureOpen, toast } from '../../../store'
import {
  txt, fmtErr, rawErr, errPrefix,
  getSchemas, getTables, getColumns, profileTable,
  listProfiles, saveProfile, deleteProfile
} from './profile/profileApi'
import {
  SQL_KINDS, PROFILE_KIND, PROFILE_TAG,
  isSqlConn, hhmmss, fmtTime, parseNonNegInt, colMetaText,
  shapeProfileResult, profileSpecOf, isAnalysisProfile
} from './profile/profileHelpers'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

let alive = true

/* ---------- 连接（仅 SQL） ---------- */
const conns = computed(() => {
  const base = (S.connections || []).filter(c => c && c.id && isSqlConn(c))
  if (props.conn && props.conn.id && isSqlConn(props.conn) && !base.some(c => c.id === props.conn.id)) {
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
  if (S.curConnId) {
    const f = list.find(c => c.id === S.curConnId)
    if (f) return f
  }
  return list[0]
}

const initialConn = pickConn()

/* ---------- 状态 ---------- */
const st = reactive({
  connId: initialConn ? initialConn.id : '',
  schemas: [],
  schema: '',
  schemaStatus: initialConn ? 'loading' : 'noconn',
  tables: [],
  table: '',
  tableStatus: initialConn ? 'loading' : 'idle',
  cols: [],
  colOn: {},
  colsState: 'idle', // idle | loading | ready | error
  schemaSeq: 0,
  tableSeq: 0,
  colSeq: 0,
  runSeq: 0,
  metaErr: '',
  sample: '1000',
  topN: '5',
  where: '',
  run: {
    state: 'idle', // idle | loading | ok | error
    prefix: '',
    errorMsg: '',
    result: null,
    frontMs: 0,
    timeText: '',
    startedAt: 0
  },
  // 已保存 Profile
  profiles: [],
  profilesLoading: false,
  profilesBusy: false,
  profilesErr: '',
  profileName: '',
  selectedProfile: '',
  profileMsg: '',
  // 载入 Profile 后待应用的元数据选择
  pending: null
})

const schemaPlaceholder = computed(() => {
  if (st.schemaStatus === 'loading') return '加载中…'
  if (st.schemaStatus === 'error') return '（加载失败）'
  if (st.schemaStatus === 'noconn') return '（无连接）'
  if (st.schemaStatus === 'empty') return '（无库/模式）'
  return ''
})

const tablePlaceholder = computed(() => {
  if (!st.schema) return '请先选择数据库/模式'
  if (st.tableStatus === 'loading') return '加载中…'
  if (st.tableStatus === 'error') return '（加载失败）'
  if (st.tableStatus === 'empty') return '（无表）'
  return ''
})

const selectedCols = computed(() => st.cols.filter(c => !!st.colOn[c.name]).map(c => c.name))

/* ---------- 二次确认弹窗 ---------- */
const confirmState = reactive({
  open: false,
  action: '',
  title: '',
  target: '',
  message: '',
  detail: '',
  okText: '确认执行',
  danger: true,
  ack: false,
  resolve: null
})
const confirmAckEl = ref(null)

function showConfirm(opts) {
  opts = opts || {}
  return new Promise(resolve => {
    if (confirmState.resolve) {
      const old = confirmState.resolve
      confirmState.resolve = null
      old(false)
    }
    confirmState.open = true
    confirmState.title = opts.title || ('确认' + (opts.action || '执行') + '？')
    confirmState.action = opts.action || ''
    confirmState.target = opts.target || ''
    confirmState.message = opts.message || '该操作属于敏感操作，执行后可能无法撤销，请确认后继续。'
    confirmState.detail = opts.detail || ''
    confirmState.okText = opts.okText || '确认执行'
    confirmState.danger = opts.danger !== false
    confirmState.ack = false
    confirmState.resolve = resolve
    nextTick(() => {
      try { if (confirmAckEl.value) confirmAckEl.value.focus() } catch (e) {}
    })
  })
}

function closeConfirm(yes) {
  const fn = confirmState.resolve
  confirmState.resolve = null
  confirmState.open = false
  if (fn) fn(!!yes)
}

/* ---------- 元数据加载 ---------- */
function setMetaErr(msg) {
  st.metaErr = msg || ''
}

function clearResult() {
  st.runSeq++
  st.run.state = 'idle'
  st.run.prefix = ''
  st.run.errorMsg = ''
  st.run.result = null
  st.run.frontMs = 0
  st.run.timeText = ''
}

function resetViewState() {
  st.schemas = []
  st.schema = ''
  st.tables = []
  st.table = ''
  st.cols = []
  st.colOn = {}
  st.colsState = 'idle'
  st.schemaStatus = 'loading'
  st.tableStatus = 'idle'
  clearResult()
  setMetaErr('')
}

async function loadSchemas() {
  const conn = findConn(st.connId)
  const seq = ++st.schemaSeq
  st.tableSeq++
  st.colSeq++
  resetViewState()
  if (!conn) {
    st.schemaStatus = 'noconn'
    return
  }
  try {
    const cid = await ensureOpen(conn)
    if (!alive || seq !== st.schemaSeq) return
    const arr = await getSchemas(cid, conn.dbname)
    if (!alive || seq !== st.schemaSeq) return
    st.schemas = Array.isArray(arr) ? arr : []
    let def = ''
    if (st.pending && st.pending.schema) {
      if (st.schemas.indexOf(st.pending.schema) >= 0) {
        def = st.pending.schema
      } else {
        st.profilesErr = 'Profile 中的 Schema ' + st.pending.schema + ' 不存在'
        st.pending = null
      }
    }
    if (!def && conn.dbname && st.schemas.indexOf(conn.dbname) >= 0) def = conn.dbname
    if (!def && st.schemas.length) def = st.schemas[0]
    st.schema = def
    st.schemaStatus = st.schemas.length ? 'ready' : 'empty'
    if (st.schema) loadTables()
    else st.tableStatus = 'empty'
  } catch (e) {
    if (!alive || seq !== st.schemaSeq) return
    st.schemas = []
    st.schema = ''
    st.schemaStatus = 'error'
    const msg = fmtErr(e)
    setMetaErr(msg)
    toast('读取库列表失败：' + msg, 'i-x')
  }
}

async function loadTables() {
  const conn = findConn(st.connId)
  const seq = ++st.tableSeq
  st.colSeq++
  st.tables = []
  st.table = ''
  st.cols = []
  st.colOn = {}
  st.colsState = 'idle'
  st.tableStatus = st.schema ? 'loading' : 'idle'
  clearResult()
  setMetaErr('')
  if (!conn || !st.schema) return
  try {
    const cid = await ensureOpen(conn)
    if (!alive || seq !== st.tableSeq) return
    const names = await getTables(cid, st.schema)
    if (!alive || seq !== st.tableSeq) return
    const arr = Array.isArray(names) ? names.filter(Boolean) : []
    st.tables = arr
    let pick = arr.length ? arr[0] : ''
    if (st.pending && st.pending.table) {
      if (arr.indexOf(st.pending.table) >= 0) pick = st.pending.table
      else {
        st.profilesErr = 'Profile 中的表 ' + st.pending.table + ' 不存在'
        st.pending = null
      }
    }
    st.table = pick
    st.tableStatus = arr.length ? 'ready' : 'empty'
    if (pick) loadColumns()
  } catch (e) {
    if (!alive || seq !== st.tableSeq) return
    st.tables = []
    st.table = ''
    st.tableStatus = 'error'
    const msg = fmtErr(e)
    setMetaErr(msg)
    toast('读取表列表失败：' + msg, 'i-x')
  }
}

async function loadColumns() {
  const conn = findConn(st.connId)
  const seq = ++st.colSeq
  if (!conn || !st.schema || !st.table) {
    st.cols = []
    st.colOn = {}
    st.colsState = 'idle'
    return
  }
  st.cols = []
  st.colOn = {}
  st.colsState = 'loading'
  setMetaErr('')
  try {
    const cid = await ensureOpen(conn)
    if (!alive || seq !== st.colSeq) return
    const cols = await getColumns(cid, st.schema, st.table)
    if (!alive || seq !== st.colSeq) return
    st.cols = cols
    const on = {}
    cols.forEach(c => { on[c.name] = true })
    if (st.pending && Array.isArray(st.pending.columns)) {
      const want = st.pending.columns
      cols.forEach(c => { on[c.name] = want.indexOf(c.name) >= 0 })
    }
    st.colOn = on
    st.colsState = 'ready'
    if (st.pending) st.pending = null
  } catch (e) {
    if (!alive || seq !== st.colSeq) return
    st.cols = []
    st.colOn = {}
    st.colsState = 'error'
    const msg = fmtErr(e)
    setMetaErr(msg)
    toast('读取字段列表失败：' + msg, 'i-x')
  }
}

/* ---------- 剖析执行 ---------- */
function renderError(prefix, msg) {
  st.run.state = 'error'
  st.run.prefix = prefix || ''
  st.run.errorMsg = msg || ''
  st.run.result = null
}

async function runProfile() {
  const conn = findConn(st.connId)
  if (!conn) { toast('未选择有效连接', 'i-x'); return }
  if (!st.table) { toast('请先选择表', 'i-x'); return }
  const selected = selectedCols.value
  if (!selected.length) { toast('请至少选择一列', 'i-x'); return }
  const sampleVal = parseNonNegInt(st.sample)
  if (sampleVal === null) { toast('sample_limit 必须是非负整数', 'i-x'); return }
  const topVal = parseNonNegInt(st.topN)
  if (topVal === null || topVal > 1000) { toast('top_n 必须是 0..1000 的整数', 'i-x'); return }
  const whereTxt = String(st.where == null ? '' : st.where).trim()
  const schema = st.schema
  const table = st.table
  const seq = ++st.runSeq
  const startedAt = Date.now()
  st.run.state = 'loading'
  st.run.prefix = ''
  st.run.errorMsg = ''
  st.run.result = null
  try {
    const cid = await ensureOpen(conn)
    if (!alive || seq !== st.runSeq) return
    let j = await profileTable({
      connection_id: cid,
      schema: schema,
      table: table,
      columns: selected,
      where: whereTxt,
      sample_limit: sampleVal,
      top_n: topVal
    })
    if (!alive || seq !== st.runSeq) return
    j = j || {}
    const frontMs = Date.now() - startedAt
    if (j.ok !== true) {
      const prefix = errPrefix(j.code)
      const msg = rawErr(j, '剖析失败')
      renderError(prefix, msg)
      toast(prefix + msg, 'i-x')
      return
    }
    st.run.result = shapeProfileResult(j)
    st.run.frontMs = frontMs
    st.run.timeText = hhmmss(new Date())
    st.run.state = 'ok'
  } catch (e) {
    if (!alive || seq !== st.runSeq) return
    const msg = fmtErr(e)
    renderError('', msg)
    toast(msg, 'i-x')
  }
}

function resetParams() {
  st.sample = '1000'
  st.topN = '5'
  st.where = ''
  clearResult()
}

/* ---------- 事件 ---------- */
function onConnChange(ev) {
  st.connId = ev && ev.target ? ev.target.value : ''
  st.pending = null
  loadSchemas()
}

function onSchemaChange(ev) {
  st.schema = ev && ev.target ? ev.target.value : ''
  st.pending = null
  loadTables()
}

function onTableChange(ev) {
  st.table = ev && ev.target ? ev.target.value : ''
  st.cols = []
  st.colOn = {}
  st.colsState = 'idle'
  clearResult()
  setMetaErr('')
  loadColumns()
}

function setAllCols(on) {
  const next = {}
  st.cols.forEach(c => { next[c.name] = !!on })
  st.colOn = next
}

/* ---------- 已保存 Profile ---------- */
async function loadProfiles() {
  if (st.profilesLoading) return
  st.profilesLoading = true
  try {
    const j = await listProfiles(PROFILE_KIND)
    if (!alive) return
    if (!j || j.ok !== true) {
      st.profiles = []
      st.profilesErr = '加载 Profile 失败：' + rawErr(j, '请求失败')
      return
    }
    const arr = Array.isArray(j.profiles) ? j.profiles : []
    st.profiles = arr.filter(isAnalysisProfile)
    if (st.selectedProfile && !st.profiles.some(x => txt(x.name) === st.selectedProfile)) {
      st.selectedProfile = ''
    }
  } catch (e) {
    if (!alive) return
    st.profiles = []
    st.profilesErr = '加载 Profile 失败：' + fmtErr(e)
  } finally {
    st.profilesLoading = false
  }
}

function buildProfileSpec() {
  const conn = findConn(st.connId)
  if (!conn) throw new Error('未选择有效连接')
  if (!st.table) throw new Error('请先选择表')
  const cols = selectedCols.value
  if (!cols.length) throw new Error('请至少选择一列')
  const sampleVal = parseNonNegInt(st.sample)
  if (sampleVal === null) throw new Error('sample_limit 必须是非负整数')
  const topVal = parseNonNegInt(st.topN)
  if (topVal === null || topVal > 1000) throw new Error('top_n 必须是 0..1000 的整数')
  return {
    _uv_kind: PROFILE_TAG,
    connection_name: txt(conn.name),
    connection_id: txt(conn.id),
    schema: st.schema,
    table: st.table,
    columns: cols,
    where: String(st.where == null ? '' : st.where).trim(),
    sample_limit: sampleVal,
    top_n: topVal
  }
}

async function onSaveProfile() {
  if (st.profilesBusy) return
  const name = String(st.profileName || '').trim()
  st.profilesErr = ''
  st.profileMsg = ''
  if (!name) {
    st.profilesErr = '请输入 Profile 名称'
    toast('请输入 Profile 名称', 'i-x')
    return
  }
  let spec
  try {
    spec = buildProfileSpec()
  } catch (e) {
    st.profilesErr = fmtErr(e)
    toast(fmtErr(e), 'i-x')
    return
  }
  const exists = st.profiles.some(x => txt(x.name) === name)
  if (exists) {
    const yes = await showConfirm({
      action: '覆盖表剖析 Profile',
      title: '确认覆盖已保存的 Profile？',
      target: name,
      message: '已存在同名表剖析 Profile，继续保存将覆盖其内容，不可撤销。',
      okText: '确认覆盖',
      danger: true
    })
    if (!yes) return
  }
  st.profilesBusy = true
  try {
    const j = await saveProfile(PROFILE_KIND, name, spec)
    if (!alive) return
    if (!j || j.ok !== true) {
      const msg = rawErr(j, '保存 Profile 失败')
      st.profilesErr = msg
      toast('保存 Profile 失败：' + msg.slice(0, 120), 'i-x')
      return
    }
    st.selectedProfile = txt(j.name || name)
    st.profileName = ''
    st.profileMsg = '已保存 Profile：' + st.selectedProfile
    toast('已保存 Profile：' + st.selectedProfile, 'i-check')
    await loadProfiles()
  } catch (e) {
    if (!alive) return
    const msg = fmtErr(e)
    st.profilesErr = msg
    toast('保存 Profile 失败：' + msg.slice(0, 120), 'i-x')
  } finally {
    st.profilesBusy = false
  }
}

async function onLoadProfile(item) {
  const name = txt(item && item.name)
  if (!name) {
    st.profilesErr = '请选择要载入的 Profile'
    return
  }
  const spec = profileSpecOf(item)
  if (!spec || !isAnalysisProfile(item)) {
    st.profilesErr = 'Profile 内容格式无效'
    return
  }
  st.profilesErr = ''
  st.profileMsg = ''
  st.selectedProfile = name
  if (spec.sample_limit != null) st.sample = txt(spec.sample_limit)
  if (spec.top_n != null) st.topN = txt(spec.top_n)
  st.where = txt(spec.where)
  const cols = Array.isArray(spec.columns) ? spec.columns.map(txt).filter(Boolean) : []
  const want = {
    schema: txt(spec.schema),
    table: txt(spec.table),
    columns: cols
  }
  const wantedConn = txt(spec.connection_name || spec.connection_id)
  let conn = findConn(wantedConn) ||
    conns.value.find(c => txt(c.name) === wantedConn) ||
    findConn(txt(spec.connection_id)) || null
  if (!conn) {
    st.profilesErr = '未找到连接：' + wantedConn
    return
  }
  st.pending = want
  clearResult()
  if (conn.id !== st.connId) {
    st.connId = conn.id
    loadSchemas()
  } else if (want.schema && want.schema !== st.schema) {
    if (st.schemas.indexOf(want.schema) >= 0) {
      st.schema = want.schema
      loadTables()
    } else {
      st.profilesErr = 'Profile 中的 Schema ' + want.schema + ' 不存在'
      st.pending = null
      return
    }
  } else if (want.table && want.table !== st.table) {
    if (st.tables.indexOf(want.table) >= 0) {
      st.table = want.table
      loadColumns()
    } else {
      st.profilesErr = 'Profile 中的表 ' + want.table + ' 不存在'
      st.pending = null
      return
    }
  } else {
    if (st.cols.length) {
      const on = {}
      st.cols.forEach(c => { on[c.name] = cols.length ? cols.indexOf(c.name) >= 0 : true })
      st.colOn = on
      st.pending = null
    } else {
      loadColumns()
    }
  }
  toast('已载入 Profile：' + name, 'i-check')
}

async function onDeleteProfile(item) {
  const name = txt(item && item.name)
  if (!name) {
    st.profilesErr = '请选择要删除的 Profile'
    return
  }
  const yes = await showConfirm({
    action: '删除表剖析 Profile',
    title: '确认删除 Profile？',
    target: name,
    message: '将删除已保存的表剖析 Profile：' + name + '，不可撤销。',
    okText: '确认删除',
    danger: true
  })
  if (!yes) return
  st.profilesErr = ''
  st.profileMsg = ''
  try {
    const j = await deleteProfile(PROFILE_KIND, name)
    if (!alive) return
    if (!j || j.ok !== true) {
      const msg = rawErr(j, '删除 Profile 失败')
      st.profilesErr = msg
      toast('删除 Profile 失败：' + msg.slice(0, 120), 'i-x')
      return
    }
    toast('已删除 Profile：' + name, 'i-check')
    if (st.selectedProfile === name) st.selectedProfile = ''
    await loadProfiles()
  } catch (e) {
    if (!alive) return
    const msg = fmtErr(e)
    st.profilesErr = msg
    toast('删除 Profile 失败：' + msg.slice(0, 120), 'i-x')
  }
}

/* ---------- 启动 ---------- */
watch(() => conns.value.map(c => c.id).join('|'), () => {
  if (!alive) return
  if (!st.connId && conns.value.length) {
    const c = pickConn()
    if (c) {
      st.connId = c.id
      loadSchemas()
    }
  }
})

onMounted(() => {
  alive = true
  if (st.connId) loadSchemas()
  else if (conns.value.length) {
    const c = pickConn()
    if (c) {
      st.connId = c.id
      loadSchemas()
    }
  }
  loadProfiles()
})

onBeforeUnmount(() => {
  alive = false
  st.schemaSeq++
  st.tableSeq++
  st.colSeq++
  st.runSeq++
})
</script>

<template>
  <div class="pane active" :data-tab="tab && tab.id">
    <div class="pane-body">
      <div v-if="!conns.length" class="muted">没有可用的 SQL 连接</div>
      <template v-else>
        <div class="muted" style="font-size:12px;margin-bottom:8px">真实 POST /api/profile/table · 仅 SQL 连接（Redis / MongoDB 不支持数据剖析）</div>

        <div class="split2">
          <div class="card">
            <div class="card-h">
              <svg class="ic" aria-hidden="true"><use href="#i-db"/></svg>连接与表
              <span class="spacer"></span>
              <span class="muted">GET /api/meta/*</span>
            </div>
            <div class="card-b" style="display:flex;flex-direction:column;gap:8px">
              <label class="field">连接
                <select id="pfConn" class="inp" :value="st.connId" @change="onConnChange">
                  <option v-for="c in conns" :key="c.id" :value="c.id">{{ c.name }} · {{ c.db }}</option>
                </select>
              </label>
              <label class="field">数据库 / 模式
                <select id="pfSchema" class="inp" :value="st.schema" @change="onSchemaChange">
                  <option v-if="!st.schemas.length" value="">{{ schemaPlaceholder }}</option>
                  <option v-for="s in st.schemas" :key="s" :value="s">{{ s }}</option>
                </select>
              </label>
              <label class="field">表
                <select id="pfTable" class="inp" :value="st.table" @change="onTableChange">
                  <option v-if="!st.tables.length" value="">{{ tablePlaceholder }}</option>
                  <option v-for="t in st.tables" :key="t" :value="t">{{ t }}</option>
                </select>
              </label>
              <div id="pfMetaErr" class="mono" style="color:var(--danger);font-size:12px;white-space:pre-wrap">{{ st.metaErr }}</div>
              <div style="display:flex;align-items:center;gap:8px;flex-wrap:wrap">
                <span class="muted" style="font-size:12px">字段（多选）</span>
                <button type="button" class="btn ghost" id="pfColAll" style="padding:0 8px;height:24px" @click="setAllCols(true)">全选</button>
                <button type="button" class="btn ghost" id="pfColNone" style="padding:0 8px;height:24px" @click="setAllCols(false)">全不选</button>
              </div>
              <div id="pfCols">
                <div v-if="st.colsState === 'loading'" class="muted" style="font-size:12px">加载字段中…</div>
                <div v-else-if="st.colsState === 'error'" class="muted" style="font-size:12px">字段加载失败</div>
                <div v-else-if="!st.cols.length" class="muted" style="font-size:12px">{{ st.table ? '暂无字段' : '请选择表' }}</div>
                <template v-else>
                  <label
                    v-for="c in st.cols"
                    :key="c.name"
                    class="pf-col"
                    :data-col="c.name"
                    style="display:flex;align-items:center;gap:8px;padding:4px 0;border-bottom:1px solid var(--border-soft);cursor:pointer">
                    <input type="checkbox" class="pf-col-cb" :checked="!!st.colOn[c.name]" @change="st.colOn[c.name] = $event.target.checked">
                    <span class="mono" style="flex:1;min-width:0">{{ c.name }}<span v-if="colMetaText(c)" class="muted" style="font-size:11px"> {{ colMetaText(c) }}</span></span>
                  </label>
                </template>
              </div>
            </div>
          </div>

          <div class="card">
            <div class="card-h">
              <svg class="ic" aria-hidden="true"><use href="#i-flask"/></svg>剖析参数
              <span class="spacer"></span>
              <span class="muted">POST /api/profile/table</span>
            </div>
            <div class="card-b" style="display:flex;flex-direction:column;gap:8px">
              <label class="field">sample_limit（0 = 不采样）
                <input id="pfSample" class="inp" type="number" min="0" step="1" v-model="st.sample">
              </label>
              <label class="field">top_n（0..1000，0 = 不返回 Top）
                <input id="pfTopN" class="inp" type="number" min="0" max="1000" step="1" v-model="st.topN">
              </label>
              <label class="field">where（可选过滤）
                <input id="pfWhere" class="inp" placeholder="status = 'active'" v-model="st.where">
              </label>
              <div class="preview-actions">
                <button type="button" class="btn ghost" id="pfReset" @click="resetParams">
                  <svg class="ic" aria-hidden="true"><use href="#i-refresh"/></svg>重置参数
                </button>
                <button type="button" class="btn run" id="pfRun" :disabled="st.run.state === 'loading'" @click="runProfile">
                  <span v-if="st.run.state === 'loading'" class="spin"></span>
                  <svg v-else class="ic" aria-hidden="true"><use href="#i-play"/></svg>
                  {{ st.run.state === 'loading' ? '剖析中…' : '开始剖析' }}
                </button>
              </div>
            </div>
          </div>
        </div>

        <div class="card" style="margin-top:12px">
          <div class="card-h">
            <svg class="ic" aria-hidden="true"><use href="#i-tb"/></svg>剖析结果
          </div>
          <div class="card-b">
            <div id="pfOut">
              <div v-if="st.run.state === 'idle'" class="muted">选择连接/库/表与字段后点击「开始剖析」</div>
              <div v-else-if="st.run.state === 'loading'" class="muted" style="font-size:12px">正在剖析…</div>
              <div v-else-if="st.run.state === 'error'" class="mono" style="color:var(--danger);font-size:12px;white-space:pre-wrap;line-height:1.6">{{ st.run.prefix + st.run.errorMsg }}</div>
              <template v-else-if="st.run.result">
                <div class="muted" style="font-size:12px;margin-bottom:8px">
                  {{ st.run.result.schema }}.{{ st.run.result.table }}
                  · 扫描 {{ st.run.result.rows }} 行
                  · {{ st.run.result.colCount }} 列
                  · 后端用时 {{ st.run.result.elapsed }} ms
                  · 前端总耗时 {{ st.run.frontMs }} ms
                  · 最后剖析 {{ st.run.timeText }}
                </div>
                <div class="kpis">
                  <div class="kpi"><div class="v">{{ st.run.result.rows }}</div><div class="l">行数</div></div>
                  <div class="kpi"><div class="v">{{ st.run.result.colCount }}</div><div class="l">列数</div></div>
                  <div class="kpi" :class="{ warn: st.run.result.nullCols > 0 }">
                    <div class="v">{{ st.run.result.nullCols }}</div><div class="l">含 NULL 列数</div>
                  </div>
                  <div class="kpi" :class="{ warn: st.run.result.lowCard > 0 }">
                    <div class="v">{{ st.run.result.lowCard }}</div><div class="l">低基数列数（distinct≤10）</div>
                  </div>
                </div>
                <div style="overflow-x:auto">
                  <table class="mini" style="margin-top:10px">
                    <thead>
                      <tr>
                        <th>列</th><th>类型</th><th>non_null</th><th>nulls</th><th>empty</th>
                        <th>distinct</th><th>unique</th><th>min</th><th>max</th><th>Top 值</th>
                      </tr>
                    </thead>
                    <tbody>
                      <template v-for="c in st.run.result.columns" :key="c.name">
                        <tr>
                          <td class="mono">{{ c.name }}</td>
                          <td class="mono dim">{{ c.data_type }}</td>
                          <td class="mono">{{ c.non_null }}</td>
                          <td v-if="Number(c.nulls) > 0"><span style="color:var(--warn)">{{ c.nulls }}</span></td>
                          <td v-else class="mono">{{ c.nulls }}</td>
                          <td class="mono">{{ c.empty }}</td>
                          <td class="mono">{{ c.distinct }}</td>
                          <td class="mono">{{ c.unique }}</td>
                          <td class="mono">{{ c.min == null ? '—' : c.min }}</td>
                          <td class="mono">{{ c.max == null ? '—' : c.max }}</td>
                          <td class="mono" style="white-space:normal">{{ c.top }}</td>
                        </tr>
                        <tr v-if="c.error">
                          <td colspan="10" class="mono" style="color:var(--danger);font-size:12px;white-space:pre-wrap">{{ c.error }}</td>
                        </tr>
                      </template>
                    </tbody>
                  </table>
                </div>
                <div class="muted" style="font-size:12px;margin-top:8px">empty 仅文本列统计；某列不支持 MIN/MAX 时该列单独退化并附 error（Redis/Mongo 返回 unsupported）</div>
              </template>
            </div>
          </div>
        </div>

        <div class="card" style="margin-top:12px">
          <div class="card-h">
            <svg class="ic" aria-hidden="true"><use href="#i-copy"/></svg>已保存 Profile
            <span class="muted">GET/POST /api/profiles · POST /api/profiles/delete</span>
            <span class="spacer"></span>
            <span class="muted">{{ st.profilesLoading ? '加载中…' : ('共 ' + st.profiles.length + ' 个') }}</span>
          </div>
          <div class="card-b">
            <div id="pfProfErr" class="mono" style="color:var(--danger);font-size:12px;white-space:pre-wrap;margin-bottom:8px">{{ st.profilesErr }}</div>
            <div style="display:flex;gap:10px;flex-wrap:wrap;align-items:flex-end;margin-bottom:10px">
              <label class="field">Profile 名称
                <input id="pfProfName" class="inp" v-model="st.profileName" placeholder="如 profile_users_overview" autocomplete="off" style="width:200px">
              </label>
              <button type="button" class="btn ghost" id="pfProfSave" :disabled="st.profilesBusy" @click="onSaveProfile">
                <span v-if="st.profilesBusy" class="spin"></span>
                <svg v-else class="ic" aria-hidden="true"><use href="#i-copy"/></svg>
                {{ st.profilesBusy ? '保存中…' : '保存当前配置…' }}
              </button>
              <span class="muted" style="font-size:11.5px">{{ st.profileMsg }}</span>
            </div>
            <div style="overflow-x:auto">
              <table class="mini">
                <thead><tr><th>名称</th><th>库 / 表</th><th>列数</th><th>更新时间</th><th></th></tr></thead>
                <tbody>
                  <tr v-if="st.profilesLoading && !st.profiles.length"><td colspan="5" class="muted">加载中…</td></tr>
                  <tr v-else-if="!st.profiles.length"><td colspan="5" class="muted">暂无已保存的 Profile；配置好连接/表/列与参数后点击「保存当前配置…」。</td></tr>
                  <tr v-for="p in st.profiles" :key="p.name" :data-name="p.name">
                    <td class="mono">{{ p.name }}</td>
                    <td class="mono dim">{{ (profileSpecOf(p) && profileSpecOf(p).schema) || '' }}.{{ (profileSpecOf(p) && profileSpecOf(p).table) || '' }}</td>
                    <td class="mono">{{ profileSpecOf(p) && Array.isArray(profileSpecOf(p).columns) ? profileSpecOf(p).columns.length : 0 }}</td>
                    <td class="mono" style="font-size:11px">{{ fmtTime(p.updated_at_ms) }}</td>
                    <td class="right" style="white-space:nowrap">
                      <button type="button" class="btn ghost" :data-name="p.name" @click="onLoadProfile(p)">加载</button>
                      <button type="button" class="btn ghost" :data-name="p.name" @click="onDeleteProfile(p)">删除</button>
                    </td>
                  </tr>
                </tbody>
              </table>
            </div>
          </div>
        </div>
      </template>
    </div>

    <div v-if="confirmState.open" class="modal-backdrop" id="pfConfirmModal" style="z-index:260" @click.self="closeConfirm(false)">
      <div class="modal" style="width:450px" role="alertdialog" aria-modal="true" :aria-label="confirmState.title">
        <div class="modal-h">
          <span class="cf-ico" :class="confirmState.danger ? 'danger' : 'warn'">
            <svg class="ic" aria-hidden="true"><use :href="confirmState.danger ? '#i-tr' : '#i-plan'"/></svg>
          </span>
          <span>{{ confirmState.title }}</span>
          <span class="spacer"></span>
          <button type="button" class="icon-btn" id="cfX" title="关闭" @click="closeConfirm(false)">
            <svg class="ic" aria-hidden="true"><use href="#i-x"/></svg>
          </button>
        </div>
        <div class="modal-b">
          <div v-if="confirmState.target" class="cf-target">{{ confirmState.target }}</div>
          <div class="cf-msg">{{ confirmState.message }}</div>
          <div v-if="confirmState.detail" class="cf-detail mono">{{ confirmState.detail }}</div>
          <label class="cf-ack">
            <input type="checkbox" id="cfAck" ref="confirmAckEl" v-model="confirmState.ack">
            我已确认要对以上对象执行「{{ confirmState.action }}」，并了解其影响
          </label>
        </div>
        <div class="modal-f">
          <button type="button" class="btn ghost" id="cfCancel" @click="closeConfirm(false)">取消</button>
          <span class="spacer"></span>
          <button type="button" class="btn danger" id="cfOk" :disabled="!confirmState.ack" @click="closeConfirm(true)">
            <svg class="ic" aria-hidden="true"><use href="#i-check"/></svg><span>{{ confirmState.okText }}</span>
          </button>
        </div>
      </div>
    </div>
  </div>
</template>
