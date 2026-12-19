/**
 * 通用「数据模型」模块的真实后端封装与纯函数（按 src/server.cpp 契约，无 mock）。
 *
 * 后端接口：
 *   GET  /api/models                     -> { ok, count, items:[{ name, model, updated_at_ms }] }
 *   GET  /api/models?name=<name>         -> { ok, item:{ name, model, updated_at_ms } }
 *   POST /api/models { name, model }     -> { ok, name }
 *   POST /api/models/delete { name }     -> { ok, name, removed }
 *   POST /api/models/reverse { connection_id, schema, name? }
 *        -> { ok, schema, model, saved?, name?, save_error?, code?, error? }
 *   POST /api/models/forward { connection_id, name? | model, schema?, preview? }
 *        -> { ok, preview, sql:[], code?, error? }
 *   GET  /api/meta/schemas?connection_id=<id>
 */
import { rawFetch } from '../../../../api'

export const SQL_KINDS = ['mysql', 'mariadb', 'postgres', 'postgresql', 'oracle', 'sqlserver', 'mssql', 'sqlite']

export const TYPE_NAME = {
  mysql: 'MySQL', mariadb: 'MariaDB', postgres: 'PostgreSQL', postgresql: 'PostgreSQL',
  oracle: 'Oracle', sqlserver: 'SQL Server', mssql: 'SQL Server', sqlite: 'SQLite',
  redis: 'Redis', mongo: 'MongoDB', mongodb: 'MongoDB'
}

export const NODE_W = 230
export const NODE_HEADER_H = 32
export const NODE_PAD_Y = 8
export const COL_H = 21
export const MAX_SHOW_COLS = 8

export function txt(v) {
  return v == null ? '' : String(v)
}

export function pad2(n) {
  n = Number(n) || 0
  return (n < 10 ? '0' : '') + n
}

export function fmtTime(ms) {
  const n = Number(ms)
  if (!isFinite(n) || n <= 0) return '—'
  const d = new Date(n)
  if (isNaN(d.getTime())) return '—'
  return d.getFullYear() + '-' + pad2(d.getMonth() + 1) + '-' + pad2(d.getDate()) + ' ' +
    pad2(d.getHours()) + ':' + pad2(d.getMinutes())
}

export function rawErr(j, fallback) {
  const status = (j && j.__status) ? j.__status : 0
  if (j && j.error != null && j.error !== '') {
    let e = String(j.error)
    if (status >= 400 && e.indexOf('HTTP ' + status) < 0) e += '（HTTP ' + status + '）'
    return e
  }
  if (status) return fallback + '（HTTP ' + status + '）'
  return fallback
}

export function fmtErr(e) {
  if (e && e.message) return e.message
  if (typeof e === 'string') return e
  return String(e || '操作失败')
}

export async function apiCall(path, opts = {}) {
  const r = await rawFetch(path, opts)
  const text = await r.text()
  let j
  try {
    j = text ? JSON.parse(text) : {}
  } catch (e) {
    j = { ok: false, error: '服务端返回非 JSON（HTTP ' + r.status + '）：' + String(text || '').slice(0, 200) }
  }
  if (!r.ok && j && j.ok === undefined) j.ok = false
  if (j && typeof j === 'object') j.__status = r.status
  return j
}

export function enc(o) {
  const parts = []
  Object.keys(o || {}).forEach(k => {
    if (o[k] === undefined || o[k] === null) return
    parts.push(encodeURIComponent(k) + '=' + encodeURIComponent(o[k]))
  })
  return parts.join('&')
}

export function normalizeEngine(c) {
  const e = String((c && c.db) || '').toLowerCase()
  if (e === 'mongodb') return 'mongo'
  if (e === 'mssql') return 'sqlserver'
  if (e === 'postgresql') return 'postgres'
  return e || 'mysql'
}

export function engineOf(c) {
  return String((c && c.db) || '').toLowerCase()
}

