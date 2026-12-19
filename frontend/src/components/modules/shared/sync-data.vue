<script setup>
import { reactive, computed, watch, nextTick, onBeforeUnmount } from 'vue'
import { S, ensureOpen, toast } from '../../../store'
import DbIcon from '../../DbIcon.vue'
import {
  txt, engineOf, isSqlConn, connLabel, schemaNames,
  fmtTime, fmtElapsed, fmtErr, rawErr, stateColor, stateLabel,
  fetchSchemas, fetchTables, buildTransferTemplate, applyTransfer,
  listJobs as apiListJobs, jobStatus, cancelJob, resumeJob,
  listTemplates, getTemplate, deleteTemplate
} from './sync-data/syncApi'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

let alive = true
let inited = false
let seqSrc = 0
let seqTgt = 0
let pollTimer = null
let tblTimer = null
let jobsBusy = false
let jobsAgain = false
let jobsSeq = 0
let jobsSig = ''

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

/* ---------- 元数据缓存 ---------- */
const cache = reactive({
  schemas: {},
  schemaErr: {},
  schemaLoading: {},
  tables: {},
  tablesErr: {},
  tablesLoaded: {}
})
const connCid = {}
const schemaPromises = new Map()
const tablePromises = new Map()

/* ---------- 页面状态（与参考页真实实现字段对齐） ---------- */
const st = reactive({
  tab: 'transfer',
  src: '', srcDb: '', tgt: '', tgtDb: '',
  selected: {}, selectedKey: '', tblFilter: '', tblFilterInput: '', tblShow: 100,
  preview: null, previewSummary: null, savedAs: '', previewStale: false,
  previewBusy: false, applyBusy: false, errorMsg: '', staleHint: '',
  jobs: [], jobsRendered: false, jobsErr: '', jobsRefreshing: false,
  detailId: '', detailJson: null, detailErr: '',
  tpls: [], tplsRendered: false, tplsErr: '', tplsActErr: '', tplsStorage: '', tplsBusy: false,
  loadedTpl: null, tplActionBusy: false, pvShow: 30,
  optStructure: true, optData: true, optCreate: true, optTruncate: false,
  optAutoMap: true, optVerify: false, optConflict: 'insert',
  where: '', maxRows: 0, batchRows: 1000, saveAs: '',
  sourceLoadErr: '', tgtLoadErr: '', jobAct: {}
})

/* ---------- 二次确认弹窗 ---------- */
const confirmState = reactive({
  open: false,
  action: '',
  title: '',
  target: '',
  message: '',
  okText: '确认执行',
  danger: true,
  ack: false,
  resolve: null
})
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
    confirmState.okText = opts.okText || '确认执行'
    confirmState.danger = opts.danger !== false
    confirmState.ack = false
    confirmState.resolve = resolve
    nextTick(() => {
      try {
        const el = document.getElementById('sdCfAck')
        if (el) el.focus()
      } catch (e) {}
    })
  })
}

function closeConfirm(yes) {
  const fn = confirmState.resolve
  confirmState.resolve = null
  confirmState.open = false
  if (fn) fn(!!yes)
}

function confirmDlg(opts) {
  return showConfirm(opts)
}

/* ---------- 派生：连接与库 ---------- */
const srcConn = computed(() => findConn(st.src))
const tgtConn = computed(() => findConn(st.tgt))
const srcSchemas = computed(() => schemaNames(cache.schemas[st.src] || []))
const tgtSchemas = computed(() => schemaNames(cache.schemas[st.tgt] || []))

function schemaOptions(connId) {
  if (!connId) return [{ value: '', label: '—' }]
  if (cache.schemaLoading[connId]) return [{ value: '', label: '加载中…' }]
  if (!cache.schemas[connId] && cache.schemaErr[connId]) return [{ value: '', label: '加载失败' }]
  const names = schemaNames(cache.schemas[connId] || [])
  if (!names.length) return [{ value: '', label: '—' }]
  return names.map(n => ({ value: n, label: n }))
}

const srcDbOptions = computed(() => schemaOptions(st.src))
const tgtDbOptions = computed(() => schemaOptions(st.tgt))

const srcDbSelect = computed(() => {
  const c = srcConn.value
  if (!c) return ''
  if (cache.schemaLoading[c.id]) return ''
  const names = srcSchemas.value
  if (!names.length) return ''
  if (names.indexOf(st.srcDb) >= 0) return st.srcDb
  return names[0]
})

const tgtDbSelect = computed(() => {
  const c = tgtConn.value
  if (!c) return ''
  if (cache.schemaLoading[c.id]) return ''
  const names = tgtSchemas.value
  if (!names.length) return ''
  if (names.indexOf(st.tgtDb) >= 0) return st.tgtDb
  return names[0]
})

/* ---------- 派生：表选择 ---------- */
const srcTableKey = computed(() => {
  const c = srcConn.value
  return c && st.srcDb ? c.id + '|' + st.srcDb : ''
})

const srcTables = computed(() => {
  const k = srcTableKey.value
  return k ? (cache.tables[k] || []) : []
})

const filteredTables = computed(() => {
  const qv = String(st.tblFilter || '').trim().toLowerCase()
  const all = srcTables.value
  if (!qv) return all
  return all.filter(x => String((x && x.name) || '').toLowerCase().indexOf(qv) >= 0)
})

const tableShowLimit = computed(() => Math.max(100, Number(st.tblShow) || 100))
const shownTables = computed(() => filteredTables.value.slice(0, tableShowLimit.value))

const selectedCount = computed(() =>
  Object.keys(st.selected || {}).filter(k => st.selected[k]).length
)

const tableBoxError = computed(() => {
  if (st.sourceLoadErr) return st.sourceLoadErr
  const k = srcTableKey.value
  if (srcConn.value && st.srcDb && k && cache.tablesErr[k]) return cache.tablesErr[k]
  return ''
})

const srcTablesLoaded = computed(() => {
  const k = srcTableKey.value
  return !!(k && cache.tablesLoaded[k])
})

const tblInfo = computed(() => {
  const c = srcConn.value
  if (!c || !st.srcDb) return ''
  const k = srcTableKey.value
  if (!k || !cache.tablesLoaded[k] || cache.tablesErr[k]) return ''
  const all = srcTables.value
  const shown = shownTables.value
  return '共 ' + all.length + ' 张 · 显示 ' + shown.length + ' · 已选 ' + selectedCount.value
})

/* ---------- 派生：模板预览 ---------- */
const staleText = computed(() => {
  if (st.staleHint) return st.staleHint
  if (st.preview && st.previewStale) return '配置已变更，请重新生成预览'
  if (st.preview && !st.previewStale) return '预览已生成，可点击「开始传输」创建后台任务'
  return ''
})

const loadedTplTemplate = computed(() => (st.loadedTpl && st.loadedTpl.template) || {})
const loadedTplTables = computed(() => {
  const t = loadedTplTemplate.value || {}
  return Array.isArray(t.tables) ? t.tables : []
})
const loadedTplMetaText = computed(() => {
  const lt = loadedTplTemplate.value || {}
  return txt(lt.source_schema) + ' → ' + txt(lt.target_schema) + ' · ' +
    loadedTplTables.value.length + ' 张表 · conflict ' + txt(lt.conflict || 'insert')
})
const loadedTplNamesText = computed(() => {
  const tbls = loadedTplTables.value
  const names0 = tbls.slice(0, 30).map(x => txt(x.source_table) + ' → ' + txt(x.target_table || x.source_table)).join('、')
  return names0 + (tbls.length > 30 ? ' …（其余 ' + (tbls.length - 30) + ' 张）' : '')
})

