<script setup>
import { ref, reactive, computed, watch, nextTick, onMounted, onBeforeUnmount } from 'vue'
import { S, ensureOpen, toast } from '../../../store'
import {
  errText, apiErr, isOracleConn, oracleConnections, findOracleConn, upperName, oident,
  oracleCreateUserSql, oracleAlterUserSql, oracleSystemGrantSql, oracleRoleGrantSql,
  oracleObjectGrantSql, maskSqlSecrets, copyText, validateOracleUsername,
  validateOraclePassword, normalizeQuota, isValidQuota, formatQuotaBytes,
  normalizeAccountStatusKey, accountStatusClause,
  fetchUsers, fetchUserDetails, createUser, alterUser, querySql,
  fetchOracleUserCatalog, fetchOracleUserQuotas, fetchOracleProfiles, fetchOracleUserPrivileges,
  fetchTablespaces
} from './oracleApi'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

const SYSTEM_USERS = new Set([
  'SYS', 'SYSTEM', 'DBSNMP', 'OUTLN', 'XDB', 'WMSYS', 'MDSYS', 'CTXSYS', 'ORDSYS',
  'ORDDATA', 'OLAPSYS', 'DVSYS', 'DVF', 'LBACSYS', 'AUDSYS', 'OJVMSYS', 'APPQOSSYS',
  'DBSFWUSER', 'ANONYMOUS', 'GSMADMIN_INTERNAL', 'GSMCATUSER', 'GSMUSER', 'MDDATA',
  'DIP', 'EXFSYS', 'SI_INFORMTN_SCHEMA', 'ORACLE_OCM', 'REMOTE_SCHEDULER_AGENT',
  'SYSBACKUP', 'SYSDG', 'SYSKM', 'SYSRAC', 'GGSYS', 'XS$NULL'
])

const SYS_PRIV_ORDER = [
  'CREATE SESSION', 'CREATE TABLE', 'CREATE VIEW', 'CREATE SEQUENCE',
  'CREATE PROCEDURE', 'CREATE TRIGGER', 'CREATE ANY TABLE', 'DROP ANY TABLE',
  'UNLIMITED TABLESPACE', 'ALTER SYSTEM', 'SELECT ANY DICTIONARY'
]
const ROLE_ORDER = ['CONNECT', 'RESOURCE', 'DBA', 'SELECT_CATALOG_ROLE', 'EXP_FULL_DATABASE']
const OBJ_PRIV_ORDER = ['SELECT', 'INSERT', 'UPDATE', 'DELETE', 'EXECUTE']
const STATUS_OPTIONS = ['OPEN', 'LOCKED', 'EXPIRED', 'PASSWORD EXPIRED']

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
let privSeq = 0
let searchTimer = null

const usersRaw = ref([])
const detailsRaw = ref([])
const catalogMap = ref({})
const quotaMap = ref({})
const profiles = ref(['DEFAULT'])
const tablespaces = ref([])
const currentCid = ref('')
const loading = ref(false)
const listError = ref('')
const metaWarn = ref('')
const detailWarn = ref('')
const lastSql = ref('')

const searchInput = ref('')
const searchQ = ref('')
const renderLimit = ref(100)
const selectedName = ref('')
const privLoading = ref(false)
const actionBusy = ref('')
const actionError = ref('')
const actionMsg = ref('')
const privErrors = reactive({ sys: '', roles: '', objects: '' })

const realSys = ref([])
const realRoles = ref([])
const realObjects = ref([])
const draftSys = reactive({})
const draftRoles = reactive({})
const draftObj = reactive({})
const extraObjectKeys = ref([])
const accountDraft = reactive({ status: 'OPEN', profile: 'DEFAULT', quota: '' })
const initialAccount = reactive({ status: 'OPEN', profile: 'DEFAULT', quota: '' })
const objAdd = reactive({ owner: '', table: '', privilege: 'SELECT' })

const createForm = reactive({ name: '', password: '', defaultTablespace: '', quota: '100M' })
const createError = ref('')
const createMsg = ref('')
const createBusy = ref(false)

const pwdInput = ref(null)
const pwdModal = reactive({ open: false, user: '', password: '', confirm: '', error: '' })
const pwdBusy = ref(false)
const delModal = reactive({ open: false, user: '', error: '', busy: false })

function clearObj(o) {
  Object.keys(o).forEach(k => { delete o[k] })
}

/* ---------- 派生数据 ---------- */
const detailsMap = computed(() => {
  const map = {}
  for (const d of detailsRaw.value) {
    if (!d) continue
    const nm = upperName(d.name || d.user || '')
    if (!nm) continue
    map[nm] = d
  }
  return map
})