export function isSqlConn(c) {
  return !!c && SQL_KINDS.indexOf(normalizeEngine(c)) >= 0
}

export function connLabel(c) {
  const eng = normalizeEngine(c)
  return txt(c && (c.name || c.id)) + ' · ' + (TYPE_NAME[eng] || eng || '—')
}

export function schemaNames(list) {
  const out = []
  ;(list || []).forEach(s => {
    const n = (s && typeof s === 'object') ? txt(s.name || s.schema || s.database) : txt(s)
    if (n) out.push(n)
  })
  return out
}

export function defaultSchema(conn, schemas, treeCurDb) {
  const names = schemaNames(schemas)
  if (!names.length) return ''
  try {
    if (treeCurDb && treeCurDb.connId === conn.id && treeCurDb.name &&
        names.indexOf(treeCurDb.name) >= 0) {
      return treeCurDb.name
    }
  } catch (e) {}
  const def = txt(conn && (conn.dbname || (conn._saved && conn._saved.database)))
  if (def && names.indexOf(def) >= 0) return def
  return names[0]
}

export function normalizeModel(m) {
  if (typeof m === 'string') {
    try { m = JSON.parse(m) } catch (e) { m = {} }
  }
  if (!m || typeof m !== 'object' || Array.isArray(m)) m = {}
  if (!Array.isArray(m.tables)) m.tables = []
  return m
}

export function normalizeItem(it) {
  it = it || {}
  return {
    name: txt(it.name),
    model: normalizeModel(it.model),
    updated_at_ms: Number(it.updated_at_ms) || 0
  }
}

export function modelSchemaOf(model) {
  const m = model || {}
  if (m.schema) return txt(m.schema)
  const tables = Array.isArray(m.tables) ? m.tables : []
  for (let i = 0; i < tables.length; i++) {
    if (tables[i] && tables[i].schema) return txt(tables[i].schema)
  }
  return ''
}

export function statsOf(model) {
  const tables = (model && Array.isArray(model.tables)) ? model.tables : []
  let cols = 0
  let indexes = 0
  let fks = 0
  tables.forEach(tb => {
    tb = tb || {}
    if (Array.isArray(tb.columns)) cols += tb.columns.length
    if (Array.isArray(tb.indexes)) indexes += tb.indexes.length
    if (Array.isArray(tb.foreign_keys)) fks += tb.foreign_keys.length
  })
  return { tables: tables.length, cols, indexes, fks }
}

export function fetchModels() {
  return apiCall('/api/models')
}

export function fetchModel(name) {
  return apiCall('/api/models?' + enc({ name }))
}

export function saveModel(name, model) {
  return apiCall('/api/models', { method: 'POST', body: { name, model } })
}

export function deleteModel(name) {
  return apiCall('/api/models/delete', { method: 'POST', body: { name } })
}

export function reverseModel(body) {
  return apiCall('/api/models/reverse', { method: 'POST', body })
}

export function forwardModel(body) {
  return apiCall('/api/models/forward', { method: 'POST', body })
}

export function fetchSchemas(connectionId) {
  return apiCall('/api/meta/schemas?' + enc({ connection_id: connectionId }))
}

/* ================= 表列徽标（PK / FK / UQ） ================= */

export function tableColumnFlags(tb) {
  tb = tb || {}
  const unique = {}
  const fk = {}
  const indexes = Array.isArray(tb.indexes) ? tb.indexes : []
  indexes.forEach(ix => {
    ix = ix || {}
    if (!ix.unique) return
    const cols = Array.isArray(ix.columns) ? ix.columns : []
    if (cols.length !== 1) return
    const cn = txt(cols[0]).toLowerCase()
    if (cn) unique[cn] = true
  })
  const fks = Array.isArray(tb.foreign_keys) ? tb.foreign_keys : []
  fks.forEach(def => {
    def = def || {}
    const cols = Array.isArray(def.columns) ? def.columns.map(txt) : []
    const refCols = Array.isArray(def.ref_columns) ? def.ref_columns.map(txt) : []
    const ref = txt(def.ref_table) + (refCols.length ? '(' + refCols.join(', ') + ')' : '')
    cols.forEach(cn => {
      const k = cn.toLowerCase()
      if (!k) return
      const label = 'FK→' + ref
      fk[k] = fk[k] ? (fk[k] + ', ' + label) : label
    })
  })
  return { unique, fk }
}

