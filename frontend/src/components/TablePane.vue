<script setup>
import { ref, reactive, computed, watch, onMounted, onBeforeUnmount, nextTick } from 'vue'
import { connById, activeConn, ensureOpen, loadTableTab, openQueryTab, openDesignTab, openErTab, toast } from '../store'
import { api, rawFetch } from '../api'
import { highlightSQL, exportResultCsv } from '../query'
import { fmtElapsed, fmtClock, fmtFull, isNullVal, isNumCol } from '../format'
import { fitTable } from '../gridfit'
import * as TB from '../table'
import FilterNode from './FilterNode.vue'

const props = defineProps({ tab: { type: Object, required: true } })
const tab = props.tab

/* ---------- 基础状态 ---------- */
const gridRef = ref(null)
const gridScrollRef = ref(null)
const smTaRef = ref(null)
const smHlRef = ref(null)

const disp = ref(TB.displayPrefs())
const editing = ref(null)
const submitting = ref(false)
const formulaVal = ref('')
const cellAll = ref(false)
const smInfo = ref('')
const smSelLen = ref(0)
const smSelText = ref('未选中（将执行全部）')
const exporting = ref(false)

const running = ref(false)
const runKind = ref('')
const runStart = ref(0)
const nowTs = ref(Date.now())
let tickTimer = null
let execToken = 0
let ro = null

const rowMenu = reactive({ open: false, x: 0, y: 0, row: null, pi: -1, kind: 'row' })
const colMenu = reactive({ open: false, x: 0, y: 0, j: 0 })
const dispMenu = reactive({ open: false, top: 0, left: 0 })
const blob = reactive({ open: false, loading: false, error: '', col: null, ri: 0, data: null, hex: '', text: '', isText: false, downloading: false })

function sanitize() {
  if (!(tab._edits instanceof Map)) tab._edits = new Map()
  if (!(tab._delSet instanceof Set)) tab._delSet = new Set()
  if (!(tab._selSet instanceof Set)) tab._selSet = new Set()
  if (!(tab._cellMap instanceof Map)) tab._cellMap = new Map()
  if (!(tab._colSels instanceof Set)) tab._colSels = new Set()
  if (!Array.isArray(tab.pending)) tab.pending = []
  if (!tab.filter || typeof tab.filter !== 'object') tab.filter = { items: [] }
  if (!Array.isArray(tab.filter.items)) tab.filter.items = []
  if (tab.limit === undefined || tab.limit === null) tab.limit = 1000
  if (tab.mode === undefined) tab.mode = null
  if (tab.sql === undefined) tab.sql = ''
  if (tab.page === undefined) tab.page = 1
}
sanitize()

const conn = computed(() => connById(tab.connId) || activeConn())
const eng = computed(() => TB.tableEngine(tab, conn.value))
const schema = computed(() => TB.schemaOf(tab, conn.value))
const cols = computed(() => tab.columns || [])
const rows = computed(() => tab.rows || [])
const MAX_DOM = 500
const pageRows = computed(() => {
  const rs = rows.value
  if (!tab._paged) return rs.slice(0, MAX_DOM)
  return rs
})
const totalRows = computed(() => {
  if (!tab._paged) return rows.value.length
  const n = Number(tab.total || 0)
  return isNaN(n) ? rows.value.length : n
})
const pages = computed(() => {
  if (!tab._paged) return 1
  const lim = Number(tab.limit)
  const cap = (!isNaN(lim) && lim > 0) ? Math.min(totalRows.value, lim) : totalRows.value
  return Math.max(1, Math.ceil(cap / TB.PAGE_SIZE))
})
const pendingSummary = computed(() => {
  const np = (tab.pending || []).length
  const ne = tab._edits ? tab._edits.size : 0
  const nd = tab._delSet ? tab._delSet.size : 0
  const parts = []
  if (np) parts.push('新增 ' + np)
  if (ne) parts.push('修改 ' + ne)
  if (nd) parts.push('删除 ' + nd)
  return { np, ne, nd, total: np + ne + nd, text: parts.join(' · ') }
})
const countLabel = computed(() => {
  const s = pendingSummary.value
  return '共 ' + (totalRows.value + s.np) + ' 行' + (s.total ? '（含待提交）' : '')
})
const enabledCount = computed(() => TB.countEnabled(tab.filter))
const sqlPreview = computed(() => TB.displaySQL(tab, conn.value))
const colKey = computed(() => 'tbl:' + eng.value + (tab.connId ? ':' + tab.connId : '') + ':' + (schema.value || '') + ':' + tab.name)
const lockTitle = computed(() => tab._editUnlocked
  ? '点击锁定编辑（禁止修改 / 新增 / 删除）'
  : '点击解锁编辑（单元格双击修改、新增/删除行、粘贴）')
const smHlHtml = computed(() => highlightSQL(tab.sql || '') + '\n')
const autoIdx = computed(() => TB.autoIncIdx(cols.value, eng.value))
const delimLabel = computed(() => TB.delimLabel(tab))
const copyDelim = computed(() => TB.delimKey(tab))

const liveElapsed = computed(() => { nowTs.value; return fmtElapsed(Math.max(0, Date.now() - runStart.value)) })
const execStatTitle = computed(() => {
  if (running.value) return '正在执行，可点击「■ 停止」或按 Esc 取消'
  const lr = tab.tbLastRun
  if (lr) return '最后执行（' + (lr.kind === 'sql' ? 'SQL' : '筛选') + '）：' + fmtFull(lr.at) + '（用时 ' + fmtElapsed(lr.ms) + '）'
  return ''
})

/* ---------- 列 / 单元格辅助 ---------- */
function colSelHas(j) { return !!((tab._colSels && tab._colSels.has && tab._colSels.has(j)) || tab._colSel === j) }
function cellHas(r, j) {
  const m = tab._cellMap
  if (!(m instanceof Map)) return false
  const st = m.get(r)
  return !!(st && st.has(j))
}
function cellCount() {
  const m = tab._cellMap
  if (!(m instanceof Map)) return 0
  let n = 0
  m.forEach(st => { n += st.size })
  return n
}
function clearCells() { tab._cellMap = new Map(); tab._cellAnchor = null; cellAll.value = false }
function isDirty(r, j) {
  const orig = tab._edits ? tab._edits.get(r) : null
  return !!orig && String(orig[j]) !== String(r[j])
}
function sortArrow(j) {
  const d = (tab._sortJ === j) ? tab._sortDir : ''
  return d === 'ASC' ? '▲' : d === 'DESC' ? '▼' : '↕'
}
function colComment(c) { return TB.colCommentText(tab, c) }
function colTip(c, j) {
  const cmt = colComment(c)
  return (cmt ? ('字段注释：' + cmt + '；') : '') + '双击全选此列' + (disp.value.sort ? '；点击角标按此列全表排序' : '')
}
function cellKind(c, v) { return TB.cellKind(c, v) }
function statusClass(v) { return TB.statusClass(v) }
function cellText(v) { return isNullVal(v) ? 'NULL' : String(v) }
function cellTitle(v) { return isNullVal(v) ? 'NULL' : String(v) }
function isBlobCell(c, v) { return !!c.blob && v === '[BLOB]' }

/* ---------- 提示 / 计时 ---------- */
function startTick() { if (tickTimer) return; tickTimer = setInterval(() => { nowTs.value = Date.now() }, 100) }
function stopTick() { if (tickTimer) { clearInterval(tickTimer); tickTimer = null } }

/* ---------- 刷新 / 分页 ---------- */
/** 重新查询前丢弃未提交的改动（数据行会换成后端新结果，旧行对象上的标记不再有效） */
function resetChanges(silent) {
  const n = ((tab._edits ? tab._edits.size : 0) + (tab._delSet ? tab._delSet.size : 0) + (tab.pending || []).length)
  tab._edits = new Map(); tab._delSet = new Set(); tab._selSet = new Set(); tab.pending = []
  clearCells()
  if (n && !silent) toast('已重新加载并丢弃 ' + n + ' 项未提交的更改', 'i-x')
  return n
}
async function refresh(ann = true) {
  if (running.value) { toast('正在执行中，请先停止当前执行', 'i-x'); return }
  resetChanges(!ann)
  // 刷新始终回到表 / 集合数据（参考页 tbRef → applyFilter）：SQL 模式的临时查询结果不保留
  tab.dataSource = 'table'
  await loadTableTab(tab, { page: 1, count: true })
  if (ann) {
    if (tab.error) toast('刷新失败：' + tab.error, 'i-x')
    else toast('已刷新')
  }
}
async function goPage(p) {
  if (!tab._paged || running.value) return
  const target = Math.max(1, Math.min(pages.value, p))
  if (target === tab.page) return
  resetChanges(false)
  await loadTableTab(tab, { page: target, count: false })
  if (tab.error) toast('翻页失败：' + tab.error, 'i-x')
}

/* ---------- 执行状态（真实请求 + 停止） ---------- */
async function runExec(kind, fn) {
  if (running.value) { toast('正在执行中，请先停止当前执行', 'i-x'); return null }
  const token = ++execToken
  running.value = true; runKind.value = kind; runStart.value = Date.now(); nowTs.value = Date.now()
  startTick()
  let ok = true
  try { await fn() } catch (e) { ok = false; tab.error = e.message || String(e) }
  const ms = Date.now() - runStart.value
  if (token !== execToken) return null
  running.value = false; stopTick()
  if (tab.error) ok = false
  tab.tbLastRun = { at: Date.now(), ms, ok, canceled: false, kind }
  return { ok, ms, err: tab.error || '' }
}
async function stopExec() {
  if (!running.value) return
  const kind = runKind.value
  const ms = Date.now() - runStart.value
  execToken++
  running.value = false; stopTick()
  tab._loadToken = (tab._loadToken || 0) + 1
  tab.loading = false
  tab.tbLastRun = { at: Date.now(), ms, ok: false, canceled: true, kind }
  try {
    const c = conn.value
    if (c) { const cid = await ensureOpen(c); await api('/api/cancel', { method: 'POST', body: { connection_id: cid } }) }
  } catch (e) {}
  if (kind === 'sql') smInfo.value = '已停止 · 用时 ' + fmtElapsed(ms) + ' · 最后执行 ' + fmtClock(tab.tbLastRun.at)
  toast('已停止' + (kind === 'sql' ? ' SQL 执行' : '筛选执行') + ' · 用时 ' + fmtElapsed(ms))
}

