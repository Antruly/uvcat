<script setup>
import { ref, reactive, computed, watch, onMounted, onBeforeUnmount } from 'vue'
import { S, toast } from '../../../store'
import {
  txt, isPlainObject, apiCall, rawErr, errMsg, openMongoSession, disconnectSession,
  mongoRawCommand, parseObjectText, parseInsertText, parsePipelineText,
  parseSkip, parseLimit, parseMaxDocuments, idFilterValue, buildDocUpdate,
  highlightJson, docKeysOf, fmtIndexKey, parseAggregateRows, copyText, enc
} from './mongo/mongoApi'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

let alive = true
let mounted = false

const conn = computed(() => props.conn || null)
const isMongo = computed(() => {
  const k = String((conn.value && conn.value.db) || '').toLowerCase()
  return k === 'mongo' || k === 'mongodb'
})

/* ---------- 会话：按数据库缓存独立后端会话，卸载/切换连接时释放 ---------- */
const sessions = new Map()
let sessionGen = 0

function closeSessions() {
  sessionGen++
  sessions.forEach(ent => {
    if (ent && ent.cid) disconnectSession(ent.cid)
  })
  sessions.clear()
}

function cidFor(dbName) {
  const key = txt(dbName) || 'test'
  let ent = sessions.get(key)
  if (ent && ent.cid) return Promise.resolve(ent.cid)
  if (ent && ent.promise) return ent.promise
  if (!ent) { ent = { cid: '', promise: null }; sessions.set(key, ent) }
  const gen = sessionGen
  const c = conn.value
  ent.promise = openMongoSession(c, key).then(cid => {
    ent.promise = null
    if (!alive || gen !== sessionGen) {
      disconnectSession(cid)
      throw new Error('会话已失效')
    }
    ent.cid = cid
    return cid
  }, e => {
    ent.promise = null
    if (sessions.get(key) === ent) sessions.delete(key)
    throw e
  })
  return ent.promise
}

/* ---------- 状态 ---------- */
const TABS = [
  { k: 'find', label: 'Find' },
  { k: 'agg', label: 'Aggregate' },
  { k: 'crud', label: 'CRUD' },
  { k: 'idx', label: '索引' },
  { k: 'cnt', label: 'count / distinct' }
]

const DIR_OPTIONS = [
  { v: 1, label: 'Asc (1)' },
  { v: -1, label: 'Desc (-1)' },
  { v: 'text', label: 'Text ("text")' },
  { v: 'hashed', label: 'Hashed ("hashed")' }
]

const DEFAULT_PIPELINE = '[\n  { "$match": { "balance": { "$gte": 0 } } },\n  { "$group": { "_id": "$status", "n": { "$sum": 1 }, "total": { "$sum": "$balance" } } },\n  { "$sort": { "n": -1 } }\n]'
const DEFAULT_INSERT = '{"name":"新用户","email":"new@example.com","status":"active"}'

const st = reactive({
  initDone: false,
  tab: 'find',
  db: '',
  dbs: [],
  dbLoading: false,
  dbError: '',
  collections: [],
  collLoading: false,
  collLoaded: false,
  collError: '',
  counts: {},
  totalCount: null,
  countError: '',
  coll: ''
})

const collSearch = ref('')
const q = reactive({ filter: '{}', projection: '', sort: '', skip: '0', limit: '50' })

const find = reactive({
  loading: false,
  loaded: false,
  error: '',
  docs: [],
  keys: [],
  truncated: false,
  skip: 0,
  limit: 50,
  filteredCount: null,
  selectedIdx: -1
})

const insertFind = reactive({ text: DEFAULT_INSERT, busy: false, err: '', out: '' })

const agg = reactive({
  pipeline: DEFAULT_PIPELINE,
  allowDisk: false,
  maxDocs: '10000',
  loading: false,
  error: '',
  docs: [],
  keys: [],
  selectedIdx: -1,
  truncated: false,
  elapsed: null,
  meta: ''
})

const crud = reactive({
  insertText: DEFAULT_INSERT,
  insertBusy: false,
  insertOut: '',
  insertErr: '',
  updFilter: '{"_id":3}',
  updSet: '{"$set":{"status":"active"}}',
  upsert: false,
  multi: true,
  updBusy: false,
  updOut: '',
  updErr: '',
  delFilter: '{"status":"disabled"}',
  delMulti: false,
  delOut: '',
  delErr: ''
})

let idxRowSeq = 0
function makeIdxRow(field, dir) {
  return { id: ++idxRowSeq, field: field == null ? '' : String(field), dir: dir == null ? 1 : dir }
}

const idx = reactive({
  loading: false,
  loaded: false,
  error: '',
  items: [],
  rows: [makeIdxRow('created_at', -1)],
  unique: false,
  name: '',
  busy: false,
  formErr: '',
  actionErr: '',
  out: ''
})
const idxKeyText = ref('{"created_at":-1}')

const cnt = reactive({
  filter: '{}',
  busy: false,
  out: '',
  err: '',
  distinctField: 'status',
  distinctFilter: '{}',
  distBusy: false,
  distOut: '',
  distErr: ''
})

const edit = reactive({
  open: false,
  busy: false,
  err: '',
  text: '',
  orig: null,
  db: '',
  coll: '',
  target: ''
})

const del = reactive({
  open: false,
  busy: false,
  ack: false,
  err: '',
  target: '',
  message: '',
  detail: '',
  filter: null,
  multi: false,
  source: '',
  docIndex: -1,
  idxName: '',
  db: '',
  coll: ''
})

let seqLoad = 0
let seqFind = 0
let seqIdx = 0
let seqTotal = 0
let seqCounts = 0
let seqDbs = 0
let seqAgg = 0
let pendingCollOnce = ''

/* ---------- 计算属性 ---------- */
const dbOptions = computed(() => {
  const arr = st.dbs.slice()
  if (st.db && arr.indexOf(st.db) < 0) arr.unshift(st.db)
  return arr
})

const filteredCollections = computed(() => {
  const kw = collSearch.value.trim().toLowerCase()
  if (!kw) return st.collections
  return st.collections.filter(c => c.toLowerCase().indexOf(kw) >= 0)
})

const selectedDoc = computed(() => {
  const arr = find.docs
  if (!arr.length || find.selectedIdx < 0 || find.selectedIdx >= arr.length) return null
  return arr[find.selectedIdx]
})

const aggSelectedDoc = computed(() => {
  const arr = agg.docs
  if (!arr.length || agg.selectedIdx < 0 || agg.selectedIdx >= arr.length) return null
  return arr[agg.selectedIdx]
})

const delIsIndex = computed(() => del.source === 'index')
const delTitle = computed(() => (delIsIndex.value ? '确认删除索引？' : '确认删除文档？'))
const delAckText = computed(() => (delIsIndex.value ? '删除索引' : '删除文档'))
const connHost = computed(() => {
  const c = conn.value || {}
  return c.host ? (c.host + (c.port ? ':' + c.port : '')) : ''
})
const connSummary = computed(() => {
  const c = conn.value || {}
  return [c.name || '', connHost.value].filter(Boolean).join(' · ')
})

const canPrev = computed(() => find.loaded && find.skip > 0)
const canNext = computed(() => {
  if (!find.loaded || !find.docs.length) return false
  if (find.filteredCount != null) return find.skip + find.docs.length < find.filteredCount
  return !!find.truncated
})
const pageNo = computed(() => Math.floor(find.skip / Math.max(1, find.limit)) + 1)

function keyObjFromRows(rows) {
  const o = {}
  for (const r of rows || []) {
    const f = txt(r.field).trim()
    if (!f) continue
    const d = r.dir
    o[f] = (d === '1') ? 1 : (d === '-1') ? -1 : d
  }
  return o
}

watch(() => idx.rows, () => {
  idxKeyText.value = JSON.stringify(keyObjFromRows(idx.rows))
}, { deep: true })

function syncRowsFromKeyText() {
  try {
    const o = JSON.parse(txt(idxKeyText.value).trim() || '{}')
    if (!isPlainObject(o)) return
    const keys = Object.keys(o)
    if (!keys.length) return
    idxKeyText.value = JSON.stringify(o)
    idx.rows = keys.map(k => makeIdxRow(k, o[k]))
  } catch (e) {}
}

function addIdxRow() {
  idx.rows.push(makeIdxRow('', 1))
}
function removeIdxRow(i) {
  if (idx.rows.length <= 1) {
    idx.rows[0].field = ''
    idx.rows[0].dir = 1
    return
  }
  idx.rows.splice(i, 1)
}

/* ---------- 展示辅助 ---------- */
function isNullish(v) { return v === null || v === undefined }
function cellText(v) {
  if (isNullish(v)) return 'NULL'
  if (typeof v === 'object') {
    try { return JSON.stringify(v) } catch (e) { return String(v) }
  }
  return String(v)
}
function docJson(doc) { return highlightJson(doc) }
function docPretty(doc) {
  try { return JSON.stringify(doc, null, 2) } catch (e) { return String(doc) }
}

/* ---------- 初始加载 / 集合 ---------- */
function takePendingDb() {
  let db = ''
  try {
    if (window.__uvMongoPendingDb) {
      db = String(window.__uvMongoPendingDb)
      window.__uvMongoPendingDb = ''
    }
  } catch (e) {}
  if (!db) {
    try {
      if (S && S.treeCurDb && conn.value && S.treeCurDb.connId === conn.value.id && S.treeCurDb.name) {
        db = String(S.treeCurDb.name)
      }
    } catch (e) {}
  }
  return db || (conn.value && conn.value.dbname) || 'uvcat'
}

function takePendingCollection(db) {
  try {
    if (window.__uvMongoPendingCollection) {
      const v = String(window.__uvMongoPendingCollection || '')
      window.__uvMongoPendingCollection = ''
      if (v) return v
    }
  } catch (e) {}
  try {
    const p = S && S.previewObj
    if (p && conn.value && p.connId === conn.value.id && (p.type === 'table' || p.type === 'view')) {
      if (!p.db || p.db === db) return String(p.name || '')
    }
  } catch (e) {}
  return ''
}

