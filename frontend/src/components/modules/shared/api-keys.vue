<script setup>
import { reactive, computed, watch, onMounted, onBeforeUnmount, nextTick } from 'vue'
import { S as ST, toast } from '../../../store'
import {
  fetchApiKeys, createApiKey, rotateApiKey, deleteApiKey, fetchApiKeyUsage,
  clearAuditLog, apiFailed, errText, netErr
} from './api-keys/apiKeysApi'
import {
  PERM_GROUPS, ALL_PERM_KEYS, PRESET_READONLY, PRESET_READWRITE,
  CREATE_PRESET_PERMS, txt, fmtTs, keyStatus, normalizeKey,
  parseConns, parseSchemas, connsText, schemasText, rateOf, rateText,
  expiryText, usageSource, usageAction, usageStatus, usageSummary,
  usageElapsed, usageIp, localDateStr, tsDateStr, buildUsageCsv, copyText
} from './api-keys/apiKeysHelpers'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

const PERM_TOTAL = ALL_PERM_KEYS.length
let alive = true

const UI = reactive({
  loaded: false,
  loading: false,
  err: '',
  actionErr: '',
  keys: [],
  count: 0,
  storage: '',
  seq: 0,
  selName: '',
  detailTab: 'perms',
  detailErr: '',
  createErr: '',
  busyOp: '',
  creating: false,
  saving: false,
  summary: { callsToday: 0, denied: 0, err: '' }
})

let summarySeq = 0

const Detail = reactive({
  perms: [],
  conns: '',
  schemas: '',
  rate: '',
  exp: 'keep'
})

const Create = reactive({
  name: '',
  conns: '',
  schemas: '',
  exp: '365',
  preset: 'ro'
})

const U = reactive({
  name: '',
  entries: [],
  hasMore: false,
  nextBeforeId: null,
  loaded: false,
  loading: false,
  err: '',
  seq: 0,
  filter: 'all',
  method: 'all',
  q: ''
})

const secretModal = reactive({ open: false, title: '', secret: '' })

const confirmState = reactive({
  open: false,
  title: '',
  action: '',
  target: '',
  message: '',
  detail: '',
  okText: '',
  danger: true,
  ack: false,
  resolve: null
})

function findKey(name) {
  return (UI.keys || []).find(k => k && k.name === name) || null
}

const selectedKey = computed(() => findKey(UI.selName))

const realConnOptions = computed(() => {
  const out = []
  const seen = {}
  function add(c) {
    if (!c) return
    const id = txt(c.id || c.name)
    if (!id || seen[id]) return
    seen[id] = 1
    out.push({ value: id })
  }
  ;(ST.connections || []).forEach(add)
  add(props.conn)
  return out
})

function syncDetailFormFromKey(k) {
  if (!k) {
    Detail.perms = []
    Detail.conns = ''
    Detail.schemas = ''
    Detail.rate = ''
    Detail.exp = 'keep'
    return
  }
  Detail.perms = (Array.isArray(k.permissions) ? k.permissions : [])
    .filter(p => ALL_PERM_KEYS.indexOf(p) >= 0)
  Detail.conns = (Array.isArray(k.allowed_connections) && k.allowed_connections.length)
    ? k.allowed_connections.join(', ')
    : '全部已连接'
  Detail.schemas = (Array.isArray(k.allowed_schemas) && k.allowed_schemas.length)
    ? k.allowed_schemas.join(', ')
    : '*'
  Detail.rate = rateOf(k)
  Detail.exp = 'keep'
}

function resetCreateForm() {
  Create.name = ''
  Create.conns = ''
  Create.schemas = ''
  Create.exp = '365'
  Create.preset = 'ro'
}

const busyAll = computed(() => !!(
  UI.busyOp || UI.creating || UI.saving || UI.loading
))

const kpiData = computed(() => {
  const keys = UI.keys || []
  let enabled = 0
  let expired = 0
  keys.forEach(k => {
    const st = keyStatus(k)[0]
    if (st === '启用') enabled++
    else if (st === '已过期') expired++
  })
  return { total: keys.length, enabled, expired }
})

const usageCount = computed(() => {
  const k = selectedKey.value
  if (!k) return 0
  if (U.name === k.name && U.loaded) return U.entries.length
  return 0
})

const filteredUsageRows = computed(() => {
  let rows = U.entries || []
  if (U.filter === 'ok') rows = rows.filter(e => e && e.ok === true)
  else if (U.filter === 'deny') rows = rows.filter(e => e && e.ok === false)
  if (U.method !== 'all') rows = rows.filter(e => usageSource(e) === U.method)
  const q = String(U.q || '').trim().toLowerCase()
  if (q) {
    rows = rows.filter(e => {
      const hay = [
        txt(e && e.action), txt(e && e.sql), txt(e && e.detail),
        txt(e && e.connection_id), usageSource(e), txt(e && e.ts),
        txt(e && e.error), txt(e && e.code)
      ].join(' ').toLowerCase()
      return hay.indexOf(q) >= 0
    })
  }
  return rows
})

function fmtCellTime(ts) {
  return fmtTs(ts)
}

function elapsedText(e) {
  return usageElapsed(e)
}

function rateTitle(k) {
  const r = rateOf(k)
  return r ? '' : '后端 /api/api-keys 未提供限速字段'
}

/* ---------- 弹窗 ---------- */
function closeModal() {
  secretModal.open = false
  secretModal.title = ''
  secretModal.secret = ''
}

function showSecret(title, secret) {
  secretModal.open = true
  secretModal.title = String(title == null ? '' : title)
  secretModal.secret = String(secret == null ? '' : secret)
}

