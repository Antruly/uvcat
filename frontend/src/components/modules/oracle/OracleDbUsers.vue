<script setup>
import { ref, reactive, computed, watch, nextTick, onMounted, onBeforeUnmount } from 'vue'
import { S, ensureOpen, toast } from '../../../store'
import {
  errText, apiErr, isOracleConn, oracleConnections, findOracleConn, upperName,
  oracleCreateUserSql, oracleAlterUserSql, maskSqlSecrets, copyText,
  fetchUsers, fetchUserDetails, createUser, alterUser
} from './oracleApi'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

/* ---------- 连接 ---------- */
const conns = computed(() => oracleConnections(S.connections || [], props.conn))
const initialConnId = () => {
  if (isOracleConn(props.conn) && props.conn.id) return props.conn.id
  const cur = (S.connections || []).find(c => c.id === S.curConnId)
  if (isOracleConn(cur)) return cur.id
  return (conns.value[0] && conns.value[0].id) || ''
}
const selectedConnId = ref(initialConnId())
const curConn = computed(() => findOracleConn(conns.value, props.conn, selectedConnId.value))
const connName = computed(() => (curConn.value && curConn.value.name) || '未选择连接')
const unsupported = computed(() => !!curConn.value && !isOracleConn(curConn.value))

/* ---------- 状态 ---------- */
let alive = true
let loadSeq = 0
let searchTimer = null

const usersRaw = ref([])
const detailsRaw = ref([])
const currentCid = ref('')
const loading = ref(false)
const listError = ref('')
const detailWarn = ref('')
const lastSql = ref('')

const searchInput = ref('')
const searchQ = ref('')
const renderLimit = ref(100)

const drawerOpen = ref(false)
const selectedName = ref('')
const attrAction = ref('ACCOUNT UNLOCK')
const attrBusy = ref(false)
const attrErr = ref('')
const attrMsg = ref('')

const createForm = reactive({ name: '', password: '' })
const createError = ref('')
const createBusy = ref(false)

const pwdInput = ref(null)
const pwdModal = reactive({ open: false, user: '', password: '', confirm: '', error: '' })
const pwdBusy = ref(false)

const delModal = reactive({ open: false, user: '', error: '', busy: false })

const SYSTEM_USERS = new Set([
  'SYS', 'SYSTEM', 'DBSNMP', 'OUTLN', 'XDB', 'WMSYS', 'MDSYS', 'CTXSYS', 'ORDSYS',
  'ORDDATA', 'OLAPSYS', 'DVSYS', 'DVF', 'LBACSYS', 'AUDSYS', 'OJVMSYS', 'APPQOSSYS',
  'DBSFWUSER', 'ANONYMOUS', 'GSMADMIN_INTERNAL', 'GSMCATUSER', 'GSMUSER', 'MDDATA',
  'DIP', 'EXFSYS', 'SI_INFORMTN_SCHEMA', 'ORACLE_OCM', 'DBSFWUSER', 'REMOTE_SCHEDULER_AGENT'
])

/* ---------- 派生 ---------- */
const detailsMap = computed(() => {
  const map = {}
  for (const d of detailsRaw.value) {
    if (!d) continue
    const nm = String(d.name || d.user || '').trim()
    if (!nm) continue
    map[nm] = d
  }
  return map
})

const normalizedUsers = computed(() => {
  const map = detailsMap.value
  return usersRaw.value.map(u => {
    const name = String((u && (u.user || u.name || u.username)) || '').trim()
    const d = map[name] || map[upperName(name)] || {}
    const host = String((u && u.host) || (d && d.host) || '')
    const status = String((u && u.privileges) || (d && d.attributes) || '').trim() || '—'
    const attributes = String((d && d.attributes) || '')
    const created = String((d && d.created) || '')
    return {
      name,
      host,
      status,
      attributes,
      created,
      raw: u || {}
    }
  }).filter(u => u.name)
})

const statusCounts = computed(() => {
  const out = { open: 0, locked: 0, expired: 0 }
  for (const u of normalizedUsers.value) {
    if (u.status === 'OPEN') out.open++
    else if (/EXPIRED/i.test(u.status)) out.expired++
    else if (/LOCKED/i.test(u.status)) out.locked++
  }
  return out
})

function statusClass(status) {
  const s = String(status || '').toUpperCase()
  if (s === 'OPEN') return 'g'
  if (/EXPIRED/.test(s)) return 'y'
  if (/LOCKED/.test(s)) return 'r'
  return 'n'
}

const filteredUsers = computed(() => {
  const q = searchQ.value
  if (!q) return normalizedUsers.value
  return normalizedUsers.value.filter(u => {
    const hay = [u.name, u.status, u.created, u.host, u.attributes].join(' ').toLowerCase()
    return hay.includes(q)
  })
})
const visibleUsers = computed(() => filteredUsers.value.slice(0, renderLimit.value))

