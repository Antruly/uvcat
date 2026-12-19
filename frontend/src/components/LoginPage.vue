<script setup>
import { reactive, ref, computed, onMounted, nextTick } from 'vue'
import { P, refresh } from '../perm'
import { lang, toggleLang, t, getLang } from '../i18n'
import { toast } from '../store'

const emit = defineEmits(['logged-in'])
const form = reactive({
  username: (() => { try { return localStorage.getItem('uvcat.lastUser') || '' } catch (e) { return '' } })(),
  password: '',
  remember: true,
  show: false,
  busy: false,
  err: ''
})
const userRef = ref(null)
const passRef = ref(null)
const err = computed(() => form.err || P.error || '')
const isEn = computed(() => lang.value === 'en')
const localLoginEnabled = ref(false)
const isLocalRequest = ref(false)
const localBusy = ref(false)

function storedToken(tk) {
  try {
    if (form.remember) localStorage.setItem('uvcat.token', tk)
    else sessionStorage.setItem('uvcat.token', tk)
  } catch (e) {}
}

async function submit() {
  if (form.busy) return
  form.err = ''
  const username = String(form.username || '').trim()
  const password = String(form.password || '')
  if (!username || !password) {
    form.err = t('用户名和密码不能为空', 'Username and password are required')
    return
  }
  form.busy = true
  try {
    const r = await fetch('/api/auth/login', {
      method: 'POST',
      headers: {
        'Content-Type': 'application/json',
        'Accept': 'application/json',
        'Accept-Language': getLang() === 'en' ? 'en-US,en;q=0.9' : 'zh-CN,zh;q=0.9'
      },
      credentials: 'same-origin',
      body: JSON.stringify({ username, password })
    })
    let text = ''
    try { text = await r.text() } catch (e) {}
    let j = null
    try { j = text ? JSON.parse(text) : null } catch (e) {}
    if (!r.ok || !j || j.ok !== true) {
      if (r.status === 401 && j && j.code === 'invalid_credentials') form.err = t('用户名或密码错误', 'Invalid username or password')
      else if (!j) form.err = t('连接服务端失败，请检查服务是否运行', 'Unable to reach the server. Check that the service is running.')
      else form.err = String(j.error || j.message || t('登录失败', 'Sign in failed'))
      form.password = ''
      nextTick(() => { if (passRef.value) passRef.value.focus() })
      return
    }
    storedToken(String(j.token || ''))
    try {
      if (form.remember) localStorage.setItem('uvcat.lastUser', username)
      else localStorage.removeItem('uvcat.lastUser')
    } catch (e) {}
    form.password = ''
    await refresh()
    if (P.authenticated) {
      toast(t('登录成功', 'Signed in'))
      emit('logged-in')
    } else {
      form.err = t('登录失败', 'Sign in failed') + ' · /api/auth/me'
    }
  } catch (e) {
    form.err = t('连接服务端失败，请检查服务是否运行', 'Unable to reach the server. Check that the service is running.') + '：' + (e && e.message ? e.message : String(e))
  } finally {
    form.busy = false
  }
}

async function localLogin() {
  if (form.busy || localBusy.value) return
  form.err = ''
  localBusy.value = true
  try {
    const r = await fetch('/api/auth/local-login', {
      method: 'POST',
      headers: {
        'Content-Type': 'application/json',
        'Accept': 'application/json',
        'Accept-Language': getLang() === 'en' ? 'en-US,en;q=0.9' : 'zh-CN,zh;q=0.9'
      },
      credentials: 'same-origin',
      body: '{}'
    })
    let text = ''
    try { text = await r.text() } catch (e) {}
    let j = null
    try { j = text ? JSON.parse(text) : null } catch (e) {}
    if (!r.ok || !j || j.ok !== true) {
      if (!j) form.err = t('连接服务端失败，请检查服务是否运行', 'Unable to reach the server. Check that the service is running.')
      else form.err = String(j.error || j.message || t('本地直接登录失败', 'Local sign-in failed'))
      return
    }
    storedToken(String(j.token || ''))
    await refresh()
    if (P.authenticated) {
      toast(t('已通过本地 local 直接登录', 'Signed in as local admin'))
      emit('logged-in')
    } else {
      form.err = t('登录失败', 'Sign in failed') + ' · /api/auth/me'
    }
  } catch (e) {
    form.err = t('连接服务端失败，请检查服务是否运行', 'Unable to reach the server. Check that the service is running.') + '：' + (e && e.message ? e.message : String(e))
  } finally {
    localBusy.value = false
  }
}

