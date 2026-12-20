<script setup>
import { computed, reactive, ref, watch, onBeforeUnmount } from 'vue'
import { enc } from '../../../api'
import { S, ensureOpen, toast } from '../../../store'
import { errText, apiErr, reqJson } from './mysqlObjects'
import {
  GLOBAL_PRIVS, SCHEMA_PRIVS, AUTH_PLUGINS, REQUIRE_OPTIONS, PASSWORD_EXPIRE_OPTIONS, DEFAULT_ACCOUNT,
  normalizeUser, userKey, formatUserHost, parseDetailAttributes, buildPrivilegeMap, collectSchemaObjects,
  dbLabelOfObject, summarizeGrants, buildPrivDraft, diffPrivDraft, hasSchemaPriv,
  buildAccountAttributes, buildSqlPreview, quoteSqlLiteral, revokeObjectSql, buildGrantSql
} from './mysqlUsers'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

let alive = true
let loadSeq = 0
let searchTimer = null

/* ---------- connection ---------- */
const isMySqlConn = c => !!c && (c.db === 'mysql' || c.db === 'mariadb')
const conns = computed(() => {
  const list = (S.connections || []).filter(isMySqlConn)
  if (isMySqlConn(props.conn) && !list.some(c => c.id === props.conn.id)) return [props.conn, ...list]
  return list
})
function findConn(id) {
  if (!id) return null
  return conns.value.find(c => c.id === id) ||
    (props.conn && props.conn.id === id ? props.conn : null) ||
    (S.connections || []).find(c => c.id === id) || null
}
const selectedConnId = ref((props.conn && props.conn.id) || S.curConnId || (conns.value[0] && conns.value[0].id) || '')
const curConn = computed(() => findConn(selectedConnId.value) || (isMySqlConn(props.conn) ? props.conn : null) || conns.value[0] || null)

/* ---------- state ---------- */
const users = ref([])
const privilegesRaw = ref([])
const detailsRaw = ref([])
const selectedKey = ref('')
const loading = ref(false)
const busyAction = ref('')
const listError = ref('')
const privError = ref('')
const detailsError = ref('')
const createError = ref('')
const actionError = ref('')
const lastSql = ref([])

const searchInput = ref('')
const searchQ = ref('')
const renderLimit = ref(50)

const createForm = reactive({ name: '', host: '%', password: '', plugin: 'caching_sha2_password' })
const draft = reactive({ global: {}, schemas: {} })
const account = reactive({ ...DEFAULT_ACCOUNT })
const accountDirty = ref(false)

const pwdModal = reactive({ open: false, password: '', confirm: '', error: '' })
const delModal = reactive({ open: false, key: '', user: '', host: '', error: '' })

/* ---------- derived ---------- */
const normalizedUsers = computed(() => users.value.map(normalizeUser))
const privMapAll = computed(() => buildPrivilegeMap(privilegesRaw.value))
const detailsMap = computed(() => {
  const out = {}
  for (const d of detailsRaw.value) {
    if (!d) continue
    const name = d.name != null ? d.name : (d.user != null ? d.user : '')
    const host = d.host != null ? d.host : ''
    const parsed = parseDetailAttributes(d.attributes)
    out[userKey(String(name), String(host))] = {
      attributes: String(d.attributes || ''),
      plugin: parsed.plugin,
      locked: parsed.locked,
      created: String(d.created || '')
    }
  }
  return out
})
const selectedUser = computed(() => normalizedUsers.value.find(u => u.key === selectedKey.value) || null)
const selectedDisplay = computed(() => selectedUser.value ? formatUserHost(selectedUser.value.user, selectedUser.value.host) : '')
const selectedPrivMap = computed(() => (selectedKey.value && privMapAll.value[selectedKey.value]) || null)
const selectedMeta = computed(() => detailsMap.value[selectedKey.value] || null)
const selectedLocked = computed(() => {
  const u = selectedUser.value
  if (!u) return false
  return !!(u.locked || (selectedMeta.value && selectedMeta.value.locked))
})
const selectedPlugin = computed(() => {
  const u = selectedUser.value
  return (u && u.plugin) || (selectedMeta.value && selectedMeta.value.plugin) || ''
})
const selectedDetailAttr = computed(() => {
  const m = selectedMeta.value
  if (m && m.attributes) return m.attributes
  const u = selectedUser.value
  if (!u) return ''
  const parts = []
  if (u.plugin) parts.push('plugin=' + u.plugin)
  if (selectedLocked.value) parts.push('LOCKED')
  return parts.join(' ')
})
const curSchema = computed(() => {
  const c = curConn.value
  if (!c) return ''
  const tc = (S.treeCurDb && S.treeCurDb.connId === c.id) ? (S.treeCurDb.name || '') : ''
  return tc || c.dbname || ''
})
const schemaObjects = computed(() => collectSchemaObjects(selectedPrivMap.value, curSchema.value))

