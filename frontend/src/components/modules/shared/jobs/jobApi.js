/** 统一服务端持久任务（还原 / 导入 / 导出）接口封装 */
import { api, enc, rawFetch, authHeaders } from '../../../../api'

export function startJob(body) {
  return api('/api/jobs/start', { method: 'POST', body })
}

function parseText(text) {
  let j = {}
  try { j = text ? JSON.parse(text) : {} } catch (e) { j = { ok: false, error: text || '服务端返回非 JSON' } }
  return j
}

/** 流式上传文件到 /api/jobs/upload（原样二进制 body，不在浏览器拼成 JSON） */
export async function uploadJob(params, file) {
  const headers = authHeaders({ 'Content-Type': 'application/octet-stream' })
  const r = await fetch('/api/jobs/upload?' + enc(params), {
    method: 'POST',
    headers,
    body: file,
    credentials: 'same-origin'
  })
  const text = await r.text()
  const j = parseText(text)
  if (!r.ok && j.ok === undefined) j.ok = false
  j.__status = r.status
  return j
}

export function fetchJobs(params = {}) {
  const q = {}
  Object.keys(params).forEach(k => { if (params[k] !== undefined && params[k] !== null && params[k] !== '') q[k] = params[k] })
  return api('/api/jobs' + (Object.keys(q).length ? '?' + enc(q) : ''))
}

export function fetchJob(id) {
  return api('/api/job?' + enc({ id }))
}

export function pauseJob(id) {
  return api('/api/job/pause', { method: 'POST', body: { id } })
}

export function resumeJob(id) {
  return api('/api/job/resume', { method: 'POST', body: { id } })
}

export function stopJob(id) {
  return api('/api/job/stop', { method: 'POST', body: { id } })
}

export function deleteJob(id, deleteFile) {
  const body = { id }
  if (deleteFile !== undefined) body.delete_file = !!deleteFile
  return api('/api/job/delete', { method: 'POST', body })
}

export function downloadJob(id) {
  return rawFetch('/api/job/download?' + enc({ id }))
}

/** 轮询单条任务直到结束（用于复制 SQL 等需要等待结果的场景） */
export async function waitJob(id, opts = {}) {
  const timeout = opts.timeout || 180000
  const interval = opts.interval || 250
  const end = Date.now() + timeout
  let last = null
  while (Date.now() < end) {
    const j = await fetchJob(id)
    if (!j || j.ok === false) throw new Error((j && j.error) || '读取任务失败')
    last = j.job || j
    const st = String(last.state || '')
    if (st === 'done' || st === 'failed' || st === 'cancelled') return last
    await new Promise(resolve => setTimeout(resolve, interval))
  }
  return last || { state: 'failed', error: '等待任务超时' }
}

export function errText(e) {
  if (e == null) return '操作失败'
  if (typeof e === 'string') return e
  if (e.message) return String(e.message)
  if (e.error) return String(e.error)
  return String(e)
}
