<script setup>
import { reactive, computed, ref, watch, nextTick, onMounted, onBeforeUnmount } from 'vue'
import { S, activeConn, ensureOpen, toast, askConfirm } from '../../../store'
import {
  txt, fmtTime, rawErr, fmtErr, isSqlConn, connLabel,
  schemaNames, defaultSchema, normalizeModel, normalizeItem, modelSchemaOf, statsOf,
  fetchModels, fetchModel, saveModel, deleteModel, reverseModel, forwardModel, fetchSchemas,
  autoLayoutPositions, columnRowOffset, buildGraph,
  addForeignKeyLine, removeForeignKeyLine, tableColumnFlags
} from './models/modelsApi'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

let alive = true
let started = false
let filterTimer = null
const seqs = {
  schema: 0, list: 0, detail: 0, fwd: 0, rev: 0, save: 0, del: 0, new: 0
}

/* ---------- 连接（仅 SQL 连接） ---------- */
const conns = computed(() => {
  const base = (S.connections || []).filter(c => c && c.id && isSqlConn(c))
  if (props.conn && props.conn.id && isSqlConn(props.conn) && !base.some(c => c.id === props.conn.id)) {
    return base.concat([props.conn])
  }
  return base
})

function findConn(id, list) {
  if (!id) return null
  const arr = list || conns.value
  for (let i = 0; i < arr.length; i++) {
    if (arr[i] && arr[i].id === id) return arr[i]
  }
  return null
}

/* ---------- 状态（参考页挂在 tab._mdReal，切换模块再回来时保留） ---------- */
function makeState() {
  return {
    connId: '', schema: '', schemas: [], schemaLoadedFor: '', schemaBusy: false, schemaErr: '',
    models: [], modelsLoaded: false, modelsBusy: false, modelsErr: '',
    filter: '',
    selName: '', current: null, currentName: '', currentIsPreview: false, _previewModel: null,
    detailBusy: false, detailErr: '',
    reverseBusy: false,
    fwdBusy: false, applyBusy: false, saveBusy: false, delBusy: false, delName: '', newBusy: false,
    editName: '', editNameFor: '',
    fwd: null,
    errMsg: '',
    viewMode: 'cards',
    positions: {},
    selectedEdge: ''
  }
}

const tabCtxRev = (props.tab && props.tab.__ctxRev) || 0
let st
try {
  if (props.tab && props.tab._mdReal && typeof props.tab._mdReal === 'object' &&
      props.tab._mdReal.__ctxRev === tabCtxRev &&
      'connId' in props.tab._mdReal && Array.isArray(props.tab._mdReal.models)) {
    st = props.tab._mdReal
  }
} catch (e) {}
if (!st) {
  st = reactive(makeState())
  st.__ctxRev = tabCtxRev
  try { if (props.tab) props.tab._mdReal = st } catch (e) {}
}

/* 恢复时清理上一实例遗留的忙碌态 */
st.schemaBusy = false
st.modelsBusy = false
st.detailBusy = false
st.reverseBusy = false
st.fwdBusy = false
st.applyBusy = false
st.saveBusy = false
st.delBusy = false
st.delName = ''
st.newBusy = false
if (!Array.isArray(st.models)) st.models = []
if (!Array.isArray(st.schemas)) st.schemas = []
if (!st.positions || typeof st.positions !== 'object') st.positions = {}

const revName = ref('')
const filterInput = ref(txt(st.filter))
const newNameRef = ref(null)

const newModal = reactive({ open: false, name: '', schema: '', error: '' })

/* ---------- 画布交互状态 ---------- */
const canvasInnerRef = ref(null)
const drag = reactive({ type: '', key: '', colName: '', startX: 0, startY: 0, origX: 0, origY: 0 })
const canvasState = reactive({ hoverKey: '', cursorX: 0, cursorY: 0, active: false })

/* ---------- 派生数据 ---------- */
const curModel = computed(() => {
  const c = st.current
  if (!c || !c.model || typeof c.model !== 'object') return { schema: '', tables: [] }
  return c.model
})
const modelTables = computed(() => {
  const m = curModel.value
  return Array.isArray(m.tables) ? m.tables : []
})
const curSchema = computed(() => modelSchemaOf(curModel.value))
const curStats = computed(() => statsOf(curModel.value))
const detailTitle = computed(() =>
  st.currentIsPreview ? '临时逆向模型' : (txt(st.current && st.current.name) || txt(st.currentName) || '（未命名模型）')
)
const currentKey = computed(() => st.currentIsPreview ? '__preview' : ('saved:' + txt(st.currentName)))
const busyDelCurrent = computed(() => st.delBusy && st.delName === st.currentName)
const fwdDisabled = computed(() => !!(st.fwdBusy || st.applyBusy || !st.current || !findConn(st.connId)))
const hasConn = computed(() => !!findConn(st.connId))
const revDisabled = computed(() => !!(st.reverseBusy || !hasConn.value || st.schemaBusy || !st.schema))
const revTitle = computed(() => {
  if (st.reverseBusy) return '正在逆向生成…'
  if (!hasConn.value) return '请先选择 SQL 连接'
  if (st.schemaBusy) return '正在加载数据库 / 模式…'
  if (!st.schema) return '请先选择数据库 / 模式'
  const nm = txt(revName.value).trim()
  return nm ? ('从数据库逆向生成模型并保存为「' + nm + '」') : '从数据库逆向生成模型（未填保存名称则只生成不保存）'
})
const fwdTitle = computed(() => {
  if (st.fwdBusy) return '正在生成正向 SQL…'
  if (st.applyBusy) return '正在执行 DDL…'
  if (!st.current) return '请先选择或生成模型'
  if (!hasConn.value) return '请先选择 SQL 连接'
  return '按当前连接方言生成 CREATE TABLE / INDEX / 外键 SQL'
})
const fwdSqlText = computed(() => {
  const f = st.fwd
  if (!f || !Array.isArray(f.sql)) return ''
  return f.sql.map(stmt => txt(stmt)).join('\n\n')
})
const schemaLoading = computed(() =>
  !!(st.schemaBusy || (st.connId && st.schemaLoadedFor !== st.connId && !st.schemaErr))
)

const filteredModels = computed(() => {
  const filter = txt(st.filter).trim().toLowerCase()
  return st.models.filter(it => !filter || it.name.toLowerCase().indexOf(filter) >= 0)
})
const visibleModels = computed(() => filteredModels.value.slice(0, 200))
const modelsCountText = computed(() => {
  if (!st.modelsLoaded) return ''
  return st.models.length + ' 个模型' + (st.models.length > 200 ? '（仅显示前 200 个）' : '')
})

const tableCards = computed(() => {
  const tables = modelTables.value
  return tables.slice(0, 200).map((tb, idx) => {
    tb = tb || {}
    const cols = Array.isArray(tb.columns) ? tb.columns : []
    const pkSet = {}
    if (Array.isArray(tb.primary_key)) tb.primary_key.forEach(x => { pkSet[txt(x).toUpperCase()] = true })
    const indexes = Array.isArray(tb.indexes) ? tb.indexes : []
    const fks = Array.isArray(tb.foreign_keys) ? tb.foreign_keys : []
    const flags = tableColumnFlags(tb)
    return {
      key: (txt(tb.schema) || '') + '|' + txt(tb.name) + '|' + idx,
      name: txt(tb.name) || ('（未命名表 #' + (idx + 1) + '）'),
      schema: txt(tb.schema),
      comment: txt(tb.comment),
      colCount: cols.length,
      totalCols: cols.length,
      columns: cols.slice(0, 300).map(c => {
        c = c || {}
        const cn = txt(c.name)
        return {
          name: cn,
          type: txt(c.type),
          isPk: !!c.primary_key || !!pkSet[cn.toUpperCase()],
          auto: !!c.auto_increment,
          isNotNull: c.nullable === false,
          fk: flags.fk[cn.toLowerCase()] || '',
          unique: !!flags.unique[cn.toLowerCase()],
          def: (c.default !== undefined && c.default !== null && String(c.default) !== '') ? txt(c.default) : '',
          comment: (c.comment !== undefined && c.comment !== null && String(c.comment) !== '') ? txt(c.comment) : ''
        }
      }),
      indexes: indexes.map(ix => {
        ix = ix || {}
        return {
          name: txt(ix.name),
          columns: Array.isArray(ix.columns) ? ix.columns.map(txt) : [],
          unique: !!ix.unique
        }
      }),
      fks: fks.map(fk => {
        fk = fk || {}
        const fc = Array.isArray(fk.columns) ? fk.columns.map(txt) : []
        const rc = Array.isArray(fk.ref_columns) ? fk.ref_columns.map(txt) : []
        const ref = (fk.ref_schema ? txt(fk.ref_schema) + '.' : '') + txt(fk.ref_table) + '(' + rc.join(', ') + ')'
        return {
          name: txt(fk.name),
          cols: fc,
          ref,
          onDelete: txt(fk.on_delete) || '—'
        }
      })
    }
  })
})

