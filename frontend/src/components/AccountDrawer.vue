<script setup>
import { reactive, ref, computed, onMounted, onBeforeUnmount } from 'vue'
import { toast } from '../store'
import { P, can, why, refresh, setDemo, setHideDenied, DEMO_USERS } from '../perm'
import { apiCall, errText, netErr } from './modules/shared/api-keys/apiKeysApi'
import AccountKeys from './account/AccountKeys.vue'

const emit = defineEmits(['close'])

const pwd = reactive({ old: '', neu: '', neu2: '', busy: false, err: '', errFrom: '', ok: '' })
const logoutBusy = ref(false)
const logoutMsg = ref('')

const me = computed(() => P.me || {})
const permList = computed(() => P.all.filter(k => can(k)))
const permCount = computed(() => permList.value.length)
const authText = computed(() => {
  if (P.auth_enabled === false) return '否（auth_enabled:false · 本地免认证）'
  if (P.auth_enabled === true) return '是（auth_enabled:true）'
  return '未知（/api/auth/me 未返回）'
})
const authBadge = computed(() => P.auth_enabled === false ? 'n' : (P.auth_enabled === true ? 'g' : 'y'))
const rawPermText = computed(() => {
  const arr = P.rawPermissions || []
  return arr.length ? arr.join(', ') : '（空）'
})
const demoRole = computed(() => {
  const d = DEMO_USERS.find(x => x.user === P.demo)
  return d ? d.role : ''
})

function onSimChange(e) {
  const v = e.target.value || ''
  setDemo(v)
  toast(v ? ('已切换演示身份：' + v + '（非真实登录，仅本地权限门控演示）') : '已恢复真实后端身份权限')
}

function onHideDeniedChange(e) {
  setHideDenied(!!e.target.checked)
  toast(e.target.checked ? '已隐藏无权限的功能卡片' : '已恢复显示无权限的功能（置灰）')
}

async function changePassword() {
  if (pwd.busy) return
  pwd.err = ''
  pwd.errFrom = ''
  pwd.ok = ''
  if (!pwd.old) { pwd.err = '请输入当前口令'; pwd.errFrom = '校验'; toast(pwd.err, 'i-x'); return }
  if (pwd.neu.length < 8) { pwd.err = '新口令至少 8 位'; pwd.errFrom = '校验'; toast(pwd.err, 'i-x'); return }
  if (pwd.neu !== pwd.neu2) { pwd.err = '两次输入的新口令不一致'; pwd.errFrom = '校验'; toast(pwd.err, 'i-x'); return }
  pwd.busy = true
  try {
    const j = await apiCall('/api/security/password', {
      method: 'POST',
      body: { old_password: pwd.old, new_password: pwd.neu }
    })
    if (!j || j.ok !== true) {
      pwd.err = errText(j, '修改口令失败')
      pwd.errFrom = '后端返回'
      toast(pwd.err, 'i-x')
      return
    }
    pwd.old = ''
    pwd.neu = ''
    pwd.neu2 = ''
    pwd.ok = '口令已更新（POST /api/security/password）'
    toast('口令已更新')
  } catch (e) {
    pwd.err = netErr(e)
    pwd.errFrom = '请求失败'
    toast(pwd.err, 'i-x')
  } finally {
    pwd.busy = false
  }
}

async function logout() {
  if (logoutBusy.value) return
  logoutBusy.value = true
  logoutMsg.value = ''
  let j = null
  let net = ''
  try {
    j = await apiCall('/api/auth/logout', { method: 'POST', body: {} })
  } catch (e) {
    net = netErr(e)
  }
  try {
    localStorage.removeItem('uvcat.token')
    localStorage.removeItem('uvcat.session')
    sessionStorage.removeItem('uvcat.token')
    sessionStorage.removeItem('uvcat.session')
  } catch (e) {}
  logoutBusy.value = false
  if (j && j.ok === true) {
    toast('已退出登录，本地会话状态已清除')
    emit('close')
    return
  }
  const raw = j ? errText(j, '退出登录失败') : net
  logoutMsg.value = raw + '（已清除本地 uvcat.token / uvcat.session）'
  toast('退出登录：' + raw + '（本地会话已清除）', 'i-x')
}

function onKey(e) {
  if (e.key === 'Escape') {
    e.preventDefault()
    e.stopPropagation()
    emit('close')
  }
}

onMounted(() => {
  document.addEventListener('keydown', onKey, true)
  refresh()
})
onBeforeUnmount(() => {
  document.removeEventListener('keydown', onKey, true)
})
</script>