function resetForConn() {
  st.tab = 'find'
  st.dbs = []
  st.dbLoading = false
  st.dbError = ''
  st.db = ''
  st.collections = []
  st.collLoading = false
  st.collLoaded = false
  st.collError = ''
  st.counts = {}
  st.totalCount = null
  st.countError = ''
  st.coll = ''
  collSearch.value = ''
  q.filter = '{}'
  q.projection = ''
  q.sort = ''
  q.skip = '0'
  q.limit = '50'
  find.loading = false
  find.loaded = false
  find.error = ''
  find.docs = []
  find.keys = []
  find.truncated = false
  find.skip = 0
  find.limit = 50
  find.filteredCount = null
  find.selectedIdx = -1
  insertFind.text = DEFAULT_INSERT
  insertFind.busy = false
  insertFind.err = ''
  insertFind.out = ''
  agg.pipeline = DEFAULT_PIPELINE
  agg.allowDisk = false
  agg.maxDocs = '10000'
  agg.loading = false
  agg.error = ''
  agg.docs = []
  agg.keys = []
  agg.selectedIdx = -1
  agg.truncated = false
  agg.elapsed = null
  agg.meta = ''
  crud.insertText = DEFAULT_INSERT
  crud.insertBusy = false
  crud.insertOut = ''
  crud.insertErr = ''
  crud.updFilter = '{"_id":3}'
  crud.updSet = '{"$set":{"status":"active"}}'
  crud.upsert = false
  crud.multi = true
  crud.updBusy = false
  crud.updOut = ''
  crud.updErr = ''
  crud.delFilter = '{"status":"disabled"}'
  crud.delMulti = false
  crud.delOut = ''
  crud.delErr = ''
  idx.loading = false
  idx.loaded = false
  idx.error = ''
  idx.items = []
  idx.rows = [makeIdxRow('created_at', -1)]
  idxKeyText.value = '{"created_at":-1}'
  idx.unique = false
  idx.name = ''
  idx.busy = false
  idx.formErr = ''
  idx.actionErr = ''
  idx.out = ''
  cnt.filter = '{}'
  cnt.busy = false
  cnt.out = ''
  cnt.err = ''
  cnt.distinctField = 'status'
  cnt.distinctFilter = '{}'
  cnt.distBusy = false
  cnt.distOut = ''
  cnt.distErr = ''
  edit.open = false
  edit.busy = false
  edit.err = ''
  edit.text = ''
  edit.orig = null
  edit.db = ''
  edit.coll = ''
  edit.target = ''
  del.open = false
  del.busy = false
  del.ack = false
  del.err = ''
  del.target = ''
  del.message = ''
  del.detail = ''
  del.filter = null
  del.multi = false
  del.source = ''
  del.docIndex = -1
  del.idxName = ''
  del.db = ''
  del.coll = ''
  pendingCollOnce = ''
}

function clearTabOutputs() {
  seqAgg++
  insertFind.out = ''
  insertFind.err = ''
  insertFind.busy = false
  agg.loading = false
  agg.error = ''
  agg.docs = []
  agg.keys = []
  agg.selectedIdx = -1
  agg.truncated = false
  agg.elapsed = null
  agg.meta = ''
  crud.insertOut = ''
  crud.insertErr = ''
  crud.updOut = ''
  crud.updErr = ''
  crud.delOut = ''
  crud.delErr = ''
  cnt.out = ''
  cnt.err = ''
  cnt.distOut = ''
  cnt.distErr = ''
  cnt.busy = false
  cnt.distBusy = false
  idx.out = ''
  idx.actionErr = ''
  idx.formErr = ''
  idx.error = ''
  edit.open = false
  edit.busy = false
  edit.err = ''
  del.open = false
  del.busy = false
  del.ack = false
  del.err = ''
  del.source = ''
  del.docIndex = -1
  del.idxName = ''
  del.filter = null
}

async function loadDatabases() {
  const my = ++seqDbs
  st.dbLoading = true
  st.dbError = ''
  try {
    const cid = await cidFor('admin')
    if (!alive || my !== seqDbs) return
    const doc = await mongoRawCommand(cid, 'admin', { listDatabases: 1 })
    if (!alive || my !== seqDbs) return
    const list = (Array.isArray(doc && doc.databases) ? doc.databases : [])
      .map(d => (typeof d === 'string' ? d : (d && d.name)))
      .filter(Boolean)
    st.dbs = list
  } catch (e) {
    if (!alive || my !== seqDbs) return
    st.dbError = errMsg(e, '读取数据库列表失败')
  } finally {
    if (alive && my === seqDbs) st.dbLoading = false
  }
}

async function loadCollectionsSeq(seq, autoSelect) {
  const db = st.db
  st.collLoading = true
  st.collError = ''
  st.collLoaded = false
  try {
    const cid = await cidFor(db)
    if (!alive || seq !== seqLoad || st.db !== db) return
    const j = await apiCall('/api/mongo/collections?' + enc({ connection_id: cid, database: db }))
    if (!alive || seq !== seqLoad || st.db !== db) return
    if (!j || j.ok === false) {
      st.collections = []
      st.coll = ''
      st.collError = rawErr(j, '读取集合失败')
      st.collLoaded = true
      st.totalCount = null
      st.countError = ''
      st.counts = {}
      find.loading = false
      find.loaded = false
      find.docs = []
      find.keys = []
      find.error = ''
      find.filteredCount = null
      find.selectedIdx = -1
      return
    }
    const names = (j.collections || [])
      .map(x => (typeof x === 'string' ? x : (x && x.name)))
      .filter(Boolean)
    st.collections = names
    if (st.coll && names.indexOf(st.coll) < 0) st.coll = ''
    if (!st.coll && autoSelect && names.length) {
      let pick = ''
      if (pendingCollOnce && names.indexOf(pendingCollOnce) >= 0) pick = pendingCollOnce
      pendingCollOnce = ''
      st.coll = pick || names[0]
    } else {
      pendingCollOnce = ''
    }
    st.collLoaded = true
    st.collError = ''
    if (st.coll) {
      const tasks = [loadCollectionCount(db, st.coll), loadFind()]
      refreshCounts()
      if (st.tab === 'idx') loadIndexes()
      await Promise.all(tasks)
    } else {
      st.totalCount = null
      st.countError = ''
      st.counts = {}
      find.loading = false
      find.loaded = false
      find.docs = []
      find.keys = []
      find.error = ''
      find.filteredCount = null
      find.selectedIdx = -1
    }
  } catch (e) {
    if (!alive || seq !== seqLoad || st.db !== db) return
    st.collections = []
    st.coll = ''
    st.collError = errMsg(e, '读取集合失败')
    st.collLoaded = true
    st.totalCount = null
    st.countError = ''
    st.counts = {}
    find.loading = false
    find.loaded = false
    find.docs = []
    find.keys = []
    find.error = ''
  } finally {
    if (alive && seq === seqLoad) st.collLoading = false
  }
}

async function reloadAll() {
  if (!isMongo.value) return
  loadDatabases()
  const seq = ++seqLoad
  await loadCollectionsSeq(seq, true)
}

function onDbChange() {
  if (!isMongo.value) return
  pendingCollOnce = ''
  q.skip = '0'
  find.loading = false
  find.loaded = false
  find.error = ''
  find.docs = []
  find.keys = []
  find.truncated = false
  find.filteredCount = null
  find.selectedIdx = -1
  st.coll = ''
  st.collections = []
  st.collLoading = false
  st.collLoaded = false
  st.collError = ''
  st.counts = {}
  st.totalCount = null
  st.countError = ''
  idx.items = []
  idx.loaded = false
  idx.loading = false
  idx.error = ''
  seqFind++
  seqIdx++
  seqTotal++
  seqCounts++
  clearTabOutputs()
  const seq = ++seqLoad
  loadCollectionsSeq(seq, true)
}

function selectCollection(c) {
  if (!c) return
  const changed = st.coll !== c
  st.coll = c
  if (!changed) return
  q.skip = '0'
  find.loading = false
  find.loaded = false
  find.error = ''
  find.docs = []
  find.keys = []
  find.truncated = false
  find.filteredCount = null
  find.selectedIdx = -1
  st.totalCount = null
  st.countError = ''
  idx.items = []
  idx.loaded = false
  idx.loading = false
  idx.error = ''
  seqIdx++
  seqTotal++
  clearTabOutputs()
  loadCollectionCount(st.db, c)
  loadFind()
  if (st.tab === 'idx') loadIndexes()
}

function onCollSelect(c) {
  if (c != null) selectCollection(String(c))
}

/* ---------- 计数 ---------- */
async function countFiltered(db, cid, coll, filter) {
  const j = await apiCall('/api/mongo/count', {
    method: 'POST',
    body: { connection_id: cid, database: db, collection: coll, filter: filter || {} }
  })
  if (!j || j.ok === false) throw new Error(rawErr(j, '计数失败'))
  return j.count != null ? Number(j.count) : 0
}

async function loadCollectionCount(db, coll) {
  const my = ++seqTotal
  if (!coll) {
    st.totalCount = null
    st.countError = ''
    return
  }
  try {
    const cid = await cidFor(db)
    if (!alive || my !== seqTotal) return
    const j = await apiCall('/api/mongo/count', {
      method: 'POST',
      body: { connection_id: cid, database: db, collection: coll, filter: {} }
    })
    if (!alive || my !== seqTotal) return
    if (!j || j.ok === false) {
      if (st.db === db && st.coll === coll) {
        st.totalCount = null
        st.countError = rawErr(j, '读取文档计数失败')
      }
      return
    }
    const n = j.count != null ? Number(j.count) : 0
    if (st.db === db && st.coll === coll) {
      st.totalCount = n
      st.countError = ''
    }
    st.counts[coll] = n
  } catch (e) {
    if (!alive || my !== seqTotal) return
    if (st.db === db && st.coll === coll) {
      st.totalCount = null
      st.countError = errMsg(e, '读取文档计数失败')
    }
  }
}

