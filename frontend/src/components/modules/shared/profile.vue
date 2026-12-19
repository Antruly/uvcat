<script setup>
import { ref, reactive, computed, watch, nextTick, onMounted, onBeforeUnmount } from 'vue'
import { S, ensureOpen, toast } from '../../../store'
import {
  txt, fmtErr, rawErr, errPrefix,
  getSchemas, getTables, getColumns, profileTable,
  listProfiles, saveProfile, deleteProfile
} from './profile/profileApi'
import {
  PROFILE_KIND, PROFILE_TAG,
  isSqlConn, hhmmss, fmtTime, parseNonNegInt, colMetaText,
  shapeProfileResult, profileSpecOf, isAnalysisProfile
} from './profile/profileHelpers'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

let alive = true

/* 真实接口证据标记（无 mock，仅记录最近一次调用结果供探针核对） */
function mark(name, info) {
  try {
    window[name] = Object.assign({ at: Date.now() }, info || {})
  } catch (e) {}
}

function errStatus(e) {
  return e && e.__status ? e.__status : 0
}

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
  sample: '10000',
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
  otherProfileNames: [],
  profileSeq: 0,
  profilesLoading: false,
  profilesBusy: false,
  profileRowBusy: '',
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

const runBlockedReason = computed(() => {
  if (st.run.state === 'loading') return '正在剖析…'
  if (!st.connId) return '未选择连接'
  if (st.schemaStatus === 'loading') return '库列表加载中…'
  if (st.tableStatus === 'loading') return '表列表加载中…'
  if (st.colsState === 'loading') return '字段加载中…'
  if (!st.table) return '请先选择表'
  if (!selectedCols.value.length) return '请至少选择一列'
  return ''
})
const runDisabled = computed(() => !!runBlockedReason.value)
const runTitle = computed(() => runBlockedReason.value || 'POST /api/profile/table')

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
    if (!def) {
      try {
        if (S.treeCurDb && S.treeCurDb.connId === conn.id && st.schemas.indexOf(S.treeCurDb.name) >= 0) {
          def = S.treeCurDb.name
        }
      } catch (e) {}
    }
    if (!def && conn.dbname && st.schemas.indexOf(conn.dbname) >= 0) def = conn.dbname
    if (!def && st.schemas.length) def = st.schemas[0]
    st.schema = def
    st.schemaStatus = st.schemas.length ? 'ready' : 'empty'
    mark('__uvLastProfileSchemas', {
      ok: true, connection_id: cid, connection: conn.name,
      count: st.schemas.length, schema: st.schema
    })
    if (st.schema) loadTables()
    else st.tableStatus = 'empty'
  } catch (e) {
    if (!alive || seq !== st.schemaSeq) return
    st.schemas = []
    st.schema = ''
    st.schemaStatus = 'error'
    const msg = fmtErr(e)
    setMetaErr(msg)
    mark('__uvLastProfileSchemas', {
      ok: false, connection_id: st.connId, error: msg, status: errStatus(e)
    })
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
    mark('__uvLastProfileTables', {
      ok: true, connection_id: cid, schema: st.schema,
      count: arr.length, table: pick
    })
    if (pick) loadColumns()
  } catch (e) {
    if (!alive || seq !== st.tableSeq) return
    st.tables = []
    st.table = ''
    st.tableStatus = 'error'
    const msg = fmtErr(e)
    setMetaErr(msg)
    mark('__uvLastProfileTables', {
      ok: false, connection_id: st.connId, schema: st.schema,
      error: msg, status: errStatus(e)
    })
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
      cols.forEach(c => { on[c.name] = want.length ? want.indexOf(c.name) >= 0 : true })
    }
    st.colOn = on
    st.colsState = 'ready'
    mark('__uvLastProfileColumns', {
      ok: true, connection_id: cid, schema: st.schema, table: st.table,
      count: cols.length, selected: cols.filter(c => on[c.name]).length
    })
    if (st.pending) st.pending = null
  } catch (e) {
    if (!alive || seq !== st.colSeq) return
    st.cols = []
    st.colOn = {}
    st.colsState = 'error'
    const msg = fmtErr(e)
    setMetaErr(msg)
    mark('__uvLastProfileColumns', {
      ok: false, connection_id: st.connId, schema: st.schema, table: st.table,
      error: msg, status: errStatus(e)
    })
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
      const code = txt(j.code)
      const prefix = errPrefix(code)
      const msg = rawErr(j, '剖析失败')
      renderError(prefix, msg)
      mark('__uvLastProfileRun', {
        ok: false, code: code, schema: schema, table: table,
        columns: selected, where: whereTxt, sample_limit: sampleVal, top_n: topVal,
        error: msg, status: j.__status || 0
      })
      toast(prefix + msg, 'i-x')
      return
    }
    st.run.result = shapeProfileResult(j)
    st.run.frontMs = frontMs
    st.run.timeText = hhmmss(new Date())
    st.run.state = 'ok'
    mark('__uvLastProfileRun', {
      ok: true, schema: st.run.result.schema, table: st.run.result.table,
      rows: st.run.result.rows, columns: selected,
      col_count: st.run.result.colCount, elapsed_ms: j.elapsed_ms,
      front_ms: frontMs, where: whereTxt, sample_limit: sampleVal, top_n: topVal,
      status: j.__status || 0
    })
  } catch (e) {
    if (!alive || seq !== st.runSeq) return
    const msg = fmtErr(e)
    renderError('', msg)
    mark('__uvLastProfileRun', {
      ok: false, schema: schema, table: table, columns: selected,
      where: whereTxt, sample_limit: sampleVal, top_n: topVal,
      error: msg, status: errStatus(e)
    })
    toast(msg, 'i-x')
  }
}