const graphKey = computed(() => currentKey.value)
const graph = computed(() => buildGraph(curModel.value, st.positions[graphKey.value], curSchema.value))
const innerW = computed(() => {
  let w = 900
  graph.value.nodes.forEach(n => { w = Math.max(w, n.x + n.width + 40) })
  return w
})
const innerH = computed(() => {
  let h = 420
  graph.value.nodes.forEach(n => { h = Math.max(h, n.y + n.height + 40) })
  return h
})
const selectedEdgeObj = computed(() => {
  if (!st.selectedEdge) return null
  return graph.value.edges.find(e => e.id === st.selectedEdge) || null
})

const tempLink = computed(() => {
  if (drag.type !== 'link' || !st.current) return null
  const g = graph.value
  const src = g.nodes.find(n => n.key === drag.key)
  if (!src) return null
  const x1 = src.x + src.width
  const y1 = src.y + (drag.colName ? columnRowOffset(src.table, drag.colName) : src.height / 2)
  let x2 = canvasState.cursorX
  let y2 = canvasState.cursorY
  const hover = canvasState.hoverKey ? g.nodes.find(n => n.key === canvasState.hoverKey) : null
  if (hover) {
    x2 = hover.x
    y2 = hover.y + hover.height / 2
  }
  return {
    x1, y1, x2, y2,
    label: hover ? ('连到 ' + hover.name) : '',
    hintX: canvasState.cursorX,
    hintY: canvasState.cursorY
  }
})

/* ---------- 小工具 ---------- */
function markModel(info) {
  try {
    window.__uvLastModel = Object.assign({ at: Date.now() }, info || {})
  } catch (e) {}
}
function markForward(info) {
  try {
    window.__uvLastModelForward = Object.assign({ at: Date.now() }, info || {})
  } catch (e) {}
}
function tableCount(it) {
  return (it && it.model && Array.isArray(it.model.tables)) ? it.model.tables.length : 0
}

/* ---------- 初始化 / 连接 ---------- */
function initConn() {
  const list = conns.value
  if (!list.length) return
  let chosen = st.connId ? findConn(st.connId, list) : null
  if (!chosen) {
    const act = activeConn()
    const cand = (props.conn && isSqlConn(props.conn)) ? props.conn : (isSqlConn(act) ? act : null)
    chosen = (cand && list.find(c => c.id === cand.id)) || list[0]
  }
  if (!st.connId || !findConn(st.connId, list)) {
    st.connId = chosen.id
    st.schema = ''
    st.schemaLoadedFor = ''
    st.schemas = []
  }
}

function onConnChange() {
  st.schema = ''
  st.schemas = []
  st.schemaLoadedFor = ''
  st.schemaErr = ''
  st.errMsg = ''
  loadSchemas()
}

/* ---------- 数据库 / 模式 ---------- */
async function loadSchemas() {
  if (!alive) return
  const conn = findConn(st.connId)
  if (!conn) {
    st.schemas = []
    st.schema = ''
    st.schemaLoadedFor = ''
    return
  }
  const my = ++seqs.schema
  st.schemaBusy = true
  st.schemaErr = ''
  try {
    const cid = await ensureOpen(conn)
    if (!alive || my !== seqs.schema) return
    const j = await fetchSchemas(cid)
    if (!alive || my !== seqs.schema) return
    st.schemaBusy = false
    let names = []
    let ok = true
    let errMsg = ''
    if (Array.isArray(j)) {
      names = schemaNames(j)
    } else if (j && j.ok === false) {
      ok = false
      errMsg = rawErr(j, '加载数据库列表失败')
    } else if (j && j.ok === true) {
      names = schemaNames(j.schemas || j.items || [])
    } else {
      ok = false
      errMsg = rawErr(j, '加载数据库列表失败')
    }
    if (!ok) {
      st.schemas = []
      st.schema = ''
      st.schemaLoadedFor = ''
      st.schemaErr = errMsg
      st.errMsg = '加载数据库列表失败：' + errMsg
      return
    }
    st.schemas = names
    st.schemaLoadedFor = conn.id
    if (st.errMsg && st.errMsg.indexOf('加载数据库列表失败') === 0) st.errMsg = ''
    const prev = st.schema
    st.schema = (prev && names.indexOf(prev) >= 0) ? prev : defaultSchema(conn, Array.isArray(j) ? j : (j.schemas || j.items || names), S.treeCurDb)
  } catch (e) {
    if (!alive || my !== seqs.schema) return
    st.schemaBusy = false
    st.schemas = []
    st.schema = ''
    st.schemaLoadedFor = ''
    st.schemaErr = fmtErr(e)
    st.errMsg = '加载数据库列表失败：' + st.schemaErr
  }
}

/* ---------- 模型列表 ---------- */
async function loadModels(opts = {}) {
  if (!alive) return
  const record = !opts.skipRecord
  const my = ++seqs.list
  st.modelsBusy = true
  st.modelsErr = ''
  try {
    const j = await fetchModels()
    if (!alive || my !== seqs.list) return
    st.modelsBusy = false
    if (!j || j.ok !== true) {
      const msg = rawErr(j, '加载模型列表失败')
      st.modelsErr = msg
      st.modelsLoaded = false
      if (record) markModel({ op: 'list', ok: false, error: msg })
      toast('加载模型列表失败：' + msg.slice(0, 120), 'i-x')
      return
    }
    const arr = Array.isArray(j.items) ? j.items : []
    st.models = arr.map(normalizeItem).filter(x => x && x.name)
    st.modelsLoaded = true
    if (record) markModel({ op: 'list', ok: true, count: st.models.length })
    const exists = n => st.models.some(x => x.name === n)
    let target = ''
    let doSelect = false
    if (opts.select) {
      target = opts.select
      doSelect = true
      st.selName = target
    } else if (st.currentIsPreview && st.current) {
      doSelect = false
    } else if (st.selName && exists(st.selName)) {
      if (!st.current || st.currentName !== st.selName || st.currentIsPreview) {
        target = st.selName
        doSelect = true
      }
    } else if (st.selName && !exists(st.selName)) {
      st.current = null
      st.currentName = ''
      st.selName = ''
      st.currentIsPreview = false
      st._previewModel = null
      st.fwd = null
      st.editName = ''
      st.editNameFor = ''
      st.selectedEdge = ''
      if (st.models.length) {
        target = st.models[0].name
        doSelect = true
      }
    } else if (!st.selName && st.models.length && !st.current) {
      target = st.models[0].name
      doSelect = true
    }
    if (doSelect) selectModel(target)
  } catch (e) {
    if (!alive || my !== seqs.list) return
    st.modelsBusy = false
    const msg = fmtErr(e)
    st.modelsErr = msg
    if (record) markModel({ op: 'list', ok: false, error: msg })
    toast('加载模型列表失败：' + msg.slice(0, 120), 'i-x')
  }
}

async function selectModel(name) {
  name = txt(name)
  if (!name) return
  const keep = !!(st.current && st.currentName === name && !st.currentIsPreview)
  st.selName = name
  st.detailBusy = true
  st.detailErr = ''
  if (!keep) {
    st.current = null
    st.currentIsPreview = false
    st._previewModel = null
  }
  st.fwd = null
  st.errMsg = ''
  st.selectedEdge = ''
  const my = ++seqs.detail
  try {
    const j = await fetchModel(name)
    if (!alive || my !== seqs.detail) return
    st.detailBusy = false
    if (!j || j.ok !== true || !j.item) {
      const msg = rawErr(j, '加载模型失败')
      st.detailErr = msg
      toast('加载模型失败：' + msg.slice(0, 120), 'i-x')
      if (!keep) st.current = null
      return
    }
    const item = normalizeItem(j.item)
    st.current = item
    st.currentName = item.name || name
    st.selName = st.currentName
    st.currentIsPreview = false
    st._previewModel = null
    st.editName = st.currentName
    st.editNameFor = currentKey.value
    st.fwd = null
    st.detailErr = ''
    st.selectedEdge = ''
  } catch (e) {
    if (!alive || my !== seqs.detail) return
    st.detailBusy = false
    st.detailErr = fmtErr(e)
    toast('加载模型失败：' + st.detailErr.slice(0, 120), 'i-x')
    if (!keep) st.current = null
  }
}