async function refreshCounts() {
  const db = st.db
  const names = st.collections.slice(0, 100)
  const my = ++seqCounts
  const next = {}
  let pos = 0
  async function worker() {
    while (alive && my === seqCounts && pos < names.length) {
      const name = names[pos++]
      try {
        const cid = await cidFor(db)
        if (!alive || my !== seqCounts) return
        const j = await apiCall('/api/mongo/count', {
          method: 'POST',
          body: { connection_id: cid, database: db, collection: name, filter: {} }
        })
        if (!alive || my !== seqCounts) return
        if (j && j.ok !== false) next[name] = j.count != null ? Number(j.count) : 0
      } catch (e) {}
    }
  }
  await Promise.all([worker(), worker(), worker(), worker()])
  if (!alive || my !== seqCounts) return
  if (st.db !== db) return
  st.counts = next
  if (st.coll && next[st.coll] != null) st.totalCount = next[st.coll]
}

/* ---------- find ---------- */
async function loadFind() {
  const my = ++seqFind
  const db = st.db
  const coll = st.coll
  if (!coll) {
    find.error = '请选择集合'
    find.loading = false
    find.loaded = false
    find.docs = []
    find.keys = []
    find.truncated = false
    find.filteredCount = null
    find.selectedIdx = -1
    return
  }
  let filter, projection, sort, limit, skip
  try {
    filter = parseObjectText(q.filter, 'filter')
    projection = parseObjectText(q.projection, 'projection')
    sort = parseObjectText(q.sort, 'sort')
    limit = parseLimit(q.limit)
    skip = parseSkip(q.skip)
  } catch (e) {
    const msg = errMsg(e, '查询参数错误')
    find.error = msg
    find.loading = false
    find.loaded = false
    find.docs = []
    find.keys = []
    find.truncated = false
    find.filteredCount = null
    find.selectedIdx = -1
    toast(msg, 'i-x')
    return
  }
  find.loading = true
  find.error = ''
  try {
    const cid = await cidFor(db)
    if (!alive || my !== seqFind || st.db !== db || st.coll !== coll) return
    const j = await apiCall('/api/mongo/find', {
      method: 'POST',
      body: {
        connection_id: cid, database: db, collection: coll,
        filter, projection, sort, limit, skip
      }
    })
    if (!alive || my !== seqFind || st.db !== db || st.coll !== coll) return
    if (!j || j.ok === false) {
      const msg = rawErr(j, '查询失败')
      find.error = msg
      find.docs = []
      find.keys = []
      find.loaded = false
      find.truncated = false
      find.filteredCount = null
      find.selectedIdx = -1
      toast('Mongo 查询失败：' + msg, 'i-x')
      return
    }
    const docs = Array.isArray(j.docs) ? j.docs : []
    find.docs = docs
    find.keys = docKeysOf(docs)
    find.truncated = !!j.truncated
    find.skip = skip
    find.limit = limit
    find.filteredCount = null
    find.selectedIdx = docs.length ? 0 : -1
    find.loaded = true
    countFiltered(db, cid, coll, filter).then(n => {
      if (alive && my === seqFind && st.db === db && st.coll === coll) find.filteredCount = n
    }).catch(() => {})
  } catch (e) {
    if (!alive || my !== seqFind || st.db !== db || st.coll !== coll) return
    const msg = errMsg(e, '查询失败')
    find.error = msg
    find.docs = []
    find.keys = []
    find.loaded = false
    find.truncated = false
    find.filteredCount = null
    find.selectedIdx = -1
    toast('Mongo 查询失败：' + msg, 'i-x')
  } finally {
    if (alive && my === seqFind) find.loading = false
  }
}

function prevPage() {
  if (!canPrev.value || find.loading) return
  q.skip = String(Math.max(0, find.skip - find.limit))
  loadFind()
}
function nextPage() {
  if (!canNext.value || find.loading) return
  q.skip = String(find.skip + find.limit)
  loadFind()
}
function selectDoc(i) {
  find.selectedIdx = i
}

/* ---------- 写操作后刷新 ---------- */
async function afterMutation(db, coll) {
  if (!alive || st.db !== db || st.coll !== coll) return
  await Promise.all([loadFind(), loadCollectionCount(db, coll)])
  if (!alive || st.db !== db || st.coll !== coll) return
  refreshCounts()
  if (st.tab === 'idx' && idx.loaded) loadIndexes()
}

/* ---------- 插入 ---------- */
async function doInsert(findMode) {
  const box = findMode ? insertFind : crud
  const busyKey = findMode ? 'busy' : 'insertBusy'
  if (box[busyKey]) return
  box[findMode ? 'err' : 'insertErr'] = ''
  box[findMode ? 'out' : 'insertOut'] = ''
  let payload
  try {
    payload = parseInsertText(findMode ? insertFind.text : crud.insertText)
  } catch (e) {
    const msg = errMsg(e, 'JSON 格式错误')
    if (findMode) insertFind.err = msg
    else crud.insertErr = msg
    toast(msg, 'i-x')
    return
  }
  if (!st.coll) {
    if (findMode) insertFind.err = '请选择集合'
    else crud.insertErr = '请选择集合'
    toast('请选择集合', 'i-x')
    return
  }
  box[busyKey] = true
  const db = st.db
  const coll = st.coll
  try {
    const cid = await cidFor(db)
    const body = Object.assign({ connection_id: cid, database: db, collection: coll }, payload)
    const j = await apiCall('/api/mongo/insert', { method: 'POST', body })
    if (!j || j.ok === false) throw new Error(rawErr(j, '插入失败'))
    const n = j.inserted != null ? j.inserted : 0
    const line = 'inserted = ' + n
    if (findMode) {
      if (st.db === db && st.coll === coll) insertFind.out = line
    } else {
      if (st.db === db && st.coll === coll) crud.insertOut = line
    }
    toast('已插入文档（inserted = ' + n + '）')
    await afterMutation(db, coll)
  } catch (e) {
    const msg = errMsg(e, '插入失败')
    if (findMode) insertFind.err = msg
    else crud.insertErr = msg
    toast('插入失败：' + msg, 'i-x')
  } finally {
    box[busyKey] = false
  }
}

/* ---------- CRUD update / delete ---------- */
async function doCrudUpdate() {
  if (crud.updBusy) return
  crud.updOut = ''
  crud.updErr = ''
  let filter, update
  try {
    filter = parseObjectText(crud.updFilter, 'update filter')
    const raw = txt(crud.updSet).trim()
    if (!raw) throw new Error('update set 不能为空')
    try {
      update = JSON.parse(raw)
    } catch (e) {
      throw new Error('update set 不是合法 JSON：' + e.message)
    }
    if (!isPlainObject(update) || !Object.keys(update).length) {
      throw new Error('update 必须是非空 JSON 对象')
    }
  } catch (e) {
    const msg = errMsg(e, 'update 参数错误')
    crud.updErr = msg
    toast(msg, 'i-x')
    return
  }
  if (!st.coll) {
    crud.updErr = '请选择集合'
    toast('请选择集合', 'i-x')
    return
  }
  crud.updBusy = true
  const db = st.db
  const coll = st.coll
  try {
    const cid = await cidFor(db)
    const j = await apiCall('/api/mongo/update', {
      method: 'POST',
      body: {
        connection_id: cid, database: db, collection: coll,
        filter, update, upsert: !!crud.upsert, multi: !!crud.multi
      }
    })
    if (!j || j.ok === false) throw new Error(rawErr(j, '更新失败'))
    const matched = j.matched != null ? j.matched : 0
    const modified = j.modified != null ? j.modified : 0
    const upserted = j.upserted != null ? j.upserted : 0
    if (st.db === db && st.coll === coll) {
      crud.updOut = 'matched = ' + matched + ' · modified = ' + modified + ' · upserted = ' + upserted
    }
    toast('更新完成（matched = ' + matched + ' · modified = ' + modified + '）')
    await afterMutation(db, coll)
  } catch (e) {
    const msg = errMsg(e, '更新失败')
    crud.updErr = msg
    toast('更新失败：' + msg, 'i-x')
  } finally {
    crud.updBusy = false
  }
}

function askDeleteDoc(index) {
  const doc = find.docs[index]
  if (!doc) return
  if (doc._id == null) {
    toast('该文档缺少 _id，无法按 _id 删除', 'i-x')
    return
  }
  const db = st.db
  const coll = st.coll
  const filter = { _id: idFilterValue(doc._id) }
  del.open = true
  del.busy = false
  del.ack = false
  del.err = ''
  del.source = 'doc'
  del.docIndex = index
  del.idxName = ''
  del.db = db
  del.coll = coll
  del.filter = filter
  del.multi = false
  del.target = db + '.' + coll + ' · _id = ' + String(doc._id)
  del.message = '将从集合 ' + db + '.' + coll + ' 删除该文档，操作不可恢复。'
  del.detail = 'POST /api/mongo/delete · filter = ' + JSON.stringify(filter) + ' · multi = false'
}

function askDeleteCrud() {
  crud.delOut = ''
  crud.delErr = ''
  let filter
  try {
    filter = parseObjectText(crud.delFilter, 'delete filter')
  } catch (e) {
    const msg = errMsg(e, 'delete 参数错误')
    crud.delErr = msg
    toast(msg, 'i-x')
    return
  }
  if (!st.coll) {
    crud.delErr = '请选择集合'
    toast('请选择集合', 'i-x')
    return
  }
  const db = st.db
  const coll = st.coll
  const multi = !!crud.delMulti
  del.open = true
  del.busy = false
  del.ack = false
  del.err = ''
  del.source = 'crud'
  del.docIndex = -1
  del.idxName = ''
  del.db = db
  del.coll = coll
  del.filter = filter
  del.multi = multi
  del.target = db + '.' + coll
  del.message = '将从集合 ' + db + '.' + coll + ' 删除' +
    (multi ? '所有匹配 filter 的文档' : '匹配 filter 的 1 个文档') + '，操作不可恢复。'
  del.detail = 'POST /api/mongo/delete · filter = ' + JSON.stringify(filter) + ' · multi = ' + (multi ? 'true' : 'false')
}

function askDeleteIndex(ix) {
  if (!ix || !ix.name || ix.name === '_id_') return
  if (!st.coll) {
    idx.actionErr = '请选择集合'
    toast('请选择集合', 'i-x')
    return
  }
  idx.actionErr = ''
  idx.out = ''
  const db = st.db
  const coll = st.coll
  del.open = true
  del.busy = false
  del.ack = false
  del.err = ''
  del.source = 'index'
  del.docIndex = -1
  del.idxName = ix.name
  del.db = db
  del.coll = coll
  del.filter = null
  del.multi = false
  del.target = db + '.' + coll + ' · 索引 ' + ix.name
  del.message = '将从集合 ' + db + '.' + coll + ' 删除索引 ' + ix.name + '，操作不可恢复。'
  del.detail = 'POST /api/mongo/index · action = "drop" · name = ' + JSON.stringify(ix.name)
}

