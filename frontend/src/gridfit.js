/* Grid column auto-fit + drag resize (ported from the reference HTML). */
import { toast } from './store'

const COL_MIN = 64
const COL_MAX_PC = 240
const COL_MAX_MOB = 180

function isMob() { return !!(window.matchMedia && window.matchMedia('(max-width: 820px)').matches) }

function textUnits(s) {
  s = String(s == null ? '' : s)
  let n = 0
  for (let i = 0; i < s.length; i++) n += (s.charCodeAt(i) > 0x2e7f) ? 2 : 1
  return n
}

let COLWIDTHS = {}
try {
  const cw = JSON.parse(localStorage.getItem('uvcat.colWidths') || '{}')
  if (cw && typeof cw === 'object') COLWIDTHS = cw
} catch (e) {}

function saveColWidths() { try { localStorage.setItem('uvcat.colWidths', JSON.stringify(COLWIDTHS)) } catch (e) {} }

function thColLabel(th) {
  if (th.classList.contains('rowno')) return '#'
  if (th.classList.contains('actcol')) return 'act'
  // 直接拼接 th 内可见文本，避免每次自适应都 clone 整个表头节点。
  let out = ''
  for (let i = 0; i < th.childNodes.length; i++) {
    const n = th.childNodes[i]
    if (n.nodeType === 3) { out += n.nodeValue || ''; continue }
    if (n.nodeType !== 1) continue
    const cl = n.classList
    if (cl && (cl.contains('tname') || cl.contains('sort-badge') || cl.contains('ccmt') || cl.contains('pk-tag') || cl.contains('col-resizer'))) continue
    out += n.textContent || ''
  }
  return out.trim() || 'col'
}

function colKeysOf(ths) {
  const seen = {}, out = []
  ths.forEach(th => {
    const base = thColLabel(th); let k = base, n = 1
    while (seen[k]) { n++; k = base + '#' + n }
    seen[k] = 1; out.push(k)
  })
  return out
}

function gridStoreKey(table, ths) {
  if (table.getAttribute && table.getAttribute('data-colkey')) return table.getAttribute('data-colkey')
  const labels = colKeysOf(ths).join('|')
  if (table.closest && table.closest('#tbGrid')) return 'tbl:auto:' + labels
  return 'res:' + labels
}

export function applyColResizers(table, ths) {
  ths.forEach((th, i) => {
    if (th.classList.contains('rowno') || th.classList.contains('actcol')) return
    for (let c = 0; c < th.children.length; c++) {
      if (th.children[c].classList && th.children[c].classList.contains('col-resizer')) return
    }
    const h = document.createElement('span')
    h.className = 'col-resizer'
    h.setAttribute('role', 'separator')
    h.setAttribute('aria-orientation', 'vertical')
    h.title = '拖动调整列宽；双击恢复自动列宽'
    h.addEventListener('pointerdown', e => startColResize(e, table, th, i))
    h.addEventListener('dblclick', e => { e.preventDefault(); e.stopPropagation(); resetColWidth(table, ths, th, i) })
    h.addEventListener('click', e => e.stopPropagation())
    th.appendChild(h)
  })
}

function startColResize(e, table, th, idx) {
  if (e.button !== undefined && e.button !== 0) return
  e.preventDefault(); e.stopPropagation()
  const ths = Array.prototype.slice.call(table.tHead.rows[0].cells)
  const sc = table.closest('.grid-scroll'); if (!sc) return
  let cg = table.querySelector('colgroup.fit-cg')
  if (!cg) { try { fitTable(table) } catch (err) {} cg = table.querySelector('colgroup.fit-cg') }
  if (!cg) return
  const cols = Array.prototype.slice.call(cg.children)
  const labels = colKeysOf(ths), storeKey = gridStoreKey(table, ths)
  const startX = e.clientX, startW = Math.round(th.getBoundingClientRect().width)
  const widths = ths.map((t, i) => {
    const ch = cols[i]
    const w = ch && parseFloat(ch.style.width) ? parseFloat(ch.style.width) : Math.round(t.getBoundingClientRect().width)
    return Math.max(20, Math.round(w))
  })
  let moved = false
  let raf = 0
  let pendingX = 0
  let pendingDX = 0
  let lastX = e.clientX
  // 拖动时仅更新当前列与表格总宽，按帧合并；其它列样式保持不动。
  const otherSum = widths.reduce((a, w, i) => a + (i === idx ? 0 : w), 0)
  const curCol = cols[idx]
  function applyDrag() {
    const dx = pendingDX
    const nw = Math.max(40, Math.min(900, Math.round(startW + dx)))
    widths[idx] = nw
    if (curCol) curCol.style.width = nw + 'px'
    const sum = otherSum + nw
    table.style.tableLayout = 'fixed'
    table.style.width = sum + 'px'
    table.style.minWidth = sum + 'px'
    table.dataset.fitKey = ''
  }
  function onMove(ev) {
    if (ev.cancelable) ev.preventDefault()
    const x = (ev.touches && ev.touches[0]) ? ev.touches[0].clientX : ev.clientX
    lastX = x
    pendingDX = x - startX
    if (Math.abs(pendingDX) > 0) moved = true
    if (raf) return
    raf = requestAnimationFrame(() => {
      raf = 0
      applyDrag()
      if (moved) {
        if (!COLWIDTHS[storeKey]) COLWIDTHS[storeKey] = {}
        COLWIDTHS[storeKey][labels[idx]] = widths[idx]
      }
    })
  }
  function onUp() {
    if (raf) { cancelAnimationFrame(raf); raf = 0; pendingDX = lastX - startX; applyDrag() }
    document.removeEventListener('pointermove', onMove)
    document.removeEventListener('pointerup', onUp)
    document.removeEventListener('pointercancel', onUp)
    document.body.classList.remove('col-resizing')
    th.classList.remove('resizing')
    if (moved) {
      if (!COLWIDTHS[storeKey]) COLWIDTHS[storeKey] = {}
      COLWIDTHS[storeKey][labels[idx]] = widths[idx]
      saveColWidths()
      try { fitTable(table) } catch (err) {}
    }
  }
  document.body.classList.add('col-resizing')
  th.classList.add('resizing')
  document.addEventListener('pointermove', onMove)
  document.addEventListener('pointerup', onUp)
  document.addEventListener('pointercancel', onUp)
}

