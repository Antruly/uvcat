/**
 * 通用「MongoDB 工作台」模块的真实后端封装与纯函数（按 src/server.cpp 契约，无 mock）。
 *
 * 后端接口：
 *   POST /api/connections/open   { name, password?, database? } -> { ok, connection_id }
 *   POST /api/disconnect         { connection_id }
 *   GET  /api/mongo/collections?connection_id=&database=
 *   POST /api/mongo/find         { connection_id, collection, filter?, projection?,
 *                                  sort?, skip?, limit? }
 *   POST /api/mongo/count        { connection_id, collection, filter? }
 *   POST /api/mongo/distinct     { connection_id, collection, field, filter? }
 *   POST /api/mongo/insert       { connection_id, collection, document | documents[] }
 *   POST /api/mongo/update       { connection_id, collection, filter, update, upsert?, multi? }
 *   POST /api/mongo/delete       { connection_id, collection, filter?, multi? }
 *   POST /api/mongo/aggregate    { connection_id, collection, pipeline, allow_disk_use?,
 *                                  max_documents? }
 *   GET  /api/mongo/indexes?connection_id=&collection=
 *   POST /api/mongo/index        { connection_id, collection, action:create|drop,
 *                                  key?, name?, unique? }
 *   POST /api/query              { connection_id, sql: "raw " + 命令JSON }
 */
import { rawFetch, enc } from '../../../../api'

export function txt(v) {
  return v == null ? '' : String(v)
}

export function isPlainObject(v) {
  return !!v && typeof v === 'object' && !Array.isArray(v)
}

/** 与参考页 __uvApiCall 一致：解析 JSON 并保留 HTTP 状态 */
export async function apiCall(path, opts = {}) {
  const r = await rawFetch(path, opts)
  const text = await r.text()
  let j
  try {
    j = text ? JSON.parse(text) : {}
  } catch (e) {
    j = { ok: false, error: '服务端返回非 JSON（HTTP ' + r.status + '）' }
  }
  if (!r.ok && j && j.ok === undefined) j.ok = false
  if (j && typeof j === 'object') j.__status = r.status
  return j
}

/** 保留后端错误原文；仅在没有 error 字段时补 HTTP 状态 */
export function rawErr(j, fallback) {
  if (j && j.error != null && j.error !== '') return String(j.error)
  const status = (j && j.__status) ? j.__status : 0
  if (j && j.code === 'unsupported') return fallback || '该接口仅支持 MongoDB 连接'
  return (fallback || '操作失败') + (status ? '（HTTP ' + status + '）' : '')
}

export function errMsg(e, fallback) {
  if (e && e.message != null && e.message !== '') return String(e.message)
  if (typeof e === 'string' && e) return e
  return fallback || '操作失败'
}

function passwordFor(conn) {
  if (!conn) return ''
  if (conn._password) return txt(conn._password)
  try {
    return txt(localStorage.getItem('uvcat.pass.' + conn.name) || '')
  } catch (e) {
    return ''
  }
}

/** 打开绑定指定数据库的独立 MongoDB 会话（不改已保存连接） */
export async function openMongoSession(conn, dbName) {
  if (!conn || !conn.name) throw new Error('未选择 MongoDB 连接')
  const body = { name: conn.name, password: passwordFor(conn) }
  if (dbName) body.database = txt(dbName)
  const j = await apiCall('/api/connections/open', { method: 'POST', body })
  if (!j || !j.ok || !j.connection_id) throw new Error(rawErr(j, '打开 MongoDB 连接失败'))
  return j.connection_id
}

export function disconnectSession(cid) {
  if (!cid) return Promise.resolve()
  return apiCall('/api/disconnect', { method: 'POST', body: { connection_id: cid } }).catch(() => {})
}

/** canonical Extended JSON → 普通 JSON（与后端 mongo_data.cpp 保持一致） */
export function relaxExtended(v) {
  if (Array.isArray(v)) return v.map(relaxExtended)
  if (!isPlainObject(v)) return v
  const keys = Object.keys(v)
  if (keys.length === 1) {
    const k = keys[0]
    const val = v[k]
    if ((k === '$numberInt' || k === '$numberLong') && typeof val === 'string') {
      const n = Number(val)
      if (Number.isFinite(n)) return n
      return val
    }
    if (k === '$numberDouble' && typeof val === 'string') {
      const n = Number(val)
      if (Number.isFinite(n)) return n
      return val
    }
    if (k === '$oid' && typeof val === 'string') return val
    if (k === '$boolean' && typeof val === 'boolean') return val
    if (k === '$undefined') return null
  }
  const out = {}
  for (const k of keys) out[k] = relaxExtended(v[k])
  return out
}