function resetParams() {
  st.sample = '10000'
  st.topN = '5'
  st.where = ''
  clearResult()
}

/* ---------- 事件 ---------- */
function onConnChange(ev) {
  st.connId = ev && ev.target ? ev.target.value : ''
  st.pending = null
  st.profilesErr = ''
  st.profileMsg = ''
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
  const seq = ++st.profileSeq
  st.profilesLoading = true
  try {
    const j = await listProfiles(PROFILE_KIND)
    if (!alive || seq !== st.profileSeq) return
    if (!j || j.ok !== true) {
      st.profiles = []
      st.otherProfileNames = []
      st.profilesErr = '加载 Profile 失败：' + rawErr(j, '请求失败')
      mark('__uvLastProfileProfiles', {
        ok: false, error: rawErr(j, '请求失败'), status: j && j.__status ? j.__status : 0
      })
      return
    }
    const arr = Array.isArray(j.profiles) ? j.profiles : []
    st.otherProfileNames = arr.filter(x => !isAnalysisProfile(x))
      .map(x => txt(x && x.name)).filter(Boolean)
    st.profiles = arr.filter(isAnalysisProfile)
    st.profilesErr = ''
    if (st.selectedProfile && !st.profiles.some(x => txt(x.name) === st.selectedProfile)) {
      st.selectedProfile = ''
    }
    mark('__uvLastProfileProfiles', {
      ok: true, count: st.profiles.length, total: arr.length,
      names: st.profiles.map(x => txt(x.name)),
      status: j.__status || 0
    })
  } catch (e) {
    if (!alive || seq !== st.profileSeq) return
    st.profiles = []
    st.otherProfileNames = []
    st.profilesErr = '加载 Profile 失败：' + fmtErr(e)
    mark('__uvLastProfileProfiles', {
      ok: false, error: fmtErr(e), status: errStatus(e)
    })
  } finally {
    if (alive && seq === st.profileSeq) st.profilesLoading = false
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
  if (st.otherProfileNames.indexOf(name) >= 0) {
    const msg = '名称已被非表剖析 Profile 占用：' + name
    st.profilesErr = msg
    toast(msg, 'i-x')
    mark('__uvLastProfileSave', { ok: false, name: name, error: msg })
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
      mark('__uvLastProfileSave', {
        ok: false, kind: PROFILE_KIND, name: name, error: msg,
        status: j && j.__status ? j.__status : 0
      })
      toast('保存 Profile 失败：' + msg.slice(0, 120), 'i-x')
      return
    }
    st.selectedProfile = txt(j.name || name)
    st.profileName = ''
    st.profileMsg = '已保存 Profile：' + st.selectedProfile
    mark('__uvLastProfileSave', {
      ok: true, kind: txt(j.kind || PROFILE_KIND), name: st.selectedProfile,
      schema: spec.schema, table: spec.table, columns: spec.columns.length,
      status: j.__status || 0
    })
    toast('已保存 Profile：' + st.selectedProfile, 'i-check')
    await loadProfiles()
  } catch (e) {
    if (!alive) return
    const msg = fmtErr(e)
    st.profilesErr = msg
    mark('__uvLastProfileSave', {
      ok: false, kind: PROFILE_KIND, name: name, error: msg, status: errStatus(e)
    })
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
    mark('__uvLastProfileLoad', { ok: false, name: name, error: st.profilesErr })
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
    mark('__uvLastProfileLoad', { ok: false, name: name, error: st.profilesErr })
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
      mark('__uvLastProfileLoad', { ok: false, name: name, error: st.profilesErr })
      return
    }
  } else if (want.table && want.table !== st.table) {
    if (st.tables.indexOf(want.table) >= 0) {
      st.table = want.table
      loadColumns()
    } else {
      st.profilesErr = 'Profile 中的表 ' + want.table + ' 不存在'
      st.pending = null
      mark('__uvLastProfileLoad', { ok: false, name: name, error: st.profilesErr })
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
  mark('__uvLastProfileLoad', {
    ok: true, name: name, connection: conn.name, schema: want.schema,
    table: want.table, columns: cols
  })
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
  st.profileRowBusy = name
  try {
    const j = await deleteProfile(PROFILE_KIND, name)
    if (!alive) return
    if (!j || j.ok !== true) {
      const msg = rawErr(j, '删除 Profile 失败')
      st.profilesErr = msg
      mark('__uvLastProfileDelete', {
        ok: false, name: name, error: msg,
        status: j && j.__status ? j.__status : 0
      })
      toast('删除 Profile 失败：' + msg.slice(0, 120), 'i-x')
      return
    }
    const removed = j.removed !== false
    mark('__uvLastProfileDelete', {
      ok: true, kind: txt(j.kind || PROFILE_KIND), name: txt(j.name || name),
      removed: removed, status: j.__status || 0
    })
    toast('已删除 Profile：' + name, 'i-check')
    if (st.selectedProfile === name) st.selectedProfile = ''
    await loadProfiles()
  } catch (e) {
    if (!alive) return
    const msg = fmtErr(e)
    st.profilesErr = msg
    mark('__uvLastProfileDelete', {
      ok: false, name: name, error: msg, status: errStatus(e)
    })
    toast('删除 Profile 失败：' + msg.slice(0, 120), 'i-x')
  } finally {
    if (alive) st.profileRowBusy = ''
  }
}

/* ---------- 启动 ---------- */
watch(() => conns.value.map(c => c.id).join('|'), () => {
  if (!alive) return
  if (st.connId && !findConn(st.connId)) {
    const c = pickConn()
    st.connId = c ? c.id : ''
    if (c) loadSchemas()
    else {
      resetViewState()
      st.schemaStatus = 'noconn'
    }
  } else if (!st.connId && conns.value.length) {
    const c = pickConn()
    if (c) {
      st.connId = c.id
      loadSchemas()
    }
  }
})

function onKeydown(e) {
  if (e && e.key === 'Escape' && confirmState.open) {
    e.preventDefault()
    closeConfirm(false)
  }
}

onMounted(() => {
  alive = true
  window.addEventListener('keydown', onKeydown)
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
  st.profileSeq++
  window.removeEventListener('keydown', onKeydown)
})

function specOf(p) {
  return profileSpecOf(p) || {}
}

function specSchemaTable(p) {
  const sp = specOf(p)
  const sc = txt(sp.schema)
  const tb = txt(sp.table)
  if (!sc && !tb) return '—'
  return (sc ? sc + '.' : '') + (tb || '—')
}

function specColCount(p) {
  const sp = specOf(p)
  return Array.isArray(sp.columns) ? sp.columns.length : 0
}

</script>

<template>
  <div class="pane active pf-wrap" :data-tab="tab && tab.id">
    <div class="pane-body">
      <div v-if="!conns.length" class="empty" style="flex:none;padding:28px 12px">
        <svg class="ic" aria-hidden="true"><use href="#i-db"/></svg>
        <b>没有可用的 SQL 连接</b>
        <span>数据剖析仅支持 MySQL / MariaDB / PostgreSQL / SQLite / SQL Server / Oracle</span>
      </div>
      <template v-else>
        <div class="muted" style="font-size:12px">真实 POST /api/profile/table · 仅 SQL 连接（Redis / MongoDB 不支持数据剖析）</div>

        <div class="split2 pf-split">
          <div class="card pf-card">
            <div class="card-h">
              <svg class="ic" aria-hidden="true"><use href="#i-db"/></svg>连接与表
              <span class="muted">GET /api/meta/*</span>
              <span class="spacer"></span>
              <span class="muted pf-cur">{{ st.schema && st.table ? st.schema + ' · ' + st.table : (st.schema || '未选择表') }}</span>
            </div>
            <div class="card-b" style="display:flex;flex-direction:column;gap:8px">
              <label class="field">连接
                <select id="pfConn" class="inp" :value="st.connId" @change="onConnChange">
                  <option v-for="c in conns" :key="c.id" :value="c.id">{{ c.name }} · {{ c.db }}</option>
                </select>
              </label>
              <label class="field">数据库 / 模式
                <select id="pfSchema" class="inp" :value="st.schema" :disabled="st.schemaStatus === 'loading'" @change="onSchemaChange">
                  <option v-if="!st.schemas.length" value="">{{ schemaPlaceholder }}</option>
                  <option v-for="s in st.schemas" :key="s" :value="s">{{ s }}</option>
                </select>
              </label>
              <label class="field">表
                <select id="pfTable" class="inp" :value="st.table" :disabled="st.tableStatus === 'loading' || !st.schema" @change="onTableChange">
                  <option v-if="!st.tables.length" value="">{{ tablePlaceholder }}</option>
                  <option v-for="t in st.tables" :key="t" :value="t">{{ t }}</option>
                </select>
              </label>
              <div id="pfMetaErr" v-show="!!st.metaErr" class="mono pf-err">{{ st.metaErr }}</div>
              <div style="display:flex;align-items:center;gap:8px;flex-wrap:wrap">
                <span class="muted" style="font-size:12px">字段（多选<span v-if="st.cols.length"> · 已选 {{ selectedCols.length }}/{{ st.cols.length }}</span>）</span>
                <button type="button" class="btn ghost" id="pfColAll" style="padding:0 8px;height:24px" :disabled="!st.cols.length || st.colsState === 'loading'" @click="setAllCols(true)">全选</button>
                <button type="button" class="btn ghost" id="pfColNone" style="padding:0 8px;height:24px" :disabled="!st.cols.length || st.colsState === 'loading'" @click="setAllCols(false)">全不选</button>
              </div>
              <div id="pfCols" class="pf-cols">
                <div v-if="st.colsState === 'loading'" class="muted pf-loading" style="font-size:12px"><span class="spin"></span> 加载字段中…</div>
                <div v-else-if="st.colsState === 'error'" class="mono pf-err">字段加载失败</div>
                <div v-else-if="!st.cols.length" class="muted" style="font-size:12px">{{ st.table ? '暂无字段' : '请选择表' }}</div>
                <template v-else>
                  <label
                    v-for="c in st.cols"
                    :key="c.name"
                    class="pf-col"
                    :data-col="c.name">
                    <input type="checkbox" class="pf-col-cb" :checked="!!st.colOn[c.name]" @change="st.colOn[c.name] = $event.target.checked">
                    <span class="mono pf-col-name">{{ c.name }}<span v-if="colMetaText(c)" class="muted pf-col-meta"> {{ colMetaText(c) }}</span></span>
                  </label>
                </template>
              </div>
            </div>
          </div>

          <div class="card pf-card">
            <div class="card-h">
              <svg class="ic" aria-hidden="true"><use href="#i-flask"/></svg>剖析参数
              <span class="spacer"></span>
              <span class="muted">POST /api/profile/table</span>
            </div>
            <div class="card-b">
              <div class="pf-params">
                <label class="field pf-f-sample" title="0 = 不限制（扫描全表）">sample_limit
                  <input id="pfSample" class="inp" type="number" min="0" step="1" v-model="st.sample">
                </label>
                <label class="field pf-f-top" title="范围 0..1000；0 = 不返回 Top">top_n
                  <input id="pfTopN" class="inp" type="number" min="0" max="1000" step="1" v-model="st.topN">
                </label>
                <label class="field pf-f-where">where
                  <input id="pfWhere" class="inp" placeholder="可选过滤" v-model="st.where">
                </label>
                <div class="pf-params-actions">
                  <button type="button" class="btn ghost" id="pfReset" title="恢复 sample_limit=10000、top_n=5，清空 where 与结果" @click="resetParams">
                    <svg class="ic" aria-hidden="true"><use href="#i-refresh"/></svg>重置参数
                  </button>
                  <button type="button" class="btn run" id="pfRun" :disabled="runDisabled" :title="runTitle" @click="runProfile">
                    <span v-if="st.run.state === 'loading'" class="spin"></span>
                    <svg v-else class="ic" aria-hidden="true"><use href="#i-play"/></svg>
                    {{ st.run.state === 'loading' ? '剖析中…' : '开始剖析' }}
                  </button>
                </div>
              </div>
              <div class="muted pf-hint">sample_limit=0 表示不做采样限制（扫描全表）；top_n 范围 0..1000，0 = 不返回 Top 值。</div>
            </div>
          </div>
        </div>

        <div class="card pf-card" style="margin-top:12px">
          <div class="card-h">
            <svg class="ic" aria-hidden="true"><use href="#i-tb"/></svg>剖析结果
            <span class="spacer"></span>
            <span class="muted pf-cur">{{ st.schema && st.table ? st.schema + ' · ' + st.table : '未选择表' }}</span>
          </div>
          <div class="card-b">
            <div id="pfOut">
              <div v-if="st.run.state === 'idle'" class="muted">选择连接/库/表与字段后点击「开始剖析」</div>
              <div v-else-if="st.run.state === 'loading'" class="muted pf-loading" style="font-size:12px"><span class="spin"></span> 正在剖析…</div>
              <div v-else-if="st.run.state === 'error'" class="mono pf-err">{{ st.run.prefix + st.run.errorMsg }}</div>
              <template v-else-if="st.run.result">
                <div class="muted pf-meta">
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
                  <div class="kpi" :class="{ warn: st.run.result.lowCard > 0 }">
                    <div class="v">{{ st.run.result.lowCard }}</div><div class="l">低基数枚举列</div>
                  </div>
                  <div class="kpi" :class="{ warn: st.run.result.nullCols > 0 }">
                    <div class="v">{{ st.run.result.nullCols }}</div><div class="l">含 NULL</div>
                  </div>
                </div>
                <div class="pf-tablewrap">
                  <table class="mini pf-result-table" style="margin-top:10px">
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
                          <td class="mono pf-topcell">{{ c.top }}</td>
                        </tr>
                        <tr v-if="c.error" class="pf-colerr">
                          <td colspan="10" class="mono pf-err">{{ c.error }}</td>
                        </tr>
                      </template>
                    </tbody>
                  </table>
                </div>
                <div class="muted pf-foot">empty 仅文本列统计；某列不支持 MIN/MAX 时该列单独退化并附 error（Redis/Mongo 返回 unsupported）</div>
              </template>
            </div>
          </div>
        </div>

        <div class="card pf-card" style="margin-top:12px">
          <div class="card-h">
            <svg class="ic" aria-hidden="true"><use href="#i-copy"/></svg>已保存 Profile
            <span class="muted">GET/POST /api/profiles · POST /api/profiles/delete</span>
            <span class="spacer"></span>
            <span class="muted">{{ st.profilesLoading ? '加载中…' : ('共 ' + st.profiles.length + ' 个') }}</span>
          </div>
          <div class="card-b">
            <div id="pfProfErr" v-show="!!st.profilesErr" class="mono pf-err" style="margin-bottom:8px">{{ st.profilesErr }}</div>
            <div class="pf-prof-form">
              <label class="field pf-prof-name">Profile 名称
                <input id="pfProfName" class="inp" v-model="st.profileName" placeholder="如 profile_users_overview" autocomplete="off">
              </label>
              <button type="button" class="btn ghost" id="pfProfSave" :disabled="st.profilesBusy" @click="onSaveProfile">
                <span v-if="st.profilesBusy" class="spin"></span>
                <svg v-else class="ic" aria-hidden="true"><use href="#i-copy"/></svg>
                {{ st.profilesBusy ? '保存中…' : '保存当前配置…' }}
              </button>
              <span class="muted pf-profmsg">{{ st.profileMsg }}</span>
            </div>
            <div class="pf-tablewrap">
              <table class="mini pf-prof-table">
                <thead><tr><th>名称</th><th>库 / 表</th><th>列数</th><th>更新时间</th><th></th></tr></thead>
                <tbody>
                  <tr v-if="st.profilesLoading && !st.profiles.length"><td colspan="5" class="muted">加载中…</td></tr>
                  <tr v-else-if="!st.profiles.length"><td colspan="5" class="muted">{{ st.profilesErr ? '加载失败' : '暂无已保存的 Profile；配置好连接/表/列与参数后点击「保存当前配置…」。' }}</td></tr>
                  <tr v-for="p in st.profiles" :key="p.name" :data-name="p.name">
                    <td class="mono pf-name">{{ p.name }}</td>
                    <td class="mono dim pf-schematbl">{{ specSchemaTable(p) }}</td>
                    <td class="mono">{{ specColCount(p) }}</td>
                    <td class="mono pf-time">{{ fmtTime(p.updated_at_ms) }}</td>
                    <td class="right pf-rowacts">
                      <button type="button" class="btn ghost pf-rowbtn" :data-name="p.name" data-pf-act="load"
                              :disabled="st.profilesBusy || st.profileRowBusy === p.name || st.profilesLoading"
                              @click="onLoadProfile(p)">加载</button>
                      <button type="button" class="btn ghost pf-rowbtn" :data-name="p.name" data-pf-act="delete"
                              :disabled="st.profilesBusy || st.profileRowBusy === p.name"
                              @click="onDeleteProfile(p)">删除</button>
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

<style scoped>
.pf-wrap{min-width:0}
.pf-wrap .card{min-width:0;max-width:100%}
.pf-wrap .split2{min-width:0}
.pf-wrap .split2 > .card{min-width:0}
.pf-cur{min-width:0;overflow-wrap:anywhere}
.pf-err{color:var(--danger);font-size:12px;white-space:pre-wrap;overflow-wrap:anywhere;line-height:1.6}
.pf-loading{display:inline-flex;align-items:center;gap:6px}
.pf-params{display:flex;gap:12px;flex-wrap:wrap;align-items:flex-end}
.pf-params .field{min-width:0}
.pf-f-sample{flex:0 0 110px}
.pf-f-top{flex:0 0 80px}
.pf-f-where{flex:1 1 180px;min-width:150px}
.pf-f-sample .inp,.pf-f-top .inp,.pf-f-where .inp{width:100%;min-width:0}
.pf-params-actions{display:flex;gap:6px;align-items:center;flex-wrap:wrap;margin-left:auto}
.pf-hint{font-size:11.5px;margin-top:10px;line-height:1.55}
.pf-cols{max-height:320px;overflow:auto;border:1px solid var(--border-soft);border-radius:var(--r-sm);padding:0 8px;-webkit-overflow-scrolling:touch}
.pf-col{display:flex;align-items:center;gap:8px;padding:5px 0;border-bottom:1px solid var(--border-soft);cursor:pointer;min-width:0}
.pf-col:last-child{border-bottom:0}
.pf-col-cb{flex:none;margin:0;accent-color:var(--accent)}
.pf-col-name{flex:1;min-width:0;overflow-wrap:anywhere;word-break:break-word}
.pf-col-meta{font-size:11px}
.pf-meta{font-size:12px;margin-bottom:8px;overflow-wrap:anywhere}
.pf-tablewrap{overflow-x:auto;max-width:100%;-webkit-overflow-scrolling:touch}
.pf-result-table th,.pf-result-table td{white-space:nowrap}
.pf-result-table td.pf-topcell{white-space:normal;min-width:150px;overflow-wrap:anywhere}
.pf-result-table tr.pf-colerr td{padding-top:2px;border-bottom:1px solid var(--border-soft)}
.pf-foot{font-size:12px;margin-top:8px;line-height:1.55}
.pf-prof-form{display:flex;gap:10px;flex-wrap:wrap;align-items:flex-end;margin-bottom:10px}
.pf-prof-form .field{min-width:0}
.pf-prof-name{flex:0 1 220px;width:200px;max-width:100%}
.pf-prof-name .inp{width:100%}
.pf-profmsg{font-size:11.5px;min-width:0;overflow-wrap:anywhere}
.pf-prof-table th{white-space:nowrap}
.pf-prof-table td{white-space:nowrap}
.pf-prof-table td.pf-name{white-space:normal;max-width:220px;overflow-wrap:anywhere}
.pf-prof-table td.pf-schematbl{white-space:normal;max-width:220px;overflow-wrap:anywhere}
.pf-rowacts{white-space:nowrap}
.pf-rowbtn{height:24px;padding:0 8px;font-size:11.5px}
.pf-rowbtn + .pf-rowbtn{margin-left:4px}
@media (max-width:900px){
  .pf-wrap .split2{grid-template-columns:1fr}
  .pf-wrap .kpis{grid-template-columns:repeat(2,minmax(0,1fr))}
}
@media (max-width:520px){
  .pf-f-sample,.pf-f-top{flex:1 1 120px}
  .pf-f-where{flex:1 1 100%;min-width:0}
  .pf-params-actions{width:100%;margin-left:0}
  .pf-params-actions .btn{flex:1 1 auto;justify-content:center;min-height:34px}
  .pf-prof-name{flex:1 1 100%;width:100%}
  .pf-prof-form .btn{width:100%;justify-content:center;min-height:36px}
  .pf-cols{max-height:260px}
  .pf-col{padding:7px 0}
  .pf-rowbtn{height:30px;padding:0 10px;font-size:12px}
}
@media (prefers-reduced-motion:reduce){
  .pf-wrap .spin{animation:none}
}
</style>
