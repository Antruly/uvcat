<script setup>
import { ref, reactive, computed, watch, nextTick, onMounted, onBeforeUnmount } from 'vue'
import { S, toast } from '../../../store'
import {
  hostOf, portOf, clientLineFor, fmtSize,
  mdExtractParen, mdSplitArgs, mdParseArg, parseFindChain
} from './mongosh/mongoshHelpers'
import {
  mongoRawQuery, openMongoSession, disconnectSession, copyText, MongoServerError
} from './mongosh/mongoshApi'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

let alive = true
let mounted = false

const QUICK_CMDS = [
  'show dbs', 'show collections', 'db.users.find().limit(2)',
  'db.users.countDocuments()', 'db.stats()', 'db.version()', 'help', 'clear'
]
const FALLBACK_TEXT = '输入 help 查看支持的命令（find / findOne / countDocuments / count / estimatedDocumentCount / insertOne / insertMany / updateOne / updateMany / deleteOne / deleteMany / aggregate / drop / getIndexes / createCollection / show dbs / show collections / use <db> / db.version() / db.stats()）'

const st = ref(null)
const inputVal = ref('')
const bodyEl = ref(null)
const inpEl = ref(null)

const conn = computed(() => props.conn || null)
const isMongo = computed(() => !!(conn.value && conn.value.db === 'mongo'))
const host = computed(() => hostOf(conn.value))
const port = computed(() => portOf(conn.value))
const prompt = computed(() => (st.value ? st.value.db + '>' : '>'))
const clientLine = computed(() => clientLineFor(conn.value, st.value ? st.value.db : ''))
const connLine = computed(() => {
  const c = conn.value
  if (!c) return ''
  return c.name + ' · ' + host.value + ':' + port.value + ' · ' + (st.value ? st.value.db : '')
})
const placeholder = computed(() => {
  const s = st.value
  if (!s) return '输入 mongosh 命令，回车执行；help 查看命令'
  if (s.busy) return '执行中…'
  return s.connected ? '输入 mongosh 命令，回车执行；help 查看命令' : '连接已断开，点击「重新连接」或输入 reconnect'
})

/* ---------- 日志 ---------- */
function logLine(s, l) {
  if (!s) return
  s.log.push(l)
  if (s.log.length > 600) s.log.splice(0, s.log.length - 600)
}
function outLine(s, text) {
  logLine(s, { t: String(text == null ? '' : text) })
}
function scrollEnd() {
  nextTick(() => {
    const el = bodyEl.value
    if (el) el.scrollTop = el.scrollHeight
  })
}
function focusInput() {
  try { if (inpEl.value) inpEl.value.focus() } catch (e) {}
}

/* ---------- 独立后端会话（发布在 window.__uvNoSqlSessions["mongosh:"+conn.id]） ---------- */
function initSession() {
  const c = conn.value
  if (!c || c.db !== 'mongo') { st.value = null; return }
  const pending = window.__uvMongoCmdPendingDb || null
  window.__uvMongoCmdPendingDb = null
  let treeDb = ''
  try {
    if (!pending && S && S.treeCurDb && S.treeCurDb.connId === c.id && S.treeCurDb.name) treeDb = String(S.treeCurDb.name)
  } catch (e) {}
  const store = window.__uvNoSqlSessions || (window.__uvNoSqlSessions = {})
  const skey = 'mongosh:' + c.id
  let s = store[skey]
  if (!s) {
    const initDb = pending || treeDb || c.dbname || (c.children && c.children[0] && c.children[0].name) || 'uvcat'
    s = reactive({
      db: initDb, hist: [], hi: -1, log: [], connected: true,
      cid: null, adminCid: null, busy: false, _opening: null
    })
    store[skey] = s
    logLine(s, { t: '$ ' + clientLineFor(c, s.db) })
    logLine(s, { t: 'MongoDB 命令窗口已绑定当前连接 · ' + c.name + ' · ' + hostOf(c) + ':' + portOf(c) + ' · database ' + s.db + '（真实 /api/query 会话）' })
    logLine(s, { t: '' })
  } else if ((pending || treeDb) && s.db !== (pending || treeDb)) {
    closeSession(s)
    s.db = pending || treeDb
    s.connected = true
    logLine(s, { t: 'database ' + s.db })
  }
  st.value = s
}