const previewTables = computed(() => {
  const t = st.preview
  return t && Array.isArray(t.tables) ? t.tables : []
})
const previewTotal = computed(() => previewTables.value.length)
const previewShowN = computed(() => {
  const lim = Number(st.pvShow) || 30
  return Math.min(previewTotal.value, lim)
})
const previewShown = computed(() => previewTables.value.slice(0, previewShowN.value))
const previewWarnings = computed(() => {
  const t = st.preview
  return t && Array.isArray(t.warnings) ? t.warnings : []
})
const previewSummaryText = computed(() => {
  const t = st.preview || {}
  const sum = st.previewSummary || {}
  const total = previewTotal.value
  return '表 ' + txt(sum.tables_total != null ? sum.tables_total : total) +
    ' · 新建 ' + txt(sum.create_tables != null ? sum.create_tables : '—') +
    ' · 已存在 ' + txt(sum.existing_tables != null ? sum.existing_tables : '—') +
    ' · 列 ' + txt(sum.columns_total != null ? sum.columns_total : '—') +
    ' · 警告 ' + txt(sum.warnings_total != null ? sum.warnings_total : '—')
})
const previewMetaText = computed(() => {
  const t = st.preview || {}
  let m = '模板：' + txt(t.source_schema) + ' → ' + txt(t.target_schema) +
    ' · ' + txt(t.source_backend) + ' → ' + txt(t.target_backend) +
    ' · conflict ' + txt(t.conflict || 'insert') +
    ' · structure ' + (t.include_structure ? '是' : '否') +
    ' / data ' + (t.include_data ? '是' : '否')
  if (t.where) m += ' · where ' + t.where
  if (Number(t.max_rows) > 0) m += ' · max_rows ' + t.max_rows
  if (Number(t.batch_rows) > 0) m += ' · batch_rows ' + t.batch_rows
  return m
})

function previewColumns(tb) {
  return tb && Array.isArray(tb.columns) ? tb.columns.slice(0, 50) : []
}
function previewColumnTotal(tb) {
  return tb && Array.isArray(tb.columns) ? tb.columns.length : 0
}
function tableWarnings(tb) {
  return tb && Array.isArray(tb.warnings) ? tb.warnings : []
}
function tablePk(tb) {
  const pk = tb && tb.primary_key
  if (Array.isArray(pk)) {
    return pk.filter(x => x != null && String(x) !== '').join(', ')
  }
  return pk == null ? '' : String(pk)
}
function previewDdl(tb) {
  const raw = tb && tb.create_ddl != null ? String(tb.create_ddl) : ''
  const lines = raw.split('\n')
  return lines.slice(0, 120).join('\n') +
    (lines.length > 120 ? '\n-- …（DDL 过长，仅显示前 120 行，共 ' + lines.length + ' 行）' : '')
}

/* ---------- 派生：任务与模板库 ---------- */
const jobsCountText = computed(() => (st.jobs.length ? '(' + st.jobs.length + ')' : ''))
const sortedJobs = computed(() => st.jobs.slice().sort((a, b) => {
  const ta = Number(a && a.started_at_ms) || 0
  const tb = Number(b && b.started_at_ms) || 0
  if (tb !== ta) return tb - ta
  return String((b && b.job_id) || '').localeCompare(String((a && a.job_id) || ''))
}).slice(0, 100))

const tplCountText = computed(() => (st.tpls.length ? '(' + st.tpls.length + ')' : ''))
const shownTpls = computed(() => st.tpls.slice(0, 100))
const tplsErrText = computed(() => [st.tplsErr, st.tplsActErr].filter(Boolean).join('\n'))

const jobDetailResultText = computed(() => {
  const j = st.detailJson
  if (!j || !j.result) return ''
  let res
  try { res = JSON.stringify(j.result, null, 2) } catch (e) { res = String(j.result) }
  if (res.length > 4000) return res.slice(0, 4000) + '\n…（已截断）'
  return res
})
const jobDetailResultParts = computed(() => {
  const j = st.detailJson
  const r = j && j.result
  if (!r || typeof r !== 'object') return []
  const parts = []
  ;['rows_inserted', 'rows_updated', 'rows_skipped', 'rows_written', 'content_verified',
    'content_rows_checked', 'content_mismatches', 'verify_content_failed'].forEach(k => {
    if (r[k] !== undefined) {
      parts.push(k + '=' + (typeof r[k] === 'boolean' ? (r[k] ? 'true' : 'false') : txt(r[k])))
    }
  })
  return parts
})
const jobDetailLine = computed(() => {
  const j = st.detailJson
  if (!j) return ''
  return '状态 ' + stateLabel(txt(j.state)) + ' · 百分 ' + (Number(j.percent) || 0).toFixed(1) + '%' +
    ' · 表 ' + txt(j.tables_done || 0) + '/' + txt(j.tables_total || 0) +
    ' · 读 ' + txt(j.rows_read || 0) + ' 行 · 写 ' + txt(j.rows_written || 0) + ' 行' +
    ' · 耗时 ' + fmtElapsed(j.elapsed_ms) +
    (j.current_table ? ' · 当前表 ' + txt(j.current_table) : '')
})

function pctOf(x) {
  let pct = Number(x && x.percent)
  if (!isFinite(pct)) pct = 0
  pct = Math.max(0, Math.min(100, pct))
  return pct
}
function jobErrs(x) {
  const errs = []
  if (x && x.error) errs.push(txt(x.error))
  if (x && Array.isArray(x.failures)) x.failures.slice(0, 3).forEach(f => errs.push(txt(f)))
  return errs
}
function jobStateText(x) {
  const s = txt((x && x.state) || '')
  return stateLabel(s) + ((x && x.cancel_requested && s === 'running') ? '（取消中）' : '')
}

/* ---------- 通用工具 ---------- */
function setErr(msg) {
  st.errorMsg = msg ? String(msg) : ''
}
function markStale() {
  if (st.preview) st.previewStale = true
  st.staleHint = ''
}
function readOpts() {
  return {
    structure: !!st.optStructure,
    data: !!st.optData,
    create_tables: !!st.optCreate,
    truncate: !!st.optTruncate,
    auto_map: !!st.optAutoMap,
    verify_content: !!st.optVerify,
    conflict: st.optConflict || 'insert',
    where: String(st.where || '').trim(),
    max_rows: Math.max(0, parseInt(String(st.maxRows || '0'), 10) || 0),
    batch_rows: Math.min(10000, Math.max(1, parseInt(String(st.batchRows || '1000'), 10) || 1000)),
    save_as: String(st.saveAs || '').trim()
  }
}

/* ---------- 页签切换 ---------- */
function switchTab(k) {
  if (st.tab === 'jobs' && k !== 'jobs') stopPoll()
  st.tab = k
  if (k === 'jobs') {
    loadJobs(true)
  } else if (k === 'templates') {
    loadTpls()
  }
}
function onTabClick(k) {
  if (k && k !== st.tab) switchTab(k)
}

/* ---------- 加载库 / 表 ---------- */
function loadSchemas(conn) {
  if (!conn) return Promise.reject(new Error('缺少连接'))
  const key = conn.id
  if (cache.schemas[key]) return Promise.resolve(cache.schemas[key])
  if (schemaPromises.has(key)) return schemaPromises.get(key)
  cache.schemaLoading[key] = true
  const pr = (async () => {
    try {
      let cid = ''
      try {
        cid = txt(await ensureOpen(conn))
      } catch (e) {
        const m = fmtErr(e)
        cache.schemaErr[key] = m
        throw new Error(m)
      }
      if (!cid) {
        const m = '无法获取连接会话标识'
        cache.schemaErr[key] = m
        throw new Error(m)
      }
      connCid[key] = cid
      const j = await fetchSchemas(cid)
      if (j && j.ok === true) {
        const list = Array.isArray(j.schemas) ? j.schemas : []
        cache.schemas[key] = list
        cache.schemaErr[key] = ''
        return list
      }
      const msg = rawErr(j, '加载库列表失败')
      cache.schemaErr[key] = msg
      throw new Error(msg)
    } catch (e) {
      if (!cache.schemaErr[key]) cache.schemaErr[key] = fmtErr(e)
      throw e
    } finally {
      cache.schemaLoading[key] = false
      schemaPromises.delete(key)
    }
  })()
  schemaPromises.set(key, pr)
  return pr
}

function loadTables(conn, schema) {
  if (!conn || !schema) return Promise.resolve([])
  const key = conn.id + '|' + schema
  if (cache.tablesLoaded[key]) return Promise.resolve(cache.tables[key] || [])
  if (tablePromises.has(key)) return tablePromises.get(key)
  const cid = connCid[conn.id]
  if (!cid) return Promise.reject(new Error('连接尚未就绪'))
  const pr = (async () => {
    try {
      const j = await fetchTables(cid, schema)
      if (j && j.ok === true) {
        const list = Array.isArray(j.tables) ? j.tables : []
        cache.tables[key] = list
        cache.tablesLoaded[key] = true
        cache.tablesErr[key] = ''
        return list
      }
      const msg = rawErr(j, '加载表列表失败')
      cache.tablesErr[key] = msg
      throw new Error(msg)
    } catch (e) {
      if (!cache.tablesErr[key]) cache.tablesErr[key] = fmtErr(e)
      throw e
    } finally {
      tablePromises.delete(key)
    }
  })()
  tablePromises.set(key, pr)
  return pr
}

