<script setup>
import { computed, nextTick, onBeforeUnmount, onMounted, ref } from 'vue'
import { S, connById, activeConn, ensureOpen, openDesignTab, openTableTab, toast } from '../store'
import { api, enc } from '../api'
import { DESIGN_ENGINE_NAMES, normDesignEngine } from '../design'

const props = defineProps({ tab: Object })
const emit = defineEmits(['close'])
const tab = props.tab
const canvasRef = ref(null)
const loading = ref(true)
const loadError = ref('')
const schemaInfo = ref('')
const nodes = ref([])
const edges = ref([])
const selected = ref('')
const showEdges = ref(true)
const scale = ref(1)
const dragging = ref(false)

const ENT_W = 230
const MAX_SHOW_COLS = 8
const conn = computed(() => connById(tab.connId) || activeConn())
const engine = computed(() => normDesignEngine(tab.engine || (conn.value && conn.value.db)))
const engName = computed(() => DESIGN_ENGINE_NAMES[engine.value] || engine.value)
const schema = computed(() => tab.dbName || schemaInfo.value || (S.treeCurDb && S.treeCurDb.connId === tab.connId ? S.treeCurDb.name : '') || (conn.value && conn.value.dbname) || '')

function heightFor(n) {
  const total = (n.columns || []).length
  const shown = Math.min(total, MAX_SHOW_COLS)
  return 32 + 8 + shown * 21 + (total > MAX_SHOW_COLS ? 21 : 0)
}
const positioned = computed(() => nodes.value)
const innerW = computed(() => {
  let w = 1000
  nodes.value.forEach(n => { w = Math.max(w, (n.x || 0) + ENT_W + 40) })
  return w
})
const innerH = computed(() => {
  let h = 540
  nodes.value.forEach(n => { h = Math.max(h, (n.y || 0) + heightFor(n) + 40) })
  return h
})
const nodeByName = computed(() => {
  const m = {}
  nodes.value.forEach(n => { m[n.table] = n })
  return m
})
const selectedNode = computed(() => nodeByName.value[selected.value] || null)
const lines = computed(() => {
  if (!showEdges.value) return []
  const out = []
  const pos = nodeByName.value
  edges.value.forEach((ed, i) => {
    const a = pos[ed.from], b = pos[ed.to]
    if (!a || !b) return
    const aw = ENT_W, ah = heightFor(a), bw = ENT_W, bh = heightFor(b)
    let x1, y1, x2, y2
    if (a.x + aw <= b.x) {
      x1 = a.x + aw; y1 = a.y + ah / 2; x2 = b.x; y2 = b.y + bh / 2
    } else if (b.x + bw <= a.x) {
      x1 = a.x; y1 = a.y + ah / 2; x2 = b.x + bw; y2 = b.y + bh / 2
    } else if (a.y + ah <= b.y) {
      x1 = a.x + aw / 2; y1 = a.y + ah; x2 = b.x + bw / 2; y2 = b.y
    } else if (b.y + bh <= a.y) {
      x1 = a.x + aw / 2; y1 = a.y; x2 = b.x + bw / 2; y2 = b.y + bh
    } else {
      x1 = a.x + aw; y1 = a.y + ah / 2; x2 = b.x; y2 = b.y + bh / 2
    }
    let d
    if (Math.abs(y2 - y1) < 6) {
      const dx = Math.max(50, Math.abs(x2 - x1) * 0.45) * (x2 >= x1 ? 1 : -1)
      d = 'M ' + x1 + ' ' + y1 + ' C ' + (x1 + dx) + ' ' + y1 + ', ' + (x2 - dx) + ' ' + y2 + ', ' + x2 + ' ' + y2
    } else {
      const dy = Math.max(40, Math.abs(y2 - y1) * 0.45) * (y2 >= y1 ? 1 : -1)
      d = 'M ' + x1 + ' ' + y1 + ' C ' + x1 + ' ' + (y1 + dy) + ', ' + x2 + ' ' + (y2 - dy) + ', ' + x2 + ' ' + y2
    }
    out.push({
      id: 'er-edge-' + i, d, x1, y1, x2, y2,
      lx: (x1 + x2) / 2, ly: (y1 + y2) / 2 - 6,
      label: ed.column + ' → ' + ed.ref_column,
      title: (ed.name || 'FK') + ': ' + ed.from + '.' + ed.column + ' → ' + ed.to + '.' + ed.ref_column + (ed.on_delete ? ' ON DELETE ' + ed.on_delete : '') + (ed.on_update ? ' ON UPDATE ' + ed.on_update : ''),
      edge: ed
    })
  })
  return out
})