function closeDel() {
  if (del.busy) return
  del.open = false
  del.err = ''
}

async function confirmDelete() {
  if (del.busy || !del.ack) return
  del.busy = true
  del.err = ''
  const db = del.db
  const coll = del.coll
  const src = del.source
  const filter = del.filter
  const multi = !!del.multi
  const idxName = del.idxName
  try {
    const cid = await cidFor(db)
    if (src === 'index') {
      const j = await apiCall('/api/mongo/index', {
        method: 'POST',
        body: {
          connection_id: cid, database: db, collection: coll,
          action: 'drop', name: idxName
        }
      })
      if (!j || j.ok === false) throw new Error(rawErr(j, '删除索引失败'))
      const dropped = j.dropped || idxName
      if (st.db === db && st.coll === coll) {
        idx.out = '已删除索引：' + dropped
        idx.actionErr = ''
      }
      toast('索引已删除：' + dropped)
      del.open = false
      del.busy = false
      if (alive && st.db === db && st.coll === coll) await loadIndexes()
      return
    }
    const j = await apiCall('/api/mongo/delete', {
      method: 'POST',
      body: { connection_id: cid, database: db, collection: coll, filter, multi }
    })
    if (!j || j.ok === false) throw new Error(rawErr(j, '删除失败'))
    const n = j.deleted != null ? j.deleted : 0
    if (st.db === db && st.coll === coll) {
      if (src === 'crud') crud.delOut = 'deleted = ' + n
    }
    toast('已删除文档（deleted = ' + n + '）')
    del.open = false
    await afterMutation(db, coll)
  } catch (e) {
    const msg = errMsg(e, '删除失败')
    del.err = msg
    toast((src === 'index' ? '删除索引失败：' : '删除失败：') + msg, 'i-x')
  } finally {
    del.busy = false
  }
}

/* ---------- 编辑文档 ---------- */
function openEditDoc(index) {
  const doc = find.docs[index]
  if (!doc) return
  let cloned
  try { cloned = JSON.parse(JSON.stringify(doc)) } catch (e) { cloned = doc }
  edit.open = true
  edit.busy = false
  edit.err = ''
  edit.orig = cloned
  edit.text = docPretty(doc)
  edit.db = st.db
  edit.coll = st.coll
  edit.target = st.db + '.' + st.coll + ' · _id = ' + (doc._id != null ? String(doc._id) : '(无)')
  find.selectedIdx = index
}

function closeEdit() {
  if (edit.busy) return
  edit.open = false
  edit.err = ''
}

async function saveEdit() {
  if (edit.busy) return
  edit.busy = true
  edit.err = ''
  const db = edit.db
  const coll = edit.coll
  const orig = edit.orig
  try {
    if (!orig || orig._id == null) throw new Error('原文档缺少 _id，无法按 _id 更新')
    let edited
    try {
      edited = JSON.parse(edit.text)
    } catch (e) {
      throw new Error('JSON 格式错误：' + e.message)
    }
    const update = buildDocUpdate(orig, edited)
    const filter = { _id: idFilterValue(orig._id) }
    const cid = await cidFor(db)
    const j = await apiCall('/api/mongo/update', {
      method: 'POST',
      body: {
        connection_id: cid, database: db, collection: coll,
        filter, update, upsert: false, multi: false
      }
    })
    if (!j || j.ok === false) throw new Error(rawErr(j, '更新失败'))
    const matched = j.matched != null ? j.matched : 0
    const modified = j.modified != null ? j.modified : 0
    if (!matched) throw new Error('未匹配到要更新的文档（_id 可能已变化）')
    toast('已更新文档（matched = ' + matched + ' · modified = ' + modified + '）')
    edit.open = false
    edit.busy = false
    await afterMutation(db, coll)
  } catch (e) {
    const msg = errMsg(e, '更新失败')
    edit.err = msg
    toast('更新失败：' + msg, 'i-x')
  } finally {
    edit.busy = false
  }
}

/* ---------- Aggregate ---------- */
async function runAggregate() {
  if (agg.loading) return
  agg.error = ''
  agg.meta = ''
  agg.docs = []
  agg.keys = []
  agg.selectedIdx = -1
  if (!st.coll) {
    agg.error = '请选择集合'
    toast('请选择集合', 'i-x')
    return
  }
  let pipeline, maxDocs
  try {
    pipeline = parsePipelineText(agg.pipeline)
  } catch (e) {
    agg.error = errMsg(e, 'pipeline 参数错误')
    toast(agg.error, 'i-x')
    return
  }
  try {
    maxDocs = parseMaxDocuments(agg.maxDocs)
  } catch (e) {
    agg.error = errMsg(e, 'max_documents 参数错误')
    toast(agg.error, 'i-x')
    return
  }
  const my = ++seqAgg
  const db = st.db
  const coll = st.coll
  agg.loading = true
  try {
    const cid = await cidFor(db)
    if (!alive || my !== seqAgg) return
    const j = await apiCall('/api/mongo/aggregate', {
      method: 'POST',
      body: {
        connection_id: cid, database: db, collection: coll,
        pipeline, allow_disk_use: !!agg.allowDisk, max_documents: maxDocs
      }
    })
    if (!alive || my !== seqAgg) return
    if (!j || j.ok === false) {
      const msg = rawErr(j, '聚合失败')
      agg.error = msg
      toast('聚合失败：' + msg, 'i-x')
      return
    }
    const docs = parseAggregateRows(j.rows)
    agg.docs = docs
    agg.keys = docKeysOf(docs)
    agg.selectedIdx = docs.length ? 0 : -1
    agg.truncated = !!j.truncated
    agg.elapsed = j.elapsed_ms != null ? j.elapsed_ms : null
    agg.meta = '返回 ' + docs.length + ' 条' + (agg.truncated ? '（已截断）' : '') +
      ' · 数据库 ' + db + ' · 集合 ' + coll +
      (agg.elapsed != null ? ' · elapsed_ms = ' + agg.elapsed : '')
    toast('聚合完成：' + docs.length + ' 条')
  } catch (e) {
    if (!alive || my !== seqAgg) return
    const msg = errMsg(e, '聚合失败')
    agg.error = msg
    toast('聚合失败：' + msg, 'i-x')
  } finally {
    if (alive && my === seqAgg) agg.loading = false
  }
}

/* ---------- 索引 ---------- */
async function loadIndexes() {
  if (!st.coll) {
    idx.items = []
    idx.loaded = false
    idx.loading = false
    idx.error = ''
    return
  }
  const my = ++seqIdx
  const db = st.db
  const coll = st.coll
  idx.loading = true
  idx.error = ''
  try {
    const cid = await cidFor(db)
    if (!alive || my !== seqIdx || st.db !== db || st.coll !== coll) return
    const j = await apiCall('/api/mongo/indexes?' + enc({ connection_id: cid, database: db, collection: coll }))
    if (!alive || my !== seqIdx || st.db !== db || st.coll !== coll) return
    if (!j || j.ok === false) {
      idx.items = []
      idx.loaded = false
      idx.error = rawErr(j, '读取索引失败')
      return
    }
    idx.items = Array.isArray(j.indexes) ? j.indexes : []
    idx.loaded = true
  } catch (e) {
    if (!alive || my !== seqIdx) return
    idx.items = []
    idx.loaded = false
    idx.error = errMsg(e, '读取索引失败')
  } finally {
    if (alive && my === seqIdx) idx.loading = false
  }
}

async function createIndex() {
  if (idx.busy) return
  idx.formErr = ''
  idx.actionErr = ''
  idx.out = ''
  if (!st.coll) {
    idx.formErr = '请选择集合'
    toast('请选择集合', 'i-x')
    return
  }
  let key
  try {
    key = parseObjectText(idxKeyText.value, 'keys JSON')
  } catch (e) {
    idx.formErr = errMsg(e, 'keys JSON 参数错误')
    toast(idx.formErr, 'i-x')
    return
  }
  if (!Object.keys(key).length) {
    idx.formErr = 'keys JSON 必须包含至少一个字段'
    toast(idx.formErr, 'i-x')
    return
  }
  let name = txt(idx.name).trim()
  if (!name) name = Object.keys(key).map(k => k + '_' + String(key[k])).join('_')
  const db = st.db
  const coll = st.coll
  idx.busy = true
  try {
    const cid = await cidFor(db)
    const j = await apiCall('/api/mongo/index', {
      method: 'POST',
      body: {
        connection_id: cid, database: db, collection: coll,
        action: 'create', key, name, unique: !!idx.unique
      }
    })
    if (!j || j.ok === false) {
      const msg = rawErr(j, '创建索引失败')
      idx.formErr = msg
      toast('创建索引失败：' + msg, 'i-x')
      return
    }
    const made = j.name || name
    idx.out = '已创建索引：' + made + ' · key = ' + JSON.stringify(j.key || key) +
      (idx.unique ? ' · unique = true' : '')
    toast('已创建索引：' + made)
    idx.name = ''
    await loadIndexes()
  } catch (e) {
    const msg = errMsg(e, '创建索引失败')
    idx.formErr = msg
    toast('创建索引失败：' + msg, 'i-x')
  } finally {
    idx.busy = false
  }
}