/* ---------- 剪贴板 ---------- */
function doCopy(txt, msg) {
  try { window.__uvTableCopy = txt } catch (e) {}
  const done = () => { toast(msg || '已复制') }
  const fallback = (t2, cb) => {
    try {
      const ta = document.createElement('textarea')
      ta.value = t2; ta.style.position = 'fixed'; ta.style.left = '-9999px'
      document.body.appendChild(ta); ta.select()
      document.execCommand('copy')
      cb(); ta.remove()
    } catch (_e) { toast('复制失败', 'i-x') }
  }
  try {
    if (navigator.clipboard && navigator.clipboard.writeText) navigator.clipboard.writeText(txt).then(done, () => fallback(txt, done))
    else fallback(txt, done)
  } catch (e) { fallback(txt, done) }
}
function targetRows(rowsArr, row) {
  const sm = tab._selSet, dm = tab._delSet
  let out = []
  if (row) out = sm.has(row) ? rowsArr.filter(r => sm.has(r) && !dm.has(r)) : [row]
  else out = rowsArr.filter(r => sm.has(r) && !dm.has(r))
  if (!out.length && row) out = [row]
  return out
}
function rowsTextLocal(rArr, mode, withHeader) {
  return TB.rowsText(tab, conn.value, rArr, mode, withHeader)
}
function doCopyAction(rowsArr, row, mode, withHeader) {
  const targets = targetRows(rowsArr, row)
  if (!targets.length) { toast('没有可复制的行', 'i-x'); return }
  const txt = rowsTextLocal(targets, mode, withHeader !== false)
  const labels = { data: (withHeader === false ? '数据（不带标题）' : '数据 + 标题'), header: '标题', insert: 'INSERT 语句', update: 'UPDATE 语句' }
  doCopy(txt, '已复制 ' + targets.length + ' 行（' + (labels[mode] || mode) + ' · 分隔符 ' + delimLabel.value + '）')
}
function openInNewQuery(row, mode) {
  const rowsArr = rowsAll()
  const targets = targetRows(rowsArr, row)
  if (!targets.length) { toast('没有可复制的行', 'i-x'); return }
  const txt = rowsTextLocal(targets, mode, true)
  const info = eng.value
  const kindWord = info === 'mongo' ? ('MongoDB ' + mode + ' 集合命令') : mode.toUpperCase()
  openQueryTab(conn.value, txt)
  toast('已复制 ' + targets.length + ' 行 ' + kindWord + ' 到新建查询窗口')
}
function rowsAll() { return rows.value }

/* ---------- 单元格选择 / 复制粘贴 ---------- */
function copyCells() {
  const rowsArr = rows.value.slice()
  const cm = tab._cellMap instanceof Map ? tab._cellMap : new Map()
  const items = []
  let minR = Infinity, maxR = -1, minC = Infinity, maxC = -1
  rowsArr.forEach((r, ri) => {
    const st = cm.get(r)
    if (!st || !st.size) return
    st.forEach(j => { items.push({ ri, j }); minR = Math.min(minR, ri); maxR = Math.max(maxR, ri); minC = Math.min(minC, j); maxC = Math.max(maxC, j) })
  })
  if (!items.length) return 0
  const d = TB.delimChar(tab)
  const lines = []
  const isRect = items.length === (maxR - minR + 1) * (maxC - minC + 1)
  if (isRect) {
    for (let ri = minR; ri <= maxR; ri++) {
      const r = rowsArr[ri], cells = []
      for (let j = minC; j <= maxC; j++) cells.push(String(isNullVal(r[j]) ? '' : r[j]))
      lines.push(cells.join(d))
    }
  } else {
    const byRow = new Map()
    items.forEach(it => { if (!byRow.has(it.ri)) byRow.set(it.ri, []); byRow.get(it.ri).push(it.j) })
    Array.from(byRow.keys()).sort((a, b) => a - b).forEach(ri => {
      const r = rowsArr[ri]
      const js = byRow.get(ri).sort((a, b) => a - b)
      lines.push(js.map(j => String(isNullVal(r[j]) ? '' : r[j])).join(d))
    })
  }
  doCopy(lines.join('\n'), '已复制 ' + items.length + ' 个单元格（' + (isRect ? ((maxR - minR + 1) + ' 行 × ' + (maxC - minC + 1) + ' 列') : '多个单元格') + ' · 分隔符 ' + delimLabel.value + '）')
  return items.length
}
function cellPaste(text) {
  if (!tab._editUnlocked) { toast('编辑已锁定：请先解锁编辑后再粘贴单元格', 'i-x'); return 0 }
  const rowsArr = rows.value.slice()
  let anchor = tab._cellAnchor
  if (!anchor || rowsArr.indexOf(anchor.r) < 0) {
    let minRi = Infinity, minJ = Infinity
    rowsArr.forEach((r, ri) => { const st = tab._cellMap && tab._cellMap.get(r); if (st) st.forEach(j => { if (ri < minRi) minRi = ri; if (j < minJ) minJ = j }) })
    if (minRi === Infinity) return -1
    anchor = { r: rowsArr[minRi], j: minJ }
  }
  let startRi = rowsArr.indexOf(anchor.r); if (startRi < 0) startRi = 0
  const lines = String(text || '').replace(/\r/g, '').split('\n')
  while (lines.length && lines[lines.length - 1] === '') lines.pop()
  if (!lines.length) { toast('剪贴板为空', 'i-x'); return 0 }
  const d = text.indexOf('\t') >= 0 ? '\t' : (text.indexOf(',') >= 0 ? ',' : (text.indexOf(';') >= 0 ? ';' : TB.delimChar(tab)))
  const em = tab._edits
  let filled = 0
  lines.forEach((line, ri) => {
    const tr = rowsArr[startRi + ri]; if (!tr) return
    const parts = line.split(d)
    parts.forEach((v, ci) => {
      const j = anchor.j + ci; if (j >= cols.value.length) return
      const col = cols.value[j]
      v = v.trim(); if (/^".*"$/.test(v)) v = v.slice(1, -1).replace(/""/g, '"')
      if (isNumCol(col) && v !== '' && !isNaN(Number(v))) v = Number(v)
      if (!em.has(tr)) em.set(tr, tr.slice())
      tr[j] = v; filled++
    })
  })
  tab._cellMap = new Map(); tab._cellAnchor = { r: anchor.r, j: anchor.j }
  lines.forEach((line, ri) => {
    const tr = rowsArr[startRi + ri]; if (!tr) return
    const cnt = Math.min(line.split(d).length, cols.value.length - anchor.j)
    const st2 = new Set(); for (let ci = 0; ci < cnt; ci++) st2.add(anchor.j + ci)
    if (st2.size) tab._cellMap.set(tr, st2)
  })
  toast('已粘贴 ' + filled + ' 个单元格到 第 ' + (startRi + 1) + ' 行 / ' + cols.value[anchor.j].name + ' 起（待提交）')
  return filled
}
function selectedCols() {
  const arr = []
  if (tab._colSels && tab._colSels.size) arr.push(...Array.from(tab._colSels).sort((a, b) => a - b))
  else if (tab._colSel !== undefined && tab._colSel !== null) arr.push(tab._colSel)
  return arr.filter(j => cols.value[j])
}
function copyColumns(colsArr, withHeader) {
  if (!colsArr.length) return
  const rowsArr = rows.value.filter(r => !tab._delSet.has(r))
  let txt
  if (colsArr.length === 1) {
    const j = colsArr[0]
    txt = (withHeader ? (cols.value[j].name + '\n') : '') + rowsArr.map(r => String(isNullVal(r[j]) ? '' : r[j])).join('\n')
  } else {
    const d = TB.delimChar(tab)
    txt = (withHeader ? colsArr.map(j => cols.value[j].name).join(d) + '\n' : '') +
      rowsArr.map(r => colsArr.map(j => String(isNullVal(r[j]) ? '' : r[j])).join(d)).join('\n')
  }
  const label = colsArr.length === 1 ? ('列 ' + cols.value[colsArr[0]].name) : (colsArr.length + ' 列')
  doCopy(txt, '已复制 ' + label + '（' + rowsArr.length + ' 行' + (withHeader ? ' · 带标题' : '') + '）')
}
function copyColumn(j, withHeader) {
  let colsArr = selectedCols()
  if (colsArr.indexOf(j) < 0 || colsArr.length === 0) colsArr = [j]
  copyColumns(colsArr, withHeader)
}
function columnPaste(text) {
  if (!tab._editUnlocked) { toast('编辑已锁定：请先解锁编辑后再粘贴填充列', 'i-x'); return 0 }
  const colsArr = selectedCols(); if (!colsArr.length) return -1
  let rawLines = String(text || '').replace(/\r/g, '').split('\n')
  while (rawLines.length && rawLines[rawLines.length - 1] === '') rawLines.pop()
  if (!rawLines.length) { toast('剪贴板为空', 'i-x'); return 0 }
  const rowsArr = rows.value.slice()
  const em = tab._edits
  let filled = 0, maxFilled = 0
  const single = colsArr.length === 1
  const d = text.indexOf('\t') >= 0 ? '\t' : (text.indexOf(',') >= 0 ? ',' : (text.indexOf(';') >= 0 ? ';' : TB.delimChar(tab)))
  for (let k = 0; k < rawLines.length && k < rowsArr.length; k++) {
    const parts = single ? [rawLines[k]] : rawLines[k].split(d)
    const r = rowsArr[k]
    let any = false
    for (let ci = 0; ci < colsArr.length; ci++) {
      const j = colsArr[ci], col = cols.value[j]
      let v = parts[ci] === undefined ? '' : parts[ci].trim()
      if (/^".*"$/.test(v)) v = v.slice(1, -1).replace(/""/g, '"')
      if (isNumCol(col) && v !== '' && !isNaN(Number(v))) v = Number(v)
      if (!em.has(r)) em.set(r, r.slice())
      r[j] = v; filled++; any = true
    }
    if (any) maxFilled = k + 1
  }
  const names = colsArr.map(j => cols.value[j].name).join(' / ')
  toast('已粘贴 ' + filled + ' 个值到列 ' + names + '（从第 1 行向下按顺序填入，待提交）' +
    (rawLines.length > maxFilled ? ' · 忽略多余 ' + (rawLines.length - maxFilled) + ' 行' : ''))
  return filled
}
function addPastedRows(text) {
  if (!tab._editUnlocked) { toast('编辑已锁定：请先解锁编辑后再粘贴新增行', 'i-x'); return 0 }
  const parsed = TB.parseClipboard(cols.value, text)
  if (!parsed.length) { toast('剪贴板为空或格式无法识别', 'i-x'); return 0 }
  const ai = autoIdx.value
  parsed.forEach(vals => { tab.pending.push({ values: vals, err: false }) })
  toast('已粘贴 ' + parsed.length + ' 行到新增行（待提交' + (ai >= 0 ? '，自增列将自动填入' : '') + '）')
  return parsed.length
}
function pasteTable(text) {
  if (selectedCols().length) return columnPaste(text)
  if (cellCount() > 0) return cellPaste(text)
  return addPastedRows(text)
}

