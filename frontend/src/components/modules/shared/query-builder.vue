<script setup>
import { reactive, computed, watch, onMounted, onBeforeUnmount } from 'vue'
import { S, ensureOpen, toast } from '../../../store'
import {
  txt, fmtErr, rawErr, isSqlConn,
  getSchemas, getTables, getColumns, buildQuery, copyText
} from './query-builder/queryBuilderApi'
import {
  JOIN_OPS, AGG_OPTIONS,
  engineOf, metaText,
  newCond, newGroup, fixConditionFields, hasOrLogic,
  buildPayload, buildLocalSql, shapeResult, cellDisplay
} from './query-builder/queryBuilderHelpers'
import QbCondNode from './query-builder/QbCondNode'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

let alive = true
let schemaSeq = 0
let tableSeq = 0
let colSeq = 0
let joinSeq = 0
let runSeq = 0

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
  schemaState: initialConn ? 'loading' : 'noconn', // loading | ready | error | noconn
  tables: [],
  table: '',
  tableState: 'idle', // idle | loading | ready | error
  cols: [],
  colState: {},
  colsState: 'idle', // idle | loading | ready | error
  star: true,
  distinct: false,
  joinType: '',
  joinTable: '',
  joinCols: [],
  joinColsKey: '',
  joinLeft: '',
  joinOp: '=',
  joinRight: '',
  joinLoading: false,
  joinErr: '',
  where: [newCond()],
  group: '',
  orderCol: '',
  orderDir: 'ASC',
  limit: '100',
  offset: '0',
  metaErr: '',
  apiSql: '',
  apiErr: '',
  lastSql: '',
  building: false,
  executing: false,
  resultState: 'idle', // idle | loading | ok | error
  result: null,
  resultError: ''
})

const schemaPlaceholder = computed(() => {
  if (st.schemaState === 'loading') return '加载中…'
  if (st.schemaState === 'error') return '（加载失败）'
  if (st.schemaState === 'noconn') return '（无连接）'
  return '（无库/模式）'
})

const tablePlaceholder = computed(() => {
  if (st.schemaState === 'loading') return '加载中…'
  if (st.schemaState === 'error') return '（加载失败）'
  if (st.schemaState === 'noconn') return '（无连接）'
  if (!st.schema) return st.schemaState === 'ready' ? '（无表）' : '请先选择数据库/模式'
  if (st.tableState === 'loading') return '加载中…'
  if (st.tableState === 'error') return '（加载失败）'
  if (st.tableState === 'ready' && !st.tables.length) return '（无表）'
  return '请先选择数据库/模式'
})

const schemaSelectDisabled = computed(() => !st.schemas.length)
const tableSelectDisabled = computed(() => !st.tables.length)

const localPreview = computed(() => {
  const conn = findConn(st.connId)
  return buildLocalSql(st, engineOf(conn))
})

const displaySql = computed(() => st.apiSql || localPreview.value.sql)
const displayErr = computed(() => st.apiErr || (st.apiSql ? '' : localPreview.value.error))
const usesOr = computed(() => hasOrLogic(st.where))

const joinLeftPlaceholder = computed(() => (st.cols.length ? '' : '（无字段）'))
const joinRightPlaceholder = computed(() => {
  if (st.joinLoading) return '加载中…'
  return st.joinCols.length ? '' : '（无字段）'
})

/* ---------- 输出/状态工具 ---------- */
function resetOutput() {
  st.apiSql = ''
  st.apiErr = ''
  st.lastSql = ''
  st.resultState = 'idle'
  st.result = null
  st.resultError = ''
}

function setSqlResult(j) {
  if (j && typeof j.sql === 'string' && j.sql !== '') {
    st.apiSql = j.sql
    st.lastSql = j.sql
  }
}

function errText(j, fallback) {
  if (j && j.error != null && j.error !== '') return String(j.error)
  return rawErr(j, fallback)
}

function toastErr(prefix, msg) {
  toast((prefix ? prefix + '：' : '') + msg, 'i-x')
}

function colStateOf(name) {
  if (!st.colState[name]) st.colState[name] = { on: false, agg: '' }
  return st.colState[name]
}

function clearColStates() {
  const next = {}
  st.cols.forEach(c => { next[c.name] = { on: false, agg: '' } })
  st.colState = next
}

