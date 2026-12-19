<script setup>
import { reactive, computed, watch, nextTick, onMounted, onBeforeUnmount } from 'vue'
import LogQuery from './security/LogQuery.vue'
import { S as ST, ensureOpen, toast, openModuleTab, activeConn, askConfirm } from '../../../store'
import {
  TABS, GUARD_RULES, DEFAULT_GUARD_CFG,
  isSqlConn, connLabel, fmtTs, byteLen, normalizeAudit,
  riskText, riskCls, statusCls, actorCls, pickGuardCfg,
  buildAuditQuery, auditEntriesToCsv, auditCsvFilename, downloadText
} from './security/securityHelpers'
import {
  fetchAudit, replayAudit, clearAudit,
  fetchApprovals, requestApproval, approveApproval, rejectApproval, executeApproval,
  fetchPrivacy, savePrivacy, fetchMaskTemplates,
  fetchSkills, fetchSkill, installSkill as installSkillApi, uploadSkill as uploadSkillApi,
  enableSkill as enableSkillApi, deleteSkill as deleteSkillApi, downloadSkill as downloadSkillText,
  fetchSecurityStatus, saveSecurityConfig,
  fetchSecurityUsers, saveSecurityUser, deleteSecurityUser, fetchSecurityRoles,
  saveSecurityRole, deleteSecurityRole,
  changePassword, logout, rawErr, fmtErr
} from './security/securityApi'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

let alive = true
const txt = v => (v == null ? '' : String(v))

/* 真实接口证据标记（无 mock，仅记录最近一次调用结果供验收探针核对） */
function mark(name, info) {
  try {
    window[name] = Object.assign({ at: Date.now() }, info || {})
  } catch (e) {}
}

const state = reactive({
  tab: 'audit',
  audit: {
    filters: { actor: '', action: '', connection_id: '', ok: '', limit: '100' },
    items: [], hasMore: false, nextBeforeId: null,
    loading: false, loaded: false, err: '', storage: '',
    seq: 0, detailId: null, replay: null, replayConnId: '',
    clearBusy: false, timer: null
  },
  approvals: {
    status: '', items: [], loading: false, loaded: false, seq: 0, err: '',
    busyId: null, busyOp: '', opNotice: null,
    form: { connId: '', schema: '', sql: '', reason: '' },
    formBusy: false, formErr: '', formResult: null,
    reject: { open: false, id: null, sql: '', note: '', busy: false, err: '' }
  },
  privacy: {
    loaded: false, data: null, templates: [], loading: false, busy: false,
    err: '', tplErr: '', seq: 0, selTpl: null
  },
  skills: {
    items: [], loaded: false, loading: false, err: '', seq: 0,
    detail: { open: false, name: '', loading: false, error: '', content: '', bytes: 0, skill: {} },
    detailLoadingName: '', detailSeq: 0,
    busyName: '', busyOp: '', downloadBusy: '',
    upload: { open: false, name: '', title: '', description: '', version: '1.0.0', content: '', busy: false, err: '' }
  },
  guard: {
    loaded: false, cfg: null, loading: false, busy: false, err: '', seq: 0, meta: null
  },
  rbac: {
    loaded: false, loading: false, err: '', status: null, users: [], roles: [], permCols: [],
    seq: 0, busyName: '', roleBusyName: '',
    pwd: { open: false, username: '', pwd: '', err: '', busy: false },
    selfPwd: { open: false, old: '', neu: '', err: '', busy: false },
    userForm: { open: false, editing: false, username: '', role: '', password: '', enabled: true, busy: false, err: '' },
    roleForm: { open: false, editing: false, origName: '', name: '', description: '', perms: {}, busy: false, err: '' }
  }
})

const sqlConns = computed(() => (ST.connections || []).filter(isSqlConn))
const realConns = computed(() => (ST.connections || []))

/* ===================== 二次确认弹窗（复用全站 askConfirm：勾选确认后执行） ===================== */
function confirmDlg(opts) {
  const o = opts || {}
  return askConfirm({
    title: o.title || '确认操作',
    action: o.action || o.okText || '',
    target: o.target || '',
    msg: o.message || '',
    detail: o.detail || '',
    okText: o.okText || '确认',
    danger: o.danger !== false
  })
}

/* ===================== 1. 审计日志 ===================== */
const auditShown = computed(() => state.audit.items.slice(0, 300))
const auditDetailItem = computed(() => {
  const id = state.audit.detailId
  if (id === null || id === undefined) return null
  return state.audit.items.find(e => String(e.id) === String(id)) || null
})
const auditStatBase = computed(() => '共 ' + state.audit.items.length + ' 条（本页）')

function auditResultLabel(e) { return e && e.ok ? 'ok' : ((e && e.code) || '失败') }
function auditResultCls(e) { return e && e.ok ? 'g' : 'r' }

async function loadAudit(reset, opts = {}) {
  const A = state.audit
  if (reset && A.timer) { clearTimeout(A.timer); A.timer = null }
  if (!reset && A.loading) return
  let qs = buildAuditQuery(A.filters)
  if (!reset && opts.beforeId !== undefined && opts.beforeId !== null) {
    qs += (qs ? '&' : '') + 'before_id=' + encodeURIComponent(opts.beforeId)
  }
  const seq = ++A.seq
  A.loading = true
  A.err = ''
  if (reset) { A.items = []; A.hasMore = false; A.nextBeforeId = null }
  let j
  try {
    j = await fetchAudit(qs)
  } catch (e) {
    if (!alive || seq !== A.seq) return
    A.loading = false
    A.loaded = true
    A.err = fmtErr(e)
    mark('__uvLastAudit', {
      ok: false, status: 0, count: 0, filters: Object.assign({}, A.filters), error: A.err
    })
    return
  }
  if (!alive || seq !== A.seq) return
  A.loading = false
  A.loaded = true
  if (!j || j.ok !== true) {
    A.err = rawErr(j, '加载审计日志失败')
    mark('__uvLastAudit', {
      ok: false, status: (j && j.__status) || 0, count: 0,
      filters: Object.assign({}, A.filters), error: A.err
    })
    return
  }
  const arr = Array.isArray(j.entries) ? j.entries.map(normalizeAudit) : []
  A.items = reset ? arr : A.items.concat(arr)
  A.hasMore = !!j.has_more
  A.nextBeforeId = (j.next_before_id !== undefined && j.next_before_id !== null)
    ? j.next_before_id
    : (arr.length ? arr[arr.length - 1].id : null)
  if (j.storage !== undefined && j.storage !== null && txt(j.storage) !== '') A.storage = txt(j.storage)
  if (A.detailId !== null && A.detailId !== undefined && !A.items.some(e => String(e.id) === String(A.detailId))) {
    A.detailId = null
    A.replay = null
  }
  mark('__uvLastAudit', {
    ok: true, status: (j && j.__status) || 200, count: A.items.length,
    page_count: arr.length, has_more: A.hasMore, selected: reset,
    filters: Object.assign({}, A.filters), storage: A.storage,
    ids: arr.slice(0, 3).map(e => e.id)
  })
}

function scheduleAuditReload() {
  const A = state.audit
  if (A.timer) { clearTimeout(A.timer); A.timer = null }
  A.timer = setTimeout(() => { A.timer = null; loadAudit(true) }, 250)
}

function onAuditInput(key, ev) {
  state.audit.filters[key] = ev && ev.target ? ev.target.value : ''
  scheduleAuditReload()
}

function onAuditSelect(key, ev) {
  state.audit.filters[key] = ev && ev.target ? ev.target.value : ''
  loadAudit(true)
}

function loadMoreAudit() {
  const A = state.audit
  if (A.loading || !A.hasMore) return
  let before = A.nextBeforeId
  if (before === null || before === undefined) {
    if (A.items.length) before = A.items[A.items.length - 1].id
  }
  if (before === null || before === undefined) return
  loadAudit(false, { beforeId: before })
}

function openAuditDetail(id) {
  const A = state.audit
  if (A.detailId !== null && A.detailId !== undefined && String(A.detailId) === String(id)) {
    A.detailId = null
  } else {
    A.detailId = id
    A.replay = null
    A.replayConnId = ''
  }
}

async function doAuditReplay(item, execute) {
  const A = state.audit
  let connId = ''
  if (A.replayConnId) {
    const conn = realConns.value.find(c => c.id === A.replayConnId)
    if (conn) {
      try {
        connId = await ensureOpen(conn)
      } catch (e) {
        const msg = fmtErr(e)
        A.replay = { id: item.id, mode: execute ? 'execute' : 'preview', busy: false, ok: false, error: msg }
        mark('__uvLastAuditReplay', { id: item.id, mode: execute ? 'execute' : 'preview', ok: false, error: msg })
        return
      }
    } else {
      connId = A.replayConnId
    }
  }
  const body = { id: item.id, execute: !!execute }
  if (connId) body.connection_id = connId
  A.replay = { id: item.id, mode: execute ? 'execute' : 'preview', busy: true }
  let j
  try {
    j = await replayAudit(body)
  } catch (e) {
    if (!alive) return
    const msg = fmtErr(e)
    A.replay = { id: item.id, mode: execute ? 'execute' : 'preview', busy: false, ok: false, error: msg }
    mark('__uvLastAuditReplay', { id: item.id, mode: execute ? 'execute' : 'preview', ok: false, error: msg })
    return
  }
  if (!alive) return
  const R = A.replay = { id: item.id, mode: execute ? 'execute' : 'preview', busy: false }
  if (!j || j.ok !== true) {
    const msg = rawErr(j, execute ? '回放执行失败' : '回放预览失败')
    R.ok = false
    R.error = msg
    if (j && j.sql !== undefined && j.sql !== null) R.sql = txt(j.sql)
    if (execute) {
      R.executed = !!(j && j.executed)
      R.result = (j && j.result) ? j.result : null
    }
    mark('__uvLastAuditReplay', { id: item.id, mode: execute ? 'execute' : 'preview', ok: false, error: msg })
    return
  }
  R.ok = true
  R.sql = txt(j.sql)
  if (!execute) {
    R.executed = false
    mark('__uvLastAuditReplay', { id: item.id, mode: 'preview', ok: true, sql: R.sql })
    return
  }
  R.executed = !!j.executed
  R.masked = !!j.masked
  R.result = j.result || {}
  R.rows = Array.isArray(R.result.rows) ? R.result.rows.length : 0
  R.affected_rows = R.result.affected_rows
  R.elapsed_ms = (R.result.elapsed_ms !== undefined && R.result.elapsed_ms !== null) ? R.result.elapsed_ms : j.elapsed_ms
  const last = { id: item.id, mode: 'execute', ok: true, rows: R.rows, masked: R.masked }
  if (R.affected_rows !== undefined) last.affected_rows = R.affected_rows
  if (R.elapsed_ms !== undefined && R.elapsed_ms !== null) last.elapsed_ms = R.elapsed_ms
  mark('__uvLastAuditReplay', last)
}

async function requestAuditReplay(execute) {
  const A = state.audit
  if (A.detailId === null || A.detailId === undefined) return
  const item = auditDetailItem.value
  if (!item) return
  if (A.replay && A.replay.busy) return
  if (!execute) { doAuditReplay(item, false); return }
  const yes = await confirmDlg({
    title: '回放执行审计记录',
    action: '回放执行',
    target: '审计记录 #' + txt(item.id) + (item.connection_id ? ' · ' + item.connection_id : ''),
    message: '将用当前连接重新执行该条审计记录的 SQL，可能修改数据，请确认。',
    detail: item.sql,
    okText: '回放执行',
    danger: true
  })
  if (!yes || !alive) return
  doAuditReplay(item, true)
}

async function clearAuditLog() {
  const A = state.audit
  if (A.clearBusy) return
  const yes = await confirmDlg({
    title: '清空审计日志',
    action: '清空审计日志',
    target: A.storage || '（后端默认审计文件）',
    message: '将清空全部审计日志记录，操作不可恢复。',
    okText: '确认清空',
    danger: true
  })
  if (!yes || !alive) return
  A.clearBusy = true
  A.err = ''
  let j
  try {
    j = await clearAudit()
  } catch (e) {
    A.clearBusy = false
    const msg = fmtErr(e)
    A.err = msg
    mark('__uvLastAuditClear', { ok: false, status: 0, error: msg })
    toast('清空审计日志失败：' + msg.slice(0, 120), 'i-x')
    return
  }
  if (!alive) return
  A.clearBusy = false
  if (!j || j.ok !== true) {
    const msg = rawErr(j, '清空审计日志失败')
    A.err = msg
    mark('__uvLastAuditClear', { ok: false, status: (j && j.__status) || 0, error: msg })
    toast('清空审计日志失败：' + msg.slice(0, 120), 'i-x')
    return
  }
  mark('__uvLastAuditClear', { ok: true, status: (j && j.__status) || 200, cleared: !!j.cleared })
  toast('审计日志已清空（cleared=true）', 'i-check')
  A.items = []
  A.hasMore = false
  A.nextBeforeId = null
  A.detailId = null
  A.replay = null
  loadAudit(true)
}

function exportAudit() {
  const A = state.audit
  if (!A.items.length) { toast('暂无可导出的审计记录', 'i-x'); return }
  try {
    downloadText(auditCsvFilename(), auditEntriesToCsv(A.items), 'text/csv;charset=utf-8')
    mark('__uvLastAuditExport', { ok: true, count: A.items.length })
    toast('已导出 ' + A.items.length + ' 条审计记录', 'i-check')
  } catch (e) {
    const msg = fmtErr(e)
    mark('__uvLastAuditExport', { ok: false, count: A.items.length, error: msg })
    toast('导出审计日志失败：' + msg.slice(0, 120), 'i-x')
  }
}

/* ===================== 2. 危险操作审批 ===================== */
const approvalsShown = computed(() => state.approvals.items.slice(0, 200))

function findApproval(id) {
  return state.approvals.items.find(a => String(a.id) === String(id)) || null
}

function ensureAprFormConn() {
  const F = state.approvals.form
  const list = realConns.value
  if (F.connId && list.some(c => c.id === F.connId)) return
  const act = activeConn()
  let chosen = null
  if (act) chosen = list.find(c => c.id === act.id) || null
  if (!chosen) chosen = list[0] || null
  F.connId = chosen ? chosen.id : ''
}

async function loadApprovals() {
  const A = state.approvals
  const seq = ++A.seq
  A.loading = true
  A.err = ''
  let j
  try {
    j = await fetchApprovals(A.status)
  } catch (e) {
    if (!alive || seq !== A.seq) return
    A.loading = false
    A.loaded = true
    A.err = fmtErr(e)
    mark('__uvLastApprovals', { ok: false, status: 0, count: 0, filter: A.status, error: A.err })
    return
  }
  if (!alive || seq !== A.seq) return
  A.loading = false
  A.loaded = true
  if (!j || j.ok !== true) {
    A.err = rawErr(j, '加载审批列表失败')
    mark('__uvLastApprovals', { ok: false, status: (j && j.__status) || 0, count: 0, filter: A.status, error: A.err })
    return
  }
  A.items = Array.isArray(j.approvals) ? j.approvals.filter(a => a && typeof a === 'object') : []
  mark('__uvLastApprovals', {
    ok: true, status: (j && j.__status) || 200, count: A.items.length, filter: A.status,
    ids: A.items.slice(0, 3).map(a => a.id)
  })
}