function checkMongoReply(doc) {
  if (!doc || typeof doc !== 'object') return
  if (doc.ok !== undefined) {
    const good = doc.ok === true || doc.ok === 1 || doc.ok === '1'
    if (!good) {
      let msg = doc.errmsg || doc.err || 'MongoDB 命令失败'
      if (!doc.errmsg && !doc.err && doc.code != null) msg += ' (code ' + doc.code + ')'
      throw new Error(msg)
    }
  }
  if (Array.isArray(doc.writeErrors) && doc.writeErrors.length) {
    const e0 = doc.writeErrors[0] || {}
    let msg = e0.errmsg || 'MongoDB 写入失败'
    if (e0.code != null) msg += ' (code ' + e0.code + ')'
    throw new Error(msg)
  }
}

/** 通过 POST /api/query 执行只读 raw 命令（如 listDatabases） */
export async function mongoRawCommand(cid, dbName, cmd) {
  const payload = Object.assign({}, cmd || {}, { $db: txt(dbName) })
  const j = await apiCall('/api/query', {
    method: 'POST',
    body: { connection_id: cid, sql: 'raw ' + JSON.stringify(payload) }
  })
  if (!j || j.ok === false) throw new Error(rawErr(j, 'MongoDB 命令失败'))
  const text = (j.rows && j.rows[0] && j.rows[0][0] != null) ? String(j.rows[0][0]) : ''
  if (!text.trim()) throw new Error('MongoDB 命令返回空响应')
  let parsed
  try {
    parsed = JSON.parse(text)
  } catch (e) {
    throw new Error('MongoDB 响应不是合法 JSON：' + text.slice(0, 200))
  }
  const doc = relaxExtended(parsed)
  checkMongoReply(doc)
  return doc
}

/* ---------- JSON 输入校验（不合法时不发请求，错误原文展示） ---------- */
export function parseObjectText(raw, label, opts = {}) {
  const allowEmpty = opts.allowEmpty !== false
  const s = txt(raw).trim()
  if (!s) {
    if (!allowEmpty) throw new Error(label + ' 不能为空')
    return {}
  }
  let v
  try {
    v = JSON.parse(s)
  } catch (e) {
    throw new Error(label + ' 不是合法 JSON：' + e.message)
  }
  if (!isPlainObject(v)) throw new Error(label + ' 必须是 JSON 对象')
  return v
}

export function parseInsertText(raw) {
  const s = txt(raw).trim()
  if (!s) throw new Error('请输入要插入的文档 JSON')
  let v
  try {
    v = JSON.parse(s)
  } catch (e) {
    throw new Error('JSON 格式错误：' + e.message)
  }
  if (Array.isArray(v)) {
    if (!v.length) throw new Error('documents 必须是非空对象数组')
    for (const d of v) {
      if (!isPlainObject(d)) throw new Error('documents 的每一项必须是 JSON 对象')
    }
    return { documents: v }
  }
  if (!isPlainObject(v)) throw new Error('document 必须是 JSON 对象')
  return { document: v }
}

export function parsePipelineText(raw) {
  const s = txt(raw).trim()
  if (!s) throw new Error('pipeline 不能为空')
  let v
  try {
    v = JSON.parse(s)
  } catch (e) {
    throw new Error('pipeline 不是合法 JSON：' + e.message)
  }
  if (!Array.isArray(v)) throw new Error('pipeline 必须是 JSON 数组')
  return v
}

export function parseSkip(raw) {
  const s = txt(raw).trim()
  if (!s) return 0
  if (!/^-?\d+$/.test(s)) throw new Error('skip 必须是整数')
  const n = Number(s)
  if (!Number.isSafeInteger(n)) throw new Error('skip 必须是整数')
  if (n < 0) throw new Error('skip 不能为负数')
  return n
}

export function parseLimit(raw) {
  const s = txt(raw).trim()
  if (!s) return 50
  if (!/^-?\d+$/.test(s)) throw new Error('limit 必须是整数')
  const n = Number(s)
  if (!Number.isSafeInteger(n)) throw new Error('limit 必须是整数')
  if (n < 1 || n > 1000) throw new Error('limit 必须在 1..1000 之间')
  return n
}

export function parseMaxDocuments(raw) {
  const s = txt(raw).trim()
  if (!s) return 10000
  if (!/^-?\d+$/.test(s)) throw new Error('max_documents 必须是整数')
  const n = Number(s)
  if (!Number.isSafeInteger(n)) throw new Error('max_documents 必须是整数')
  if (n < 1 || n > 100000) throw new Error('max_documents 必须在 1..100000 之间')
  return n
}

/** 后端把 canonical Extended JSON 的 $oid 解包成 24 位 hex 字符串；
 *  按 _id 过滤/更新/删除时还原为 {$oid} 才能命中 ObjectId 主键。 */
