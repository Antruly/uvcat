<script setup>
import { ref, reactive, computed, nextTick, watch, onMounted, onBeforeUnmount } from 'vue'
import { S, ensureOpen, toast } from '../../../store'
import {
  apiErr, errText, qident, isSqlServerConn, maskSqlServerPassword,
  fetchSqlServerUsers, fetchSqlServerUserDetail,
  createSqlServerUser, alterSqlServerUser
} from './sqlserverApi'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

let alive = true
let reqSeq = 0
let detailSeq = 0
let searchTimer = null

/* ---------- 连接 ---------- */
const conns = computed(() => {
  const list = (S.connections || []).filter(isSqlServerConn)
  if (isSqlServerConn(props.conn) && !list.some(c => c.id === props.conn.id)) {
    return [props.conn, ...list]
  }
  return list
})
function findConn(id) {
  if (!id) return null
  return conns.value.find(c => c.id === id) ||
    (isSqlServerConn(props.conn) && props.conn.id === id ? props.conn : null) ||
    (S.connections || []).find(c => c.id === id && isSqlServerConn(c)) || null
}
const initialConnId = () => {
  if (isSqlServerConn(props.conn) && props.conn.id) return props.conn.id
  if (conns.value.some(c => c.id === S.curConnId)) return S.curConnId
  return (conns.value[0] && conns.value[0].id) || ''
}
const selectedConnId = ref(initialConnId())
const curConn = computed(() => findConn(selectedConnId.value) || (isSqlServerConn(props.conn) ? props.conn : null) || conns.value[0] || null)
const unsupported = computed(() => !!props.conn && !!props.conn.id && !isSqlServerConn(props.conn))
const connName = computed(() => (curConn.value && curConn.value.name) || '未选择连接')

/* ---------- 列表状态 ---------- */
const roles = ref([])
const selected = ref('')
const currentCid = ref('')
const loading = ref(false)
const loadError = ref('')
const warning = ref('')
const usedFallback = ref(false)

const searchInput = ref('')
const search = ref('')
const visibleLimit = ref(50)

/* ---------- 详情状态 ---------- */
const detail = ref(null)
const detailPrivs = ref([])
const detailLoading = ref(false)
const detailError = ref('')
const detailPrivError = ref('')
const detailView = ref('all')
const actionMsg = ref('')

/* ---------- 属性编辑 ---------- */
const attrsDraft = reactive({ disabled: false })
const attrsSaved = reactive({ disabled: false })
const attrsBusy = ref(false)
const attrsErr = ref('')
const attrsMsg = ref('')

/* ---------- 创建 ---------- */
const createForm = reactive({ name: '', password: '' })
const createBusy = ref(false)
const createErr = ref('')
const createMsg = ref('')

/* ---------- 弹窗 ---------- */
const pwdModal = reactive({ open: false, password: '', confirm: '', error: '' })
const pwdBusy = ref(false)
const pwdInput = ref(null)
const delModal = reactive({ open: false, target: '', error: '' })
const delBusy = ref(false)

/* ---------- 派生 ---------- */
const selectedRole = computed(() => roles.value.find(r => r.name === selected.value) || null)
const selectedDetail = computed(() => {
  if (detail.value) return detail.value
  const r = selectedRole.value
  if (!r) return null
  return { name: r.name, host: r.host || '', attributes: r.attributes || '', created: r.created || '' }
})
const selectedAttributes = computed(() => String((selectedDetail.value && selectedDetail.value.attributes) || ''))
const selectedCreated = computed(() => String((selectedDetail.value && selectedDetail.value.created) || ''))
const selectedHost = computed(() => String((selectedDetail.value && selectedDetail.value.host) || ''))
const dbName = computed(() => {
  const c = curConn.value || {}
  return c.dbname || c.database || 'master'
})