async function loadSource(initial) {
  const conn = findConn(st.src)
  if (!conn) {
    st.sourceLoadErr = ''
    return
  }
  const seq = ++seqSrc
  st.sourceLoadErr = ''
  let list
  try {
    list = await loadSchemas(conn)
  } catch (e) {
    if (!alive || seq !== seqSrc) return
    st.sourceLoadErr = fmtErr(e)
    return
  }
  if (!alive || seq !== seqSrc) return
  const names = schemaNames(list)
  let def = ''
  try {
    if (S.treeCurDb && S.treeCurDb.connId === conn.id && names.indexOf(S.treeCurDb.name) >= 0) {
      def = S.treeCurDb.name
    }
  } catch (e) {}
  if (!def) def = txt(conn.dbname || (conn._saved && conn._saved.database))
  if (names.indexOf(def) < 0) def = names[0] || ''
  if (initial || !st.srcDb || names.indexOf(st.srcDb) < 0) {
    st.srcDb = def
  }
  onSrcDbChange()
}

async function loadTarget(initial) {
  const conn = findConn(st.tgt)
  if (!conn) {
    st.tgtLoadErr = ''
    return
  }
  const seq = ++seqTgt
  st.tgtLoadErr = ''
  let list
  try {
    list = await loadSchemas(conn)
  } catch (e) {
    if (!alive || seq !== seqTgt) return
    st.tgtLoadErr = fmtErr(e)
    return
  }
  if (!alive || seq !== seqTgt) return
  st.tgtLoadErr = ''
  const names = schemaNames(list)
  let def = ''
  const sc = srcConn.value
  if (sc && sc.id === conn.id && st.srcDb) {
    for (let i = 0; i < names.length; i++) {
      if (names[i] !== st.srcDb) {
        def = names[i]
        break
      }
    }
  }
  if (!def) def = txt(conn.dbname || (conn._saved && conn._saved.database))
  if (names.indexOf(def) < 0) def = names[0] || ''
  if (initial || !st.tgtDb || names.indexOf(st.tgtDb) < 0) {
    st.tgtDb = def
  }
}

function onSrcDbChange(val) {
  if (val !== undefined) st.srcDb = val || ''
  const conn = findConn(st.src)
  if (!conn) return
  st.sourceLoadErr = ''
  const key = conn.id + '|' + st.srcDb
  if (st.selectedKey !== key) {
    st.selectedKey = key
    st.selected = {}
    st.tblShow = 100
    st.tblFilter = ''
    st.tblFilterInput = ''
    if (tblTimer) {
      clearTimeout(tblTimer)
      tblTimer = null
    }
  }
  markStale()
  if (st.srcDb) {
    loadTables(conn, st.srcDb).catch(() => {})
  }
}

function onSrcChange(val) {
  st.src = val || ''
  st.srcDb = ''
  st.selected = {}
  st.selectedKey = ''
  st.pvShow = 30
  markStale()
  loadSource(true)
}

function onTgtChange(val) {
  st.tgt = val || ''
  st.tgtDb = ''
  st.tgtLoadErr = ''
  markStale()
  loadTarget(true)
}

function onTgtDbChange(val) {
  st.tgtDb = val || ''
  markStale()
}

function onSwap() {
  if (!st.src || !st.tgt) return
  const a = st.src, ad = st.srcDb, b = st.tgt, bd = st.tgtDb
  st.src = b
  st.srcDb = bd
  st.tgt = a
  st.tgtDb = ad
  st.selected = {}
  st.selectedKey = ''
  st.tblFilter = ''
  st.tblFilterInput = ''
  if (tblTimer) {
    clearTimeout(tblTimer)
    tblTimer = null
  }
  markStale()
  loadSource(true)
  loadTarget(true)
}

function initConnections() {
  const list = conns.value
  if (!list.length) {
    st.src = ''
    st.srcDb = ''
    st.tgt = ''
    st.tgtDb = ''
    st.selected = {}
    st.selectedKey = ''
    return
  }
  let cur = null
  try {
    if (S.treeCurDb) cur = findConn(S.treeCurDb.connId, list)
  } catch (e) {}
  if (!cur && props.conn && props.conn.id) cur = findConn(props.conn.id, list)
  if (!cur && S.curConnId) cur = findConn(S.curConnId, list)
  if (!cur) cur = list[0]
  st.src = cur.id
  st.srcDb = ''
  st.selected = {}
  st.selectedKey = ''
  let tgt = null
  for (let i = 0; i < list.length; i++) {
    if (list[i].id !== st.src && engineOf(list[i]) === engineOf(cur)) {
      tgt = list[i]
      break
    }
  }
  if (!tgt) {
    for (let j = 0; j < list.length; j++) {
      if (list[j].id !== st.src) {
        tgt = list[j]
        break
      }
    }
  }
  if (!tgt) tgt = cur
  st.tgt = tgt.id
  st.tgtDb = ''
  inited = true
  st.sourceLoadErr = ''
  st.tgtLoadErr = ''
  loadSource(true)
  loadTarget(true)
}

/* ---------- 表选择交互 ---------- */
function onTblQInput() {
  if (tblTimer) clearTimeout(tblTimer)
  const v = st.tblFilterInput
  tblTimer = setTimeout(() => {
    tblTimer = null
    if (!alive) return
    st.tblFilter = v
    st.tblShow = 100
  }, 200)
}

function onTableCheck(name, checked) {
  st.selected[name] = !!checked
  markStale()
}

function onTableMore() {
  st.tblShow = (st.tblShow || 100) + 100
}

function selectAllTables() {
  const conn = srcConn.value
  if (!conn || !st.srcDb) return
  const lim = st.tblShow || 100
  filteredTables.value.filter((x, i) => i < lim).forEach(x => {
    const nm = txt(x && x.name)
    if (nm) st.selected[nm] = true
  })
  markStale()
}

function clearSelected() {
  st.selected = {}
  markStale()
}

/* ---------- 模板预览 / 开始传输 ---------- */
async function doPreview() {
  if (st.previewBusy) return
  const sc = findConn(st.src)
  const tc = findConn(st.tgt)
  if (!sc || !tc) {
    setErr('请先选择源连接与目标连接')
    return
  }
  if (!st.srcDb || !st.tgtDb) {
    setErr('请先选择源库与目标库')
    return
  }
  if (st.src === st.tgt && st.srcDb === st.tgtDb) {
    setErr('源库与目标库相同，请选择不同的库或连接')
    return
  }
  const o = readOpts()
  setErr('')
  st.previewBusy = true
  const selTables = Object.keys(st.selected).filter(k => st.selected[k])
  const body = {
    src_connection_id: '',
    dst_connection_id: '',
    src_schema: st.srcDb,
    dst_schema: st.tgtDb,
    structure: o.structure,
    data: o.data,
    create_tables: o.create_tables,
    truncate: o.truncate,
    auto_map: o.auto_map,
    conflict: o.conflict,
    verify_content: o.verify_content,
    max_rows: o.max_rows,
    batch_rows: o.batch_rows
  }
  if (selTables.length) body.tables = selTables
  if (o.where) body.where = o.where
  if (o.save_as) {
    body.save_as = o.save_as
    body.description = '创建于 Web 数据同步传输'
  }
  try {
    const ids = await Promise.all([ensureOpen(sc), ensureOpen(tc)])
    if (!alive) return
    body.src_connection_id = txt(ids[0])
    body.dst_connection_id = txt(ids[1])
    const j = await buildTransferTemplate(body)
    if (!alive) return
    st.previewBusy = false
    if (!j || j.ok !== true) {
      const msg = rawErr(j, '生成传输模板失败')
      setErr(msg)
      toast('生成预览失败：' + msg.slice(0, 120), 'i-x')
      return
    }
    st.preview = j.template || null
    st.previewSummary = j.summary || null
    st.savedAs = txt(j.saved_as || o.save_as || '')
    st.previewStale = false
    st.pvShow = 30
    st.staleHint = ''
    try {
      let sumCopy = null
      try { sumCopy = st.previewSummary ? JSON.parse(JSON.stringify(st.previewSummary)) : null } catch (e2) {}
      window.__uvLastTransferPreview = {
        ok: true, summary: sumCopy, saved_as: st.savedAs, at: Date.now()
      }
    } catch (e) {}
    setErr('')
    const sm = st.previewSummary || {}
    toast('预览已生成：表 ' + txt(sm.tables_total != null ? sm.tables_total : 0) +
      ' · 列 ' + txt(sm.columns_total != null ? sm.columns_total : 0) +
      (st.savedAs ? '（已保存模板 ' + st.savedAs + '）' : ''), 'i-check')
  } catch (e) {
    if (!alive) return
    st.previewBusy = false
    setErr('生成传输模板失败：' + fmtErr(e))
  }
}

