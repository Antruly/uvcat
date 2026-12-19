<script setup>
import { ref, reactive, computed, nextTick, watch, onMounted, onBeforeUnmount } from 'vue'
import { S, ensureOpen, toast } from '../../../store'
import {
  ATTR_KEYS, DB_PRIVS, SCHEMA_PRIVS, TABLE_PRIVS,
  errText, apiErr, qident, blankAttrs, blankPriv, blankTablePrivs,
  cloneAttrs, clonePriv, attrsToSql, runSql, fetchRoles, fetchSchemaData,
  createPgUser, alterPgUser, grantPgPrivilege
} from './pgUsersApi'

const props = defineProps({ tab: Object, conn: Object })

/* ---------- 连接 ---------- */
const connOptions = computed(() => {
  const list = (S.connections || []).filter(c => c && c.id)
  if (props.conn && props.conn.id && !list.some(c => c.id === props.conn.id)) {
    return list.concat([props.conn])
  }
  return list
})
const currentConnId = ref((props.conn && props.conn.id) || S.curConnId || (connOptions.value[0] && connOptions.value[0].id) || '')
const connObj = computed(() => {
  const id = currentConnId.value
  return S.connections.find(c => c.id === id) ||
    (props.conn && props.conn.id === id ? props.conn : null) ||
    null
})
const isPgConn = c => {
  const k = String((c && c.db) || '').toLowerCase()
  return k === 'postgres' || k === 'postgresql'
}
const unsupported = ref(false)
const currentCid = ref('')

/* ---------- 角色列表 ---------- */
const roles = ref([])
const selected = ref('')
const loading = ref(false)
const loadError = ref('')
const warning = ref('')
const schemas = ref([])
const currentDb = ref('')
const schemaSel = ref('public')

/* ---------- 搜索 / 限制渲染量 ---------- */
const searchInput = ref('')
const search = ref('')
const visibleLimit = ref(50)
const tableLimit = ref(20)
let searchTimer = null

/* ---------- 角色属性 ---------- */
const roleAttrs = ref(blankAttrs())
const savedAttrs = ref(blankAttrs())
const attrsBusy = ref(false)
const attrsErr = ref('')
const attrsMsg = ref('')

/* ---------- 权限状态 ---------- */
const priv = ref(blankPriv())
const savedPriv = ref(blankPriv())
const detailLoading = ref(false)
const privBusy = ref(false)
const applyErr = ref('')
const applyMsg = ref('')
const detailErrors = reactive({ tables: '', priv: '', flag: '' })
const grantCount = ref(0)
const detailView = ref('all')

/* ---------- 成员关系 ---------- */
const memberAction = ref('')
const memberBusy = ref(false)
const memberErr = ref('')
const memberMsg = ref('')

/* ---------- 新建角色 ---------- */
const createForm = reactive({ name: '', password: '', attr: 'LOGIN' })
const createBusy = ref(false)
const createErr = ref('')
const createMsg = ref('')

/* ---------- 弹窗 ---------- */
const pwdInput = ref(null)
const pwdModal = reactive({ open: false })
const pwdForm = reactive({ pwd: '', confirm: '' })
const pwdBusy = ref(false)
const pwdErr = ref('')
const pwdSql = ref('')

const delModal = reactive({ open: false, target: '' })
const delBusy = ref(false)
const delErr = ref('')

const selectedRole = computed(() => roles.value.find(r => r.name === selected.value) || null)
const dbLabel = computed(() => currentDb.value || (connObj.value && connObj.value.dbname) || '—')
const protectedRole = computed(() => {
  if (!selected.value) return true
  const cu = connObj.value && connObj.value.user
  return selected.value === cu || selected.value === 'postgres'
})

/* ---------- 列表过滤 ---------- */
function roleSummary(r) {
  const f = (r && r.flags) || {}
  const bits = [
    f.LOGIN ? '登录' : 'NOLOGIN',
    f.SUPERUSER ? '超级用户' : '非超级',
    f.CREATEDB ? '可建库' : '不可建库'
  ]
  if (f.CREATEROLE) bits.push('可建角色')
  const cl = (r && r.connLimit != null && r.connLimit >= 0) ? r.connLimit : -1
  bits.push('连接限制 ' + cl)
  return bits.join(' · ')
}
const filteredRoles = computed(() => {
  const kw = search.value
  if (!kw) return roles.value
  return roles.value.filter(r => {
    if (String(r.name || '').toLowerCase().includes(kw)) return true
    if (roleSummary(r).toLowerCase().includes(kw)) return true
    return String(r.attributes || '').toLowerCase().includes(kw)
  })
})
const visibleRoles = computed(() => filteredRoles.value.slice(0, visibleLimit.value))
const hasMoreRoles = computed(() => filteredRoles.value.length > visibleRoles.value.length)

function onSearchInput(ev) {
  searchInput.value = ev.target.value
  if (searchTimer) clearTimeout(searchTimer)
  searchTimer = setTimeout(() => {
    searchTimer = null
    search.value = searchInput.value.trim().toLowerCase()
    visibleLimit.value = 50
  }, 180)
}
function clearSearch() {
  if (searchTimer) { clearTimeout(searchTimer); searchTimer = null }
  searchInput.value = ''
  search.value = ''
  visibleLimit.value = 50
}
function showMoreRoles() {
  visibleLimit.value += 50
}

/* ---------- 表格权限 ---------- */
const rolesTableOrder = ref([])
const visibleTables = computed(() => {
  const list = (priv.value && priv.value.tables) ? Object.keys(priv.value.tables) : []
  // 保持接口返回顺序（tables 列表顺序），避免对象 key 顺序漂移
  const order = []
  const seen = {}
  rolesTableOrder.value.forEach(n => { if (!seen[n]) { seen[n] = true; order.push(n) } })
  list.forEach(n => { if (!seen[n]) { seen[n] = true; order.push(n) } })
  return order.slice(0, tableLimit.value).map(name => ({ name }))
})
const hasMoreTables = computed(() => rolesTableOrder.value.length > tableLimit.value)
function showMoreTables() { tableLimit.value += 20 }