const userSummaries = computed(() => {
  const map = privMapAll.value
  const out = {}
  for (const u of normalizedUsers.value) out[u.key] = summarizeGrants(map[u.key] || null)
  return out
})
function summaryFor(key) {
  if (privError.value) return '权限读取失败'
  return userSummaries.value[key] || '无显式授权'
}

const filteredUsers = computed(() => {
  const q = searchQ.value
  const all = normalizedUsers.value
  if (!q) return all
  return all.filter(u => {
    const hay = [
      u.user, u.host, formatUserHost(u.user, u.host), u.plugin,
      u.locked ? '锁定 禁用' : '可登录', summaryFor(u.key)
    ].join(' ').toLowerCase()
    return hay.includes(q)
  })
})
const visibleUsers = computed(() => filteredUsers.value.slice(0, renderLimit.value))

const currentOps = computed(() => diffPrivDraft(selectedPrivMap.value, draft))
const accountSql = computed(() => buildAccountAttributes(account))
const sqlPreview = computed(() => buildSqlPreview({
  createForm,
  selectedUser: selectedUser.value ? selectedUser.value.user : '',
  selectedHost: selectedUser.value ? selectedUser.value.host : '',
  ops: currentOps.value,
  accountDirty: accountDirty.value,
  accountSql: accountSql.value,
  lastSql: lastSql.value
}))

/* ---------- draft / account ---------- */
function resetAccount() {
  Object.assign(account, DEFAULT_ACCOUNT)
  accountDirty.value = false
}

function syncDraft() {
  const next = buildPrivDraft(selectedPrivMap.value, schemaObjects.value)
  draft.global = next.global
  draft.schemas = next.schemas
}

function setSchemaPriv(obj, p, val) {
  if (!draft.schemas[obj]) {
    const map = {}
    for (const pr of SCHEMA_PRIVS) map[pr] = hasSchemaPriv(selectedPrivMap.value, obj, pr)
    draft.schemas[obj] = map
  }
  draft.schemas[obj][p] = val
}

function pickDefaultUser(norm, c) {
  const target = String((c && c.user) || '').trim()
  if (target) {
    const matches = norm.filter(u => u.user === target)
    if (matches.length) return (matches.find(u => u.host === '%') || matches[0]).key
  }
  return norm.length ? norm[0].key : ''
}

function selectUser(key) {
  if (loading.value || busyAction.value) return
  if (selectedKey.value === key) return
  selectedKey.value = key
  lastSql.value = []
}

/* ---------- load ---------- */
async function loadData(opts = {}) {
  const c = curConn.value
  if (!c) {
    users.value = []
    privilegesRaw.value = []
    detailsRaw.value = []
    selectedKey.value = ''
    listError.value = '未选择 MySQL / MariaDB 连接'
    syncDraft()
    return
  }
  const seq = ++loadSeq
  loading.value = true
  listError.value = ''
  privError.value = ''
  detailsError.value = ''
  try {
    const cid = await ensureOpen(c)
    if (!alive || seq !== loadSeq) return
    const schema = curSchema.value
    const [uR, pR, dR] = await Promise.all([
      reqJson('/api/meta/users?' + enc({ connection_id: cid })),
      reqJson('/api/meta/privileges?' + enc({ connection_id: cid, schema })),
      reqJson('/api/meta/user_details?' + enc({ connection_id: cid }))
    ])
    if (!alive || seq !== loadSeq) return
    if (!uR || uR.ok === false) {
      const err = apiErr(uR, '读取用户列表失败')
      users.value = []
      privilegesRaw.value = []
      detailsRaw.value = []
      privError.value = ''
      detailsError.value = ''
      selectedKey.value = ''
      listError.value = err
      syncDraft()
      return
    }
    users.value = Array.isArray(uR.users) ? uR.users : []
    if (pR && pR.ok) {
      privilegesRaw.value = Array.isArray(pR.privileges) ? pR.privileges : []
    } else {
      privilegesRaw.value = []
      privError.value = apiErr(pR, '读取权限失败')
    }
    if (dR && dR.ok) {
      detailsRaw.value = Array.isArray(dR.users) ? dR.users : []
    } else {
      detailsRaw.value = []
      detailsError.value = apiErr(dR, '读取用户详情失败')
    }
    const norm = normalizedUsers.value
    if (opts.selectKey && norm.some(u => u.key === opts.selectKey)) {
      selectedKey.value = opts.selectKey
    } else if (!selectedKey.value || !norm.some(u => u.key === selectedKey.value)) {
      selectedKey.value = pickDefaultUser(norm, c)
    }
    syncDraft()
  } catch (e) {
    if (!alive || seq !== loadSeq) return
    users.value = []
    privilegesRaw.value = []
    detailsRaw.value = []
    privError.value = ''
    detailsError.value = ''
    selectedKey.value = ''
    listError.value = errText(e)
    syncDraft()
  } finally {
    if (alive && seq === loadSeq) loading.value = false
  }
}

