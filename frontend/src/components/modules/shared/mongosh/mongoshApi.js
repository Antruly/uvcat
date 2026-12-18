/**
 * 通用「MongoDB 命令窗口 mongosh」模块的真实后端封装（按 src/server.cpp 契约，无 mock）。
 *
 * 后端接口：
 *   POST /api/connections/open   { name, password?, database? } -> { ok, connection_id }
 *   POST /api/disconnect         { connection_id }
 *   POST /api/query              { connection_id, sql: "raw " + 命令JSON }
 *
 * MongoDB 命令统一为 Extended JSON 对象，并带 "$db":"<当前库>" 指定执行的数据库；
 * /api/query 的 Mongodb 后端以 `raw` 动词把完整命令交给 libmongoc，返回单行文档
 * 字符串（canonical Extended JSON），由 mdRelax 解包为普通 JSON。
 */
import { rawFetch } from '../../../../api'
import { mdRelax, txt } from './mongoshHelpers'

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

/** MongoDB 服务端返回的错误（ok:false / writeErrors 等），保留后端原文 */
export class MongoServerError extends Error {
  constructor(msg) {
    super(txt(msg))
    this.name = 'MongoServerError'
    this.server = true
  }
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

/** 打开独立 MongoDB 后端会话；可指定目标库（仅影响本次会话，不改已保存连接） */
export async function openMongoSession(conn, dbName) {
  if (!conn || !conn.name) throw new Error('未选择 MongoDB 连接')
  const body = { name: conn.name, password: passwordFor(conn), database: txt(dbName) }
  const j = await apiCall('/api/connections/open', { method: 'POST', body })
  if (!j || !j.ok || !j.connection_id) throw new Error((j && j.error) || '打开 MongoDB 连接失败')
  return j.connection_id
}

/** 释放本窗口的独立后端会话 */
export function disconnectSession(cid) {
  if (!cid) return Promise.resolve()
  return apiCall('/api/disconnect', { method: 'POST', body: { connection_id: cid } }).catch(() => {})
}

function checkMongoReply(doc) {
  if (!doc || typeof doc !== 'object') return
  if (doc.ok !== undefined) {
    const good = doc.ok === true || doc.ok === 1 || doc.ok === '1'
    if (!good) {
      let msg = doc.errmsg || doc.err || 'MongoDB 命令失败'
      if (!doc.errmsg && !doc.err && doc.code != null) msg += ' (code ' + doc.code + ')'
      throw new MongoServerError(msg)
    }
  }
  if (Array.isArray(doc.writeErrors) && doc.writeErrors.length) {
    const e0 = doc.writeErrors[0] || {}
    let msg = e0.errmsg || 'MongoDB 写入失败'
    if (e0.code != null) msg += ' (code ' + e0.code + ')'
    throw new MongoServerError(msg)
  }
  if (doc.writeConcernError && doc.writeConcernError.errmsg) {
    let msg = doc.writeConcernError.errmsg
    if (doc.writeConcernError.code != null) msg += ' (code ' + doc.writeConcernError.code + ')'
    throw new MongoServerError(msg)
  }
}

/**
 * 通过 POST /api/query 执行一条 MongoDB 命令。
 * 返回 { doc, elapsed_ms }；服务端 ok:false 或命令 ok:0 抛 MongoServerError。
 */
export async function mongoRawQuery(cid, dbName, cmd) {
  const payload = Object.assign({}, cmd || {}, { $db: txt(dbName) })
  const j = await apiCall('/api/query', {
    method: 'POST',
    body: { connection_id: cid, sql: 'raw ' + JSON.stringify(payload) }
  })
  if (!j || j.ok === false) throw new MongoServerError((j && j.error) || 'MongoDB 命令失败')
  const text = (j.rows && j.rows[0] && j.rows[0][0] != null) ? String(j.rows[0][0]) : ''
  if (!text.trim()) throw new Error('MongoDB 命令返回空响应')
  let parsed
  try {
    parsed = JSON.parse(text)
  } catch (e) {
    throw new Error('MongoDB 响应不是合法 JSON：' + text.slice(0, 200))
  }
  const doc = mdRelax(parsed)
  checkMongoReply(doc)
  return { doc, elapsed_ms: j.elapsed_ms }
}

/** 复制文本：优先 clipboard，不可用时退回 execCommand */
export async function copyText(text) {
  const value = txt(text)
  try {
    if (navigator.clipboard && navigator.clipboard.writeText) {
      await navigator.clipboard.writeText(value)
      return true
    }
  } catch (e) {}
  try {
    const ta = document.createElement('textarea')
    ta.value = value
    ta.style.position = 'fixed'
    ta.style.opacity = '0'
    document.body.appendChild(ta)
    ta.focus()
    ta.select()
    document.execCommand('copy')
    ta.remove()
    return true
  } catch (e) {
    return false
  }
}