/* ---------- 单元格编辑 ---------- */
function startEditCell(r, ri, j) {
  const c = cols.value[j]
  const raw = r[j]
  editing.value = { ri, j, row: r, col: c, origRaw: isNullVal(raw) ? '\\N' : String(raw), value: isNullVal(raw) ? 'NULL' : String(raw) }
  nextTick(() => {
    const el = gridRef.value && gridRef.value.querySelector('input.cell-editor')
    if (el) { el.focus(); try { el.select() } catch (e) {} }
  })
}
function finishEdit(save) {
  const ed = editing.value
  if (!ed) return
  editing.value = null
  if (!save) return
  const rawTxt = ed.value == null ? '' : String(ed.value)
  const isNul = rawTxt.trim() === '' || rawTxt.trim().toUpperCase() === 'NULL'
  const nv = isNul ? '\\N' : rawTxt
  if (nv === ed.origRaw) return
  const em = tab._edits
  if (!em.has(ed.row)) em.set(ed.row, ed.row.slice())
  ed.row[ed.j] = nv
  toast('已修改单元格（未提交）：' + ed.col.name + ' → ' + (nv === '\\N' ? 'NULL' : nv))
}
function onEditKey(e) {
  e.stopPropagation()
  if (e.key === 'Enter') { e.preventDefault(); finishEdit(true) }
  else if (e.key === 'Escape') { e.preventDefault(); finishEdit(false) }
}

/* ---------- 行 / 列交互 ---------- */
function setFormula(r) {
  formulaVal.value = cols.value.map((c, j) => c.name + '=' + JSON.stringify(isNullVal(r[j]) ? null : r[j])).join('  ')
}
function onRowClick(e, r, ri) {
  const td = e.target.closest ? e.target.closest('td.cell') : null
  const gh = gridRef.value
  if (td) {
    const j = +td.getAttribute('data-j')
    if ((tab._colSel !== undefined && tab._colSel !== null) || (tab._colSels && tab._colSels.size)) {
      tab._colSel = null; tab._colSels = new Set()
    }
    const cm = tab._cellMap instanceof Map ? tab._cellMap : (tab._cellMap = new Map())
    if (e.ctrlKey || e.metaKey) {
      e.preventDefault(); e.stopPropagation()
      tab._selSet.clear()
      const set = cm.get(r) || new Set()
      if (set.has(j)) set.delete(j); else set.add(j)
      if (set.size) cm.set(r, set); else cm.delete(r)
      tab._cellAnchor = { r, j }
      const nc = cellCount()
      toast(nc ? ('已选 ' + nc + ' 个单元格（Ctrl 多选，Ctrl+C 复制，再选位置 Ctrl+V 粘贴）') : '已取消单元格选择')
      return
    }
    if (e.shiftKey && tab._cellAnchor) {
      e.preventDefault(); e.stopPropagation()
      tab._selSet.clear()
      const rowsArr = rows.value
      let ar = rowsArr.indexOf(tab._cellAnchor.r); if (ar < 0) ar = ri
      const ac = tab._cellAnchor.j
      const rlo = Math.min(ar, ri), rhi = Math.max(ar, ri), clo = Math.min(ac, j), chi = Math.max(ac, j)
      const nm = new Map()
      for (let rr = rlo; rr <= rhi; rr++) {
        if (tab._delSet.has(rowsArr[rr])) continue
        const st2 = new Set(); for (let cc = clo; cc <= chi; cc++) st2.add(cc)
        nm.set(rowsArr[rr], st2)
      }
      tab._cellMap = nm
      toast('已连选单元格 ' + (rhi - rlo + 1) + ' 行 × ' + (chi - clo + 1) + ' 列（Shift 连选，Ctrl+C 复制）')
      return
    }
    // 普通单击：选中单元格与所在行（只改状态，不替换 DOM）
    const nm = new Map(); nm.set(r, new Set([j]))
    tab._cellMap = nm
    tab._cellAnchor = { r, j }
    tab._rowAnchor = r
    tab._selSet.clear()
    if (!tab._delSet.has(r)) tab._selSet.add(r)
    cellAll.value = false
    setFormula(r)
    return
  }
  const rowsArr = rows.value
  if (e.shiftKey && tab._rowAnchor && rowsArr.indexOf(tab._rowAnchor) >= 0) {
    e.preventDefault(); e.stopPropagation()
    clearCells()
    const a = rowsArr.indexOf(tab._rowAnchor), b = ri
    const lo = Math.min(a, b), hi = Math.max(a, b)
    tab._selSet.clear()
    for (let k = lo; k <= hi; k++) { if (!tab._delSet.has(rowsArr[k])) tab._selSet.add(rowsArr[k]) }
    toast('已连选 ' + (hi - lo + 1) + ' 行（Shift 连选，可右键复制 / 删除）')
    return
  }
  if (e.ctrlKey || e.metaKey) {
    e.preventDefault(); e.stopPropagation()
    clearCells()
    if (tab._selSet.has(r)) tab._selSet.delete(r); else tab._selSet.add(r)
    tab._rowAnchor = r
    toast(tab._selSet.size ? ('已选 ' + tab._selSet.size + ' 行（Ctrl 多选，可右键复制 / 删除）') : '已取消行选择')
    return
  }
  tab._rowAnchor = r
  clearCells()
  tab._selSet.clear()
  if (!tab._delSet.has(r)) tab._selSet.add(r)
  if ((tab._colSel !== undefined && tab._colSel !== null) || (tab._colSels && tab._colSels.size)) { tab._colSel = null; tab._colSels = new Set() }
  setFormula(r)
  toast('已选中第 ' + (ri + 1) + ' 行（Ctrl/Shift 点击行号可多选，右键复制/删除）')
}
function onCellDblClick(e, r, ri, j) {
  e.preventDefault(); e.stopPropagation()
  const c = cols.value[j]
  if (isBlobCell(c, r[j])) { openBlob(ri, j); return }
  if (!tab._editUnlocked) { toast('编辑已锁定：请点击工具栏「编辑已锁定」图标解锁后再编辑', 'i-x'); return }
  if (tab._delSet.has(r)) { toast('该行已标记删除，请回滚后再编辑', 'i-x'); return }
  startEditCell(r, ri, j)
}
function onHeaderClick(e, cj) {
  if (e.target.closest('.sort-badge')) return
  if (e.ctrlKey || e.metaKey) {
    e.preventDefault(); e.stopPropagation()
    clearCells()
    if (!(tab._colSels instanceof Set)) tab._colSels = new Set()
    if (tab._colSels.has(cj)) tab._colSels.delete(cj); else tab._colSels.add(cj)
    tab._colSel = tab._colSels.size ? cj : null
    tab._colAnchorCol = cj
    toast(tab._colSels.size ? ('已选 ' + tab._colSels.size + ' 列（Ctrl 多选，Ctrl+C 复制）') : '已取消列选择')
  } else if (e.shiftKey && tab._colAnchorCol !== undefined && tab._colAnchorCol !== null) {
    e.preventDefault(); e.stopPropagation()
    clearCells()
    const lo = Math.min(tab._colAnchorCol, cj), hi = Math.max(tab._colAnchorCol, cj)
    const s = new Set(); for (let k = lo; k <= hi; k++) s.add(k)
    tab._colSels = s; tab._colSel = cj
    toast('已连选列 ' + (hi - lo + 1) + ' 个（Shift 连选，Ctrl+C 复制）')
  } else {
    tab._colAnchorCol = cj
  }
}
function onHeaderDblClick(e, cj) {
  if (e.target.closest('.sort-badge')) return
  e.preventDefault(); e.stopPropagation()
  selectColumn(cj)
}
function selectColumn(j) {
  clearCells()
  tab._colSel = j; tab._colSels = new Set([j]); tab._colAnchorCol = j
  try { const sel = window.getSelection ? window.getSelection() : null; if (sel && sel.removeAllRanges) sel.removeAllRanges() } catch (e) {}
  const n = rows.value.filter(r => !tab._delSet.has(r)).length
  toast('已全选列 ' + cols.value[j].name + '（' + n + ' 行，当前查询结果）· Ctrl+C 或右键列头复制；双击另一列后 Ctrl+V 按顺序填充；Ctrl/Shift 点击列头可多选')
}
function selectAllRows() {
  clearCells()
  tab._colSel = null; tab._colSels = new Set()
  const dm = tab._delSet
  let n = 0
  rows.value.forEach(r => { if (!dm.has(r)) { tab._selSet.add(r); n++ } })
  try { const sel = window.getSelection ? window.getSelection() : null; if (sel && sel.removeAllRanges) sel.removeAllRanges() } catch (e) {}
  cellAll.value = true
  toast('已全选当前表 ' + n + ' 行 × ' + cols.value.length + ' 列（仅选中表格，不选中网页文字；右键可复制 / 生成 SQL）')
}
function toggleSelectAll() {
  const rs = rows.value
  const allSel = rs.length > 0 && rs.every(x => tab._selSet.has(x))
  if (allSel) { tab._selSet.clear(); clearCells(); toast('已取消全选') }
  else selectAllRows()
}