/* ---------- count / distinct ---------- */
async function runCountTab() {
  if (cnt.busy) return
  cnt.out = ''
  cnt.err = ''
  if (!st.coll) {
    cnt.err = '请选择集合'
    toast('请选择集合', 'i-x')
    return
  }
  let filter
  try {
    filter = parseObjectText(cnt.filter, 'filter')
  } catch (e) {
    cnt.err = errMsg(e, 'count 参数错误')
    toast(cnt.err, 'i-x')
    return
  }
  const db = st.db
  const coll = st.coll
  cnt.busy = true
  try {
    const cid = await cidFor(db)
    const j = await apiCall('/api/mongo/count', {
      method: 'POST',
      body: { connection_id: cid, database: db, collection: coll, filter }
    })
    if (!j || j.ok === false) {
      const msg = rawErr(j, 'count 失败')
      cnt.err = msg
      toast('count 失败：' + msg, 'i-x')
      return
    }
    const n = j.count != null ? j.count : 0
    if (st.db === db && st.coll === coll) cnt.out = 'count = ' + n
    if (!Object.keys(filter).length && st.db === db && st.coll === coll) {
      st.totalCount = Number(n)
      st.counts[coll] = Number(n)
    }
  } catch (e) {
    const msg = errMsg(e, 'count 失败')
    cnt.err = msg
    toast('count 失败：' + msg, 'i-x')
  } finally {
    cnt.busy = false
  }
}

async function runDistinct() {
  if (cnt.distBusy) return
  cnt.distOut = ''
  cnt.distErr = ''
  if (!st.coll) {
    cnt.distErr = '请选择集合'
    toast('请选择集合', 'i-x')
    return
  }
  const field = txt(cnt.distinctField).trim()
  if (!field) {
    cnt.distErr = '请填写 field'
    toast('请填写 field', 'i-x')
    return
  }
  let filter
  try {
    filter = parseObjectText(cnt.distinctFilter, 'filter')
  } catch (e) {
    cnt.distErr = errMsg(e, 'distinct 参数错误')
    toast(cnt.distErr, 'i-x')
    return
  }
  const db = st.db
  const coll = st.coll
  cnt.distBusy = true
  try {
    const cid = await cidFor(db)
    const j = await apiCall('/api/mongo/distinct', {
      method: 'POST',
      body: { connection_id: cid, database: db, collection: coll, field, filter }
    })
    if (!j || j.ok === false) {
      const msg = rawErr(j, 'distinct 失败')
      cnt.distErr = msg
      toast('distinct 失败：' + msg, 'i-x')
      return
    }
    const values = Array.isArray(j.values) ? j.values : []
    const n = j.count != null ? j.count : values.length
    if (st.db === db && st.coll === coll) {
      cnt.distOut = 'values = ' + JSON.stringify(values) + ' · count = ' + n
    }
  } catch (e) {
    const msg = errMsg(e, 'distinct 失败')
    cnt.distErr = msg
    toast('distinct 失败：' + msg, 'i-x')
  } finally {
    cnt.distBusy = false
  }
}

/* ---------- 复制 / 标签页 / 生命周期 ---------- */
async function copyDoc(doc) {
  if (!doc) return
  const ok = await copyText(docPretty(doc))
  if (ok) toast('已复制文档 JSON')
  else toast('复制失败，请手动选择内容复制', 'i-x')
}

function setTab(k) {
  if (st.tab === k) return
  st.tab = k
  if (k === 'idx' && st.coll) loadIndexes()
}

function onWinKey(e) {
  if (e.key !== 'Escape') return
  if (edit.open && !edit.busy) {
    e.preventDefault()
    closeEdit()
    return
  }
  if (del.open && !del.busy) {
    e.preventDefault()
    closeDel()
  }
}

function boot() {
  closeSessions()
  resetForConn()
  if (!isMongo.value) {
    st.initDone = false
    return
  }
  st.db = takePendingDb()
  pendingCollOnce = takePendingCollection(st.db)
  st.initDone = true
  loadDatabases()
  const seq = ++seqLoad
  loadCollectionsSeq(seq, true)
}

onMounted(() => {
  mounted = true
  window.addEventListener('keydown', onWinKey, true)
  boot()
})

watch(() => (conn.value && conn.value.id) || '', (nv, ov) => {
  if (!mounted || nv === ov) return
  boot()
})

/* 对象树点选集合时，同步切换到该集合（仅同一连接、同一数据库） */
watch(() => {
  const p = S && S.previewObj
  return p ? [p.connId || '', p.type || '', p.name || '', p.db || ''] : ['', '', '', '']
}, (v, old) => {
  if (!mounted || !isMongo.value || !conn.value) return
  const [pcid, type, name, db] = v || []
  if (!name || pcid !== conn.value.id) return
  if (type !== 'table' && type !== 'view') return
  if (old && old[0] === pcid && old[2] === name && old[3] === db) return
  if (db && db !== st.db) return
  if (st.collections.indexOf(name) >= 0 && st.coll !== name) {
    selectCollection(name)
  }
})

onBeforeUnmount(() => {
  alive = false
  mounted = false
  window.removeEventListener('keydown', onWinKey, true)
  closeSessions()
})
</script>

