/** 通用「备份与还原」模块的后端接口封装（按 src/server.cpp 真实契约） */
import { api, enc, rawFetch, authHeaders } from '../../../../api'

export function fetchBackupList() {
  return api('/api/backup/list')
}

export function fetchBackupTools(checkPaths) {
  let path = '/api/backup/tools'
  const list = Array.isArray(checkPaths) ? checkPaths.filter(Boolean) : []
  if (list.length) path += '?check=' + encodeURIComponent(list.join(','))
  return api(path)
}

export function fetchBackupToolsNoCheck() {
  return fetchBackupTools()
}

export function writeUvb(body) {
  return api('/api/backup/uvb/write', { method: 'POST', body })
}

export function writeNative(body) {
  return api('/api/backup/native', { method: 'POST', body })
}

export function restoreUvb(body) {
  return api('/api/backup/uvb/restore', { method: 'POST', body })
}

export function restoreDir(body) {
  return api('/api/backup/restore', { method: 'POST', body })
}

export function importSql(body) {
  return api('/api/import/sql', { method: 'POST', body })
}

export function deleteBackup(rel) {
  return api('/api/backup/delete', { method: 'POST', body: { rel } })
}

export function downloadBackupFetch(rel) {
  return rawFetch('/api/backup/download', { method: 'POST', body: { rel } })
}

export function sqlStreamFetch(body) {
  return rawFetch('/api/backup/sql_stream', { method: 'POST', body })
}

export function fetchSchemas(cid) {
  return api('/api/meta/schemas?' + enc({ connection_id: cid }))
}

export function fetchTables(cid, schema) {
  return api('/api/meta/tables?' + enc({ connection_id: cid, schema }))
}

export function fetchMongoCollections(cid, database) {
  return api('/api/mongo/collections?' + enc({ connection_id: cid, database }))
}

export function startBackupJob(body) {
  return api('/api/backup/job/start', { method: 'POST', body })
}

export function fetchBackupJobs() {
  return api('/api/backup/jobs')
}

export function fetchBackupJob(id) {
  return api('/api/backup/job?' + enc({ id }))
}

export function pauseBackupJob(id) {
  return api('/api/backup/job/pause', { method: 'POST', body: { id } })
}

export function resumeBackupJob(id) {
  return api('/api/backup/job/resume', { method: 'POST', body: { id } })
}

export function stopBackupJob(id) {
  return api('/api/backup/job/stop', { method: 'POST', body: { id } })
}

export function deleteBackupJob(id, deleteFile) {
  const body = { id }
  if (deleteFile !== undefined) body.delete_file = !!deleteFile
  return api('/api/backup/job/delete', { method: 'POST', body })
}

export function compressBackup(body) {
  return api('/api/backup/compress', { method: 'POST', body })
}

/* ---------- 已上传文件（先上传到服务器，再选择还原） ---------- */
export function fetchUploads(kind) {
  const q = kind ? '?' + enc({ kind }) : ''
  return api('/api/uploads' + q)
}

/** 仅上传文件到服务器：原样二进制 body，不启动还原任务 */
export async function uploadBackupFile(file, kind) {
  const headers = authHeaders({ 'Content-Type': 'application/octet-stream' })
  const q = { filename: (file && file.name) || 'upload.sql' }
  if (kind) q.kind = kind
  const r = await fetch('/api/uploads/upload?' + enc(q), {
    method: 'POST',
    headers,
    body: file,
    credentials: 'same-origin'
  })
  const text = await r.text()
  let j = {}
  try { j = text ? JSON.parse(text) : {} } catch (e) { j = { ok: false, error: text || '服务端返回非 JSON' } }
  if (!r.ok && j.ok === undefined) j.ok = false
  j.__status = r.status
  return j
}

export function deleteUpload(id) {
  return api('/api/uploads/delete', { method: 'POST', body: { id } })
}

export function downloadUploadFetch(id) {
  return rawFetch('/api/uploads/download?' + enc({ id }))
}
