<script setup>
import { reactive, computed, watch, onMounted, onBeforeUnmount, nextTick } from 'vue'
import { S as ST, toast } from '../../../store'
import {
  fetchApiKeys, createApiKey, rotateApiKey, deleteApiKey, fetchApiKeyUsage,
  errText, netErr
} from './api-keys/apiKeysApi'
import {
  PERMS, txt, fmtMs, fmtTs, isExpired, keyStatus, parseCsv, uniqAppend, copyText
} from './api-keys/apiKeysHelpers'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

let alive = true

const UI = reactive({
  tab: 'keys',
  loaded: false,
  loading: false,
  err: '',
  keys: [],
  count: 0,
  storage: '',
  seq: 0,
  selName: '',
  detailErr: '',
  createErr: '',
  actionErr: '',
  busyOp: '',
  creating: false,
  saving: false
})

const U = reactive({
  name: '',
  limit: '100',
  onlyFail: false,
  entries: [],
  hasMore: false,
  nextBeforeId: null,
  loaded: false,
  loading: false,
  loadingMore: false,
  err: '',
  seq: 0
})

const Detail = reactive({
  perms: [],
  conns: [],
  extraConns: '',
  schemas: '',
  exp: 'keep'
})

const Create = reactive({
  name: '',
  exp: '365',
  perms: ['data:real'],
  conns: [],
  extraConns: '',
  schemas: ''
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

function normalizedRealConns() {
  const out = []
  const seen = {}
  function add(c) {
    if (!c) return
    const id = txt(c.id != null ? c.id : (c.name || ''))
    const name = txt(c.name || c.id || '')
    if (!name) return
    const key = id + '\u0001' + name
    if (seen[key]) return
    seen[key] = 1
    out.push({ id: id || name, name })
  }
  ;(ST.connections || []).forEach(add)
  if (props.conn && (props.conn.id || props.conn.name)) add(props.conn)
  return out
}

const realConns = computed(() => normalizedRealConns())

const detailConnOptions = computed(() => {
  const known = []
  const keys = {}
  realConns.value.forEach(c => {
    known.push({ value: c.name, label: c.name, id: c.id, known: true })
    keys[c.name] = 1
    keys[c.id] = 1
  })
  ;(Detail.conns || []).forEach(v => {
    if (!keys[v]) {
      known.push({ value: v, label: v, id: '', known: false })
      keys[v] = 1
    }
  })
  return known
})

const createConnOptions = computed(() => realConns.value.map(c => ({
  value: c.name, label: c.name, id: c.id
})))

function normalizeConnSelection(arr) {
  const out = []
  ;(arr || []).forEach(v => {
    const hit = realConns.value.find(c => c.name === v || c.id === v)
    const val = hit ? hit.name : txt(v)
    if (val && out.indexOf(val) < 0) out.push(val)
  })
  return out
}

function syncDetailFormFromKey(k) {
  if (!k) {
    Detail.perms = []
    Detail.conns = []
    Detail.extraConns = ''
    Detail.schemas = ''
    Detail.exp = 'keep'
    return
  }
  const perms = Array.isArray(k.permissions) ? k.permissions : []
  Detail.perms = perms.filter(p => PERMS.some(x => x[0] === p))
  Detail.conns = normalizeConnSelection(k.allowed_connections || [])
  Detail.extraConns = ''
  Detail.schemas = (Array.isArray(k.allowed_schemas) ? k.allowed_schemas : []).join(', ')
  Detail.exp = 'keep'
}

watch(selectedKey, k => { syncDetailFormFromKey(k) })

function resetCreateForm() {
  Create.name = ''
  Create.exp = '365'
  Create.perms = ['data:real']
  Create.conns = []
  Create.extraConns = ''
  Create.schemas = ''
}

const busyAll = computed(() => !!(
  UI.busyOp || UI.creating || UI.saving || UI.loading || U.loading
))

const kpiData = computed(() => {
  const keys = UI.keys || []
  let enabled = 0, disabled = 0, expired = 0, never = 0
  keys.forEach(k => {
    if (k && k.enabled) enabled++
    else disabled++
    if (isExpired(k)) expired++
    if (!Number(k && k.expires_at_ms)) never++
  })
  return { total: keys.length, enabled, disabled, expired, never }
})

const filteredUsageRows = computed(() => {
  const rows = U.entries || []
  return U.onlyFail ? rows.filter(e => !(e && e.ok)) : rows
})

const usageEmptyMsg = computed(() => {
  if (U.onlyFail && (U.entries || []).length) return '暂无失败记录'
  return '暂无使用记录（该 Key 尚未调用，或审计日志已清空）'
})

function fmtCellTime(ts) {
  return fmtTs(ts)
}

function elapsedText(e) {
  if (!e || e.elapsed_ms === null || e.elapsed_ms === undefined) return '—'
  return txt(e.elapsed_ms) + ' ms'
}

function expiryCell(k) {
  const n = Number(k && k.expires_at_ms)
  if (!isFinite(n) || n <= 0) return { kind: 'never' }
  if (isExpired(k)) return { kind: 'expired', text: fmtMs(n) }
  return { kind: 'normal', text: fmtMs(n) }
}

function expTextOf(k) {
  const n = Number(k && k.expires_at_ms)
  if (!Number(n) || n <= 0) return '永不过期'
  return fmtMs(n)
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
  if (e.key === 'Escape' && confirmState.open) {
    e.preventDefault()
    closeConfirm(false)
  }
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

function resetUsage(name, limit) {
  U.seq++
  U.name = name || ''
  if (limit) U.limit = String(limit)
  U.entries = []
  U.hasMore = false
  U.nextBeforeId = null
  U.loaded = false
  U.loading = false
  U.loadingMore = false
  U.err = ''
}

function pickUsageActor() {
  let nm = U.name
  if (!nm || !findKey(nm)) nm = (UI.selName && findKey(UI.selName)) ? UI.selName : (UI.keys.length ? UI.keys[0].name : '')
  U.name = nm
  return nm
}

async function loadUsage(force) {
  if (!UI.keys.length) return
  if (U.loading && !force) return
  if (!pickUsageActor()) return
  U.seq++
  const seq = U.seq
  U.loading = true
  U.loadingMore = false
  U.err = ''
  U.entries = []
  U.hasMore = false
  U.nextBeforeId = null
  U.loaded = false
  try {
    const j = await fetchApiKeyUsage(U.name, U.limit, null)
    if (!alive || seq !== U.seq) return
    U.loading = false
    if (j && typeof j === 'object') window.__uvLastApiKeyUsage = j
    if (!j || j.ok === false) {
      U.err = errText(j, '读取使用记录失败')
      U.loaded = true
      return
    }
    let entries = Array.isArray(j.entries) ? j.entries : []
    if (entries.length > 400) entries = entries.slice(0, 400)
    U.entries = entries
    U.hasMore = !!j.has_more
    U.nextBeforeId = (j.next_before_id !== undefined && j.next_before_id !== null)
      ? j.next_before_id
      : (entries.length ? entries[entries.length - 1].id : null)
    U.loaded = true
  } catch (e) {
    if (!alive || seq !== U.seq) return
    U.loading = false
    U.err = netErr(e)
    U.loaded = true
  }
}

async function loadUsageMore() {
  if (U.loading || !U.hasMore || U.entries.length >= 400) return
  if (U.nextBeforeId === null || U.nextBeforeId === undefined) return
  if (!pickUsageActor()) return
  U.seq++
  const seq = U.seq
  U.loading = true
  U.loadingMore = true
  U.err = ''
  try {
    const j = await fetchApiKeyUsage(U.name, U.limit, U.nextBeforeId)
    if (!alive || seq !== U.seq) return
    U.loading = false
    U.loadingMore = false
    if (j && typeof j === 'object') window.__uvLastApiKeyUsage = j
    if (!j || j.ok === false) {
      U.err = errText(j, '读取更早使用记录失败')
      return
    }
    const incoming = Array.isArray(j.entries) ? j.entries : []
    let merged = U.entries.concat(incoming)
    if (merged.length > 400) merged = merged.slice(0, 400)
    U.entries = merged
    U.nextBeforeId = (j.next_before_id !== undefined && j.next_before_id !== null)
      ? j.next_before_id
      : (incoming.length ? incoming[incoming.length - 1].id : U.nextBeforeId)
    U.hasMore = !!j.has_more && U.entries.length < 400
  } catch (e) {
    if (!alive || seq !== U.seq) return
    U.loading = false
    U.loadingMore = false
    U.err = netErr(e)
  }
}

function ensureUsageLoaded() {
  if (UI.tab !== 'usage') return
  if (!UI.keys.length) return
  if (U.loaded || U.loading) return
  if (!U.name) pickUsageActor()
  if (!U.name) return
  loadUsage(false)
}

async function loadKeys(force) {
  if (UI.loading && !force) return
  UI.seq++
  const seq = UI.seq
  UI.loading = true
  UI.err = ''
  try {
    const j = await fetchApiKeys()
    if (!alive || seq !== UI.seq) return
    UI.loading = false
    if (!j || j.ok === false) {
      UI.err = errText(j, '读取 API Key 列表失败')
      UI.loaded = (UI.loaded && !!UI.keys.length) ? UI.loaded : false
      return
    }
    UI.keys = Array.isArray(j.keys) ? j.keys : []
    UI.count = (typeof j.count === 'number') ? j.count : UI.keys.length
    UI.storage = j.storage ? String(j.storage) : ''
    UI.loaded = true
    if (!UI.selName || !findKey(UI.selName)) UI.selName = UI.keys.length ? UI.keys[0].name : ''
    if (!U.name || !findKey(U.name)) U.name = UI.selName || (UI.keys.length ? UI.keys[0].name : '')
    if (UI.tab === 'usage') ensureUsageLoaded()
  } catch (e) {
    if (!alive || seq !== UI.seq) return
    UI.loading = false
    UI.err = netErr(e)
    UI.loaded = (UI.loaded && !!UI.keys.length) ? UI.loaded : false
  }
}

function switchTab(v) {
  if (UI.tab === v) return
  UI.tab = v
  UI.actionErr = ''
  if (UI.tab === 'usage') ensureUsageLoaded()
}

function onSelectKey(name) {
  if (UI.busyOp) return
  UI.selName = name
  UI.detailErr = ''
  if (U.name !== name) resetUsage(name, U.limit)
  syncDetailFormFromKey(findKey(name))
}

async function doRotate(name) {
  if (UI.busyOp) return
  if (!findKey(name)) return
  UI.busyOp = 'rotate:' + name
  UI.actionErr = ''
  try {
    const j = await rotateApiKey(name)
    if (!alive) return
    UI.busyOp = ''
    if (!j || j.ok === false) {
      UI.actionErr = errText(j, '轮换失败')
      toast(UI.actionErr, 'i-x')
      return
    }
    if (j.key) {
      window.__uvLastApiKeySecret = j.key
      showSecret('已轮换：' + name, j.key)
    }
    if (j.api_key) upsertLocal(j.api_key)
    loadKeys(true)
  } catch (e) {
    if (!alive) return
    UI.busyOp = ''
    UI.actionErr = netErr(e)
    toast(UI.actionErr, 'i-x')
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
    if (!j || j.ok === false) {
      UI.actionErr = errText(j, '更新状态失败')
      toast(UI.actionErr, 'i-x')
      return
    }
    if (j.api_key) upsertLocal(j.api_key)
    toast('API Key ' + name + ' 已' + (next ? '启用' : '停用'))
    loadKeys(true)
  } catch (e) {
    if (!alive) return
    UI.busyOp = ''
    UI.actionErr = netErr(e)
    toast(UI.actionErr, 'i-x')
  }
}

async function doDelete(name) {
  if (UI.busyOp) return
  const yes = await askConfirm({
    action: '删除',
    title: '删除 API Key',
    target: name,
    message: '删除后使用该 API Key 的客户端将立即无法访问，且无法恢复。',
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
    if (!j || j.ok === false) {
      UI.actionErr = errText(j, '删除失败')
      toast(UI.actionErr, 'i-x')
      return
    }
    if (!j.removed) {
      const msg = (j && j.error) ? String(j.error) : ('删除失败：API Key 不存在（' + name + '）')
      UI.actionErr = msg
      toast(msg, 'i-x')
      return
    }
    UI.keys = UI.keys.filter(x => x.name !== name)
    UI.count = UI.keys.length
    if (UI.selName === name) UI.selName = UI.keys.length ? UI.keys[0].name : ''
    if (U.name === name) resetUsage(UI.selName, U.limit)
    toast('已删除 API Key：' + name, 'i-x')
    loadKeys(true)
  } catch (e) {
    if (!alive) return
    UI.busyOp = ''
    UI.actionErr = netErr(e)
    toast(UI.actionErr, 'i-x')
  }
}

async function saveDetail() {
  if (UI.saving) return
  const k = selectedKey.value
  if (!k) return
  const name = k.name
  UI.detailErr = ''
  const perms = Detail.perms.slice()
  const conns = Detail.conns.slice()
  uniqAppend(conns, parseCsv(Detail.extraConns))
  const schemas = parseCsv(Detail.schemas)
  const body = {
    name,
    permissions: perms,
    allowed_connections: conns,
    allowed_schemas: schemas
  }
  if (Detail.exp !== 'keep') {
    body.expires_at_ms = (Detail.exp === '0') ? 0 : (Date.now() + parseInt(Detail.exp, 10) * 86400000)
  }
  UI.saving = true
  try {
    const j = await createApiKey(body)
    if (!alive) return
    UI.saving = false
    if (!j || j.ok === false) {
      const msg = errText(j, '保存配置失败')
      UI.detailErr = msg
      toast(msg, 'i-x')
      return
    }
    if (j.api_key) upsertLocal(j.api_key)
    toast('已保存 ' + name + ' 的配置')
    loadKeys(true)
  } catch (e) {
    if (!alive) return
    UI.saving = false
    const msg = netErr(e)
    UI.detailErr = msg
    toast(msg, 'i-x')
  }
}

async function createKey() {
  if (UI.creating) return
  UI.createErr = ''
  const name = String(Create.name || '').trim()
  if (!name) {
    const em = '请输入名称（必填）'
    UI.createErr = em
    toast(em, 'i-x')
    return
  }
  const perms = Create.perms.slice()
  const conns = Create.conns.slice()
  uniqAppend(conns, parseCsv(Create.extraConns))
  const schemas = parseCsv(Create.schemas)
  const expV = String(Create.exp || '365')
  const expires = (expV === '0') ? 0 : (Date.now() + parseInt(expV, 10) * 86400000)
  const body = {
    name,
    permissions: perms,
    allowed_connections: conns,
    allowed_schemas: schemas,
    expires_at_ms: expires
  }
  UI.creating = true
  try {
    const j = await createApiKey(body)
    if (!alive) return
    UI.creating = false
    if (!j || j.ok === false) {
      const msg = errText(j, '创建 API Key 失败')
      UI.createErr = msg
      toast(msg, 'i-x')
      return
    }
    if (j.key) {
      window.__uvLastApiKeySecret = j.key
      showSecret((j.created ? '已创建：' : '已更新并轮换：') + name, j.key)
    } else {
      toast('已更新已有 API Key「' + name + '」的元数据（未重新生成密钥）')
    }
    if (j.api_key) upsertLocal(j.api_key)
    UI.selName = name
    if (U.name !== name) resetUsage(name, U.limit)
    else U.name = name
    resetCreateForm()
    loadKeys(true)
  } catch (e) {
    if (!alive) return
    UI.creating = false
    const msg = netErr(e)
    UI.createErr = msg
    toast(msg, 'i-x')
  }
}

function onUsageKeyChange(e) {
  resetUsage(e.target.value, U.limit)
  loadUsage(false)
}

function onUsageLimitChange(e) {
  resetUsage(U.name, e.target.value)
  loadUsage(false)
}

function refreshKeys() {
  if (UI.loading || UI.busyOp) return
  UI.actionErr = ''
  loadKeys(true)
}

function refreshUsage() {
  if (U.loading || !UI.keys.length) return
  loadUsage(true)
}

function moreUsage() {
  if (U.loading || U.loadingMore) return
  loadUsageMore()
}

onMounted(() => {
  window.addEventListener('keydown', onKey, true)
  loadKeys(false)
})

onBeforeUnmount(() => {
  alive = false
  window.removeEventListener('keydown', onKey, true)
  UI.seq++
  U.seq++
  closeModal()
  if (confirmState.resolve) closeConfirm(false)
})
</script>

<template>
  <div class="pane active" :data-tab="tab && tab.id">
    <div class="pane-body">
      <div id="akRealWrap" class="ak-wrap">
        <div id="akRoot">
          <template v-if="!UI.loaded && !UI.err">
            <div class="card">
              <div class="card-h">
                <svg class="ic" aria-hidden="true"><use href="#i-key"/></svg>
                API Keys <span class="muted">GET/POST /api/api-keys · rotate · delete</span>
              </div>
              <div class="card-b"><div class="muted">加载中…</div></div>
            </div>
          </template>

          <template v-else-if="!UI.loaded && UI.err">
            <div class="card">
              <div class="card-h">
                <svg class="ic" aria-hidden="true"><use href="#i-key"/></svg>
                API Keys <span class="muted">GET /api/api-keys</span>
              </div>
              <div class="card-b">
                <div class="ak-err on">{{ UI.err }}</div>
                <div class="preview-actions" style="border:0;padding:6px 0 0;justify-content:flex-start">
                  <button type="button" class="btn ghost" data-ak-act="refresh-keys" :disabled="busyAll" @click="refreshKeys">
                    <svg class="ic" aria-hidden="true"><use href="#i-refresh"/></svg>重试
                  </button>
                </div>
              </div>
            </div>
          </template>

          <template v-else>
            <div class="kpis">
              <div class="kpi"><div class="v">{{ kpiData.total }}</div><div class="l">Key 总数</div></div>
              <div class="kpi"><div class="v">{{ kpiData.enabled }}</div><div class="l">启用中</div></div>
              <div class="kpi"><div class="v">{{ kpiData.disabled }}</div><div class="l">已停用</div></div>
              <div class="kpi" :class="{ warn: kpiData.expired }"><div class="v">{{ kpiData.expired }}</div><div class="l">已过期</div></div>
              <div class="kpi"><div class="v">{{ kpiData.never }}</div><div class="l">永不过期</div></div>
            </div>
            <div v-if="UI.storage" class="muted" style="font-size:12px;margin-top:6px">
              存储：<span class="mono" style="word-break:break-all">{{ UI.storage }}</span>
            </div>

            <div class="tabs2" style="margin-top:12px">
              <button
                type="button" class="tb-btn" :class="{ on: UI.tab === 'keys' }"
                data-ak-act="tab" data-ak-v="keys" :disabled="busyAll" @click="switchTab('keys')">API Keys</button>
              <button
                type="button" class="tb-btn" :class="{ on: UI.tab === 'usage' }"
                data-ak-act="tab" data-ak-v="usage" :disabled="busyAll" @click="switchTab('usage')">使用记录</button>
            </div>

            <!-- ===== API Keys 列表 ===== -->
            <template v-if="UI.tab !== 'usage'">
              <div class="card" style="margin-top:12px">
                <div class="card-h">
                  <svg class="ic" aria-hidden="true"><use href="#i-key"/></svg>
                  API Keys <span class="muted">GET/POST /api/api-keys · rotate · delete</span>
                  <span class="spacer"></span>
                  <span v-if="UI.loading" class="muted" style="font-size:12px">刷新中…</span>
                  <button type="button" class="btn ghost" data-ak-act="refresh-keys" :disabled="busyAll" @click="refreshKeys">
                    <svg class="ic" aria-hidden="true"><use href="#i-refresh"/></svg>刷新
                  </button>
                </div>
                <div class="card-b">
                  <div v-if="UI.err" class="ak-err on">{{ UI.err }}</div>
                  <div v-if="UI.actionErr" class="ak-err on">{{ UI.actionErr }}</div>
                  <table class="mini">
                    <thead>
                      <tr>
                        <th>名称</th><th>前缀</th><th>权限</th><th>允许连接</th><th>Schema</th>
                        <th>创建时间</th><th>过期时间</th><th>状态</th><th></th>
                      </tr>
                    </thead>
                    <tbody>
                      <template v-if="UI.keys.length">
                        <tr v-for="k in UI.keys.slice(0, 200)" :key="k.name">
                          <td class="mono">{{ txt(k.name) }}</td>
                          <td class="mono dim">{{ txt(k.key_prefix) || '—' }}</td>
                          <td>
                            <template v-if="(k.permissions || []).length">
                              <span class="badge y">{{ k.permissions.length }} 项</span>
                              <template v-for="p in k.permissions" :key="p">
                                <span class="badge n mono" style="margin:1px 2px">{{ p }}</span>
                              </template>
                            </template>
                            <span v-else class="badge n">0 项</span>
                          </td>
                          <td>
                            <template v-if="(k.allowed_connections || []).length">
                              <span v-for="c in k.allowed_connections" :key="c" class="badge n mono" style="margin:1px 2px">{{ c }}</span>
                            </template>
                            <span v-else class="muted">全部</span>
                          </td>
                          <td>
                            <span v-if="(k.allowed_schemas || []).length" class="mono">{{ k.allowed_schemas.join(', ') }}</span>
                            <span v-else class="mono">*</span>
                          </td>
                          <td class="mono">{{ fmtMs(k.created_at_ms) }}</td>
                          <td>
                            <span v-if="expiryCell(k).kind === 'never'" class="muted">永不过期</span>
                            <span v-else-if="expiryCell(k).kind === 'expired'" class="mono" style="color:var(--danger)">
                              {{ expiryCell(k).text }} <span class="badge r">已过期</span>
                            </span>
                            <span v-else class="mono">{{ expiryCell(k).text }}</span>
                          </td>
                          <td><span class="badge" :class="keyStatus(k)[1]">{{ keyStatus(k)[0] }}</span></td>
                          <td class="right ak-rowacts">
                            <button type="button" class="btn ghost" data-ak-act="sel" :data-ak-name="k.name" :disabled="busyAll" @click="onSelectKey(k.name)">详情</button>
                            <button type="button" class="btn ghost" data-ak-act="rotate" :data-ak-name="k.name" :disabled="busyAll" @click="doRotate(k.name)">轮换</button>
                            <button type="button" class="btn ghost" data-ak-act="toggle" :data-ak-name="k.name" :disabled="busyAll" @click="doToggle(k.name)">{{ k.enabled ? '停用' : '启用' }}</button>
                            <button type="button" class="btn ghost" data-ak-act="delete" :data-ak-name="k.name" :disabled="busyAll" @click="doDelete(k.name)">删除</button>
                          </td>
                        </tr>
                      </template>
                      <tr v-else>
                        <td colspan="9" class="dim" style="text-align:center;padding:14px">还没有 API Key，请在下方新建</td>
                      </tr>
                    </tbody>
                  </table>
                  <div v-if="UI.keys.length > 200" class="muted ak-note">
                    列表共 {{ UI.keys.length }} 个 Key，仅渲染前 200 条。
                  </div>
                </div>
              </div>

              <!-- Key 详情 / 配置 -->
              <div v-if="selectedKey" class="card" style="margin-top:12px" id="akDetailCard">
                <div class="card-h">
                  <svg class="ic" aria-hidden="true"><use href="#i-edit"/></svg>
                  Key 详情 / 配置 · <span class="mono">{{ txt(selectedKey.name) }}</span>
                  <span class="muted mono">{{ txt(selectedKey.key_prefix) }}</span>
                  <span class="spacer"></span>
                  <span class="badge" :class="keyStatus(selectedKey)[1]">{{ keyStatus(selectedKey)[0] }}</span>
                  <span class="muted mono" style="margin-left:8px">POST /api/api-keys</span>
                </div>
                <div class="card-b">
                  <div class="ak-kv">
                    <div><span class="muted">名称：</span><span class="mono">{{ txt(selectedKey.name) }}</span></div>
                    <div><span class="muted">密钥前缀：</span><span class="mono">{{ txt(selectedKey.key_prefix) || '—' }}</span></div>
                    <div><span class="muted">状态：</span><span class="badge" :class="keyStatus(selectedKey)[1]">{{ keyStatus(selectedKey)[0] }}</span></div>
                    <div><span class="muted">启用：</span>{{ selectedKey.enabled ? 'true' : 'false' }}</div>
                    <div><span class="muted">创建时间：</span><span class="mono">{{ fmtMs(selectedKey.created_at_ms) }}</span></div>
                    <div>
                      <span class="muted">过期时间：</span>
                      <span class="mono" :style="isExpired(selectedKey) ? 'color:var(--danger)' : ''">
                        {{ expTextOf(selectedKey) }}
                        <span v-if="selectedKey.expires_at_ms" class="dim"> ({{ selectedKey.expires_at_ms }})</span>
                      </span>
                    </div>
                    <div><span class="muted">权限：</span><span class="mono">{{ (selectedKey.permissions || []).length ? selectedKey.permissions.join(', ') : '（无）' }}</span></div>
                    <div><span class="muted">允许连接：</span><span class="mono">{{ (selectedKey.allowed_connections || []).length ? selectedKey.allowed_connections.join(', ') : '全部' }}</span></div>
                    <div><span class="muted">Schema：</span><span class="mono">{{ (selectedKey.allowed_schemas || []).length ? selectedKey.allowed_schemas.join(', ') : '*' }}</span></div>
                  </div>
                  <div class="muted" style="font-size:11.5px;margin-bottom:8px">明文密钥不会再次显示（服务端仅保存 salted SHA-256）。</div>
                  <div class="ak-err" :class="{ on: !!UI.detailErr }" id="akDetailErr">{{ UI.detailErr }}</div>
                  <div class="muted" style="font-size:12px;margin-bottom:4px">权限（8 个粗粒度权限键）</div>
                  <div class="du-checks" style="grid-template-columns:repeat(auto-fill,minmax(230px,1fr))">
                    <label v-for="pr in PERMS" :key="pr[0]" :title="pr[0]">
                      <input type="checkbox" class="ak-d-perm" :value="pr[0]" v-model="Detail.perms">
                      <span>{{ pr[1] }} <span class="dim mono" style="font-size:10.5px">{{ pr[0] }}</span></span>
                    </label>
                  </div>
                  <div class="du-form" style="margin-top:10px">
                    <div class="field" style="grid-column:1/-1">
                      允许连接（多选，留空 = 全部）
                      <div class="du-checks" style="grid-template-columns:repeat(auto-fill,minmax(230px,1fr))">
                        <span v-if="!detailConnOptions.length" class="muted" style="font-size:12px">未发现真实连接（留空表示不限制）</span>
                        <label v-for="c in detailConnOptions" :key="c.value" :title="c.id">
                          <input type="checkbox" class="ak-d-conn" :value="c.value" v-model="Detail.conns">
                          <span>{{ c.label }}<template v-if="c.id && c.id !== c.value"> <span class="dim mono" style="font-size:10.5px">{{ c.id }}</span></template></span>
                        </label>
                      </div>
                      <input class="inp" id="akDConnsExtra" v-model="Detail.extraConns" placeholder="其他连接名（逗号分隔，可选）" autocomplete="off" style="margin-top:4px">
                    </div>
                    <label class="field">Schema（逗号分隔，空 = *）
                      <input class="inp" id="akDSchemas" v-model="Detail.schemas" placeholder="例如 devdb, shop" autocomplete="off">
                    </label>
                    <label class="field">过期时间
                      <select class="inp" id="akDExp" v-model="Detail.exp">
                        <option value="keep">保持当前（{{ expTextOf(selectedKey) }}）</option>
                        <option value="30">30 天</option>
                        <option value="90">90 天</option>
                        <option value="365">365 天</option>
                        <option value="0">永不过期</option>
                      </select>
                    </label>
                  </div>
                  <div class="preview-actions" style="border:0;padding:10px 0 0">
                    <button type="button" class="btn run" data-ak-act="save-detail" :disabled="busyAll || UI.saving" @click="saveDetail">
                      <svg class="ic" aria-hidden="true"><use href="#i-check"/></svg>{{ UI.saving ? '保存中…' : '保存配置' }}
                    </button>
                  </div>
                </div>
              </div>

              <!-- 新建 API Key -->
              <div class="card" style="margin-top:12px" id="akCreateCard">
                <div class="card-h">
                  <svg class="ic" aria-hidden="true"><use href="#i-plus"/></svg>
                  新建 API Key <span class="muted">POST /api/api-keys</span>
                  <span class="spacer"></span>
                  <span class="muted" style="font-size:11.5px">同名时后端按更新元数据处理，不会重新发密钥</span>
                </div>
                <div class="card-b">
                  <div class="ak-err" :class="{ on: !!UI.createErr }" id="akCreateErr">{{ UI.createErr }}</div>
                  <div class="du-form">
                    <label class="field">名称（必填）
                      <input class="inp" id="akCreateName" v-model="Create.name" placeholder="例如：report-bot" autocomplete="off" @keyup.enter="createKey">
                    </label>
                    <label class="field">有效期
                      <select class="inp" id="akCreateExp" v-model="Create.exp">
                        <option value="30">30 天</option>
                        <option value="90">90 天</option>
                        <option value="365">365 天</option>
                        <option value="0">永不过期</option>
                      </select>
                    </label>
                  </div>
                  <div class="field" style="margin-top:8px">
                    权限（默认勾选 data:real）
                    <div class="du-checks" style="grid-template-columns:repeat(auto-fill,minmax(230px,1fr))">
                      <label v-for="pr in PERMS" :key="pr[0]" :title="pr[0]">
                        <input type="checkbox" class="ak-c-perm" :value="pr[0]" v-model="Create.perms">
                        <span>{{ pr[1] }} <span class="dim mono" style="font-size:10.5px">{{ pr[0] }}</span></span>
                      </label>
                    </div>
                  </div>
                  <div class="du-form" style="margin-top:8px">
                    <div class="field" style="grid-column:1/-1">
                      允许连接（多选，留空 = 不限）
                      <div class="du-checks" style="grid-template-columns:repeat(auto-fill,minmax(230px,1fr))">
                        <span v-if="!createConnOptions.length" class="muted" style="font-size:12px">未发现真实连接（留空表示不限制）</span>
                        <label v-for="c in createConnOptions" :key="c.value" :title="c.id">
                          <input type="checkbox" class="ak-c-conn" :value="c.value" v-model="Create.conns">
                          <span>{{ c.label }}<template v-if="c.id && c.id !== c.value"> <span class="dim mono" style="font-size:10.5px">{{ c.id }}</span></template></span>
                        </label>
                      </div>
                      <input class="inp" id="akCreateConnsExtra" v-model="Create.extraConns" placeholder="其他连接名（逗号分隔，可选）" autocomplete="off" style="margin-top:4px">
                    </div>
                    <label class="field">Schema（逗号分隔，空 = *）
                      <input class="inp" id="akCreateSchemas" v-model="Create.schemas" placeholder="例如 devdb, shop" autocomplete="off">
                    </label>
                  </div>
                  <div class="preview-actions" style="border:0;padding:10px 0 0">
                    <button type="button" class="btn run" id="akCreateBtn" data-ak-act="create" :disabled="busyAll || UI.creating" @click="createKey">
                      <svg class="ic" aria-hidden="true"><use href="#i-plus"/></svg>{{ UI.creating ? '提交中…' : '新建 API Key' }}
                    </button>
                  </div>
                </div>
              </div>
            </template>

            <!-- ===== 使用记录 ===== -->
            <template v-else>
              <div class="card" style="margin-top:12px">
                <div class="card-h">
                  <svg class="ic" aria-hidden="true"><use href="#i-hist"/></svg>
                  使用记录 <span class="muted">GET /api/audit?actor=apikey:&lt;name&gt;</span>
                  <span class="spacer"></span>
                  <button type="button" class="btn ghost" data-ak-act="usage-refresh" :disabled="busyAll || !UI.keys.length || U.loading" @click="refreshUsage">
                    <svg class="ic" aria-hidden="true"><use href="#i-refresh"/></svg>刷新
                  </button>
                </div>
                <div class="card-b">
                  <div class="ak-filters">
                    <label class="field">API Key
                      <select class="inp" id="akUKey" data-ak-usage-key :disabled="!UI.keys.length" :value="U.name" @change="onUsageKeyChange">
                        <template v-if="UI.keys.length">
                          <option v-for="k in UI.keys" :key="k.name" :value="k.name">
                            {{ k.name }}{{ isExpired(k) ? '（已过期）' : (!k.enabled ? '（停用）' : '') }}
                          </option>
                        </template>
                        <option v-else value="">（暂无 API Key）</option>
                      </select>
                    </label>
                    <label class="field">条数 limit
                      <select class="inp" id="akULimit" data-ak-usage-limit :value="U.limit" @change="onUsageLimitChange">
                        <option v-for="n in ['50', '100', '200']" :key="n" :value="n">{{ n }}</option>
                      </select>
                    </label>
                    <label class="check" style="display:flex;align-items:center;gap:6px;font-size:12px;height:28px">
                      <input type="checkbox" id="akUFail" data-ak-usage-fail v-model="U.onlyFail">
                      <span>仅失败</span>
                    </label>
                    <span class="spacer"></span>
                    <span class="muted" style="font-size:11.5px">使用记录来自 <span class="mono">/api/audit?actor=apikey:&lt;name&gt;</span></span>
                  </div>

                  <div v-if="!UI.keys.length" class="muted" style="padding:12px 0">请先创建 API Key 后查看使用记录。</div>
                  <div v-else-if="U.err" class="ak-err on">{{ U.err }}</div>
                  <div v-else-if="(!U.loaded && U.loading) || (!U.loaded && !U.entries.length)" class="muted" style="padding:12px 0">加载中…</div>
                  <template v-else>
                    <table class="mini">
                      <thead>
                        <tr>
                          <th>时间</th><th>动作</th><th>连接</th><th>Schema</th>
                          <th>SQL</th><th>结果</th><th>耗时</th><th>错误</th>
                        </tr>
                      </thead>
                      <tbody>
                        <template v-if="filteredUsageRows.length">
                          <tr v-for="(e, idx) in filteredUsageRows" :key="(e && e.id !== undefined ? e.id : idx)">
                            <td class="mono dim">{{ fmtCellTime(e && e.ts) }}</td>
                            <td class="mono">{{ txt(e && e.action) || '—' }}</td>
                            <td class="mono">{{ txt(e && e.connection_id) || '—' }}</td>
                            <td class="mono">{{ txt(e && e.schema) || '—' }}</td>
                            <td>
                              <span v-if="txt(e && e.sql)" class="ak-sql mono" :title="txt(e && e.sql)">{{ txt(e && e.sql) }}</span>
                              <span v-else class="dim">—</span>
                            </td>
                            <td>
                              <span v-if="e && e.ok" class="badge g">成功</span>
                              <span v-else class="badge r">失败{{ (e && e.code) ? (' · ' + txt(e.code)) : '' }}</span>
                            </td>
                            <td class="mono">{{ elapsedText(e) }}</td>
                            <td style="max-width:260px;white-space:normal;word-break:break-word" :style="{ color: (e && e.error) ? 'var(--danger)' : 'var(--fg-muted)' }">{{ txt(e && e.error) || '—' }}</td>
                          </tr>
                        </template>
                        <tr v-else>
                          <td colspan="8" class="dim" style="text-align:center;padding:14px">{{ usageEmptyMsg }}</td>
                        </tr>
                      </tbody>
                    </table>
                    <div class="preview-actions" style="border:0;padding:10px 0 0;justify-content:space-between;align-items:center">
                      <span class="muted" style="font-size:11.5px">
                        已载入 {{ U.entries.length }} 条{{ U.onlyFail ? ('（仅显示失败 ' + filteredUsageRows.length + ' 条）') : '' }}{{ U.loadingMore ? ' · 加载中…' : '' }}
                      </span>
                      <span v-if="U.entries.length >= 400" class="muted" style="font-size:11.5px">已显示 400 条上限</span>
                      <button v-else-if="U.hasMore" type="button" class="btn ghost" data-ak-act="usage-more" :disabled="busyAll || U.loading" @click="moreUsage">
                        {{ U.loading ? '加载中…' : '加载更早' }}
                      </button>
                      <span v-else-if="U.loaded" class="muted" style="font-size:11.5px">没有更早的记录</span>
                    </div>
                  </template>
                </div>
              </div>
            </template>
          </template>
        </div>

        <!-- 明文密钥只显示一次 -->
        <div v-if="secretModal.open" class="modal-backdrop ak-secret-modal" @click.self="closeModal">
          <div class="modal" style="width:500px" role="dialog" aria-modal="true">
            <div class="modal-h">
              <svg class="ic" aria-hidden="true"><use href="#i-key"/></svg>
              <span>{{ secretModal.title }}</span>
              <span class="spacer"></span>
              <button type="button" class="icon-btn" data-ak-mx title="关闭" @click="closeModal">
                <svg class="ic" aria-hidden="true"><use href="#i-x"/></svg>
              </button>
            </div>
            <div class="modal-b">
              <div class="muted" style="font-size:12px">明文 API Key 只显示这一次，请立即复制并妥善保存。服务端仅保存 salted SHA-256 哈希，之后无法再次查看。</div>
              <div style="display:flex;gap:8px;align-items:center">
                <code class="mono ak-secret" id="akSecretText">{{ secretModal.secret }}</code>
                <button type="button" class="btn run" data-ak-copy @click="copyText(secretModal.secret)">
                  <svg class="ic" aria-hidden="true"><use href="#i-copy"/></svg>复制
                </button>
              </div>
            </div>
            <div class="modal-f">
              <span class="spacer"></span>
              <button type="button" class="btn ghost" data-ak-mx @click="closeModal">关闭</button>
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
.ak-sql{display:inline-block;max-width:280px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;vertical-align:bottom}
.ak-kv{display:grid;grid-template-columns:repeat(auto-fit,minmax(220px,1fr));gap:6px 14px;font-size:12px;margin-bottom:10px}
.ak-rowacts{white-space:nowrap}
.ak-rowacts .btn{font-size:11px;padding:3px 8px;margin-left:4px}
.ak-secret{flex:1;padding:8px 10px;border:1px solid var(--border);border-radius:8px;background:var(--bg-soft);word-break:break-all;font-family:var(--font-mono)}
.ak-filters{display:flex;gap:8px;flex-wrap:wrap;align-items:flex-end;margin-bottom:8px}
.ak-note{font-size:11.5px;margin-top:8px}
.ak-cards{display:flex;flex-direction:column;gap:10px}
.ak-checkrow{display:flex;flex-wrap:wrap;gap:6px;align-items:center}
@media(max-width:820px){
  .ak-wrap .card-b{overflow-x:auto;-webkit-overflow-scrolling:touch}
  .ak-wrap .card-b > table{display:block;overflow-x:auto;white-space:nowrap}
  .ak-wrap .ak-rowacts .btn{min-height:30px}
  .ak-wrap .ak-filters{flex-direction:column;align-items:stretch}
  .ak-wrap .ak-filters .field,.ak-wrap .ak-filters select,.ak-wrap .ak-filters input{width:100%;box-sizing:border-box}
  .ak-wrap .ak-filters > .spacer{display:none}
  .ak-wrap .preview-actions{flex-wrap:wrap;gap:6px}
  .ak-wrap .du-checks{grid-template-columns:1fr!important}
  .ak-wrap .du-form{grid-template-columns:1fr}
  .ak-wrap .du-form .btn{min-height:36px}
  .ak-wrap .modal-f .btn{min-height:36px}
}
@media(max-width:560px){
  .ak-wrap .kpis{grid-template-columns:repeat(2,minmax(0,1fr))}
  .ak-wrap .ak-kv{grid-template-columns:1fr}
}
</style>