function resetColWidth(table, ths, th, idx) {
  const labels = colKeysOf(ths), storeKey = gridStoreKey(table, ths)
  if (COLWIDTHS[storeKey]) {
    delete COLWIDTHS[storeKey][labels[idx]]
    if (!Object.keys(COLWIDTHS[storeKey]).length) delete COLWIDTHS[storeKey]
    saveColWidths()
  }
  table.dataset.fitKey = ''
  try { fitTable(table) } catch (e) {}
  try { toast('已恢复此列自动宽度', 'i-refresh') } catch (e) {}
}

export function fitTable(table) {
  if (!table || !table.classList.contains('grid')) return
  if (!table.tHead || !table.tHead.rows[0]) return
  const sc = table.closest('.grid-scroll'); if (!sc) return
  const ths = table.tHead && table.tHead.rows[0] ? Array.prototype.slice.call(table.tHead.rows[0].cells) : []
  if (!ths.length) return
  applyColResizers(table, ths)
  const labels = colKeysOf(ths)
  const storeKey = gridStoreKey(table, ths)
  const saved = COLWIDTHS[storeKey] || {}
  const body = table.tBodies[0]; if (!body) return
  const rows = Array.prototype.slice.call(body.rows).slice(0, 60)
  const maxW = isMob() ? COL_MAX_MOB : COL_MAX_PC
  let widths = ths.map((th, i) => {
    if (i === 0 && th.classList.contains('rowno')) return isMob() ? 42 : 38
    if (th.classList.contains('actcol')) return 52
    const name = thColLabel(th)
    let units = textUnits(name) + 3
    for (let r = 0; r < rows.length; r++) {
      const td = rows[r].cells[i]; if (!td) continue
      const txt = (td.textContent || '').trim(); if (!txt) continue
      units = Math.max(units, textUnits(txt) + 1)
    }
    const px = Math.round(units * 6.7 + 24)
    return Math.max(COL_MIN, Math.min(maxW, px))
  })
  widths = widths.map((w, i) => {
    const th = ths[i]
    if (th.classList.contains('rowno') || th.classList.contains('actcol')) return w
    const mw = saved[labels[i]]
    if (typeof mw === 'number' && isFinite(mw) && mw > 0) return Math.max(40, Math.min(900, Math.round(mw)))
    return w
  })
  const dataStart = ths[0].classList.contains('rowno') ? 1 : 0
  const avail = sc.clientWidth || 0
  let total = widths.reduce((a, b) => a + b, 0)
  if (avail > 0 && total < avail) {
    const extra = avail - total
    const room = widths.map((w, i) => {
      if (i < dataStart) return 0
      if (ths[i].classList.contains('actcol')) return 0
      if (typeof saved[labels[i]] === 'number') return 0
      return Math.max(0, maxW - w)
    })
    const totalRoom = room.reduce((a, b) => a + b, 0)
    if (totalRoom > 0.5) {
      const add = Math.min(extra, totalRoom)
      widths = widths.map((w, i) => w + add * room[i] / totalRoom)
    }
  }
  widths = widths.map(w => Math.max(1, Math.round(w)))
  let wsum = widths.reduce((a, b) => a + b, 0)
  if (avail > 0 && wsum > avail && wsum - avail <= 2) {
    let guard = 0
    while (wsum > avail && guard++ < 20) {
      let best = -1, bw = -1
      for (let bi = dataStart; bi < widths.length; bi++) {
        if (!ths[bi] || ths[bi].classList.contains('actcol')) continue
        if (typeof saved[labels[bi]] === 'number') continue
        if (widths[bi] > COL_MIN && widths[bi] > bw) { bw = widths[bi]; best = bi }
      }
      if (best < 0) break
      widths[best]--; wsum--
    }
  }
  const key = widths.join(',') + '|' + table.rows.length + '|' + avail + '|' + JSON.stringify(saved)
  if (table.dataset.fitKey === key) return
  table.dataset.fitKey = key
  table.style.tableLayout = 'fixed'
  table.style.width = wsum + 'px'
  table.style.minWidth = wsum + 'px'
  let cg = table.querySelector('colgroup.fit-cg')
  if (!cg) {
    cg = document.createElement('colgroup'); cg.className = 'fit-cg'
    table.insertBefore(cg, table.firstChild)
  }
  cg.innerHTML = widths.map(w => '<col style="width:' + w + 'px">').join('')
}

export function fitAll(root) {
  const scope = root || document
  scope.querySelectorAll('#results table.grid, #tbGrid table.grid, .pane table.grid[data-grid="res"], .pane table.grid[data-grid="tbl"]').forEach(fitTable)
}