/* ---------- 逆向工程 ---------- */
async function doReverse() {
  if (st.reverseBusy) return
  const conn = findConn(st.connId)
  if (!conn) { st.errMsg = '未找到连接'; return }
  if (!st.schema) { st.errMsg = '请先选择数据库 / 模式'; return }
  const saveName = txt(revName.value).trim()
  const my = ++seqs.rev
  st.reverseBusy = true
  st.errMsg = ''
  st.detailErr = ''
  st.selectedEdge = ''
  try {
    const cid = String(await ensureOpen(conn))
    if (!alive || my !== seqs.rev) return
    const body = { connection_id: cid, schema: st.schema }
    if (saveName) body.name = saveName
    const j = await reverseModel(body)
    if (!alive || my !== seqs.rev) return
    st.reverseBusy = false
    if (!j || j.ok !== true) {
      const code = (j && j.code) ? txt(j.code) : ''
      const msg = rawErr(j, '逆向工程失败')
      st.errMsg = msg
      markModel({ op: 'reverse', ok: false, error: msg, code })
      toast('逆向工程失败：' + msg.slice(0, 120), 'i-x')
      return
    }
    const model = normalizeModel(j.model)
    if (!model.schema && j.schema) model.schema = txt(j.schema)
    const tablesN = Array.isArray(model.tables) ? model.tables.length : 0
    const saved = (j.saved === true)
    const savedName = txt(j.name || saveName).trim()
    st.fwd = null
    st.detailErr = ''
    st.errMsg = ''
    if (saved && savedName) {
      st.current = { name: savedName, model: model, updated_at_ms: Date.now() }
      st.currentName = savedName
      st.selName = savedName
      st.currentIsPreview = false
      st._previewModel = null
      st.editName = savedName
      st.editNameFor = currentKey.value
      markModel({ op: 'reverse', ok: true, saved: true, name: savedName, tables: tablesN })
      toast('已逆向并保存为模型：' + savedName + '（' + tablesN + ' 张表）', 'i-check')
      loadModels({ select: savedName, skipRecord: true })
    } else {
      st.current = { name: '', model: model, updated_at_ms: 0 }
      st.currentName = ''
      st.selName = ''
      st.currentIsPreview = true
      st._previewModel = model
      st.editName = saveName || ''
      st.editNameFor = currentKey.value
      if (saveName && j.saved === false) {
        const se = (j.save_error != null && j.save_error !== '') ? txt(j.save_error) : '保存模型失败'
        st.detailErr = se
        markModel({ op: 'reverse', ok: false, saved: false, name: saveName, error: se, tables: tablesN })
        toast('逆向完成，但保存失败：' + se.slice(0, 120), 'i-x')
      } else {
        st.detailErr = ''
        markModel({ op: 'reverse', ok: true, saved: false, tables: tablesN })
        toast('逆向生成完成：' + tablesN + ' 张表（未保存）', 'i-check')
      }
    }
  } catch (e) {
    if (!alive || my !== seqs.rev) return
    st.reverseBusy = false
    const msg = fmtErr(e)
    st.errMsg = msg
    markModel({ op: 'reverse', ok: false, error: msg, code: '' })
    toast('逆向工程失败：' + msg.slice(0, 120), 'i-x')
  }
}

/* ---------- 正向工程 ---------- */
async function doForward(isApply) {
  if (st.fwdBusy || st.applyBusy) return
  const cur = st.current
  if (!cur || !cur.model) {
    st.detailErr = '请先选择或生成模型'
    return
  }
  const conn = findConn(st.connId)
  if (!conn) { st.detailErr = '未找到连接'; return }
  const isPreviewModel = !!st.currentIsPreview || !txt(st.currentName)
  const modelName = txt(st.currentName)
  const modelPayload = st._previewModel || normalizeModel(cur.model)
  if (!isPreviewModel && !modelName) {
    st.detailErr = '模型名称不能为空'
    return
  }
  async function send() {
    if (!alive) return
    const my = ++seqs.fwd
    if (isApply) st.applyBusy = true
    else st.fwdBusy = true
    st.fwd = { mode: isApply ? 'apply' : 'preview', pending: true, sql: [] }
    st.detailErr = ''
    st.selectedEdge = ''
    try {
      const cid = String(await ensureOpen(conn))
      if (!alive || my !== seqs.fwd) return
      const body = { connection_id: cid }
      if (isPreviewModel) body.model = modelPayload
      else body.name = modelName
      if (!isApply) body.preview = true
      const j = await forwardModel(body)
      if (!alive || my !== seqs.fwd) return
      if (isApply) st.applyBusy = false
      else st.fwdBusy = false
      const sql = (j && Array.isArray(j.sql)) ? j.sql : []
      const mode = isApply ? 'apply' : 'preview'
      if (j && j.ok === true) {
        st.fwd = { mode, ok: true, sql }
        markForward({ mode, ok: true, count: sql.length, sql })
        toast(isApply ? ('已执行 ' + sql.length + ' 条 SQL') : ('已生成正向 SQL 预览：' + sql.length + ' 条'), 'i-check')
      } else {
        const error = rawErr(j, isApply ? '执行 DDL 失败' : '正向 SQL 生成失败')
        const code = (j && j.code) ? txt(j.code) : ''
        st.fwd = { mode, ok: false, error, code, sql }
        markForward({ mode, ok: false, error, code, sql })
        toast((isApply ? '执行 DDL 失败：' : '正向 SQL 生成失败：') + error.slice(0, 120), 'i-x')
      }
    } catch (e) {
      if (!alive || my !== seqs.fwd) return
      if (isApply) st.applyBusy = false
      else st.fwdBusy = false
      const error = fmtErr(e)
      const mode = isApply ? 'apply' : 'preview'
      st.fwd = { mode, ok: false, error, code: '', sql: [] }
      markForward({ mode, ok: false, error, code: '', sql: [] })
      toast((isApply ? '执行 DDL 失败：' : '正向 SQL 生成失败：') + error.slice(0, 120), 'i-x')
    }
  }
  if (isApply) {
    const connName = txt(conn.name || st.connId)
    const schemaName = txt(st.schema || modelSchemaOf(modelPayload) || '—')
    const label = isPreviewModel ? '临时逆向模型' : modelName
    const message = '将在连接 ' + connName + ' / schema ' + schemaName + ' 上执行模型「' + label + '」的建表 SQL（CREATE TABLE / INDEX / FK）。目标表已存在时会失败，操作不可撤销。'
    let yes = false
    try {
      yes = await askConfirm({
        action: '执行 DDL / 应用',
        title: '确认执行 DDL？',
        target: label,
        msg: message,
        message,
        okText: '确认执行',
        danger: true
      })
    } catch (e) { yes = false }
    if (yes && alive && st.current) send()
  } else {
    send()
  }
}

/* ---------- 保存模型 ---------- */
async function doSave() {
  if (st.saveBusy) return
  const cur = st.current
  if (!cur || !cur.model) {
    st.detailErr = '请先选择或生成模型'
    return
  }
  const name = txt(st.editName).trim()
  if (!name) {
    const em = '请输入模型名称'
    st.detailErr = em
    markModel({ op: 'save', ok: false, error: em })
    return
  }
  const my = ++seqs.save
  st.saveBusy = true
  st.detailErr = ''
  try {
    const j = await saveModel(name, cur.model)
    if (!alive || my !== seqs.save) return
    st.saveBusy = false
    if (!j || j.ok !== true) {
      const msg = rawErr(j, '保存模型失败')
      st.detailErr = msg
      markModel({ op: 'save', ok: false, name, error: msg })
      toast('保存模型失败：' + msg.slice(0, 120), 'i-x')
      return
    }
    const savedName = txt(j.name || name).trim() || name
    st.current = { name: savedName, model: cur.model, updated_at_ms: Date.now() }
    st.currentName = savedName
    st.selName = savedName
    st.currentIsPreview = false
    st._previewModel = null
    st.editName = savedName
    st.editNameFor = currentKey.value
    st.detailErr = ''
    st.errMsg = ''
    st.selectedEdge = ''
    markModel({ op: 'save', ok: true, name: savedName })
    toast('已保存模型：' + savedName, 'i-check')
    loadModels({ select: savedName, skipRecord: true })
  } catch (e) {
    if (!alive || my !== seqs.save) return
    st.saveBusy = false
    const msg = fmtErr(e)
    st.detailErr = msg
    markModel({ op: 'save', ok: false, name, error: msg })
    toast('保存模型失败：' + msg.slice(0, 120), 'i-x')
  }
}

