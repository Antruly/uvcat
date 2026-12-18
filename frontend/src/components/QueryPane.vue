<script setup>
import { ref, computed, watch, onMounted, onBeforeUnmount, nextTick } from 'vue'
import {
  S, connById, activeConn, runQueryTab, stopQueryTab, openQueryTab, toast
} from '../store'
import { highlightSQL, formatSQL, fetchExplain, exportResultCsv, connOfTab, escHtml } from '../query'
import { fmtElapsed, fmtClock, fmtFull, isNullVal, isNumCol } from '../format'
import { fitTable } from '../gridfit'
import SnippetModal from './SnippetModal.vue'
import ExplainModal from './ExplainModal.vue'

const props = defineProps({ tab: { type: Object, required: true } })
const tab = props.tab

const MAX_DOM_ROWS = 500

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
  const r = tab.result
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
const rows = computed(() => (tab.result && tab.result.rows) || [])
const visibleRows = computed(() => rows.value.slice(0, MAX_DOM_ROWS))
const cols = computed(() => (tab.result && tab.result.columns) || [])
watch(() => tab.result, () => { selRow.value = -1; nextTick(scheduleFit) })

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
  nextTick(() => {
    const t = gridRef.value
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
watch(gridScrollRef, el => attachRo(el))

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

/* ---------- pane-level hotkeys ---------- */
function onPaneKeydown(e) {
  if (e.key === 'Escape' && tab.running && !findOpen.value) { e.preventDefault(); stop(); return }
  if (!(e.ctrlKey || e.metaKey)) return
  const k = String(e.key || '').toLowerCase()
  if (k === 'f') { e.preventDefault(); e.stopPropagation(); openFind(false) }
  else if (k === 'h') { e.preventDefault(); e.stopPropagation(); openFind(true) }
}

/* ---------- lifecycle ---------- */
function onResize() { scheduleFit() }
onMounted(() => {
  window.addEventListener('resize', onResize)
  document.addEventListener('selectionchange', onDocSelectionChange)
  renderHighlight()
  updateCursor(); updateSel()
  setTimeout(() => { const ta = taRef.value; if (ta) ta.focus() }, 0)
  scheduleFit()
})
onBeforeUnmount(() => {
  window.removeEventListener('resize', onResize)
  document.removeEventListener('selectionchange', onDocSelectionChange)
  stopTick()
  if (ro) ro.disconnect()
})
</script>

<template>
  <div class="pane active" role="tabpanel" :data-tab="tab.id" @keydown="onPaneKeydown">
    <div class="editor-wrap">
      <div class="editor-bar">
        <button class="btn run" id="btnRun" :class="{ 'is-running': tab.running, 'has-sel': selLen > 0 && !tab.running }" :disabled="tab.running" @click="run">
          <template v-if="tab.running"><span class="spin"></span>执行中…</template>
          <template v-else-if="selLen > 0"><svg class="ic"><use href="#i-play"/></svg>运行已选择 <span class="kbd">{{ selLen }} 字符</span></template>
          <template v-else><svg class="ic"><use href="#i-play"/></svg>运行 <span class="kbd">Ctrl+Enter</span></template>
        </button>
        <button class="btn ghost stop-btn" id="btnStop" title="停止当前查询（Esc）" :disabled="!tab.running" @click="stop">■ 停止</button>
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

    <div class="results" id="results">
      <!-- running -->
      <template v-if="tab.running">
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

      <!-- error -->
      <template v-else-if="tab.error">
        <div class="res-bar">
          <span class="fail"><svg class="ic"><use href="#i-x"/></svg> 执行失败</span>
          <span>{{ fmtElapsed((tab.lastRun && tab.lastRun.ms) || 0) }}</span>
          <span v-if="tab.lastRun" class="last-run" :title="'最后执行：' + fmtFull(tab.lastRun.at)">最后执行 {{ fmtClock(tab.lastRun.at) }}</span>
          <span class="spacer"></span>
          <button class="btn ghost" id="btnRerunErr" style="height:22px" @click="run"><svg class="ic"><use href="#i-play"/></svg>重新运行</button>
        </div>
        <div class="empty q-error">
          <svg class="ic"><use href="#i-x"/></svg>
          <b>查询执行失败</b>
          <span class="q-err-msg">{{ tab.error }}</span>
          <span>SQL 保留在编辑器中，可修改后重新运行（Ctrl+Enter）</span>
        </div>
      </template>

      <!-- canceled -->
      <template v-else-if="tab.canceled && tab.lastRun">
        <div class="res-bar">
          <span class="fail"><svg class="ic"><use href="#i-x"/></svg> 已停止</span>
          <span>用时 {{ fmtElapsed(tab.lastRun.ms) }}</span>
          <span class="last-run" :title="'最后执行：' + fmtFull(tab.lastRun.at)">最后执行 {{ fmtClock(tab.lastRun.at) }}</span>
          <span class="spacer"></span>
          <button class="btn ghost" id="btnRerun" style="height:22px" @click="run"><svg class="ic"><use href="#i-play"/></svg>重新运行</button>
        </div>
        <div class="empty">
          <svg class="ic"><use href="#i-x"/></svg>
          <b>查询已停止</b>
          <span>SQL 保留在编辑器中，可修改后重新运行（Ctrl+Enter）</span>
        </div>
      </template>

      <!-- waiting -->
      <template v-else-if="!tab.result && !tab.ran">
        <div class="empty">
          <svg class="ic"><use href="#i-play"/></svg>
          <b>等待执行</b>
          <span>Ctrl+Enter 运行当前 SQL</span>
        </div>
      </template>

      <!-- success -->
      <template v-else-if="tab.result">
        <div class="res-bar">
          <span class="ok"><svg class="ic"><use href="#i-check"/></svg> 执行成功</span>
          <span v-if="cols.length">{{ rows.length }} 行</span>
          <span v-else>影响 {{ tab.result.affected_rows }} 行</span>
          <span>{{ fmtElapsed(tab.result.ms || 0) }}</span>
          <span class="last-run" :title="'最后执行：' + fmtFull(tab.result.at)">最后执行 {{ fmtClock(tab.result.at) }}</span>
          <span class="pill">{{ tab.result.truncated ? '已截断' : '未截断' }}</span>
          <span v-if="tab.result.selected" class="pill" style="color:var(--accent);border-color:var(--accent)">选中片段 {{ tab.result.len }} 字符</span>
          <span v-if="tab.result.multi > 1" class="pill">{{ tab.result.multi }} 条语句</span>
          <span v-if="rows.length > MAX_DOM_ROWS" class="pill">仅渲染前 {{ MAX_DOM_ROWS }} 行</span>
          <span class="spacer"></span>
          <button class="btn ghost" id="btnExportRes" style="height:22px" :disabled="exporting" @click="exportCsv"><svg class="ic"><use href="#i-down"/></svg>导出</button>
        </div>
        <div v-if="!cols.length" class="empty">
          <svg class="ic"><use href="#i-check"/></svg>
          <b>执行成功</b>
          <span>影响 {{ tab.result.affected_rows }} 行 · 用时 {{ fmtElapsed(tab.result.ms || 0) }}</span>
        </div>
        <div v-else class="grid-scroll" ref="gridScrollRef">
          <table class="grid" data-grid="res" ref="gridRef">
            <thead>
              <tr>
                <th style="width:1%" class="rowno">#</th>
                <th v-for="(c, ci) in cols" :key="ci" :class="{ pl: c.pk }">{{ c.name }}<span class="tname">{{ c.type_name || c.type }}</span></th>
              </tr>
            </thead>
            <tbody>
              <tr v-for="(row, ri) in visibleRows" :key="ri" :data-i="ri" :class="{ sel: selRow === ri }" @click="selRow = ri">
                <td class="rowno">{{ ri + 1 }}</td>
                <td v-for="(v, ci) in row" :key="ci" :class="cellClass(cols[ci], v)" :title="cellTitle(v)">
                  <span v-if="isBadgeCell(cols[ci], v)" class="badge" :class="badgeClass(v)">{{ v }}</span>
                  <template v-else>{{ cellText(v) }}</template>
                </td>
              </tr>
            </tbody>
          </table>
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