function isSystemLogin(name) {
  const n = String(name || '')
  if (/^(sa|dbo|guest|public|sys)$/i.test(n)) return true
  if (/^(NT AUTHORITY\\|BUILTIN\\|##)/i.test(n)) return true
  if (/^(root|mysql\.|mariadb\.|system)/i.test(n)) return true
  return false
}
function isProtectedRole(r) {
  if (!r) return false
  const nm = String(r.name || '')
  if (isSystemLogin(nm)) return true
  const cur = String((curConn.value && curConn.value.user) || '').toLowerCase()
  return !!cur && nm.toLowerCase() === cur
}
const selectedProtected = computed(() => isProtectedRole(selectedRole.value))

const attrsDirty = computed(() => attrsDraft.disabled !== attrsSaved.disabled)

function roleSummary(r) {
  const attr = String((r && r.attributes) || '').trim()
  const bits = []
  if (attr) bits.push(attr)
  else bits.push('登录名')
  if (r && r.created) bits.push('创建于 ' + r.created)
  return bits.join(' · ')
}

const filteredRoles = computed(() => {
  const kw = search.value
  if (!kw) return roles.value
  return roles.value.filter(r => {
    const hay = [r.name, r.host, r.attributes, r.created, roleSummary(r)].join(' ').toLowerCase()
    return hay.includes(kw)
  })
})
const visibleRoles = computed(() => filteredRoles.value.slice(0, visibleLimit.value))
const hasMoreRoles = computed(() => filteredRoles.value.length > visibleRoles.value.length)

const previewSql = computed(() => {
  const lines = []
  const formName = String(createForm.name || '').trim()
  if (formName) {
    lines.push('CREATE LOGIN ' + qident(formName) + " WITH PASSWORD = N'***';")
  }
  if (selected.value) {
    if (attrsDirty.value) {
      lines.push('ALTER LOGIN ' + qident(selected.value) + ' ' + (attrsDraft.disabled ? 'DISABLE' : 'ENABLE') + ';')
    }
    lines.push('-- 改口令：ALTER LOGIN ' + qident(selected.value) + " WITH PASSWORD = N'***';")
    if (!selectedProtected.value) lines.push('-- 删除：DROP LOGIN ' + qident(selected.value) + ';')
  }
  if (!lines.length) {
    lines.push('-- SQL Server 登录名：CREATE LOGIN / ALTER LOGIN / DROP LOGIN')
    lines.push('-- 登录名没有 @host 概念（host 留空）；数据库权限归属数据库用户。')
  } else if (!formName) {
    lines.push('-- 登录名没有 @host 概念（host 留空）')
  }
  return lines.join('\n')
})

/* ---------- 搜索 ---------- */
function onSearchInput(e) {
  searchInput.value = e.target.value
  if (searchTimer) clearTimeout(searchTimer)
  searchTimer = setTimeout(() => {
    search.value = String(searchInput.value || '').trim().toLowerCase()
    visibleLimit.value = 50
  }, 180)
}
function clearSearch() {
  if (searchTimer) { clearTimeout(searchTimer); searchTimer = null }
  searchInput.value = ''
  search.value = ''
  visibleLimit.value = 50
}
function showMoreRoles() { visibleLimit.value += 50 }

/* ---------- 详情 ---------- */
function resetDetail() {
  detail.value = null
  detailPrivs.value = []
  detailError.value = ''
  detailPrivError.value = ''
  attrsErr.value = ''
  attrsMsg.value = ''
  detailLoading.value = false
  attrsDraft.disabled = false
  attrsSaved.disabled = false
}
function initAttrs() {
  const attr = selectedAttributes.value || String((selectedRole.value && selectedRole.value.attributes) || '')
  attrsDraft.disabled = /\bDISABLED\b/i.test(attr)
  attrsSaved.disabled = attrsDraft.disabled
  attrsErr.value = ''
  attrsMsg.value = ''
}

async function loadDetail(cidArg, nameArg) {
  const cid = cidArg || currentCid.value
  const name = nameArg || selected.value
  if (!cid || !name) { resetDetail(); return }
  const seq = ++detailSeq
  detailLoading.value = true
  detailError.value = ''
  detailPrivError.value = ''
  attrsErr.value = ''
  attrsMsg.value = ''
  try {
    const res = await fetchSqlServerUserDetail(cid, name)
    if (!alive || seq !== detailSeq) return
    detail.value = res.detail
    detailPrivs.value = res.privileges || []
    detailError.value = res.detailError || ''
    detailPrivError.value = res.privError || ''
    initAttrs()
  } catch (e) {
    if (!alive || seq !== detailSeq) return
    detail.value = null
    detailPrivs.value = []
    detailError.value = errText(e)
    initAttrs()
  } finally {
    if (alive && seq === detailSeq) detailLoading.value = false
  }
}

function selectRole(name) {
  if (!name) return
  selected.value = name
  detailView.value = 'all'
  actionMsg.value = ''
  detail.value = null
  detailPrivs.value = []
  detailError.value = ''
  detailPrivError.value = ''
  initAttrs()
  loadDetail(currentCid.value, name)
}

function showSection(kind) {
  const v = detailView.value
  if (v === 'all') return true
  return v === kind
}

/* ---------- 加载列表 ---------- */
async function loadAll() {
  const seq = ++reqSeq
  loadError.value = ''
  warning.value = ''
  usedFallback.value = false
  attrsErr.value = ''
  attrsMsg.value = ''
  actionMsg.value = ''
  const c = curConn.value
  if (!c) {
    roles.value = []
    selected.value = ''
    currentCid.value = ''
    loadError.value = '未选择 SQL Server 连接'
    loading.value = false
    resetDetail()
    detailSeq++
    return
  }
  loading.value = true
  try {
    const cid = await ensureOpen(c)
    if (!alive || seq !== reqSeq) return
    currentCid.value = cid
    const data = await fetchSqlServerUsers(cid)
    if (!alive || seq !== reqSeq) return
    roles.value = data.roles || []
    warning.value = (data.warnings || []).join('；')
    usedFallback.value = !!data.usedFallback
    if (selected.value && !roles.value.some(r => r.name === selected.value)) selected.value = ''
    if (!selected.value && roles.value.length) {
      const curUser = String(c.user || '').toLowerCase()
      const pref = roles.value.find(r => r.name.toLowerCase() === curUser) ||
        roles.value.find(r => r.name.toLowerCase() === 'sa') ||
        roles.value[0]
      selected.value = pref ? pref.name : ''
    }
    if (selected.value) {
      await loadDetail(cid, selected.value)
    } else {
      resetDetail()
      detailSeq++
    }
  } catch (e) {
    if (!alive || seq !== reqSeq) return
    roles.value = []
    selected.value = ''
    loadError.value = errText(e)
    resetDetail()
    detailSeq++
  } finally {
    if (alive && seq === reqSeq) loading.value = false
  }
}

function refreshAll() {
  createErr.value = ''
  createMsg.value = ''
  loadAll()
}

function onConnChange(id) {
  if (!id || id === selectedConnId.value) return
  selectedConnId.value = id
  clearSearch()
  roles.value = []
  selected.value = ''
  currentCid.value = ''
  loadError.value = ''
  warning.value = ''
  createErr.value = ''
  createMsg.value = ''
  resetDetail()
  detailSeq++
  reqSeq++
  loadAll()
}

/* ---------- 新建登录名 ---------- */
function maskSql(sql) {
  return maskSqlServerPassword(sql)
}

async function doCreate() {
  if (createBusy.value) return
  createErr.value = ''
  createMsg.value = ''
  const name = String(createForm.name || '').trim()
  const pwd = String(createForm.password || '')
  if (!name) { createErr.value = '请输入用户名'; toast('请输入用户名', 'i-x'); return }
  if (!/^[A-Za-z][A-Za-z0-9_$#.-]{0,63}$/.test(name)) {
    createErr.value = '用户名仅支持字母开头，包含字母/数字/_$#.- 等'
    toast(createErr.value, 'i-x')
    return
  }
  if (!pwd || pwd.length < 4) { createErr.value = '口令至少 4 位'; toast(createErr.value, 'i-x'); return }
  const c = curConn.value
  if (!c) { createErr.value = '未选择 SQL Server 连接'; return }
  createBusy.value = true
  try {
    const cid = currentCid.value || await ensureOpen(c)
    if (!alive) return
    currentCid.value = cid
    const j = await createSqlServerUser(cid, name, pwd)
    if (!alive) return
    if (!j || j.ok !== true) throw new Error(apiErr(j, '创建用户失败'))
    const sql = j.sql ? maskSql(j.sql) : ''
    createMsg.value = '创建成功' + (sql ? '：' + sql : '')
    createForm.name = ''
    createForm.password = ''
    selected.value = name
    toast('已创建数据库用户：' + name)
    await loadAll()
  } catch (e) {
    if (!alive) return
    createErr.value = errText(e)
    toast('创建用户失败：' + createErr.value, 'i-x')
  } finally {
    if (alive) createBusy.value = false
  }
}

/* ---------- 应用登录名属性 ---------- */
async function applyAttrs() {
  if (attrsBusy.value || !attrsDirty.value) return
  if (selectedProtected.value) {
    attrsErr.value = '当前连接账号 / 系统登录名不可在此禁用或启用'
    return
  }
  const cid = currentCid.value
  const name = selected.value
  if (!cid || !name) { attrsErr.value = '连接尚未打开'; return }
  attrsBusy.value = true
  attrsErr.value = ''
  attrsMsg.value = ''
  actionMsg.value = ''
  const attrText = attrsDraft.disabled ? 'DISABLE' : 'ENABLE'
  try {
    const j = await alterSqlServerUser(cid, name, { attributes: attrText })
    if (!alive) return
    if (!j || j.ok !== true) throw new Error(apiErr(j, '修改登录名属性失败'))
    attrsMsg.value = '已执行：' + (j.sql || ('ALTER LOGIN ' + qident(name) + ' ' + attrText))
    attrsSaved.disabled = attrsDraft.disabled
    toast('登录名属性已更新：' + name)
    await loadAll()
  } catch (e) {
    if (!alive) return
    attrsErr.value = errText(e)
    toast('修改属性失败：' + attrsErr.value, 'i-x')
  } finally {
    if (alive) attrsBusy.value = false
  }
}

/* ---------- 改口令 ---------- */
function openPwdModal() {
  if (!selected.value || selectedProtected.value) return
  pwdModal.password = ''
  pwdModal.confirm = ''
  pwdModal.error = ''
  pwdModal.open = true
  nextTick(() => { if (pwdInput.value) pwdInput.value.focus() })
}
function closePwdModal() {
  if (pwdBusy.value) return
  pwdModal.open = false
}
async function changePassword() {
  if (pwdBusy.value) return
  const cid = currentCid.value
  const name = selected.value
  if (!cid || !name) { pwdModal.error = '连接尚未打开'; return }
  const a = String(pwdModal.password || '')
  const b = String(pwdModal.confirm || '')
  if (!a || a.length < 4) { pwdModal.error = '口令至少 4 位'; return }
  if (a !== b) { pwdModal.error = '两次输入的口令不一致'; return }
  pwdBusy.value = true
  pwdModal.error = ''
  try {
    const j = await alterSqlServerUser(cid, name, { password: a })
    if (!alive) return
    if (!j || j.ok !== true) throw new Error(apiErr(j, '修改口令失败'))
    const sql = maskSql(j.sql || ('ALTER LOGIN ' + qident(name) + " WITH PASSWORD = N'***'"))
    pwdModal.password = ''
    pwdModal.confirm = ''
    pwdModal.open = false
    actionMsg.value = '已修改口令：' + sql
    toast('已修改口令：' + name)
  } catch (e) {
    if (!alive) return
    pwdModal.error = errText(e)
    toast('改口令失败：' + pwdModal.error, 'i-x')
  } finally {
    if (alive) pwdBusy.value = false
  }
}

/* ---------- 删除登录名 ---------- */
function openDeleteConfirm() {
  if (!selected.value || selectedProtected.value) return
  delModal.target = selected.value
  delModal.error = ''
  delModal.open = true
}
function closeDeleteModal() {
  if (delBusy.value) return
  delModal.open = false
}
async function confirmDelete() {
  if (delBusy.value) return
  const cid = currentCid.value
  const target = delModal.target || selected.value
  if (!cid || !target) { delModal.error = '连接尚未打开'; return }
  delBusy.value = true
  delModal.error = ''
  try {
    const j = await alterSqlServerUser(cid, target, { drop: true })
    if (!alive) return
    if (!j || j.ok !== true) throw new Error(apiErr(j, '删除用户失败'))
    delModal.open = false
    toast('已删除登录名：' + target, 'i-tr')
    if (selected.value === target) selected.value = ''
    actionMsg.value = '已删除登录名：' + target + (j.sql ? '（' + j.sql + '）' : '')
    await loadAll()
  } catch (e) {
    if (!alive) return
    delModal.error = errText(e)
    toast('删除失败：' + delModal.error, 'i-x')
  } finally {
    if (alive) delBusy.value = false
  }
}

async function copyPreview() {
  const text = previewSql.value
  let ok = false
  try {
    if (navigator.clipboard && navigator.clipboard.writeText) {
      await navigator.clipboard.writeText(text)
      ok = true
    }
  } catch (e) { ok = false }
  if (!ok) {
    try {
      const ta = document.createElement('textarea')
      ta.value = text
      ta.style.position = 'fixed'
      ta.style.left = '-9999px'
      document.body.appendChild(ta)
      ta.select()
      ok = document.execCommand('copy')
      ta.remove()
    } catch (e) { ok = false }
  }
  if (ok) toast('已复制 SQL 预览')
  else toast('复制失败', 'i-x')
}

function onKeydown(e) {
  if (e.key !== 'Escape') return
  if (pwdModal.open && !pwdBusy.value) {
    e.stopPropagation()
    pwdModal.open = false
  } else if (delModal.open && !delBusy.value) {
    e.stopPropagation()
    delModal.open = false
  }
}

watch(() => props.conn && props.conn.id, id => {
  if (!id || id === selectedConnId.value) return
  if (isSqlServerConn(props.conn)) {
    selectedConnId.value = id
    clearSearch()
    selected.value = ''
    resetDetail()
    detailSeq++
    reqSeq++
    loadAll()
  }
})

onMounted(() => {
  document.addEventListener('keydown', onKeydown, true)
  loadAll()
})
onBeforeUnmount(() => {
  alive = false
  document.removeEventListener('keydown', onKeydown, true)
  if (searchTimer) { clearTimeout(searchTimer); searchTimer = null }
  reqSeq++
  detailSeq++
})
</script>

<template>
  <div class="pane active du-pane" role="tabpanel">
    <div class="pane-body">
      <div class="card">
        <div class="card-h du-head">
          <svg class="ic"><use href="#i-key"/></svg>
          <span>数据库用户与权限</span>
          <span class="muted mono du-api">/api/meta/users · user_details · /api/create/user · /api/user/alter</span>
          <span class="spacer"></span>
          <label class="field du-conn-field">连接
            <select class="inp" :value="selectedConnId" :disabled="loading || !conns.length" @change="onConnChange($event.target.value)">
              <option v-for="c in conns" :key="c.id" :value="c.id">{{ c.name }} · SQL Server</option>
            </select>
          </label>
        </div>
      </div>

      <div v-if="unsupported" class="card">
        <div class="card-h">
          <svg class="ic"><use href="#i-key"/></svg>
          <span>数据库用户</span>
          <span class="muted mono">SQL Server 登录名</span>
        </div>
        <div class="card-b">
          <div class="du-empty">
            <svg class="ic"><use href="#i-db"/></svg>
            <b>当前连接不是 SQL Server</b>
            <span>本模块仅实现 SQL Server 登录名与数据库权限页面，请在顶部切换到 SQL Server 连接。</span>
          </div>
        </div>
      </div>

      <template v-else>
        <div class="du-grid">
          <div class="card">
            <div class="card-h">
              <svg class="ic"><use href="#i-key"/></svg>
              <span>SQL Server 登录名 / 用户</span>
              <span class="muted mono">/api/meta/users · user_details</span>
              <span class="spacer"></span>
              <button class="btn ghost" type="button" :disabled="loading" title="刷新登录名列表" @click="refreshAll">
                <svg class="ic" :class="{ 'du-rot': loading }"><use href="#i-refresh"/></svg>刷新
              </button>
            </div>
            <div class="card-b">
              <div v-if="loading && !roles.length" class="du-empty">
                <span class="spin"></span><span>读取登录名中…</span>
              </div>
              <div v-else-if="loadError" class="du-error">{{ loadError }}</div>
              <template v-else>
                <div v-if="warning" class="du-warn">{{ warning }}</div>

                <div class="du-tools">
                  <div class="du-search">
                    <svg class="ic"><use href="#i-search"/></svg>
                    <input :value="searchInput" type="text" placeholder="搜索登录名 / 属性…" aria-label="搜索登录名"
                           @input="onSearchInput">
                  </div>
                  <button v-if="searchInput" class="btn ghost du-mini-btn" type="button" title="清除搜索" @click="clearSearch">
                    <svg class="ic"><use href="#i-x"/></svg>
                  </button>
                  <span class="muted du-count">{{ filteredRoles.length }} / {{ roles.length }}</span>
                </div>

                <div v-if="!roles.length" class="du-empty">
                  <svg class="ic"><use href="#i-key"/></svg>
                  <b>当前没有可列出的登录名</b>
                  <span>后端 /api/meta/users 与 /api/meta/user_details 均返回空列表。</span>
                </div>
                <div v-else-if="!filteredRoles.length" class="du-empty">
                  <svg class="ic"><use href="#i-search"/></svg>
                  <b>没有匹配的登录名</b>
                  <span>尝试更换关键词，或 <button class="du-link" type="button" @click="clearSearch">清除搜索</button>。</span>
                </div>
                <template v-else>
                  <div class="du-list-wrap">
                    <table class="mini">
                      <thead><tr><th>登录名 / 属性</th><th></th></tr></thead>
                      <tbody>
                        <tr v-for="r in visibleRoles" :key="r.name" :class="{ 'du-row-on': r.name === selected }">
                          <td>
                            <div class="mono">{{ r.name }}
                              <span v-if="isProtectedRole(r)" class="badge n" title="当前连接账号或系统登录名">系统账号</span>
                            </div>
                            <div class="du-cell-sub du-wrap">{{ roleSummary(r) }}</div>
                          </td>
                          <td class="right">
                            <button class="btn ghost du-sel" type="button" @click="selectRole(r.name)">详情</button>
                          </td>
                        </tr>
                      </tbody>
                    </table>
                  </div>
                  <div v-if="hasMoreRoles" class="du-more-row">
                    <button class="btn ghost" type="button" @click="showMoreRoles">
                      显示更多（剩余 {{ filteredRoles.length - visibleRoles.length }}）
                    </button>
                  </div>
                </template>

                <div v-if="loading" class="du-refreshing"><span class="spin"></span><span>刷新中…</span></div>

                <div class="du-sec">
                  <div class="du-sec-t">新建用户 / 账号</div>
                  <div class="du-form">
                    <label class="field">用户名
                      <input class="inp" type="text" placeholder="例如 app_reader" v-model="createForm.name"
                             :disabled="createBusy" autocomplete="off" @keyup.enter="doCreate">
                    </label>
                    <label class="field">口令
                      <input class="inp" type="password" placeholder="至少 4 位" v-model="createForm.password"
                             :disabled="createBusy" @keyup.enter="doCreate">
                    </label>
                    <button class="btn run" type="button" :disabled="createBusy" @click="doCreate">
                      <svg class="ic"><use href="#i-plus-tab"/></svg>{{ createBusy ? '创建中…' : '创建用户' }}
                    </button>
                  </div>
                  <div class="du-note du-form-note">
                    SQL Server → <span class="mono">CREATE LOGIN</span>；登录名没有 <span class="mono">@host</span> 概念（host 留空）。
                  </div>
                  <div v-if="createMsg" class="du-ok">{{ createMsg }}</div>
                  <div v-if="createErr" class="du-error">{{ createErr }}</div>
                </div>
              </template>
            </div>
          </div>

          <div class="card">
            <div class="card-h">
              <svg class="ic"><use href="#i-edit"/></svg>
              <span>登录名详情 · <span class="mono">{{ selected || '—' }}</span></span>
              <span class="muted mono">/api/meta/user_details · privileges</span>
              <span class="spacer"></span>
              <span v-if="detailLoading" class="muted du-refreshing"><span class="spin"></span>读取中…</span>
            </div>
            <div class="card-b">
              <div v-if="loading && !roles.length" class="du-empty">
                <span class="spin"></span><span>读取登录名中…</span>
              </div>
              <div v-else-if="!selected" class="du-empty">
                <svg class="ic"><use href="#i-key"/></svg>
                <b>未选择登录名</b>
                <span>在左侧列表点击「详情」查看登录名属性、创建时间与数据库权限。</span>
              </div>
              <div v-else-if="detailLoading" class="du-empty">
                <span class="spin"></span><span>读取登录名详情中…</span>
              </div>
              <template v-else>
                <div class="du-tabs" role="tablist" aria-label="登录名详情分段">
                  <button class="du-tab" type="button" :class="{ on: detailView === 'all' }" @click="detailView = 'all'">全部</button>
                  <button class="du-tab" type="button" :class="{ on: detailView === 'attr' }" @click="detailView = 'attr'">登录名属性</button>
                  <button class="du-tab" type="button" :class="{ on: detailView === 'priv' }" @click="detailView = 'priv'">数据库权限</button>
                </div>

                <div v-if="showSection('attr')" class="du-sec">
                  <div class="du-sec-head">
                    <div class="du-sec-t">登录名属性（ALTER LOGIN）</div>
                    <button class="btn ghost du-mini-btn" type="button"
                            :disabled="!attrsDirty || attrsBusy || selectedProtected"
                            :title="selectedProtected ? '当前连接账号 / 系统登录名不可在此禁用或启用' : ''"
                            @click="applyAttrs">
                      <svg class="ic"><use href="#i-check"/></svg>{{ attrsBusy ? '应用中…' : '应用属性' }}
                    </button>
                  </div>
                  <div v-if="detailError" class="du-error">{{ detailError }}</div>
                  <dl class="du-info">
                    <dt>名称</dt><dd class="mono">{{ selectedDetail && selectedDetail.name || selected }}</dd>
                    <dt>类型 / 属性</dt><dd class="mono">{{ selectedAttributes || '—' }}</dd>
                    <dt>创建时间</dt><dd class="mono">{{ selectedCreated || '—' }}</dd>
                    <dt>主机 / 域</dt><dd class="mono">{{ selectedHost || '—（SQL Server 无 @host）' }}</dd>
                  </dl>
                  <label class="ur-check">
                    <input type="checkbox" v-model="attrsDraft.disabled"
                           :disabled="attrsBusy || detailLoading || selectedProtected">
                    <span>禁用登录名（<span class="mono">ALTER LOGIN [name] DISABLE / ENABLE</span>）</span>
                  </label>
                  <div v-if="selectedProtected" class="du-note du-attr-note">
                    当前连接账号 / 系统登录名受保护，不允许在此禁用或启用。
                  </div>
                  <div v-if="attrsMsg" class="du-ok">{{ attrsMsg }}</div>
                  <div v-if="attrsErr" class="du-error">{{ attrsErr }}</div>
                </div>

                <div v-if="showSection('priv')" class="du-sec">
                  <div class="du-sec-head">
                    <div class="du-sec-t">数据库权限（{{ dbName }}）</div>
                    <span class="muted du-count">/api/meta/privileges · {{ detailPrivs.length }} 条授权</span>
                  </div>
                  <div v-if="detailPrivError" class="du-error">{{ detailPrivError }}</div>
                  <div v-if="usedFallback" class="du-note">
                    后端 <span class="mono">/api/meta/users</span> 对 SQL Server 返回空列表，左侧登录名来自真实
                    <span class="mono">/api/meta/user_details</span>（登录名类型与创建时间）。
                  </div>
                  <div v-if="!detailPrivs.length && !detailPrivError" class="du-note">
                    该登录名在 {{ dbName }} 中没有显式数据库权限。SQL Server 的数据库权限授予数据库用户（dbo / public 等），
                    此处按 <span class="mono">sys.database_permissions</span> 的 grantee 名匹配。
                  </div>
                  <div v-else-if="detailPrivs.length" class="du-list-wrap">
                    <table class="mini">
                      <thead><tr><th>权限</th><th>对象</th><th>可转授</th></tr></thead>
                      <tbody>
                        <tr v-for="(p, i) in detailPrivs" :key="p.privilege + '@' + p.object + '@' + i">
                          <td class="mono">{{ p.privilege }}</td>
                          <td class="mono du-wrap">{{ p.object || '—' }}</td>
                          <td>{{ p.grantable || 'NO' }}</td>
                        </tr>
                      </tbody>
                    </table>
                  </div>
                </div>

                <div class="du-actions">
                  <button class="btn ghost" type="button"
                          :disabled="!selected || detailLoading || selectedProtected"
                          :title="selectedProtected ? '当前连接账号 / 系统登录名不可在此修改口令' : ''"
                          @click="openPwdModal">改口令</button>
                  <button class="btn ghost" type="button"
                          :disabled="!selected || detailLoading || selectedProtected"
                          :title="selectedProtected ? '当前连接账号 / 系统登录名不可在此删除' : ''"
                          @click="openDeleteConfirm">删除登录名</button>
                  <span class="spacer"></span>
                </div>
                <div v-if="actionMsg" class="du-ok">{{ actionMsg }}</div>
              </template>
            </div>
          </div>
        </div>

        <div class="card">
          <div class="card-h">
            <svg class="ic"><use href="#i-copy"/></svg>
            <span>将执行的 SQL 预览</span>
            <span class="spacer"></span>
            <button class="btn ghost" type="button" @click="copyPreview">
              <svg class="ic"><use href="#i-copy"/></svg>复制
            </button>
          </div>
          <div class="card-b">
            <pre class="mono du-sql" id="sqlsrvSql">{{ previewSql }}</pre>
          </div>
        </div>
      </template>
    </div>

    <div v-if="pwdModal.open" class="modal-backdrop" @click.self="closePwdModal">
      <div class="modal" style="width:min(440px,96vw)" role="dialog" aria-modal="true" aria-label="修改口令">
        <div class="modal-h">
          <svg class="ic"><use href="#i-key"/></svg>修改口令
          <span class="muted mono">{{ selected }}</span>
          <span class="spacer"></span>
          <button class="icon-btn" type="button" title="关闭" :disabled="pwdBusy" @click="closePwdModal">
            <svg class="ic"><use href="#i-x"/></svg>
          </button>
        </div>
        <div class="modal-b">
          <label class="field">新口令
            <input ref="pwdInput" class="inp" type="password" v-model="pwdModal.password" placeholder="至少 4 位"
                   :disabled="pwdBusy" @keyup.enter="changePassword">
          </label>
          <label class="field">确认口令
            <input class="inp" type="password" v-model="pwdModal.confirm" placeholder="再次输入口令"
                   :disabled="pwdBusy" @keyup.enter="changePassword">
          </label>
          <div class="du-note">将调用 POST /api/user/alter（SQL Server → ALTER LOGIN … WITH PASSWORD），口令不落盘。</div>
          <div v-if="pwdModal.error" class="du-error">{{ pwdModal.error }}</div>
        </div>
        <div class="modal-f">
          <span class="spacer"></span>
          <button class="btn ghost" type="button" :disabled="pwdBusy" @click="closePwdModal">取消</button>
          <button class="btn run" type="button" :disabled="pwdBusy" @click="changePassword">
            <svg class="ic"><use href="#i-check"/></svg>{{ pwdBusy ? '提交中…' : '确认修改' }}
          </button>
        </div>
      </div>
    </div>

    <div v-if="delModal.open" class="modal-backdrop" @click.self="closeDeleteModal">
      <div class="modal" style="width:min(480px,96vw)" role="dialog" aria-modal="true" aria-label="确认删除登录名">
        <div class="modal-h">
          <svg class="ic" style="color:var(--danger)"><use href="#i-tr"/></svg>确认删除登录名？
          <span class="spacer"></span>
          <button class="icon-btn" type="button" title="关闭" :disabled="delBusy" @click="closeDeleteModal">
            <svg class="ic"><use href="#i-x"/></svg>
          </button>
        </div>
        <div class="modal-b">
          <div>将删除登录名 <b class="mono">{{ delModal.target }}</b>（DROP LOGIN）。删除后无法恢复。</div>
          <div class="du-note">若该登录名仍被数据库用户映射或拥有服务器级权限，SQL Server 会拒绝删除并在此原样显示后端错误。</div>
          <div v-if="delModal.error" class="du-error">{{ delModal.error }}</div>
        </div>
        <div class="modal-f">
          <span class="spacer"></span>
          <button class="btn ghost" type="button" :disabled="delBusy" @click="closeDeleteModal">取消</button>
          <button class="btn danger" type="button" :disabled="delBusy" @click="confirmDelete">
            <svg class="ic"><use href="#i-tr"/></svg>{{ delBusy ? '删除中…' : '确认删除' }}
          </button>
        </div>
      </div>
    </div>
  </div>
</template>

<style scoped>
.du-head { flex-wrap: wrap; row-gap: 6px; }
.du-api { overflow: hidden; text-overflow: ellipsis; white-space: nowrap; max-width: 100%; }
.du-conn-field { flex-direction: row; align-items: center; gap: 6px; margin: 0; white-space: nowrap; }
.du-conn-field select { width: 210px; height: 28px; }
.du-tools { display: flex; align-items: center; gap: 6px; margin-bottom: 8px; flex-wrap: wrap; }
.du-search { flex: 1; min-width: 140px; display: flex; align-items: center; gap: 6px; height: 28px; padding: 0 8px; border: 1px solid var(--border); border-radius: var(--r-sm); background: var(--bg); color: var(--fg-muted); }
.du-search input { flex: 1; min-width: 0; border: 0; outline: 0; background: transparent; color: var(--fg); height: 26px; padding: 0; font-size: 12px; }
.du-search .ic { width: 14px; height: 14px; }
.du-count { font-size: 11px; color: var(--fg-dim); white-space: nowrap; }
.du-mini-btn { height: 24px; padding: 0 7px; font-size: 11.5px; }
.du-refreshing { display: inline-flex; align-items: center; gap: 5px; font-size: 11.5px; color: var(--fg-dim); }
.du-list-wrap { overflow-x: auto; }
.du-row-on td { background: var(--accent-soft); }
.du-more-row { display: flex; justify-content: center; padding-top: 6px; }
.du-empty { display: flex; flex-direction: column; align-items: center; justify-content: center; gap: 6px; padding: 26px 12px; color: var(--fg-muted); text-align: center; font-size: 12px; }
.du-empty .ic { width: 26px; height: 26px; color: var(--fg-dim); }
.du-empty b { color: var(--fg); font-size: 12.5px; }
.du-link { border: 0; background: transparent; padding: 0; color: var(--accent); text-decoration: underline; font: inherit; }
.du-error { margin-top: 8px; padding: 7px 9px; border-radius: var(--r-sm); background: color-mix(in srgb, var(--danger) 12%, transparent); border: 1px solid color-mix(in srgb, var(--danger) 35%, transparent); color: var(--danger); font-size: 12px; white-space: pre-wrap; word-break: break-word; }
.du-ok { margin-top: 8px; padding: 7px 9px; border-radius: var(--r-sm); background: var(--accent-soft); border: 1px solid color-mix(in srgb, var(--accent) 35%, transparent); color: var(--accent); font-size: 12px; white-space: pre-wrap; word-break: break-word; line-height: 1.5; }
.du-warn { margin-bottom: 8px; padding: 7px 9px; border-radius: var(--r-sm); background: color-mix(in srgb, var(--warn) 12%, transparent); border: 1px solid color-mix(in srgb, var(--warn) 35%, transparent); color: var(--warn); font-size: 12px; white-space: pre-wrap; word-break: break-word; }
.du-note { font-size: 11.5px; color: var(--fg-dim); line-height: 1.45; margin-bottom: 8px; }
.du-form-note { margin-top: 8px; margin-bottom: 0; }
.du-attr-note { margin-top: 8px; margin-bottom: 0; }
.du-sec-head { display: flex; align-items: center; justify-content: space-between; gap: 8px; margin-bottom: 7px; flex-wrap: wrap; }
.du-sec-head .du-sec-t { margin-bottom: 0; }
.du-tabs { display: inline-flex; padding: 2px; gap: 2px; background: var(--muted); border: 1px solid var(--border-soft); border-radius: 99px; margin-bottom: 12px; flex-wrap: wrap; max-width: 100%; }
.du-tab { height: 24px; padding: 0 10px; border: 0; background: transparent; border-radius: 99px; color: var(--fg-muted); font-size: 11.5px; }
.du-tab:hover { color: var(--fg); }
.du-tab.on { background: var(--accent-soft); color: var(--fg); font-weight: 600; }
.du-info { display: grid; grid-template-columns: 92px minmax(0, 1fr); gap: 4px 10px; margin: 0 0 8px; font-size: 12px; }
.du-info dt { color: var(--fg-dim); }
.du-info dd { margin: 0; word-break: break-word; }
.du-actions { display: flex; gap: 6px; flex-wrap: wrap; align-items: center; padding-top: 12px; border-top: 1px solid var(--border-soft); margin-top: 14px; }
.btn.danger { background: var(--danger); color: #fff; border-color: transparent; font-weight: 600; }
.btn.danger:hover { filter: brightness(1.06); }
.du-rot { animation: du-spin .8s linear infinite; }
@keyframes du-spin { to { transform: rotate(360deg); } }

@media (max-width: 760px) {
  .du-head { align-items: flex-start; }
  .du-conn-field { width: 100%; }
  .du-conn-field select { flex: 1; width: auto; min-width: 0; }
  .du-tabs { width: 100%; border-radius: 8px; }
  .du-tab { flex: 1; min-width: 80px; }
  .du-actions .btn { flex: 1 1 auto; justify-content: center; }
  .du-form { grid-template-columns: 1fr; }
  .du-info { grid-template-columns: 76px minmax(0, 1fr); }
}
</style>