const detailUser = computed(() =>
  normalizedUsers.value.find(u => u.name === selectedName.value) || null
)

function isProtectedName(name) {
  const n = upperName(name)
  if (!n) return true
  if (SYSTEM_USERS.has(n)) return true
  const cu = upperName(curConn.value && curConn.value.user)
  return !!cu && n === cu
}

const sqlPreview = computed(() => {
  const lines = []
  const nm = upperName(createForm.name)
  if (nm) lines.push(oracleCreateUserSql(nm))
  if (selectedName.value) {
    lines.push('-- 当前用户 ' + selectedName.value)
    lines.push('ALTER USER "' + selectedName.value + '" ' + attrAction.value + ';')
    lines.push(oracleAlterUserSql(selectedName.value, 'password'))
    lines.push(oracleAlterUserSql(selectedName.value, 'drop'))
  }
  if (!lines.length) {
    return '-- 在「新建 Oracle 用户」中输入用户名，或点击用户「详情」后在此预览 Oracle 方言 SQL。'
  }
  return lines.join('\n')
})

/* ---------- 加载 ---------- */
async function loadData(opts = {}) {
  const seq = ++loadSeq
  const c = curConn.value
  if (!c) {
    usersRaw.value = []
    detailsRaw.value = []
    currentCid.value = ''
    listError.value = '没有可用的数据库连接'
    detailWarn.value = ''
    loading.value = false
    return
  }
  if (!isOracleConn(c)) {
    usersRaw.value = []
    detailsRaw.value = []
    currentCid.value = ''
    listError.value = ''
    detailWarn.value = ''
    loading.value = false
    return
  }
  loading.value = true
  listError.value = ''
  if (!opts.keepWarn) detailWarn.value = ''
  try {
    const cid = await ensureOpen(c)
    if (!alive || seq !== loadSeq) return
    currentCid.value = cid
    const [uR, dR] = await Promise.allSettled([fetchUsers(cid), fetchUserDetails(cid)])
    if (!alive || seq !== loadSeq) return
    if (uR.status === 'rejected') throw new Error(errText(uR.reason))
    const uj = uR.value
    if (!uj || uj.ok === false) {
      usersRaw.value = []
      detailsRaw.value = []
      listError.value = apiErr(uj, '读取用户列表失败')
      return
    }
    usersRaw.value = Array.isArray(uj.users) ? uj.users : (Array.isArray(uj.items) ? uj.items : [])
    if (dR.status === 'fulfilled' && dR.value && dR.value.ok !== false) {
      detailsRaw.value = Array.isArray(dR.value.users) ? dR.value.users : []
      detailWarn.value = ''
    } else {
      const reason = dR.status === 'rejected' ? dR.reason : dR.value
      detailsRaw.value = []
      detailWarn.value = '用户详情读取失败：' + apiErr(reason, errText(reason))
    }
    const names = normalizedUsers.value.map(u => u.name)
    if (opts.selectName && names.includes(opts.selectName)) selectedName.value = opts.selectName
    else if (selectedName.value && !names.includes(selectedName.value)) {
      selectedName.value = ''
      drawerOpen.value = false
    }
  } catch (e) {
    if (!alive || seq !== loadSeq) return
    usersRaw.value = []
    detailsRaw.value = []
    listError.value = errText(e)
  } finally {
    if (alive && seq === loadSeq) loading.value = false
  }
}

function refresh() {
  if (loading.value || createBusy.value) return
  lastSql.value = ''
  createError.value = ''
  attrErr.value = ''
  attrMsg.value = ''
  loadData({ keepWarn: true })
}

function onConnChange(ev) {
  const id = ev && ev.target ? ev.target.value : ''
  if (!id || id === selectedConnId.value) return
  selectedConnId.value = id
}

watch(selectedConnId, (id, old) => {
  if (!id || id === old) return
  closeAllOverlays()
  usersRaw.value = []
  detailsRaw.value = []
  currentCid.value = ''
  selectedName.value = ''
  listError.value = ''
  detailWarn.value = ''
  lastSql.value = ''
  createError.value = ''
  attrErr.value = ''
  attrMsg.value = ''
  loadData()
})

watch(() => props.conn && props.conn.id, id => {
  if (id && isOracleConn(props.conn) && id !== selectedConnId.value) selectedConnId.value = id
})

watch(searchInput, v => {
  if (searchTimer) clearTimeout(searchTimer)
  searchTimer = setTimeout(() => {
    searchTimer = null
    searchQ.value = String(v || '').trim().toLowerCase()
    renderLimit.value = 100
  }, 180)
})

function clearSearch() {
  if (searchTimer) { clearTimeout(searchTimer); searchTimer = null }
  searchInput.value = ''
  searchQ.value = ''
  renderLimit.value = 100
}