function startJobThenGoJobs(j) {
  try {
    window.__uvLastTransfer = {
      kind: 'start', job_id: txt(j && j.job_id), ok: true, at: Date.now()
    }
  } catch (e) {}
  toast('已创建后台传输任务 ' + txt(j && j.job_id), 'i-check')
  switchTab('jobs')
}

async function doApply() {
  if (st.applyBusy) return
  if (!st.preview || st.previewStale) {
    toast(st.previewStale ? '配置已变更，请先重新生成预览' : '请先生成模板预览', 'i-x')
    setErr('请先生成模板预览（配置变更后需重新生成）')
    return
  }
  const sc = findConn(st.src)
  const tc = findConn(st.tgt)
  if (!sc || !tc) {
    setErr('请先选择源连接与目标连接')
    return
  }
  const o = readOpts()
  const yes = await confirmDlg({
    action: '执行数据传输',
    title: '确认执行数据传输？',
    target: txt(sc.name) + '.' + st.srcDb + ' → ' + txt(tc.name) + '.' + st.tgtDb,
    message: '将按模板把数据传输到目标库（conflict=' + o.conflict + (o.truncate ? '，truncate=先清空目标表' : '') + '），会写入/更新目标库数据，请确认。',
    okText: '确认执行',
    danger: true
  })
  if (!yes || !alive) return
  st.applyBusy = true
  setErr('')
  try {
    const ids = await Promise.all([ensureOpen(sc), ensureOpen(tc)])
    if (!alive) return
    const j = await applyTransfer({
      src_connection_id: txt(ids[0]),
      dst_connection_id: txt(ids[1]),
      template: st.preview,
      structure: o.structure,
      data: o.data,
      async: true,
      verify: true
    })
    if (!alive) return
    st.applyBusy = false
    if (j && j.ok === true && j.accepted === true && j.job_id) {
      startJobThenGoJobs(j)
    } else {
      const msg = rawErr(j, '创建后台传输任务失败')
      setErr(msg)
      toast('开始传输失败：' + msg.slice(0, 120), 'i-x')
    }
  } catch (e) {
    if (!alive) return
    st.applyBusy = false
    setErr('开始传输失败：' + fmtErr(e))
  }
}

function showTemplateActionErr(msg, prefix) {
  const m = msg ? String(msg) : ''
  if (!m) return
  const text = prefix ? prefix + m : m
  if (st.tab === 'templates') st.tplsActErr = text
  else setErr(text)
}

async function runTemplateApply(name) {
  if (!name || st.applyBusy) return
  const sc = findConn(st.src)
  const tc = findConn(st.tgt)
  if (!sc || !tc) {
    const msg = '请先在“新建传输”页选择源/目标连接'
    showTemplateActionErr(msg)
    toast(msg, 'i-x')
    return
  }
  const yes = await confirmDlg({
    action: '执行已保存传输模板',
    title: '确认按模板执行传输？',
    target: txt(sc.name) + ' → ' + txt(tc.name) + ' · 模板 ' + name,
    message: '将使用当前选择的源/目标连接与已保存模板 ' + name + ' 创建后台传输任务（写入目标库），请确认。',
    okText: '确认执行',
    danger: true
  })
  if (!yes || !alive) return
  st.applyBusy = true
  st.tplsActErr = ''
  setErr('')
  try {
    const ids = await Promise.all([ensureOpen(sc), ensureOpen(tc)])
    if (!alive) return
    const j = await applyTransfer({
      src_connection_id: txt(ids[0]),
      dst_connection_id: txt(ids[1]),
      template_name: name,
      async: true,
      verify: true
    })
    if (!alive) return
    st.applyBusy = false
    if (j && j.ok === true && j.accepted === true && j.job_id) {
      startJobThenGoJobs(j)
    } else {
      const msg = rawErr(j, '执行模板失败')
      setErr(msg)
      showTemplateActionErr(msg)
      toast('执行模板失败：' + msg.slice(0, 120), 'i-x')
    }
  } catch (e) {
    if (!alive) return
    st.applyBusy = false
    const msg = fmtErr(e)
    setErr('执行模板失败：' + msg)
    showTemplateActionErr(msg, '执行模板失败：')
  }
}

function unloadTpl() {
  st.loadedTpl = null
}

/* ---------- 后台任务 ---------- */
function stopPoll() {
  if (pollTimer) {
    clearTimeout(pollTimer)
    pollTimer = null
  }
}

function schedulePoll() {
  stopPoll()
  if (!alive || st.tab !== 'jobs') return
  const anyRun = (st.jobs || []).some(x => x && x.state === 'running')
  if (!anyRun) return
  pollTimer = setTimeout(() => {
    pollTimer = null
    if (!alive || st.tab !== 'jobs') return
    loadJobs(false)
  }, 900)
}

async function loadJobs(manual) {
  if (jobsBusy) {
    if (manual) jobsAgain = true
    return
  }
  jobsBusy = true
  const seq = ++jobsSeq
  if (manual) st.jobsRefreshing = true
  try {
    const j = await apiListJobs()
    jobsBusy = false
    if (manual) st.jobsRefreshing = false
    if (!alive) return
    if (seq !== jobsSeq) return
    if (!j || j.ok !== true) {
      st.jobsErr = rawErr(j, '加载后台任务失败')
      schedulePoll()
      return
    }
    st.jobsErr = ''
    const jobs = Array.isArray(j.jobs) ? j.jobs : []
    const sig = JSON.stringify(jobs.map(x => [
      x.job_id, x.state, x.percent, x.rows_written, x.rows_read,
      x.tables_done, x.tables_total, x.cancel_requested, x.current_table, x.error
    ]))
    if (sig !== jobsSig || manual) {
      jobsSig = sig
      st.jobs = jobs
      st.jobsRendered = true
    }
    schedulePoll()
    if (jobsAgain) {
      jobsAgain = false
      loadJobs(false)
    }
  } catch (e) {
    jobsBusy = false
    if (manual) st.jobsRefreshing = false
    if (!alive) return
    if (seq !== jobsSeq) return
    st.jobsErr = fmtErr(e)
    schedulePoll()
  }
}

async function loadJobDetail(id) {
  st.detailId = id
  st.detailJson = null
  st.detailErr = ''
  try {
    const j = await jobStatus(id)
    if (!alive || st.detailId !== id) return
    if (!j || j.ok !== true) {
      st.detailErr = rawErr(j, '加载任务详情失败')
      return
    }
    st.detailJson = j
  } catch (e) {
    if (!alive || st.detailId !== id) return
    st.detailErr = fmtErr(e)
  }
}

async function jobCancel(id) {
  if (!id || st.jobAct['cancel:' + id]) return
  st.jobAct['cancel:' + id] = true
  try {
    const j = await cancelJob(id)
    if (!alive) return
    if (!j || j.ok !== true) {
      const msg = rawErr(j, '取消失败')
      st.jobsErr = msg
      toast('取消失败：' + msg.slice(0, 120), 'i-x')
      return
    }
    st.jobsErr = ''
    toast(j.already_finished
      ? ('任务已结束（' + stateLabel(txt(j.state)) + '）')
      : '已请求取消，等待批次边界停止', 'i-check')
    loadJobs(true)
  } catch (e) {
    if (alive) {
      const msg = fmtErr(e)
      st.jobsErr = msg
      toast('取消失败：' + msg, 'i-x')
    }
  } finally {
    st.jobAct['cancel:' + id] = false
  }
}