/* ---------- 元数据加载 ---------- */
async function loadSchemas() {
  const conn = findConn(st.connId)
  const seq = ++schemaSeq
  tableSeq++
  colSeq++
  joinSeq++
  st.schemas = []
  st.schema = ''
  st.schemaState = conn ? 'loading' : 'noconn'
  st.tables = []
  st.table = ''
  st.tableState = 'idle'
  st.cols = []
  st.colState = {}
  st.colsState = 'idle'
  st.joinCols = []
  st.joinColsKey = ''
  st.joinRight = ''
  st.joinLeft = ''
  st.joinLoading = false
  st.where = [newCond()]
  st.group = ''
  st.orderCol = ''
  st.orderDir = 'ASC'
  resetOutput()
  st.metaErr = ''
  st.joinErr = ''
  if (!conn) return
  try {
    const cid = await ensureOpen(conn)
    if (!alive || seq !== schemaSeq) return
    const arr = await getSchemas(cid, conn.dbname)
    if (!alive || seq !== schemaSeq) return
    st.schemas = Array.isArray(arr) ? arr : []
    let def = ''
    const treeDb = (S.treeCurDb && S.treeCurDb.connId === conn.id) ? txt(S.treeCurDb.name) : ''
    if (treeDb && st.schemas.indexOf(treeDb) >= 0) def = treeDb
    else if (conn.dbname && st.schemas.indexOf(conn.dbname) >= 0) def = conn.dbname
    else if (st.schemas.length) def = st.schemas[0]
    st.schema = def
    st.schemaState = 'ready'
    if (st.schema) loadTables()
  } catch (e) {
    if (!alive || seq !== schemaSeq) return
    st.schemas = []
    st.schema = ''
    st.schemaState = 'error'
    const msg = fmtErr(e)
    st.metaErr = msg
    toastErr('读取库列表失败', msg)
  }
}

async function loadTables() {
  const conn = findConn(st.connId)
  const seq = ++tableSeq
  colSeq++
  joinSeq++
  st.tables = []
  st.table = ''
  st.joinTable = ''
  st.cols = []
  st.colState = {}
  st.colsState = 'idle'
  st.joinCols = []
  st.joinColsKey = ''
  st.joinRight = ''
  st.joinLeft = ''
  st.joinLoading = false
  st.where = [newCond()]
  st.group = ''
  st.orderCol = ''
  st.orderDir = 'ASC'
  resetOutput()
  st.metaErr = ''
  st.joinErr = ''
  if (!conn || !st.schema) {
    st.tableState = 'idle'
    return
  }
  st.tableState = 'loading'
  try {
    const cid = await ensureOpen(conn)
    if (!alive || seq !== tableSeq) return
    const names = await getTables(cid, st.schema)
    if (!alive || seq !== tableSeq) return
    st.tables = Array.isArray(names) ? names.filter(Boolean) : []
    st.table = st.tables[0] || ''
    st.tableState = 'ready'
    let jt = ''
    if (st.tables.length) {
      for (let i = 0; i < st.tables.length; i++) {
        if (st.tables[i] !== st.table) { jt = st.tables[i]; break }
      }
      if (!jt) jt = st.tables[0]
    }
    st.joinTable = jt
    if (st.table) loadMainColumns()
    if (st.joinTable) loadJoinColumns()
  } catch (e) {
    if (!alive || seq !== tableSeq) return
    st.tables = []
    st.table = ''
    st.tableState = 'error'
    st.joinTable = ''
    const msg = fmtErr(e)
    st.metaErr = msg
    toastErr('读取表列表失败', msg)
  }
}

async function loadMainColumns() {
  const conn = findConn(st.connId)
  const seq = ++colSeq
  if (!conn || !st.schema || !st.table) {
    st.cols = []
    st.colState = {}
    st.colsState = 'idle'
    return
  }
  st.cols = []
  st.colState = {}
  st.colsState = 'loading'
  st.metaErr = ''
  st.joinLeft = ''
  try {
    const cid = await ensureOpen(conn)
    if (!alive || seq !== colSeq) return
    const cols = await getColumns(cid, st.schema, st.table)
    if (!alive || seq !== colSeq) return
    st.cols = cols
    const next = {}
    const allowed = {}
    cols.forEach(c => {
      next[c.name] = { on: false, agg: '' }
      allowed[c.name] = true
    })
    st.colState = next
    st.colsState = 'ready'
    fixConditionFields(st.where, allowed)
    if (st.group && !allowed[st.group]) st.group = ''
    if (st.orderCol && !allowed[st.orderCol]) st.orderCol = ''
    if (!st.joinLeft || !allowed[st.joinLeft]) st.joinLeft = cols.length ? cols[0].name : ''
  } catch (e) {
    if (!alive || seq !== colSeq) return
    st.cols = []
    st.colState = {}
    st.colsState = 'error'
    fixConditionFields(st.where, {})
    st.group = ''
    st.orderCol = ''
    st.joinLeft = ''
    const msg = fmtErr(e)
    st.metaErr = msg
    toastErr('读取字段列表失败', msg)
  }
}