/* ---------- 删除模型（二次确认） ---------- */
async function confirmDelete(name) {
  name = txt(name).trim()
  if (!name || st.delBusy) return
  const message = '将删除已保存的模型：' + name + '，此操作不可撤销。'
  let yes = false
  try {
    yes = await askConfirm({
      action: '删除模型',
      title: '删除模型',
      target: name,
      msg: message,
      message,
      okText: '确认删除',
      danger: true
    })
  } catch (e) { yes = false }
  if (!yes || !alive || st.delBusy) return
  const my = ++seqs.del
  st.delBusy = true
  st.delName = name
  st.errMsg = ''
  try {
    const j = await deleteModel(name)
    if (!alive || my !== seqs.del) return
    st.delBusy = false
    st.delName = ''
    if (!j || j.ok !== true) {
      const msg = rawErr(j, '删除模型失败')
      st.errMsg = msg
      markModel({ op: 'delete', ok: false, name, error: msg })
      toast('删除模型失败：' + msg.slice(0, 120), 'i-x')
      return
    }
    const removed = !!j.removed
    markModel({ op: 'delete', ok: true, name, removed })
    toast('已删除模型：' + name + '（removed=' + (removed ? 'true' : 'false') + '）', 'i-check')
    const wasCurrent = (st.selName === name) || (!st.currentIsPreview && st.currentName === name)
    if (wasCurrent) {
      st.current = null
      st.currentName = ''
      st.selName = ''
      st.currentIsPreview = false
      st._previewModel = null
      st.fwd = null
      st.editName = ''
      st.editNameFor = ''
      st.detailErr = ''
      st.selectedEdge = ''
    }
    loadModels(wasCurrent ? { skipRecord: true } : { keepCurrent: true, skipRecord: true })
  } catch (e) {
    if (!alive || my !== seqs.del) return
    st.delBusy = false
    st.delName = ''
    const msg = fmtErr(e)
    st.errMsg = msg
    markModel({ op: 'delete', ok: false, name, error: msg })
    toast('删除模型失败：' + msg.slice(0, 120), 'i-x')
  }
}

/* ---------- 新建模型弹窗 ---------- */
function openNewModal() {
  newModal.open = true
  newModal.name = ''
  newModal.schema = txt(st.schema)
  newModal.error = ''
  nextTick(() => {
    try { if (newNameRef.value) newNameRef.value.focus() } catch (e) {}
  })
}

function closeNewModal() {
  newModal.open = false
  newModal.error = ''
}

async function submitNewModel() {
  if (st.newBusy) return
  const name = txt(newModal.name).trim()
  const schema = txt(newModal.schema).trim()
  newModal.error = ''
  if (!name) {
    newModal.error = '请输入模型名称（trim 后非空）'
    try { if (newNameRef.value) newNameRef.value.focus() } catch (e) {}
    return
  }
  st.newBusy = true
  const my = ++seqs.new
  try {
    const model = { schema: schema, tables: [] }
    const j = await saveModel(name, model)
    if (!alive || my !== seqs.new) return
    st.newBusy = false
    if (!j || j.ok !== true) {
      const msg = rawErr(j, '保存模型失败')
      newModal.error = msg
      markModel({ op: 'save', ok: false, name, error: msg })
      return
    }
    const savedName = txt(j.name || name).trim() || name
    markModel({ op: 'save', ok: true, name: savedName })
    newModal.open = false
    st.currentIsPreview = false
    st._previewModel = null
    st.selName = savedName
    st.currentName = savedName
    st.current = null
    st.fwd = null
    st.detailErr = ''
    st.errMsg = ''
    st.selectedEdge = ''
    toast('已新建模型：' + savedName, 'i-check')
    loadModels({ select: savedName, skipRecord: true })
  } catch (e) {
    if (!alive || my !== seqs.new) return
    st.newBusy = false
    const msg = fmtErr(e)
    newModal.error = msg
    markModel({ op: 'save', ok: false, name, error: msg })
  }
}

/* ---------- 列表筛选 ---------- */
function onFilterInput(e) {
  filterInput.value = e.target.value
  if (filterTimer) clearTimeout(filterTimer)
  filterTimer = setTimeout(() => {
    filterTimer = null
    st.filter = filterInput.value
  }, 200)
}

/* ---------- 画布交互 ---------- */
function ensurePositions() {
  const key = graphKey.value
  if (!st.positions[key]) {
    const init = {}
    graph.value.nodes.forEach(n => { init[n.key] = { x: n.x, y: n.y } })
    st.positions[key] = init
  }
}

function autoLayoutCanvas() {
  const fresh = autoLayoutPositions(modelTables.value, {})
  st.positions[graphKey.value] = fresh
  st.selectedEdge = ''
  toast('已重新布局模型画布')
}

function selectEdge(edge) {
  st.selectedEdge = edge ? edge.id : ''
}

function deleteSelectedEdge() {
  const e = selectedEdgeObj.value
  if (!e) return
  const node = graph.value.nodes.find(n => n.key === e.sourceKey)
  const targetTable = node && node.table
  if (!targetTable) {
    toast('未找到外键所属表', 'i-x')
    return
  }
  const ok = removeForeignKeyLine(targetTable, e.fkIndex)
  if (!ok) {
    toast('删除外键连线失败', 'i-x')
    return
  }
  st.selectedEdge = ''
  toast('已删除外键连线：' + (e.name || '') + '（保存到存储后生效）', 'i-x')
}

function addWindowDragListeners() {
  window.addEventListener('pointermove', onPointerMove)
  window.addEventListener('pointerup', onPointerUp)
  window.addEventListener('pointercancel', onPointerUp)
}

function removeWindowDragListeners() {
  window.removeEventListener('pointermove', onPointerMove)
  window.removeEventListener('pointerup', onPointerUp)
  window.removeEventListener('pointercancel', onPointerUp)
}

function startNodeDrag(node, e) {
  if (e && e.button !== undefined && e.button !== 0) return
  if (!st.current) return
  if (e) e.preventDefault()
  ensurePositions()
  const key = graphKey.value
  const p = (st.positions[key] && st.positions[key][node.key]) || { x: node.x, y: node.y }
  st.positions[key][node.key] = { x: p.x, y: p.y }
  drag.type = 'node'
  drag.key = node.key
  drag.colName = ''
  drag.startX = e ? e.clientX : 0
  drag.startY = e ? e.clientY : 0
  drag.origX = p.x
  drag.origY = p.y
  canvasState.active = true
  addWindowDragListeners()
}

function startLinkDrag(node, colName, e) {
  if (e && e.button !== undefined && e.button !== 0) return
  if (!st.current) return
  if (e) {
    e.preventDefault()
    e.stopPropagation()
  }
  drag.type = 'link'
  drag.key = node.key
  drag.colName = txt(colName)
  drag.startX = e ? e.clientX : 0
  drag.startY = e ? e.clientY : 0
  canvasState.hoverKey = ''
  canvasState.active = true
  const inner = canvasInnerRef.value
  if (inner && e) {
    const r = inner.getBoundingClientRect()
    canvasState.cursorX = e.clientX - r.left
    canvasState.cursorY = e.clientY - r.top
  } else {
    canvasState.cursorX = node.x + node.width
    canvasState.cursorY = node.y + node.height / 2
  }
  addWindowDragListeners()
}

function onPointerMove(e) {
  if (drag.type === 'node') {
    const key = graphKey.value
    const pos = st.positions[key]
    if (!pos || !pos[drag.key]) return
    const dx = e.clientX - drag.startX
    const dy = e.clientY - drag.startY
    pos[drag.key] = {
      x: Math.max(0, drag.origX + dx),
      y: Math.max(0, drag.origY + dy)
    }
  } else if (drag.type === 'link') {
    const inner = canvasInnerRef.value
    if (!inner) return
    const r = inner.getBoundingClientRect()
    const x = e.clientX - r.left
    const y = e.clientY - r.top
    canvasState.cursorX = x
    canvasState.cursorY = y
    let hit = ''
    const g = graph.value
    for (let i = 0; i < g.nodes.length; i++) {
      const n = g.nodes[i]
      if (x >= n.x && x <= n.x + n.width && y >= n.y && y <= n.y + n.height) {
        hit = n.key
        break
      }
    }
    canvasState.hoverKey = (hit && hit !== drag.key) ? hit : ''
  }
}