function hasTablePriv(table, p) {
  const map = priv.value && priv.value.tables && priv.value.tables[table]
  return !!(map && map[p])
}
function setTablePriv(table, p, checked) {
  if (!priv.value.tables[table]) priv.value.tables[table] = blankTablePrivs()
  priv.value.tables[table][p] = !!checked
}
function setAttr(k, checked) {
  roleAttrs.value = Object.assign({}, roleAttrs.value, { [k]: !!checked })
}
function setDbPriv(p, checked) { priv.value.db[p] = !!checked }
function setSchemaPriv(p, checked) { priv.value.schema[p] = !!checked }
function setDefaultPriv(checked) { priv.value.defaultPriv = !!checked }

/* ---------- 成员关系选项 ---------- */
const memberOptions = computed(() => {
  const cur = selected.value
  if (!cur) return []
  const others = roles.value.map(r => r.name).filter(n => n !== cur)
  const grants = others.map(n => ({ val: 'GRANT:' + n, label: 'GRANT ' + n + ' TO ' + cur }))
  const revokes = others.map(n => ({ val: 'REVOKE:' + n, label: 'REVOKE ' + n + ' FROM ' + cur }))
  return grants.concat(revokes)
})
watch([selected, roles], () => {
  const opts = memberOptions.value
  if (!opts.some(o => o.val === memberAction.value)) {
    memberAction.value = opts.length ? opts[0].val : ''
  }
}, { immediate: true })

/* ---------- 变更计算 ---------- */
const attrsDirty = computed(() => ATTR_KEYS.some(k => !!roleAttrs.value[k] !== !!savedAttrs.value[k]))

function buildPendingChanges() {
  const out = []
  const s = savedPriv.value
  const c = priv.value
  const role = selected.value
  if (!s || !c || !role) return out
  const schema = schemaSel.value || 'public'
  const db = currentDb.value || (connObj.value && connObj.value.dbname) || ''

  const dg = [], dr = []
  DB_PRIVS.forEach(p => {
    if (!!c.db[p] !== !!s.db[p]) (c.db[p] ? dg : dr).push(p)
  })
  if (db && dg.length) out.push({ type: 'grant', grantee: role, privileges: dg.join(', '), object: 'DATABASE ' + qident(db), revoke: false })
  if (db && dr.length) out.push({ type: 'grant', grantee: role, privileges: dr.join(', '), object: 'DATABASE ' + qident(db), revoke: true })

  const sg = [], sr = []
  SCHEMA_PRIVS.forEach(p => {
    if (!!c.schema[p] !== !!s.schema[p]) (c.schema[p] ? sg : sr).push(p)
  })
  if (sg.length) out.push({ type: 'grant', grantee: role, privileges: sg.join(', '), object: 'SCHEMA ' + qident(schema), revoke: false })
  if (sr.length) out.push({ type: 'grant', grantee: role, privileges: sr.join(', '), object: 'SCHEMA ' + qident(schema), revoke: true })

  const tkeys = {}
  Object.keys(c.tables || {}).forEach(k => { tkeys[k] = true })
  Object.keys(s.tables || {}).forEach(k => { tkeys[k] = true })
  Object.keys(tkeys).forEach(t => {
    const ct = (c.tables && c.tables[t]) || blankTablePrivs()
    const st = (s.tables && s.tables[t]) || blankTablePrivs()
    const tg = [], tr = []
    TABLE_PRIVS.forEach(p => {
      if (!!ct[p] !== !!st[p]) (ct[p] ? tg : tr).push(p)
    })
    const obj = 'TABLE ' + qident(schema) + '.' + qident(t)
    if (tg.length) out.push({ type: 'grant', grantee: role, privileges: tg.join(', '), object: obj, revoke: false })
    if (tr.length) out.push({ type: 'grant', grantee: role, privileges: tr.join(', '), object: obj, revoke: true })
  })

  if (!!c.defaultPriv !== !!s.defaultPriv) {
    out.push({
      type: 'sql',
      sql: 'ALTER DEFAULT PRIVILEGES IN SCHEMA ' + qident(schema) + ' ' +
        (c.defaultPriv ? 'GRANT' : 'REVOKE') + ' SELECT ON TABLES ' +
        (c.defaultPriv ? 'TO ' : 'FROM ') + qident(role)
    })
  }
  return out
}
const pendingChanges = computed(() => buildPendingChanges())
const pendingCount = computed(() => pendingChanges.value.length)

function changeToSql(ch) {
  if (ch.type === 'sql') return ch.sql + ';'
  return (ch.revoke ? 'REVOKE ' : 'GRANT ') + ch.privileges + ' ON ' + ch.object + ' ' +
    (ch.revoke ? 'FROM ' : 'TO ') + qident(ch.grantee) + ';'
}

