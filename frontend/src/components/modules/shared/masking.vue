<script setup>
import { ref, reactive, computed, watch, nextTick, onMounted, onBeforeUnmount } from 'vue'
import { S, ensureOpen, toast } from '../../../store'
import {
  txt, fmtErr, rawErr,
  getSchemas, getTables, getColumns,
  fetchTemplates, fetchTemplate, saveTemplate, activateTemplate, deleteTemplate, scanTemplates,
  maskTable, maskDatabase, maskTransfer,
  fetchPrivacy, savePrivacy, fetchSecurityRoles,
  listProfiles, saveProfile, deleteProfile
} from './masking/maskingApi'
import {
  TYPE_NAME, TECHS, DEFAULT_PARAMS, TEMPLATE_CATEGORIES, RULE_TECHS,
  PROFILE_TAG_PROFILE, PROFILE_TAG_MASK,
  isSqlConn, engineOf, connLabel, defaultSchema, defaultTechFor,
  fmtTime, fmtVal, keywordsToText, parseKeywords,
  buildColumnPayload, syncTemplateTables
} from './masking/maskingHelpers'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

let alive = true

function mark(name, info) {
  try {
    window[name] = Object.assign({ at: Date.now() }, info || {})
  } catch (e) {}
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
const initialConnId = initialConn ? initialConn.id : ''

/* ---------- 页签 ---------- */
const activeTab = ref('table')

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
    confirmState.message = opts.message || '该操作属于敏感数据库操作，执行后可能无法撤销，请确认后继续。'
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

/* ================= 表脱敏 ================= */
const tbl = reactive({
  connId: initialConnId,
  schemas: [],
  schema: '',
  schemaStatus: initialConn ? 'loading' : 'noconn',
  tables: [],
  table: '',
  tableStatus: 'idle',
  cols: [],
  colsState: 'idle',
  seqS: 0,
  seqT: 0,
  seqC: 0,
  seqRun: 0,
  metaErr: '',
  tableErr: '',
  dryRun: true,
  useTx: true,
  coe: false,
  where: '',
  maxRows: '5000',
  sampleLimit: '5',
  busy: false,
  action: '',
  out: null
})

const tblSchemaPlaceholder = computed(() => {
  if (tbl.schemaStatus === 'loading') return '加载中…'
  if (tbl.schemaStatus === 'error') return '—'
  if (tbl.schemaStatus === 'noconn') return '—'
  if (tbl.schemaStatus === 'empty') return '（无数据库）'
  return ''
})

const tblTablePlaceholder = computed(() => {
  if (tbl.tableStatus === 'loading') return '加载中…'
  if (tbl.tableStatus === 'error') return '—'
  if (tbl.tableStatus === 'empty') return '（无表）'
  return '请先选择数据库'
})

function setTblMetaErr(m) { tbl.metaErr = m || '' }
function setTblTableErr(m) { tbl.tableErr = m || '' }

function onTechChange(c, ev) {
  const oldDef = DEFAULT_PARAMS[c.technique] || '{}'
  c.technique = ev && ev.target ? ev.target.value : c.technique
  if (!c.params || c.params === oldDef || c.params === '{}') {
    c.params = DEFAULT_PARAMS[c.technique] || '{}'
  }
}

/* 脱敏 Profile（/api/profiles?kind=mask） */
const prof = reactive({
  items: [],
  loading: false,
  busy: false,
  err: '',
  selected: '',
  name: '',
  msg: '',
  pending: null,
  deleteBusy: ''
})

function specOfProfile(x) {
  if (!x || typeof x !== 'object') return null
  let spec = x.spec
  if (typeof spec === 'string') {
    try { spec = JSON.parse(spec) } catch (e) { return null }
  }
  if (!spec || typeof spec !== 'object' || Array.isArray(spec)) return null
  return spec
}

function isAnalysisProfileItem(x) {
  const sp = specOfProfile(x)
  return !!sp && sp._uv_kind === PROFILE_TAG_PROFILE
}

async function loadProfiles() {
  if (prof.loading) return
  prof.loading = true
  prof.err = ''
  try {
    const j = await listProfiles('mask')
    if (!alive) return
    if (!j || j.ok !== true) {
      prof.items = []
      prof.err = '加载 Profile 失败：' + rawErr(j, '请求失败')
      return
    }
    const arr = Array.isArray(j.profiles) ? j.profiles : []
    prof.items = arr.filter(x => !isAnalysisProfileItem(x))
    if (prof.selected && !prof.items.some(x => txt(x.name) === prof.selected)) prof.selected = ''
    if (!prof.selected && prof.items.length) prof.selected = txt(prof.items[0].name)
  } catch (e) {
    if (!alive) return
    prof.items = []
    prof.err = '加载 Profile 失败：' + fmtErr(e)
  } finally {
    prof.loading = false
  }
}

async function saveCurrentProfile() {
  if (prof.busy) return
  prof.err = ''
  prof.msg = ''
  const name = String(prof.name || '').trim()
  if (!name) {
    prof.err = '请输入 Profile 名称'
    toast('请输入 Profile 名称', 'i-x')
    return
  }
  const conn = findConn(tbl.connId)
  if (!conn) { prof.err = '未找到连接'; return }
  if (!tbl.schema || !tbl.table) { prof.err = '请先选择数据库与表'; return }
  let cols
  try { cols = buildColumnPayload(tbl.cols) } catch (e) {
    prof.err = fmtErr(e)
    toast(fmtErr(e), 'i-x')
    return
  }
  const maxRows = Number(tbl.maxRows)
  if (!isFinite(maxRows) || maxRows < 1 || maxRows > 1000000) { prof.err = 'max_rows 必须在 1..1000000 之间'; return }
  const sampleLim = Number(tbl.sampleLimit)
  if (!isFinite(sampleLim) || sampleLim < 0 || sampleLim > 100) { prof.err = 'sample_limit 必须在 0..100 之间'; return }
  const spec = {
    _uv_kind: PROFILE_TAG_MASK,
    connection_name: txt(conn.name),
    schema: tbl.schema,
    table: tbl.table,
    columns: cols,
    where: String(tbl.where || '').trim(),
    use_transaction: !!tbl.useTx,
    continue_on_error: !!tbl.coe,
    max_rows: Math.floor(maxRows),
    sample_limit: Math.floor(sampleLim)
  }
  if (prof.items.some(x => txt(x.name) === name)) {
    const yes = await showConfirm({
      action: '覆盖脱敏 Profile',
      title: '确认覆盖已保存的 Profile？',
      target: name,
      message: '已存在同名脱敏 Profile，继续保存将覆盖其内容，不可撤销。',
      okText: '确认覆盖',
      danger: true
    })
    if (!yes) return
  }
  prof.busy = true
  try {
    const j = await saveProfile('mask', name, spec)
    if (!alive) return
    if (!j || j.ok !== true) {
      const msg = rawErr(j, '保存 Profile 失败')
      prof.err = msg
      mark('__uvLastMaskProfile', { ok: false, action: 'save', name: name, error: msg })
      toast('保存 Profile 失败：' + msg.slice(0, 120), 'i-x')
      return
    }
    prof.selected = txt(j.name || name)
    prof.name = ''
    prof.msg = '已保存 Profile：' + prof.selected
    mark('__uvLastMaskProfile', { ok: true, action: 'save', name: prof.selected, columns: cols.length })
    toast('已保存 Profile：' + prof.selected, 'i-check')
    await loadProfiles()
  } catch (e) {
    if (!alive) return
    const msg = fmtErr(e)
    prof.err = msg
    mark('__uvLastMaskProfile', { ok: false, action: 'save', name: name, error: msg })
    toast('保存 Profile 失败：' + msg.slice(0, 120), 'i-x')
  } finally {
    prof.busy = false
  }
}

function loadSelectedProfile() {
  prof.err = ''
  prof.msg = ''
  const name = String(prof.selected || '').trim()
  if (!name) { prof.err = '请选择要载入的 Profile'; return }
  const item = prof.items.find(x => txt(x.name) === name)
  if (!item) { prof.err = '未找到 Profile：' + name; return }
  const spec = specOfProfile(item)
  if (!spec) { prof.err = 'Profile 内容格式无效'; return }
  if (spec.where != null) tbl.where = txt(spec.where)
  if (spec.max_rows != null) tbl.maxRows = txt(spec.max_rows)
  if (spec.sample_limit != null) tbl.sampleLimit = txt(spec.sample_limit)
  if (spec.use_transaction != null) tbl.useTx = !!spec.use_transaction
  if (spec.continue_on_error != null) tbl.coe = !!spec.continue_on_error
  const wantedConn = txt(spec.connection_name || spec.connection_id)
  const conn = findConn(wantedConn) || conns.value.find(c => txt(c.name) === wantedConn) || null
  if (!conn) { prof.err = '未找到连接：' + wantedConn; return }
  const cols = Array.isArray(spec.columns) ? spec.columns : []
  prof.pending = {
    connection_name: conn.name,
    schema: txt(spec.schema),
    table: txt(spec.table),
    columns: JSON.parse(JSON.stringify(cols))
  }
  tbl.connId = conn.id
  setTblTableErr('')
  mark('__uvLastMaskProfile', { ok: true, action: 'load', name: name, schema: txt(spec.schema), table: txt(spec.table) })
  loadTblSchemas()
  toast('已载入 Profile：' + name, 'i-check')
}

async function deleteSelectedProfile() {
  prof.err = ''
  prof.msg = ''
  const name = String(prof.selected || '').trim()
  if (!name) { prof.err = '请选择要删除的 Profile'; return }
  const yes = await showConfirm({
    action: '删除脱敏 Profile',
    title: '确认删除 Profile？',
    target: name,
    message: '将删除已保存的脱敏 Profile：' + name + '，不可撤销。',
    okText: '确认删除',
    danger: true
  })
  if (!yes) return
  try {
    const j = await deleteProfile('mask', name)
    if (!alive) return
    if (!j || j.ok !== true) {
      const msg = rawErr(j, '删除 Profile 失败')
      prof.err = msg
      toast('删除 Profile 失败：' + msg.slice(0, 120), 'i-x')
      return
    }
    mark('__uvLastMaskProfile', { ok: true, action: 'delete', name: name, removed: j.removed !== false })
    toast('已删除 Profile：' + name, 'i-check')
    if (prof.selected === name) prof.selected = ''
    await loadProfiles()
  } catch (e) {
    if (!alive) return
    const msg = fmtErr(e)
    prof.err = msg
    toast('删除 Profile 失败：' + msg.slice(0, 120), 'i-x')
  }
}

async function loadTblSchemas() {
  const conn = findConn(tbl.connId)
  const seq = ++tbl.seqS
  tbl.seqT++
  tbl.seqC++
  tbl.seqRun++
  tbl.schemas = []
  tbl.tables = []
  tbl.table = ''
  tbl.cols = []
  tbl.colsState = 'idle'
  tbl.schemaStatus = 'loading'
  tbl.tableStatus = 'idle'
  tbl.schema = ''
  tbl.out = null
  setTblMetaErr('')
  if (!conn) { tbl.schemaStatus = 'noconn'; return }
  try {
    const cid = await ensureOpen(conn)
    if (!alive || seq !== tbl.seqS) return
    const arr = await getSchemas(cid)
    if (!alive || seq !== tbl.seqS) return
    tbl.schemas = Array.isArray(arr) ? arr : []
    if (!tbl.schemas.length) {
      tbl.schemaStatus = 'empty'
      tbl.tableStatus = 'empty'
      return
    }
    let def = ''
    if (prof.pending && prof.pending.schema) {
      if (tbl.schemas.indexOf(prof.pending.schema) >= 0) def = prof.pending.schema
      else {
        prof.err = 'Profile 中的 Schema ' + prof.pending.schema + ' 不存在'
        prof.pending = null
      }
    }
    if (!def) def = defaultSchema(conn, tbl.schemas, S.treeCurDb)
    tbl.schema = def
    tbl.schemaStatus = 'ready'
    loadTblTables()
  } catch (e) {
    if (!alive || seq !== tbl.seqS) return
    tbl.schemaStatus = 'error'
    setTblMetaErr('加载数据库列表失败：' + fmtErr(e))
  }
}

async function loadTblTables() {
  const conn = findConn(tbl.connId)
  if (!conn || !tbl.schema) return
  const seq = ++tbl.seqT
  tbl.seqC++
  tbl.tables = []
  tbl.table = ''
  tbl.cols = []
  tbl.colsState = 'idle'
  tbl.tableStatus = 'loading'
  tbl.out = null
  setTblMetaErr('')
  try {
    const cid = await ensureOpen(conn)
    if (!alive || seq !== tbl.seqT) return
    const names = await getTables(cid, tbl.schema)
    if (!alive || seq !== tbl.seqT) return
    tbl.tables = Array.isArray(names) ? names : []
    if (!tbl.tables.length) {
      tbl.tableStatus = 'empty'
      prof.pending = null
      return
    }
    let pick = tbl.tables[0]
    if (prof.pending && prof.pending.table) {
      if (tbl.tables.indexOf(prof.pending.table) >= 0) pick = prof.pending.table
      else {
        prof.err = 'Profile 中的表 ' + prof.pending.table + ' 不存在'
        prof.pending = null
      }
    }
    tbl.table = pick
    tbl.tableStatus = 'ready'
    loadTblCols()
  } catch (e) {
    if (!alive || seq !== tbl.seqT) return
    tbl.tableStatus = 'error'
    setTblMetaErr('加载表列表失败：' + fmtErr(e))
  }
}

async function loadTblCols() {
  const conn = findConn(tbl.connId)
  if (!conn || !tbl.schema || !tbl.table) return
  const seq = ++tbl.seqC
  tbl.cols = []
  tbl.colsState = 'loading'
  tbl.out = null
  setTblTableErr('')
  try {
    const cid = await ensureOpen(conn)
    if (!alive || seq !== tbl.seqC) return
    const rawCols = await getColumns(cid, tbl.schema, tbl.table)
    if (!alive || seq !== tbl.seqC) return
    let cols = rawCols.map(c => {
      const isPk = String(c.key || '').toUpperCase() === 'PRI'
      const tech = defaultTechFor(c)
      return {
        name: txt(c.name),
        type: txt(c.column_type || c.data_type || c.type || ''),
        data_type: txt(c.data_type || ''),
        pk: isPk,
        on: !isPk,
        technique: tech,
        params: DEFAULT_PARAMS[tech] || '{}'
      }
    })
    if (prof.pending && Array.isArray(prof.pending.columns)) {
      const saved = prof.pending.columns
      const byName = {}
      saved.forEach(s => {
        if (!s || typeof s !== 'object') return
        byName[txt(s.name)] = s
      })
      cols.forEach(c => {
        const sv = byName[c.name]
        if (!sv) { c.on = false; return }
        c.on = true
        if (sv.technique) c.technique = txt(sv.technique)
        const rest = {}
        Object.keys(sv).forEach(k => {
          if (k === 'name' || k === 'technique') return
          rest[k] = sv[k]
        })
        c.params = JSON.stringify(rest)
      })
      prof.pending = null
    } else if (prof.pending) {
      prof.pending = null
    }
    tbl.cols = cols
    tbl.colsState = 'ready'
  } catch (e) {
    if (!alive || seq !== tbl.seqC) return
    tbl.cols = []
    tbl.colsState = 'error'
    setTblTableErr('加载列失败：' + fmtErr(e))
  }
}

function onTblConnChange(ev) {
  tbl.connId = ev && ev.target ? ev.target.value : ''
  prof.pending = null
  loadTblSchemas()
}

function onTblSchemaChange(ev) {
  tbl.schema = ev && ev.target ? ev.target.value : ''
  prof.pending = null
  loadTblTables()
}

function onTblTableChange(ev) {
  tbl.table = ev && ev.target ? ev.target.value : ''
  prof.pending = null
  loadTblCols()
}

function onTblReload() {
  loadTblSchemas()
}

function resetTblOptions() {
  tbl.dryRun = true
  tbl.useTx = true
  tbl.coe = false
  tbl.where = ''
  tbl.maxRows = '5000'
  tbl.sampleLimit = '5'
  tbl.out = null
  setTblTableErr('')
  const conn = findConn(tbl.connId)
  if (conn && tbl.schema && tbl.table) loadTblCols()
}

function doMask(dry) {
  if (tbl.busy) return
  setTblTableErr('')
  if (!tbl.schema || !tbl.table) { setTblTableErr('请先选择数据库与表'); return }
  const conn = findConn(tbl.connId)
  if (!conn) { setTblTableErr('未找到连接'); return }
  let cols
  try { cols = buildColumnPayload(tbl.cols) } catch (e) {
    const msg = fmtErr(e)
    setTblTableErr(msg)
    toast(msg, 'i-x')
    return
  }
  const maxRows = Number(tbl.maxRows)
  if (!isFinite(maxRows) || maxRows < 1 || maxRows > 1000000) { setTblTableErr('max_rows 必须在 1..1000000 之间'); return }
  const sampleLim = Number(tbl.sampleLimit)
  if (!isFinite(sampleLim) || sampleLim < 0 || sampleLim > 100) { setTblTableErr('sample_limit 必须在 0..100 之间'); return }
  const whereVal = String(tbl.where || '').trim()
  const run = async () => {
    if (tbl.busy) return
    tbl.busy = true
    tbl.action = dry ? 'preview' : 'run'
    tbl.seqRun++
    const my = tbl.seqRun
    tbl.out = { state: 'pending' }
    setTblTableErr('')
    try {
      const cid = await ensureOpen(conn)
      if (!alive || my !== tbl.seqRun) return
      const body = {
        connection_id: txt(cid),
        schema: tbl.schema,
        table: tbl.table,
        columns: cols,
        dry_run: !!dry,
        use_transaction: !!tbl.useTx,
        continue_on_error: !!tbl.coe,
        max_rows: Math.floor(maxRows),
        sample_limit: Math.floor(sampleLim)
      }
      if (whereVal) body.where = whereVal
      const j = await maskTable(body)
      if (!alive || my !== tbl.seqRun) return
      if (!j || j.ok !== true) {
        const msg = rawErr(j, dry ? '预览脱敏失败' : '执行脱敏失败')
        setTblTableErr(msg)
        tbl.out = { state: 'error' }
        mark('__uvLastMaskTable', { ok: false, dry_run: !!dry, schema: tbl.schema, table: tbl.table, error: msg })
        toast('脱敏失败：' + msg.slice(0, 120), 'i-x')
        return
      }
      tbl.out = { state: 'ok', data: j, dry: !!dry }
      mark('__uvLastMaskTable', {
        ok: true, dry_run: !!dry, schema: j.schema || tbl.schema, table: j.table || tbl.table,
        rows_scanned: j.rows_scanned, rows_updated: j.rows_updated,
        columns: j.columns || [], sample_count: (j.sample || []).length, elapsed_ms: j.elapsed_ms
      })
      toast((dry ? '预览完成' : '脱敏完成') + '：扫描 ' + txt(j.rows_scanned) + ' 行 · 更新 ' + txt(j.rows_updated) + ' 行', 'i-check')
    } catch (e) {
      if (!alive) return
      const msg = fmtErr(e)
      setTblTableErr(msg)
      tbl.out = { state: 'error' }
      mark('__uvLastMaskTable', { ok: false, dry_run: !!dry, schema: tbl.schema, table: tbl.table, error: msg })
      toast('脱敏失败：' + msg.slice(0, 120), 'i-x')
    } finally {
      if (alive) {
        tbl.busy = false
        tbl.action = ''
      }
    }
  }
  if (dry) { run(); return }
  showConfirm({
    action: '执行表脱敏',
    title: '确认对表执行脱敏（写库）？',
    target: txt(conn.name) + '.' + tbl.schema + '.' + tbl.table,
    message: '将按当前勾选策略原地更新 ' + cols.length + ' 列数据（' +
      (whereVal ? 'where=' + whereVal : '全部行') + '，max_rows=' + Math.floor(maxRows) +
      '）。写库操作不可撤销，请确认。',
    okText: '确认执行脱敏',
    danger: true
  }).then(yes => { if (yes) run() })
}

/* ================= 模板与扫描 ================= */
const tpl = reactive({
  items: [],
  storage: '',
  state: 'loading', // loading | ready | error
  err: '',
  activeTpl: '',
  actBusy: false
})
let tplLoadSeq = 0

async function loadTemplates() {
  const my = ++tplLoadSeq
  tpl.state = 'loading'
  tpl.err = ''
  const [r1, r2] = await Promise.all([
    fetchTemplates().catch(e => ({ __err: e })),
    fetchPrivacy().catch(() => null)
  ])
  if (!alive || my !== tplLoadSeq) return
  if (r1 && r1.__err) {
    tpl.state = 'error'
    tpl.err = '加载模板失败：' + fmtErr(r1.__err)
    return
  }
  const j = r1
  if (!j || j.ok !== true) {
    tpl.state = 'error'
    tpl.err = '加载模板失败：' + rawErr(j, '请求失败')
    return
  }
  tpl.items = Array.isArray(j.templates) ? j.templates : []
  tpl.storage = j.storage || ''
  tpl.state = 'ready'
  if (r2 && r2.ok === true) {
    if (r2.template) tpl.activeTpl = txt(r2.template)
    priv.data = r2
    priv.loaded = true
    priv.state = 'ready'
    syncPrivForm()
  }
}

async function toggleTemplate(x) {
  if (tpl.actBusy) return
  const name = txt(x && x.name)
  if (!name) return
  const turningOff = !!(tpl.activeTpl && tpl.activeTpl === name)
  tpl.actBusy = true
  tpl.err = ''
  try {
    const j = await activateTemplate(turningOff ? '' : name)
    if (!alive) return
    if (!j || j.ok !== true) {
      const msg = rawErr(j, '激活模板失败')
      tpl.err = msg
      mark('__uvLastMaskActivate', { ok: false, name: name, turningOff: turningOff, error: msg })
      toast('激活模板失败：' + msg.slice(0, 120), 'i-x')
      return
    }
    tpl.activeTpl = txt(j.active_template)
    mark('__uvLastMaskActivate', { ok: true, active_template: tpl.activeTpl, privacy_mode: !!j.privacy_mode, name: name })
    toast(turningOff ? '已取消激活模板 ' + name : '已激活模板：' + name, 'i-check')
    await loadTemplates()
    if (priv.loaded) loadPrivacy()
  } catch (e) {
    if (!alive) return
    const msg = fmtErr(e)
    tpl.err = msg
    mark('__uvLastMaskActivate', { ok: false, name: name, turningOff: turningOff, error: msg })
    toast('激活模板失败：' + msg.slice(0, 120), 'i-x')
  } finally {
    tpl.actBusy = false
  }
}

async function onDeleteTemplate(x) {
  const name = txt(x && x.name)
  if (!name) return
  const active = tpl.activeTpl === name
  const yes = await showConfirm({
    action: '删除脱敏模板',
    title: '确认删除脱敏模板？',
    target: name,
    message: '将从本地模板库删除模板 ' + name +
      (active ? '（当前处于激活状态，删除后会自动取消激活）' : '') + '，不可撤销。',
    okText: '确认删除',
    danger: true
  })
  if (!yes) return
  tpl.err = ''
  try {
    const j = await deleteTemplate(name)
    if (!alive) return
    if (!j || j.ok !== true) {
      const msg = rawErr(j, '删除模板失败')
      tpl.err = msg
      mark('__uvLastMaskDelete', { ok: false, name: name, error: msg })
      toast('删除模板失败：' + msg.slice(0, 120), 'i-x')
      return
    }
    mark('__uvLastMaskDelete', { ok: true, name: name, removed: !!j.removed })
    toast('已删除模板 ' + name, 'i-check')
    if (tpl.activeTpl === name) tpl.activeTpl = ''
    await loadTemplates()
    if (priv.loaded) loadPrivacy()
  } catch (e) {
    if (!alive) return
    const msg = fmtErr(e)
    tpl.err = msg
    mark('__uvLastMaskDelete', { ok: false, name: name, error: msg })
    toast('删除模板失败：' + msg.slice(0, 120), 'i-x')
  }
}

/* ----- 模板新建 / 编辑弹窗 ----- */
const ed = reactive({
  open: false,
  mode: 'new',
  originalName: '',
  loading: false,
  busy: false,
  err: '',
  name: '',
  description: '',
  connId: '',
  connectionName: '',
  schema: '',
  salt: '',
  keywordsText: '',
  rules: [],
  tables: null,
  schemaOptions: []
})
let edSchemaSeq = 0

async function loadEditorSchemas() {
  const seq = ++edSchemaSeq
  ed.schemaOptions = []
  const conn = findConn(ed.connId)
  if (!conn) return
  try {
    const cid = await ensureOpen(conn)
    const arr = await getSchemas(cid)
    if (!alive || seq !== edSchemaSeq) return
    ed.schemaOptions = Array.isArray(arr) ? arr : []
  } catch (e) {}
}

function resetEditor() {
  ed.name = ''
  ed.description = ''
  ed.schema = ''
  ed.salt = ''
  ed.keywordsText = ''
  ed.rules = []
  ed.tables = null
  ed.err = ''
  ed.loading = false
  ed.busy = false
  ed.schemaOptions = []
}

function openNewTemplate() {
  resetEditor()
  ed.mode = 'new'
  ed.originalName = ''
  const conn = findConn(tbl.connId) || conns.value[0] || null
  ed.connId = conn ? conn.id : ''
  ed.connectionName = conn ? txt(conn.name) : ''
  ed.schema = tbl.schema || ''
  ed.open = true
  loadEditorSchemas()
}

async function openEditTemplate(x) {
  const name = txt(x && x.name)
  if (!name) return
  resetEditor()
  ed.mode = 'edit'
  ed.originalName = name
  ed.name = name
  ed.open = true
  ed.loading = true
  try {
    const j = await fetchTemplate(name)
    if (!alive || !ed.open) return
    if (!j || j.ok !== true) {
      ed.err = rawErr(j, '读取模板失败')
      ed.loading = false
      return
    }
    const t = j.template || {}
    ed.description = txt(t.description)
    ed.schema = txt(t.schema)
    ed.salt = txt(t.salt)
    ed.keywordsText = keywordsToText(t.global_keywords)
    ed.rules = (Array.isArray(t.rules) ? t.rules : []).map(r => ({
      schema: txt(r.schema) || txt(t.schema),
      table: txt(r.table),
      column: txt(r.column),
      category: txt(r.category) || 'text',
      technique: txt(r.technique) || 'pseudonymize',
      enabled: r.enabled !== false,
      data_class: txt(r.data_class),
      data_type: txt(r.data_type),
      source: txt(r.source),
      comment: txt(r.comment)
    }))
    ed.tables = Array.isArray(t.tables) ? JSON.parse(JSON.stringify(t.tables)) : null
    const cname = txt(t.connection_name)
    const cid = txt(t.connection_id)
    const conn = conns.value.find(c => txt(c.name) === cname) ||
      conns.value.find(c => txt(c.id) === cid) ||
      conns.value[0] || null
    ed.connId = conn ? conn.id : ''
    ed.connectionName = conn ? txt(conn.name) : cname
    ed.loading = false
    loadEditorSchemas()
  } catch (e) {
    ed.err = fmtErr(e)
    ed.loading = false
  }
}

function onEdConnChange(ev) {
  ed.connId = ev && ev.target ? ev.target.value : ''
  const c = findConn(ed.connId)
  ed.connectionName = c ? txt(c.name) : ''
  loadEditorSchemas()
}

function addEditorRule() {
  const firstTable = ed.rules.length ? txt(ed.rules[0].table) : ''
  ed.rules.push({
    schema: '',
    table: firstTable,
    column: '',
    category: 'text',
    technique: 'pseudonymize',
    enabled: true,
    data_class: '',
    data_type: '',
    source: '',
    comment: ''
  })
}

function removeEditorRule(idx) {
  ed.rules.splice(idx, 1)
}

async function saveEditor() {
  if (ed.busy) return
  ed.err = ''
  const name = String(ed.name || '').trim()
  if (!name) { ed.err = '请输入模板名'; toast('请填写模板名', 'i-x'); return }
  const conn = findConn(ed.connId)
  if (!conn) { ed.err = '请选择连接'; return }
  for (let i = 0; i < ed.rules.length; i++) {
    if (!String(ed.rules[i].column || '').trim()) {
      ed.err = '第 ' + (i + 1) + ' 条规则缺少列名（column）'
      return
    }
    if (!String(ed.rules[i].table || '').trim()) {
      ed.err = '第 ' + (i + 1) + ' 条规则缺少表名（table）'
      return
    }
  }
  ed.busy = true
  try {
    const cid = await ensureOpen(conn)
    if (!alive) return
    const schema = String(ed.schema || '').trim()
    const rules = ed.rules.map(r => ({
      schema: txt(r.schema) || schema,
      table: String(r.table || '').trim(),
      column: String(r.column || '').trim(),
      category: txt(r.category) || 'text',
      technique: txt(r.technique) || 'pseudonymize',
      enabled: !!r.enabled,
      data_class: txt(r.data_class),
      data_type: txt(r.data_type),
      source: txt(r.source),
      comment: txt(r.comment)
    }))
    const tables = syncTemplateTables(ed.tables || [], rules, schema)
    const desc = String(ed.description || '').trim()
    const spec = {
      name: name,
      description: desc,
      connection_id: txt(cid),
      connection_name: txt(conn.name),
      schema: schema,
      salt: String(ed.salt || '').trim(),
      global_keywords: parseKeywords(ed.keywordsText),
      rules: rules,
      tables: tables
    }
    const j = await saveTemplate({ name: name, description: desc, spec: spec })
    if (!alive) return
    if (!j || j.ok !== true) {
      const msg = rawErr(j, '保存模板失败')
      ed.err = msg
      mark('__uvLastMaskTplSave', { ok: false, name: name, action: ed.mode, error: msg })
      toast('保存模板失败：' + msg.slice(0, 120), 'i-x')
      return
    }
    ed.open = false
    mark('__uvLastMaskTplSave', { ok: true, name: j.name || name, updated_at_ms: j.updated_at_ms, rules: rules.length, action: ed.mode })
    toast('已保存模板：' + name, 'i-check')
    await loadTemplates()
  } catch (e) {
    if (!alive) return
    const msg = fmtErr(e)
    ed.err = msg
    mark('__uvLastMaskTplSave', { ok: false, name: name, action: ed.mode, error: msg })
    toast('保存模板失败：' + msg.slice(0, 120), 'i-x')
  } finally {
    ed.busy = false
  }
}

/* ----- 一键扫描 ----- */
const scan = reactive({
  connId: initialConnId,
  schemas: [],
  schema: '',
  schemaStatus: initialConn ? 'loading' : 'noconn',
  tables: [],
  tablesStatus: 'idle',
  sel: {},
  q: '',
  shown: 100,
  seqS: 0,
  seqT: 0,
  err: '',
  busy: false,
  attempted: false,
  res: null,
  rules: [],
  saveBusy: false,
  kw: '',
  name: '',
  desc: '',
  save: false,
  activate: false,
  loading: false
})
let scanQTimer = null

const scanSchemaPlaceholder = computed(() => {
  if (scan.schemaStatus === 'loading') return '加载中…'
  if (scan.schemaStatus === 'error') return '—'
  if (scan.schemaStatus === 'noconn') return '—'
  if (scan.schemaStatus === 'empty') return '（无数据库）'
  return ''
})

const scanFilteredTables = computed(() => {
  const q = String(scan.q || '').trim().toLowerCase()
  if (!q) return scan.tables
  return scan.tables.filter(n => n.toLowerCase().indexOf(q) >= 0)
})

const scanShownTables = computed(() => scanFilteredTables.value.slice(0, scan.shown))

const scanTablesMessage = computed(() => {
  if (scan.schemaStatus === 'loading' || scan.tablesStatus === 'loading') return '加载中…'
  if (scan.schemaStatus === 'error' || scan.tablesStatus === 'error') return '加载失败'
  if (scan.schemaStatus === 'ready' && scan.tablesStatus === 'ready') {
    if (!scan.tables.length) return '该库没有表'
    if (!scanFilteredTables.value.length) return '没有匹配的表名'
    return ''
  }
  if (scan.schemaStatus === 'empty' || scan.tablesStatus === 'empty') return '该库没有表'
  return '请先选择连接与库'
})

async function loadScanSchemas() {
  const conn = findConn(scan.connId)
  const seq = ++scan.seqS
  scan.seqT++
  scan.schemas = []
  scan.schema = ''
  scan.tables = []
  scan.sel = {}
  scan.shown = 100
  scan.schemaStatus = 'loading'
  scan.tablesStatus = 'idle'
  scan.err = ''
  if (!conn) { scan.schemaStatus = 'noconn'; return }
  try {
    const cid = await ensureOpen(conn)
    if (!alive || seq !== scan.seqS) return
    const arr = await getSchemas(cid)
    if (!alive || seq !== scan.seqS) return
    scan.schemas = Array.isArray(arr) ? arr : []
    if (!scan.schemas.length) { scan.schemaStatus = 'empty'; return }
    scan.schema = defaultSchema(conn, scan.schemas, S.treeCurDb)
    scan.schemaStatus = 'ready'
    loadScanTables()
  } catch (e) {
    if (!alive || seq !== scan.seqS) return
    scan.schemaStatus = 'error'
    scan.err = '加载数据库列表失败：' + fmtErr(e)
  }
}

async function loadScanTables() {
  const conn = findConn(scan.connId)
  if (!conn || !scan.schema) return
  const seq = ++scan.seqT
  scan.tables = []
  scan.sel = {}
  scan.shown = 100
  scan.tablesStatus = 'loading'
  scan.err = ''
  try {
    const cid = await ensureOpen(conn)
    if (!alive || seq !== scan.seqT) return
    const names = await getTables(cid, scan.schema)
    if (!alive || seq !== scan.seqT) return
    scan.tables = Array.isArray(names) ? names : []
    scan.tablesStatus = 'ready'
  } catch (e) {
    if (!alive || seq !== scan.seqT) return
    scan.tablesStatus = 'error'
    scan.err = '加载表列表失败：' + fmtErr(e)
  }
}

function onScanConnChange(ev) {
  scan.connId = ev && ev.target ? ev.target.value : ''
  loadScanSchemas()
}

function onScanSchemaChange(ev) {
  scan.schema = ev && ev.target ? ev.target.value : ''
  loadScanTables()
}

function onScanQInput(ev) {
  const val = ev && ev.target ? ev.target.value : ''
  if (scanQTimer) clearTimeout(scanQTimer)
  scanQTimer = setTimeout(() => {
    scanQTimer = null
    if (!alive) return
    scan.q = String(val || '').trim()
    scan.shown = 100
  }, 200)
}

function setScanTbl(n, on) {
  scan.sel[n] = !!on
}

function scanTblAll() {
  scanFilteredTables.value.forEach(n => { scan.sel[n] = true })
  scan.sel = Object.assign({}, scan.sel)
}

function scanTblNone() {
  scan.sel = {}
}

function scanShowMore() {
  scan.shown += 100
}

async function runScan() {
  if (scan.busy) return
  scan.err = ''
  scan.attempted = true
  const conn = findConn(scan.connId)
  if (!conn) { scan.err = '请先选择连接'; return }
  if (!scan.schema) { scan.err = '请先选择数据库/模式'; return }
  const save = !!scan.save
  const activate = !!scan.activate
  const name = String(scan.name || '').trim()
  if (save && !name) {
    scan.err = '勾选保存模板时必须填写模板名'
    toast('请填写模板名', 'i-x')
    return
  }
  const tables = Object.keys(scan.sel).filter(k => scan.sel[k])
  const kws = parseKeywords(scan.kw)
  const body = {
    connection_id: '',
    schema: scan.schema,
    global_keywords: kws,
    save: save,
    activate: activate
  }
  if (tables.length) body.tables = tables
  if (name) body.name = name
  const desc = String(scan.desc || '').trim()
  if (desc) body.description = desc
  scan.busy = true
  scan.res = null
  scan.rules = []
  try {
    const cid = await ensureOpen(conn)
    if (!alive) return
    body.connection_id = txt(cid)
    const j = await scanTemplates(body)
    if (!alive) return
    if (!j || j.ok !== true) {
      const msg = rawErr(j, '扫描失败')
      scan.err = msg
      mark('__uvLastMaskScan', { ok: false, schema: scan.schema, error: msg })
      toast('扫描失败：' + msg.slice(0, 120), 'i-x')
      return
    }
    scan.res = j
    mark('__uvLastMaskScan', {
      ok: true, schema: scan.schema, tables_scanned: j.tables_scanned,
      tables_matched: j.tables_matched, columns_matched: j.columns_matched,
      saved: !!j.saved, name: txt(j.name)
    })
    const rules = (j.template && j.template.rules) ? j.template.rules : []
    scan.rules = rules.map(r => {
      const rr = JSON.parse(JSON.stringify(r))
      if (rr.enabled === undefined) rr.enabled = true
      return rr
    })
    toast('扫描完成：命中 ' + txt(j.tables_matched) + ' 表 · ' + txt(j.columns_matched) + ' 列', 'i-check')
    if (j.saved) {
      await loadTemplates()
      if (activate && priv.loaded) loadPrivacy()
    }
  } catch (e) {
    if (!alive) return
    const msg = fmtErr(e)
    scan.err = msg
    mark('__uvLastMaskScan', { ok: false, schema: scan.schema, error: msg })
    toast('扫描失败：' + msg.slice(0, 120), 'i-x')
  } finally {
    scan.busy = false
  }
}

async function saveScannedTemplate() {
  if (scan.saveBusy || !scan.res || !scan.res.template) return
  scan.err = ''
  const name = String(scan.name || '').trim()
  if (!name) {
    scan.err = '保存模板需要填写模板名'
    toast('请填写模板名', 'i-x')
    return
  }
  const desc = String(scan.desc || '').trim()
  let spec
  try {
    spec = JSON.parse(JSON.stringify(scan.res.template || {}))
  } catch (e) {
    spec = Object.assign({}, scan.res.template || {})
  }
  spec.name = name
  spec.description = desc
  spec.rules = (scan.rules || []).map(r => {
    const rr = JSON.parse(JSON.stringify(r))
    rr.enabled = !!rr.enabled
    return rr
  })
  if (spec.tables && spec.tables.length) {
    spec.tables = syncTemplateTables(spec.tables, spec.rules, spec.schema)
  }
  scan.saveBusy = true
  const activate = !!scan.activate
  try {
    const j = await saveTemplate({ name: name, description: desc, spec: spec })
    if (!alive) return
    if (!j || j.ok !== true) {
      const msg = rawErr(j, '保存模板失败')
      scan.err = msg
      mark('__uvLastMaskTplSave', { ok: false, name: name, action: 'scan', error: msg })
      toast('保存模板失败：' + msg.slice(0, 120), 'i-x')
      return
    }
    scan.res.saved = true
    mark('__uvLastMaskTplSave', { ok: true, name: j.name || name, updated_at_ms: j.updated_at_ms, rules: (scan.rules || []).length, action: 'scan' })
    scan.res.name = j.name
    if (activate) {
      const a = await activateTemplate(j.name)
      if (!alive) return
      if (!a || a.ok !== true) {
        const msg2 = rawErr(a, '保存成功但激活失败')
        scan.err = msg2
        toast('激活失败：' + msg2.slice(0, 120), 'i-x')
        await loadTemplates()
        return
      }
      tpl.activeTpl = txt(a.active_template)
      toast('已保存并激活模板 ' + j.name, 'i-check')
      if (priv.loaded) loadPrivacy()
    } else {
      toast('已保存模板 ' + j.name, 'i-check')
    }
    await loadTemplates()
  } catch (e) {
    if (!alive) return
    const msg = fmtErr(e)
    scan.err = msg
    mark('__uvLastMaskTplSave', { ok: false, name: name, action: 'scan', error: msg })
    toast('保存模板失败：' + msg.slice(0, 120), 'i-x')
  } finally {
    scan.saveBusy = false
  }
}

/* ================= 隐私模式 ================= */
const priv = reactive({
  data: null,
  state: 'idle', // idle | loading | ready | error
  loaded: false,
  busy: false,
  err: '',
  msg: '',
  seq: 0
})
const privOn = ref(false)
const privTpl = ref('')

function syncPrivForm() {
  if (!priv.data) { privOn.value = false; privTpl.value = ''; return }
  privOn.value = !!priv.data.enabled
  privTpl.value = txt(priv.data.template)
}

async function loadPrivacy() {
  if (priv.busy) return
  const seq = ++priv.seq
  priv.busy = true
  priv.err = ''
  if (!priv.loaded) priv.state = 'loading'
  try {
    const j = await fetchPrivacy()
    if (!alive || seq !== priv.seq) return
    if (!j || j.ok !== true) {
      priv.err = '加载隐私模式失败：' + rawErr(j, '请求失败')
      if (!priv.loaded) priv.state = 'error'
      return
    }
    priv.data = j
    priv.loaded = true
    priv.state = 'ready'
    if (j.template) tpl.activeTpl = txt(j.template)
    syncPrivForm()
  } catch (e) {
    if (!alive || seq !== priv.seq) return
    priv.err = '加载隐私模式失败：' + fmtErr(e)
    if (!priv.loaded) priv.state = 'error'
  } finally {
    if (seq === priv.seq) priv.busy = false
  }
}

async function savePrivacySettings() {
  if (priv.busy) return
  priv.err = ''
  priv.busy = true
  const wantOn = !!privOn.value
  const wantTpl = txt(privTpl.value)
  try {
    const j = await savePrivacy({ enabled: wantOn, template: wantTpl })
    if (!alive) return
    if (!j || j.ok !== true) {
      const msg = rawErr(j, '保存隐私模式失败')
      priv.err = msg
      priv.msg = ''
      mark('__uvLastPrivacy', { ok: false, enabled: wantOn, template: wantTpl, error: msg })
      toast('保存失败：' + msg.slice(0, 120), 'i-x')
      return
    }
    priv.data = {
      ok: true,
      enabled: !!j.enabled,
      template: txt(j.template),
      auth_enabled: !!(j.profile && j.profile.auth_enabled),
      user: priv.data ? priv.data.user : null
    }
    priv.loaded = true
    priv.state = 'ready'
    tpl.activeTpl = txt(j.template)
    priv.msg = '已保存：隐私模式 ' + (j.enabled ? '已开启' : '关闭') + (j.template ? ' · 模板 ' + j.template : ' · 未指定模板')
    mark('__uvLastPrivacy', { ok: true, enabled: !!j.enabled, template: txt(j.template) })
    syncPrivForm()
    toast('已保存隐私模式设置', 'i-check')
  } catch (e) {
    if (!alive) return
    const msg = fmtErr(e)
    priv.err = msg
    mark('__uvLastPrivacy', { ok: false, enabled: wantOn, template: wantTpl, error: msg })
    toast('保存失败：' + msg.slice(0, 120), 'i-x')
  } finally {
    priv.busy = false
  }
}

/* ================= 本地 RBAC（隐私模式页签） ================= */
const sec = reactive({
  roles: [],
  state: 'idle', // idle | loading | ready | error
  err: '',
  seq: 0
})

async function loadSecurityRoles() {
  const my = ++sec.seq
  sec.state = 'loading'
  sec.err = ''
  try {
    const j = await fetchSecurityRoles()
    if (!alive || my !== sec.seq) return
    if (!j || j.ok !== true) {
      sec.roles = []
      sec.state = 'error'
      sec.err = '加载本地角色失败：' + rawErr(j, '请求失败')
      return
    }
    sec.roles = Array.isArray(j.roles) ? j.roles : []
    sec.state = 'ready'
  } catch (e) {
    if (!alive || my !== sec.seq) return
    sec.roles = []
    sec.state = 'error'
    sec.err = '加载本地角色失败：' + fmtErr(e)
  }
}

function roleHas(role, perm) {
  return !!(role && Array.isArray(role.permissions) && role.permissions.indexOf(perm) >= 0)
}

/* ================= 库脱敏 ================= */
const dbm = reactive({
  loaded: false,
  connId: initialConnId,
  schemas: [],
  schema: '',
  schemaStatus: 'idle',
  tables: [],
  tablesStatus: 'idle',
  sel: {},
  q: '',
  shown: 100,
  seqS: 0,
  seqT: 0,
  metaErr: '',
  err: '',
  busy: false,
  action: '',
  out: null,
  autoRules: true,
  dryRun: true,
  useTx: true,
  coe: false,
  salt: '',
  maxRows: '100000',
  sampleLimit: '10'
})
let dbQTimer = null

const dbSchemaPlaceholder = computed(() => {
  if (dbm.schemaStatus === 'loading' || dbm.schemaStatus === 'idle') return '加载中…'
  if (dbm.schemaStatus === 'error' || dbm.schemaStatus === 'noconn') return '—'
  if (dbm.schemaStatus === 'empty') return '（无数据库）'
  return ''
})

const dbFilteredTables = computed(() => {
  const q = String(dbm.q || '').trim().toLowerCase()
  if (!q) return dbm.tables
  return dbm.tables.filter(n => n.toLowerCase().indexOf(q) >= 0)
})
const dbShownTables = computed(() => dbFilteredTables.value.slice(0, dbm.shown))
const dbTablesMessage = computed(() => {
  if (dbm.schemaStatus === 'loading' || dbm.tablesStatus === 'loading') return '加载中…'
  if (dbm.schemaStatus === 'error' || dbm.tablesStatus === 'error') return '加载失败'
  if (dbm.schemaStatus === 'empty' || dbm.tablesStatus === 'empty') return '该库没有表'
  if (dbm.tablesStatus === 'ready') {
    if (!dbm.tables.length) return '该库没有表'
    if (!dbFilteredTables.value.length) return '没有匹配的表名'
    return ''
  }
  return '请先选择连接与库'
})

async function loadDbSchemas() {
  dbm.seqT++
  dbm.schemas = []
  dbm.schema = ''
  dbm.tables = []
  dbm.sel = {}
  dbm.q = ''
  dbm.schemaStatus = 'loading'
  dbm.tablesStatus = 'idle'
  dbm.out = null
  dbm.metaErr = ''
  const conn = findConn(dbm.connId)
  const seq = ++dbm.seqS
  if (!conn) { dbm.schemaStatus = 'noconn'; return }
  try {
    const cid = await ensureOpen(conn)
    if (!alive || seq !== dbm.seqS) return
    const arr = await getSchemas(cid)
    if (!alive || seq !== dbm.seqS) return
    dbm.schemas = Array.isArray(arr) ? arr : []
    if (!dbm.schemas.length) { dbm.schemaStatus = 'empty'; return }
    dbm.schema = defaultSchema(conn, dbm.schemas, S.treeCurDb)
    dbm.schemaStatus = 'ready'
    loadDbTables()
  } catch (e) {
    if (!alive || seq !== dbm.seqS) return
    dbm.schemaStatus = 'error'
    dbm.metaErr = '加载数据库列表失败：' + fmtErr(e)
  }
}

async function loadDbTables() {
  const conn = findConn(dbm.connId)
  if (!conn || !dbm.schema) return
  const seq = ++dbm.seqT
  dbm.tables = []
  dbm.sel = {}
  dbm.q = ''
  dbm.shown = 100
  dbm.tablesStatus = 'loading'
  dbm.out = null
  dbm.metaErr = ''
  try {
    const cid = await ensureOpen(conn)
    if (!alive || seq !== dbm.seqT) return
    const names = await getTables(cid, dbm.schema)
    if (!alive || seq !== dbm.seqT) return
    dbm.tables = Array.isArray(names) ? names : []
    dbm.tablesStatus = dbm.tables.length ? 'ready' : 'empty'
  } catch (e) {
    if (!alive || seq !== dbm.seqT) return
    dbm.tablesStatus = 'error'
    dbm.metaErr = '加载表列表失败：' + fmtErr(e)
  }
}

function onDbConnChange(ev) {
  dbm.connId = ev && ev.target ? ev.target.value : ''
  loadDbSchemas()
}

function onDbSchemaChange(ev) {
  dbm.schema = ev && ev.target ? ev.target.value : ''
  loadDbTables()
}

function onDbQInput(ev) {
  const val = ev && ev.target ? ev.target.value : ''
  if (dbQTimer) clearTimeout(dbQTimer)
  dbQTimer = setTimeout(() => {
    dbQTimer = null
    if (!alive) return
    dbm.q = String(val || '').trim()
    dbm.shown = 100
  }, 200)
}

function setDbTbl(n, on) { dbm.sel[n] = !!on }
function dbTblAll() {
  dbFilteredTables.value.forEach(n => { dbm.sel[n] = true })
  dbm.sel = Object.assign({}, dbm.sel)
}
function dbTblNone() { dbm.sel = {} }
function dbShowMore() { dbm.shown += 100 }

function resetDbOptions() {
  dbm.autoRules = true
  dbm.dryRun = true
  dbm.useTx = true
  dbm.coe = false
  dbm.salt = ''
  dbm.maxRows = '100000'
  dbm.sampleLimit = '10'
  dbm.err = ''
  dbm.out = null
}

function doMaskDatabase(dry) {
  if (dbm.busy) return
  dbm.err = ''
  const conn = findConn(dbm.connId)
  if (!conn) { dbm.err = '未找到连接'; return }
  if (!dbm.schema) { dbm.err = '请先选择数据库/模式'; return }
  const maxRows = Number(dbm.maxRows)
  if (!isFinite(maxRows) || maxRows < 1 || maxRows > 1000000) { dbm.err = 'max_rows 必须在 1..1000000 之间'; return }
  const sampleLim = Number(dbm.sampleLimit)
  if (!isFinite(sampleLim) || sampleLim < 0 || sampleLim > 100) { dbm.err = 'sample_limit 必须在 0..100 之间'; return }
  const tables = Object.keys(dbm.sel).filter(k => dbm.sel[k])
  const run = async () => {
    if (dbm.busy) return
    dbm.busy = true
    dbm.action = dry ? 'preview' : 'run'
    dbm.out = { state: 'pending' }
    dbm.err = ''
    try {
      const cid = await ensureOpen(conn)
      if (!alive) return
      const body = {
        connection_id: txt(cid),
        schema: dbm.schema,
        dry_run: !!dry,
        use_transaction: !!dbm.useTx,
        continue_on_error: !!dbm.coe,
        auto_rules: !!dbm.autoRules,
        max_rows: Math.floor(maxRows),
        sample_limit: Math.floor(sampleLim)
      }
      if (dbm.salt) body.salt = String(dbm.salt)
      if (tables.length) body.tables = tables
      const j = await maskDatabase(body)
      if (!alive) return
      if (!j || j.ok !== true) {
        const msg = rawErr(j, dry ? '预览整库脱敏失败' : '执行整库脱敏失败')
        dbm.err = msg
        dbm.out = { state: 'error' }
        mark('__uvLastMaskDatabase', { ok: false, dry_run: !!dry, schema: dbm.schema, error: msg })
        toast('整库脱敏失败：' + msg.slice(0, 120), 'i-x')
        return
      }
      dbm.out = { state: 'ok', data: j, dry: !!dry }
      mark('__uvLastMaskDatabase', {
        ok: true, dry_run: !!dry, schema: j.schema || dbm.schema,
        tables_total: j.tables_total, tables_masked: j.tables_masked, tables_skipped: j.tables_skipped,
        rows_scanned: j.rows_scanned, rows_updated: j.rows_updated, elapsed_ms: j.elapsed_ms,
        tables: (j.tables || []).length
      })
      toast((dry ? '预览完成' : '整库脱敏完成') + '：表 ' + txt(j.tables_masked) + '/' + txt(j.tables_total) +
        ' · 扫描 ' + txt(j.rows_scanned) + ' 行 · 更新 ' + txt(j.rows_updated) + ' 行', 'i-check')
    } catch (e) {
      if (!alive) return
      const msg = fmtErr(e)
      dbm.err = msg
      dbm.out = { state: 'error' }
      mark('__uvLastMaskDatabase', { ok: false, dry_run: !!dry, schema: dbm.schema, error: msg })
      toast('整库脱敏失败：' + msg.slice(0, 100), 'i-x')
    } finally {
      if (alive) { dbm.busy = false; dbm.action = '' }
    }
  }
  if (dry) { run(); return }
  showConfirm({
    action: '执行整库脱敏',
    title: '确认对库执行脱敏（写库）？',
    target: txt(conn.name) + '.' + dbm.schema + (tables.length ? ' · 表 ' + tables.join(', ') : ' · 全部表'),
    message: '将按自动规则原地更新敏感列数据（max_rows=' + Math.floor(maxRows) +
      '，salt=' + (dbm.salt || '（空）') + '）。写库操作不可撤销，请确认。',
    okText: '确认执行脱敏',
    danger: true
  }).then(yes => { if (yes) run() })
}

/* ================= 脱敏传输 ================= */
const xf = reactive({
  loaded: false,
  srcConnId: initialConnId,
  srcSchemas: [],
  srcSchema: '',
  srcSchemaStatus: 'idle',
  srcTables: [],
  srcTable: '',
  srcTablesStatus: 'idle',
  seqSs: 0,
  seqTs: 0,
  seqCs: 0,
  dstConnId: initialConnId,
  dstSchemas: [],
  dstSchema: '',
  dstSchemaStatus: 'idle',
  dstTables: [],
  dstTable: '',
  dstTablesStatus: 'idle',
  seqSd: 0,
  seqTd: 0,
  srcCols: [],
  colsState: 'idle',
  colsErr: '',
  metaErr: '',
  err: '',
  busy: false,
  action: '',
  out: null,
  where: '',
  seed: '42',
  truncate: true,
  dryRun: true,
  useTx: true,
  coe: false,
  batchSize: '200',
  sampleLimit: '10',
  maxRows: '100000'
})

const xfSrcSchemaPlaceholder = computed(() => {
  if (xf.srcSchemaStatus === 'loading' || xf.srcSchemaStatus === 'idle') return '加载中…'
  if (xf.srcSchemaStatus === 'error' || xf.srcSchemaStatus === 'noconn') return '—'
  if (xf.srcSchemaStatus === 'empty') return '（无数据库）'
  return ''
})
const xfSrcTablePlaceholder = computed(() => {
  if (xf.srcTablesStatus === 'loading' || xf.srcTablesStatus === 'idle') return '请先选择数据库'
  if (xf.srcTablesStatus === 'error') return '—'
  if (xf.srcTablesStatus === 'empty') return '（无表）'
  return '请先选择数据库'
})
const xfDstSchemaPlaceholder = computed(() => {
  if (xf.dstSchemaStatus === 'loading' || xf.dstSchemaStatus === 'idle') return '加载中…'
  if (xf.dstSchemaStatus === 'error' || xf.dstSchemaStatus === 'noconn') return '—'
  if (xf.dstSchemaStatus === 'empty') return '（无数据库）'
  return ''
})
const xfDstTablePlaceholder = computed(() => {
  if (xf.dstTablesStatus === 'loading' || xf.dstTablesStatus === 'idle') return '请先选择数据库'
  if (xf.dstTablesStatus === 'error') return '—'
  if (xf.dstTablesStatus === 'empty') return '（无表）'
  return '请先选择数据库'
})

function onXfTechChange(c, ev) {
  const oldDef = DEFAULT_PARAMS[c.technique] || '{}'
  c.technique = ev && ev.target ? ev.target.value : c.technique
  if (!c.params || c.params === oldDef || c.params === '{}') {
    c.params = DEFAULT_PARAMS[c.technique] || '{}'
  }
}

async function loadXfSrcSchemas() {
  const conn = findConn(xf.srcConnId)
  const seq = ++xf.seqSs
  xf.seqTs++
  xf.seqCs++
  xf.srcSchemas = []
  xf.srcSchema = ''
  xf.srcTables = []
  xf.srcTable = ''
  xf.srcCols = []
  xf.colsState = 'idle'
  xf.srcSchemaStatus = 'loading'
  xf.srcTablesStatus = 'idle'
  xf.out = null
  xf.metaErr = ''
  if (!conn) { xf.srcSchemaStatus = 'noconn'; return }
  try {
    const cid = await ensureOpen(conn)
    if (!alive || seq !== xf.seqSs) return
    const arr = await getSchemas(cid)
    if (!alive || seq !== xf.seqSs) return
    xf.srcSchemas = Array.isArray(arr) ? arr : []
    if (!xf.srcSchemas.length) { xf.srcSchemaStatus = 'empty'; return }
    xf.srcSchema = defaultSchema(conn, xf.srcSchemas, S.treeCurDb)
    xf.srcSchemaStatus = 'ready'
    loadXfSrcTables()
  } catch (e) {
    if (!alive || seq !== xf.seqSs) return
    xf.srcSchemaStatus = 'error'
    xf.metaErr = '加载源数据库列表失败：' + fmtErr(e)
  }
}

async function loadXfSrcTables() {
  const conn = findConn(xf.srcConnId)
  if (!conn || !xf.srcSchema) return
  const seq = ++xf.seqTs
  xf.seqCs++
  xf.srcTables = []
  xf.srcTable = ''
  xf.srcCols = []
  xf.colsState = 'idle'
  xf.srcTablesStatus = 'loading'
  xf.out = null
  xf.metaErr = ''
  try {
    const cid = await ensureOpen(conn)
    if (!alive || seq !== xf.seqTs) return
    const names = await getTables(cid, xf.srcSchema)
    if (!alive || seq !== xf.seqTs) return
    xf.srcTables = Array.isArray(names) ? names : []
    if (!xf.srcTables.length) { xf.srcTablesStatus = 'empty'; return }
    xf.srcTable = xf.srcTables[0]
    xf.srcTablesStatus = 'ready'
    loadXfSrcCols()
  } catch (e) {
    if (!alive || seq !== xf.seqTs) return
    xf.srcTablesStatus = 'error'
    xf.metaErr = '加载源表列表失败：' + fmtErr(e)
  }
}

async function loadXfSrcCols() {
  const conn = findConn(xf.srcConnId)
  if (!conn || !xf.srcSchema || !xf.srcTable) return
  const seq = ++xf.seqCs
  xf.srcCols = []
  xf.colsState = 'loading'
  xf.colsErr = ''
  try {
    const cid = await ensureOpen(conn)
    if (!alive || seq !== xf.seqCs) return
    const raw = await getColumns(cid, xf.srcSchema, xf.srcTable)
    if (!alive || seq !== xf.seqCs) return
    xf.srcCols = raw.map(c => {
      const isPk = String(c.key || '').toUpperCase() === 'PRI'
      const tech = defaultTechFor(c)
      return {
        name: txt(c.name),
        type: txt(c.column_type || c.data_type || c.type || ''),
        data_type: txt(c.data_type || ''),
        pk: isPk,
        on: !isPk,
        technique: tech,
        params: DEFAULT_PARAMS[tech] || '{}'
      }
    })
    xf.colsState = 'ready'
  } catch (e) {
    if (!alive || seq !== xf.seqCs) return
    xf.srcCols = []
    xf.colsState = 'error'
    xf.colsErr = '加载源表列失败：' + fmtErr(e)
  }
}

async function loadXfDstSchemas() {
  const conn = findConn(xf.dstConnId)
  const seq = ++xf.seqSd
  xf.seqTd++
  xf.dstSchemas = []
  xf.dstSchema = ''
  xf.dstTables = []
  xf.dstTable = ''
  xf.dstSchemaStatus = 'loading'
  xf.dstTablesStatus = 'idle'
  xf.out = null
  xf.metaErr = ''
  if (!conn) { xf.dstSchemaStatus = 'noconn'; return }
  try {
    const cid = await ensureOpen(conn)
    if (!alive || seq !== xf.seqSd) return
    const arr = await getSchemas(cid)
    if (!alive || seq !== xf.seqSd) return
    xf.dstSchemas = Array.isArray(arr) ? arr : []
    if (!xf.dstSchemas.length) { xf.dstSchemaStatus = 'empty'; return }
    xf.dstSchema = defaultSchema(conn, xf.dstSchemas, S.treeCurDb)
    xf.dstSchemaStatus = 'ready'
    loadXfDstTables()
  } catch (e) {
    if (!alive || seq !== xf.seqSd) return
    xf.dstSchemaStatus = 'error'
    xf.metaErr = '加载目标数据库列表失败：' + fmtErr(e)
  }
}

async function loadXfDstTables() {
  const conn = findConn(xf.dstConnId)
  if (!conn || !xf.dstSchema) return
  const seq = ++xf.seqTd
  xf.dstTables = []
  xf.dstTable = ''
  xf.dstTablesStatus = 'loading'
  xf.out = null
  xf.metaErr = ''
  try {
    const cid = await ensureOpen(conn)
    if (!alive || seq !== xf.seqTd) return
    const names = await getTables(cid, xf.dstSchema)
    if (!alive || seq !== xf.seqTd) return
    xf.dstTables = Array.isArray(names) ? names : []
    if (!xf.dstTables.length) { xf.dstTablesStatus = 'empty'; return }
    xf.dstTable = xf.dstTables[0]
    xf.dstTablesStatus = 'ready'
  } catch (e) {
    if (!alive || seq !== xf.seqTd) return
    xf.dstTablesStatus = 'error'
    xf.metaErr = '加载目标表列表失败：' + fmtErr(e)
  }
}

function onXfSrcConnChange(ev) {
  xf.srcConnId = ev && ev.target ? ev.target.value : ''
  loadXfSrcSchemas()
}
function onXfSrcSchemaChange(ev) {
  xf.srcSchema = ev && ev.target ? ev.target.value : ''
  loadXfSrcTables()
}
function onXfSrcTableChange(ev) {
  xf.srcTable = ev && ev.target ? ev.target.value : ''
  loadXfSrcCols()
}
function onXfDstConnChange(ev) {
  xf.dstConnId = ev && ev.target ? ev.target.value : ''
  loadXfDstSchemas()
}
function onXfDstSchemaChange(ev) {
  xf.dstSchema = ev && ev.target ? ev.target.value : ''
  loadXfDstTables()
}
function onXfDstTableChange(ev) {
  xf.dstTable = ev && ev.target ? ev.target.value : ''
}
function initXfer() {
  xf.loaded = true
  loadXfSrcSchemas()
  loadXfDstSchemas()
}
function resetXferOptions() {
  xf.where = ''
  xf.seed = '42'
  xf.truncate = true
  xf.dryRun = true
  xf.useTx = true
  xf.coe = false
  xf.batchSize = '200'
  xf.sampleLimit = '10'
  xf.maxRows = '100000'
  xf.err = ''
  xf.colsErr = ''
  xf.out = null
}

function buildXferColumns() {
  const payload = []
  for (let i = 0; i < xf.srcCols.length; i++) {
    const c = xf.srcCols[i]
    if (!c.on) continue
    const raw = txt(c.params || '{}').trim() || '{}'
    let parsed
    try { parsed = JSON.parse(raw) } catch (e) {
      throw new Error('列 ' + c.name + ' 的参数不是合法 JSON：' + fmtErr(e))
    }
    if (!parsed || typeof parsed !== 'object' || Array.isArray(parsed)) {
      throw new Error('列 ' + c.name + ' 的参数必须是 JSON 对象')
    }
    parsed.name = c.name
    parsed.technique = c.technique
    payload.push(parsed)
  }
  return payload
}

function doTransfer(dry) {
  if (xf.busy) return
  xf.err = ''
  xf.colsErr = ''
  const srcConn = findConn(xf.srcConnId)
  const dstConn = findConn(xf.dstConnId)
  if (!srcConn) { xf.err = '请先选择源连接'; return }
  if (!dstConn) { xf.err = '请先选择目标连接'; return }
  if (!xf.srcSchema || !xf.srcTable) { xf.err = '请先选择源库与源表'; return }
  if (!xf.dstSchema || !xf.dstTable) { xf.err = '请先选择目标库与目标表'; return }
  let columns
  try { columns = buildXferColumns() } catch (e) {
    xf.err = fmtErr(e)
    return
  }
  const maxRows = Number(xf.maxRows)
  if (!isFinite(maxRows) || maxRows < 1 || maxRows > 1000000) { xf.err = 'max_rows 必须在 1..1000000 之间'; return }
  const batchSize = Number(xf.batchSize)
  if (!isFinite(batchSize) || batchSize < 1 || batchSize > 5000) { xf.err = 'batch_size 必须在 1..5000 之间'; return }
  const sampleLim = Number(xf.sampleLimit)
  if (!isFinite(sampleLim) || sampleLim < 0 || sampleLim > 100) { xf.err = 'sample_limit 必须在 0..100 之间'; return }
  const seedTxt = String(xf.seed == null ? '' : xf.seed).trim()
  if (!/^\d+$/.test(seedTxt)) { xf.err = 'seed 必须是非负整数'; return }
  const seed = parseInt(seedTxt, 10)
  const whereVal = String(xf.where || '').trim()
  const run = async () => {
    if (xf.busy) return
    xf.busy = true
    xf.action = dry ? 'preview' : 'run'
    xf.out = { state: 'pending' }
    xf.err = ''
    try {
      const srcCid = await ensureOpen(srcConn)
      if (!alive) return
      const dstCid = await ensureOpen(dstConn)
      if (!alive) return
      const body = {
        source: { connection_id: txt(srcCid), schema: xf.srcSchema, table: xf.srcTable },
        target: { connection_id: txt(dstCid), schema: xf.dstSchema, table: xf.dstTable },
        columns: columns,
        truncate: !!xf.truncate,
        dry_run: !!dry,
        seed: seed,
        batch_size: Math.floor(batchSize),
        sample_limit: Math.floor(sampleLim),
        use_transaction: !!xf.useTx,
        continue_on_error: !!xf.coe,
        max_rows: Math.floor(maxRows)
      }
      if (whereVal) body.where = whereVal
      const j = await maskTransfer(body)
      if (!alive) return
      if (!j || j.ok !== true) {
        const msg = rawErr(j, dry ? '预览脱敏传输失败' : '执行脱敏传输失败')
        xf.err = msg
        xf.out = { state: 'error' }
        mark('__uvLastMaskTransfer', { ok: false, dry_run: !!dry, error: msg })
        toast('脱敏传输失败：' + msg.slice(0, 120), 'i-x')
        return
      }
      xf.out = { state: 'ok', data: j, dry: !!dry }
      mark('__uvLastMaskTransfer', {
        ok: true, dry_run: !!dry,
        source: j.source || null, target: j.target || null,
        rows_read: j.rows_read, rows_written: j.rows_written,
        column_names: j.column_names || [], sample_count: (j.sample || []).length,
        elapsed_ms: j.elapsed_ms
      })
      toast((dry ? '预览完成' : '脱敏传输完成') + '：读取 ' + txt(j.rows_read) + ' 行 · 写入 ' + txt(j.rows_written) + ' 行', 'i-check')
    } catch (e) {
      if (!alive) return
      const msg = fmtErr(e)
      xf.err = msg
      xf.out = { state: 'error' }
      mark('__uvLastMaskTransfer', { ok: false, dry_run: !!dry, error: msg })
      toast('脱敏传输失败：' + msg.slice(0, 100), 'i-x')
    } finally {
      if (alive) { xf.busy = false; xf.action = '' }
    }
  }
  if (dry) { run(); return }
  showConfirm({
    action: '执行脱敏传输',
    title: '确认执行脱敏传输（写库）？',
    target: txt(srcConn.name) + '.' + xf.srcSchema + '.' + xf.srcTable + ' → ' +
      txt(dstConn.name) + '.' + xf.dstSchema + '.' + xf.dstTable,
    message: '将把源表数据脱敏后写入目标表（' + (xf.truncate ? 'truncate=先清空目标表；' : '') +
      'seed=' + seed + '，max_rows=' + Math.floor(maxRows) + '）。会写入/覆盖目标表数据，请确认。',
    okText: '确认执行传输',
    danger: true
  }).then(yes => { if (yes) run() })
}

function keyText(sr) {
  const key = (sr && sr.key && typeof sr.key === 'object' && !Array.isArray(sr.key)) ? sr.key : {}
  const keys = Object.keys(key)
  if (!keys.length) return '—'
  return keys.map(k => k + '=' + fmtVal(key[k])).join(', ')
}

function dbTableCols(t) {
  if (t && Array.isArray(t.columns) && t.columns.length) return t.columns.map(c => txt(c && c.name)).filter(Boolean)
  const sample = (t && Array.isArray(t.sample)) ? t.sample : []
  if (sample.length && sample[0] && sample[0].before && typeof sample[0].before === 'object') {
    return Object.keys(sample[0].before)
  }
  return []
}

function xferSampleCols(j) {
  if (j && Array.isArray(j.column_names) && j.column_names.length) return j.column_names.map(txt)
  const sample = (j && Array.isArray(j.sample)) ? j.sample : []
  if (sample.length && sample[0] && sample[0].before && typeof sample[0].before === 'object') {
    return Object.keys(sample[0].before)
  }
  return []
}

/** 一键扫描按钮：滚动到扫描卡片并聚焦 */
function gotoScanCard() {
  try {
    const el = document.getElementById('mkScanCard')
    if (el && el.scrollIntoView) el.scrollIntoView({ behavior: 'smooth', block: 'start' })
    const inp = document.getElementById('mkScanKw')
    if (inp && inp.focus) inp.focus()
  } catch (e) {}
}

/* ---------- 页签切换 ---------- */
function switchTab(k) {
  activeTab.value = k
  if (k === 'tpl' && tpl.state === 'error') loadTemplates()
  if (k === 'privacy') {
    if (!priv.loaded || priv.state === 'error') loadPrivacy()
    if (sec.state === 'idle' || sec.state === 'error') loadSecurityRoles()
  }
  if (k === 'db' && !dbm.loaded) {
    dbm.loaded = true
    loadDbSchemas()
  }
  if (k === 'xfer' && !xf.loaded) initXfer()
}

/* ---------- 启动 ---------- */
watch(() => conns.value.map(c => c.id).join('|'), () => {
  if (!alive) return
  const c = pickConn()
  if (!c) return
  if (!findConn(tbl.connId)) {
    tbl.connId = c.id
    loadTblSchemas()
  }
  if (!findConn(scan.connId)) {
    scan.connId = c.id
    loadScanSchemas()
  }
  if (!findConn(dbm.connId)) {
    dbm.connId = c.id
    if (dbm.loaded) loadDbSchemas()
  }
  if (!findConn(xf.srcConnId)) {
    xf.srcConnId = c.id
    if (xf.loaded) loadXfSrcSchemas()
  }
  if (!findConn(xf.dstConnId)) {
    xf.dstConnId = c.id
    if (xf.loaded) loadXfDstSchemas()
  }
})

onMounted(() => {
  alive = true
  if (tbl.connId) loadTblSchemas()
  else if (conns.value.length) {
    const c = pickConn()
    if (c) {
      tbl.connId = c.id
      loadTblSchemas()
    }
  }
  if (scan.connId) loadScanSchemas()
  loadTemplates()
  loadProfiles()
})

onBeforeUnmount(() => {
  alive = false
  if (scanQTimer) { clearTimeout(scanQTimer); scanQTimer = null }
  if (dbQTimer) { clearTimeout(dbQTimer); dbQTimer = null }
  tbl.seqS++; tbl.seqT++; tbl.seqC++; tbl.seqRun++
  scan.seqS++; scan.seqT++
  dbm.seqS++; dbm.seqT++
  xf.seqSs++; xf.seqTs++; xf.seqCs++; xf.seqSd++; xf.seqTd++
})
</script>

<template>
  <div class="pane active" :data-tab="tab && tab.id">
    <div class="pane-body">
      <div v-if="!conns.length" class="muted">没有可用的 SQL 连接</div>
      <template v-else>
        <div class="muted" style="font-size:12px;margin-bottom:8px">真实接口 /api/mask/* · /api/privacy · 仅 SQL 连接（Redis / MongoDB 不支持脱敏模板扫描与表脱敏）</div>
        <div class="mod-tabs mk-tabs" style="display:flex;flex-wrap:wrap;gap:6px;margin-bottom:10px">
          <button type="button" class="btn ghost mk-tab" :class="{ on: activeTab === 'table' }" data-k="table" @click="switchTab('table')">
            <svg class="ic" aria-hidden="true"><use href="#i-key"/></svg>表脱敏
          </button>
          <button type="button" class="btn ghost mk-tab" :class="{ on: activeTab === 'tpl' }" data-k="tpl" @click="switchTab('tpl')">
            <svg class="ic" aria-hidden="true"><use href="#i-copy"/></svg>脱敏模板 <span id="mkTplCount" class="dim">{{ tpl.state === 'ready' ? '(' + tpl.items.length + ')' : '' }}</span>
          </button>
          <button type="button" class="btn ghost mk-tab" :class="{ on: activeTab === 'privacy' }" data-k="privacy" @click="switchTab('privacy')">
            <svg class="ic" aria-hidden="true"><use href="#i-lock"/></svg>隐私模式
          </button>
          <button type="button" class="btn ghost mk-tab" :class="{ on: activeTab === 'db' }" data-k="db" @click="switchTab('db')">
            <svg class="ic" aria-hidden="true"><use href="#i-db"/></svg>库脱敏
          </button>
          <button type="button" class="btn ghost mk-tab" :class="{ on: activeTab === 'xfer' }" data-k="xfer" @click="switchTab('xfer')">
            <svg class="ic" aria-hidden="true"><use href="#i-refresh"/></svg>脱敏传输
          </button>
        </div>

        <!-- ================= 表脱敏 ================= -->
        <div id="mkTab-table" v-show="activeTab === 'table'">
          <div class="card">
            <div class="card-h">
              <svg class="ic" aria-hidden="true"><use href="#i-key"/></svg>脱敏现有表
              <span class="muted">POST /api/mask/table</span>
              <span class="spacer"></span>
              <span class="muted">dry_run 只回样本与计数</span>
              <span class="muted" v-if="tbl.schema && tbl.table">{{ tbl.schema }} · {{ tbl.table }}</span>
            </div>
            <div class="card-b">
              <div style="display:flex;gap:10px;flex-wrap:wrap;align-items:flex-end">
                <label class="field">连接
                  <select id="mkConn" class="inp" style="min-width:190px;max-width:100%" :value="tbl.connId" @change="onTblConnChange">
                    <option v-for="c in conns" :key="c.id" :value="c.id">{{ connLabel(c) }}</option>
                  </select>
                </label>
                <label class="field">数据库 / 模式
                  <select id="mkSchema" class="inp" style="min-width:150px;max-width:100%" :value="tbl.schema" @change="onTblSchemaChange">
                    <option v-if="!tbl.schemas.length" value="">{{ tblSchemaPlaceholder }}</option>
                    <option v-for="s in tbl.schemas" :key="s" :value="s">{{ s }}</option>
                  </select>
                </label>
                <label class="field">表
                  <select id="mkTable" class="inp" style="min-width:170px;max-width:100%" :value="tbl.table" @change="onTblTableChange">
                    <option v-if="!tbl.tables.length" value="">{{ tblTablePlaceholder }}</option>
                    <option v-for="t in tbl.tables" :key="t" :value="t">{{ t }}</option>
                  </select>
                </label>
                <button type="button" class="btn ghost" id="mkReload" @click="onTblReload">
                  <svg class="ic" aria-hidden="true"><use href="#i-refresh"/></svg>刷新元数据
                </button>
              </div>
              <div id="mkMetaErr" class="mk-err" :class="{ on: !!tbl.metaErr }">{{ tbl.metaErr }}</div>
              <div class="mk-colwrap" style="margin-top:10px">
                <table class="mini mk-cols">
                  <thead>
                    <tr>
                      <th style="width:44px">启用</th><th>列</th><th>类型</th>
                      <th style="width:210px">脱敏策略</th><th>参数（JSON）</th>
                    </tr>
                  </thead>
                  <tbody id="mkColsBody">
                    <tr v-if="tbl.colsState === 'loading'"><td colspan="5" class="muted">加载列中…</td></tr>
                    <tr v-else-if="tbl.colsState === 'error'"><td colspan="5" class="muted">加载失败</td></tr>
                    <tr v-else-if="!tbl.cols.length"><td colspan="5" class="muted">{{ tbl.table ? '该表没有列' : '请选择表' }}</td></tr>
                    <template v-else>
                      <tr v-for="(c, idx) in tbl.cols" :key="c.name + '|' + idx" :data-idx="idx">
                        <td><input type="checkbox" class="mk-col-on" v-model="c.on"></td>
                        <td class="mono">{{ c.name }}<span v-if="c.pk" class="muted" style="font-size:10px"> PK</span></td>
                        <td class="mono dim" style="font-size:11px">{{ c.type || c.data_type || '' }}</td>
                        <td>
                          <select class="inp mk-tech" style="width:100%" :value="c.technique" @change="onTechChange(c, $event)">
                            <option v-for="x in TECHS" :key="x[0]" :value="x[0]">{{ x[1] }}</option>
                          </select>
                        </td>
                        <td><input class="inp mk-params" :value="c.params" spellcheck="false" @input="c.params = $event.target.value"></td>
                      </tr>
                    </template>
                  </tbody>
                </table>
              </div>
              <div class="muted" style="font-size:11px">参数示例：substitution 字符串 {"category":"string","preserve_first_chars":1,"mask_char":"*"}；variance {"percent":10}；hashing {"algorithm":"sha256","length":8}；nulling {"as_empty":false}；shuffling {}；lookup {"exact":true,"case_sensitive":false,"mapping":[{"from":"a","to":"b"}]}</div>
              <div class="mk-opts">
                <label class="sw"><input type="checkbox" id="mkDry" v-model="tbl.dryRun"> dry_run（只回样本与计数，不写库）</label>
                <label class="sw"><input type="checkbox" id="mkTx" v-model="tbl.useTx"> use_transaction</label>
                <label class="sw"><input type="checkbox" id="mkCoe" v-model="tbl.coe"> continue_on_error</label>
                <label class="field">where<input class="inp" id="mkWhere" v-model="tbl.where" placeholder="可选，如 id > 10" style="width:170px"></label>
                <label class="field">max_rows<input class="inp" id="mkMaxRows" type="number" min="1" max="1000000" v-model="tbl.maxRows" style="width:96px"></label>
                <label class="field">sample_limit<input class="inp" id="mkSampleLim" type="number" min="0" max="100" v-model="tbl.sampleLimit" style="width:80px"></label>
              </div>
              <div id="mkTableErr" class="mk-err" :class="{ on: !!tbl.tableErr }">{{ tbl.tableErr }}</div>
              <div class="preview-actions">
                <button type="button" class="btn ghost" id="mkPreview" :disabled="tbl.busy" @click="doMask(true)">
                  <span v-if="tbl.busy && tbl.action === 'preview'" class="spin"></span>
                  <svg v-else class="ic" aria-hidden="true"><use href="#i-play"/></svg>
                  {{ tbl.busy && tbl.action === 'preview' ? '预览中…' : '预览样本（dry_run）' }}
                </button>
                <button type="button" class="btn ghost" id="mkTableSaveProfile" :disabled="prof.busy" @click="saveCurrentProfile">
                  <span v-if="prof.busy" class="spin"></span>
                  <svg v-else class="ic" aria-hidden="true"><use href="#i-copy"/></svg>
                  {{ prof.busy ? '保存中…' : '保存为 Profile' }}
                </button>
                <button type="button" class="btn run" id="mkRun" :disabled="tbl.busy" @click="doMask(false)">
                  <span v-if="tbl.busy && tbl.action === 'run'" class="spin"></span>
                  <svg v-else class="ic" aria-hidden="true"><use href="#i-key"/></svg>
                  {{ tbl.busy && tbl.action === 'run' ? '脱敏中…' : '执行脱敏（写库）' }}
                </button>
                <button type="button" class="btn ghost" id="mkReset" @click="resetTblOptions">
                  <svg class="ic" aria-hidden="true"><use href="#i-refresh"/></svg>重置选项
                </button>
              </div>
              <div id="mkOut" class="mk-out">
                <div v-if="!tbl.out" class="muted" style="font-size:12px">请选择表并点击「预览样本」。</div>
                <div v-else-if="tbl.out.state === 'pending'" class="muted" style="font-size:12px">请求中…</div>
                <div v-else-if="tbl.out.state === 'error'" class="muted" style="font-size:12px">操作失败，未生成脱敏结果。</div>
                <template v-else-if="tbl.out.state === 'ok'">
                  <div class="mk-summary">
                    <b>{{ tbl.out.dry ? 'dry_run（未写库）' : '已写入' }}</b> · {{ (tbl.out.data.schema || tbl.schema) + '.' + (tbl.out.data.table || tbl.table) }}
                    · 扫描 {{ txt(tbl.out.data.rows_scanned != null ? tbl.out.data.rows_scanned : 0) }} 行
                    · 更新 {{ txt(tbl.out.data.rows_updated != null ? tbl.out.data.rows_updated : 0) }} 行
                    · 样本 {{ (tbl.out.data.sample || []).length }} 行
                    · 后端 {{ txt(tbl.out.data.elapsed_ms != null ? tbl.out.data.elapsed_ms : '?') }} ms
                  </div>
                  <div v-if="tbl.out.data.sample && tbl.out.data.sample.length" class="mk-tblwrap">
                    <table class="mini">
                      <thead>
                        <tr>
                          <th>主键</th>
                          <th v-for="cn in (tbl.out.data.columns || [])" :key="cn">{{ cn }}（原值 → 脱敏）</th>
                        </tr>
                      </thead>
                      <tbody>
                        <tr v-for="(sr, si) in tbl.out.data.sample" :key="si">
                          <td class="mono">{{ keyText(sr) }}</td>
                          <td v-for="cn in (tbl.out.data.columns || [])" :key="cn">
                            <span class="dim">{{ fmtVal(sr.before ? sr.before[cn] : null) }}</span> → <b>{{ fmtVal(sr.after ? sr.after[cn] : null) }}</b>
                          </td>
                        </tr>
                      </tbody>
                    </table>
                  </div>
                  <div v-else class="muted" style="font-size:12px">没有匹配到样本行（可能 where 条件过滤了全部数据）。</div>
                  <div v-if="tbl.out.data.errors && tbl.out.data.errors.length" class="mk-summary" style="color:var(--danger)">
                    逐行错误 {{ tbl.out.data.errors.length }} 条：{{ tbl.out.data.errors.slice(0, 5).join('；') }}
                  </div>
                </template>
              </div>
            </div>
          </div>

          <div class="card" style="margin-top:12px">
            <div class="card-h">
              <svg class="ic" aria-hidden="true"><use href="#i-copy"/></svg>脱敏 Profile
              <span class="muted">GET/POST /api/profiles · POST /api/profiles/delete</span>
              <span class="spacer"></span>
              <span class="muted">{{ prof.loading ? '加载中…' : ('共 ' + prof.items.length + ' 个') }}</span>
            </div>
            <div class="card-b">
              <div id="mkProfErr" class="mk-err" :class="{ on: !!prof.err }">{{ prof.err }}</div>
              <div style="display:flex;gap:10px;flex-wrap:wrap;align-items:flex-end">
                <label class="field">已保存 Profile
                  <select id="mkProfiles" class="inp" style="min-width:190px;max-width:100%" v-model="prof.selected">
                    <option v-if="!prof.items.length" value="">{{ prof.loading ? '加载中…' : '（暂无 Profile）' }}</option>
                    <option v-for="p2 in prof.items" :key="p2.name" :value="p2.name">{{ p2.name }}</option>
                  </select>
                </label>
                <button type="button" class="btn ghost" id="mkProfLoad" @click="loadSelectedProfile">
                  <svg class="ic" aria-hidden="true"><use href="#i-copy"/></svg>载入 Profile
                </button>
                <button type="button" class="btn ghost" id="mkProfDel" @click="deleteSelectedProfile">
                  <svg class="ic" aria-hidden="true"><use href="#i-tr"/></svg>删除 Profile
                </button>
                <label class="field">Profile 名称
                  <input class="inp" id="mkProfName" v-model="prof.name" placeholder="如 mask_users_pii" autocomplete="off" style="width:180px">
                </label>
                <button type="button" class="btn ghost" id="mkSaveProfile" :disabled="prof.busy" @click="saveCurrentProfile">
                  <span v-if="prof.busy" class="spin"></span>
                  <svg v-else class="ic" aria-hidden="true"><use href="#i-copy"/></svg>
                  {{ prof.busy ? '保存中…' : '保存为 Profile' }}
                </button>
              </div>
              <div class="muted" style="font-size:11.5px;margin-top:6px">{{ prof.msg || '保存当前表脱敏配置（列策略、where、事务选项等），供后续载入复用。' }}</div>
            </div>
          </div>
        </div>

        <!-- ================= 脱敏模板 ================= -->
        <div id="mkTab-tpl" v-show="activeTab === 'tpl'">
          <div class="card">
            <div class="card-h">
              <svg class="ic" aria-hidden="true"><use href="#i-copy"/></svg>脱敏模板
              <span class="muted">GET/POST /api/mask/templates · activate · delete</span>
              <span class="spacer"></span>
              <button type="button" class="btn ghost" id="mtScan" @click="gotoScanCard">
                <svg class="ic" aria-hidden="true"><use href="#i-search"/></svg>一键扫描（列名/注释/类型）
              </button>
              <span id="mkTplKpi" class="muted">{{ tpl.state === 'loading' ? '加载中…' : ('共 ' + tpl.items.length + ' 个模板' + (tpl.activeTpl ? ' · 激活模板：' + tpl.activeTpl : ' · 未激活模板')) }}</span>
            </div>
            <div class="card-b">
              <div id="mkTplErr" class="mk-err" :class="{ on: !!tpl.err }">{{ tpl.err }}</div>
              <div class="mk-tblwrap">
                <table class="mini">
                  <thead>
                    <tr><th>模板</th><th>描述</th><th>连接</th><th>库</th><th>表 / 规则</th><th>更新时间</th><th>状态</th><th></th></tr>
                  </thead>
                  <tbody id="mkTplsBody">
                    <tr v-if="tpl.state === 'loading'"><td colspan="8" class="muted">加载中…</td></tr>
                    <tr v-else-if="tpl.state === 'error'"><td colspan="8" class="muted">加载失败</td></tr>
                    <tr v-else-if="!tpl.items.length"><td colspan="8" class="muted">暂无脱敏模板；可在下方「一键扫描」生成并保存。</td></tr>
                    <template v-else>
                      <tr v-for="x in tpl.items" :key="x.name" :data-name="x.name">
                        <td class="mono">{{ x.name }}</td>
                        <td>{{ x.description || '' }}</td>
                        <td class="mono" style="font-size:11px">{{ x.connection_name || x.connection_id || '' }}</td>
                        <td class="mono" style="font-size:11px">{{ x.schema || '' }}</td>
                        <td class="mono">{{ txt(x.tables_count != null ? x.tables_count : 0) }} / {{ txt(x.rules_count != null ? x.rules_count : 0) }}</td>
                        <td class="mono" style="font-size:11px">{{ fmtTime(x.updated_at_ms) }}</td>
                        <td>
                          <span class="badge" :class="(tpl.activeTpl && x.name === tpl.activeTpl) ? 'g' : 'n'">{{ (tpl.activeTpl && x.name === tpl.activeTpl) ? '已激活' : '未激活' }}</span>
                        </td>
                        <td class="right" style="white-space:nowrap">
                          <button type="button" class="btn ghost mk-tpl-edit" :data-name="x.name" @click="openEditTemplate(x)">编辑</button>
                          <button type="button" class="btn ghost mk-tpl-act" :data-name="x.name" :data-on="(tpl.activeTpl === x.name) ? '1' : '0'" :disabled="tpl.actBusy" @click="toggleTemplate(x)">{{ tpl.activeTpl === x.name ? '取消激活' : '激活（强制脱敏）' }}</button>
                          <button type="button" class="btn ghost mk-tpl-del" :data-name="x.name" @click="onDeleteTemplate(x)">删除</button>
                        </td>
                      </tr>
                    </template>
                  </tbody>
                </table>
              </div>
              <div class="preview-actions">
                <button type="button" class="btn ghost" id="mkTplNew" @click="openNewTemplate">
                  <svg class="ic" aria-hidden="true"><use href="#i-plus"/></svg>新建模板
                </button>
                <button type="button" class="btn ghost" id="mkTplRefresh" @click="loadTemplates">
                  <svg class="ic" aria-hidden="true"><use href="#i-refresh"/></svg>刷新模板
                </button>
              </div>
            </div>
          </div>

          <div class="card" id="mkScanCard" style="margin-top:12px">
            <div class="card-h">
              <svg class="ic" aria-hidden="true"><use href="#i-search"/></svg>一键扫描生成模板
              <span class="muted">POST /api/mask/templates/scan</span>
              <span class="spacer"></span>
              <span class="muted">按表/列名/注释/类型识别敏感列</span>
            </div>
            <div class="card-b">
              <div style="display:flex;gap:10px;flex-wrap:wrap;align-items:flex-end">
                <label class="field">连接
                  <select id="mkScanConn" class="inp" style="min-width:190px;max-width:100%" :value="scan.connId" @change="onScanConnChange">
                    <option v-for="c in conns" :key="c.id" :value="c.id">{{ connLabel(c) }}</option>
                  </select>
                </label>
                <label class="field">数据库 / 模式
                  <select id="mkScanSchema" class="inp" style="min-width:150px;max-width:100%" :value="scan.schema" @change="onScanSchemaChange">
                    <option v-if="!scan.schemas.length" value="">{{ scanSchemaPlaceholder }}</option>
                    <option v-for="s in scan.schemas" :key="s" :value="s">{{ s }}</option>
                  </select>
                </label>
                <label class="field">筛选表名
                  <input class="inp" id="mkScanTblQ" placeholder="输入过滤…" autocomplete="off" style="width:170px" @input="onScanQInput">
                </label>
                <button type="button" class="btn ghost" id="mkScanTblAll" @click="scanTblAll">全选当前</button>
                <button type="button" class="btn ghost" id="mkScanTblNone" @click="scanTblNone">清空选择</button>
              </div>
              <div id="mkScanTables" class="mk-scan-tables">
                <div v-if="scanTablesMessage" class="muted">{{ scanTablesMessage }}</div>
                <template v-else>
                  <label v-for="n in scanShownTables" :key="n">
                    <input type="checkbox" class="mk-scan-tbl" :data-name="n" :checked="!!scan.sel[n]" @change="setScanTbl(n, $event.target.checked)">
                    <span :title="n" class="mono">{{ n }}</span>
                  </label>
                  <button v-if="scanFilteredTables.length > scanShownTables.length" type="button" class="btn ghost mk-scan-more" style="grid-column:1/-1" @click="scanShowMore">
                    显示更多（剩余 {{ scanFilteredTables.length - scanShownTables.length }} 个，共 {{ scanFilteredTables.length }} 个）
                  </button>
                </template>
              </div>
              <div class="muted" style="font-size:11px">不勾选 = 扫描整库全部表；勾选后仅扫描所选表</div>
              <div class="mk-opts">
                <label class="field">全局关键词（逗号分隔）<input class="inp" id="mkScanKw" v-model="scan.kw" placeholder="如 phone, 身份证" style="width:190px"></label>
                <label class="field">模板名<input class="inp" id="mkScanName" v-model="scan.name" placeholder="如 web_test_pii" style="width:170px"></label>
                <label class="field">描述<input class="inp" id="mkScanDesc" v-model="scan.desc" placeholder="可选" style="width:180px"></label>
                <label class="sw"><input type="checkbox" id="mkScanSave" v-model="scan.save"> 保存模板</label>
                <label class="sw"><input type="checkbox" id="mkScanActivate" v-model="scan.activate"> 保存后激活</label>
              </div>
              <div id="mkScanErr" class="mk-err" :class="{ on: !!scan.err }">{{ scan.err }}</div>
              <div class="preview-actions">
                <button type="button" class="btn run" id="mkScanRun" :disabled="scan.busy" @click="runScan">
                  <span v-if="scan.busy" class="spin"></span>
                  <svg v-else class="ic" aria-hidden="true"><use href="#i-search"/></svg>
                  {{ scan.busy ? '扫描中…' : '开始扫描' }}
                </button>
              </div>
              <div id="mkScanOut" class="mk-out">
                <div v-if="scan.busy" class="muted" style="font-size:12px">扫描中…</div>
                <div v-else-if="scan.attempted && !scan.res" class="muted" style="font-size:12px">扫描失败，未生成模板。</div>
                <template v-else-if="scan.res">
                  <div class="mk-summary">
                    扫描 {{ txt(scan.res.tables_scanned) }} 表 · 命中 {{ txt(scan.res.tables_matched) }} 表 · 识别敏感列 {{ txt(scan.res.columns_matched) }} 列<template v-if="scan.res.saved"> · 已保存模板 {{ txt(scan.res.name) }}</template>
                  </div>
                  <div v-if="!scan.rules.length" class="muted" style="font-size:12px">未识别到敏感列（可尝试填写全局关键词后重新扫描）。</div>
                  <template v-else>
                    <div class="mk-tblwrap">
                      <table class="mini">
                        <thead>
                          <tr><th style="width:44px">启用</th><th>表.列</th><th>类别</th><th>数据类型</th><th>识别依据</th><th>策略</th></tr>
                        </thead>
                        <tbody>
                          <tr v-for="(rule, idx) in scan.rules" :key="idx" :data-idx="idx">
                            <td><input type="checkbox" class="mk-rule-on" :checked="!!rule.enabled" @change="rule.enabled = $event.target.checked"></td>
                            <td class="mono">{{ txt(rule.table) + '.' + txt(rule.column) }}</td>
                            <td><span class="badge y">{{ txt(rule.category || '—') }}</span></td>
                            <td class="mono dim" style="font-size:11px">{{ txt(rule.data_type || rule.data_class || '') }}</td>
                            <td style="font-size:11px">{{ txt(rule.source || '') }}</td>
                            <td class="mono" style="font-size:11px">{{ txt(rule.technique || '') }}</td>
                          </tr>
                        </tbody>
                      </table>
                    </div>
                    <div class="preview-actions">
                      <button type="button" class="btn run" id="mkScanSaveBtn" :disabled="scan.saveBusy" @click="saveScannedTemplate">
                        <span v-if="scan.saveBusy" class="spin"></span>
                        <svg v-else class="ic" aria-hidden="true"><use href="#i-check"/></svg>
                        {{ scan.saveBusy ? '保存中…' : '保存为模板' }}
                      </button>
                      <span class="muted" style="font-size:11.5px">勾选决定写入模板的规则；未勾选规则不生效。模板名用上方输入框。</span>
                    </div>
                  </template>
                </template>
              </div>
            </div>
          </div>
        </div>

        <!-- ================= 隐私模式 ================= -->
        <div id="mkTab-privacy" v-show="activeTab === 'privacy'">
          <div class="card">
            <div class="card-h">
              <svg class="ic" aria-hidden="true"><use href="#i-lock"/></svg>隐私模式与本地 RBAC
              <span class="muted">/api/privacy · /api/security/*</span>
              <span class="spacer"></span>
              <span id="mkPrivBadge">
                <span v-if="priv.data" class="badge" :class="priv.data.enabled ? 'g' : 'n'">{{ priv.data.enabled ? '已开启' : '关闭' }}</span>
              </span>
            </div>
            <div class="card-b">
              <div id="mkPrivErr" class="mk-err" :class="{ on: !!priv.err }">{{ priv.err }}</div>
              <div id="mkPrivBody">
                <div v-if="priv.state === 'loading' || priv.state === 'idle'" class="muted">加载中…</div>
                <div v-else-if="priv.state === 'error'" class="muted">加载失败</div>
                <div v-else-if="!priv.data" class="muted">暂无数据</div>
                <template v-else>
                  <div style="display:flex;align-items:center;gap:12px;padding:4px 0;flex-wrap:wrap">
                    <label class="sw"><input type="checkbox" id="mkPrivOn" v-model="privOn"> 隐私模式（隐藏真实数据，仅按脱敏模板只读展示）</label>
                    <span class="spacer"></span>
                    <span class="badge" :class="priv.data.enabled ? 'g' : 'n'">{{ priv.data.enabled ? '已开启' : '关闭' }}</span>
                  </div>
                  <div style="display:flex;gap:10px;align-items:flex-end;flex-wrap:wrap;margin-top:8px">
                    <label class="field">激活模板
                      <select id="mkPrivTpl" class="inp" style="min-width:220px;max-width:100%" v-model="privTpl">
                        <option value="">— 未指定模板 —</option>
                        <option v-for="x in tpl.items" :key="x.name" :value="x.name">{{ x.name }}</option>
                      </select>
                    </label>
                    <button type="button" class="btn run" id="mkPrivSave" :disabled="priv.busy" @click="savePrivacySettings">
                      <span v-if="priv.busy" class="spin"></span>
                      <svg v-else class="ic" aria-hidden="true"><use href="#i-check"/></svg>
                      {{ priv.busy ? '保存中…' : '保存隐私模式设置' }}
                    </button>
                    <button type="button" class="btn ghost" id="mkPrivRefresh" @click="loadTemplates(); loadPrivacy(); loadSecurityRoles()">
                      <svg class="ic" aria-hidden="true"><use href="#i-refresh"/></svg>刷新
                    </button>
                  </div>
                  <div class="muted" style="font-size:11.5px;margin-top:6px">开启隐私模式前必须先指定存在的脱敏模板（模板不存在时后端会返回原文错误）。</div>
                  <div id="mkPrivMsg" class="muted" style="font-size:12px;margin-top:6px;white-space:pre-wrap">{{ priv.msg }}</div>
                  <table class="mini" style="margin-top:10px">
                    <tbody>
                      <tr><th style="width:160px">隐私模式</th><td>{{ priv.data.enabled ? '已开启（enabled=true）' : '已关闭（enabled=false）' }}</td></tr>
                      <tr><th>当前激活模板</th><td class="mono">{{ txt(priv.data.template) || '（无）' }}</td></tr>
                      <tr><th>登录认证（auth_enabled）</th><td class="mono">{{ priv.data.auth_enabled ? 'true' : 'false' }}</td></tr>
                      <tr v-if="priv.data.user">
                        <th>当前身份</th>
                        <td class="mono">{{ txt(priv.data.user.username) + ' · ' + txt(priv.data.user.role) }}</td>
                      </tr>
                    </tbody>
                  </table>
                </template>
              </div>
              <div id="mkRbacBlock" style="margin-top:14px">
                <div style="display:flex;align-items:center;gap:8px;flex-wrap:wrap;margin-bottom:6px">
                  <b style="font-size:12px">本地 RBAC 角色权限</b>
                  <span class="muted" style="font-size:11px">GET /api/security/roles</span>
                  <span class="spacer"></span>
                  <span id="mkRbacState" class="muted" style="font-size:11px">{{ sec.state === 'loading' ? '加载中…' : (sec.state === 'ready' ? ('共 ' + sec.roles.length + ' 个角色') : '') }}</span>
                </div>
                <div id="mkRbacErr" class="mk-err" :class="{ on: !!sec.err }">{{ sec.err }}</div>
                <div class="mk-tblwrap">
                  <table class="mini" id="mkRbacTable">
                    <thead>
                      <tr>
                        <th>角色</th><th>data.read</th><th>data.edit</th><th>ddl:create</th>
                        <th>ddl:alter</th><th>ddl:drop</th><th>强制脱敏</th>
                      </tr>
                    </thead>
                    <tbody>
                      <tr v-if="sec.state === 'loading' || sec.state === 'idle'"><td colspan="7" class="muted">加载中…</td></tr>
                      <tr v-else-if="sec.state === 'error'"><td colspan="7" class="muted">加载失败</td></tr>
                      <tr v-else-if="!sec.roles.length"><td colspan="7" class="muted">暂无角色</td></tr>
                      <template v-else>
                        <tr v-for="r in sec.roles" :key="r.role || r.name" :data-role="r.role || r.name">
                          <td class="mono" :title="r.description || ''">{{ r.role || r.name }}</td>
                          <td><span style="color:var(--ok)">✓</span></td>
                          <td><span v-if="roleHas(r, 'data:edit')" style="color:var(--ok)">✓</span><span v-else class="dim">—</span></td>
                          <td><span v-if="roleHas(r, 'ddl:create')" style="color:var(--ok)">✓</span><span v-else class="dim">—</span></td>
                          <td><span v-if="roleHas(r, 'ddl:alter')" style="color:var(--ok)">✓</span><span v-else class="dim">—</span></td>
                          <td><span v-if="roleHas(r, 'ddl:drop')" style="color:var(--ok)">✓</span><span v-else class="dim">—</span></td>
                          <td><span v-if="!roleHas(r, 'data:real')" style="color:var(--ok)">✓</span><span v-else class="dim">—</span></td>
                        </tr>
                      </template>
                    </tbody>
                  </table>
                </div>
                <div class="muted" style="font-size:12px;margin-top:8px">本地账号登录（/api/auth/login）· 自定义角色（/api/security/roles）· 用户管理（/api/security/users）· 改口令（/api/security/password）</div>
              </div>
            </div>
          </div>
        </div>

        <!-- ================= 库脱敏 ================= -->
        <div id="mkTab-db" v-show="activeTab === 'db'">
          <div class="card">
            <div class="card-h">
              <svg class="ic" aria-hidden="true"><use href="#i-db"/></svg>整库脱敏
              <span class="muted">POST /api/mask/database</span>
              <span class="spacer"></span>
              <span class="muted">同盐值跨表一致假名化</span>
            </div>
            <div class="card-b">
              <div style="display:flex;gap:10px;flex-wrap:wrap;align-items:flex-end">
                <label class="field">连接
                  <select class="inp" style="min-width:190px;max-width:100%" :value="dbm.connId" @change="onDbConnChange">
                    <option v-for="c in conns" :key="c.id" :value="c.id">{{ connLabel(c) }}</option>
                  </select>
                </label>
                <label class="field">数据库 / 模式
                  <select class="inp" style="min-width:150px;max-width:100%" :value="dbm.schema" @change="onDbSchemaChange">
                    <option v-if="!dbm.schemas.length" value="">{{ dbSchemaPlaceholder }}</option>
                    <option v-for="s in dbm.schemas" :key="s" :value="s">{{ s }}</option>
                  </select>
                </label>
                <label class="field">筛选表名
                  <input class="inp" placeholder="输入过滤…" autocomplete="off" style="width:170px" @input="onDbQInput">
                </label>
                <button type="button" class="btn ghost" @click="dbTblAll">全选当前</button>
                <button type="button" class="btn ghost" @click="dbTblNone">清空选择</button>
              </div>
              <div id="mkDbTables" class="mk-scan-tables">
                <div v-if="dbTablesMessage" class="muted">{{ dbTablesMessage }}</div>
                <template v-else>
                  <label v-for="n in dbShownTables" :key="n">
                    <input type="checkbox" :data-name="n" :checked="!!dbm.sel[n]" @change="setDbTbl(n, $event.target.checked)">
                    <span :title="n" class="mono">{{ n }}</span>
                  </label>
                  <button v-if="dbFilteredTables.length > dbShownTables.length" type="button" class="btn ghost" style="grid-column:1/-1" @click="dbShowMore">
                    显示更多（剩余 {{ dbFilteredTables.length - dbShownTables.length }} 个，共 {{ dbFilteredTables.length }} 个）
                  </button>
                </template>
              </div>
              <div class="muted" style="font-size:11px">不勾选 = 脱敏整库全部表；勾选后仅脱敏所选表（时间列默认不脱敏）</div>
              <div class="mk-opts">
                <label class="field">salt<input class="inp" v-model="dbm.salt" placeholder="可选盐值" style="width:150px"></label>
                <label class="field">max_rows<input class="inp" type="number" min="1" max="1000000" v-model="dbm.maxRows" style="width:96px"></label>
                <label class="field">sample_limit<input class="inp" type="number" min="0" max="100" v-model="dbm.sampleLimit" style="width:80px"></label>
                <label class="sw"><input type="checkbox" v-model="dbm.autoRules"> auto_rules</label>
                <label class="sw"><input type="checkbox" id="mkDbDry" v-model="dbm.dryRun"> dry_run（只回样本与计数，不写库）</label>
                <label class="sw"><input type="checkbox" v-model="dbm.useTx"> use_transaction</label>
                <label class="sw"><input type="checkbox" v-model="dbm.coe"> continue_on_error</label>
              </div>
              <div id="mkDbMetaErr" class="mk-err" :class="{ on: !!dbm.metaErr }">{{ dbm.metaErr }}</div>
              <div id="mkDbErr" class="mk-err" :class="{ on: !!dbm.err }">{{ dbm.err }}</div>
              <div class="preview-actions">
                <button type="button" class="btn ghost" id="mkDbPreview" :disabled="dbm.busy" @click="doMaskDatabase(true)">
                  <span v-if="dbm.busy && dbm.action === 'preview'" class="spin"></span>
                  <svg v-else class="ic" aria-hidden="true"><use href="#i-play"/></svg>
                  {{ dbm.busy && dbm.action === 'preview' ? '预览中…' : '预览整库脱敏（dry_run）' }}
                </button>
                <button type="button" class="btn run" id="mkDbRun" :disabled="dbm.busy" @click="doMaskDatabase(false)">
                  <span v-if="dbm.busy && dbm.action === 'run'" class="spin"></span>
                  <svg v-else class="ic" aria-hidden="true"><use href="#i-key"/></svg>
                  {{ dbm.busy && dbm.action === 'run' ? '脱敏中…' : '执行整库脱敏（写库）' }}
                </button>
                <button type="button" class="btn ghost" id="mkDbReset" @click="resetDbOptions">
                  <svg class="ic" aria-hidden="true"><use href="#i-refresh"/></svg>重置选项
                </button>
              </div>
              <div id="mkDbOut" class="mk-out">
                <div v-if="!dbm.out" class="muted" style="font-size:12px">请选择库后点击「预览整库脱敏」。</div>
                <div v-else-if="dbm.out.state === 'pending'" class="muted" style="font-size:12px">请求中…</div>
                <div v-else-if="dbm.out.state === 'error'" class="muted" style="font-size:12px">操作失败，未生成脱敏结果。</div>
                <template v-else-if="dbm.out.state === 'ok'">
                  <div class="mk-summary">
                    <b>{{ dbm.out.dry ? 'dry_run（未写库）' : '已写入' }}</b> · {{ dbm.out.data.schema || dbm.schema }}
                    · 表 {{ txt(dbm.out.data.tables_masked != null ? dbm.out.data.tables_masked : 0) }} / {{ txt(dbm.out.data.tables_total != null ? dbm.out.data.tables_total : 0) }}
                    · 跳过 {{ txt(dbm.out.data.tables_skipped != null ? dbm.out.data.tables_skipped : 0) }}
                    · 扫描 {{ txt(dbm.out.data.rows_scanned != null ? dbm.out.data.rows_scanned : 0) }} 行
                    · 更新 {{ txt(dbm.out.data.rows_updated != null ? dbm.out.data.rows_updated : 0) }} 行
                    · 后端 {{ txt(dbm.out.data.elapsed_ms != null ? dbm.out.data.elapsed_ms : '?') }} ms
                  </div>
                  <div v-for="t in (dbm.out.data.tables || [])" :key="t.table" style="margin-top:8px">
                    <div class="mk-summary">
                      <b class="mono">{{ t.table }}</b>
                      <template v-if="t.ok"> · 扫描 {{ txt(t.rows_scanned) }} 行 · 更新 {{ txt(t.rows_updated) }} 行 · {{ txt(t.elapsed_ms) }} ms</template>
                      <span v-else style="color:var(--danger)"> · {{ t.error || t.code || '失败' }}</span>
                    </div>
                    <div v-if="t.ok && t.columns && t.columns.length" style="margin-bottom:4px;display:flex;gap:6px;flex-wrap:wrap">
                      <span v-for="(cc, ci) in t.columns" :key="ci" class="badge y">{{ txt(cc.name) }} · {{ txt(cc.technique) }} / {{ txt(cc.category) }}</span>
                    </div>
                    <div v-if="t.ok && t.sample && t.sample.length" class="mk-tblwrap">
                      <table class="mini">
                        <thead>
                          <tr>
                            <th>#</th>
                            <th v-for="cn in dbTableCols(t)" :key="cn">{{ cn }}（原值 → 脱敏）</th>
                          </tr>
                        </thead>
                        <tbody>
                          <tr v-for="(sr, si) in t.sample" :key="si">
                            <td class="mono">{{ si + 1 }}</td>
                            <td v-for="cn in dbTableCols(t)" :key="cn">
                              <span class="dim">{{ fmtVal(sr.before ? sr.before[cn] : null) }}</span> → <b>{{ fmtVal(sr.after ? sr.after[cn] : null) }}</b>
                            </td>
                          </tr>
                        </tbody>
                      </table>
                    </div>
                    <div v-else-if="t.ok" class="muted" style="font-size:12px">没有匹配到样本行。</div>
                    <div v-if="t.errors && t.errors.length" class="mk-summary" style="color:var(--danger)">
                      逐行错误 {{ t.errors.length }} 条：{{ t.errors.slice(0, 5).join('；') }}
                    </div>
                  </div>
                </template>
              </div>
            </div>
          </div>
        </div>

        <!-- ================= 脱敏传输 ================= -->
        <div id="mkTab-xfer" v-show="activeTab === 'xfer'">
          <div class="card">
            <div class="card-h">
              <svg class="ic" aria-hidden="true"><use href="#i-refresh"/></svg>脱敏传输到另一个库
              <span class="muted">POST /api/mask/transfer</span>
            </div>
            <div class="card-b">
              <div style="display:flex;gap:10px;flex-wrap:wrap;align-items:flex-end">
                <label class="field">源连接
                  <select class="inp" style="min-width:160px;max-width:100%" :value="xf.srcConnId" @change="onXfSrcConnChange">
                    <option v-for="c in conns" :key="c.id" :value="c.id">{{ connLabel(c) }}</option>
                  </select>
                </label>
                <label class="field">源库 / 模式
                  <select class="inp" style="min-width:130px;max-width:100%" :value="xf.srcSchema" @change="onXfSrcSchemaChange">
                    <option v-if="!xf.srcSchemas.length" value="">{{ xfSrcSchemaPlaceholder }}</option>
                    <option v-for="s in xf.srcSchemas" :key="s" :value="s">{{ s }}</option>
                  </select>
                </label>
                <label class="field">源表
                  <select class="inp" style="min-width:150px;max-width:100%" :value="xf.srcTable" @change="onXfSrcTableChange">
                    <option v-if="!xf.srcTables.length" value="">{{ xfSrcTablePlaceholder }}</option>
                    <option v-for="t in xf.srcTables" :key="t" :value="t">{{ t }}</option>
                  </select>
                </label>
                <span class="muted" style="padding-bottom:4px">→</span>
                <label class="field">目标连接
                  <select class="inp" style="min-width:160px;max-width:100%" :value="xf.dstConnId" @change="onXfDstConnChange">
                    <option v-for="c in conns" :key="c.id" :value="c.id">{{ connLabel(c) }}</option>
                  </select>
                </label>
                <label class="field">目标库 / 模式
                  <select class="inp" style="min-width:130px;max-width:100%" :value="xf.dstSchema" @change="onXfDstSchemaChange">
                    <option v-if="!xf.dstSchemas.length" value="">{{ xfDstSchemaPlaceholder }}</option>
                    <option v-for="s in xf.dstSchemas" :key="s" :value="s">{{ s }}</option>
                  </select>
                </label>
                <label class="field">目标表
                  <select class="inp" style="min-width:150px;max-width:100%" :value="xf.dstTable" @change="onXfDstTableChange">
                    <option v-if="!xf.dstTables.length" value="">{{ xfDstTablePlaceholder }}</option>
                    <option v-for="t in xf.dstTables" :key="t" :value="t">{{ t }}</option>
                  </select>
                </label>
              </div>
              <div class="mk-err" :class="{ on: !!xf.metaErr }" style="display:block;margin:6px 0 0" v-show="!!xf.metaErr">{{ xf.metaErr }}</div>
              <div class="mk-opts" style="margin-top:10px">
                <label class="field">where<input class="inp" v-model="xf.where" placeholder="可选，如 status = 'active'" style="width:170px"></label>
                <label class="field">seed<input class="inp" v-model="xf.seed" style="width:80px"></label>
                <label class="field">batch_size<input class="inp" type="number" min="1" max="5000" v-model="xf.batchSize" style="width:86px"></label>
                <label class="field">sample_limit<input class="inp" type="number" min="0" max="100" v-model="xf.sampleLimit" style="width:86px"></label>
                <label class="field">max_rows<input class="inp" type="number" min="1" max="1000000" v-model="xf.maxRows" style="width:96px"></label>
                <label class="sw"><input type="checkbox" id="mkXfTruncate" v-model="xf.truncate"> truncate 目标表</label>
                <label class="sw"><input type="checkbox" id="mkXfDry" v-model="xf.dryRun"> dry_run</label>
                <label class="sw"><input type="checkbox" v-model="xf.useTx"> use_transaction</label>
                <label class="sw"><input type="checkbox" v-model="xf.coe"> continue_on_error</label>
              </div>
              <div class="mk-colwrap" style="margin-top:10px">
                <table class="mini mk-cols">
                  <thead>
                    <tr>
                      <th style="width:44px">启用</th><th>源列</th><th>类型</th>
                      <th style="width:200px">脱敏策略</th><th>参数（JSON）</th>
                    </tr>
                  </thead>
                  <tbody>
                    <tr v-if="xf.colsState === 'loading'"><td colspan="5" class="muted">加载源表列中…</td></tr>
                    <tr v-else-if="xf.colsState === 'error'"><td colspan="5" class="muted">加载失败</td></tr>
                    <tr v-else-if="!xf.srcCols.length"><td colspan="5" class="muted">{{ xf.srcTable ? '该表没有列' : '请选择源表' }}</td></tr>
                    <template v-else>
                      <tr v-for="(c, idx) in xf.srcCols" :key="c.name + '|' + idx" :data-idx="idx">
                        <td><input type="checkbox" v-model="c.on"></td>
                        <td class="mono">{{ c.name }}<span v-if="c.pk" class="muted" style="font-size:10px"> PK</span></td>
                        <td class="mono dim" style="font-size:11px">{{ c.type || c.data_type || '' }}</td>
                        <td>
                          <select class="inp" style="width:100%" :value="c.technique" @change="onXfTechChange(c, $event)">
                            <option v-for="x in TECHS" :key="x[0]" :value="x[0]">{{ x[1] }}</option>
                          </select>
                        </td>
                        <td><input class="inp mk-params" :value="c.params" spellcheck="false" @input="c.params = $event.target.value"></td>
                      </tr>
                    </template>
                  </tbody>
                </table>
              </div>
              <div class="muted" style="font-size:11px">未勾选的列按原值复制；目标表必须包含源表全部列名（不会自动建表）。</div>
              <div id="mkXfColsErr" class="mk-err" :class="{ on: !!xf.colsErr }">{{ xf.colsErr }}</div>
              <div id="mkXfErr" class="mk-err" :class="{ on: !!xf.err }">{{ xf.err }}</div>
              <div class="preview-actions">
                <button type="button" class="btn ghost" id="mkXfPreview" :disabled="xf.busy" @click="doTransfer(true)">
                  <span v-if="xf.busy && xf.action === 'preview'" class="spin"></span>
                  <svg v-else class="ic" aria-hidden="true"><use href="#i-play"/></svg>
                  {{ xf.busy && xf.action === 'preview' ? '预览中…' : '预览脱敏传输（dry_run）' }}
                </button>
                <button type="button" class="btn run" id="mxRun" :disabled="xf.busy" @click="doTransfer(!!xf.dryRun)">
                  <span v-if="xf.busy && xf.action === 'run'" class="spin"></span>
                  <svg v-else class="ic" aria-hidden="true"><use href="#i-refresh"/></svg>
                  {{ xf.busy && xf.action === 'run' ? '传输中…' : (xf.dryRun ? '执行脱敏传输' : '执行脱敏传输（写库）') }}
                </button>
                <button type="button" class="btn ghost" id="mkXfReset" @click="resetXferOptions">
                  <svg class="ic" aria-hidden="true"><use href="#i-refresh"/></svg>重置选项
                </button>
              </div>
              <div id="mxOut" class="mk-out">
                <div v-if="!xf.out" class="muted" style="font-size:12px">请选择源表与目标表后点击「预览脱敏传输」。</div>
                <div v-else-if="xf.out.state === 'pending'" class="muted" style="font-size:12px">请求中…</div>
                <div v-else-if="xf.out.state === 'error'" class="muted" style="font-size:12px">操作失败，未生成脱敏传输结果。</div>
                <template v-else-if="xf.out.state === 'ok'">
                  <div class="mk-summary">
                    <b>{{ xf.out.dry ? 'dry_run（未写库）' : '已写入' }}</b> ·
                    {{ (xf.out.data.source && (xf.out.data.source.schema + '.' + xf.out.data.source.table)) || '' }} →
                    {{ (xf.out.data.target && (xf.out.data.target.schema + '.' + xf.out.data.target.table)) || '' }}
                    · 读取 {{ txt(xf.out.data.rows_read != null ? xf.out.data.rows_read : 0) }} 行
                    · 写入 {{ txt(xf.out.data.rows_written != null ? xf.out.data.rows_written : 0) }} 行
                    · 样本 {{ (xf.out.data.sample || []).length }} 行
                    · 后端 {{ txt(xf.out.data.elapsed_ms != null ? xf.out.data.elapsed_ms : '?') }} ms
                  </div>
                  <div v-if="xf.out.data.sample && xf.out.data.sample.length" class="mk-tblwrap">
                    <table class="mini">
                      <thead>
                        <tr>
                          <th v-for="cn in xferSampleCols(xf.out.data)" :key="cn">{{ cn }}（原值 → 脱敏）</th>
                        </tr>
                      </thead>
                      <tbody>
                        <tr v-for="(sr, si) in xf.out.data.sample" :key="si">
                          <td v-for="cn in xferSampleCols(xf.out.data)" :key="cn">
                            <span class="dim">{{ fmtVal(sr.before ? sr.before[cn] : null) }}</span> → <b>{{ fmtVal(sr.after ? sr.after[cn] : null) }}</b>
                          </td>
                        </tr>
                      </tbody>
                    </table>
                  </div>
                  <div v-else class="muted" style="font-size:12px">没有匹配到样本行（可能 where 条件过滤了全部数据）。</div>
                  <div v-if="xf.out.data.errors && xf.out.data.errors.length" class="mk-summary" style="color:var(--danger)">
                    逐行错误 {{ xf.out.data.errors.length }} 条：{{ xf.out.data.errors.slice(0, 5).join('；') }}
                  </div>
                </template>
              </div>
            </div>
          </div>
        </div>
      </template>
    </div>

    <!-- ================= 二次确认弹窗 ================= -->
    <div v-if="confirmState.open" class="modal-backdrop" id="confirmModal" style="z-index:260" @click.self="closeConfirm(false)">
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

    <!-- ================= 模板新建 / 编辑弹窗 ================= -->
    <div v-if="ed.open" class="modal-backdrop" id="mkTplEditModal" style="z-index:420" @click.self="ed.open = false">
      <div class="modal" style="width:760px" role="dialog" aria-modal="true" :aria-label="ed.mode === 'edit' ? '编辑脱敏模板' : '新建脱敏模板'">
        <div class="modal-h">
          <svg class="ic" aria-hidden="true"><use href="#i-copy"/></svg>
          <span>{{ ed.mode === 'edit' ? '编辑脱敏模板' : '新建脱敏模板' }}</span>
          <span class="spacer"></span>
          <button type="button" class="icon-btn" title="关闭" @click="ed.open = false">
            <svg class="ic" aria-hidden="true"><use href="#i-x"/></svg>
          </button>
        </div>
        <div class="modal-b">
          <div id="mkEdErr" class="mk-err" :class="{ on: !!ed.err }">{{ ed.err }}</div>
          <div v-if="ed.loading" class="muted" style="font-size:12px">加载模板中…</div>
          <template v-else>
            <div style="display:grid;grid-template-columns:repeat(auto-fit,minmax(180px,1fr));gap:10px">
              <label class="field">模板名（name）
                <input class="inp" v-model="ed.name" :disabled="ed.mode === 'edit'" placeholder="如 web_test_pii" autocomplete="off">
              </label>
              <label class="field">描述（description）
                <input class="inp" v-model="ed.description" placeholder="可选">
              </label>
              <label class="field">连接
                <select class="inp" :value="ed.connId" @change="onEdConnChange">
                  <option v-for="c in conns" :key="c.id" :value="c.id">{{ connLabel(c) }}</option>
                </select>
              </label>
              <label class="field">数据库 / 模式（schema）
                <input class="inp" v-model="ed.schema" list="mkEdSchemaList" placeholder="如 devdb">
                <datalist id="mkEdSchemaList">
                  <option v-for="s in ed.schemaOptions" :key="s" :value="s"></option>
                </datalist>
              </label>
              <label class="field">salt（盐值）
                <input class="inp" v-model="ed.salt" placeholder="可选，同盐值保持一致假名">
              </label>
              <label class="field">全局关键词（逗号分隔）
                <input class="inp" v-model="ed.keywordsText" placeholder="如 phone, 身份证">
              </label>
            </div>
            <div>
              <div style="display:flex;align-items:center;gap:8px;margin-bottom:6px">
                <span class="muted" style="font-size:12px">规则（{{ ed.rules.length }}）</span>
                <span class="spacer"></span>
                <button type="button" class="btn ghost" style="padding:0 8px;height:24px" @click="addEditorRule">+ 添加规则</button>
              </div>
              <div style="overflow-x:auto">
                <table class="mini">
                  <thead>
                    <tr><th style="min-width:120px">表</th><th style="min-width:120px">列</th><th style="min-width:110px">类别</th><th style="min-width:120px">策略</th><th style="width:52px">启用</th><th style="width:64px"></th></tr>
                  </thead>
                  <tbody>
                    <tr v-if="!ed.rules.length"><td colspan="6" class="muted">暂无规则；可点击「添加规则」手动配置，或使用「一键扫描生成模板」。</td></tr>
                    <template v-else>
                      <tr v-for="(r, ri) in ed.rules" :key="ri">
                        <td><input class="inp" v-model="r.table" style="width:100%"></td>
                        <td><input class="inp" v-model="r.column" style="width:100%"></td>
                        <td>
                          <select class="inp" v-model="r.category" style="width:100%">
                            <option v-for="cat in TEMPLATE_CATEGORIES" :key="cat" :value="cat">{{ cat }}</option>
                          </select>
                        </td>
                        <td>
                          <select class="inp" v-model="r.technique" style="width:100%">
                            <option v-for="rt in RULE_TECHS" :key="rt" :value="rt">{{ rt }}</option>
                          </select>
                        </td>
                        <td><input type="checkbox" v-model="r.enabled"></td>
                        <td class="right"><button type="button" class="btn ghost" @click="removeEditorRule(ri)">删除</button></td>
                      </tr>
                    </template>
                  </tbody>
                </table>
              </div>
            </div>
            <div class="muted" style="font-size:11.5px">保存走 POST /api/mask/templates，由后端 normalize_mask_template 校验：technique 仅 pseudonymize / nulling，category 为内置类别。</div>
          </template>
        </div>
        <div class="modal-f">
          <button type="button" class="btn ghost" @click="ed.open = false">取消</button>
          <span class="spacer"></span>
          <button type="button" class="btn run" :disabled="ed.busy || ed.loading" @click="saveEditor">
            <span v-if="ed.busy" class="spin"></span>
            <svg v-else class="ic" aria-hidden="true"><use href="#i-check"/></svg>
            {{ ed.busy ? '保存中…' : '保存模板' }}
          </button>
        </div>
      </div>
    </div>
  </div>
</template>

<style>
.mk-colwrap{overflow:auto;max-width:100%}
.mk-cols{min-width:640px}
.mk-cols .mk-params{width:100%;min-width:170px;font-family:var(--font-mono);font-size:11px}
.mk-opts{display:flex;gap:10px;flex-wrap:wrap;align-items:flex-end;margin-top:10px}
.mk-opts .field{min-width:100px}
.mk-err{color:var(--danger);font-size:12px;white-space:pre-wrap;display:none;margin:8px 0}
.mk-err.on{display:block}
.mk-out{margin-top:10px}
.mk-summary{font-size:12px;color:var(--fg-muted);margin:6px 0}
.mk-tblwrap{overflow:auto;max-width:100%}
.mk-scan-tables{display:grid;grid-template-columns:repeat(auto-fill,minmax(170px,1fr));gap:2px 10px;max-height:190px;overflow:auto;border:1px solid var(--border);border-radius:8px;padding:8px;margin:6px 0;background:var(--bg)}
.mk-scan-tables label{display:flex;gap:6px;align-items:center;font-size:12px;padding:2px 4px;border-radius:6px;cursor:pointer;min-width:0}
.mk-scan-tables label span{overflow:hidden;text-overflow:ellipsis;white-space:nowrap;flex:1;min-width:0}
@media(max-width:640px){.mk-scan-tables{grid-template-columns:1fr 1fr}}
</style>