export function idFilterValue(v) {
  if (v && typeof v === 'object') return v
  const s = txt(v)
  if (/^[0-9a-fA-F]{24}$/.test(s)) return { $oid: s }
  return v
}

/** 根据原文档与编辑后的文档生成 $set / $unset（按 _id 过滤，不动 _id） */
export function buildDocUpdate(orig, edited) {
  if (!isPlainObject(orig)) throw new Error('原文档无效')
  if (!isPlainObject(edited)) throw new Error('文档必须是 JSON 对象')
  if (Object.prototype.hasOwnProperty.call(edited, '_id') &&
      JSON.stringify(edited._id) !== JSON.stringify(orig._id)) {
    throw new Error('不能修改 _id')
  }
  const set = {}
  const unset = {}
  for (const k of Object.keys(edited)) {
    if (k === '_id') continue
    if (!Object.prototype.hasOwnProperty.call(orig, k) ||
        JSON.stringify(edited[k]) !== JSON.stringify(orig[k])) {
      set[k] = edited[k]
    }
  }
  for (const k of Object.keys(orig)) {
    if (k === '_id') continue
    if (!Object.prototype.hasOwnProperty.call(edited, k)) unset[k] = ''
  }
  const hasSet = Object.keys(set).length > 0
  const hasUnset = Object.keys(unset).length > 0
  if (!hasSet && !hasUnset) throw new Error('文档未修改')
  const update = {}
  if (hasSet) update.$set = set
  if (hasUnset) update.$unset = unset
  return update
}

/* ---------- JSON 高亮 / 索引展示 / 结果解析 ---------- */
export function escHtml(s) {
  return String(s == null ? '' : s).replace(/[&<>"']/g, c => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]))
}

export function highlightJson(value) {
  let src
  if (typeof value === 'string') {
    src = value
  } else {
    try {
      src = JSON.stringify(value, null, 2)
    } catch (e) {
      src = String(value)
    }
    if (src === undefined) src = String(value)
  }
  let out = ''
  let last = 0
  const re = /("(?:\\.|[^"\\])*")(\s*:)?|\b(true|false|null)\b|(-?\d+(?:\.\d+)?(?:[eE][+-]?\d+)?)/g
  let m
  while ((m = re.exec(src))) {
    out += escHtml(src.slice(last, m.index))
    if (m[1] !== undefined) {
      if (m[2]) {
        out += '<span class="t-kw j-key">' + escHtml(m[1]) + '</span>' + escHtml(m[2])
      } else {
        out += '<span class="t-str j-str">' + escHtml(m[1]) + '</span>'
      }
    } else if (m[3] !== undefined) {
      out += '<span class="t-fn j-lit">' + escHtml(m[3]) + '</span>'
    } else {
      out += '<span class="t-num j-num">' + escHtml(m[4]) + '</span>'
    }
    last = m.index + m[0].length
  }
  out += escHtml(src.slice(last))
  return out
}

export function docKeysOf(docs) {
  const keys = []
  ;(docs || []).forEach(d => {
    if (d && typeof d === 'object') {
      Object.keys(d).forEach(k => { if (keys.indexOf(k) < 0) keys.push(k) })
    }
  })
  if (keys.indexOf('_id') >= 0) return ['_id'].concat(keys.filter(k => k !== '_id'))
  return keys
}

export function fmtIndexKey(key) {
  if (!isPlainObject(key)) return ''
  const parts = Object.keys(key).map(k => k + ': ' + JSON.stringify(key[k]))
  return '{' + parts.join(', ') + '}'
}

export function parseAggregateRows(rows) {
  const docs = []
  for (const row of rows || []) {
    const raw = Array.isArray(row) ? row[0] : row
    if (raw == null) continue
    if (typeof raw === 'string') {
      try {
        docs.push(relaxExtended(JSON.parse(raw)))
      } catch (e) {
        docs.push({ _raw: raw })
      }
    } else {
      docs.push(relaxExtended(raw))
    }
  }
  return docs
}

function fallbackCopyText(value) {
  let ta = null
  try {
    ta = document.createElement('textarea')
    ta.value = value
    ta.setAttribute('readonly', '')
    ta.style.position = 'fixed'
    ta.style.left = '-9999px'
    ta.style.top = '0'
    ta.style.opacity = '0'
    document.body.appendChild(ta)
    ta.focus()
    ta.select()
    try { ta.setSelectionRange(0, ta.value.length) } catch (e) {}
    const ok = document.execCommand('copy')
    return !!ok
  } catch (e) {
    return false
  } finally {
    if (ta && ta.parentNode) ta.remove()
  }
}

export async function copyText(text) {
  const value = txt(text)
  try {
    if (navigator.clipboard && navigator.clipboard.writeText) {
      await navigator.clipboard.writeText(value)
      return true
    }
  } catch (e) {}
  return fallbackCopyText(value)
}

export { enc }
