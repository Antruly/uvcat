<script setup>
import { ref, reactive, computed, watch, onMounted, onBeforeUnmount, nextTick } from 'vue'
import {
  S, connById, activeConn, ensureOpen, runQueryTab, stopQueryTab, openQueryTab, toast,
  applySessionSchema, moveTabToConn, wsSave, recoverConnection, isDisconnectResponse
} from '../store'
import { highlightSQL, formatSQL, fetchExplain, exportResultCsv, connOfTab, escHtml } from '../query'
import { api, enc } from '../api'
import { fmtElapsed, fmtClock, fmtFull, isNullVal, isNumCol } from '../format'
import { fitTable } from '../gridfit'
import SnippetModal from './SnippetModal.vue'
import ExplainModal from './ExplainModal.vue'
import ExtBox from './ExtBox.vue'
import {
  isBinaryColumn, fmtBytes, byteLen, base64ToBytes, hexDump, detectValue, valueText
} from './grid/ext'

const props = defineProps({ tab: { type: Object, required: true } })
const tab = props.tab

function defaultQueryUi() {
  return { view: 'grid', extOpen: false, sel: { i: null, j: null }, extHeight: null, blobMeta: {}, blobSeq: 0 }
}
if (!tab._uv || typeof tab._uv !== 'object') tab._uv = defaultQueryUi()
const ui = tab._uv
if (ui.view !== 'form') ui.view = 'grid'
if (!ui.sel || typeof ui.sel !== 'object') ui.sel = { i: null, j: null }
if (!ui.blobMeta || typeof ui.blobMeta !== 'object') ui.blobMeta = {}
if (typeof ui.blobSeq !== 'number') ui.blobSeq = 0
if (ui.extHeight === undefined) ui.extHeight = null
if (ui.extOpen === undefined) ui.extOpen = false
if (typeof ui.resTab !== 'string') ui.resTab = ''
if (typeof tab.optInfo !== 'boolean') tab.optInfo = true
if (typeof tab.optProfile !== 'boolean') tab.optProfile = true
if (typeof tab.optStatus !== 'boolean') tab.optStatus = true


const ctxConn = computed(() => connById(tab.connId) || null)
const connList = computed(() => S.connections || [])
const selectedDb = computed(() => String(tab.database || ''))
const dbOptions = ref([])
let dbSeq = 0
async function loadDbOptions() {
  const c = ctxConn.value
  const seq = ++dbSeq
  if (!c) { dbOptions.value = []; return }
  let names = []
  const collect = (nodes) => (nodes || []).forEach(n => {
    if (!n) return
    if (n.type === 'db') names.push(n.name)
    else if (n.type === 'group') collect(n.children)
  })
  collect(c.children)
  if (names.length) dbOptions.value = names
  try {
    let cid = await ensureOpen(c)
    const fetchSchemas = () => api('/api/meta/schemas?' + enc({ connection_id: cid }))
    let j = await fetchSchemas()
    if (j && j.ok === false && isDisconnectResponse(j)) {
      cid = await recoverConnection(c)
      j = await fetchSchemas()
    }
    if (seq !== dbSeq) return
    if (j && j.ok !== false) {
      const arr = (j.schemas || []).map(x => (typeof x === 'string') ? x : (x && x.name)).filter(Boolean)
      if (arr.length) dbOptions.value = arr
    }
  } catch (e) {}
}
const dbChoices = computed(() => {
  const arr = dbOptions.value.slice()
  if (selectedDb.value && !arr.includes(selectedDb.value)) arr.unshift(selectedDb.value)
  return arr
})
watch(() => tab.connId, () => { loadDbOptions() })
async function onConnSelectChange(e) {
  const cid = String((e && e.target && e.target.value) || '')
  if (!cid || cid === tab.connId) return
  const target = connById(cid)
  if (!target) return
  moveTabToConn(tab, cid)
  dbOptions.value = []
  loadDbOptions()
  toast('已切换连接：' + target.name)
}
async function onDbSelectChange(e) {
  const val = String((e && e.target && e.target.value) || '')
  tab.database = val
  const c = ctxConn.value
  if (c) {
    const engNow = String(c.db || '').toLowerCase()
    if (engNow === 'mysql' || engNow === 'mariadb') {
      const target = val || (c.dbname || '')
      if (target) { try { await applySessionSchema(c, target) } catch (err) {} }
    }
  }
  wsSave()
}

const taRef = ref(null)
const hlRef = ref(null)
const gridRef = ref(null)
const gridScrollRef = ref(null)
const findInpRef = ref(null)
const repInpRef = ref(null)
const findOpen = ref(false)
const showRep = ref(false)
const findQ = ref('')
const findCS = ref(false)
const findIdx = ref(-1)
const repText = ref('')
const selLen = ref(0)
const selRow = ref(-1)
const qSelAll = ref(false)
const qMenu = reactive({ open: false, x: 0, y: 0, kind: '', ri: -1, ci: -1, title: '' })
const qDelim = ref('tab')
try { qDelim.value = localStorage.getItem('uvcat.copyDelim') || 'tab' } catch (e) {}
const qDelimChar = computed(() => ({ tab: '\t', comma: ',', pipe: '|', semi: ';' })[qDelim.value] || '\t')
const qDelimLabel = computed(() => ({ tab: 'Tab', comma: '逗号 ,', pipe: '竖线 |', semi: '分号 ;' })[qDelim.value] || 'Tab')
const nowTick = ref(Date.now())
const exporting = ref(false)
const snipMode = ref('')
const snipEditing = ref(null)
const snipInitial = ref('')
const explainOpen = ref(false)
const explainLoading = ref(false)
const explainData = ref(null)
const explainError = ref('')
let tickTimer = null
let ro = null

/* ---------- formatting helpers ---------- */
const plural = (n, u) => n + ' ' + u

/* ---------- live elapsed ---------- */
const liveElapsedText = computed(() => {
  nowTick.value
  return fmtElapsed(Math.max(0, Date.now() - (tab.startedAt || Date.now())))
})
function startTick() {
  if (tickTimer) return
  tickTimer = setInterval(() => { nowTick.value = Date.now() }, 100)
}
function stopTick() { if (tickTimer) { clearInterval(tickTimer); tickTimer = null } }
watch(() => tab.running, v => { if (v) startTick(); else stopTick() }, { immediate: true })

const execStatTitle = computed(() => {
  if (tab.running) return '查询执行中，可点击停止或按 Esc 取消'
  if (tab.lastRun) return '最后执行：' + fmtFull(tab.lastRun.at) + '（用时 ' + fmtElapsed(tab.lastRun.ms) + '）'
  return ''
})

/* ---------- syntax highlight ---------- */
const lineCount = computed(() => (tab.sql || '').split('\n').length)
const gutterHtml = computed(() => Array.from({ length: Math.max(lineCount.value, 1) }, (_, i) => i + 1).join('<br>'))

const matches = computed(() => {
  if (!findQ.value) return []
  const src = tab.sql || ''
  const hay = findCS.value ? src : src.toLowerCase()
  const needle = findCS.value ? findQ.value : findQ.value.toLowerCase()
  const out = []
  let from = 0, p
  while (needle && (p = hay.indexOf(needle, from)) >= 0) {
    out.push({ s: p, e: p + needle.length })
    from = p + Math.max(1, needle.length)
  }
  return out
})
const findCount = computed(() => {
  if (!findQ.value) return ''
  if (!matches.value.length) return '0/0'
  const i = findIdx.value >= 0 ? findIdx.value : 0
  return (i + 1) + '/' + matches.value.length
})

function clampFindIdx() {
  const n = matches.value.length
  if (!n) { findIdx.value = -1; return }
  if (findIdx.value < 0) findIdx.value = 0
  if (findIdx.value >= n) findIdx.value = n - 1
}

function markMatches(host) {
  const walker = document.createTreeWalker(host, NodeFilter.SHOW_TEXT, null)
  const nodes = []
  let pos = 0, n
  while ((n = walker.nextNode())) {
    nodes.push({ node: n, s: pos, e: pos + n.nodeValue.length })
    pos += n.nodeValue.length
  }
  const ms = matches.value
  const cur = findIdx.value
  nodes.forEach(info => {
    const node = info.node, text = node.nodeValue
    if (!node.parentNode) return
    const hits = []
    ms.forEach((m, mi) => {
      const os = Math.max(m.s, info.s), oe = Math.min(m.e, info.e)
      if (os < oe) hits.push({ ns: os - info.s, ne: oe - info.s, mi })
    })
    if (!hits.length) return
    const frag = document.createDocumentFragment()
    let c = 0
    hits.forEach(h => {
      if (h.ns > c) frag.appendChild(document.createTextNode(text.slice(c, h.ns)))
      const mk = document.createElement('mark')
      mk.className = 'qfind-mark' + (h.mi === cur ? ' qfind-cur' : '')
      mk.textContent = text.slice(h.ns, h.ne)
      frag.appendChild(mk)
      c = h.ne
    })
    if (c < text.length) frag.appendChild(document.createTextNode(text.slice(c)))
    node.parentNode.replaceChild(frag, node)
  })
}

function renderHighlight() {
  const el = hlRef.value
  if (!el) return
  el.innerHTML = highlightSQL(tab.sql || '') + '\n'
  if (findOpen.value && findQ.value && matches.value.length) markMatches(el)
  const ta = taRef.value
  if (ta) { el.scrollTop = ta.scrollTop; el.scrollLeft = ta.scrollLeft }
}

function scrollToCurMatch() {
  const m = matches.value[findIdx.value]
  if (!m) return
  const ta = taRef.value, hl = hlRef.value
  if (!ta) return
  const lh = parseFloat(getComputedStyle(ta).lineHeight) || 20
  const line = (tab.sql || '').slice(0, m.s).split('\n').length - 1
  const top = line * lh
  if (top < ta.scrollTop || top > ta.scrollTop + ta.clientHeight - lh) {
    ta.scrollTop = Math.max(0, top - ta.clientHeight / 2 + lh / 2)
  }
  if (hl) { hl.scrollTop = ta.scrollTop; hl.scrollLeft = ta.scrollLeft }
}

watch(() => [tab.sql, findOpen.value, findQ.value, findCS.value, findIdx.value], () => {
  clampFindIdx()
  nextTick(renderHighlight)
})

/* ---------- find / replace ---------- */
async function openFind(withRep) {
  findOpen.value = true
  showRep.value = !!withRep
  const ta = taRef.value
  const ss = ta ? ta.selectionStart : 0
  const se = ta ? ta.selectionEnd : 0
  const sel = (ta && se > ss) ? (tab.sql || '').slice(ss, se) : ''
  if (sel && sel.indexOf('\n') < 0) findQ.value = sel
  findIdx.value = 0
  await nextTick()
  clampFindIdx()
  renderHighlight()
  if (findQ.value && matches.value.length) {
    let des = 0
    if (sel) {
      const k = matches.value.findIndex(m => m.s === ss)
      if (k >= 0) des = k
    } else {
      const k2 = matches.value.findIndex(m => m.s >= ss)
      if (k2 >= 0) des = k2
    }
    findIdx.value = des
    await nextTick()
    renderHighlight()
    scrollToCurMatch()
  }
  const inp = findInpRef.value
  if (inp) { inp.focus(); inp.select() }
}