<template>
  <div id="myOverlay" role="presentation" @click.self="emit('close')">
    <div id="myDrawer" role="dialog" aria-modal="true" aria-label="我的账号">
      <div class="um-h">
        <svg class="ic"><use href="#i-key"/></svg>
        <b>我的账号</b>
        <span class="muted my-head-sub">{{ me.username || P.user || '—' }} · {{ me.role || P.role || '—' }} · /api/auth/me</span>
        <span class="spacer"></span>
        <span class="muted my-head-login">当前登录：{{ me.username || P.user || '—' }}</span>
        <button class="btn ghost" id="myLogout" type="button" :disabled="logoutBusy" title="POST /api/auth/logout · 清除本地会话状态" @click="logout">
          <svg class="ic"><use href="#i-x"/></svg>{{ logoutBusy ? '退出中…' : '退出登录' }}
        </button>
        <button class="icon-btn" id="myClose" type="button" title="关闭" aria-label="关闭" @click="emit('close')">
          <svg class="ic"><use href="#i-x"/></svg>
        </button>
      </div>
      <div class="um-b">
        <div v-if="logoutMsg" class="bk-note warn" id="myLogoutMsg">
          <b>退出登录</b><span>POST /api/auth/logout 返回：{{ logoutMsg }}</span>
        </div>

        <div class="my-row">
          <div class="card">
            <div class="card-h">
              <svg class="ic"><use href="#i-key"/></svg>
              <span class="my-ttl">账号信息</span>
              <span class="muted">当前登录 · 只读</span>
            </div>
            <div class="card-b">
              <table class="mini my-info" id="myInfoTable">
                <tbody>
                  <tr>
                    <th>用户名</th>
                    <td class="mono">{{ me.username || '—' }}</td>
                  </tr>
                  <tr>
                    <th>角色</th>
                    <td><span class="badge y">{{ me.role || '—' }}</span> <span class="muted" style="font-size:11.5px">来自 /api/auth/me</span></td>
                  </tr>
                  <tr>
                    <th>认证状态</th>
                    <td><span class="badge" :class="me.authenticated ? 'g' : 'r'">{{ me.authenticated ? '已认证' : '未认证' }}</span></td>
                  </tr>
                  <tr>
                    <th>开启认证</th>
                    <td><span class="badge" :class="authBadge">{{ authText }}</span></td>
                  </tr>
                  <tr>
                    <th>来源</th>
                    <td class="mono" style="white-space:normal;word-break:break-all">{{ P.backendSource || '—' }}</td>
                  </tr>
                  <tr>
                    <th>原始权限</th>
                    <td class="mono" style="white-space:normal;word-break:break-all">{{ rawPermText }}</td>
                  </tr>
                  <tr>
                    <th>当前生效</th>
                    <td>
                      <template v-if="P.demo">
                        <span class="badge y">演示身份（非真实登录）</span>
                        <span class="mono" style="margin-left:4px">{{ P.demo }} · {{ demoRole }}</span>
                      </template>
                      <template v-else>
                        <span class="badge g">真实后端身份</span>
                        <span class="muted" style="margin-left:4px">展开 {{ permCount }} / 51 项权限</span>
                      </template>
                    </td>
                  </tr>
                </tbody>
              </table>
              <div class="muted my-note">
                只显示当前账号自己的信息；用户名、角色、认证状态与来源均来自真实 <code>GET /api/auth/me</code> 返回值。其他用户与角色请由管理员在功能 →「用户角色」中管理。
              </div>
            </div>
          </div>

          <div class="card">
            <div class="card-h">
              <svg class="ic"><use href="#i-key"/></svg>
              <span class="my-ttl">我的权限</span>
              <span class="muted">角色 {{ me.role || P.role || '—' }} · {{ permCount }} 项</span>
            </div>
            <div class="card-b">
              <div class="my-sim">
                <div class="du-sub">演示身份切换（仅本地降级演示，不是真实登录）</div>
                <div class="my-sim-row">
                  <label class="field" style="flex:1;min-width:0">生效身份
                    <select class="inp" id="mySimSel" :value="P.demo" @change="onSimChange">
                      <option value="">真实后端身份（GET /api/auth/me）</option>
                      <option v-for="d in DEMO_USERS" :key="d.user" :value="d.user">{{ d.label }}</option>
                    </select>
                  </label>
                </div>
                <div class="muted" style="font-size:11px;line-height:1.5;margin-top:5px">
                  当前权限来源：{{ P.source }}。演示身份只在浏览器本地模拟权限用于门控演示，不会调用登录接口、不会改变后端账号，也不是真实登录。
                </div>
                <label class="ur-check" style="margin-top:6px">
                  <input type="checkbox" id="hideDeniedChk" :checked="P.hideDenied" @change="onHideDeniedChange">
                  不显示无权限的功能（无权限卡片直接隐藏，不再置灰；仅影响本机显示）
                </label>
              </div>

              <div class="my-perms" id="myPermBadges">
                <span v-if="!permList.length" class="muted" style="font-size:12px">当前身份没有任何权限</span>
                <span v-for="k in permList" :key="k" class="badge n" :title="'权限键：' + k">{{ P.labels[k] || k }}</span>
              </div>

              <div class="du-sub">修改口令</div>
              <div class="bk-form">
                <label class="field">当前口令
                  <input class="inp" id="myPwdOld" v-model="pwd.old" type="password" placeholder="••••••••" autocomplete="current-password">
                </label>
                <label class="field">新口令
                  <input class="inp" id="myPwdNew" v-model="pwd.neu" type="password" placeholder="至少 8 位" autocomplete="new-password">
                </label>
                <label class="field bk-span2">确认新口令
                  <input class="inp" id="myPwd2" v-model="pwd.neu2" type="password" placeholder="再次输入新口令" autocomplete="new-password" @keyup.enter="changePassword">
                </label>
              </div>
              <div class="bk-actions">
                <button class="btn run" id="myPwdBtn" type="button" :disabled="pwd.busy" @click="changePassword">
                  <span v-if="pwd.busy" class="spin"></span>
                  <svg v-else class="ic"><use href="#i-check"/></svg>更新口令
                </button>
                <span class="muted" style="font-size:11.5px;align-self:center">
                  后端未提供 <code>/api/auth/password</code>；当前调用真实存在的 <code>POST /api/security/password</code>（须已开启认证的非本地账号，本地免认证模式由后端拒绝）
                </span>
              </div>
              <div v-if="pwd.err" class="bk-note warn" id="myPwdErr">
                <b>{{ pwd.errFrom || '错误' }}</b><span>{{ pwd.err }}</span>
              </div>
              <div v-if="pwd.ok" class="bk-note ok" id="myPwdOk">
                <b>成功</b><span>{{ pwd.ok }}</span>
              </div>
            </div>
          </div>
        </div>

        <AccountKeys />
      </div>
    </div>
  </div>
</template>