function refresh() {
  if (loading.value || busyAction.value) return
  createError.value = ''
  actionError.value = ''
  loadData()
}

watch(selectedKey, (key, old) => {
  if (key === old) return
  resetAccount()
  actionError.value = ''
  syncDraft()
})
watch(privilegesRaw, () => { syncDraft() })
watch(selectedConnId, (id, old) => {
  if (!id || id === old) return
  createError.value = ''
  actionError.value = ''
  lastSql.value = []
  selectedKey.value = ''
  loadData({ resetSelection: true })
})
watch(() => props.conn && props.conn.id, id => {
  if (id && id !== selectedConnId.value) selectedConnId.value = id
})
watch(curSchema, (nm, old) => {
  if (!nm || nm === old) return
  if (alive && !loading.value) loadData({ keepSelection: true })
})
watch(searchInput, v => {
  if (searchTimer) clearTimeout(searchTimer)
  searchTimer = setTimeout(() => {
    searchQ.value = String(v || '').trim().toLowerCase()
    searchTimer = null
  }, 180)
})
watch(searchQ, () => { renderLimit.value = 50 })

function onConnChange(e) {
  const id = e && e.target ? e.target.value : ''
  if (!id || id === selectedConnId.value) return
  selectedConnId.value = id
}

function clearSearch() {
  searchInput.value = ''
  if (searchTimer) { clearTimeout(searchTimer); searchTimer = null }
  searchQ.value = ''
}

/* ---------- actions ---------- */
async function createUser() {
  if (busyAction.value) return
  createError.value = ''
  const name = createForm.name.trim()
  const host = createForm.host.trim() || '%'
  if (!name) { createError.value = '用户名不能为空'; return }
  const c = curConn.value
  if (!c) { createError.value = '未选择 MySQL / MariaDB 连接'; return }
  busyAction.value = 'create'
  const executed = []
  try {
    const cid = await ensureOpen(c)
    const j = await reqJson('/api/create/user', {
      method: 'POST',
      body: {
        connection_id: cid,
        name,
        host,
        password: createForm.password,
        plugin: createForm.plugin
      }
    })
    if (j && j.sql) executed.push(j.sql)
    if (!j || j.ok === false) {
      createError.value = apiErr(j, '创建用户失败')
      if (!alive) return
      return
    }
    let pluginErr = ''
    const plugin = AUTH_PLUGINS.includes(createForm.plugin) ? createForm.plugin : ''
    if (plugin) {
      const attrs = 'IDENTIFIED WITH ' + plugin + ' BY ' + quoteSqlLiteral(createForm.password)
      const a = await reqJson('/api/user/alter', {
        method: 'POST',
        body: { connection_id: cid, user: name, host, attributes: attrs }
      })
      if (a && a.sql) executed.push(a.sql)
      if (!a || a.ok === false) pluginErr = apiErr(a, '设置认证插件失败')
    }
    createForm.name = ''
    createForm.password = ''
    const newKey = userKey(name, host)
    if (!alive) return
    await loadData({ selectKey: newKey })
    if (!alive) return
    lastSql.value = executed
    if (pluginErr) {
      createError.value = pluginErr
      toast('用户已创建，但认证插件设置失败', 'i-x')
    } else {
      createError.value = ''
      toast('用户已创建：' + formatUserHost(name, host))
    }
  } catch (e) {
    if (!alive) return
    createError.value = errText(e)
  } finally {
    if (alive) busyAction.value = ''
  }
}