function closeFind() {
  findOpen.value = false
  findQ.value = ''
  findIdx.value = -1
  nextTick(() => { renderHighlight(); const ta = taRef.value; if (ta) ta.focus(); updateCursor() })
}

async function nextMatch(dir) {
  if (!findQ.value) { toast('请输入查找内容', 'i-x'); const i = findInpRef.value; if (i) i.focus(); return }
  if (!matches.value.length) { toast('未找到匹配：' + findQ.value, 'i-x'); return }
  const len = matches.value.length
  findIdx.value = ((findIdx.value >= 0 ? findIdx.value : 0) + dir + len) % len
  await nextTick()
  renderHighlight()
  scrollToCurMatch()
}

function onFindInput(e) {
  findQ.value = e.target.value
  findIdx.value = 0
  nextTick(() => { if (findQ.value) { clampFindIdx(); renderHighlight(); scrollToCurMatch() } })
}

async function replaceOne() {
  if (!findQ.value) return
  const ms = matches.value
  if (!ms.length) { toast('没有可替换的匹配项', 'i-x'); return }
  const k = findIdx.value >= 0 ? findIdx.value : 0
  const m = ms[k]
  const rep = repText.value
  const v = tab.sql || ''
  tab.sql = v.slice(0, m.s) + rep + v.slice(m.e)
  tab.ran = false
  findIdx.value = 0
  await nextTick()
  const caret = m.s + rep.length
  const nm = matches.value
  const nk = nm.findIndex(x => x.s >= caret)
  findIdx.value = nk >= 0 ? nk : 0
  await nextTick()
  renderHighlight()
  scrollToCurMatch()
  updateCursor(); updateSel()
  toast('已替换 1 处' + (nm.length ? ('，剩余 ' + nm.length + ' 处匹配') : '，没有更多匹配'))
}

async function replaceAll() {
  if (!findQ.value) return
  const ms = matches.value
  if (!ms.length) { toast('没有可替换的匹配项', 'i-x'); return }
  const rep = repText.value
  const v = tab.sql || ''
  let out = '', last = 0
  ms.forEach(m => { out += v.slice(last, m.s) + rep; last = m.e })
  out += v.slice(last)
  tab.sql = out
  tab.ran = false
  findIdx.value = 0
  await nextTick()
  renderHighlight()
  scrollToCurMatch()
  updateCursor(); updateSel()
  toast('已全部替换 ' + ms.length + ' 处')
}

function onFindKey(e) {
  if (e.key === 'Enter') { e.preventDefault(); nextMatch(e.shiftKey ? -1 : 1) }
  else if (e.key === 'Escape') { e.preventDefault(); closeFind() }
}
function onRepKey(e) {
  if (e.key === 'Enter') { e.preventDefault(); if (e.ctrlKey || e.metaKey) replaceAll(); else replaceOne() }
  else if (e.key === 'Escape') { e.preventDefault(); closeFind() }
}
function toggleRep() {
  showRep.value = !showRep.value
  nextTick(() => { const el = showRep.value ? repInpRef.value : findInpRef.value; if (el) el.focus() })
}

/* ---------- editor ---------- */
function onInput(e) {
  tab.sql = e.target.value
  tab.ran = false
  updateCursor(); updateSel()
}
function onScroll() {
  const ta = taRef.value, hl = hlRef.value
  if (ta && hl) { hl.scrollTop = ta.scrollTop; hl.scrollLeft = ta.scrollLeft }
}
function insertTab(e) {
  e.preventDefault()
  const ta = e.target
  const s = ta.selectionStart, en = ta.selectionEnd
  const v = tab.sql || ''
  tab.sql = v.slice(0, s) + '  ' + v.slice(en)
  tab.ran = false
  nextTick(() => {
    ta.selectionStart = ta.selectionEnd = s + 2
    updateCursor(); updateSel()
  })
}
function onTaKeydown(e) {
  if (e.key === 'Tab') { insertTab(e); return }
  if ((e.ctrlKey || e.metaKey) && e.key === 'Enter') { e.preventDefault(); run(); return }
  if (e.key === 'Escape') {
    if (tab.running) { e.preventDefault(); stop() }
    else if (findOpen.value) { e.preventDefault(); closeFind() }
  }
}
function updateCursor() {
  const ta = taRef.value
  if (!ta) return
  const s = (ta.value || '').slice(0, ta.selectionStart)
  const lines = s.split('\n')
  S.cursor = 'Ln ' + lines.length + ', Col ' + (lines[lines.length - 1].length + 1)
}
function updateSel() {
  const ta = taRef.value
  if (!ta) return
  selLen.value = Math.max(0, ta.selectionEnd - ta.selectionStart)
}
function onDocSelectionChange() {
  if (document.activeElement === taRef.value) updateSel()
}

/* ---------- run / stop ---------- */
function run() {
  if (tab.running) return
  const ta = taRef.value
  let ss = 0, se = 0
  if (ta) { ss = ta.selectionStart; se = ta.selectionEnd }
  const all = tab.sql || ''
  const sel = se > ss ? all.slice(ss, se) : ''
  const exec = (sel.trim() ? sel : all).trim()
  if (!exec) { toast('SQL 为空', 'i-x'); return }
  const selected = !!sel.trim()
  selLen.value = selected ? sel.length : 0
  runQueryTab(tab, { sql: exec, selected, len: sel.length })
}
function stop() { stopQueryTab(tab) }

function doFormat() {
  tab.sql = formatSQL(tab.sql || '')
  tab.ran = false
  nextTick(() => { updateCursor(); updateSel() })
  toast('已格式化')
}

async function explainSql() {
  const ta = taRef.value
  let sql = tab.sql || ''
  if (ta && ta.selectionEnd > ta.selectionStart) {
    const sel = sql.slice(ta.selectionStart, ta.selectionEnd)
    if (sel.trim()) sql = sel
  }
  sql = sql.trim()
  if (!sql) { toast('SQL 为空', 'i-x'); return }
  explainOpen.value = true
  explainLoading.value = true
  explainData.value = null
  explainError.value = ''
  const started = performance.now()
  try {
    const conn = connOfTab(tab)
    if (!conn) throw new Error('请选择连接')
    const j = await fetchExplain(conn, sql)
    if (!j || j.ok === false) explainError.value = (j && (j.error || j.code)) || '执行计划失败'
    else explainData.value = Object.assign({ _elapsed: Math.round(performance.now() - started), _sql: sql }, j)
  } catch (e) {
    explainError.value = e.message || String(e)
  } finally { explainLoading.value = false }
}

/* ---------- export ---------- */
async function exportCsv() {
  if (exporting.value) return
  const r = activeResult.value || tab.result
  if (!r) return
  if (!r.columns || !r.columns.length) { toast('当前结果没有可导出的数据集', 'i-x'); return }
  const conn = connOfTab(tab)
  if (!conn) return
  exporting.value = true
  try {
    const out = await exportResultCsv(conn, r.sql || (tab.sql || ''), 'csv')
    if (!out.ok) toast('导出失败：' + out.error, 'i-x')
    else toast('已导出 CSV：' + out.filename + ' · ' + out.sizeText)
  } catch (e) {
    toast('导出失败：' + (e.message || e), 'i-x')
  } finally { exporting.value = false }
}