/* ================= 画布（节点 / 连线）纯函数 ================= */

export function tableKey(tb) {
  tb = tb || {}
  return (txt(tb.schema) || '') + '|' + txt(tb.name)
}

export function nodeHeight(tb) {
  const total = Array.isArray(tb && tb.columns) ? tb.columns.length : 0
  const shown = Math.min(total, MAX_SHOW_COLS)
  return NODE_HEADER_H + NODE_PAD_Y + shown * COL_H + (total > MAX_SHOW_COLS ? COL_H : 0)
}

export function columnRowOffset(tb, colName) {
  const cols = Array.isArray(tb && tb.columns) ? tb.columns : []
  const idx = cols.findIndex(c => txt(c && c.name).toLowerCase() === txt(colName).toLowerCase())
  if (idx < 0 || idx >= MAX_SHOW_COLS) return NODE_HEADER_H + NODE_PAD_Y + 6
  return NODE_HEADER_H + NODE_PAD_Y + idx * COL_H + COL_H / 2
}

export function autoLayoutPositions(tables, prev) {
  const out = Object.assign({}, prev || {})
  const arr = Array.isArray(tables) ? tables : []
  const cols = arr.length <= 1 ? 1 : (arr.length <= 2 ? 2 : 3)
  const x0 = 20
  const y0 = 24
  const colW = 300
  const rowGap = 34
  const heights = arr.map(tb => nodeHeight(tb))
  let rowY = y0
  for (let r = 0; r * cols < arr.length; r++) {
    let rowH = 0
    for (let c = 0; c < cols; c++) {
      const i = r * cols + c
      if (i >= arr.length) break
      const k = tableKey(arr[i])
      if (!out[k]) out[k] = { x: x0 + c * colW, y: rowY }
      rowH = Math.max(rowH, heights[i])
    }
    rowY += rowH + rowGap
  }
  return out
}

export function findTable(tables, refTable, refSchema, modelSchema) {
  const rn = txt(refTable).toLowerCase()
  if (!rn) return null
  const rs = txt(refSchema).toLowerCase()
  const ms = txt(modelSchema).toLowerCase()
  const arr = Array.isArray(tables) ? tables : []
  let fallback = null
  for (let i = 0; i < arr.length; i++) {
    const tb = arr[i] || {}
    if (txt(tb.name).toLowerCase() !== rn) continue
    const ts = txt(tb.schema).toLowerCase()
    if (!rs || rs === ms) return tb
    if (ts === rs) return tb
    if (!fallback) fallback = tb
  }
  return fallback
}

function curvePath(x1, y1, x2, y2) {
  if (Math.abs(y2 - y1) < 6) {
    const dx = Math.max(50, Math.abs(x2 - x1) * 0.45) * (x2 >= x1 ? 1 : -1)
    return 'M ' + x1 + ' ' + y1 + ' C ' + (x1 + dx) + ' ' + y1 + ', ' + (x2 - dx) + ' ' + y2 + ', ' + x2 + ' ' + y2
  }
  const dy = Math.max(40, Math.abs(y2 - y1) * 0.45) * (y2 >= y1 ? 1 : -1)
  return 'M ' + x1 + ' ' + y1 + ' C ' + x1 + ' ' + (y1 + dy) + ', ' + x2 + ' ' + (y2 - dy) + ', ' + x2 + ' ' + y2
}

