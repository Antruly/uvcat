<script setup>
import { ref, reactive, computed, onMounted, onBeforeUnmount } from 'vue'
import { toast } from '../../../store'
import {
  fetchStatus, fetchUsers, saveUser, deleteUser,
  fetchRoles, saveRole, deleteRole, changePassword, saveSecurityConfig,
  rawErr, fmtErr
} from './user-roles/userRolesApi'
import {
  ALL_PERMISSIONS, orderedPermissions, permissionGroups, isBuiltinRole,
  normalizeRole, normalizeUser, fmtTs, roleEnforcesMask
} from './user-roles/userRolesHelpers'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

let alive = true
let loadSeq = 0

const UI = reactive({ tab: 'users', role: '', nname: '', nrole: '', npwd: '', rnew: '' })
const busy = reactive({
  load: false,
  addUser: false,
  saveRole: false,
  addRole: false,
  delRole: false,
  auth: false,
  localLogin: false,
  userAction: ''
})

const loaded = ref(false)
const loadErr = ref('')
const usersErr = ref('')
const rolesErr = ref('')
const users = ref([])
const roles = ref([])
const allPerms = ref(ALL_PERMISSIONS.slice())
const me = ref(null)
const msg = reactive({ text: '', ok: true })
const editPerms = reactive({})
const userPermModal = reactive({
  open: false, username: '', role: '', custom: false, perms: {}, busy: false, err: ''
})

const meUsername = computed(() => (me.value && me.value.username) || '')
const selectedRole = computed(() => {
  const r = roles.value.find(x => x.name === UI.role) || roles.value[0] || null
  return r
})
const currentRoleName = computed(() => (selectedRole.value ? selectedRole.value.name : ''))
const orderedPermKeys = computed(() => orderedPermissions(allPerms.value))
const groups = computed(() => permissionGroups(allPerms.value))
const permTotal = computed(() => orderedPermKeys.value.length)
const checkedPermCount = computed(() => orderedPermKeys.value.filter(k => !!editPerms[k]).length)
const selectedIsBuiltin = computed(() => isBuiltinRole(selectedRole.value))
const selectedAllPerms = computed(() => permTotal.value > 0 && checkedPermCount.value === permTotal.value)
const selectedEnforceMask = computed(() => {
  const r = selectedRole.value
  if (!r) return false
  if (isBuiltinRole(r)) return roleEnforcesMask(r)
  return !editPerms['data:real']
})
const maskTitle = computed(() => {
  if (selectedIsBuiltin.value) {
    if (roleEnforcesMask(selectedRole.value)) return '内置 masked 角色强制脱敏，权限固定'
    return '内置角色权限固定'
  }
  return '强制脱敏：该角色无 data:real 权限；勾选将移除 data:real / data:edit / ddl:*，取消勾选将恢复 data:real；保存权限后生效'
})
const usersEmptyHint = computed(() => {
  if (me.value && !me.value.auth_enabled) return '还没有用户；在下方新建用户（当前服务未启用登录，启用后即可登录）。'
  return '还没有用户；在下方新建用户。'
})

function syncEditPerms() {
  const r = selectedRole.value
  const perms = r && Array.isArray(r.permissions) ? r.permissions : []
  orderedPermKeys.value.forEach(k => { editPerms[k] = perms.includes(k) })
}

function setMsg(text, ok) {
  msg.text = text || ''
  msg.ok = ok !== false
}

function roleCount(name) {
  return users.value.filter(u => u.role === name).length
}

function lastLoginText(u) {
  if (!u) return '—'
  if (u.last_login_ms) return fmtTs(u.last_login_ms)
  if (u.last_login) return String(u.last_login)
  return '—'
}

function lastLoginTitle(u) {
  if (!u) return ''
  if (u.last_login_ms || u.last_login) return ''
  if (u.created_at_ms) return '后端 /api/security/users 未记录上次登录时间；创建时间：' + fmtTs(u.created_at_ms)
  return '后端 /api/security/users 未记录上次登录时间'
}

function markState(info) {
  try { window.__uvLastUserRolesState = Object.assign({ at: Date.now() }, info || {}) } catch (e) {}
}

function markAction(info) {
  try { window.__uvLastUserRoles = Object.assign({ at: Date.now() }, info || {}) } catch (e) {}
}

function isCurrentUser(u) {
  return !!u && !!meUsername.value && u.username === meUsername.value
}

function deleteBlocked(u) {
  if (!u) return true
  return isCurrentUser(u) || u.username === 'admin'
}

function deleteTitle(u) {
  if (!u) return ''
  if (isCurrentUser(u)) return '不能删除当前登录账号'
  if (u.username === 'admin') return '不能删除内置管理员账号'
  return ''
}

function selectRole(name) {
  UI.role = name
  rolesErr.value = ''
  syncEditPerms()
}

async function onAuthToggle(e) {
  if (busy.auth) return
  const el = e && e.target
  const want = !!(el && el.checked)
  busy.auth = true
  loadErr.value = ''
  try {
    const j = await saveSecurityConfig({ auth_enabled: want })
    if (!j || j.ok !== true) {
      if (el) el.checked = !want
      const msg = rawErr(j, '保存认证设置失败')
      loadErr.value = msg
      toast(msg, 'i-x')
      markAction({ op: 'auth_toggle', ok: false, auth_enabled: want, error: msg })
      return
    }
    if (me.value) me.value.auth_enabled = want
    markAction({ op: 'auth_toggle', ok: true, auth_enabled: want })
    setMsg(want ? '认证开关已启用（登录页始终生效）' : '认证开关已关闭（兼容开关；登录页仍始终需要登录）', true)
    toast(want ? '认证开关已启用（登录页始终生效）' : '认证开关已关闭（兼容开关；登录页仍始终需要登录）', want ? 'i-check' : 'i-x')
    setTimeout(() => { try { window.location.reload() } catch (err) {} }, 700)
  } catch (err) {
    if (el) el.checked = !want
    const msg = fmtErr(err)
    loadErr.value = msg
    toast(msg, 'i-x')
  } finally {
    busy.auth = false
  }
}