<template>
  <div class="pane active" role="tabpanel" :data-tab="tab && tab.id">
    <div class="pane-body mg-pane">
      <div v-if="!isMongo" class="card">
        <div class="card-h">
          <svg class="ic" aria-hidden="true"><use href="#i-db"/></svg>MongoDB 工作台
          <span class="spacer"></span>
          <span class="badge r">未选择 MongoDB 连接</span>
        </div>
        <div class="card-b">
          <div class="empty" style="padding:28px 12px">
            <svg class="ic" aria-hidden="true"><use href="#i-db"/></svg>
            <b>当前连接不是 MongoDB</b>
            <span>请在对象树中点击一个 MongoDB 连接后再打开「MongoDB 工作台」。</span>
          </div>
        </div>
      </div>

      <template v-else>
        <!-- 顶部工具栏（与参考页真实实现一致） -->
        <div class="card mg-head-card">
          <div class="card-b mg-headbar">
            <svg class="ic" aria-hidden="true"><use href="#i-db"/></svg>
            <b class="mg-title">MongoDB 工作台</b>
            <span class="muted mg-db-label">数据库 {{ st.db }}</span>
            <label class="field mg-inline">集合
              <select id="mgColl" class="inp" :value="st.coll" :disabled="!st.collections.length" @change="onCollSelect($event.target.value)">
                <option v-if="!st.collections.length" value="">没有集合</option>
                <option v-for="c in st.collections" :key="c" :value="c">{{ c }}</option>
              </select>
            </label>
            <label class="field mg-inline">limit
              <input id="mgLimit" class="inp mono" v-model="q.limit" style="width:80px" inputmode="numeric" autocomplete="off">
            </label>
            <span class="spacer"></span>
            <button id="mgReload" class="btn ghost" type="button" :disabled="st.collLoading" @click="reloadAll">
              <svg class="ic" aria-hidden="true"><use href="#i-refresh"/></svg>刷新集合
            </button>
            <button id="mgRun" class="btn run" type="button" :disabled="find.loading" @click="loadFind">
              <svg class="ic" aria-hidden="true"><use href="#i-play"/></svg>find
            </button>
          </div>
        </div>

        <div class="mg-layout">
          <!-- 左侧：数据库与集合列表 -->
          <div class="card mg-side">
            <div class="card-h">
              <svg class="ic" aria-hidden="true"><use href="#i-db"/></svg>数据库与集合
              <span class="spacer"></span>
              <span class="badge n">{{ filteredCollections.length }} / {{ st.collections.length }}</span>
            </div>
            <div class="card-b mg-side-b">
              <div class="muted mg-conn-summary" :title="connSummary">
                <svg class="ic" aria-hidden="true"><use href="#i-db"/></svg>
                <span>连接 <b class="mono">{{ conn ? conn.name : '—' }}</b></span>
                <span v-if="connHost" class="mono mg-conn-host">{{ connHost }}</span>
              </div>
              <label class="field">数据库
                <select id="mgDb" class="inp" v-model="st.db" :disabled="st.dbLoading && !dbOptions.length" @change="onDbChange">
                  <option v-for="d in dbOptions" :key="d" :value="d">{{ d }}</option>
                </select>
              </label>
              <div v-if="st.dbLoading" class="muted mg-empty-mini">正在读取数据库列表…</div>
              <div v-if="st.dbError" class="err-box mg-err-box">{{ st.dbError }}</div>
              <label class="field">搜索集合
                <span class="mg-search-wrap">
                  <svg class="ic" aria-hidden="true"><use href="#i-search"/></svg>
                  <input id="mgCollSearch" class="inp" v-model="collSearch" placeholder="筛选集合…" autocomplete="off" spellcheck="false">
                </span>
              </label>
              <div class="mg-coll-list">
                <div v-if="st.collLoading" class="muted mg-empty-mini">正在读取集合…</div>
                <div v-else-if="st.collError" class="err-box mg-err-box mg-err-inline">{{ st.collError }}</div>
                <div v-else-if="!st.collLoaded" class="muted mg-empty-mini">尚未读取集合</div>
                <div v-else-if="!st.collections.length" class="muted mg-empty-mini">数据库 {{ st.db }} 中没有集合</div>
                <div v-else-if="!filteredCollections.length" class="muted mg-empty-mini">没有匹配的集合</div>
                <template v-else>
                  <button
                    v-for="c in filteredCollections"
                    :key="c"
                    type="button"
                    class="mg-coll-item"
                    :class="{ on: c === st.coll }"
                    :data-coll="c"
                    @click="selectCollection(c)"
                  >
                    <svg class="ic" aria-hidden="true"><use href="#i-tb"/></svg>
                    <span class="mg-coll-name">{{ c }}</span>
                    <span v-if="st.counts[c] != null" class="badge n">{{ st.counts[c] }}</span>
                  </button>
                </template>
              </div>
              <div class="muted mg-side-note">
                当前集合 <b class="mono">{{ st.db }}.{{ st.coll || '—' }}</b>
                <template v-if="st.coll">
                  · <b class="mono">{{ st.totalCount != null ? st.totalCount : '…' }}</b> 个文档
                </template>
                <span class="mg-api-tag">POST /api/mongo/count</span>
              </div>
              <div v-if="st.countError" class="err-box mg-err-box">{{ st.countError }}</div>
            </div>
          </div>

          <!-- 右侧：工作区 -->
          <div class="mg-main">
            <div class="tabs2 mg-tabs" role="tablist">
              <button
                v-for="tb in TABS"
                :key="tb.k"
                type="button"
                role="tab"
                :aria-selected="st.tab === tb.k"
                :class="{ on: st.tab === tb.k }"
                :data-mg-tab="tb.k"
                @click="setTab(tb.k)"
              >{{ tb.label }}</button>
            </div>

            <!-- Find -->
            <template v-if="st.tab === 'find'">
              <div class="card mg-query-card">
                <div class="card-h">
                  <svg class="ic" aria-hidden="true"><use href="#i-search"/></svg>查询条件
                  <span class="muted">POST /api/mongo/find · filter / limit</span>
                </div>
                <div class="card-b">
                  <div class="mg-query-grid">
                    <label class="field mg-filter-field">filter（JSON 对象）
                      <textarea id="mgFilter" class="inp mono" v-model="q.filter" rows="2" spellcheck="false"></textarea>
                    </label>
                    <label class="field">projection
                      <input id="mgProjection" class="inp mono" v-model="q.projection" placeholder='{"name":1,"status":1}' spellcheck="false" autocomplete="off">
                    </label>
                    <label class="field">sort
                      <input id="mgSort" class="inp mono" v-model="q.sort" placeholder='{"_id":1}' spellcheck="false" autocomplete="off">
                    </label>
                    <label class="field">skip
                      <input id="mgSkip" class="inp mono" v-model="q.skip" style="width:80px" inputmode="numeric" autocomplete="off">
                    </label>
                  </div>
                  <div class="preview-actions mg-query-actions">
                    <button id="mgRun2" class="btn run" type="button" :disabled="find.loading" @click="loadFind">
                      <svg class="ic" aria-hidden="true"><use href="#i-play"/></svg>执行 find
                    </button>
                  </div>
                  <div id="mgOut" style="margin-top:10px">
                    <div v-if="find.loading" class="muted" style="font-size:12px">正在查询 MongoDB…</div>
                    <div v-else-if="st.collError" class="err-box mg-err-box">{{ st.collError }}</div>
                    <div v-else-if="st.collLoading || !st.collLoaded" class="muted" style="font-size:12px">正在读取集合…</div>
                    <div v-else-if="!st.collections.length" class="muted" style="font-size:12px">数据库 {{ st.db }} 中没有集合</div>
                    <div v-else-if="!st.coll" class="muted" style="font-size:12px">请选择集合</div>
                    <div v-else-if="find.error" class="err-box mg-err-box">{{ find.error }}</div>
                    <template v-else-if="find.loaded">
                      <div class="muted" style="font-size:11.5px;margin-bottom:6px">
                        返回 {{ find.docs.length }} 条<span v-if="find.truncated">（已截断）</span> · 数据库 {{ st.db }} · 集合 {{ st.coll }}
                        <template v-if="find.filteredCount != null"> · 匹配 {{ find.filteredCount }} 条</template>
                      </div>
                      <div class="mg-result-bar">
                        <span>{{ find.docs.length ? '点击行查看文档 JSON' : '当前页没有匹配的文档' }}</span>
                        <span class="spacer"></span>
                        <div class="mg-pager">
                          <button class="btn ghost mg-mini-btn" type="button" :disabled="!canPrev || find.loading" @click="prevPage">上一页</button>
                          <span class="mono">第 {{ pageNo }} 页 · skip = {{ find.skip }} · limit = {{ find.limit }}</span>
                          <button class="btn ghost mg-mini-btn" type="button" :disabled="!canNext || find.loading" @click="nextPage">下一页</button>
                        </div>
                      </div>
                      <template v-if="find.docs.length">
                        <div class="grid-scroll mg-grid-scroll">
                          <table class="grid mg-grid">
                            <thead>
                              <tr>
                                <th v-for="k in find.keys" :key="k" class="mono">{{ k }}</th>
                                <th style="width:112px">操作</th>
                              </tr>
                            </thead>
                            <tbody>
                              <tr v-for="(d, i) in find.docs" :key="i" :class="{ sel: i === find.selectedIdx }" @click="selectDoc(i)">
                                <td v-for="k in find.keys" :key="k" class="mono">
                                  <span :class="{ dim: isNullish(d[k]) }">{{ cellText(d[k]) }}</span>
                                </td>
                                <td class="mg-row-acts">
                                  <button class="btn ghost mg-mini-btn" type="button" data-act="edit" @click.stop="openEditDoc(i)">编辑</button>
                                  <button class="btn ghost mg-mini-btn mg-danger" type="button" data-act="delete" @click.stop="askDeleteDoc(i)">删除</button>
                                </td>
                              </tr>
                            </tbody>
                          </table>
                        </div>
                        <div v-if="selectedDoc" class="mg-json-card">
                          <div class="mg-json-head">
                            <span class="mono">_id = {{ selectedDoc._id != null ? selectedDoc._id : '(无)' }}</span>
                            <span class="spacer"></span>
                            <button class="btn ghost mg-mini-btn" type="button" @click="copyDoc(selectedDoc)">复制 JSON</button>
                            <button class="btn ghost mg-mini-btn" type="button" @click="openEditDoc(find.selectedIdx)">编辑文档</button>
                            <button class="btn ghost mg-mini-btn mg-danger" type="button" @click="askDeleteDoc(find.selectedIdx)">删除文档</button>
                          </div>
                          <pre class="mg-json mono" v-html="docJson(selectedDoc)"></pre>
                        </div>
                      </template>
                    </template>
                    <div v-else class="muted" style="font-size:12px">点击「find」查询文档</div>
                  </div>
                </div>
              </div>

              <div class="card">
                <div class="card-h">
                  <svg class="ic" aria-hidden="true"><use href="#i-plus"/></svg>插入文档
                  <span class="muted">POST /api/mongo/insert</span>
                </div>
                <div class="card-b">
                  <label class="field">document 或 documents JSON
                    <textarea id="mgIns" class="inp mono" v-model="insertFind.text" rows="3" spellcheck="false"></textarea>
                  </label>
                  <div v-if="insertFind.err" class="err-box mg-err-box">{{ insertFind.err }}</div>
                  <div v-if="insertFind.out" class="mg-res-line mono">{{ insertFind.out }}</div>
                  <div class="preview-actions">
                    <button id="mgInsert" class="btn run" type="button" :disabled="insertFind.busy" @click="doInsert(true)">
                      <svg class="ic" aria-hidden="true"><use href="#i-plus"/></svg>{{ insertFind.busy ? '插入中…' : '插入' }}
                    </button>
                  </div>
                </div>
              </div>
            </template>

            <!-- Aggregate -->
            <template v-else-if="st.tab === 'agg'">
              <div class="card">
                <div class="card-h">
                  <svg class="ic" aria-hidden="true"><use href="#i-plan"/></svg>聚合管道
                  <span class="muted">POST /api/mongo/aggregate</span>
                </div>
                <div class="card-b">
                  <label class="field">pipeline（JSON 数组）
                    <textarea id="mgPipe" class="inp mono" v-model="agg.pipeline" rows="5" spellcheck="false" style="font-family:var(--font-mono)"></textarea>
                  </label>
                  <div class="mg-agg-opts">
                    <label class="sw"><input id="mgDisk" type="checkbox" v-model="agg.allowDisk">allow_disk_use</label>
                    <label class="field mg-inline">max_documents
                      <input id="mgMaxDocs" class="inp mono" v-model="agg.maxDocs" style="width:90px" inputmode="numeric" autocomplete="off">
                    </label>
                    <span class="spacer"></span>
                    <button id="mgAggRun" class="btn run" type="button" :disabled="agg.loading" @click="runAggregate">
                      <svg class="ic" aria-hidden="true"><use href="#i-play"/></svg>{{ agg.loading ? '聚合中…' : '执行聚合' }}
                    </button>
                  </div>
                  <div id="mgAggOut" style="margin-top:10px">
                    <div v-if="agg.error" class="err-box mg-err-box">{{ agg.error }}</div>
                    <div v-else-if="agg.loading" class="muted" style="font-size:12px">正在执行聚合…</div>
                    <template v-else-if="agg.meta">
                      <div class="muted" style="font-size:11.5px;margin-bottom:6px">{{ agg.meta }}</div>
                      <div v-if="!agg.docs.length" class="muted" style="font-size:12px">聚合结果为空</div>
                      <template v-else>
                        <div class="grid-scroll mg-grid-scroll">
                          <table class="grid mg-grid">
                            <thead><tr><th v-for="k in agg.keys" :key="k" class="mono">{{ k }}</th></tr></thead>
                            <tbody>
                              <tr v-for="(d, i) in agg.docs" :key="i" :class="{ sel: i === agg.selectedIdx }" @click="agg.selectedIdx = i">
                                <td v-for="k in agg.keys" :key="k" class="mono">
                                  <span :class="{ dim: isNullish(d[k]) }">{{ cellText(d[k]) }}</span>
                                </td>
                              </tr>
                            </tbody>
                          </table>
                        </div>
                        <div v-if="aggSelectedDoc" class="mg-json-card">
                          <div class="mg-json-head">
                            <span class="mono">结果 #{{ agg.selectedIdx + 1 }}</span>
                            <span class="spacer"></span>
                            <button class="btn ghost mg-mini-btn" type="button" @click="copyDoc(aggSelectedDoc)">复制 JSON</button>
                          </div>
                          <pre class="mg-json mono" v-html="docJson(aggSelectedDoc)"></pre>
                        </div>
                      </template>
                    </template>
                    <div v-else class="muted" style="font-size:12px">点击「执行聚合」运行 pipeline</div>
                  </div>
                </div>
              </div>
            </template>

            <!-- CRUD -->
            <template v-else-if="st.tab === 'crud'">
              <div class="split2">
                <div class="card">
                  <div class="card-h">
                    <svg class="ic" aria-hidden="true"><use href="#i-plus"/></svg>insert / update
                  </div>
                  <div class="card-b">
                    <label class="field">insert 文档 JSON
                      <textarea id="mgCrudIns" class="inp mono" v-model="crud.insertText" rows="3" spellcheck="false"></textarea>
                    </label>
                    <div class="preview-actions">
                      <button class="btn run" type="button" :disabled="crud.insertBusy" @click="doInsert(false)">
                        <svg class="ic" aria-hidden="true"><use href="#i-plus"/></svg>{{ crud.insertBusy ? '插入中…' : 'insert' }}
                      </button>
                    </div>
                    <div v-if="crud.insertErr" class="err-box mg-err-box">{{ crud.insertErr }}</div>
                    <div v-if="crud.insertOut" class="mg-res-line mono">{{ crud.insertOut }}</div>

                    <label class="field" style="margin-top:8px">update filter
                      <textarea id="mgUpdFilter" class="inp mono" v-model="crud.updFilter" rows="2" spellcheck="false"></textarea>
                    </label>
                    <label class="field" style="margin-top:6px">update set
                      <textarea id="mgUpdSet" class="inp mono" v-model="crud.updSet" rows="2" spellcheck="false"></textarea>
                    </label>
                    <div class="mg-check-row">
                      <label class="sw"><input id="mgUpsert" type="checkbox" v-model="crud.upsert">upsert</label>
                      <label class="sw"><input id="mgMulti" type="checkbox" v-model="crud.multi">multi</label>
                      <button class="btn run" type="button" :disabled="crud.updBusy" @click="doCrudUpdate">
                        <svg class="ic" aria-hidden="true"><use href="#i-edit"/></svg>{{ crud.updBusy ? '更新中…' : 'update' }}
                      </button>
                    </div>
                    <div v-if="crud.updErr" class="err-box mg-err-box">{{ crud.updErr }}</div>
                    <div v-if="crud.updOut" class="mg-res-line mono">{{ crud.updOut }}</div>
                  </div>
                </div>
                <div class="card">
                  <div class="card-h">
                    <svg class="ic" aria-hidden="true"><use href="#i-tr"/></svg>delete
                  </div>
                  <div class="card-b">
                    <label class="field">delete filter
                      <textarea id="mgDelFilter" class="inp mono" v-model="crud.delFilter" rows="3" spellcheck="false"></textarea>
                    </label>
                    <div class="mg-check-row">
                      <label class="sw"><input id="mgDelMulti" type="checkbox" v-model="crud.delMulti">multi</label>
                      <button class="btn ghost" type="button" :disabled="del.busy && del.source === 'crud'" @click="askDeleteCrud">
                        <svg class="ic" aria-hidden="true"><use href="#i-tr"/></svg>delete
                      </button>
                    </div>
                    <div v-if="crud.delErr" class="err-box mg-err-box">{{ crud.delErr }}</div>
                    <div v-if="crud.delOut" class="mg-res-line mono">{{ crud.delOut }}</div>
                    <div class="muted" style="font-size:12px;margin-top:10px">返回 matched / modified / upserted / deleted 与后端错误原文</div>
                  </div>
                </div>
              </div>
            </template>

            <!-- 索引 -->
            <template v-else-if="st.tab === 'idx'">
              <div class="card">
                <div class="card-h">
                  <svg class="ic" aria-hidden="true"><use href="#i-key"/></svg>索引管理
                  <span class="muted">GET /api/mongo/indexes · POST /api/mongo/index</span>
                </div>
                <div class="card-b">
                  <div v-if="idx.error" class="err-box mg-err-box" style="margin-top:0;margin-bottom:8px">{{ idx.error }}</div>
                  <div class="mg-idx-table-wrap">
                    <table class="mini mg-idx-table">
                      <thead><tr><th>名称</th><th>keys</th><th>unique</th><th></th></tr></thead>
                      <tbody>
                        <tr v-if="idx.loading"><td colspan="4" class="muted">正在读取索引…</td></tr>
                        <tr v-else-if="!st.coll"><td colspan="4" class="muted">请选择集合</td></tr>
                        <tr v-else-if="idx.error"><td colspan="4" class="muted">读取索引失败 · <button class="btn ghost mg-mini-btn" type="button" @click="loadIndexes">重试</button></td></tr>
                        <tr v-else-if="!idx.loaded || !idx.items.length"><td colspan="4" class="muted">该集合暂无索引</td></tr>
                        <template v-else>
                          <tr v-for="ix in idx.items" :key="ix.name">
                            <td class="mono">{{ ix.name }}</td>
                            <td class="mono">{{ fmtIndexKey(ix.key) }}</td>
                            <td>
                              <span v-if="ix.unique" class="badge y">unique</span>
                              <span v-else class="dim">—</span>
                            </td>
                            <td class="right">
                              <button v-if="ix.name !== '_id_'" class="btn ghost mg-mini-btn" type="button" :disabled="idx.busy" @click="askDeleteIndex(ix)">删除</button>
                            </td>
                          </tr>
                        </template>
                      </tbody>
                    </table>
                  </div>
                  <div v-if="idx.out" class="mg-res-line mono">{{ idx.out }}</div>
                  <div v-if="idx.actionErr" class="err-box mg-err-box">{{ idx.actionErr }}</div>
                  <div class="mg-idx-form">
                    <label class="field">keys JSON
                      <input id="mgIdx" class="inp mono" v-model="idxKeyText" style="width:220px" placeholder='{"created_at":-1}' spellcheck="false" autocomplete="off" @change="syncRowsFromKeyText">
                    </label>
                    <label class="field">索引名
                      <input id="mgIdxName" class="inp mono" v-model="idx.name" placeholder="留空自动生成" spellcheck="false" autocomplete="off">
                    </label>
                    <label class="sw"><input id="mgIdxUnique" type="checkbox" v-model="idx.unique">unique</label>
                    <button id="mgIdxAdd" class="btn run" type="button" :disabled="idx.busy" @click="createIndex">
                      <svg class="ic" aria-hidden="true"><use href="#i-plus"/></svg>{{ idx.busy ? '创建中…' : '创建索引' }}
                    </button>
                  </div>
                  <div v-if="idx.formErr" class="err-box mg-err-box">{{ idx.formErr }}</div>
                  <div class="mg-idx-rows">
                    <div v-for="(r, i) in idx.rows" :key="r.id" class="mg-idx-row">
                      <label class="field">字段
                        <input class="inp mono" v-model="r.field" placeholder="字段名，如 email" spellcheck="false" autocomplete="off">
                      </label>
                      <label class="field">方向
                        <select class="inp" v-model="r.dir">
                          <option v-for="d in DIR_OPTIONS" :key="String(d.v)" :value="d.v">{{ d.label }}</option>
                        </select>
                      </label>
                      <button class="btn ghost" type="button" @click="removeIdxRow(i)">移除</button>
                    </div>
                    <div class="mg-idx-row-tools">
                      <button class="btn ghost" type="button" @click="addIdxRow">
                        <svg class="ic" aria-hidden="true"><use href="#i-plus"/></svg>添加字段
                      </button>
                      <span class="muted" style="font-size:11.5px">方向：Asc / Desc / Text / Hashed</span>
                    </div>
                  </div>
                </div>
              </div>
            </template>

            <!-- count / distinct -->
            <template v-else-if="st.tab === 'cnt'">
              <div class="split2">
                <div class="card">
                  <div class="card-h">
                    <svg class="ic" aria-hidden="true"><use href="#i-proc"/></svg>count
                    <span class="muted">POST /api/mongo/count</span>
                  </div>
                  <div class="card-b">
                    <label class="field">filter
                      <textarea id="mgCountFilter" class="inp mono" v-model="cnt.filter" rows="3" spellcheck="false"></textarea>
                    </label>
                    <div class="preview-actions">
                      <button id="mgCount" class="btn run" type="button" :disabled="cnt.busy" @click="runCountTab">
                        <svg class="ic" aria-hidden="true"><use href="#i-play"/></svg>{{ cnt.busy ? '统计中…' : 'count' }}
                      </button>
                    </div>
                    <div v-if="cnt.err" class="err-box mg-err-box">{{ cnt.err }}</div>
                    <div v-if="cnt.out" id="mgCountOut" class="mono mg-res-line">{{ cnt.out }}</div>
                  </div>
                </div>
                <div class="card">
                  <div class="card-h">
                    <svg class="ic" aria-hidden="true"><use href="#i-proc"/></svg>distinct
                    <span class="muted">POST /api/mongo/distinct</span>
                  </div>
                  <div class="card-b">
                    <label class="field">field
                      <input id="mgDistField" class="inp mono" v-model="cnt.distinctField" spellcheck="false" autocomplete="off">
                    </label>
                    <label class="field" style="margin-top:6px">filter
                      <textarea id="mgDistFilter" class="inp mono" v-model="cnt.distinctFilter" rows="2" spellcheck="false"></textarea>
                    </label>
                    <div class="preview-actions">
                      <button id="mgDist" class="btn run" type="button" :disabled="cnt.distBusy" @click="runDistinct">
                        <svg class="ic" aria-hidden="true"><use href="#i-play"/></svg>{{ cnt.distBusy ? '查询中…' : 'distinct' }}
                      </button>
                    </div>
                    <div v-if="cnt.distErr" class="err-box mg-err-box">{{ cnt.distErr }}</div>
                    <div v-if="cnt.distOut" id="mgDistOut" class="mono mg-res-line">{{ cnt.distOut }}</div>
                  </div>
                </div>
              </div>
            </template>
          </div>
        </div>
      </template>
    </div>

    <!-- 编辑文档弹窗 -->
    <Teleport to="body">
      <div v-if="edit.open" id="mgEditModal" class="modal-backdrop" style="z-index:260" @click.self="closeEdit">
        <div class="modal" style="width:min(720px,96vw)" role="dialog" aria-modal="true" aria-label="编辑文档">
          <div class="modal-h">
            <span class="cf-ico"><svg class="ic" aria-hidden="true"><use href="#i-edit"/></svg></span>
            <span>编辑文档</span>
            <span class="spacer"></span>
            <button class="icon-btn" id="mgEditX" title="关闭" type="button" @click="closeEdit">
              <svg class="ic"><use href="#i-x"/></svg>
            </button>
          </div>
          <div class="modal-b">
            <div class="cf-target">{{ edit.target }}</div>
            <label class="field">文档 JSON（按 _id 过滤更新）
              <textarea id="mgEditText" class="inp mono mg-modal-ta" v-model="edit.text" rows="14" spellcheck="false"></textarea>
            </label>
            <div v-if="edit.err" class="err-box mg-err-box">{{ edit.err }}</div>
          </div>
          <div class="modal-f">
            <span class="muted" style="font-size:11.5px">POST /api/mongo/update</span>
            <span class="spacer"></span>
            <button class="btn ghost" id="mgEditCancel" type="button" :disabled="edit.busy" @click="closeEdit">取消</button>
            <button class="btn run" id="mgEditSave" type="button" :disabled="edit.busy" @click="saveEdit">
              <svg class="ic"><use href="#i-check"/></svg><span>{{ edit.busy ? '保存中…' : '保存修改' }}</span>
            </button>
          </div>
        </div>
      </div>
    </Teleport>

    <!-- 删除文档/索引二次确认 -->
    <Teleport to="body">
      <div v-if="del.open" id="confirmModal" class="modal-backdrop" style="z-index:260" @click.self="closeDel">
        <div class="modal" style="width:450px" role="alertdialog" aria-modal="true" :aria-label="del.target">
          <div class="modal-h">
            <span class="cf-ico danger"><svg class="ic" aria-hidden="true"><use href="#i-tr"/></svg></span>
            <span>{{ delTitle }}</span>
            <span class="spacer"></span>
            <button class="icon-btn" id="cfX" title="关闭" type="button" @click="closeDel">
              <svg class="ic"><use href="#i-x"/></svg>
            </button>
          </div>
          <div class="modal-b">
            <div v-if="del.target" class="cf-target">{{ del.target }}</div>
            <div class="cf-msg">{{ del.message }}</div>
            <div v-if="del.detail" class="cf-detail mono">{{ del.detail }}</div>
            <div v-if="del.err" class="err-box mg-err-box">{{ del.err }}</div>
            <label class="cf-ack">
              <input id="cfAck" v-model="del.ack" type="checkbox">
              <span>我已确认要对以上对象执行「{{ delAckText }}」，并了解其影响</span>
            </label>
          </div>
          <div class="modal-f">
            <button class="btn ghost" id="cfCancel" type="button" :disabled="del.busy" @click="closeDel">取消</button>
            <span class="spacer"></span>
            <button class="btn danger" id="cfOk" type="button" :disabled="!del.ack || del.busy" @click="confirmDelete">
              <svg class="ic"><use href="#i-check"/></svg><span>{{ del.busy ? '删除中…' : '确认删除' }}</span>
            </button>
          </div>
        </div>
      </div>
    </Teleport>
  </div>