function askConfirm(opts = {}) {
  return new Promise(resolve => {
    if (confirmState.resolve) {
      const old = confirmState.resolve
      confirmState.resolve = null
      old(false)
    }
    confirmState.open = true
    confirmState.title = opts.title || ('确认' + (opts.action || '执行') + '？')
    confirmState.action = opts.action || ''
    confirmState.target = opts.target || ''
    confirmState.message = opts.message || '该操作属于敏感操作，执行后可能无法撤销，请确认后继续。'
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

function onKey(e) {
  if (e.key !== 'Escape') return
  if (confirmState.open) {
    e.preventDefault()
    closeConfirm(false)
    return
  }
  if (secretModal.open) {
    e.preventDefault()
    closeModal()
  }
}

function markState(info) {
  try { window.__uvLastApiKeysState = Object.assign({ at: Date.now() }, info || {}) } catch (e) {}
}

function markAction(info) {
  try { window.__uvLastApiKeys = Object.assign({ at: Date.now() }, info || {}) } catch (e) {}
}

/* ---------- 数据操作 ---------- */
function upsertLocal(k) {
  if (!k || !k.name) return
  let replaced = false
  for (let i = 0; i < UI.keys.length; i++) {
    if (UI.keys[i].name === k.name) {
      UI.keys[i] = k
      replaced = true
      break
    }
  }
  if (!replaced) UI.keys.unshift(k)
  UI.count = UI.keys.length
}

function resetUsage(name) {
  U.seq++
  U.name = name || ''
  U.entries = []
  U.hasMore = false
  U.nextBeforeId = null
  U.loaded = false
  U.loading = false
  U.err = ''
}

async function loadUsage(force) {
  const k = selectedKey.value
  if (!k) return
  const name = k.name
  if (U.name !== name) resetUsage(name)
  if (U.loading && !force) return
  U.seq++
  const seq = U.seq
  U.loading = true
  U.err = ''
  if (force) {
    U.entries = []
    U.hasMore = false
    U.nextBeforeId = null
    U.loaded = false
  }
  try {
    const j = await fetchApiKeyUsage(name, 1000, null)
    if (!alive || seq !== U.seq) return
    if (selectedKey.value && selectedKey.value.name !== name) return
    U.loading = false
    if (j && typeof j === 'object') window.__uvLastApiKeyUsage = j
    if (apiFailed(j)) {
      U.err = errText(j, '读取使用记录失败')
      U.loaded = true
      markAction({ op: 'loadUsage', ok: false, name, error: U.err })
      return
    }
    let entries = Array.isArray(j.entries) ? j.entries : []
    if (entries.length > 1000) entries = entries.slice(0, 1000)
    U.entries = entries
    U.hasMore = !!j.has_more
    U.nextBeforeId = (j.next_before_id !== undefined && j.next_before_id !== null)
      ? j.next_before_id
      : (entries.length ? entries[entries.length - 1].id : null)
    U.loaded = true
    markAction({ op: 'loadUsage', ok: true, name, count: entries.length })
  } catch (e) {
    if (!alive || seq !== U.seq) return
    U.loading = false
    U.err = netErr(e)
    U.loaded = true
    markAction({ op: 'loadUsage', ok: false, name, error: U.err })
  }
}

async function loadSummary() {
  const seq = ++summarySeq
  const keys = (UI.keys || []).slice()
  if (!keys.length) {
    UI.summary.callsToday = 0
    UI.summary.denied = 0
    UI.summary.err = ''
    return
  }
  const todayStr = localDateStr(new Date())
  try {
    const results = await Promise.all(keys.map(k =>
      fetchApiKeyUsage(k.name, 1000, null).catch(e => ({ ok: false, error: netErr(e), __status: 0 }))
    ))
    if (!alive || seq !== summarySeq) return
    const seen = {}
    let today = 0
    let denied = 0
    let err = ''
    results.forEach(j => {
      if (apiFailed(j)) {
        if (!err) err = errText(j, '读取使用统计失败')
        return
      }
      const entries = Array.isArray(j.entries) ? j.entries : []
      entries.forEach(e => {
        if (!e) return
        const id = e.id !== undefined && e.id !== null ? String(e.id) : ''
        if (id) {
          if (seen[id]) return
          seen[id] = 1
        }
        if (tsDateStr(e.ts) === todayStr) today++
        if (e.ok === false) denied++
      })
    })
    UI.summary.callsToday = today
    UI.summary.denied = denied
    UI.summary.err = err
  } catch (e) {
    if (!alive || seq !== summarySeq) return
    UI.summary.err = netErr(e)
  }
}

async function loadKeys(force) {
  if (UI.loading && !force) return
  UI.seq++
  const seq = UI.seq
  UI.loading = true
  if (!UI.loaded) UI.err = ''
  try {
    const j = await fetchApiKeys()
    if (!alive || seq !== UI.seq) return
    UI.loading = false
    if (apiFailed(j)) {
      const msg = errText(j, '读取 API Key 列表失败')
      UI.err = msg
      markState({ op: 'load', ok: false, error: msg })
      return
    }
    UI.err = ''
    UI.keys = (Array.isArray(j.keys) ? j.keys : []).map(normalizeKey).filter(k => k.name)
    UI.count = (typeof j.count === 'number') ? j.count : UI.keys.length
    UI.storage = j.storage ? String(j.storage) : ''
    UI.loaded = true
    if (!UI.selName || !findKey(UI.selName)) UI.selName = UI.keys.length ? UI.keys[0].name : ''
    const sel = findKey(UI.selName)
    syncDetailFormFromKey(sel)
    if (U.name !== (sel ? sel.name : '')) resetUsage(sel ? sel.name : '')
    if (UI.detailTab === 'usage' && sel && !U.loaded && !U.loading) loadUsage(false)
    loadSummary()
    markState({
      op: 'load', ok: true, keys: UI.keys.length,
      selected: UI.selName, storage: UI.storage
    })
  } catch (e) {
    if (!alive || seq !== UI.seq) return
    UI.loading = false
    UI.err = netErr(e)
    markState({ op: 'load', ok: false, error: UI.err })
  }
}

function refreshKeys() {
  if (UI.loading || UI.busyOp) return
  UI.actionErr = ''
  loadKeys(true)
}

function refreshUsage() {
  if (U.loading || !selectedKey.value) return
  loadUsage(true)
}

watch(selectedKey, k => {
  syncDetailFormFromKey(k)
  const nm = k ? k.name : ''
  if (U.name !== nm) resetUsage(nm)
  if (UI.detailTab === 'usage' && k && !U.loaded && !U.loading) loadUsage(false)
})

function onSelectKey(name) {
  if (UI.busyOp) return
  UI.selName = name
  UI.detailErr = ''
  UI.actionErr = ''
  const k = findKey(name)
  if (k && selectedKey.value && selectedKey.value.name === name) syncDetailFormFromKey(k)
}

function switchDetailTab(v) {
  if (UI.detailTab === v) return
  UI.detailTab = v
  UI.detailErr = ''
  if (v === 'usage') {
    const k = selectedKey.value
    if (!k) return
    if (U.name !== k.name) resetUsage(k.name)
    if (!U.loaded && !U.loading) loadUsage(false)
  }
}

function applyPreset(mode) {
  if (busyAll.value) return
  if (mode === 'all') Detail.perms = ALL_PERM_KEYS.slice()
  else if (mode === 'rw') Detail.perms = PRESET_READWRITE.slice()
  else if (mode === 'ro') Detail.perms = PRESET_READONLY.slice()
  else Detail.perms = []
  const label = mode === 'all' ? '全选' : mode === 'rw' ? '读写预设' : mode === 'ro' ? '只读预设' : '清空'
  toast('已套用：' + label + '（点保存权限生效）')
}

async function saveDetail() {
  if (UI.saving || UI.busyOp) return
  const k = selectedKey.value
  if (!k) return
  const name = k.name
  UI.detailErr = ''
  UI.actionErr = ''
  const perms = Detail.perms.slice()
  const body = {
    name,
    permissions: perms,
    allowed_connections: parseConns(Detail.conns),
    allowed_schemas: parseSchemas(Detail.schemas)
  }
  if (Detail.exp !== 'keep') {
    body.expires_at_ms = (Detail.exp === '0')
      ? 0
      : (Date.now() + parseInt(Detail.exp, 10) * 86400000)
  }
  UI.saving = true
  try {
    const j = await createApiKey(body)
    if (!alive) return
    UI.saving = false
    if (apiFailed(j)) {
      const msg = errText(j, '保存配置失败')
      UI.detailErr = msg
      toast(msg.slice(0, 160), 'i-x')
      markAction({ op: 'saveDetail', ok: false, name, error: msg })
      return
    }
    if (j.api_key) upsertLocal(normalizeKey(j.api_key))
    toast('已保存 ' + name + ' 的权限（' + perms.length + ' 项）与限制')
    markAction({ op: 'saveDetail', ok: true, name, permissions: perms })
    await loadKeys(true)
  } catch (e) {
    if (!alive) return
    UI.saving = false
    const msg = netErr(e)
    UI.detailErr = msg
    toast(msg.slice(0, 160), 'i-x')
    markAction({ op: 'saveDetail', ok: false, name, error: msg })
  }
}

async function createKey() {
  if (UI.creating || UI.busyOp) return
  UI.createErr = ''
  const name = String(Create.name || '').trim()
  if (!name) {
    UI.createErr = '请输入名称'
    toast('请输入名称', 'i-x')
    return
  }
  const preset = CREATE_PRESET_PERMS[Create.preset] || PRESET_READONLY
  const perms = preset.slice()
  const expV = String(Create.exp || '365')
  const expires = (expV === '0') ? 0 : (Date.now() + parseInt(expV, 10) * 86400000)
  const body = {
    name,
    permissions: perms,
    allowed_connections: parseConns(Create.conns),
    allowed_schemas: parseSchemas(Create.schemas),
    expires_at_ms: expires
  }
  UI.creating = true
  try {
    const j = await createApiKey(body)
    if (!alive) return
    UI.creating = false
    if (apiFailed(j)) {
      const msg = errText(j, '创建 API Key 失败')
      UI.createErr = msg
      toast('创建失败：' + msg.slice(0, 160), 'i-x')
      markAction({ op: 'create', ok: false, name, error: msg })
      return
    }
    if (j.api_key) upsertLocal(normalizeKey(j.api_key))
    if (j.key) {
      showSecret((j.created === false ? '已更新并轮换：' : '已创建：') + name, j.key)
      markAction({ op: 'create', ok: true, name, created: j.created !== false, issued: true })
    } else {
      toast('已更新已有 API Key「' + name + '」的元数据（未重新生成密钥）')
      markAction({ op: 'create', ok: true, name, created: false, issued: false })
    }
    UI.selName = name
    UI.detailTab = 'perms'
    UI.detailErr = ''
    if (U.name !== name) resetUsage(name)
    resetCreateForm()
    await loadKeys(true)
  } catch (e) {
    if (!alive) return
    UI.creating = false
    const msg = netErr(e)
    UI.createErr = msg
    toast(msg.slice(0, 160), 'i-x')
    markAction({ op: 'create', ok: false, name, error: msg })
  }
}

async function doRotate(name) {
  if (UI.busyOp) return
  if (!findKey(name)) return
  UI.busyOp = 'rotate:' + name
  UI.actionErr = ''
  UI.detailErr = ''
  try {
    const j = await rotateApiKey(name)
    if (!alive) return
    UI.busyOp = ''
    if (apiFailed(j)) {
      const msg = errText(j, '轮换失败')
      UI.actionErr = msg
      toast(msg.slice(0, 160), 'i-x')
      markAction({ op: 'rotate', ok: false, name, error: msg })
      return
    }
    if (j.api_key) upsertLocal(normalizeKey(j.api_key))
    if (j.key) showSecret('已轮换：' + name, j.key)
    else toast('已轮换 API Key：' + name)
    markAction({ op: 'rotate', ok: true, name, issued: !!j.key })
    await loadKeys(true)
  } catch (e) {
    if (!alive) return
    UI.busyOp = ''
    const msg = netErr(e)
    UI.actionErr = msg
    toast(msg.slice(0, 160), 'i-x')
    markAction({ op: 'rotate', ok: false, name, error: msg })
  }
}

async function doToggle(name) {
  if (UI.busyOp) return
  const k = findKey(name)
  if (!k) return
  const next = !k.enabled
  UI.busyOp = 'toggle:' + name
  UI.actionErr = ''
  try {
    const j = await createApiKey({ name, enabled: next })
    if (!alive) return
    UI.busyOp = ''
    if (apiFailed(j)) {
      const msg = errText(j, '更新状态失败')
      UI.actionErr = msg
      toast(msg.slice(0, 160), 'i-x')
      markAction({ op: 'toggle', ok: false, name, enabled: next, error: msg })
      return
    }
    if (j.api_key) upsertLocal(normalizeKey(j.api_key))
    toast('Key ' + name + ' → ' + (next ? '启用' : '停用'))
    markAction({ op: 'toggle', ok: true, name, enabled: next })
    await loadKeys(true)
  } catch (e) {
    if (!alive) return
    UI.busyOp = ''
    const msg = netErr(e)
    UI.actionErr = msg
    toast(msg.slice(0, 160), 'i-x')
    markAction({ op: 'toggle', ok: false, name, enabled: next, error: msg })
  }
}

async function doDelete(name) {
  if (UI.busyOp) return
  const yes = await askConfirm({
    action: '删除',
    title: '删除 API Key',
    target: '名称：' + name,
    message: '删除后使用该 API Key 的客户端将立即无法访问，且无法恢复。',
    detail: 'POST /api/api-keys/delete\n' + JSON.stringify({ name }),
    okText: '删除',
    danger: true
  })
  if (!yes || !alive || UI.busyOp) return
  UI.busyOp = 'delete:' + name
  UI.actionErr = ''
  try {
    const j = await deleteApiKey(name)
    if (!alive) return
    UI.busyOp = ''
    if (apiFailed(j)) {
      const msg = errText(j, '删除失败')
      UI.actionErr = msg
      toast(msg.slice(0, 160), 'i-x')
      markAction({ op: 'delete', ok: false, name, error: msg })
      return
    }
    if (!j.removed) {
      const msg = '删除失败：API Key 不存在（' + name + '）'
      UI.actionErr = msg
      toast(msg, 'i-x')
      markAction({ op: 'delete', ok: false, name, error: msg })
      return
    }
    UI.keys = UI.keys.filter(x => x.name !== name)
    UI.count = UI.keys.length
    if (UI.selName === name) UI.selName = UI.keys.length ? UI.keys[0].name : ''
    if (U.name === name) resetUsage(UI.selName)
    toast('已删除 API Key：' + name, 'i-x')
    markAction({ op: 'delete', ok: true, name })
    await loadKeys(true)
  } catch (e) {
    if (!alive) return
    UI.busyOp = ''
    const msg = netErr(e)
    UI.actionErr = msg
    toast(msg.slice(0, 160), 'i-x')
    markAction({ op: 'delete', ok: false, name, error: msg })
  }
}

async function askClearAudit() {
  if (UI.busyOp) return
  const name = selectedKey.value ? selectedKey.value.name : ''
  const yes = await askConfirm({
    action: '清空记录',
    title: '清空使用记录（审计日志）',
    target: 'POST /api/audit/clear',
    message: '后端清空接口会清空全部审计日志（不区分 API Key），操作不可恢复。',
    detail: 'POST /api/audit/clear\n{}',
    okText: '清空审计',
    danger: true
  })
  if (!yes || !alive || UI.busyOp) return
  UI.busyOp = 'clear-audit'
  UI.actionErr = ''
  try {
    const j = await clearAuditLog()
    if (!alive) return
    UI.busyOp = ''
    if (apiFailed(j)) {
      const msg = errText(j, '清空使用记录失败')
      U.err = msg
      toast(msg.slice(0, 160), 'i-x')
      markAction({ op: 'clearAudit', ok: false, error: msg })
      return
    }
    U.entries = []
    U.hasMore = false
    U.nextBeforeId = null
    U.loaded = true
    U.err = ''
    toast('使用记录已清空（POST /api/audit/clear）', 'i-x')
    markAction({ op: 'clearAudit', ok: true, name })
    await loadKeys(true)
  } catch (e) {
    if (!alive) return
    UI.busyOp = ''
    const msg = netErr(e)
    U.err = msg
    toast(msg.slice(0, 160), 'i-x')
    markAction({ op: 'clearAudit', ok: false, error: msg })
  }
}

function exportUsageCsv() {
  const k = selectedKey.value
  if (!k) return
  const rows = filteredUsageRows.value
  const csv = buildUsageCsv(rows)
  try {
    const blob = new Blob(['﻿' + csv], { type: 'text/csv;charset=utf-8' })
    const url = URL.createObjectURL(blob)
    const a = document.createElement('a')
    a.href = url
    a.download = k.name + '_usage.csv'
    document.body.appendChild(a)
    a.click()
    a.remove()
    setTimeout(() => { try { URL.revokeObjectURL(url) } catch (e) {} }, 1000)
    toast('已导出使用记录 CSV：' + k.name + '_usage.csv（' + rows.length + ' 条）')
    markAction({ op: 'exportCsv', ok: true, name: k.name, count: rows.length })
  } catch (e) {
    toast('导出 CSV 失败：' + netErr(e), 'i-x')
    markAction({ op: 'exportCsv', ok: false, name: k.name, error: netErr(e) })
  }
}

onMounted(() => {
  window.addEventListener('keydown', onKey, true)
  loadKeys(false)
})

onBeforeUnmount(() => {
  alive = false
  window.removeEventListener('keydown', onKey, true)
  UI.seq++
  summarySeq++
  U.seq++
  closeModal()
  if (confirmState.resolve) closeConfirm(false)
})
</script>

<template>
  <div class="pane active" :data-tab="tab && tab.id">
    <div class="pane-body">
      <div id="akRealWrap" class="ak-wrap">
        <div id="akWrap">
          <template v-if="!UI.loaded && UI.loading">
            <div class="card">
              <div class="card-h">
                <svg class="ic" aria-hidden="true"><use href="#i-key"/></svg>
                API Keys <span class="muted">GET/POST /api/api-keys · rotate · delete</span>
              </div>
              <div class="card-b"><div class="muted"><span class="spin"></span> 加载中…</div></div>
            </div>
          </template>

          <template v-else-if="!UI.loaded && UI.err">
            <div class="card">
              <div class="card-h">
                <svg class="ic" aria-hidden="true"><use href="#i-key"/></svg>
                API Keys <span class="muted">GET /api/api-keys</span>
              </div>
              <div class="card-b">
                <div id="akLoadErr" class="ak-err on">{{ UI.err }}</div>
                <div class="preview-actions" style="border:0;padding:6px 0 0;justify-content:flex-start">
                  <button type="button" class="btn ghost" data-ak-act="refresh-keys" :disabled="busyAll" @click="refreshKeys">
                    <svg class="ic" aria-hidden="true"><use href="#i-refresh"/></svg>重试
                  </button>
                </div>
              </div>
            </div>
          </template>

          <template v-else>
            <!-- ===== KPI 区 ===== -->
            <div class="kpis">
              <div class="kpi"><div class="v">{{ kpiData.total }}</div><div class="l">API Keys</div></div>
              <div class="kpi"><div class="v">{{ kpiData.enabled }}</div><div class="l">启用中</div></div>
              <div class="kpi" :class="{ warn: kpiData.expired }"><div class="v">{{ kpiData.expired }}</div><div class="l">已过期</div></div>
              <div class="kpi" :title="UI.summary.err ? ('使用记录统计失败：' + UI.summary.err) : ''">
                <div class="v">{{ UI.summary.callsToday }}</div><div class="l">今日调用</div>
              </div>
              <div class="kpi" :class="{ warn: UI.summary.denied }" :title="UI.summary.err ? ('使用记录统计失败：' + UI.summary.err) : ''">
                <div class="v">{{ UI.summary.denied }}</div><div class="l">拒绝 / 错误</div>
              </div>
            </div>

            <!-- ===== Key 列表 ===== -->
            <div class="card" style="margin-top:12px" :title="UI.storage ? ('存储：' + UI.storage) : ''">
              <div class="card-h">
                <svg class="ic" aria-hidden="true"><use href="#i-key"/></svg>
                API Keys <span class="muted">GET/POST /api/api-keys · rotate · delete</span>
                <span class="spacer"></span>
                <span class="muted">点「详情」看权限与使用记录</span>
              </div>
              <div class="card-b">
                <div v-if="UI.err" id="akListErr" class="ak-err on">{{ UI.err }}</div>
                <div v-if="UI.actionErr" id="akActionErr" class="ak-err on">{{ UI.actionErr }}</div>
                <table class="mini">
                  <thead>
                    <tr>
                      <th>名称</th><th>前缀</th><th>权限</th><th>允许连接</th><th>Schema</th>
                      <th>过期</th><th>限速</th><th>状态</th><th></th>
                    </tr>
                  </thead>
                  <tbody>
                    <template v-if="UI.keys.length">
                      <tr
                        v-for="(k, idx) in UI.keys.slice(0, 200)" :key="k.name"
                        :style="k.name === UI.selName ? 'background:var(--accent-soft)' : ''">
                        <td class="mono">{{ k.name }}</td>
                        <td class="mono dim">{{ k.key_prefix || '—' }}<template v-if="k.key_prefix">…</template></td>
                        <td><span class="badge y">{{ (k.permissions || []).length }} 项</span></td>
                        <td class="mono">{{ connsText(k) }}</td>
                        <td class="mono">{{ schemasText(k) }}</td>
                        <td class="mono">{{ expiryText(k) }}</td>
                        <td class="mono dim" :title="rateTitle(k)">{{ rateText(k) }}</td>
                        <td><span class="badge" :class="keyStatus(k)[1]">{{ keyStatus(k)[0] }}</span></td>
                        <td class="right ak-rowacts">
                          <button type="button" class="btn ghost ak-sel" data-ak-act="sel" :data-ak-name="k.name" :data-i="idx" :disabled="busyAll" @click="onSelectKey(k.name)">详情</button>
                          <button type="button" class="btn ghost ak-rot" data-ak-act="rotate" :data-ak-name="k.name" :data-i="idx" :disabled="busyAll" @click="doRotate(k.name)">轮换</button>
                          <button type="button" class="btn ghost ak-tog" data-ak-act="toggle" :data-ak-name="k.name" :data-i="idx" :disabled="busyAll" @click="doToggle(k.name)">{{ k.enabled ? '停用' : '启用' }}</button>
                          <button type="button" class="btn ghost ak-del" data-ak-act="delete" :data-ak-name="k.name" :data-i="idx" :disabled="busyAll" @click="doDelete(k.name)">删除</button>
                        </td>
                      </tr>
                    </template>
                    <tr v-else>
                      <td colspan="9" class="dim" style="text-align:center;padding:14px">还没有 API Key</td>
                    </tr>
                  </tbody>
                </table>
                <div v-if="UI.keys.length > 200" class="muted ak-note">
                  列表共 {{ UI.keys.length }} 个 Key，仅渲染前 200 条。
                </div>
              </div>
            </div>

            <!-- ===== Key 详情：权限配置 / 使用记录 ===== -->
            <div v-if="selectedKey" class="card" style="margin-top:12px" id="akDetailCard">
              <div class="card-h">
                <svg class="ic" aria-hidden="true"><use href="#i-edit"/></svg>
                Key 详情 · <span class="mono">{{ selectedKey.name }}</span>
                <span class="muted mono">{{ selectedKey.key_prefix }}…</span>
                <span class="spacer"></span>
                <span class="badge" :class="keyStatus(selectedKey)[1]">{{ keyStatus(selectedKey)[0] }}</span>
                <span
                  class="muted mono" style="margin-left:8px"
                  :title="'实际查询：GET /api/audit?actor=apikey:' + selectedKey.name">
                  /api/api-keys · /api/audit?key={{ selectedKey.name }}
                </span>
              </div>
              <div class="card-b">
                <div class="um-tabs" style="display:flex;gap:6px">
                  <button
                    type="button" class="tb-btn" :class="{ on: UI.detailTab === 'perms' }"
                    data-dt="perms" @click="switchDetailTab('perms')">
                    权限配置（已选 {{ Detail.perms.length }} / {{ PERM_TOTAL }}）
                  </button>
                  <button
                    type="button" class="tb-btn" :class="{ on: UI.detailTab === 'usage' }"
                    data-dt="usage" @click="switchDetailTab('usage')">
                    使用记录（{{ usageCount }}）
                  </button>
                </div>
                <div v-if="UI.detailErr" id="akDetailErr" class="ak-err on">{{ UI.detailErr }}</div>

                <!-- 权限配置 -->
                <template v-if="UI.detailTab === 'perms'">
                  <div class="du-sec-t" style="margin:10px 0 4px">
                    权限精确到每个功能（{{ selectedKey.name }} · 与 REST / MCP / 后台任务共用）
                  </div>
                  <div class="muted" style="font-size:11.5px;margin-bottom:6px">
                    后端 /api/api-keys 接受下列 {{ PERM_TOTAL }} 项权限键（security:manage 不允许授予给 API Key）。
                  </div>
                  <div class="preview-actions" style="padding:0 0 8px;border:0">
                    <button type="button" class="btn ghost" data-pp="all" :disabled="busyAll" @click="applyPreset('all')">全选</button>
                    <button type="button" class="btn ghost" data-pp="rw" :disabled="busyAll" @click="applyPreset('rw')">读写预设</button>
                    <button type="button" class="btn ghost" data-pp="ro" :disabled="busyAll" @click="applyPreset('ro')">只读预设</button>
                    <button type="button" class="btn ghost" data-pp="clear" :disabled="busyAll" @click="applyPreset('clear')">清空</button>
                    <span class="spacer"></span>
                    <span class="muted" style="font-size:12px">已选 {{ Detail.perms.length }} 项</span>
                  </div>
                  <template v-for="gr in PERM_GROUPS" :key="gr.g">
                    <div class="du-sub" style="margin-top:8px">{{ gr.g }}</div>
                    <div class="du-checks" style="grid-template-columns:repeat(auto-fill,minmax(250px,1fr))">
                      <label v-for="it in gr.items" :key="it[0]" :title="it[0]">
                        <input type="checkbox" class="ak-perm" :data-p="it[0]" :value="it[0]" v-model="Detail.perms">
                        <span>{{ it[1] }} <span class="dim mono" style="font-size:10.5px">{{ it[0] }}</span></span>
                      </label>
                    </div>
                  </template>
                  <div class="du-form" style="margin-top:10px">
                    <label class="field">允许连接
                      <input
                        class="inp" id="akDConns" v-model="Detail.conns" list="akConnList"
                        placeholder="例如 devdb-mysql（全部已连接 / 留空 = 不限制）" autocomplete="off">
                    </label>
                    <label class="field">Schema
                      <input
                        class="inp" id="akDSchemas" v-model="Detail.schemas"
                        placeholder="例如 devdb（* / 留空 = 不限制）" autocomplete="off">
                    </label>
                    <label class="field">限速
                      <input
                        class="inp" id="akDRate" :value="Detail.rate || '—'" disabled
                        title="后端 /api/api-keys 未提供限速字段（只读）">
                    </label>
                    <label class="field">过期时间
                      <select class="inp" id="akDExp" v-model="Detail.exp">
                        <option value="keep">保持当前（{{ expiryText(selectedKey) }}）</option>
                        <option value="30">30 天</option>
                        <option value="90">90 天</option>
                        <option value="365">365 天</option>
                        <option value="0">永不过期</option>
                      </select>
                    </label>
                  </div>
                  <div class="preview-actions" style="padding:10px 0 0;border:0">
                    <button
                      type="button" class="btn run" id="akSavePerms" data-ak-act="save-detail"
                      :disabled="busyAll || UI.saving" @click="saveDetail">
                      <span v-if="UI.saving" class="spin"></span>
                      <svg v-else class="ic" aria-hidden="true"><use href="#i-check"/></svg>保存权限
                    </button>
                  </div>
                </template>

                <!-- 使用记录 -->
                <template v-else>
                  <div class="preview-actions" style="padding:10px 0 8px;border:0;gap:8px">
                    <select class="inp" id="akUFilter" v-model="U.filter" style="width:120px;height:28px">
                      <option value="all">全部结果</option>
                      <option value="ok">仅成功</option>
                      <option value="deny">仅拒绝/错误</option>
                    </select>
                    <select class="inp" id="akUMethod" v-model="U.method" style="width:100px;height:28px">
                      <option value="all">全部来源</option>
                      <option value="REST">REST</option>
                      <option value="MCP">MCP</option>
                    </select>
                    <input
                      class="inp" id="akUQ" v-model="U.q" placeholder="搜索动作 / SQL / 连接"
                      style="flex:1;min-width:140px;height:28px" autocomplete="off">
                    <button type="button" class="btn ghost" id="akUExport" :disabled="!UI.keys.length || U.loading" @click="exportUsageCsv">
                      <svg class="ic" aria-hidden="true"><use href="#i-down"/></svg>导出 CSV
                    </button>
                    <button type="button" class="btn ghost" id="akUClear" :disabled="busyAll" @click="askClearAudit">清空记录</button>
                  </div>
                  <div v-if="U.err" id="akUsageErr" class="ak-err on">
                    {{ U.err }}
                    <button type="button" class="btn ghost" style="margin-left:6px;height:24px" data-ak-act="usage-refresh" :disabled="U.loading" @click="refreshUsage">重试</button>
                  </div>
                  <div v-else-if="U.loading && !U.loaded" class="muted" style="padding:12px 0"><span class="spin"></span> 加载中…</div>
                  <template v-else>
                    <table class="mini">
                      <thead>
                        <tr>
                          <th>时间</th><th>来源</th><th>动作</th><th>连接</th>
                          <th>摘要</th><th>状态</th><th>耗时</th><th>IP</th>
                        </tr>
                      </thead>
                      <tbody>
                        <template v-if="filteredUsageRows.length">
                          <tr v-for="(e, idx) in filteredUsageRows" :key="(e && e.id !== undefined ? e.id : idx)">
                            <td class="mono dim">{{ fmtCellTime(e && e.ts) }}</td>
                            <td><span class="badge" :class="usageSource(e) === 'MCP' ? 'y' : 'n'">{{ usageSource(e) }}</span></td>
                            <td class="mono" :title="txt(e && e.action)">{{ usageAction(e) }}</td>
                            <td class="mono">{{ txt(e && e.connection_id) || '—' }}</td>
                            <td>
                              <span v-if="usageSummary(e) !== '—'" class="ak-sum mono" :title="usageSummary(e)">{{ usageSummary(e) }}</span>
                              <span v-else class="dim">—</span>
                            </td>
                            <td>
                              <span class="badge" :class="usageStatus(e).cls" :title="usageStatus(e).title">{{ usageStatus(e).text }}</span>
                            </td>
                            <td class="mono">{{ elapsedText(e) }}</td>
                            <td class="mono dim" title="后端 /api/audit 未记录来源 IP">{{ usageIp(e) }}</td>
                          </tr>
                        </template>
                        <tr v-else>
                          <td colspan="8" class="dim" style="text-align:center;padding:12px">没有匹配的使用记录</td>
                        </tr>
                      </tbody>
                    </table>
                    <div class="muted" style="font-size:11.5px;margin-top:6px">
                      使用记录来自审计（/api/audit 过滤 key）；越权请求返回 403、过期/停用 Key 返回 401，均在此留痕。
                    </div>
                    <div v-if="U.loaded" class="muted" style="font-size:11.5px;margin-top:4px">
                      已载入最近 {{ U.entries.length }} 条<template v-if="U.hasMore">（后端单次最多返回 1000 条，更早记录未载入）</template>
                    </div>
                  </template>
                </template>
              </div>
            </div>

            <!-- ===== 新建 API Key ===== -->
            <div class="card" style="margin-top:12px" id="akCreateCard">
              <div class="card-h">
                <svg class="ic" aria-hidden="true"><use href="#i-plus"/></svg>
                新建 API Key <span class="muted">POST /api/api-keys</span>
              </div>
              <div class="card-b">
                <div v-if="UI.createErr" id="akCreateErr" class="ak-err on">{{ UI.createErr }}</div>
                <div class="du-form">
                  <label class="field">名称
                    <input
                      class="inp" id="akName" v-model="Create.name" placeholder="例如：report-bot"
                      autocomplete="off" title="同名时后端按更新元数据处理，不会重新发密钥"
                      @keyup.enter="createKey">
                  </label>
                  <label class="field">允许连接
                    <input
                      class="inp" id="akConns" v-model="Create.conns" list="akConnList"
                      placeholder="例如：devdb-mysql（留空 = 全部已连接）" autocomplete="off">
                  </label>
                  <label class="field">Schema
                    <input
                      class="inp" id="akSchemas" v-model="Create.schemas"
                      placeholder="例如：devdb（留空 = *）" autocomplete="off">
                  </label>
                  <label class="field">有效期
                    <select class="inp" id="akExp" v-model="Create.exp">
                      <option value="30">30 天</option>
                      <option value="90">90 天</option>
                      <option value="365">365 天</option>
                      <option value="0">永不过期</option>
                    </select>
                  </label>
                  <label class="field">权限预设
                    <select class="inp" id="akPreset" v-model="Create.preset">
                      <option value="ro">只读（MCP 查询）</option>
                      <option value="rw">读写</option>
                      <option value="custom">自定义（创建后在详情里配置）</option>
                    </select>
                  </label>
                </div>
                <div class="preview-actions" style="padding:10px 0 0;border:0">
                  <button
                    type="button" class="btn run" id="akCreate" data-ak-act="create"
                    :disabled="busyAll || UI.creating" @click="createKey">
                    <span v-if="UI.creating" class="spin"></span>
                    <svg v-else class="ic" aria-hidden="true"><use href="#i-plus"/></svg>创建 Key
                  </button>
                </div>
              </div>
            </div>

            <!-- ===== 调用方式 ===== -->
            <div class="card" style="margin-top:12px">
              <div class="card-h">
                <svg class="ic" aria-hidden="true"><use href="#i-proc"/></svg>
                调用方式
              </div>
              <div class="card-b">
                <pre class="mono du-sql">curl -H "Authorization: Bearer uvc_…" http://127.0.0.1:8730/api/query
curl -H "Authorization: Bearer uvc_…" -X POST http://127.0.0.1:8730/mcp -d '{"jsonrpc":"2.0","id":1,"method":"tools/list"}'
MCP / REST 共用同一把 Key：按勾选的权限组鉴权（越权 403 / 过期或停用 401），审计记录 key 名称与来源。</pre>
              </div>
            </div>
          </template>
        </div>

        <datalist id="akConnList">
          <option v-for="c in realConnOptions" :key="c.value" :value="c.value"></option>
        </datalist>

        <!-- 明文 secret 只显示一次 -->
        <div v-if="secretModal.open" class="modal-backdrop ak-secret-modal" @click.self="closeModal">
          <div class="modal" style="width:460px" role="dialog" aria-modal="true">
            <div class="modal-h">
              <span>{{ secretModal.title }}</span>
              <span class="spacer"></span>
              <button type="button" class="icon-btn" data-x title="关闭" @click="closeModal">
                <svg class="ic" aria-hidden="true"><use href="#i-x"/></svg>
              </button>
            </div>
            <div class="modal-b">
              <div class="muted" style="font-size:12px;margin-bottom:8px">
                明文 secret 只显示这一次，请立即保存（服务端只保存 salted SHA-256）。
              </div>
              <div class="ak-secret-row">
                <code class="mono ak-secret" id="akSecret">{{ secretModal.secret }}</code>
                <button type="button" class="btn run" data-copy @click="copyText(secretModal.secret)">
                  <svg class="ic" aria-hidden="true"><use href="#i-copy"/></svg>复制
                </button>
              </div>
            </div>
            <div class="modal-f">
              <span class="spacer"></span>
              <button type="button" class="btn ghost" data-x @click="closeModal">关闭</button>
            </div>
          </div>
        </div>

        <!-- 二次确认弹窗 -->
        <div v-if="confirmState.open" class="modal-backdrop" id="confirmModal" style="z-index:260" @click.self="closeConfirm(false)">
          <div class="modal" style="width:450px" role="alertdialog" aria-modal="true" :aria-label="confirmState.title">
            <div class="modal-h">
              <span class="cf-ico" :class="confirmState.danger ? 'danger' : 'warn'">
                <svg class="ic" aria-hidden="true"><use :href="confirmState.danger ? '#i-tr' : '#i-plan'"/></svg>
              </span>
              <span>{{ confirmState.title }}</span>
              <span class="spacer"></span>
              <button type="button" class="icon-btn" id="cfX" title="关闭" @click="closeConfirm(false)">
                <svg class="ic" aria-hidden="true"><use href="#i-x"/></svg>
              </button>
            </div>
            <div class="modal-b">
              <div v-if="confirmState.target" class="cf-target">{{ confirmState.target }}</div>
              <div class="cf-msg">{{ confirmState.message }}</div>
              <div v-if="confirmState.detail" class="cf-detail mono">{{ confirmState.detail }}</div>
              <label class="cf-ack">
                <input type="checkbox" id="cfAck" v-model="confirmState.ack">
                我已确认要对以上对象执行「{{ confirmState.action }}」，并了解其影响
              </label>
            </div>
            <div class="modal-f">
              <button type="button" class="btn ghost" id="cfCancel" @click="closeConfirm(false)">取消</button>
              <span class="spacer"></span>
              <button type="button" class="btn danger" id="cfOk" :disabled="!confirmState.ack" @click="closeConfirm(true)">
                <svg class="ic" aria-hidden="true"><use href="#i-check"/></svg><span>{{ confirmState.okText }}</span>
              </button>
            </div>
          </div>
        </div>
      </div>
    </div>
  </div>
</template>

<style>
.ak-wrap .kpis{grid-template-columns:repeat(5,minmax(0,1fr))}
@media(max-width:900px){.ak-wrap .kpis{grid-template-columns:repeat(3,minmax(0,1fr))}}
.ak-err{color:var(--danger);font-size:12px;white-space:pre-wrap;word-break:break-word;display:none;margin:6px 0}
.ak-err.on{display:block}
.ak-wrap .card-b{overflow-x:auto}
.ak-wrap .card{min-width:0}
.ak-wrap .um-tabs{flex-wrap:wrap}
.ak-wrap .du-form .field{min-width:0}
.ak-wrap .du-form .inp{min-width:0}
.ak-sum{display:inline-block;max-width:240px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;vertical-align:bottom}
.ak-rowacts{white-space:nowrap}
.ak-rowacts .btn{font-size:11px;padding:3px 8px;margin-left:4px}
.ak-secret-row{display:flex;gap:8px;align-items:center;min-width:0}
.ak-secret{flex:1;min-width:0;padding:8px 10px;border:1px solid var(--border);border-radius:8px;background:var(--bg-soft);word-break:break-all;font-family:var(--font-mono);font-size:12px}
.ak-note{font-size:11.5px;margin-top:8px}
.ak-wrap .modal{max-width:calc(100vw - 32px)}
@media(max-width:820px){
  .ak-wrap .card-b > table{display:block;overflow-x:auto;white-space:nowrap}
  .ak-wrap .ak-rowacts .btn{min-height:30px}
  .ak-wrap .preview-actions{flex-wrap:wrap;gap:6px}
  .ak-wrap .du-checks{grid-template-columns:1fr!important}
  .ak-wrap .du-form{grid-template-columns:1fr}
  .ak-wrap .du-form .inp,.ak-wrap .du-form select{width:100%;box-sizing:border-box}
  .ak-wrap .du-form .btn{min-height:36px}
  .ak-wrap .modal-f .btn{min-height:36px}
  .ak-wrap .du-checks label{white-space:normal}
}
@media(max-width:560px){
  .ak-wrap .kpis{grid-template-columns:repeat(2,minmax(0,1fr))}
}
</style>
