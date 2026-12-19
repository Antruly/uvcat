<script setup>
import { computed, reactive, ref, onMounted, onBeforeUnmount, watch } from 'vue'
import { S, connById, ensureOpen, refreshConnTree, toast, askConfirm } from '../store'
import { api, enc } from '../api'
import { highlightSQL } from '../query'
import * as D from '../design'
import { normalizePgDefault, pgCanonicalIndexMethod, pgIndexMethodSQL, pgIsAutoIncColumn, pgIsIntegerType, pgIsSerialType, pgNeedsMethodRebuild } from './design/pg'
import { oracleCanonicalIndexMethod, oracleNeedsIndexMethodRebuild, oraclePrimaryName } from './design/oracle'
import { sqlserverCanonicalIndexMethod, sqlserverCommentSQL, sqlserverNeedsIndexMethodRebuild } from './design/sqlserver'
import { sqliteCanonicalIndexMethod, sqliteNeedsRebuild, sqliteStripSchema } from './design/sqlite'

const props = defineProps({ tab: Object })
const emit = defineEmits(['close'])
const tab = props.tab
const isNewTable = computed(() => !!tab._newTable)
const loading = ref(true)
const loadError = ref('')
const engine = ref(D.normDesignEngine(tab.engine || 'mysql'))
const engName = computed(() => D.DESIGN_ENGINE_NAMES[engine.value] || engine.value)
const schema = ref(tab.dbName || '')
const database = ref(tab.database || '')
const dbq = computed(() => database.value ? D.designQIdent('sqlserver', database.value) + '.' : '')
const catalog = computed(() => D.typeCatalog(engine.value))
const colState = ref(null)
const idxState = ref(null)
const fkState = ref(null)
const renames = reactive({})
const initialPkName = ref('')
const initialDdl = ref('')
const ddlError = ref('')
const charsets = ref([])
const chars = ref([])
const columnExtrasError = ref('')
const pgIdxConstraints = ref({})

const editingCol = ref(null) // null | 'new' | index
const editDraft = reactive({ name: '', typeBase: '', typeLen: '', unsigned: false, zerofill: false, notNull: false, pk: false, autoInc: false, def: '', comment: '', charset: '', collation: '' })
const colErr = ref('')

const idxForm = reactive({ open: false, mode: 'add', origName: null, name: '', cols: [], unique: false, method: '' })
const idxErr = ref('')
const fkForm = reactive({ open: false, mode: 'add', origName: null, name: '', columns: [], refSchema: '', refTable: '', refColumns: [], onUpdate: '', onDelete: '' })
const fkErr = ref('')
const refTables = ref([])
const refColumns = ref([])
const refBusy = ref(false)

const previewState = reactive({ loading: false, error: '', sql: '', warnings: [], rebuilt: false })
const applying = ref(false)
const applyError = ref('')
const appliedMsg = ref('')
let previewTimer = null
let previewSeq = 0

const conn = computed(() => connById(tab.connId))
const stateKey = computed(() => isNewTable.value ? ('new-' + tab.id) : D.designStateKey(engine.value, schema.value || '', tab.name))
const cols = computed(() => (colState.value ? colState.value.current : []))
const idxs = computed(() => (idxState.value ? idxState.value.current.filter(x => !x.primary) : []))
const fks = computed(() => (fkState.value ? fkState.value.current : []))
const methods = computed(() => {
  const t = catalog.value.index_types || []
  return (t.length ? t : (D.DESIGN_INDEX_METHODS[engine.value] || ['BTREE'])).slice()
})
const pkCols = computed(() => cols.value.filter(c => c.pk).map(c => c.name))
const primaryName = computed(() => {
  if (isNewTable.value) {
    const tn = String(tab.name || '').trim() || 'new_table'
    return engine.value === 'mongo' ? '_id_' : (engine.value === 'postgres' ? tn + '_pkey' : (engine.value === 'oracle' ? oraclePrimaryName(tn) : 'PRIMARY'))
  }
  return initialPkName.value || (engine.value === 'mongo' ? '_id_' : (engine.value === 'postgres' ? tab.name + '_pkey' : (engine.value === 'oracle' ? oraclePrimaryName(tab.name) : 'PRIMARY')))
})
const draftTypeFull = computed(() => {
  const base = String(editDraft.typeBase || '').trim()
  const len = String(editDraft.typeLen || '').trim()
  if (!base) return ''
  const full = D.joinColType(base, len)
  return isMy.value ? D.parseMyType(D.colTypeFor(engine.value, full)).type : D.colTypeFor(engine.value, full)
})
const collationOptions = computed(() => {
  const out = []
  const seen = new Set()
  charsets.value.forEach(cs => {
    const c = cs && cs.default_collation
    if (c && !seen.has(c)) { seen.add(c); out.push(c) }
  })
  charsets.value.forEach(cs => {
    const c = cs && cs.charset ? cs.charset + '_bin' : ''
    if (c && !seen.has(c)) { seen.add(c); out.push(c) }
  })
  return out
})
const fkHint = computed(() => {
  if (!fkForm.open || !(isMy.value || isPg.value || isOracle.value || isSqlServer.value)) return ''
  return D.foreignKeyAddSQL(engine.value, schema.value, tab.name, {
    name: fkForm.name || 'fk_name',
    columns: fkForm.columns.length ? fkForm.columns : ['col'],
    ref_schema: fkForm.refSchema || schema.value,
    ref_table: fkForm.refTable || 'ref_table',
    ref_columns: fkForm.refColumns.length ? fkForm.refColumns : ['id'],
    on_delete: fkForm.onDelete,
    on_update: fkForm.onUpdate
  })
})
const primaryRow = computed(() => {
  if (!pkCols.value.length && engine.value !== 'mongo') return null
  const list = engine.value === 'mongo' && !pkCols.value.length ? ['_id'] : pkCols.value
  return { name: engine.value === 'mongo' ? '_id_' : primaryName.value, cols: list, unique: true, primary: true, method: '' }
})
const fkCount = computed(() => fks.value.length)
const idxCount = computed(() => idxs.value.length + (primaryRow.value ? 1 : 0))
const typeBases = computed(() => {
  const set = new Set()
  ;(catalog.value.column_types || []).forEach(t => set.add(isPg.value ? t : D.splitColType(t).base))
  cols.value.forEach(c => { const b = isPg.value ? c.type : D.splitColType(c.type).base; if (b) set.add(b) })
  return Array.from(set)
})
const idxSummary = computed(() => {
  const all = (primaryRow.value ? [primaryRow.value] : []).concat(idxs.value)
  return all.map(ix => ix.name + ' (' + (ix.cols || []).join(', ') + ')').join(' · ')
})
const isMy = computed(() => engine.value === 'mysql' || engine.value === 'mariadb')
const isPg = computed(() => engine.value === 'postgres')
const isOracle = computed(() => engine.value === 'oracle')
const isSqlServer = computed(() => engine.value === 'sqlserver')
const isSqlite = computed(() => engine.value === 'sqlite')
const supportsNewAutoInc = computed(() => isMy.value || isPg.value || isOracle.value)

function truthyNullable(v) {
  const s = String(v == null ? '' : v).trim().toUpperCase()
  if (s === '') return false
  return s === 'NO' || s === 'N' || s === 'FALSE' || s === '0'
}
function isAutoIncCol(c) {
  if (isPg.value) return pgIsAutoIncColumn(c)
  const extra = String(c.extra || '').toLowerCase()
  const dflt = String(c.default == null ? '' : c.default).toLowerCase()
  // MySQL 8 的 DEFAULT_GENERATED / STORED GENERATED 都不是自增；只有 AUTO_INCREMENT 才是
  if (isMy.value) return extra.includes('auto_increment')
  return extra.includes('auto_increment') || extra.includes('identity') || extra.includes('generated') || dflt.includes('nextval')
}
function cleanDefault(c, autoInc) {
  if (autoInc) return ''
  let d = c.default == null ? '' : String(c.default)
  if (d === 'NULL' && truthyNullable(c.nullable) === false && false) d = ''
  return d
}
function cellStr(v) {
  if (v == null) return ''
  const s = String(v)
  return s === '\\N' || s.toUpperCase() === 'NULL' ? '' : s
}
function mapRowsByName(j) {
  const rows = (j && j.rows) || []
  const names = ((j && j.columns) || []).map(c => typeof c === 'string' ? c : c.name)
  const out = []
  rows.forEach(r => {
    const o = {}
    names.forEach((n, i) => { o[String(n).toLowerCase()] = r[i] })
    out.push(o)
  })
  return out
}