/* ---------- results grid ---------- */
const qAllSets = computed(() => {
  const r = tab.result
  if (!r) return []
  if (Array.isArray(r.sets) && r.sets.length) return r.sets
  return [r]
})
const resultSets = computed(() => qAllSets.value.filter(s => s && Array.isArray(s.columns) && s.columns.length > 0))
const showInfoTab = computed(() => tab.optInfo !== false || resultSets.value.length === 0)
const showProfileTab = computed(() => tab.optProfile !== false)
const showStatusTab = computed(() => tab.optStatus !== false)
const activeTab = computed(() => {
  const sets = resultSets.value
  const want = String(ui.resTab || '')
  if (want.startsWith('result:')) {
    const idx = Number(want.slice(7))
    if (Number.isInteger(idx) && idx >= 0 && idx < sets.length) return want
  }
  if (want === 'info' && showInfoTab.value) return 'info'
  if (want === 'profile' && showProfileTab.value) return 'profile'
  if (want === 'status' && showStatusTab.value) return 'status'
  if (sets.length) return 'result:0'
  if (showInfoTab.value) return 'info'
  if (showProfileTab.value) return 'profile'
  if (showStatusTab.value) return 'status'
  return 'info'
})
const activeResultIndex = computed(() => {
  const m = /^result:(\d+)$/.exec(activeTab.value)
  if (!m) return -1
  const idx = Number(m[1])
  return idx >= 0 && idx < resultSets.value.length ? idx : -1
})
const activeResult = computed(() => activeResultIndex.value >= 0 ? resultSets.value[activeResultIndex.value] : null)
const rows = computed(() => (activeResult.value && activeResult.value.rows) || [])
const visibleRows = computed(() => rows.value)
const cols = computed(() => (activeResult.value && activeResult.value.columns) || [])
const hasGrid = computed(() => !!activeResult.value && cols.value.length > 0)
const qResultTruncated = computed(() => activeResult.value ? !!activeResult.value.truncated : !!(tab.result && tab.result.truncated))
const qCanceledResult = computed(() => !!(tab.lastRun && tab.lastRun.canceled))
function setResTab(key) {
  ui.resTab = String(key || 'info')
  ui.sel = { i: null, j: null }
  selRow.value = -1
  qSelAll.value = false
  closeQMenu()
  qScrollTop.value = 0
  qWinStart.value = 0
  qWinEnd.value = 0
  clearBlobMeta()
  nextTick(() => {
    const el = gridScrollRef.value
    if (el) el.scrollTop = 0
    measureQGrid()
  })
}
/* 结果页签「信息 / 剖析 / 状态」的展示数据 */
const qInfoMessages = computed(() => {
  const out = []
  if (tab.running) out.push({ level: 'info', text: '正在执行 SQL…' })
  if (tab.error) {
    out.push({ level: 'err', text: tab.error })
    out.push({ level: 'err', text: '执行失败 · 用时 ' + fmtElapsed((tab.lastRun && tab.lastRun.ms) || 0) })
    return out
  }
  if (tab.canceled && !tab.result && tab.lastRun) {
    out.push({ level: 'warn', text: '查询已停止 · 用时 ' + fmtElapsed(tab.lastRun.ms) })
    return out
  }
  const r = tab.result
  if (!r) return out
  const sets = qAllSets.value
  if (r.streaming) {
    out.push({ level: 'info', text: '流式查询接收中：已返回 ' + ((tab.result && tab.result.rows && tab.result.rows.length) || 0) + ' 行…' })
  } else if (qCanceledResult.value) {
    out.push({ level: 'warn', text: '查询已停止（保留已取回的结果） · 用时 ' + fmtElapsed((tab.lastRun && tab.lastRun.ms) || r.ms || 0) })
  } else {
    out.push({ level: 'ok', text: '执行成功' + (r.multi > 1 ? ' · 共 ' + r.multi + ' 条语句' : '') + ' · 用时 ' + fmtElapsed(r.ms || r.elapsed_ms || 0) })
  }
  const streamDone = !!r.streaming_done && !Array.isArray(r.sets)
  if (streamDone) {
    out.push({ level: 'info', text: '返回 ' + ((r.rows && r.rows.length) || 0) + ' 行' + (activeResult.value && activeResult.value.truncated ? '（已截断）' : '（未截断）') + ' · 流式查询' })
    return out
  }
  let rn = 0
  sets.forEach((s, i) => {
    const isRes = s && Array.isArray(s.columns) && s.columns.length > 0
    if (isRes) rn++
    const ms = fmtElapsed(s.elapsed_ms || 0)
    if (isRes) {
      out.push({ level: s.truncated ? 'warn' : 'info', text: '结果 ' + rn + '：返回 ' + ((s.rows && s.rows.length) || 0) + ' 行' + (s.truncated ? '（已截断）' : '（未截断）') + ' · 用时 ' + ms })
    } else {
      out.push({ level: 'info', text: '语句 ' + (i + 1) + '：影响 ' + (s.affected_rows || 0) + ' 行 · 用时 ' + ms })
    }
  })
  if (tab.lastRun && tab.lastRun.at) out.push({ level: 'info', text: '最后执行：' + fmtFull(tab.lastRun.at) })
  return out
})
const qProfileRows = computed(() => {
  const out = []
  if (tab.error) {
    out.push({ step: '执行', status: '失败', rows: '-', affected: '-', ms: fmtElapsed((tab.lastRun && tab.lastRun.ms) || 0), note: tab.error || '' })
    return out
  }
  const sets = qAllSets.value
  if (!sets.length) {
    if (tab.canceled && tab.lastRun) out.push({ step: '执行', status: '已停止', rows: '-', affected: '-', ms: fmtElapsed(tab.lastRun.ms || 0), note: '查询已取消' })
    return out
  }
  let rn = 0
  sets.forEach((s, i) => {
    const isRes = s && Array.isArray(s.columns) && s.columns.length > 0
    if (isRes) rn++
    out.push({
      step: isRes ? ('结果 ' + rn) : ('语句 ' + (i + 1)),
      status: qCanceledResult.value ? '已停止' : ((tab.result && tab.result.streaming) ? '进行中' : '成功'),
      rows: isRes ? String((s.rows && s.rows.length) || 0) : '-',
      affected: isRes ? '-' : String(s.affected_rows || 0),
      ms: fmtElapsed(s.elapsed_ms || 0),
      note: isRes ? (s.truncated ? '已截断' : '') : '无结果集'
    })
  })
  const totalRows = resultSets.value.reduce((a, s) => a + ((s.rows && s.rows.length) || 0), 0)
  const totalAffected = sets.filter(s => !(s && Array.isArray(s.columns) && s.columns.length > 0)).reduce((a, s) => a + (s.affected_rows || 0), 0)
  out.push({
    step: '合计',
    status: tab.error ? '失败' : (qCanceledResult.value ? '已停止' : ((tab.result && tab.result.streaming) ? '进行中' : '成功')),
    rows: String(totalRows),
    affected: String(totalAffected),
    ms: fmtElapsed((tab.result && (tab.result.ms || tab.result.elapsed_ms)) || (tab.lastRun && tab.lastRun.ms) || 0),
    note: (tab.result && tab.result.streaming) ? '流式查询' : ((tab.result && tab.result.multi > 1) ? (tab.result.multi + ' 条语句') : '')
  })
  return out
})
const qStatusRows = computed(() => {
  const r = tab.result
  const sets = qAllSets.value
  const totalRows = resultSets.value.reduce((a, s) => a + ((s.rows && s.rows.length) || 0), 0)
  const totalAffected = sets.filter(s => !(s && Array.isArray(s.columns) && s.columns.length > 0)).reduce((a, s) => a + (s.affected_rows || 0), 0)
  const c = ctxConn.value
  const state = tab.running ? '执行中' : (tab.error ? '失败' : (qCanceledResult.value ? '已停止' : (r ? '成功' : (tab.canceled ? '已停止' : '等待执行'))))
  const mode = r && r.streaming ? '流式查询（接收中）' : (r && r.streaming_done ? '流式查询' : '普通查询')
  return [
    { k: '执行状态', v: state },
    { k: '连接', v: c ? c.name : (tab.connId || '-') },
    { k: '当前数据库', v: tab.database || (c && c.dbname) || '-' },
    { k: '语句数', v: r && r.multi > 1 ? String(r.multi) : '1' },
    { k: '结果集数', v: String(resultSets.value.length) },
    { k: '返回行数', v: String(totalRows) },
    { k: '影响行数', v: String(totalAffected) },
    { k: '用时', v: fmtElapsed((r && (r.ms || r.elapsed_ms)) || (tab.lastRun && tab.lastRun.ms) || 0) },
    { k: '最后执行', v: (r && r.at) ? fmtFull(r.at) : (tab.lastRun ? fmtFull(tab.lastRun.at) : '-') },
    { k: '执行模式', v: mode },
    { k: '结果截断', v: resultSets.value.some(s => s.truncated) ? '是（已截断）' : '否' },
    { k: '错误', v: tab.error || '-' }
  ]
})
/* 结果表格行虚拟滚动：所有结果行都纳入滚动范围（总高度 = 行数 × 行高），
   只按当前滚动位置渲染视口附近的行；拖到中间/底部即时渲染对应位置的行，无缝滚动。 */
const Q_ROW_H = 30
const Q_VIRTUAL_THRESHOLD = 80
const Q_OVERSCAN = 8
const Q_WIN_MIN = 4
const qScrollTop = ref(0)
const qViewportH = ref(0)
const qHeadH = ref(0)
const qVirtual = computed(() => visibleRows.value.length > Q_VIRTUAL_THRESHOLD)
/* 行窗口缓存：只在滚动接近当前渲染窗口边缘时移动窗口，
   窗口内滚动不触发 Vue 重渲染；单元格展示描述按行缓存后复用。 */
const qWinStart = ref(0)
const qWinEnd = ref(0)
const qColMeta = computed(() => cols.value.map(c => ({
  bin: isBinaryCol(c),
  status: !!c && c.name === 'status',
  num: isNumCol(c),
  col: c
})))
const qCellCache = new WeakMap()
function qBuildCells(r) {
  const cs = cols.value
  const metas = qColMeta.value
  const n = cs.length
  const arr = new Array(n)
  for (let i = 0; i < n; i++) {
    const v = r[i]
    const m = metas[i] || { bin: false, status: false, num: false, col: cs[i] }
    let d
    if (m.bin) {
      d = { v, cls: 'bin', bin: true, isNull: isNullVal(v), text: '', title: '二进制数据 · 点击在扩展框中查看 HEX', badge: false, badgeCls: '' }
    } else if (isNullVal(v)) {
      d = { v, cls: 'nul', bin: false, isNull: true, text: 'NULL', title: 'NULL', badge: false, badgeCls: '' }
    } else {
      const s = String(v)
      const cls = m.num && /^-?\d+(\.\d+)?$/.test(s.trim()) ? 'num' : ''
      const isBadge = m.status
      d = { v, cls, bin: false, isNull: false, text: s, title: s, badge: isBadge, badgeCls: isBadge ? ((s === 'active' || s === 'paid') ? 'g' : (s === 'pending' ? 'y' : 'n')) : '' }
    }
    arr[i] = d
  }
  return arr
}
function qRowCells(r) {
  const cs = cols.value
  const n = cs.length
  let ent = qCellCache.get(r)
  if (ent && ent.n === n && ent.cols === cs) {
    let same = true
    for (let i = 0; i < n; i++) {
      const d = ent.arr[i]
      if (!d || d.v !== r[i]) { same = false; break }
    }
    if (same) return ent.arr
  }
  const arr = qBuildCells(r)
  qCellCache.set(r, { n, cols: cs, arr })
  return arr
}
function qSyncWindow() {
  const n = visibleRows.value.length
  if (!qVirtual.value) { qWinStart.value = 0; qWinEnd.value = n; return }
  if (qWinEnd.value <= qWinStart.value || qWinEnd.value > n) { qWinStart.value = 0; qWinEnd.value = 0 }
  const y = Math.max(0, qScrollTop.value - qHeadH.value)
  const first = Math.min(Math.max(0, n - 1), Math.floor(y / Q_ROW_H))
  const last = Math.min(n - 1, Math.ceil((y + Math.max(qViewportH.value || 600, Q_ROW_H)) / Q_ROW_H))
  if (qWinEnd.value <= qWinStart.value || first < qWinStart.value + Q_WIN_MIN || last > qWinEnd.value - 1 - Q_WIN_MIN) {
    qWinStart.value = Math.max(0, first - Q_OVERSCAN)
    qWinEnd.value = Math.min(n, last + Q_OVERSCAN + 1)
  }
}
const qStart = computed(() => qVirtual.value ? qWinStart.value : 0)
const qEnd = computed(() => qVirtual.value ? qWinEnd.value : visibleRows.value.length)
const qVrows = computed(() => {
  const rs = visibleRows.value
  const a = qStart.value, b = qEnd.value
  const out = []
  for (let i = a; i < b; i++) {
    const r = rs[i]
    if (r !== undefined) out.push({ r, ri: i, cells: qRowCells(r) })
  }
  return out
})
const qTopPad = computed(() => qVirtual.value ? qStart.value * Q_ROW_H : 0)
const qBottomPad = computed(() => qVirtual.value ? Math.max(0, visibleRows.value.length - qEnd.value) * Q_ROW_H : 0)
const qColspan = computed(() => cols.value.length + 1)
function measureQGrid() {
  const el = gridScrollRef.value
  if (!el) return
  qViewportH.value = el.clientHeight
  qScrollTop.value = el.scrollTop
  const th = el.querySelector('thead')
  if (th) qHeadH.value = Math.round(th.getBoundingClientRect().height)
  qSyncWindow()
}
let qScrollRaf = 0
let qBlobTimer = 0
function onQGridScroll() {
  if (qMenu.open) closeQMenu()
  if (qScrollRaf) return
  qScrollRaf = requestAnimationFrame(() => {
    qScrollRaf = 0
    const el = gridScrollRef.value
    if (!el) return
    qScrollTop.value = el.scrollTop
    qViewportH.value = el.clientHeight
    qSyncWindow()
    clearTimeout(qBlobTimer)
    qBlobTimer = setTimeout(() => { if (qPrefetchAlive) prefetchBlobs() }, 140)
  })
}
let qPrefetchAlive = true
const MAX_BLOB_PREFETCH = 200