const normalizedUsers = computed(() => {
  const dm = detailsMap.value
  const cat = catalogMap.value
  const qm = quotaMap.value
  return usersRaw.value.map(u => {
    const name = upperName(u && (u.user || u.name || u.username))
    const d = dm[name] || {}
    const c = cat[name] || {}
    const status = String((u && u.privileges) || c.account_status || d.attributes || '').trim() || '—'
    const attributes = String(d.attributes || c.account_status || (u && u.privileges) || '')
    const created = String(d.created || '')
    const defaultTablespace = upperName(c.default_tablespace)
    const temporaryTablespace = upperName(c.temporary_tablespace)
    const profile = upperName(c.profile)
    const quotas = qm[name] || {}
    let quotaRaw
    if (defaultTablespace && quotas[defaultTablespace] !== undefined) quotaRaw = quotas[defaultTablespace]
    else if (!defaultTablespace) {
      const firstKey = Object.keys(quotas)[0]
      if (firstKey) quotaRaw = quotas[firstKey]
    }
    const quotaText = quotaRaw !== undefined ? formatQuotaBytes(quotaRaw) : ''
    return {
      name,
      host: String((u && u.host) || d.host || ''),
      status,
      attributes,
      created,
      defaultTablespace,
      temporaryTablespace,
      profile,
      quotaText,
      quotaMap: quotas,
      subtitle: 'TABLESPACE ' + (defaultTablespace || '—') + ' · TEMP ' +
        (temporaryTablespace || '—') + ' · QUOTA ' + (quotaText || '—'),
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
    const hay = [
      u.name, u.status, u.created, u.host, u.attributes,
      u.defaultTablespace, u.temporaryTablespace, u.profile, u.quotaText, u.subtitle
    ].join(' ').toLowerCase()
    return hay.includes(q)
  })
})
const visibleUsers = computed(() => filteredUsers.value.slice(0, renderLimit.value))

const selectedUser = computed(() =>
  normalizedUsers.value.find(u => u.name === selectedName.value) || null
)
const protectedSelected = computed(() =>
  !!selectedUser.value && isProtectedName(selectedUser.value.name)
)

function isProtectedName(name) {
  const n = upperName(name)
  if (!n) return true
  if (SYSTEM_USERS.has(n)) return true
  const cu = upperName(curConn.value && curConn.value.user)
  return !!cu && n === cu
}

/* ---------- 权限派生与草稿 ---------- */
const realSysSet = computed(() => {
  const set = new Set()
  for (const x of realSys.value) {
    const p = String(x && x.privilege || '').trim().toUpperCase()
    if (p) set.add(p)
  }
  return set
})
const realRoleSet = computed(() => {
  const set = new Set()
  for (const x of realRoles.value) {
    const r = upperName(x && x.role)
    if (r) set.add(r)
  }
  return set
})
const realObjectMap = computed(() => {
  const map = {}
  for (const x of realObjects.value) {
    const owner = upperName(x && x.owner)
    const table = String(x && x.table || '').trim()
    if (!owner || !table) continue
    const key = owner + '.' + table
    if (!map[key]) map[key] = { owner, table, privs: new Set(), grantable: '' }
    const p = String(x && x.privilege || '').trim().toUpperCase()
    if (p) map[key].privs.add(p)
    if (x && x.grantable) map[key].grantable = String(x.grantable)
  }
  return map
})

const sysItems = computed(() => {
  const set = new Set(SYS_PRIV_ORDER)
  realSysSet.value.forEach(p => set.add(p))
  const ordered = SYS_PRIV_ORDER.filter(p => set.has(p))
  const extra = Array.from(set).filter(p => !SYS_PRIV_ORDER.includes(p)).sort()
  return ordered.concat(extra)
})
const roleItems = computed(() => {
  const set = new Set(ROLE_ORDER)
  realRoleSet.value.forEach(r => set.add(r))
  const ordered = ROLE_ORDER.filter(r => set.has(r))
  const extra = Array.from(set).filter(r => !ROLE_ORDER.includes(r)).sort()
  return ordered.concat(extra)
})
const objectKeys = computed(() => {
  const set = new Set(Object.keys(realObjectMap.value))
  for (const k of extraObjectKeys.value) set.add(k)
  for (const k of Object.keys(draftObj)) if (!set.has(k)) set.add(k)
  return Array.from(set).sort()
})
function objectPrivItems(key) {
  const set = new Set(OBJ_PRIV_ORDER)
  const rm = realObjectMap.value[key]
  if (rm && rm.privs) rm.privs.forEach(p => set.add(p))
  const draft = draftObj[key] || {}
  for (const p of Object.keys(draft)) {
    if (draft[p]) set.add(p)
  }
  const ordered = OBJ_PRIV_ORDER.filter(p => set.has(p))
  const extra = Array.from(set).filter(p => !OBJ_PRIV_ORDER.includes(p)).sort()
  return ordered.concat(extra)
}

const selectedDefaultTs = computed(() => (selectedUser.value && selectedUser.value.defaultTablespace) || '')
const selectedActualQuotaRaw = computed(() => {
  const u = selectedUser.value
  if (!u) return undefined
  const q = u.quotaMap || {}
  if (u.defaultTablespace && q[u.defaultTablespace] !== undefined) return q[u.defaultTablespace]
  if (!u.defaultTablespace) {
    const k = Object.keys(q)[0]
    return k ? q[k] : undefined
  }
  return undefined
})
const selectedActualQuotaText = computed(() => {
  const raw = selectedActualQuotaRaw.value
  return raw !== undefined ? formatQuotaBytes(raw) : ''
})
const selectedQuotaSummary = computed(() => selectedActualQuotaText.value || '—')

const profileItems = computed(() => {
  const set = new Set(['DEFAULT'])
  for (const p of profiles.value) { const u = upperName(p); if (u) set.add(u) }
  if (selectedUser.value && selectedUser.value.profile) set.add(selectedUser.value.profile)
  return Array.from(set).sort()
})
const statusOptions = computed(() => {
  const set = new Set(STATUS_OPTIONS)
  if (selectedUser.value) set.add(normalizeAccountStatusKey(selectedUser.value.status))
  return Array.from(set)
})

function resetDraft() {
  clearObj(draftSys)
  clearObj(draftRoles)
  clearObj(draftObj)
  extraObjectKeys.value = []
  for (const p of sysItems.value) draftSys[p] = realSysSet.value.has(p)
  for (const r of roleItems.value) draftRoles[r] = realRoleSet.value.has(r)
  for (const key of Object.keys(realObjectMap.value)) {
    const present = realObjectMap.value[key].privs
    const d = {}
    const all = new Set([...OBJ_PRIV_ORDER, ...Array.from(present)])
    for (const p of all) d[p] = present.has(p)
    draftObj[key] = d
  }
  const u = selectedUser.value
  const st = normalizeAccountStatusKey(u && u.status)
  const pf = upperName(u && u.profile) || 'DEFAULT'
  const q = selectedActualQuotaText.value
  accountDraft.status = st
  accountDraft.profile = pf
  accountDraft.quota = q
  initialAccount.status = st
  initialAccount.profile = pf
  initialAccount.quota = q
  objAdd.owner = selectedDefaultTs.value || ''
  objAdd.table = ''
  objAdd.privilege = 'SELECT'
}

function setSysDraft(p, v) { draftSys[p] = !!v }
function setRoleDraft(r, v) { draftRoles[r] = !!v }
function setObjDraft(key, p, v) {
  if (!draftObj[key]) draftObj[key] = {}
  draftObj[key][p] = !!v
}

function addObjectKey() {
  const ow = upperName(objAdd.owner)
  const tb = String(objAdd.table || '').trim()
  if (!/^[A-Z][A-Z0-9_$#]{0,127}$/.test(ow) || !/^[A-Za-z][A-Za-z0-9_$#]{0,127}$/.test(tb)) {
    actionError.value = '对象格式无效：请填写 OWNER 与 TABLE（OWNER 自动转大写；双引号表名按真实大小写匹配）'
    return
  }
  const key = ow + '.' + tb
  const priv = String(objAdd.privilege || 'SELECT').toUpperCase()
  if (!draftObj[key]) {
    const d = {}
    for (const p of OBJ_PRIV_ORDER) d[p] = false
    d[priv] = true
    draftObj[key] = d
  } else {
    draftObj[key][priv] = true
  }
  if (!realObjectMap.value[key] && !extraObjectKeys.value.includes(key)) {
    extraObjectKeys.value = extraObjectKeys.value.concat([key])
  }
  objAdd.table = ''
  actionError.value = ''
  toast('已加入待授权对象：' + key)
}

/* ---------- 变更差异 ---------- */
function collectSysDiff() {
  const added = []
  const removed = []
  for (const p of sysItems.value) {
    const was = realSysSet.value.has(p)
    const now = !!draftSys[p]
    if (now && !was) added.push(p)
    else if (!now && was) removed.push(p)
  }
  return { added, removed }
}
function collectRoleDiff() {
  const added = []
  const removed = []
  for (const r of roleItems.value) {
    const was = realRoleSet.value.has(r)
    const now = !!draftRoles[r]
    if (now && !was) added.push(r)
    else if (!now && was) removed.push(r)
  }
  return { added, removed }
}
function collectObjectDiffs() {
  const ops = []
  const user = selectedName.value
  if (!user) return ops
  for (const key of objectKeys.value) {
    const rm = realObjectMap.value[key] || { privs: new Set() }
    const draft = draftObj[key] || {}
    const dot = key.indexOf('.')
    const owner = dot >= 0 ? key.slice(0, dot) : ''
    const table = dot >= 0 ? key.slice(dot + 1) : ''
    if (!owner || !table) continue
    const add = []
    const rem = []
    for (const p of objectPrivItems(key)) {
      const was = rm.privs.has(p)
      const now = !!draft[p]
      if (now && !was) add.push(p)
      else if (!now && was) rem.push(p)
    }
    if (add.length) ops.push(oracleObjectGrantSql(user, owner, table, add, false))
    if (rem.length) ops.push(oracleObjectGrantSql(user, owner, table, rem, true))
  }
  return ops
}
function collectAccountChange() {
  const u = selectedUser.value
  if (!u) return { sql: '', attributes: '', error: '' }
  const clauses = []
  const statusKey = normalizeAccountStatusKey(accountDraft.status)
  if (statusKey !== initialAccount.status) {
    const c = accountStatusClause(statusKey)
    if (c) clauses.push(c)
  }
  const pf = upperName(accountDraft.profile)
  if (pf !== initialAccount.profile) {
    if (!pf) return { sql: '', attributes: '', error: '请选择 PROFILE' }
    if (!/^[A-Z][A-Z0-9_$#.]{0,127}$/.test(pf)) {
      return { sql: '', attributes: '', error: 'PROFILE 名称格式无效' }
    }
    clauses.push('PROFILE ' + oident(pf))
  }
  const q = normalizeQuota(accountDraft.quota)
  if (q !== normalizeQuota(initialAccount.quota)) {
    if (q && !isValidQuota(q)) {
      return { sql: '', attributes: '', error: '配额格式无效（示例：UNLIMITED / 100M / 1G）' }
    }
    if (!q) {
      return { sql: '', attributes: '', error: '配额不能为空（可填 0 / 100M / UNLIMITED）' }
    }
    const ts = u.defaultTablespace || upperName(createForm.defaultTablespace) || 'USERS'
    clauses.push('QUOTA ' + q + ' ON ' + oident(ts))
  }
  if (!clauses.length) return { sql: '', attributes: '', error: '' }
  const attributes = clauses.join(' ')
  return { sql: oracleAlterUserSql(u.name, attributes), attributes, error: '' }
}

const pendingOps = computed(() => {
  const u = selectedUser.value
  if (!u) return []
  const ops = []
  const sd = collectSysDiff()
  if (sd.added.length) ops.push({ kind: 'sql', sql: oracleSystemGrantSql(u.name, sd.added, false) })
  if (sd.removed.length) ops.push({ kind: 'sql', sql: oracleSystemGrantSql(u.name, sd.removed, true) })
  const rd = collectRoleDiff()
  if (rd.added.length) ops.push({ kind: 'sql', sql: oracleRoleGrantSql(u.name, rd.added, false) })
  if (rd.removed.length) ops.push({ kind: 'sql', sql: oracleRoleGrantSql(u.name, rd.removed, true) })
  for (const sql of collectObjectDiffs()) if (sql) ops.push({ kind: 'sql', sql })
  const acc = collectAccountChange()
  if (acc.sql) ops.push({ kind: 'alter', sql: acc.sql, attributes: acc.attributes })
  return ops.filter(x => x.sql)
})
const pendingCount = computed(() => pendingOps.value.length)
const accountError = computed(() => collectAccountChange().error)

const sqlPreview = computed(() => {
  const lines = []
  const nm = upperName(createForm.name)
  if (nm) {
    const s = oracleCreateUserSql(nm, {
      defaultTablespace: createForm.defaultTablespace,
      quota: createForm.quota
    })
    if (s) lines.push(s)
  }
  if (selectedName.value) {
    lines.push('-- 当前用户 ' + selectedName.value)
    for (const op of pendingOps.value) lines.push(op.sql)
    lines.push(oracleAlterUserSql(selectedName.value, 'password'))
    lines.push(oracleAlterUserSql(selectedName.value, 'drop'))
  }
  if (!lines.length) {
    return '-- 在「新建 Oracle 用户」中输入用户名，或选择用户后预览 GRANT / ALTER USER / DROP USER SQL。'
  }
  return lines.join('\n')
})

/* ---------- 加载 ---------- */
function pickDefaultUser() {
  const list = normalizedUsers.value
  if (!list.length) return ''
  const connUser = upperName(curConn.value && curConn.value.user)
  if (connUser) {
    const hit = list.find(u => u.name === connUser)
    if (hit) return hit.name
  }
  const open = list.find(u => u.status === 'OPEN')
  if (open) return open.name
  return list[0].name
}

async function loadUserPrivileges(name) {
  const c = curConn.value
  if (!c || !isOracleConn(c) || !name) {
    realSys.value = []
    realRoles.value = []
    realObjects.value = []
    resetDraft()
    return
  }
  const seq = ++privSeq
  privLoading.value = true
  realSys.value = []
  realRoles.value = []
  realObjects.value = []
  privErrors.sys = ''
  privErrors.roles = ''
  privErrors.objects = ''
  try {
    const cid = currentCid.value || await ensureOpen(c)
    if (!alive || seq !== privSeq) return
    currentCid.value = cid
    const res = await fetchOracleUserPrivileges(cid, name)
    if (!alive || seq !== privSeq) return
    realSys.value = res.sys || []
    realRoles.value = res.roles || []
    realObjects.value = res.objects || []
    privErrors.sys = (res.errors && res.errors.sys) || ''
    privErrors.roles = (res.errors && res.errors.roles) || ''
    privErrors.objects = (res.errors && res.errors.objects) || ''
    resetDraft()
  } catch (e) {
    if (!alive || seq !== privSeq) return
    const msg = errText(e)
    privErrors.sys = msg
    privErrors.roles = msg
    privErrors.objects = msg
    realSys.value = []
    realRoles.value = []
    realObjects.value = []
    resetDraft()
  } finally {
    if (alive && seq === privSeq) privLoading.value = false
  }
}

async function loadAll(opts = {}) {
  const seq = ++loadSeq
  const c = curConn.value
  if (!opts.keepMsg) {
    actionError.value = ''
    actionMsg.value = ''
    lastSql.value = ''
    createError.value = ''
    createMsg.value = ''
  }
  if (!c) {
    usersRaw.value = []
    detailsRaw.value = []
    catalogMap.value = {}
    quotaMap.value = {}
    currentCid.value = ''
    selectedName.value = ''
    listError.value = '没有可用的数据库连接'
    detailWarn.value = ''
    metaWarn.value = ''
    loading.value = false
    return
  }
  if (!isOracleConn(c)) {
    usersRaw.value = []
    detailsRaw.value = []
    catalogMap.value = {}
    quotaMap.value = {}
    currentCid.value = ''
    selectedName.value = ''
    listError.value = ''
    detailWarn.value = ''
    metaWarn.value = ''
    loading.value = false
    return
  }
  loading.value = true
  listError.value = ''
  metaWarn.value = ''
  try {
    const cid = await ensureOpen(c)
    if (!alive || seq !== loadSeq) return
    currentCid.value = cid
    const [uR, dR, catR, quotaR, profR, tsR] = await Promise.allSettled([
      fetchUsers(cid),
      fetchUserDetails(cid),
      fetchOracleUserCatalog(cid),
      fetchOracleUserQuotas(cid),
      fetchOracleProfiles(cid),
      fetchTablespaces(cid)
    ])
    if (!alive || seq !== loadSeq) return
    if (uR.status === 'rejected') throw new Error(errText(uR.reason))
    const uj = uR.value
    if (!uj || uj.ok === false) {
      usersRaw.value = []
      detailsRaw.value = []
      catalogMap.value = {}
      quotaMap.value = {}
      listError.value = apiErr(uj, '读取用户列表失败')
      return
    }
    usersRaw.value = Array.isArray(uj.users) ? uj.users : (Array.isArray(uj.items) ? uj.items : [])
    const warnings = []
    if (dR.status === 'fulfilled' && dR.value && dR.value.ok !== false) {
      detailsRaw.value = Array.isArray(dR.value.users) ? dR.value.users : []
      detailWarn.value = ''
    } else {
      const reason = dR.status === 'rejected' ? dR.reason : dR.value
      detailsRaw.value = []
      detailWarn.value = '用户详情读取失败：' + apiErr(reason, errText(reason))
    }
    if (catR.status === 'fulfilled' && catR.value) {
      catalogMap.value = catR.value.map || {}
      if (catR.value.warning) warnings.push('DBA_USERS 降级：' + catR.value.warning)
    } else {
      catalogMap.value = {}
      warnings.push('用户元数据读取失败：' + errText(catR.reason))
    }
    if (quotaR.status === 'fulfilled' && quotaR.value) {
      quotaMap.value = quotaR.value.map || {}
      if (quotaR.value.error) warnings.push('配额读取失败：' + quotaR.value.error)
    } else {
      quotaMap.value = {}
      warnings.push('配额读取失败：' + errText(quotaR.reason))
    }
    if (profR.status === 'fulfilled' && profR.value) {
      profiles.value = (profR.value.list && profR.value.list.length) ? profR.value.list : ['DEFAULT']
      if (profR.value.error) warnings.push('PROFILE 读取失败：' + profR.value.error)
    } else {
      profiles.value = ['DEFAULT']
      warnings.push('PROFILE 读取失败：' + errText(profR.reason))
    }
    if (tsR.status === 'fulfilled' && tsR.value && tsR.value.ok !== false) {
      tablespaces.value = (Array.isArray(tsR.value.tablespaces) ? tsR.value.tablespaces : [])
        .map(x => upperName(x && (x.name || x))).filter(Boolean)
    } else {
      tablespaces.value = []
      const reason = tsR.status === 'rejected' ? tsR.reason : tsR.value
      warnings.push('表空间列表读取失败（新建用户默认表空间选项不可用）：' + apiErr(reason, errText(reason)))
    }
    metaWarn.value = warnings.join('\n')
    if (!createForm.defaultTablespace || !tablespaces.value.includes(createForm.defaultTablespace)) {
      createForm.defaultTablespace = tablespaces.value.includes('USERS')
        ? 'USERS' : (tablespaces.value[0] || '')
    }
    const names = normalizedUsers.value.map(u => u.name)
    let target = ''
    if (opts.selectName && names.includes(upperName(opts.selectName))) target = upperName(opts.selectName)
    else if (selectedName.value && names.includes(upperName(selectedName.value))) target = selectedName.value
    else target = pickDefaultUser()
    selectedName.value = target
    if (target) {
      await loadUserPrivileges(target)
    } else {
      realSys.value = []
      realRoles.value = []
      realObjects.value = []
      resetDraft()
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
  if (loading.value || createBusy.value || actionBusy.value) return
  createError.value = ''
  createMsg.value = ''
  actionError.value = ''
  actionMsg.value = ''
  lastSql.value = ''
  loadAll({ keepMsg: true })
}

function selectUser(name) {
  const nm = upperName(name)
  if (!nm || nm === selectedName.value) return
  if (actionBusy.value) return
  selectedName.value = nm
  actionError.value = ''
  actionMsg.value = ''
  lastSql.value = ''
  privErrors.sys = ''
  privErrors.roles = ''
  privErrors.objects = ''
  loadUserPrivileges(nm)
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
  catalogMap.value = {}
  quotaMap.value = {}
  profiles.value = ['DEFAULT']
  tablespaces.value = []
  currentCid.value = ''
  selectedName.value = ''
  listError.value = ''
  detailWarn.value = ''
  metaWarn.value = ''
  lastSql.value = ''
  createError.value = ''
  createMsg.value = ''
  actionError.value = ''
  actionMsg.value = ''
  realSys.value = []
  realRoles.value = []
  realObjects.value = []
  loadAll()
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

function onSearchInput(ev) {
  searchInput.value = ev && ev.target ? ev.target.value : ''
}

/* ---------- 新建用户 ---------- */
async function doCreate() {
  if (createBusy.value || actionBusy.value) return
  createError.value = ''
  createMsg.value = ''
  actionError.value = ''
  actionMsg.value = ''
  lastSql.value = ''
  const name = upperName(createForm.name)
  const pwd = String(createForm.password || '')
  const nameErr = validateOracleUsername(name)
  if (nameErr) { createError.value = nameErr; return }
  const pwdErr = validateOraclePassword(pwd)
  if (pwdErr) { createError.value = pwdErr; return }
  if (normalizedUsers.value.some(u => u.name === name)) {
    createError.value = '用户已存在：' + name
    return
  }
  const ts = upperName(createForm.defaultTablespace)
  const quota = normalizeQuota(createForm.quota)
  if (quota && !isValidQuota(quota)) {
    createError.value = '配额格式无效（示例：UNLIMITED / 100M / 1G）'
    return
  }
  if (quota && !ts) {
    createError.value = '填写配额时请选择默认表空间'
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
    const sqls = [maskSqlSecrets(j.sql || ('CREATE USER "' + name + '" IDENTIFIED BY "***"'))]
    let followErr = ''
    if (ts) {
      let clause = 'DEFAULT TABLESPACE ' + oident(ts)
      if (quota) clause += ' QUOTA ' + quota + ' ON ' + oident(ts)
      const sql2 = 'ALTER USER ' + oident(name) + ' ' + clause
      const j2 = await querySql(cid, sql2)
      if (!alive) return
      if (!j2 || j2.ok === false) {
        followErr = apiErr(j2, '设置默认表空间 / 配额失败')
        sqls.push('-- 失败：' + sql2)
      } else {
        sqls.push(sql2)
      }
    }
    lastSql.value = sqls.join('\n')
    createForm.name = ''
    createForm.password = ''
    if (followErr) {
      createError.value = '用户已创建，但设置默认表空间 / 配额失败：' + followErr
      createMsg.value = '已创建用户：' + name + '（默认表空间 / 配额未生效）'
      toast('用户已创建，但后续属性设置失败', 'i-x')
    } else {
      createError.value = ''
      createMsg.value = '已创建用户：' + name
      toast('已创建 Oracle 用户：' + name)
    }
    await loadAll({ selectName: name, keepMsg: true })
  } catch (e) {
    if (!alive) return
    createError.value = errText(e)
  } finally {
    if (alive) createBusy.value = false
  }
}

/* ---------- 应用 GRANT / 账户属性 ---------- */
async function applyGrants() {
  const u = selectedUser.value
  if (!u || actionBusy.value || privLoading.value) return
  actionError.value = ''
  actionMsg.value = ''
  if (isProtectedName(u.name)) {
    actionError.value = '系统账号不允许修改权限：' + u.name
    return
  }
  if (accountError.value) {
    actionError.value = accountError.value
    return
  }
  const ops = pendingOps.value.map(op => Object.assign({}, op))
  if (!ops.length) {
    actionError.value = '没有待应用的变更'
    return
  }
  const c = curConn.value
  if (!c) { actionError.value = '未选择 Oracle 连接'; return }
  actionBusy.value = 'apply'
  const done = []
  const errs = []
  try {
    const cid = currentCid.value || await ensureOpen(c)
    currentCid.value = cid
    for (const op of ops) {
      if (!alive) return
      if (op.kind === 'alter') {
        const j = await alterUser(cid, u.name, { attributes: op.attributes })
        if (!j || j.ok !== true) {
          errs.push(op.sql + ' → ' + apiErr(j, '应用账户属性失败'))
          break
        }
        done.push(op.sql)
      } else {
        const j = await querySql(cid, op.sql)
        if (!j || j.ok === false) {
          errs.push(op.sql + ' → ' + apiErr(j, '执行 SQL 失败'))
          break
        }
        done.push(op.sql)
      }
    }
    lastSql.value = done.join('\n')
    if (done.length) actionMsg.value = '已执行：\n' + done.join('\n')
    if (errs.length) {
      actionError.value = errs.join('\n')
      toast('应用失败：' + errs[0], 'i-x')
    } else if (done.length) {
      toast('权限 / 账户属性已更新')
    }
    await loadAll({ selectName: u.name, keepMsg: true })
  } catch (e) {
    if (!alive) return
    actionError.value = errText(e)
    toast('应用失败：' + actionError.value, 'i-x')
  } finally {
    if (alive) actionBusy.value = ''
  }
}

async function applyAlterClause(clause, okToast, userName) {
  if (actionBusy.value) return
  const u = selectedUser.value
  const name = upperName(userName || (u && u.name))
  if (!name) return
  if (isProtectedName(name)) {
    actionError.value = '系统账号不允许修改账户属性：' + name
    toast(actionError.value, 'i-x')
    return
  }
  const c = curConn.value
  if (!c) { actionError.value = '未选择 Oracle 连接'; return }
  actionBusy.value = 'lock'
  actionError.value = ''
  actionMsg.value = ''
  lastSql.value = ''
  try {
    const cid = currentCid.value || await ensureOpen(c)
    currentCid.value = cid
    const j = await alterUser(cid, name, { attributes: clause })
    if (!alive) return
    if (!j || j.ok !== true) {
      actionError.value = apiErr(j, '修改用户属性失败')
      toast('修改用户属性失败：' + actionError.value, 'i-x')
      return
    }
    lastSql.value = j.sql || oracleAlterUserSql(name, clause)
    actionMsg.value = '已执行：' + lastSql.value
    toast(okToast + name)
    await loadAll({ selectName: name, keepMsg: true })
  } catch (e) {
    if (!alive) return
    actionError.value = errText(e)
    toast('修改用户属性失败：' + actionError.value, 'i-x')
  } finally {
    if (alive) actionBusy.value = ''
  }
}

function toggleLock() {
  const u = selectedUser.value
  if (!u) return
  const locked = /LOCKED/i.test(u.status)
  applyAlterClause(locked ? 'ACCOUNT UNLOCK' : 'ACCOUNT LOCK', locked ? '已解锁用户：' : '已锁定用户：', u.name)
}

/* ---------- 改口令 ---------- */
function openPwd(name) {
  const nm = upperName(name || selectedName.value)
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
  if (pwdBusy.value || actionBusy.value) return
  const c = curConn.value
  if (!c) { pwdModal.error = '未选择 Oracle 连接'; return }
  const user = pwdModal.user
  const pwd = String(pwdModal.password || '')
  const confirm = String(pwdModal.confirm || '')
  pwdModal.error = ''
  const pwdErr = validateOraclePassword(pwd)
  if (pwdErr) { pwdModal.error = pwdErr; return }
  if (pwd !== confirm) { pwdModal.error = '两次输入的口令不一致'; return }
  pwdBusy.value = true
  try {
    const cid = currentCid.value || await ensureOpen(c)
    currentCid.value = cid
    const j = await alterUser(cid, user, { password: pwd })
    if (!alive) return
    if (!j || j.ok !== true) {
      pwdModal.error = apiErr(j, '修改口令失败')
      return
    }
    lastSql.value = maskSqlSecrets(j.sql || ('ALTER USER "' + user + '" IDENTIFIED BY "***"'))
    actionMsg.value = '已执行：' + lastSql.value
    pwdModal.open = false
    pwdModal.password = ''
    pwdModal.confirm = ''
    toast('口令已修改：' + user)
    await loadAll({ selectName: user, keepMsg: true })
  } catch (e) {
    if (!alive) return
    pwdModal.error = errText(e)
  } finally {
    if (alive) pwdBusy.value = false
  }
}

/* ---------- 删除用户 ---------- */
function openDel(name) {
  const nm = upperName(name || selectedName.value)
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
  if (delModal.busy || actionBusy.value) return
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
    if (!j || j.ok !== true) {
      delModal.error = apiErr(j, '删除用户失败')
      return
    }
    lastSql.value = j.sql || ('DROP USER "' + user + '" CASCADE')
    actionMsg.value = '已执行：' + lastSql.value
    delModal.open = false
    delModal.busy = false
    if (selectedName.value === user) selectedName.value = ''
    toast('已删除用户：' + user, 'i-tr')
    await loadAll({ keepMsg: true })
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
}

function onKeydown(e) {
  if (e.key !== 'Escape') return
  if (delModal.open) { e.stopPropagation(); closeDel() }
  else if (pwdModal.open) { e.stopPropagation(); closePwd() }
}

onMounted(() => {
  document.addEventListener('keydown', onKeydown, true)
  loadAll()
})
onBeforeUnmount(() => {
  alive = false
  loadSeq++
  privSeq++
  if (searchTimer) { clearTimeout(searchTimer); searchTimer = null }
  document.removeEventListener('keydown', onKeydown, true)
})
</script>

<template>
  <div class="pane active du-pane oracle-du-pane" :data-tab="tab && tab.id" role="tabpanel">
    <div class="pane-body">
      <!-- 顶部：标题 + 连接选择 -->
      <div class="card">
        <div class="card-h du-head">
          <svg class="ic"><use href="#i-key"/></svg>
          <span class="bk-ttl">数据库用户与权限</span>
          <span class="muted mono du-api">/api/meta/users · privileges · grant · /api/user/alter</span>
          <span class="spacer"></span>
          <label class="field du-conn-field">连接
            <select class="inp du-conn-select" :value="selectedConnId"
                    :disabled="loading || createBusy || !!actionBusy || pwdBusy || delModal.busy"
                    @change="onConnChange">
              <option v-for="c in conns" :key="c.id" :value="c.id">{{ c.name }} · Oracle</option>
              <option v-if="curConn && !conns.some(c => c.id === curConn.id)" :value="curConn.id">{{ curConn.name }} · Oracle</option>
            </select>
          </label>
        </div>
      </div>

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
        <div v-if="metaWarn" class="du-warn">{{ metaWarn }}</div>
        <div class="du-grid">
          <!-- 左：Oracle 用户列表 + 新建 -->
          <div class="card">
            <div class="card-h">
              <svg class="ic"><use href="#i-key"/></svg>
              <span class="bk-ttl">Oracle 用户</span>
              <span class="muted mono">/api/meta/users</span>
              <span class="spacer"></span>
              <button class="btn ghost" type="button" :disabled="loading || createBusy || !!actionBusy" title="刷新用户列表" @click="refresh">
                <svg class="ic" :class="{ 'du-rot': loading }"><use href="#i-refresh"/></svg>刷新
              </button>
            </div>
            <div class="card-b">
              <div v-if="loading && !normalizedUsers.length" class="du-empty">
                <span class="spin"></span><span>正在加载用户…</span>
              </div>
              <div v-else-if="listError" class="du-error">{{ listError }}</div>
              <template v-else>
                <div class="du-tools">
                  <div class="du-search">
                    <svg class="ic"><use href="#i-search"/></svg>
                    <input :value="searchInput" type="text" placeholder="搜索用户名 / 状态 / 表空间…"
                           aria-label="搜索用户" @input="onSearchInput">
                  </div>
                  <button v-if="searchInput" class="btn ghost du-mini-btn" type="button" title="清除搜索" @click="clearSearch">
                    <svg class="ic"><use href="#i-x"/></svg>
                  </button>
                  <span class="badge g">共 {{ normalizedUsers.length }} 个</span>
                  <span v-if="statusCounts.open" class="badge g" title="OPEN">OPEN {{ statusCounts.open }}</span>
                  <span v-if="statusCounts.locked" class="badge r" title="LOCKED">LOCKED {{ statusCounts.locked }}</span>
                  <span v-if="statusCounts.expired" class="badge y" title="EXPIRED &amp; LOCKED">EXPIRED &amp; LOCKED {{ statusCounts.expired }}</span>
                </div>

                <div v-if="!normalizedUsers.length" class="du-empty">
                  <svg class="ic"><use href="#i-key"/></svg>
                  <b>暂无数据库用户</b>
                  <span>后端 /api/meta/users 返回空列表，可在下方创建 Oracle 用户。</span>
                </div>
                <div v-else-if="!filteredUsers.length" class="du-empty">
                  <svg class="ic"><use href="#i-search"/></svg>
                  <b>没有匹配的用户</b>
                  <span>试试其他用户名、状态或表空间关键词。</span>
                  <button class="btn ghost" type="button" @click="clearSearch">清除搜索</button>
                </div>
                <template v-else>
                  <div class="du-list-wrap">
                    <table class="mini du-table">
                      <thead>
                        <tr>
                          <th>用户名 / 表空间 / 配额</th>
                          <th>状态</th>
                          <th></th>
                        </tr>
                      </thead>
                      <tbody>
                        <tr v-for="u in visibleUsers" :key="u.name" :class="{ 'du-row-on': u.name === selectedName }">
                          <td>
                            <div class="mono">{{ u.name }}<span v-if="isProtectedName(u.name)" class="badge n du-prot" title="系统账号 / 当前连接账号">系统账号</span></div>
                            <div class="du-cell-sub du-wrap">{{ u.subtitle }}</div>
                          </td>
                          <td><span class="badge" :class="statusClass(u.status)" :title="u.status">{{ u.status }}</span></td>
                          <td class="right">
                            <button class="btn ghost du-sel" type="button"
                                    :disabled="privLoading || !!actionBusy || createBusy"
                                    @click="selectUser(u.name)">详情</button>
                          </td>
                        </tr>
                      </tbody>
                    </table>
                  </div>
                  <div class="du-more-row">
                    <span class="muted du-count">
                      共 {{ filteredUsers.length }} 位用户<template v-if="filteredUsers.length !== normalizedUsers.length">（全部 {{ normalizedUsers.length }} 位）</template>
                      <template v-if="filteredUsers.length > renderLimit"> · 已显示前 {{ renderLimit }} 位</template>
                    </span>
                    <button v-if="filteredUsers.length > renderLimit" class="btn ghost du-mini-btn" type="button" @click="renderLimit += 100">
                      显示更多（剩余 {{ filteredUsers.length - renderLimit }}）
                    </button>
                  </div>
                </template>
                <div v-if="detailWarn" class="du-warn">{{ detailWarn }}</div>

                <div class="du-sec">
                  <div class="du-sec-t">新建</div>
                  <div class="du-form oracle-create-form">
                    <label class="field">用户名
                      <input class="inp mono oracle-name-inp" v-model="createForm.name" placeholder="APP_USER"
                             autocomplete="off" :disabled="createBusy" @keydown.enter="doCreate">
                    </label>
                    <label class="field">口令
                      <input class="inp" type="password" v-model="createForm.password" placeholder="••••••"
                             autocomplete="new-password" :disabled="createBusy" @keydown.enter="doCreate">
                    </label>
                    <label class="field">默认表空间
                      <select class="inp mono" v-model="createForm.defaultTablespace" :disabled="createBusy">
                        <option value="">（不设置）</option>
                        <option v-for="ts in tablespaces" :key="ts" :value="ts">{{ ts }}</option>
                      </select>
                    </label>
                    <label class="field">配额
                      <input class="inp mono" v-model="createForm.quota" placeholder="100M / UNLIMITED"
                             :disabled="createBusy" @keydown.enter="doCreate">
                    </label>
                    <button class="btn run" type="button" :disabled="loading || createBusy || !!actionBusy" @click="doCreate">
                      <svg class="ic"><use href="#i-plus"/></svg>{{ createBusy ? '创建中…' : '创建用户' }}
                    </button>
                  </div>
                  <div class="du-note">
                    Oracle 无 host 概念；提交 <span class="mono">POST /api/create/user {connection_id, name, password}</span>，
                    随后按需执行 <span class="mono">ALTER USER … DEFAULT TABLESPACE … QUOTA …</span>；用户名自动转大写并以双引号引用。
                  </div>
                  <div v-if="createMsg" class="du-ok">{{ createMsg }}</div>
                  <div v-if="createError" class="du-error">{{ createError }}</div>
                </div>
              </template>
            </div>
          </div>

          <!-- 右：用户详情与权限 -->
          <div class="card">
            <div class="card-h">
              <svg class="ic"><use href="#i-edit"/></svg>
              <span>用户详情 · <span class="mono">{{ selectedUser ? selectedUser.name : '—' }}</span></span>
              <span class="muted mono du-api">/api/meta/user_details · privileges</span>
              <span class="spacer"></span>
              <span v-if="privLoading" class="muted du-refreshing"><span class="spin"></span>读取中…</span>
            </div>
            <div class="card-b">
              <div v-if="loading && !normalizedUsers.length" class="du-empty">
                <span class="spin"></span><span>读取用户中…</span>
              </div>
              <div v-else-if="!selectedUser" class="du-empty">
                <svg class="ic"><use href="#i-key"/></svg>
                <b>未选择用户</b>
                <span>在左侧列表点击「详情」查看用户权限、账户状态与配额。</span>
              </div>
              <div v-else-if="privLoading && !realSys.length && !realRoles.length && !realObjects.length" class="du-empty">
                <span class="spin"></span><span>读取用户权限中…</span>
              </div>
              <template v-else>
                <dl class="du-info">
                  <dt>用户名</dt>
                  <dd class="mono">{{ selectedUser.name }}</dd>
                  <dt>账户状态</dt>
                  <dd>
                    <span class="badge" :class="statusClass(selectedUser.status)" :title="selectedUser.status">{{ selectedUser.status }}</span>
                    <span v-if="protectedSelected" class="badge n du-prot" title="系统账号 / 当前连接账号受保护">系统账号</span>
                  </dd>
                  <dt>创建时间</dt>
                  <dd class="mono">{{ selectedUser.created || '—' }}</dd>
                  <dt>默认 / 临时表空间</dt>
                  <dd class="mono">{{ selectedUser.defaultTablespace || '—' }} / {{ selectedUser.temporaryTablespace || '—' }}</dd>
                  <dt>PROFILE</dt>
                  <dd class="mono">{{ selectedUser.profile || '—' }}</dd>
                  <dt>配额</dt>
                  <dd class="mono">{{ selectedQuotaSummary }}</dd>
                </dl>

                <div class="du-sec">
                  <div class="du-sec-t">系统权限</div>
                  <div class="du-checks">
                    <label v-for="p in sysItems" :key="p" :title="p">
                      <input type="checkbox" :checked="!!draftSys[p]"
                             :disabled="privLoading || !!actionBusy || protectedSelected"
                             @change="setSysDraft(p, $event.target.checked)">
                      <span>{{ p }}</span>
                    </label>
                  </div>
                  <div v-if="privErrors.sys" class="du-error">{{ privErrors.sys }}</div>
                </div>

                <div class="du-sec">
                  <div class="du-sec-t">角色</div>
                  <div class="du-checks">
                    <label v-for="r in roleItems" :key="r" :title="r">
                      <input type="checkbox" :checked="!!draftRoles[r]"
                             :disabled="privLoading || !!actionBusy || protectedSelected"
                             @change="setRoleDraft(r, $event.target.checked)">
                      <span>{{ r }}</span>
                    </label>
                  </div>
                  <div v-if="privErrors.roles" class="du-error">{{ privErrors.roles }}</div>
                </div>

                <div class="du-sec">
                  <div class="du-sec-head">
                    <div class="du-sec-t">对象权限</div>
                    <span class="muted du-count">/api/query · DBA_TAB_PRIVS</span>
                  </div>
                  <div v-if="privErrors.objects" class="du-error">{{ privErrors.objects }}</div>
                  <div v-if="!objectKeys.length" class="du-note">该用户暂无对象级显式授权。</div>
                  <div v-for="key in objectKeys" :key="key" class="oracle-obj">
                    <div class="du-sub mono">{{ key }}</div>
                    <div class="du-checks">
                      <label v-for="p in objectPrivItems(key)" :key="p" :title="p">
                        <input type="checkbox" :checked="!!(draftObj[key] && draftObj[key][p])"
                               :disabled="privLoading || !!actionBusy || protectedSelected"
                               @change="setObjDraft(key, p, $event.target.checked)">
                        <span>{{ p }}</span>
                      </label>
                    </div>
                  </div>
                  <div class="du-form oracle-obj-add">
                    <label class="field">对象 OWNER
                      <input class="inp mono" v-model="objAdd.owner" placeholder="UVDETX"
                             :disabled="privLoading || !!actionBusy || protectedSelected">
                    </label>
                    <label class="field">对象 TABLE / VIEW
                      <input class="inp mono" v-model="objAdd.table" placeholder="c_vehicle"
                             :disabled="privLoading || !!actionBusy || protectedSelected">
                    </label>
                    <label class="field">权限
                      <select class="inp mono" v-model="objAdd.privilege"
                              :disabled="privLoading || !!actionBusy || protectedSelected">
                        <option v-for="p in OBJ_PRIV_ORDER" :key="p" :value="p">{{ p }}</option>
                      </select>
                    </label>
                    <button class="btn ghost" type="button"
                            :disabled="privLoading || !!actionBusy || protectedSelected" @click="addObjectKey">
                      <svg class="ic"><use href="#i-plus"/></svg>添加对象
                    </button>
                  </div>
                </div>

                <div class="du-sec">
                  <div class="du-sec-t">账户状态与配额</div>
                  <div class="du-form oracle-account-form">
                    <label class="field">账户状态
                      <select class="inp" v-model="accountDraft.status"
                              :disabled="privLoading || !!actionBusy || protectedSelected">
                        <option v-for="s in statusOptions" :key="s" :value="s">{{ s }}</option>
                      </select>
                    </label>
                    <label class="field">PROFILE
                      <select class="inp mono" v-model="accountDraft.profile"
                              :disabled="privLoading || !!actionBusy || protectedSelected">
                        <option v-for="p in profileItems" :key="p" :value="p">{{ p }}</option>
                      </select>
                    </label>
                    <label class="field">配额（{{ selectedUser.defaultTablespace || 'USERS' }}）
                      <input class="inp mono" v-model="accountDraft.quota" placeholder="100M / UNLIMITED"
                             :disabled="privLoading || !!actionBusy || protectedSelected">
                    </label>
                  </div>
                  <div v-if="accountError" class="du-error">{{ accountError }}</div>
                  <div class="du-note">
                    账户状态 / PROFILE / 配额通过 <span class="mono">POST /api/user/alter {attributes}</span> 执行；
                    系统权限 / 角色 / 对象授权通过 <span class="mono">POST /api/query</span> 执行真实 GRANT / REVOKE
                    （<span class="mono">/api/meta/grant</span> 当前未实现 Oracle 分支）。
                  </div>
                </div>

                <div class="preview-actions du-actions">
                  <button class="btn run" type="button"
                          :disabled="privLoading || !!actionBusy || protectedSelected"
                          :title="protectedSelected ? '系统账号 / 当前连接账号受保护，不可在此修改' : ''"
                          @click="applyGrants">
                    <svg class="ic"><use href="#i-check"/></svg>{{ actionBusy === 'apply' ? '应用中…' : '应用 GRANT' }}
                    <span v-if="pendingCount" class="du-cnt">{{ pendingCount }}</span>
                  </button>
                  <button class="btn ghost" type="button"
                          :disabled="privLoading || !!actionBusy || !!pwdBusy || protectedSelected"
                          :title="protectedSelected ? '系统账号 / 当前连接账号受保护，不可在此修改口令' : ''"
                          @click="openPwd(selectedUser.name)">改口令</button>
                  <button class="btn ghost" type="button"
                          :disabled="privLoading || !!actionBusy || protectedSelected"
                          :title="protectedSelected ? '系统账号 / 当前连接账号受保护，不可锁定或解锁' : '当前状态：' + selectedUser.status"
                          @click="toggleLock">{{ actionBusy === 'lock' ? '执行中…' : '锁定 / 解锁' }}</button>
                  <button class="btn ghost" type="button"
                          :disabled="privLoading || !!actionBusy || protectedSelected"
                          :title="protectedSelected ? '系统账号 / 当前连接账号受保护，不可删除' : 'DROP USER … CASCADE（需要二次确认）'"
                          @click="openDel(selectedUser.name)">删除用户</button>
                </div>
                <div v-if="actionMsg" class="du-ok">{{ actionMsg }}</div>
                <div v-if="actionError" class="du-error">{{ actionError }}</div>
              </template>
            </div>
          </div>
        </div>

        <!-- SQL 预览 -->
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
            <pre class="mono du-sql oracle-sql-pre" id="orSql">{{ sqlPreview }}</pre>
            <div v-if="lastSql" class="du-ok">已执行：<span class="mono">{{ lastSql }}</span></div>
          </div>
        </div>
      </template>
    </div>

    <!-- 改口令弹窗 -->
    <div v-if="pwdModal.open" class="modal-backdrop" style="z-index:90" @click.self="closePwd">
      <div class="modal" style="width:min(440px,96vw)" role="dialog" aria-modal="true" aria-label="修改口令">
        <div class="modal-h">
          <svg class="ic"><use href="#i-key"/></svg>修改口令
          <span class="mono">{{ pwdModal.user }}</span>
          <span class="spacer"></span>
          <button class="icon-btn" type="button" title="关闭" :disabled="pwdBusy" @click="closePwd">
            <svg class="ic"><use href="#i-x"/></svg>
          </button>
        </div>
        <div class="modal-b">
          <label class="field">新口令
            <input ref="pwdInput" class="inp" type="password" v-model="pwdModal.password" placeholder="至少 4 位"
                   autocomplete="new-password" :disabled="pwdBusy" @keydown.enter="submitPwd">
          </label>
          <label class="field">确认新口令
            <input class="inp" type="password" v-model="pwdModal.confirm" placeholder="再次输入新口令"
                   autocomplete="new-password" :disabled="pwdBusy" @keydown.enter="submitPwd">
          </label>
          <div class="du-note">调用真实后端 <span class="mono">POST /api/user/alter</span>（password → ALTER USER … IDENTIFIED BY "..."），SQL 展示时口令打码。</div>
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
      <div class="modal" style="width:min(460px,96vw)" role="alertdialog" aria-modal="true" aria-label="删除用户确认">
        <div class="modal-h">
          <svg class="ic" style="color:var(--danger)"><use href="#i-tr"/></svg>删除用户？
          <span class="spacer"></span>
          <button class="icon-btn" type="button" title="关闭" :disabled="delModal.busy" @click="closeDel">
            <svg class="ic"><use href="#i-x"/></svg>
          </button>
        </div>
        <div class="modal-b">
          <div class="mono" style="font-weight:600">{{ delModal.user }}</div>
          <div class="du-note">
            将执行 <span class="mono">DROP USER "{{ delModal.user }}" CASCADE</span>
            （<span class="mono">POST /api/user/alter · drop:true</span>），此操作不可撤销。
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
.du-api { overflow: hidden; text-overflow: ellipsis; white-space: nowrap; max-width: 100%; }
.du-conn-field { flex-direction: row; align-items: center; gap: 6px; margin: 0; white-space: nowrap; }
.du-conn-select { width: 210px; height: 28px; min-width: 0; }
.du-tools { display: flex; align-items: center; gap: 6px; margin-bottom: 8px; flex-wrap: wrap; }
.du-search { flex: 1; min-width: 150px; display: flex; align-items: center; gap: 6px; height: 28px; padding: 0 8px; border: 1px solid var(--border); border-radius: var(--r-sm); background: var(--bg); color: var(--fg-muted); }
.du-search input { flex: 1; min-width: 0; border: 0; outline: 0; background: transparent; color: var(--fg); height: 26px; padding: 0; font-size: 12px; }
.du-search .ic { width: 14px; height: 14px; }
.du-count { font-size: 11px; color: var(--fg-dim); white-space: nowrap; }
.du-mini-btn { height: 24px; padding: 0 7px; font-size: 11.5px; }
.du-refreshing { display: inline-flex; align-items: center; gap: 5px; font-size: 11.5px; color: var(--fg-dim); }
.du-list-wrap { overflow-x: auto; max-width: 100%; -webkit-overflow-scrolling: touch; }
.du-table { min-width: 420px; width: 100%; }
.du-table th, .du-table td { white-space: normal; padding-left: 6px; padding-right: 6px; vertical-align: top; }
.du-table th { white-space: nowrap; }
.du-row-on td { background: var(--accent-soft); }
.du-sel { height: 24px; padding: 0 7px; font-size: 11.5px; }
.du-prot { font-size: 10.5px; margin-left: 6px; padding: 1px 5px; }
.du-more-row { display: flex; align-items: center; justify-content: space-between; gap: 8px; flex-wrap: wrap; padding-top: 6px; }
.du-empty { display: flex; flex-direction: column; align-items: center; justify-content: center; gap: 6px; padding: 26px 12px; color: var(--fg-muted); text-align: center; font-size: 12px; }
.du-empty .ic { width: 26px; height: 26px; color: var(--fg-dim); }
.du-empty b { color: var(--fg); font-size: 12.5px; }
.du-warn { margin-bottom: 8px; padding: 7px 9px; border-radius: var(--r-sm); background: color-mix(in srgb, var(--warn) 12%, transparent); border: 1px solid color-mix(in srgb, var(--warn) 35%, transparent); color: var(--warn); font-size: 12px; white-space: pre-wrap; word-break: break-word; }
.du-error { margin-top: 8px; padding: 7px 9px; border-radius: var(--r-sm); background: color-mix(in srgb, var(--danger) 12%, transparent); border: 1px solid color-mix(in srgb, var(--danger) 35%, transparent); color: var(--danger); font-size: 12px; white-space: pre-wrap; word-break: break-word; }
.du-ok { margin-top: 8px; padding: 7px 9px; border-radius: var(--r-sm); background: var(--accent-soft); border: 1px solid color-mix(in srgb, var(--accent) 35%, transparent); color: var(--accent); font-size: 12px; white-space: pre-wrap; word-break: break-word; line-height: 1.5; }
.du-note { font-size: 11.5px; color: var(--fg-dim); line-height: 1.45; margin-top: 8px; margin-bottom: 0; }
.du-sec-head { display: flex; align-items: center; justify-content: space-between; gap: 8px; margin-bottom: 7px; flex-wrap: wrap; }
.du-sec-head .du-sec-t { margin-bottom: 0; }
.du-info { display: grid; grid-template-columns: 110px minmax(0, 1fr); gap: 6px 10px; margin: 0 0 4px; font-size: 12px; }
.du-info dt { color: var(--fg-dim); }
.du-info dd { margin: 0; min-width: 0; word-break: break-word; }
.oracle-create-form { grid-template-columns: repeat(auto-fit, minmax(130px, 1fr)); }
.oracle-create-form .btn { height: 30px; justify-content: center; padding: 0 12px; }
.oracle-name-inp { text-transform: uppercase; }
.oracle-account-form { grid-template-columns: repeat(auto-fit, minmax(130px, 1fr)); }
.oracle-obj-add { grid-template-columns: repeat(auto-fit, minmax(120px, 1fr)); margin-top: 8px; }
.oracle-obj { margin-top: 8px; }
.oracle-sql-card { margin-top: 12px; }
.oracle-sql-pre { margin: 0; max-height: 340px; overflow: auto; }
.du-actions { margin-top: 14px; padding-top: 12px; border-top: 1px solid var(--border-soft); display: flex; gap: 6px; flex-wrap: wrap; align-items: center; }
.du-cnt { font: 600 10px var(--font-mono); margin-left: 3px; opacity: .85; }
.btn.danger { background: var(--danger); color: #fff; border-color: transparent; font-weight: 600; }
.btn.danger:hover { filter: brightness(1.06); }
.btn.danger:disabled { opacity: .45; cursor: not-allowed; }
.btn:disabled { opacity: .5; cursor: not-allowed; }
.du-rot { animation: du-spin .8s linear infinite; }
@keyframes du-spin { to { transform: rotate(360deg); } }

@media (max-width: 760px) {
  .du-head { align-items: flex-start; }
  .du-conn-field { width: 100%; }
  .du-conn-select { flex: 1; width: auto; min-width: 0; }
  .du-search { flex: 1 1 100%; }
  .du-info { grid-template-columns: 92px minmax(0, 1fr); }
  .oracle-create-form { grid-template-columns: 1fr; }
  .oracle-create-form .btn { width: 100%; }
  .oracle-account-form { grid-template-columns: 1fr; }
  .oracle-obj-add { grid-template-columns: 1fr; }
  .du-actions .btn { flex: 1 1 auto; justify-content: center; }
  .du-checks { grid-template-columns: 1fr; }
  .du-table { min-width: 360px; }
}
</style>