function onPointerUp() {
  if (drag.type === 'link' && canvasState.hoverKey) {
    const g = graph.value
    const src = g.nodes.find(n => n.key === drag.key)
    const tgt = g.nodes.find(n => n.key === canvasState.hoverKey)
    if (src && tgt) {
      const res = addForeignKeyLine(src.table, tgt.table, drag.colName, modelSchemaOf(curModel.value))
      if (res.ok) {
        st.selectedEdge = ''
        toast('已添加外键连线：' + res.message + '（保存到存储后生效）', 'i-check')
      } else {
        toast(res.error || '添加外键连线失败', 'i-x')
      }
    }
  }
  endDrag()
}

function endDrag() {
  drag.type = ''
  drag.key = ''
  drag.colName = ''
  canvasState.hoverKey = ''
  canvasState.active = false
  removeWindowDragListeners()
}

/* ---------- 键盘 ---------- */
function onKeydown(e) {
  if (e.key === 'Escape' && newModal.open) {
    e.preventDefault()
    closeNewModal()
  }
}

/* ---------- 启动 / 生命周期 ---------- */
function bootPage() {
  if (started || !alive || !conns.value.length) return
  started = true
  initConn()
  if (st.connId && st.schemaLoadedFor !== st.connId && !st.schemaBusy) loadSchemas()
  if (!st.modelsLoaded && !st.modelsBusy) {
    loadModels()
  } else if (st.modelsLoaded && st.selName && !st.current && !st.currentIsPreview && !st.detailBusy) {
    selectModel(st.selName)
  }
}

onMounted(() => {
  document.addEventListener('keydown', onKeydown)
  bootPage()
})

watch(() => conns.value.length, () => { bootPage() })

watch(() => conns.value.map(c => c.id).join('|'), () => {
  if (!alive || !conns.value.length) return
  if (!st.connId || !findConn(st.connId)) {
    initConn()
    loadSchemas()
    if (!st.modelsLoaded) loadModels()
  }
})

onBeforeUnmount(() => {
  alive = false
  Object.keys(seqs).forEach(k => { seqs[k]++ })
  if (filterTimer) {
    clearTimeout(filterTimer)
    filterTimer = null
  }
  document.removeEventListener('keydown', onKeydown)
  removeWindowDragListeners()
  st.modelsBusy = false
  st.schemaBusy = false
  st.detailBusy = false
  st.reverseBusy = false
  st.fwdBusy = false
  st.applyBusy = false
  st.saveBusy = false
  st.delBusy = false
  st.newBusy = false
})
</script>