function closeSession(s) {
  if (!s) return
  if (s.cid) { disconnectSession(s.cid); s.cid = null }
  if (s.adminCid) { disconnectSession(s.adminCid); s.adminCid = null }
  s._opening = null
}

function ensureCid(s) {
  s = s || st.value
  if (!s) return Promise.reject(new Error('未选择 MongoDB 连接'))
  if (s.cid) return Promise.resolve(s.cid)
  if (!s._opening) {
    const c = conn.value
    s._opening = openMongoSession(c, s.db).then(cid => {
      s._opening = null
      s.cid = cid
      s.connected = true
      logLine(s, { t: 'Connected · connection_id ' + cid + ' · ' + c.name + ' · ' + hostOf(c) + ':' + portOf(c) + ' · database ' + s.db + '（真实 MongoDB 会话，命令经 /api/query 执行）' })
      return cid
    }, e => {
      s._opening = null
      s.connected = false
      logLine(s, { t: 'Connection failed: ' + (e && e.message || e) })
      throw e
    })
  }
  return s._opening
}

/* ---------- 二次确认（与参考页 window.uvConfirm 相同结构；存在全局实现时优先使用） ---------- */
const confirmState = reactive({
  open: false, title: '', action: '', target: '', message: '',
  detail: '', okText: '', danger: true, ack: false, resolve: null
})
function uvConfirm(opts = {}) {
  if (typeof window.uvConfirm === 'function') return Promise.resolve(window.uvConfirm(opts))
  return new Promise(resolve => {
    if (confirmState.open) {
      const old = confirmState.resolve
      confirmState.resolve = null
      confirmState.open = false
      if (old) old(false)
    }
    confirmState.open = true
    confirmState.title = opts.title || ('确认' + (opts.action || '执行') + '？')
    confirmState.action = opts.action || ''
    confirmState.target = opts.target || ''
    confirmState.message = opts.message || '该操作属于敏感数据库操作，执行后可能无法撤销，请确认后继续。'
    confirmState.detail = opts.detail || ''
    confirmState.okText = opts.okText || '确认执行'
    confirmState.danger = opts.danger !== false
    confirmState.ack = false
    confirmState.resolve = resolve
    nextTick(() => {
      try {
        const ack = document.getElementById('cfAck')
        if (ack) ack.focus()
      } catch (e) {}
    })
  })
}
function closeConfirm(yes) {
  const res = confirmState.resolve
  confirmState.resolve = null
  confirmState.open = false
  if (res) res(!!yes)
}
function onWinKey(e) {
  if (e.key === 'Escape' && confirmState.open) {
    e.preventDefault()
    closeConfirm(false)
  }
}

/* ---------- 命令执行 ---------- */
function emitError(s, e) {
  const msg = (e && e.message) ? e.message : String(e || '')
  if (e && (e.server || e instanceof MongoServerError)) outLine(s, 'MongoServerError: ' + msg)
  else outLine(s, 'Error: ' + msg)
}

function cursorBatch(doc) {
  if (doc && doc.cursor && Array.isArray(doc.cursor.firstBatch)) return doc.cursor.firstBatch
  return []
}

function collectionNames(doc) {
  return cursorBatch(doc).map(c => (typeof c === 'string' ? c : (c && c.name))).filter(Boolean)
}