export function buildGraph(model, positions, modelSchema) {
  const tables = (model && Array.isArray(model.tables)) ? model.tables.slice(0, 200) : []
  const schema = modelSchema || modelSchemaOf(model)
  const pos = autoLayoutPositions(tables, positions)
  const nodes = []
  const nodeByKey = {}
  tables.forEach((tb, idx) => {
    tb = tb || {}
    const key = tableKey(tb)
    const p = pos[key] || { x: 20, y: 24 + idx * 140 }
    const cols = Array.isArray(tb.columns) ? tb.columns : []
    const pkSet = {}
    if (Array.isArray(tb.primary_key)) tb.primary_key.forEach(x => { pkSet[txt(x).toUpperCase()] = true })
    const node = {
      key,
      index: idx,
      name: txt(tb.name) || ('（未命名表 #' + (idx + 1) + '）'),
      schema: txt(tb.schema),
      comment: txt(tb.comment),
      table: tb,
      x: p.x,
      y: p.y,
      width: NODE_W,
      height: nodeHeight(tb),
      columns: cols.slice(0, MAX_SHOW_COLS).map(c => {
        c = c || {}
        const cn = txt(c.name)
        return {
          name: cn,
          type: txt(c.type),
          pk: !!c.primary_key || !!pkSet[cn.toUpperCase()],
          auto: !!c.auto_increment,
          nullable: !(c.nullable === false)
        }
      }),
      totalCols: cols.length
    }
    nodes.push(node)
    nodeByKey[key] = node
  })

  const edges = []
  nodes.forEach(node => {
    const tb = node.table || {}
    const fks = Array.isArray(tb.foreign_keys) ? tb.foreign_keys : []
    fks.forEach((fk, fi) => {
      fk = fk || {}
      const targetTb = findTable(tables, fk.ref_table, fk.ref_schema, schema)
      if (!targetTb) return
      const targetKey = tableKey(targetTb)
      const targetNode = nodeByKey[targetKey]
      if (!targetNode) return
      const cols = Array.isArray(fk.columns) ? fk.columns.map(txt) : []
      const refCols = Array.isArray(fk.ref_columns) ? fk.ref_columns.map(txt) : []
      const srcRow = NODE_HEADER_H + NODE_PAD_Y + Math.max(0, Math.min(MAX_SHOW_COLS - 1,
        Math.max(0, (Array.isArray(tb.columns) ? tb.columns.findIndex(c => txt(c && c.name).toLowerCase() === txt(cols[0]).toLowerCase()) : 0)))) * COL_H + COL_H / 2
      const tgtTb = targetNode.table || {}
      const tgtIdxRaw = Array.isArray(tgtTb.columns)
        ? tgtTb.columns.findIndex(c => txt(c && c.name).toLowerCase() === txt(refCols[0]).toLowerCase())
        : -1
      const tgtRow = NODE_HEADER_H + NODE_PAD_Y + Math.max(0, Math.min(MAX_SHOW_COLS - 1, Math.max(0, tgtIdxRaw))) * COL_H + COL_H / 2
      let x1, y1, x2, y2
      if (node.x + node.width <= targetNode.x) {
        x1 = node.x + node.width; y1 = node.y + srcRow
        x2 = targetNode.x; y2 = targetNode.y + tgtRow
      } else if (targetNode.x + targetNode.width <= node.x) {
        x1 = node.x; y1 = node.y + srcRow
        x2 = targetNode.x + targetNode.width; y2 = targetNode.y + tgtRow
      } else if (node.y + node.height <= targetNode.y) {
        x1 = node.x + node.width / 2; y1 = node.y + node.height
        x2 = targetNode.x + targetNode.width / 2; y2 = targetNode.y
      } else if (targetNode.y + targetNode.height <= node.y) {
        x1 = node.x + node.width / 2; y1 = node.y
        x2 = targetNode.x + targetNode.width / 2; y2 = targetNode.y + targetNode.height
      } else {
        x1 = node.x + node.width; y1 = node.y + srcRow
        x2 = targetNode.x; y2 = targetNode.y + tgtRow
      }
      edges.push({
        id: 'md-edge-' + node.index + '-' + fi,
        sourceKey: node.key,
        targetKey: targetNode.key,
        fkIndex: fi,
        fk,
        name: txt(fk.name),
        columns: cols,
        refColumns: refCols,
        refTable: txt(fk.ref_table),
        onDelete: txt(fk.on_delete),
        label: (cols.join(', ') || '?') + ' → ' + txt(fk.ref_table) + '(' + (refCols.join(', ') || '?') + ')',
        d: curvePath(x1, y1, x2, y2),
        x1, y1, x2, y2,
        lx: (x1 + x2) / 2,
        ly: (y1 + y2) / 2 - 8
      })
    })
  })
  return { nodes, edges, positions: pos }
}