function applyLayout() {
  const arr = nodes.value
  const n = arr.length
  if (!n) return
  const cols = n <= 1 ? 1 : (n <= 2 ? 2 : 3)
  const x0 = 20, y0 = 24, colW = 360, rowGap = 34
  const heights = arr.map(n2 => heightFor(n2))
  let rowY = y0
  for (let r = 0; r * cols < n; r++) {
    let rowH = 0
    for (let c = 0; c < cols; c++) {
      const i = r * cols + c
      if (i >= n) break
      arr[i].x = x0 + c * colW
      arr[i].y = rowY
      rowH = Math.max(rowH, heights[i])
    }
    rowY += rowH + rowGap
  }
}

async function fetchColumnsFor(cid, sc, table) {
  try {
    const j = await api('/api/meta/columns?' + enc({ connection_id: cid, schema: sc, table }))
    if (j && j.ok !== false && Array.isArray(j.columns)) {
      return j.columns.map(c => ({
        name: c.name, type: c.column_type || c.data_type || '',
        pk: c.key === 'PRI' || c.key === 'PK' || c.key === 'pkey' || c.key === 'PRIMARY'
      }))
    }
  } catch (e) { /* 元数据失败时回退关系接口返回的列名 */ }
  return null
}

async function loadRelations() {
  loading.value = true; loadError.value = ''; selected.value = ''
  try {
    const c0 = conn.value
    if (!c0) throw new Error('连接不存在，请先打开一个数据库连接')
    const cid = await ensureOpen(c0)
    const sc = schema.value
    const j = await api('/api/meta/relations?' + enc({ connection_id: cid, schema: sc }))
    if (!j || j.ok === false) {
      const code = j && j.code ? '[' + j.code + '] ' : ''
      throw new Error(code + ((j && (j.error || j.message)) || '读取表关系失败'))
    }
    schemaInfo.value = j.schema || sc
    const rawNodes = Array.isArray(j.nodes) ? j.nodes : []
    const rawEdges = Array.isArray(j.edges) ? j.edges : []
    const fkMap = {}
    rawEdges.forEach(ed => { (fkMap[ed.from] = fkMap[ed.from] || new Set()).add(ed.column) })
    // 为真实表拉取列类型 / 主键信息（限量并发；超大 schema 回退关系接口的列名）
    const metaList = new Array(rawNodes.length).fill(null)
    if (rawNodes.length && rawNodes.length <= 100) {
      let idx = 0
      const worker = async () => {
        while (idx < rawNodes.length) {
          const i = idx++
          metaList[i] = await fetchColumnsFor(cid, sc, rawNodes[i].table)
        }
      }
      await Promise.all(Array.from({ length: Math.min(6, rawNodes.length) }, worker))
    }
    nodes.value = rawNodes.map((n, i) => {
      const meta = metaList[i]
      let cols
      if (meta && meta.length) cols = meta
      else cols = (n.columns || []).map(name => ({ name, type: '', pk: false }))
      const fks = fkMap[n.table] || new Set()
      cols = cols.map(c => Object.assign({}, c, { fk: fks.has(c.name) }))
      return { table: n.table, rows: n.rows, columns: cols, x: 0, y: 0 }
    })
    edges.value = rawEdges
    applyLayout()
    await nextTick()
    fit()
  } catch (e) {
    loadError.value = e.message || String(e)
    nodes.value = []; edges.value = []
  } finally {
    loading.value = false
  }
}