function isBinaryCol(c) { return isBinaryColumn(c) }
function blobMetaKey(ri, ci) { return ri + ':' + ci }
function binMetaAt(ri, ci) { return ui.blobMeta[blobMetaKey(ri, ci)] || null }
const blobTick = ref(0)
watch(() => ui.blobMeta, () => { blobTick.value++ }, { deep: true })
function clearBlobMeta() {
  ui.blobSeq++
  ui.blobMeta = {}
}
let qResResultRef = null
watch(() => tab.result, (r) => {
  if (r === qResResultRef) return
  qResResultRef = r
  const sets = (r && Array.isArray(r.sets)) ? r.sets : (r ? [r] : [])
  const hasResultSet = sets.some(s => s && Array.isArray(s.columns) && s.columns.length > 0)
  ui.resTab = hasResultSet ? 'result:0' : 'info'
  ui.sel = { i: null, j: null }
  selRow.value = -1
  qSelAll.value = false
  closeQMenu()
  qScrollTop.value = 0
  qWinStart.value = 0
  qWinEnd.value = 0
  clearBlobMeta()
}, { immediate: true })
watch(() => tab.error, (e) => {
  if (e && !tab.result) ui.resTab = 'info'
})
watch(activeTab, () => {
  nextTick(() => { measureQGrid() })
})
function binIsNull(ri, ci, v) {
  const m = binMetaAt(ri, ci)
  if (m && !m.loading) return !!m.is_null
  return isNullVal(v)
}
function binPlaceholderText(ri, ci, v) {
  const m = binMetaAt(ri, ci)
  if (m && !m.loading) {
    if (m.is_null) return 'NULL'
    if (m.size !== undefined && m.size !== null) return '◧ BLOB · ' + fmtBytes(m.size)
    return '◧ BLOB'
  }
  if (isNullVal(v)) return 'NULL'
  if (typeof v === 'string' && /^0x[0-9a-f]+$/i.test(v)) return '◧ BLOB · ' + fmtBytes(byteLen(v))
  return '◧ BLOB'
}
async function loadBlobMeta(ri, ci, forcedSeq) {
  const row = visibleRows.value[ri]
  const col = cols.value[ci]
  if (!row || !col || !isBinaryCol(col)) return null
  const key = blobMetaKey(ri, ci)
  const cur = ui.blobMeta[key]
  if (cur && (cur.loading || cur.loaded)) return cur
  if (isNullVal(row[ci])) {
    const m = { loading: false, loaded: true, is_null: true, size: 0, base64: '' }
    ui.blobMeta[key] = m
    return m
  }
  const seq = forcedSeq !== undefined ? forcedSeq : ui.blobSeq
  ui.blobMeta[key] = { loading: true }
  try {
    const r = tab.result
    if (!r) throw new Error('当前没有查询结果')
    const sql = r.sql || ''
    if (!sql) throw new Error('缺少查询 SQL，无法读取二进制单元格')
    const c0 = connOfTab(tab)
    if (!c0) throw new Error('连接不存在')
    const cid = await ensureOpen(c0)
    const j2 = await apiCallCellBlob(cid, sql, ri, ci)
    if (seq !== ui.blobSeq) return null
    if (!j2 || j2.ok === false) {
      const msg = (j2 && j2.error) || '读取二进制单元格失败'
      const mm = /单元格大小\s*(\d+)\s*字节/.exec(msg)
      if (mm) {
        const meta = { loading: false, loaded: true, is_null: false, size: Number(mm[1]), base64: '', error: msg, tooLarge: true }
        ui.blobMeta[key] = meta
        return meta
      }
      throw new Error(msg)
    }
    const meta = { loading: false, loaded: true, is_null: !!j2.is_null, size: Number(j2.size) || 0, base64: j2.base64 || '' }
    ui.blobMeta[key] = meta
    return meta
  } catch (e) {
    if (seq !== ui.blobSeq) return null
    const meta = { loading: false, loaded: false, error: e.message || String(e) }
    ui.blobMeta[key] = meta
    return meta
  }
}
function apiCallCellBlob(cid, sql, row, col) {
  return api('/api/cell/blob', { method: 'POST', body: { connection_id: cid, sql, params: [], row, column: col, format: 'json', max_bytes: 8 * 1024 * 1024 } })
}
function ensureBlobLoaded(ri, ci) {
  const row = visibleRows.value[ri]
  const col = cols.value[ci]
  if (!row || !col || !isBinaryCol(col)) return
  if (isNullVal(row[ci])) return
  const m = binMetaAt(ri, ci)
  if (m && (m.loading || m.loaded)) return
  loadBlobMeta(ri, ci)
}
async function prefetchBlobs() {
  if (!qPrefetchAlive) return
  const seq = ui.blobSeq
  const rs = qVrows.value || []
  const cs = cols.value || []
  const jobs = []
  outer:
  for (let k = 0; k < rs.length; k++) {
    const ri = rs[k].ri
    const row = rs[k].r
    for (let ci = 0; ci < cs.length; ci++) {
      if (!isBinaryCol(cs[ci])) continue
      if (isNullVal(row[ci])) continue
      jobs.push([ri, ci])
      if (jobs.length >= MAX_BLOB_PREFETCH) break outer
    }
  }
  if (!jobs.length) return
  let idx = 0
  const worker = async () => {
    while (idx < jobs.length) {
      const k = idx++
      if (!qPrefetchAlive || seq !== ui.blobSeq) return
      const [ri, ci] = jobs[k]
      await loadBlobMeta(ri, ci, seq)
    }
  }
  const n = Math.min(4, jobs.length)
  await Promise.all(Array.from({ length: n }, () => worker()))
}