async function onLocalLoginToggle(e) {
  if (busy.localLogin) return
  const el = e && e.target
  const want = !!(el && el.checked)
  busy.localLogin = true
  loadErr.value = ''
  try {
    const j = await saveSecurityConfig({ local_login_enabled: want })
    if (!j || j.ok !== true) {
      if (el) el.checked = !want
      const msg = rawErr(j, '保存本地 local 登录设置失败')
      loadErr.value = msg
      toast(msg, 'i-x')
      markAction({ op: 'local_login_toggle', ok: false, local_login_enabled: want, error: msg })
      return
    }
    if (me.value) me.value.local_login_enabled = want
    markAction({ op: 'local_login_toggle', ok: true, local_login_enabled: want })
    const okText = want ? '已开启本地 local 直接登录' : '已关闭本地 local 直接登录，请使用账号密码登录'
    setMsg(okText, true)
    toast(okText, want ? 'i-check' : 'i-x')
  } catch (err) {
    if (el) el.checked = !want
    const msg = fmtErr(err)
    loadErr.value = msg
    toast(msg, 'i-x')
    markAction({ op: 'local_login_toggle', ok: false, local_login_enabled: want, error: msg })
  } finally {
    busy.localLogin = false
  }
}

async function loadAll(opts = {}) {
  const seq = ++loadSeq
  busy.load = true
  const [sRes, rRes, uRes] = await Promise.allSettled([fetchStatus(), fetchRoles(), fetchUsers()])
  if (!alive || seq !== loadSeq) return

  let statusErr = ''
  if (sRes.status === 'fulfilled') {
    const sj = sRes.value
    if (sj && sj.ok === true) {
      const u = (sj.user && typeof sj.user === 'object') ? sj.user : {}
      me.value = {
        username: u.username || sj.username || (sj.authenticated && !sj.auth_enabled ? 'local' : ''),
        role: u.role || sj.role || '',
        permissions: Array.isArray(u.permissions) ? u.permissions : (Array.isArray(sj.permissions) ? sj.permissions : []),
        auth_enabled: !!sj.auth_enabled,
        local_login_enabled: sj.local_login_enabled !== false,
        is_local_request: !!sj.is_local_request,
        authenticated: !!sj.authenticated
      }
    } else {
      statusErr = rawErr(sj, '读取当前登录信息失败')
    }
  } else {
    statusErr = fmtErr(sRes.reason)
  }
  loadErr.value = statusErr

  if (rRes.status === 'fulfilled') {
    const rj = rRes.value
    if (rj && rj.ok === true) {
      allPerms.value = (Array.isArray(rj.all_permissions) && rj.all_permissions.length)
        ? rj.all_permissions.filter(x => typeof x === 'string' && x)
        : ALL_PERMISSIONS.slice()
      roles.value = (Array.isArray(rj.roles) ? rj.roles : []).map(normalizeRole).filter(r => r.name)
      rolesErr.value = ''
    } else {
      rolesErr.value = rawErr(rj, '读取角色失败')
    }
  } else {
    rolesErr.value = fmtErr(rRes.reason)
  }

  if (uRes.status === 'fulfilled') {
    const uj = uRes.value
    if (uj && uj.ok === true) {
      users.value = (Array.isArray(uj.users) ? uj.users : []).map(normalizeUser).filter(u => u.username)
      usersErr.value = ''
    } else {
      usersErr.value = rawErr(uj, '读取用户失败')
    }
  } else {
    usersErr.value = fmtErr(uRes.reason)
  }

  const preferred = opts.preserveRole || UI.role
  if (!roles.value.some(r => r.name === preferred)) {
    UI.role = roles.value.length ? roles.value[0].name : ''
  } else {
    UI.role = preferred
  }
  if (!roles.value.some(r => r.name === UI.nrole)) {
    const real = roles.value.find(r => r.name === 'real')
    UI.nrole = (real && real.name) || (roles.value[0] && roles.value[0].name) || ''
  }
  syncEditPerms()
  loaded.value = true
  busy.load = false
  markState({
    op: 'load', ok: !loadErr.value && !rolesErr.value && !usersErr.value,
    users: users.value.length, roles: roles.value.length,
    error: loadErr.value || rolesErr.value || usersErr.value
  })
}

async function addUser() {
  if (busy.addUser) return
  const name = UI.nname.trim()
  const role = UI.nrole || (roles.value[0] && roles.value[0].name) || ''
  const pwd = UI.npwd || ''
  if (!name) { setMsg('请输入用户名', false); return }
  if (!role) { setMsg('请选择角色', false); return }
  if (pwd.length < 4) { setMsg('口令至少 4 位（登录需要初始口令）', false); return }
  if (users.value.some(u => u.username === name)) { setMsg('用户已存在', false); return }
  busy.addUser = true
  setMsg('', true)
  try {
    const j = await saveUser({ username: name, role, password: pwd, enabled: true })
    if (!alive) return
    if (!j || j.ok !== true) {
      const m = rawErr(j, '创建失败')
      setMsg('创建失败：' + m, false)
      toast('创建用户失败：' + m.slice(0, 120), 'i-x')
      markAction({ op: 'addUser', ok: false, username: name, role, error: m })
      return
    }
    setMsg('已创建用户：' + name + '（角色 ' + role + '）', true)
    UI.nname = ''
    UI.npwd = ''
    toast('已创建用户：' + name + '（角色 ' + role + '）')
    markAction({ op: 'addUser', ok: true, username: name, role })
    await loadAll({ preserveRole: UI.role })
  } catch (e) {
    if (!alive) return
    const m = fmtErr(e)
    setMsg('创建失败：' + m, false)
    toast('创建用户失败：' + m.slice(0, 120), 'i-x')
    markAction({ op: 'addUser', ok: false, username: name, role, error: m })
  } finally {
    busy.addUser = false
  }
}

async function onRoleChange(u, ev) {
  const newRole = ev && ev.target ? ev.target.value : ''
  if (!u || !newRole || busy.userAction) return
  busy.userAction = u.username + ':role'
  usersErr.value = ''
  let err = ''
  try {
    const j = await saveUser({ username: u.username, role: newRole })
    if (!j || j.ok !== true) {
      err = rawErr(j, '修改角色失败')
      if (ev && ev.target) ev.target.value = u.role
      toast('修改角色失败：' + err.slice(0, 120), 'i-x')
    } else {
      toast('已变更 ' + u.username + ' 的角色 → ' + newRole)
    }
    markAction({ op: 'setUserRole', ok: !err, username: u.username, role: newRole, error: err })
  } catch (e) {
    err = fmtErr(e)
    if (ev && ev.target) ev.target.value = u.role
    toast('修改角色失败：' + err.slice(0, 120), 'i-x')
    markAction({ op: 'setUserRole', ok: false, username: u.username, role: newRole, error: err })
  }
  busy.userAction = ''
  if (!alive) return
  await loadAll({ preserveRole: UI.role })
  if (err) usersErr.value = err
}