</template>

<style>
/* MongoDB 工作台（仅作用于 .mg-* 类名，不改全局样式） */
.mg-headbar{display:flex;gap:8px;align-items:center;flex-wrap:wrap;padding:9px 12px}
.mg-title{font-size:12.5px}
.mg-db-label{font-size:11.5px}
.mg-inline{flex-direction:row;align-items:center;gap:6px;margin:0;white-space:nowrap}
.mg-inline .inp{height:28px;flex:0 1 auto;min-width:0}
.mg-inline select{min-width:150px;max-width:220px;flex:0 1 220px;width:auto}
.mg-headbar .mg-inline{min-width:0}
.mg-conn-summary{display:flex;align-items:center;gap:6px;flex-wrap:wrap;font-size:11.5px;line-height:1.5}
.mg-conn-summary .ic{width:13px;height:13px;color:var(--fg-dim)}
.mg-conn-host{font-size:10.5px;color:var(--fg-dim)}
.mg-layout{display:grid;grid-template-columns:minmax(210px,240px) minmax(0,1fr);gap:12px;align-items:start}
.mg-side{min-width:0}
.mg-side-b{display:flex;flex-direction:column;gap:8px;min-width:0}
.mg-search-wrap{position:relative;display:flex;align-items:center}
.mg-search-wrap .ic{position:absolute;left:8px;width:13px;height:13px;color:var(--fg-dim);pointer-events:none}
.mg-search-wrap .inp{width:100%;padding-left:27px;box-sizing:border-box}
.mg-coll-list{display:flex;flex-direction:column;gap:2px;max-height:340px;overflow:auto;border:1px solid var(--border-soft);border-radius:var(--r-sm);padding:3px;background:var(--bg)}
.mg-coll-item{display:flex;align-items:center;gap:6px;width:100%;min-width:0;padding:5px 7px;border:0;border-radius:4px;background:transparent;color:var(--fg-muted);font-size:12px;text-align:left;cursor:pointer}
.mg-coll-item:hover{background:var(--muted);color:var(--fg)}
.mg-coll-item.on{background:var(--accent-soft);color:var(--fg);font-weight:600}
.mg-coll-item .ic{width:13px;height:13px;flex:none;color:var(--fg-dim)}
.mg-coll-item.on .ic{color:var(--accent)}
.mg-coll-name{flex:1;min-width:0;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;font-family:var(--font-mono)}
.mg-coll-item .badge{padding:0 6px;font-size:10px;flex:none}
.mg-side-note{font-size:11.5px;line-height:1.55;word-break:break-word}
.mg-api-tag{display:block;font:10.5px var(--font-mono);color:var(--fg-dim);margin-top:2px}
.mg-empty-mini{font-size:12px;padding:6px 6px;color:var(--fg-muted)}
.mg-err-box{margin-top:8px;padding:8px 10px;border:1px solid color-mix(in srgb,var(--danger) 40%,transparent);background:color-mix(in srgb,var(--danger) 10%,transparent);color:var(--danger);border-radius:var(--r-sm);font:12px/1.55 var(--font-mono);white-space:pre-wrap;word-break:break-word}
.mg-err-inline{margin:0}
.mg-coll-list .mg-err-box{margin:0;border:0;background:transparent;padding:4px 6px}
.mg-main{min-width:0;display:flex;flex-direction:column;min-height:0}
.mg-tabs{flex-wrap:wrap;margin-bottom:10px}
.mg-query-grid{display:flex;flex-wrap:wrap;gap:8px;align-items:flex-end}
.mg-query-grid .field{flex:1 1 120px;min-width:100px}
.mg-query-grid .mg-filter-field{flex:2 1 280px;min-width:220px}
.mg-query-grid .inp{width:100%;box-sizing:border-box}
.mg-pane textarea.inp{height:auto;width:100%;padding:6px 8px;resize:vertical;font:12px/1.55 var(--font-mono);line-height:1.5;box-sizing:border-box}
.mg-query-actions{border-top:0;padding:8px 0 0}
.mg-grid-scroll{overflow:auto;max-height:360px;border:1px solid var(--border-soft);border-radius:var(--r-sm)}
table.mg-grid td,table.mg-grid th{white-space:nowrap}
.mg-row-acts{white-space:nowrap!important;text-align:right}
.mg-mini-btn{height:22px;padding:0 6px;font-size:11px}
.mg-mini-btn:disabled{opacity:.45;cursor:not-allowed}
.mg-danger{color:var(--danger)!important}
.mg-result-bar{display:flex;align-items:center;gap:6px;flex-wrap:wrap;margin-bottom:6px;font-size:11.5px;color:var(--fg-muted)}
.mg-pager{display:flex;align-items:center;gap:6px;flex-wrap:wrap}
.mg-pager .btn{height:24px;padding:0 8px;font-size:11.5px}
.mg-json-card{margin-top:10px}
.mg-json-head{display:flex;align-items:center;gap:6px;flex-wrap:wrap;margin-bottom:6px;font-size:11.5px;color:var(--fg-muted)}
.mg-json{margin:0;padding:10px 12px;background:var(--muted-2);border:1px solid var(--border-soft);border-radius:var(--r-md);font:12px/1.55 var(--font-mono);white-space:pre-wrap;word-break:break-word;overflow:auto;max-height:320px;max-width:100%;box-sizing:border-box;color:var(--op)}
.mg-json .j-key{color:var(--kw)}
.mg-json .j-str{color:var(--str)}
.mg-json .j-num{color:var(--num)}
.mg-json .j-lit{color:var(--fn)}
.mg-res-line{font-size:12px;color:var(--fg);margin-top:8px;white-space:pre-wrap;word-break:break-word}
.mg-agg-opts{display:flex;gap:12px;align-items:center;flex-wrap:wrap;margin-top:8px}
.mg-check-row{display:flex;gap:12px;align-items:center;flex-wrap:wrap}
.mg-idx-table-wrap{overflow-x:auto}
.mg-idx-table{width:100%;border-collapse:collapse;font-size:12px}
.mg-idx-form{display:flex;gap:8px;flex-wrap:wrap;align-items:flex-end;margin-top:10px}
.mg-idx-form .field{min-width:140px;flex:0 1 auto}
.mg-idx-form .field .inp{width:100%;box-sizing:border-box}
.mg-idx-rows{display:flex;flex-direction:column;gap:6px;margin-top:10px}
.mg-idx-row{display:flex;gap:6px;align-items:flex-end;flex-wrap:wrap}
.mg-idx-row .field{flex:1 1 140px;min-width:120px}
.mg-idx-row .field .inp{width:100%;box-sizing:border-box}
.mg-idx-row-tools{display:flex;gap:8px;align-items:center;flex-wrap:wrap}
.mg-modal-ta{width:100%;height:auto;min-height:300px;padding:8px 10px;resize:vertical;font:12px/1.55 var(--font-mono);white-space:pre;line-height:1.55;box-sizing:border-box}