/* ---------- SQL 预览 ---------- */
function safeName(s) {
  const v = String(s || '')
  return /^[A-Za-z_][A-Za-z0-9_$#.-]*$/.test(v) ? v : qident(v)
}
function maskSqlSecrets(sql) {
  return String(sql || '').replace(
    /(IDENTIFIED\s+(?:WITH\s+\S+\s+)?BY\s+|PASSWORD\s+)'(?:[^'\\]|\\.|'')*'/gi,
    "$1'***'"
  )
}
const previewSql = computed(() => {
  const lines = []
  const role = selected.value
  const schema = schemaSel.value || 'public'
  const db = currentDb.value || (connObj.value && connObj.value.dbname) || 'database'
  const formName = createForm.name.trim()
  if (formName) {
    const ca = createForm.attr || 'LOGIN'
    const cdb = ca.indexOf('CREATEDB') >= 0
    const cro = ca.indexOf('CREATEROLE') >= 0
    lines.push("CREATE ROLE " + safeName(formName) + " LOGIN PASSWORD '***' NOSUPERUSER " +
      (cdb ? 'CREATEDB' : 'NOCREATEDB') + ' ' + (cro ? 'CREATEROLE' : 'NOCREATEROLE') + ';')
  }
  if (role) {
    lines.push('ALTER ROLE ' + safeName(role) + ' ' + attrsToSql(roleAttrs.value) + ';')
    const changes = pendingChanges.value
    if (changes.length) {
      changes.forEach(ch => lines.push(changeToSql(ch)))
    } else {
      const sp = savedPriv.value
      const dbp = DB_PRIVS.filter(p => sp.db && sp.db[p])
      if (dbp.length) lines.push('GRANT ' + dbp.join(', ') + ' ON DATABASE ' + qident(db) + ' TO ' + qident(role) + ';')
      const scp = SCHEMA_PRIVS.filter(p => sp.schema && sp.schema[p])
      if (scp.length) lines.push('GRANT ' + scp.join(', ') + ' ON SCHEMA ' + qident(schema) + ' TO ' + qident(role) + ';')
      let shown = 0
      Object.keys(sp.tables || {}).forEach(t => {
        if (shown >= 3) return
        const ps = TABLE_PRIVS.filter(p => sp.tables[t] && sp.tables[t][p])
        if (!ps.length) return
        lines.push('GRANT ' + ps.join(', ') + ' ON TABLE ' + qident(schema) + '.' + qident(t) + ' TO ' + qident(role) + ';')
        shown++
      })
      if (!dbp.length && !scp.length && !shown) {
        lines.push('-- 当前角色在该 Schema 下暂无额外授权，勾选权限后将在此预览 GRANT / REVOKE 语句')
      }
    }
  }
  if (!lines.length) {
    lines.push('-- 在左侧选择角色或输入新建角色名后，将在此预览 SQL')
  }
  return lines.join('\n')
})

/* ---------- 数据加载 ---------- */
let reqSeq = 0
let detailSeq = 0

function resetRoleDetailState() {
  priv.value = blankPriv()
  savedPriv.value = blankPriv()
  detailErrors.tables = ''
  detailErrors.priv = ''
  detailErrors.flag = ''
  grantCount.value = 0
  rolesTableOrder.value = []
  tableLimit.value = 20
}

function initAttrsFromRole() {
  const r = selectedRole.value
  roleAttrs.value = r ? cloneAttrs(r.flags) : blankAttrs()
  savedAttrs.value = cloneAttrs(roleAttrs.value)
  attrsMsg.value = ''
  attrsErr.value = ''
}

function clearRoleMessages() {
  applyMsg.value = ''
  applyErr.value = ''
  attrsMsg.value = ''
  attrsErr.value = ''
  memberMsg.value = ''
  memberErr.value = ''
}

function applySchemaData(sd) {
  const np = {
    db: Object.assign({}, sd.dbPriv),
    schema: Object.assign({}, sd.schemaPriv),
    tables: {},
    defaultPriv: !!sd.defaultPriv
  }
  const order = []
  sd.tables.forEach(t => {
    order.push(t.name)
    np.tables[t.name] = Object.assign({}, sd.tablePrivs[t.name] || blankTablePrivs())
  })
  Object.keys(sd.tablePrivs || {}).forEach(t => {
    if (!np.tables[t]) {
      order.push(t)
      np.tables[t] = Object.assign({}, sd.tablePrivs[t])
    }
  })
  priv.value = np
  savedPriv.value = clonePriv(np)
  rolesTableOrder.value = order
  tableLimit.value = 20
  grantCount.value = sd.grantCount || 0
  detailErrors.tables = sd.tablesError || ''
  detailErrors.priv = sd.privError || ''
  detailErrors.flag = sd.flagError || ''
}

async function loadRoleDetail(cidArg, roleArg, schemaArg) {
  const cid = cidArg || currentCid.value
  const role = roleArg || selected.value
  const schema = schemaArg || schemaSel.value || 'public'
  if (!cid || !role) {
    resetRoleDetailState()
    detailLoading.value = false
    return
  }
  const seq = ++detailSeq
  detailLoading.value = true
  try {
    const sd = await fetchSchemaData(cid, role, schema)
    if (seq !== detailSeq) return
    applySchemaData(sd)
  } catch (e) {
    if (seq !== detailSeq) return
    resetRoleDetailState()
    detailErrors.flag = errText(e)
  } finally {
    if (seq === detailSeq) detailLoading.value = false
  }
}

async function loadAll() {
  const conn = connObj.value
  const seq = ++reqSeq
  loadError.value = ''
  warning.value = ''
  if (!conn) {
    roles.value = []
    selected.value = ''
    unsupported.value = false
    loadError.value = '没有可用的数据库连接'
    loading.value = false
    return
  }
  if (!isPgConn(conn)) {
    unsupported.value = true
    roles.value = []
    selected.value = ''
    currentCid.value = ''
    resetRoleDetailState()
    loading.value = false
    return
  }
  unsupported.value = false
  loading.value = true
  try {
    const cid = await ensureOpen(conn)
    if (seq !== reqSeq) return
    currentCid.value = cid
    const data = await fetchRoles(cid)
    if (seq !== reqSeq) return
    roles.value = data.roles
    warning.value = (data.warnings || []).join('；')
    schemas.value = data.schemas || []
    currentDb.value = data.currentDb || conn.dbname || ''
    if (schemas.value.length && !schemas.value.includes(schemaSel.value)) {
      schemaSel.value = schemas.value.includes('public') ? 'public' : schemas.value[0]
    }
    if (!schemas.value.length && !schemaSel.value) schemaSel.value = 'public'
    if (selected.value && !roles.value.some(r => r.name === selected.value)) selected.value = ''
    if (!selected.value) {
      const preferred = roles.value.find(r => r.name === conn.user) ||
        roles.value.find(r => r.name === currentDb.value) ||
        roles.value[0]
      selected.value = preferred ? preferred.name : ''
    }
    initAttrsFromRole()
    if (!selected.value) {
      resetRoleDetailState()
      detailSeq++
      detailLoading.value = false
      return
    }
    await loadRoleDetail(cid, selected.value, schemaSel.value || 'public')
  } catch (e) {
    if (seq === reqSeq) {
      loadError.value = errText(e)
      roles.value = []
      selected.value = ''
      resetRoleDetailState()
      detailLoading.value = false
    }
  } finally {
    if (seq === reqSeq) loading.value = false
  }
}