async function toggleUser(u) {
  if (!u || busy.userAction) return
  const willEnable = !u.enabled
  busy.userAction = u.username + ':toggle'
  usersErr.value = ''
  let err = ''
  try {
    const j = await saveUser({ username: u.username, enabled: willEnable })
    if (!j || j.ok !== true) {
      err = rawErr(j, '更新状态失败')
      toast('更新状态失败：' + err.slice(0, 120), 'i-x')
    } else {
      toast('已' + (willEnable ? '启用' : '禁用') + '用户 ' + u.username)
    }
    markAction({ op: 'toggleUser', ok: !err, username: u.username, enabled: willEnable, error: err })
  } catch (e) {
    err = fmtErr(e)
    toast('更新状态失败：' + err.slice(0, 120), 'i-x')
    markAction({ op: 'toggleUser', ok: false, username: u.username, enabled: willEnable, error: err })
  }
  busy.userAction = ''
  if (!alive) return
  if (!err) {
    await loadAll({ preserveRole: UI.role })
  } else {
    usersErr.value = err
  }
}

async function removeUser(u) {
  if (!u || deleteBlocked(u) || busy.userAction) return
  const yes = await confirmDlg({
    title: '删除用户',
    target: '用户：' + u.username,
    message: '将删除服务端用户账号，操作不可恢复。',
    detail: 'POST /api/security/users/delete\n' + JSON.stringify({ username: u.username }),
    okText: '确认删除',
    danger: true
  })
  if (!yes || !alive) return
  busy.userAction = u.username + ':delete'
  usersErr.value = ''
  let err = ''
  try {
    const j = await deleteUser(u.username)
    if (!j || j.ok !== true) {
      err = rawErr(j, '删除用户失败')
      toast('删除用户失败：' + err.slice(0, 120), 'i-x')
    } else {
      toast('已删除用户：' + u.username, 'i-x')
    }
    markAction({ op: 'deleteUser', ok: !err, username: u.username, error: err })
  } catch (e) {
    err = fmtErr(e)
    toast('删除用户失败：' + err.slice(0, 120), 'i-x')
    markAction({ op: 'deleteUser', ok: false, username: u.username, error: err })
  }
  busy.userAction = ''
  if (!alive) return
  if (err) {
    usersErr.value = err
  } else {
    await loadAll({ preserveRole: UI.role })
  }
}

/* ---------- 用户自定义权限弹窗 ---------- */
function openUserPerms(u) {
  if (!u) return
  const perms = {}
  orderedPermKeys.value.forEach(k => { perms[k] = (u.permissions || []).includes(k) })
  userPermModal.username = u.username
  userPermModal.role = u.role
  userPermModal.custom = !!u.custom_permissions
  userPermModal.perms = perms
  userPermModal.err = ''
  userPermModal.busy = false
  userPermModal.open = true
}
function closeUserPerms() {
  if (userPermModal.busy) return
  userPermModal.open = false
  userPermModal.err = ''
}
function setUserPermsAll(val) {
  orderedPermKeys.value.forEach(k => { userPermModal.perms[k] = !!val })
}
async function saveUserPerms() {
  if (userPermModal.busy) return
  userPermModal.busy = true
  userPermModal.err = ''
  try {
    const perms = orderedPermKeys.value.filter(k => !!userPermModal.perms[k])
    const j = await saveUser({ username: userPermModal.username, permissions: perms })
    if (!alive) return
    if (!j || j.ok !== true) {
      userPermModal.err = rawErr(j, '保存用户权限失败')
      return
    }
    toast('已保存用户 ' + userPermModal.username + ' 的自定义权限')
    markAction({ op: 'saveUserPerms', ok: true, username: userPermModal.username,
                 permissions: perms })
    userPermModal.open = false
    await loadAll({ preserveRole: UI.role })
  } catch (e) {
    if (!alive) return
    userPermModal.err = fmtErr(e)
  } finally {
    userPermModal.busy = false
  }
}
async function resetUserPerms() {
  if (userPermModal.busy) return
  userPermModal.busy = true
  userPermModal.err = ''
  try {
    const j = await saveUser({ username: userPermModal.username, custom_permissions: false })
    if (!alive) return
    if (!j || j.ok !== true) {
      userPermModal.err = rawErr(j, '恢复角色权限失败')
      return
    }
    toast('用户 ' + userPermModal.username + ' 已恢复跟随角色权限')
    markAction({ op: 'resetUserPerms', ok: true, username: userPermModal.username })
    userPermModal.open = false
    await loadAll({ preserveRole: UI.role })
  } catch (e) {
    if (!alive) return
    userPermModal.err = fmtErr(e)
  } finally {
    userPermModal.busy = false
  }
}

/* ---------- 重置口令弹窗 ---------- */
const pwdModal = reactive({ open: false, username: '', pwd: '', err: '', busy: false })

function openResetPwd(u) {
  if (!u) return
  pwdModal.open = true
  pwdModal.username = u.username
  pwdModal.pwd = ''
  pwdModal.err = ''
  pwdModal.busy = false
}

function closePwdModal() {
  if (pwdModal.busy) return
  pwdModal.open = false
  pwdModal.pwd = ''
  pwdModal.err = ''
}

async function submitResetPwd() {
  if (pwdModal.busy) return
  if ((pwdModal.pwd || '').length < 4) {
    pwdModal.err = '口令至少 4 位'
    return
  }
  pwdModal.busy = true
  pwdModal.err = ''
  const target = pwdModal.username
  const pwd = pwdModal.pwd
  try {
    const j = await saveUser({ username: target, password: pwd })
    if (!alive) return
    if (!j || j.ok !== true) {
      const m = rawErr(j, '重置失败')
      pwdModal.err = '重置失败：' + m
      markAction({ op: 'resetPassword', ok: false, username: target, error: m })
      return
    }
    toast('已重置 ' + target + ' 的口令')
    pwdModal.open = false
    pwdModal.pwd = ''
    markAction({ op: 'resetPassword', ok: true, username: target })
    await loadAll({ preserveRole: UI.role })
  } catch (e) {
    const m = fmtErr(e)
    pwdModal.err = '重置失败：' + m
    markAction({ op: 'resetPassword', ok: false, username: target, error: m })
  } finally {
    pwdModal.busy = false
  }
}