async function exec(raw, s) {
  const cmd = raw.trim()
  logLine(s, { p: true, pr: s.db + '>', t: cmd })
  if (!cmd) return
  const c = cmd.replace(/;\s*$/, '').trim()

  if (/^(quit|exit)$/i.test(c)) {
    s.connected = false
    closeSession(s)
    outLine(s, '连接已断开（独立后端会话已释放，输入 reconnect 重新连接）')
    return
  }
  if (/^help$/i.test(c)) {
    const c0 = conn.value || {}
    outLine(s, 'MongoDB 命令窗口（' + c0.name + ' · ' + hostOf(c0) + ':' + portOf(c0) + ' · database ' + s.db + '）可用命令：')
    outLine(s, '  show dbs / show collections / use <db> / db / db.getName()')
    outLine(s, '  db.version() / db.stats() / db.createCollection(name)')
    outLine(s, '  db.<coll>.find(filter[, projection])[.sort(obj)][.skip(n)][.limit(n)]')
    outLine(s, '  db.<coll>.findOne(filter[, projection]) / countDocuments(filter) / count(filter) / estimatedDocumentCount()')
    outLine(s, '  db.<coll>.insertOne(doc) / insertMany([docs])')
    outLine(s, '  db.<coll>.updateOne(filter, update) / updateMany(filter, update)')
    outLine(s, '  db.<coll>.deleteOne(filter) / deleteMany(filter) / aggregate(pipeline) / drop() / getIndexes()')
    outLine(s, '  支持 JSON 与基本 Mongo shell 对象写法（如 {name: \'张三\', age: {$gt: 18}}）；clear / exit / quit')
    outLine(s, '  所有命令通过 /api/query 真实后端执行，不支持的命令会明确报错。')
    return
  }
  if (/^reconnect$/i.test(c)) {
    closeSession(s)
    s.connected = true
    logLine(s, { t: '' })
    logLine(s, { t: '$ ' + clientLineFor(conn.value, s.db) })
    try {
      await ensureCid(s)
      outLine(s, '已重新连接 ' + hostOf(conn.value) + ':' + portOf(conn.value) + ' · database ' + s.db)
    } catch (e) {}
    return
  }
  if (!s.connected) {
    outLine(s, 'Connection closed（输入 reconnect 重新连接）')
    return
  }

  if (/^show\s+dbs$/i.test(c)) {
    try {
      const cid = await ensureCid(s)
      const { doc } = await mongoRawQuery(cid, 'admin', { listDatabases: 1 })
      const dbs = Array.isArray(doc.databases) ? doc.databases : null
      if (!dbs) { outLine(s, JSON.stringify(doc)); return }
      outLine(s, "{ names: [ " + dbs.map(d => "'" + d.name + "'").join(', ') + ' ], }')
      dbs.forEach(d => {
        const sz = (typeof d.sizeOnDisk === 'number') ? d.sizeOnDisk : 0
        outLine(s, String(d.name) + ' ' + fmtSize(sz) + (d.empty ? ' (empty)' : ''))
      })
    } catch (e) {
      outLine(s, 'MongoServerError: ' + ((e && e.message) || e))
    }
    return
  }

  if (c === 'db' || /^db\.getName\(\)$/.test(c)) {
    outLine(s, s.db)
    return
  }

  if (/^show\s+(collections|tables)$/i.test(c) || /^db\.getCollectionNames\(\)$/.test(c)) {
    try {
      const cid = await ensureCid(s)
      const { doc } = await mongoRawQuery(cid, s.db, { listCollections: 1, nameOnly: true })
      const allNames = collectionNames(doc)
      if (!allNames.length) { outLine(s, '(empty)'); return }
      outLine(s, allNames.slice(0, 200).join('\n') + (allNames.length > 200 ? '\n… 仅显示前 200 个集合（共 ' + allNames.length + ' 个）' : ''))
    } catch (e) {
      emitError(s, e)
    }
    return
  }

  if (/^db\.version\(\)$/.test(c)) {
    try {
      const cid = await ensureCid(s)
      const { doc } = await mongoRawQuery(cid, s.db, { buildInfo: 1 })
      outLine(s, doc && doc.version ? String(doc.version) : JSON.stringify(doc))
    } catch (e) {
      outLine(s, 'MongoServerError: ' + ((e && e.message) || e))
    }
    return
  }

  if (/^db\.stats\(\)$/.test(c)) {
    try {
      const cid = await ensureCid(s)
      const { doc } = await mongoRawQuery(cid, s.db, { dbStats: 1 })
      outLine(s, JSON.stringify(doc))
    } catch (e) {
      outLine(s, 'MongoServerError: ' + ((e && e.message) || e))
    }
    return
  }

  const um = c.match(/^use\s+([A-Za-z0-9_\-$.]+)$/i)
  if (um) {
    const nd = um[1]
    try {
      s.db = nd
      outLine(s, 'switched to db ' + nd)
    } catch (e) {
      outLine(s, 'Error: 切换数据库失败：' + ((e && e.message) || e))
    }
    return
  }

  const cm2 = c.match(/^db\.createCollection\(/)
  if (cm2) {
    try {
      const cid = await ensureCid(s)
      const ex = mdExtractParen(c, cm2[0].length - 1)
      const args = mdSplitArgs(ex.inner)
      const name = (args[0] || '').trim().replace(/^(['"])([\s\S]*)\1$/, '$2')
      if (!name) { outLine(s, 'MongoInvalidArgumentError: createCollection 需要集合名'); return }
      const listed = await mongoRawQuery(cid, s.db, { listCollections: 1, nameOnly: true })
      if (collectionNames(listed.doc).includes(name)) {
        outLine(s, 'MongoServerError: 集合已存在: ' + name)
        return
      }
      const { doc } = await mongoRawQuery(cid, s.db, { create: name })
      outLine(s, JSON.stringify(doc))
    } catch (e) {
      emitError(s, e)
    }
    return
  }

  const dm2 = c.match(/^db\.([A-Za-z0-9_]+)\.([A-Za-z0-9_]+)\(/)
  if (dm2) {
    const coll = dm2[1]
    const method = dm2[2]
    try {
      const cid = await ensureCid(s)
      const ex2 = mdExtractParen(c, dm2[0].length - 1)
      const rest = c.slice(ex2.end).trim()
      const args2 = mdSplitArgs(ex2.inner)

      if (method === 'find') {
        const filter = args2[0] ? mdParseArg(args2[0], {}) : {}
        const chain = parseFindChain(rest, { limit: 20, skip: 0 })
        const limit = chain.limit != null ? chain.limit : 20
        const skip = chain.skip != null ? chain.skip : 0
        const q = { find: coll, filter, limit: limit + 1, singleBatch: true, batchSize: limit + 1 }
        if (args2[1]) q.projection = mdParseArg(args2[1], {})
        if (chain.sort && typeof chain.sort === 'object' && Object.keys(chain.sort).length) q.sort = chain.sort
        if (skip > 0) q.skip = skip
        const { doc } = await mongoRawQuery(cid, s.db, q)
        const batch = cursorBatch(doc)
        const truncated = batch.length > limit
        const docs = truncated ? batch.slice(0, limit) : batch
        if (!docs.length) {
          outLine(s, '[]')
          outLine(s, '（0 条 · database ' + s.db + ' · collection ' + coll + '）')
          return
        }
        const shownDocs = docs.slice(0, 100)
        outLine(s, '[\n' + shownDocs.map(d => '  ' + JSON.stringify(d) + ',').join('\n') + '\n]')
        outLine(s, '（返回 ' + docs.length + ' 条' + (docs.length > shownDocs.length ? ' · 仅显示前 100 条' : '') + (truncated ? ' · 已截断' : '') + ' · database ' + s.db + ' · collection ' + coll + '）')
        return
      }

      if (method === 'findOne') {
        const filter = args2[0] ? mdParseArg(args2[0], {}) : {}
        const q = { find: coll, filter, limit: 1, singleBatch: true, batchSize: 1 }
        if (args2[1]) q.projection = mdParseArg(args2[1], {})
        const { doc } = await mongoRawQuery(cid, s.db, q)
        const batch = cursorBatch(doc)
        outLine(s, batch.length ? JSON.stringify(batch[0]) : 'null')
        return
      }

      if (method === 'countDocuments' || method === 'count' || method === 'estimatedDocumentCount') {
        let cf = {}
        if (method !== 'estimatedDocumentCount' && args2[0]) cf = mdParseArg(args2[0], {})
        const q = { count: coll }
        if (method !== 'estimatedDocumentCount' && cf && typeof cf === 'object' && Object.keys(cf).length) q.query = cf
        const { doc } = await mongoRawQuery(cid, s.db, q)
        const n = doc.n != null ? doc.n : (doc.count != null ? doc.count : 0)
        outLine(s, String(n))
        return
      }

      if (method === 'insertOne' || method === 'insertMany') {
        const val = mdParseArg(args2[0], null)
        if (method === 'insertOne' && (!val || typeof val !== 'object' || Array.isArray(val))) {
          outLine(s, 'MongoInvalidArgumentError: insertOne 需要一个文档对象')
          return
        }
        if (method === 'insertMany' && !Array.isArray(val)) {
          outLine(s, 'MongoInvalidArgumentError: insertMany 需要一个文档数组')
          return
        }
        const docs = method === 'insertOne' ? [val] : val
        const { doc } = await mongoRawQuery(cid, s.db, { insert: coll, documents: docs, ordered: true })
        outLine(s, "{ acknowledged: true, inserted: " + (doc.n != null ? doc.n : 0) + ", collection: '" + coll + "' }")
        return
      }

      if (method === 'updateOne' || method === 'updateMany') {
        const uf = mdParseArg(args2[0], {}) || {}
        const upd = mdParseArg(args2[1], null)
        if (!upd || typeof upd !== 'object' || Array.isArray(upd) || !Object.keys(upd).length) {
          outLine(s, 'MongoInvalidArgumentError: update 必须是非空对象')
          return
        }
        const one = { q: uf, u: upd, multi: method === 'updateMany', upsert: false }
        if (args2[2]) {
          const opts = mdParseArg(args2[2], {}) || {}
          if (opts.upsert) one.upsert = true
        }
        const { doc } = await mongoRawQuery(cid, s.db, { update: coll, updates: [one], ordered: true })
        const matched = doc.n != null ? doc.n : 0
        const modified = doc.nModified != null ? doc.nModified : 0
        let upserted = 0
        if (Array.isArray(doc.upserted)) upserted = doc.upserted.length
        else if (doc.upserted != null || doc.upsertedId != null) upserted = 1
        outLine(s, '{ acknowledged: true, matched: ' + matched + ', modified: ' + modified + ', upserted: ' + upserted + ' }')
        return
      }

      if (method === 'deleteOne' || method === 'deleteMany') {
        const df = mdParseArg(args2[0], {}) || {}
        const { doc } = await mongoRawQuery(cid, s.db, {
          delete: coll,
          deletes: [{ q: df, limit: method === 'deleteMany' ? 0 : 1 }],
          ordered: true
        })
        outLine(s, '{ acknowledged: true, deleted: ' + (doc.n != null ? doc.n : 0) + ' }')
        return
      }

      if (method === 'aggregate') {
        const pipe = mdParseArg(args2[0], [])
        if (!Array.isArray(pipe)) {
          outLine(s, 'MongoInvalidArgumentError: aggregate 需要 pipeline 数组')
          return
        }
        const { doc, elapsed_ms } = await mongoRawQuery(cid, s.db, { aggregate: coll, pipeline: pipe, cursor: { batchSize: 10001 } })
        let docs = cursorBatch(doc)
        const truncated = docs.length > 10000
        if (truncated) docs = docs.slice(0, 10000)
        const shownAgg = docs.slice(0, 100)
        outLine(s, '[\n' + shownAgg.map(d => '  ' + JSON.stringify(d) + ',').join('\n') + '\n]')
        outLine(s, '（返回 ' + docs.length + ' 条' + (docs.length > shownAgg.length ? ' · 仅显示前 100 条' : '') + (truncated ? ' · 已截断' : '') + ' · /api/query ' + (elapsed_ms != null ? elapsed_ms : 0) + ' ms）')
        return
      }

      if (method === 'drop') {
        const yes = await uvConfirm({
          title: '确认删除集合？',
          action: '删除集合',
          target: s.db + '.' + coll,
          message: '将删除集合 ' + s.db + '.' + coll + ' 及其全部文档与索引，操作不可恢复。',
          detail: 'db.' + coll + '.drop()',
          okText: '确认删除',
          danger: true
        })
        if (!yes) { outLine(s, '已取消删除集合 ' + coll); return }
        const listed = await mongoRawQuery(cid, s.db, { listCollections: 1, nameOnly: true })
        if (!collectionNames(listed.doc).includes(coll)) {
          outLine(s, 'MongoServerError: 集合不存在: ' + coll)
          return
        }
        const { doc } = await mongoRawQuery(cid, s.db, { drop: coll })
        if (doc && doc.ok !== undefined && doc.ok !== 1 && doc.ok !== true) {
          outLine(s, 'MongoServerError: ' + (doc.errmsg || JSON.stringify(doc)))
          return
        }
        outLine(s, "{ ok: 1, dropped: '" + coll + "' }")
        return
      }

      if (method === 'getIndexes') {
        const { doc } = await mongoRawQuery(cid, s.db, { listIndexes: coll, cursor: {} })
        outLine(s, JSON.stringify(cursorBatch(doc)))
        return
      }

      outLine(s, 'MongoServerError: 命令未接入当前命令窗口：db.' + coll + '.' + method + '()。' + FALLBACK_TEXT)
    } catch (e) {
      emitError(s, e)
    }
    return
  }

  outLine(s, 'MongoServerError: 无法解析命令：' + c.slice(0, 120) + '。' + FALLBACK_TEXT)
}

/* ---------- 输入与按钮 ---------- */
function submit() {
  const s = st.value
  if (!s) return
  const v = inputVal.value
  if (s.busy) { toast('上一条命令仍在执行，请稍候', 'i-x'); return }
  if (v.trim().toLowerCase() === 'clear') {
    s.log = []
    inputVal.value = ''
    scrollEnd()
    return
  }
  if (!v.trim()) { inputVal.value = ''; return }
  s.hist.push(v.trim())
  s.hi = s.hist.length
  inputVal.value = ''
  s.busy = true
  scrollEnd()
  Promise.resolve().then(() => exec(v, s)).catch(e => {
    outLine(s, 'Error: ' + ((e && e.message) || e))
  }).then(() => {
    if (!st.value) return
    s.busy = false
    if (!alive) return
    scrollEnd()
    focusInput()
  })
}

function onKeydown(e) {
  const s = st.value
  if (!s) return
  if (e.key === 'Enter') {
    e.preventDefault()
    submit()
  } else if (e.key === 'ArrowUp') {
    e.preventDefault()
    if (!s.hist.length) return
    s.hi = Math.max(0, (s.hi == null ? s.hist.length : s.hi) - 1)
    inputVal.value = s.hist[s.hi] || ''
  } else if (e.key === 'ArrowDown') {
    e.preventDefault()
    if (!s.hist.length) return
    s.hi = Math.min(s.hist.length, (s.hi == null ? s.hist.length : s.hi) + 1)
    inputVal.value = s.hist[s.hi] || ''
  }
}

async function onCopy() {
  const text = bodyEl.value ? bodyEl.value.innerText : ''
  const ok = await copyText(text)
  if (!ok) toast('复制失败，请手动选择输出内容复制', 'i-x')
}
function onClear() {
  const s = st.value
  if (!s) return
  s.log = []
  scrollEnd()
  focusInput()
}
function onReset() {
  const s = st.value
  if (!s) return
  closeSession(s)
  s.connected = true
  s.busy = false
  s.log = []
  s.hist = []
  s.hi = -1
  logLine(s, { t: '$ ' + clientLineFor(conn.value, s.db) })
  logLine(s, { t: '已重置 ' + ((conn.value && conn.value.name) || '') + ' 的 MongoDB 命令窗口会话（旧后端会话已断开）' })
  logLine(s, { t: '' })
  toast('已重置 MongoDB 命令窗口会话')
  scrollEnd()
  focusInput()
  ensureCid(s).then(() => scrollEnd()).catch(() => scrollEnd())
}
function onReconnect() {
  const s = st.value
  if (!s) return
  if (s.cid && s.connected) {
    logLine(s, { t: '' })
    logLine(s, { t: 'Connection is already open（run quit then reconnect）' })
    scrollEnd()
    focusInput()
    return
  }
  closeSession(s)
  s.connected = true
  logLine(s, { t: '' })
  logLine(s, { t: '$ ' + clientLineFor(conn.value, s.db) })
  ensureCid(s).then(() => scrollEnd()).catch(() => scrollEnd())
}
function onChip(cmd) {
  if (cmd === 'clear') {
    const s = st.value
    if (s) { s.log = []; scrollEnd() }
    return
  }
  inputVal.value = cmd
  focusInput()
}

/* ---------- 生命周期 ---------- */
initSession()

watch(() => (conn.value && conn.value.id) || '', () => {
  inputVal.value = ''
  initSession()
  scrollEnd()
  const s = st.value
  if (mounted && s && s.connected && !s.cid) ensureCid(s).then(() => scrollEnd()).catch(() => scrollEnd())
})
watch(() => (st.value && st.value.log ? st.value.log.length : 0), () => scrollEnd())

onMounted(() => {
  mounted = true
  window.addEventListener('keydown', onWinKey, true)
  scrollEnd()
  setTimeout(() => focusInput(), 30)
  const s = st.value
  if (s && s.connected && !s.cid) ensureCid(s).then(() => scrollEnd()).catch(() => scrollEnd())
})
onBeforeUnmount(() => {
  alive = false
  window.removeEventListener('keydown', onWinKey, true)
  if (confirmState.open) closeConfirm(false)
})
</script>

<template>
  <div class="pane active" role="tabpanel" :data-tab="tab && tab.id">
    <div class="pane-body">
      <div v-if="!isMongo" class="card">
        <div class="card-h">
          <svg class="ic" aria-hidden="true"><use href="#i-db"/></svg>MongoDB 命令窗口<span class="spacer"></span><span class="badge r">未选择 MongoDB 连接</span>
        </div>
        <div class="card-b">
          <div class="empty" style="padding:28px 12px">
            <svg class="ic" aria-hidden="true"><use href="#i-db"/></svg>
            <b>当前连接不是 MongoDB</b>
            <span>请在对象树中点击一个 MongoDB 连接后再打开「MongoDB 命令窗口」。</span>
          </div>
        </div>
      </div>

      <div v-else-if="st" id="mcWrap">
        <div class="card sc-card">
          <div class="card-h">
            <svg class="ic" aria-hidden="true"><use href="#i-db"/></svg>
            <span class="bk-ttl">MongoDB 命令窗口</span>
            <span class="badge" :class="st.connected ? 'g' : 'r'" id="mcStatus">{{ st.connected ? '已连接' : '已断开' }}</span>
            <span class="muted" id="mcConn">{{ connLine }}</span>
            <span class="spacer"></span>
            <span class="badge g">query.execute</span>
            <button class="btn ghost" id="mcReconn" type="button" @click="onReconnect">
              <svg class="ic" aria-hidden="true"><use href="#i-refresh"/></svg>重新连接
            </button>
            <button class="btn ghost" id="mcCopy" type="button" @click="onCopy">
              <svg class="ic" aria-hidden="true"><use href="#i-copy"/></svg>复制输出
            </button>
            <button class="btn ghost" id="mcClear" type="button" @click="onClear">
              <svg class="ic" aria-hidden="true"><use href="#i-tr"/></svg>清屏
            </button>
            <button class="btn ghost" id="mcReset" type="button" @click="onReset">
              <svg class="ic" aria-hidden="true"><use href="#i-refresh"/></svg>重置会话
            </button>
          </div>
          <div class="sc-connbar">
            <span class="mono" id="mcCmdLine">$ {{ clientLine }}</span>
            <span class="spacer"></span>
            <span class="muted">mongosh 连接窗口 · 当前库 <b id="mcDb" class="mono">{{ st.db }}</b></span>
          </div>
          <div id="mcBody" ref="bodyEl" class="sc-body">
            <div v-for="(l, i) in st.log" :key="i" class="sc-line" :class="{ 'sc-out': !l.p }">
              <template v-if="l.p"><span class="sc-ps1">{{ l.pr }}</span>{{ ' ' }}<span class="sc-cmd">{{ l.t }}</span></template>
              <template v-else>{{ l.t }}</template>
            </div>
          </div>
          <div class="sc-inputrow">
            <span class="sc-ps1" id="mcPs1">{{ prompt }}</span>
            <input
              id="mcInp"
              ref="inpEl"
              v-model="inputVal"
              class="sc-inp"
              autocomplete="off"
              spellcheck="false"
              :disabled="st.busy"
              :placeholder="placeholder"
              @keydown="onKeydown"
            >
          </div>
          <div class="sc-quick">
            <button
              v-for="cmd in QUICK_CMDS"
              :key="cmd"
              type="button"
              class="sc-chip"
              :data-cmd="cmd"
              @click="onChip(cmd)"
            >{{ cmd }}</button>
          </div>
        </div>
        <div class="muted" style="font-size:11.5px;margin-top:8px">
          MongoDB 命令窗口属于数据库功能（query.execute 权限）：<b>直接绑定当前 MongoDB 连接（独立后端会话）</b>，命令通过 <span class="mono">/api/query</span> 真实执行（find / count / insert / update / delete / aggregate / collection / indexes）；不支持的命令会明确报错，不伪造结果。
        </div>
      </div>
    </div>

    <Teleport to="body">
      <div v-if="confirmState.open" id="confirmModal" class="modal-backdrop" style="z-index:260" @click.self="closeConfirm(false)">
        <div class="modal" style="width:450px" role="alertdialog" aria-modal="true" :aria-label="confirmState.title">
          <div class="modal-h">
            <span class="cf-ico" :class="confirmState.danger ? 'danger' : 'warn'">
              <svg class="ic" aria-hidden="true"><use :href="confirmState.danger ? '#i-tr' : '#i-plan'"/></svg>
            </span>
            <span>{{ confirmState.title }}</span>
            <span class="spacer"></span>
            <button class="icon-btn" id="cfX" title="关闭" type="button" @click="closeConfirm(false)">
              <svg class="ic"><use href="#i-x"/></svg>
            </button>
          </div>
          <div class="modal-b">
            <div v-if="confirmState.target" class="cf-target">{{ confirmState.target }}</div>
            <div class="cf-msg">{{ confirmState.message }}</div>
            <div v-if="confirmState.detail" class="cf-detail mono">{{ confirmState.detail }}</div>
            <label class="cf-ack">
              <input id="cfAck" v-model="confirmState.ack" type="checkbox">
              <span>我已确认要对以上对象执行「{{ confirmState.action || '该操作' }}」，并了解其影响</span>
            </label>
          </div>
          <div class="modal-f">
            <button class="btn ghost" id="cfCancel" type="button" @click="closeConfirm(false)">取消</button>
            <span class="spacer"></span>
            <button class="btn danger" id="cfOk" type="button" :disabled="!confirmState.ack" @click="closeConfirm(true)">
              <svg class="ic"><use href="#i-check"/></svg><span>{{ confirmState.okText }}</span>
            </button>
          </div>
        </div>
      </div>
    </Teleport>
  </div>
</template>