/* ---------- 表单视图 / 扩展框 ---------- */
const qFormRowIndex = computed(() => {
  const rs = visibleRows.value || []
  const i = ui.sel ? ui.sel.i : null
  if (i !== null && i !== undefined && i >= 0 && i < rs.length) return i
  return rs.length ? 0 : -1
})
const qFormRow = computed(() => {
  const rs = visibleRows.value || []
  return qFormRowIndex.value >= 0 ? rs[qFormRowIndex.value] : null
})
const qExtFootInfo = computed(() => {
  const rs = visibleRows.value || []
  const i = ui.sel ? ui.sel.i : null
  if (i === null || i === undefined || i < 0 || i >= rs.length) return '未选择单元格'
  const j = ui.sel ? ui.sel.j : null
  const col = (j !== null && j !== undefined) ? (cols.value || [])[j] : null
  return '行 ' + (i + 1) + (col ? ' · ' + col.name : '')
})
function setQView(v) {
  ui.view = v === 'form' ? 'form' : 'grid'
  if (ui.view === 'form' && visibleRows.value.length) {
    const i = ui.sel ? ui.sel.i : null
    if (!(i !== null && i !== undefined && i >= 0 && i < visibleRows.value.length)) {
      ui.sel = { i: 0, j: 0 }
    } else if (ui.sel.j === null || ui.sel.j === undefined) {
      ui.sel = { i, j: 0 }
    }
  }
}
function selectQFormField(ri, ci) {
  ui.sel = { i: ri, j: ci }
  selRow.value = ri
}
function qFormNav(delta) {
  const rs = visibleRows.value || []
  if (!rs.length) return
  const cur = qFormRowIndex.value >= 0 ? qFormRowIndex.value : 0
  const n = Math.max(0, Math.min(rs.length - 1, cur + delta))
  const cj = (ui.sel && ui.sel.j !== null && ui.sel.j !== undefined) ? ui.sel.j : 0
  ui.sel = { i: n, j: cj }
  selRow.value = n
}
function openQExtCell(ri, ci) {
  ui.sel = { i: ri, j: ci }
  ui.extOpen = true
  ensureBlobLoaded(ri, ci)
}
function onResultRowClick(e, ri) {
  qSelAll.value = false
  closeQMenu()
  selRow.value = ri
  const td = e.target && e.target.closest ? e.target.closest('td[data-j]') : null
  const j = td ? Number(td.getAttribute('data-j')) : null
  ui.sel = { i: ri, j: (j !== null && !isNaN(j)) ? j : null }
  if (j !== null && !isNaN(j)) {
    const col = cols.value[j]
    if (col && isBinaryCol(col)) {
      ui.extOpen = true
      ensureBlobLoaded(ri, j)
    }
  }
}
function closeQMenu() { qMenu.open = false }
function qCopyText(txt, msg) {
  const done = () => { toast(msg || '已复制', 'i-copy') }
  const fallback = (t2) => {
    try {
      const ta = document.createElement('textarea')
      ta.value = t2; ta.style.position = 'fixed'; ta.style.left = '-9999px'
      document.body.appendChild(ta); ta.select()
      document.execCommand('copy')
      done(); ta.remove()
    } catch (err) { toast('复制失败', 'i-x') }
  }
  try {
    if (navigator.clipboard && navigator.clipboard.writeText) {
      navigator.clipboard.writeText(txt).then(done, () => fallback(txt))
    } else fallback(txt)
  } catch (err) { fallback(txt) }
}
function qCleanCell(v) {
  return String(v == null ? '' : (v === '\\N' ? '' : v)).replace(/\t/g, ' ').replace(/\r?\n/g, ' ')
}
function qTargetRows(ri) {
  const rs = rows.value || []
  if (qSelAll.value) return rs.slice()
  if (ri >= 0 && rs[ri]) return [rs[ri]]
  return []
}
function qCopyRows(ri, withHeader) {
  const rs = qTargetRows(ri)
  const cs = cols.value || []
  if (!rs.length || !cs.length) { toast('没有可复制的数据', 'i-x'); return }
  const d = qDelimChar.value
  const lines = []
  if (withHeader) lines.push(cs.map(c => c.name).join(d))
  rs.forEach(r => lines.push(cs.map((c, j) => qCleanCell(r[j])).join(d)))
  qCopyText(lines.join('\n'), '已复制 ' + rs.length + ' 行（' + (withHeader ? '数据 + 标题' : '数据') + ' · 分隔符 ' + qDelimLabel.value + '）')
}
function qCopyHeader() {
  const cs = cols.value || []
  if (!cs.length) return
  qCopyText(cs.map(c => c.name).join(qDelimChar.value), '已复制标题（' + cs.length + ' 列）')
}
function qCopyCell(ri, ci) {
  const r = rows.value[ri]
  if (!r || ci < 0) return
  const col = cols.value[ci]
  const raw = r[ci]
  qCopyText(isNullVal(raw) ? '' : String(raw), '已复制单元格' + (col ? '：' + col.name : '') + ' · 行 ' + (ri + 1))
}
function qCopyCol(ci, withHeader) {
  const cs = cols.value || []
  if (ci < 0 || !cs[ci]) return
  const rs = rows.value || []
  const d = qDelimChar.value
  const lines = []
  if (withHeader) lines.push(cs[ci].name)
  rs.forEach(r => lines.push(qCleanCell(r[ci])))
  qCopyText(lines.join('\n'), '已复制列 ' + cs[ci].name + '（' + rs.length + ' 行' + (withHeader ? ' · 带标题' : '') + '）')
}
function qMenuTitle(kind, ri, ci) {
  if (qSelAll.value) return '已选 ' + rows.value.length + ' 行 · 查询结果'
  if (kind === 'col') return '列 · ' + (cols.value[ci] ? cols.value[ci].name : '')
  if (ri >= 0) {
    let s = '行 #' + (ri + 1)
    if (ci >= 0 && cols.value[ci]) s += ' · ' + cols.value[ci].name
    return s
  }
  return '查询结果'
}
function openQMenuAt(e, kind, ri, ci) {
  e.preventDefault(); e.stopPropagation()
  if (ri >= 0 && !qSelAll.value) {
    selRow.value = ri
    ui.sel = { i: ri, j: ci >= 0 ? ci : null }
  }
  qMenu.kind = kind
  qMenu.ri = ri
  qMenu.ci = ci
  qMenu.title = qMenuTitle(kind, ri, ci)
  qMenu.x = Math.max(6, Math.min(e.clientX, window.innerWidth - 300))
  qMenu.y = Math.max(6, Math.min(e.clientY, window.innerHeight - 360))
  qMenu.open = true
  nextTick(() => {
    const el = document.getElementById('qResMenu')
    const mw = el && el.offsetWidth ? el.offsetWidth : 270
    const mh = el && el.offsetHeight ? el.offsetHeight : 280
    qMenu.x = Math.max(6, Math.min(e.clientX, window.innerWidth - mw - 8))
    qMenu.y = Math.max(6, Math.min(e.clientY, window.innerHeight - mh - 8))
  })
}
function openQCellMenu(e, ri, ci) { openQMenuAt(e, 'cell', ri, ci) }
function openQRowMenu(e, ri) { openQMenuAt(e, 'row', ri, -1) }
function openQColMenu(e, ci) { openQMenuAt(e, 'col', -1, ci) }
function toggleQSelectAll() {
  closeQMenu()
  if (qSelAll.value) {
    qSelAll.value = false
    toast('已取消全选')
    return
  }
  qSelAll.value = true
  selRow.value = -1
  ui.sel = { i: null, j: null }
  try { const s = window.getSelection ? window.getSelection() : null; if (s && s.removeAllRanges) s.removeAllRanges() } catch (e) {}
  toast('已全选当前查询结果 ' + rows.value.length + ' 行 × ' + cols.value.length + ' 列（右键可复制）', 'i-check')
}
function onQMenuClick(e) {
  const chip = e.target.closest ? e.target.closest('[data-delim]') : null
  if (chip) {
    qDelim.value = chip.getAttribute('data-delim')
    try { localStorage.setItem('uvcat.copyDelim', qDelim.value) } catch (err) {}
    toast('复制分隔符已切换为：' + qDelimLabel.value)
    return
  }
  const b = e.target.closest ? e.target.closest('[data-a]') : null
  if (!b) return
  const a = b.getAttribute('data-a')
  const ri = qMenu.ri, ci = qMenu.ci
  closeQMenu()
  if (a === 'copy-cell') qCopyCell(ri, ci)
  else if (a === 'copy-row') qCopyRows(ri, true)
  else if (a === 'copy-data') qCopyRows(ri, false)
  else if (a === 'copy-header') qCopyHeader()
  else if (a === 'copy-col') qCopyCol(ci, false)
  else if (a === 'copy-col-h') qCopyCol(ci, true)
  else if (a === 'select-all') toggleQSelectAll()
}
function onQDocClick(e) {
  if (qMenu.open && !(e.target && e.target.closest && e.target.closest('#qResMenu'))) closeQMenu()
}
const qExtInfo = computed(() => {
  const rs = visibleRows.value || []
  const cs = cols.value || []
  const sel = ui.sel || {}
  let i = (sel.i !== null && sel.i !== undefined) ? Number(sel.i) : -1
  let j = (sel.j !== null && sel.j !== undefined) ? Number(sel.j) : -1
  if (!(i >= 0 && i < rs.length)) i = -1
  if (!(j >= 0 && j < cs.length)) j = -1
  let fmt = { mode: 'TEXT', text: '' }
  let meta = '查询结果', hint = '查询结果只读 · 单击单元格查看', status = '只读', statusErr = false, error = ''
  let isBinary = false, byteLenVal = 0
  if (i >= 0 && j >= 0) {
    const row = rs[i], col = cs[j]
    if (isBinaryCol(col)) {
      isBinary = true
      const m = binMetaAt(i, j)
      if (m && !m.loading && !m.error) {
        const bytes = m.is_null ? new Uint8Array(0) : base64ToBytes(m.base64 || '')
        byteLenVal = bytes.length
        fmt = { mode: 'HEX', text: hexDump(bytes), isBinary: true }
      } else if (m && m.error) {
        fmt = { mode: 'HEX', text: '', isBinary: true }
        error = '读取二进制数据失败：' + m.error
        status = '读取失败'; statusErr = true
      } else if (isNullVal(row[j])) {
        fmt = { mode: 'HEX', text: '', isBinary: true }
      } else {
        fmt = { mode: 'HEX', text: '正在读取二进制数据…', isBinary: true }
      }
      if (!error) status = 'HEX · ' + byteLenVal + ' 字节'
    } else {
      fmt = detectValue(row[j], col, false)
    }
    meta = '查询结果 · 行 ' + (i + 1) + ' · ' + col.name
    hint = '查询结果只读'
  } else if (i >= 0) {
    meta = '查询结果'
    fmt = { mode: 'TEXT', text: '单击结果表中的单元格，在此查看完整内容（只读）' }
  } else {
    meta = '查询结果'
    fmt = { mode: 'TEXT', text: '单击结果表中的单元格，在此查看完整内容（只读）' }
  }
  const badge = fmt.mode + (isBinary ? ' · ' + fmtBytes(byteLenVal) : '')
  const badgeClass = 'm-' + fmt.mode + ' ro'
  return { meta, mode: fmt.mode, text: fmt.text, badge, badgeClass, hint, status, statusErr, error, docMode: false }
})
function qFormInput(v) { return isNullVal(v) ? '' : valueText(v) }

watch(() => tab.result, () => {
  selRow.value = -1
  ui.sel = { i: null, j: null }
  clearBlobMeta()
  qWinStart.value = 0
  qWinEnd.value = 0
  nextTick(() => {
    const el = gridScrollRef.value
    if (el) el.scrollTop = 0
    qScrollTop.value = 0
    measureQGrid()
    prefetchBlobs()
    scheduleFit()
  })
})
watch(() => [qVirtual.value, visibleRows.value.length, qViewportH.value, qHeadH.value], () => qSyncWindow())
watch(() => [ui.extOpen, ui.sel && ui.sel.i, ui.sel && ui.sel.j], () => {
  if (!ui.extOpen) return
  const i = ui.sel ? ui.sel.i : null
  const j = ui.sel ? ui.sel.j : null
  if (i !== null && i !== undefined && j !== null && j !== undefined && i >= 0 && j >= 0) {
    const col = cols.value[j]
    if (col && isBinaryCol(col)) ensureBlobLoaded(i, j)
  }
})

function cellText(v) { return isNullVal(v) ? 'NULL' : String(v) }
function cellClass(col, v) {
  if (isNullVal(v)) return 'nul'
  if (isNumCol(col) && v !== '' && !isNaN(Number(v))) return 'num'
  return ''
}
function cellTitle(v) { return isNullVal(v) ? 'NULL' : String(v) }
function isBadgeCell(col, v) {
  return !!col && col.name === 'status' && !isNullVal(v)
}
function badgeClass(v) {
  const s = String(v)
  return (s === 'active' || s === 'paid') ? 'g' : (s === 'pending' ? 'y' : 'n')
}

function scheduleFit() {
  if (document.body.classList.contains('layout-resizing')) return
  nextTick(() => {
    const t = gridRef.value
    if (t) { try { fitTable(t) } catch (e) {} }
  })
}
function attachRo(el) {
  if (ro) { ro.disconnect(); ro = null }
  if (el && window.ResizeObserver) {
    ro = new ResizeObserver(() => {
      if (document.body.classList.contains('layout-resizing')) return
      scheduleFit(); measureQGrid()
    })
    ro.observe(el)
    scheduleFit()
    measureQGrid()
  }
}
function onLayoutResizeEnd() { measureQGrid(); scheduleFit() }
watch(gridScrollRef, el => attachRo(el))
watch(gridRef, el => { if (el) nextTick(() => { scheduleFit(); measureQGrid() }) })
watch(() => tab.running, v => { if (!v) nextTick(() => { measureQGrid(); scheduleFit(); if (qPrefetchAlive) prefetchBlobs() }) })

/* ---------- snippets ---------- */
function openSnippetSave() {
  const ta = taRef.value
  let sql = tab.sql || ''
  if (ta && ta.selectionEnd > ta.selectionStart) {
    const sel = sql.slice(ta.selectionStart, ta.selectionEnd)
    if (sel.trim()) sql = sel
  }
  snipEditing.value = null
  snipInitial.value = sql
  snipMode.value = 'edit'
}
function onSnipFill(sn) {
  tab.sql = sn.code
  tab.ran = false
  snipMode.value = ''
  nextTick(() => { updateCursor(); updateSel(); const ta = taRef.value; if (ta) ta.focus() })
  toast('已填入片段：' + sn.name + '（可编辑后 Ctrl+Enter 执行）')
}
function onSnipRun(sn) {
  let target = tab
  if ((tab.sql || '').trim()) {
    const conn = connOfTab(tab)
    const nt = openQueryTab(conn, sn.code)
    if (nt) target = nt
    else { tab.sql = sn.code }
  } else {
    tab.sql = sn.code; tab.ran = false
  }
  snipMode.value = ''
  nextTick(() => runQueryTab(target, { sql: sn.code }))
  toast('执行片段：' + sn.name)
}
function onSnipEdit(sn) {
  snipEditing.value = sn
  snipInitial.value = sn ? sn.code : (tab.sql || '')
  snipMode.value = 'edit'
}
function onSnipSaved() {
  snipMode.value = 'library'
}