/* ---------- 修改当前登录用户口令 ---------- */
const selfPwd = reactive({ open: false, old: '', neu: '', err: '', busy: false })

function openSelfPwd() {
  selfPwd.open = true
  selfPwd.old = ''
  selfPwd.neu = ''
  selfPwd.err = ''
  selfPwd.busy = false
}

function closeSelfPwd() {
  if (selfPwd.busy) return
  selfPwd.open = false
  selfPwd.old = ''
  selfPwd.neu = ''
  selfPwd.err = ''
}

async function submitSelfPwd() {
  if (selfPwd.busy) return
  selfPwd.busy = true
  selfPwd.err = ''
  try {
    const j = await changePassword(selfPwd.old, selfPwd.neu)
    if (!alive) return
    if (!j || j.ok !== true) {
      const m = rawErr(j, '修改口令失败')
      selfPwd.err = m
      markAction({ op: 'changePassword', ok: false, error: m })
      return
    }
    toast('口令已修改')
    selfPwd.open = false
    selfPwd.old = ''
    selfPwd.neu = ''
    markAction({ op: 'changePassword', ok: true })
  } catch (e) {
    const m = fmtErr(e)
    selfPwd.err = m
    markAction({ op: 'changePassword', ok: false, error: m })
  } finally {
    selfPwd.busy = false
  }
}

/* ---------- 角色管理 ---------- */
function selectedPermissions() {
  const perms = []
  orderedPermKeys.value.forEach(k => { if (editPerms[k]) perms.push(k) })
  return perms
}

async function persistSelectedRole(successText) {
  const r = selectedRole.value
  if (!r) return false
  if (isBuiltinRole(r)) { toast('内置角色权限固定', 'i-x'); return false }
  if (busy.saveRole) return false
  busy.saveRole = true
  rolesErr.value = ''
  const perms = selectedPermissions()
  try {
    const j = await saveRole({ name: r.name, description: r.description || '', permissions: perms })
    if (!alive) return false
    if (!j || j.ok !== true) {
      const m = rawErr(j, '保存权限失败')
      syncEditPerms()
      rolesErr.value = m
      toast('保存权限失败：' + m.slice(0, 120), 'i-x')
      markAction({ op: 'saveRole', ok: false, name: r.name, permissions: perms, error: m })
      return false
    }
    toast(successText || ('角色 ' + r.name + ' 权限已保存（/api/security/roles）'))
    markAction({ op: 'saveRole', ok: true, name: r.name, permissions: perms })
    await loadAll({ preserveRole: r.name })
    return true
  } catch (e) {
    if (!alive) return false
    const m = fmtErr(e)
    syncEditPerms()
    rolesErr.value = m
    toast('保存权限失败：' + m.slice(0, 120), 'i-x')
    markAction({ op: 'saveRole', ok: false, name: r.name, permissions: perms, error: m })
    return false
  } finally {
    busy.saveRole = false
  }
}

function saveSelectedRole() {
  const r = selectedRole.value
  if (!r || isBuiltinRole(r)) return
  persistSelectedRole('角色 ' + r.name + ' 权限已保存（/api/security/roles）')
}

function setAllPerms(val) {
  const r = selectedRole.value
  if (!r || isBuiltinRole(r) || busy.saveRole) return
  orderedPermKeys.value.forEach(k => { editPerms[k] = !!val })
  const text = val
    ? ('已为 ' + r.name + ' 全选 ' + permTotal.value + ' 项权限')
    : ('已清空 ' + r.name + ' 的权限')
  persistSelectedRole(text)
}

function clearDdlPerms() {
  const r = selectedRole.value
  if (!r || isBuiltinRole(r) || busy.saveRole) return
  editPerms['ddl:create'] = false
  editPerms['ddl:alter'] = false
  editPerms['ddl:drop'] = false
  persistSelectedRole('已清空 ' + r.name + ' 的 DDL 权限')
}

function toggleEnforceMask(ev) {
  const r = selectedRole.value
  if (!r || isBuiltinRole(r)) return
  const on = !!(ev && ev.target ? ev.target.checked : ev)
  if (on) {
    editPerms['data:real'] = false
    editPerms['data:edit'] = false
    editPerms['ddl:create'] = false
    editPerms['ddl:alter'] = false
    editPerms['ddl:drop'] = false
    editPerms['ddl:maintenance'] = false
    editPerms['routine:execute'] = false
  } else {
    editPerms['data:real'] = true
  }
}

async function addRole() {
  if (busy.addRole) return
  const n = UI.rnew.trim()
  if (!n) { toast('请输入角色名', 'i-x'); return }
  if (roles.value.some(r => r.name === n)) { toast('角色已存在', 'i-x'); return }
  busy.addRole = true
  rolesErr.value = ''
  try {
    const j = await saveRole({ name: n, description: '', permissions: ['data:real'] })
    if (!alive) return
    if (!j || j.ok !== true) {
      const m = rawErr(j, '创建角色失败')
      rolesErr.value = m
      toast('创建角色失败：' + m.slice(0, 120), 'i-x')
      markAction({ op: 'addRole', ok: false, name: n, error: m })
      return
    }
    const savedName = (j.role && (j.role.name || j.role.role)) || n
    UI.rnew = ''
    UI.role = savedName
    toast('已创建角色：' + savedName)
    markAction({ op: 'addRole', ok: true, name: savedName })
    await loadAll({ preserveRole: savedName })
  } catch (e) {
    if (!alive) return
    const m = fmtErr(e)
    rolesErr.value = m
    toast('创建角色失败：' + m.slice(0, 120), 'i-x')
    markAction({ op: 'addRole', ok: false, name: n, error: m })
  } finally {
    busy.addRole = false
  }
}