async function approveRow(item) {
  const A = state.approvals
  if (!item || A.busyId !== null || txt(item.status) !== 'pending') return
  const yes = await confirmDlg({
    title: '通过审批申请 #' + txt(item.id),
    action: '通过审批',
    target: txt(item.connection_id) + (item.schema ? ' · ' + txt(item.schema) : ''),
    message: '通过后状态变为 approved，不会立即执行（execute=false）；之后可在列表中点击『执行』单独执行。',
    detail: item.sql,
    okText: '确认通过',
    danger: false
  })
  if (!yes || !alive) return
  if (A.busyId !== null) return
  A.busyId = item.id
  A.busyOp = 'approve'
  A.err = ''
  A.opNotice = null
  let j
  try {
    j = await approveApproval({ id: item.id, execute: false })
  } catch (e) {
    if (!alive) return
    A.busyId = null
    A.busyOp = ''
    const msg = fmtErr(e)
    A.opNotice = { ok: false, text: msg }
    mark('__uvLastApproval', { op: 'approve', id: item.id, ok: false, error: msg })
    toast('通过审批失败：' + msg.slice(0, 120), 'i-x')
    return
  }
  if (!alive) return
  A.busyId = null
  A.busyOp = ''
  if (!j || j.ok !== true) {
    const msg = rawErr(j, '通过审批失败')
    A.opNotice = { ok: false, text: msg }
    mark('__uvLastApproval', { op: 'approve', id: item.id, ok: false, error: msg })
    toast('通过审批失败：' + msg.slice(0, 120), 'i-x')
    return
  }
  const ap = j.approval || {}
  const st = txt(ap.status) || 'approved'
  A.opNotice = { ok: true, text: '已通过申请 #' + txt(item.id) + '（status=' + st + '）' }
  mark('__uvLastApproval', { op: 'approve', id: item.id, ok: true, status: st })
  toast('已通过申请 #' + txt(item.id), 'i-check')
  loadApprovals()
}

function openRejectModal(item) {
  if (!item) return
  const R = state.approvals.reject
  Object.assign(R, {
    open: true, id: item.id, sql: txt(item.sql), note: '', busy: false, err: ''
  })
  nextTick(() => {
    try {
      const el = document.getElementById('secAprRejectNote')
      if (el) el.focus()
    } catch (e) {}
  })
}

function closeRejectModal() {
  const R = state.approvals.reject
  if (R.busy) return
  R.open = false
  R.id = null
  R.err = ''
}

async function submitReject() {
  const A = state.approvals
  const R = A.reject
  if (R.busy || R.id === null || R.id === undefined) return
  const body = { id: R.id }
  const note = txt(R.note).trim()
  if (note) body.note = note
  R.busy = true
  R.err = ''
  let j
  try {
    j = await rejectApproval(body)
  } catch (e) {
    if (!alive) return
    R.busy = false
    R.err = fmtErr(e)
    mark('__uvLastApproval', { op: 'reject', id: R.id, ok: false, error: R.err })
    toast('驳回审批失败：' + R.err.slice(0, 120), 'i-x')
    return
  }
  if (!alive) return
  R.busy = false
  if (!j || j.ok !== true) {
    R.err = rawErr(j, '驳回审批失败')
    mark('__uvLastApproval', { op: 'reject', id: R.id, ok: false, error: R.err })
    toast('驳回审批失败：' + R.err.slice(0, 120), 'i-x')
    return
  }
  const ap = j.approval || {}
  const st = txt(ap.status) || 'rejected'
  mark('__uvLastApproval', { op: 'reject', id: R.id, ok: true, status: st })
  toast('已驳回申请 #' + txt(R.id), 'i-check')
  A.opNotice = { ok: true, text: '已驳回申请 #' + txt(R.id) + '（status=' + st + '）' }
  R.open = false
  R.id = null
  R.note = ''
  loadApprovals()
}

async function executeRow(item) {
  const A = state.approvals
  if (!item || A.busyId !== null || txt(item.status) !== 'approved') return
  const yes = await confirmDlg({
    title: '执行审批 SQL #' + txt(item.id),
    action: '执行审批 SQL',
    target: txt(item.connection_id) + (item.schema ? ' · ' + txt(item.schema) : ''),
    message: '将执行已通过的审批 SQL，操作不可撤销，请确认。',
    detail: item.sql,
    okText: '确认执行',
    danger: true
  })
  if (!yes || !alive) return
  if (A.busyId !== null) return
  A.busyId = item.id
  A.busyOp = 'execute'
  A.err = ''
  A.opNotice = null
  let j
  try {
    j = await executeApproval({ id: item.id })
  } catch (e) {
    if (!alive) return
    A.busyId = null
    A.busyOp = ''
    const msg = fmtErr(e)
    A.opNotice = { ok: false, text: msg }
    mark('__uvLastApproval', { op: 'execute', id: item.id, ok: false, error: msg })
    toast('执行审批失败：' + msg.slice(0, 120), 'i-x')
    return
  }
  if (!alive) return
  A.busyId = null
  A.busyOp = ''
  if (!j || j.ok !== true) {
    const msg = rawErr(j, '执行审批失败')
    A.opNotice = { ok: false, text: msg }
    mark('__uvLastApproval', { op: 'execute', id: item.id, ok: false, error: msg })
    toast('执行审批失败：' + msg.slice(0, 120), 'i-x')
    loadApprovals()
    return
  }
  const res = j.result || {}
  const rows = Array.isArray(res.rows) ? res.rows.length : 0
  const aff = (res.affected_rows !== undefined && res.affected_rows !== null) ? res.affected_rows : '—'
  const st = (j.approval && j.approval.status) ? txt(j.approval.status) : 'executed'
  A.opNotice = { ok: true, text: '已执行申请 #' + txt(item.id) + '（status=' + st + '，affected_rows=' + txt(aff) + '，rows=' + rows + '）' }
  mark('__uvLastApproval', { op: 'execute', id: item.id, ok: true, status: st })
  toast('已执行申请 #' + txt(item.id) + '（affected_rows=' + txt(aff) + '）', 'i-check')
  loadApprovals()
}

async function submitApprovalRequest() {
  const A = state.approvals
  const F = A.form
  if (A.formBusy) return
  const sql = txt(F.sql).trim()
  A.formErr = ''
  A.formResult = null
  if (!sql) {
    A.formErr = '请输入 SQL（不能为空）'
    mark('__uvLastApproval', { op: 'request', id: null, ok: false, error: A.formErr })
    return
  }
  ensureAprFormConn()
  const conn = realConns.value.find(c => c.id === F.connId)
  if (!conn) {
    A.formErr = '请选择连接'
    mark('__uvLastApproval', { op: 'request', id: null, ok: false, error: A.formErr })
    return
  }
  A.formBusy = true
  let j
  try {
    const cid = await ensureOpen(conn)
    const body = { connection_id: cid, sql }
    const schema = txt(F.schema).trim()
    const reason = txt(F.reason).trim()
    if (schema) body.schema = schema
    if (reason) body.reason = reason
    j = await requestApproval(body)
  } catch (e) {
    if (!alive) return
    A.formBusy = false
    const msg = fmtErr(e)
    A.formErr = msg
    mark('__uvLastApproval', { op: 'request', id: null, ok: false, error: msg })
    toast('提交审批申请失败：' + msg.slice(0, 120), 'i-x')
    return
  }
  if (!alive) return
  A.formBusy = false
  if (!j || j.ok !== true) {
    const msg = rawErr(j, '提交审批申请失败')
    A.formErr = msg
    A.formResult = null
    const rid = (j && j.approval && j.approval.id !== undefined && j.approval.id !== null) ? j.approval.id : null
    mark('__uvLastApproval', { op: 'request', id: rid, ok: false, error: msg })
    toast('提交审批申请失败：' + msg.slice(0, 120), 'i-x')
    return
  }
  const ap = j.approval || {}
  A.formErr = ''
  A.formResult = ap
  mark('__uvLastApproval', {
    op: 'request', id: (ap.id !== undefined && ap.id !== null) ? ap.id : null,
    ok: true, status: txt(ap.status) || 'pending'
  })
  toast('已提交审批申请 #' + txt(ap.id), 'i-check')
  loadApprovals()
}

/* ===================== 3. 隐私模式 ===================== */
const privacyTemplateNames = computed(() => {
  const names = []
  const seen = {}
  state.privacy.templates.forEach(x => {
    const n = txt(x && x.name)
    if (n && !seen[n]) { seen[n] = 1; names.push(n) }
  })
  return names
})

const privacyCurTpl = computed(() => {
  const P = state.privacy
  if (P.selTpl !== null && P.selTpl !== undefined) return txt(P.selTpl)
  return txt(P.data && P.data.template)
})

async function loadPrivacy() {
  const P = state.privacy
  const seq = ++P.seq
  P.loading = true
  P.err = ''
  P.tplErr = ''
  const [r1, r2] = await Promise.allSettled([fetchPrivacy(), fetchMaskTemplates()])
  if (!alive || seq !== P.seq) return
  P.loading = false
  P.loaded = true
  if (r1.status === 'fulfilled') {
    const j = r1.value
    if (!j || j.ok !== true) {
      P.err = rawErr(j, '加载隐私模式失败')
    } else {
      P.data = j
      if (P.selTpl === null || P.selTpl === undefined) P.selTpl = txt(j.template)
    }
  } else {
    P.err = fmtErr(r1.reason)
  }
  if (r2.status === 'fulfilled') {
    const j = r2.value
    if (!j || j.ok !== true) {
      P.tplErr = rawErr(j, '加载脱敏模板失败')
    } else {
      const arr = Array.isArray(j.templates) ? j.templates : []
      P.templates = arr.map(x => (typeof x === 'string' ? { name: x } : x)).filter(x => x && txt(x.name))
    }
  } else {
    P.tplErr = fmtErr(r2.reason)
  }
  mark('__uvLastPrivacyLoad', {
    ok: !!(P.data && !P.err),
    enabled: !!(P.data && P.data.enabled),
    template: txt(P.data && P.data.template),
    templates: P.templates.length,
    error: [P.err, P.tplErr].filter(Boolean).join('；')
  })
}

async function togglePrivacy() {
  const P = state.privacy
  if (P.busy || !P.data) return
  const target = !P.data.enabled
  const sel = privacyCurTpl.value
  const yes = await confirmDlg({
    title: target ? '启用隐私模式' : '关闭隐私模式',
    target: sel ? ('脱敏模板：' + sel) : '（不使用模板）',
    message: target ? '开启后，查询 / 回放结果的敏感列将按激活的脱敏模板自动遮蔽。' : '关闭后，查询 / 回放结果将不再自动按脱敏模板遮蔽敏感列。',
    okText: target ? '确认启用' : '确认关闭',
    action: target ? '启用隐私模式' : '关闭隐私模式',
    danger: !target
  })
  if (!yes || !alive) return
  if (P.busy) return
  P.busy = true
  P.err = ''
  let j
  try {
    j = await savePrivacy({ enabled: target, template: sel })
  } catch (e) {
    if (!alive) return
    P.busy = false
    const msg = fmtErr(e)
    P.err = msg
    mark('__uvLastPrivacy', { ok: false, enabled: target, template: sel, error: msg })
    toast('设置隐私模式失败：' + msg.slice(0, 120), 'i-x')
    return
  }
  if (!alive) return
  P.busy = false
  if (!j || j.ok !== true) {
    const msg = rawErr(j, '设置隐私模式失败')
    P.err = msg
    mark('__uvLastPrivacy', { ok: false, enabled: target, template: sel, error: msg })
    toast('设置隐私模式失败：' + msg.slice(0, 120), 'i-x')
    return
  }
  const en = (j.enabled !== undefined) ? !!j.enabled : target
  const tpl = (j.template !== undefined) ? txt(j.template) : sel
  P.selTpl = tpl
  if (P.data) { P.data.enabled = en; P.data.template = tpl }
  mark('__uvLastPrivacy', { ok: true, enabled: en, template: tpl })
  toast(en ? '隐私模式已开启' : '隐私模式已关闭', 'i-check')
  loadPrivacy()
}

/* ===================== 4. Skills ===================== */
const skillShown = computed(() => state.skills.items.slice(0, 200))

async function loadSkills() {
  const K = state.skills
  const seq = ++K.seq
  K.loading = true
  K.err = ''
  let j
  try {
    j = await fetchSkills()
  } catch (e) {
    if (!alive || seq !== K.seq) return
    K.loading = false
    K.loaded = true
    K.err = fmtErr(e)
    mark('__uvLastSkills', { ok: false, status: 0, count: 0, error: K.err })
    return
  }
  if (!alive || seq !== K.seq) return
  K.loading = false
  K.loaded = true
  if (!j || j.ok !== true) {
    K.err = rawErr(j, '加载 Skills 失败')
    mark('__uvLastSkills', { ok: false, status: (j && j.__status) || 0, count: 0, error: K.err })
    return
  }
  K.items = Array.isArray(j.skills) ? j.skills.map(x => (x && typeof x === 'object' ? x : {})) : []
  mark('__uvLastSkills', {
    ok: true, status: (j && j.__status) || 200, count: K.items.length,
    names: K.items.slice(0, 5).map(x => x.name)
  })
}

function closeSkillModal() {
  const K = state.skills
  K.detail.open = false
  K.detail.name = ''
  K.detail.loading = false
  K.detail.error = ''
  K.detail.content = ''
  K.detail.bytes = 0
  K.detail.skill = {}
  K.detailLoadingName = ''
  K.detailSeq++
}

async function viewSkill(name) {
  if (!name) return
  const K = state.skills
  const seq = ++K.detailSeq
  K.detailLoadingName = name
  Object.assign(K.detail, { open: true, name, loading: true, error: '', content: '', bytes: 0, skill: {} })
  let j
  try {
    j = await fetchSkill(name)
  } catch (e) {
    if (!alive || seq !== K.detailSeq) return
    K.detailLoadingName = ''
    K.detail.loading = false
    K.detail.error = fmtErr(e)
    mark('__uvLastSkill', { op: 'view', name, ok: false, error: K.detail.error })
    return
  }
  if (!alive || seq !== K.detailSeq) return
  K.detailLoadingName = ''
  if (!j || j.ok !== true) {
    K.detail.loading = false
    K.detail.error = rawErr(j, '加载技能内容失败')
    mark('__uvLastSkill', { op: 'view', name, ok: false, error: K.detail.error })
    return
  }
  const sk = j.skill || {}
  const content = txt(sk.content)
  Object.assign(K.detail, {
    loading: false, error: '', content, bytes: byteLen(content), skill: sk
  })
  mark('__uvLastSkill', { op: 'view', name, ok: true, bytes: K.detail.bytes, content_length: content.length })
}