async function loadJoinColumns() {
  const conn = findConn(st.connId)
  if (!conn || !st.schema || !st.joinTable) {
    st.joinCols = []
    st.joinColsKey = ''
    st.joinRight = ''
    st.joinLoading = false
    return
  }
  const seq = ++joinSeq
  const key = st.connId + '|' + st.schema + '|' + st.joinTable
  st.joinCols = []
  st.joinColsKey = ''
  st.joinRight = ''
  st.joinLoading = true
  st.joinErr = ''
  try {
    const cid = await ensureOpen(conn)
    if (!alive || seq !== joinSeq) return
    const cols = await getColumns(cid, st.schema, st.joinTable)
    if (!alive || seq !== joinSeq) return
    st.joinCols = cols
    st.joinColsKey = key
    st.joinRight = cols.length ? cols[0].name : ''
    st.joinLoading = false
  } catch (e) {
    if (!alive || seq !== joinSeq) return
    st.joinCols = []
    st.joinColsKey = ''
    st.joinRight = ''
    st.joinLoading = false
    const msg = fmtErr(e)
    st.joinErr = msg
    toastErr('读取 JOIN 表字段失败', msg)
  }
}

/* ---------- 表单事件 ---------- */
function onConnChange(value) {
  st.connId = value
  st.joinType = ''
  st.joinOp = '='
  loadSchemas()
}

function onSchemaChange(value) {
  st.schema = value
  loadTables()
}

function onTableChange(value) {
  st.table = value
  st.cols = []
  st.colState = {}
  st.colsState = 'idle'
  st.where = [newCond()]
  st.group = ''
  st.orderCol = ''
  st.orderDir = 'ASC'
  st.joinLeft = ''
  resetOutput()
  st.metaErr = ''
  loadMainColumns()
}

function onStarChange(checked) {
  st.star = !!checked
  if (st.star) clearColStates()
}

function onColToggle(name, checked) {
  const cs = colStateOf(name)
  cs.on = !!checked
  st.star = false
}

function onAggChange(name, val) {
  const cs = colStateOf(name)
  cs.agg = val || ''
  if (cs.agg) st.star = false
}

function selectAllCols() {
  const next = {}
  st.cols.forEach(c => {
    const cur = st.colState[c.name] || { agg: '' }
    next[c.name] = { on: true, agg: cur.agg || '' }
  })
  st.colState = next
  st.star = false
}

function clearCols() {
  st.star = true
  clearColStates()
}

function onDistinctChange(checked) {
  st.distinct = !!checked
}

function onJoinTypeChange(value) {
  st.joinType = value
  if (st.joinType && st.joinTable) {
    const key = st.connId + '|' + st.schema + '|' + st.joinTable
    if (st.joinColsKey !== key) loadJoinColumns()
  }
}

function onJoinTableChange(value) {
  st.joinTable = value
  loadJoinColumns()
}

function addWhere() {
  st.where.push(newCond())
}

function addWhereGroup() {
  st.where.push(newGroup())
}