/* ---------- editor height resize ---------- */
const EDITOR_H_KEY = 'uvcat.queryEditorHeight'
const editorWrapRef = ref(null)
const editorDragging = ref(false)
const editorHeight = ref(null)
try {
  const v = Number(localStorage.getItem(EDITOR_H_KEY))
  if (Number.isFinite(v) && v >= 96 && v <= 1600) editorHeight.value = v
} catch (e) {}
const editorWrapStyle = computed(() => (editorHeight.value ? { height: editorHeight.value + 'px' } : {}))
let edDrag = null
let edRaf = 0
let edPending = null
function clampEditorH(h) {
  const el = editorWrapRef.value
  const pane = el && el.parentElement
  const paneH = pane && pane.clientHeight ? pane.clientHeight : window.innerHeight
  const minH = el ? (parseFloat(window.getComputedStyle(el).minHeight) || 96) : 96
  const maxH = Math.max(minH, paneH - 150)
  return Math.max(minH, Math.min(maxH, Math.round(h)))
}
function onEditorResizeMove(e) {
  if (!edDrag) return
  edPending = clampEditorH(edDrag.startH + (e.clientY - edDrag.startY))
  if (!edRaf) {
    edRaf = requestAnimationFrame(() => {
      edRaf = 0
      if (edPending != null) editorHeight.value = edPending
    })
  }
}
function onEditorResizeEnd() {
  if (!edDrag) return
  edDrag = null
  editorDragging.value = false
  if (edRaf) { cancelAnimationFrame(edRaf); edRaf = 0 }
  window.removeEventListener('pointermove', onEditorResizeMove)
  window.removeEventListener('pointerup', onEditorResizeEnd)
  window.removeEventListener('pointercancel', onEditorResizeEnd)
  document.body.classList.remove('q-vsplit-dragging')
  if (edPending != null) {
    const h = clampEditorH(edPending)
    edPending = null
    editorHeight.value = h
    try { localStorage.setItem(EDITOR_H_KEY, String(h)) } catch (e) {}
    nextTick(() => { measureQGrid(); scheduleFit() })
  }
}
function startEditorResize(e) {
  if (e.button !== undefined && e.button !== 0) return
  e.preventDefault()
  const el = editorWrapRef.value
  if (!el) return
  edDrag = { startH: el.getBoundingClientRect().height, startY: e.clientY }
  edPending = null
  editorDragging.value = true
  try { if (e.currentTarget && e.currentTarget.setPointerCapture) e.currentTarget.setPointerCapture(e.pointerId) } catch (err) {}
  document.body.classList.add('q-vsplit-dragging')
  window.addEventListener('pointermove', onEditorResizeMove)
  window.addEventListener('pointerup', onEditorResizeEnd)
  window.addEventListener('pointercancel', onEditorResizeEnd)
}
function resetEditorHeight() {
  editorHeight.value = null
  try { localStorage.removeItem(EDITOR_H_KEY) } catch (e) {}
  nextTick(() => { measureQGrid(); scheduleFit() })
}
function clampEditorHeightOnResize() {
  if (editorHeight.value) {
    const h = clampEditorH(editorHeight.value)
    if (h !== editorHeight.value) editorHeight.value = h
  }
}

/* ---------- pane-level hotkeys ---------- */
function onPaneKeydown(e) {
  if (e.key === 'Escape' && qMenu.open) { e.preventDefault(); closeQMenu(); return }
  if (e.key === 'Escape' && tab.running && !findOpen.value) { e.preventDefault(); stop(); return }
  if (!(e.ctrlKey || e.metaKey)) return
  const k = String(e.key || '').toLowerCase()
  if (k === 'f') { e.preventDefault(); e.stopPropagation(); openFind(false) }
  else if (k === 'h') { e.preventDefault(); e.stopPropagation(); openFind(true) }
}

/* ---------- lifecycle ---------- */
function onResize() { measureQGrid(); scheduleFit(); clampEditorHeightOnResize() }
onMounted(() => {
  window.addEventListener('resize', onResize)
  window.addEventListener('uvcat-layout-resize-end', onLayoutResizeEnd)
  document.addEventListener('selectionchange', onDocSelectionChange)
  document.addEventListener('click', onQDocClick, true)
  renderHighlight()
  updateCursor(); updateSel()
  setTimeout(() => { const ta = taRef.value; if (ta) ta.focus() }, 0)
  qPrefetchAlive = true
  if (tab.result) prefetchBlobs()
  nextTick(() => { clampEditorHeightOnResize() })
  loadDbOptions()
  {
    const c = ctxConn.value
    if (c) {
      const engNow = String(c.db || '').toLowerCase()
      if (engNow === 'mysql' || engNow === 'mariadb') {
        const db = tab.database || c.dbname || ''
        if (db) applySessionSchema(c, db).catch(() => {})
      }
    }
  }
  scheduleFit()
})
onBeforeUnmount(() => {
  qPrefetchAlive = false
  if (qScrollRaf) cancelAnimationFrame(qScrollRaf)
  clearTimeout(qBlobTimer)
  ui.blobSeq++
  window.removeEventListener('resize', onResize)
  window.removeEventListener('uvcat-layout-resize-end', onLayoutResizeEnd)
  document.removeEventListener('selectionchange', onDocSelectionChange)
  document.removeEventListener('click', onQDocClick, true)
  closeQMenu()
  if (edRaf) { cancelAnimationFrame(edRaf); edRaf = 0 }
  edDrag = null
  window.removeEventListener('pointermove', onEditorResizeMove)
  window.removeEventListener('pointerup', onEditorResizeEnd)
  window.removeEventListener('pointercancel', onEditorResizeEnd)
  document.body.classList.remove('q-vsplit-dragging')
  stopTick()
  if (ro) ro.disconnect()
})
</script>