async function applyChanges() {
  if (!selectedUser.value || busyAction.value || loading.value) return
  actionError.value = ''
  if (privError.value) { actionError.value = privError.value; return }
  const c = curConn.value
  if (!c) { actionError.value = '未选择 MySQL / MariaDB 连接'; return }
  const mq = String(account.maxQueries == null ? '' : account.maxQueries).trim() || '0'
  const mc = String(account.maxConn == null ? '' : account.maxConn).trim() || '0'
  if (!/^\d+$/.test(mq)) { actionError.value = 'max_queries/hour 必须是非负整数'; return }
  if (!/^\d+$/.test(mc)) { actionError.value = 'max_user_connections 必须是非负整数'; return }
  const ops = currentOps.value
  const doAccount = accountDirty.value
  if (!ops.length && !doAccount) { toast('没有待应用的变更'); return }
  busyAction.value = 'apply'
  const su = selectedUser.value
  const executed = []
  const errors = []
  let okCount = 0
  let total = ops.length + (doAccount ? 1 : 0)
  try {
    const cid = await ensureOpen(c)
    for (const op of ops) {
      const customHost = !!(su.host && su.host !== '%')
      let j
      if (customHost) {
        const sql = buildGrantSql(su.user, su.host, op.privileges, op.object, !!op.revoke, !!op.with_grant_option)
        j = await reqJson('/api/query', { method: 'POST', body: { connection_id: cid, sql } })
        executed.push(sql)
      } else {
        const body = {
          connection_id: cid,
          grantee: su.user,
          privileges: op.privileges,
          object: op.revoke ? revokeObjectSql(op.object) : op.object,
          revoke: !!op.revoke,
          with_grant_option: !!op.with_grant_option
        }
        j = await reqJson('/api/meta/grant', { method: 'POST', body })
        if (j && j.sql) executed.push(j.sql)
      }
      if (!j || j.ok === false) errors.push(apiErr(j, '授权操作失败'))
      else okCount++
    }
    if (doAccount) {
      const j = await reqJson('/api/user/alter', {
        method: 'POST',
        body: { connection_id: cid, user: su.user, host: su.host, attributes: accountSql.value }
      })
      if (j && j.sql) executed.push(j.sql)
      if (!j || j.ok === false) {
        errors.push(apiErr(j, '修改账号属性失败'))
      } else {
        okCount++
        accountDirty.value = false
      }
    }
    if (!alive) return
    if (executed.length) lastSql.value = executed
    if (errors.length) {
      actionError.value = errors.join('\n')
      toast(okCount > 0 ? '部分操作已完成，部分失败' : '操作失败，请查看错误信息', 'i-x')
    } else {
      actionError.value = ''
      toast('权限 / 账号属性已更新')
    }
    if (total > 0 && okCount > 0) await loadData()
  } catch (e) {
    if (!alive) return
    actionError.value = errText(e)
  } finally {
    if (alive) busyAction.value = ''
  }
}

function openPwd() {
  if (!selectedUser.value || busyAction.value) return
  pwdModal.password = ''
  pwdModal.confirm = ''
  pwdModal.error = ''
  pwdModal.open = true
}
function closePwd() {
  if (busyAction.value === 'pwd') return
  pwdModal.open = false
}
async function submitPwd() {
  if (busyAction.value) return
  const su = selectedUser.value
  if (!su) return
  pwdModal.error = ''
  if (!pwdModal.password) { pwdModal.error = '新口令不能为空'; return }
  if (pwdModal.password !== pwdModal.confirm) { pwdModal.error = '两次输入的口令不一致'; return }
  const c = curConn.value
  if (!c) { pwdModal.error = '未选择 MySQL / MariaDB 连接'; return }
  busyAction.value = 'pwd'
  try {
    const cid = await ensureOpen(c)
    const j = await reqJson('/api/user/alter', {
      method: 'POST',
      body: { connection_id: cid, user: su.user, host: su.host, password: pwdModal.password }
    })
    if (!alive) return
    if (j && j.sql) lastSql.value = [j.sql]
    if (!j || j.ok === false) {
      pwdModal.error = apiErr(j, '修改口令失败')
      return
    }
    pwdModal.open = false
    pwdModal.password = ''
    pwdModal.confirm = ''
    toast('口令已修改：' + formatUserHost(su.user, su.host))
    await loadData()
  } catch (e) {
    if (!alive) return
    pwdModal.error = errText(e)
  } finally {
    if (alive) busyAction.value = ''
  }
}