async function removeSelectedRole() {
  const r = selectedRole.value
  if (!r || isBuiltinRole(r) || busy.delRole) return
  const yes = await confirmDlg({
    title: '删除角色',
    target: '角色：' + r.name,
    message: '将删除服务端 RBAC 角色；仍有用户使用该角色时后端会拒绝删除。',
    detail: 'POST /api/security/roles/delete\n' + JSON.stringify({ name: r.name }),
    okText: '确认删除',
    danger: true
  })
  if (!yes || !alive) return
  busy.delRole = true
  rolesErr.value = ''
  let err = ''
  try {
    const j = await deleteRole(r.name)
    if (!j || j.ok !== true) {
      err = rawErr(j, '删除角色失败')
      toast('删除角色失败：' + err.slice(0, 120), 'i-x')
    } else {
      toast('已删除角色：' + r.name, 'i-x')
    }
    markAction({ op: 'deleteRole', ok: !err, name: r.name, error: err })
  } catch (e) {
    err = fmtErr(e)
    toast('删除角色失败：' + err.slice(0, 120), 'i-x')
    markAction({ op: 'deleteRole', ok: false, name: r.name, error: err })
  }
  busy.delRole = false
  if (!alive) return
  if (err) {
    rolesErr.value = err
  } else {
    UI.role = ''
    await loadAll()
  }
}

/* ---------- 二次确认弹窗 ---------- */
const confirmBox = reactive({
  open: false, title: '', target: '', message: '', detail: '',
  okText: '确认', danger: false, resolve: null
})

function confirmDlg(opts) {
  return new Promise(resolve => {
    Object.assign(confirmBox, {
      open: true,
      title: opts.title || '确认操作',
      target: opts.target || '',
      message: opts.message || '',
      detail: opts.detail || '',
      okText: opts.okText || '确认',
      danger: !!opts.danger,
      resolve
    })
  })
}

function resolveConfirm(yes) {
  const fn = confirmBox.resolve
  confirmBox.open = false
  confirmBox.resolve = null
  if (fn) fn(!!yes)
}

onMounted(() => {
  loadAll()
})

onBeforeUnmount(() => {
  alive = false
  loadSeq++
  if (confirmBox.resolve) resolveConfirm(false)
})
</script>