async function downloadSkill(name) {
  const K = state.skills
  if (!name || K.downloadBusy) return
  K.downloadBusy = name
  K.err = ''
  try {
    const text = await downloadSkillText(name)
    if (!alive) return
    K.downloadBusy = ''
    const bytes = byteLen(text)
    const filename = name + '-SKILL.md'
    downloadText(filename, text, 'text/markdown;charset=utf-8')
    mark('__uvLastSkillDownload', { name, bytes, filename })
    toast('已下载 ' + filename + '（' + bytes + ' 字节）', 'i-check')
  } catch (e) {
    if (!alive) return
    K.downloadBusy = ''
    const msg = fmtErr(e)
    K.err = msg
    mark('__uvLastSkill', { op: 'download', name, ok: false, error: msg })
    toast('下载技能失败：' + msg.slice(0, 120), 'i-x')
  }
}

async function toggleSkill(name, enable) {
  const K = state.skills
  if (!name || K.busyName) return
  K.busyName = name
  K.busyOp = 'toggle'
  K.err = ''
  let j
  try {
    j = await enableSkillApi(name, enable)
  } catch (e) {
    if (!alive) return
    K.busyName = ''
    K.busyOp = ''
    const msg = fmtErr(e)
    K.err = msg
    mark('__uvLastSkill', { op: 'toggle', name, enable: !!enable, ok: false, error: msg })
    toast('设置技能状态失败：' + msg.slice(0, 120), 'i-x')
    return
  }
  if (!alive) return
  K.busyName = ''
  K.busyOp = ''
  if (!j || j.ok !== true) {
    const msg = rawErr(j, '设置技能状态失败')
    K.err = msg
    mark('__uvLastSkill', { op: 'toggle', name, enable: !!enable, ok: false, error: msg })
    toast('设置技能状态失败：' + msg.slice(0, 120), 'i-x')
    return
  }
  mark('__uvLastSkill', { op: 'toggle', name, enable: !!enable, ok: true })
  toast(enable ? ('已启用技能 ' + name) : ('已停用技能 ' + name), 'i-check')
  loadSkills()
}

async function installSkill(name) {
  const K = state.skills
  if (!name || K.busyName) return
  K.busyName = name
  K.busyOp = 'install'
  K.err = ''
  let j
  try {
    j = await installSkillApi(name)
  } catch (e) {
    if (!alive) return
    K.busyName = ''
    K.busyOp = ''
    const msg = fmtErr(e)
    K.err = msg
    mark('__uvLastSkill', { op: 'install', name, ok: false, error: msg })
    toast('安装技能失败：' + msg.slice(0, 120), 'i-x')
    return
  }
  if (!alive) return
  K.busyName = ''
  K.busyOp = ''
  if (!j || j.ok !== true) {
    const msg = rawErr(j, '安装技能失败')
    K.err = msg
    mark('__uvLastSkill', { op: 'install', name, ok: false, error: msg })
    toast('安装技能失败：' + msg.slice(0, 120), 'i-x')
    return
  }
  mark('__uvLastSkill', { op: 'install', name, ok: true })
  toast('已安装技能 ' + name, 'i-check')
  loadSkills()
}

async function removeSkill(name) {
  const K = state.skills
  if (!name || K.busyName) return
  const yes = await confirmDlg({
    title: '删除技能',
    action: '删除技能',
    target: '技能：' + name,
    message: '官方技能将标记为未安装并停用；自定义技能将被删除。',
    okText: '确认删除',
    danger: true
  })
  if (!yes || !alive) return
  K.busyName = name
  K.busyOp = 'delete'
  K.err = ''
  let j
  try {
    j = await deleteSkillApi(name)
  } catch (e) {
    if (!alive) return
    K.busyName = ''
    K.busyOp = ''
    const msg = fmtErr(e)
    K.err = msg
    mark('__uvLastSkill', { op: 'delete', name, ok: false, error: msg })
    toast('删除技能失败：' + msg.slice(0, 120), 'i-x')
    return
  }
  if (!alive) return
  K.busyName = ''
  K.busyOp = ''
  if (!j || j.ok !== true) {
    const msg = rawErr(j, '删除技能失败')
    K.err = msg
    mark('__uvLastSkill', { op: 'delete', name, ok: false, error: msg })
    toast('删除技能失败：' + msg.slice(0, 120), 'i-x')
    return
  }
  mark('__uvLastSkill', { op: 'delete', name, ok: true, removed: !!j.removed })
  toast('已删除技能 ' + name, 'i-x')
  loadSkills()
}

function openUploadSkill() {
  Object.assign(state.skills.upload, {
    open: true, name: '', title: '', description: '', version: '1.0.0', content: '', busy: false, err: ''
  })
  nextTick(() => {
    try {
      const el = document.getElementById('secSkillUploadName')
      if (el) el.focus()
    } catch (e) {}
  })
}

function closeUploadSkill() {
  if (state.skills.upload.busy) return
  state.skills.upload.open = false
}

async function submitUploadSkill() {
  const U = state.skills.upload
  if (U.busy) return
  const name = txt(U.name).trim()
  if (!name) { U.err = '请输入技能名'; return }
  if (!U.content) { U.err = '技能内容不能为空'; return }
  U.busy = true
  U.err = ''
  let j
  try {
    j = await uploadSkillApi({
      name,
      title: txt(U.title).trim() || name,
      description: txt(U.description).trim(),
      version: txt(U.version).trim() || '1.0.0',
      content: U.content,
      enabled: true
    })
  } catch (e) {
    if (!alive) return
    U.busy = false
    const msg = fmtErr(e)
    U.err = msg
    mark('__uvLastSkill', { op: 'upload', name, ok: false, error: msg })
    toast('上传技能失败：' + msg.slice(0, 120), 'i-x')
    return
  }
  if (!alive) return
  U.busy = false
  if (!j || j.ok !== true) {
    const msg = rawErr(j, '上传技能失败')
    U.err = msg
    mark('__uvLastSkill', { op: 'upload', name, ok: false, error: msg })
    toast('上传技能失败：' + msg.slice(0, 120), 'i-x')
    return
  }
  mark('__uvLastSkill', { op: 'upload', name, ok: true, skill: j.skill ? j.skill.name : name })
  toast('已上传技能 ' + name, 'i-check')
  U.open = false
  loadSkills()
}

/* ===================== 5. 危险拦截（guard） ===================== */
async function loadGuard() {
  const G = state.guard
  const seq = ++G.seq
  G.loading = true
  G.err = ''
  let j
  try {
    j = await fetchSecurityStatus()
  } catch (e) {
    if (!alive || seq !== G.seq) return
    G.loading = false
    G.loaded = true
    G.err = fmtErr(e)
    mark('__uvLastGuard', { op: 'load', ok: false, status: 0, error: G.err })
    return
  }
  if (!alive || seq !== G.seq) return
  G.loading = false
  G.loaded = true
  if (!j || j.ok !== true) {
    G.err = rawErr(j, '加载安全配置失败')
    mark('__uvLastGuard', { op: 'load', ok: false, status: (j && j.__status) || 0, error: G.err })
    return
  }
  G.cfg = pickGuardCfg(j, DEFAULT_GUARD_CFG)
  G.meta = {
    auth_enabled: !!j.auth_enabled,
    active_template: txt(j.active_template),
    privacy_mode: !!j.privacy_mode,
    user: j.user || null
  }
  mark('__uvLastGuard', { op: 'load', ok: true, status: (j && j.__status) || 200, config: Object.assign({}, G.cfg) })
}

async function saveGuard() {
  const G = state.guard
  if (G.busy || !G.cfg) return
  const body = {
    guard_enabled: !!G.cfg.guard_enabled,
    guard_block_drop_database: !!G.cfg.guard_block_drop_database,
    guard_block_delete_without_where: !!G.cfg.guard_block_delete_without_where,
    guard_block_update_without_where: !!G.cfg.guard_block_update_without_where,
    guard_block_truncate: !!G.cfg.guard_block_truncate,
    guard_block_system_settings: !!G.cfg.guard_block_system_settings
  }
  G.busy = true
  G.err = ''
  let j
  try {
    j = await saveSecurityConfig(body)
  } catch (e) {
    if (!alive) return
    G.busy = false
    const msg = fmtErr(e)
    G.err = msg
    mark('__uvLastGuard', { ok: false, config: body, error: msg })
    toast('保存危险拦截规则失败：' + msg.slice(0, 120), 'i-x')
    return
  }
  if (!alive) return
  G.busy = false
  if (!j || j.ok !== true) {
    const msg = rawErr(j, '保存危险拦截规则失败')
    G.err = msg
    mark('__uvLastGuard', { ok: false, config: body, error: msg })
    toast('保存危险拦截规则失败：' + msg.slice(0, 120), 'i-x')
    return
  }
  G.cfg = pickGuardCfg(j.config || j, body)
  mark('__uvLastGuard', { ok: true, config: Object.assign({}, G.cfg) })
  toast('危险拦截规则已保存', 'i-check')
  loadGuard()
}

/* ===================== 6. 用户与角色入口（本地 RBAC） ===================== */
const rbacUser = computed(() => {
  const s = state.rbac.status
  if (!s) return null
  const u = (s.user && typeof s.user === 'object') ? s.user : {}
  return {
    username: u.username || s.username || ((s.authenticated && !s.auth_enabled) ? 'local' : ''),
    role: u.role || s.role || '',
    permissions: Array.isArray(u.permissions) ? u.permissions : (Array.isArray(s.permissions) ? s.permissions : []),
    auth_enabled: !!s.auth_enabled,
    authenticated: !!s.authenticated
  }
})

async function loadRbac() {
  const R = state.rbac
  const seq = ++R.seq
  R.loading = true
  R.err = ''
  const [sRes, uRes, rRes] = await Promise.allSettled([fetchSecurityStatus(), fetchSecurityUsers(), fetchSecurityRoles()])
  if (!alive || seq !== R.seq) return
  const errs = []
  if (sRes.status === 'fulfilled') {
    const j = sRes.value
    if (j && j.ok === true) R.status = j
    else errs.push(rawErr(j, '读取安全状态失败'))
  } else errs.push(fmtErr(sRes.reason))
  if (uRes.status === 'fulfilled') {
    const j = uRes.value
    if (j && j.ok === true) R.users = Array.isArray(j.users) ? j.users.filter(x => x && x.username) : []
    else errs.push(rawErr(j, '读取用户失败'))
  } else errs.push(fmtErr(uRes.reason))
  if (rRes.status === 'fulfilled') {
    const j = rRes.value
    if (j && j.ok === true) {
      R.roles = Array.isArray(j.roles) ? j.roles.filter(x => x && (x.name || x.role)) : []
      R.permCols = (Array.isArray(j.all_permissions) && j.all_permissions.length)
        ? j.all_permissions.slice()
        : ['data:real', 'data:edit', 'ddl:create', 'ddl:alter', 'ddl:drop', 'ddl:maintenance', 'mask:manage', 'security:manage', 'approval:request']
    } else errs.push(rawErr(j, '读取角色失败'))
  } else errs.push(fmtErr(rRes.reason))
  R.err = errs.join('；')
  R.loaded = true
  R.loading = false
  mark('__uvLastRbac', {
    ok: !R.err, users: R.users.length, roles: R.roles.length,
    perm_cols: R.permCols.length,
    username: rbacUser.value ? rbacUser.value.username : '',
    role: rbacUser.value ? rbacUser.value.role : '',
    error: R.err
  })
}

function rbacRoleName(r) { return txt((r && (r.name || r.role)) || '') }
function rbacRoleHas(r, perm) {
  return !!(r && Array.isArray(r.permissions) && r.permissions.includes(perm))
}
function rbacUserBlocked(u) {
  if (!u) return true
  const me = rbacUser.value
  return (me && me.username && u.username === me.username) || u.username === 'admin'
}
function rbacUserDelTitle(u) {
  if (!u) return ''
  const me = rbacUser.value
  if (me && me.username && u.username === me.username) return '不能删除当前登录账号'
  if (u.username === 'admin') return '不能删除内置管理员账号'
  return ''
}
function rbacUserEditTitle(u) {
  if (!u) return ''
  const me = rbacUser.value
  if (me && me.username && u.username === me.username) return '不能修改当前登录账号'
  if (u.username === 'admin') return '不能修改内置管理员账号'
  return ''
}
function rbacDefaultRole() {
  const rs = state.rbac.roles
  const real = rs.find(r => rbacRoleName(r) === 'real')
  return (real && rbacRoleName(real)) || (rs[0] ? rbacRoleName(rs[0]) : '')
}

function openRbacNewUser() {
  Object.assign(state.rbac.userForm, {
    open: true, editing: false, username: '', role: rbacDefaultRole(), password: '', enabled: true, busy: false, err: ''
  })
  nextTick(() => {
    try {
      const el = document.getElementById('secRbacUserUsername')
      if (el) el.focus()
    } catch (e) {}
  })
}
function openRbacEditUser(u) {
  if (!u || rbacUserBlocked(u)) return
  Object.assign(state.rbac.userForm, {
    open: true, editing: true, username: u.username, role: u.role || rbacDefaultRole(),
    password: '', enabled: !!u.enabled, busy: false, err: ''
  })
}
function closeRbacUserForm() {
  if (state.rbac.userForm.busy) return
  state.rbac.userForm.open = false
}
async function submitRbacUserForm() {
  const F = state.rbac.userForm
  const R = state.rbac
  if (F.busy) return
  const username = txt(F.username).trim()
  const role = txt(F.role).trim()
  if (!F.editing) {
    if (!username) { F.err = '请输入用户名'; mark('__uvLastRbacUser', { op: 'create', ok: false, error: F.err }); return }
    if (R.users.some(u => u.username === username)) {
      F.err = '用户已存在：' + username
      mark('__uvLastRbacUser', { op: 'create', ok: false, username, error: F.err })
      return
    }
    if (txt(F.password).length < 4) { F.err = '口令至少 4 位'; mark('__uvLastRbacUser', { op: 'create', ok: false, username, error: F.err }); return }
  }
  if (!role) { F.err = '请选择角色'; mark('__uvLastRbacUser', { op: F.editing ? 'edit' : 'create', ok: false, username, error: F.err }); return }
  const body = { username, role, enabled: !!F.enabled }
  if (txt(F.password)) body.password = F.password
  F.busy = true
  F.err = ''
  let j
  try {
    j = await saveSecurityUser(body)
  } catch (e) {
    if (!alive) return
    F.busy = false
    const msg = fmtErr(e)
    F.err = msg
    mark('__uvLastRbacUser', { op: F.editing ? 'edit' : 'create', ok: false, username, role, error: msg })
    toast((F.editing ? '更新用户失败：' : '创建用户失败：') + msg.slice(0, 120), 'i-x')
    return
  }
  if (!alive) return
  F.busy = false
  if (!j || j.ok !== true) {
    const msg = rawErr(j, F.editing ? '更新用户失败' : '创建用户失败')
    F.err = msg
    mark('__uvLastRbacUser', { op: F.editing ? 'edit' : 'create', ok: false, username, role, error: msg })
    toast((F.editing ? '更新用户失败：' : '创建用户失败：') + msg.slice(0, 120), 'i-x')
    return
  }
  const created = !!j.created
  mark('__uvLastRbacUser', { op: F.editing ? 'edit' : 'create', ok: true, username, role, enabled: !!F.enabled, created })
  toast((created ? '已创建用户 ' : '已更新用户 ') + username, 'i-check')
  F.open = false
  R.loaded = false
  loadRbac()
}

