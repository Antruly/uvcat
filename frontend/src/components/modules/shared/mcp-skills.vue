<script setup>
import { reactive, computed, watch, onMounted, onBeforeUnmount, nextTick } from 'vue'
import { toast } from '../../../store'
import {
  fetchSkills, fetchSkill, installSkill, uploadSkill, enableSkill, deleteSkill, downloadSkill,
  fetchMcpAudit, createApiKey, deleteApiKey, mcpPost,
  txt, netErr, apiErr, errText, rpcError
} from './mcp-skills/mcpSkillsApi'
import {
  fmtMs, fmtTs, cellText, byteSize, emptyUploadFields, buildCfg, effectiveStructured,
  modalText, copyText
} from './mcp-skills/mcpSkillsHelpers'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

let alive = true
const ABORT = {}

const UI = reactive({
  tab: 'skills',
  instName: '',
  key: '',
  keyName: '',
  keyPrefix: '',
  keyBusy: '',
  keySeq: 0,
  mcpErr: '',
  upload: { open: false, err: '', busy: false, seq: 0, fields: emptyUploadFields() },
  skills: {
    loaded: false, loading: false, err: '', actionErr: '',
    items: [], count: 0, storage: '', skillsDir: '',
    seq: 0, actSeq: 0, detailSeq: 0, busyOp: ''
  },
  mcp: {
    handshaked: false, loading: false,
    protocolVersion: '', server: null, capabilities: null, instructions: '',
    tools: [], resources: [], conns: [],
    toolSel: '', argText: '{}',
    callBusy: false, callErr: '', callOut: null,
    readBusy: '', resErr: '',
    rpcId: 0, seq: 0, callSeq: 0, readSeq: 0
  },
  audit: { loaded: false, loading: false, err: '', entries: [], count: 0, hasMore: false, storage: '', seq: 0 }
})

const modal = reactive({ open: false, title: '', meta: '', text: '' })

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

/* ---------- 计算属性 ---------- */
const origin = computed(() => (typeof location !== 'undefined' && location.origin) ? location.origin : '')
const endpoint = computed(() => origin.value + '/mcp')
const keyTrim = computed(() => String(UI.key || '').trim())
const keyMask = computed(() => keyTrim.value ? (keyTrim.value.slice(0, 12) + '…') : '')
const cfg = computed(() => buildCfg(UI.key, origin.value))

const skillsKpi = computed(() => {
  const items = UI.skills.items || []
  let installed = 0, enabled = 0, official = 0, custom = 0
  items.forEach(s => {
    if (s && s.installed) installed++
    if (s && s.enabled) enabled++
    if (s && s.source === 'official') official++
    else if (s && s.source === 'custom') custom++
  })
  return { total: items.length, installed, enabled, official, custom }
})

const skillsErrMsg = computed(() => {
  return [UI.skills.err, UI.skills.actionErr].filter(Boolean).join('\n')
})

const shownSkills = computed(() => (UI.skills.items || []).slice(0, 200))
const busySkills = computed(() => !!UI.skills.busyOp)

const capStates = computed(() => {
  const caps = UI.mcp.capabilities || {}
  return ['tools', 'resources', 'prompts'].map(k => {
    const on = Object.prototype.hasOwnProperty.call(caps, k) && caps[k] !== null && caps[k] !== undefined
    return { key: k, on, text: k + (on ? '' : '（无）'), cls: on ? 'g' : 'n' }
  })
})

const callOutSc = computed(() => effectiveStructured(UI.mcp.callOut))

const callOutCols = computed(() => {
  const sc = callOutSc.value
  return (sc && Array.isArray(sc.columns)) ? sc.columns.slice(0, 100) : []
})

const callOutRows = computed(() => {
  const sc = callOutSc.value
  return (sc && Array.isArray(sc.rows)) ? sc.rows.slice(0, 50) : []
})

const callOutHasTable = computed(() => {
  const sc = callOutSc.value
  return !!(sc && Array.isArray(sc.columns) && Array.isArray(sc.rows))
})

const callOutDisplay = computed(() => {
  const o = UI.mcp.callOut
  if (!o) return { shown: '', fullLen: 0, truncated: false }
  let display = o.text || ''
  if (o.text) {
    try { display = JSON.stringify(JSON.parse(o.text), null, 2) } catch (e) { display = o.text }
  }
  const fullLen = display.length
  const truncated = fullLen > 4000
  let shown = truncated ? display.slice(0, 4000) : display
  if (!shown) shown = '（空响应）'
  if (truncated) shown += '\n…（已截断，全文共 ' + fullLen + ' 字符，完整原文已存 window.__uvLastMcpCall.raw）'
  return { shown, fullLen, truncated }
})

const auditStorageText = computed(() => UI.audit.storage || UI.skills.storage || '—')
const auditRows = computed(() => (UI.audit.entries || []).slice(0, 50))
const auditEmptyText = computed(() => {
  if (UI.audit.err) return '—'
  return UI.audit.loaded ? '暂无 MCP 调用记录（通过 /mcp 调用 uvcat_query 后会出现在这里）' : '加载中…'
})

const modalShown = computed(() => modalText(modal.text))

function colName(c) {
  return (c && c.name !== undefined) ? c.name : c
}
function colType(c) {
  return (c && c.type !== undefined) ? c.type : ''
}
function cellAt(row, c, i) {
  const cname = colName(c)
  const v = Array.isArray(row) ? row[i] : (row ? row[cname] : undefined)
  return cellText(v)
}
function sourceText(s) {
  if (s && s.source === 'official') return 'official'
  if (s && s.source === 'custom') return 'custom'
  return txt(s && s.source) || 'unknown'
}
function sourceClass(s) {
  return (s && s.source === 'official') ? 'ms-b-official' : 'ms-b-custom'
}
function skillStatus(s) {
  if (!s || !s.installed) return ['未安装', 'n']
  return s.enabled ? ['已安装·启用', 'g'] : ['已安装·停用', 'y']
}
function findByKey(name) {
  return (UI.skills.items || []).find(s => s && s.name === name) || null
}