@media (max-width: 1000px){
  .mg-layout{grid-template-columns:1fr}
  .mg-coll-list{max-height:200px}
}
@media (max-width: 820px){
  .mg-layout{gap:8px}
  .mg-headbar{gap:6px}
  .mg-inline{flex:1 1 140px;min-width:0;white-space:nowrap}
  .mg-inline select{min-width:0;max-width:none;width:auto;flex:1 1 80px}
  .mg-inline .inp{width:auto;min-width:0;max-width:none;flex:1 1 80px;box-sizing:border-box}
  .mg-query-grid .field,
  .mg-query-grid .mg-filter-field{flex:1 1 100%;min-width:0;width:100%}
  .mg-query-grid textarea.inp{min-height:70px}
  .split2{grid-template-columns:1fr}
  .mg-coll-list{max-height:180px}
  .mg-grid-scroll{max-height:300px}
  .mg-json{font-size:11.5px;max-height:260px}
  .mg-row-acts .btn{height:28px;padding:0 8px}
  .mg-idx-form .field{flex:1 1 100%;min-width:0}
  .mg-idx-row .field{flex:1 1 100%;min-width:0}
  .mg-pager{width:100%}
  .mg-modal-ta{min-height:220px;font-size:12px}
  .mg-tabs{gap:6px}
  .mg-tabs button{height:32px}
}
</style>