async function jobResume(id) {
  if (!id || st.jobAct['resume:' + id]) return
  st.jobAct['resume:' + id] = true
  try {
    const j = await resumeJob(id)
    if (!alive) return
    if (j && j.ok === true) {
      st.jobsErr = ''
      toast('已从检查点续传 ' + id, 'i-check')
      st.detailId = ''
      loadJobs(true)
      return
    }
    const msg = rawErr(j, '续传失败')
    const conn = findConn(st.src)
    const tconn = findConn(st.tgt)
    if (conn && tconn && /连接|connection/i.test(msg)) {
      try {
        const ids = await Promise.all([ensureOpen(conn), ensureOpen(tconn)])
        if (!alive) return
        const j2 = await resumeJob(id, {
          src_connection_id: txt(ids[0]),
          dst_connection_id: txt(ids[1])
        })
        if (!alive) return
        if (j2 && j2.ok === true) {
          st.jobsErr = ''
          toast('已从检查点续传 ' + id, 'i-check')
          st.detailId = ''
          loadJobs(true)
        } else {
          const msg2 = rawErr(j2, '续传失败')
          st.jobsErr = msg2
          toast('续传失败：' + msg2.slice(0, 120), 'i-x')
        }
      } catch (e2) {
        if (alive) {
          const msg2 = fmtErr(e2)
          st.jobsErr = msg2
          toast('续传失败：' + msg2, 'i-x')
        }
      }
    } else {
      st.jobsErr = msg
      toast('续传失败：' + msg.slice(0, 120), 'i-x')
    }
  } catch (e) {
    if (alive) {
      const msg = fmtErr(e)
      st.jobsErr = msg
      toast('续传失败：' + msg, 'i-x')
    }
  } finally {
    st.jobAct['resume:' + id] = false
  }
}

/* ---------- 传输模板库 ---------- */
async function loadTpls() {
  if (st.tplsBusy) return
  st.tplsBusy = true
  st.tplsActErr = ''
  try {
    const j = await listTemplates()
    if (!alive) return
    st.tplsBusy = false
    st.tplsRendered = true
    if (!j || j.ok !== true) {
      st.tplsErr = rawErr(j, '加载传输模板失败')
      return
    }
    st.tplsErr = ''
    st.tplsActErr = ''
    st.tpls = Array.isArray(j.templates) ? j.templates : []
    st.tplsStorage = txt(j.storage)
  } catch (e) {
    if (!alive) return
    st.tplsBusy = false
    st.tplsRendered = true
    st.tplsErr = fmtErr(e)
  }
}

async function tplLoad(name) {
  if (st.tplActionBusy) return
  st.tplActionBusy = true
  st.tplsActErr = ''
  try {
    const j = await getTemplate(name)
    if (!alive) return
    st.tplActionBusy = false
    if (!j || j.ok !== true) {
      const msg = rawErr(j, '加载模板失败')
      st.tplsActErr = msg
      toast('载入模板失败：' + msg.slice(0, 120), 'i-x')
      return
    }
    st.loadedTpl = { name: name, template: j.template || {} }
    st.preview = null
    st.previewSummary = null
    st.previewStale = false
    st.staleHint = ''
    switchTab('transfer')
    toast('已载入模板 ' + name, 'i-check')
  } catch (e) {
    if (!alive) return
    st.tplActionBusy = false
    const msg = fmtErr(e)
    st.tplsActErr = msg
    toast('载入模板失败：' + msg, 'i-x')
  }
}

async function tplDelete(name) {
  const yes = await confirmDlg({
    action: '删除传输模板',
    title: '确认删除传输模板？',
    target: name,
    message: '将从模板库删除已保存的模板 ' + name + '，此操作不可撤销。',
    okText: '确认删除',
    danger: true
  })
  if (!yes || !alive) return
  if (st.tplActionBusy) return
  st.tplActionBusy = true
  st.tplsActErr = ''
  try {
    const j = await deleteTemplate(name)
    if (!alive) return
    st.tplActionBusy = false
    if (!j || j.ok !== true) {
      const msg = rawErr(j, '删除模板失败')
      st.tplsActErr = msg
      toast('删除模板失败：' + msg.slice(0, 120), 'i-x')
      return
    }
    if (st.loadedTpl && st.loadedTpl.name === name) st.loadedTpl = null
    toast('已删除模板 ' + name, 'i-check')
    loadTpls()
  } catch (e) {
    if (!alive) return
    st.tplActionBusy = false
    const msg = fmtErr(e)
    st.tplsActErr = msg
    toast('删除模板失败：' + msg, 'i-x')
  }
}

/* ---------- 连接列表变化 ---------- */
watch(() => conns.value.map(c => c.id).join('|'), () => {
  if (!alive) return
  if (!conns.value.length) {
    inited = false
    st.src = ''
    st.srcDb = ''
    st.tgt = ''
    st.tgtDb = ''
    st.selected = {}
    st.selectedKey = ''
    return
  }
  if (!inited || !findConn(st.src) || !findConn(st.tgt)) {
    initConnections()
  }
})

onBeforeUnmount(() => {
  alive = false
  stopPoll()
  if (tblTimer) {
    clearTimeout(tblTimer)
    tblTimer = null
  }
  if (confirmState.open) closeConfirm(false)
})

initConnections()
</script>

