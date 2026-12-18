<script setup>
import { ref, reactive, computed, onMounted, onBeforeUnmount } from 'vue'
import { toast } from '../../../store'
import {
  fetchStatus, fetchUsers, saveUser, deleteUser,
  fetchRoles, saveRole, deleteRole, changePassword,
  rawErr, fmtErr
} from './user-roles/userRolesApi'
import {
  ALL_PERMISSIONS, orderedPermissions, permissionGroups, isBuiltinRole,
  normalizeRole, normalizeUser, fmtTs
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
      return
    }
    setMsg('已创建用户 ' + name + '（角色 ' + role + '）', true)
    UI.nname = ''
    UI.npwd = ''
    toast('已创建登录用户：' + name + '（角色 ' + role + '）')
    await loadAll({ preserveRole: UI.role })
  } catch (e) {
    if (!alive) return
    const m = fmtErr(e)
    setMsg('创建失败：' + m, false)
    toast('创建用户失败：' + m.slice(0, 120), 'i-x')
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
      toast('修改角色失败：' + err.slice(0, 120), 'i-x')
    } else {
      toast('已变更 ' + u.username + ' 的角色 → ' + newRole)
    }
  } catch (e) {
    err = fmtErr(e)
    toast('修改角色失败：' + err.slice(0, 120), 'i-x')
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
  } catch (e) {
    err = fmtErr(e)
    toast('更新状态失败：' + err.slice(0, 120), 'i-x')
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
      toast('已删除用户 ' + u.username, 'i-x')
    }
  } catch (e) {
    err = fmtErr(e)
    toast('删除用户失败：' + err.slice(0, 120), 'i-x')
  }
  busy.userAction = ''
  if (!alive) return
  if (err) {
    usersErr.value = err
  } else {
    await loadAll({ preserveRole: UI.role })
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
}