export function addForeignKeyLine(sourceTable, targetTable, colName, modelSchema) {
  if (!sourceTable || !targetTable) return { ok: false, error: '缺少源表或目标表' }
  if (sourceTable === targetTable) return { ok: false, error: '不支持自关联连线' }
  const srcCols = Array.isArray(sourceTable.columns) ? sourceTable.columns : []
  const tgtCols = Array.isArray(targetTable.columns) ? targetTable.columns : []
  if (!srcCols.length) return { ok: false, error: '源表没有列' }
  if (!tgtCols.length) return { ok: false, error: '目标表没有列' }
  let srcCol = txt(colName)
  if (!srcCol || !srcCols.some(c => txt(c && c.name) === srcCol)) {
    const pk = Array.isArray(sourceTable.primary_key) ? sourceTable.primary_key : []
    const nonPk = srcCols.find(c => !(c && c.primary_key) && !pk.includes(txt(c && c.name)))
    srcCol = txt((nonPk || srcCols[0]).name)
  }
  const tgtPk = Array.isArray(targetTable.primary_key) && targetTable.primary_key.length
    ? txt(targetTable.primary_key[0])
    : txt(tgtCols[0].name)
  if (!srcCol || !tgtPk) return { ok: false, error: '无法确定连线列' }
  if (!Array.isArray(sourceTable.foreign_keys)) sourceTable.foreign_keys = []
  const dup = sourceTable.foreign_keys.some(fk => {
    if (!fk) return false
    const fc = Array.isArray(fk.columns) ? fk.columns : []
    const rc = Array.isArray(fk.ref_columns) ? fk.ref_columns : []
    return txt(fc[0]).toLowerCase() === srcCol.toLowerCase() &&
      txt(fk.ref_table).toLowerCase() === txt(targetTable.name).toLowerCase() &&
      txt(rc[0]).toLowerCase() === tgtPk.toLowerCase()
  })
  if (dup) return { ok: false, error: '已存在相同外键连线' }
  const baseName = 'fk_' + txt(sourceTable.name) + '_' + srcCol
  let name = baseName
  let n = 2
  const used = {}
  sourceTable.foreign_keys.forEach(fk => { if (fk) used[txt(fk.name).toLowerCase()] = true })
  while (used[name.toLowerCase()]) {
    name = baseName + '_' + n
    n++
  }
  const fk = {
    name,
    columns: [srcCol],
    ref_schema: txt(targetTable.schema) || txt(modelSchema),
    ref_table: txt(targetTable.name),
    ref_columns: [tgtPk],
    on_update: '',
    on_delete: ''
  }
  sourceTable.foreign_keys.push(fk)
  return { ok: true, fk, message: txt(sourceTable.name) + '.' + srcCol + ' → ' + txt(targetTable.name) + '(' + tgtPk + ')' }
}

export function removeForeignKeyLine(table, fkIndex) {
  if (!table || !Array.isArray(table.foreign_keys)) return false
  if (fkIndex < 0 || fkIndex >= table.foreign_keys.length) return false
  table.foreign_keys.splice(fkIndex, 1)
  return true
}