/* ---------- 待提交行 ---------- */
function onPendInput(p, j, e) { p.values[j] = e.target.value }
function removePending(pi) { tab.pending.splice(pi, 1) }
function onPendKey(e, pi) {
  if (e.key === 'Escape') { e.preventDefault(); removePending(pi) }
}
function addPendingRow() {
  if (!tab._editUnlocked) { toast('编辑已锁定：请先点击工具栏「编辑已锁定」解锁编辑', 'i-x'); return }
  tab.pending.push({ values: new Array(cols.value.length).fill(''), err: false })
  nextTick(() => {
    const el = gridRef.value && gridRef.value.querySelector('tr.pending:last-of-type .cell-inp')
    if (el) el.focus()
  })
  toast('已新增未提交行：填写后点击「提交更改」生效')
}
function deleteSelected(row) {
  if (!tab._editUnlocked) { toast('编辑已锁定：不允许删除行，请先解锁编辑', 'i-x'); return }
  const rowsArr = rows.value
  let targets = []
  if (row) targets = tab._selSet.has(row) ? rowsArr.filter(r => tab._selSet.has(r)) : [row]
  else targets = rowsArr.filter(r => tab._selSet.has(r))
  targets = targets.filter(r => !tab._delSet.has(r))
  if (!targets.length) { toast('请先勾选要删除的行（或右键行选择删除）', 'i-x'); return }
  targets.forEach(r => tab._delSet.add(r))
  toast('已标记删除 ' + targets.length + ' 行（待提交，点击「提交更改」生效）')
}

/* ---------- 提交 / 回滚（真实 /api/edit/batch） ---------- */
function pendingInsertObject(p) {
  const o = {}
  cols.value.forEach((c, j) => {
    const raw = p.values[j] === undefined ? '' : String(p.values[j])
    if (raw === '' && (TB.autoCol(c, eng.value) || String(c.def || '').trim() !== '')) return
    if (raw === '' || raw.trim().toUpperCase() === 'NULL') { o[c.name] = null; return }
    o[c.name] = raw
  })
  return o
}
async function commitAllNow() {
  if (submitting.value) return
  if (!tab._editUnlocked) { toast('编辑已锁定：请先解锁编辑', 'i-x'); return }
  if (eng.value === 'mongo') { toast('MongoDB 集合编辑在「MongoDB 工作台」模块提供，当前后端 /api/edit/batch 不支持该后端', 'i-x'); return }
  const em = tab._edits, dm = tab._delSet
  const c = conn.value
  const s = schema.value
  const tname = tab.name
  const actions = []
  let nEdit = 0, nDel = 0, nAdd = 0
  em.forEach((orig, row) => {
    cols.value.forEach((col, j) => {
      const cur = row[j]
      const o = orig[j]
      if (String(cur) === String(o)) return
      const kv = TB.keyValues(cols.value, orig)
      const a = { op: 'update_cell', schema: s, table: tname, column: col.name, key_columns: kv.key_columns, key_values: kv.key_values }
      if (isNullVal(cur)) a.is_null = true
      else a.value = String(cur)
      actions.push(a); nEdit++
    })
  })
  dm.forEach(row => {
    const orig = em.get(row) || row
    const kv = TB.keyValues(cols.value, orig)
    actions.push({ op: 'delete_row', schema: s, table: tname, key_columns: kv.key_columns, key_values: kv.key_values })
    nDel++
  })
  const pend = (tab.pending || []).slice()
  const pendStart = actions.length
  const emptyIdx = []
  pend.forEach((p, pi) => {
    p.err = false
    const obj = pendingInsertObject(p)
    if (!Object.keys(obj).length) { p.err = true; emptyIdx.push(pi + 1); return }
    actions.push({ op: 'insert_row', schema: s, table: tname, values: obj })
    nAdd++
  })
  if (emptyIdx.length) { toast('新增行没有任何值：第 ' + emptyIdx.join('、') + ' 行', 'i-x'); return }
  if (!actions.length) { toast('没有待提交的更改', 'i-x'); return }
  submitting.value = true
  try {
    const cid = await ensureOpen(c)
    const j = await api('/api/edit/batch', { method: 'POST', body: { connection_id: cid, actions, preview: false, use_transaction: true } })
    if (!j || j.ok === false) {
      let msg = (j && j.error) || '提交失败'
      const steps = (j && j.steps) || []
      const badIdx = steps.findIndex(x => x && x.ok === false)
      if (badIdx >= 0) {
        const st = steps[badIdx]
        if (badIdx >= pendStart) {
          const pi = badIdx - pendStart
          if (tab.pending[pi]) tab.pending[pi].err = true
        }
        if (st.error) msg = st.error
      }
      toast('提交失败：' + msg, 'i-x')
      return
    }
    tab._edits = new Map(); tab._delSet = new Set(); tab._selSet = new Set()
    tab.pending = []; clearCells()
    await loadTableTab(tab, { page: 1, count: true })
    toast('提交成功：新增 ' + nAdd + ' 行 · 修改 ' + nEdit + ' 行 · 删除 ' + nDel + ' 行')
  } catch (e) {
    toast('提交失败：' + (e.message || e), 'i-x')
  } finally { submitting.value = false }
}
function rollbackAll() {
  const em = tab._edits
  let ne = 0
  em.forEach((orig, row) => { ne++; for (let j = 0; j < orig.length; j++) row[j] = orig[j] })
  const nd = tab._delSet.size, np = (tab.pending || []).length
  tab._edits = new Map(); tab._delSet = new Set(); tab._selSet = new Set(); tab.pending = []
  clearCells()
  toast('已回滚：移除 ' + np + ' 行新增，还原 ' + ne + ' 行修改 / ' + nd + ' 行删除')
}

/* ---------- 锁定 / 解锁 ---------- */
function toggleLock() {
  if (!tab._editUnlocked) {
    tab._editUnlocked = true
    toast('已解锁编辑：可双击单元格修改、新增/删除行、粘贴新增 / 提交回滚')
  } else {
    tab._editUnlocked = false
    toast('已锁定编辑：禁止修改、新增行和删除行')
  }
  clearCells()
}

/* ---------- 排序（真实 ORDER BY 重新查询） ---------- */
function sortRowsLocal(j, dir) {
  const col = cols.value[j]
  const arr = rows.value.slice()
  const numeric = isNumCol(col) || arr.every(r => r[j] === '' || r[j] == null || !isNaN(Number(r[j])))
  arr.sort((a, b) => {
    const va = a[j], vb = b[j]
    const na = (va === '' || va == null || va === '\\N'), nb = (vb === '' || vb == null || vb === '\\N')
    if (na && nb) return 0; if (na) return 1; if (nb) return -1
    const res = numeric ? (Number(va) - Number(vb)) : String(va).localeCompare(String(vb), 'zh-CN')
    return dir === 'ASC' ? res : -res
  })
  tab.rows = arr
  tab.total = arr.length
}
async function sortByColumnDir(j, dir) {
  const col = cols.value[j]; if (!col) return
  if (running.value) { toast('正在执行中，请先停止当前执行', 'i-x'); return }
  tab._sortJ = j; tab._sortDir = dir
  if (eng.value === 'mongo') {
    sortRowsLocal(j, dir)
    toast('已按列 ' + col.name + (dir === 'ASC' ? ' 升序' : ' 降序') + ' 排序（等价 MongoDB：.sort({ ' + col.name + ': ' + (dir === 'ASC' ? 1 : -1) + ' })）')
    return
  }
  resetChanges(false)
  await loadTableTab(tab, { page: 1 })
  if (tab.error) { toast('排序失败：' + tab.error, 'i-x'); return }
  toast('已按列 ' + col.name + (dir === 'ASC' ? ' 升序' : ' 降序') + ' 全表排序（等价 SQL：ORDER BY ' + TB.qi(eng.value, col.name) + ' ' + dir + ' 重新查询）')
}
function sortByColumn(j) {
  const dir = (tab._sortJ === j && tab._sortDir === 'ASC') ? 'DESC' : 'ASC'
  sortByColumnDir(j, dir)
}
async function clearSort() {
  if (tab._sortJ === undefined || tab._sortJ === null) { toast('当前没有排序', 'i-x'); return }
  tab._sortJ = null; tab._sortDir = null
  if (eng.value === 'mongo') {
    toast('已清除排序（去掉 sort，恢复原查询顺序）')
    await loadTableTab(tab)
    return
  }
  await loadTableTab(tab, { page: 1 })
  toast('已清除排序（去掉 ORDER BY，恢复原查询顺序）')
}

/* ---------- 筛选构建器 ---------- */
function newCond() { return { kind: 'cond', enabled: true, conn: 'AND', field: cols.value[0] ? cols.value[0].name : '', op: '=', value: '' } }
function addCond() { tab.filter.items.push(newCond()) }
function addGrp() { tab.filter.items.push({ kind: 'group', enabled: true, conn: 'AND', items: [newCond()] }) }
function removeRoot(i) { tab.filter.items.splice(i, 1) }
function clearFilter() { tab.filter = { items: [] }; toast('筛选条件已清空') }
function onLimitInput(e) { tab.limit = Number(e.target.value) }
async function applyLimit() {
  const lim = Number(tab.limit) || 0
  tab.limit = lim
  if (tab.mode !== 'filter') setMode('filter')
  await runFilter(true)
}
async function runFilter(fromApply) {
  resetChanges(false)
  const res = await runExec('filter', async () => { await loadTableTab(tab, { page: 1, count: true }) })
  if (!res) return
  if (!res.ok) { toast('筛选失败：' + (res.err || '未知错误'), 'i-x'); return }
  const lim = Number(tab.limit)
  const n = totalRows.value
  const limTxt = (lim > 0 ? lim : '不限')
  const at = fmtClock(tab.tbLastRun.at)
  if (fromApply || tab.mode === 'filter') {
    toast('筛选完成：' + n + ' 行（LIMIT ' + limTxt + '） · 用时 ' + fmtElapsed(res.ms) + ' · 最后执行 ' + at)
  } else {
    toast('筛选完成：' + n + ' 行（LIMIT ' + limTxt + '） · 用时 ' + fmtElapsed(res.ms) + ' · 最后执行 ' + at)
  }
}