function refreshAll() {
  createErr.value = ''
  createMsg.value = ''
  clearRoleMessages()
  loadAll()
}

function selectRole(name) {
  if (!name) return
  selected.value = name
  clearRoleMessages()
  initAttrsFromRole()
  loadRoleDetail(currentCid.value, name, schemaSel.value || 'public')
}

function onSchemaSelect(val) {
  if (!val || val === schemaSel.value) return
  schemaSel.value = val
  loadRoleDetail()
}

function onConnChange(ev) {
  const id = ev.target.value
  if (!id || id === currentConnId.value) return
  currentConnId.value = id
  clearSearch()
  selected.value = ''
  roles.value = []
  schemas.value = []
  currentDb.value = ''
  schemaSel.value = 'public'
  loadError.value = ''
  warning.value = ''
  createErr.value = ''
  createMsg.value = ''
  clearRoleMessages()
  resetRoleDetailState()
  loadAll()
}

/* ---------- 新建角色 ---------- */
async function doCreateRole() {
  if (createBusy.value) return
  const cid = currentCid.value
  if (!cid) { createErr.value = '连接尚未打开'; return }
  const name = String(createForm.name || '').trim()
  const pwd = String(createForm.password || '')
  if (!name) { createErr.value = '请输入角色名'; return }
  if (!/^[A-Za-z][A-Za-z0-9_$#.-]{0,63}$/.test(name)) {
    createErr.value = '用户名仅支持字母开头，包含字母/数字/_$#.- 等'
    return
  }
  if (!pwd || pwd.length < 4) { createErr.value = '口令至少 4 位'; return }
  createBusy.value = true
  createErr.value = ''
  createMsg.value = ''
  const extra = createForm.attr && createForm.attr !== 'LOGIN' ? createForm.attr : ''
  let attrErr = ''
  try {
    const j = await createPgUser(cid, name, pwd)
    if (!j || j.ok === false) throw new Error(apiErr(j, '创建用户失败'))
    const applied = []
    if (j.sql) applied.push(maskSqlSecrets(j.sql))
    if (extra) {
      try {
        const j2 = await alterPgUser(cid, name, { attributes: extra })
        if (!j2 || j2.ok === false) throw new Error(apiErr(j2, '设置角色属性失败'))
        if (j2.sql) applied.push(maskSqlSecrets(j2.sql))
      } catch (e2) {
        attrErr = errText(e2)
      }
    }
    createMsg.value = '创建成功' + (applied.length ? '：' + applied.join('；') : '')
    if (attrErr) createErr.value = attrErr
    createForm.name = ''
    createForm.password = ''
    createForm.attr = 'LOGIN'
    toast(attrErr ? '已创建角色：' + name + '（属性设置失败）' : '已创建数据库用户：' + name, attrErr ? 'i-x' : 'i-check')
    selected.value = name
    await loadAll()
  } catch (e) {
    createErr.value = errText(e)
    toast('创建角色失败：' + createErr.value, 'i-x')
  } finally {
    createBusy.value = false
  }
}

/* ---------- 应用权限 GRANT / REVOKE ---------- */
async function applyGrants() {
  if (privBusy.value) return
  const tasks = pendingChanges.value
  if (!tasks.length) { applyMsg.value = '没有待应用的权限变更'; applyErr.value = ''; return }
  const cid = currentCid.value
  if (!cid) { applyErr.value = '连接尚未打开'; return }
  privBusy.value = true
  applyErr.value = ''
  applyMsg.value = ''
  const done = []
  let failure = ''
  try {
    for (let i = 0; i < tasks.length; i++) {
      const t = tasks[i]
      if (t.type === 'sql') {
        const j = await runSql(cid, t.sql)
        if (!j || j.ok === false) throw new Error(apiErr(j, '执行默认权限语句失败'))
        done.push(t.sql)
      } else {
        const j = await grantPgPrivilege(cid, t.grantee, t.privileges, t.object, t.revoke)
        if (!j || j.ok === false) throw new Error(apiErr(j, t.revoke ? '执行 REVOKE 失败' : '执行 GRANT 失败'))
        done.push(j.sql || changeToSql(t).replace(/;$/, ''))
      }
    }
  } catch (e) {
    failure = errText(e)
  }
  await loadRoleDetail()
  if (failure) {
    applyErr.value = failure
    if (done.length) applyMsg.value = '部分已执行：\n' + done.map(s => s + ';').join('\n')
    toast('应用权限失败：' + failure, 'i-x')
  } else {
    applyMsg.value = '已执行：\n' + done.map(s => s + ';').join('\n')
    toast('权限变更已应用')
  }
  privBusy.value = false
}

/* ---------- 应用角色属性 ---------- */
async function applyAttrs() {
  if (attrsBusy.value || !attrsDirty.value) return
  const cid = currentCid.value
  if (!cid || !selected.value) { attrsErr.value = '连接尚未打开'; return }
  attrsBusy.value = true
  attrsErr.value = ''
  attrsMsg.value = ''
  try {
    const attrSqlStr = attrsToSql(roleAttrs.value)
    const j = await alterPgUser(cid, selected.value, { attributes: attrSqlStr })
    if (!j || j.ok === false) throw new Error(apiErr(j, '修改角色属性失败'))
    attrsMsg.value = j.sql ? '已执行：' + j.sql : '角色属性已更新'
    const f = cloneAttrs(roleAttrs.value)
    const r = roles.value.find(x => x.name === selected.value)
    if (r) r.flags = f
    savedAttrs.value = cloneAttrs(roleAttrs.value)
    toast('角色属性已更新：' + selected.value)
  } catch (e) {
    attrsErr.value = errText(e)
    toast('修改属性失败：' + attrsErr.value, 'i-x')
  } finally {
    attrsBusy.value = false
  }
}

/* ---------- 成员关系变更 ---------- */
async function executeMember() {
  if (memberBusy.value) return
  const cid = currentCid.value
  const cur = selected.value
  if (!cid || !cur) { memberErr.value = '连接尚未打开'; return }
  const raw = memberAction.value
  if (!raw || raw.indexOf(':') <= 0) { memberErr.value = '请选择要执行的成员关系变更'; return }
  const idx = raw.indexOf(':')
  const verb = raw.slice(0, idx)
  const member = raw.slice(idx + 1)
  if (!member || (verb !== 'GRANT' && verb !== 'REVOKE')) { memberErr.value = '成员关系选项无效'; return }
  const sql = verb + ' ' + qident(member) + (verb === 'GRANT' ? ' TO ' : ' FROM ') + qident(cur)
  memberBusy.value = true
  memberErr.value = ''
  memberMsg.value = ''
  try {
    const j = await runSql(cid, sql)
    if (!j || j.ok === false) throw new Error(apiErr(j, '执行成员变更失败'))
    memberMsg.value = '已执行：' + sql
    toast('成员关系已更新')
    await loadRoleDetail()
  } catch (e) {
    memberErr.value = errText(e)
    toast('成员变更失败：' + memberErr.value, 'i-x')
  } finally {
    memberBusy.value = false
  }
}

/* ---------- 改口令 ---------- */
function openPwdModal() {
  if (!selected.value) return
  pwdForm.pwd = ''
  pwdForm.confirm = ''
  pwdErr.value = ''
  pwdSql.value = ''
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
  const role = selected.value
  if (!cid || !role) { pwdErr.value = '连接尚未打开'; return }
  const a = String(pwdForm.pwd || '')
  const b = String(pwdForm.confirm || '')
  if (!a || a.length < 4) { pwdErr.value = '口令至少 4 位'; return }
  if (a !== b) { pwdErr.value = '两次输入的口令不一致'; return }
  pwdBusy.value = true
  pwdErr.value = ''
  pwdSql.value = ''
  try {
    const j = await alterPgUser(cid, role, { password: a })
    if (!j || j.ok === false) throw new Error(apiErr(j, '修改口令失败'))
    pwdSql.value = maskSqlSecrets(j.sql || '')
    pwdForm.pwd = ''
    pwdForm.confirm = ''
    pwdModal.open = false
    toast('已修改口令：' + role)
  } catch (e) {
    pwdErr.value = errText(e)
    toast('改口令失败：' + pwdErr.value, 'i-x')
  } finally {
    pwdBusy.value = false
  }
}

/* ---------- 删除角色 ---------- */
function openDeleteConfirm() {
  if (!selected.value || protectedRole.value) return
  delModal.target = selected.value
  delErr.value = ''
  delModal.open = true
}
function closeDeleteModal() {
  if (delBusy.value) return
  delModal.open = false
}
async function confirmDelete() {
  if (delBusy.value) return
  const cid = currentCid.value
  const role = delModal.target || selected.value
  if (!cid || !role) { delErr.value = '连接尚未打开'; return }
  delBusy.value = true
  delErr.value = ''
  try {
    const j = await alterPgUser(cid, role, { drop: true })
    if (!j || j.ok === false) throw new Error(apiErr(j, '删除用户失败'))
    delModal.open = false
    toast('已删除角色：' + role, 'i-tr')
    if (selected.value === role) selected.value = ''
    await loadAll()
  } catch (e) {
    delErr.value = errText(e)
    toast('删除失败：' + delErr.value, 'i-x')
  } finally {
    delBusy.value = false
  }
}

/* ---------- 复制 SQL 预览 ---------- */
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

/* ---------- 弹窗 / 视图 ---------- */
function showSection(kind) {
  const v = detailView.value
  if (v === 'all') return true
  if (v === 'attr') return kind === 'attr' || kind === 'member'
  if (v === 'db') return kind === 'db' || kind === 'schema'
  if (v === 'table') return kind === 'table'
  return true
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
  if (id && id !== currentConnId.value) {
    currentConnId.value = id
    onConnChange({ target: { value: id } })
  }
})

