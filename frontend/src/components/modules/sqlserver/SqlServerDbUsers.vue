<script setup>
import { ref, reactive, computed, nextTick, watch, onMounted, onBeforeUnmount } from 'vue'
import { S, ensureOpen, toast } from '../../../store'
import {
  apiErr, errText, qident, isSqlServerConn, maskSqlServerPassword, authLabel, copyText,
  fetchSqlServerUsers, fetchSqlServerUserDetail, fetchDatabases, fetchCurrentDatabase, switchDatabase,
  createSqlServerUser, createSqlServerWindowsLogin, alterSqlServerUser,
  createDatabaseUserMapping, alterServerRoleMember, alterDatabaseRoleMember,
  grantSqlServerPrivilege
} from './sqlserverApi'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

const SERVER_ROLES = ['sysadmin', 'securityadmin', 'serveradmin', 'setupadmin', 'processadmin', 'diskadmin', 'dbcreator', 'bulkadmin']
const DB_ROLES = ['db_owner', 'db_securityadmin', 'db_datareader', 'db_datawriter', 'db_ddladmin', 'db_backupoperator', 'db_denydatareader', 'db_denydatawriter']
const SCHEMA_PRIVS = ['SELECT', 'INSERT', 'UPDATE', 'DELETE', 'ALTER', 'EXECUTE', 'REFERENCES', 'CONTROL']
const AUTH_OPTIONS = ['SQL Server 认证', 'Windows 认证']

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

/* ---------- 数据库上下文 ---------- */
const dbs = ref([])
const curDb = ref('')
const dbLoading = ref(false)
const dbError = ref('')
const dbName = computed(() => curDb.value || (curConn.value && (curConn.value.dbname || curConn.value.database)) || 'master')

/* ---------- 列表状态 ---------- */
const roles = ref([])
const selected = ref('')
const currentCid = ref('')
const loading = ref(false)
const loadError = ref('')
const warning = ref('')
const usedFallback = ref(false)
const usersApiEmpty = ref(false)

const searchInput = ref('')
const search = ref('')
const visibleLimit = ref(50)

/* ---------- 详情状态 ---------- */
const detail = ref(null)
const detailPrivs = ref([])
const detailLoading = ref(false)
const detailError = ref('')
const detailPrivError = ref('')
const contextError = ref('')
const ctx = ref(null)
const actionMsg = ref('')
const actionBusy = ref('')

/* ---------- 权限草稿 ---------- */
const serverRoleDraft = ref([])
const dbRoleDraft = ref([])
const schemaPrivDraft = ref([])
const serverRoleSaved = ref([])
const dbRoleSaved = ref([])
const schemaPrivSaved = ref([])
const mappedUser = ref('')
const mapMsg = ref('')
const mapErr = ref('')
const mapBusy = ref(false)

const applyBusy = ref(false)
const applyErr = ref('')
const applyMsg = ref('')

/* ---------- 创建 ---------- */
const createForm = reactive({ name: '', password: '', database: '', auth: 'SQL Server 认证' })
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
const selectedAuth = computed(() => authLabel(selectedAttributes.value))
const selectedDisabled = computed(() => {
  if (ctx.value && typeof ctx.value.disabled === 'boolean') return ctx.value.disabled
  const r = selectedRole.value
  if (r && typeof r.disabled === 'boolean') return r.disabled
  return /\bDISABLED\b/i.test(selectedAttributes.value)
})
const selectedDefaultDb = computed(() => {
  if (ctx.value && ctx.value.defaultDb) return ctx.value.defaultDb
  const r = selectedRole.value
  return (r && r.defaultDb) || 'master'
})

const serverRoleOptions = computed(() => {
  const list = SERVER_ROLES.slice()
  ;(ctx.value && ctx.value.serverRoles || []).forEach(r => { if (r && !list.includes(r)) list.push(r) })
  serverRoleDraft.value.forEach(r => { if (r && !list.includes(r)) list.push(r) })
  return list
})
const dbRoleOptions = computed(() => {
  const list = DB_ROLES.slice()
  ;(ctx.value && ctx.value.dbRoles || []).forEach(r => { if (r && !list.includes(r)) list.push(r) })
  dbRoleDraft.value.forEach(r => { if (r && !list.includes(r)) list.push(r) })
  return list
})

function csvList(arr) {
  return (Array.isArray(arr) ? arr : []).join(', ')
}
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

function roleSummary(r) {
  const attr = String((r && r.attributes) || '').trim()
  const bits = []
  if (r && r.serverRoles && r.serverRoles.length) bits.push(csvList(r.serverRoles))
  else if (attr) bits.push(attr)
  else bits.push('登录名')
  if (r && r.created) bits.push('创建于 ' + r.created)
  return bits.join(' · ')
}