/* ---------- 模式切换 / SQL 模式 ---------- */
function setMode(m, ann) {
  tab.mode = m
  if (m === 'sql') {
    if (!tab.sql || tab._sqlStale) { tab.sql = TB.generatedSQL(tab, conn.value); tab._sqlStale = false }
    nextTick(() => { updateSelInfo(); const ta = smTaRef.value; if (ta) ta.focus() })
  }
  if (ann) toast(m === 'sql' ? '已切换到 SQL 模式（可编辑 / 选中执行）' : m === 'filter' ? '已切换到筛选构建器' : '已收起筛选/SQL 面板')
}
function toggleMode(m) { setMode(tab.mode === m ? null : m, true) }
function updateSelInfo() {
  if (running.value && runKind.value === 'sql') return
  const ta = smTaRef.value; if (!ta) return
  const n = Math.max(0, (ta.selectionEnd || 0) - (ta.selectionStart || 0))
  smSelLen.value = n
  smSelText.value = n > 0 ? ('已选中 ' + n + ' 字符') : '未选中（将执行全部）'
}
function onSmInput() { tab._sqlStale = false; updateSelInfo() }
function onSmScroll() {
  const ta = smTaRef.value, hl = smHlRef.value
  if (ta && hl) { hl.scrollTop = ta.scrollTop; hl.scrollLeft = ta.scrollLeft }
}
function onSmKey(e) {
  if ((e.ctrlKey || e.metaKey) && e.key === 'Enter') { e.preventDefault(); runSqlMode(); return }
  if (e.key === 'Tab') {
    e.preventDefault()
    const ta = smTaRef.value; if (!ta) return
    const s0 = ta.selectionStart, s1 = ta.selectionEnd
    tab.sql = tab.sql.slice(0, s0) + '  ' + tab.sql.slice(s1)
    nextTick(() => { ta.selectionStart = ta.selectionEnd = s0 + 2 })
  }
}
async function runSqlMode() {
  if (running.value) { toast('正在执行中，请先停止当前执行', 'i-x'); return }
  const ta = smTaRef.value
  const all = String(tab.sql == null ? '' : tab.sql)
  const ss = ta ? ta.selectionStart : 0, se = ta ? ta.selectionEnd : 0
  const sel = (typeof ss === 'number' && se > ss) ? all.slice(ss, se) : ''
  const exec = (sel.trim() ? sel : all).trim()
  if (!exec) { toast('SQL 为空', 'i-x'); return }
  const res = await runExec('sql', async () => { await loadTableTab(tab, { fromSql: true, sql: exec }) })
  if (!res) return
  if (!res.ok) {
    smInfo.value = '执行失败 · 用时 ' + fmtElapsed(res.ms) + (res.err ? ' · ' + res.err : '')
    toast('执行失败：' + (res.err || '未知错误'), 'i-x')
    return
  }
  const n = rows.value.length
  const lim = Number(tab.limit)
  smInfo.value = (sel.trim() ? '已执行选中片段' : '已执行全部') + ' · ' + n + ' 行' + (lim > 0 ? ' · LIMIT ' + lim : '') +
    ' · 用时 ' + fmtElapsed(res.ms) + ' · 最后执行 ' + fmtClock(tab.tbLastRun.at)
  toast((sel.trim() ? '已执行选中片段' : '已执行全部') + ' · ' + n + ' 行 · 用时 ' + fmtElapsed(res.ms))
}
function copySqlPreview() { doCopy(sqlPreview.value, 'SQL 已复制到剪贴板') }
function copySmSql() { doCopy(tab.sql || '', 'SQL 已复制到剪贴板') }

/* ---------- 导出 ---------- */
async function exportCsv() {
  if (exporting.value) return
  if (eng.value === 'mongo') { toast('MongoDB 集合导出请使用「导出」模块', 'i-x'); return }
  exporting.value = true
  try {
    const c = conn.value
    const sql = TB.fullSQL(tab, c)
    const out = await exportResultCsv(c, sql, 'csv')
    if (!out.ok) toast('导出失败：' + out.error, 'i-x')
    else toast('已导出 CSV：' + out.filename + ' · ' + out.sizeText)
  } catch (e) {
    toast('导出失败：' + (e.message || e), 'i-x')
  } finally { exporting.value = false }
}

/* ---------- 显示设置 ---------- */
function toggleDispMenu(e) {
  if (dispMenu.open) { dispMenu.open = false; return }
  const btn = e.currentTarget
  const r = btn.getBoundingClientRect()
  const mw = 252
  dispMenu.left = Math.round(Math.min(Math.max(8, r.right - mw), window.innerWidth - mw - 8))
  dispMenu.top = Math.round(r.bottom + 6)
  dispMenu.open = true
}
function closeDispMenu() { dispMenu.open = false }
function applyDisplayToggle(key) {
  const p = Object.assign({}, disp.value)
  p[key] = !p[key]
  disp.value = p
  TB.saveDisplayPrefs(p)
  const it = TB.DISPLAY_ITEMS.find(x => x.key === key) || { label: key }
  toast((p[key] ? '已开启：' : '已关闭：') + it.label, p[key] ? 'i-eye' : 'i-eye-off')
  nextTick(scheduleFit)
}

/* ---------- 右键菜单：行 / 列 / 待提交行 ---------- */
function closeRowMenu() { rowMenu.open = false }
function closeColMenu() { colMenu.open = false }
function closeMenus() { closeRowMenu(); closeColMenu(); closeDispMenu() }

function openRowMenu(e, row, ri) {
  closeColMenu(); closeDispMenu()
  const rowsArr = rows.value
  const sm = tab._selSet
  const nSel = row && sm.has(row) ? rowsArr.filter(r => sm.has(r)).length : 1
  rowMenu.open = true
  rowMenu.kind = 'row'
  rowMenu.row = row
  rowMenu.pi = -1
  rowMenu.nSel = nSel
  rowMenu.title = nSel > 1 ? ('已选 ' + nSel + ' 行 · 批量操作') : ('行 #' + (rowsArr.indexOf(row) + 1) + ' · ' + tab.name + (ri >= 0 ? '' : ''))
  rowMenu.x = Math.max(6, Math.min(e.clientX, window.innerWidth - 280))
  rowMenu.y = Math.max(6, Math.min(e.clientY, window.innerHeight - 380))
}
function openPendingMenu(e, pi) {
  closeColMenu(); closeDispMenu()
  rowMenu.open = true
  rowMenu.kind = 'pending'
  rowMenu.pi = pi
  rowMenu.title = '未提交新增行'
  rowMenu.x = Math.max(6, Math.min(e.clientX, window.innerWidth - 230))
  rowMenu.y = Math.max(6, Math.min(e.clientY, window.innerHeight - 80))
}
function onRowMenuClick(e) {
  const chip = e.target.closest('[data-delim]')
  if (chip) {
    tab._copyDelim = chip.getAttribute('data-delim')
    try { localStorage.setItem('uvcat.copyDelim', tab._copyDelim) } catch (_e) {}
    toast('复制分隔符已切换为：' + TB.delimLabel(tab))
    return
  }
  const b = e.target.closest('[data-a]')
  if (!b) return
  const a = b.getAttribute('data-a')
  const rowsArr = rows.value
  if (a === 'rm-pend') { tab.pending.splice(rowMenu.pi, 1); closeRowMenu(); return }
  if (a === 'copy-cells') copyCells()
  else if (a === 'copy-default') doCopyAction(rowsArr, rowMenu.row, 'data', true)
  else if (a === 'copy-data') doCopyAction(rowsArr, rowMenu.row, 'data', false)
  else if (a === 'copy-header') doCopyAction(rowsArr, rowMenu.row, 'header', false)
  else if (a === 'copy-insert') doCopyAction(rowsArr, rowMenu.row, 'insert', false)
  else if (a === 'copy-update') doCopyAction(rowsArr, rowMenu.row, 'update', false)
  else if (a === 'new-insert') openInNewQuery(rowMenu.row, 'insert')
  else if (a === 'new-update') openInNewQuery(rowMenu.row, 'update')
  else if (a === 'delete-row') deleteSelected(rowMenu.row)
  closeRowMenu()
}
function openColMenu(e, j) {
  closeRowMenu(); closeDispMenu()
  colMenu.open = true
  colMenu.j = j
  colMenu.x = Math.max(6, Math.min(e.clientX, window.innerWidth - 290))
  colMenu.y = Math.max(6, Math.min(e.clientY, window.innerHeight - 210))
}
function onColMenuClick(e) {
  const b = e.target.closest('[data-a]')
  if (!b) return
  const a = b.getAttribute('data-a')
  const j = colMenu.j
  if (a === 'col-copy') { copyColumn(j, false); closeColMenu(); return }
  if (a === 'col-copy-h') { copyColumn(j, true); closeColMenu(); return }
  if (a === 'col-select') { selectColumn(j); closeColMenu(); return }
  if (a === 'sort-asc') { closeColMenu(); sortByColumnDir(j, 'ASC'); return }
  if (a === 'sort-desc') { closeColMenu(); sortByColumnDir(j, 'DESC'); return }
  if (a === 'sort-clear') { closeColMenu(); clearSort(); return }
  if (a === 'col-paste-tip') { closeColMenu(); toast('已全选该列后 Ctrl+V 可按顺序向下填充（需先解锁编辑）'); return }
  closeColMenu()
}