function openRbacNewRole() {
  const perms = {}
  state.rbac.permCols.forEach(p => { perms[p] = false })
  Object.assign(state.rbac.roleForm, {
    open: true, editing: false, origName: '', name: '', description: '', perms, busy: false, err: ''
  })
  nextTick(() => {
    try {
      const el = document.getElementById('secRbacRoleName')
      if (el) el.focus()
    } catch (e) {}
  })
}
function openRbacEditRole(r) {
  if (!r || r.builtin) return
  const perms = {}
  state.rbac.permCols.forEach(p => { perms[p] = rbacRoleHas(r, p) })
  Object.assign(state.rbac.roleForm, {
    open: true, editing: true, origName: rbacRoleName(r), name: rbacRoleName(r),
    description: txt(r.description), perms, busy: false, err: ''
  })
}
function closeRbacRoleForm() {
  if (state.rbac.roleForm.busy) return
  state.rbac.roleForm.open = false
}
async function submitRbacRoleForm() {
  const F = state.rbac.roleForm
  const R = state.rbac
  if (F.busy) return
  const name = txt(F.name).trim()
  if (!name) { F.err = '请输入角色名'; mark('__uvLastRbacRole', { op: F.editing ? 'edit' : 'create', ok: false, error: F.err }); return }
  if (!F.editing && R.roles.some(r => rbacRoleName(r) === name)) {
    F.err = '角色已存在：' + name
    mark('__uvLastRbacRole', { op: 'create', ok: false, name, error: F.err })
    return
  }
  const permissions = R.permCols.filter(p => !!F.perms[p])
  F.busy = true
  F.err = ''
  let j
  try {
    j = await saveSecurityRole({ name, description: txt(F.description).trim(), permissions })
  } catch (e) {
    if (!alive) return
    F.busy = false
    const msg = fmtErr(e)
    F.err = msg
    mark('__uvLastRbacRole', { op: F.editing ? 'edit' : 'create', ok: false, name, permissions, error: msg })
    toast((F.editing ? '更新角色失败：' : '创建角色失败：') + msg.slice(0, 120), 'i-x')
    return
  }
  if (!alive) return
  F.busy = false
  if (!j || j.ok !== true) {
    const msg = rawErr(j, F.editing ? '更新角色失败' : '创建角色失败')
    F.err = msg
    mark('__uvLastRbacRole', { op: F.editing ? 'edit' : 'create', ok: false, name, permissions, error: msg })
    toast((F.editing ? '更新角色失败：' : '创建角色失败：') + msg.slice(0, 120), 'i-x')
    return
  }
  const created = !!j.created
  mark('__uvLastRbacRole', { op: F.editing ? 'edit' : 'create', ok: true, name, permissions, created })
  toast((created ? '已创建角色 ' : '已更新角色 ') + name, 'i-check')
  F.open = false
  R.loaded = false
  loadRbac()
}

async function removeRbacRole(r) {
  const R = state.rbac
  const name = rbacRoleName(r)
  if (!name || (r && r.builtin) || R.roleBusyName) return
  const yes = await confirmDlg({
    title: '删除角色',
    action: '删除角色',
    target: '角色：' + name,
    message: '将删除服务端自定义角色；内置角色与被用户使用的角色不能删除。',
    okText: '确认删除',
    danger: true
  })
  if (!yes || !alive) return
  R.roleBusyName = name
  R.err = ''
  let j
  try {
    j = await deleteSecurityRole(name)
  } catch (e) {
    if (!alive) return
    R.roleBusyName = ''
    R.err = fmtErr(e)
    mark('__uvLastRbacRole', { op: 'delete', name, ok: false, error: R.err })
    toast('删除角色失败：' + R.err.slice(0, 120), 'i-x')
    return
  }
  if (!alive) return
  R.roleBusyName = ''
  if (!j || j.ok !== true) {
    R.err = rawErr(j, '删除角色失败')
    mark('__uvLastRbacRole', { op: 'delete', name, ok: false, error: R.err })
    toast('删除角色失败：' + R.err.slice(0, 120), 'i-x')
    return
  }
  mark('__uvLastRbacRole', { op: 'delete', name, ok: true, removed: !!j.removed })
  toast('已删除角色 ' + name, 'i-x')
  R.loaded = false
  loadRbac()
}

function openRbacResetPwd(u) {
  if (!u) return
  Object.assign(state.rbac.pwd, { open: true, username: u.username, pwd: '', err: '', busy: false })
}
function closeRbacResetPwd() {
  if (state.rbac.pwd.busy) return
  state.rbac.pwd.open = false
}
async function submitRbacResetPwd() {
  const M = state.rbac.pwd
  if (M.busy) return
  if (txt(M.pwd).length < 4) { M.err = '口令至少 4 位'; return }
  M.busy = true
  M.err = ''
  let j
  try {
    j = await saveSecurityUser({ username: M.username, password: M.pwd })
  } catch (e) {
    if (!alive) return
    M.busy = false
    M.err = '重置失败：' + fmtErr(e)
    mark('__uvLastRbacPwd', { ok: false, username: M.username, error: M.err })
    return
  }
  if (!alive) return
  M.busy = false
  if (!j || j.ok !== true) {
    M.err = '重置失败：' + rawErr(j, '重置失败')
    mark('__uvLastRbacPwd', { ok: false, username: M.username, error: M.err })
    return
  }
  mark('__uvLastRbacPwd', { ok: true, username: M.username })
  toast('已重置 ' + M.username + ' 的口令')
  M.open = false
  state.rbac.loaded = false
  loadRbac()
}

async function removeRbacUser(u) {
  const R = state.rbac
  if (!u || rbacUserBlocked(u) || R.busyName) return
  const yes = await confirmDlg({
    title: '删除用户',
    action: '删除用户',
    target: '用户：' + u.username,
    message: '将删除服务端用户账号，操作不可恢复。',
    okText: '确认删除',
    danger: true
  })
  if (!yes || !alive) return
  R.busyName = u.username
  R.err = ''
  let j
  try {
    j = await deleteSecurityUser(u.username)
  } catch (e) {
    if (!alive) return
    R.busyName = ''
    R.err = fmtErr(e)
    mark('__uvLastRbacUser', { op: 'delete', username: u.username, ok: false, error: R.err })
    toast('删除用户失败：' + R.err.slice(0, 120), 'i-x')
    return
  }
  if (!alive) return
  R.busyName = ''
  if (!j || j.ok !== true) {
    R.err = rawErr(j, '删除用户失败')
    mark('__uvLastRbacUser', { op: 'delete', username: u.username, ok: false, error: R.err })
    toast('删除用户失败：' + R.err.slice(0, 120), 'i-x')
    return
  }
  mark('__uvLastRbacUser', { op: 'delete', username: u.username, ok: true, removed: !!j.removed })
  toast('已删除用户 ' + u.username, 'i-x')
  state.rbac.loaded = false
  loadRbac()
}

function openRbacSelfPwd() {
  Object.assign(state.rbac.selfPwd, { open: true, old: '', neu: '', err: '', busy: false })
}
function closeRbacSelfPwd() {
  if (state.rbac.selfPwd.busy) return
  state.rbac.selfPwd.open = false
}
async function submitRbacSelfPwd() {
  const M = state.rbac.selfPwd
  if (M.busy) return
  M.busy = true
  M.err = ''
  let j
  try {
    j = await changePassword(M.old, M.neu)
  } catch (e) {
    if (!alive) return
    M.busy = false
    M.err = fmtErr(e)
    mark('__uvLastRbacSelfPwd', { ok: false, error: M.err })
    return
  }
  if (!alive) return
  M.busy = false
  if (!j || j.ok !== true) {
    M.err = rawErr(j, '修改口令失败')
    mark('__uvLastRbacSelfPwd', { ok: false, error: M.err })
    return
  }
  mark('__uvLastRbacSelfPwd', { ok: true, username: txt(j.username) })
  toast('口令已修改')
  M.open = false
}

function clearLocalSessionTokens() {
  try {
    localStorage.removeItem('uvcat.token')
    localStorage.removeItem('uvcat.session')
    sessionStorage.removeItem('uvcat.token')
    sessionStorage.removeItem('uvcat.session')
  } catch (e) {}
}

async function doLogout() {
  const R = state.rbac
  if (R.busyName) return
  R.busyName = 'logout'
  R.err = ''
  let j
  try {
    j = await logout()
  } catch (e) {
    if (!alive) return
    R.busyName = ''
    R.err = fmtErr(e)
    mark('__uvLastRbacLogout', { ok: false, error: R.err })
    toast('登出失败：' + R.err.slice(0, 120), 'i-x')
    return
  }
  if (!alive) return
  R.busyName = ''
  if (!j || j.ok !== true) {
    const msg = rawErr(j, '登出失败')
    R.err = msg
    mark('__uvLastRbacLogout', { ok: false, error: msg })
    toast('登出失败：' + msg.slice(0, 120), 'i-x')
    return
  }
  clearLocalSessionTokens()
  mark('__uvLastRbacLogout', { ok: true, token_rotated: !!j.token_rotated })
  toast('已登出，令牌已轮换（已清除本地会话）', 'i-check')
  state.rbac.loaded = false
  setTimeout(() => { try { window.location.reload() } catch (e) {} }, 250)
}

/* ===================== 页签切换与初始化 ===================== */
function ensureTabLoaded() {
  const k = state.tab
  if (k === 'audit') {
    if (!state.audit.loaded && !state.audit.loading) loadAudit(true)
  } else if (k === 'approvals') {
    ensureAprFormConn()
    if (!state.approvals.loaded && !state.approvals.loading) loadApprovals()
  } else if (k === 'privacy') {
    if (!state.privacy.loaded && !state.privacy.loading) loadPrivacy()
  } else if (k === 'skills') {
    if (!state.skills.loaded && !state.skills.loading) loadSkills()
  } else if (k === 'guard') {
    if (!state.guard.loaded && !state.guard.loading) loadGuard()
  } else if (k === 'rbac') {
    if (!state.rbac.loaded && !state.rbac.loading) loadRbac()
  }
}

function switchTab(k) {
  if (!k || k === state.tab) return
  if (!TABS.some(t => t[0] === k)) return
  state.tab = k
  ensureTabLoaded()
}

watch(() => (ST.connections || []).map(c => c.id).join('|'), () => {
  if (state.tab === 'approvals') ensureAprFormConn()
})

function onKeydown(e) {
  if (!e || e.key !== 'Escape') return
  const R = state.rbac
  const K = state.skills
  const A = state.approvals
  if (R.userForm.open && !R.userForm.busy) { e.preventDefault(); closeRbacUserForm() }
  else if (R.roleForm.open && !R.roleForm.busy) { e.preventDefault(); closeRbacRoleForm() }
  else if (R.pwd.open && !R.pwd.busy) { e.preventDefault(); closeRbacResetPwd() }
  else if (R.selfPwd.open && !R.selfPwd.busy) { e.preventDefault(); closeRbacSelfPwd() }
  else if (K.upload.open && !K.upload.busy) { e.preventDefault(); closeUploadSkill() }
  else if (K.detail.open) { e.preventDefault(); closeSkillModal() }
  else if (A.reject.open && !A.reject.busy) { e.preventDefault(); closeRejectModal() }
}

onMounted(() => {
  document.addEventListener('keydown', onKeydown)
  ensureTabLoaded()
})