/* ---------- 生成 / 执行 ---------- */
async function submitQuery(execute) {
  const conn = findConn(st.connId)
  if (!conn) { toastErr('请求失败', '未选择有效连接'); return }
  if (!st.table) { toastErr('请求失败', '请先选择表'); return }
  if (st.building || st.executing) return
  const seq = ++runSeq
  resetOutput()
  if (execute) {
    st.executing = true
    st.resultState = 'loading'
  } else {
    st.building = true
  }
  try {
    const connectionId = await ensureOpen(conn)
    if (!alive || seq !== runSeq) return
    const payload = buildPayload(st, connectionId, execute)
    const j = await buildQuery(payload)
    if (!alive || seq !== runSeq) return
    const res = j || {}
    setSqlResult(res)
    if (execute) {
      if (!res.ok) {
        const emsg = errText(res, '执行失败')
        st.resultState = 'error'
        st.resultError = emsg
        toast(emsg, 'i-x')
        return
      }
      st.result = shapeResult(res)
      st.resultState = 'ok'
    } else if (!res.ok) {
      const bmsg = errText(res, '生成 SQL 失败')
      st.apiErr = bmsg
      toast(bmsg, 'i-x')
    }
  } catch (e) {
    if (!alive || seq !== runSeq) return
    const msg = fmtErr(e)
    if (execute) {
      st.resultState = 'error'
      st.resultError = msg
    } else {
      st.apiErr = msg
    }
    toast(msg, 'i-x')
  } finally {
    if (seq === runSeq) {
      st.building = false
      st.executing = false
    }
  }
}

async function onCopy() {
  const sql = displaySql.value || ''
  if (!sql) { toast('还没有可复制的 SQL，请先生成', 'i-x'); return }
  const ok = await copyText(sql)
  if (ok) toast('已复制 SQL', 'i-check')
  else toast('复制失败，请手动选择复制', 'i-x')
}

/* 表单变化后，清除上一次后端返回的 SQL/错误，让实时本地预览生效 */
watch(() => JSON.stringify(buildPayload(st, 'x', false)), () => {
  if (st.apiSql || st.apiErr) {
    st.apiSql = ''
    st.apiErr = ''
  }
})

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
})

onBeforeUnmount(() => {
  alive = false
  schemaSeq++
  tableSeq++
  colSeq++
  joinSeq++
  runSeq++
})
</script>