/* ---------- Blob 查看（真实 /api/cell/blob） ---------- */
function bytesToHex(u8, maxN) {
  const n = Math.min(u8.length, maxN || 256)
  const lines = []
  for (let off = 0; off < n; off += 16) {
    let hex = '', asc = ''
    for (let i = 0; i < 16; i++) {
      if (off + i < n) {
        const b = u8[off + i]
        hex += b.toString(16).padStart(2, '0') + ' '
        asc += (b >= 32 && b < 127) ? String.fromCharCode(b) : '.'
      } else hex += '   '
    }
    lines.push(off.toString(16).padStart(8, '0') + '  ' + hex + ' |' + asc + '|')
  }
  return lines.join('\n')
}
function decodeB64(b64) {
  try {
    const bin = atob(b64 || '')
    const u8 = new Uint8Array(bin.length)
    for (let i = 0; i < bin.length; i++) u8[i] = bin.charCodeAt(i)
    return u8
  } catch (e) { return new Uint8Array(0) }
}
async function openBlob(ri, j) {
  const c = cols.value[j]
  blob.open = true; blob.loading = true; blob.error = ''; blob.col = c; blob.ri = ri; blob.data = null; blob.hex = ''; blob.text = ''; blob.isText = false
  try {
    if (eng.value === 'mongo') throw new Error('MongoDB 集合暂不支持 Blob 查看')
    const c0 = conn.value
    const cid = await ensureOpen(c0)
    const sql = tab.dataSource === 'sql' ? (tab.querySql || '') : TB.blobSQL(tab, c0, c.name)
    const rowIdx = tab.dataSource === 'sql' ? ri : ((Math.max(1, tab.page) - 1) * TB.PAGE_SIZE + ri)
    const j2 = await api('/api/cell/blob', { method: 'POST', body: { connection_id: cid, sql, params: [], row: rowIdx, column: c.name, format: 'json', max_bytes: 8 * 1024 * 1024 } })
    if (!j2 || j2.ok === false) throw new Error((j2 && j2.error) || '读取 Blob 失败')
    blob.data = j2
    if (j2.is_null) { blob.loading = false; return }
    const u8 = decodeB64(j2.base64)
    blob.hex = bytesToHex(u8, 512)
    let printable = u8.length > 0
    for (let i = 0; i < Math.min(u8.length, 4096); i++) {
      const b = u8[i]
      if (b === 0 || (b < 9) || (b > 13 && b < 32)) { printable = false; break }
    }
    if (printable) {
      try { blob.text = new TextDecoder('utf-8', { fatal: false }).decode(u8.slice(0, 4096)); blob.isText = true } catch (e) { blob.isText = false }
    }
  } catch (e) {
    blob.error = e.message || String(e)
  } finally { blob.loading = false }
}
function closeBlob() { blob.open = false }
async function downloadBlob() {
  if (blob.downloading) return
  blob.downloading = true
  try {
    const c0 = conn.value
    const cid = await ensureOpen(c0)
    const sql = tab.dataSource === 'sql' ? (tab.querySql || '') : TB.blobSQL(tab, c0, blob.col.name)
    const rowIdx = tab.dataSource === 'sql' ? blob.ri : ((Math.max(1, tab.page) - 1) * TB.PAGE_SIZE + blob.ri)
    const resp = await rawFetch('/api/cell/blob', { method: 'POST', body: { connection_id: cid, sql, params: [], row: rowIdx, column: blob.col.name, format: 'raw', filename: tab.name + '_' + blob.col.name + '_' + (rowIdx + 1) + '.bin', max_bytes: 16 * 1024 * 1024 } })
    if (!resp.ok) { blob.error = '下载失败（HTTP ' + resp.status + '）'; return }
    const bl = await resp.blob()
    const url = URL.createObjectURL(bl)
    const a = document.createElement('a')
    a.href = url; a.download = tab.name + '_' + blob.col.name + '_' + (rowIdx + 1) + '.bin'
    document.body.appendChild(a); a.click(); a.remove()
    setTimeout(() => URL.revokeObjectURL(url), 4000)
    toast('已下载 Blob：' + tab.name + '.' + blob.col.name + ' · ' + TB.fmtBytes(bl.size))
  } catch (e) {
    blob.error = e.message || String(e)
  } finally { blob.downloading = false }
}

/* ---------- 文档级键鼠监听 ---------- */
function onDocKey(e) {
  const k = String(e.key || '').toLowerCase()
  if (e.key === 'Escape') {
    if (rowMenu.open || colMenu.open || dispMenu.open) { closeMenus(); return }
    if (running.value) { e.preventDefault(); stopExec(); return }
    if (editing.value) { finishEdit(false); return }
    return
  }
  const mod = e.ctrlKey || e.metaKey
  if (!mod) return
  const ae = document.activeElement || {}
  const typing = ae.tagName === 'INPUT' || ae.tagName === 'TEXTAREA' || ae.isContentEditable
  if (k === 'c' && !typing) {
    if (cellCount() > 0) { e.preventDefault(); e.stopPropagation(); copyCells(); return }
    const cs = selectedCols()
    if (cs.length) { e.preventDefault(); e.stopPropagation(); copyColumns(cs, false) }
    return
  }
  if (k === 'a' && !typing) {
    if (!tab.rows) return
    e.preventDefault(); e.stopPropagation(); selectAllRows()
  }
}
function onDocPaste(e) {
  const ae = document.activeElement
  if (ae && (ae.tagName === 'INPUT' || ae.tagName === 'TEXTAREA' || ae.isContentEditable)) return
  if (!gridRef.value) return
  let text = ''
  try { text = (e.clipboardData || window.clipboardData).getData('text/plain') || '' } catch (_e) {}
  if (!text.trim()) return
  e.preventDefault()
  pasteTable(text)
}
function onDocClick(e) {
  if (rowMenu.open && !(e.target.closest && e.target.closest('#rowMenu'))) closeRowMenu()
  if (colMenu.open && !(e.target.closest && e.target.closest('#colMenu'))) closeColMenu()
  if (dispMenu.open && !(e.target.closest && e.target.closest('#dispMenu')) && !(e.target.closest && e.target.closest('#tbDisplay'))) closeDispMenu()
}

/* ---------- 列宽自适应 ---------- */
function scheduleFit() {
  nextTick(() => {
    let t = gridRef.value
    if (t && t.tagName !== 'TABLE') t = t.querySelector('table.grid')
    if (!t && gridScrollRef.value) t = gridScrollRef.value.querySelector('table.grid')
    if (t) { try { fitTable(t) } catch (e) {} }
  })
}
function attachRo(el) {
  if (ro) { ro.disconnect(); ro = null }
  if (el && window.ResizeObserver) {
    ro = new ResizeObserver(() => scheduleFit())
    ro.observe(el)
    scheduleFit()
  }
}

watch(() => [tab.rows, tab.columns.length, tab.page, tab._paged, tab._editUnlocked, disp.value, tab.pending.length], () => { nextTick(scheduleFit) })
watch(gridScrollRef, el => attachRo(el))

onMounted(() => {
  sanitize()
  if (!tab.rows && !tab.loading) loadTableTab(tab)
  document.addEventListener('keydown', onDocKey, true)
  document.addEventListener('paste', onDocPaste, true)
  document.addEventListener('click', onDocClick)
  nextTick(scheduleFit)
})
onBeforeUnmount(() => {
  document.removeEventListener('keydown', onDocKey, true)
  document.removeEventListener('paste', onDocPaste, true)
  document.removeEventListener('click', onDocClick)
  stopTick()
  if (ro) { ro.disconnect(); ro = null }
})
</script>