async function toggleLock() {
  const su = selectedUser.value
  if (!su || busyAction.value || loading.value) return
  actionError.value = ''
  const c = curConn.value
  if (!c) { actionError.value = '未选择 MySQL / MariaDB 连接'; return }
  const wasLocked = selectedLocked.value
  const attributes = wasLocked ? 'ACCOUNT UNLOCK' : 'ACCOUNT LOCK'
  busyAction.value = 'lock'
  try {
    const cid = await ensureOpen(c)
    const j = await reqJson('/api/user/alter', {
      method: 'POST',
      body: { connection_id: cid, user: su.user, host: su.host, attributes }
    })
    if (!alive) return
    if (j && j.sql) lastSql.value = [j.sql]
    if (!j || j.ok === false) {
      actionError.value = apiErr(j, '修改账号锁定状态失败')
      toast('操作失败，请查看错误信息', 'i-x')
      return
    }
    toast(wasLocked ? '用户已解锁：' + formatUserHost(su.user, su.host) : '用户已锁定：' + formatUserHost(su.user, su.host))
    await loadData()
  } catch (e) {
    if (!alive) return
    actionError.value = errText(e)
  } finally {
    if (alive) busyAction.value = ''
  }
}

function openDel() {
  const su = selectedUser.value
  if (!su || busyAction.value) return
  delModal.key = su.key
  delModal.user = su.user
  delModal.host = su.host
  delModal.error = ''
  delModal.open = true
}
function closeDel() {
  if (busyAction.value === 'delete') return
  delModal.open = false
}
async function confirmDel() {
  if (busyAction.value) return
  const c = curConn.value
  if (!c) { delModal.error = '未选择 MySQL / MariaDB 连接'; return }
  delModal.error = ''
  busyAction.value = 'delete'
  try {
    const cid = await ensureOpen(c)
    const j = await reqJson('/api/user/alter', {
      method: 'POST',
      body: { connection_id: cid, user: delModal.user, host: delModal.host, drop: true }
    })
    if (!alive) return
    if (!j || j.ok === false) {
      delModal.error = apiErr(j, '删除用户失败')
      return
    }
    const display = formatUserHost(delModal.user, delModal.host)
    if (j.sql) lastSql.value = [j.sql]
    delModal.open = false
    if (selectedKey.value === delModal.key) selectedKey.value = ''
    toast('用户已删除：' + display)
    await loadData()
  } catch (e) {
    if (!alive) return
    delModal.error = errText(e)
  } finally {
    if (alive) busyAction.value = ''
  }
}

async function copyPreview() {
  const text = sqlPreview.value
  const done = () => toast('已复制到剪贴板')
  try {
    if (navigator.clipboard && navigator.clipboard.writeText) {
      await navigator.clipboard.writeText(text)
      done()
      return
    }
  } catch (e) {}
  try {
    const ta = document.createElement('textarea')
    ta.value = text
    ta.style.position = 'fixed'
    ta.style.left = '-9999px'
    document.body.appendChild(ta)
    ta.select()
    const ok = document.execCommand('copy')
    ta.remove()
    if (ok) done()
    else toast('复制失败', 'i-x')
  } catch (e) { toast('复制失败', 'i-x') }
}

onBeforeUnmount(() => {
  alive = false
  if (searchTimer) { clearTimeout(searchTimer); searchTimer = null }
})

loadData({ resetSelection: true })
</script>