async function loadColumnExtras(cid, tableName, colsList) {
  columnExtrasError.value = ''
  if (!isMy.value && !isPg.value) return
  try {
    let sql = ''
    if (isMy.value) {
      const qs = s => "'" + String(s).replace(/\\/g, '\\\\').replace(/'/g, "''") + "'"
      sql = 'SELECT COLUMN_NAME, CHARACTER_SET_NAME, COLLATION_NAME FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = ' + qs(schema.value) + ' AND TABLE_NAME = ' + qs(tableName) + ' ORDER BY ORDINAL_POSITION'
    } else if (isPg.value) {
      const qs = s => "'" + String(s).replace(/'/g, "''") + "'"
      sql = 'SELECT a.attname, COALESCE(col.collname, \'\') FROM pg_attribute a JOIN pg_class c ON c.oid = a.attrelid JOIN pg_namespace n ON n.oid = c.relnamespace LEFT JOIN pg_collation col ON col.oid = a.attcollation WHERE n.nspname = ' + qs(schema.value) + ' AND c.relname = ' + qs(tableName) + ' AND a.attnum > 0 AND NOT a.attisdropped ORDER BY a.attnum'
    }
    if (!sql) return
    const j = await api('/api/query', { method: 'POST', body: { connection_id: cid, sql } })
    if (!j || j.ok === false) { columnExtrasError.value = (j && j.error) || '读取字符集/排序规则失败'; return }
    const rows = mapRowsByName(j)
    const map = {}
    rows.forEach(o => {
      const name = o['column_name'] != null ? o['column_name'] : o['attname']
      if (name == null) return
      map[String(name)] = {
        charset: cellStr(o['character_set_name']),
        collation: cellStr(o['collation_name']) || cellStr(o['coalesce'])
      }
    })
    colsList.forEach(c => {
      const hit = map[c.name]
      if (hit) {
        if (isMy.value) { c.charset = hit.charset; c.collation = hit.collation }
        else if (isPg.value) { c.collation = hit.collation }
      }
    })
    // 同步到 initial，避免把仅从元数据补取的字符集/排序规则当成用户改动
    const st = colState.value
    if (st) {
      st.initial.forEach(c => {
        const hit = map[c.name]
        if (hit) {
          if (isMy.value) { c.charset = hit.charset; c.collation = hit.collation }
          else if (isPg.value) { c.collation = hit.collation }
        }
      })
    }
  } catch (e) { columnExtrasError.value = e.message || String(e) }
}

async function loadCharsets(cid) {
  if (!isMy.value) return
  try {
    const j = await api('/api/meta/charsets?' + enc({ connection_id: cid }))
    if (j && j.ok !== false && Array.isArray(j.charsets)) charsets.value = j.charsets
  } catch (e) { /* 可选元数据 */ }
}

function initFromMeta(rawCols, rawIdx, rawFks, extrasMap, force) {
  const key = stateKey.value
  const existing = D.colsStore[key] && D.idxStore[key] && D.fkStore[key]
  if (existing && !force) {
    colState.value = D.colsStore[key]
    idxState.value = D.idxStore[key]
    fkState.value = D.fkStore[key]
    const meta = D.designMeta[key]
    if (meta) { initialPkName.value = meta.primaryName || ''; initialDdl.value = meta.ddl || ''; ddlError.value = meta.ddlError || '' }
    return
  }
  const initCols = rawCols.map(c => {
    const ex = (extrasMap && extrasMap[c.name]) || {}
    const rawType = c.column_type || c.data_type || ''
    const myType = isMy.value ? D.parseMyType(rawType) : null
    const displayType = myType ? myType.type : ((isOracle.value || isSqlServer.value) ? D.colTypeFor(engine.value, rawType) : rawType)
    const rawDef = cleanDefault(c, isAutoIncCol(c))
    let normDef = isMy.value ? D.normalizeMyDefault(rawDef) : (isPg.value ? normalizePgDefault(rawDef) : String(rawDef == null ? '' : rawDef).trim())
    if (isOracle.value && /^NULL$/i.test(normDef)) normDef = ''
    const obj = {
      name: c.name,
      type: displayType,
      pk: c.key === 'PRI' || c.key === 'PK' || c.key === 'pkey' || c.key === 'PRIMARY',
      notNull: (c.key === 'PRI' || c.key === 'PK' || c.key === 'pkey' || c.key === 'PRIMARY') || truthyNullable(c.nullable),
      def: normDef,
      comment: (ex.comment !== undefined && ex.comment !== null && String(ex.comment) !== '') ? String(ex.comment) : String(c.comment || ''),
      autoInc: isAutoIncCol(c),
      charset: ex.charset || '',
      collation: ex.collation || ''
    }
    if (isMy.value) { obj.unsigned = !!(c.unsigned || myType.unsigned); obj.zerofill = !!(c.zerofill || myType.zerofill) }
    return obj
  })
  const rows = rawIdx || []
  const by = {}
  rows.forEach(r => {
    const nm = r.name
    if (!by[nm]) by[nm] = { name: nm, cols: [], unique: !!r.unique, primary: false, method: r.type || r.index_type || '' }
    if (r.column !== undefined && r.column !== null && r.column !== '') by[nm].cols.push({ col: r.column, seq: Number(r.seq) || 0 })
    if (String(nm).toUpperCase() === 'PRIMARY') by[nm].primary = true
  })
  const pkNames = initCols.filter(c => c.pk).map(c => c.name)
  const idxList = Object.values(by).map(x => {
    x.cols.sort((a, b) => a.seq - b.seq)
    x.cols = x.cols.map(c => c.col)
    const isPkCols = x.unique && pkNames.length && x.cols.join('\u0001') === pkNames.join('\u0001')
    if (x.primary || isPkCols) { x.primary = true; initialPkName.value = x.name; x.method = '' }
    else if (isPg.value && x.method) x.method = pgCanonicalIndexMethod(x.method, methods.value)
    else if (isOracle.value) x.method = oracleCanonicalIndexMethod(x.method, methods.value)
    else if (isSqlServer.value) x.method = sqlserverCanonicalIndexMethod(x.method, methods.value)
    else if (isSqlite.value) x.method = sqliteCanonicalIndexMethod(x.method, methods.value)
    return x
  })
  const prim = idxList.find(x => x.primary)
  if (prim) initialPkName.value = prim.name
  else if (pkNames.length) initialPkName.value = engine.value === 'postgres' ? tab.name + '_pkey' : (engine.value === 'oracle' ? oraclePrimaryName(tab.name) : 'PRIMARY')
  const nonPrimary = idxList.filter(x => !x.primary).map(x => ({ name: x.name, cols: x.cols, unique: !!x.unique, primary: false, method: x.method || '' }))
  const fkRows = rawFks || []
  const fkMap = {}
  const fkOrder = []
  fkRows.forEach(r => {
    const key2 = [r.name, r.ref_schema || '', r.ref_table || '', r.on_update || '', r.on_delete || ''].join('|')
    if (!fkMap[key2]) {
      fkMap[key2] = { name: r.name, columns: [], ref_schema: r.ref_schema || '', ref_table: r.ref_table || '', ref_columns: [], on_update: r.on_update || '', on_delete: r.on_delete || '' }
      fkOrder.push(key2)
    }
    if (r.column) fkMap[key2].columns.push(r.column)
    if (r.ref_column) fkMap[key2].ref_columns.push(r.ref_column)
  })
  const fkList = fkOrder.map(k => fkMap[k])
  D.resetDesignStates(key, initCols, nonPrimary, fkList)
  colState.value = D.colsStore[key]
  idxState.value = D.idxStore[key]
  fkState.value = D.fkStore[key]
  renames && Object.keys(renames).forEach(k => delete renames[k])
  D.designMeta[key] = { primaryName: initialPkName.value || '', ddl: initialDdl.value || '', ddlError: ddlError.value || '' }
}

function newTableDefaultRawCols() {
  const eng = D.normDesignEngine(engine.value)
  const idType = eng === 'postgres' ? 'integer' : (eng === 'sqlserver' ? 'int' : (eng === 'oracle' ? 'NUMBER' : (eng === 'sqlite' ? 'INTEGER' : 'int')))
  const nameType = eng === 'postgres' ? 'character varying(64)' : (eng === 'sqlserver' ? 'nvarchar(64)' : (eng === 'oracle' ? 'VARCHAR2(64)' : (eng === 'sqlite' ? 'TEXT' : 'varchar(64)')))
  const autoExtra = (eng === 'mysql' || eng === 'mariadb') ? 'auto_increment' : 'generated'
  return [
    { name: 'id', column_type: idType, key: 'PRI', nullable: 'NO', default: '', extra: autoExtra, comment: '' },
    { name: 'name', column_type: nameType, key: '', nullable: 'YES', default: '', extra: '', comment: '' }
  ]
}
async function initNewTableDesign() {
  const c0 = conn.value
  if (!c0) throw new Error('连接不存在')
  engine.value = D.normDesignEngine(tab.engine || c0.db)
  const treeDb = (S.treeCurDb && S.treeCurDb.connId === c0.id) ? S.treeCurDb.name : ''
  let sch0 = tab.dbName || ''
  if (engine.value === 'postgres') {
    if (!sch0 || sch0 === c0.dbname) sch0 = treeDb || 'public'
  } else if (engine.value === 'sqlite') {
    if (!sch0 || sch0 === c0.dbname) sch0 = treeDb || 'main'
  } else if (engine.value === 'sqlserver') {
    if (!sch0 || sch0 === c0.dbname) sch0 = 'dbo'
  } else if (!sch0) {
    sch0 = treeDb || c0.dbname || ''
  }
  schema.value = sch0
  initialDdl.value = ''
  ddlError.value = ''
  initialPkName.value = ''
  initFromMeta(newTableDefaultRawCols(), [], [], null, true)
  const cid = await ensureOpen(c0)
  await loadCharsets(cid)
}

async function loadMeta(force) {
  loading.value = true; loadError.value = ''; applyError.value = ''; appliedMsg.value = ''
  columnExtrasError.value = ''; pgIdxConstraints.value = {}
  const c0 = conn.value
  try {
    if (!c0) throw new Error('连接不存在')
    if (isNewTable.value) { await initNewTableDesign(); return }
    const eng0 = D.normDesignEngine(tab.engine || c0.db)
    engine.value = eng0
    const treeDb = (S.treeCurDb && S.treeCurDb.connId === c0.id) ? S.treeCurDb.name : ''
    let sch0 = tab.dbName || ''
    if (eng0 === 'postgres') {
      // PostgreSQL 的 schema 是命名空间（如 public），不能落回连接默认库名
      if (!sch0 || sch0 === c0.dbname) sch0 = treeDb || 'public'
    } else if (eng0 === 'sqlite') {
      // SQLite 无 schema 前缀，连接元数据默认走 main
      if (!sch0 || sch0 === c0.dbname) sch0 = treeDb || 'main'
    } else if (eng0 === 'sqlserver') {
      // SQL Server：database 是库，schema 是库内命名空间（默认 dbo）
      if (!sch0 || sch0 === c0.dbname) sch0 = 'dbo'
    } else if (!sch0) {
      sch0 = treeDb || c0.dbname || ''
    }
    schema.value = sch0
    const cid = await ensureOpen(c0)
    if (engine.value === 'mongo') {
      const j = await api('/api/mongo/find', { method: 'POST', body: { connection_id: cid, collection: tab.name, limit: 5 } })
      const docs = (j && (j.documents || j.docs)) || []
      const keys = []
      docs.forEach(d => { if (d && typeof d === 'object') Object.keys(d).forEach(k => { if (!keys.includes(k)) keys.push(k) }) })
      if (!keys.length) keys.push('_id')
      const rawCols = keys.map((k, i) => ({ name: k, column_type: k === '_id' ? 'ObjectId' : 'String', key: i === 0 ? 'PRI' : '', nullable: 'YES', default: '', extra: '', comment: '' }))
      const ij = await api('/api/mongo/indexes?' + enc({ connection_id: cid, collection: tab.name })).catch(() => ({}))
      const list = (ij && (ij.indexes || ij.index)) || []
      const rawIdx = []
      list.forEach(ix => {
        const keys2 = Object.keys(ix.key || {})
        const cols = keys2.length ? keys2 : (ix.columns || []).slice()
        const nm = ix.name || '_id_'
        cols.forEach((c, i) => rawIdx.push({ name: nm, unique: !!ix.unique || nm === '_id_', column: c, seq: i + 1, index_type: nm === '_id_' ? '' : 'ASC' }))
      })
      initFromMeta(rawCols, rawIdx, [], null, force)
      initialDdl.value = '// MongoDB 无固定 DDL；字段来自集合样本文档'
      return
    }
    const base = { connection_id: cid, database: database.value, schema: schema.value, table: tab.name }
    const [cj, ij, fj, dj] = await Promise.all([
      api('/api/meta/columns?' + enc(base)),
      api('/api/meta/indexes?' + enc(base)),
      api('/api/meta/foreign_keys?' + enc(base)).catch(e => ({ ok: false, error: e.message || String(e) })),
      api('/api/meta/ddl?' + enc(base)).catch(e => ({ ok: false, error: e.message || String(e) }))
    ])
    if (!cj || cj.ok === false) throw new Error((cj && cj.error) || '读取字段失败')
    if (!ij || ij.ok === false) throw new Error((ij && ij.error) || '读取索引失败')
    if (dj && dj.ok !== false && dj.ddl) { initialDdl.value = dj.ddl; ddlError.value = '' }
    else { initialDdl.value = ''; ddlError.value = (dj && dj.error) || '读取表定义失败' }
    if (force) initialPkName.value = ''
    const rawCols = cj.columns || []
    // 可选：读取字符集/排序规则（MySQL / PostgreSQL）与 PG 约束索引映射
    let extras = null
    if (isMy.value || isPg.value) {
      try {
        const qs = s => "'" + String(s).replace(/\\/g, '\\\\').replace(/'/g, "''") + "'"
        let sql = ''
        if (isMy.value) sql = 'SELECT COLUMN_NAME, CHARACTER_SET_NAME, COLLATION_NAME FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = ' + qs(schema.value) + ' AND TABLE_NAME = ' + qs(tab.name) + ' ORDER BY ORDINAL_POSITION'
        else sql = 'SELECT a.attname, COALESCE(col.collname, \'\') FROM pg_attribute a JOIN pg_class c ON c.oid = a.attrelid JOIN pg_namespace n ON n.oid = c.relnamespace LEFT JOIN pg_collation col ON col.oid = a.attcollation WHERE n.nspname = ' + qs(schema.value) + ' AND c.relname = ' + qs(tab.name) + ' AND a.attnum > 0 AND NOT a.attisdropped ORDER BY a.attnum'
        const qj = await api('/api/query', { method: 'POST', body: { connection_id: cid, sql } })
        if (qj && qj.ok !== false) {
          extras = {}
          mapRowsByName(qj).forEach(o => {
            const nm = o['column_name'] != null ? o['column_name'] : o['attname']
            if (nm == null) return
            extras[String(nm)] = {
              charset: cellStr(o['character_set_name']),
              collation: cellStr(o['collation_name']) || cellStr(o['coalesce'])
            }
          })
        } else if (qj && qj.error) {
          columnExtrasError.value = qj.error
        }
        if (isPg.value) {
          const csql = 'SELECT i.relname AS index_name, con.conname AS constraint_name FROM pg_constraint con JOIN pg_class i ON i.oid = con.conindid JOIN pg_namespace n ON n.oid = i.relnamespace WHERE n.nspname = ' + qs(schema.value) + " AND con.contype IN ('p','u')"
          const cj2 = await api('/api/query', { method: 'POST', body: { connection_id: cid, sql: csql } })
          if (cj2 && cj2.ok !== false) {
            const cmap = {}
            mapRowsByName(cj2).forEach(o => {
              const ix = o['index_name'] != null ? String(o['index_name']) : ''
              const cn = o['constraint_name'] != null ? String(o['constraint_name']) : ''
              if (ix && cn) cmap[ix] = cn
            })
            pgIdxConstraints.value = cmap
          }
        }
      } catch (e) { /* 忽略可选扩展元数据 */ }
    }
    // SQL Server 列注释存于扩展属性 MS_Description，/api/meta/columns 未返回；通过真实查询补齐
    if (isSqlServer.value) {
      try {
        const qs = s => "'" + String(s).replace(/'/g, "''") + "'"
        const p = dbq.value
        const sql = 'SELECT c.name AS column_name, CAST(ep.value AS NVARCHAR(MAX)) AS comment ' +
          'FROM ' + p + 'sys.columns c JOIN ' + p + 'sys.objects o ON o.object_id = c.object_id ' +
          'JOIN ' + p + 'sys.schemas s ON s.schema_id = o.schema_id ' +
          'LEFT JOIN ' + p + 'sys.extended_properties ep ON ep.major_id = c.object_id AND ep.minor_id = c.column_id ' +
          "AND ep.class = 1 AND ep.name = N'MS_Description' " +
          'WHERE s.name = ' + qs(schema.value) + ' AND o.name = ' + qs(tab.name) + ' ORDER BY c.column_id'
        const qj = await api('/api/query', { method: 'POST', body: { connection_id: cid, sql } })
        if (qj && qj.ok !== false) {
          extras = extras || {}
          mapRowsByName(qj).forEach(o => {
            const nm = o['column_name']
            if (nm == null) return
            const key = String(nm)
            extras[key] = Object.assign(extras[key] || {}, { comment: cellStr(o['comment']) })
          })
        }
      } catch (e) { /* 可选扩展元数据 */ }
    }
    initFromMeta(rawCols, (ij && ij.indexes) || [], (fj && fj.ok !== false && (fj.foreign_keys || fj.list)) || [], extras, force)
    await loadCharsets(cid)
  } catch (e) {
    loadError.value = e.message || String(e)
  } finally {
    loading.value = false
  }
}

function typeOptions(cur) {
  const list = (catalog.value.column_types || []).slice()
  let c = String(cur == null ? '' : cur).trim()
  if (c && isMy.value) c = D.parseMyType(c).type
  if (c) {
    if (isPg.value) {
      // 当前列旧类型（如 character varying(64) / jsonb）不在目录里时插到最前并保持选中
      if (!list.includes(c)) list.unshift(c)
    } else {
      const idx = list.findIndex(t => String(t).toLowerCase() === c.toLowerCase())
      if (idx < 0) list.unshift(c)
      else if (list[idx] !== c) list[idx] = c
    }
  }
  return list
}
function colDisplayType(c) {
  if (!c) return ''
  return isMy.value ? D.formatMyType(c.type, c.unsigned, c.zerofill) : c.type
}
function colDisplayBase(c) { return D.splitColType(colDisplayType(c)).base }
function colDisplayLen(c) { return D.splitColType(colDisplayType(c)).len }
function onTypeSelectChange(val) {
  const sp = D.splitColType(val)
  editDraft.typeBase = sp.base
  editDraft.typeLen = sp.len
  if (isPg.value && pgIsSerialType(val)) editDraft.autoInc = true
  colErr.value = ''
}
function onCharsetChange() {
  const hit = charsets.value.find(cs => cs.charset === editDraft.charset)
  editDraft.collation = hit && hit.default_collation ? hit.default_collation : ''
}
function defaultNewCol() {
  const list = catalog.value.column_types || []
  const prefs = isOracle.value ? [/^VARCHAR2\(64\)$/i, /VARCHAR2/i]
    : isSqlServer.value ? [/^NVARCHAR\(64\)$/i, /NVARCHAR/i, /VARCHAR/i]
      : [/^VARCHAR\(64\)$/i, /VARCHAR/i]
  let pick = null
  for (const re of prefs) { pick = list.find(t => re.test(t)); if (pick) break }
  if (!pick) pick = list[0] || 'VARCHAR(64)'
  const sp = D.splitColType(isMy.value ? D.parseMyType(pick).type : pick)
  return { base: sp.base, len: sp.len }
}
function onTypeBaseChange() {
  const b = String(editDraft.typeBase || '').trim()
  const cands = (catalog.value.column_types || []).filter(t => D.splitColType(t).base.toLowerCase() === b.toLowerCase())
  if (cands.length && !String(editDraft.typeLen || '').trim()) {
    const sp = D.splitColType(cands[0])
    if (sp.len) editDraft.typeLen = sp.len
  }
}

function startAddCol() {
  const d = defaultNewCol()
  editingCol.value = 'new'; colErr.value = ''
  Object.assign(editDraft, {
    name: '', typeBase: d.base, typeLen: d.len, unsigned: false, zerofill: false, notNull: false, pk: false, autoInc: false,
    def: '', comment: '', charset: '', collation: ''
  })
}
function startEditCol(i) {
  const c = cols.value[i]; if (!c) return
  const parsed = isMy.value ? D.parseMyType(c.type) : { type: c.type, unsigned: false, zerofill: false }
  const sp = D.splitColType(parsed.type)
  editingCol.value = i; colErr.value = ''
  Object.assign(editDraft, {
    name: c.name, typeBase: sp.base, typeLen: sp.len,
    unsigned: isMy.value ? !!(c.unsigned || parsed.unsigned) : false,
    zerofill: isMy.value ? !!(c.zerofill || parsed.zerofill) : false,
    notNull: !!c.notNull, pk: !!c.pk,
    autoInc: !!c.autoInc, def: c.def || '', comment: c.comment || '',
    charset: c.charset || '', collation: c.collation || ''
  })
}
function cancelEditCol() { editingCol.value = null; colErr.value = '' }

function colDraftValid() {
  colErr.value = ''
  const nm = String(editDraft.name || '').trim()
  if (!nm) { colErr.value = '请输入字段名'; return false }
  if (!/^[A-Za-z_][A-Za-z0-9_]*$/.test(nm)) { colErr.value = '字段名需以字母或下划线开头，只能包含字母、数字、下划线'; return false }
  if (!String(editDraft.typeBase || '').trim()) { colErr.value = '请输入字段类型，如 VARCHAR(64)'; return false }
  const meName = editingCol.value === 'new' ? null : cols.value[editingCol.value].name
  const dup = cols.value.find(c => c.name.toLowerCase() === nm.toLowerCase() && c.name !== meName)
  if (dup) { colErr.value = '已存在同名字段：' + dup.name; return false }
  return true
}
function originalNameForCurrent(name) {
  if (!colState.value) return null
  if (colState.value.initial.some(c => c.name === name)) return name
  for (const k of Object.keys(renames)) if (renames[k] === name) return k
  return null
}
function saveCol() {
  if (editingCol.value === null || editingCol.value === undefined) return
  if (!colDraftValid()) return
  const nm = String(editDraft.name).trim()
  let base = String(editDraft.typeBase || '').trim()
  let len = String(editDraft.typeLen || '').trim()
  if (base.includes('(') || base.includes(')')) {
    const sp = D.splitColType(base)
    base = sp.base
    if (!len) len = sp.len
  }
  let fullType = D.joinColType(D.colTypeFor(engine.value, base), len)
  if (isMy.value) fullType = D.parseMyType(fullType).type
  const rawDef = String(editDraft.def || '').trim()
  let autoIncVal = !!editDraft.autoInc
  if (isPg.value) {
    if (pgIsSerialType(fullType)) autoIncVal = true
    if (autoIncVal && !pgIsSerialType(fullType) && !pgIsIntegerType(fullType)) {
      colErr.value = 'PostgreSQL 自增字段需使用 SERIAL/BIGSERIAL 或整数类型（SMALLINT/INTEGER/BIGINT）'
      return
    }
  }
  const obj = {
    name: nm, type: fullType,
    pk: !!editDraft.pk,
    notNull: !!editDraft.notNull || !!editDraft.pk,
    autoInc: autoIncVal,
    def: isMy.value ? D.normalizeMyDefault(rawDef) : (isPg.value ? normalizePgDefault(rawDef) : rawDef),
    comment: String(editDraft.comment || '').trim(),
    charset: isMy.value ? String(editDraft.charset || '').trim() : '',
    collation: (isMy.value || isPg.value) ? String(editDraft.collation || '').trim() : ''
  }
  if (isMy.value) {
    obj.unsigned = !!editDraft.unsigned
    obj.zerofill = !!editDraft.zerofill
  }
  if (editingCol.value === 'new') {
    colState.value.current.push(obj)
    toast('已添加字段 ' + nm + '（应用更改后生效）', 'i-plus')
  } else {
    const old = cols.value[editingCol.value]
    if (old.name !== nm) {
      const orig = originalNameForCurrent(old.name)
      if (orig) {
        if (nm === orig) delete renames[orig]
        else renames[orig] = nm
      }
      idxState.value.current.forEach(ix => { ix.cols = (ix.cols || []).map(x => x === old.name ? nm : x) })
      fkState.value.current.forEach(fk => { fk.columns = (fk.columns || []).map(x => x === old.name ? nm : x) })
      idxForm.cols = (idxForm.cols || []).map(x => x === old.name ? nm : x)
    }
    colState.value.current[editingCol.value] = obj
    toast('已更新字段 ' + old.name + (old.name !== nm ? ' → ' + nm : '') + '（应用更改后生效）', 'i-check')
  }
  editingCol.value = null; colErr.value = ''
}
function deleteCol(i) {
  const c = cols.value[i]; if (!c) return
  if (c.pk) { toast('主键字段不可删除；请先在字段编辑中取消主键标记', 'i-x'); return }
  const orig = originalNameForCurrent(c.name)
  if (orig && renames[orig]) delete renames[orig]
  colState.value.current.splice(i, 1)
  idxState.value.current = idxState.value.current.filter(ix => {
    ix.cols = (ix.cols || []).filter(x => x !== c.name)
    return (ix.cols || []).length > 0
  })
  fkState.value.current = fkState.value.current.filter(fk => {
    fk.columns = (fk.columns || []).filter(x => x !== c.name)
    if (!fk.columns.length) return false
    if (fk.ref_columns && fk.ref_columns.length > fk.columns.length) fk.ref_columns = fk.ref_columns.slice(0, fk.columns.length)
    return fk.columns.length && fk.ref_columns.length === fk.columns.length
  })
  editingCol.value = null; colErr.value = ''
  toast('已删除字段 ' + c.name + '（应用更改后生效）', 'i-x')
}

/* ---------- 索引 ---------- */
function openIdxModal(mode, ix) {
  idxErr.value = ''
  if (mode === 'add') Object.assign(idxForm, { open: true, mode: 'add', origName: null, name: '', cols: [], unique: false, method: methods.value[0] || '' })
  else Object.assign(idxForm, { open: true, mode: 'edit', origName: ix.name, name: ix.name, cols: (ix.cols || []).slice(), unique: !!ix.unique, method: ix.method || methods.value[0] || '' })
}
function closeIdxModal() { idxForm.open = false; idxErr.value = '' }
function formColsOrdered() { return cols.value.filter(c => idxForm.cols.includes(c.name)).map(c => c.name) }
const idxHint = computed(() => {
  if (!idxForm.open) return ''
  const ordered = formColsOrdered()
  return D.indexCreateSQL(engine.value, schema.value, tab.name, { name: idxForm.name || 'idx_name', cols: ordered.length ? ordered : ['col'], unique: !!idxForm.unique, method: idxForm.method })
})
function toggleFormCol(name, checked) {
  if (checked) { if (!idxForm.cols.includes(name)) idxForm.cols.push(name) }
  else idxForm.cols = idxForm.cols.filter(x => x !== name)
  idxErr.value = ''
}
function validateIdxForm() {
  idxErr.value = ''
  const nm = String(idxForm.name || '').trim()
  if (!nm) { idxErr.value = '请输入索引名称'; return false }
  if (!/^[A-Za-z_][A-Za-z0-9_$-]*$/.test(nm)) { idxErr.value = '索引名称需以字母或下划线开头，只能包含字母、数字、_、$、-'; return false }
  const reserved = engine.value === 'mongo' ? '_id_' : 'PRIMARY'
  if (nm.toUpperCase() === reserved.toUpperCase() && idxForm.mode === 'add') { idxErr.value = reserved + ' 为主键索引保留名称，请换一个名称'; return false }
  const dup = idxs.value.find(x => x.name.toLowerCase() === nm.toLowerCase() && x.name !== idxForm.origName)
  if (dup) { idxErr.value = '已存在同名索引：' + dup.name; return false }
  if (!formColsOrdered().length) { idxErr.value = '请至少勾选一个索引列'; return false }
  return true
}
function saveIdxForm() {
  if (!validateIdxForm()) return
  const nm = String(idxForm.name).trim()
  const obj = { name: nm, cols: formColsOrdered(), unique: !!idxForm.unique, primary: false, method: idxForm.method || methods.value[0] || '' }
  if (idxForm.mode === 'add') {
    idxState.value.current.push(obj)
    toast('已添加索引 ' + nm + '（应用更改后生效）', 'i-check')
  } else {
    const oldName = idxForm.origName
    idxState.value.current = idxState.value.current.map(x => x.name === oldName ? obj : x)
    toast('已更新索引 ' + oldName + (nm !== oldName ? ' → ' + nm : '') + '（应用更改后生效）', 'i-check')
  }
  closeIdxModal()
}
function deleteIdx(ix) {
  if (!ix || ix.primary) return
  idxState.value.current = idxState.value.current.filter(x => x.name !== ix.name)
  if (idxForm.open && idxForm.origName === ix.name) closeIdxModal()
  toast('已删除索引 ' + ix.name + '（应用更改后生效）', 'i-x')
}

/* ---------- 外键 ---------- */
async function loadRefTables() {
  const c0 = conn.value; if (!c0) return
  try {
    const cid = await ensureOpen(c0)
    const j = await api('/api/meta/tables?' + enc({ connection_id: cid, database: database.value, schema: fkForm.refSchema || schema.value }))
    refTables.value = (j && j.tables || []).map(x => typeof x === 'string' ? x : x.name).filter(Boolean)
  } catch (e) { refTables.value = [] }
}
function onRefSchemaChange(e) {
  fkForm.refSchema = e.target.value
  fkForm.refColumns = []
  loadRefTables().then(() => { if (fkForm.refTable) loadRefColumns() })
}
function onRefTableChange(e) {
  fkForm.refTable = e.target.value
  fkForm.refColumns = []
  loadRefColumns()
}
async function loadRefColumns() {
  refColumns.value = []
  const c0 = conn.value; if (!c0 || !fkForm.refTable) return
  refBusy.value = true
  try {
    const cid = await ensureOpen(c0)
    const j = await api('/api/meta/columns?' + enc({ connection_id: cid, database: database.value, schema: fkForm.refSchema || schema.value, table: fkForm.refTable }))
    if (j && j.ok !== false) refColumns.value = (j.columns || []).map(x => typeof x === 'string' ? x : x.name).filter(Boolean)
  } catch (e) { fkErr.value = e.message || String(e) }
  finally { refBusy.value = false }
}
function openFkModal(mode, fk) {
  fkErr.value = ''
  if (mode === 'add') Object.assign(fkForm, { open: true, mode: 'add', origName: null, name: '', columns: [], refSchema: schema.value, refTable: '', refColumns: [], onUpdate: '', onDelete: '' })
  else Object.assign(fkForm, { open: true, mode: 'edit', origName: fk.name, name: fk.name, columns: (fk.columns || []).slice(), refSchema: fk.ref_schema || schema.value, refTable: fk.ref_table || '', refColumns: (fk.ref_columns || []).slice(), onUpdate: fk.on_update || '', onDelete: fk.on_delete || '' })
  loadRefTables().then(() => { if (fkForm.refTable) loadRefColumns() })
}
function closeFkModal() { fkForm.open = false; fkErr.value = '' }
function toggleFkCol(list, name, checked) {
  if (checked) { if (!list.includes(name)) list.push(name) } else {
    const i = list.indexOf(name); if (i >= 0) list.splice(i, 1)
  }
  fkErr.value = ''
}
function validateFkForm() {
  fkErr.value = ''
  const nm = String(fkForm.name || '').trim()
  if (!nm) { fkErr.value = '请输入外键名称'; return false }
  if (!/^[A-Za-z_][A-Za-z0-9_$-]*$/.test(nm)) { fkErr.value = '外键名称需以字母或下划线开头，只能包含字母、数字、_、$、-'; return false }
  const dup = fks.value.find(x => x.name.toLowerCase() === nm.toLowerCase() && x.name !== fkForm.origName)
  if (dup) { fkErr.value = '已存在同名外键：' + dup.name; return false }
  if (!fkForm.columns.length) { fkErr.value = '请至少选择一个本地列'; return false }
  if (!String(fkForm.refTable || '').trim()) { fkErr.value = '请选择引用表'; return false }
  if (fkForm.refColumns.length !== fkForm.columns.length) { fkErr.value = '引用列数量需与本地列数量一致（当前本地 ' + fkForm.columns.length + ' 列，引用 ' + fkForm.refColumns.length + ' 列）'; return false }
  return true
}
function saveFkForm() {
  if (!validateFkForm()) return
  const obj = {
    name: String(fkForm.name).trim(), columns: fkForm.columns.slice(),
    ref_schema: fkForm.refSchema || schema.value, ref_table: String(fkForm.refTable).trim(),
    ref_columns: fkForm.refColumns.slice(), on_update: fkForm.onUpdate || '', on_delete: fkForm.onDelete || ''
  }
  if (fkForm.mode === 'add') {
    fkState.value.current.push(obj)
    toast('已添加外键 ' + obj.name + '（应用更改后生效）', 'i-check')
  } else {
    fkState.value.current = fkState.value.current.map(x => x.name === fkForm.origName ? obj : x)
    toast('已更新外键 ' + fkForm.origName + '（应用更改后生效）', 'i-check')
  }
  closeFkModal()
}
function deleteFk(fk) {
  fkState.value.current = fkState.value.current.filter(x => x.name !== fk.name)
  toast('已删除外键 ' + fk.name + '（应用更改后生效）', 'i-x')
}

/* ---------- 计划 / 预览 / 应用 ---------- */
const newTableErrors = computed(() => {
  const errs = []
  const tn = String(tab.name || '').trim()
  const seen = new Set()
  if (!tn) errs.push('请输入表名')
  else if (/[;`'"\s]/.test(tn)) errs.push('表名不能包含空格、引号、反引号或分号')
  else if (!/^[A-Za-z_][A-Za-z0-9_]*$/.test(tn)) errs.push('表名需以字母或下划线开头，只能包含字母、数字、下划线')
  const list = cols.value
  if (!list.length) errs.push('至少需要一个字段')
  list.forEach(c => {
    const n = String(c.name || '').trim()
    if (!n) errs.push('字段名不能为空')
    else {
      if (!/^[A-Za-z_][A-Za-z0-9_]*$/.test(n)) errs.push('字段名需以字母或下划线开头：' + n)
      if (seen.has(n.toLowerCase())) errs.push('字段名重复：' + n)
      seen.add(n.toLowerCase())
    }
    if (!String(c.type || '').trim()) errs.push('字段 ' + (n || '(未命名)') + ' 缺少类型')
  })
  return Array.from(new Set(errs))
})
const planInfo = computed(() => {
  if (isNewTable.value) {
    const n = cols.value.length + idxs.value.length + fks.value.length
    return { plan: {}, renameSql: [], newComments: [], postSql: [], errors: newTableErrors.value, count: n }
  }
  if (!colState.value || !idxState.value || !fkState.value) return { plan: {}, renameSql: [], newComments: [], postSql: [], errors: [], count: 0 }
  return D.buildAlterPlan(engine.value, schema.value || '', tab.name, colState.value.initial, colState.value.current, idxState.value.initial, idxState.value.current, fkState.value.initial, fkState.value.current, { renames: Object.assign({}, renames), primaryName: primaryName.value })
})
const totalOps = computed(() => planInfo.value.count)
/** 后端 add_foreign_keys 不允许与当前已有外键同名（即使同一 plan 里先 drop）；同名校改拆成两批 */
function planCoreBatches(plan) {
  const out = []
  let rest = Object.assign({}, plan)
  // 1) 同外键改名修改：后端 add_foreign_keys 会与旧外键冲突，先 drop 再 add
  let conflictFks = []
  const dropsFk = rest.drop_foreign_keys || []
  const addsFk = rest.add_foreign_keys || []
  if (dropsFk.length && addsFk.length) {
    const dropSet = new Set(dropsFk.map(x => String(x).toUpperCase()))
    conflictFks = addsFk.filter(a => dropSet.has(String(a.name || '').toUpperCase()))
    if (conflictFks.length) {
      const keepAdds = addsFk.filter(a => !dropSet.has(String(a.name || '').toUpperCase()))
      if (keepAdds.length) rest.add_foreign_keys = keepAdds; else delete rest.add_foreign_keys
    }
  }
  // 2) 主键替换：后端校验 add_constraints.primary_key 时仍认为旧主键存在，先 drop 再 add
  let laterConstraints = null
  const dropCons = rest.drop_constraints || []
  const addCons = rest.add_constraints || []
  if (dropCons.length && addCons.length) {
    laterConstraints = addCons
    delete rest.add_constraints
  }
  if (Object.keys(rest).length) out.push(rest)
  if (conflictFks.length) out.push({ add_foreign_keys: conflictFks })
  if (laterConstraints) out.push({ add_constraints: laterConstraints })
  return out
}
function planBatches(plan, comments) {
  const out = planCoreBatches(plan)
  if (comments && comments.length) out.push({ column_comments: comments })
  return out
}
/** MySQL/MariaDB：后端 column_comments 会按元数据旧类型重写列（丢字符集/排序规则），
 *  所以已有列注释先于主计划执行，新增列注释在主计划之后，并在必要时补一次类型修复。 */
function mysqlPlanBatches(info, basePlan) {
  const core = planCoreBatches(basePlan)
  const comments = (info.newComments || []).slice()
  const initNames = new Set((colState.value ? colState.value.initial : []).map(c => renames[c.name] || c.name))
  const preComments = comments.filter(c => initNames.has(c.name))
  const postComments = comments.filter(c => !initNames.has(c.name))
  const curCols = colState.value ? colState.value.current : []
  const repairExisting = []
  if (preComments.length) {
    const mainMods = new Set()
    core.forEach(b => (b.modify_columns || []).forEach(m => mainMods.add(String(m.name).toLowerCase())))
    preComments.forEach(cc => {
      const c = curCols.find(x => x.name === cc.name)
      if (!c || mainMods.has(String(c.name).toLowerCase())) return
      if (c.charset || c.collation) {
        const item = { name: c.name, type: D.colEffectiveType(engine.value, c), nullable: !c.notNull }
        if (c.def) item.default = c.def
        repairExisting.push(item)
        mainMods.add(String(c.name).toLowerCase())
      }
    })
  }
  const repairAdded = []
  postComments.forEach(cc => {
    const c = curCols.find(x => x.name === cc.name)
    if (!c) return
    if (c.charset || c.collation || c.def) {
      const item = { name: c.name, type: D.colEffectiveType(engine.value, c), nullable: !c.notNull }
      if (c.def) item.default = c.def
      repairAdded.push(item)
    }
  })
  const out = []
  if (preComments.length) out.push({ column_comments: preComments })
  if (repairExisting.length) out.push({ modify_columns: repairExisting })
  core.forEach(b => out.push(b))
  if (postComments.length) out.push({ column_comments: postComments })
  if (repairAdded.length) out.push({ modify_columns: repairAdded })
  return out
}
const previewText = computed(() => {
  if (isNewTable.value) {
    if (previewState.loading) return '// 正在生成 CREATE TABLE 预览…'
    const errs = planInfo.value.errors || []
    const base = previewState.error ? ('-- 预览失败：' + previewState.error) : (previewState.sql || '-- 填写表名并添加字段后自动生成 CREATE TABLE 预览（后台 /api/create/table）')
    if (errs.length) return '-- 校验错误：\n-- ' + errs.join('\n-- ') + '\n\n' + base
    return base
  }
  if (previewState.loading) return '// 正在请求 /api/alter/table/preview …'
  const lines = []
  if (planInfo.value.count === 0) {
    if (ddlError.value) return '// 读取当前表定义失败：' + ddlError.value
    return '-- 当前表定义（GET /api/meta/ddl）\n' + (initialDdl.value || '-- 无')
  }
  if (isPg.value) {
    lines.push('-- PostgreSQL · 表 ' + D.designQTable('postgres', schema.value, tab.name))
    if (initialDdl.value) {
      lines.push('-- 当前表定义（GET /api/meta/ddl）')
      initialDdl.value.split('\n').forEach(l => lines.push('-- ' + l))
    } else if (ddlError.value) {
      lines.push('-- 读取当前表定义失败：' + ddlError.value)
    }
    lines.push('')
  } else if (isOracle.value || isSqlServer.value || isSqlite.value) {
    lines.push('-- ' + engName.value + ' · 表 ' + D.designQTable(engine.value, schema.value, tab.name))
    if (isSqlite.value && previewState.rebuilt) {
      lines.push('-- SQLite 重建表流程：PRAGMA foreign_keys=OFF → 新建表 → 拷贝数据 → DROP 旧表 → RENAME → 重建索引/触发器 → PRAGMA foreign_keys=ON')
    }
    lines.push('')
  }
  if (previewState.error) lines.push('-- 后端预览失败：' + previewState.error)
  if (planInfo.value.errors.length) planInfo.value.errors.forEach(e => lines.push('-- 校验错误：' + e))
  if (!isMy.value && planInfo.value.renameSql.length) {
    if (isSqlServer.value) lines.push('-- 注意：后端 /api/alter/table 不支持 rename 字段；应用时先通过 POST /api/query 执行 EXEC sp_rename 重命名列，再执行 ALTER 变更')
    else if (isOracle.value || isSqlite.value || isPg.value) lines.push('-- 注意：后端 /api/alter/table 不支持 rename 字段；若按删列+加列处理会导致删列丢数据，应用时先通过 POST /api/query 执行 ALTER TABLE ... RENAME COLUMN')
    lines.push('-- 字段重命名（应用时先通过 POST /api/query 执行）')
    lines.push(...planInfo.value.renameSql)
    lines.push('')
  }
  if (previewState.sql) lines.push(...previewState.sql.replace(/^\n+|\n+$/g, '').split('\n'))
  if (previewState.warnings && previewState.warnings.length) {
    lines.push('')
    previewState.warnings.forEach(w => lines.push('-- 警告：' + w))
  }
  return lines.join('\n')
})
const previewHtml = computed(() => highlightSQL(previewText.value))

function methodForAddedIndex(ix) {
  if (ix && ix.method) return ix.method
  const cur = (idxState.value ? idxState.value.current : []).find(x => x.name === (ix && ix.name))
  return (cur && cur.method) || (methods.value[0] || 'BTREE')
}

function pgLocalPlanSQL(info, plan) {
  const eng = 'postgres'
  const T = D.designQTable(eng, schema.value, tab.name)
  const q = n => D.designQIdent(eng, n)
  const lines = []
  const mappedInitial = (colState.value ? colState.value.initial : []).map(c => Object.assign({}, c, { name: renames[c.name] || c.name }))
  const colSql = D.columnDiffSQL(eng, schema.value, tab.name, mappedInitial, colState.value ? colState.value.current : [])
  if (colSql) lines.push(colSql)
  const consMap = pgIdxConstraints.value || {}
  if (plan.drop_indexes && plan.drop_indexes.length) {
    plan.drop_indexes.forEach(nm => {
      const con = consMap[nm]
      if (con) lines.push('ALTER TABLE ' + T + ' DROP CONSTRAINT ' + q(con) + ';')
      else lines.push(D.indexDropSQL(eng, schema.value, tab.name, { name: nm }))
    })
  }
  if (plan.add_indexes && plan.add_indexes.length) {
    plan.add_indexes.forEach(ix => {
      lines.push(D.indexCreateSQL(eng, schema.value, tab.name, {
        name: ix.name, cols: ix.columns || [], unique: !!ix.unique, method: methodForAddedIndex(ix)
      }))
    })
  }
  if (plan.drop_constraints && plan.drop_constraints.length) {
    plan.drop_constraints.forEach(nm => lines.push('ALTER TABLE ' + T + ' DROP CONSTRAINT ' + q(nm) + ';'))
  }
  if (plan.add_constraints && plan.add_constraints.length) {
    plan.add_constraints.forEach(c => {
      const cols = (c.columns || []).map(q).join(', ')
      if (c.kind === 'primary_key') lines.push('ALTER TABLE ' + T + ' ADD CONSTRAINT ' + q(c.name) + ' PRIMARY KEY (' + cols + ');')
      else if (c.kind === 'unique') lines.push('ALTER TABLE ' + T + ' ADD CONSTRAINT ' + q(c.name) + ' UNIQUE (' + cols + ');')
      else lines.push('ALTER TABLE ' + T + ' ADD CONSTRAINT ' + q(c.name) + ' CHECK (' + (c.expression || '') + ');')
    })
  }
  if (plan.drop_foreign_keys && plan.drop_foreign_keys.length) {
    plan.drop_foreign_keys.forEach(nm => lines.push(D.foreignKeyDropSQL(eng, schema.value, tab.name, nm)))
  }
  if (plan.add_foreign_keys && plan.add_foreign_keys.length) {
    plan.add_foreign_keys.forEach(fk => lines.push(D.foreignKeyAddSQL(eng, schema.value, tab.name, fk)))
  }
  return lines.join('\n')
}

function oracleLocalPlanSQL(info, plan) {
  const eng = 'oracle'
  const T = D.designQTable(eng, schema.value, tab.name)
  const q = n => D.designQIdent(eng, n)
  const lines = []
  const mappedInitial = (colState.value ? colState.value.initial : []).map(c => Object.assign({}, c, { name: renames[c.name] || c.name }))
  const colSql = D.columnDiffSQL(eng, schema.value, tab.name, mappedInitial, colState.value ? colState.value.current : [])
  if (colSql) lines.push(colSql)
  if (plan.drop_indexes && plan.drop_indexes.length) {
    const map = {}
    ;(idxState.value ? idxState.value.initial : []).forEach(ix => { map[ix.name] = ix })
    plan.drop_indexes.forEach(nm => lines.push(D.indexDropSQL(eng, schema.value, tab.name, map[nm] || { name: nm })))
  }
  if (plan.add_indexes && plan.add_indexes.length) {
    plan.add_indexes.forEach(ix => lines.push(D.indexCreateSQL(eng, schema.value, tab.name, {
      name: ix.name, cols: ix.columns || [], unique: !!ix.unique, method: methodForAddedIndex(ix)
    })))
  }
  if (plan.drop_constraints && plan.drop_constraints.length) {
    plan.drop_constraints.forEach(nm => lines.push('ALTER TABLE ' + T + ' DROP CONSTRAINT ' + q(nm) + ';'))
  }
  if (plan.add_constraints && plan.add_constraints.length) {
    plan.add_constraints.forEach(c => {
      const cols = (c.columns || []).map(q).join(', ')
      if (c.kind === 'primary_key') lines.push('ALTER TABLE ' + T + ' ADD CONSTRAINT ' + q(c.name) + ' PRIMARY KEY (' + cols + ');')
      else if (c.kind === 'unique') lines.push('ALTER TABLE ' + T + ' ADD CONSTRAINT ' + q(c.name) + ' UNIQUE (' + cols + ');')
      else lines.push('ALTER TABLE ' + T + ' ADD CONSTRAINT ' + q(c.name) + ' CHECK (' + (c.expression || '') + ');')
    })
  }
  if (plan.drop_foreign_keys && plan.drop_foreign_keys.length) {
    plan.drop_foreign_keys.forEach(nm => lines.push(D.foreignKeyDropSQL(eng, schema.value, tab.name, nm)))
  }
  if (plan.add_foreign_keys && plan.add_foreign_keys.length) {
    plan.add_foreign_keys.forEach(fk => lines.push(D.foreignKeyAddSQL(eng, schema.value, tab.name, fk)))
  }
  return lines.join('\n')
}

function sqlserverLocalPlanSQL(info, plan) {
  const eng = 'sqlserver'
  const T = D.designQTable(eng, schema.value, tab.name)
  const q = n => D.designQIdent(eng, n)
  const lines = []
  const mappedInitial = (colState.value ? colState.value.initial : []).map(c => Object.assign({}, c, { name: renames[c.name] || c.name }))
  const colSql = D.columnDiffSQL(eng, schema.value, tab.name, mappedInitial, colState.value ? colState.value.current : [])
  if (colSql) lines.push(colSql)
  if (plan.drop_indexes && plan.drop_indexes.length) {
    const map = {}
    ;(idxState.value ? idxState.value.initial : []).forEach(ix => { map[ix.name] = ix })
    plan.drop_indexes.forEach(nm => lines.push(D.indexDropSQL(eng, schema.value, tab.name, map[nm] || { name: nm })))
  }
  if (plan.add_indexes && plan.add_indexes.length) {
    plan.add_indexes.forEach(ix => lines.push(D.indexCreateSQL(eng, schema.value, tab.name, {
      name: ix.name, cols: ix.columns || [], unique: !!ix.unique, method: methodForAddedIndex(ix)
    })))
  }
  if (plan.drop_constraints && plan.drop_constraints.length) {
    plan.drop_constraints.forEach(nm => lines.push('ALTER TABLE ' + T + ' DROP CONSTRAINT ' + q(nm) + ';'))
  }
  if (plan.add_constraints && plan.add_constraints.length) {
    plan.add_constraints.forEach(c => {
      const cols = (c.columns || []).map(q).join(', ')
      if (c.kind === 'primary_key') lines.push('ALTER TABLE ' + T + ' ADD CONSTRAINT ' + q(c.name) + ' PRIMARY KEY (' + cols + ');')
      else if (c.kind === 'unique') lines.push('ALTER TABLE ' + T + ' ADD CONSTRAINT ' + q(c.name) + ' UNIQUE (' + cols + ');')
      else lines.push('ALTER TABLE ' + T + ' ADD CONSTRAINT ' + q(c.name) + ' CHECK (' + (c.expression || '') + ');')
    })
  }
  if (plan.drop_foreign_keys && plan.drop_foreign_keys.length) {
    plan.drop_foreign_keys.forEach(nm => lines.push(D.foreignKeyDropSQL(eng, schema.value, tab.name, nm)))
  }
  if (plan.add_foreign_keys && plan.add_foreign_keys.length) {
    plan.add_foreign_keys.forEach(fk => lines.push(D.foreignKeyAddSQL(eng, schema.value, tab.name, fk)))
  }
  return lines.join('\n')
}

function rewriteAddedIndexSql(sqlList, plan, eng) {
  const map = {}
  ;(plan.add_indexes || []).forEach(ix => {
    map[String(ix.name).toLowerCase()] = {
      name: ix.name,
      cols: ix.columns || [],
      unique: !!ix.unique,
      method: methodForAddedIndex(ix)
    }
  })
  return (sqlList || []).map(sql => {
    const str = String(sql == null ? '' : sql)
    if (!/^\s*CREATE\s+(?:UNIQUE\s+)?(?:BITMAP\s+)?(?:CLUSTERED\s+|NONCLUSTERED\s+|COLUMNSTORE\s+)*INDEX\s+/i.test(str)) return str
    let nm = ''
    if (eng === 'sqlserver') {
      const m = /^\s*CREATE\s+(?:UNIQUE\s+)?(?:CLUSTERED\s+|NONCLUSTERED\s+|COLUMNSTORE\s+)*INDEX\s+\[((?:[^\]]|\]\])+)\]/i.exec(str)
      if (m) nm = m[1].replace(/\]\]/g, ']')
    } else {
      const m = /^\s*CREATE\s+(?:UNIQUE\s+)?(?:BITMAP\s+)?INDEX\s+(?:"(?:[^"]|"")+"\s*\.\s*)?"((?:[^"]|"")+)"/i.exec(str)
      if (m) nm = m[1].replace(/""/g, '"')
    }
    const ix = map[nm.toLowerCase()]
    if (!ix) return str
    return D.indexCreateSQL(eng, schema.value, tab.name, ix)
  })
}

/** SQL Server 后端 ADD 列不写可空性；预览统一补成显式 NULL / NOT NULL */
function sqlserverRewriteAddColumns(sqlList, plan) {
  const addMap = {}
  ;(plan.add_columns || []).forEach(c => { addMap[String(c.name).toLowerCase()] = c })
  if (!Object.keys(addMap).length) return sqlList
  return (sqlList || []).map(sql => {
    const str = String(sql == null ? '' : sql)
    const m = /^\s*ALTER\s+TABLE\s+((?:\[(?:[^\]]|\]\])+\]\.)?\[(?:[^\]]|\]\])+\])\s+ADD\s+\[((?:[^\]]|\]\])+)\]\s+[\s\S]+$/i.exec(str)
    if (!m) return str
    const nm = m[2].replace(/\]\]/g, ']')
    const c = addMap[nm.toLowerCase()]
    if (!c) return str
    const parts = [String(c.type || '').trim()]
    parts.push(c.nullable === false ? 'NOT NULL' : 'NULL')
    if (Object.prototype.hasOwnProperty.call(c, 'default')) parts.push('DEFAULT ' + c.default)
    return 'ALTER TABLE ' + m[1] + ' ADD ' + D.designQIdent('sqlserver', c.name) + ' ' + parts.join(' ')
  })
}

function withSemicolon(sql) {
  const s = String(sql == null ? '' : sql)
  const t = s.replace(/\s+$/, '')
  if (!t) return s
  return /;\s*$/.test(t) ? t : t + ';'
}

function indexMethodRebuildWarnings(plan) {
  const warns = []
  const list = plan.add_indexes || []
  if (isPg.value) {
    const nonBtree = list.filter(ix => pgNeedsMethodRebuild(methodForAddedIndex(ix)))
    if (nonBtree.length) warns.push('索引方法 ' + Array.from(new Set(nonBtree.map(ix => pgIndexMethodSQL(methodForAddedIndex(ix))))).join('/') + '：/api/alter/table 先按默认方法创建，随后通过 POST /api/query 重建为所选方法')
  } else if (isOracle.value) {
    const bitmap = list.filter(ix => oracleNeedsIndexMethodRebuild(methodForAddedIndex(ix)))
    if (bitmap.length) warns.push('索引方法 ' + Array.from(new Set(bitmap.map(ix => String(methodForAddedIndex(ix)).toUpperCase()))).join('/') + '：/api/alter/table 先按默认 BTREE 创建，随后通过 POST /api/query 重建为所选方法')
  } else if (isSqlServer.value) {
    const rebuild = list.filter(ix => sqlserverNeedsIndexMethodRebuild(methodForAddedIndex(ix)))
    if (rebuild.length) warns.push('索引方法 ' + Array.from(new Set(rebuild.map(ix => String(methodForAddedIndex(ix)).toUpperCase()))).join('/') + '：/api/alter/table 先按默认 NONCLUSTERED 创建，随后通过 POST /api/query 重建为所选方法')
  }
  return warns
}

/** 后端 preview 生成的 PG CREATE INDEX 不含 USING 方法：按当前索引选择重写为真实方法 */
function pgRewriteIndexMethods(sqlList, plan) {
  return rewriteAddedIndexSql(sqlList, plan, 'postgres')
}

function localPlanSQL(info, plan) {
  if (engine.value === 'postgres') return pgLocalPlanSQL(info, plan)
  if (engine.value === 'oracle') return oracleLocalPlanSQL(info, plan)
  if (engine.value === 'sqlserver') return sqlserverLocalPlanSQL(info, plan)
  const eng = engine.value, T = D.designQTable(eng, schema.value, tab.name)
  const q = n => D.designQIdent(eng, n)
  const lines = []
  if (eng === 'mysql' || eng === 'mariadb') {
    lines.push('-- ' + engName.value + ' · 表 ' + T)
    const rnames = Object.assign({}, renames)
    if (Object.keys(rnames).length) {
      lines.push('-- 注意：后端 /api/alter/table 不支持 rename 字段；若按删列+加列处理会导致删列丢数据，应用时先通过 POST /api/query 执行 ALTER TABLE ... RENAME COLUMN')
    }
    lines.push('-- 字段变更')
    const colSql = D.columnDiffSQL(eng, schema.value, tab.name,
      colState.value ? colState.value.initial : [],
      colState.value ? colState.value.current : [],
      { renames: rnames })
    lines.push(colSql || '-- 列无变更')
    lines.push('')
    const curIx = idxState.value ? idxState.value.current.filter(x => !x.primary) : []
    const initIx = idxState.value ? idxState.value.initial.filter(x => !x.primary) : []
    const initMap = {}, curMap = {}
    initIx.forEach(x => { initMap[x.name] = x })
    curIx.forEach(x => { curMap[x.name] = x })
    const ops = []
    initIx.forEach(o => {
      const now = curMap[o.name]
      if (!now) ops.push({ kind: 'drop', idx: o })
      else if (!D.idxEqual(o, now)) { ops.push({ kind: 'drop', idx: o }); ops.push({ kind: 'create', idx: now }) }
    })
    curIx.forEach(n => { if (!initMap[n.name]) ops.push({ kind: 'create', idx: n }) })
    if (!ops.length) lines.push('-- 索引无变更')
    else {
      lines.push('-- 索引变更（' + ops.length + ' 项，' + engName.value + ' 语法）')
      ops.forEach(op => lines.push(op.kind === 'drop'
        ? D.indexDropSQL(eng, schema.value, tab.name, op.idx)
        : D.indexCreateSQL(eng, schema.value, tab.name, op.idx)))
    }
    if (plan.drop_constraints && plan.drop_constraints.length) {
      lines.push('')
      lines.push('-- 约束变更')
      plan.drop_constraints.forEach(nm => {
        lines.push(String(nm).toUpperCase() === 'PRIMARY' ? 'ALTER TABLE ' + T + ' DROP PRIMARY KEY;' : 'ALTER TABLE ' + T + ' DROP CONSTRAINT ' + q(nm) + ';')
      })
    }
    if (plan.add_constraints && plan.add_constraints.length) {
      if (!(plan.drop_constraints && plan.drop_constraints.length)) { lines.push(''); lines.push('-- 约束变更') }
      plan.add_constraints.forEach(c => {
        const cols = (c.columns || []).map(q).join(', ')
        if (c.kind === 'primary_key') lines.push('ALTER TABLE ' + T + ' ADD PRIMARY KEY (' + cols + ');')
        else if (c.kind === 'unique') lines.push('ALTER TABLE ' + T + ' ADD CONSTRAINT ' + q(c.name) + ' UNIQUE (' + cols + ');')
        else lines.push('ALTER TABLE ' + T + ' ADD CONSTRAINT ' + q(c.name) + ' CHECK (' + (c.expression || '') + ');')
      })
    }
    if (plan.drop_foreign_keys && plan.drop_foreign_keys.length) {
      lines.push('')
      lines.push('-- 外键变更')
      plan.drop_foreign_keys.forEach(nm => lines.push(D.foreignKeyDropSQL(eng, schema.value, tab.name, nm)))
    }
    if (plan.add_foreign_keys && plan.add_foreign_keys.length) {
      if (!(plan.drop_foreign_keys && plan.drop_foreign_keys.length)) { lines.push(''); lines.push('-- 外键变更') }
      plan.add_foreign_keys.forEach(fk => lines.push(D.foreignKeyAddSQL(eng, schema.value, tab.name, fk)))
    }
    return lines.join('\n')
  }
  const mappedInitial = (colState.value.initial || []).map(c => Object.assign({}, c, { name: renames[c.name] || c.name }))
  const colSql = D.columnDiffSQL(eng, schema.value, tab.name, mappedInitial, colState.value.current)
  if (colSql) lines.push(colSql)
  if (plan.drop_indexes && plan.drop_indexes.length) {
    const map = {}
    idxState.value.initial.forEach(ix => { map[ix.name] = ix })
    plan.drop_indexes.forEach(nm => lines.push(D.indexDropSQL(eng, schema.value, tab.name, map[nm] || { name: nm })))
  }
  if (plan.add_indexes && plan.add_indexes.length) {
    plan.add_indexes.forEach(ix => lines.push(D.indexCreateSQL(eng, schema.value, tab.name, { name: ix.name, cols: ix.columns || [], unique: !!ix.unique, method: '' })))
  }
  if (plan.drop_constraints && plan.drop_constraints.length) {
    plan.drop_constraints.forEach(nm => {
      lines.push(eng === 'mysql' || eng === 'mariadb'
        ? (String(nm).toUpperCase() === 'PRIMARY' ? 'ALTER TABLE ' + T + ' DROP PRIMARY KEY;' : 'ALTER TABLE ' + T + ' DROP CONSTRAINT ' + q(nm) + ';')
        : 'ALTER TABLE ' + T + ' DROP CONSTRAINT ' + q(nm) + ';')
    })
  }
  if (plan.add_constraints && plan.add_constraints.length) {
    plan.add_constraints.forEach(c => {
      const cols = (c.columns || []).map(q).join(', ')
      if (c.kind === 'primary_key') {
        lines.push(eng === 'mysql' || eng === 'mariadb' ? 'ALTER TABLE ' + T + ' ADD PRIMARY KEY (' + cols + ');' : 'ALTER TABLE ' + T + ' ADD CONSTRAINT ' + q(c.name) + ' PRIMARY KEY (' + cols + ');')
      } else if (c.kind === 'unique') lines.push('ALTER TABLE ' + T + ' ADD CONSTRAINT ' + q(c.name) + ' UNIQUE (' + cols + ');')
      else lines.push('ALTER TABLE ' + T + ' ADD CONSTRAINT ' + q(c.name) + ' CHECK (' + (c.expression || '') + ');')
    })
  }
  if (plan.drop_foreign_keys && plan.drop_foreign_keys.length) {
    plan.drop_foreign_keys.forEach(nm => lines.push(eng === 'mysql' || eng === 'mariadb' ? 'ALTER TABLE ' + T + ' DROP FOREIGN KEY ' + q(nm) + ';' : 'ALTER TABLE ' + T + ' DROP CONSTRAINT ' + q(nm) + ';'))
  }
  if (plan.add_foreign_keys && plan.add_foreign_keys.length) {
    plan.add_foreign_keys.forEach(fk => lines.push(D.foreignKeyAddSQL(eng, schema.value, tab.name, fk)))
  }
  return lines.join('\n')
}
function schedulePreview() {
  if (previewTimer) clearTimeout(previewTimer)
  previewTimer = setTimeout(runPreview, 280)
}
/** SQLite 删除/修改列统一走后端 rebuild=true 流程：
 *  仅删除列时后端 3.35+ 会走直接 DROP COLUMN，这里补一条无副作用的同类型 modify 记录，
 *  让后端按真实元数据生成并执行完整重建表步骤（新建表 → 拷贝 → DROP → RENAME → 索引/触发器）。 */
function sqlitePlanWithRebuild(plan) {
  if (!isSqlite.value || !sqliteNeedsRebuild(plan)) return plan
  const out = Object.assign({}, plan)
  out.rebuild = true
  if (!Array.isArray(out.modify_columns) || !out.modify_columns.length) {
    const dropSet = new Set((out.drop_columns || []).map(x => String(x).toUpperCase()))
    const keep = (colState.value ? colState.value.current : []).find(c => !dropSet.has(String(c.name).toUpperCase()))
    if (keep && keep.type) out.modify_columns = [{ name: keep.name, type: keep.type }]
  }
  return out
}

function remapPlanColumns(plan, map) {
  if (!map || !Object.keys(map).length) return plan
  const m = n => (Object.prototype.hasOwnProperty.call(map, n) ? map[n] : n)
  const out = Object.assign({}, plan)
  if (Array.isArray(plan.drop_columns)) out.drop_columns = plan.drop_columns.map(m)
  if (Array.isArray(plan.modify_columns)) out.modify_columns = plan.modify_columns.map(x => Object.assign({}, x, { name: m(x.name) }))
  if (Array.isArray(plan.add_indexes)) out.add_indexes = plan.add_indexes.map(x => Object.assign({}, x, { columns: (x.columns || []).map(m) }))
  if (Array.isArray(plan.column_comments)) out.column_comments = plan.column_comments.map(x => Object.assign({}, x, { name: m(x.name), column: x.column ? m(x.column) : x.column }))
  if (Array.isArray(plan.add_foreign_keys)) out.add_foreign_keys = plan.add_foreign_keys.map(x => Object.assign({}, x, { columns: (x.columns || []).map(m) }))
  if (Array.isArray(plan.add_constraints)) out.add_constraints = plan.add_constraints.map(x => Object.assign({}, x, { columns: (x.columns || []).map(m) }))
  return out
}
function remapComments(comments, map) {
  if (!comments || !comments.length) return []
  const m = n => (Object.prototype.hasOwnProperty.call(map, n) ? map[n] : n)
  return comments.map(x => Object.assign({}, x, { name: m(x.name) }))
}

function newTableColumnSpecs() {
  return cols.value.map(c => ({
    name: String(c.name || '').trim(),
    type: D.colEffectiveType(engine.value, c),
    not_null: !!c.notNull || !!c.pk,
    auto_increment: !!c.autoInc,
    default_value: c.autoInc ? '' : String(c.def || '').trim(),
    comment: String(c.comment || '').trim(),
    primary_key: !!c.pk
  }))
}
function newTableBody(cid, preview) {
  const pk = cols.value.filter(c => c.pk).map(c => String(c.name || '').trim()).filter(Boolean)
  return {
    connection_id: cid, database: database.value, schema: schema.value, name: String(tab.name || '').trim(),
    engine: 'InnoDB', charset: 'utf8mb4', comment: '',
    columns: newTableColumnSpecs(), primary_key: pk, preview: !!preview
  }
}

async function runPreview() {
  const info = planInfo.value
  if (!colState.value) return
  const my = ++previewSeq
  previewState.loading = true; previewState.error = ''; previewState.warnings = []; previewState.rebuilt = false
  if (isNewTable.value) {
    try {
      const nm = String(tab.name || '').trim()
      if (!nm || !cols.value.length || info.errors.length) { previewState.sql = ''; return }
      const c0 = conn.value
      if (!c0) throw new Error('连接不存在')
      const cid = await ensureOpen(c0)
      const j = await api('/api/create/table', { method: 'POST', body: newTableBody(cid, true) })
      if (my !== previewSeq) return
      if (!j || j.ok === false) {
        previewState.error = ((j && j.code) ? '[' + j.code + '] ' : '') + ((j && (j.error || j.message)) || '预览失败')
        previewState.sql = ''
        return
      }
      const lines = []
      const base = Array.isArray(j.sql) ? j.sql.join('\n') : String(j.sql || '')
      if (base) lines.push(base)
      idxs.value.forEach(ix => {
        lines.push(D.indexCreateSQL(engine.value, schema.value, nm, { name: ix.name, cols: ix.cols || [], unique: !!ix.unique, method: ix.method || '' }))
      })
      fks.value.forEach(fk => {
        lines.push(D.foreignKeyAddSQL(engine.value, schema.value, nm, fk))
      })
      previewState.sql = lines.map(withSemicolon).join('\n')
      previewState.error = ''
    } catch (e) {
      if (my === previewSeq) { previewState.error = e.message || String(e); previewState.sql = '' }
    } finally {
      if (my === previewSeq) previewState.loading = false
    }
    return
  }
  try {
    if (isMy.value) {
      if (my !== previewSeq) return
      previewState.sql = localPlanSQL(info, info.plan)
      const warns = []
      const curIx = idxState.value ? idxState.value.current.filter(x => !x.primary) : []
      const initMap = {}
      if (idxState.value) idxState.value.initial.forEach(ix => { initMap[ix.name] = ix })
      const nonBtree = curIx.filter(ix => ix.method && String(ix.method).toUpperCase() !== 'BTREE' && (!initMap[ix.name] || !D.idxEqual(initMap[ix.name], ix)))
      if (nonBtree.length) {
        warns.push('索引方法 ' + Array.from(new Set(nonBtree.map(ix => String(ix.method).toUpperCase()))).join('/') + ' 已在方言预览中体现；后端 /api/alter/table 的 add_indexes 仅按列与唯一性创建索引，应用时由引擎默认方法创建。')
      }
      previewState.warnings = warns
      previewState.error = ''
      return
    }
    const c0 = conn.value
    if (!c0) throw new Error('连接不存在')
    const cid = await ensureOpen(c0)
    const basePlan = isSqlite.value ? sqlitePlanWithRebuild(Object.assign({}, info.plan)) : Object.assign({}, info.plan)
    const pkReplace = (basePlan.drop_constraints || []).length && (basePlan.add_constraints || []).length
    if (!isSqlite.value && (info.renameSql.length || pkReplace)) {
      // 后端 preview 无状态：无法模拟 RENAME COLUMN 或先 DROP 再 ADD 主键的连续变更；这类多批变更按同一方言生成本地预览
      if (my !== previewSeq) return
      previewState.sql = localPlanSQL(info, basePlan)
      const localWarn = [(info.renameSql.length ? '含字段重命名：重命名在应用时先通过 /api/query 执行' : '含主键替换：应用时按 DROP → ADD 分两批执行') + '；其余 SQL 由本地方言生成，应用时以后端校验结果为准']
      localWarn.push(...indexMethodRebuildWarnings(basePlan))
      previewState.warnings = localWarn
      previewState.error = ''
      return
    }
    let previewPlan = basePlan
    const mapNewToOld = {}
    const renamePairs = []
    if (isSqlite.value && info.renameSql.length) {
      Object.keys(renames).forEach(oldName => {
        const nn = renames[oldName]
        if (!nn || nn === oldName) return
        mapNewToOld[nn] = oldName
        renamePairs.push([oldName, nn])
      })
      previewPlan = remapPlanColumns(basePlan, mapNewToOld)
    }
    const comments = isSqlite.value ? remapComments(info.newComments, mapNewToOld) : (info.newComments || []).slice()
    let batches = []
    const localCommentSql = []
    if (isSqlite.value) {
      batches = planBatches(previewPlan, comments)
    } else if (isOracle.value || isSqlServer.value) {
      batches = planCoreBatches(previewPlan)
      if (comments.length) {
        const initNames = new Set((colState.value ? colState.value.initial : []).map(c => String(c.name).toLowerCase()))
        const backendComments = [], addedComments = []
        comments.forEach(cc => {
          if (initNames.has(String(cc.name).toLowerCase())) backendComments.push({ name: cc.name, comment: cc.comment })
          else addedComments.push({ name: cc.name, comment: cc.comment })
        })
        if (backendComments.length) batches.push({ column_comments: backendComments })
        addedComments.forEach(cc => {
          if (isOracle.value) {
            localCommentSql.push('COMMENT ON COLUMN ' + D.designQTable('oracle', schema.value, tab.name) + '.' + D.designQIdent('oracle', cc.name) + ' IS ' + D.designSqlStr(cc.comment) + ';')
          } else {
            const cs = sqlserverCommentSQL(schema.value, tab.name, cc.name, cc.comment, false)
            if (cs) localCommentSql.push(cs)
          }
        })
      }
    } else {
      batches = planBatches(previewPlan, comments)
    }
    const postSqls = (info.postSql || []).filter(Boolean)
    if (!batches.length && !postSqls.length) {
      if (my === previewSeq) { previewState.sql = ''; previewState.error = ''; previewState.loading = false }
      return
    }
    const allSql = [], allWarn = []
    for (const plan of batches) {
      const j = await api('/api/alter/table/preview', { method: 'POST', body: { connection_id: cid, database: database.value, schema: schema.value, table: tab.name, plan } })
      if (my !== previewSeq) return
      if (!j || j.ok === false) {
        previewState.error = ((j && j.code) ? '[' + j.code + '] ' : '') + ((j && (j.error || j.message)) || '预览失败')
        previewState.sql = ''; previewState.warnings = []; previewState.rebuilt = false
        return
      }
      if (j.rebuilt) previewState.rebuilt = true
      allSql.push(...(j.sql || (j.steps ? j.steps.map(s => s.sql) : [])))
      allWarn.push(...(j.warnings || []))
    }
    allSql.push(...localCommentSql)
    allSql.push(...postSqls)
    if (isPg.value) {
      const rewritten = pgRewriteIndexMethods(allSql, basePlan)
      allSql.length = 0; allSql.push(...rewritten)
      allWarn.push(...indexMethodRebuildWarnings(basePlan))
    } else if (isOracle.value) {
      const rewritten = rewriteAddedIndexSql(allSql, basePlan, 'oracle')
      allSql.length = 0; allSql.push(...rewritten)
      allWarn.push(...indexMethodRebuildWarnings(basePlan))
    } else if (isSqlServer.value) {
      let rewritten = sqlserverRewriteAddColumns(allSql, basePlan)
      rewritten = rewriteAddedIndexSql(rewritten, basePlan, 'sqlserver')
      allSql.length = 0; allSql.push(...rewritten)
      allWarn.push(...indexMethodRebuildWarnings(basePlan))
    } else if (isSqlite.value) {
      const rewritten = allSql.map(s => {
        let str = sqliteStripSchema(s, schema.value)
        renamePairs.forEach(([oldName, newName]) => {
          str = str.split(D.designQIdent('sqlite', oldName)).join(D.designQIdent('sqlite', newName))
        })
        return str
      })
      allSql.length = 0; allSql.push(...rewritten)
    }
    previewState.sql = allSql.map(withSemicolon).join('\n')
    previewState.warnings = allWarn
  } catch (e) {
    if (my === previewSeq) { previewState.error = e.message || String(e); previewState.sql = '' }
  } finally {
    if (my === previewSeq) previewState.loading = false
  }
}
watch(() => {
  const base = [planInfo.value.count, JSON.stringify(planInfo.value.plan), JSON.stringify(planInfo.value.renameSql), JSON.stringify(planInfo.value.postSql || []), planInfo.value.errors.join('|'), isNewTable.value ? String(tab.name || '') : '']
  base.push(JSON.stringify(planInfo.value.newComments || []),
    JSON.stringify(colState.value ? colState.value.current : []),
    JSON.stringify(idxState.value ? idxState.value.current : []),
    JSON.stringify(idxState.value ? idxState.value.initial : []))
  return base
}, () => {
  previewState.error = ''
  if (planInfo.value.count === 0) { previewState.loading = false; previewState.sql = ''; previewState.warnings = []; previewState.rebuilt = false }
  else schedulePreview()
})

function copySql() {
  const txt = previewText.value
  const done = () => toast('SQL 已复制（' + engName.value + '）', 'i-check')
  const fallback = () => {
    try {
      const ta = document.createElement('textarea'); ta.value = txt; ta.style.position = 'fixed'; ta.style.opacity = '0'
      document.body.appendChild(ta); ta.select(); document.execCommand('copy'); ta.remove(); done()
    } catch (e) { toast('复制失败，请手动选择 SQL', 'i-x') }
  }
  try {
    if (navigator.clipboard && navigator.clipboard.writeText) navigator.clipboard.writeText(txt).then(done, fallback)
    else fallback()
  } catch (e) { fallback() }
}

async function applyNewTable() {
  if (applying.value) return
  const info = planInfo.value
  if (info.errors.length) { applyError.value = info.errors.join('\n'); toast('创建表失败：' + applyError.value, 'i-x'); return }
  const c0 = conn.value
  if (!c0) { applyError.value = '连接不存在'; return }
  applyError.value = ''; appliedMsg.value = ''
  applying.value = true
  try {
    const cid = await ensureOpen(c0)
    const name = String(tab.name || '').trim()
    const j = await api('/api/create/table', { method: 'POST', body: newTableBody(cid, false) })
    if (!j || j.ok === false) throw new Error(((j && j.code) ? '[' + j.code + '] ' : '') + ((j && (j.error || j.message)) || '创建表失败'))
    const plan = D.buildAlterPlan(engine.value, schema.value, name, cols.value, cols.value, [], (idxState.value ? idxState.value.current : []), [], (fkState.value ? fkState.value.current : []), { primaryName: primaryName.value })
    const extra = { add_indexes: plan.plan.add_indexes || [], add_foreign_keys: plan.plan.add_foreign_keys || [] }
    if (extra.add_indexes.length || extra.add_foreign_keys.length) {
      const aj = await api('/api/alter/table', { method: 'POST', body: { connection_id: cid, database: database.value, schema: schema.value, table: name, plan: extra } })
      if (!aj || aj.ok === false) throw new Error('表已创建，但索引/外键创建失败：' + ((aj && (aj.error || aj.message)) || '未知错误'))
    }
    const msg = '已创建表：' + name + '（' + cols.value.length + ' 列' + ((extra.add_indexes.length || extra.add_foreign_keys.length) ? '，索引/外键已应用' : '') + '）'
    tab._newTable = false
    tab.title = '设计表 · ' + name
    S.tabRev = (S.tabRev || 0) + 1
    await refreshConnTree(c0, engine.value === 'sqlserver' ? database.value : schema.value, { forceOpen: true, expandObject: name })
    await loadMeta(true)
    appliedMsg.value = msg
    toast(msg, 'i-check')
  } catch (e) {
    applyError.value = e.message || String(e)
    toast('创建表失败：' + applyError.value, 'i-x')
  } finally { applying.value = false }
}

async function applyChanges() {
  if (applying.value) return
  if (isNewTable.value) { await applyNewTable(); return }
  const info = planInfo.value
  if (info.errors.length) { applyError.value = info.errors.join('\n'); toast('应用失败：' + applyError.value, 'i-x'); return }
  if (info.count === 0) { toast('没有需要应用的变更', 'i-info'); return }
  const c0 = conn.value
  if (!c0) { applyError.value = '连接不存在'; return }
  applyError.value = ''; appliedMsg.value = ''
  applying.value = true
  let renamedDone = false
  let anyDone = false
  let execCount = 0
  try {
    const cid = await ensureOpen(c0)
    // SQLite 不支持表/列注释：先经真实 preview 预检，避免核心变更已执行后才报错造成部分应用
    if (isSqlite.value && info.newComments && info.newComments.length) {
      const cj = await api('/api/alter/table/preview', { method: 'POST', body: { connection_id: cid, database: database.value, schema: schema.value, table: tab.name, plan: { column_comments: info.newComments } } })
      if (!cj || cj.ok === false) throw new Error(((cj && cj.code) ? '[' + cj.code + '] ' : '') + ((cj && (cj.error || cj.message)) || '应用失败'))
    }
    // 1) 列重命名（后端 /api/alter/table 无重命名动作；使用真实 /api/query 执行）
    for (const sql of info.renameSql) {
      const r = await api('/api/query', { method: 'POST', body: { connection_id: cid, sql } })
      if (!r || r.ok === false) {
        throw new Error('列重命名失败（' + sql + '）：' + ((r && r.error) || '未知错误') +
          '；后端 /api/alter/table 不支持 rename 字段，未继续执行 ALTER 以避免被当作删列+加列导致删列丢数据')
      }
      renamedDone = true; anyDone = true; execCount++
    }
    // 2) 主计划（MySQL/MariaDB 按注释/字符集依赖顺序分批）
    const basePlan = isSqlite.value ? sqlitePlanWithRebuild(Object.assign({}, info.plan)) : Object.assign({}, info.plan)
    const batches = isMy.value ? mysqlPlanBatches(info, basePlan) : planBatches(basePlan, info.newComments)
    for (const plan of batches) {
      const j = await api('/api/alter/table', { method: 'POST', body: { connection_id: cid, database: database.value, schema: schema.value, table: tab.name, plan } })
      if (!j || j.ok === false) throw new Error(((j && j.code) ? '[' + j.code + '] ' : '') + ((j && (j.error || j.message)) || '应用失败'))
      anyDone = true
      const nSql = (j.sql && j.sql.length) || (j.steps && j.steps.length) || 0
      execCount += nSql || Object.keys(plan).reduce((n, k) => n + (Array.isArray(plan[k]) ? plan[k].length : 0), 0)
    }
    // 2b) 后端 plan 无法表达的补充动作（Oracle 清空默认值）
    for (const sql of (info.postSql || [])) {
      const r = await api('/api/query', { method: 'POST', body: { connection_id: cid, sql } })
      if (!r || r.ok === false) throw new Error('补充变更失败（' + sql + '）：' + ((r && r.error) || '未知错误'))
      anyDone = true; execCount++
    }
    // 3) 索引方法：后端 add_indexes 按默认方法创建；非默认方法通过真实 /api/query 重建
    if (isPg.value) {
      for (const ix of (info.plan.add_indexes || [])) {
        const method = methodForAddedIndex(ix)
        if (!pgNeedsMethodRebuild(method)) continue
        const methodName = pgIndexMethodSQL(method)
        const dropSql = 'DROP INDEX ' + D.designQIdent('postgres', schema.value) + '.' + D.designQIdent('postgres', ix.name) + ';'
        const createSql = D.indexCreateSQL('postgres', schema.value, tab.name, { name: ix.name, cols: ix.columns || [], unique: !!ix.unique, method })
        const rd = await api('/api/query', { method: 'POST', body: { connection_id: cid, sql: dropSql } })
        if (!rd || rd.ok === false) throw new Error('索引 ' + ix.name + ' 重建为 ' + methodName + ' 失败（DROP INDEX）：' + ((rd && rd.error) || '未知错误'))
        anyDone = true; execCount++
        const rc = await api('/api/query', { method: 'POST', body: { connection_id: cid, sql: createSql } })
        if (!rc || rc.ok === false) throw new Error('索引 ' + ix.name + ' 重建为 ' + methodName + ' 失败（CREATE INDEX）：' + ((rc && rc.error) || '未知错误'))
        anyDone = true; execCount++
      }
    } else if (isOracle.value || isSqlServer.value) {
      const eng = engine.value
      for (const ix of (info.plan.add_indexes || [])) {
        const method = methodForAddedIndex(ix)
        const needs = isOracle.value ? oracleNeedsIndexMethodRebuild(method) : sqlserverNeedsIndexMethodRebuild(method)
        if (!needs) continue
        const methodName = String(method).toUpperCase()
        const dropSql = D.indexDropSQL(eng, schema.value, tab.name, { name: ix.name })
        const createSql = D.indexCreateSQL(eng, schema.value, tab.name, { name: ix.name, cols: ix.columns || [], unique: !!ix.unique, method })
        const rd = await api('/api/query', { method: 'POST', body: { connection_id: cid, sql: dropSql } })
        if (!rd || rd.ok === false) throw new Error('索引 ' + ix.name + ' 重建为 ' + methodName + ' 失败（DROP INDEX）：' + ((rd && rd.error) || '未知错误'))
        anyDone = true; execCount++
        const rc = await api('/api/query', { method: 'POST', body: { connection_id: cid, sql: createSql } })
        if (!rc || rc.ok === false) throw new Error('索引 ' + ix.name + ' 重建为 ' + methodName + ' 失败（CREATE INDEX）：' + ((rc && rc.error) || '未知错误'))
        anyDone = true; execCount++
      }
    }
    const okMsg = '已应用 ' + info.count + ' 项变更（字段 / 索引 / 外键 / 主键），后台执行 ' + execCount + ' 条 SQL（' + engName.value + '）'
    toast(okMsg, 'i-check')
    await loadMeta(true)
    if (c0) await refreshConnTree(c0, engine.value === 'sqlserver' ? database.value : schema.value)
    appliedMsg.value = okMsg
  } catch (e) {
    const msg = e.message || String(e)
    applyError.value = msg
    toast('应用失败：' + msg, 'i-x')
    if (renamedDone || anyDone) {
      try { await loadMeta(true) } catch (_e) {}
      try { if (c0) await refreshConnTree(c0, engine.value === 'sqlserver' ? database.value : schema.value) } catch (_e) {}
      applyError.value = msg
    }
  } finally {
    applying.value = false
  }
}

async function discardAndClose() {
  if (planInfo.value.count > 0) {
    const ok = await askConfirm({
      title: '放弃未应用的更改？', msg: '当前设计表有 ' + planInfo.value.count + ' 项变更尚未应用，关闭标签会丢弃这些草稿（不会修改数据库）。',
      detail: '草稿仅存在于当前页面；重新打开设计表会重新读取真实表结构。', action: '关闭设计表', okText: '放弃并关闭', danger: true
    })
    if (!ok) return
  }
  emit('close')
}

onMounted(() => { loadMeta(false) })
onBeforeUnmount(() => { if (previewTimer) clearTimeout(previewTimer); previewSeq++ })
</script>

<template>
  <div class="pane active" role="tabpanel" :data-tab="tab.id" :data-name="tab.name">
    <div class="pane-body">
      <div class="card">
        <div class="card-h idx-head">
          <svg class="ic" style="color:var(--warn)"><use href="#i-edit"/></svg>设计表
          <span class="muted dsg-sum">{{ isNewTable ? '新建表（尚未创建）' : tab.name }} · {{ cols.length }} 列 · {{ idxCount }} 索引 · {{ fkCount }} 外键</span>
          <span class="spacer"></span>
          <button v-if="!isNewTable" class="btn ghost" id="dsgReload" type="button" title="重新读取表结构（丢弃草稿）" @click="loadMeta(true)"><svg class="ic"><use href="#i-refresh"/></svg>重新读取</button>
          <button class="btn ghost" id="dsgAddCol" type="button" data-cact="add" @click="startAddCol">
            <svg class="ic"><use href="#i-plus"/></svg>添加字段
          </button>
          <span class="idx-engine">{{ engName }}</span>
          <span class="type-src" :class="catalog.source === 'api' ? 'api' : 'builtin'" id="dsgTypeSrc"
                :title="catalog.source === 'api' ? ('GET ' + catalog.endpoint) : '后台 /api/meta/datatypes 不可用，当前使用内置类型表'">
            {{ catalog.source === 'api' ? '类型：后台接口' : (catalog.status === 'loading' ? '类型：加载中…' : '类型：内置（接口不可用）') }}
          </span>
        </div>
        <div class="card-b" style="padding:0">
          <div v-if="isNewTable" class="dsg-new-name" style="display:flex;align-items:center;gap:10px;padding:10px 12px;border-bottom:1px solid var(--border-soft);flex-wrap:wrap">
            <label style="display:inline-flex;align-items:center;gap:8px"><span style="font-weight:600;font-size:12px">表名</span>
              <input class="inp mono" id="dsgNewTableName" v-model="tab.name" placeholder="例如 new_table" autocomplete="off" spellcheck="false" style="width:240px;max-width:60vw">
            </label>
            <span class="muted" style="font-size:11.5px">新建表与设计表共用同一页面；字段类型 / 可空 / 主键 / 自增可在字段行中选择或勾选</span>
          </div>
          <div class="col-defs-wrap">
            <div class="col-defs design-cols" id="dsgColDefs">
              <template v-if="loading"><div class="col-err">正在读取表结构…</div></template>
              <template v-else-if="loadError"><div class="col-err" id="dsgLoadError">读取失败：{{ loadError }}</div></template>
              <template v-else>
                <div class="h">列名</div><div class="h">类型</div><div class="h">长度</div><div class="h">可空</div><div class="h">默认</div><div class="h">主键</div><div class="h">自增</div><div class="h">注释</div><div class="h">{{ isPg ? '排序规则' : '字符集 / 排序规则' }}</div><div class="h ops">操作</div>
                <template v-for="(c, idx) in cols" :key="'c' + idx + c.name">
                  <template v-if="editingCol === idx">
                    <div class="col-editing"><input class="col-inp" data-cf="name" v-model="editDraft.name" placeholder="字段名" autocomplete="off" spellcheck="false"></div>
                    <div class="col-editing">
                      <template v-if="isMy">
                        <select class="col-inp" data-cf="type" :value="draftTypeFull" @change="onTypeSelectChange($event.target.value)">
                          <option v-for="t in typeOptions(draftTypeFull)" :key="'myopt' + idx + t" :value="t">{{ t }}</option>
                        </select>
                        <div style="display:flex;flex-wrap:wrap;gap:2px 6px;margin-top:2px">
                          <label class="sw col-sw" title="UNSIGNED（无符号）"><input type="checkbox" data-cf="unsigned" v-model="editDraft.unsigned"><span style="font-size:10px">UNSIGNED</span></label>
                          <label class="sw col-sw" title="ZEROFILL（补零显示）"><input type="checkbox" data-cf="zerofill" v-model="editDraft.zerofill"><span style="font-size:10px">ZEROFILL</span></label>
                        </div>
                      </template>
                      <select v-else class="col-inp" data-cf="type" :value="draftTypeFull" :title="draftTypeFull" @change="onTypeSelectChange($event.target.value)">
                        <option v-for="t in typeOptions(draftTypeFull)" :key="'opt' + idx + t" :value="t">{{ t }}</option>
                      </select>
                    </div>
                    <div class="col-editing"><input class="col-inp" data-cf="len" v-model="editDraft.typeLen" placeholder="长度/参数" autocomplete="off" spellcheck="false"></div>
                    <div class="col-editing">
                      <select class="col-inp" data-cf="notNull" :value="editDraft.notNull ? 'NOT NULL' : 'NULL'" @change="editDraft.notNull = $event.target.value === 'NOT NULL'">
                        <option value="NULL">NULL</option><option value="NOT NULL">NOT NULL</option>
                      </select>
                    </div>
                    <div class="col-editing"><input class="col-inp" data-cf="def" v-model="editDraft.def" :placeholder="isMy ? 'CURRENT_TIMESTAMP / \'x\' / 0' : '默认值'" autocomplete="off" spellcheck="false"></div>
                    <div class="col-editing"><label class="sw col-sw"><input type="checkbox" v-model="editDraft.pk"><span>PK</span></label></div>
                    <div class="col-editing">
                      <label class="sw col-sw" :title="editingCol === 'new' ? '新增字段可设置自增' : '后端 ALTER 接口不支持修改已有字段的自增属性'">
                        <input type="checkbox" v-model="editDraft.autoInc" :disabled="editingCol !== 'new'"><span>AI</span>
                      </label>
                    </div>
                    <div class="col-editing"><input class="col-inp" data-cf="comment" v-model="editDraft.comment" placeholder="字段注释" autocomplete="off"></div>
                    <div class="col-editing col-charset">
                      <template v-if="isMy">
                        <select class="col-inp" data-cf="charset" v-model="editDraft.charset" @change="onCharsetChange"><option value="">默认</option><option v-for="cs in charsets" :key="cs.charset" :value="cs.charset">{{ cs.charset }}</option></select>
                        <input class="col-inp" data-cf="collation" v-model="editDraft.collation" list="dsgCollList" placeholder="collation">
                      </template>
                      <input v-else-if="isPg" class="col-inp" v-model="editDraft.collation" placeholder="collation">
                      <span v-else class="muted">—</span>
                    </div>
                    <div class="col-ops">
                      <button class="btn run" type="button" data-cact="save" :data-ci="idx" title="保存字段" @click="saveCol"><svg class="ic"><use href="#i-check"/></svg></button>
                      <button class="btn ghost" type="button" data-cact="cancel" :data-ci="idx" title="取消" @click="cancelEditCol"><svg class="ic"><use href="#i-x"/></svg></button>
                    </div>
                  </template>
                  <template v-else>
                    <div class="mono">{{ c.name }} <span v-if="c.pk" class="badge n" style="font-size:10px;padding:0 5px">PK</span></div>
                    <div class="mono">{{ colDisplayBase(c) }}</div>
                    <div class="mono">{{ colDisplayLen(c) || '—' }}</div>
                    <div class="mono" :class="{ nn: c.notNull }">{{ c.notNull ? 'NOT NULL' : 'NULL' }}</div>
                    <div class="mono">{{ c.def || '' }}</div>
                    <div class="mono"><span v-if="c.pk" class="badge y" style="font-size:10px;padding:0 5px">主键</span><span v-else class="muted">—</span></div>
                    <div class="mono"><span v-if="c.autoInc" class="badge g" style="font-size:10px;padding:0 5px">自增</span><span v-else class="muted">—</span></div>
                    <div style="color:var(--fg-muted)">{{ c.comment || '' }}</div>
                    <div class="mono" style="color:var(--fg-muted)">{{ (c.charset || c.collation) ? ((c.charset ? c.charset : '') + (c.charset && c.collation ? ' / ' : '') + (c.collation || '')) : '—' }}</div>
                    <div class="col-ops">
                      <button class="btn ghost" type="button" data-cact="edit" :data-ci="idx" @click="startEditCol(idx)"><svg class="ic"><use href="#i-edit"/></svg>编辑</button>
                      <button class="btn ghost" type="button" data-cact="del" :data-ci="idx" :disabled="!!c.pk" :title="c.pk ? '主键字段不可删除' : ''" @click="deleteCol(idx)"><svg class="ic"><use href="#i-x"/></svg>删除</button>
                    </div>
                  </template>
                </template>
                <template v-if="editingCol === 'new'">
                  <div class="col-editing"><input class="col-inp" data-cf="name" v-model="editDraft.name" placeholder="新字段名，如 remark" autocomplete="off" spellcheck="false"></div>
                  <div class="col-editing">
                    <template v-if="isMy">
                      <select class="col-inp" data-cf="type" :value="draftTypeFull" @change="onTypeSelectChange($event.target.value)">
                        <option v-for="t in typeOptions(draftTypeFull)" :key="'myoptnew' + t" :value="t">{{ t }}</option>
                      </select>
                      <div style="display:flex;flex-wrap:wrap;gap:2px 6px;margin-top:2px">
                        <label class="sw col-sw" title="UNSIGNED（无符号）"><input type="checkbox" data-cf="unsigned" v-model="editDraft.unsigned"><span style="font-size:10px">UNSIGNED</span></label>
                        <label class="sw col-sw" title="ZEROFILL（补零显示）"><input type="checkbox" data-cf="zerofill" v-model="editDraft.zerofill"><span style="font-size:10px">ZEROFILL</span></label>
                      </div>
                    </template>
                    <select v-else class="col-inp" data-cf="type" :value="draftTypeFull" :title="draftTypeFull" @change="onTypeSelectChange($event.target.value)">
                      <option v-for="t in typeOptions(draftTypeFull)" :key="'optnew' + t" :value="t">{{ t }}</option>
                    </select>
                  </div>
                  <div class="col-editing"><input class="col-inp" data-cf="len" v-model="editDraft.typeLen" placeholder="长度/参数" autocomplete="off" spellcheck="false"></div>
                  <div class="col-editing">
                    <select class="col-inp" data-cf="notNull" :value="editDraft.notNull ? 'NOT NULL' : 'NULL'" @change="editDraft.notNull = $event.target.value === 'NOT NULL'">
                      <option value="NULL">NULL</option><option value="NOT NULL">NOT NULL</option>
                    </select>
                  </div>
                  <div class="col-editing"><input class="col-inp" data-cf="def" v-model="editDraft.def" :placeholder="isMy ? 'CURRENT_TIMESTAMP / \'x\' / 0' : '默认值'" autocomplete="off" spellcheck="false"></div>
                  <div class="col-editing"><label class="sw col-sw"><input type="checkbox" v-model="editDraft.pk"><span>PK</span></label></div>
                  <div class="col-editing"><label class="sw col-sw" :title="supportsNewAutoInc ? '新增字段可设置自增' : (engName + ' 后端不支持通过 ALTER 新增自增列')"><input type="checkbox" v-model="editDraft.autoInc" :disabled="!supportsNewAutoInc"><span>AI</span></label></div>
                  <div class="col-editing"><input class="col-inp" data-cf="comment" v-model="editDraft.comment" placeholder="字段注释" autocomplete="off"></div>
                  <div class="col-editing col-charset">
                    <template v-if="isMy">
                      <select class="col-inp" data-cf="charset" v-model="editDraft.charset" @change="onCharsetChange"><option value="">默认</option><option v-for="cs in charsets" :key="cs.charset" :value="cs.charset">{{ cs.charset }}</option></select>
                      <input class="col-inp" data-cf="collation" v-model="editDraft.collation" list="dsgCollList" placeholder="collation">
                    </template>
                    <input v-else-if="isPg" class="col-inp" v-model="editDraft.collation" placeholder="collation">
                    <span v-else class="muted">—</span>
                  </div>
                  <div class="col-ops">
                    <button class="btn run" type="button" data-cact="save" data-ci="new" title="保存字段" @click="saveCol"><svg class="ic"><use href="#i-check"/></svg></button>
                    <button class="btn ghost" type="button" data-cact="cancel" data-ci="new" title="取消" @click="cancelEditCol"><svg class="ic"><use href="#i-x"/></svg></button>
                  </div>
                </template>
                <div v-if="colErr" class="col-err">{{ colErr }}</div>
              </template>
            </div>
            <datalist id="dsgTypeListNew"><option v-for="b in typeBases" :key="'tbnew' + b" :value="b"></option></datalist>
            <datalist v-if="isMy" id="dsgCollList"><option v-for="co in collationOptions" :key="'coll' + co" :value="co"></option></datalist>
            <template v-for="(c, idx) in cols" :key="'dl' + idx">
              <datalist v-if="editingCol === idx" :id="'dsgTypeList_' + idx"><option v-for="b in typeBases" :key="'tb' + idx + b" :value="b"></option></datalist>
            </template>
          </div>
        </div>
      </div>

      <div class="card" id="dsgIdxCard">
        <div class="card-h idx-head">
          <svg class="ic ico-fn"><use href="#i-key"/></svg>键与索引
          <span class="muted dsg-idxsum" style="font-family:var(--font-mono);font-size:11px">{{ idxSummary }}</span>
          <span class="spacer"></span>
          <span class="idx-note"><svg class="ic"><use href="#i-db"/></svg> {{ engName }} 语法：{{ D.DESIGN_INDEX_HINTS[engine] }}</span>
          <button class="btn ghost" id="dsgIdxAdd" type="button" data-iact="add" @click="openIdxModal('add')"><svg class="ic"><use href="#i-plus"/></svg>添加索引</button>
        </div>
        <div class="card-b" id="dsgIdxBody">
          <div v-if="!primaryRow && !idxs.length" class="idx-empty">暂无主键与索引，点击右上角「添加索引」创建，或编辑字段勾选主键。</div>
          <div v-else class="idx-list">
            <div v-if="primaryRow" class="idx-row primary-row" :data-idx="primaryRow.name">
              <span class="idx-ic"><svg class="ic"><use href="#i-key"/></svg></span>
              <div class="idx-main">
                <div class="idx-name">
                  {{ primaryRow.name }}
                  <span class="badge idx-b p">{{ engine === 'mongo' ? '主键 _id' : '主键 PRIMARY' }}</span>
                  <span class="badge idx-b u">UNIQUE</span>
                </div>
                <div class="idx-cols"><template v-for="(c, ci) in primaryRow.cols" :key="'pc' + c"><span v-if="ci" style="color:var(--fg-dim)">,</span><code>{{ c }}</code></template></div>
              </div>
              <div class="idx-acts"><span class="idx-lock">主键请在字段编辑中勾选 / 取消</span></div>
            </div>
            <div v-for="ix in idxs" :key="ix.name" class="idx-row" :data-idx="ix.name">
              <span class="idx-ic"><svg class="ic"><use :href="ix.unique ? '#i-check' : '#i-filt'"/></svg></span>
              <div class="idx-main">
                <div class="idx-name">
                  {{ ix.name }}
                  <span v-if="ix.unique" class="badge idx-b u">UNIQUE</span>
                  <span v-if="ix.method" class="badge idx-b m">{{ ix.method }}</span>
                </div>
                <div class="idx-cols"><template v-for="(c, ci) in (ix.cols || [])" :key="'ix' + ix.name + c"><span v-if="ci" style="color:var(--fg-dim)">,</span><code>{{ c }}</code></template></div>
              </div>
              <div class="idx-acts">
                <button class="btn ghost" type="button" data-iact="edit" :data-idx="ix.name" @click="openIdxModal('edit', ix)"><svg class="ic"><use href="#i-edit"/></svg>编辑</button>
                <button class="btn ghost" type="button" data-iact="del" :data-idx="ix.name" @click="deleteIdx(ix)"><svg class="ic"><use href="#i-x"/></svg>删除</button>
              </div>
            </div>
          </div>
        </div>
      </div>

      <div class="card" id="dsgFkCard">
        <div class="card-h idx-head">
          <svg class="ic ico-fn"><use href="#i-key"/></svg>外键
          <span class="muted" style="font-family:var(--font-mono);font-size:11px">{{ fks.length }} 个外键</span>
          <span class="spacer"></span>
          <span class="idx-note">后端 /api/meta/foreign_keys · ALTER plan add/drop_foreign_keys</span>
          <button class="btn ghost" id="dsgFkAdd" type="button" @click="openFkModal('add')"><svg class="ic"><use href="#i-plus"/></svg>添加外键</button>
        </div>
        <div class="card-b" id="dsgFkBody">
          <div v-if="!fks.length" class="idx-empty">暂无外键{{ engine === 'sqlite' ? '（SQLite 后端不支持通过 ALTER 增删外键）' : '' }}。</div>
          <div v-else class="idx-list">
            <div v-for="fk in fks" :key="fk.name" class="idx-row" :data-fk="fk.name">
              <span class="idx-ic"><svg class="ic"><use href="#i-key"/></svg></span>
              <div class="idx-main">
                <div class="idx-name">{{ fk.name }}<span class="badge idx-b m">{{ (fk.columns || []).join(', ') }} → {{ fk.ref_table }}({{ (fk.ref_columns || []).join(', ') }})</span></div>
                <div class="idx-cols">
                  <span>引用 <code>{{ fk.ref_schema || schema }}.{{ fk.ref_table }}</code></span>
                  <span v-if="fk.on_delete">ON DELETE <code>{{ fk.on_delete }}</code></span>
                  <span v-if="fk.on_update">ON UPDATE <code>{{ fk.on_update }}</code></span>
                </div>
              </div>
              <div class="idx-acts">
                <button class="btn ghost" type="button" @click="openFkModal('edit', fk)"><svg class="ic"><use href="#i-edit"/></svg>编辑</button>
                <button class="btn ghost" type="button" @click="deleteFk(fk)"><svg class="ic"><use href="#i-x"/></svg>删除</button>
              </div>
            </div>
          </div>
        </div>
      </div>

      <div class="card">
        <div class="card-h">
          <svg class="ic"><use href="#i-flask"/></svg>{{ isNewTable ? 'CREATE TABLE 预览' : 'ALTER SQL 预览' }}
          <span class="muted">{{ isNewTable ? '创建前先看将执行的 CREATE TABLE 与索引/外键 SQL' : ('保存前先看' + (isMy ? '将执行的 ALTER' : '后台真实生成的') + ' SQL') }} · 按 {{ engName }} 方言</span>
          <span class="spacer"></span>
          <span v-if="previewState.loading" class="muted"><span class="spin" style="display:inline-block;vertical-align:-2px"></span> 预览生成中…</span>
        </div>
        <div class="card-b">
          <div v-if="previewState.error" class="idx-error-box" id="dsgPreviewError">后端预览失败：{{ previewState.error }}</div>
          <pre class="sql-preview" id="dsgSqlPreview" v-html="previewHtml"></pre>
        </div>
        <div v-if="applyError" class="idx-error-box" id="dsgApplyError" style="margin:0 12px 10px">{{ isNewTable ? '创建失败' : '应用失败' }}：{{ applyError }}</div>
        <div v-if="appliedMsg" class="idx-ok-box" id="dsgApplied">{{ appliedMsg }}</div>
        <div class="preview-actions">
          <span class="muted" style="margin-right:auto;font-size:11.5px">
            {{ catalog.source === 'api' ? '类型/索引目录来自 GET /api/meta/datatypes' : '类型目录回退内置表' }}
            <template v-if="columnExtrasError"> · 字符集/排序规则读取失败：{{ columnExtrasError }}</template>
          </span>
          <button class="btn ghost" id="dsgCancel" @click="discardAndClose">取消</button>
          <button class="btn ghost" id="dsgCopy" @click="copySql"><svg class="ic"><use href="#i-copy"/></svg>复制 SQL</button>
          <button class="btn run" id="dsgApply" :disabled="applying || loading || !!loadError || planInfo.errors.length > 0" :class="{ 'is-running': applying }" @click="applyChanges">
            <svg class="ic"><use href="#i-check"/></svg>{{ applying ? (isNewTable ? '正在创建…' : '正在应用…') : (isNewTable ? '创建表' : '应用更改') }}<template v-if="totalOps && !isNewTable">（{{ totalOps }} 项）</template><template v-if="isNewTable && cols.length">（{{ cols.length }} 列）</template>
          </button>
        </div>
      </div>
    </div>

    <!-- 索引弹窗 -->
    <div v-if="idxForm.open" class="idx-modal" id="dsgIdxModal">
      <div class="idx-modal-card" role="dialog" aria-modal="true" :aria-label="idxForm.mode === 'add' ? '添加索引' : '编辑索引'">
        <div class="idx-modal-hd">
          <svg class="ic"><use :href="idxForm.mode === 'add' ? '#i-plus' : '#i-edit'"/></svg>
          <span>{{ idxForm.mode === 'add' ? '添加索引' : '编辑索引：' + idxForm.origName }}</span>
          <span class="muted" style="font-weight:400;font-size:11.5px">{{ engName }} · {{ engine === 'mongo' ? '索引类型 / 方向' : '索引类型' }}</span>
          <button class="dm-close" type="button" id="dsgIdxModalClose" aria-label="关闭" @click="closeIdxModal"><svg class="ic"><use href="#i-x"/></svg></button>
        </div>
        <div class="idx-modal-b" id="dsgIdxForm">
          <div class="idx-form-row">
            <label class="fld">索引名称
              <input class="inp mono" id="dsgIdxName" v-model="idxForm.name" :placeholder="'idx_' + ((formColsOrdered()[0]) || (cols[1] && cols[1].name) || 'col')" autocomplete="off" spellcheck="false" @input="idxErr = ''">
            </label>
            <label class="fld">{{ engine === 'mongo' ? '索引类型 / 方向' : '索引类型' }}
              <select class="inp" id="dsgIdxMethod" v-model="idxForm.method">
                <option v-for="m in methods" :key="m" :value="m">{{ m }}</option>
              </select>
            </label>
            <label class="sw"><input type="checkbox" id="dsgIdxUnique" v-model="idxForm.unique"><span>{{ engine === 'mongo' ? '唯一索引 unique' : '唯一索引 UNIQUE' }}</span></label>
          </div>
          <div class="idx-note" style="margin-top:8px">{{ isPg ? '索引方法来自后台目录；btree 之外的 GIN/HASH/GiST/BRIN/SP-GiST 会在应用阶段真实重建为所选方法。' : ((isOracle || isSqlServer) ? '索引方法来自后台目录；BTREE/NONCLUSTERED 之外的 BITMAP/CLUSTERED/COLUMNSTORE 会在应用阶段通过真实查询重建为所选方法。' : '后端 /api/alter/table 仅按列与唯一性创建索引；自定义方法仅用于参考预览，应用时由引擎默认方法创建。') }}</div>
          <div class="idx-col-pick">
            <span>索引列（表字段可多选，按表字段顺序生成）</span>
            <div class="idx-col-chks">
              <label v-for="c in cols" :key="c.name" class="idx-col-chk" :class="{ on: idxForm.cols.includes(c.name) }">
                <input type="checkbox" class="idx-col-box" :value="c.name" :checked="idxForm.cols.includes(c.name)" @change="toggleFormCol(c.name, $event.target.checked)"><span>{{ c.name }}</span>
              </label>
            </div>
          </div>
          <div class="idx-sql-hint">{{ idxHint }}</div>
        </div>
        <div class="idx-modal-ft">
          <span class="idx-modal-tip">{{ engName }} 语法；保存后加入待应用变更</span>
          <div class="idx-err" id="dsgIdxErr" :style="{ display: idxErr ? '' : 'none' }">{{ idxErr }}</div>
          <button class="btn ghost" type="button" data-iact="cancel" id="dsgIdxCancel" @click="closeIdxModal">取消</button>
          <button class="btn run" type="button" data-iact="save" id="dsgIdxSave" @click="saveIdxForm"><svg class="ic"><use href="#i-check"/></svg>保存索引</button>
        </div>
      </div>
    </div>

    <!-- 外键弹窗 -->
    <div v-if="fkForm.open" class="idx-modal" id="dsgFkModal">
      <div class="idx-modal-card" role="dialog" aria-modal="true" :aria-label="fkForm.mode === 'add' ? '添加外键' : '编辑外键'">
        <div class="idx-modal-hd">
          <svg class="ic"><use :href="fkForm.mode === 'add' ? '#i-plus' : '#i-edit'"/></svg>
          <span>{{ fkForm.mode === 'add' ? '添加外键' : '编辑外键：' + fkForm.origName }}</span>
          <span class="muted" style="font-weight:400;font-size:11.5px">{{ engName }} · REFERENCES 约束</span>
          <button class="dm-close" type="button" aria-label="关闭" @click="closeFkModal"><svg class="ic"><use href="#i-x"/></svg></button>
        </div>
        <div class="idx-modal-b">
          <div class="idx-form-row">
            <label class="fld">外键名称
              <input class="inp mono" v-model="fkForm.name" placeholder="fk_order_user" autocomplete="off" spellcheck="false" @input="fkErr = ''">
            </label>
            <label class="fld">引用 Schema
              <input class="inp mono" :value="fkForm.refSchema" placeholder="默认当前库" @change="onRefSchemaChange">
            </label>
            <label class="fld">引用表
              <select class="inp" :value="fkForm.refTable" @change="onRefTableChange">
                <option value="">请选择引用表</option>
                <option v-for="t in refTables" :key="t" :value="t">{{ t }}</option>
              </select>
            </label>
          </div>
          <div class="idx-note" style="margin-top:8px" v-if="refBusy">正在读取引用表字段…</div>
          <div class="fk-pick-wrap">
            <div class="idx-col-pick" style="flex:1;min-width:220px">
              <span>本地列（可多选，与引用列顺序一一对应）</span>
              <div class="idx-col-chks">
                <label v-for="c in cols" :key="'fl' + c.name" class="idx-col-chk" :class="{ on: fkForm.columns.includes(c.name) }">
                  <input type="checkbox" :checked="fkForm.columns.includes(c.name)" @change="toggleFkCol(fkForm.columns, c.name, $event.target.checked)"><span>{{ c.name }}</span>
                </label>
              </div>
            </div>
            <div class="idx-col-pick" style="flex:1;min-width:220px">
              <span>引用列（可多选）</span>
              <div class="idx-col-chks">
                <label v-for="c in refColumns" :key="'rc' + c" class="idx-col-chk" :class="{ on: fkForm.refColumns.includes(c) }">
                  <input type="checkbox" :checked="fkForm.refColumns.includes(c)" @change="toggleFkCol(fkForm.refColumns, c, $event.target.checked)"><span>{{ c }}</span>
                </label>
                <span v-if="!refColumns.length" class="muted" style="font-size:11.5px">选择引用表后加载字段</span>
              </div>
            </div>
          </div>
          <div class="idx-form-row" style="margin-top:10px">
            <label class="fld">ON UPDATE
              <select class="inp" v-model="fkForm.onUpdate"><option value="">默认（不指定）</option><option>NO ACTION</option><option>RESTRICT</option><option>CASCADE</option><option>SET NULL</option><option>SET DEFAULT</option></select>
            </label>
            <label class="fld">ON DELETE
              <select class="inp" v-model="fkForm.onDelete"><option value="">默认（不指定）</option><option>NO ACTION</option><option>RESTRICT</option><option>CASCADE</option><option>SET NULL</option><option>SET DEFAULT</option></select>
            </label>
          </div>
          <div v-if="isMy || isPg || isOracle || isSqlServer" class="idx-sql-hint" id="dsgFkHint">{{ fkHint }}</div>
          <div v-if="fkErr" class="idx-err" style="display:block">{{ fkErr }}</div>
        </div>
        <div class="idx-modal-ft">
          <span class="idx-modal-tip">{{ engName }} 语法；保存后加入待应用变更</span>
          <button class="btn ghost" type="button" @click="closeFkModal">取消</button>
          <button class="btn run" type="button" id="dsgFkSave" @click="saveFkForm"><svg class="ic"><use href="#i-check"/></svg>保存外键</button>
        </div>
      </div>
    </div>
  </div>
</template>