async function submitResetPwd() {
  if (pwdModal.busy) return
  if ((pwdModal.pwd || '').length < 4) {
    pwdModal.err = '口令至少 4 位'
    return
  }
  pwdModal.busy = true
  pwdModal.err = ''
  try {
    const j = await saveUser({ username: pwdModal.username, password: pwdModal.pwd })
    if (!alive) return
    if (!j || j.ok !== true) {
      pwdModal.err = '重置失败：' + rawErr(j, '重置失败')
      return
    }
    toast('已重置 ' + pwdModal.username + ' 的口令')
    pwdModal.open = false
    await loadAll({ preserveRole: UI.role })
  } catch (e) {
    pwdModal.err = '重置失败：' + fmtErr(e)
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
}

async function submitSelfPwd() {
  if (selfPwd.busy) return
  selfPwd.busy = true
  selfPwd.err = ''
  try {
    const j = await changePassword(selfPwd.old, selfPwd.neu)
    if (!alive) return
    if (!j || j.ok !== true) {
      selfPwd.err = rawErr(j, '修改口令失败')
      return
    }
    toast('口令已修改')
    selfPwd.open = false
  } catch (e) {
    selfPwd.err = fmtErr(e)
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
      rolesErr.value = m
      toast('保存权限失败：' + m.slice(0, 120), 'i-x')
      return false
    }
    toast(successText || ('角色 ' + r.name + ' 权限已保存（/api/security/roles）'))
    await loadAll({ preserveRole: r.name })
    return true
  } catch (e) {
    if (!alive) return false
    const m = fmtErr(e)
    rolesErr.value = m
    toast('保存权限失败：' + m.slice(0, 120), 'i-x')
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
      return
    }
    const savedName = (j.role && (j.role.name || j.role.role)) || n
    UI.rnew = ''
    UI.role = savedName
    toast('已创建角色：' + savedName)
    await loadAll({ preserveRole: savedName })
  } catch (e) {
    if (!alive) return
    const m = fmtErr(e)
    rolesErr.value = m
    toast('创建角色失败：' + m.slice(0, 120), 'i-x')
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
  } catch (e) {
    err = fmtErr(e)
    toast('删除角色失败：' + err.slice(0, 120), 'i-x')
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
          <button type="button" class="btn ghost" title="修改当前登录用户口令" @click="openSelfPwd">
            <svg class="ic"><use href="#i-key"/></svg>改口令
          </button>
          <button type="button" class="btn ghost" :disabled="busy.load" @click="loadAll()">
            <span v-if="busy.load" class="spin"></span>
            <svg v-else class="ic"><use href="#i-refresh"/></svg>{{ busy.load ? '刷新中…' : '刷新' }}
          </button>
        </div>
        <div v-if="loadErr" id="urHeadErr" class="ur-err">{{ loadErr }}</div>

        <template v-if="UI.tab === 'users'">
          <div class="card">
            <div class="card-h">
              <svg class="ic"><use href="#i-key"/></svg>
              <span class="bk-ttl">账号列表</span>
              <span class="muted">{{ users.length }} 个用户</span>
            </div>
            <div class="card-b" style="overflow-x:auto">
              <div v-if="usersErr" id="urListErr" class="ur-err">{{ usersErr }}</div>
              <div v-if="busy.load && !users.length" class="muted" style="padding:10px 4px">加载中…</div>
              <div v-else-if="!users.length" class="muted" style="padding:10px 4px">还没有用户；在下方新建用户（当前服务未启用登录，启用后即可登录）。</div>
              <table v-else class="mini ur-table">
                <thead>
                  <tr>
                    <th>用户</th><th>角色</th><th>状态</th><th>口令</th><th>创建时间</th><th style="text-align:right">操作</th>
                  </tr>
                </thead>
                <tbody>
                  <tr v-for="u in users" :key="u.username">
                    <td>
                      <b>{{ u.username }}</b>
                      <span v-if="isCurrentUser(u)" class="badge y" style="margin-left:4px">当前登录</span>
                    </td>
                    <td>
                      <select class="inp ur-role" :value="u.role" :disabled="!!busy.userAction" @change="onRoleChange(u, $event)">
                        <option v-for="r in roles" :key="r.name" :value="r.name">{{ r.name }}</option>
                      </select>
                    </td>
                    <td><span class="badge" :class="u.enabled ? 'g' : 'n'">{{ u.enabled ? '启用' : '禁用' }}</span></td>
                    <td><span class="badge" :class="u.has_password ? 'g' : 'n'">{{ u.has_password ? '已设置' : '未设置' }}</span></td>
                    <td class="mono dim">{{ fmtTs(u.created_at_ms) }}</td>
                    <td style="text-align:right;white-space:nowrap">
                      <button type="button" class="btn ghost ur-pwd" @click="openResetPwd(u)">
                        <svg class="ic"><use href="#i-refresh"/></svg>重置口令
                      </button>
                      <button type="button" class="btn ghost ur-toggle" :disabled="!!busy.userAction" @click="toggleUser(u)">
                        <span v-if="busy.userAction === u.username + ':toggle'" class="spin"></span>
                        <svg v-else class="ic"><use href="#i-check"/></svg>{{ u.enabled ? '禁用' : '启用' }}
                      </button>
                      <button
                        type="button" class="btn ghost ur-del"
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
              <span class="muted">角色由 /api/security/roles 提供</span>
            </div>
            <div class="card-b">
              <div class="ur-form">
                <label class="field">用户名
                  <input id="umNewName" v-model="UI.nname" class="inp" placeholder="例如 alice" autocomplete="off">
                </label>
                <label class="field">角色
                  <select id="umNewRole" v-model="UI.nrole" class="inp">
                    <option v-for="r in roles" :key="r.name" :value="r.name">
                      {{ r.name }}{{ r.builtin ? '（内置）' : '' }}
                    </option>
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
              <div class="muted" style="font-size:12px;margin-top:8px">写入服务端 RBAC 存储（security store），不再仅保存在浏览器 localStorage。</div>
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
                <div v-if="busy.load && !roles.length" class="muted" style="padding:10px 4px">加载中…</div>
                <div v-else id="umRoleList" class="ur-roles">
                  <button
                    v-for="r in roles" :key="r.name" type="button"
                    class="ur-roleitem" :class="{ on: r.name === currentRoleName }"
                    :data-r="r.name" @click="selectRole(r.name)">
                    <span class="ur-rolename">{{ r.name }}</span>
                    <span class="badge" :class="isBuiltinRole(r) ? 'y' : 'n'">{{ isBuiltinRole(r) ? '内置' : '自定义' }}</span>
                    <span v-if="r.name === 'masked'" class="badge n">强制脱敏</span>
                    <span class="spacer"></span>
                    <span class="muted" style="font-size:11.5px">{{ roleCount(r.name) }} 用户</span>
                  </button>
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
                <span v-if="selectedRole.description" class="muted">{{ selectedRole.description }}</span>
              </div>
              <div class="card-b">
                <div class="du-sec-t">
                  功能权限（{{ checkedPermCount }} / {{ permTotal }}）
                  <template v-if="selectedIsBuiltin"> · 内置角色权限固定</template>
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
                <label class="ur-check" title="强制脱敏由内置 masked 角色控制">
                  <input type="checkbox" id="umMask" :checked="selectedRole.name === 'masked'" disabled>
                  强制脱敏（该角色查询敏感列时自动执行脱敏模板）
                </label>
                <div class="ur-actions">
                  <button
                    type="button" class="btn run" id="umSaveRole"
                    :disabled="selectedIsBuiltin || busy.saveRole" @click="saveSelectedRole">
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
                <div class="muted ur-note" style="margin-top:8px">角色权限通过 POST /api/security/roles 保存到服务端 security store。</div>
              </div>
            </div>
            <div v-else class="card">
              <div class="card-b muted">暂无角色数据</div>
            </div>
          </div>
        </template>
      </div>

      <!-- 重置口令 -->
      <div v-if="pwdModal.open" class="modal-backdrop" style="z-index:280" @click.self="closePwdModal">
        <div class="modal" style="width:460px" role="dialog" aria-modal="true">
          <div class="modal-h">
            <svg class="ic"><use href="#i-key"/></svg>
            <span>重置口令 · {{ pwdModal.username }}</span>
            <span class="spacer"></span>
            <button type="button" class="icon-btn" title="关闭" @click="closePwdModal"><svg class="ic"><use href="#i-x"/></svg></button>
          </div>
          <div class="modal-b">
            <label class="field">新口令
              <input v-model="pwdModal.pwd" class="inp" type="password" placeholder="至少 4 位" @keyup.enter="submitResetPwd">
            </label>
            <div v-if="pwdModal.err" class="ur-err">{{ pwdModal.err }}</div>
          </div>
          <div class="modal-f">
            <span class="spacer"></span>
            <button type="button" class="btn ghost" @click="closePwdModal">取消</button>
            <button type="button" class="btn run" :disabled="pwdModal.busy" @click="submitResetPwd">
              <span v-if="pwdModal.busy" class="spin"></span>
              <svg v-else class="ic"><use href="#i-check"/></svg>保存
            </button>
          </div>
        </div>
      </div>

      <!-- 修改当前登录用户口令 -->
      <div v-if="selfPwd.open" class="modal-backdrop" style="z-index:280" @click.self="closeSelfPwd">
        <div class="modal" style="width:460px" role="dialog" aria-modal="true">
          <div class="modal-h">
            <svg class="ic"><use href="#i-key"/></svg>
            <span>修改我的口令</span>
            <span class="spacer"></span>
            <button type="button" class="icon-btn" title="关闭" @click="closeSelfPwd"><svg class="ic"><use href="#i-x"/></svg></button>
          </div>
          <div class="modal-b">
            <div class="muted" style="font-size:12px">当前登录：<span class="mono">{{ meUsername || '—' }}</span> · POST /api/security/password</div>
            <label class="field">原口令
              <input v-model="selfPwd.old" class="inp" type="password" placeholder="当前口令" autocomplete="current-password">
            </label>
            <label class="field">新口令
              <input v-model="selfPwd.neu" class="inp" type="password" placeholder="至少 4 位" autocomplete="new-password" @keyup.enter="submitSelfPwd">
            </label>
            <div v-if="selfPwd.err" class="ur-err">{{ selfPwd.err }}</div>
          </div>
          <div class="modal-f">
            <span class="spacer"></span>
            <button type="button" class="btn ghost" @click="closeSelfPwd">取消</button>
            <button type="button" class="btn run" :disabled="selfPwd.busy" @click="submitSelfPwd">
              <span v-if="selfPwd.busy" class="spin"></span>
              <svg v-else class="ic"><use href="#i-check"/></svg>保存
            </button>
          </div>
        </div>
      </div>

      <!-- 二次确认 -->
      <div v-if="confirmBox.open" class="modal-backdrop" style="z-index:280" @click.self="resolveConfirm(false)">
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
            <button type="button" class="btn ghost" @click="resolveConfirm(false)">取消</button>
            <span class="spacer"></span>
            <button type="button" class="btn" :class="confirmBox.danger ? 'danger' : 'run'" @click="resolveConfirm(true)">{{ confirmBox.okText }}</button>
          </div>
        </div>
      </div>
    </div>
  </div>
</template>

<style>
#urWrap .ur-me{display:inline-flex;align-items:center;gap:6px;flex-wrap:wrap}
#urWrap .ur-err{color:var(--danger);font-size:12px;white-space:pre-wrap;word-break:break-word;margin:8px 0;line-height:1.55}
#urWrap .ur-msg{font-family:var(--font-mono);font-size:12px;margin-top:10px;line-height:1.55;word-break:break-word}
#urWrap .ur-msg.ok{color:var(--ok,var(--accent))}
#urWrap .ur-msg.err{color:var(--danger)}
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
  .ur-grid .um-perm.ur-perms{grid-template-columns:1fr!important}
}
</style>