async function loadLoginOptions() {
  try {
    const r = await fetch('/api/auth/me', { headers: { 'Accept': 'application/json' }, credentials: 'same-origin' })
    if (!r.ok) return
    const j = await r.json()
    if (j && typeof j === 'object') {
      isLocalRequest.value = j.is_local_request === true
      localLoginEnabled.value = j.local_login_enabled !== false
    }
  } catch (e) {}
}

function toggleTheme() {
  const cur = document.documentElement.dataset.theme === 'light' ? 'light' : 'dark'
  const next = cur === 'dark' ? 'light' : 'dark'
  document.documentElement.dataset.theme = next
  try { localStorage.setItem('uvcat.theme', next) } catch (e) {}
}

onMounted(() => {
  loadLoginOptions()
  nextTick(() => {
    const el = form.username ? passRef.value : userRef.value
    if (el) el.focus()
  })
})
</script>

<template>
  <div id="loginPage" class="login-page" role="main">
    <div class="login-corner">
      <button type="button" class="login-ghost" id="loginLang" data-no-i18n :title="isEn ? '切换中文' : 'Switch to English'" @click="toggleLang">
        <svg viewBox="0 0 24 24" width="15" height="15" fill="none" stroke="currentColor" stroke-width="1.8" aria-hidden="true"><circle cx="12" cy="12" r="9"/><path d="M3 12h18M12 3c2.7 2.7 4 6 4 9s-1.3 6.3-4 9M12 3C9.3 5.7 8 9 8 12s1.3 6.3 4 9"/></svg>
        <span>{{ isEn ? '中文' : 'EN' }}</span>
      </button>
      <button type="button" class="login-ghost" id="loginTheme" :title="t('切换深浅色', 'Toggle light / dark theme')" @click="toggleTheme">
        <svg viewBox="0 0 24 24" width="15" height="15" fill="none" stroke="currentColor" stroke-width="1.8" aria-hidden="true"><circle cx="12" cy="12" r="4.2"/><path d="M12 2v2.2M12 19.8V22M2 12h2.2M19.8 12H22M4.9 4.9l1.6 1.6M17.5 17.5l1.6 1.6M19.1 4.9l-1.6 1.6M6.5 17.5l-1.6 1.6"/></svg>
      </button>
    </div>

    <section class="login-card" role="form" aria-label="uvcat login">
      <div class="login-brand">
        <svg class="login-logo" role="img" aria-label="uvcat" viewBox="-50 -40 740 620"><use href="#brand-logo"/></svg>
        <div>
          <div class="login-title">uvcat</div>
          <div class="login-sub">{{ t('数据库工作台', 'Database Workbench') }} <span class="login-ver">v0.14</span></div>
        </div>
      </div>

      <div class="login-heading">
        <h1>{{ t('登录 uvcat', 'Sign in to uvcat') }}</h1>
        <p>{{ t('登录后即可访问数据库工作台', 'Sign in to access the database workbench') }}</p>
      </div>

      <form class="login-form" @submit.prevent="submit">
        <label class="login-field">
          <span>{{ t('用户名', 'Username') }}</span>
          <input id="loginUsername" ref="userRef" v-model="form.username" class="login-inp" type="text"
                 autocomplete="username" autocapitalize="off" spellcheck="false"
                 :placeholder="t('请输入用户名', 'Enter username')" :disabled="form.busy" data-no-i18n>
        </label>
        <label class="login-field">
          <span>{{ t('密码', 'Password') }}</span>
          <div class="login-pass-wrap">
            <input id="loginPassword" ref="passRef" v-model="form.password" class="login-inp" :type="form.show ? 'text' : 'password'"
                   autocomplete="current-password" :placeholder="t('请输入密码', 'Enter password')" :disabled="form.busy" data-no-i18n>
            <button type="button" class="login-eye" tabindex="-1" :aria-label="form.show ? 'Hide password' : 'Show password'"
                    @click="form.show = !form.show">
              <svg v-if="!form.show" viewBox="0 0 24 24" width="16" height="16" fill="none" stroke="currentColor" stroke-width="1.7"><path d="M2 12s3.7-6.5 10-6.5S22 12 22 12s-3.7 6.5-10 6.5S2 12 2 12z"/><circle cx="12" cy="12" r="2.8"/></svg>
              <svg v-else viewBox="0 0 24 24" width="16" height="16" fill="none" stroke="currentColor" stroke-width="1.7"><path d="M3 3l18 18M10.6 5.7A10.8 10.8 0 0 1 12 5.5c6.3 0 10 6.5 10 6.5a17 17 0 0 1-3.2 3.9M6.2 7.1A17 17 0 0 0 2 12s3.7 6.5 10 6.5c1.5 0 2.9-.3 4.1-.9"/></svg>
            </button>
          </div>
        </label>

        <div class="login-row">
          <label class="login-check"><input id="loginRemember" v-model="form.remember" type="checkbox"> <span>{{ t('记住用户名', 'Remember username') }}</span></label>
          <span class="login-lang-tip">{{ isEn ? 'English' : '中文' }} · {{ t('浏览器语言自动识别', 'Auto-detected from browser language') }}</span>
        </div>

        <div v-if="err" id="loginError" class="login-err" role="alert">
          <svg viewBox="0 0 24 24" width="16" height="16" fill="none" stroke="currentColor" stroke-width="2"><circle cx="12" cy="12" r="9"/><path d="M12 7v6M12 16.5v.5"/></svg>
          <span>{{ err }}</span>
        </div>

        <button id="loginSubmit" class="login-btn" type="submit" :disabled="form.busy">
          <span v-if="form.busy" class="login-spin" aria-hidden="true"></span>
          <span>{{ form.busy ? t('登录中…', 'Signing in…') : t('登录', 'Sign in') }}</span>
        </button>
      </form>

      <div v-if="isLocalRequest && localLoginEnabled" class="login-local-wrap">
        <div class="login-local-sep"><span>{{ t('或', 'or') }}</span></div>
        <button id="loginLocal" class="login-btn login-local-btn" type="button" :disabled="localBusy || form.busy" @click="localLogin">
          <span v-if="localBusy" class="login-spin" aria-hidden="true"></span>
          <span>{{ localBusy ? t('正在本地登录…', 'Signing in locally…') : t('本地 local 登录（超级管理员）', 'Local admin sign-in') }}</span>
        </button>
        <p class="login-local-note">{{ t('仅本机回环地址可用；以 local / admin 身份直接进入工作台。', 'Available from loopback only; signs in as local / admin.') }}</p>
      </div>
      <p v-else-if="isLocalRequest && !localLoginEnabled" id="loginLocalDisabled" class="login-local-note login-local-disabled">{{ t('本地 local 直接登录已关闭，请使用账号密码登录。', 'Local direct sign-in is disabled. Use your username and password.') }}</p>

      <p class="login-note">{{ t('使用 uvcat 账号登录；若忘记密码，请联系管理员在「用户角色」中重置。', 'Sign in with your uvcat account. Ask an administrator to reset your password if you forget it.') }}</p>
    </section>

    <div class="login-foot">uvcat · {{ t('本地数据库工作台', 'Local database workbench') }} · <span data-no-i18n>{{ lang === 'zh' ? '中文' : 'English' }}</span></div>
  </div>