<template>
  <div class="pane active qb-wrap" role="tabpanel" :data-tab="tab && tab.id">
    <div class="pane-body">
      <div v-if="!conns.length" class="muted">没有可用的 SQL 连接</div>
      <template v-else>
        <div class="muted" style="font-size:12px">真实 POST /api/query/build · 仅 SQL 连接（Redis / MongoDB 不支持结构化查询构建）</div>

        <div class="split2">
          <div class="card">
            <div class="card-h">
              <svg class="ic" aria-hidden="true"><use href="#i-plan"/></svg>连接与表
              <span class="spacer"></span>
              <span class="muted">POST /api/query/build</span>
            </div>
            <div class="card-b" style="display:flex;flex-direction:column;gap:8px">
              <label class="field">连接
                <select id="qbConn" class="inp" :value="st.connId" @change="onConnChange($event.target.value)">
                  <option v-for="c in conns" :key="c.id" :value="c.id">{{ c.name }} · {{ c.db }}</option>
                </select>
              </label>
              <label class="field">数据库 / 模式
                <select id="qbSchema" class="inp" :value="st.schema" :disabled="schemaSelectDisabled" @change="onSchemaChange($event.target.value)">
                  <option v-if="!st.schemas.length" value="">{{ schemaPlaceholder }}</option>
                  <option v-for="s in st.schemas" :key="s" :value="s">{{ s }}</option>
                </select>
              </label>
              <label class="field">表
                <select id="qbTable" class="inp" :value="st.table" :disabled="tableSelectDisabled" @change="onTableChange($event.target.value)">
                  <option v-if="!st.tables.length" value="">{{ tablePlaceholder }}</option>
                  <option v-for="t in st.tables" :key="t" :value="t">{{ t }}</option>
                </select>
              </label>
              <div id="qbMetaErr" class="mono" style="color:var(--danger);font-size:12px;white-space:pre-wrap">{{ st.metaErr }}</div>

              <div style="display:flex;align-items:center;gap:6px;flex-wrap:wrap">
                <span class="muted" style="font-size:11.5px">选择列（未指定时 SELECT *）</span>
                <span class="spacer"></span>
                <button type="button" class="btn ghost qb-mini-btn" @click="selectAllCols" :disabled="!st.cols.length">全选</button>
                <button type="button" class="btn ghost qb-mini-btn" @click="clearCols" :disabled="!st.cols.length">清空</button>
              </div>

              <div id="qbCols">
                <div v-if="st.colsState === 'loading'" class="muted" style="font-size:12px">加载字段中…</div>
                <div v-else-if="st.colsState === 'error'" class="muted" style="font-size:12px">字段加载失败</div>
                <div v-else-if="!st.cols.length" class="muted" style="font-size:12px">{{ st.table ? '暂无字段' : '请选择表' }}</div>
                <template v-else>
                  <div
                    v-for="c in st.cols"
                    :key="c.name"
                    class="qb-col"
                    :data-col="c.name"
                    style="display:flex;align-items:center;gap:8px;padding:4px 0;border-bottom:1px solid var(--border-soft)">
                    <input
                      type="checkbox"
                      :checked="!!(st.colState[c.name] && st.colState[c.name].on)"
                      :title="st.star ? '勾选列将退出 SELECT *' : '选择此列'"
                      @change="onColToggle(c.name, $event.target.checked)">
                    <span class="mono" style="flex:1;min-width:0">
                      {{ c.name }}
                      <span v-if="metaText(c)" class="muted" style="font-size:11px"> {{ metaText(c) }}</span>
                    </span>
                    <select
                      class="inp"
                      style="width:104px;height:24px"
                      :value="(st.colState[c.name] && st.colState[c.name].agg) || ''"
                      @change="onAggChange(c.name, $event.target.value)">
                      <option v-for="a in AGG_OPTIONS" :key="a" :value="a">{{ a || '（无）' }}</option>
                    </select>
                  </div>
                </template>
              </div>

              <label class="sw">
                <input type="checkbox" id="qbDistinct" :checked="st.distinct" @change="onDistinctChange($event.target.checked)">DISTINCT
              </label>

              <label class="sw">
                <input type="checkbox" id="qbStar" :checked="st.star" @change="onStarChange($event.target.checked)">
                SELECT *（不指定列，使用全部列）
              </label>
            </div>
          </div>

          <div class="card">
            <div class="card-h">
              <svg class="ic" aria-hidden="true"><use href="#i-filt"/></svg>JOIN / 条件 / 分组 / 排序
            </div>
            <div class="card-b" style="display:flex;flex-direction:column;gap:8px">
              <div class="qb-grid2">
                <label class="field">JOIN 类型
                  <select id="qbJoinType" class="inp" :value="st.joinType" @change="onJoinTypeChange($event.target.value)">
                    <option value="">（无）</option>
                    <option value="INNER">INNER</option>
                    <option value="LEFT">LEFT</option>
                    <option value="RIGHT">RIGHT</option>
                  </select>
                </label>
                <label class="field">JOIN 表
                  <select id="qbJoinTable" class="inp" :value="st.joinTable" :disabled="!st.tables.length" @change="onJoinTableChange($event.target.value)">
                    <option v-if="!st.tables.length" value="">（无表）</option>
                    <option v-for="t in st.tables" :key="t" :value="t">{{ t }}</option>
                  </select>
                </label>
              </div>

              <div class="qb-grid3">
                <label class="field">ON 左列（主表 t）
                  <select id="qbJoinLeft" class="inp" :value="st.joinLeft" :disabled="!st.cols.length" @change="st.joinLeft = $event.target.value">
                    <option v-if="!st.cols.length" value="">{{ joinLeftPlaceholder }}</option>
                    <option v-for="c in st.cols" :key="c.name" :value="c.name">t.{{ c.name }}</option>
                  </select>
                </label>
                <label class="field">ON 操作符
                  <select id="qbJoinOp" class="inp" :value="st.joinOp" @change="st.joinOp = $event.target.value">
                    <option v-for="o in JOIN_OPS" :key="o" :value="o">{{ o }}</option>
                  </select>
                </label>
                <label class="field">ON 右列（JOIN 表 j）
                  <select id="qbJoinRight" class="inp" :value="st.joinRight" :disabled="!st.joinCols.length" @change="st.joinRight = $event.target.value">
                    <option v-if="!st.joinCols.length" value="">{{ joinRightPlaceholder }}</option>
                    <option v-for="c in st.joinCols" :key="c.name" :value="c.name">j.{{ c.name }}</option>
                  </select>
                </label>
              </div>
              <div id="qbJoinErr" class="mono" style="color:var(--danger);font-size:12px;white-space:pre-wrap">{{ st.joinErr }}</div>

              <div class="muted" style="font-size:11.5px">WHERE 条件</div>
              <div id="qbWhereList" class="qb-where-list">
                <div v-if="!st.where.length" class="muted" style="font-size:12px">暂无条件</div>
                <QbCondNode
                  v-for="(node, i) in st.where"
                  :key="i"
                  :node="node"
                  :cols="st.cols"
                  :show-conn="i > 0"
                  :path="String(i)"
                  :on-delete="() => st.where.splice(i, 1)" />
              </div>

              <div class="fp-add">
                <button type="button" class="btn ghost" id="qbAddWhere" @click="addWhere">
                  <svg class="ic" aria-hidden="true"><use href="#i-plus"/></svg>添加条件
                </button>
                <button type="button" class="btn ghost" id="qbAddGroup" @click="addWhereGroup">
                  <svg class="ic" aria-hidden="true"><use href="#i-plus"/></svg>添加条件组（括号）
                </button>
              </div>

              <div class="qb-grid3">
                <label class="field">GROUP BY
                  <select id="qbGroup" class="inp" :value="st.group" @change="st.group = $event.target.value">
                    <option value="">（无）</option>
                    <option v-for="c in st.cols" :key="c.name" :value="c.name">{{ c.name }}</option>
                  </select>
                </label>
                <label class="field">LIMIT
                  <input id="qbLimit" class="inp" type="number" min="0" step="1" v-model="st.limit">
                </label>
                <label class="field">OFFSET
                  <input id="qbOffset" class="inp" type="number" min="0" step="1" v-model="st.offset">
                </label>
              </div>

              <div class="qb-grid2">
                <label class="field">ORDER BY
                  <select id="qbOrder" class="inp" :value="st.orderCol" @change="st.orderCol = $event.target.value">
                    <option value="">（无）</option>
                    <option v-for="c in st.cols" :key="c.name" :value="c.name">{{ c.name }}</option>
                  </select>
                </label>
                <label class="field">排序方向
                  <select id="qbOrderDir" class="inp" :value="st.orderDir" @change="st.orderDir = $event.target.value">
                    <option value="ASC">ASC</option>
                    <option value="DESC">DESC</option>
                  </select>
                </label>
              </div>

              <div class="preview-actions">
                <button type="button" class="btn ghost" id="qbCopy" @click="onCopy">
                  <svg class="ic" aria-hidden="true"><use href="#i-copy"/></svg>复制 SQL
                </button>
                <button type="button" class="btn ghost" id="qbBuild" :disabled="st.building || st.executing" @click="submitQuery(false)">
                  <span v-if="st.building" class="spin"></span>
                  <svg v-else class="ic" aria-hidden="true"><use href="#i-plan"/></svg>
                  {{ st.building ? '生成中…' : '生成 SQL' }}
                </button>
                <button type="button" class="btn run" id="qbRun" :disabled="st.building || st.executing" @click="submitQuery(true)">
                  <span v-if="st.executing" class="spin"></span>
                  <svg v-else class="ic" aria-hidden="true"><use href="#i-play"/></svg>
                  {{ st.executing ? '执行中…' : '执行' }}
                </button>
              </div>
            </div>
          </div>
        </div>

        <div class="card">
          <div class="card-h">
            <svg class="ic" aria-hidden="true"><use href="#i-tb"/></svg>生成的 SQL
            <span class="spacer"></span>
            <span class="muted">POST /api/query/build</span>
          </div>
          <div class="card-b">
            <pre class="mono" id="qbSql" style="margin:0;white-space:pre-wrap;word-break:break-word;font-size:12px;color:var(--fg)">{{ displaySql }}</pre>
            <div id="qbSqlErr" class="mono" style="color:var(--danger);font-size:12px;white-space:pre-wrap;margin-top:6px">{{ displayErr }}</div>
            <div v-if="usesOr" class="muted" style="color:var(--warn);font-size:11.5px;margin-top:6px">
              后端 /api/query/build 的 where 为 AND 列表：OR / 嵌套条件组仅在本地实时 SQL 预览中生效，生成 / 执行以后端返回的 SQL 为准。
            </div>
          </div>
        </div>

        <div id="qbResult">
          <div v-if="st.resultState === 'loading'" class="muted" style="font-size:12px">执行中…</div>
          <div v-else-if="st.resultState === 'error'" class="card">
            <div class="card-h">
              <svg class="ic" aria-hidden="true"><use href="#i-tb"/></svg>执行结果
            </div>
            <div class="card-b">
              <div class="mono" style="color:var(--danger);font-size:12px;white-space:pre-wrap">{{ st.resultError }}</div>
            </div>
          </div>
          <div v-else-if="st.resultState === 'ok' && st.result" class="card">
            <div class="card-h">
              <svg class="ic" aria-hidden="true"><use href="#i-tb"/></svg>执行结果
              <span class="muted">{{ st.result.totalRows }} 行{{ st.result.elapsed ? ' · ' + st.result.elapsed : '' }}</span>
              <span class="spacer"></span>
            </div>
            <div class="card-b" style="overflow:auto">
              <div v-if="!st.result.columns.length" class="muted">查询成功，未返回列</div>
              <template v-else>
                <div style="overflow-x:auto">
                  <table class="mini">
                    <thead>
                      <tr>
                        <th v-for="(name, ci) in st.result.columns" :key="ci">{{ name }}</th>
                      </tr>
                    </thead>
                    <tbody>
                      <tr v-for="(row, ri) in st.result.rows" :key="ri">
                        <td v-for="(name, ci) in st.result.columns" :key="ci" class="mono">
                          <span v-if="cellDisplay(row ? row[ci] : null).isNull" style="font-style:italic">NULL</span>
                          <template v-else>{{ cellDisplay(row ? row[ci] : null).text }}</template>
                        </td>
                      </tr>
                    </tbody>
                  </table>
                </div>
                <div v-if="!st.result.rows.length" class="muted" style="font-size:12px;margin-top:6px">无数据</div>
                <div v-if="st.result.truncated" class="muted" style="font-size:12px;margin-top:6px">
                  共 {{ st.result.totalRows }} 行，仅展示前 {{ st.result.rows.length }} 行
                </div>
              </template>
            </div>
          </div>
        </div>
      </template>
    </div>
  </div>