<template>
  <div class="pane active" :data-tab="tab && tab.id">
    <div class="pane-body">
    <div class="card" style="margin-bottom:12px">
      <div class="card-h du-head">
        <svg class="ic"><use href="#i-key"/></svg>数据库用户与权限
        <span class="muted mono">/api/meta/users · privileges · grant · /api/user/alter</span>
        <span class="spacer"></span>
        <label class="field du-conn-field" style="flex-direction:row;align-items:center;gap:6px;margin:0">连接
          <select class="inp du-conn-select" :value="selectedConnId" :disabled="loading || !!busyAction" @change="onConnChange">
            <option v-for="x in conns" :key="x.id" :value="x.id">{{ x.name }} · {{ x.db }}</option>
            <option v-if="curConn && !conns.some(x => x.id === curConn.id)" :value="curConn.id">{{ curConn.name }} · {{ curConn.db }}</option>
          </select>
        </label>
      </div>
    </div>

    <div class="du-grid">
      <div class="card">
        <div class="card-h du-left-head">
          <svg class="ic"><use href="#i-key"/></svg>MySQL 用户与主机
          <span class="muted mono">/api/meta/users</span>
          <span class="spacer"></span>
          <input class="inp du-search" v-model="searchInput" placeholder="搜索用户 / 主机" aria-label="搜索用户">
          <button class="btn ghost" :disabled="loading || !!busyAction" @click="refresh">
            <svg class="ic"><use href="#i-refresh"/></svg>刷新
          </button>
        </div>
        <div class="card-b">
          <div v-if="loading && !normalizedUsers.length" class="empty du-empty">
            <span class="spin"></span><span>正在加载用户…</span>
          </div>
          <div v-else-if="listError" class="du-err">{{ listError }}</div>
          <template v-else>
            <div v-if="normalizedUsers.length && !filteredUsers.length" class="empty du-empty">
              <svg class="ic"><use href="#i-key"/></svg>
              <b>没有匹配的用户</b>
              <span>试试其他用户名、主机或权限关键词。</span>
              <button class="btn ghost" @click="clearSearch">清除搜索</button>
            </div>
            <div v-else-if="!normalizedUsers.length" class="empty du-empty">
              <svg class="ic"><use href="#i-key"/></svg>
              <b>暂无数据库用户</b>
              <span>可在下方表单中创建新的数据库用户。</span>
            </div>
            <table v-else class="mini">
              <thead>
                <tr><th>用户@主机 / 授权摘要</th><th>状态</th><th></th></tr>
              </thead>
              <tbody>
                <tr v-for="u in visibleUsers" :key="u.key" :style="u.key === selectedKey ? { background: 'var(--accent-soft)' } : null">
                  <td>
                    <div class="mono">{{ formatUserHost(u.user, u.host) }}</div>
                    <div class="du-cell-sub du-wrap">{{ summaryFor(u.key) }}</div>
                  </td>
                  <td>
                    <span v-if="u.locked" class="badge n">禁用</span>
                    <span v-else class="badge g">可登录</span>
                    <template v-if="u.locked"> <span class="badge r">锁定</span></template>
                  </td>
                  <td>
                    <button class="btn ghost du-sel" :disabled="loading || !!busyAction" @click="selectUser(u.key)">详情</button>
                  </td>
                </tr>
              </tbody>
            </table>
            <div v-if="normalizedUsers.length" class="du-tbl-note du-list-note">
              <span>
                共 {{ filteredUsers.length }} 位用户<template v-if="filteredUsers.length !== normalizedUsers.length">（全部 {{ normalizedUsers.length }} 位）</template>
                <template v-if="filteredUsers.length > renderLimit"> · 已显示前 {{ renderLimit }} 位</template>
              </span>
              <button v-if="filteredUsers.length > renderLimit" class="btn ghost du-more" @click="renderLimit += 50">
                显示更多（剩余 {{ filteredUsers.length - renderLimit }}）
              </button>
            </div>
          </template>

          <div class="du-sec">
            <div class="du-sec-t">新建</div>
            <div class="du-form">
              <label class="field">用户名
                <input class="inp" v-model="createForm.name" placeholder="app_user" :disabled="!!busyAction" @keydown.enter="createUser">
              </label>
              <label class="field">主机
                <input class="inp" v-model="createForm.host" placeholder="%" :disabled="!!busyAction" @keydown.enter="createUser">
              </label>
              <label class="field">口令
                <input class="inp" type="password" v-model="createForm.password" placeholder="••••••" :disabled="!!busyAction" @keydown.enter="createUser">
              </label>
              <label class="field">认证插件
                <select class="inp" v-model="createForm.plugin" :disabled="!!busyAction">
                  <option v-for="p in AUTH_PLUGINS" :key="p" :value="p">{{ p }}</option>
                </select>
              </label>
              <button class="btn run" :disabled="loading || !!busyAction" @click="createUser">
                <svg class="ic"><use href="#i-plus"/></svg>{{ busyAction === 'create' ? '创建中…' : '创建用户' }}
              </button>
            </div>
            <div v-if="createError" class="du-err">{{ createError }}</div>
          </div>
        </div>
      </div>

      <div class="card">
        <div class="card-h du-right-head">
          <svg class="ic"><use href="#i-edit"/></svg>
          <span>用户详情 · <span class="mono">{{ selectedDisplay || '—' }}</span></span>
          <span class="muted mono">/api/meta/user_details · privileges</span>
        </div>
        <div class="card-b">
          <template v-if="!selectedUser">
            <div class="empty du-empty du-detail-empty">
              <svg class="ic"><use href="#i-key"/></svg>
              <b>请选择用户查看详情</b>
              <span>在左侧点击「详情」后，可查看并调整该用户的全局 / 库级权限与账号限制。</span>
            </div>
          </template>
          <template v-else>
            <div v-if="privError" class="du-err">{{ privError }}</div>

            <div class="du-sec">
              <div class="du-sec-t">全局权限（mysql.user）</div>
              <div class="du-checks">
                <label v-for="p in GLOBAL_PRIVS" :key="p" :title="p">
                  <input type="checkbox" v-model="draft.global[p]" :disabled="loading || !!busyAction || !!privError">
                  <span>{{ p }}</span>
                </label>
              </div>
            </div>

            <div class="du-sec">
              <div class="du-sec-t">库级权限</div>
              <template v-for="obj in schemaObjects" :key="obj">
                <div class="du-sub mono">{{ dbLabelOfObject(obj) }}</div>
                <div class="du-checks">
                  <label v-for="p in SCHEMA_PRIVS" :key="p" :title="p">
                    <input
                      type="checkbox"
                      :checked="!!(draft.schemas[obj] && draft.schemas[obj][p])"
                      :disabled="loading || !!busyAction || !!privError"
                      @change="setSchemaPriv(obj, p, $event.target.checked)"
                    >
                    <span>{{ p }}</span>
                  </label>
                </div>
              </template>
              <div v-if="!schemaObjects.length" class="du-tbl-note">当前连接未指定数据库，无法展示库级权限。</div>
            </div>

            <div class="du-sec">
              <div class="du-sec-t">账号与连接限制</div>
              <div class="du-form">
                <label class="field">REQUIRE SSL
                  <select class="inp" v-model="account.require" :disabled="loading || !!busyAction" @change="accountDirty = true">
                    <option v-for="o in REQUIRE_OPTIONS" :key="o" :value="o">{{ o }}</option>
                  </select>
                </label>
                <label class="field">max_queries/hour
                  <input class="inp" type="number" min="0" step="1" v-model="account.maxQueries" :disabled="loading || !!busyAction" @input="accountDirty = true">
                </label>
                <label class="field">max_user_connections
                  <input class="inp" type="number" min="0" step="1" v-model="account.maxConn" :disabled="loading || !!busyAction" @input="accountDirty = true">
                </label>
                <label class="field">密码过期
                  <select class="inp" v-model="account.expire" :disabled="loading || !!busyAction" @change="accountDirty = true">
                    <option v-for="o in PASSWORD_EXPIRE_OPTIONS" :key="o" :value="o">{{ o }}</option>
                  </select>
                </label>
              </div>
              <div class="du-tbl-note">
                认证插件 <span class="mono">{{ selectedPlugin || '—' }}</span>
                <template v-if="selectedDetailAttr"> · 服务端属性 <span class="mono">{{ selectedDetailAttr }}</span></template>
              </div>
              <div v-if="detailsError" class="du-err">{{ detailsError }}</div>
            </div>

            <div v-if="actionError" class="du-err">{{ actionError }}</div>

            <div class="preview-actions du-acts">
              <button class="btn run" :disabled="loading || !!busyAction || !!privError" @click="applyChanges">
                <svg class="ic"><use href="#i-check"/></svg>{{ busyAction === 'apply' ? '执行中…' : '应用 GRANT' }}
              </button>
              <button class="btn ghost" :disabled="loading || !!busyAction" @click="openPwd">改口令</button>
              <button class="btn ghost" :disabled="loading || !!busyAction" :title="selectedLocked ? '当前已锁定，点击解锁' : '当前可登录，点击锁定'" @click="toggleLock">锁定 / 解锁</button>
              <button class="btn ghost" :disabled="loading || !!busyAction" @click="openDel">删除用户</button>
            </div>
          </template>
        </div>
      </div>
    </div>

    <div class="card" style="margin-top:12px">
      <div class="card-h">
        <svg class="ic"><use href="#i-copy"/></svg>将执行的 SQL 预览
        <span class="spacer"></span>
        <button class="btn ghost" @click="copyPreview"><svg class="ic"><use href="#i-copy"/></svg>复制</button>
      </div>
      <div class="card-b">
        <pre id="mySql" class="mono du-sql">{{ sqlPreview }}</pre>
      </div>
    </div>
    </div>

    <!-- 改口令弹窗 -->
    <div v-if="pwdModal.open" class="modal-backdrop" @click.self="closePwd">
      <div class="modal" style="width:420px" role="dialog" aria-modal="true" aria-label="修改口令">
        <div class="modal-h">
          <svg class="ic"><use href="#i-key"/></svg>修改口令
          <span class="spacer"></span>
          <button class="icon-btn" title="关闭" :disabled="busyAction === 'pwd'" @click="closePwd"><svg class="ic"><use href="#i-x"/></svg></button>
        </div>
        <div class="modal-b">
          <div class="mono" style="font-weight:600">{{ selectedDisplay }}</div>
          <label class="field">新口令
            <input class="inp" type="password" v-model="pwdModal.password" placeholder="新口令" autocomplete="new-password" :disabled="busyAction === 'pwd'" @keydown.enter="submitPwd">
          </label>
          <label class="field">确认新口令
            <input class="inp" type="password" v-model="pwdModal.confirm" placeholder="再次输入新口令" autocomplete="new-password" :disabled="busyAction === 'pwd'" @keydown.enter="submitPwd">
          </label>
          <div class="muted" style="font-size:11.5px">调用真实后端 POST /api/user/alter（password）。</div>
          <div v-if="pwdModal.error" class="du-err">{{ pwdModal.error }}</div>
        </div>
        <div class="modal-f">
          <button class="btn ghost" :disabled="busyAction === 'pwd'" @click="closePwd">取消</button>
          <span class="spacer"></span>
          <button class="btn run" :disabled="busyAction === 'pwd'" @click="submitPwd">
            <svg class="ic"><use href="#i-check"/></svg>{{ busyAction === 'pwd' ? '执行中…' : '确认修改' }}
          </button>
        </div>
      </div>
    </div>

    <!-- 删除确认弹窗 -->
    <div v-if="delModal.open" class="modal-backdrop" style="z-index:90" @click.self="closeDel">
      <div class="modal" style="width:420px" role="alertdialog" aria-modal="true" aria-label="删除用户确认">
        <div class="modal-h">
          <span>删除用户？</span>
          <span class="spacer"></span>
          <button class="icon-btn" title="关闭" :disabled="busyAction === 'delete'" @click="closeDel"><svg class="ic"><use href="#i-x"/></svg></button>
        </div>
        <div class="modal-b">
          <div class="mono" style="font-weight:600">{{ formatUserHost(delModal.user, delModal.host) }}</div>
          <div class="muted" style="font-size:12px">将执行 DROP USER（POST /api/user/alter · drop:true），此操作不可撤销。</div>
          <div v-if="delModal.error" class="du-err">{{ delModal.error }}</div>
        </div>
        <div class="modal-f">
          <button class="btn ghost" :disabled="busyAction === 'delete'" @click="closeDel">取消</button>
          <span class="spacer"></span>
          <button class="btn danger" :disabled="busyAction === 'delete'" @click="confirmDel">
            <svg class="ic"><use href="#i-tr"/></svg>{{ busyAction === 'delete' ? '删除中…' : '确认删除' }}
          </button>
        </div>
      </div>
    </div>
  </div>
</template>

<style scoped>
.du-head { flex-wrap: wrap; row-gap: 6px; }
.du-conn-select { width: 210px; height: 28px; }
.du-left-head { flex-wrap: wrap; row-gap: 6px; }
.du-right-head { flex-wrap: wrap; row-gap: 6px; min-width: 0; }
.du-search { width: 170px; height: 28px; font-size: 11.5px; }
.du-empty { min-height: 140px; padding: 16px 8px; }
.du-detail-empty { min-height: 220px; }
.du-err {
  margin-top: 8px;
  font-size: 11.5px;
  line-height: 1.5;
  color: var(--danger);
  white-space: pre-wrap;
  word-break: break-word;
}
.du-list-note { display: flex; align-items: center; justify-content: space-between; gap: 8px; flex-wrap: wrap; }
.du-more { height: 24px; font-size: 11.5px; padding: 0 8px; }
.du-acts { padding: 12px 0 0; border: 0; flex-wrap: wrap; }
.btn:disabled { opacity: .5; cursor: not-allowed; }
@media (max-width: 700px) {
  .du-conn-field { width: 100%; }
  .du-conn-select { width: 100% !important; flex: 1; min-width: 0; }
  .du-search { width: 100%; flex: 1; min-width: 110px; }
}
</style>