</template>

<style scoped>
.login-page {
  position: fixed; inset: 0; z-index: 900;
  display: flex; align-items: center; justify-content: center;
  padding: 28px 16px;
  background:
    radial-gradient(880px 520px at 12% 8%, color-mix(in srgb, var(--accent) 18%, transparent), transparent 62%),
    radial-gradient(760px 520px at 88% 92%, color-mix(in srgb, #4ce3d0 12%, transparent), transparent 60%),
    var(--bg, #0d1117);
  color: var(--fg, #e6edf3);
  overflow: auto;
}
.login-corner { position: fixed; top: 16px; right: 18px; display: flex; gap: 8px; z-index: 2; }
.login-ghost {
  display: inline-flex; align-items: center; gap: 5px; height: 30px; padding: 0 10px;
  border: 1px solid var(--border, rgba(148,163,184,.28)); border-radius: 8px;
  background: color-mix(in srgb, var(--panel, #161b22) 82%, transparent);
  color: var(--fg-muted, #9aa7b4); font-size: 12px; cursor: pointer;
  backdrop-filter: blur(8px);
}
.login-ghost:hover { color: var(--fg, #e6edf3); border-color: var(--accent, #8ea2ff); }
.login-card {
  width: min(430px, 100%);
  background: color-mix(in srgb, var(--panel, #161b22) 94%, transparent);
  border: 1px solid var(--border, rgba(148,163,184,.22));
  border-radius: 16px;
  box-shadow: 0 24px 70px rgba(0,0,0,.38), 0 2px 0 rgba(255,255,255,.03) inset;
  padding: 28px 30px 24px;
  backdrop-filter: blur(16px);
}
.login-brand { display: flex; align-items: center; gap: 12px; margin-bottom: 22px; }
.login-logo { width: 44px; height: 38px; flex: 0 0 auto; }
.login-title { font-size: 23px; font-weight: 750; letter-spacing: .3px; line-height: 1.1; }
.login-sub { font-size: 12px; color: var(--fg-muted, #9aa7b4); margin-top: 3px; }
.login-ver { font: 600 10.5px var(--font-mono, ui-monospace, monospace); color: var(--fg-dim, #7d8996); margin-left: 5px; }
.login-heading h1 { font-size: 18px; margin: 0 0 5px; font-weight: 650; }
.login-heading p { margin: 0 0 20px; font-size: 12.5px; color: var(--fg-muted, #9aa7b4); line-height: 1.5; }
.login-form { display: flex; flex-direction: column; gap: 13px; }
.login-field { display: flex; flex-direction: column; gap: 6px; font-size: 12px; color: var(--fg-muted, #9aa7b4); font-weight: 550; }
.login-inp {
  width: 100%; height: 40px; padding: 0 12px; box-sizing: border-box;
  border: 1px solid var(--border, rgba(148,163,184,.28)); border-radius: 9px;
  background: var(--bg, #0d1117); color: var(--fg, #e6edf3);
  font-size: 13.5px; outline: none; transition: border-color .15s, box-shadow .15s;
}
.login-inp:focus { border-color: var(--accent, #8ea2ff); box-shadow: 0 0 0 3px color-mix(in srgb, var(--accent) 22%, transparent); }
.login-inp:disabled { opacity: .65; }
.login-pass-wrap { position: relative; }
.login-pass-wrap .login-inp { padding-right: 38px; }
.login-eye {
  position: absolute; right: 6px; top: 50%; transform: translateY(-50%);
  width: 30px; height: 30px; display: inline-flex; align-items: center; justify-content: center;
  border: 0; background: transparent; color: var(--fg-muted, #9aa7b4); cursor: pointer; border-radius: 7px;
}
.login-eye:hover { color: var(--fg, #e6edf3); background: color-mix(in srgb, var(--fg) 8%, transparent); }
.login-row { display: flex; align-items: center; justify-content: space-between; gap: 10px; font-size: 11.5px; color: var(--fg-muted, #9aa7b4); }
.login-check { display: inline-flex; align-items: center; gap: 6px; cursor: pointer; user-select: none; }
.login-check input { accent-color: var(--accent, #8ea2ff); width: 14px; height: 14px; margin: 0; }
.login-lang-tip { font-size: 10.5px; color: var(--fg-dim, #7d8996); white-space: nowrap; }
.login-err {
  display: flex; align-items: flex-start; gap: 7px; padding: 9px 10px;
  border: 1px solid color-mix(in srgb, var(--bad, #ff6b7a) 45%, transparent);
  background: color-mix(in srgb, var(--bad, #ff6b7a) 12%, transparent);
  color: var(--bad, #ff8b95); border-radius: 8px; font-size: 12px; line-height: 1.45;
  word-break: break-word;
}
.login-err svg { flex: 0 0 auto; margin-top: 1px; }
.login-btn {
  height: 41px; margin-top: 3px; display: inline-flex; align-items: center; justify-content: center; gap: 8px;
  border: 0; border-radius: 9px; cursor: pointer;
  background: linear-gradient(135deg, var(--accent, #8ea2ff), color-mix(in srgb, var(--accent, #8ea2ff) 72%, #4ce3d0));
  color: #0b1220; font-weight: 700; font-size: 13.5px;
  box-shadow: 0 8px 22px color-mix(in srgb, var(--accent) 28%, transparent);
  transition: filter .15s, transform .1s;
}
.login-btn:hover { filter: brightness(1.06); }
.login-btn:active { transform: translateY(1px); }
.login-btn:disabled { opacity: .68; cursor: default; }
.login-spin { width: 13px; height: 13px; border: 2px solid rgba(11,18,32,.3); border-top-color: #0b1220; border-radius: 50%; animation: lspin .7s linear infinite; }
@keyframes lspin { to { transform: rotate(360deg); } }
.login-local-wrap { margin-top: 14px; display: flex; flex-direction: column; gap: 9px; }
.login-local-sep { display: flex; align-items: center; gap: 10px; color: var(--fg-dim, #7d8996); font-size: 11px; }
.login-local-sep::before, .login-local-sep::after { content: ''; flex: 1; height: 1px; background: var(--border, rgba(148,163,184,.22)); }
.login-local-btn { background: color-mix(in srgb, var(--panel, #161b22) 88%, var(--accent) 12%); color: var(--fg, #e6edf3); border: 1px solid color-mix(in srgb, var(--accent) 55%, transparent); box-shadow: none; margin-top: 0; }
.login-local-note { margin: 0; font-size: 11px; line-height: 1.55; color: var(--fg-dim, #7d8996); }
.login-local-disabled { margin-top: 12px; text-align: center; }
.login-note { margin: 16px 0 0; font-size: 11px; line-height: 1.6; color: var(--fg-dim, #7d8996); }
.login-foot { position: fixed; bottom: 12px; left: 0; right: 0; text-align: center; font-size: 10.5px; color: var(--fg-dim, #7d8996); pointer-events: none; }
[data-theme="light"] .login-card { background: rgba(255,255,255,.94); box-shadow: 0 22px 60px rgba(15,23,42,.14); }
[data-theme="light"] .login-btn { color: #fff; }
[data-theme="light"] .login-spin { border-color: rgba(255,255,255,.35); border-top-color: #fff; }
@media (max-width: 480px) {
  .login-card { padding: 22px 18px 20px; border-radius: 14px; }
  .login-corner { top: 10px; right: 10px; }
  .login-lang-tip { display: none; }
}
</style>