const filteredRoles = computed(() => {
  const kw = search.value
  if (!kw) return roles.value
  return roles.value.filter(r => {
    const hay = [r.name, r.attributes, authLabel(r.attributes), csvList(r.serverRoles), r.defaultDb, r.created, roleSummary(r)].join(' ').toLowerCase()
    return hay.includes(kw)
  })
})
const visibleRoles = computed(() => filteredRoles.value.slice(0, visibleLimit.value))
const hasMoreRoles = computed(() => filteredRoles.value.length > visibleRoles.value.length)

/* ---------- SQL 预览 ---------- */
const previewSql = computed(() => {
  const lines = []
  const formName = String(createForm.name || '').trim()
  if (formName) {
    const auth = String(createForm.auth || 'SQL Server 认证')
    if (auth === 'Windows 认证') {
      lines.push('CREATE LOGIN ' + qident(formName) + ' FROM WINDOWS;')
    } else {
      lines.push('CREATE LOGIN ' + qident(formName) + " WITH PASSWORD = N'***';")
    }
    const db = String(createForm.database || '').trim()
    if (db && db !== 'master') {
      lines.push('ALTER LOGIN ' + qident(formName) + ' WITH DEFAULT_DATABASE = ' + qident(db) + ';')
    }
  }
  if (selected.value) {
    const addedSrv = serverRoleDraft.value.filter(r => !serverRoleSaved.value.includes(r))
    const removedSrv = serverRoleSaved.value.filter(r => !serverRoleDraft.value.includes(r))
    addedSrv.forEach(r => lines.push('ALTER SERVER ROLE ' + qident(r) + ' ADD MEMBER ' + qident(selected.value) + ';'))
    removedSrv.forEach(r => lines.push('ALTER SERVER ROLE ' + qident(r) + ' DROP MEMBER ' + qident(selected.value) + ';'))
    const dbUser = String(mappedUser.value || '').trim()
    if (dbUser) {
      const addedDb = dbRoleDraft.value.filter(r => !dbRoleSaved.value.includes(r))
      const removedDb = dbRoleSaved.value.filter(r => !dbRoleDraft.value.includes(r))
      addedDb.forEach(r => lines.push('ALTER ROLE ' + qident(r) + ' ADD MEMBER ' + qident(dbUser) + ';'))
      removedDb.forEach(r => lines.push('ALTER ROLE ' + qident(r) + ' DROP MEMBER ' + qident(dbUser) + ';'))
      const addedPriv = schemaPrivDraft.value.filter(p => !schemaPrivSaved.value.includes(p))
      const removedPriv = schemaPrivSaved.value.filter(p => !schemaPrivDraft.value.includes(p))
      if (addedPriv.length) lines.push('GRANT ' + addedPriv.join(', ') + ' ON SCHEMA::' + qident('dbo') + ' TO ' + qident(dbUser) + ';')
      if (removedPriv.length) lines.push('REVOKE ' + removedPriv.join(', ') + ' ON SCHEMA::' + qident('dbo') + ' FROM ' + qident(dbUser) + ';')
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

/* ---------- 数据库列表 / 切换 ---------- */
async function loadDatabases(cid, preferred) {
  dbLoading.value = true
  dbError.value = ''
  try {
    const cur = await fetchCurrentDatabase(cid)
    if (!alive) return
    let names = []
    try {
      names = await fetchDatabases(cid)
    } catch (e) {
      dbError.value = errText(e)
    }
    if (!alive) return
    if (!names.length && cur) names = [cur]
    dbs.value = names
    if (preferred && names.includes(preferred)) {
      if (preferred !== cur) {
        try {
          await switchDatabase(cid, preferred)
          if (!alive) return
          curDb.value = preferred
        } catch (e) {
          curDb.value = cur || preferred
          dbError.value = errText(e)
        }
      } else {
        curDb.value = cur
      }
    } else {
      curDb.value = cur || (curConn.value && curConn.value.dbname) || names[0] || 'master'
    }
    if (!createForm.database) createForm.database = curDb.value
  } catch (e) {
    if (!alive) return
    dbError.value = errText(e)
    curDb.value = (curConn.value && (curConn.value.dbname || curConn.value.database)) || 'master'
    if (!dbs.value.length) dbs.value = [curDb.value]
  } finally {
    if (alive) dbLoading.value = false
  }
}

async function onDbChange(db) {
  const name = String(db || '').trim()
  if (!name || name === curDb.value) return
  const cid = currentCid.value
  if (!cid) { dbError.value = '连接尚未打开'; return }
  dbLoading.value = true
  dbError.value = ''
  try {
    await switchDatabase(cid, name)
    if (!alive) return
    curDb.value = name
    mapMsg.value = ''
    mapErr.value = ''
    applyMsg.value = ''
    applyErr.value = ''
    if (selected.value) await loadDetail(cid, selected.value)
  } catch (e) {
    if (!alive) return
    dbError.value = errText(e)
    toast('切换数据库失败：' + dbError.value, 'i-x')
  } finally {
    if (alive) dbLoading.value = false
  }
}

/* ---------- 详情 ---------- */
function resetDrafts() {
  serverRoleDraft.value = []
  dbRoleDraft.value = []
  schemaPrivDraft.value = []
  serverRoleSaved.value = []
  dbRoleSaved.value = []
  schemaPrivSaved.value = []
  mappedUser.value = ''
  mapMsg.value = ''
  mapErr.value = ''
}

function applyContext(c) {
  ctx.value = c || null
  const sr = (c && Array.isArray(c.serverRoles)) ? c.serverRoles.slice() : []
  const dr = (c && Array.isArray(c.dbRoles)) ? c.dbRoles.slice() : []
  const sp = (c && Array.isArray(c.schemaPrivs)) ? c.schemaPrivs.map(p => String(p.privilege || '').toUpperCase()).filter(Boolean) : []
  serverRoleSaved.value = sr.slice()
  serverRoleDraft.value = sr.slice()
  dbRoleSaved.value = dr.slice()
  dbRoleDraft.value = dr.slice()
  schemaPrivSaved.value = sp.slice()
  schemaPrivDraft.value = sp.slice()
  mappedUser.value = (c && c.dbUser) ? String(c.dbUser) : ''
}

function resetDetail() {
  detail.value = null
  detailPrivs.value = []
  detailError.value = ''
  detailPrivError.value = ''
  contextError.value = ''
  ctx.value = null
  detailLoading.value = false
  resetDrafts()
}

async function loadDetail(cidArg, nameArg) {
  const cid = cidArg || currentCid.value
  const name = nameArg || selected.value
  if (!cid || !name) { resetDetail(); return }
  const seq = ++detailSeq
  detailLoading.value = true
  detailError.value = ''
  detailPrivError.value = ''
  contextError.value = ''
  applyErr.value = ''
  applyMsg.value = ''
  mapMsg.value = ''
  mapErr.value = ''
  try {
    const res = await fetchSqlServerUserDetail(cid, name, { schema: 'dbo' })
    if (!alive || seq !== detailSeq) return
    detail.value = res.detail
    detailPrivs.value = res.privileges || []
    detailError.value = res.detailError || ''
    detailPrivError.value = res.privError || ''
    contextError.value = res.contextError || ''
    applyContext(res.context)
  } catch (e) {
    if (!alive || seq !== detailSeq) return
    detail.value = null
    detailPrivs.value = []
    detailError.value = errText(e)
    contextError.value = ''
    applyContext(null)
  } finally {
    if (alive && seq === detailSeq) detailLoading.value = false
  }
}

function selectRole(name) {
  if (!name) return
  selected.value = name
  actionMsg.value = ''
  detail.value = null
  detailPrivs.value = []
  detailError.value = ''
  detailPrivError.value = ''
  contextError.value = ''
  resetDrafts()
  loadDetail(currentCid.value, name)
}

/* ---------- 加载列表 ---------- */
async function loadAll(opts) {
  opts = opts || {}
  const seq = ++reqSeq
  loadError.value = ''
  warning.value = ''
  usedFallback.value = false
  usersApiEmpty.value = false
  if (!opts.keepMsg) {
    actionMsg.value = ''
    applyMsg.value = ''
    applyErr.value = ''
    mapMsg.value = ''
    mapErr.value = ''
  }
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
    if (!dbs.value.length || opts.reloadDb) {
      await loadDatabases(cid, opts.preferredDb)
      if (!alive || seq !== reqSeq) return
    }
    const data = await fetchSqlServerUsers(cid)
    if (!alive || seq !== reqSeq) return
    roles.value = data.roles || []
    const warns = (data.warnings || []).slice()
    if (dbError.value) warns.push('数据库列表：' + dbError.value)
    warning.value = warns.join('；')
    usedFallback.value = !!data.usedFallback
    usersApiEmpty.value = !!data.usersApiEmpty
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
  actionMsg.value = ''
  applyErr.value = ''
  applyMsg.value = ''
  mapMsg.value = ''
  mapErr.value = ''
  loadAll({ reloadDb: true })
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
  dbs.value = []
  curDb.value = ''
  dbError.value = ''
  createForm.database = ''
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
  const auth = String(createForm.auth || 'SQL Server 认证')
  const pwd = String(createForm.password || '')
  const wantDb = String(createForm.database || '').trim()
  if (!name) { createErr.value = '请输入登录名'; toast('请输入登录名', 'i-x'); return }
  if (auth === 'Windows 认证') {
    if (!/^[^\s]{1,128}$/.test(name)) { createErr.value = '请输入有效的 Windows 登录名'; return }
  } else if (!/^[A-Za-z][A-Za-z0-9_$#.-]{0,63}$/.test(name)) {
    createErr.value = '登录名仅支持字母开头，包含字母/数字/_$#.- 等'
    toast(createErr.value, 'i-x')
    return
  }
  if (auth !== 'Windows 认证' && (!pwd || pwd.length < 4)) {
    createErr.value = '口令至少 4 位'
    toast(createErr.value, 'i-x')
    return
  }
  const c = curConn.value
  if (!c) { createErr.value = '未选择 SQL Server 连接'; return }
  createBusy.value = true
  const applied = []
  let extraErr = ''
  try {
    const cid = currentCid.value || await ensureOpen(c)
    if (!alive) return
    currentCid.value = cid
    let j
    if (auth === 'Windows 认证') {
      const jr = await createSqlServerWindowsLogin(cid, name)
      j = { ok: true, sql: 'CREATE LOGIN ' + qident(name) + ' FROM WINDOWS' }
      if (jr && jr.sql) j.sql = jr.sql
    } else {
      j = await createSqlServerUser(cid, name, pwd)
      if (!j || j.ok !== true) throw new Error(apiErr(j, '创建登录失败'))
      if (j.sql) applied.push(maskSql(j.sql))
    }
    if (wantDb && wantDb !== 'master') {
      try {
        const j2 = await alterSqlServerUser(cid, name, { attributes: 'WITH DEFAULT_DATABASE = ' + qident(wantDb) })
        if (!j2 || j2.ok !== true) throw new Error(apiErr(j2, '设置默认库失败'))
        if (j2.sql) applied.push(maskSql(j2.sql))
      } catch (e2) {
        extraErr = errText(e2)
      }
    }
    createMsg.value = '创建成功' + (applied.length ? '：' + applied.join('；') : '')
    if (extraErr) createErr.value = extraErr
    createForm.name = ''
    createForm.password = ''
    createForm.auth = 'SQL Server 认证'
    selected.value = name
    toast(extraErr ? '已创建登录名：' + name + '（默认库设置失败）' : '已创建登录名：' + name, extraErr ? 'i-x' : 'i-check')
    await loadAll({ keepMsg: true })
  } catch (e) {
    if (!alive) return
    createErr.value = errText(e)
    toast('创建登录名失败：' + createErr.value, 'i-x')
  } finally {
    if (alive) createBusy.value = false
  }
}

/* ---------- 应用权限 ---------- */
function sameSet(a, b) {
  const sa = new Set(a || [])
  const sb = new Set(b || [])
  if (sa.size !== sb.size) return false
  for (const x of sa) if (!sb.has(x)) return false
  return true
}
function diffSet(after, before) {
  const beforeSet = new Set(before || [])
  const afterSet = new Set(after || [])
  return {
    added: (after || []).filter(x => !beforeSet.has(x)),
    removed: (before || []).filter(x => !afterSet.has(x))
  }
}

async function applyPermissions() {
  if (applyBusy.value) return
  applyErr.value = ''
  applyMsg.value = ''
  const cid = currentCid.value
  const login = selected.value
  if (!cid || !login) { applyErr.value = '连接尚未打开'; return }
  if (selectedProtected.value) { applyErr.value = '当前连接账号 / 系统登录名受保护，不可在此应用权限变更'; return }
  const srvDiff = diffSet(serverRoleDraft.value, serverRoleSaved.value)
  const dbDiff = diffSet(dbRoleDraft.value, dbRoleSaved.value)
  const privDiff = diffSet(schemaPrivDraft.value, schemaPrivSaved.value)
  const dbUser = String(mappedUser.value || '').trim()
  const needDbUser = dbDiff.added.length || dbDiff.removed.length || privDiff.added.length || privDiff.removed.length
  if (needDbUser && !dbUser) {
    applyErr.value = '当前数据库尚未设置数据库用户映射；请先填写数据库用户名并点击「建立映射」'
    return
  }
  if (needDbUser && (!ctx.value || !ctx.value.dbUser) && dbUser) {
    applyErr.value = '当前数据库尚未建立该登录名的数据库用户映射；请先点击「建立映射」'
    return
  }
  const srvChanges = srvDiff.added.length + srvDiff.removed.length
  const dbChanges = dbDiff.added.length + dbDiff.removed.length
  const privChanges = privDiff.added.length + privDiff.removed.length
  if (!srvChanges && !dbChanges && !privChanges) {
    applyMsg.value = '没有待应用的权限变更'
    return
  }
  applyBusy.value = true
  const done = []
  let failure = ''
  try {
    for (const r of srvDiff.added) {
      const j = await alterServerRoleMember(cid, login, r, true)
      done.push((j && j.sql) || ('ALTER SERVER ROLE ' + qident(r) + ' ADD MEMBER ' + qident(login)))
    }
    for (const r of srvDiff.removed) {
      const j = await alterServerRoleMember(cid, login, r, false)
      done.push('ALTER SERVER ROLE ' + qident(r) + ' DROP MEMBER ' + qident(login))
    }
    for (const r of dbDiff.added) {
      await alterDatabaseRoleMember(cid, dbUser, r, true)
      done.push('ALTER ROLE ' + qident(r) + ' ADD MEMBER ' + qident(dbUser))
    }
    for (const r of dbDiff.removed) {
      await alterDatabaseRoleMember(cid, dbUser, r, false)
      done.push('ALTER ROLE ' + qident(r) + ' DROP MEMBER ' + qident(dbUser))
    }
    const schemaObj = 'SCHEMA::' + qident('dbo')
    if (privDiff.added.length) {
      const j = await grantSqlServerPrivilege(cid, dbUser, privDiff.added.join(', '), schemaObj, false)
      if (!j || j.ok !== true) throw new Error(apiErr(j, 'GRANT 失败'))
      done.push(j.sql || ('GRANT ' + privDiff.added.join(', ') + ' ON ' + schemaObj + ' TO ' + qident(dbUser)))
    }
    if (privDiff.removed.length) {
      const j = await grantSqlServerPrivilege(cid, dbUser, privDiff.removed.join(', '), schemaObj, true)
      if (!j || j.ok !== true) throw new Error(apiErr(j, 'REVOKE 失败'))
      done.push(j.sql || ('REVOKE ' + privDiff.removed.join(', ') + ' ON ' + schemaObj + ' FROM ' + qident(dbUser)))
    }
  } catch (e) {
    failure = errText(e)
  }
  applyBusy.value = false
  if (failure) {
    const partialMsg = done.length ? ('部分已执行：\n' + done.map(s => s.replace(/;\s*$/, '') + ';').join('\n')) : ''
    if (done.length) await loadAll({ keepMsg: true })
    applyErr.value = failure
    if (partialMsg) applyMsg.value = partialMsg
    toast('应用权限失败：' + failure, 'i-x')
  } else {
    await loadAll({ keepMsg: true })
    applyMsg.value = '已执行：\n' + done.map(s => s.replace(/;\s*$/, '') + ';').join('\n')
    toast('权限变更已应用')
  }
}

/* ---------- 建立数据库用户映射 ---------- */
async function createMapping() {
  if (mapBusy.value) return
  mapErr.value = ''
  mapMsg.value = ''
  const cid = currentCid.value
  const login = selected.value
  if (!cid || !login) { mapErr.value = '连接尚未打开'; return }
  const dbUser = String(mappedUser.value || '').trim() || login
  if (!dbUser) { mapErr.value = '请输入数据库用户名'; return }
  mapBusy.value = true
  try {
    await createDatabaseUserMapping(cid, dbUser, login)
    mappedUser.value = dbUser
    toast('已创建数据库用户映射：' + dbUser)
    await loadDetail(cid, login)
    mapMsg.value = '已创建数据库用户映射：' + dbUser + ' FOR LOGIN ' + login
  } catch (e) {
    if (!alive) return
    mapErr.value = errText(e)
    toast('建立映射失败：' + mapErr.value, 'i-x')
  } finally {
    if (alive) mapBusy.value = false
  }
}

/* ---------- 禁用 / 启用登录 ---------- */
async function toggleLoginDisabled() {
  if (actionBusy.value) return
  const cid = currentCid.value
  const name = selected.value
  if (!cid || !name) { actionMsg.value = '连接尚未打开'; return }
  if (selectedProtected.value) {
    actionMsg.value = '当前连接账号 / 系统登录名不可在此禁用或启用'
    return
  }
  actionBusy.value = 'toggle'
  actionMsg.value = ''
  applyErr.value = ''
  const makeDisabled = !selectedDisabled.value
  const attrText = makeDisabled ? 'DISABLE' : 'ENABLE'
  try {
    const j = await alterSqlServerUser(cid, name, { attributes: attrText })
    if (!j || j.ok !== true) throw new Error(apiErr(j, '修改登录名属性失败'))
    const sql = j.sql || ('ALTER LOGIN ' + qident(name) + ' ' + attrText)
    toast((makeDisabled ? '已禁用登录名：' : '已启用登录名：') + name)
    await loadAll({ keepMsg: true })
    actionMsg.value = '已执行：' + sql
  } catch (e) {
    if (!alive) return
    actionMsg.value = errText(e)
    toast('修改登录状态失败：' + actionMsg.value, 'i-x')
  } finally {
    if (alive) actionBusy.value = ''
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
    await loadAll({ keepMsg: true })
  } catch (e) {
    if (!alive) return
    delModal.error = errText(e)
    toast('删除失败：' + delModal.error, 'i-x')
  } finally {
    if (alive) delBusy.value = false
  }
}

async function copyPreview() {
  const ok = await copyText(previewSql.value)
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
    currentCid.value = ''
    dbs.value = []
    curDb.value = ''
    createForm.database = ''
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
          <span class="muted mono du-api">/api/meta/users · user_details · privileges · grant · /api/create/user · /api/user/alter</span>
          <span class="spacer"></span>
          <label class="field du-conn-field">连接
            <select class="inp" :value="selectedConnId" :disabled="loading || !conns.length" @change="onConnChange($event.target.value)">
              <option v-for="c in conns" :key="c.id" :value="c.id">{{ c.name }} · SQL Server</option>
            </select>
          </label>
          <label class="field du-conn-field">数据库
            <select class="inp du-db-sel" :value="curDb" :disabled="loading || dbLoading || !dbs.length" @change="onDbChange($event.target.value)">
              <option v-if="!dbs.length" value="">{{ dbLoading ? '加载中…' : (curDb || '—') }}</option>
              <option v-for="d in dbs" :key="d" :value="d">{{ d }}</option>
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
              <span>SQL Server 登录名</span>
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
                    <input :value="searchInput" type="text" placeholder="搜索登录名 / 认证 / 服务器角色…" aria-label="搜索登录名"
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
                  <span>{{ usersApiEmpty ? '后端 /api/meta/users 返回空数组，且 /api/meta/user_details 也没有返回登录名。' : '后端 /api/meta/users 与 /api/meta/user_details 均返回空列表。' }}</span>
                </div>
                <div v-else-if="!filteredRoles.length" class="du-empty">
                  <svg class="ic"><use href="#i-search"/></svg>
                  <b>没有匹配的登录名</b>
                  <span>尝试更换关键词，或 <button class="du-link" type="button" @click="clearSearch">清除搜索</button>。</span>
                </div>
                <template v-else>
                  <div class="du-list-wrap">
                    <table class="mini du-list-table">
                      <thead><tr><th>登录名 / 认证</th><th>服务器角色</th><th>状态</th><th></th></tr></thead>
                      <tbody>
                        <tr v-for="r in visibleRoles" :key="r.name" :class="{ 'du-row-on': r.name === selected }">
                          <td>
                            <div class="mono">{{ r.name }}
                              <span v-if="isProtectedRole(r)" class="badge n" title="当前连接账号或系统登录名">系统账号</span>
                            </div>
                            <div class="du-cell-sub du-wrap">{{ authLabel(r.attributes) }}<template v-if="r.created"> · 创建于 {{ r.created }}</template></div>
                          </td>
                          <td class="mono dim du-wrap du-roles-cell" :title="roleSummary(r)">{{ csvList(r.serverRoles) || '—' }}</td>
                          <td><span class="badge" :class="r.disabled ? 'n' : 'g'">{{ r.disabled ? '禁用' : '启用' }}</span></td>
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
                  <div class="du-sec-t">新建登录名</div>
                  <div class="du-form plan-form">
                    <label class="field">登录名
                      <input class="inp mono" type="text" placeholder="app_ro" v-model="createForm.name"
                             :disabled="createBusy" autocomplete="off" @keyup.enter="doCreate">
                    </label>
                    <label class="field">口令
                      <input class="inp" type="password" placeholder="••••••" v-model="createForm.password"
                             :disabled="createBusy || createForm.auth === 'Windows 认证'" @keyup.enter="doCreate">
                    </label>
                    <label class="field">默认库
                      <select class="inp" v-model="createForm.database" :disabled="createBusy">
                        <option v-if="!dbs.length" value="">{{ dbName }}</option>
                        <option v-for="d in dbs" :key="d" :value="d">{{ d }}</option>
                      </select>
                    </label>
                    <label class="field">认证
                      <select class="inp" v-model="createForm.auth" :disabled="createBusy">
                        <option v-for="a in AUTH_OPTIONS" :key="a" :value="a">{{ a }}</option>
                      </select>
                    </label>
                    <button class="btn run" type="button" :disabled="createBusy" @click="doCreate">
                      <svg class="ic"><use href="#i-plus-tab"/></svg>{{ createBusy ? '创建中…' : '创建登录名' }}
                    </button>
                  </div>
                  <div class="du-note du-form-note">
                    SQL Server → <span class="mono">CREATE LOGIN</span>（Windows 认证为 <span class="mono">FROM WINDOWS</span>）；登录名没有 <span class="mono">@host</span> 概念（host 留空）。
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
              <span>登录详情 · <span class="mono">{{ selected || '—' }}</span></span>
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
                <span>在左侧列表点击「详情」查看登录名属性、服务器角色与数据库权限。</span>
              </div>
              <div v-else-if="detailLoading" class="du-empty">
                <span class="spin"></span><span>读取登录名详情中…</span>
              </div>
              <template v-else>
                <div v-if="detailError" class="du-error">{{ detailError }}</div>
                <div v-if="contextError" class="du-warn">登录名上下文读取失败：{{ contextError }}</div>

                <div class="du-sec">
                  <div class="du-sec-t">登录名属性（ALTER LOGIN）</div>
                  <dl class="du-info">
                    <dt>名称</dt><dd class="mono">{{ selectedDetail && selectedDetail.name || selected }}</dd>
                    <dt>类型 / 属性</dt><dd class="mono">{{ selectedAttributes || '—' }}</dd>
                    <dt>认证方式</dt><dd class="mono">{{ selectedAuth }}</dd>
                    <dt>默认库</dt><dd class="mono">{{ selectedDefaultDb }}</dd>
                    <dt>创建时间</dt><dd class="mono">{{ selectedCreated || '—' }}</dd>
                    <dt>主机 / 域</dt><dd class="mono">{{ selectedHost || '—（SQL Server 无 @host）' }}</dd>
                    <dt>状态</dt><dd><span class="badge" :class="selectedDisabled ? 'n' : 'g'">{{ selectedDisabled ? '禁用' : '启用' }}</span></dd>
                  </dl>
                  <div v-if="selectedProtected" class="du-note du-attr-note">
                    当前连接账号 / 系统登录名受保护，不允许在此禁用、启用、改口令或删除。
                  </div>
                </div>

                <div class="du-sec">
                  <div class="du-sec-head">
                    <div class="du-sec-t">服务器角色</div>
                    <span class="muted du-count">{{ serverRoleDraft.length }} 项</span>
                  </div>
                  <div class="du-checks">
                    <label v-for="role in serverRoleOptions" :key="role">
                      <input type="checkbox" :value="role" v-model="serverRoleDraft"
                             :disabled="applyBusy || detailLoading || selectedProtected">
                      <span class="mono">{{ role }}</span>
                    </label>
                  </div>
                </div>

                <div class="du-sec">
                  <div class="du-sec-head">
                    <div class="du-sec-t">数据库映射</div>
                    <span class="muted du-count">当前库 {{ dbName }}</span>
                  </div>
                  <div class="du-form du-map-form">
                    <label class="field">数据库
                      <select class="inp" :value="curDb" :disabled="dbLoading || applyBusy || mapBusy" @change="onDbChange($event.target.value)">
                        <option v-for="d in (dbs.length ? dbs : [dbName])" :key="d" :value="d">{{ d }}</option>
                      </select>
                    </label>
                    <label class="field">数据库用户
                      <input class="inp mono" type="text" v-model="mappedUser"
                             :placeholder="ctx && ctx.dbUser ? '' : '未映射（输入数据库用户名）'"
                             :disabled="applyBusy || mapBusy || selectedProtected">
                    </label>
                    <button class="btn ghost du-mini-btn du-map-btn" type="button"
                            :disabled="mapBusy || applyBusy || selectedProtected || (ctx && !!ctx.dbUser)"
                            :title="ctx && ctx.dbUser ? '该登录名在当前数据库已有映射' : ''"
                            @click="createMapping">
                      <svg class="ic"><use href="#i-plus-tab"/></svg>{{ mapBusy ? '创建中…' : '建立映射' }}
                    </button>
                  </div>
                  <div class="du-note du-form-note">
                    数据库权限授予数据库用户；当前映射：<span class="mono">{{ (ctx && ctx.dbUser) || '未映射' }}</span>
                    <span v-if="ctx && ctx.dbUsers && ctx.dbUsers.length > 1">（候选：{{ csvList(ctx.dbUsers) }}）</span>。
                  </div>
                  <div v-if="mapMsg" class="du-ok">{{ mapMsg }}</div>
                  <div v-if="mapErr" class="du-error">{{ mapErr }}</div>
                </div>

                <div class="du-sec">
                  <div class="du-sec-head">
                    <div class="du-sec-t">数据库角色（{{ dbName }}）</div>
                    <span class="muted du-count">{{ dbRoleDraft.length }} 项</span>
                  </div>
                  <div class="du-checks">
                    <label v-for="role in dbRoleOptions" :key="role">
                      <input type="checkbox" :value="role" v-model="dbRoleDraft"
                             :disabled="applyBusy || detailLoading || selectedProtected || !mappedUser">
                      <span class="mono">{{ role }}</span>
                    </label>
                  </div>
                  <div v-if="!mappedUser" class="du-note du-attr-note">当前数据库尚未建立登录名映射，数据库角色不可编辑；请先建立映射。</div>
                </div>

                <div class="du-sec">
                  <div class="du-sec-head">
                    <div class="du-sec-t">架构权限（dbo）</div>
                    <span class="muted du-count">{{ schemaPrivDraft.length }} 项</span>
                  </div>
                  <div class="du-checks">
                    <label v-for="p in SCHEMA_PRIVS" :key="p">
                      <input type="checkbox" :value="p" v-model="schemaPrivDraft"
                             :disabled="applyBusy || detailLoading || selectedProtected || !mappedUser">
                      <span class="mono">{{ p }}</span>
                    </label>
                  </div>
                  <div v-if="!mappedUser" class="du-note du-attr-note">当前数据库尚未建立登录名映射，架构权限不可编辑；请先建立映射。</div>
                </div>

                <div class="du-sec">
                  <div class="du-sec-head">
                    <div class="du-sec-t">权限明细（{{ dbName }}）</div>
                    <span class="muted du-count">/api/meta/privileges · {{ detailPrivs.length }} 条授权</span>
                  </div>
                  <div v-if="detailPrivError" class="du-error">{{ detailPrivError }}</div>
                  <div v-if="usedFallback" class="du-note">
                    后端 <span class="mono">/api/meta/users</span> 对 SQL Server 返回空列表，左侧登录名来自真实
                    <span class="mono">/api/meta/user_details</span>（登录名类型与创建时间）。
                  </div>
                  <div v-if="!detailPrivs.length && !detailPrivError" class="du-note">
                    当前数据库用户 <span class="mono">{{ (ctx && ctx.dbUser) || selected }}</span> 在 {{ dbName }} 中没有显式数据库权限。
                    SQL Server 的数据库权限授予数据库用户（dbo / public 等），此处按登录名映射的数据库用户读取。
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
                  <button class="btn run" type="button" :disabled="applyBusy || detailLoading || selectedProtected"
                          :title="selectedProtected ? '当前连接账号 / 系统登录名不可在此应用权限' : ''"
                          @click="applyPermissions">
                    <svg class="ic"><use href="#i-check"/></svg>{{ applyBusy ? '应用中…' : '应用权限' }}
                  </button>
                  <button class="btn ghost" type="button"
                          :disabled="!selected || detailLoading || selectedProtected"
                          :title="selectedProtected ? '当前连接账号 / 系统登录名不可在此修改口令' : ''"
                          @click="openPwdModal">改口令</button>
                  <button class="btn ghost" type="button"
                          :disabled="!selected || detailLoading || selectedProtected || !!actionBusy"
                          :title="selectedProtected ? '当前连接账号 / 系统登录名不可在此禁用或启用' : (selectedDisabled ? '当前为禁用，点击启用' : '当前为启用，点击禁用')"
                          @click="toggleLoginDisabled">{{ actionBusy === 'toggle' ? '应用中…' : '禁用 / 启用登录' }}</button>
                  <button class="btn ghost" type="button"
                          :disabled="!selected || detailLoading || selectedProtected"
                          :title="selectedProtected ? '当前连接账号 / 系统登录名不可在此删除' : ''"
                          @click="openDeleteConfirm">删除登录名</button>
                  <span class="spacer"></span>
                </div>
                <div v-if="applyMsg" class="du-ok">{{ applyMsg }}</div>
                <div v-if="applyErr" class="du-error">{{ applyErr }}</div>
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
.du-conn-field select { width: 190px; height: 28px; }
.du-db-sel { width: 150px !important; }
.du-tools { display: flex; align-items: center; gap: 6px; margin-bottom: 8px; flex-wrap: wrap; }
.du-search { flex: 1; min-width: 140px; display: flex; align-items: center; gap: 6px; height: 28px; padding: 0 8px; border: 1px solid var(--border); border-radius: var(--r-sm); background: var(--bg); color: var(--fg-muted); }
.du-search input { flex: 1; min-width: 0; border: 0; outline: 0; background: transparent; color: var(--fg); height: 26px; padding: 0; font-size: 12px; }
.du-search .ic { width: 14px; height: 14px; }
.du-count { font-size: 11px; color: var(--fg-dim); white-space: nowrap; }
.du-mini-btn { height: 24px; padding: 0 7px; font-size: 11.5px; }
.du-refreshing { display: inline-flex; align-items: center; gap: 5px; font-size: 11.5px; color: var(--fg-dim); }
.du-list-wrap { overflow-x: auto; }
.du-list-table { min-width: 420px; }
.du-roles-cell { font-size: 11px; max-width: 190px; white-space: normal; word-break: break-word; }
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
.du-sec { margin-bottom: 12px; }
.du-info { display: grid; grid-template-columns: 92px minmax(0, 1fr); gap: 4px 10px; margin: 0 0 8px; font-size: 12px; }
.du-info dt { color: var(--fg-dim); }
.du-info dd { margin: 0; word-break: break-word; }
.du-actions { display: flex; gap: 6px; flex-wrap: wrap; align-items: center; padding-top: 12px; border-top: 1px solid var(--border-soft); margin-top: 14px; }
.plan-form { grid-template-columns: repeat(auto-fit, minmax(130px, 1fr)); }
.du-map-form { grid-template-columns: repeat(auto-fit, minmax(150px, 1fr)); }
.du-map-btn { height: 28px !important; }
.du-sql { margin: 0; white-space: pre-wrap; word-break: break-word; font-size: 11.5px; background: var(--bg); border: 1px solid var(--border-soft); border-radius: 8px; padding: 8px; font-family: var(--font-mono); max-height: 420px; overflow: auto; max-width: 100%; }
.btn.danger { background: var(--danger); color: #fff; border-color: transparent; font-weight: 600; }
.btn.danger:hover { filter: brightness(1.06); }
.du-rot { animation: du-spin .8s linear infinite; }
@keyframes du-spin { to { transform: rotate(360deg); } }

@media (max-width: 760px) {
  .du-head { align-items: flex-start; }
  .du-conn-field { width: 100%; }
  .du-conn-field select { flex: 1; width: auto; min-width: 0; }
  .du-actions .btn { flex: 1 1 auto; justify-content: center; }
  .plan-form { grid-template-columns: 1fr; }
  .du-map-form { grid-template-columns: 1fr; }
  .du-info { grid-template-columns: 76px minmax(0, 1fr); }
}
</style>