/* ---------- 新建用户 ---------- */
async function doCreate() {
  if (createBusy.value) return
  createError.value = ''
  lastSql.value = ''
  const name = upperName(createForm.name)
  const pwd = String(createForm.password || '')
  if (!name) { createError.value = '请输入用户名'; return }
  if (!/^[A-Z][A-Z0-9_$#]{0,63}$/.test(name)) {
    createError.value = 'Oracle 用户名需以字母开头，仅包含字母、数字、_、$、#，最长 64 位'
    return
  }
  if (pwd.length < 4) { createError.value = '口令至少 4 位'; return }
  if (normalizedUsers.value.some(u => upperName(u.name) === name)) {
    createError.value = '用户已存在：' + name
    return
  }
  const c = curConn.value
  if (!c) { createError.value = '未选择 Oracle 连接'; return }
  createBusy.value = true
  try {
    const cid = currentCid.value || await ensureOpen(c)
    currentCid.value = cid
    const j = await createUser(cid, name, pwd)
    if (!alive) return
    if (!j || j.ok === false) {
      createError.value = apiErr(j, '创建用户失败')
      return
    }
    lastSql.value = maskSqlSecrets(j.sql || ('CREATE USER "' + name + '" IDENTIFIED BY "***"'))
    createForm.name = ''
    createForm.password = ''
    toast('已创建 Oracle 用户：' + name)
    await loadData({ selectName: name })
  } catch (e) {
    if (!alive) return
    createError.value = errText(e)
  } finally {
    if (alive) createBusy.value = false
  }
}

/* ---------- 详情抽屉 ---------- */
function openDetail(u) {
  if (!u) return
  selectedName.value = u.name
  attrErr.value = ''
  attrMsg.value = ''
  attrAction.value = /LOCKED/i.test(u.status) ? 'ACCOUNT UNLOCK' : 'ACCOUNT LOCK'
  drawerOpen.value = true
}
function closeDetail() {
  if (attrBusy.value) return
  drawerOpen.value = false
}

async function applyAttrs() {
  const u = detailUser.value
  if (!u || attrBusy.value) return
  if (isProtectedName(u.name)) {
    attrErr.value = '系统账号不允许修改账户属性：' + u.name
    return
  }
  const c = curConn.value
  if (!c) { attrErr.value = '未选择 Oracle 连接'; return }
  attrBusy.value = true
  attrErr.value = ''
  attrMsg.value = ''
  lastSql.value = ''
  try {
    const cid = currentCid.value || await ensureOpen(c)
    currentCid.value = cid
    const j = await alterUser(cid, u.name, { attributes: attrAction.value })
    if (!alive) return
    if (!j || j.ok === false) {
      attrErr.value = apiErr(j, '修改用户属性失败')
      toast('修改用户属性失败：' + attrErr.value, 'i-x')
      return
    }
    attrMsg.value = '已执行：' + (j.sql || ('ALTER USER "' + u.name + '" ' + attrAction.value))
    lastSql.value = j.sql || ('ALTER USER "' + u.name + '" ' + attrAction.value)
    toast('已更新用户属性：' + u.name)
    await loadData({ selectName: u.name, keepWarn: true })
  } catch (e) {
    if (!alive) return
    attrErr.value = errText(e)
    toast('修改用户属性失败：' + attrErr.value, 'i-x')
  } finally {
    if (alive) attrBusy.value = false
  }
}

/* ---------- 改口令 ---------- */
function openPwd(name) {
  const nm = name || selectedName.value
  if (!nm || isProtectedName(nm)) return
  pwdModal.user = nm
  pwdModal.password = ''
  pwdModal.confirm = ''
  pwdModal.error = ''
  pwdModal.open = true
  nextTick(() => { if (pwdInput.value) pwdInput.value.focus() })
}
function closePwd() {
  if (pwdBusy.value) return
  pwdModal.open = false
}
async function submitPwd() {
  if (pwdBusy.value) return
  const c = curConn.value
  if (!c) { pwdModal.error = '未选择 Oracle 连接'; return }
  const user = pwdModal.user
  const pwd = String(pwdModal.password || '')
  const confirm = String(pwdModal.confirm || '')
  pwdModal.error = ''
  if (!pwd) { pwdModal.error = '新口令不能为空'; return }
  if (pwd.length < 4) { pwdModal.error = '口令至少 4 位'; return }
  if (pwd !== confirm) { pwdModal.error = '两次输入的口令不一致'; return }
  pwdBusy.value = true
  try {
    const cid = currentCid.value || await ensureOpen(c)
    currentCid.value = cid
    const j = await alterUser(cid, user, { password: pwd })
    if (!alive) return
    if (!j || j.ok === false) {
      pwdModal.error = apiErr(j, '修改口令失败')
      return
    }
    lastSql.value = maskSqlSecrets(j.sql || ('ALTER USER "' + user + '" IDENTIFIED BY "***"'))
    pwdModal.open = false
    pwdModal.password = ''
    pwdModal.confirm = ''
    toast('口令已修改：' + user)
    await loadData({ selectName: user, keepWarn: true })
  } catch (e) {
    if (!alive) return
    pwdModal.error = errText(e)
  } finally {
    if (alive) pwdBusy.value = false
  }
}

/* ---------- 删除用户 ---------- */
function openDel(name) {
  const nm = name || selectedName.value
  if (!nm || isProtectedName(nm)) return
  delModal.user = nm
  delModal.error = ''
  delModal.busy = false
  delModal.open = true
}
function closeDel() {
  if (delModal.busy) return
  delModal.open = false
}
async function confirmDel() {
  if (delModal.busy) return
  const c = curConn.value
  if (!c) { delModal.error = '未选择 Oracle 连接'; return }
  const user = delModal.user
  delModal.error = ''
  delModal.busy = true
  try {
    const cid = currentCid.value || await ensureOpen(c)
    currentCid.value = cid
    const j = await alterUser(cid, user, { drop: true })
    if (!alive) return
    if (!j || j.ok === false) {
      delModal.error = apiErr(j, '删除用户失败')
      return
    }
    lastSql.value = j.sql || ('DROP USER "' + user + '" CASCADE')
    delModal.open = false
    delModal.busy = false
    if (selectedName.value === user) {
      selectedName.value = ''
      drawerOpen.value = false
    }
    toast('已删除用户：' + user, 'i-tr')
    await loadData()
  } catch (e) {
    if (!alive) return
    delModal.error = errText(e)
  } finally {
    if (alive) delModal.busy = false
  }
}

/* ---------- 复制 / 快捷键 ---------- */
async function copySql(text) {
  if (!text) return
  const ok = await copyText(text)
  if (ok) toast('已复制 SQL')
  else toast('复制失败', 'i-x')
}

function closeAllOverlays() {
  if (!pwdBusy.value) pwdModal.open = false
  if (!delModal.busy) delModal.open = false
  if (!attrBusy.value) drawerOpen.value = false
}

function onKeydown(e) {
  if (e.key !== 'Escape') return
  if (delModal.open) { e.stopPropagation(); closeDel() }
  else if (pwdModal.open) { e.stopPropagation(); closePwd() }
  else if (drawerOpen.value) { e.stopPropagation(); closeDetail() }
}

onMounted(() => {
  document.addEventListener('keydown', onKeydown, true)
  loadData()
})
onBeforeUnmount(() => {
  alive = false
  loadSeq++
  if (searchTimer) { clearTimeout(searchTimer); searchTimer = null }
  document.removeEventListener('keydown', onKeydown, true)
})
</script>

<template>
  <div class="pane active oracle-du-pane" :data-tab="tab && tab.id" role="tabpanel">
    <div class="pane-body">
      <div v-if="unsupported" class="card">
        <div class="card-h">
          <svg class="ic"><use href="#i-key"/></svg>
          <span class="bk-ttl">数据库用户</span>
          <span class="muted mono">Oracle 用户与账户</span>
        </div>
        <div class="card-b">
          <div class="du-empty">
            <svg class="ic"><use href="#i-key"/></svg>
            <b>当前连接不是 Oracle</b>
            <span>本模块仅实现 Oracle 数据库用户页面，请在顶部切换到 Oracle 连接。</span>
          </div>
        </div>
      </div>

      <template v-else>
        <div class="card">
          <div class="card-h du-head">
            <svg class="ic"><use href="#i-key"/></svg>
            <span class="bk-ttl">数据库用户</span>
            <span class="muted mono du-meta">/api/meta/users · /api/meta/user_details · /api/create/user · /api/user/alter</span>
            <span class="spacer"></span>
            <label class="field du-conn-field">连接
              <select class="inp du-conn-select" :value="selectedConnId" :disabled="loading || createBusy || !!pwdBusy || delModal.busy" @change="onConnChange">
                <option v-for="c in conns" :key="c.id" :value="c.id">{{ c.name }} · Oracle</option>
                <option v-if="curConn && !conns.some(c => c.id === curConn.id)" :value="curConn.id">{{ curConn.name }} · Oracle</option>
              </select>
            </label>
            <button class="btn ghost" type="button" :disabled="loading || createBusy" @click="refresh">
              <svg class="ic"><use href="#i-refresh"/></svg>刷新
            </button>
          </div>

          <div class="card-b du-body">
            <div class="du-toolbar">
              <input class="inp du-search" v-model="searchInput" placeholder="搜索用户名 / 状态 / 创建时间" aria-label="搜索用户">
              <span class="badge g">共 {{ normalizedUsers.length }} 个</span>
              <span v-if="statusCounts.open" class="badge g">OPEN {{ statusCounts.open }}</span>
              <span v-if="statusCounts.locked" class="badge r">LOCKED {{ statusCounts.locked }}</span>
              <span v-if="statusCounts.expired" class="badge y">EXPIRED &amp; LOCKED {{ statusCounts.expired }}</span>
              <span class="spacer"></span>
              <span class="muted mono du-conn-name">{{ connName }}</span>
            </div>

            <div v-if="loading && !normalizedUsers.length" class="du-empty">
              <span class="spin"></span><span>正在加载用户…</span>
            </div>
            <div v-else-if="listError" class="du-error">{{ listError }}</div>
            <template v-else>
              <div v-if="!normalizedUsers.length" class="du-empty">
                <svg class="ic"><use href="#i-key"/></svg>
                <b>暂无数据库用户</b>
                <span>后端 /api/meta/users 返回空列表，可在下方创建 Oracle 用户。</span>
              </div>
              <div v-else-if="!filteredUsers.length" class="du-empty">
                <svg class="ic"><use href="#i-key"/></svg>
                <b>没有匹配的用户</b>
                <span>试试其他用户名、状态或创建时间关键词。</span>
                <button class="btn ghost" type="button" @click="clearSearch">清除搜索</button>
              </div>
              <div v-else class="du-table-wrap">
                <table class="mini du-table">
                  <thead>
                    <tr>
                      <th>用户名</th>
                      <th>状态</th>
                      <th>创建时间</th>
                      <th style="text-align:right">操作</th>
                    </tr>
                  </thead>
                  <tbody>
                    <tr v-for="u in visibleUsers" :key="u.name" :class="{ 'du-row-on': u.name === selectedName && drawerOpen }">
                      <td>
                        <b class="mono">{{ u.name }}</b>
                        <span v-if="isProtectedName(u.name)" class="muted du-prot">系统账号</span>
                      </td>
                      <td><span class="badge" :class="statusClass(u.status)">{{ u.status }}</span></td>
                      <td class="mono dim">{{ u.created || '—' }}</td>
                      <td class="du-actions">
                        <button class="btn ghost" type="button" :disabled="!!pwdBusy || delModal.busy" @click="openDetail(u)">详情</button>
                        <button class="btn ghost" type="button" :disabled="isProtectedName(u.name) || !!pwdBusy || delModal.busy" @click="openPwd(u.name)">改口令</button>
                        <button class="btn ghost" type="button" :disabled="isProtectedName(u.name) || !!pwdBusy || delModal.busy" @click="openDel(u.name)">删除</button>
                      </td>
                    </tr>
                  </tbody>
                </table>
              </div>
              <div v-if="normalizedUsers.length" class="du-list-note">
                <span>
                  共 {{ filteredUsers.length }} 位用户<template v-if="filteredUsers.length !== normalizedUsers.length">（全部 {{ normalizedUsers.length }} 位）</template>
                  <template v-if="filteredUsers.length > renderLimit"> · 已显示前 {{ renderLimit }} 位</template>
                </span>
                <button v-if="filteredUsers.length > renderLimit" class="btn ghost du-more" type="button" @click="renderLimit += 100">
                  显示更多（剩余 {{ filteredUsers.length - renderLimit }}）
                </button>
              </div>
              <div v-if="detailWarn" class="du-warn">{{ detailWarn }}</div>
              <div v-if="lastSql" class="du-ok">已执行：<span class="mono">{{ lastSql }}</span></div>
            </template>

            <div class="du-sec du-create-sec">
              <div class="du-sec-t">新建 Oracle 用户</div>
              <div class="du-form oracle-create-form">
                <label class="field">用户名
                  <input class="inp mono oracle-name-inp" v-model="createForm.name" placeholder="例如 CC_ORACLE_UI_PROBE"
                         :disabled="createBusy" @keydown.enter="doCreate">
                </label>
                <label class="field">口令
                  <input class="inp" type="password" v-model="createForm.password" placeholder="至少 4 位"
                         autocomplete="new-password" :disabled="createBusy" @keydown.enter="doCreate">
                </label>
                <button class="btn run" type="button" :disabled="loading || createBusy" @click="doCreate">
                  <svg class="ic"><use href="#i-plus"/></svg>{{ createBusy ? '创建中…' : '创建用户' }}
                </button>
              </div>
              <div class="du-note">
                Oracle 无 host 概念；提交 <span class="mono">POST /api/create/user {connection_id, name, password}</span>，用户名自动转大写（Oracle 标识符）。
              </div>
              <div v-if="createError" class="du-error">{{ createError }}</div>
            </div>
          </div>
        </div>

        <div class="card oracle-sql-card">
          <div class="card-h">
            <svg class="ic"><use href="#i-copy"/></svg>
            <span class="bk-ttl">将执行的 SQL 预览</span>
            <span class="muted mono">Oracle 方言</span>
            <span class="spacer"></span>
            <button class="btn ghost" type="button" @click="copySql(sqlPreview)">
              <svg class="ic"><use href="#i-copy"/></svg>复制
            </button>
          </div>
          <div class="card-b">
            <pre class="mono oracle-sql-pre">{{ sqlPreview }}</pre>
          </div>
        </div>
      </template>
    </div>

    <!-- 用户详情抽屉 -->
    <div v-if="drawerOpen && detailUser" class="oracle-drawer-mask" @click.self="closeDetail">
      <aside class="oracle-drawer" role="dialog" aria-modal="true" aria-label="用户详情">
        <div class="oracle-drawer-h">
          <svg class="ic"><use href="#i-key"/></svg>
          <span>用户详情 · <span class="mono">{{ detailUser.name }}</span></span>
          <span class="spacer"></span>
          <button class="icon-btn" type="button" title="关闭" :disabled="attrBusy" @click="closeDetail">
            <svg class="ic"><use href="#i-x"/></svg>
          </button>
        </div>
        <div class="oracle-drawer-b">
          <div class="du-sec">
            <div class="du-sec-t">基本信息（/api/meta/users · /api/meta/user_details）</div>
            <dl class="oracle-kv">
              <dt>用户名</dt><dd class="mono">{{ detailUser.name }}</dd>
              <dt>账户状态</dt>
              <dd>
                <span class="badge" :class="statusClass(detailUser.status)">{{ detailUser.status }}</span>
                <span v-if="isProtectedName(detailUser.name)" class="muted du-prot">系统账号</span>
              </dd>
              <dt>创建时间</dt><dd class="mono">{{ detailUser.created || '—' }}</dd>
              <dt>主机</dt><dd class="mono">{{ detailUser.host || '—' }}</dd>
              <dt>账户属性</dt><dd class="mono">{{ detailUser.attributes || '—' }}</dd>
            </dl>
            <div v-if="detailWarn" class="du-warn">{{ detailWarn }}</div>
          </div>

          <div class="du-sec">
            <div class="du-sec-t">账户状态与属性（POST /api/user/alter · attributes）</div>
            <div class="du-form oracle-attr-form">
              <label class="field">ALTER USER 子句
                <select class="inp mono" v-model="attrAction" :disabled="attrBusy || isProtectedName(detailUser.name)">
                  <option value="ACCOUNT UNLOCK">ACCOUNT UNLOCK（解锁）</option>
                  <option value="ACCOUNT LOCK">ACCOUNT LOCK（锁定）</option>
                  <option value="PASSWORD EXPIRE">PASSWORD EXPIRE（口令过期）</option>
                </select>
              </label>
              <button class="btn ghost" type="button" :disabled="attrBusy || isProtectedName(detailUser.name)" @click="applyAttrs">
                <svg class="ic"><use href="#i-check"/></svg>{{ attrBusy ? '执行中…' : '应用属性' }}
              </button>
            </div>
            <div class="du-note">将执行：<span class="mono">{{ oracleAlterUserSql(detailUser.name, attrAction) }}</span></div>
            <div v-if="attrMsg" class="du-ok">{{ attrMsg }}</div>
            <div v-if="attrErr" class="du-error">{{ attrErr }}</div>
          </div>

          <div class="du-sec">
            <div class="du-sec-t">SQL 预览</div>
            <pre class="mono oracle-sql-pre">{{ oracleAlterUserSql(detailUser.name, attrAction) }}
{{ oracleAlterUserSql(detailUser.name, 'password') }}
{{ oracleAlterUserSql(detailUser.name, 'drop') }}</pre>
          </div>
        </div>
        <div class="oracle-drawer-f">
          <button class="btn ghost" type="button" :disabled="isProtectedName(detailUser.name) || !!pwdBusy" @click="openPwd(detailUser.name)">改口令</button>
          <button class="btn ghost" type="button" :disabled="isProtectedName(detailUser.name) || !!pwdBusy || delModal.busy" @click="openDel(detailUser.name)">删除用户</button>
          <span class="spacer"></span>
          <button class="btn ghost" type="button" :disabled="attrBusy" @click="closeDetail">关闭</button>
        </div>
      </aside>
    </div>

    <!-- 改口令弹窗 -->
    <div v-if="pwdModal.open" class="modal-backdrop" style="z-index:90" @click.self="closePwd">
      <div class="modal" style="width:420px" role="dialog" aria-modal="true" aria-label="修改口令">
        <div class="modal-h">
          <svg class="ic"><use href="#i-key"/></svg>修改口令
          <span class="spacer"></span>
          <button class="icon-btn" type="button" title="关闭" :disabled="pwdBusy" @click="closePwd">
            <svg class="ic"><use href="#i-x"/></svg>
          </button>
        </div>
        <div class="modal-b">
          <div class="mono" style="font-weight:600">{{ pwdModal.user }}</div>
          <label class="field">新口令
            <input ref="pwdInput" class="inp" type="password" v-model="pwdModal.password" placeholder="至少 4 位"
                   autocomplete="new-password" :disabled="pwdBusy" @keydown.enter="submitPwd">
          </label>
          <label class="field">确认新口令
            <input class="inp" type="password" v-model="pwdModal.confirm" placeholder="再次输入新口令"
                   autocomplete="new-password" :disabled="pwdBusy" @keydown.enter="submitPwd">
          </label>
          <div class="muted" style="font-size:11.5px">调用真实后端 POST /api/user/alter（password → ALTER USER ... IDENTIFIED BY "..."）。</div>
          <div v-if="pwdModal.error" class="du-error">{{ pwdModal.error }}</div>
        </div>
        <div class="modal-f">
          <button class="btn ghost" type="button" :disabled="pwdBusy" @click="closePwd">取消</button>
          <span class="spacer"></span>
          <button class="btn run" type="button" :disabled="pwdBusy" @click="submitPwd">
            <svg class="ic"><use href="#i-check"/></svg>{{ pwdBusy ? '执行中…' : '确认修改' }}
          </button>
        </div>
      </div>
    </div>

    <!-- 删除确认弹窗 -->
    <div v-if="delModal.open" class="modal-backdrop" style="z-index:95" @click.self="closeDel">
      <div class="modal" style="width:440px" role="alertdialog" aria-modal="true" aria-label="删除用户确认">
        <div class="modal-h">
          <svg class="ic" style="color:var(--danger)"><use href="#i-tr"/></svg>删除用户？
          <span class="spacer"></span>
          <button class="icon-btn" type="button" title="关闭" :disabled="delModal.busy" @click="closeDel">
            <svg class="ic"><use href="#i-x"/></svg>
          </button>
        </div>
        <div class="modal-b">
          <div class="mono" style="font-weight:600">{{ delModal.user }}</div>
          <div class="muted" style="font-size:12px;line-height:1.5">
            将执行 <span class="mono">DROP USER "{{ delModal.user }}" CASCADE</span>（POST /api/user/alter · drop:true），此操作不可撤销。
          </div>
          <div v-if="delModal.error" class="du-error">{{ delModal.error }}</div>
        </div>
        <div class="modal-f">
          <button class="btn ghost" type="button" :disabled="delModal.busy" @click="closeDel">取消</button>
          <span class="spacer"></span>
          <button class="btn danger" type="button" :disabled="delModal.busy" @click="confirmDel">
            <svg class="ic"><use href="#i-tr"/></svg>{{ delModal.busy ? '删除中…' : '确认删除' }}
          </button>
        </div>
      </div>
    </div>
  </div>
</template>

<style scoped>
.oracle-du-pane { min-width: 0; max-width: 100%; }
.oracle-du-pane .card { min-width: 0; max-width: 100%; }
.du-head { flex-wrap: wrap; row-gap: 6px; }
.du-meta { overflow: hidden; text-overflow: ellipsis; white-space: nowrap; max-width: 100%; }
.du-conn-field { flex-direction: row; align-items: center; gap: 6px; margin: 0; white-space: nowrap; }
.du-conn-select { width: 200px; height: 28px; min-width: 0; }
.du-body { min-width: 0; }
.du-toolbar { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; margin-bottom: 8px; }
.du-search { width: 240px; max-width: 100%; height: 28px; font-size: 11.5px; }
.du-conn-name { font-size: 11px; }
.du-table-wrap { overflow-x: auto; max-width: 100%; -webkit-overflow-scrolling: touch; }
.du-table { min-width: 620px; width: 100%; }
.du-table th, .du-table td { white-space: nowrap; padding-left: 6px; padding-right: 6px; }
.du-table tr.du-row-on { background: var(--accent-soft); }
.du-actions { text-align: right; white-space: nowrap; }
.du-actions .btn { padding: 0 7px; height: 24px; font-size: 11px; margin-left: 4px; }
.du-actions .btn:disabled { opacity: .4; cursor: not-allowed; }
.du-prot { font-size: 10.5px; margin-left: 6px; }
.du-list-note { display: flex; align-items: center; justify-content: space-between; gap: 8px; flex-wrap: wrap; font-size: 11.5px; color: var(--fg-dim); margin-top: 8px; }
.du-more { height: 24px; font-size: 11.5px; padding: 0 8px; }
.du-create-sec { border-top: 1px solid var(--border-soft); margin-top: 14px; padding-top: 12px; }
.oracle-create-form { grid-template-columns: minmax(180px, 1.4fr) minmax(150px, 1fr) auto; align-items: end; }
.oracle-create-form .btn { height: 30px; justify-content: center; padding: 0 14px; }
.oracle-name-inp { text-transform: uppercase; }
.oracle-sql-card { margin-top: 12px; }
.oracle-sql-pre { margin: 0; white-space: pre-wrap; word-break: break-word; font-size: 11.5px; line-height: 1.55; background: var(--bg); border: 1px solid var(--border-soft); border-radius: 8px; padding: 8px; max-height: 320px; overflow: auto; }
.du-empty { display: flex; flex-direction: column; align-items: center; justify-content: center; gap: 6px; padding: 26px 12px; color: var(--fg-muted); text-align: center; font-size: 12px; }
.du-empty .ic { width: 26px; height: 26px; color: var(--fg-dim); }
.du-empty b { color: var(--fg); font-size: 12.5px; }
.du-note { font-size: 11.5px; color: var(--fg-dim); line-height: 1.45; margin-top: 8px; margin-bottom: 0; }
.du-error { margin-top: 8px; padding: 7px 9px; border-radius: var(--r-sm); background: color-mix(in srgb, var(--danger) 12%, transparent); border: 1px solid color-mix(in srgb, var(--danger) 35%, transparent); color: var(--danger); font-size: 12px; white-space: pre-wrap; word-break: break-word; }
.du-ok { margin-top: 8px; padding: 7px 9px; border-radius: var(--r-sm); background: var(--accent-soft); border: 1px solid color-mix(in srgb, var(--accent) 35%, transparent); color: var(--accent); font-size: 12px; white-space: pre-wrap; word-break: break-word; line-height: 1.5; }
.du-warn { margin-top: 8px; padding: 7px 9px; border-radius: var(--r-sm); background: color-mix(in srgb, var(--warn) 12%, transparent); border: 1px solid color-mix(in srgb, var(--warn) 35%, transparent); color: var(--warn); font-size: 12px; white-space: pre-wrap; word-break: break-word; }
.du-sec-t { font: 600 11px var(--font-mono); letter-spacing: .02em; color: var(--fg-dim); margin-bottom: 7px; }
.du-sec { margin-top: 14px; padding-top: 12px; border-top: 1px solid var(--border-soft); }
.du-sec:first-child { margin-top: 0; padding-top: 0; border-top: 0; }

/* 详情抽屉 */
.oracle-drawer-mask { position: fixed; inset: 0; background: rgba(3, 6, 16, .55); backdrop-filter: blur(2px); z-index: 80; display: flex; justify-content: flex-end; }
.oracle-drawer { width: min(460px, 100vw); height: 100%; max-width: 100%; background: var(--card); border-left: 1px solid var(--border); box-shadow: var(--shadow); display: flex; flex-direction: column; min-width: 0; }
.oracle-drawer-h { display: flex; align-items: center; gap: 8px; padding: 12px 14px; border-bottom: 1px solid var(--border-soft); font-weight: 600; font-size: 13px; min-width: 0; }
.oracle-drawer-h > span:first-of-type { overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
.oracle-drawer-b { flex: 1; overflow: auto; padding: 14px; display: flex; flex-direction: column; gap: 12px; min-width: 0; }
.oracle-drawer-f { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; padding: 10px 14px; border-top: 1px solid var(--border-soft); }
.oracle-kv { display: grid; grid-template-columns: 92px minmax(0, 1fr); gap: 7px 10px; margin: 0; font-size: 12px; }
.oracle-kv dt { color: var(--fg-dim); }
.oracle-kv dd { margin: 0; min-width: 0; word-break: break-word; }
.oracle-attr-form { grid-template-columns: minmax(0, 1fr) auto; align-items: end; }

.btn.danger { background: var(--danger); color: #fff; border-color: transparent; font-weight: 600; }
.btn.danger:hover { filter: brightness(1.06); }
.btn.danger:disabled { opacity: .45; cursor: not-allowed; }
.btn:disabled { opacity: .5; cursor: not-allowed; }

@media (max-width: 640px) {
  .du-head { align-items: flex-start; }
  .du-conn-field { width: 100%; }
  .du-conn-select { flex: 1; width: auto; min-width: 0; }
  .du-search { width: 100%; flex: 1 1 100%; }
  .oracle-create-form { grid-template-columns: 1fr; }
  .oracle-create-form .btn { width: 100%; }
  .oracle-attr-form { grid-template-columns: 1fr; }
  .du-actions .btn { height: 28px; }
  .du-table { min-width: 600px; }
  .oracle-drawer { width: 100vw; border-left: 0; }
}
</style>