function autoLayout() {
  applyLayout()
  nextTick(fit)
  toast('已自动布局关系图（' + nodes.value.length + ' 张表 · ' + edges.value.length + ' 条外键）', 'i-refresh')
}
function clampScale(s) { return Math.max(0.3, Math.min(2.5, Math.round(s * 100) / 100)) }
function setScale(s) { scale.value = clampScale(s) }
function zoomBy(d) { setScale(scale.value + d) }
function fit() {
  const el = canvasRef.value
  if (!el) return
  const cw = el.clientWidth || 1000, ch = el.clientHeight || 540
  const s = Math.min((cw - 30) / innerW.value, (ch - 30) / innerH.value, 1)
  scale.value = clampScale(Math.max(0.3, s))
  el.scrollLeft = 0; el.scrollTop = 0
}
function onWheel(e) {
  if (loading.value) return
  const factor = e.deltaY < 0 ? 1.1 : 0.9
  const old = scale.value
  const ns = clampScale(old * factor)
  if (ns === old) return
  const el = canvasRef.value
  if (el) {
    const rect = el.getBoundingClientRect()
    const cx = e.clientX - rect.left + el.scrollLeft
    const cy = e.clientY - rect.top + el.scrollTop
    const ratio = ns / old
    scale.value = ns
    nextTick(() => {
      el.scrollLeft = cx * ratio - (e.clientX - rect.left)
      el.scrollTop = cy * ratio - (e.clientY - rect.top)
    })
  } else scale.value = ns
}

/* ---------- 拖动画布 / 拖拽表节点 ---------- */
let dragCtx = null
function onCanvasDown(e) {
  if (e.button !== undefined && e.button !== 0) return
  if (e.target.closest && e.target.closest('.ent')) return
  const el = canvasRef.value
  if (!el) return
  dragCtx = { kind: 'pan', sx: e.clientX, sy: e.clientY, sl: el.scrollLeft, st: el.scrollTop, moved: false }
  addDragListeners()
}
function onNodeDown(node, e) {
  if (e.button !== undefined && e.button !== 0) return
  e.stopPropagation()
  selected.value = node.table
  dragCtx = { kind: 'node', node, sx: e.clientX, sy: e.clientY, ox: node.x, oy: node.y, moved: false }
  addDragListeners()
}
function addDragListeners() {
  window.addEventListener('pointermove', onDragMove)
  window.addEventListener('pointerup', onDragUp)
  window.addEventListener('pointercancel', onDragUp)
  dragging.value = true
}
function removeDragListeners() {
  window.removeEventListener('pointermove', onDragMove)
  window.removeEventListener('pointerup', onDragUp)
  window.removeEventListener('pointercancel', onDragUp)
  dragging.value = false
}
function onDragMove(e) {
  if (!dragCtx) return
  const dx = e.clientX - dragCtx.sx, dy = e.clientY - dragCtx.sy
  if (Math.abs(dx) > 3 || Math.abs(dy) > 3) dragCtx.moved = true
  if (dragCtx.kind === 'pan') {
    const el = canvasRef.value
    if (el) { el.scrollLeft = dragCtx.sl - dx; el.scrollTop = dragCtx.st - dy }
  } else if (dragCtx.kind === 'node') {
    if (!dragCtx.moved) return
    const n = dragCtx.node
    n.x = Math.max(0, Math.round(dragCtx.ox + dx / scale.value))
    n.y = Math.max(0, Math.round(dragCtx.oy + dy / scale.value))
  }
}
function onDragUp() {
  if (dragCtx && dragCtx.kind === 'node' && !dragCtx.moved && dragCtx.node) selected.value = dragCtx.node.table
  dragCtx = null
  removeDragListeners()
}

function openTable(node) {
  openTableTab(conn.value, schema.value, node.table, 'table')
}
function openDesign(node) {
  openDesignTab(conn.value, schema.value, node.table)
}
function onTableClick(name) { selected.value = name }

onMounted(loadRelations)
onBeforeUnmount(() => { dragCtx = null; removeDragListeners() })
</script>