<template>
  <div class="pane active" role="tabpanel" :data-tab="tab && tab.id">
    <div class="pane-body">
      <template v-if="conns.length">
        <div class="muted" style="font-size:12px;margin-bottom:8px">真实 /api/models · /api/models/reverse · /api/models/forward · 仅 SQL 连接（Redis / MongoDB 不进模型列表）</div>

        <div class="card">
          <div class="card-h">
            <svg class="ic" aria-hidden="true"><use href="#i-db"/></svg>数据模型
            <span class="muted">GET/POST /api/models</span>
            <span class="spacer"></span>
            <span class="muted">模型逆向 / 正向工程</span>
          </div>
          <div class="card-b">
            <div class="md-row">
              <label class="field">连接
                <select id="mdConn" class="inp" style="min-width:190px;max-width:100%" v-model="st.connId" @change="onConnChange">
                  <option v-for="c in conns" :key="c.id" :value="c.id">{{ connLabel(c) }}</option>
                </select>
              </label>
              <label class="field">数据库 / 模式
                <select id="mdSchema" class="inp" style="min-width:150px;max-width:100%" v-model="st.schema" :disabled="schemaLoading || st.schemaBusy">
                  <template v-if="schemaLoading"><option value="">加载中…</option></template>
                  <template v-else-if="st.schemaErr && !st.schemas.length"><option value="">加载失败</option></template>
                  <template v-else-if="!st.schemas.length"><option value="">（无）</option></template>
                  <template v-else>
                    <option v-for="s in st.schemas" :key="s" :value="s">{{ s }}</option>
                  </template>
                </select>
              </label>
              <button type="button" class="btn ghost" id="mdRefreshList" :disabled="st.modelsBusy" @click="loadModels({})">
                <template v-if="st.modelsBusy"><span class="spin"></span>加载中…</template>
                <template v-else><svg class="ic" aria-hidden="true"><use href="#i-refresh"/></svg>刷新列表</template>
              </button>
              <span class="spacer"></span>
              <label class="field">逆向保存名称（可选）
                <input class="inp" id="mdRevName" v-model="revName" placeholder="留空则只生成不保存" autocomplete="off" style="min-width:190px">
              </label>
            </div>
            <div id="mdErr" class="md-err" :class="{ on: !!st.errMsg }">{{ st.errMsg }}</div>
          </div>
        </div>

        <div class="md-grid" style="margin-top:12px">
          <div class="card" id="mdListCard">
            <div class="card-h">
              <svg class="ic" aria-hidden="true"><use href="#i-db"/></svg>模型
              <span id="mdListCount" class="muted">{{ modelsCountText }}</span>
              <span class="spacer"></span>
              <button type="button" class="btn ghost" id="mdNew" title="新建空白模型" @click="openNewModal">
                <svg class="ic" aria-hidden="true"><use href="#i-plus"/></svg>新建
              </button>
            </div>
            <div class="card-b">
              <input class="inp" id="mdFilter" v-model="filterInput" placeholder="筛选模型名称…" autocomplete="off" style="width:100%;margin-bottom:8px" @input="onFilterInput">
              <div id="mdListErr" class="md-err" :class="{ on: !!st.modelsErr }" style="margin:0 0 8px">{{ st.modelsErr }}</div>
              <div id="mdList">
                <div v-if="!st.modelsLoaded">
                  <div v-if="!st.modelsErr" class="muted" style="padding:10px 4px">加载中…</div>
                </div>
                <template v-else>
                  <div v-if="!st.models.length" class="muted" style="padding:10px 4px;line-height:1.6">暂无模型，点击「逆向（从数据库）」从数据库生成并保存，或点击「新建」创建空白模型</div>
                  <div v-else-if="!filteredModels.length" class="muted" style="padding:10px 4px">没有匹配「{{ st.filter }}」的模型</div>
                  <template v-else>
                    <div v-for="it in visibleModels" :key="it.name" class="md-item" :class="{ active: it.name === st.selName }">
                      <button type="button" class="md-item-main" data-act="select" :data-name="it.name" :title="it.name" @click="selectModel(it.name)">
                        <span class="md-item-name">{{ it.name }}</span>
                        <span class="md-item-meta">{{ tableCount(it) }} 表 · {{ fmtTime(it.updated_at_ms) }}</span>
                      </button>
                      <button type="button" class="btn ghost md-item-del" data-act="del-list" :data-name="it.name" :disabled="st.delBusy && st.delName === it.name" @click="confirmDelete(it.name)">
                        {{ st.delBusy && st.delName === it.name ? '删除中…' : '删除模型' }}
                      </button>
                    </div>
                    <div v-if="filteredModels.length > 200" class="muted" style="font-size:11px;margin-top:6px">仅显示前 200 个模型（共 {{ filteredModels.length }} 个）</div>
                  </template>
                </template>
              </div>
            </div>
          </div>

          <div class="md-right">
            <div class="card" id="mdDetail">
              <div class="card-h md-detail-h">
                <svg class="ic" aria-hidden="true"><use href="#i-tb"/></svg>
                <span class="mono" id="mdName">{{ st.current ? detailTitle : '模型详情' }}</span>
                <span v-if="st.current && st.currentIsPreview" class="badge y">临时预览</span>
                <span v-else-if="st.current && st.detailBusy" class="muted" style="font-size:11px"><span class="spin"></span>加载中…</span>
                <span v-else-if="st.current" class="badge g">已保存</span>
                <span class="spacer"></span>
                <button type="button" class="btn ghost" id="mdRev" :disabled="revDisabled" :title="revTitle" @click="doReverse">
                  <template v-if="st.reverseBusy"><span class="spin"></span>逆向中…</template>
                  <template v-else><svg class="ic" aria-hidden="true"><use href="#i-refresh"/></svg>逆向（从数据库）</template>
                </button>
                <button type="button" class="btn ghost" id="mdFwd" data-act="preview" :disabled="fwdDisabled" :title="fwdTitle" @click="doForward(false)">
                  <template v-if="st.fwdBusy"><span class="spin"></span>生成中…</template>
                  <template v-else><svg class="ic" aria-hidden="true"><use href="#i-copy"/></svg>正向 SQL 预览</template>
                </button>
                <button type="button" class="btn run" id="mdApply" data-act="apply" :disabled="fwdDisabled" :title="fwdTitle" @click="doForward(true)">
                  <template v-if="st.applyBusy"><span class="spin"></span>执行中…</template>
                  <template v-else><svg class="ic" aria-hidden="true"><use href="#i-play"/></svg>应用</template>
                </button>
                <template v-if="st.current">
                  <button type="button" class="btn ghost" id="mdSave" data-act="save" :disabled="st.saveBusy" @click="doSave">
                    <template v-if="st.saveBusy"><span class="spin"></span>保存中…</template>
                    <template v-else><svg class="ic" aria-hidden="true"><use href="#i-copy"/></svg>保存到存储</template>
                  </button>
                  <button v-if="!st.currentIsPreview && txt(st.currentName)" type="button" class="btn ghost" id="mdDel" data-act="del-detail" :disabled="busyDelCurrent" @click="confirmDelete(st.currentName)">
                    <template v-if="busyDelCurrent">删除中…</template>
                    <template v-else><svg class="ic" aria-hidden="true"><use href="#i-x"/></svg>删除模型</template>
                  </button>
                </template>
              </div>
              <div class="card-b">
                <div id="mdDetailErr" class="md-err" :class="{ on: !!st.detailErr }">{{ st.detailErr }}</div>
                <div v-if="!st.current" id="mdEnts">
                  <div class="muted" style="font-size:12px">{{ st.detailBusy ? '加载中…' : '请选择左侧模型，或点击「逆向（从数据库）」生成 /「新建」空白模型。' }}</div>
                </div>
                <template v-else>
                  <div class="md-meta">
                    <span class="md-stats">{{ curStats.tables }} 张表 / {{ curStats.cols }} 列 / {{ curStats.indexes }} 索引 / {{ curStats.fks }} 外键</span>
                    <span class="muted">schema: {{ curSchema || '—' }}</span>
                    <span class="muted">更新时间: {{ fmtTime(st.current && st.current.updated_at_ms) }}</span>
                  </div>
                  <div class="md-row" style="margin:8px 0">
                    <label class="field">模型名称
                      <input class="inp" id="mdSaveName" v-model="st.editName" placeholder="保存为模型名称" autocomplete="off" style="min-width:220px">
                    </label>
                  </div>
                  <div class="md-viewbar">
                    <span class="muted" style="font-size:11.5px">视图</span>
                    <div class="md-view-switch">
                      <button type="button" class="btn ghost" :class="{ on: st.viewMode === 'cards' }" @click="st.viewMode = 'cards'">表格视图</button>
                      <button type="button" class="btn ghost" :class="{ on: st.viewMode === 'canvas' }" @click="st.viewMode = 'canvas'">关系画布</button>
                    </div>
                    <template v-if="st.viewMode === 'canvas'">
                      <button type="button" class="btn ghost" id="mdAutoLayout" @click="autoLayoutCanvas">
                        <svg class="ic" aria-hidden="true"><use href="#i-refresh"/></svg>自动布局
                      </button>
                      <span class="muted md-view-hint">拖拽表节点移动位置；从列右侧圆点拖到另一张表可创建外键连线；点击连线可选中删除（保存到存储后生效）</span>
                    </template>
                  </div>

                  <div id="mdEnts">
                    <template v-if="st.viewMode === 'cards'">
                      <template v-if="!modelTables.length">
                        <div class="muted" style="font-size:12px;margin:10px 0">该模型暂无表（空模型）。</div>
                      </template>
                      <template v-else>
                        <div v-if="modelTables.length > 200" class="muted" style="font-size:11px;margin:6px 0">仅显示前 200 张表（共 {{ modelTables.length }} 张）</div>
                        <div class="md-tblgrid">
                          <div v-for="card in tableCards" :key="card.key" class="md-tbcard">
                            <div class="md-tbhead">
                              <svg class="ic" aria-hidden="true"><use href="#i-tb"/></svg>
                              <span class="mono">{{ card.name }}</span>
                              <span class="muted" style="font-size:11px">{{ card.colCount }} 列</span>
                              <span v-if="card.schema" class="muted" style="font-size:11px">{{ card.schema }}</span>
                              <span v-if="card.comment" class="muted" style="font-size:11px">{{ card.comment }}</span>
                            </div>
                            <div class="md-tbbody">
                              <table class="mini md-cols">
                                <thead>
                                  <tr><th>列名</th><th>类型</th><th>NULL</th><th>默认值</th><th>注释</th></tr>
                                </thead>
                                <tbody>
                                  <tr v-if="!card.columns.length"><td colspan="5" class="muted">该表没有列</td></tr>
                                  <tr v-for="c in card.columns" :key="c.name">
                                    <td class="mono">
                                      {{ c.name }}
                                      <span v-if="c.isPk" class="badge y">PK</span>
                                      <span v-if="c.fk" class="badge n">{{ c.fk }}</span>
                                      <span v-if="c.unique" class="badge g">UQ</span>
                                      <span v-if="c.auto" class="badge g">AUTO_INCREMENT</span>
                                    </td>
                                    <td class="mono dim">{{ c.type }}</td>
                                    <td>
                                      <span v-if="c.isNotNull" class="badge n">NOT NULL</span>
                                      <span v-else class="muted">NULL</span>
                                    </td>
                                    <td class="mono">
                                      <template v-if="c.def">{{ c.def }}</template>
                                      <span v-else class="dim">—</span>
                                    </td>
                                    <td>
                                      <template v-if="c.comment">{{ c.comment }}</template>
                                      <span v-else class="dim">—</span>
                                    </td>
                                  </tr>
                                </tbody>
                              </table>
                              <div v-if="card.totalCols > 300" class="muted" style="font-size:11px;margin-top:4px">仅显示前 300 列（共 {{ card.totalCols }} 列）</div>
                              <template v-if="card.indexes.length">
                                <div class="md-sec">索引（{{ card.indexes.length }}）</div>
                                <div style="overflow:auto">
                                  <table class="mini md-cols">
                                    <thead><tr><th>名称</th><th>列</th><th>UNIQUE</th></tr></thead>
                                    <tbody>
                                      <tr v-for="(ix, ii) in card.indexes" :key="ii">
                                        <td class="mono">{{ ix.name }}</td>
                                        <td class="mono">{{ ix.columns.join(', ') }}</td>
                                        <td>
                                          <span v-if="ix.unique" class="badge g">UNIQUE</span>
                                          <span v-else class="muted">—</span>
                                        </td>
                                      </tr>
                                    </tbody>
                                  </table>
                                </div>
                              </template>
                              <template v-if="card.fks.length">
                                <div class="md-sec">外键（{{ card.fks.length }}）</div>
                                <div style="overflow:auto">
                                  <table class="mini md-cols">
                                    <thead><tr><th>名称</th><th>列 → 引用</th><th>ON DELETE</th></tr></thead>
                                    <tbody>
                                      <tr v-for="(fk, fi) in card.fks" :key="fi">
                                        <td class="mono">{{ fk.name }}</td>
                                        <td class="mono">{{ fk.cols.join(', ') }} → {{ fk.ref }}</td>
                                        <td class="mono">{{ fk.onDelete }}</td>
                                      </tr>
                                    </tbody>
                                  </table>
                                </div>
                              </template>
                            </div>
                          </div>
                        </div>
                      </template>
                    </template>

                    <template v-else>
                      <template v-if="!modelTables.length">
                        <div class="muted" style="font-size:12px;margin:10px 0">该模型暂无表（空模型）。</div>
                      </template>
                      <template v-else>
                        <div v-if="modelTables.length > 200" class="muted" style="font-size:11px;margin:6px 0">仅显示前 200 张表（共 {{ modelTables.length }} 张）</div>
                        <div v-if="selectedEdgeObj" class="md-edge-bar">
                          <span class="mono" style="font-size:11.5px">已选外键：{{ selectedEdgeObj.name }} · {{ selectedEdgeObj.label }}</span>
                          <span class="spacer"></span>
                          <button type="button" class="btn ghost" id="mdEdgeDel" @click="deleteSelectedEdge">
                            <svg class="ic" aria-hidden="true"><use href="#i-tr"/></svg>删除连线
                          </button>
                        </div>
                        <div class="md-canvas" :class="{ dragging: canvasState.active }">
                          <div ref="canvasInnerRef" class="md-canvas-inner" :style="{ width: innerW + 'px', height: innerH + 'px' }" @pointerdown.self="st.selectedEdge = ''">
                            <svg class="md-canvas-svg" :width="innerW" :height="innerH" :viewBox="'0 0 ' + innerW + ' ' + innerH">
                              <path
                                v-for="edge in graph.edges"
                                :key="edge.id"
                                class="md-edge"
                                :class="{ on: st.selectedEdge === edge.id }"
                                :d="edge.d"
                                @click.stop="selectEdge(edge)"
                              />
                              <line
                                v-if="tempLink"
                                class="md-edge-temp"
                                :x1="tempLink.x1"
                                :y1="tempLink.y1"
                                :x2="tempLink.x2"
                                :y2="tempLink.y2"
                              />
                            </svg>
                            <div
                              v-for="edge in graph.edges"
                              :key="'lbl-' + edge.id"
                              class="md-edge-lbl mono"
                              :class="{ on: st.selectedEdge === edge.id }"
                              :style="{ left: edge.lx + 'px', top: edge.ly + 'px' }"
                              :title="edge.name + ': ' + edge.label"
                              @click.stop="selectEdge(edge)"
                            >{{ edge.label }}</div>
                            <div
                              v-for="node in graph.nodes"
                              :key="node.key"
                              class="md-node"
                              :class="{ dragging: drag.type === 'node' && drag.key === node.key, hover: drag.type === 'link' && canvasState.hoverKey === node.key }"
                              :style="{ left: node.x + 'px', top: node.y + 'px', width: node.width + 'px' }"
                              @pointerdown="startNodeDrag(node, $event)"
                            >
                              <div class="md-node-h">
                                <svg class="ic" aria-hidden="true"><use href="#i-tb"/></svg>
                                <span class="md-node-name mono" :title="node.name">{{ node.name }}</span>
                                <span class="muted md-node-cnt">{{ node.totalCols }} 列</span>
                                <button type="button" class="md-port-h" title="拖拽连线到目标表（自动选择列）" @pointerdown.stop.prevent="startLinkDrag(node, '', $event)" @click.stop>＋</button>
                              </div>
                              <div class="md-node-body">
                                <div v-for="col in node.columns" :key="col.name" class="md-node-col" :class="{ pk: col.pk }">
                                  <span class="md-col-name mono" :title="col.name">
                                    <span v-if="col.pk" class="md-pk">PK</span>{{ col.name }}
                                  </span>
                                  <span class="md-col-type mono dim">{{ col.type }}</span>
                                  <button type="button" class="md-port" :title="'从列 ' + col.name + ' 拖拽连线到目标表'" @pointerdown.stop.prevent="startLinkDrag(node, col.name, $event)" @click.stop></button>
                                </div>
                                <div v-if="node.totalCols > node.columns.length" class="md-node-more">… 其余 {{ node.totalCols - node.columns.length }} 列</div>
                                <div v-if="!node.columns.length" class="md-node-more">该表没有列</div>
                              </div>
                            </div>
                            <div
                              v-if="tempLink && tempLink.label"
                              class="md-link-hint mono"
                              :style="{ left: (tempLink.hintX + 12) + 'px', top: (tempLink.hintY + 12) + 'px' }"
                            >{{ tempLink.label }}</div>
                          </div>
                        </div>
                      </template>
                    </template>
                  </div>
                </template>
              </div>
            </div>

            <div class="card" id="mdSqlCard" :hidden="!(st.fwd || st.fwdBusy || st.applyBusy)" style="margin-top:12px">
              <div class="card-h">
                <svg class="ic" aria-hidden="true"><use href="#i-copy"/></svg>正向 SQL（按方言生成 CREATE TABLE / INDEX / 外键）
              </div>
              <div class="card-b">
                <template v-if="st.fwdBusy || st.applyBusy">
                  <div class="muted" style="font-size:12px">{{ st.applyBusy ? '正在执行 DDL…' : '正在生成正向 SQL…' }}</div>
                </template>
                <template v-else-if="st.fwd">
                  <div class="md-sec" style="margin-top:0;font-size:12px">{{ st.fwd.mode === 'apply' ? '执行 DDL / 应用' : '正向 SQL 预览' }}</div>
                  <template v-if="st.fwd.ok">
                    <div style="font-size:12px;margin-bottom:6px">
                      {{ st.fwd.mode === 'apply' ? ('已执行 ' + (st.fwd.sql ? st.fwd.sql.length : 0) + ' 条 SQL') : ('预览成功：共 ' + (st.fwd.sql ? st.fwd.sql.length : 0) + ' 条 SQL（未执行）') }}
                    </div>
                  </template>
                  <template v-else>
                    <div class="md-err on" style="margin:6px 0">{{ txt(st.fwd.error) || '操作失败' }}</div>
                    <div v-if="st.fwd.code" class="muted" style="font-size:11px;margin-bottom:6px">code: {{ txt(st.fwd.code) }}</div>
                    <div v-if="st.fwd.sql && st.fwd.sql.length" class="muted" style="font-size:12px;margin-bottom:4px">后端返回的部分 SQL（{{ st.fwd.sql.length }} 条）：</div>
                  </template>
                  <pre id="mdSql" class="mono md-sqlpre">{{ fwdSqlText }}</pre>
                  <div v-if="st.fwd.ok && !(st.fwd.sql && st.fwd.sql.length)" class="muted" style="font-size:12px">后端返回 0 条 SQL。</div>
                </template>
                <pre v-else id="mdSql" class="mono md-sqlpre"></pre>
              </div>
            </div>
          </div>
        </div>
      </template>
      <div v-else class="muted">没有可用的 SQL 连接</div>
    </div>

    <Teleport to="body">
      <div v-if="newModal.open" class="modal-backdrop" id="mdNewModal" style="z-index:120" @click.self="closeNewModal">
        <div class="modal md-new-modal" role="dialog" aria-modal="true" aria-label="新建模型">
          <div class="modal-h">
            <span class="md-modal-title">
              <svg class="ic" aria-hidden="true"><use href="#i-plus"/></svg>新建模型
            </span>
            <span class="spacer"></span>
            <button type="button" class="icon-btn" id="mdNewClose" @click="closeNewModal">
              <svg class="ic"><use href="#i-x"/></svg>
            </button>
          </div>
          <div class="modal-b">
            <label class="field">模型名称
              <input ref="newNameRef" class="inp" id="mdNewName" v-model="newModal.name" placeholder="必填，如 orders_model" autocomplete="off" @keydown.enter.prevent="submitNewModel">
            </label>
            <label class="field" style="margin-top:8px">schema（可选）
              <input class="inp" id="mdNewSchema" v-model="newModal.schema" placeholder="留空则使用空 schema" autocomplete="off" @keydown.enter.prevent="submitNewModel">
            </label>
            <div id="mdNewErr" class="md-err" :class="{ on: !!newModal.error }" style="margin-top:8px">{{ newModal.error }}</div>
            <div class="muted" style="font-size:11px;margin-top:8px">POST /api/models：创建空白模型（schema + 空 tables），创建后可在详情区保存或逆向填充。</div>
          </div>
          <div class="modal-f">
            <button type="button" class="btn ghost" id="mdNewCancel" @click="closeNewModal">取消</button>
            <span class="spacer"></span>
            <button type="button" class="btn run" id="mdNewSubmit" :disabled="st.newBusy" @click="submitNewModel">
              <template v-if="st.newBusy"><span class="spin"></span>保存中…</template>
              <template v-else><svg class="ic" aria-hidden="true"><use href="#i-check"/></svg>保存模型</template>
            </button>
          </div>
        </div>
      </div>
    </Teleport>
  </div>