</template>

<style>
.qb-wrap .qb-grid2{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:8px}
.qb-wrap .qb-grid3{display:grid;grid-template-columns:repeat(3,minmax(0,1fr));gap:8px}
.qb-wrap .qb-grid2 .field,.qb-wrap .qb-grid3 .field{min-width:0}
.qb-wrap .qb-grid2 .inp,.qb-wrap .qb-grid3 .inp{width:100%;min-width:0;box-sizing:border-box}
.qb-wrap .qb-where-list{display:flex;flex-direction:column;gap:6px;overflow-x:auto;padding-bottom:2px}
.qb-wrap .qb-where-list .cond{min-width:0;flex-wrap:wrap}
.qb-wrap .qb-where-list .cond select,.qb-wrap .qb-where-list .cond .c-val{max-width:100%;box-sizing:border-box}
.qb-wrap .qb-where-list .cond .c-conn{flex:0 0 auto}
.qb-wrap .qb-where-list .cond .c-field{flex:1 1 110px;min-width:100px}
.qb-wrap .qb-where-list .cond .c-op{flex:0 0 92px;min-width:92px}
.qb-wrap .qb-where-list .cond .c-val{flex:1 1 110px;min-width:100px}
.qb-wrap .grp-tag{flex:0 0 auto;white-space:nowrap}
.qb-wrap .grp-head .btn{white-space:nowrap;flex:0 0 auto}
.qb-wrap .qb-mini-btn{padding:0 8px;height:24px;font-size:11.5px}
.qb-wrap #qbSql{min-height:19px}
.qb-wrap .card-h .spacer{flex:1}
.qb-wrap #qbResult .card-b table.mini{min-width:0}
.qb-wrap .qb-col select{box-sizing:border-box}
@media (max-width: 980px){
  .qb-wrap .split2{grid-template-columns:1fr}
}
@media (max-width: 820px){
  .qb-wrap .qb-grid2,.qb-wrap .qb-grid3{grid-template-columns:1fr}
  .qb-wrap .preview-actions{flex-wrap:wrap;gap:6px}
  .qb-wrap .preview-actions .btn{min-height:36px}
  .qb-wrap .grp-head{flex-wrap:wrap;gap:6px}
  .qb-wrap .qb-where-list .cond .c-field{min-width:0;flex:1 1 120px}
  .qb-wrap .qb-where-list .cond .c-op{min-width:0;flex:1 1 100px}
  .qb-wrap .qb-where-list .cond .c-val{min-width:0;flex:1 1 120px}
  .qb-wrap #qbResult .card-b table.mini{min-width:max-content;white-space:nowrap}
  .qb-wrap .qb-col{flex-wrap:wrap}
}
</style>