<template>
  <div class="pane active" role="tabpanel" :data-tab="tab.id">
    <div class="toolbar er-toolbar">
      <svg class="ic" style="color:var(--accent)"><use href="#i-plan"/></svg>
      <span style="color:var(--fg-muted);font-size:12px">关系图 · {{ nodes.length }} 张表 · {{ edges.length }} 条外键<template v-if="schema"> · {{ schema }}</template> · {{ engName }}</span>
      <span class="spacer"></span>
      <label class="sw er-toggle"><input type="checkbox" id="erShowEdges" v-model="showEdges"><span>显示关系</span></label>
      <button class="btn ghost" id="erZoomOut" title="缩小" @click="zoomBy(-0.1)">−</button>
      <span class="mono er-zoom" id="erZoomLabel">{{ Math.round(scale * 100) }}%</span>
      <button class="btn ghost" id="erZoomIn" title="放大" @click="zoomBy(0.1)">＋</button>
      <button class="btn ghost" id="erFit" title="适应画布" @click="fit">适应</button>
      <button class="btn ghost" id="erRefresh" title="重新读取关系" @click="loadRelations"><svg class="ic"><use href="#i-refresh"/></svg>刷新</button>
      <button class="btn ghost" id="erAuto" @click="autoLayout">自动布局</button>
    </div>

    <div v-if="selectedNode" class="er-selbar" id="erSelBar">
      <span class="mono"><b>{{ selectedNode.table }}</b></span>
      <span class="muted">{{ selectedNode.columns.length }} 列 · {{ selectedNode.rows }} 行</span>
      <span class="muted">主键：{{ selectedNode.columns.filter(c => c.pk).map(c => c.name).join(', ') || '无' }}</span>
      <span class="spacer"></span>
      <button class="btn ghost" @click="openTable(selectedNode)"><svg class="ic"><use href="#i-tb"/></svg>打开表</button>
      <button class="btn ghost" @click="openDesign(selectedNode)"><svg class="ic"><use href="#i-edit"/></svg>设计表</button>
    </div>

    <div class="er-canvas" ref="canvasRef" :class="{ grabbing: dragging }" @pointerdown="onCanvasDown" @wheel.prevent="onWheel">
      <div v-if="loading" class="er-state"><span class="spin"></span> 正在读取表关系…</div>
      <div v-else-if="loadError" class="er-state er-error" id="erError">
        <svg class="ic"><use href="#i-x"/></svg>
        <div>
          <div style="font-weight:600;margin-bottom:4px">读取关系图失败</div>
          <div class="mono" style="white-space:pre-wrap">{{ loadError }}</div>
          <button class="btn ghost" style="margin-top:8px" @click="loadRelations"><svg class="ic"><use href="#i-refresh"/></svg>重试</button>
        </div>
      </div>
      <div v-else-if="!nodes.length" class="er-state" id="erEmpty">
        <svg class="ic"><use href="#i-plan"/></svg>
        <div>当前库 / Schema 没有可展示的基表</div>
        <div class="muted" style="font-size:11.5px">数据库：{{ schema || '—' }} · 后端 /api/meta/relations 返回空节点</div>
      </div>
      <div v-else class="er-sizer" :style="{ width: (innerW * scale) + 'px', height: (innerH * scale) + 'px' }">
        <div class="er-inner" :style="{ width: innerW + 'px', height: innerH + 'px', transform: 'scale(' + scale + ')' }">
          <svg class="er-lines" :width="innerW" :height="innerH" :viewBox="'0 0 ' + innerW + ' ' + innerH">
            <defs>
              <marker id="erArrow" viewBox="0 0 8 8" refX="7" refY="4" markerWidth="7" markerHeight="7" orient="auto-start-reverse">
                <path d="M0,0 L8,4 L0,8 z" fill="var(--fg-dim)"></path>
              </marker>
            </defs>
            <template v-for="l in lines" :key="l.id">
              <path :d="l.d" class="er-edge" :class="{ on: selected && (l.edge.from === selected || l.edge.to === selected) }" marker-end="url(#erArrow)"><title>{{ l.title }}</title></path>
              <text :x="l.lx" :y="l.ly" text-anchor="middle">{{ l.label }}</text>
            </template>
          </svg>
          <div v-for="n in positioned" :key="n.table" class="ent"
               :class="{ sel: selected === n.table }"
               :data-table="n.table"
               :style="{ left: n.x + 'px', top: n.y + 'px', width: ENT_W + 'px' }"
               @pointerdown="onNodeDown(n, $event)" @click="onTableClick(n.table)">
            <h4>
              <svg class="ic"><use href="#i-tb"/></svg>
              <span class="ent-name">{{ n.table }}</span>
              <span class="ent-rows">{{ n.rows }} 行</span>
            </h4>
            <ul>
              <li v-for="c in n.columns.slice(0, MAX_SHOW_COLS)" :key="c.name" :class="{ 'pk-row': c.pk, 'fk-row': c.fk }">
                <b><span v-if="c.pk" class="pk">PK</span><span v-if="c.fk" class="fk">FK</span>{{ c.name }}</b>
                <span class="ent-type">{{ c.type }}</span>
              </li>
              <li v-if="n.columns.length > MAX_SHOW_COLS" class="ent-more"><b>… 共 {{ n.columns.length }} 列</b></li>
            </ul>
          </div>
        </div>
      </div>
    </div>
  </div>
</template>