<template>
  <div class="pane active" role="tabpanel" :data-tab="tab.id" @keydown="onPaneKeydown">
    <div class="editor-wrap" ref="editorWrapRef" :style="editorWrapStyle">
      <div class="editor-bar">
        <button class="btn run" id="btnRun" :class="{ 'is-running': tab.running, 'has-sel': selLen > 0 && !tab.running }" :disabled="tab.running" @click="run">
          <template v-if="tab.running"><span class="spin"></span>执行中…</template>
          <template v-else-if="selLen > 0"><svg class="ic"><use href="#i-play"/></svg>运行已选择 <span class="kbd">{{ selLen }} 字符</span></template>
          <template v-else><svg class="ic"><use href="#i-play"/></svg>运行 <span class="kbd">Ctrl+Enter</span></template>
        </button>
        <button class="btn ghost stop-btn" id="btnStop" title="停止当前查询（Esc）" :disabled="!tab.running" @click="stop">■ 停止</button>
        <label class="q-stream-opt" title="流式查询：不限制返回行数，先显示前面的行，后续边查边追加；超大结果会占用浏览器内存，可随时停止">
          <input type="checkbox" id="qStreamToggle" v-model="tab.streaming" @change="wsSave()">
          <span>流式查询</span>
        </label>
        <span class="q-tab-opts" title="执行查询时是否收集并显示对应结果页签（可多选）">
          <span class="q-tab-opts-label">页签</span>
          <label class="q-tab-opt" title="执行时收集并显示「信息」页签（执行结果摘要、SQL 与错误信息）"><input type="checkbox" id="qOptInfo" v-model="tab.optInfo" @change="wsSave()"><span>信息</span></label>
          <label class="q-tab-opt" title="执行时收集并显示「剖析」页签（按语句/结果集的耗时与行数明细）"><input type="checkbox" id="qOptProfile" v-model="tab.optProfile" @change="wsSave()"><span>剖析</span></label>
          <label class="q-tab-opt" title="执行时收集并显示「状态」页签（执行状态、连接与结果统计）"><input type="checkbox" id="qOptStatus" v-model="tab.optStatus" @change="wsSave()"><span>状态</span></label>
        </span>
        <span class="ctx-pill" id="qConnDb" :title="'当前连接：' + (ctxConn ? ctxConn.name : '未选择') + '；数据库：' + (selectedDb || '未选择（连接默认）')">
          <select id="qConnSelect" class="ctx-select ctx-conn" :value="tab.connId" aria-label="切换连接" @change="onConnSelectChange">
            <option v-for="c in connList" :key="c.id" :value="c.id">{{ c.name }}</option>
          </select>
          <span class="ctx-sep">·</span>
          <select id="qDbSelect" class="ctx-select ctx-db" :class="{ none: !selectedDb }" :value="selectedDb" aria-label="选择数据库" @change="onDbSelectChange">
            <option value="">（未选择数据库）</option>
            <option v-for="d in dbChoices" :key="d" :value="d">{{ d }}</option>
          </select>
        </span>
        <span class="exec-stat" id="execStat" :class="{ running: tab.running, stopped: !tab.running && tab.lastRun && tab.lastRun.canceled }" :title="execStatTitle">
          <template v-if="tab.running"><span class="live-dot"></span>执行中 <b id="execT">{{ liveElapsedText }}</b></template>
          <template v-else-if="tab.lastRun">最后执行 {{ fmtClock(tab.lastRun.at) }} · 用时 {{ fmtElapsed(tab.lastRun.ms) }}<span v-if="tab.lastRun.canceled" class="cancel-tag">已停止</span></template>
        </span>
        <button class="btn ghost" id="btnExplain" @click="explainSql"><svg class="ic"><use href="#i-plan"/></svg>解释</button>
        <button class="btn ghost" id="btnFormat" @click="doFormat">格式化</button>
        <button class="btn ghost" id="btnFind" title="查找与替换（Ctrl+F / Ctrl+H）" @click="openFind(true)"><svg class="ic"><use href="#i-search"/></svg>查找替换</button>
        <span class="spacer"></span>
        <button class="btn ghost" id="btnSnippets" @click="snipMode = 'library'"><svg class="ic"><use href="#i-copy"/></svg>片段库</button>
        <button class="btn ghost" id="btnSaveSnip" @click="openSnippetSave"><svg class="ic"><use href="#i-copy"/></svg>保存为片段</button>
      </div>
      <div class="qfind" id="qfind" :hidden="!findOpen">
        <div class="qfind-row">
          <input class="inp mono" id="qfindInp" ref="findInpRef" :value="findQ" placeholder="查找…" aria-label="查找" spellcheck="false" autocomplete="off" @input="onFindInput" @keydown="onFindKey">
          <span class="qfind-cnt" id="qfindCnt" :class="{ none: findQ && !matches.length }">{{ findCount }}</span>
          <button class="icon-btn" id="qfindPrev" title="上一个匹配 (Shift+Enter)" @click="nextMatch(-1)">↑</button>
          <button class="icon-btn" id="qfindNext" title="下一个匹配 (Enter)" @click="nextMatch(1)">↓</button>
          <label class="qfind-opt"><input type="checkbox" id="qfindCase" v-model="findCS"><span>区分大小写</span></label>
          <button class="icon-btn" id="qfindToggleRep" title="显示/隐藏替换" @click="toggleRep"><svg class="ic"><use href="#i-edit"/></svg></button>
          <button class="icon-btn" id="qfindClose" title="关闭 (Esc)" @click="closeFind"><svg class="ic"><use href="#i-x"/></svg></button>
        </div>
        <div class="qfind-row qrep-row" id="qrepRow" :hidden="!showRep">
          <input class="inp mono" id="qrepInp" ref="repInpRef" :value="repText" placeholder="替换为…" aria-label="替换为" spellcheck="false" autocomplete="off" @input="e => repText = e.target.value" @keydown="onRepKey">
          <button class="btn ghost qfind-btn" id="qrepOne" @click="replaceOne">替换</button>
          <button class="btn ghost qfind-btn" id="qrepAll" @click="replaceAll">全部替换</button>
          <span class="qfind-hint">Enter 下一个 · Shift+Enter 上一个 · Esc 关闭</span>
        </div>
      </div>
      <div class="editor-main">
        <div class="gutter" id="gutter" v-html="gutterHtml"></div>
        <div class="code-box">
          <pre class="code-hl" id="hl" ref="hlRef" aria-hidden="true"></pre>
          <textarea class="code-ta" id="sqlInput" ref="taRef" spellcheck="false" autocomplete="off" autocapitalize="off" aria-label="SQL 编辑器"
                    :value="tab.sql || ''" @input="onInput" @scroll="onScroll" @keydown="onTaKeydown"
                    @keyup="updateCursor" @click="updateCursor" @select="updateSel" @mouseup="updateSel"></textarea>
        </div>
      </div>
    </div>
    <div class="q-vsplit" id="qEditorSplit" :class="{ dragging: editorDragging }" title="拖动调整 SQL 编辑区高度，双击恢复默认" role="separator" aria-orientation="horizontal" aria-label="调整 SQL 编辑区高度" @pointerdown="startEditorResize" @dblclick="resetEditorHeight"><span class="q-vsplit-grip"></span></div>

    <div class="results" id="results" :class="{ 'uv-form-mode': ui.view === 'form' && hasGrid, 'uv-ext-open': ui.extOpen }">
      <!-- running（无旧结果时显示占位；有旧结果时保留表格并用执行中栏覆盖，避免重建单元格 DOM） -->
      <template v-if="tab.running && !tab.result">
        <div class="res-bar">
          <span class="run-tag"><span class="spin"></span> 执行中</span>
          <span>已用时 <b id="resElapsed">{{ liveElapsedText }}</b></span>
          <span class="spacer"></span>
          <button class="btn ghost" id="resStopBtn" style="height:22px" @click="stop">■ 停止查询</button>
        </div>
        <div class="empty">
          <svg class="ic"><use href="#i-play"/></svg>
          <b>正在执行 SQL…</b>
          <span>实时显示执行耗时；可点击停止查询或按 Esc 取消；完成后显示最后执行时间</span>
        </div>
      </template>

      <!-- waiting -->
      <template v-else-if="!tab.result && !tab.ran && !tab.error">
        <div class="empty">
          <svg class="ic"><use href="#i-play"/></svg>
          <b>等待执行</b>
          <span>Ctrl+Enter 运行当前 SQL</span>
        </div>
      </template>

      <!-- executed: success / error / canceled / running with old result -->
      <template v-else>
        <div class="res-bar">
          <template v-if="tab.running">
            <span class="run-tag"><span class="spin"></span> 执行中</span>
            <span>已用时 <b id="resElapsed">{{ liveElapsedText }}</b></span>
            <span class="spacer"></span>
            <button class="btn ghost" id="resStopBtn" style="height:22px" @click="stop">■ 停止查询</button>
          </template>
          <template v-else-if="tab.error">
            <span class="fail"><svg class="ic"><use href="#i-x"/></svg> 执行失败</span>
            <span>{{ fmtElapsed((tab.lastRun && tab.lastRun.ms) || 0) }}</span>
            <span v-if="tab.lastRun" class="last-run" :title="'最后执行：' + fmtFull(tab.lastRun.at)">最后执行 {{ fmtClock(tab.lastRun.at) }}</span>
            <span class="spacer"></span>
            <button class="btn ghost" id="btnRerunErr" style="height:22px" @click="run"><svg class="ic"><use href="#i-play"/></svg>重新运行</button>
          </template>
          <template v-else-if="tab.canceled && !tab.result && tab.lastRun">
            <span class="fail"><svg class="ic"><use href="#i-x"/></svg> 已停止</span>
            <span>用时 {{ fmtElapsed(tab.lastRun.ms) }}</span>
            <span class="last-run" :title="'最后执行：' + fmtFull(tab.lastRun.at)">最后执行 {{ fmtClock(tab.lastRun.at) }}</span>
            <span class="spacer"></span>
            <button class="btn ghost" id="btnRerun" style="height:22px" @click="run"><svg class="ic"><use href="#i-play"/></svg>重新运行</button>
          </template>
          <template v-else-if="tab.result">
            <span v-if="qCanceledResult" class="fail"><svg class="ic"><use href="#i-x"/></svg> 已停止</span>
            <span v-else class="ok"><svg class="ic"><use href="#i-check"/></svg> 执行成功</span>
            <span v-if="activeResult && cols.length">{{ rows.length }} 行</span>
            <span v-else>影响 {{ tab.result.affected_rows }} 行</span>
            <span>{{ fmtElapsed(tab.result.ms || 0) }}</span>
            <span class="last-run" :title="'最后执行：' + fmtFull(tab.result.at)">最后执行 {{ fmtClock(tab.result.at) }}</span>
            <span class="pill">{{ qResultTruncated ? '已截断' : '未截断' }}</span>
            <span v-if="tab.result.streaming" class="pill" style="color:var(--accent);border-color:var(--accent)">流式加载中…</span>
            <span v-else-if="tab.result.streaming_done" class="pill" title="流式查询：不限制后端返回行数，边接收边渲染">流式</span>
            <span v-if="tab.result.error" class="pill" style="color:var(--accent);border-color:var(--accent)" :title="tab.result.error">部分失败</span>
            <span v-if="tab.result.selected" class="pill" style="color:var(--accent);border-color:var(--accent)">选中片段 {{ tab.result.len }} 字符</span>
            <span v-if="tab.result.multi > 1" class="pill">{{ tab.result.multi }} 条语句</span>
            <span v-if="qVirtual" class="pill" title="按滚动位置动态渲染可见行，支持滚动查看全部结果">虚拟滚动</span>
            <div v-if="activeResult && cols.length" class="uv-view-switch" role="group" aria-label="结果视图">
              <button type="button" :class="{ on: ui.view === 'grid' }" @click="setQView('grid')">网格视图</button>
              <button type="button" :class="{ on: ui.view === 'form' }" @click="setQView('form')">表单视图</button>
            </div>
            <span class="spacer"></span>
            <button class="btn ghost" id="btnExportRes" style="height:22px" :disabled="exporting || !cols.length" @click="exportCsv"><svg class="ic"><use href="#i-down"/></svg>导出</button>
          </template>
        </div>

        <div class="q-res-tabs" id="qResTabs" role="tablist" aria-label="查询结果标签">
          <button v-for="(rs, i) in resultSets" :key="'rt' + i" type="button" role="tab" class="q-res-tab" :class="{ on: activeTab === 'result:' + i }" :aria-selected="activeTab === 'result:' + i" :id="'qResTab' + (i + 1)" @click="setResTab('result:' + i)">结果{{ i + 1 }}</button>
          <button v-if="showInfoTab" type="button" role="tab" class="q-res-tab" :class="{ on: activeTab === 'info' }" :aria-selected="activeTab === 'info'" id="qResTabInfo" @click="setResTab('info')">信息</button>
          <button v-if="showProfileTab" type="button" role="tab" class="q-res-tab" :class="{ on: activeTab === 'profile' }" :aria-selected="activeTab === 'profile'" id="qResTabProfile" @click="setResTab('profile')">剖析</button>
          <button v-if="showStatusTab" type="button" role="tab" class="q-res-tab" :class="{ on: activeTab === 'status' }" :aria-selected="activeTab === 'status'" id="qResTabStatus" @click="setResTab('status')">状态</button>
          <span class="spacer"></span>
          <span v-if="resultSets.length > 1" class="q-res-tabs-hint">{{ resultSets.length }} 个结果集</span>
        </div>

        <!-- 信息 -->
        <template v-if="activeTab === 'info'">
          <template v-if="tab.error">
            <div class="empty q-error">
              <svg class="ic"><use href="#i-x"/></svg>
              <b>查询执行失败</b>
              <span class="q-err-msg">{{ tab.error }}</span>
              <span>SQL 保留在编辑器中，可修改后重新运行（Ctrl+Enter）</span>
            </div>
          </template>
          <template v-else-if="tab.canceled && !tab.result && tab.lastRun">
            <div class="empty">
              <svg class="ic"><use href="#i-x"/></svg>
              <b>查询已停止</b>
              <span>SQL 保留在编辑器中，可修改后重新运行（Ctrl+Enter）</span>
            </div>
          </template>
          <template v-else>
            <div class="q-info-panel" id="qInfoPanel">
              <div class="q-subhead">执行信息</div>
              <div v-if="qInfoMessages.length" class="q-info-list">
                <div v-for="(m, i) in qInfoMessages" :key="i" class="q-info-line" :class="m.level"><span class="q-info-dot"></span><span>{{ m.text }}</span></div>
              </div>
              <div v-if="tab.result && !resultSets.length" class="q-info-big">
                <b>执行成功</b>
                <span>影响 {{ tab.result.affected_rows }} 行 · 用时 {{ fmtElapsed(tab.result.ms || 0) }}</span>
              </div>
              <div class="q-subhead" style="margin-top:12px">执行 SQL</div>
              <pre class="q-info-sql">{{ tab.sql }}</pre>
            </div>
          </template>
        </template>

        <!-- 剖析 -->
        <template v-else-if="activeTab === 'profile'">
          <div class="q-profile-panel" id="qProfilePanel">
            <div class="q-subhead">执行剖析</div>
            <table class="grid q-meta-grid">
              <thead>
                <tr><th>步骤</th><th>状态</th><th>返回行数</th><th>影响行数</th><th>用时</th><th>备注</th></tr>
              </thead>
              <tbody>
                <tr v-for="(p, i) in qProfileRows" :key="i">
                  <td>{{ p.step }}</td>
                  <td>{{ p.status }}</td>
                  <td class="num">{{ p.rows }}</td>
                  <td class="num">{{ p.affected }}</td>
                  <td class="num">{{ p.ms }}</td>
                  <td class="muted">{{ p.note }}</td>
                </tr>
              </tbody>
            </table>
          </div>
        </template>

        <!-- 状态 -->
        <template v-else-if="activeTab === 'status'">
          <div class="q-status-panel" id="qStatusPanel">
            <div class="q-subhead">执行状态</div>
            <table class="grid q-meta-grid q-status-grid">
              <tbody>
                <tr v-for="(it, i) in qStatusRows" :key="i">
                  <td class="q-meta-k">{{ it.k }}</td>
                  <td class="q-meta-v">{{ it.v }}</td>
                </tr>
              </tbody>
            </table>
          </div>
        </template>

        <!-- 结果集 -->
        <template v-else-if="activeResult">
          <div v-if="!cols.length" class="empty">
            <svg class="ic"><use href="#i-check"/></svg>
            <b>执行成功</b>
            <span>影响 {{ tab.result.affected_rows }} 行 · 用时 {{ fmtElapsed(tab.result.ms || 0) }}</span>
          </div>
          <div v-else class="grid-scroll qres-scroll" id="qResultsGrid" ref="gridScrollRef" @scroll.passive="onQGridScroll">
            <table class="grid" data-grid="res" ref="gridRef">
              <thead>
                <tr>
                  <th style="width:1%" class="rowno corner-all" title="点击 # 全选当前查询结果的全部行（再点一次取消全选）" @click="toggleQSelectAll">#</th>
                  <th v-for="(c, ci) in cols" :key="ci" :class="{ pl: c.pk }" @contextmenu.prevent.stop="openQColMenu($event, ci)">{{ c.name }}<span class="tname">{{ c.type_name || c.type }}</span></th>
                </tr>
              </thead>
              <tbody>
                <tr v-if="qTopPad > 0" class="q-vspace" aria-hidden="true"><td :colspan="qColspan" :style="{ height: qTopPad + 'px' }"></td></tr>
                <tr v-for="vr in qVrows" :key="'qr' + vr.ri" :data-i="vr.ri" class="q-drow"
                    v-memo="[vr.cells, selRow === vr.ri, ui.sel ? (ui.sel.i + ':' + ui.sel.j) : '', blobTick, qSelAll]"
                    :class="{ sel: selRow === vr.ri, 'uv-q-row-sel': ui.sel && ui.sel.i === vr.ri, 'q-all-sel': qSelAll }"
                    @click="onResultRowClick($event, vr.ri)" @contextmenu.prevent.stop="openQRowMenu($event, vr.ri)">
                  <td class="rowno">{{ vr.ri + 1 }}</td>
                  <td v-for="(cd, ci) in vr.cells" :key="ci" :data-j="ci"
                      :class="[cd.cls, cd.bin ? 'bin' : '', (ui.sel && ui.sel.i === vr.ri && ui.sel.j === ci) ? 'uv-q-cell-sel' : '']"
                      :title="cd.title" @contextmenu.prevent.stop="openQCellMenu($event, vr.ri, ci)">
                    <template v-if="cd.bin">
                      <span v-if="binIsNull(vr.ri, ci, cd.v)" class="nul">NULL</span>
                      <span v-else class="bin-ph">{{ binPlaceholderText(vr.ri, ci, cd.v) }}</span>
                    </template>
                    <template v-else-if="cd.badge"><span class="badge" :class="cd.badgeCls">{{ cd.text }}</span></template>
                    <template v-else>{{ cd.text }}</template>
                  </td>
                </tr>
                <tr v-if="qBottomPad > 0" class="q-vspace" aria-hidden="true"><td :colspan="qColspan" :style="{ height: qBottomPad + 'px' }"></td></tr>
              </tbody>
            </table>
          </div>
          <template v-if="cols.length">
            <div v-if="ui.view === 'form'" id="uvQForm" class="uv-form-view uv-q-form">
              <div class="uv-form-head">
                <span><svg class="ic"><use href="#i-edit"/></svg> <b>表单视图</b></span>
                <span class="uv-form-meta">查询结果 · 只读</span>
                <span class="badge" style="font:600 10.5px var(--font-mono);border:1px solid var(--border);border-radius:99px;padding:1px 8px;background:transparent;color:var(--fg)">行 {{ qFormRowIndex + 1 }} / {{ visibleRows.length }}</span>
                <button type="button" class="btn ghost" title="上一行" @click="qFormNav(-1)">↑ 上一行</button>
                <button type="button" class="btn ghost" title="下一行" @click="qFormNav(1)">↓ 下一行</button>
                <span class="spacer"></span>
              </div>
              <div v-if="!qFormRow" class="uv-form-empty">查询结果没有数据行</div>
              <div v-else class="uv-form-body">
                <div v-for="(c, ci) in cols" :key="c.name + ':' + ci" class="uv-form-item" :data-j="ci"
                     @click="selectQFormField(qFormRowIndex, ci)">
                  <div class="uv-form-label">
                    <b>{{ c.name }}</b>
                    <span v-if="c.type || c.type_name" class="uv-form-type">{{ c.type || c.type_name }}</span>
                  </div>
                  <div class="uv-form-val" :class="{ nul: isNullVal(qFormRow[ci]) }">
                    <button v-if="isBinaryCol(c)" type="button" class="btn ghost uv-form-btn uv-q-bin uv-bin-open" @click="openQExtCell(qFormRowIndex, ci)">
                      <span v-if="binIsNull(qFormRowIndex, ci, qFormRow[ci])" class="nul">NULL</span>
                      <span v-else class="bin-ph">{{ binPlaceholderText(qFormRowIndex, ci, qFormRow[ci]) }}</span>
                    </button>
                    <template v-else>{{ isNullVal(qFormRow[ci]) ? 'NULL' : valueText(qFormRow[ci]) }}</template>
                  </div>
                </div>
              </div>
            </div>
            <ExtBox :open="ui.extOpen" :height="ui.extHeight" :meta="qExtInfo.meta" :mode="qExtInfo.mode"
                    :badge="qExtInfo.badge" :badge-class="qExtInfo.badgeClass" :text="qExtInfo.text"
                    :read-only="true" :is-binary="qExtInfo.mode === 'HEX'" :hint="qExtInfo.hint"
                    :status="qExtInfo.status" :status-err="qExtInfo.statusErr" :error="qExtInfo.error"
                    :show-save="false" :show-submit="false" :doc-switch="false" :doc-mode="false" :layout-key="ui.view"
                    @close="ui.extOpen = false" @update:height="v => ui.extHeight = v" @reset-height="ui.extHeight = null" />
            <div class="uv-ext-foot-bar">
              <button type="button" class="btn ghost uv-ext-toggle" :class="{ on: ui.extOpen }"
                      title="打开/关闭扩展框（点击二进制单元格会自动打开）" @click="ui.extOpen = !ui.extOpen">
                <svg class="ic"><use href="#i-edit"/></svg><span>{{ ui.extOpen ? '关闭扩展框' : '扩展框' }}</span>
              </button>
              <span class="uv-ext-foot-info">{{ qExtFootInfo }}</span>
              <span class="spacer"></span>
              <span class="uv-ext-foot-hint">单击结果单元格查看；二进制自动以 HEX 打开；查询结果只读</span>
            </div>
          </template>
        </template>
      </template>
    </div>

    <div v-if="qMenu.open" class="row-menu q-res-menu" id="qResMenu" :style="{ left: qMenu.x + 'px', top: qMenu.y + 'px' }" @click.stop="onQMenuClick">
      <div class="rm-hd">{{ qMenu.title }}</div>
      <template v-if="qMenu.kind === 'col'">
        <button type="button" class="rm-item rm-strong" data-a="copy-col"><svg class="ic"><use href="#i-copy"/></svg><span>复制列（每行一个值）</span></button>
        <button type="button" class="rm-item" data-a="copy-col-h"><svg class="ic"><use href="#i-copy"/></svg><span>复制列（带标题）</span></button>
        <div class="rm-sep"></div>
        <button type="button" class="rm-item" data-a="select-all"><svg class="ic"><use href="#i-check"/></svg><span>{{ qSelAll ? '取消全选' : '全选所有行' }}</span></button>
      </template>
      <template v-else>
        <button v-if="qMenu.kind === 'cell'" type="button" class="rm-item rm-strong" data-a="copy-cell"><svg class="ic"><use href="#i-copy"/></svg><span>复制单元格</span><span class="rm-tip">值</span></button>
        <button type="button" class="rm-item rm-strong" data-a="copy-row"><svg class="ic"><use href="#i-copy"/></svg><span>复制{{ qSelAll ? '所有行' : '行' }}（数据 + 标题）</span><span class="rm-tip">默认 · {{ qDelimLabel }}</span></button>
        <button type="button" class="rm-item" data-a="copy-data"><svg class="ic"><use href="#i-copy"/></svg><span>复制数据（不带标题）</span></button>
        <button type="button" class="rm-item" data-a="copy-header"><svg class="ic"><use href="#i-copy"/></svg><span>复制标题</span></button>
        <button v-if="qMenu.kind === 'cell' && qMenu.ci >= 0" type="button" class="rm-item" data-a="copy-col"><svg class="ic"><use href="#i-copy"/></svg><span>复制整列（每行一个值）</span></button>
        <div class="rm-sep"></div>
        <button type="button" class="rm-item" data-a="select-all"><svg class="ic"><use href="#i-check"/></svg><span>{{ qSelAll ? '取消全选' : '全选所有行' }}</span></button>
        <div class="rm-sep"></div>
        <div class="rm-lbl">复制分隔符 <span class="muted">（当前 {{ qDelimLabel }}）</span></div>
        <div class="rm-delims">
          <button type="button" class="rm-chip" :class="{ on: qDelim === 'tab' }" data-delim="tab">Tab</button>
          <button type="button" class="rm-chip" :class="{ on: qDelim === 'comma' }" data-delim="comma">逗号 ,</button>
          <button type="button" class="rm-chip" :class="{ on: qDelim === 'pipe' }" data-delim="pipe">竖线 |</button>
          <button type="button" class="rm-chip" :class="{ on: qDelim === 'semi' }" data-delim="semi">分号 ;</button>
        </div>
      </template>
    </div>

    <SnippetModal v-if="snipMode" :key="snipMode + (snipEditing ? snipEditing.id : 'new')" :mode="snipMode" :snippet="snipEditing" :initial-sql="snipInitial"
                  @close="snipMode = ''" @fill="onSnipFill" @run="onSnipRun" @edit="onSnipEdit" @new="snipEditing = null; snipInitial = tab.sql || ''; snipMode = 'edit'"
                  @saved="onSnipSaved" />
    <ExplainModal v-if="explainOpen" :loading="explainLoading" :error="explainError" :data="explainData"
                  @close="explainOpen = false" />
  </div>
</template>