<template>
  <div class="pane active" role="tabpanel" :data-tab="tab && tab.id">
    <div class="pane-body">

      <div class="mod-tabs sd-tabs" style="display:flex;flex-wrap:wrap;gap:6px;margin-bottom:10px">
        <button type="button" class="btn ghost sd-tab" :class="{ on: st.tab === 'transfer' }" data-k="transfer" @click="onTabClick('transfer')">
          <svg class="ic" aria-hidden="true"><use href="#i-refresh" /></svg>新建传输
        </button>
        <button type="button" class="btn ghost sd-tab" :class="{ on: st.tab === 'jobs' }" data-k="jobs" @click="onTabClick('jobs')">
          <svg class="ic" aria-hidden="true"><use href="#i-hist" /></svg>后台任务 <span id="sdJobsCount" class="dim">{{ jobsCountText }}</span>
        </button>
        <button type="button" class="btn ghost sd-tab" :class="{ on: st.tab === 'templates' }" data-k="templates" @click="onTabClick('templates')">
          <svg class="ic" aria-hidden="true"><use href="#i-copy" /></svg>传输模板 <span id="sdTplCount" class="dim">{{ tplCountText }}</span>
        </button>
      </div>

      <div class="sd-body">
        <!-- ================= 新建传输 ================= -->
        <div id="sdTab-transfer" v-show="st.tab === 'transfer'">
          <div class="card">
            <div class="card-h">
              <svg class="ic" aria-hidden="true"><use href="#i-refresh" /></svg>数据同步传输
              <span class="muted">POST /api/transfer/template · /api/transfer/apply · 仅 SQL 引擎</span>
              <span class="spacer"></span>
              <span class="muted">源 → 目标（目标库将被写入）</span>
            </div>
            <div class="card-b">
              <div style="display:flex;gap:10px;flex-wrap:wrap;align-items:flex-end">
                <label class="field">源连接
                  <span class="sd-conn-wrap">
                    <DbIcon v-if="srcConn" :kind="srcConn.db || 'mysql'" />
                    <select id="sdSrc" class="sd-conn-sel" :value="st.src" @change="onSrcChange($event.target.value)">
                      <option v-if="!conns.length" value="">没有可用的 SQL 连接</option>
                      <option v-for="c in conns" :key="c.id" :value="c.id">{{ connLabel(c) }}</option>
                    </select>
                  </span>
                </label>
                <label class="field">源库
                  <select id="sdSrcDb" style="min-width:140px;max-width:100%" :value="srcDbSelect" @change="onSrcDbChange($event.target.value)">
                    <option v-for="o in srcDbOptions" :key="o.value + '|' + o.label" :value="o.value">{{ o.label }}</option>
                  </select>
                </label>
                <button type="button" class="btn ghost" id="sdSwap" @click="onSwap">⇄ 交换</button>
                <label class="field">目标连接
                  <span class="sd-conn-wrap">
                    <DbIcon v-if="tgtConn" :kind="tgtConn.db || 'mysql'" />
                    <select id="sdTgt" class="sd-conn-sel" :value="st.tgt" @change="onTgtChange($event.target.value)">
                      <option v-if="!conns.length" value="">没有可用的 SQL 连接</option>
                      <option v-for="c in conns" :key="c.id" :value="c.id">{{ connLabel(c) }}</option>
                    </select>
                  </span>
                </label>
                <label class="field">目标库
                  <select id="sdTgtDb" style="min-width:140px;max-width:100%" :value="tgtDbSelect" @change="onTgtDbChange($event.target.value)">
                    <option v-for="o in tgtDbOptions" :key="o.value + '|' + o.label" :value="o.value">{{ o.label }}</option>
                  </select>
                </label>
              </div>
              <div v-if="st.tgtLoadErr" class="sd-err mono" style="margin:6px 0 0">目标库加载失败：{{ st.tgtLoadErr }}</div>

              <div style="margin-top:10px;display:flex;gap:8px;align-items:center;flex-wrap:wrap">
                <span style="font-size:12px;font-weight:600">表选择</span>
                <input id="sdTblQ" class="inp" v-model="st.tblFilterInput" @input="onTblQInput" placeholder="筛选表名…" autocomplete="off" style="width:170px">
                <button type="button" class="btn ghost" id="sdTblAll" @click="selectAllTables">全选当前</button>
                <button type="button" class="btn ghost" id="sdTblNone" @click="clearSelected">全不选</button>
                <span id="sdTblInfo" class="muted" style="font-size:12px">{{ tblInfo }}</span>
              </div>

              <div id="sdTables" class="sd-tables">
                <div v-if="tableBoxError" class="sd-err" style="grid-column:1/-1">{{ tableBoxError }}</div>
                <div v-else-if="!srcConn || !st.srcDb" class="muted">请先选择源连接与源库</div>
                <div v-else-if="!srcTablesLoaded" class="muted">表列表加载中…</div>
                <template v-else>
                  <label v-for="row in shownTables" :key="row.name" class="sd-tbl">
                    <input type="checkbox" :data-tname="row.name" :checked="!!st.selected[row.name]" @change="onTableCheck(row.name, $event.target.checked)">
                    <span :title="txt(row.name)">{{ txt(row.name) }}</span>
                    <span class="dim">{{ (row.rows != null && row.rows !== '') ? txt(row.rows) + ' 行' : '' }}</span>
                  </label>
                  <button v-if="filteredTables.length > shownTables.length" type="button" class="btn ghost" id="sdTblMore" style="grid-column:1/-1" @click="onTableMore">
                    显示更多（剩余 {{ filteredTables.length - shownTables.length }}）
                  </button>
                  <div v-if="!filteredTables.length" class="muted" style="grid-column:1/-1">没有匹配的表</div>
                </template>
              </div>
              <div class="muted" style="font-size:11px">不勾选 = 传输整库全部表（可能很大）；勾选后仅传输所选表</div>

              <div class="sd-opts">
                <label class="sw"><input type="checkbox" id="sdOptStructure" v-model="st.optStructure" @change="markStale"> 结构（structure）</label>
                <label class="sw"><input type="checkbox" id="sdOptData" v-model="st.optData" @change="markStale"> 数据（data）</label>
                <label class="sw"><input type="checkbox" id="sdOptCreate" v-model="st.optCreate" @change="markStale"> 缺表自动创建（create_tables）</label>
                <label class="sw"><input type="checkbox" id="sdOptTruncate" v-model="st.optTruncate" @change="markStale"> 先清空目标表（truncate）</label>
                <label class="sw"><input type="checkbox" id="sdOptAutoMap" v-model="st.optAutoMap" @change="markStale"> 字段自动映射（auto_map）</label>
                <label class="sw"><input type="checkbox" id="sdOptVerify" v-model="st.optVerify" @change="markStale"> 内容抽样校验（verify_content）</label>
                <label class="field">冲突策略
                  <select id="sdOptConflict" class="inp" v-model="st.optConflict" @change="markStale">
                    <option value="insert">insert（默认报错）</option>
                    <option value="skip">skip（跳过已存在）</option>
                    <option value="upsert">upsert（更新已存在）</option>
                    <option value="replace">replace（先删后插）</option>
                  </select>
                </label>
                <label class="field">where 过滤
                  <input id="sdWhere" class="inp" v-model="st.where" @input="markStale" @change="markStale" placeholder="不要带分号" autocomplete="off" style="width:170px">
                </label>
                <label class="field">max_rows
                  <input id="sdMaxRows" class="inp" type="number" min="0" v-model="st.maxRows" @input="markStale" @change="markStale" style="width:90px">
                </label>
                <label class="field">batch_rows
                  <input id="sdBatchRows" class="inp" type="number" min="1" max="10000" v-model="st.batchRows" @input="markStale" @change="markStale" style="width:90px">
                </label>
                <label class="field">保存为模板
                  <input id="sdSaveAs" class="inp" v-model="st.saveAs" @input="markStale" @change="markStale" placeholder="可空（模板名）" autocomplete="off" style="width:140px">
                </label>
              </div>

              <div id="sdLoadedTpl">
                <div v-if="st.loadedTpl" class="sd-tpl-banner">
                  <span><svg class="ic" aria-hidden="true"><use href="#i-copy" /></svg>已载入模板 <b>{{ st.loadedTpl.name }}</b>（源/目标连接仍用下方选择）</span>
                  <span class="spacer"></span>
                  <button type="button" class="btn run" id="sdRunTpl" @click="runTemplateApply(st.loadedTpl.name)">
                    <svg class="ic" aria-hidden="true"><use href="#i-play" /></svg>按模板执行
                  </button>
                  <button type="button" class="btn ghost" id="sdUnloadTpl" @click="unloadTpl">取消载入</button>
                </div>
              </div>

              <div style="display:flex;gap:8px;margin-top:10px;align-items:center;flex-wrap:wrap">
                <button type="button" class="btn run" id="sdPreview" :disabled="st.previewBusy" @click="doPreview">
                  <template v-if="st.previewBusy"><span class="spin"></span>生成中…</template>
                  <template v-else><svg class="ic" aria-hidden="true"><use href="#i-play" /></svg><span>生成模板预览</span></template>
                </button>
                <button type="button" class="btn run" id="sdRun" :disabled="st.applyBusy" @click="doApply">
                  <template v-if="st.applyBusy"><span class="spin"></span>提交中…</template>
                  <template v-else><svg class="ic" aria-hidden="true"><use href="#i-play" /></svg><span>开始传输</span></template>
                </button>
                <span id="sdStale" class="muted" style="font-size:12px">{{ staleText }}</span>
              </div>
              <div id="sdErr" class="sd-err mono" v-show="!!st.errorMsg">{{ st.errorMsg }}</div>

              <div id="sdPreviewBox" style="margin-top:12px">
                <div v-if="st.loadedTpl && !st.preview" class="card">
                  <div class="card-h">
                    <svg class="ic" aria-hidden="true"><use href="#i-copy" /></svg>已载入模板 {{ st.loadedTpl.name }}
                    <span class="muted">{{ loadedTplMetaText }}</span>
                  </div>
                  <div class="card-b">
                    <div class="mono" style="white-space:pre-wrap;font-size:12px">{{ loadedTplNamesText }}</div>
                    <div class="muted" style="font-size:12px;margin-top:6px">点击「按模板执行」用当前源/目标连接直接执行该模板（POST /api/transfer/apply template_name）。</div>
                  </div>
                </div>

                <div v-else-if="st.preview" class="card">
                  <div class="card-h">
                    <svg class="ic" aria-hidden="true"><use href="#i-tb" /></svg>传输模板预览
                    <span class="muted">POST /api/transfer/template</span>
                    <template v-if="st.savedAs">
                      <span class="spacer"></span>
                      <span class="badge g">已保存模板：{{ st.savedAs }}</span>
                    </template>
                  </div>
                  <div class="card-b">
                    <div class="sd-summary mono">{{ previewSummaryText }}</div>
                    <div class="sd-summary mono">{{ previewMetaText }}</div>

                    <div v-if="!previewTotal" class="muted">没有可传输的表</div>
                    <template v-else>
                      <div v-if="previewWarnings.length" class="sd-summary" style="color:var(--warn, #f59e0b)">
                        模板警告：{{ previewWarnings.slice(0, 10).join('；') }}<template v-if="previewWarnings.length > 10"> 等 {{ previewWarnings.length }} 条</template>
                      </div>

                      <div v-for="(tb, idx) in previewShown" :key="idx" class="card" style="margin-top:8px">
                        <div class="card-h" style="font-size:13px">
                          <span class="mono">{{ txt(tb.source_table) }} → {{ txt(tb.target_table || tb.source_table) }}</span>
                          <span class="spacer"></span>
                          <span v-if="tb.target_exists" class="badge y">已存在</span>
                          <span v-else class="badge g">将新建</span>
                          <span v-if="tablePk(tb)" class="badge n">PK {{ tablePk(tb) }}</span>
                          <span class="muted" style="font-size:11px">{{ previewColumnTotal(tb) }} 列</span>
                        </div>
                        <div class="card-b">
                          <div v-if="tableWarnings(tb).length" class="sd-summary" style="color:var(--warn, #f59e0b)">
                            {{ tableWarnings(tb).slice(0, 5).join('；') }}
                          </div>
                          <template v-if="previewColumns(tb).length">
                            <div class="sd-tblwrap">
                              <table class="mini">
                                <thead><tr><th>源列</th><th>目标列</th><th>源类型</th><th>目标类型</th><th>映射</th><th>脱敏</th></tr></thead>
                                <tbody>
                                  <tr v-for="(c, ci) in previewColumns(tb)" :key="ci">
                                    <td class="mono">{{ txt(c.source_column) }}</td>
                                    <td class="mono">{{ txt(c.target_column) }}</td>
                                    <td class="mono">{{ txt(c.source_type) }}</td>
                                    <td class="mono">{{ txt(c.target_type) }}</td>
                                    <td>
                                      <span v-if="c.auto_mapped" class="badge n">自动</span>
                                      <span v-else class="badge y">显式</span>
                                    </td>
                                    <td>
                                      <span v-if="c.mask_category" class="badge n">{{ txt(c.mask_category) }}</span>
                                      <span v-else class="dim">—</span>
                                    </td>
                                  </tr>
                                </tbody>
                              </table>
                            </div>
                            <div v-if="previewColumnTotal(tb) > previewColumns(tb).length" class="muted" style="font-size:11px">
                              仅显示前 {{ previewColumns(tb).length }} 列（共 {{ previewColumnTotal(tb) }} 列）
                            </div>
                          </template>
                          <div v-else class="muted">无列映射</div>
                          <pre v-if="idx === 0 && tb.create_ddl" class="sd-ddl mono">{{ previewDdl(tb) }}</pre>
                        </div>
                      </div>

                      <div v-if="previewTotal > previewShowN" style="margin-top:8px">
                        <button type="button" class="btn ghost" id="sdPvMore" @click="st.pvShow = (st.pvShow || 30) + 30">
                          显示更多表（剩余 {{ previewTotal - previewShowN }} 张）
                        </button>
                      </div>
                    </template>
                  </div>
                </div>
              </div>
            </div>
          </div>
        </div>

        <!-- ================= 后台任务 ================= -->
        <div id="sdTab-jobs" v-show="st.tab === 'jobs'">
          <div class="card">
            <div class="card-h">
              <svg class="ic" aria-hidden="true"><use href="#i-hist" /></svg>后台传输任务
              <span class="muted">GET /api/transfer/jobs · status · cancel · resume</span>
              <span class="spacer"></span>
              <button type="button" class="btn ghost" id="sdJobsRefresh" :disabled="st.jobsRefreshing" @click="loadJobs(true)">
                <svg class="ic" aria-hidden="true"><use href="#i-refresh" /></svg>刷新
              </button>
            </div>
            <div class="card-b">
              <div id="sdJobsErr" class="sd-err mono" v-show="!!st.jobsErr">{{ st.jobsErr }}</div>
              <div class="sd-tblwrap">
                <table class="mini">
                  <thead><tr><th>任务</th><th>状态</th><th>进度</th><th>当前表</th><th>行数</th><th>耗时</th><th>错误</th><th></th></tr></thead>
                  <tbody id="sdJobsBody">
                    <tr v-if="!st.jobsRendered"><td colspan="8" class="muted">加载中…</td></tr>
                    <tr v-else-if="!sortedJobs.length"><td colspan="8" class="muted">当前没有传输任务</td></tr>
                    <template v-else>
                      <tr v-for="x in sortedJobs" :key="x.job_id" :data-job="x.job_id">
                        <td class="mono">{{ txt(x.job_id) }}</td>
                        <td><span class="badge" :class="stateColor(txt(x.state))">{{ jobStateText(x) }}</span></td>
                        <td style="min-width:150px">
                          <div class="bar" style="width:110px"><i :style="{ width: pctOf(x).toFixed(1) + '%' }"></i></div>
                          <span class="dim mono" style="font-size:11px">{{ pctOf(x).toFixed(1) }}% · 表 {{ txt(x.tables_done || 0) }}/{{ txt(x.tables_total || 0) }}</span>
                        </td>
                        <td class="mono">{{ txt(x.current_table) || '—' }}</td>
                        <td class="mono" style="font-size:11px">
                          已写 {{ txt(x.rows_written || 0) }} 行<br>读 {{ txt(x.rows_read || 0) }} 行
                          <template v-if="Number(x.rows_total_estimate) > 0"><br><span class="dim">估算 {{ txt(x.rows_total_estimate) }}</span></template>
                        </td>
                        <td class="mono">{{ fmtElapsed(x.elapsed_ms) }}</td>
                        <td>
                          <div v-if="jobErrs(x).length" class="sd-job-err mono">{{ jobErrs(x).join('\n') }}</div>
                          <span v-else class="dim">—</span>
                        </td>
                        <td class="right" style="white-space:nowrap">
                          <button type="button" class="btn ghost sd-job-detail" :data-id="x.job_id" @click="loadJobDetail(x.job_id)">详情</button> <button v-if="x.state === 'running' && !x.cancel_requested" type="button" class="btn ghost sd-job-cancel" :data-id="x.job_id" :disabled="!!st.jobAct['cancel:' + x.job_id]" @click="jobCancel(x.job_id)">取消</button> <button v-if="x.resumable === true || x.state === 'cancelled'" type="button" class="btn ghost sd-job-resume" :data-id="x.job_id" :disabled="!!st.jobAct['resume:' + x.job_id]" @click="jobResume(x.job_id)">续传</button>
                        </td>
                      </tr>
                    </template>
                  </tbody>
                </table>
              </div>
              <div id="sdJobDetail" class="sd-detail" style="margin-top:10px">
                <template v-if="st.detailId">
                  <div v-if="st.detailErr" class="card">
                    <div class="card-h">任务详情 <span class="mono">{{ st.detailId }}</span></div>
                    <div class="card-b"><div class="sd-err">{{ st.detailErr }}</div></div>
                  </div>
                  <div v-else-if="!st.detailJson" class="card">
                    <div class="card-h">任务详情 <span class="mono">{{ st.detailId }}</span></div>
                    <div class="card-b"><span class="muted">加载中…</span></div>
                  </div>
                  <div v-else class="card">
                    <div class="card-h">
                      <svg class="ic" aria-hidden="true"><use href="#i-hist" /></svg>任务详情
                      <span class="mono">{{ txt(st.detailJson.job_id || st.detailId) }}</span>
                      <span class="spacer"></span>
                      <span class="badge" :class="stateColor(txt(st.detailJson.state))">{{ stateLabel(txt(st.detailJson.state)) }}</span>
                    </div>
                    <div class="card-b">
                      <div class="sd-summary mono">{{ jobDetailLine }}</div>
                      <div v-if="jobDetailResultParts.length" class="sd-summary mono">{{ jobDetailResultParts.join(' · ') }}</div>
                      <div v-if="st.detailJson.error" class="sd-err">{{ txt(st.detailJson.error) }}</div>
                      <div v-if="Array.isArray(st.detailJson.failures) && st.detailJson.failures.length" class="sd-err">
                        {{ st.detailJson.failures.slice(0, 10).join('\n') }}
                      </div>
                      <pre v-if="jobDetailResultText" class="mono">{{ jobDetailResultText }}</pre>
                      <div v-else class="muted" style="font-size:12px">任务尚未产生 result</div>
                      <div class="muted" style="font-size:11px;margin-top:6px">
                        开始 {{ fmtTime(st.detailJson.started_at_ms) }} · 结束 {{ fmtTime(st.detailJson.finished_at_ms) }}
                      </div>
                    </div>
                  </div>
                </template>
              </div>
              <div class="muted" style="font-size:12px;margin-top:8px">任务在后台线程执行；运行中每 900ms 轮询一次，完成后自动停止轮询。取消后可从检查点续传。</div>
            </div>
          </div>
        </div>

        <!-- ================= 传输模板 ================= -->
        <div id="sdTab-templates" v-show="st.tab === 'templates'">
          <div class="card">
            <div class="card-h">
              <svg class="ic" aria-hidden="true"><use href="#i-copy" /></svg>传输模板
              <span class="muted">GET/POST /api/transfer/templates · delete</span>
              <span class="spacer"></span>
              <button type="button" class="btn ghost" id="sdTplRefresh" :disabled="st.tplsBusy" @click="loadTpls">
                <svg class="ic" aria-hidden="true"><use href="#i-refresh" /></svg>刷新
              </button>
            </div>
            <div class="card-b">
              <div id="sdTplsErr" class="sd-err mono" v-show="!!tplsErrText">{{ tplsErrText }}</div>
              <div class="sd-tblwrap">
                <table class="mini">
                  <thead><tr><th>名称</th><th>描述</th><th>源 → 目标</th><th>表数</th><th>脱敏</th><th>更新时间</th><th></th></tr></thead>
                  <tbody id="sdTplsBody">
                    <tr v-if="st.tplsErr"><td colspan="7" class="muted">加载失败</td></tr>
                    <tr v-else-if="!st.tplsRendered"><td colspan="7" class="muted">加载中…</td></tr>
                    <tr v-else-if="!st.tpls.length"><td colspan="7" class="muted">还没有保存的传输模板（可在新建传输里填「保存为模板」后生成预览）</td></tr>
                    <template v-else>
                      <tr v-for="x in shownTpls" :key="x.name" :data-tpl="x.name">
                        <td><b>{{ txt(x.name) }}</b></td>
                        <td>{{ txt(x.description) || '—' }}</td>
                        <td class="mono">{{ txt(x.source_backend) + ' · ' + txt(x.source_schema) + ' → ' + txt(x.target_backend) + ' · ' + txt(x.target_schema) }}</td>
                        <td class="mono">{{ txt(x.tables_count != null ? x.tables_count : '—') }}</td>
                        <td>
                          <span v-if="x.mask_enabled" class="badge n">脱敏</span>
                          <span v-else class="dim">—</span>
                        </td>
                        <td class="mono" style="font-size:11px">{{ fmtTime(x.updated_at_ms) }}</td>
                        <td class="right" style="white-space:nowrap">
                          <button type="button" class="btn ghost sd-tpl-load" :data-name="x.name" @click="tplLoad(x.name)">载入</button> <button type="button" class="btn ghost sd-tpl-run" :data-name="x.name" @click="runTemplateApply(x.name)">执行</button> <button type="button" class="btn ghost sd-tpl-del" :data-name="x.name" @click="tplDelete(x.name)">删除</button>
                        </td>
                      </tr>
                    </template>
                  </tbody>
                </table>
              </div>
              <div id="sdTplsFoot" class="muted" style="font-size:12px;margin-top:8px">{{ st.tplsStorage ? ('存储：' + st.tplsStorage) : '' }}</div>
            </div>
          </div>
        </div>
      </div>
    </div>

    <!-- ================= 二次确认弹窗 ================= -->
    <div v-if="confirmState.open" class="modal-backdrop" id="sdConfirmModal" style="z-index:260" @click.self="closeConfirm(false)">
      <div class="modal" style="width:450px" role="alertdialog" aria-modal="true" :aria-label="confirmState.title">
        <div class="modal-h">
          <span class="cf-ico" :class="confirmState.danger ? 'danger' : 'warn'">
            <svg class="ic" aria-hidden="true"><use :href="confirmState.danger ? '#i-tr' : '#i-plan'" /></svg>
          </span>
          <span>{{ confirmState.title }}</span>
          <span class="spacer"></span>
          <button type="button" class="icon-btn" id="sdCfX" title="关闭" @click="closeConfirm(false)">
            <svg class="ic" aria-hidden="true"><use href="#i-x" /></svg>
          </button>
        </div>
        <div class="modal-b">
          <div v-if="confirmState.target" class="cf-target">{{ confirmState.target }}</div>
          <div class="cf-msg">{{ confirmState.message }}</div>
          <label class="cf-ack">
            <input type="checkbox" id="sdCfAck" v-model="confirmState.ack">
            我已确认要对以上对象执行「{{ confirmState.action }}」，并了解其影响
          </label>
        </div>
        <div class="modal-f">
          <button type="button" class="btn ghost" id="sdCfCancel" @click="closeConfirm(false)">取消</button>
          <span class="spacer"></span>
          <button type="button" class="btn danger" id="sdCfOk" :disabled="!confirmState.ack" @click="closeConfirm(true)">
            <svg class="ic" aria-hidden="true"><use href="#i-check" /></svg><span>{{ confirmState.okText }}</span>
          </button>
        </div>
      </div>
    </div>
  </div>