onMounted(() => {
  document.addEventListener('keydown', onKeydown, true)
  loadAll()
})
onBeforeUnmount(() => {
  document.removeEventListener('keydown', onKeydown, true)
  if (searchTimer) { clearTimeout(searchTimer); searchTimer = null }
  reqSeq++
  detailSeq++
})
</script>

<template>
  <div class="pane active du-pane" role="tabpanel">
    <div class="pane-body">
      <!-- 顶部：标题 + 连接选择 -->
      <div class="card">
        <div class="card-h du-head">
          <svg class="ic"><use href="#i-key"/></svg>
          <span>数据库用户与权限</span>
          <span class="muted mono du-api">/api/meta/users · privileges · grant · /api/user/alter</span>
          <span class="spacer"></span>
          <label class="field du-conn-field">连接
            <select class="inp" :value="currentConnId" :disabled="loading || !connOptions.length" @change="onConnChange">
              <option v-for="c in connOptions" :key="c.id" :value="c.id">{{ c.name }} · {{ c.db || c.kind || '' }}</option>
            </select>
          </label>
        </div>
      </div>

      <!-- 非 PostgreSQL 连接 -->
      <div v-if="unsupported" class="card">
        <div class="card-h">
          <svg class="ic"><use href="#i-key"/></svg>
          <span>数据库用户</span>
          <span class="muted mono">PostgreSQL 角色与权限</span>
        </div>
        <div class="card-b">
          <div class="empty du-empty">
            <svg class="ic"><use href="#i-db"/></svg>
            <b>当前连接不是 PostgreSQL</b>
            <span>本模块仅实现 PostgreSQL 角色 / 权限与 Schema 授权，请在顶部切换回 PostgreSQL 连接。</span>
          </div>
        </div>
      </div>

      <template v-else>
        <div class="du-grid">
          <!-- 左：角色 / 用户列表与创建 -->
          <div class="card">
            <div class="card-h">
              <svg class="ic"><use href="#i-key"/></svg>
              <span>PG 角色 / 用户</span>
              <span class="muted mono">/api/meta/users</span>
              <span class="spacer"></span>
              <button class="btn ghost" type="button" :disabled="loading" title="刷新角色列表" @click="refreshAll">
                <svg class="ic" :class="{ 'du-rot': loading }"><use href="#i-refresh"/></svg>刷新
              </button>
            </div>
            <div class="card-b">
              <div v-if="loading && !roles.length" class="du-empty">
                <span class="spin"></span><span>读取角色中…</span>
              </div>
              <div v-else-if="loadError" class="du-error">{{ loadError }}</div>
              <template v-else>
                <div v-if="warning" class="du-warn">{{ warning }}</div>

                <div class="du-tools">
                  <div class="du-search">
                    <svg class="ic"><use href="#i-search"/></svg>
                    <input :value="searchInput" type="text" placeholder="搜索角色 / 属性…" aria-label="搜索角色"
                           @input="onSearchInput">
                  </div>
                  <button v-if="searchInput" class="btn ghost du-mini-btn" type="button" title="清除搜索" @click="clearSearch">
                    <svg class="ic"><use href="#i-x"/></svg>
                  </button>
                  <span class="muted du-count">{{ filteredRoles.length }} / {{ roles.length }}</span>
                </div>

                <div v-if="!roles.length" class="du-empty">
                  <svg class="ic"><use href="#i-key"/></svg>
                  <b>当前没有可列出的角色</b>
                  <span>后端 /api/meta/users 返回空列表。</span>
                </div>
                <div v-else-if="!filteredRoles.length" class="du-empty">
                  <svg class="ic"><use href="#i-search"/></svg>
                  <b>没有匹配的角色</b>
                  <span>尝试更换关键词，或 <button class="du-link" type="button" @click="clearSearch">清除搜索</button>。</span>
                </div>
                <template v-else>
                  <div class="du-list-wrap">
                    <table class="mini">
                      <thead><tr><th>角色 / 属性</th><th></th></tr></thead>
                      <tbody>
                        <tr v-for="r in visibleRoles" :key="r.name" :class="{ 'du-row-on': r.name === selected }">
                          <td>
                            <div class="mono">{{ r.name }}</div>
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
                  <div class="du-sec-t">新建</div>
                  <div class="du-form">
                    <label class="field">角色名
                      <input class="inp" type="text" placeholder="app_ro" v-model="createForm.name"
                             :disabled="createBusy" @keyup.enter="doCreateRole">
                    </label>
                    <label class="field">口令
                      <input class="inp" type="password" placeholder="••••••" v-model="createForm.password"
                             :disabled="createBusy" @keyup.enter="doCreateRole">
                    </label>
                    <label class="field">属性
                      <select class="inp" v-model="createForm.attr" :disabled="createBusy">
                        <option value="LOGIN">LOGIN</option>
                        <option value="CREATEDB">LOGIN + CREATEDB</option>
                        <option value="CREATEROLE">LOGIN + CREATEROLE</option>
                        <option value="CREATEDB CREATEROLE">LOGIN + CREATEDB + CREATEROLE</option>
                      </select>
                    </label>
                    <button class="btn run" type="button" :disabled="createBusy" @click="doCreateRole">
                      <svg class="ic"><use href="#i-plus"/></svg>{{ createBusy ? '创建中…' : '创建角色' }}
                    </button>
                  </div>
                  <div v-if="createMsg" class="du-ok">{{ createMsg }}</div>
                  <div v-if="createErr" class="du-error">{{ createErr }}</div>
                </div>
              </template>
            </div>
          </div>

          <!-- 右：角色详情与授权 -->
          <div class="card">
            <div class="card-h">
              <svg class="ic"><use href="#i-edit"/></svg>
              <span>角色详情 · <span class="mono">{{ selected || '—' }}</span></span>
              <span class="muted mono">/api/meta/user_details · privileges</span>
              <span class="spacer"></span>
              <span v-if="detailLoading" class="muted du-refreshing"><span class="spin"></span>读取中…</span>
            </div>
            <div class="card-b">
              <div v-if="loading && !roles.length" class="du-empty">
                <span class="spin"></span><span>读取角色中…</span>
              </div>
              <div v-else-if="!selected" class="du-empty">
                <svg class="ic"><use href="#i-key"/></svg>
                <b>未选择角色</b>
                <span>在左侧列表点击「详情」查看角色属性、成员关系与权限。</span>
              </div>
              <div v-else-if="detailLoading" class="du-empty">
                <span class="spin"></span><span>读取角色权限中…</span>
              </div>
              <template v-else>
                <div class="du-tabs" role="tablist" aria-label="角色详情分段">
                  <button class="du-tab" type="button" :class="{ on: detailView === 'all' }" @click="detailView = 'all'">全部</button>
                  <button class="du-tab" type="button" :class="{ on: detailView === 'attr' }" @click="detailView = 'attr'">角色 / 属性</button>
                  <button class="du-tab" type="button" :class="{ on: detailView === 'db' }" @click="detailView = 'db'">数据库 / Schema</button>
                  <button class="du-tab" type="button" :class="{ on: detailView === 'table' }" @click="detailView = 'table'">表 / 默认权限</button>
                </div>

                <!-- 角色属性 -->
                <div v-if="showSection('attr')" class="du-sec">
                  <div class="du-sec-head">
                    <div class="du-sec-t">角色属性（ALTER ROLE）</div>
                    <button class="btn ghost du-mini-btn" type="button"
                            :disabled="!attrsDirty || attrsBusy || detailLoading" @click="applyAttrs">
                      <svg class="ic"><use href="#i-check"/></svg>{{ attrsBusy ? '应用中…' : '应用属性' }}
                    </button>
                  </div>
                  <div class="du-checks">
                    <label v-for="f in ATTR_KEYS" :key="f" :title="f">
                      <input type="checkbox" :checked="!!roleAttrs[f]" :disabled="attrsBusy || detailLoading"
                             @change="setAttr(f, $event.target.checked)">
                      <span>{{ f }}</span>
                    </label>
                  </div>
                  <div v-if="attrsMsg" class="du-ok">{{ attrsMsg }}</div>
                  <div v-if="attrsErr" class="du-error">{{ attrsErr }}</div>
                </div>

                <!-- 成员关系 -->
                <div v-if="showSection('member')" class="du-sec">
                  <div class="du-sec-t">成员关系</div>
                  <div class="du-form">
                    <label class="field">GRANT role TO role
                      <select class="inp" v-model="memberAction" :disabled="memberBusy || !memberOptions.length">
                        <option v-if="!memberOptions.length" value="">无其他角色</option>
                        <option v-for="o in memberOptions" :key="o.val" :value="o.val">{{ o.label }}</option>
                      </select>
                    </label>
                    <button class="btn ghost" type="button" :disabled="!memberAction || memberBusy" @click="executeMember">
                      <svg class="ic"><use href="#i-check"/></svg>{{ memberBusy ? '执行中…' : '执行成员变更' }}
                    </button>
                  </div>
                  <div v-if="memberMsg" class="du-ok">{{ memberMsg }}</div>
                  <div v-if="memberErr" class="du-error">{{ memberErr }}</div>
                </div>

                <!-- 数据库权限 -->
                <div v-if="showSection('db')" class="du-sec">
                  <div class="du-sec-t">数据库权限（{{ dbLabel }}）</div>
                  <div v-if="selectedRole && selectedRole.flags && selectedRole.flags.SUPERUSER" class="du-note">
                    超级用户隐含拥有所有数据库 / Schema / 表权限。
                  </div>
                  <div class="du-checks">
                    <label v-for="p in DB_PRIVS" :key="p" :title="p">
                      <input type="checkbox" :checked="!!priv.db[p]" :disabled="privBusy || detailLoading"
                             @change="setDbPriv(p, $event.target.checked)">
                      <span>{{ p }}</span>
                    </label>
                  </div>
                  <div v-if="detailErrors.flag" class="du-error">{{ detailErrors.flag }}</div>
                </div>

                <!-- Schema 权限 -->
                <div v-if="showSection('schema')" class="du-sec">
                  <div class="du-sec-head">
                    <div class="du-sec-t">Schema 权限（{{ schemaSel || '—' }}）</div>
                    <select v-if="schemas.length" class="inp du-mini-sel" :value="schemaSel"
                            :disabled="privBusy || detailLoading" title="选择 Schema" @change="onSchemaSelect($event.target.value)">
                      <option v-for="s in schemas" :key="s" :value="s">{{ s }}</option>
                    </select>
                  </div>
                  <div class="du-checks">
                    <label v-for="p in SCHEMA_PRIVS" :key="p" :title="p">
                      <input type="checkbox" :checked="!!priv.schema[p]" :disabled="privBusy || detailLoading"
                             @change="setSchemaPriv(p, $event.target.checked)">
                      <span>{{ p }}</span>
                    </label>
                  </div>
                </div>

                <!-- 表权限 -->
                <div v-if="showSection('table')" class="du-sec">
                  <div class="du-sec-head">
                    <div class="du-sec-t">表权限</div>
                    <span class="muted du-count">/api/meta/privileges · {{ grantCount }} 条授权</span>
                  </div>
                  <div v-if="detailErrors.tables" class="du-error">{{ detailErrors.tables }}</div>
                  <div v-if="detailErrors.priv" class="du-error">{{ detailErrors.priv }}</div>
                  <div v-if="!visibleTables.length && !detailErrors.tables" class="du-note">
                    当前 Schema 下没有可展示的表 / 视图。
                  </div>
                  <div v-else class="du-table-list">
                    <template v-for="t in visibleTables" :key="t.name">
                      <div class="du-sub mono">{{ t.name }}</div>
                      <div class="du-checks">
                        <label v-for="p in TABLE_PRIVS" :key="p" :title="p">
                          <input type="checkbox" :checked="hasTablePriv(t.name, p)" :disabled="privBusy || detailLoading"
                                 @change="setTablePriv(t.name, p, $event.target.checked)">
                          <span>{{ p }}</span>
                        </label>
                      </div>
                    </template>
                    <button v-if="hasMoreTables" class="btn ghost du-more" type="button" @click="showMoreTables">
                      显示更多表（剩余 {{ rolesTableOrder.length - visibleTables.length }}）
                    </button>
                  </div>
                  <div class="du-tbl-note">
                    <label class="sw">
                      <input type="checkbox" :checked="!!priv.defaultPriv" :disabled="privBusy || detailLoading"
                             @change="setDefaultPriv($event.target.checked)">
                      <span>ALTER DEFAULT PRIVILEGES … GRANT SELECT ON TABLES TO {{ selected }}</span>
                    </label>
                  </div>
                </div>

                <!-- 底部操作 -->
                <div class="du-actions">
                  <button class="btn run" type="button" :disabled="privBusy || detailLoading || !selected" @click="applyGrants">
                    <svg class="ic"><use href="#i-check"/></svg>{{ privBusy ? '应用中…' : '应用 GRANT' }}
                    <span v-if="pendingCount" class="du-cnt">{{ pendingCount }}</span>
                  </button>
                  <button class="btn ghost" type="button" :disabled="!selected || detailLoading" @click="openPwdModal">改口令</button>
                  <button class="btn ghost" type="button"
                          :disabled="!selected || detailLoading || protectedRole"
                          :title="protectedRole ? '当前连接账号或 postgres 不可在此删除' : ''"
                          @click="openDeleteConfirm">删除角色</button>
                  <span class="spacer"></span>
                </div>
                <div v-if="applyMsg" class="du-ok">{{ applyMsg }}</div>
                <div v-if="applyErr" class="du-error">{{ applyErr }}</div>
              </template>
            </div>
          </div>
        </div>

        <!-- SQL 预览 -->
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
            <pre class="mono du-sql" id="pgSql">{{ previewSql }}</pre>
          </div>
        </div>
      </template>
    </div>

    <!-- 改口令弹窗 -->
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
            <input ref="pwdInput" class="inp" type="password" v-model="pwdForm.pwd" placeholder="至少 4 位"
                   :disabled="pwdBusy" @keyup.enter="changePassword">
          </label>
          <label class="field">确认口令
            <input class="inp" type="password" v-model="pwdForm.confirm" placeholder="再次输入口令"
                   :disabled="pwdBusy" @keyup.enter="changePassword">
          </label>
          <div class="du-note">将调用 POST /api/user/alter（ALTER ROLE … WITH PASSWORD），口令不落盘。</div>
          <div v-if="pwdErr" class="du-error">{{ pwdErr }}</div>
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

    <!-- 删除确认弹窗 -->
    <div v-if="delModal.open" class="modal-backdrop" @click.self="closeDeleteModal">
      <div class="modal" style="width:min(460px,96vw)" role="dialog" aria-modal="true" aria-label="确认删除角色">
        <div class="modal-h">
          <svg class="ic" style="color:var(--danger)"><use href="#i-tr"/></svg>确认删除角色？
          <span class="spacer"></span>
          <button class="icon-btn" type="button" title="关闭" :disabled="delBusy" @click="closeDeleteModal">
            <svg class="ic"><use href="#i-x"/></svg>
          </button>
        </div>
        <div class="modal-b">
          <div>将删除角色 <b class="mono">{{ delModal.target }}</b>（DROP ROLE）。</div>
          <div class="du-note">若该角色仍拥有数据库对象或依赖授权，PostgreSQL 会拒绝删除并在此原样显示后端错误。</div>
          <div v-if="delErr" class="du-error">{{ delErr }}</div>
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
.du-mini-sel { height: 24px; font-size: 11.5px; padding: 0 6px; max-width: 170px; }
.du-refreshing { display: inline-flex; align-items: center; gap: 5px; font-size: 11.5px; color: var(--fg-dim); }
.du-list-wrap { overflow-x: auto; }
.du-row-on td { background: var(--accent-soft); }
.du-more-row { display: flex; justify-content: center; padding-top: 6px; }
.du-more { margin-top: 8px; width: 100%; justify-content: center; }
.du-empty { display: flex; flex-direction: column; align-items: center; justify-content: center; gap: 6px; padding: 26px 12px; color: var(--fg-muted); text-align: center; font-size: 12px; }
.du-empty .ic { width: 26px; height: 26px; color: var(--fg-dim); }
.du-empty b { color: var(--fg); font-size: 12.5px; }
.du-link { border: 0; background: transparent; padding: 0; color: var(--accent); text-decoration: underline; font: inherit; }
.du-error { margin-top: 8px; padding: 7px 9px; border-radius: var(--r-sm); background: color-mix(in srgb, var(--danger) 12%, transparent); border: 1px solid color-mix(in srgb, var(--danger) 35%, transparent); color: var(--danger); font-size: 12px; white-space: pre-wrap; word-break: break-word; }
.du-ok { margin-top: 8px; padding: 7px 9px; border-radius: var(--r-sm); background: var(--accent-soft); border: 1px solid color-mix(in srgb, var(--accent) 35%, transparent); color: var(--accent); font-size: 12px; white-space: pre-wrap; word-break: break-word; line-height: 1.5; }
.du-warn { margin-bottom: 8px; padding: 7px 9px; border-radius: var(--r-sm); background: color-mix(in srgb, var(--warn) 12%, transparent); border: 1px solid color-mix(in srgb, var(--warn) 35%, transparent); color: var(--warn); font-size: 12px; white-space: pre-wrap; word-break: break-word; }
.du-note { font-size: 11.5px; color: var(--fg-dim); line-height: 1.45; margin-bottom: 8px; }
.du-sec-head { display: flex; align-items: center; justify-content: space-between; gap: 8px; margin-bottom: 7px; flex-wrap: wrap; }
.du-sec-head .du-sec-t { margin-bottom: 0; }
.du-tabs { display: inline-flex; padding: 2px; gap: 2px; background: var(--muted); border: 1px solid var(--border-soft); border-radius: 99px; margin-bottom: 12px; flex-wrap: wrap; max-width: 100%; }
.du-tab { height: 24px; padding: 0 10px; border: 0; background: transparent; border-radius: 99px; color: var(--fg-muted); font-size: 11.5px; }
.du-tab:hover { color: var(--fg); }
.du-tab.on { background: var(--accent-soft); color: var(--fg); font-weight: 600; }
.du-table-list { max-height: 280px; overflow-y: auto; padding-right: 4px; }
.du-actions { display: flex; gap: 6px; flex-wrap: wrap; align-items: center; padding-top: 12px; border-top: 1px solid var(--border-soft); margin-top: 14px; }
.du-cnt { font: 600 10px var(--font-mono); margin-left: 3px; opacity: .85; }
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
  .du-checks { grid-template-columns: 1fr; }
  .du-table-list { max-height: none; }
}
</style>