<template>
  <div class="pane active" role="tabpanel" :data-tab="tab.id">
    <div class="toolbar">
      <button class="btn lockbtn" :class="{ on: tab._editUnlocked }" id="tbEditLock" type="button" :title="lockTitle" @click="toggleLock">
        <svg class="ic"><use :href="tab._editUnlocked ? '#i-edit' : '#i-lock'"/></svg><span>{{ tab._editUnlocked ? '编辑已解锁' : '编辑已锁定' }}</span>
      </button>
      <button class="btn" :class="{ 'locked-disabled': !tab._editUnlocked }" id="tbAdd" :title="tab._editUnlocked ? '' : '编辑已锁定：请先点击工具栏「编辑已锁定」解锁'" @click="addPendingRow">
        <svg class="ic"><use href="#i-plus"/></svg>新增行
      </button>
      <button class="btn" :class="{ 'locked-disabled': !tab._editUnlocked }" id="tbDel" :title="tab._editUnlocked ? '' : '编辑已锁定：请先点击工具栏「编辑已锁定」解锁'" @click="deleteSelected(null)">删除</button>
      <button v-show="pendingSummary.total" class="btn run" id="tbCommit" :disabled="submitting" @click="commitAllNow">
        <svg class="ic"><use href="#i-check"/></svg>提交更改{{ pendingSummary.total ? '（' + pendingSummary.text + '）' : '' }}
      </button>
      <button v-show="pendingSummary.total" class="btn ghost" id="tbRollback" @click="rollbackAll">
        <svg class="ic"><use href="#i-x"/></svg>回滚
      </button>
      <button class="btn ghost" id="tbDisplay" :class="{ open: dispMenu.open }" type="button"
              title="显示设置：列注释 / 列字段类型 / 主键标记 / 排序角标 / 行号列 / 紧凑行高" @click="toggleDispMenu">
        <svg class="ic"><use href="#i-eye"/></svg><span>显示设置</span><svg class="ic disp-chev"><use href="#i-chev"/></svg>
      </button>
      <button class="btn ghost" id="tbDesign" :disabled="tab.kind === 'view' || !conn" title="打开设计表：字段 / 主键 / 索引 / 外键 / DDL 预览" @click="openDesignTab(conn, schema, tab.name)"><svg class="ic"><use href="#i-edit"/></svg>设计表</button>
      <button class="btn ghost" id="tbEr" :disabled="!conn" title="打开当前库 ER 关系图" @click="openErTab(conn, schema)"><svg class="ic"><use href="#i-plan"/></svg>ER 图</button>
      <button class="btn ghost" id="tbRef" @click="refresh()"><svg class="ic"><use href="#i-refresh"/></svg>刷新</button>
      <button class="btn ghost" id="tbExport" @click="exportCsv"><svg class="ic"><use href="#i-down"/></svg>导出</button>
      <span v-if="pendingSummary.total" class="badge y" id="tbPending" style="margin-left:2px">未提交：{{ pendingSummary.text }}</span>
      <div class="mode-switch" role="group" aria-label="筛选模式">
        <button class="btn" :class="{ on: tab.mode === 'filter' }" id="modeFilter" @click="toggleMode('filter')">
          <svg class="ic"><use href="#i-filt"/></svg>筛选 <span class="cnt">({{ enabledCount }})</span>
        </button>
        <button class="btn" :class="{ on: tab.mode === 'sql' }" id="modeSql" @click="toggleMode('sql')">
          <svg class="ic"><use href="#i-edit"/></svg>SQL
        </button>
      </div>
      <button class="btn ghost stop-btn" id="tbStop" title="停止当前执行（Esc）" :disabled="!running" @click="stopExec">■ 停止</button>
      <span class="exec-stat" :class="{ running: running, stopped: !running && tab.tbLastRun && tab.tbLastRun.canceled }" id="tbExecStat" :title="execStatTitle">
        <template v-if="running"><span class="live-dot"></span>执行中 <b id="tbExecT">{{ liveElapsed }}</b></template>
        <template v-else-if="tab.tbLastRun">最后执行 {{ fmtClock(tab.tbLastRun.at) }} · 用时 {{ fmtElapsed(tab.tbLastRun.ms) }}<span v-if="tab.tbLastRun.canceled" class="cancel-tag">已停止</span></template>
      </span>
      <span class="spacer"></span>
      <div class="pager">
        <button class="pg" :disabled="!(tab._paged && tab.page > 1)" @click="goPage(tab.page - 1)"><svg class="ic"><use href="#i-chev"/></svg></button>
        <span><span id="tbPage">第 {{ tab.page }} / {{ pages }} 页</span> · <span id="tbCount">{{ countLabel }}</span></span>
        <button class="pg" :disabled="!(tab._paged && tab.page < pages)" style="transform:rotate(180deg)" @click="goPage(tab.page + 1)"><svg class="ic"><use href="#i-chev"/></svg></button>
      </div>
    </div>

    <!-- 筛选构建器 -->
    <div class="fp" :class="{ collapsed: tab.mode !== 'filter' }" id="fp">
      <div class="fp-head">
        <span class="fp-title"><svg class="ic"><use href="#i-filt"/></svg>筛选条件</span>
        <span class="muted">勾选 = 生效；取消勾选 = 忽略（灰色，不进 SQL）</span>
        <span class="spacer"></span>
        <span class="fp-limit" title="默认返回 1000 行，0 表示不限">
          <span class="dim">行数</span>
          <input id="fpLimit" type="number" min="0" step="100" :value="tab.limit" aria-label="返回行数上限" @input="onLimitInput" />
          <button class="btn ghost" id="fpLimitApply" @click="applyLimit">应用</button>
        </span>
        <button class="btn ghost" id="fpClear" @click="clearFilter">清空</button>
        <button class="btn run" id="fpRun" :class="{ 'is-running': running && runKind === 'filter', 'dimmed-busy': running && runKind === 'sql' }" @click="runFilter(false)">
          <template v-if="running && runKind === 'filter'"><span class="spin"></span>执行中…</template>
          <template v-else><svg class="ic"><use href="#i-play"/></svg>执行筛选</template>
        </button>
      </div>
      <div class="fp-body" id="fpBody">
        <FilterNode v-for="(it, i) in tab.filter.items" :key="i" :node="it" :path="String(i)" :show-conn="i > 0"
                    :cols="cols" :eng="eng" :on-delete="() => removeRoot(i)" />
        <div class="fp-add">
          <button class="btn ghost" id="fpAddCond" @click="addCond"><svg class="ic"><use href="#i-plus"/></svg>添加条件</button>
          <button class="btn ghost" id="fpAddGrp" @click="addGrp"><svg class="ic"><use href="#i-plus"/></svg>添加条件组（括号）</button>
        </div>
      </div>
      <div class="fp-sql">
        <span class="fp-sql-label">SQL</span>
        <code id="fpSQL">{{ sqlPreview }}</code>
        <button class="btn ghost" id="fpCopy" @click="copySqlPreview"><svg class="ic"><use href="#i-copy"/></svg>复制</button>
      </div>
    </div>

    <!-- SQL 编辑模式 -->
    <div class="sqlmode" :class="{ collapsed: tab.mode !== 'sql' }" id="sqlMode">
      <div class="sm-bar">
        <span class="fp-title"><svg class="ic"><use href="#i-edit"/></svg>SQL 编辑</span>
        <span class="muted">可编辑 · 选中一段后 Ctrl+Enter 只执行选中部分</span>
        <span class="spacer"></span>
        <button class="btn ghost" id="smCopy" @click="copySmSql"><svg class="ic"><use href="#i-copy"/></svg>复制</button>
        <button class="btn run" id="smRun" :class="{ 'has-sel': smSelLen > 0, 'is-running': running && runKind === 'sql', 'dimmed-busy': running && runKind === 'filter' }" @click="runSqlMode">
          <template v-if="running && runKind === 'sql'"><span class="spin"></span>执行中…</template>
          <template v-else>
            <svg class="ic"><use href="#i-play"/></svg><template v-if="smSelLen > 0">运行已选择 </template><template v-else>运行 </template><span class="kbd">Ctrl+Enter</span>
          </template>
        </button>
      </div>
      <div class="sm-editor-wrap">
        <pre id="smHL" ref="smHlRef" class="sm-hl" aria-hidden="true" v-html="smHlHtml"></pre>
        <textarea id="smInput" ref="smTaRef" class="sm-input" spellcheck="false" autocomplete="off" aria-label="SQL 编辑器"
                  v-model="tab.sql" @input="onSmInput" @scroll="onSmScroll" @keyup="updateSelInfo" @click="updateSelInfo"
                  @mouseup="updateSelInfo" @keydown="onSmKey"></textarea>
      </div>
      <div class="sm-foot"><span id="smInfo">{{ smInfo }}</span><span class="spacer"></span><span class="dim" id="smSel">{{ smSelText }}</span></div>
    </div>

    <div class="formula-bar">
      <span class="tag">{{ schema }}.{{ tab.name }}</span>
      <span class="tag">列 {{ cols.length }}</span>
      <span class="val" id="formulaVal">{{ formulaVal || '点击单元格选择' }}</span>
    </div>

    <div class="grid-scroll" id="tbGrid" ref="gridScrollRef">
      <div v-if="running" class="tb-exec-loading">
        <b><span class="spin"></span>正在执行{{ runKind === 'sql' ? ' SQL' : '筛选' }}…</b>
        <span>已用时 <b id="tbResElapsed">{{ liveElapsed }}</b> · 点击工具栏「■ 停止」或按 Esc 取消</span>
      </div>
      <div v-else-if="tab.error" class="err-box" style="padding:10px;color:var(--bad)">{{ tab.error }}</div>
      <div v-else-if="tab.loading && !tab.ran" style="padding:14px;color:var(--fg-muted);font-size:12px">加载中…</div>
      <table v-else-if="tab.rows" class="grid editable-grid" :class="{ 'compact-grid': disp.compact }" data-grid="tbl" data-enhanced="1" :data-colkey="colKey" ref="gridRef">
        <thead>
          <tr>
            <th v-if="disp.rowno" style="width:1%" class="rowno corner-all" title="点击 # 全选当前查询结果的全部行（再点一次取消全选）" @click="toggleSelectAll">#</th>
            <th v-for="(c, j) in cols" :key="c.name + ':' + j" :data-j="j"
                :class="[(c.pk && disp.pk) ? 'pl' : '', colSelHas(j) ? 'col-sel' : '', tab._sortJ === j ? 'sorted' : '']"
                :title="colTip(c, j)" @click="onHeaderClick($event, j)" @dblclick="onHeaderDblClick($event, j)"
                @contextmenu.prevent.stop="openColMenu($event, j)">
              {{ c.name }}
              <span v-if="c.pk && disp.pk" class="pk-tag" title="主键 Primary Key">PK</span>
              <span v-if="disp.types" class="tname">{{ c.type }}</span>
              <span v-if="disp.comments && colComment(c)" class="ccmt" :title="colComment(c)">{{ colComment(c) }}</span>
              <span v-if="disp.sort" class="sort-badge" :class="{ on: tab._sortJ === j }" :data-sort="j" title="点击全表排序（相当于改 SQL ORDER BY 重新查询）" @click.stop="sortByColumn(j)">{{ sortArrow(j) }}</span>
            </th>
            <th class="actcol" title="操作列"></th>
          </tr>
        </thead>
        <tbody>
          <tr v-for="(p, pi) in tab.pending" :key="'p' + pi" class="pending" :class="{ err: p.err }" :data-pi="pi" @contextmenu.prevent.stop="openPendingMenu($event, pi)">
            <td v-if="disp.rowno" class="rowno">+</td>
            <td v-for="(c, j) in cols" :key="j" class="pendcell">
              <input class="cell-inp" :data-ci="j" :value="p.values[j] === undefined ? '' : p.values[j]"
                     :placeholder="j === autoIdx ? '自增' : c.name" :disabled="!tab._editUnlocked" :aria-label="c.name"
                     @input="onPendInput(p, j, $event)" @keydown="onPendKey($event, pi)" />
            </td>
            <td class="rowact">
              <span class="badge y" style="font-size:10px;padding:0 5px;margin-right:4px">待提交</span>
              <button class="icon-btn act-del" title="移除未提交行" aria-label="移除未提交行" @click.stop="removePending(pi)"><svg class="ic"><use href="#i-x"/></svg></button>
            </td>
          </tr>
          <tr v-for="(r, ri) in pageRows" :key="'r' + ri" :data-i="ri"
              :class="{ 'row-sel': tab._selSet.has(r), 'row-edited': tab._edits.has(r), 'row-del': tab._delSet.has(r) }"
              @click="onRowClick($event, r, ri)" @contextmenu.prevent.stop="openRowMenu($event, r, ri)">
            <td v-if="disp.rowno" class="rowno">{{ ri + 1 }}</td>
            <td v-for="(c, j) in cols" :key="j" class="cell"
                :class="[cellKind(c, r[j]), tab._editUnlocked ? 'editable' : '', isDirty(r, j) ? 'cell-dirty' : '',
                         colSelHas(j) ? 'col-sel' : '', (cellAll && tab._selSet.has(r)) ? 'cell-sel cell-allsel' : (cellHas(r, j) ? 'cell-sel' : '')]"
                :data-j="j" :title="editing && editing.ri === ri && editing.j === j ? '' : cellTitle(r[j])"
                @dblclick="onCellDblClick($event, r, ri, j)">
              <template v-if="editing && editing.ri === ri && editing.j === j">
                <input class="cell-editor" :aria-label="'编辑 ' + c.name" v-model="editing.value" @keydown="onEditKey" @blur="finishEdit(true)" />
              </template>
              <template v-else-if="isBlobCell(c, r[j])">
                <span class="badge n" title="双击查看 / 下载 Blob" @dblclick.stop="openBlob(ri, j)">BLOB</span>
              </template>
              <template v-else-if="isNullVal(r[j])">NULL</template>
              <template v-else-if="c.name === 'status'"><span class="badge" :class="statusClass(r[j])">{{ r[j] }}</span></template>
              <template v-else>{{ r[j] }}</template>
            </td>
            <td class="rowact"></td>
          </tr>
        </tbody>
      </table>
    </div>

    <!-- 行 / 待提交行 右键菜单 -->
    <div v-if="rowMenu.open" class="row-menu" id="rowMenu" :style="{ left: rowMenu.x + 'px', top: rowMenu.y + 'px' }" @click.stop="onRowMenuClick">
      <div class="rm-hd">{{ rowMenu.title }}</div>
      <template v-if="rowMenu.kind === 'pending'">
        <button class="rm-item rm-del" data-a="rm-pend"><svg class="ic"><use href="#i-x"/></svg><span>移除未提交行</span></button>
      </template>
      <template v-else>
        <button v-if="cellCount()" class="rm-item rm-strong" data-a="copy-cells"><svg class="ic"><use href="#i-copy"/></svg><span>复制所选单元格（{{ cellCount() }} 个）</span><span class="rm-tip">Ctrl+C</span></button>
        <button class="rm-item rm-strong" data-a="copy-default"><svg class="ic"><use href="#i-copy"/></svg><span>复制行（数据 + 标题）</span><span class="rm-tip">默认 · {{ delimLabel }}</span></button>
        <button class="rm-item" data-a="copy-data"><svg class="ic"><use href="#i-copy"/></svg><span>复制数据（不带标题）</span></button>
        <button class="rm-item" data-a="copy-header"><svg class="ic"><use href="#i-copy"/></svg><span>复制标题</span></button>
        <div class="rm-sep"></div>
        <button class="rm-item" data-a="copy-insert"><svg class="ic"><use href="#i-edit"/></svg><span>{{ eng === 'mongo' ? '复制为 insertOne 命令' : '复制为 INSERT 语句' }}</span></button>
        <button class="rm-item" data-a="copy-update"><svg class="ic"><use href="#i-edit"/></svg><span>{{ eng === 'mongo' ? '复制为 updateOne 命令' : '复制为 UPDATE 语句' }}</span></button>
        <button class="rm-item" data-a="new-insert"><svg class="ic"><use href="#i-play"/></svg><span>{{ eng === 'mongo' ? '复制 insertOne 到新建查询窗口' : '复制 INSERT 到新建查询窗口' }}</span></button>
        <button class="rm-item" data-a="new-update"><svg class="ic"><use href="#i-play"/></svg><span>{{ eng === 'mongo' ? '复制 updateOne 到新建查询窗口' : '复制 UPDATE 到新建查询窗口' }}</span></button>
        <div class="rm-sep"></div>
        <div class="rm-lbl">复制分隔符 <span class="muted">（当前 {{ delimLabel }}）</span></div>
        <div class="rm-delims">
          <button class="rm-chip" :class="{ on: copyDelim === 'tab' }" data-delim="tab">Tab</button>
          <button class="rm-chip" :class="{ on: copyDelim === 'comma' }" data-delim="comma">逗号 ,</button>
          <button class="rm-chip" :class="{ on: copyDelim === 'pipe' }" data-delim="pipe">竖线 |</button>
          <button class="rm-chip" :class="{ on: copyDelim === 'semi' }" data-delim="semi">分号 ;</button>
        </div>
        <div class="rm-sep"></div>
        <button class="rm-item rm-del" :class="{ dis: !tab._editUnlocked }" data-a="delete-row">
          <svg class="ic"><use href="#i-tr"/></svg><span>删除行{{ tab._editUnlocked ? '（待提交）' : '（需先解锁编辑）' }}</span>
        </button>
      </template>
    </div>

    <!-- 列右键菜单 -->
    <div v-if="colMenu.open" class="row-menu" id="colMenu" :style="{ left: colMenu.x + 'px', top: colMenu.y + 'px' }" @click.stop="onColMenuClick">
      <div class="rm-hd">列 · {{ cols[colMenu.j] ? cols[colMenu.j].name : '' }} · {{ rows.filter(r => !tab._delSet.has(r)).length }} 行</div>
      <button class="rm-item rm-strong" data-a="col-copy"><svg class="ic"><use href="#i-copy"/></svg><span>复制列（单列文本，每行一个值）</span></button>
      <button class="rm-item" data-a="col-copy-h"><svg class="ic"><use href="#i-copy"/></svg><span>复制列（带标题）</span></button>
      <button class="rm-item" data-a="col-select"><svg class="ic"><use href="#i-check"/></svg><span>全选当前列（双击列头）</span></button>
      <div class="rm-sep"></div>
      <button class="rm-item" :class="{ 'rm-strong': tab._sortJ === colMenu.j && tab._sortDir === 'ASC' }" data-a="sort-asc">
        <svg class="ic"><use href="#i-chev"/></svg><span>按此列升序排序（{{ eng === 'mongo' ? 'sort 1）' : 'ORDER BY ASC）' }}{{ tab._sortJ === colMenu.j && tab._sortDir === 'ASC' ? ' ✓' : '' }}</span>
      </button>
      <button class="rm-item" :class="{ 'rm-strong': tab._sortJ === colMenu.j && tab._sortDir === 'DESC' }" data-a="sort-desc">
        <svg class="ic"><use href="#i-chev"/></svg><span>按此列降序排序（{{ eng === 'mongo' ? 'sort -1）' : 'ORDER BY DESC）' }}{{ tab._sortJ === colMenu.j && tab._sortDir === 'DESC' ? ' ✓' : '' }}</span>
      </button>
      <button class="rm-item" :class="{ dis: tab._sortJ == null }" data-a="sort-clear">
        <svg class="ic"><use href="#i-x"/></svg><span>清除排序（去掉 {{ eng === 'mongo' ? 'sort' : 'ORDER BY' }}）</span>
      </button>
      <div class="rm-sep"></div>
      <button class="rm-item" data-a="col-paste-tip"><svg class="ic"><use href="#i-play"/></svg><span>双击目标列后 Ctrl+V 按顺序填充</span></button>
    </div>

    <!-- 显示设置下拉 -->
    <div v-if="dispMenu.open" class="disp-menu on" id="dispMenu" :style="{ top: dispMenu.top + 'px', left: dispMenu.left + 'px' }" @click.stop>
      <div class="dm-hd">
        <svg class="ic"><use href="#i-eye"/></svg><span>显示设置</span>
        <button class="dm-close" type="button" aria-label="关闭" @click="closeDispMenu"><svg class="ic"><use href="#i-x"/></svg></button>
      </div>
      <label v-for="it in TB.DISPLAY_ITEMS" :key="it.key" class="dm-item">
        <input type="checkbox" :data-dkey="it.key" :checked="!!disp[it.key]" @change="applyDisplayToggle(it.key)" />
        <span class="dm-tx"><b>{{ it.label }}</b><span>{{ it.desc }}</span></span>
      </label>
      <div class="dm-foot">仅影响当前会话的表格列显示，设置会自动记住。</div>
    </div>

    <!-- Blob 查看 -->
    <div v-if="blob.open" class="modal-backdrop" id="blobModal" @click.self="closeBlob">
      <div class="modal" style="width:min(760px,94vw)" role="dialog" aria-modal="true">
        <div class="modal-h">
          <span>Blob 查看 · {{ tab.name }}.{{ blob.col ? blob.col.name : '' }}</span>
          <span class="spacer"></span>
          <button class="icon-btn" aria-label="关闭" @click="closeBlob"><svg class="ic"><use href="#i-x"/></svg></button>
        </div>
        <div class="modal-b" style="max-height:64vh;overflow:auto">
          <div v-if="blob.loading" style="padding:18px;color:var(--fg-muted)">读取中…</div>
          <div v-else-if="blob.error" style="padding:12px;color:var(--bad)">{{ blob.error }}</div>
          <template v-else-if="blob.data">
            <div style="display:flex;gap:14px;flex-wrap:wrap;font-size:12px;color:var(--fg-muted);margin-bottom:8px">
              <span>类型：<b style="color:var(--fg)">{{ blob.col ? blob.col.type : '' }}</b></span>
              <span>行：<b style="color:var(--fg)">#{{ blob.ri + 1 }}</b></span>
              <span>大小：<b style="color:var(--fg)">{{ blob.data.is_null ? 'NULL' : TB.fmtBytes(blob.data.size) + '（' + blob.data.size + ' 字节）' }}</b></span>
            </div>
            <div v-if="blob.data.is_null" class="muted" style="padding:6px 0">该单元格为 NULL。</div>
            <template v-else>
              <div v-if="blob.isText" style="margin-bottom:8px">
                <div class="fp-sql-label" style="margin-bottom:4px">文本预览（最多 4 KB）</div>
                <pre class="sm-hl" style="max-height:180px;overflow:auto;padding:8px;border:1px solid var(--border-soft);border-radius:8px;font:12px var(--font-mono)">{{ blob.text }}</pre>
              </div>
              <div class="fp-sql-label" style="margin-bottom:4px">十六进制预览（前 512 字节）</div>
              <pre class="sm-hl" style="max-height:220px;overflow:auto;padding:8px;border:1px solid var(--border-soft);border-radius:8px;font:11.5px var(--font-mono);white-space:pre">{{ blob.hex }}</pre>
            </template>
          </template>
        </div>
        <div class="modal-f">
          <span class="muted" style="font-size:11.5px">数据来自 /api/cell/blob；不改动数据库内容</span>
          <span class="spacer"></span>
          <button class="btn ghost" @click="closeBlob">关闭</button>
          <button class="btn run" :disabled="blob.downloading || blob.loading || !blob.data || blob.data.is_null" @click="downloadBlob">
            <svg class="ic"><use href="#i-down"/></svg>下载原始文件
          </button>
        </div>
      </div>
    </div>
  </div>
</template>