</template>

<style>
.sd-conn-wrap{display:inline-flex;align-items:center;gap:6px;height:28px;min-width:190px;max-width:100%;padding-left:7px;border-radius:var(--r-sm);border:1px solid var(--border);background:var(--bg);box-sizing:border-box}
.sd-conn-wrap:focus-within{border-color:var(--accent)}
.sd-conn-wrap .db-ico{width:16px;height:16px;flex:none}
.sd-conn-wrap .db-ico svg{width:15px;height:15px}
.sd-conn-wrap select.sd-conn-sel{flex:1;min-width:0;width:100%;height:26px;border:0;background:transparent;padding:0 6px 0 0;outline:none;color:var(--fg);font-size:12px}
.sd-tables{display:grid;grid-template-columns:repeat(auto-fill,minmax(180px,1fr));gap:2px 10px;max-height:190px;overflow:auto;border:1px solid var(--border);border-radius:8px;padding:8px;margin:6px 0;background:var(--bg)}
.sd-tables label.sd-tbl{display:flex;gap:6px;align-items:center;font-size:12px;padding:2px 4px;border-radius:6px;cursor:pointer;min-width:0}
.sd-tables label.sd-tbl:hover{background:var(--hover, rgba(148,163,184,.12))}
.sd-tables label.sd-tbl span:first-of-type{overflow:hidden;text-overflow:ellipsis;white-space:nowrap;flex:1;min-width:0}
.sd-opts{display:flex;gap:10px;flex-wrap:wrap;align-items:flex-end;margin-top:10px}
.sd-opts .field{min-width:110px}
.sd-err{color:var(--danger);font-size:12px;white-space:pre-wrap;margin:8px 0}
.sd-tblwrap{overflow:auto;max-width:100%}
.sd-tblwrap td.right .btn + .btn{margin-left:4px}
.sd-ddl{max-height:240px;overflow:auto;font:12px/1.55 var(--font-mono);white-space:pre;background:var(--bg);border:1px solid var(--border);border-radius:8px;padding:8px;margin:0}
.sd-summary{font-size:12px;color:var(--fg-muted);margin-bottom:8px}
.sd-job-err{color:var(--danger);font-size:11px;white-space:pre-wrap;max-width:220px}
.sd-detail pre{max-height:260px;overflow:auto;font-size:12px;white-space:pre-wrap;word-break:break-word;background:var(--bg);border:1px solid var(--border);border-radius:8px;padding:8px;margin:6px 0 0}
.sd-tpl-banner{display:flex;gap:8px;align-items:center;flex-wrap:wrap;background:var(--card);border:1px solid var(--border);border-radius:8px;padding:8px 10px;margin-top:10px;font-size:12px}
[data-theme="light"] .sd-tables label.sd-tbl:hover{background:rgba(15,23,42,.06)}
@media(max-width:640px){.sd-tables{grid-template-columns:1fr 1fr}.sd-ddl{max-height:180px}}
</style>