/* ---------- 弹窗 ---------- */
function openModal(title, meta, text) {
  modal.open = true
  modal.title = txt(title)
  modal.meta = txt(meta)
  modal.text = txt(text)
}
function closeModal() {
  modal.open = false
  modal.title = ''
  modal.meta = ''
  modal.text = ''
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

function onKey(e) {
  if (e.key !== 'Escape') return
  if (confirmState.open) {
    e.preventDefault()
    closeConfirm(false)
    return
  }
  if (modal.open) {
    e.preventDefault()
    closeModal()
  }
}

/* ---------- Skills ---------- */
async function loadSkills(force) {
  if (UI.skills.loading && !force) return
  UI.skills.seq++
  const seq = UI.skills.seq
  UI.skills.loading = true
  UI.skills.err = ''
  UI.skills.actionErr = ''
  try {
    const j = await fetchSkills()
    if (!alive || seq !== UI.skills.seq) return
    UI.skills.loading = false
    if (apiErr(j)) {
      UI.skills.err = errText(j, '读取技能列表失败')
      return
    }
    const items = Array.isArray(j.skills) ? j.skills : []
    UI.skills.items = items
    UI.skills.count = (typeof j.count === 'number') ? j.count : items.length
    UI.skills.storage = j.storage ? String(j.storage) : ''
    UI.skills.skillsDir = j.skills_dir ? String(j.skills_dir) : ''
    UI.skills.loaded = true
  } catch (e) {
    if (!alive || seq !== UI.skills.seq) return
    UI.skills.loading = false
    UI.skills.err = netErr(e)
  }
}

async function doInstallName() {
  if (UI.skills.busyOp) return
  const name = String(UI.instName || '').trim()
  UI.skills.actionErr = ''
  if (!name) {
    UI.skills.actionErr = '请输入技能名称'
    return
  }
  UI.skills.busyOp = 'install-name'
  const seq = ++UI.skills.actSeq
  try {
    const j = await installSkill(name)
    if (!alive || seq !== UI.skills.actSeq) return
    UI.skills.busyOp = ''
    if (apiErr(j)) {
      UI.skills.actionErr = errText(j, '安装技能失败')
      return
    }
    toast('已安装技能 ' + name)
    loadSkills(true)
  } catch (e) {
    if (!alive || seq !== UI.skills.actSeq) return
    UI.skills.busyOp = ''
    UI.skills.actionErr = netErr(e)
  }
}

async function doInstall(name) {
  if (UI.skills.busyOp) return
  UI.skills.busyOp = 'install:' + name
  UI.skills.actionErr = ''
  const seq = ++UI.skills.actSeq
  try {
    const j = await installSkill(name)
    if (!alive || seq !== UI.skills.actSeq) return
    UI.skills.busyOp = ''
    if (apiErr(j)) {
      UI.skills.actionErr = errText(j, '安装技能失败')
      return
    }
    toast('已安装技能 ' + name)
    loadSkills(true)
  } catch (e) {
    if (!alive || seq !== UI.skills.actSeq) return
    UI.skills.busyOp = ''
    UI.skills.actionErr = netErr(e)
  }
}

async function doToggle(name, nextEnabled) {
  if (UI.skills.busyOp) return
  UI.skills.busyOp = 'toggle:' + name
  UI.skills.actionErr = ''
  const seq = ++UI.skills.actSeq
  try {
    const j = await enableSkill(name, !!nextEnabled)
    if (!alive || seq !== UI.skills.actSeq) return
    UI.skills.busyOp = ''
    if (apiErr(j)) {
      UI.skills.actionErr = errText(j, '更新技能状态失败')
      return
    }
    toast((nextEnabled ? '已启用技能 ' : '已停用技能 ') + name)
    loadSkills(true)
  } catch (e) {
    if (!alive || seq !== UI.skills.actSeq) return
    UI.skills.busyOp = ''
    UI.skills.actionErr = netErr(e)
  }
}

async function doDelete(name, official) {
  if (UI.skills.busyOp) return
  const sk = findByKey(name)
  const yes = await askConfirm({
    action: '删除',
    title: (official ? '卸载技能 ' : '删除技能 ') + name,
    target: (sk && sk.path) ? String(sk.path) : name,
    message: official
      ? '卸载后该官方技能回到未安装状态，可再次安装。'
      : '删除后自定义技能的 SKILL.md 及其定义将从存储中移除，不可恢复。',
    okText: '删除',
    danger: true
  })
  if (!yes || !alive || UI.skills.busyOp) return
  UI.skills.busyOp = 'delete:' + name
  UI.skills.actionErr = ''
  const seq = ++UI.skills.actSeq
  try {
    const j = await deleteSkill(name)
    if (!alive || seq !== UI.skills.actSeq) return
    UI.skills.busyOp = ''
    if (apiErr(j)) {
      UI.skills.actionErr = errText(j, '删除技能失败')
      return
    }
    toast((official ? '已卸载技能 ' : '已删除技能 ') + name)
    loadSkills(true)
  } catch (e) {
    if (!alive || seq !== UI.skills.actSeq) return
    UI.skills.busyOp = ''
    UI.skills.actionErr = netErr(e)
  }
}

async function doView(name) {
  if (UI.skills.busyOp) return
  UI.skills.detailSeq++
  const seq = UI.skills.detailSeq
  UI.skills.busyOp = 'view:' + name
  UI.skills.actionErr = ''
  try {
    const j = await fetchSkill(name)
    if (!alive || seq !== UI.skills.detailSeq) return
    UI.skills.busyOp = ''
    if (apiErr(j) || !j.skill) {
      UI.skills.actionErr = errText(j, '读取技能详情失败')
      return
    }
    const sk = j.skill || {}
    const content = txt(sk.content)
    const bytes = byteSize(content)
    const meta = 'name: ' + txt(sk.name || name) +
      ' · version: ' + (txt(sk.version) || '—') +
      ' · source: ' + (txt(sk.source) || '—') +
      ' · ' + bytes + ' 字节'
    openModal('技能 · ' + txt(sk.name || name), meta, content)
  } catch (e) {
    if (!alive || seq !== UI.skills.detailSeq) return
    UI.skills.busyOp = ''
    UI.skills.actionErr = netErr(e)
  }
}

async function doDownload(name) {
  if (UI.skills.busyOp) return
  UI.skills.busyOp = 'download:' + name
  UI.skills.actionErr = ''
  const seq = ++UI.skills.actSeq
  try {
    const body = await downloadSkill(name)
    if (!alive || seq !== UI.skills.actSeq) return
    UI.skills.busyOp = ''
    const text = txt(body)
    const bytes = byteSize(text)
    const filename = name + '-SKILL.md'
    window.__uvLastSkillDownload = { name, filename, bytes, text }
    try {
      const blob = new Blob([text], { type: 'text/markdown;charset=utf-8' })
      const url = URL.createObjectURL(blob)
      const a = document.createElement('a')
      a.href = url
      a.download = filename
      document.body.appendChild(a)
      a.click()
      a.remove()
      setTimeout(() => { try { URL.revokeObjectURL(url) } catch (e) {} }, 1000)
    } catch (e) {}
    toast('已下载 ' + filename + '（' + bytes + ' 字节）')
  } catch (e) {
    if (!alive || seq !== UI.skills.actSeq) return
    UI.skills.busyOp = ''
    const msg = netErr(e)
    UI.skills.actionErr = msg
    toast(msg, 'i-x')
  }
}

async function doUpload() {
  if (UI.upload.busy) return
  const f = UI.upload.fields
  const name = String(f.name || '').trim()
  const content = String(f.content || '')
  let msg = ''
  if (!name) msg = '请输入技能名称 name'
  else if (!/^[a-z0-9][a-z0-9._-]*$/.test(name)) msg = '技能名称不合法：需以小写字母或数字开头，且仅包含小写字母、数字、点、下划线或连字符'
  else if (!content.trim()) msg = '请输入技能内容 content'
  if (msg) {
    UI.upload.err = msg
    return
  }
  UI.upload.err = ''
  UI.upload.busy = true
  UI.upload.seq++
  const seq = UI.upload.seq
  const body = { name, content }
  if (String(f.title || '').trim()) body.title = String(f.title).trim()
  if (String(f.desc || '').trim()) body.description = String(f.desc).trim()
  try {
    const j = await uploadSkill(body)
    if (!alive || seq !== UI.upload.seq) return
    UI.upload.busy = false
    if (apiErr(j)) {
      UI.upload.err = errText(j, '上传技能失败')
      return
    }
    UI.upload.open = false
    UI.upload.err = ''
    UI.upload.fields = emptyUploadFields()
    toast('已上传自定义技能 ' + name)
    loadSkills(true)
  } catch (e) {
    if (!alive || seq !== UI.upload.seq) return
    UI.upload.busy = false
    UI.upload.err = netErr(e)
  }
}

function openUpload() {
  if (UI.upload.busy) return
  UI.upload.open = true
  UI.upload.err = ''
  UI.upload.fields = emptyUploadFields()
  nextTick(() => {
    try {
      const el = document.getElementById('msUpName')
      if (el) el.focus()
    } catch (e) {}
  })
}
function cancelUpload() {
  if (UI.upload.busy) return
  UI.upload.open = false
  UI.upload.err = ''
  UI.upload.fields = emptyUploadFields()
}

/* ---------- MCP / Key ---------- */
async function generateKey() {
  if (UI.keyBusy) return
  UI.keySeq++
  const seq = UI.keySeq
  UI.keyBusy = 'gen'
  UI.mcpErr = ''
  try {
    const j = await createApiKey({
      name: 'ui-mcp-' + Date.now(),
      permissions: ['data:real', 'data:edit']
    })
    if (!alive || seq !== UI.keySeq) return
    UI.keyBusy = ''
    if (apiErr(j)) {
      UI.mcpErr = errText(j, '生成测试 Key 失败')
      return
    }
    if (!j.key) {
      UI.mcpErr = '生成测试 Key 失败：响应缺少 key'
      return
    }
    UI.key = String(j.key)
    const ak = j.api_key || {}
    UI.keyName = ak.name ? String(ak.name) : ''
    UI.keyPrefix = ak.key_prefix ? String(ak.key_prefix) : ''
    toast('已生成测试 Key' + (UI.keyName ? '：' + UI.keyName : ''))
  } catch (e) {
    if (!alive || seq !== UI.keySeq) return
    UI.keyBusy = ''
    UI.mcpErr = netErr(e)
  }
}

async function deleteTestKey() {
  if (UI.keyBusy) return
  const nm = UI.keyName
  if (!nm) return
  const yes = await askConfirm({
    action: '删除',
    title: '删除测试 API Key',
    target: nm,
    message: '删除后使用该 Key 的 MCP 请求将立即失败，且无法恢复。',
    okText: '删除',
    danger: true
  })
  if (!yes || !alive || UI.keyBusy) return
  UI.keySeq++
  const seq = UI.keySeq
  UI.keyBusy = 'del'
  UI.mcpErr = ''
  try {
    const j = await deleteApiKey(nm)
    if (!alive || seq !== UI.keySeq) return
    UI.keyBusy = ''
    if (apiErr(j)) {
      UI.mcpErr = errText(j, '删除测试 Key 失败')
      return
    }
    if (j.removed === false) {
      UI.mcpErr = (j && j.error) ? String(j.error) : ('删除失败：API Key 不存在（' + nm + '）')
      return
    }
    UI.key = ''
    UI.keyName = ''
    UI.keyPrefix = ''
    toast('已删除测试 API Key：' + nm)
  } catch (e) {
    if (!alive || seq !== UI.keySeq) return
    UI.keyBusy = ''
    UI.mcpErr = netErr(e)
  }
}

async function doHandshake() {
  if (UI.mcp.loading) return
  UI.mcp.seq++
  const seq = UI.mcp.seq
  UI.mcp.loading = true
  UI.mcpErr = ''
  UI.mcp.callErr = ''
  const t0 = Date.now()
  const partial = { protocolVersion: '', server: null, capabilities: null, instructions: '', tools: [], resources: [], conns: [] }
  function guard() {
    if (seq !== UI.mcp.seq || !alive) throw ABORT
  }
  async function rpc(method, params) {
    guard()
    const id = ++UI.mcp.rpcId
    const j = await mcpPost({ jsonrpc: '2.0', id, method, params: params || {} }, UI.key)
    guard()
    if (!j || j.__status !== 200 || j.error || j.result === undefined) {
      throw new Error(rpcError(j, method + ' 失败'))
    }
    return j.result
  }
  try {
    const res = await rpc('initialize', {
      protocolVersion: '2025-03-26',
      capabilities: {},
      clientInfo: { name: 'uvcat-web', version: '1.0' }
    })
    guard()
    partial.protocolVersion = txt(res && res.protocolVersion)
    partial.server = (res && res.serverInfo) ? res.serverInfo : null
    partial.capabilities = (res && res.capabilities) ? res.capabilities : null
    partial.instructions = txt(res && res.instructions)
    await rpc('ping', {})
    const tr = await rpc('tools/list', {})
    guard()
    partial.tools = (tr && Array.isArray(tr.tools)) ? tr.tools : []
    const rr = await rpc('resources/list', {})
    guard()
    partial.resources = (rr && Array.isArray(rr.resources)) ? rr.resources : []
    const cr = await rpc('tools/call', { name: 'uvcat_list_connections', arguments: {} })
    guard()
    let callText = ''
    if (cr && cr.content && cr.content[0]) callText = txt(cr.content[0].text)
    if (cr && cr.isError) {
      throw new Error('uvcat_list_connections 返回错误：' + callText)
    }
    let payload = null
    if (cr && cr.structuredContent && typeof cr.structuredContent === 'object') payload = cr.structuredContent
    if (!payload && callText) {
      try { payload = JSON.parse(callText) } catch (e) {}
    }
    partial.conns = (payload && Array.isArray(payload.connections)) ? payload.connections : []
    guard()
    UI.mcp.handshaked = true
    UI.mcp.protocolVersion = partial.protocolVersion
    UI.mcp.server = partial.server
    UI.mcp.capabilities = partial.capabilities || {}
    UI.mcp.instructions = partial.instructions
    UI.mcp.tools = partial.tools
    UI.mcp.resources = partial.resources
    UI.mcp.conns = partial.conns
    UI.mcp.loading = false
    UI.mcpErr = ''
    UI.mcp.resErr = ''
    UI.mcp.callOut = null
    window.__uvLastMcpHandshake = {
      ok: true,
      protocolVersion: UI.mcp.protocolVersion,
      server: {
        name: (partial.server && partial.server.name) ? String(partial.server.name) : '',
        version: (partial.server && partial.server.version) ? String(partial.server.version) : ''
      },
      tools: partial.tools.length,
      resources: partial.resources.length,
      connections: partial.conns.length,
      elapsed_ms: Date.now() - t0
    }
  } catch (e) {
    if (e === ABORT) return
    if (!alive || seq !== UI.mcp.seq) return
    const msg = netErr(e)
    UI.mcp.loading = false
    UI.mcpErr = msg
    window.__uvLastMcpHandshake = {
      ok: false,
      protocolVersion: partial.protocolVersion || '',
      server: {
        name: (partial.server && partial.server.name) ? String(partial.server.name) : '',
        version: (partial.server && partial.server.version) ? String(partial.server.version) : ''
      },
      tools: partial.tools.length,
      resources: partial.resources.length,
      connections: partial.conns.length,
      elapsed_ms: Date.now() - t0,
      error: msg
    }
  }
}

async function readResource(uri) {
  if (UI.mcp.readBusy) return
  UI.mcp.readSeq++
  const seq = UI.mcp.readSeq
  UI.mcp.readBusy = uri
  UI.mcp.resErr = ''
  try {
    const id = ++UI.mcp.rpcId
    const j = await mcpPost({ jsonrpc: '2.0', id, method: 'resources/read', params: { uri } }, UI.key)
    if (!alive || seq !== UI.mcp.readSeq) return
    UI.mcp.readBusy = ''
    if (!j || j.__status !== 200 || j.error || j.result === undefined) {
      UI.mcp.resErr = rpcError(j, 'resources/read 失败')
      return
    }
    const res = j.result || {}
    const contents = Array.isArray(res.contents) ? res.contents : []
    const c0 = contents[0] || {}
    const text = (c0.text !== undefined && c0.text !== null) ? String(c0.text) : ''
    const bytes = byteSize(text)
    const mime = c0.mimeType ? String(c0.mimeType) : 'text/markdown'
    const meta = 'uri: ' + uri + ' · mimeType: ' + mime + ' · ' + bytes + ' 字节'
    openModal('资源 · ' + uri, meta, text)
  } catch (e) {
    if (!alive || seq !== UI.mcp.readSeq) return
    UI.mcp.readBusy = ''
    UI.mcp.resErr = netErr(e)
  }
}

function fillTool(name) {
  const tools = UI.mcp.tools || []
  const tool = tools.find(t => t && t.name === name)
  if (!tool) return
  const props = (tool.inputSchema && tool.inputSchema.properties && typeof tool.inputSchema.properties === 'object')
    ? tool.inputSchema.properties : {}
  const obj = {}
  Object.keys(props).forEach(k => { obj[k] = '' })
  if (name === 'uvcat_query') {
    const c0 = (UI.mcp.conns && UI.mcp.conns[0]) ? UI.mcp.conns[0] : null
    obj.connection_id = (c0 && c0.connection_id !== undefined && c0.connection_id !== null) ? String(c0.connection_id) : ''
    obj.sql = 'SELECT 1'
  }
  UI.mcp.toolSel = name
  UI.mcp.argText = JSON.stringify(obj, null, 2)
}

async function callTool() {
  if (UI.mcp.callBusy) return
  const toolName = UI.mcp.toolSel
  UI.mcp.callErr = ''
  if (!toolName) {
    UI.mcp.callErr = '请先选择工具'
    return
  }
  let argsObj
  try {
    argsObj = JSON.parse(UI.mcp.argText)
  } catch (e) {
    UI.mcp.callErr = '参数不是合法 JSON：' + ((e && e.message) ? e.message : String(e))
    return
  }
  if (argsObj === null || typeof argsObj !== 'object' || Array.isArray(argsObj)) {
    UI.mcp.callErr = '参数不是合法 JSON：arguments 必须是 JSON 对象'
    return
  }
  UI.mcp.callSeq++
  const seq = UI.mcp.callSeq
  UI.mcp.callBusy = true
  const t0 = (window.performance && performance.now) ? performance.now() : Date.now()
  const id = ++UI.mcp.rpcId
  try {
    const j = await mcpPost({ jsonrpc: '2.0', id, method: 'tools/call', params: { name: toolName, arguments: argsObj } }, UI.key)
    if (!alive || seq !== UI.mcp.callSeq) return
    UI.mcp.callBusy = false
    const now = (window.performance && performance.now) ? performance.now() : Date.now()
    const ms = Math.max(0, Math.round(now - t0))
    if (!j || j.__status !== 200 || j.error) {
      const msg = rpcError(j, 'tools/call ' + toolName + ' 失败')
      UI.mcp.callErr = msg
      UI.mcp.callOut = null
      window.__uvLastMcpCall = { ok: false, isError: false, tool: toolName, ms, error: msg, raw: '' }
      return
    }
    const res = j.result || {}
    const isError = !!res.isError
    const content = Array.isArray(res.content) ? res.content : []
    let text = ''
    if (content.length && content[0] && content[0].text !== undefined && content[0].text !== null) {
      text = String(content[0].text)
    }
    const sc = (res.structuredContent && typeof res.structuredContent === 'object') ? res.structuredContent : null
    let eff = sc
    if (!eff && text) {
      try {
        const pv = JSON.parse(text)
        if (pv && typeof pv === 'object') eff = pv
      } catch (e) {}
    }
    UI.mcp.callErr = ''
    UI.mcp.callOut = { tool: toolName, isError, ms, text, structured: eff }
    const hook = { ok: !isError, isError, tool: toolName, ms, raw: text }
    if (eff) {
      if (Array.isArray(eff.rows)) hook.rows = eff.rows
      if (eff.elapsed_ms !== undefined) hook.elapsed_ms = eff.elapsed_ms
    }
    if (isError) {
      let errMsg = text
      try {
        const pj = JSON.parse(text)
        if (pj && pj.error) errMsg = String(pj.error)
      } catch (e2) {}
      hook.error = errMsg
    }
    window.__uvLastMcpCall = hook
  } catch (e) {
    if (!alive || seq !== UI.mcp.callSeq) return
    UI.mcp.callBusy = false
    const now2 = (window.performance && performance.now) ? performance.now() : Date.now()
    const ms2 = Math.max(0, Math.round(now2 - t0))
    const msg2 = netErr(e)
    UI.mcp.callErr = msg2
    UI.mcp.callOut = null
    window.__uvLastMcpCall = { ok: false, isError: false, tool: toolName, ms: ms2, error: msg2, raw: '' }
  }
}

/* ---------- 接入与记录 ---------- */
async function loadAudit(force) {
  if (UI.audit.loading && !force) return
  UI.audit.seq++
  const seq = UI.audit.seq
  UI.audit.loading = true
  UI.audit.err = ''
  try {
    const j = await fetchMcpAudit()
    if (!alive || seq !== UI.audit.seq) return
    UI.audit.loading = false
    if (apiErr(j)) {
      UI.audit.err = errText(j, '读取 MCP 审计记录失败')
      return
    }
    const entries = Array.isArray(j.entries) ? j.entries.slice(0, 50) : []
    UI.audit.entries = entries
    UI.audit.count = (typeof j.count === 'number') ? j.count : entries.length
    UI.audit.hasMore = !!j.has_more
    UI.audit.storage = j.storage ? String(j.storage) : ''
    UI.audit.loaded = true
    window.__uvLastMcpAudit = { count: UI.audit.count, entries: entries.slice(0, 50) }
  } catch (e) {
    if (!alive || seq !== UI.audit.seq) return
    UI.audit.loading = false
    UI.audit.err = netErr(e)
  }
}

function ensureAuditLoaded() {
  if (UI.tab !== 'docs') return
  if (UI.audit.loaded || UI.audit.loading) return
  loadAudit(false)
}

function switchTab(v) {
  if (UI.tab === v) return
  UI.tab = v
  if (UI.tab === 'docs') ensureAuditLoaded()
}

function copyCfg() {
  copyText(cfg.value)
}

watch(() => UI.mcp.tools, tools => {
  const arr = Array.isArray(tools) ? tools : []
  let found = false
  for (let i = 0; i < arr.length; i++) {
    if (arr[i] && arr[i].name === UI.mcp.toolSel) { found = true; break }
  }
  if (!found) UI.mcp.toolSel = arr.length && arr[0] ? txt(arr[0].name) : ''
})

onMounted(() => {
  window.addEventListener('keydown', onKey, true)
  loadSkills(false)
  if (UI.tab === 'docs') ensureAuditLoaded()
})

onBeforeUnmount(() => {
  alive = false
  window.removeEventListener('keydown', onKey, true)
  UI.skills.seq++
  UI.skills.actSeq++
  UI.skills.detailSeq++
  UI.skills.loading = false
  UI.skills.busyOp = ''
  UI.upload.seq++
  UI.upload.busy = false
  UI.keySeq++
  UI.keyBusy = ''
  UI.mcp.seq++
  UI.mcp.callSeq++
  UI.mcp.readSeq++
  UI.mcp.loading = false
  UI.mcp.callBusy = false
  UI.mcp.readBusy = ''
  UI.audit.seq++
  UI.audit.loading = false
  closeModal()
  if (confirmState.resolve) closeConfirm(false)
})
</script>

<template>
  <div class="pane active" :data-tab="tab && tab.id">
    <div class="pane-body">
      <div id="msRealWrap" class="ms-wrap">
        <div id="msRoot">
          <!-- 首次加载骨架 -->
          <template v-if="!UI.skills.loaded && !UI.skills.err">
            <div class="card">
              <div class="card-h">
                <svg class="ic" aria-hidden="true"><use href="#i-cat"/></svg>
                MCP / Skills <span class="muted">GET/POST /api/skills · POST /mcp</span>
              </div>
              <div class="card-b"><div class="muted">加载中…</div></div>
            </div>
          </template>

          <template v-else>
            <div class="tabs2" style="margin-top:12px">
              <button
                type="button" class="tb-btn" :class="{ on: UI.tab === 'skills' }"
                data-ms-act="tab" data-ms-v="skills" @click="switchTab('skills')">Skills</button>
              <button
                type="button" class="tb-btn" :class="{ on: UI.tab === 'mcp' }"
                data-ms-act="tab" data-ms-v="mcp" @click="switchTab('mcp')">MCP 工具</button>
              <button
                type="button" class="tb-btn" :class="{ on: UI.tab === 'docs' }"
                data-ms-act="tab" data-ms-v="docs" @click="switchTab('docs')">接入与记录</button>
            </div>

            <!-- ===== Skills ===== -->
            <template v-if="UI.tab === 'skills'">
              <div class="card" style="margin-top:12px">
                <div class="card-h">
                  <svg class="ic" aria-hidden="true"><use href="#i-cat"/></svg>
                  Skills <span class="muted">GET/POST /api/skills · install / upload / enable / delete</span>
                </div>
                <div class="card-b">
                  <template v-if="UI.skills.loaded">
                    <div class="kpis">
                      <div class="kpi"><div class="v">{{ skillsKpi.total }}</div><div class="l">技能总数</div></div>
                      <div class="kpi"><div class="v">{{ skillsKpi.installed }}</div><div class="l">已安装</div></div>
                      <div class="kpi"><div class="v">{{ skillsKpi.enabled }}</div><div class="l">已启用</div></div>
                      <div class="kpi"><div class="v">{{ skillsKpi.official }} / {{ skillsKpi.custom }}</div><div class="l">官方 / 自定义</div></div>
                    </div>
                    <div class="muted ms-storage">
                      存储：<span class="mono" style="word-break:break-all">{{ UI.skills.storage || '—' }}</span>
                      · 目录：<span class="mono" style="word-break:break-all">{{ UI.skills.skillsDir || '—' }}</span>
                    </div>
                  </template>

                  <div class="ms-toolbar">
                    <button type="button" class="btn ghost" data-ms-act="refresh-skills" :disabled="UI.skills.loading" @click="loadSkills(true)">
                      <svg class="ic" aria-hidden="true"><use href="#i-refresh"/></svg>{{ UI.skills.loading ? '刷新中…' : '刷新' }}
                    </button>
                    <button type="button" class="btn ghost" data-ms-act="upload-open" :disabled="UI.upload.busy" @click="openUpload">
                      <svg class="ic" aria-hidden="true"><use href="#i-plus"/></svg>上传自定义技能
                    </button>
                    <span style="flex:1"></span>
                    <label class="field" style="flex-direction:row;align-items:center;gap:6px;margin:0;flex-wrap:wrap">
                      按名称安装官方技能
                      <input
                        class="inp mono" id="msInstName" v-model="UI.instName"
                        placeholder="例如 uvcat-db-query" autocomplete="off" style="width:200px"
                        @keyup.enter="doInstallName">
                    </label>
                    <button type="button" class="btn run" data-ms-act="install-name" :disabled="busySkills || UI.skills.loading" @click="doInstallName">
                      {{ UI.skills.busyOp === 'install-name' ? '安装中…' : '安装' }}
                    </button>
                  </div>

                  <div class="ms-err" :class="{ on: !!skillsErrMsg }" id="msSkillsErr">{{ skillsErrMsg }}</div>

                  <div v-if="UI.upload.open" class="ms-upcard" id="msUpCard">
                    <div style="font-weight:600;font-size:12.5px;margin-bottom:8px">
                      <svg class="ic" aria-hidden="true"><use href="#i-plus"/></svg>
                      上传自定义技能 <span class="muted" style="font-weight:400">POST /api/skills/upload</span>
                    </div>
                    <div class="ms-upgrid">
                      <label class="field">名称 name（必填）
                        <input class="inp" id="msUpName" v-model="UI.upload.fields.name" placeholder="例如 my-skill" autocomplete="off">
                      </label>
                      <label class="field">标题 title（可选）
                        <input class="inp" id="msUpTitle" v-model="UI.upload.fields.title" autocomplete="off">
                      </label>
                      <label class="field">描述 description（可选）
                        <input class="inp" id="msUpDesc" v-model="UI.upload.fields.desc" autocomplete="off">
                      </label>
                    </div>
                    <label class="field" style="margin-top:8px">内容 content（SKILL.md Markdown，必填）
                      <textarea
                        class="inp" id="msUpContent" rows="8"
                        style="height:auto;padding:8px;font-family:var(--font-mono);font-size:12px;resize:vertical"
                        v-model="UI.upload.fields.content"></textarea>
                    </label>
                    <div class="ms-err" :class="{ on: !!UI.upload.err }" id="msUpErr">{{ UI.upload.err }}</div>
                    <div class="preview-actions" style="border:0;padding:8px 0 0">
                      <button type="button" class="btn ghost" data-ms-act="upload-cancel" :disabled="UI.upload.busy" @click="cancelUpload">取消</button>
                      <button type="button" class="btn run" data-ms-act="upload-submit" :disabled="UI.upload.busy" @click="doUpload">
                        <svg class="ic" aria-hidden="true"><use href="#i-check"/></svg>{{ UI.upload.busy ? '上传中…' : '上传技能' }}
                      </button>
                    </div>
                  </div>

                  <div v-if="!UI.skills.loaded" class="muted" style="padding:12px 0">
                    {{ UI.skills.loading ? '加载中…' : '暂无技能数据' }}
                  </div>
                  <template v-else>
                    <table class="mini">
                      <thead>
                        <tr>
                          <th>名称</th><th>来源</th><th>版本</th><th>状态</th><th>更新时间</th><th></th>
                        </tr>
                      </thead>
                      <tbody>
                        <template v-if="shownSkills.length">
                          <tr v-for="s in shownSkills" :key="s.name" :data-ms-skill="s.name">
                            <td>
                              <strong class="mono">{{ s.name }}</strong>
                              <div class="muted" style="font-size:11.5px">{{ txt(s.title) || '—' }}</div>
                            </td>
                            <td>
                              <span class="badge" :class="sourceClass(s)">{{ sourceText(s) }}</span>
                            </td>
                            <td class="mono dim">{{ txt(s.version) || '—' }}</td>
                            <td>
                              <span class="badge" :class="skillStatus(s)[1]">{{ skillStatus(s)[0] }}</span>
                            </td>
                            <td class="mono dim">{{ fmtMs(s.updated_at_ms) }}</td>
                            <td class="right ms-rowacts">
                              <button type="button" class="btn ghost" data-ms-act="view" :data-ms-name="s.name" :disabled="busySkills" @click="doView(s.name)">
                                {{ UI.skills.busyOp === 'view:' + s.name ? '加载中…' : '查看' }}
                              </button>
                              <button type="button" class="btn ghost" data-ms-act="download" :data-ms-name="s.name" :disabled="busySkills" @click="doDownload(s.name)">
                                <svg class="ic" aria-hidden="true"><use href="#i-down"/></svg>{{ UI.skills.busyOp === 'download:' + s.name ? '下载中…' : '下载' }}
                              </button>
                              <template v-if="!s.installed">
                                <button type="button" class="btn ghost" data-ms-act="install" :data-ms-name="s.name" :disabled="busySkills" @click="doInstall(s.name)">
                                  {{ UI.skills.busyOp === 'install:' + s.name ? '安装中…' : '安装' }}
                                </button>
                              </template>
                              <template v-else>
                                <button
                                  type="button" class="btn ghost" data-ms-act="toggle" :data-ms-name="s.name"
                                  :data-ms-enable="s.enabled ? '0' : '1'" :disabled="busySkills"
                                  @click="doToggle(s.name, !s.enabled)">
                                  {{ UI.skills.busyOp === 'toggle:' + s.name ? '处理中…' : (s.enabled ? '停用' : '启用') }}
                                </button>
                                <button
                                  type="button" class="btn ghost" data-ms-act="delete" :data-ms-name="s.name"
                                  :data-ms-official="s.source === 'official' ? '1' : null" :disabled="busySkills"
                                  @click="doDelete(s.name, s.source === 'official')">
                                  {{ UI.skills.busyOp === 'delete:' + s.name ? '处理中…' : (s.source === 'official' ? '卸载' : '删除') }}
                                </button>
                              </template>
                            </td>
                          </tr>
                        </template>
                        <tr v-else>
                          <td colspan="6" class="dim" style="text-align:center;padding:14px">暂无技能</td>
                        </tr>
                      </tbody>
                    </table>
                    <div v-if="UI.skills.items.length > 200" class="muted ms-note">
                      共 {{ UI.skills.items.length }} 个技能，仅渲染前 200 条。
                    </div>
                  </template>
                </div>
              </div>
            </template>

            <!-- ===== MCP 工具 ===== -->
            <template v-else-if="UI.tab === 'mcp'">
              <!-- 端点与 Key -->
              <div class="card" style="margin-top:12px">
                <div class="card-h">
                  <svg class="ic" aria-hidden="true"><use href="#i-key"/></svg>
                  MCP 端点与 API Key
                </div>
                <div class="card-b">
                  <div class="muted" style="font-size:12px;margin-bottom:8px">
                    端点：<span class="mono">POST {{ endpoint }}</span> · JSON-RPC 2.0 · 需要 <span class="mono">Authorization: Bearer &lt;API Key&gt;</span>
                  </div>
                  <div style="display:flex;gap:8px;align-items:flex-end;flex-wrap:wrap">
                    <label class="field" style="flex:1;min-width:240px;margin:0">API Key（仅保存在页面内存，不写入 localStorage）
                      <input class="inp mono" id="msKeyInp" type="password" autocomplete="off" placeholder="uvk_…" v-model="UI.key">
                    </label>
                    <button type="button" class="btn ghost" data-ms-act="gen-key" :disabled="!!UI.keyBusy" @click="generateKey">
                      <svg class="ic" aria-hidden="true"><use href="#i-key"/></svg>{{ UI.keyBusy === 'gen' ? '生成中…' : '生成测试 Key' }}
                    </button>
                    <button v-if="UI.keyName" type="button" class="btn ghost" data-ms-act="del-key" :disabled="!!UI.keyBusy" @click="deleteTestKey">
                      {{ UI.keyBusy === 'del' ? '删除中…' : '删除测试 Key' }}
                    </button>
                    <button type="button" class="btn run" data-ms-act="handshake" :disabled="UI.mcp.loading" @click="doHandshake">
                      <svg class="ic" aria-hidden="true"><use href="#i-play"/></svg>{{ UI.mcp.loading ? '握手中…' : '握手并加载' }}
                    </button>
                  </div>

                  <div v-if="keyTrim || UI.keyName || UI.keyPrefix" class="muted ms-keystatus">
                    已配置 API Key：
                    <template v-if="UI.keyName"><span class="mono">{{ UI.keyName }}</span></template>
                    <template v-if="UI.keyPrefix">
                      <template v-if="UI.keyName"> · </template>key_prefix <span class="mono">{{ UI.keyPrefix }}</span>
                    </template>
                    <template v-if="keyMask">
                      <template v-if="UI.keyName || UI.keyPrefix"> · </template><span class="mono">{{ keyMask }}</span>
                    </template>
                  </div>
                  <div v-else class="muted ms-keystatus">未配置 API Key：可点击「生成测试 Key」或在下方粘贴自己的 uvk_… Key。</div>

                  <div class="ms-err" :class="{ on: !!UI.mcpErr }" id="msMcpErr">{{ UI.mcpErr }}</div>
                </div>
              </div>

              <!-- 服务端信息 -->
              <div class="card" style="margin-top:12px">
                <div class="card-h">
                  <svg class="ic" aria-hidden="true"><use href="#i-proc"/></svg>
                  服务端信息 <span class="muted">initialize</span>
                  <span class="spacer"></span>
                  <button type="button" class="btn ghost" data-ms-act="refresh-mcp" :disabled="UI.mcp.loading" @click="doHandshake">
                    <svg class="ic" aria-hidden="true"><use href="#i-refresh"/></svg>{{ UI.mcp.loading ? '刷新中…' : '刷新' }}
                  </button>
                </div>
                <div class="card-b">
                  <div v-if="!UI.mcp.handshaked" class="muted" id="msServerInfo">未握手：点击上方「握手并加载」</div>
                  <div v-else id="msServerInfo">
                    <div class="ms-kv">
                      <span>
                        serverInfo：<span class="mono">{{ (UI.mcp.server && UI.mcp.server.name) || '—' }}</span>
                        <span class="mono dim"> {{ (UI.mcp.server && UI.mcp.server.version) || '—' }}</span>
                      </span>
                      <span>protocolVersion：<span class="mono">{{ UI.mcp.protocolVersion || '—' }}</span></span>
                      <span>
                        capabilities：
                        <template v-for="(c, i) in capStates" :key="c.key">
                          <span class="badge" :class="c.cls">{{ c.text }}</span>{{ i < capStates.length - 1 ? ' ' : '' }}
                        </template>
                      </span>
                    </div>
                    <pre class="ms-pre" style="margin-top:4px">{{ UI.mcp.instructions || '（无 instructions）' }}</pre>
                  </div>
                </div>
              </div>

              <!-- 工具清单 -->
              <div class="card" style="margin-top:12px">
                <div class="card-h">
                  <svg class="ic" aria-hidden="true"><use href="#i-plan"/></svg>
                  工具清单 tools/list
                </div>
                <div class="card-b">
                  <table class="mini">
                    <thead>
                      <tr><th>工具</th><th>说明</th><th>必填参数</th><th></th></tr>
                    </thead>
                    <tbody id="msToolsBody">
                      <template v-if="UI.mcp.tools.length">
                        <tr v-for="tool in UI.mcp.tools.slice(0, 100)" :key="txt(tool && tool.name)" :data-ms-tool="txt(tool && tool.name)">
                          <td class="mono">{{ txt(tool && tool.name) }}</td>
                          <td>{{ txt(tool && tool.description) || '—' }}</td>
                          <td class="mono dim">{{ (tool && tool.inputSchema && Array.isArray(tool.inputSchema.required)) ? tool.inputSchema.required.join(', ') : '—' }}</td>
                          <td class="right ms-rowacts">
                            <button type="button" class="btn ghost" data-ms-act="fill-tool" :data-ms-tool="txt(tool && tool.name)" @click="fillTool(txt(tool && tool.name))">
                              <svg class="ic" aria-hidden="true"><use href="#i-copy"/></svg>填入调用
                            </button>
                          </td>
                        </tr>
                      </template>
                      <tr v-else>
                        <td colspan="4" class="dim" style="text-align:center;padding:14px">
                          {{ UI.mcp.handshaked ? 'tools/list 为空' : '未握手：点击上方「握手并加载」' }}
                        </td>
                      </tr>
                    </tbody>
                  </table>
                  <div v-if="UI.mcp.tools.length > 100" class="muted ms-note">
                    共 {{ UI.mcp.tools.length }} 个工具，仅渲染前 100 条。
                  </div>
                </div>
              </div>

              <!-- 资源列表 -->
              <div class="card" style="margin-top:12px">
                <div class="card-h">
                  <svg class="ic" aria-hidden="true"><use href="#i-cat"/></svg>
                  资源 resources/list（已启用技能）
                </div>
                <div class="card-b">
                  <div class="ms-err" :class="{ on: !!UI.mcp.resErr }" id="msResErr">{{ UI.mcp.resErr }}</div>
                  <table class="mini">
                    <thead>
                      <tr><th>uri</th><th>name / title</th><th>说明</th><th></th></tr>
                    </thead>
                    <tbody id="msResBody">
                      <template v-if="UI.mcp.resources.length">
                        <tr v-for="r in UI.mcp.resources.slice(0, 200)" :key="txt(r && r.uri)" :data-ms-res="txt(r && r.uri)">
                          <td class="mono">{{ txt(r && r.uri) }}</td>
                          <td>
                            {{ txt(r && r.name) }}
                            <span v-if="txt(r && r.title)" class="muted">{{ txt(r && r.title) }}</span>
                          </td>
                          <td>{{ txt(r && r.description) || '—' }}</td>
                          <td class="right ms-rowacts">
                            <button
                              type="button" class="btn ghost" data-ms-act="read-res" :data-ms-uri="txt(r && r.uri)"
                              :disabled="!!UI.mcp.readBusy" @click="readResource(txt(r && r.uri))">
                              {{ UI.mcp.readBusy === txt(r && r.uri) ? '读取中…' : '读取' }}
                            </button>
                          </td>
                        </tr>
                      </template>
                      <tr v-else>
                        <td colspan="4" class="dim" style="text-align:center;padding:14px">
                          {{ UI.mcp.handshaked ? 'resources/list 为空：没有已安装并启用的技能（先到 Skills 页签安装并启用）' : '未握手：点击上方「握手并加载」' }}
                        </td>
                      </tr>
                    </tbody>
                  </table>
                </div>
              </div>

              <!-- 连接列表 -->
              <div class="card" style="margin-top:12px">
                <div class="card-h">
                  <svg class="ic" aria-hidden="true"><use href="#i-db"/></svg>
                  连接列表（uvcat_list_connections）
                </div>
                <div class="card-b">
                  <table class="mini">
                    <thead>
                      <tr><th>connection_id</th><th>kind</th><th>database</th><th>saved_name</th></tr>
                    </thead>
                    <tbody id="msConnsBody">
                      <template v-if="UI.mcp.conns.length">
                        <tr v-for="(c, i) in UI.mcp.conns" :key="i">
                          <td class="mono">{{ txt(c && c.connection_id) || '—' }}</td>
                          <td class="mono">{{ txt(c && c.kind) || '—' }}</td>
                          <td class="mono">{{ txt(c && c.database) || '—' }}</td>
                          <td class="mono">{{ txt(c && c.saved_name) || '—' }}</td>
                        </tr>
                      </template>
                      <tr v-else>
                        <td colspan="4" class="dim" style="text-align:center;padding:14px">
                          {{ UI.mcp.handshaked ? '暂无连接' : '未握手：点击上方「握手并加载」' }}
                        </td>
                      </tr>
                    </tbody>
                  </table>
                  <div class="muted" style="font-size:11.5px;margin-top:6px">uvcat_query 的 connection_id 必须是这里的会话 id（如 c190），不是保存名</div>
                </div>
              </div>

              <!-- 调用工具 -->
              <div class="card" style="margin-top:12px">
                <div class="card-h">
                  <svg class="ic" aria-hidden="true"><use href="#i-play"/></svg>
                  调用工具 tools/call <span class="muted">POST /mcp</span>
                </div>
                <div class="card-b">
                  <div class="du-form" style="grid-template-columns:minmax(180px,260px) 1fr;align-items:start">
                    <label class="field">工具
                      <select class="inp mono" id="msToolSel" v-model="UI.mcp.toolSel">
                        <template v-if="UI.mcp.tools.length">
                          <option v-for="tool in UI.mcp.tools" :key="txt(tool && tool.name)" :value="txt(tool && tool.name)">{{ txt(tool && tool.name) }}</option>
                        </template>
                        <option v-else value="">（暂无工具，请先握手并加载）</option>
                      </select>
                    </label>
                    <label class="field">arguments（JSON）
                      <textarea
                        class="inp mono" id="msArgText" rows="6"
                        style="height:auto;padding:8px;font-family:var(--font-mono);font-size:12px;resize:vertical"
                        v-model="UI.mcp.argText"></textarea>
                    </label>
                  </div>
                  <div class="ms-err" :class="{ on: !!UI.mcp.callErr }" id="msCallErr">{{ UI.mcp.callErr }}</div>
                  <div class="preview-actions" style="border:0;padding:8px 0 0">
                    <button type="button" class="btn run" data-ms-act="call-tool" :disabled="UI.mcp.callBusy" @click="callTool">
                      <svg class="ic" aria-hidden="true"><use href="#i-play"/></svg>{{ UI.mcp.callBusy ? '调用中…' : '调用' }}
                    </button>
                  </div>
                  <div id="msCallOut" style="margin-top:8px">
                    <div v-if="!UI.mcp.callOut" class="muted" style="font-size:12px">调用结果将显示在这里。</div>
                    <template v-else>
                      <div class="ms-out-head">
                        <span class="badge" :class="UI.mcp.callOut.isError ? 'r' : 'g'">{{ UI.mcp.callOut.isError ? '工具返回错误' : '成功' }}</span>
                        <span class="muted mono" style="font-size:11.5px">{{ UI.mcp.callOut.tool }} · 耗时 {{ UI.mcp.callOut.ms }} ms</span>
                        <template v-if="callOutSc">
                          <template v-if="callOutSc.affected_rows !== undefined"> <span class="badge n">affected_rows {{ callOutSc.affected_rows }}</span></template>
                          <template v-if="callOutSc.elapsed_ms !== undefined"> <span class="badge n">elapsed_ms {{ callOutSc.elapsed_ms }}</span></template>
                          <template v-if="callOutSc.masked !== undefined"> <span class="badge" :class="callOutSc.masked ? 'y' : 'n'">masked {{ callOutSc.masked ? 'true' : 'false' }}</span></template>
                        </template>
                      </div>
                      <template v-if="callOutHasTable">
                        <div class="ms-result-scroll">
                          <table class="mini">
                            <thead>
                              <tr>
                                <th v-for="(c, i) in callOutCols" :key="i">
                                  {{ colName(c) }}<span v-if="colType(c)" class="muted" style="font-weight:400"> {{ colType(c) }}</span>
                                </th>
                              </tr>
                            </thead>
                            <tbody>
                              <template v-if="callOutRows.length">
                                <tr v-for="(r, ri) in callOutRows" :key="ri">
                                  <td v-for="(c, ci) in callOutCols" :key="ci" class="mono" style="font-size:11.5px">{{ cellAt(r, c, ci) }}</td>
                                </tr>
                              </template>
                              <tr v-else>
                                <td :colspan="Math.max(callOutCols.length, 1)" class="dim" style="text-align:center;padding:10px">0 行</td>
                              </tr>
                            </tbody>
                          </table>
                          <div v-if="callOutSc.rows.length > 50" class="muted" style="font-size:11px;margin-top:4px">
                            结果共 {{ callOutSc.rows.length }} 行，仅显示前 50 行。
                          </div>
                        </div>
                      </template>
                      <pre class="ms-pre">{{ callOutDisplay.shown }}</pre>
                    </template>
                  </div>
                </div>
              </div>
            </template>

            <!-- ===== 接入与记录 ===== -->
            <template v-else>
              <div class="card" style="margin-top:12px">
                <div class="card-h">
                  <svg class="ic" aria-hidden="true"><use href="#i-proc"/></svg>
                  MCP 客户端配置（mcpServers JSON）<span class="spacer"></span>
                  <button type="button" class="btn ghost" data-ms-act="copy-cfg" @click="copyCfg">
                    <svg class="ic" aria-hidden="true"><use href="#i-copy"/></svg>复制配置
                  </button>
                </div>
                <div class="card-b">
                  <pre class="mono ms-pre" id="msCfgPre">{{ cfg }}</pre>
                  <div class="muted" style="font-size:11.5px;margin-top:6px">密钥仅保存在页面内存中；配置里使用掩码，实际调用请替换为完整 Key。</div>
                </div>
              </div>

              <div class="card" style="margin-top:12px">
                <div class="card-h">
                  <svg class="ic" aria-hidden="true"><use href="#i-db"/></svg>
                  Skills 存储
                </div>
                <div class="card-b">
                  <div style="font-size:12px;margin-bottom:6px">
                    存储：<span class="mono" style="word-break:break-all">{{ UI.skills.storage || '—' }}</span>
                  </div>
                  <div style="font-size:12px;margin-bottom:8px">
                    目录：<span class="mono" style="word-break:break-all">{{ UI.skills.skillsDir || '—' }}</span>
                  </div>
                  <div class="muted" style="font-size:11.5px;margin-bottom:4px">技能路径：</div>
                  <template v-if="UI.skills.items.length">
                    <div v-for="s in UI.skills.items" :key="s.name" class="mono" style="font-size:11.5px;word-break:break-all">
                      {{ txt(s && s.name) }}：{{ txt(s && s.path) || '—' }}
                    </div>
                  </template>
                  <div v-else class="muted" style="font-size:11.5px">{{ UI.skills.loading ? '加载中…' : '暂无技能路径' }}</div>
                  <div class="muted" style="font-size:11.5px;margin-top:8px">安全提示：写操作接口需要 security:manage 权限</div>
                </div>
              </div>

              <div class="card" style="margin-top:12px">
                <div class="card-h">
                  <svg class="ic" aria-hidden="true"><use href="#i-hist"/></svg>
                  最近 MCP 调用（审计 /api/audit?action=mcp_query）<span class="spacer"></span>
                  <span class="muted" style="font-size:11.5px" id="msAuditMeta">共 {{ UI.audit.count }} 条 · 存储 {{ auditStorageText }}</span>
                  <button type="button" class="btn ghost" data-ms-act="refresh-audit" :disabled="UI.audit.loading" @click="loadAudit(true)">
                    <svg class="ic" aria-hidden="true"><use href="#i-refresh"/></svg>{{ UI.audit.loading ? '刷新中…' : '刷新' }}
                  </button>
                </div>
                <div class="card-b">
                  <div class="ms-err" :class="{ on: !!UI.audit.err }" id="msAuditErr">{{ UI.audit.err }}</div>
                  <table class="mini">
                    <thead>
                      <tr><th>时间</th><th>actor</th><th>连接</th><th>Schema</th><th>SQL 摘要</th><th>结果</th><th>耗时</th></tr>
                    </thead>
                    <tbody id="msAuditBody">
                      <template v-if="auditRows.length">
                        <tr v-for="(e, i) in auditRows" :key="(e && e.id !== undefined ? e.id : i)">
                          <td class="mono dim">{{ fmtTs(e && e.ts) }}</td>
                          <td class="mono">{{ txt(e && e.actor) || '—' }}</td>
                          <td class="mono">{{ txt(e && e.connection_id) || '—' }}</td>
                          <td class="mono">{{ txt(e && e.schema) || '—' }}</td>
                          <td>
                            <span v-if="txt(e && e.sql)" class="ms-sql mono" :title="txt(e && e.sql)">{{ txt(e && e.sql).replace(/\s+/g, ' ') }}</span>
                            <span v-else class="dim">—</span>
                          </td>
                          <td>
                            <span v-if="e && e.ok" class="badge g">成功</span>
                            <span v-else class="badge r">失败{{ (e && e.code) ? (' · ' + txt(e.code)) : '' }}</span>
                          </td>
                          <td class="mono">{{ (e && e.elapsed_ms !== null && e.elapsed_ms !== undefined) ? (txt(e.elapsed_ms) + ' ms') : '—' }}</td>
                        </tr>
                      </template>
                      <tr v-else>
                        <td colspan="7" class="dim" style="text-align:center;padding:14px">{{ auditEmptyText }}</td>
                      </tr>
                    </tbody>
                  </table>
                </div>
              </div>
            </template>
          </template>
        </div>

        <!-- 技能 / 资源内容弹窗 -->
        <div v-if="modal.open" class="modal-backdrop" id="msModal" style="z-index:250" @click.self="closeModal">
          <div class="modal" style="width:780px;max-width:94vw" role="dialog" aria-modal="true">
            <div class="modal-h">
              <span>{{ modal.title }}</span>
              <span class="spacer"></span>
              <button type="button" class="icon-btn" data-ms-act="modal-close" title="关闭" @click="closeModal">
                <svg class="ic" aria-hidden="true"><use href="#i-x"/></svg>
              </button>
            </div>
            <div class="modal-b">
              <div class="ms-modal-meta mono">{{ modal.meta }}</div>
              <pre class="ms-pre" style="max-height:60vh">{{ modalShown }}</pre>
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
.ms-wrap .kpis{grid-template-columns:repeat(4,minmax(0,1fr))}
@media(max-width:900px){.ms-wrap .kpis{grid-template-columns:repeat(2,minmax(0,1fr))}}
.ms-err{color:var(--danger);font-size:12px;white-space:pre-wrap;word-break:break-word;display:none;margin:6px 0}
.ms-err.on{display:block}
.ms-toolbar{display:flex;gap:8px;flex-wrap:wrap;align-items:flex-end;margin:8px 0}
.ms-storage{font-size:11.5px;margin-top:6px;word-break:break-all}
.ms-pre{margin:6px 0 0;white-space:pre-wrap;word-break:break-word;font-size:11.5px;background:var(--bg);border:1px solid var(--border-soft);border-radius:8px;padding:8px;font-family:var(--font-mono);max-height:420px;overflow:auto}
.ms-sql{display:inline-block;max-width:320px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;vertical-align:bottom}
.ms-rowacts{white-space:nowrap}
.ms-rowacts .btn{font-size:11px;padding:3px 8px;margin-left:4px}
.ms-result-scroll{overflow:auto;margin:6px 0;max-height:340px}
.ms-result-scroll table.mini{min-width:max-content}
.ms-modal-meta{font-size:12px;color:var(--fg-muted);margin-bottom:8px;word-break:break-all}
.ms-upcard{border:1px dashed var(--border);border-radius:10px;padding:10px;margin:8px 0;background:var(--bg-soft)}
.ms-upgrid{display:grid;grid-template-columns:repeat(auto-fit,minmax(200px,1fr));gap:8px}
.ms-wrap .badge.ms-b-official{background:color-mix(in srgb,#4f8cff 18%,transparent);color:#7fb0ff;border-color:color-mix(in srgb,#4f8cff 40%,transparent)}
.ms-wrap .badge.ms-b-custom{background:color-mix(in srgb,#a78bfa 18%,transparent);color:#b79cff;border-color:color-mix(in srgb,#a78bfa 40%,transparent)}
.ms-keystatus{font-size:12px;margin-top:6px;word-break:break-all}
.ms-out-head{margin-bottom:4px}
.ms-note{font-size:11.5px;margin-top:8px}
.ms-kv{display:flex;flex-wrap:wrap;gap:6px 16px;font-size:12px;margin-bottom:6px}
@media(max-width:820px){
  .ms-wrap .card-b{overflow-x:auto;-webkit-overflow-scrolling:touch}
  .ms-wrap .card-b > table{display:block;overflow-x:auto;white-space:nowrap}
  .ms-wrap .ms-rowacts .btn{min-height:30px}
  .ms-toolbar{flex-direction:column;align-items:stretch}
  .ms-toolbar .field{width:100%}
  .ms-toolbar .field input{width:100%!important;box-sizing:border-box}
  .ms-toolbar .btn{min-height:34px;justify-content:center}
  .ms-upgrid{grid-template-columns:1fr}
  .ms-wrap .du-form{grid-template-columns:1fr!important}
  .ms-wrap .preview-actions{flex-wrap:wrap;gap:6px}
  .ms-wrap .preview-actions .btn{min-height:36px}
  .ms-wrap .ms-pre{max-height:320px}
  .ms-result-scroll{max-height:260px}
  .ms-modal-meta{font-size:11.5px}
}
</style>