<template>
  <div class="pane active" :data-tab="tab && tab.id">
    <div class="pane-body">
      <div id="urWrap">
        <div class="ur-head">
          <div class="ur-tabs">
            <button type="button" class="ur-tab" :class="{ on: UI.tab === 'users' }" data-ut="users" @click="UI.tab = 'users'">
              <svg class="ic"><use href="#i-key"/></svg>用户（{{ users.length }}）
            </button>
            <button type="button" class="ur-tab" :class="{ on: UI.tab === 'roles' }" data-ut="roles" @click="UI.tab = 'roles'">
              <svg class="ic"><use href="#i-key"/></svg>角色与权限（{{ roles.length }}）
            </button>
          </div>
          <span class="muted ur-note">uvcat 本地 RBAC · /api/security/users · /api/security/roles · /api/auth/*</span>
          <span class="spacer"></span>
          <span v-if="me" class="muted ur-note ur-me">
            当前登录：<b class="mono">{{ me.username || '—' }}</b> ·
            <span class="badge y">{{ me.role || '—' }}</span>
            <span class="badge" :class="me.auth_enabled ? 'g' : 'n'">auth_enabled · {{ me.auth_enabled ? '已启用' : '未启用' }}</span>
          </span>
          <label class="ur-auth-switch" id="urAuthSwitch" title="POST /api/security/config · 兼容开关：登录页始终需要登录/令牌，不能绕过" style="display:inline-flex;align-items:center;gap:6px;font-size:12px;color:var(--fg-muted);white-space:nowrap;cursor:pointer;padding:0 4px">
            <input type="checkbox" id="urAuthEnabled" :checked="!!(me && me.auth_enabled)" :disabled="busy.auth || busy.load" @change="onAuthToggle" style="accent-color:var(--accent);width:14px;height:14px;margin:0">
            <span>启用登录认证</span>
            <span v-if="busy.auth" class="spin"></span>
          </label>
          <label class="ur-auth-switch" id="urLocalLoginSwitch" title="POST /api/security/config · 允许本机回环请求通过「本地 local 直接登录」获取 local/admin 令牌" style="display:inline-flex;align-items:center;gap:6px;font-size:12px;color:var(--fg-muted);white-space:nowrap;cursor:pointer;padding:0 4px">
            <input type="checkbox" id="urLocalLogin" :checked="!!(me && me.local_login_enabled)" :disabled="busy.localLogin || busy.load" @change="onLocalLoginToggle" style="accent-color:var(--accent);width:14px;height:14px;margin:0">
            <span>允许本地 local 直接登录</span>
            <span v-if="busy.localLogin" class="spin"></span>
          </label>
          <button type="button" class="btn ghost" title="修改当前登录用户口令" @click="openSelfPwd">
            <svg class="ic"><use href="#i-key"/></svg>改口令
          </button>
          <button type="button" class="btn ghost" :disabled="busy.load" @click="loadAll()">
            <span v-if="busy.load" class="spin"></span>
            <svg v-else class="ic"><use href="#i-refresh"/></svg>{{ busy.load ? '刷新中…' : '刷新' }}
          </button>
        </div>
        <div v-if="loadErr" id="urHeadErr" class="ur-err">{{ loadErr }}</div>
        <div id="urLocalLoginHint" class="muted" style="font-size:11.5px;line-height:1.55;padding:6px 2px 2px">
          登录页始终生效（未登录不能进入工作台）。关闭「允许本地 local 直接登录」后，本机也只能使用账号密码登录；关闭前必须保留至少一个启用且具有管理权限（如 admin / security:manage）的用户，否则后端会拒绝并保持原配置。
        </div>

        <template v-if="UI.tab === 'users'">
          <div class="card">
            <div class="card-h">
              <svg class="ic"><use href="#i-key"/></svg>
              <span class="bk-ttl">账号列表</span>
              <span class="muted">{{ users.length }} 个用户</span>
            </div>
            <div class="card-b" style="overflow-x:auto">
              <div v-if="usersErr" id="urListErr" class="ur-err">{{ usersErr }}</div>
              <div v-if="busy.load && !users.length" class="muted" style="padding:10px 4px"><span class="spin"></span> 加载中…</div>
              <div v-else-if="!users.length && !usersErr" class="muted" style="padding:10px 4px">{{ usersEmptyHint }}</div>
              <table v-else-if="users.length" class="mini ur-table">
                <thead>
                  <tr>
                    <th>用户</th><th>角色</th><th>状态</th><th>上次登录</th><th>口令</th><th style="text-align:right">操作</th>
                  </tr>
                </thead>
                <tbody>
                  <tr v-for="(u, i) in users" :key="u.username">
                    <td>
                      <b>{{ u.username }}</b>
                      <span v-if="isCurrentUser(u)" class="badge y" style="margin-left:4px">当前登录</span>
                    </td>
                    <td>
                      <select class="inp ur-role" :data-i="i" :value="u.role" :disabled="!!busy.userAction" @change="onRoleChange(u, $event)">
                        <option v-for="r in roles" :key="r.name" :value="r.name">{{ r.name }}</option>
                      </select>
                    </td>
                    <td><span class="badge" :class="u.enabled ? 'g' : 'n'">{{ u.enabled ? '启用' : '禁用' }}</span></td>
                    <td class="mono dim" :title="lastLoginTitle(u)">{{ lastLoginText(u) }}</td>
                    <td>{{ u.has_password ? '已设置' : '未设置' }}</td>
                    <td style="text-align:right;white-space:nowrap">
                      <button type="button" class="btn ghost ur-user-perm" :data-i="i" :data-user="u.username" :disabled="!!busy.userAction" @click="openUserPerms(u)">
                        <svg class="ic"><use href="#i-key"/></svg>权限
                        <span v-if="u.custom_permissions" class="badge y" style="margin-left:3px">自定义</span>
                      </button>
                      <button type="button" class="btn ghost um-pwd ur-pwd" :data-i="i" :disabled="!!busy.userAction" @click="openResetPwd(u)">
                        <svg class="ic"><use href="#i-refresh"/></svg>重置口令
                      </button>
                      <button type="button" class="btn ghost ur-toggle" :disabled="!!busy.userAction" @click="toggleUser(u)">
                        <span v-if="busy.userAction === u.username + ':toggle'" class="spin"></span>
                        <svg v-else class="ic"><use href="#i-check"/></svg>{{ u.enabled ? '禁用' : '启用' }}
                      </button>
                      <button
                        type="button" class="btn ghost um-del ur-del"
                        :data-i="i"
                        :disabled="deleteBlocked(u) || !!busy.userAction"
                        :title="deleteTitle(u)" @click="removeUser(u)">
                        <svg class="ic"><use href="#i-tr"/></svg>删除
                      </button>
                    </td>
                  </tr>
                </tbody>
              </table>
            </div>
          </div>
          <div class="card ur-add">
            <div class="card-h">
              <svg class="ic"><use href="#i-plus-tab"/></svg>
              <span class="bk-ttl">新建用户</span>
              <span class="muted">分配角色后即可登录</span>
            </div>
            <div class="card-b">
              <div class="ur-form">
                <label class="field">用户名
                  <input id="umNewName" v-model="UI.nname" class="inp" placeholder="例如 alice" autocomplete="off">
                </label>
                <label class="field">角色
                  <select id="umNewRole" v-model="UI.nrole" class="inp">
                    <option v-for="r in roles" :key="r.name" :value="r.name">{{ r.name }}</option>
                  </select>
                </label>
                <label class="field">初始口令
                  <input id="umNewPwd" v-model="UI.npwd" class="inp" type="password" placeholder="至少 4 位">
                </label>
                <button type="button" class="btn run" id="umAdd" :disabled="busy.addUser" @click="addUser">
                  <span v-if="busy.addUser" class="spin"></span>
                  <svg v-else class="ic"><use href="#i-plus-tab"/></svg>创建用户
                </button>
              </div>
              <div class="muted" style="font-size:12px;margin-top:8px">写入服务端 RBAC 存储（security store），不再仅保存在浏览器 localStorage；创建后该用户可凭用户名 + 口令登录（需在服务端启用登录认证）。</div>
              <div id="urMsg" class="ur-msg" :class="msg.ok ? 'ok' : 'err'" v-show="msg.text">{{ msg.text }}</div>
            </div>
          </div>
        </template>

        <template v-else>
          <div class="du-grid ur-grid">
            <div class="card">
              <div class="card-h">
                <svg class="ic"><use href="#i-key"/></svg>
                <span class="bk-ttl">角色列表</span>
                <span class="muted">{{ roles.length }} 个角色</span>
              </div>
              <div class="card-b">
                <div v-if="rolesErr" id="urRolesErr" class="ur-err">{{ rolesErr }}</div>
                <div v-if="busy.load && !roles.length" class="muted" style="padding:10px 4px"><span class="spin"></span> 加载中…</div>
                <div v-else id="umRoleList" class="ur-roles">
                  <button
                    v-for="r in roles" :key="r.name" type="button"
                    class="ur-roleitem" :class="{ on: r.name === currentRoleName }"
                    :data-r="r.name" @click="selectRole(r.name)">
                    <span class="ur-rolename">{{ r.name }}</span>
                    <span class="badge" :class="isBuiltinRole(r) ? 'y' : 'n'">{{ isBuiltinRole(r) ? '内置' : '自定义' }}</span>
                    <span v-if="roleEnforcesMask(r)" class="badge n">强制脱敏</span>
                    <span class="spacer"></span>
                    <span class="muted" style="font-size:11.5px">{{ roleCount(r.name) }} 用户</span>
                  </button>
                  <div v-if="!roles.length && !rolesErr" class="muted" style="padding:10px 4px">还没有角色；在下方新增角色。</div>
                </div>
                <div class="ur-newrole">
                  <input id="umNewRoleName" v-model="UI.rnew" class="inp" placeholder="新角色名，例如 data_reader" autocomplete="off" @keyup.enter="addRole">
                  <button type="button" class="btn" id="umAddRole" :disabled="busy.addRole" @click="addRole">
                    <span v-if="busy.addRole" class="spin"></span>
                    <svg v-else class="ic"><use href="#i-plus-tab"/></svg>新增角色
                  </button>
                </div>
              </div>
            </div>

            <div class="card" v-if="selectedRole">
              <div class="card-h">
                <svg class="ic"><use href="#i-key"/></svg>
                <span class="bk-ttl">{{ selectedRole.name }}</span>
                <span class="badge" :class="selectedIsBuiltin ? 'y' : 'n'">{{ selectedIsBuiltin ? '内置角色' : '自定义角色' }}</span>
                <span class="spacer"></span>
                <span v-if="selectedRole.description" class="muted ur-desc">{{ selectedRole.description }}</span>
              </div>
              <div class="card-b">
                <div class="du-sec-t">
                  功能权限（{{ checkedPermCount }} / {{ permTotal }}）
                  <template v-if="selectedIsBuiltin"> · {{ selectedAllPerms ? '内置角色固定拥有全部权限' : '内置角色权限固定' }}</template>
                </div>
                <div class="ur-pgroups">
                  <div v-for="gr in groups" :key="gr.g" class="ur-pg">
                    <div class="ur-pg-t">{{ gr.g }}</div>
                    <div class="um-perm ur-perms">
                      <label v-for="pp in gr.items" :key="pp[0]" :title="selectedIsBuiltin ? '内置角色权限固定' : ''">
                        <input
                          type="checkbox" class="um-p" :data-p="pp[0]"
                          v-model="editPerms[pp[0]]" :disabled="selectedIsBuiltin">
                        {{ pp[1] }}<span class="muted mono" style="font-size:9.5px">{{ pp[0] }}</span>
                      </label>
                    </div>
                  </div>
                </div>
                <label class="ur-check" :title="maskTitle">
                  <input
                    type="checkbox" id="umMask"
                    :checked="selectedEnforceMask" :disabled="selectedIsBuiltin"
                    @change="toggleEnforceMask">
                  强制脱敏（该角色查询敏感列时自动执行脱敏模板）
                </label>
                <div class="ur-actions">
                  <button
                    type="button" class="btn run" id="umSaveRole"
                    :disabled="selectedIsBuiltin || busy.saveRole"
                    :title="selectedIsBuiltin ? '内置角色权限固定' : ''" @click="saveSelectedRole">
                    <span v-if="busy.saveRole" class="spin"></span>
                    <svg v-else class="ic"><use href="#i-check"/></svg>保存权限
                  </button>
                  <button
                    type="button" class="btn ghost" id="umAllPerm"
                    :disabled="selectedIsBuiltin || busy.saveRole" @click="setAllPerms(true)">全选</button>
                  <button
                    type="button" class="btn ghost" id="umClrPerm"
                    :disabled="selectedIsBuiltin || busy.saveRole" @click="setAllPerms(false)">清空</button>
                  <button
                    type="button" class="btn ghost" id="umDenyDdl"
                    :disabled="selectedIsBuiltin || busy.saveRole"
                    :title="selectedIsBuiltin ? '内置角色不可清空 DDL 权限' : ''" @click="clearDdlPerms">清空 DDL 权限</button>
                  <button
                    type="button" class="btn ghost" id="umDelRole"
                    :disabled="selectedIsBuiltin || busy.delRole"
                    :title="selectedIsBuiltin ? '内置角色不可删除' : ''" @click="removeSelectedRole">
                    <span v-if="busy.delRole" class="spin"></span>
                    <svg v-else class="ic"><use href="#i-tr"/></svg>删除角色
                  </button>
                </div>
                <div class="muted ur-note" style="margin-top:8px">角色权限通过 POST /api/security/roles 保存到服务端 security store，修改立即生效。</div>
              </div>
            </div>
            <div v-else class="card">
              <div class="card-b muted" style="padding:10px 4px">
                <template v-if="busy.load">加载中…</template>
                <template v-else-if="rolesErr">角色加载失败，详见左侧错误。</template>
                <template v-else>暂无角色数据</template>
              </div>
            </div>
          </div>
        </template>
      </div>

      <!-- 用户自定义权限 -->
      <div v-if="userPermModal.open" id="urUserPermModal" class="modal-backdrop" style="z-index:280" @click.self="closeUserPerms">
        <div class="modal" style="width:720px;max-width:96vw" role="dialog" aria-modal="true">
          <div class="modal-h">
            <svg class="ic"><use href="#i-key"/></svg>
            <span>用户权限 · {{ userPermModal.username }}（角色 {{ userPermModal.role }}）</span>
            <span class="spacer"></span>
            <button type="button" class="icon-btn" title="关闭" @click="closeUserPerms"><svg class="ic"><use href="#i-x"/></svg></button>
          </div>
          <div class="modal-b" style="max-height:62vh;overflow:auto">
            <div class="muted" style="font-size:12px;margin-bottom:8px">
              勾选即按用户自定义权限覆盖角色权限（POST /api/security/users，permissions 数组）；「恢复跟随角色」会清除自定义权限覆盖。
            </div>
            <div class="ur-pgroups">
              <div v-for="gr in groups" :key="gr.g" class="ur-pg">
                <div class="ur-pg-t">{{ gr.g }}</div>
                <div class="um-perm ur-perms">
                  <label v-for="pp in gr.items" :key="pp[0]">
                    <input type="checkbox" class="um-up" :data-p="pp[0]" v-model="userPermModal.perms[pp[0]]" :disabled="userPermModal.busy">
                    {{ pp[1] }}<span class="muted mono" style="font-size:9.5px">{{ pp[0] }}</span>
                  </label>
                </div>
              </div>
            </div>
            <div v-if="userPermModal.err" id="urUserPermMsg" class="ur-err">{{ userPermModal.err }}</div>
          </div>
          <div class="modal-f">
            <button type="button" class="btn ghost" id="urUserPermAll" :disabled="userPermModal.busy" @click="setUserPermsAll(true)">全选</button>
            <button type="button" class="btn ghost" id="urUserPermNone" :disabled="userPermModal.busy" @click="setUserPermsAll(false)">清空</button>
            <button type="button" class="btn ghost" id="urUserPermReset" :disabled="userPermModal.busy" @click="resetUserPerms">恢复跟随角色</button>
            <span class="spacer"></span>
            <button type="button" class="btn ghost" id="urUserPermCancel" :disabled="userPermModal.busy" @click="closeUserPerms">取消</button>
            <button type="button" class="btn run" id="urUserPermSave" :disabled="userPermModal.busy" @click="saveUserPerms">
              <span v-if="userPermModal.busy" class="spin"></span>
              <svg v-else class="ic"><use href="#i-check"/></svg>保存权限
            </button>
          </div>
        </div>
      </div>

      <!-- 重置口令 -->
      <div v-if="pwdModal.open" id="urPwdModal" class="modal-backdrop" style="z-index:280" @click.self="closePwdModal">
        <div class="modal" style="width:460px" role="dialog" aria-modal="true">
          <div class="modal-h">
            <svg class="ic"><use href="#i-key"/></svg>
            <span>重置口令 · {{ pwdModal.username }}</span>
            <span class="spacer"></span>
            <button type="button" class="icon-btn" title="关闭" @click="closePwdModal"><svg class="ic"><use href="#i-x"/></svg></button>
          </div>
          <div class="modal-b">
            <div class="muted" style="font-size:12px">目标用户：<b class="mono">{{ pwdModal.username }}</b> · POST /api/security/users（仅提交 username + password，口令不会记录到页面日志）</div>
            <label class="field">新口令
              <input id="urPwdNew" v-model="pwdModal.pwd" class="inp" type="password" placeholder="至少 4 位" autocomplete="new-password" @keyup.enter="submitResetPwd">
            </label>
            <div v-if="pwdModal.err" id="urPwdMsg" class="ur-err">{{ pwdModal.err }}</div>
          </div>
          <div class="modal-f">
            <span class="spacer"></span>
            <button type="button" id="urPwdCancel" class="btn ghost" @click="closePwdModal">取消</button>
            <button type="button" id="urPwdSave" class="btn run" :disabled="pwdModal.busy" @click="submitResetPwd">
              <span v-if="pwdModal.busy" class="spin"></span>
              <svg v-else class="ic"><use href="#i-check"/></svg>保存
            </button>
          </div>
        </div>
      </div>

      <!-- 修改当前登录用户口令 -->
      <div v-if="selfPwd.open" id="urSelfPwdModal" class="modal-backdrop" style="z-index:280" @click.self="closeSelfPwd">
        <div class="modal" style="width:460px" role="dialog" aria-modal="true">
          <div class="modal-h">
            <svg class="ic"><use href="#i-key"/></svg>
            <span>修改我的口令</span>
            <span class="spacer"></span>
            <button type="button" class="icon-btn" title="关闭" @click="closeSelfPwd"><svg class="ic"><use href="#i-x"/></svg></button>
          </div>
          <div class="modal-b">
            <div class="muted" style="font-size:12px">当前登录：<span class="mono">{{ meUsername || '—' }}</span> · POST /api/security/password（原口令由服务端校验，口令不会记录到页面日志）</div>
            <label class="field">原口令
              <input id="urSelfOld" v-model="selfPwd.old" class="inp" type="password" placeholder="当前口令" autocomplete="current-password">
            </label>
            <label class="field">新口令
              <input id="urSelfNew" v-model="selfPwd.neu" class="inp" type="password" placeholder="至少 4 位" autocomplete="new-password" @keyup.enter="submitSelfPwd">
            </label>
            <div v-if="selfPwd.err" id="urSelfPwdMsg" class="ur-err">{{ selfPwd.err }}</div>
          </div>
          <div class="modal-f">
            <span class="spacer"></span>
            <button type="button" id="urSelfCancel" class="btn ghost" @click="closeSelfPwd">取消</button>
            <button type="button" id="urSelfSave" class="btn run" :disabled="selfPwd.busy" @click="submitSelfPwd">
              <span v-if="selfPwd.busy" class="spin"></span>
              <svg v-else class="ic"><use href="#i-check"/></svg>保存
            </button>
          </div>
        </div>
      </div>

      <!-- 二次确认 -->
      <div v-if="confirmBox.open" id="urConfirmModal" class="modal-backdrop" style="z-index:280" @click.self="resolveConfirm(false)">
        <div class="modal" style="width:460px" role="dialog" aria-modal="true">
          <div class="modal-h">
            <svg class="ic"><use :href="confirmBox.danger ? '#i-tr' : '#i-check'"/></svg>
            <span>{{ confirmBox.title }}</span>
            <span class="spacer"></span>
            <button type="button" class="icon-btn" title="关闭" @click="resolveConfirm(false)"><svg class="ic"><use href="#i-x"/></svg></button>
          </div>
          <div class="modal-b">
            <div v-if="confirmBox.target" class="mono" style="font-size:12px;color:var(--fg-muted);white-space:pre-wrap">{{ confirmBox.target }}</div>
            <div v-if="confirmBox.message" style="font-size:12.5px;line-height:1.55">{{ confirmBox.message }}</div>
            <pre v-if="confirmBox.detail" class="ur-pre">{{ confirmBox.detail }}</pre>
          </div>
          <div class="modal-f">
            <button type="button" id="urConfirmCancel" class="btn ghost" @click="resolveConfirm(false)">取消</button>
            <span class="spacer"></span>
            <button type="button" id="urConfirmOk" class="btn" :class="confirmBox.danger ? 'danger' : 'run'" @click="resolveConfirm(true)">{{ confirmBox.okText }}</button>
          </div>
        </div>
      </div>
    </div>
  </div>
</template>

<style>
#urWrap{max-width:100%;min-width:0}
#urWrap .ur-me{display:inline-flex;align-items:center;gap:6px;flex-wrap:wrap;min-width:0}
#urWrap .ur-err,.modal .ur-err{color:var(--danger);font-size:12px;white-space:pre-wrap;word-break:break-word;margin:8px 0;line-height:1.55}
#urWrap .ur-msg{font-family:var(--font-mono);font-size:12px;margin-top:10px;line-height:1.55;word-break:break-word}
#urWrap .ur-msg.ok{color:var(--ok,var(--accent))}
#urWrap .ur-msg.err{color:var(--danger)}
#urWrap .ur-desc{font-size:11.5px;min-width:0;overflow-wrap:anywhere}
#urWrap .ur-grid>.card{min-width:0}
.ur-pre{margin:0;white-space:pre-wrap;word-break:break-word;font-size:12px;background:var(--bg);border:1px solid var(--border-soft);border-radius:8px;padding:8px;font-family:var(--font-mono)}
@media (max-width:1000px){
  .ur-grid{grid-template-columns:1fr}
}
@media (max-width:820px){
  #urWrap .ur-head{gap:8px}
  #urWrap .ur-tabs{width:100%}
  #urWrap .ur-tab{flex:1;justify-content:center;min-height:34px}
  #urWrap .ur-head>.spacer{display:none}
  #urWrap .ur-form{grid-template-columns:1fr}
  #urWrap .ur-form .btn.run{min-height:38px;justify-content:center}
  #urWrap .ur-actions .btn{min-height:34px}
  #urWrap .card-h{flex-wrap:wrap}
  #urWrap .ur-roleitem{flex-wrap:wrap;min-width:0}
  #urWrap .ur-rolename{min-width:0;overflow-wrap:anywhere}
  #urWrap .ur-newrole .inp{min-width:0}
  #urWrap .ur-perms label{min-width:0}
  .ur-grid .um-perm.ur-perms{grid-template-columns:1fr!important}
}
</style>