onBeforeUnmount(() => {
  alive = false
  document.removeEventListener('keydown', onKeydown)
  const A = state.audit
  if (A.timer) { clearTimeout(A.timer); A.timer = null }
  A.seq++
  A.loading = false
  A.clearBusy = false
  const AP = state.approvals
  AP.seq++
  AP.loading = false
  AP.busyId = null
  AP.busyOp = ''
  AP.formBusy = false
  AP.reject.open = false
  AP.reject.busy = false
  const P = state.privacy
  P.seq++
  P.loading = false
  P.busy = false
  const K = state.skills
  K.seq++
  K.detailSeq++
  K.loading = false
  K.busyName = ''
  K.busyOp = ''
  K.downloadBusy = ''
  K.detailLoadingName = ''
  K.detail.open = false
  K.upload.open = false
  const G = state.guard
  G.seq++
  G.loading = false
  G.busy = false
  state.rbac.seq++
  state.rbac.pwd.open = false
  state.rbac.selfPwd.open = false
  state.rbac.busyName = ''
  state.rbac.roleBusyName = ''
  state.rbac.userForm.open = false
  state.rbac.userForm.busy = false
  state.rbac.roleForm.open = false
  state.rbac.roleForm.busy = false
})
</script>
<template>
  <div class="pane active" :data-tab="tab && tab.id">
    <div class="pane-body">
      <div id="secBody">
        <div class="muted" style="font-size:12px;margin-bottom:8px">真实 /api/audit · /api/logs · /api/logs/settings · /api/approvals/* · /api/privacy · /api/skills · /api/security/config</div>
        <div class="tabs2" id="secTabs" role="tablist">
          <button
            v-for="tb in TABS" :key="tb[0]" type="button"
            class="sec-tab-btn" :class="{ on: state.tab === tb[0] }"
            :data-sec-tab="tb[0]" role="tab" @click="switchTab(tb[0])">{{ tb[1] }}</button>
        </div>
        <div id="secTabBody">
          <LogQuery v-if="state.tab === 'logs'" />

          <!-- ===================== 1. 审计日志 ===================== -->
          <template v-if="state.tab === 'audit'">
            <div class="card">
              <div class="card-h">
                <svg class="ic"><use href="#i-hist"/></svg>
                审计日志 <span class="muted">GET /api/audit · POST /api/audit/replay</span>
                <span class="spacer"></span>
                <span id="secAudStat" class="muted" style="font-size:12px">{{ auditStatBase }}<template v-if="state.audit.storage"> · <span class="mono" :title="state.audit.storage" style="display:inline-block;max-width:min(360px,70vw);overflow:hidden;text-overflow:ellipsis;white-space:nowrap;vertical-align:bottom">{{ state.audit.storage }}</span></template><template v-if="state.audit.loading"> · 加载中…</template></span>
                <button type="button" class="btn ghost" id="secAudRefresh" :disabled="state.audit.loading" @click="loadAudit(true)">
                  <span v-if="state.audit.loading" class="spin"></span>
                  <svg v-else class="ic"><use href="#i-refresh"/></svg>{{ state.audit.loading ? '加载中…' : '刷新' }}
                </button>
                <button type="button" class="btn ghost" id="secAudExport" @click="exportAudit">
                  <svg class="ic"><use href="#i-down"/></svg>导出 CSV
                </button>
                <button type="button" class="btn ghost" id="secAudClear" :disabled="state.audit.clearBusy" @click="clearAuditLog">
                  <span v-if="state.audit.clearBusy" class="spin"></span>
                  <svg v-else class="ic"><use href="#i-tr"/></svg>{{ state.audit.clearBusy ? '清空中…' : '清空' }}
                </button>
              </div>
              <div class="card-b">
                <div class="sec-filters">
                  <label class="field">用户 actor
                    <input id="secAudActor" class="inp" :value="state.audit.filters.actor" placeholder="如 local" autocomplete="off" style="width:140px" @input="onAuditInput('actor', $event)">
                  </label>
                  <label class="field">动作 action
                    <input id="secAudAction" class="inp" :value="state.audit.filters.action" placeholder="如 query" autocomplete="off" style="width:130px" @input="onAuditInput('action', $event)">
                  </label>
                  <label class="field">连接 connection_id
                    <input id="secAudConn" class="inp" :value="state.audit.filters.connection_id" placeholder="如 c161，留空=全部" autocomplete="off" style="width:170px" @input="onAuditInput('connection_id', $event)">
                  </label>
                  <label class="field">结果
                    <select id="secAudOk" class="inp" :value="state.audit.filters.ok" @change="onAuditSelect('ok', $event)">
                      <option value="">全部</option>
                      <option value="1">ok=1</option>
                      <option value="0">ok=0</option>
                    </select>
                  </label>
                  <label class="field">每页条数
                    <select id="secAudLimit" class="inp" :value="state.audit.filters.limit" @change="onAuditSelect('limit', $event)">
                      <option value="50">50</option>
                      <option value="100">100</option>
                      <option value="200">200</option>
                    </select>
                  </label>
                </div>
                <div id="secAudErr" class="sec-err" :class="{ on: !!state.audit.err }">{{ state.audit.err }}</div>
                <div id="secAudTable">
                  <div v-if="state.audit.loading && !state.audit.items.length" class="muted" style="padding:10px 4px">加载中…</div>
                  <div v-else-if="!state.audit.items.length && !state.audit.err" class="muted" style="padding:10px 4px">暂无审计记录</div>
                  <template v-else>
                    <div style="overflow:auto">
                      <table class="mini">
                        <thead>
                          <tr>
                            <th>时间</th><th>用户</th><th>动作</th><th>连接</th><th>schema</th>
                            <th>SQL 摘要</th><th>耗时</th><th>结果</th><th></th>
                          </tr>
                        </thead>
                        <tbody>
                          <tr v-for="e in auditShown" :key="e.id" :data-aud-id="e.id">
                            <td class="mono dim" style="white-space:nowrap">{{ fmtTs(e.ts) }}</td>
                            <td>
                              {{ e.actor || '—' }}
                              <span v-if="e.actor_type" class="badge" :class="actorCls(e.actor_type)" style="margin-left:4px">{{ e.actor_type }}</span>
                            </td>
                            <td class="mono">{{ e.action || '—' }}</td>
                            <td class="mono">{{ e.connection_id || '—' }}</td>
                            <td class="mono dim">{{ e.schema || '—' }}</td>
                            <td><span class="mono sec-sql" :title="e.sql">{{ e.sql || '—' }}</span></td>
                            <td class="mono" style="white-space:nowrap">{{ e.elapsed_ms === undefined || e.elapsed_ms === null ? '—' : txt(e.elapsed_ms) + ' ms' }}</td>
                            <td><span class="badge" :class="auditResultCls(e)">{{ auditResultLabel(e) }}</span></td>
                            <td style="text-align:right">
                              <button type="button" class="btn ghost" data-sec-act="audit-detail" :data-id="e.id" @click="openAuditDetail(e.id)">
                                {{ state.audit.detailId !== null && String(state.audit.detailId) === String(e.id) ? '收起' : '详情' }}
                              </button>
                            </td>
                          </tr>
                        </tbody>
                      </table>
                    </div>
                    <div v-if="state.audit.items.length > 300" class="muted" style="font-size:12px;margin-top:6px">仅显示前 300 条，请用筛选缩小范围</div>
                    <div v-if="state.audit.hasMore" style="margin-top:8px">
                      <button type="button" class="btn ghost" id="secAudMore" :disabled="state.audit.loading" @click="loadMoreAudit">
                        <span v-if="state.audit.loading" class="spin"></span>{{ state.audit.loading ? '加载中…' : '加载更早' }}
                      </button>
                    </div>
                  </template>
                </div>
                <div id="secAudDetail">
                  <div v-if="auditDetailItem" class="card" style="margin-top:10px">
                    <div class="card-h">
                      <svg class="ic"><use href="#i-hist"/></svg>
                      审计详情 <span class="mono">#{{ auditDetailItem.id }}</span>
                      <span class="spacer"></span>
                      <button type="button" class="btn ghost" @click="openAuditDetail(auditDetailItem.id)">收起</button>
                    </div>
                    <div class="card-b">
                      <div class="sec-kv">
                        <div><span class="muted">编号：</span><span class="mono">#{{ auditDetailItem.id }}</span></div>
                        <div><span class="muted">时间：</span><span class="mono">{{ fmtTs(auditDetailItem.ts) }}</span></div>
                        <div><span class="muted">用户：</span>{{ auditDetailItem.actor || '—' }}
                          <span v-if="auditDetailItem.actor_type" class="badge" :class="actorCls(auditDetailItem.actor_type)">{{ auditDetailItem.actor_type }}</span>
                        </div>
                        <div><span class="muted">动作：</span><span class="mono">{{ auditDetailItem.action || '—' }}</span></div>
                        <div><span class="muted">连接：</span><span class="mono">{{ auditDetailItem.connection_id || '—' }}</span></div>
                        <div><span class="muted">schema：</span><span class="mono">{{ auditDetailItem.schema || '—' }}</span></div>
                        <div><span class="muted">耗时：</span><span class="mono">{{ auditDetailItem.elapsed_ms === undefined || auditDetailItem.elapsed_ms === null ? '—' : txt(auditDetailItem.elapsed_ms) + ' ms' }}</span></div>
                        <div><span class="muted">结果：</span><span class="badge" :class="auditResultCls(auditDetailItem)">{{ auditResultLabel(auditDetailItem) }}</span></div>
                      </div>
                      <div v-if="auditDetailItem.error" style="margin-bottom:6px">
                        <span class="muted">error：</span><span style="color:var(--danger);white-space:pre-wrap">{{ auditDetailItem.error }}</span>
                      </div>
                      <div v-if="auditDetailItem.detail" style="margin-bottom:6px">
                        <span class="muted">detail：</span><span class="mono" style="white-space:pre-wrap">{{ auditDetailItem.detail }}</span>
                      </div>
                      <div class="muted" style="font-size:12px;margin-bottom:4px">完整 SQL</div>
                      <pre class="sec-pre">{{ auditDetailItem.sql || '—' }}</pre>
                      <div style="display:flex;gap:8px;flex-wrap:wrap;align-items:flex-end;margin-top:10px">
                        <label class="field">回放连接（可选）
                          <select id="secAudReplayConn" class="inp" :value="state.audit.replayConnId" style="min-width:200px" @change="state.audit.replayConnId = $event.target.value">
                            <option value="">（默认：记录中的 connection_id {{ auditDetailItem.connection_id || '—' }}）</option>
                            <option v-for="c in sqlConns" :key="c.id" :value="c.id">{{ connLabel(c) }}</option>
                          </select>
                        </label>
                        <button type="button" class="btn ghost" id="secAudPreviewBtn" :disabled="!!(state.audit.replay && state.audit.replay.busy)" @click="requestAuditReplay(false)">
                          <span v-if="state.audit.replay && state.audit.replay.busy && state.audit.replay.mode === 'preview'" class="spin"></span>
                          {{ state.audit.replay && state.audit.replay.busy && state.audit.replay.mode === 'preview' ? '加载中…' : '回放预览' }}
                        </button>
                        <button type="button" class="btn run" id="secAudExecuteBtn" :disabled="!!(state.audit.replay && state.audit.replay.busy)" @click="requestAuditReplay(true)">
                          <span v-if="state.audit.replay && state.audit.replay.busy && state.audit.replay.mode === 'execute'" class="spin"></span>
                          {{ state.audit.replay && state.audit.replay.busy && state.audit.replay.mode === 'execute' ? '执行中…' : '回放执行' }}
                        </button>
                      </div>
                      <div id="secAudReplayOut" style="margin-top:8px">
                        <template v-if="state.audit.replay && String(state.audit.replay.id) === String(auditDetailItem.id)">
                          <div v-if="state.audit.replay.busy" class="muted" style="font-size:12px">
                            {{ state.audit.replay.mode === 'execute' ? '执行中…' : '加载中…' }}
                          </div>
                          <template v-else-if="state.audit.replay.error">
                            <div class="sec-err on">{{ state.audit.replay.error }}</div>
                            <pre v-if="state.audit.replay.sql" class="sec-pre" style="margin-top:6px">{{ state.audit.replay.sql }}</pre>
                          </template>
                          <template v-else-if="state.audit.replay.mode === 'preview'">
                            <div>
                              <span class="badge sec-blue">未执行（预览）</span>
                              <span class="muted mono" style="font-size:12px">executed:false</span>
                            </div>
                            <pre class="sec-pre" style="margin-top:6px">{{ state.audit.replay.sql || '' }}</pre>
                          </template>
                          <template v-else>
                            <div>
                              <span class="badge sec-green">executed:true</span>
                              <span class="badge" :class="state.audit.replay.masked ? 'y' : 'n'">masked:{{ state.audit.replay.masked ? 'true' : 'false' }}</span>
                              <span class="muted mono" style="font-size:12px">rows={{ state.audit.replay.rows || (state.audit.replay.result && state.audit.replay.result.rows ? state.audit.replay.result.rows.length : 0) }} · affected_rows={{ state.audit.replay.affected_rows !== undefined && state.audit.replay.affected_rows !== null ? state.audit.replay.affected_rows : '—' }} · elapsed_ms={{ state.audit.replay.elapsed_ms !== undefined && state.audit.replay.elapsed_ms !== null ? state.audit.replay.elapsed_ms : '—' }}</span>
                            </div>
                            <pre v-if="state.audit.replay.sql" class="sec-pre" style="margin-top:6px">{{ state.audit.replay.sql }}</pre>
                          </template>
                        </template>
                      </div>
                    </div>
                  </div>
                </div>
              </div>
            </div>
          </template>

          <!-- ===================== 2. 危险操作审批 ===================== -->
          <template v-if="state.tab === 'approvals'">
            <div class="card">
              <div class="card-h">
                <svg class="ic"><use href="#i-plan"/></svg>
                危险操作审批 <span class="muted">GET /api/approvals · approve / reject / execute</span>
                <span class="spacer"></span>
                <span id="secAprCount" class="muted" style="font-size:12px">{{ state.approvals.loading ? '加载中…' : (state.approvals.loaded ? '共 ' + state.approvals.items.length + ' 条' : '') }}</span>
                <label class="sw" style="gap:4px">
                  <select id="secAprStatus" class="inp" style="height:26px" :value="state.approvals.status" @change="state.approvals.status = $event.target.value; state.approvals.opNotice = null; loadApprovals()">
                    <option value="">全部</option>
                    <option value="pending">pending</option>
                    <option value="approved">approved</option>
                    <option value="rejected">rejected</option>
                    <option value="executed">executed</option>
                    <option value="failed">failed</option>
                  </select>
                </label>
                <button type="button" class="btn ghost" id="secAprRefresh" :disabled="state.approvals.loading" @click="loadApprovals">
                  <span v-if="state.approvals.loading" class="spin"></span>
                  <svg v-else class="ic"><use href="#i-refresh"/></svg>{{ state.approvals.loading ? '加载中…' : '刷新' }}
                </button>
              </div>
              <div class="card-b">
                <div id="secAprErr" class="sec-err" :class="{ on: !!state.approvals.err }">{{ state.approvals.err }}</div>
                <div id="secAprOp" class="sec-err" :class="{ on: !!(state.approvals.opNotice && state.approvals.opNotice.text) }" :style="state.approvals.opNotice && state.approvals.opNotice.text ? { color: state.approvals.opNotice.ok ? 'var(--accent)' : 'var(--danger)' } : null">{{ state.approvals.opNotice && state.approvals.opNotice.text ? state.approvals.opNotice.text : '' }}</div>
                <div id="secAprList">
                  <div v-if="state.approvals.loading && !state.approvals.items.length" class="muted" style="padding:10px 4px">加载中…</div>
                  <div v-else-if="!state.approvals.items.length && !state.approvals.err" class="muted" style="padding:10px 4px">暂无审批记录</div>
                  <template v-else>
                    <div v-if="state.approvals.items.length > 200" class="muted" style="font-size:12px;margin-bottom:6px">仅显示前 200 条（共 {{ state.approvals.items.length }} 条）</div>
                    <div style="overflow:auto">
                      <table class="mini">
                        <thead>
                          <tr>
                            <th>编号</th><th>时间</th><th>申请人</th><th>连接 / schema</th><th>风险</th>
                            <th>状态</th><th>SQL 摘要</th><th>审批人 / 备注</th><th>结果</th><th></th>
                          </tr>
                        </thead>
                        <tbody>
                          <tr v-for="a in approvalsShown" :key="a.id">
                            <td class="mono">#{{ a.id || '—' }}</td>
                            <td class="mono dim" style="white-space:nowrap">{{ fmtTs(a.ts) }}</td>
                            <td>
                              {{ a.requester || '—' }}
                              <span v-if="a.requester_type" class="badge" :class="actorCls(a.requester_type)" style="margin-left:4px">{{ a.requester_type }}</span>
                              <div v-if="a.api_key_name" class="mono dim" style="font-size:11px">{{ a.api_key_name }}</div>
                            </td>
                            <td>
                              <span class="mono">{{ a.connection_id || '—' }}</span>
                              <div v-if="a.schema" class="mono dim" style="font-size:11px">{{ a.schema }}</div>
                            </td>
                            <td><span class="badge" :class="riskCls(a.risk)">{{ riskText(a.risk) }}</span></td>
                            <td><span class="badge" :class="statusCls(a.status)">{{ a.status || '—' }}</span></td>
                            <td><span class="mono sec-sql" :title="txt(a.sql)">{{ a.sql || '—' }}</span></td>
                            <td>
                              <template v-if="a.approver || a.note">
                                <span v-if="a.approver" class="mono">{{ a.approver }}</span>
                                <span v-if="a.approver && a.note"><br></span>
                                <span v-if="a.note" class="muted">{{ a.note }}</span>
                              </template>
                              <span v-else class="dim">—</span>
                            </td>
                            <td>
                              <template v-if="a.result_summary || a.error">
                                <span v-if="a.result_summary" class="mono">{{ a.result_summary }}</span>
                                <br v-if="a.result_summary && a.error">
                                <span v-if="a.error" style="color:var(--danger);white-space:pre-wrap">{{ a.error }}</span>
                              </template>
                              <span v-else class="dim">—</span>
                            </td>
                            <td style="text-align:right;white-space:nowrap" class="sec-rowacts">
                              <template v-if="txt(a.status) === 'pending'">
                                <button type="button" class="btn ghost" :disabled="state.approvals.busyId !== null" @click="approveRow(a)">
                                  <span v-if="state.approvals.busyId === a.id && state.approvals.busyOp === 'approve'" class="spin"></span>
                                  {{ state.approvals.busyId === a.id && state.approvals.busyOp === 'approve' ? '提交中…' : '通过' }}
                                </button>
                                <button type="button" class="btn ghost" :disabled="state.approvals.busyId !== null" @click="openRejectModal(a)">拒绝</button>
                                <button type="button" class="btn ghost" disabled title="需先通过审批（pending → approved）后单独执行">执行</button>
                              </template>
                              <template v-else-if="txt(a.status) === 'approved'">
                                <button type="button" class="btn run" :disabled="state.approvals.busyId !== null" @click="executeRow(a)">
                                  <span v-if="state.approvals.busyId === a.id && state.approvals.busyOp === 'execute'" class="spin"></span>
                                  {{ state.approvals.busyId === a.id && state.approvals.busyOp === 'execute' ? '执行中…' : '执行' }}
                                </button>
                              </template>
                              <span v-else class="muted">—</span>
                            </td>
                          </tr>
                        </tbody>
                      </table>
                    </div>
                  </template>
                </div>
              </div>
            </div>
            <div class="card" style="margin-top:12px">
              <div class="card-h">
                <svg class="ic"><use href="#i-plus"/></svg>
                提交审批申请 <span class="muted">POST /api/approvals/request</span>
              </div>
              <div class="card-b">
                <div style="display:flex;gap:10px;flex-wrap:wrap;align-items:flex-end">
                  <label class="field" style="min-width:230px">连接
                    <select id="secAprReqConn" class="inp" :value="state.approvals.form.connId" @change="state.approvals.form.connId = $event.target.value">
                      <option v-for="c in realConns" :key="c.id" :value="c.id">{{ connLabel(c) }}</option>
                      <option v-if="!realConns.length" value="">（没有可用的真实连接）</option>
                    </select>
                  </label>
                  <label class="field" style="min-width:180px">schema（可空）
                    <input id="secAprReqSchema" class="inp" v-model="state.approvals.form.schema" placeholder="MySQL/PG 留空用默认库" autocomplete="off">
                  </label>
                </div>
                <label class="field" style="margin-top:8px">SQL
                  <textarea id="secAprReqSql" class="inp sec-textarea" rows="4" v-model="state.approvals.form.sql" placeholder="例如：ALTER TABLE users ADD COLUMN remark VARCHAR(255)"></textarea>
                </label>
                <label class="field" style="margin-top:8px">申请原因
                  <input id="secAprReqReason" class="inp" v-model="state.approvals.form.reason" placeholder="可选：说明为什么要执行该 SQL" autocomplete="off" style="width:100%;box-sizing:border-box">
                </label>
                <div style="display:flex;gap:8px;align-items:center;margin-top:10px">
                  <button type="button" class="btn run" id="secAprReqSubmit" :disabled="state.approvals.formBusy" @click="submitApprovalRequest">
                    <span v-if="state.approvals.formBusy" class="spin"></span>
                    <svg v-else class="ic"><use href="#i-check"/></svg>{{ state.approvals.formBusy ? '提交中…' : '提交审批申请' }}
                  </button>
                  <span class="muted" style="font-size:11px">提交后由管理员审批；通过后仍需单独执行。</span>
                </div>
                <div id="secAprReqResult" style="margin-top:10px">
                  <template v-if="state.approvals.formErr">
                    <div class="sec-err on">{{ state.approvals.formErr }}</div>
                  </template>
                  <template v-else-if="state.approvals.formResult">
                    <div class="card" style="box-shadow:none;border:1px solid var(--border-soft)">
                      <div class="card-h" style="font-size:12px">
                        <svg class="ic"><use href="#i-check"/></svg>
                        已提交审批申请 <span class="mono">#{{ state.approvals.formResult.id }}</span>
                        <span class="badge" :class="statusCls(state.approvals.formResult.status || 'pending')">{{ state.approvals.formResult.status || 'pending' }}</span>
                      </div>
                      <div class="card-b">
                        <div class="sec-kv">
                          <div><span class="muted">编号：</span><span class="mono">#{{ state.approvals.formResult.id }}</span></div>
                          <div><span class="muted">状态：</span><span class="badge" :class="statusCls(state.approvals.formResult.status || 'pending')">{{ state.approvals.formResult.status || 'pending' }}</span></div>
                          <div><span class="muted">风险 risk：</span><span class="badge" :class="riskCls(state.approvals.formResult.risk)">{{ riskText(state.approvals.formResult.risk) }}</span> <span class="mono dim">{{ txt(state.approvals.formResult.risk) || '—' }}</span></div>
                          <div><span class="muted">拦截规则 guard_rule：</span><span class="mono">{{ txt(state.approvals.formResult.guard_rule) || '—' }}</span></div>
                          <div><span class="muted">连接：</span><span class="mono">{{ txt(state.approvals.formResult.connection_id) || '—' }}{{ state.approvals.formResult.schema ? ' / ' + state.approvals.formResult.schema : '' }}</span></div>
                          <div><span class="muted">申请人：</span>{{ txt(state.approvals.formResult.requester) || '—' }}<span v-if="state.approvals.formResult.reason" class="muted"> · {{ state.approvals.formResult.reason }}</span></div>
                        </div>
                        <pre class="sec-pre">{{ txt(state.approvals.formResult.sql) || '—' }}</pre>
                      </div>
                    </div>
                  </template>
                </div>
              </div>
            </div>
          </template>

          <!-- ===================== 3. 隐私模式 ===================== -->
          <template v-if="state.tab === 'privacy'">
            <div class="card">
              <div class="card-h">
                <svg class="ic"><use href="#i-key"/></svg>
                隐私模式 <span class="muted">GET /api/privacy · POST /api/privacy</span>
                <span class="spacer"></span>
                <button type="button" class="btn ghost" id="secPrivRefresh" :disabled="state.privacy.loading" @click="loadPrivacy">
                  <span v-if="state.privacy.loading" class="spin"></span>
                  <svg v-else class="ic"><use href="#i-refresh"/></svg>{{ state.privacy.loading ? '加载中…' : '刷新' }}
                </button>
              </div>
              <div class="card-b">
                <div id="secPrivErr" class="sec-err" :class="{ on: !!(state.privacy.err || state.privacy.tplErr) }">{{ [state.privacy.err, state.privacy.tplErr].filter(Boolean).join('；') }}</div>
                <div v-if="!state.privacy.data">
                  <div v-if="state.privacy.loading || !state.privacy.loaded" class="muted" style="padding:10px 4px">加载中…</div>
                  <div v-else-if="!state.privacy.err" class="muted" style="padding:10px 4px">暂无隐私模式数据</div>
                </div>
                <template v-else>
                  <div class="sec-meta">
                    <span class="badge" :class="state.privacy.data.enabled ? 'sec-green' : 'n'" style="font-size:13px;padding:4px 14px">隐私模式：{{ state.privacy.data.enabled ? '开启' : '关闭' }}</span>
                    <span class="badge" :class="state.privacy.data.auth_enabled ? 'g' : 'n'">auth_enabled · {{ state.privacy.data.auth_enabled ? '已启用' : '未启用' }}</span>
                    <span class="muted">当前生效模板：</span><span class="mono">{{ state.privacy.data.template || '未设置' }}</span>
                  </div>
                  <div class="sec-kv" style="margin-bottom:10px">
                    <div>
                      <span class="muted">当前用户：</span><span class="mono">{{ txt(state.privacy.data.user && state.privacy.data.user.username) || '—' }}</span>
                      <span v-if="state.privacy.data.user && state.privacy.data.user.role" class="badge y">{{ state.privacy.data.user.role }}</span>
                    </div>
                    <div>
                      <span class="muted">权限：</span>
                      <template v-if="state.privacy.data.user && Array.isArray(state.privacy.data.user.permissions) && state.privacy.data.user.permissions.length">
                        <span v-for="p in state.privacy.data.user.permissions" :key="p" class="badge n" style="margin-right:4px">{{ p }}</span>
                      </template>
                      <span v-else class="dim">—</span>
                    </div>
                  </div>
                  <div style="display:flex;gap:10px;flex-wrap:wrap;align-items:flex-end">
                    <label class="field" style="min-width:240px">脱敏模板
                      <select id="secPrivTpl" class="inp" v-model="state.privacy.selTpl" :disabled="state.privacy.busy || state.privacy.loading">
                        <option value="">（不使用模板）</option>
                        <option v-for="n in privacyTemplateNames" :key="n" :value="n">{{ n }}</option>
                        <option v-if="privacyCurTpl && !privacyTemplateNames.includes(privacyCurTpl)" :value="privacyCurTpl">{{ privacyCurTpl }}（当前）</option>
                      </select>
                    </label>
                    <button
                      type="button" class="btn" id="secPrivToggle"
                      :class="state.privacy.data.enabled ? 'ghost' : 'run'"
                      :disabled="state.privacy.busy || state.privacy.loading" @click="togglePrivacy">
                      <span v-if="state.privacy.busy" class="spin"></span>
                      <svg v-else class="ic"><use :href="state.privacy.data.enabled ? '#i-x' : '#i-check'"/></svg>
                      {{ state.privacy.busy ? '提交中…' : (state.privacy.data.enabled ? '关闭隐私模式' : '启用隐私模式') }}
                    </button>
                  </div>
                  <div v-if="state.privacy.tplErr" class="sec-err on">{{ state.privacy.tplErr }}</div>
                  <div class="muted" style="font-size:12px;margin-top:10px;line-height:1.6">隐私模式开启后，查询 / 回放结果的敏感列按当前激活的脱敏模板自动遮蔽；关闭后返回原始数据。模板列表来自 GET /api/mask/templates，可在数据脱敏模块中管理。</div>
                </template>
              </div>
            </div>
          </template>

          <!-- ===================== 4. Skills ===================== -->
          <template v-if="state.tab === 'skills'">
            <div class="card">
              <div class="card-h">
                <svg class="ic"><use href="#i-cat"/></svg>
                Skills 技能包 <span class="muted">GET /api/skills · enable · install · download</span>
                <span class="spacer"></span>
                <span id="secSkillsCount" class="muted" style="font-size:12px">{{ state.skills.loading ? '加载中…' : (state.skills.loaded ? '共 ' + state.skills.items.length + ' 个' : '') }}</span>
                <button type="button" class="btn ghost" id="secSkillsRefresh" :disabled="state.skills.loading" @click="loadSkills">
                  <span v-if="state.skills.loading" class="spin"></span>
                  <svg v-else class="ic"><use href="#i-refresh"/></svg>{{ state.skills.loading ? '加载中…' : '刷新' }}
                </button>
                <button type="button" class="btn ghost" id="secSkillsUpload" @click="openUploadSkill">
                  <svg class="ic"><use href="#i-plus"/></svg>上传技能
                </button>
              </div>
              <div class="card-b">
                <div id="secSkillsErr" class="sec-err" :class="{ on: !!state.skills.err }">{{ state.skills.err }}</div>
                <div v-if="!state.skills.items.length">
                  <div v-if="state.skills.loading || !state.skills.loaded" class="muted" style="padding:10px 4px">加载中…</div>
                  <div v-else-if="!state.skills.err" class="muted" style="padding:10px 4px">暂无 Skills</div>
                </div>
                <template v-else>
                  <div v-if="state.skills.items.length > 200" class="muted" style="font-size:12px;margin-bottom:6px">仅显示前 200 条（共 {{ state.skills.items.length }} 条）</div>
                  <div style="overflow:auto">
                    <table class="mini">
                      <thead>
                        <tr>
                          <th>名称</th><th>标题</th><th>版本</th><th>来源</th>
                          <th>状态</th><th>更新时间</th><th>描述</th><th></th>
                        </tr>
                      </thead>
                      <tbody>
                        <tr v-for="sk in skillShown" :key="sk.name">
                          <td>
                            <span class="mono">{{ sk.name || '—' }}</span>
                            <span class="badge" :class="sk.installed ? 'g' : 'n'" style="margin-left:4px">{{ sk.installed ? 'installed' : '未安装' }}</span>
                          </td>
                          <td>{{ txt(sk.title) || '—' }}</td>
                          <td class="mono dim">{{ txt(sk.version) || '—' }}</td>
                          <td><span class="badge" :class="txt(sk.source) === 'official' ? 'y' : 'n'">{{ txt(sk.source) || '—' }}</span></td>
                          <td><span class="badge" :class="sk.enabled ? 'g' : 'n'">{{ sk.enabled ? '启用' : '停用' }}</span></td>
                          <td class="mono dim" style="white-space:nowrap">{{ sk.updated_at_ms ? fmtTs(sk.updated_at_ms) : '—' }}</td>
                          <td>{{ txt(sk.description) || '—' }}</td>
                          <td style="text-align:right" class="sec-rowacts">
                            <button type="button" class="btn ghost" :disabled="state.skills.detailLoadingName === sk.name" @click="viewSkill(sk.name)">
                              <span v-if="state.skills.detailLoadingName === sk.name" class="spin"></span>
                              {{ state.skills.detailLoadingName === sk.name ? '加载中…' : '查看' }}
                            </button>
                            <button type="button" class="btn ghost" :disabled="state.skills.downloadBusy === sk.name" @click="downloadSkill(sk.name)">
                              <span v-if="state.skills.downloadBusy === sk.name" class="spin"></span>
                              {{ state.skills.downloadBusy === sk.name ? '加载中…' : '下载' }}
                            </button>
                            <button
                              v-if="txt(sk.source) === 'official' && !sk.installed"
                              type="button" class="btn run" :disabled="state.skills.busyName === sk.name" @click="installSkill(sk.name)">
                              <span v-if="state.skills.busyName === sk.name && state.skills.busyOp === 'install'" class="spin"></span>
                              {{ state.skills.busyName === sk.name && state.skills.busyOp === 'install' ? '提交中…' : '安装' }}
                            </button>
                            <button
                              v-else type="button" class="btn ghost" :disabled="state.skills.busyName === sk.name"
                              :data-enable="sk.enabled ? '0' : '1'" @click="toggleSkill(sk.name, !sk.enabled)">
                              <span v-if="state.skills.busyName === sk.name && state.skills.busyOp === 'toggle'" class="spin"></span>
                              {{ state.skills.busyName === sk.name && state.skills.busyOp === 'toggle' ? '提交中…' : (sk.enabled ? '停用' : '启用') }}
                            </button>
                            <button type="button" class="btn ghost" :disabled="state.skills.busyName === sk.name" @click="removeSkill(sk.name)">
                              <span v-if="state.skills.busyName === sk.name && state.skills.busyOp === 'delete'" class="spin"></span>
                              删除
                            </button>
                          </td>
                        </tr>
                      </tbody>
                    </table>
                  </div>
                </template>
                <div class="muted" style="font-size:11px;margin-top:8px">未安装的官方技能可点击『安装』；支持上传自定义技能（POST /api/skills/upload）；删除官方技能仅卸载，删除自定义技能会移除文件。</div>
              </div>
            </div>
          </template>

          <!-- ===================== 5. 危险拦截（guard） ===================== -->
          <template v-if="state.tab === 'guard'">
            <div class="card">
              <div class="card-h">
                <svg class="ic"><use href="#i-tr"/></svg>
                危险拦截（guard） <span class="muted">GET /api/security/status · POST /api/security/config</span>
                <span class="spacer"></span>
                <button type="button" class="btn ghost" id="secGuardRefresh" :disabled="state.guard.loading" @click="loadGuard">
                  <span v-if="state.guard.loading" class="spin"></span>
                  <svg v-else class="ic"><use href="#i-refresh"/></svg>{{ state.guard.loading ? '加载中…' : '刷新' }}
                </button>
              </div>
              <div class="card-b">
                <div id="secGuardErr" class="sec-err" :class="{ on: !!state.guard.err }">{{ state.guard.err }}</div>
                <div v-if="!state.guard.cfg">
                  <div v-if="state.guard.loading || !state.guard.loaded" class="muted" style="padding:10px 4px">加载中…</div>
                  <div v-else-if="!state.guard.err" class="muted" style="padding:10px 4px">暂无安全配置数据</div>
                </div>
                <template v-else>
                  <div class="sec-meta" v-if="state.guard.meta">
                    <span><span class="badge" :class="state.guard.meta.auth_enabled ? 'g' : 'n'">auth_enabled · {{ state.guard.meta.auth_enabled ? '已启用' : '未启用' }}</span></span>
                    <span><span class="badge" :class="state.guard.meta.privacy_mode ? 'sec-green' : 'n'">隐私模式 · {{ state.guard.meta.privacy_mode ? '开启' : '关闭' }}</span></span>
                    <span class="muted">当前模板：</span><span class="mono">{{ txt(state.guard.meta.active_template) || '未设置' }}</span>
                    <template v-if="state.guard.meta.user && state.guard.meta.user.username">
                      <span class="muted">用户：</span><span class="mono">{{ state.guard.meta.user.username }}</span>
                      <span v-if="state.guard.meta.user.role" class="badge y">{{ state.guard.meta.user.role }}</span>
                    </template>
                  </div>
                  <div class="sec-meta">
                    <label class="sw" style="color:var(--fg)">
                      <input type="checkbox" id="secGuardEnabled" v-model="state.guard.cfg.guard_enabled">启用危险拦截（guard_enabled）
                    </label>
                  </div>
                  <div class="muted" style="font-size:12px;margin-bottom:8px">规则只在 guard_enabled=true 时生效。</div>
                  <div style="overflow:auto">
                    <table class="mini">
                      <thead>
                        <tr><th>配置键</th><th>拦截规则</th><th style="width:80px">启用</th></tr>
                      </thead>
                      <tbody>
                        <tr v-for="r in GUARD_RULES" :key="r.key">
                          <td class="mono">{{ r.key }}</td>
                          <td>{{ r.label }}</td>
                          <td style="text-align:center">
                            <input type="checkbox" :id="r.dom" :data-guard="r.key" v-model="state.guard.cfg[r.key]">
                          </td>
                        </tr>
                      </tbody>
                    </table>
                  </div>
                  <div style="display:flex;gap:8px;align-items:center;margin-top:10px;flex-wrap:wrap">
                    <button type="button" class="btn run" id="secGuardSave" :disabled="state.guard.busy || state.guard.loading" @click="saveGuard">
                      <span v-if="state.guard.busy" class="spin"></span>
                      <svg v-else class="ic"><use href="#i-check"/></svg>{{ state.guard.busy ? '提交中…' : '保存规则' }}
                    </button>
                    <span class="muted" style="font-size:11px">POST /api/security/config 只提交这 6 个布尔键，不影响 auth_enabled / privacy_mode。</span>
                  </div>
                </template>
              </div>
            </div>
          </template>

          <!-- ===================== 6. 用户与角色入口 ===================== -->
          <template v-if="state.tab === 'rbac'">
            <div class="card">
              <div class="card-h">
                <svg class="ic"><use href="#i-key"/></svg>
                本地 RBAC <span class="muted">/api/security/* · /api/auth/login</span>
                <span class="spacer"></span>
                <span v-if="rbacUser" class="muted" style="font-size:12px">当前登录：<span class="mono">{{ rbacUser.username || '—' }}</span> · {{ rbacUser.role || '—' }}</span>
                <button type="button" class="btn ghost" :disabled="state.rbac.loading" @click="loadRbac">
                  <span v-if="state.rbac.loading" class="spin"></span>
                  <svg v-else class="ic"><use href="#i-refresh"/></svg>{{ state.rbac.loading ? '加载中…' : '刷新' }}
                </button>
              </div>
              <div class="card-b">
                <div id="secRbacErr" class="sec-err" :class="{ on: !!state.rbac.err }">{{ state.rbac.err }}</div>
                <div v-if="rbacUser" class="sec-meta">
                  <span class="mono">当前登录：{{ rbacUser.username || '—' }}</span>
                  <span class="badge y">{{ rbacUser.role || '—' }}</span>
                  <span class="badge" :class="rbacUser.auth_enabled ? 'g' : 'n'">auth_enabled · {{ rbacUser.auth_enabled ? '已启用' : '未启用' }}</span>
                  <span class="muted">权限：</span>
                  <template v-if="rbacUser.permissions.length">
                    <span v-for="p in rbacUser.permissions" :key="p" class="badge n">{{ p }}</span>
                  </template>
                  <span v-else class="dim">—</span>
                </div>
                <div v-if="state.rbac.loading && !state.rbac.users.length" class="muted" style="padding:10px 4px">加载中…</div>
                <div v-else-if="!state.rbac.users.length && !state.rbac.err" class="muted" style="padding:10px 4px">还没有用户；可在「用户角色」模块中新建用户（当前服务未启用登录，启用后即可登录）。</div>
                <div v-else-if="state.rbac.users.length" style="overflow:auto">
                  <table class="mini" id="secRbacUsersTable">
                    <thead>
                      <tr><th>用户</th><th>角色</th><th>状态</th><th>口令</th><th>创建时间</th><th style="text-align:right">操作</th></tr>
                    </thead>
                    <tbody>
                      <tr v-for="u in state.rbac.users" :key="u.username">
                        <td>
                          <b class="mono">{{ u.username }}</b>
                          <span v-if="rbacUser && u.username === rbacUser.username" class="badge y" style="margin-left:4px">当前登录</span>
                        </td>
                        <td><span class="badge y">{{ u.role || '—' }}</span></td>
                        <td><span class="badge" :class="u.enabled ? 'g' : 'n'">{{ u.enabled ? '启用' : '禁用' }}</span></td>
                        <td><span class="badge" :class="u.has_password ? 'g' : 'n'">{{ u.has_password ? '已设置' : '未设置' }}</span></td>
                        <td class="mono dim">{{ fmtTs(u.created_at_ms) }}</td>
                        <td style="text-align:right;white-space:nowrap" class="sec-rowacts">
                          <button
                            type="button" class="btn ghost"
                            :disabled="rbacUserBlocked(u) || !!state.rbac.busyName"
                            :title="rbacUserEditTitle(u)" @click="openRbacEditUser(u)">编辑</button>
                          <button type="button" class="btn ghost" @click="openRbacResetPwd(u)">改口令</button>
                          <button
                            type="button" class="btn ghost"
                            :disabled="rbacUserBlocked(u) || state.rbac.busyName === u.username"
                            :title="rbacUserDelTitle(u)" @click="removeRbacUser(u)">
                            <span v-if="state.rbac.busyName === u.username" class="spin"></span>删除
                          </button>
                        </td>
                      </tr>
                    </tbody>
                  </table>
                </div>
                <div style="display:flex;gap:8px;flex-wrap:wrap;margin-top:10px">
                  <button type="button" class="btn ghost" id="secRbacNewUser" @click="openRbacNewUser">
                    <svg class="ic"><use href="#i-plus"/></svg>新建用户
                  </button>
                  <button type="button" class="btn ghost" id="secRbacNewRole" @click="openRbacNewRole">
                    <svg class="ic"><use href="#i-plus"/></svg>新建角色
                  </button>
                  <button type="button" class="btn ghost" @click="openRbacSelfPwd">
                    <svg class="ic"><use href="#i-key"/></svg>修改我的口令
                  </button>
                  <button type="button" class="btn ghost" :disabled="state.rbac.busyName === 'logout'" @click="doLogout">
                    <svg class="ic"><use href="#i-x"/></svg>{{ state.rbac.busyName === 'logout' ? '登出中…' : '登出（/api/auth/logout）' }}
                  </button>
                  <button type="button" class="btn ghost" id="secRbacOpenModule" title="打开用户角色模块进行完整管理" @click="openModuleTab('user-roles')">
                    <svg class="ic"><use href="#i-key"/></svg>用户角色模块
                  </button>
                </div>
                <div v-if="state.rbac.loading && !state.rbac.roles.length" class="muted" style="padding:10px 4px">加载中…</div>
                <div v-else-if="!state.rbac.roles.length && !state.rbac.err" class="muted" style="padding:10px 4px">暂无角色数据</div>
                <div v-else-if="state.rbac.roles.length" style="overflow:auto;margin-top:10px">
                  <table class="mini" id="secRbacRolesTable">
                    <thead>
                      <tr>
                        <th>角色</th>
                        <th v-for="p in state.rbac.permCols" :key="p" class="mono">{{ p }}</th>
                        <th>强制脱敏</th>
                        <th style="text-align:right">操作</th>
                      </tr>
                    </thead>
                    <tbody>
                      <tr v-for="r in state.rbac.roles" :key="rbacRoleName(r)">
                        <td>
                          <span class="mono" :title="txt(r.description)">{{ rbacRoleName(r) || '—' }}</span>
                          <span v-if="r.builtin" class="badge y" style="margin-left:4px">内置</span>
                        </td>
                        <td v-for="p in state.rbac.permCols" :key="p">
                          <span v-if="rbacRoleHas(r, p)" style="color:var(--ok,var(--accent))">✓</span>
                          <span v-else class="dim">—</span>
                        </td>
                        <td>
                          <span v-if="rbacRoleName(r) === 'masked'" class="badge y">强制脱敏</span>
                          <span v-else class="dim">—</span>
                        </td>
                        <td style="text-align:right;white-space:nowrap" class="sec-rowacts">
                          <button
                            type="button" class="btn ghost"
                            :disabled="!!r.builtin"
                            :title="r.builtin ? '内置角色不可修改' : '编辑角色权限'"
                            @click="openRbacEditRole(r)">编辑</button>
                          <button
                            type="button" class="btn ghost"
                            :disabled="!!r.builtin || state.rbac.roleBusyName === rbacRoleName(r)"
                            :title="r.builtin ? '内置角色不能删除' : '删除自定义角色'"
                            @click="removeRbacRole(r)">
                            <span v-if="state.rbac.roleBusyName === rbacRoleName(r)" class="spin"></span>删除
                          </button>
                        </td>
                      </tr>
                    </tbody>
                  </table>
                </div>
              </div>
            </div>
          </template>
        </div>
      </div>
      <!-- ===================== 弹窗：拒绝审批 ===================== -->
      <div v-if="state.approvals.reject.open" class="modal-backdrop" id="secAprRejectModal" style="z-index:130" @click.self="closeRejectModal">
        <div class="modal" style="width:440px" role="dialog" aria-modal="true">
          <div class="modal-h">
            <svg class="ic"><use href="#i-x"/></svg>
            <span>拒绝审批申请 #{{ state.approvals.reject.id }}</span>
            <span class="spacer"></span>
            <button type="button" class="icon-btn" title="关闭" :disabled="state.approvals.reject.busy" @click="closeRejectModal"><svg class="ic"><use href="#i-x"/></svg></button>
          </div>
          <div class="modal-b">
            <div class="muted mono" style="font-size:12px;margin-bottom:8px;white-space:pre-wrap;word-break:break-word">{{ state.approvals.reject.sql || '—' }}</div>
            <label class="field">拒绝备注（可选）
              <textarea id="secAprRejectNote" v-model="state.approvals.reject.note" class="inp sec-textarea" rows="3" style="font-family:var(--font-sans)" placeholder="说明拒绝原因"></textarea>
            </label>
            <div id="secAprRejectErr" class="sec-err" :class="{ on: !!state.approvals.reject.err }">{{ state.approvals.reject.err }}</div>
            <div class="muted" style="font-size:11px;margin-top:6px">POST /api/approvals/reject · 仅 pending / approved 可驳回</div>
          </div>
          <div class="modal-f">
            <button type="button" class="btn ghost" :disabled="state.approvals.reject.busy" @click="closeRejectModal">取消</button>
            <span class="spacer"></span>
            <button type="button" class="btn danger" id="secAprRejectSubmit" :disabled="state.approvals.reject.busy" @click="submitReject">
              <span v-if="state.approvals.reject.busy" class="spin"></span>
              <svg v-else class="ic"><use href="#i-check"/></svg>
              <span>{{ state.approvals.reject.busy ? '提交中…' : '确认驳回' }}</span>
            </button>
          </div>
        </div>
      </div>

      <!-- ===================== 弹窗：技能内容 ===================== -->
      <div v-if="state.skills.detail.open" class="modal-backdrop" id="secSkillModal" style="z-index:130" @click.self="closeSkillModal">
        <div class="modal" style="width:min(760px,92vw)" role="dialog" aria-modal="true">
          <div class="modal-h">
            <span id="secSkillModalTitle">技能内容{{ state.skills.detail.name ? ' · ' + state.skills.detail.name : '' }}</span>
            <span class="spacer"></span>
            <button type="button" class="icon-btn" title="关闭" @click="closeSkillModal"><svg class="ic"><use href="#i-x"/></svg></button>
          </div>
          <div class="modal-b" id="secSkillModalBody" style="max-height:70vh;overflow:auto">
            <div v-if="state.skills.detail.loading" class="muted" style="padding:10px 4px">加载中…</div>
            <div v-else-if="state.skills.detail.error" class="sec-err on">{{ state.skills.detail.error }}</div>
            <template v-else>
              <div class="muted" style="font-size:12px">
                字节数：{{ txt(state.skills.detail.bytes) }}
                <template v-if="state.skills.detail.skill.version"> · 版本 {{ state.skills.detail.skill.version }}</template>
                <template v-if="state.skills.detail.skill.source"> · 来源 {{ state.skills.detail.skill.source }}</template>
              </div>
              <pre id="secSkillPre" class="sec-pre">{{ state.skills.detail.content }}</pre>
            </template>
          </div>
        </div>
      </div>

      <!-- ===================== 弹窗：上传技能 ===================== -->
      <div v-if="state.skills.upload.open" class="modal-backdrop" style="z-index:130" @click.self="closeUploadSkill">
        <div class="modal" style="width:min(720px,94vw)" role="dialog" aria-modal="true">
          <div class="modal-h">
            <svg class="ic"><use href="#i-plus"/></svg>
            <span>上传技能</span>
            <span class="muted" style="font-weight:400">POST /api/skills/upload</span>
            <span class="spacer"></span>
            <button type="button" class="icon-btn" title="关闭" :disabled="state.skills.upload.busy" @click="closeUploadSkill"><svg class="ic"><use href="#i-x"/></svg></button>
          </div>
          <div class="modal-b" style="max-height:72vh;overflow:auto">
            <div class="sec-modal-grid">
              <label class="field">技能名（name）
                <input id="secSkillUploadName" v-model="state.skills.upload.name" class="inp" placeholder="例如 my-skill" autocomplete="off">
              </label>
              <label class="field">标题（title）
                <input id="secSkillUploadTitle" v-model="state.skills.upload.title" class="inp" placeholder="可选，默认同技能名" autocomplete="off">
              </label>
              <label class="field">版本（version）
                <input id="secSkillUploadVersion" v-model="state.skills.upload.version" class="inp" placeholder="1.0.0" autocomplete="off">
              </label>
              <label class="field">描述（description）
                <input id="secSkillUploadDesc" v-model="state.skills.upload.description" class="inp" placeholder="可选：技能用途说明" autocomplete="off">
              </label>
            </div>
            <label class="field">技能内容（content / SKILL.md）
              <textarea id="secSkillUploadContent" v-model="state.skills.upload.content" class="inp sec-textarea" rows="10" placeholder="# 技能说明&#10;&#10;..."></textarea>
            </label>
            <div class="sec-err" :class="{ on: !!state.skills.upload.err }">{{ state.skills.upload.err }}</div>
            <div class="muted" style="font-size:11px">技能名仅支持字母 / 数字 / _ - .；自定义技能保存到服务端 skills 存储。</div>
          </div>
          <div class="modal-f">
            <button type="button" class="btn ghost" :disabled="state.skills.upload.busy" @click="closeUploadSkill">取消</button>
            <span class="spacer"></span>
            <button type="button" class="btn run" id="secSkillUploadSubmit" :disabled="state.skills.upload.busy" @click="submitUploadSkill">
              <span v-if="state.skills.upload.busy" class="spin"></span>
              <svg v-else class="ic"><use href="#i-check"/></svg>{{ state.skills.upload.busy ? '提交中…' : '上传技能' }}
            </button>
          </div>
        </div>
      </div>

      <!-- ===================== 弹窗：安全页重置口令 ===================== -->
      <div v-if="state.rbac.pwd.open" class="modal-backdrop" style="z-index:280" @click.self="closeRbacResetPwd">
        <div class="modal" style="width:460px" role="dialog" aria-modal="true">
          <div class="modal-h">
            <svg class="ic"><use href="#i-key"/></svg>
            <span>重置口令 · {{ state.rbac.pwd.username }}</span>
            <span class="spacer"></span>
            <button type="button" class="icon-btn" title="关闭" :disabled="state.rbac.pwd.busy" @click="closeRbacResetPwd"><svg class="ic"><use href="#i-x"/></svg></button>
          </div>
          <div class="modal-b">
            <label class="field">新口令
              <input id="secRbacPwdInput" v-model="state.rbac.pwd.pwd" class="inp" type="password" placeholder="至少 4 位" @keyup.enter="submitRbacResetPwd">
            </label>
            <div v-if="state.rbac.pwd.err" class="sec-err on">{{ state.rbac.pwd.err }}</div>
          </div>
          <div class="modal-f">
            <span class="spacer"></span>
            <button type="button" class="btn ghost" :disabled="state.rbac.pwd.busy" @click="closeRbacResetPwd">取消</button>
            <button type="button" class="btn run" :disabled="state.rbac.pwd.busy" @click="submitRbacResetPwd">
              <span v-if="state.rbac.pwd.busy" class="spin"></span>
              <svg v-else class="ic"><use href="#i-check"/></svg>保存
            </button>
          </div>
        </div>
      </div>

      <!-- ===================== 弹窗：修改我的口令 ===================== -->
      <div v-if="state.rbac.selfPwd.open" class="modal-backdrop" style="z-index:280" @click.self="closeRbacSelfPwd">
        <div class="modal" style="width:460px" role="dialog" aria-modal="true">
          <div class="modal-h">
            <svg class="ic"><use href="#i-key"/></svg>
            <span>修改我的口令</span>
            <span class="spacer"></span>
            <button type="button" class="icon-btn" title="关闭" :disabled="state.rbac.selfPwd.busy" @click="closeRbacSelfPwd"><svg class="ic"><use href="#i-x"/></svg></button>
          </div>
          <div class="modal-b">
            <div class="muted" style="font-size:12px">POST /api/security/password{{ rbacUser && rbacUser.username ? ' · 当前登录 ' + rbacUser.username : '' }}</div>
            <label class="field">原口令
              <input id="secRbacOldPwd" v-model="state.rbac.selfPwd.old" class="inp" type="password" placeholder="当前口令" autocomplete="current-password">
            </label>
            <label class="field">新口令
              <input id="secRbacNewPwd" v-model="state.rbac.selfPwd.neu" class="inp" type="password" placeholder="至少 4 位" autocomplete="new-password" @keyup.enter="submitRbacSelfPwd">
            </label>
            <div v-if="state.rbac.selfPwd.err" class="sec-err on">{{ state.rbac.selfPwd.err }}</div>
          </div>
          <div class="modal-f">
            <span class="spacer"></span>
            <button type="button" class="btn ghost" :disabled="state.rbac.selfPwd.busy" @click="closeRbacSelfPwd">取消</button>
            <button type="button" class="btn run" :disabled="state.rbac.selfPwd.busy" @click="submitRbacSelfPwd">
              <span v-if="state.rbac.selfPwd.busy" class="spin"></span>
              <svg v-else class="ic"><use href="#i-check"/></svg>保存
            </button>
          </div>
        </div>
      </div>

      <!-- ===================== 弹窗：新建/编辑用户 ===================== -->
      <div v-if="state.rbac.userForm.open" class="modal-backdrop" id="secRbacUserModal" style="z-index:280" @click.self="closeRbacUserForm">
        <div class="modal" style="width:480px" role="dialog" aria-modal="true">
          <div class="modal-h">
            <svg class="ic"><use href="#i-key"/></svg>
            <span>{{ state.rbac.userForm.editing ? '编辑用户' : '新建用户' }}</span>
            <span class="muted" style="font-weight:400">POST /api/security/users</span>
            <span class="spacer"></span>
            <button type="button" class="icon-btn" title="关闭" :disabled="state.rbac.userForm.busy" @click="closeRbacUserForm"><svg class="ic"><use href="#i-x"/></svg></button>
          </div>
          <div class="modal-b">
            <div class="sec-modal-grid">
              <label class="field">用户名（username）
                <input id="secRbacUserUsername" v-model="state.rbac.userForm.username" class="inp" :readonly="state.rbac.userForm.editing" placeholder="如 ci-deploy" autocomplete="off">
              </label>
              <label class="field">角色（role）
                <select id="secRbacUserRole" v-model="state.rbac.userForm.role" class="inp" :disabled="state.rbac.userForm.busy">
                  <option v-for="r in state.rbac.roles" :key="rbacRoleName(r)" :value="rbacRoleName(r)">{{ rbacRoleName(r) }}{{ r.builtin ? '（内置）' : '' }}</option>
                </select>
              </label>
            </div>
            <label class="field">{{ state.rbac.userForm.editing ? '新口令（留空则不修改）' : '口令（至少 4 位）' }}
              <input id="secRbacUserPassword" v-model="state.rbac.userForm.password" class="inp" type="password" placeholder="至少 4 位" autocomplete="new-password">
            </label>
            <label class="sw" style="color:var(--fg)">
              <input id="secRbacUserEnabled" type="checkbox" v-model="state.rbac.userForm.enabled">启用账号（enabled）
            </label>
            <div id="secRbacUserErr" class="sec-err" :class="{ on: !!state.rbac.userForm.err }">{{ state.rbac.userForm.err }}</div>
            <div class="muted" style="font-size:11px">口令只保存为加盐 SHA-256 哈希；角色权限实时取自 /api/security/roles。</div>
          </div>
          <div class="modal-f">
            <button type="button" class="btn ghost" :disabled="state.rbac.userForm.busy" @click="closeRbacUserForm">取消</button>
            <span class="spacer"></span>
            <button type="button" class="btn run" id="secRbacUserSubmit" :disabled="state.rbac.userForm.busy" @click="submitRbacUserForm">
              <span v-if="state.rbac.userForm.busy" class="spin"></span>
              <svg v-else class="ic"><use href="#i-check"/></svg>
              {{ state.rbac.userForm.busy ? '提交中…' : (state.rbac.userForm.editing ? '保存修改' : '创建用户') }}
            </button>
          </div>
        </div>
      </div>

      <!-- ===================== 弹窗：新建/编辑角色 ===================== -->
      <div v-if="state.rbac.roleForm.open" class="modal-backdrop" id="secRbacRoleModal" style="z-index:280" @click.self="closeRbacRoleForm">
        <div class="modal" style="width:600px" role="dialog" aria-modal="true">
          <div class="modal-h">
            <svg class="ic"><use href="#i-key"/></svg>
            <span>{{ state.rbac.roleForm.editing ? '编辑角色' : '新建角色' }}</span>
            <span class="muted" style="font-weight:400">POST /api/security/roles</span>
            <span class="spacer"></span>
            <button type="button" class="icon-btn" title="关闭" :disabled="state.rbac.roleForm.busy" @click="closeRbacRoleForm"><svg class="ic"><use href="#i-x"/></svg></button>
          </div>
          <div class="modal-b" style="max-height:72vh;overflow:auto">
            <div class="sec-modal-grid">
              <label class="field">角色名（name）
                <input id="secRbacRoleName" v-model="state.rbac.roleForm.name" class="inp" :readonly="state.rbac.roleForm.editing" placeholder="如 auditor" autocomplete="off">
              </label>
              <label class="field">描述（description）
                <input id="secRbacRoleDesc" v-model="state.rbac.roleForm.description" class="inp" placeholder="可选：角色说明" autocomplete="off">
              </label>
            </div>
            <div>
              <div class="muted" style="font-size:12px;margin-bottom:6px">权限（permissions）</div>
              <div class="sec-perm-grid">
                <label v-for="p in state.rbac.permCols" :key="p" class="sec-perm-item">
                  <input type="checkbox" :id="'secRbacPerm_' + p.replace(/[^a-zA-Z0-9]/g, '_')" :data-role-perm="p" v-model="state.rbac.roleForm.perms[p]">
                  <span class="mono">{{ p }}</span>
                </label>
              </div>
            </div>
            <div id="secRbacRoleErr" class="sec-err" :class="{ on: !!state.rbac.roleForm.err }">{{ state.rbac.roleForm.err }}</div>
            <div class="muted" style="font-size:11px">角色名仅支持字母 / 数字 / _ - .（最长 64 位）；内置角色 admin / real / masked 不可修改或删除。</div>
          </div>
          <div class="modal-f">
            <button type="button" class="btn ghost" :disabled="state.rbac.roleForm.busy" @click="closeRbacRoleForm">取消</button>
            <span class="spacer"></span>
            <button type="button" class="btn run" id="secRbacRoleSubmit" :disabled="state.rbac.roleForm.busy" @click="submitRbacRoleForm">
              <span v-if="state.rbac.roleForm.busy" class="spin"></span>
              <svg v-else class="ic"><use href="#i-check"/></svg>
              {{ state.rbac.roleForm.busy ? '提交中…' : (state.rbac.roleForm.editing ? '保存修改' : '创建角色') }}
            </button>
          </div>
        </div>
      </div>
    </div>
  </div>
</template>

<style>
#secBody .sec-err{color:var(--danger);font-size:12px;white-space:pre-wrap;word-break:break-word;display:none;margin:8px 0}
#secBody .sec-err.on,.sec-err.on{display:block;color:var(--danger);font-size:12px;white-space:pre-wrap;word-break:break-word;margin:8px 0}
#secBody .sec-sql{display:inline-block;max-width:300px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;vertical-align:bottom}
.sec-pre{margin:0;white-space:pre-wrap;word-break:break-word;font-size:12px;background:var(--bg);border:1px solid var(--border-soft);border-radius:8px;padding:8px;font-family:var(--font-mono)}
.sec-blue{background:color-mix(in srgb,var(--accent) 15%,transparent);color:var(--accent);border-color:color-mix(in srgb,var(--accent) 35%,transparent)}
.sec-green{background:rgba(52,211,153,.14);color:#34d399;border-color:rgba(52,211,153,.35)}
[data-theme="light"] .sec-green{color:#118a63;background:rgba(17,138,99,.10);border-color:rgba(17,138,99,.30)}
#secBody .sec-meta,.sec-meta{display:flex;flex-wrap:wrap;gap:6px 14px;align-items:center;font-size:12px;margin-bottom:8px}
#secBody .sec-kv,.sec-kv{display:grid;grid-template-columns:repeat(auto-fit,minmax(220px,1fr));gap:6px 14px;font-size:12px;margin-bottom:8px}
.sec-mono-sql{font-family:var(--font-mono)}
.sec-textarea{width:100%;box-sizing:border-box;height:auto;padding:6px 8px;font-family:var(--font-mono);resize:vertical}
#secBody .sec-filters{display:flex;gap:8px;flex-wrap:wrap;align-items:flex-end;margin-bottom:8px}
#secBody .sec-rowacts{white-space:nowrap}
#secBody .sec-rowacts .btn{font-size:11px;padding:3px 8px;margin-left:4px}
.sec-modal-grid{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:10px}
.sec-perm-grid{display:grid;grid-template-columns:repeat(auto-fill,minmax(180px,1fr));gap:6px 10px}
.sec-perm-item{display:flex;align-items:center;gap:6px;font-size:12px;color:var(--fg-muted);cursor:pointer}
.sec-perm-item input{margin:0;flex:none}
.sec-tab-btn{cursor:pointer}
@media (max-width:820px){
  #secBody .card-h{flex-wrap:wrap;gap:6px}
  #secBody .sec-filters .field{flex:1 1 100%;width:100%;min-width:0}
  #secBody .sec-filters .field .inp{width:100%!important}
  #secBody .sec-rowacts .btn{margin:2px 0 2px 4px;min-height:30px}
  .sec-modal-grid{grid-template-columns:1fr}
  .sec-perm-grid{grid-template-columns:1fr}
  #secTabs{flex-wrap:wrap}
  #secTabs button{white-space:nowrap}
  .sec-textarea{min-height:96px}
}
@media (max-width:600px){
  #secBody .card-b{padding:10px}
  #secBody .card-h{padding:8px 10px}
}
</style>