</template>

<style>
.md-grid{display:grid;grid-template-columns:minmax(220px,1fr) minmax(0,1.4fr);gap:12px;align-items:start}
.md-grid > .card{min-width:0}
.md-right{min-width:0}
.md-right > .card{min-width:0}
#mdSqlCard[hidden]{display:none}
@media(max-width:820px){.md-grid{grid-template-columns:1fr}}
.md-row{display:flex;gap:10px;flex-wrap:wrap;align-items:flex-end}
.md-row .field{min-width:120px}
.md-err{color:var(--danger);font-size:12px;white-space:pre-wrap;word-break:break-word;display:none;margin:8px 0}
.md-err.on{display:block}
.md-item{display:flex;gap:6px;align-items:stretch;margin-bottom:6px;border:1px solid var(--border-soft);border-radius:8px;padding:4px;background:var(--bg)}
.md-item.active{border-color:var(--accent);background:var(--accent-soft)}
.md-item-main{flex:1;min-width:0;text-align:left;border:0;background:transparent;color:inherit;cursor:pointer;padding:6px 8px;display:flex;flex-direction:column;gap:3px;font:inherit}
.md-item-name{font-weight:500;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
.md-item-meta{font-size:11px;color:var(--fg-muted)}
.md-item-del{flex:none;align-self:center;font-size:11px;padding:4px 8px}
.md-detail-h{display:flex;flex-wrap:wrap;gap:6px;align-items:center}
.md-detail-h #mdName{min-width:0;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;max-width:100%}
.md-meta{display:flex;gap:12px;flex-wrap:wrap;align-items:center;font-size:12px;margin-bottom:6px}
.md-stats{color:var(--fg);font-weight:500}
.md-tblgrid{display:flex;flex-wrap:wrap;gap:12px;margin-top:10px;align-items:flex-start}
.md-tbcard{border:1px solid var(--border-soft);border-radius:8px;overflow:hidden;background:var(--bg);min-width:min(200px,100%);flex:1 1 320px;max-width:100%}
.md-tbhead{display:flex;gap:6px;flex-wrap:wrap;align-items:center;padding:6px 8px;border-bottom:1px solid var(--border-soft);font-size:12px}
.md-tbbody{padding:6px 8px;overflow:auto;max-width:100%}
.md-cols{width:100%;font-size:11px}
.md-cols th,.md-cols td{white-space:nowrap}
.md-sec{margin-top:8px;font-size:11px;color:var(--fg-muted);font-weight:600}
.md-sqlpre{margin:0;white-space:pre-wrap;word-break:break-word;font-size:12px;line-height:1.5;background:var(--bg);border:1px solid var(--border-soft);border-radius:8px;padding:8px;max-height:520px;overflow:auto}
.md-sqlstmt{margin:0;white-space:pre-wrap;word-break:break-word;font-size:12px;background:var(--bg);border:1px solid var(--border-soft);border-radius:8px;padding:8px}
.md-viewbar{display:flex;gap:8px;flex-wrap:wrap;align-items:center;margin:0 0 8px}
.md-view-switch{display:inline-flex;border:1px solid var(--border);border-radius:var(--r-sm);overflow:hidden}
.md-view-switch .btn{height:26px;border-radius:0;border:0;background:transparent;color:var(--fg-muted);font-size:12px}
.md-view-switch .btn:hover{background:var(--muted);color:var(--fg)}
.md-view-switch .btn.on{background:var(--accent-soft);color:var(--fg)}
.md-view-hint{font-size:11px;line-height:1.5}
.md-edge-bar{display:flex;align-items:center;gap:8px;flex-wrap:wrap;padding:6px 8px;margin:6px 0;border:1px solid var(--border-soft);border-radius:8px;background:var(--bg)}
.md-canvas{position:relative;overflow:auto;max-height:620px;min-height:380px;border:1px solid var(--border-soft);border-radius:8px;background:var(--bg);overscroll-behavior:contain;cursor:default}
.md-canvas.dragging{cursor:grabbing;user-select:none}
.md-canvas-inner{position:relative;min-width:100%;min-height:380px}
.md-canvas-svg{position:absolute;left:0;top:0;overflow:visible;pointer-events:none}
.md-edge{fill:none;stroke:var(--fg-dim);stroke-width:1.5;opacity:.75;pointer-events:stroke;cursor:pointer;transition:stroke .15s,opacity .15s}
.md-edge:hover{stroke:var(--accent);opacity:1}
.md-edge.on{stroke:var(--accent);stroke-width:2.2;opacity:1}
.md-edge-temp{stroke:var(--accent);stroke-width:1.6;stroke-dasharray:5 4;pointer-events:none}
.md-edge-lbl{position:absolute;transform:translate(-50%,-100%);font-size:10px;line-height:1.3;padding:1px 5px;border-radius:99px;background:var(--card);border:1px solid var(--border-soft);color:var(--fg-muted);white-space:nowrap;cursor:pointer;max-width:220px;overflow:hidden;text-overflow:ellipsis;pointer-events:auto}
.md-edge-lbl.on{border-color:var(--accent);color:var(--accent);background:var(--accent-soft)}
.md-node{position:absolute;background:var(--card);border:1px solid var(--border);border-radius:8px;box-shadow:0 2px 10px rgba(0,0,0,.14);cursor:grab;user-select:none;touch-action:none}
.md-node:hover{border-color:color-mix(in srgb,var(--accent) 50%,var(--border))}
.md-node.dragging{border-color:var(--accent);box-shadow:0 0 0 2px var(--accent-soft),var(--shadow);cursor:grabbing;z-index:3}
.md-node.hover{border-color:var(--accent);box-shadow:0 0 0 2px var(--accent-soft)}
.md-node-h{height:32px;box-sizing:border-box;display:flex;align-items:center;gap:6px;padding:0 8px;border-bottom:1px solid var(--border-soft);font-size:12px;font-weight:600;cursor:grab;border-radius:8px 8px 0 0;background:var(--bg-soft)}
.md-node-h .ic{width:12px;height:12px;flex:none}
.md-node-name{flex:1;min-width:0;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
.md-node-cnt{font-size:10.5px;font-weight:400;white-space:nowrap}
.md-port-h{width:20px;height:20px;border:1px solid var(--border);border-radius:50%;background:var(--bg);color:var(--accent);font-size:12px;line-height:1;display:grid;place-items:center;cursor:crosshair;padding:0;flex:none}
.md-port-h:hover{background:var(--accent-soft);border-color:var(--accent)}
.md-node-body{padding:4px 0;border-radius:0 0 8px 8px;overflow:hidden}
.md-node-col{height:21px;box-sizing:border-box;display:flex;align-items:center;gap:6px;padding:0 8px;font-size:11px}
.md-node-col.pk{background:color-mix(in srgb,var(--warn) 6%,transparent)}
.md-col-name{flex:1;min-width:0;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;display:flex;align-items:center;gap:4px}
.md-col-type{font-size:10.5px;max-width:95px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;flex:none}
.md-pk{color:var(--warn);font-size:9.5px;font-weight:600;flex:none}
.md-port{width:11px;height:11px;border-radius:50%;border:1px solid var(--accent);background:var(--bg);cursor:crosshair;padding:0;flex:none;opacity:.55;transition:opacity .15s,transform .15s}
.md-node-col:hover .md-port,.md-port:hover{opacity:1;transform:scale(1.15);background:var(--accent)}
.md-node-more{height:21px;line-height:21px;padding:0 8px;font-size:10.5px;color:var(--fg-dim)}
.md-link-hint{position:absolute;font-size:10.5px;padding:2px 6px;border-radius:6px;background:var(--card);border:1px solid var(--accent);color:var(--accent);white-space:nowrap;pointer-events:none;z-index:5}
.md-new-modal{width:440px;max-width:calc(100vw - 24px)}
.md-modal-title{display:inline-flex;align-items:center;gap:8px}
@media(max-width:820px){
  .md-row .field{flex:1 1 100%;min-width:0}
  .md-row .field .inp,.md-row .field select{width:100%!important;max-width:100%!important;min-width:0!important}
  .md-row .btn{min-height:34px}
  .md-tblgrid{display:block}
  .md-tbcard{width:100%;min-width:0;margin-bottom:10px}
  .md-detail-h .btn{flex:1 1 auto;justify-content:center}
  .md-detail-h #mdName{flex:1 1 100%;white-space:normal;overflow-wrap:anywhere}
  .md-canvas{min-height:320px}
  .md-viewbar .btn{min-height:32px}
  .md-sqlpre{font-size:11.5px}
}
</style>
