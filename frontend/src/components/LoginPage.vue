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
    <div class="login-backdrop" aria-hidden="true">
      <span class="orb orb-a"></span>
      <span class="orb orb-b"></span>
      <span class="orb orb-c"></span>
      <span class="grid-fade"></span>
    </div>

    <header class="login-top">
      <div class="login-top-brand">
        <svg class="login-top-logo" role="img" aria-label="uvcat" viewBox="-50 -40 740 620"><use href="#brand-logo"/></svg>
        <span class="login-top-name">uvcat</span>
        <span class="login-top-ver">v0.3.7</span>
      </div>
      <div class="login-corner">
        <button type="button" class="login-ghost" id="loginLang" data-no-i18n :title="isEn ? '切换中文' : 'Switch to English'" @click="toggleLang">
          <svg viewBox="0 0 24 24" width="15" height="15" fill="none" stroke="currentColor" stroke-width="1.8" aria-hidden="true"><circle cx="12" cy="12" r="9"/><path d="M3 12h18M12 3c2.7 2.7 4 6 4 9s-1.3 6.3-4 9M12 3C9.3 5.7 8 9 8 12s1.3 6.3 4 9"/></svg>
          <span>{{ isEn ? '中文' : 'EN' }}</span>
        </button>
        <button type="button" class="login-ghost" id="loginTheme" :title="t('切换深浅色', 'Toggle light / dark theme')" @click="toggleTheme">
          <svg viewBox="0 0 24 24" width="15" height="15" fill="none" stroke="currentColor" stroke-width="1.8" aria-hidden="true"><circle cx="12" cy="12" r="4.2"/><path d="M12 2v2.2M12 19.8V22M2 12h2.2M19.8 12H22M4.9 4.9l1.6 1.6M17.5 17.5l1.6 1.6M19.1 4.9l-1.6 1.6M6.5 17.5l-1.6 1.6"/></svg>
        </button>
      </div>
    </header>

    <main class="login-shell">
      <section class="login-showcase">
        <div class="showcase-inner">
          <div class="showcase-eyebrow"><span class="pulse"></span> LOCAL-FIRST DATABASE WORKBENCH</div>
          <h1 class="showcase-title">One workbench.<br><span class="grad-text">Every database.</span></h1>
          <p class="showcase-desc">{{ t('一个本地优先的数据库工作台：连接、查询、设计、备份与调度，<span style="white-space:nowrap">全部</span>收进同一个优雅界面。', 'A local-first database workbench — connect, query, design, back up and schedule, all in one calm place.') }}</p>
          <div class="showcase-chips">
            <span>MySQL</span><span>PostgreSQL</span><span>SQLite</span><span>SQL Server</span><span>Oracle</span><span>Redis</span><span>MongoDB</span>
          </div>
          <div class="showcase-term">
            <div class="term-head">
              <span class="term-dots"><i></i><i></i><i></i></span>
              <span class="term-title">uvcat / workbench</span>
              <span class="term-live"><i></i> READY</span>
            </div>
            <div class="term-body">
              <div class="term-row"><span class="term-prompt">$</span><span class="term-cmd">uvcat query local-mysql</span><span class="term-ok">connected</span></div>
              <div class="term-row muted"><span class="term-prompt">›</span><span>SELECT id, email FROM users LIMIT 3;</span><span class="term-ok">12 ms</span></div>
              <div class="term-row muted"><span class="term-prompt">›</span><span>backup devdb --format uvbak --zip</span><span class="term-ok">done</span></div>
              <div class="term-caret"><span></span></div>
            </div>
          </div>
          <div class="showcase-points">
            <span><svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2"><path d="M5 12l4 4L19 6"/></svg>{{ t('多引擎统一连接', 'Unified connections') }}</span>
            <span><svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2"><path d="M5 12l4 4L19 6"/></svg>{{ t('备份与任务调度', 'Backup & schedules') }}</span>
            <span><svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2"><path d="M5 12l4 4L19 6"/></svg>{{ t('权限与审计', 'RBAC & audit') }}</span>
          </div>
        </div>
      </section>

      <section class="login-card" role="form" aria-label="uvcat login">
        <div class="login-mobile-brand">
          <svg class="login-logo" role="img" aria-label="uvcat" viewBox="-50 -40 740 620"><use href="#brand-logo"/></svg>
          <div>
            <div class="login-title">uvcat</div>
            <div class="login-sub">{{ t('数据库工作台', 'Database Workbench') }} <span class="login-ver">v0.3.7</span></div>
          </div>
        </div>

        <div class="login-heading">
          <span class="login-kicker">{{ t('欢迎回来', 'WELCOME BACK') }}</span>
          <h2>{{ t('登录 uvcat', 'Sign in to uvcat') }}</h2>
          <p>{{ t('登录后即可访问数据库工作台', 'Sign in to access the database workbench') }}</p>
        </div>

        <form class="login-form" @submit.prevent="submit">
          <label class="login-field" for="loginUsername">
            <span class="login-label">{{ t('用户名', 'Username') }}</span>
            <div class="login-input-wrap">
              <svg class="login-input-icon" viewBox="0 0 24 24" width="16" height="16" fill="none" stroke="currentColor" stroke-width="1.8" aria-hidden="true"><circle cx="12" cy="8" r="3.6"/><path d="M4.5 20c.8-4 3.6-6 7.5-6s6.7 2 7.5 6"/></svg>
              <input id="loginUsername" ref="userRef" v-model="form.username" class="login-inp" type="text"
                     autocomplete="username" autocapitalize="off" spellcheck="false"
                     :placeholder="t('请输入用户名', 'Enter username')" :disabled="form.busy" data-no-i18n>
            </div>
          </label>
          <label class="login-field" for="loginPassword">
            <span class="login-label">{{ t('密码', 'Password') }}</span>
            <div class="login-input-wrap login-pass-wrap">
              <svg class="login-input-icon" viewBox="0 0 24 24" width="16" height="16" fill="none" stroke="currentColor" stroke-width="1.8" aria-hidden="true"><rect x="4.5" y="10" width="15" height="10" rx="2.2"/><path d="M8 10V7.5a4 4 0 018 0V10"/></svg>
              <input id="loginPassword" ref="passRef" v-model="form.password" class="login-inp" :type="form.show ? 'text' : 'password'"
                     autocomplete="current-password" :placeholder="t('请输入密码', 'Enter password')" :disabled="form.busy" data-no-i18n>
              <button type="button" class="login-eye" tabindex="-1" :aria-label="form.show ? 'Hide password' : 'Show password'"
                      @click="form.show = !form.show">
                <svg v-if="!form.show" viewBox="0 0 24 24" width="17" height="17" fill="none" stroke="currentColor" stroke-width="1.7"><path d="M2 12s3.7-6.5 10-6.5S22 12 22 12s-3.7 6.5-10 6.5S2 12 2 12z"/><circle cx="12" cy="12" r="2.8"/></svg>
                <svg v-else viewBox="0 0 24 24" width="17" height="17" fill="none" stroke="currentColor" stroke-width="1.7"><path d="M3 3l18 18M10.6 5.7A10.8 10.8 0 0 1 12 5.5c6.3 0 10 6.5 10 6.5a17 17 0 0 1-3.2 3.9M6.2 7.1A17 17 0 0 0 2 12s3.7 6.5 10 6.5c1.5 0 2.9-.3 4.1-.9"/></svg>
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
            <svg v-if="!form.busy" class="login-btn-arrow" viewBox="0 0 24 24" width="16" height="16" fill="none" stroke="currentColor" stroke-width="2" aria-hidden="true"><path d="M5 12h14M13 6l6 6-6 6"/></svg>
          </button>
        </form>

        <div v-if="isLocalRequest && localLoginEnabled" class="login-local-wrap">
          <div class="login-local-sep"><span>{{ t('或', 'or') }}</span></div>
          <button id="loginLocal" class="login-btn login-local-btn" type="button" :disabled="localBusy || form.busy" @click="localLogin">
            <span class="login-local-ic">
              <svg viewBox="0 0 24 24" width="17" height="17" fill="none" stroke="currentColor" stroke-width="1.8" aria-hidden="true"><rect x="3" y="4" width="18" height="12" rx="2"/><path d="M8 20h8M12 16v4"/><circle cx="12" cy="10" r="2.2"/></svg>
            </span>
            <span class="login-local-txt">
              <b>{{ localBusy ? t('正在本地登录…', 'Signing in locally…') : t('本地 local 登录', 'Local admin sign-in') }}</b>
              <small>{{ t('超级管理员 · 仅本机可用 · 无需密码', 'Super admin · loopback only · no password') }}</small>
            </span>
            <svg class="login-btn-arrow" viewBox="0 0 24 24" width="16" height="16" fill="none" stroke="currentColor" stroke-width="2" aria-hidden="true"><path d="M5 12h14M13 6l6 6-6 6"/></svg>
          </button>
          <p class="login-local-note">{{ t('仅本机回环地址可用；以 local / admin 身份直接进入工作台。', 'Available from loopback only; signs in as local / admin.') }}</p>
        </div>
        <p v-else-if="isLocalRequest && !localLoginEnabled" id="loginLocalDisabled" class="login-local-note login-local-disabled">{{ t('本地 local 直接登录已关闭，请使用账号密码登录。', 'Local direct sign-in is disabled. Use your username and password.') }}</p>

        <p class="login-note">{{ t('使用 uvcat 账号登录；若忘记密码，请联系管理员在「用户角色」中重置。', 'Sign in with your uvcat account. Ask an administrator to reset your password if you forget it.') }}</p>
      </section>
    </main>

    <div class="login-foot">uvcat · {{ t('本地数据库工作台', 'Local database workbench') }} · <span data-no-i18n>{{ lang === 'zh' ? '中文' : 'English' }}</span></div>
  </div>
</template>

<style scoped>
#loginPage.login-page {
  position: fixed; inset: 0; z-index: 900;
  display: flex; flex-direction: column; align-items: center; justify-content: center;
  padding: 76px 24px 38px; overflow: auto;
  color: var(--fg, #e6edf3);
  background:
    radial-gradient(1100px 700px at 12% -10%, color-mix(in srgb, var(--accent, #7e91ff) 20%, transparent), transparent 60%),
    radial-gradient(900px 650px at 92% 108%, color-mix(in srgb, #4ce3d0 11%, transparent), transparent 58%),
    var(--bg, #070b18);
  isolation: isolate;
}
.login-backdrop { position: fixed; inset: 0; pointer-events: none; z-index: -1; overflow: hidden; }
.orb { position: absolute; border-radius: 999px; filter: blur(70px); opacity: .55; }
.orb-a { width: 460px; height: 460px; top: -180px; left: -100px; background: color-mix(in srgb, var(--accent, #7e91ff) 46%, transparent); }
.orb-b { width: 420px; height: 420px; right: -140px; bottom: -160px; background: color-mix(in srgb, #4ce3d0 30%, transparent); }
.orb-c { width: 300px; height: 300px; top: 40%; left: 46%; background: color-mix(in srgb, #c18bff 22%, transparent); }
.grid-fade {
  position: absolute; inset: 0;
  background-image:
    linear-gradient(to right, color-mix(in srgb, var(--border, #9eb1dc) 32%, transparent) 1px, transparent 1px),
    linear-gradient(to bottom, color-mix(in srgb, var(--border, #9eb1dc) 32%, transparent) 1px, transparent 1px);
  background-size: 54px 54px;
  mask-image: radial-gradient(ellipse 85% 70% at 50% 40%, #000 10%, transparent 78%);
  -webkit-mask-image: radial-gradient(ellipse 85% 70% at 50% 40%, #000 10%, transparent 78%);
  opacity: .5;
}
.login-top {
  position: fixed; top: 0; left: 0; right: 0; z-index: 3;
  display: flex; align-items: center; justify-content: space-between;
  padding: 20px 28px;
}
.login-top-brand { display: flex; align-items: center; gap: 9px; }
.login-top-logo { width: 34px; height: 30px; display: block; }
.login-top-name { font: 700 18px var(--font-mono, ui-monospace, monospace); letter-spacing: -.03em; }
.login-top-ver { font: 600 10px var(--font-mono, ui-monospace, monospace); color: var(--fg-dim, #7283a6); border: 1px solid var(--border, rgba(158,177,220,.28)); border-radius: 99px; padding: 2px 7px; }
.login-corner { display: flex; gap: 8px; }
.login-ghost {
  display: inline-flex; align-items: center; gap: 6px; height: 32px; padding: 0 11px;
  border: 1px solid var(--border, rgba(148,163,184,.24)); border-radius: 9px;
  background: color-mix(in srgb, var(--card, #101a2f) 78%, transparent);
  color: var(--fg-muted, #9ba9c9); font-size: 12px; cursor: pointer; backdrop-filter: blur(10px);
  transition: border-color .18s, color .18s, background .18s;
}
.login-ghost:hover { color: var(--fg, #f3f6ff); border-color: var(--accent, #7e91ff); background: color-mix(in srgb, var(--card, #101a2f) 92%, transparent); }

.login-shell {
  width: min(1040px, 100%);
  min-height: min(620px, calc(100vh - 120px));
  display: grid; grid-template-columns: 1.06fr .94fr;
  border-radius: 24px; overflow: hidden;
  border: 1px solid color-mix(in srgb, var(--border, #9eb1dc) 75%, transparent);
  background: color-mix(in srgb, var(--card, #101a2f) 86%, transparent);
  box-shadow: 0 40px 110px rgba(0,0,0,.48), 0 1px 0 rgba(255,255,255,.06) inset;
  backdrop-filter: blur(18px);
  animation: loginRise .55s cubic-bezier(.2,.7,.2,1) both;
}
@keyframes loginRise { from { opacity: 0; transform: translateY(14px) scale(.985); } to { opacity: 1; transform: none; } }

.login-showcase {
  position: relative; overflow: hidden; padding: 46px 44px 38px;
  background:
    radial-gradient(520px 420px at 18% 0%, rgba(126,145,255,.36), transparent 62%),
    radial-gradient(460px 420px at 100% 100%, rgba(76,227,208,.18), transparent 60%),
    linear-gradient(155deg, #0b1226 0%, #101b3a 55%, #0a1022 100%);
  color: #eef2ff;
  display: flex; flex-direction: column; justify-content: center;
}
.login-showcase::before {
  content: ''; position: absolute; inset: 0;
  background-image: linear-gradient(rgba(148,163,255,.07) 1px, transparent 1px), linear-gradient(90deg, rgba(148,163,255,.07) 1px, transparent 1px);
  background-size: 36px 36px;
  mask-image: radial-gradient(ellipse 90% 80% at 30% 20%, #000, transparent 80%);
  -webkit-mask-image: radial-gradient(ellipse 90% 80% at 30% 20%, #000, transparent 80%);
  pointer-events: none;
}
.showcase-inner { position: relative; z-index: 1; display: flex; flex-direction: column; height: 100%; }
.showcase-eyebrow { display: inline-flex; align-items: center; gap: 8px; font: 600 10px var(--font-mono, ui-monospace, monospace); letter-spacing: .16em; color: #9fb0e8; margin-bottom: 26px; }
.showcase-eyebrow .pulse { width: 7px; height: 7px; border-radius: 50%; background: #4ce3d0; box-shadow: 0 0 0 4px rgba(76,227,208,.16); animation: pulse 2.4s ease-in-out infinite; }
@keyframes pulse { 50% { box-shadow: 0 0 0 7px rgba(76,227,208,.04); } }
.showcase-title { margin: 0 0 16px; font-size: clamp(30px, 3.4vw, 42px); line-height: 1.08; letter-spacing: -.035em; font-weight: 800; }
.grad-text { background: linear-gradient(100deg, #8ea2ff 6%, #c7a1ff 48%, #59e3d5 96%); -webkit-background-clip: text; background-clip: text; color: transparent; }
.showcase-desc { margin: 0 0 22px; max-width: 390px; color: #aebadf; font-size: 13px; line-height: 1.7; }
.showcase-chips { display: flex; flex-wrap: wrap; gap: 6px; margin-bottom: 24px; }
.showcase-chips span { font: 500 10px var(--font-mono, ui-monospace, monospace); color: #c7d2f5; padding: 3px 7px; border-radius: 999px; border: 1px solid rgba(160,178,235,.22); background: rgba(16,26,54,.55); }
.showcase-term { border-radius: 14px; border: 1px solid rgba(152,171,235,.22); background: rgba(6,11,25,.68); box-shadow: 0 18px 40px rgba(0,0,0,.28); overflow: hidden; margin-bottom: 24px; }
.term-head { display: flex; align-items: center; gap: 10px; padding: 9px 12px; border-bottom: 1px solid rgba(152,171,235,.15); background: rgba(255,255,255,.025); }
.term-dots { display: flex; gap: 5px; }
.term-dots i { width: 8px; height: 8px; border-radius: 50%; background: #ff7b8a; opacity: .85; }
.term-dots i:nth-child(2) { background: #ffb86b; }
.term-dots i:nth-child(3) { background: #4ce3d0; }
.term-title { font: 500 10.5px var(--font-mono, ui-monospace, monospace); color: #8d9cc7; }
.term-live { margin-left: auto; display: inline-flex; align-items: center; gap: 5px; font: 600 9.5px var(--font-mono, ui-monospace, monospace); letter-spacing: .08em; color: #7de8d9; }
.term-live i { width: 5px; height: 5px; border-radius: 50%; background: #4ce3d0; }
.term-body { padding: 12px 14px 10px; font: 500 11px/1.9 var(--font-mono, ui-monospace, monospace); }
.term-row { display: flex; align-items: center; gap: 7px; white-space: nowrap; overflow: hidden; }
.term-row > span:nth-child(2) { min-width: 0; flex: 1; overflow: hidden; text-overflow: ellipsis; }
.term-row.muted { color: #93a4d4; }
.term-prompt { color: #6d7fb5; }
.term-cmd { color: #dfe6ff; }
.term-ok { margin-left: auto; flex: none; color: #6fe6d5; font-size: 10px; }
.term-caret span { display: inline-block; width: 7px; height: 13px; background: #8ea2ff; margin-top: 3px; animation: blink 1.1s steps(2, start) infinite; }
@keyframes blink { 50% { opacity: 0; } }
.showcase-points { display: flex; flex-wrap: wrap; gap: 8px 18px; font-size: 11px; color: #aab7df; }
.showcase-points span { display: inline-flex; align-items: center; gap: 6px; }
.showcase-points svg { width: 13px; height: 13px; color: #6fe6d5; }

.login-card {
  display: flex; flex-direction: column; justify-content: center;
  padding: 42px 42px 32px;
  background: color-mix(in srgb, var(--card, #101a2f) 86%, transparent);
  min-width: 0;
}
.login-mobile-brand { display: none; align-items: center; gap: 10px; margin-bottom: 20px; }
.login-logo { width: 42px; height: 36px; flex: 0 0 auto; }
.login-title { font-size: 22px; font-weight: 800; letter-spacing: -.02em; line-height: 1.05; }
.login-sub { font-size: 11.5px; color: var(--fg-muted, #9ba9c9); margin-top: 3px; }
.login-ver { font: 600 10px var(--font-mono, ui-monospace, monospace); color: var(--fg-dim, #7283a6); margin-left: 4px; }
.login-heading { margin-bottom: 22px; }
.login-kicker { display: inline-block; font: 700 10px var(--font-mono, ui-monospace, monospace); letter-spacing: .16em; color: var(--accent, #7e91ff); margin-bottom: 9px; }
.login-heading h2 { font-size: 24px; line-height: 1.2; margin: 0 0 7px; font-weight: 750; letter-spacing: -.02em; }
.login-heading p { margin: 0; font-size: 12.5px; color: var(--fg-muted, #9ba9c9); line-height: 1.5; }
.login-form { display: flex; flex-direction: column; gap: 14px; }
.login-field { display: flex; flex-direction: column; gap: 7px; }
.login-label { font-size: 11.5px; font-weight: 600; color: var(--fg-muted, #9ba9c9); letter-spacing: .01em; }
.login-input-wrap { position: relative; display: flex; align-items: center; }
.login-input-icon { position: absolute; left: 13px; color: var(--fg-dim, #7283a6); pointer-events: none; transition: color .18s; }
.login-inp {
  width: 100%; height: 46px; padding: 0 14px 0 40px; box-sizing: border-box;
  border: 1px solid color-mix(in srgb, var(--border, #9eb1dc) 86%, transparent); border-radius: 11px;
  background: color-mix(in srgb, var(--bg, #070b18) 82%, transparent); color: var(--fg, #f3f6ff);
  font-size: 13.5px; outline: none; transition: border-color .18s, box-shadow .18s, background .18s;
}
.login-inp::placeholder { color: var(--fg-dim, #7283a6); opacity: .8; }
.login-inp:hover { border-color: color-mix(in srgb, var(--accent, #7e91ff) 50%, var(--border, #9eb1dc)); }
.login-inp:focus { border-color: var(--accent, #7e91ff); background: color-mix(in srgb, var(--bg, #070b18) 94%, transparent); box-shadow: 0 0 0 3px color-mix(in srgb, var(--accent, #7e91ff) 20%, transparent); }
.login-input-wrap:focus-within .login-input-icon { color: var(--accent, #7e91ff); }
.login-inp:disabled { opacity: .62; }
.login-pass-wrap .login-inp { padding-right: 44px; }
.login-eye {
  position: absolute; right: 6px; top: 50%; transform: translateY(-50%);
  width: 34px; height: 34px; display: inline-flex; align-items: center; justify-content: center;
  border: 0; background: transparent; color: var(--fg-dim, #7283a6); cursor: pointer; border-radius: 8px;
  transition: color .15s, background .15s;
}
.login-eye:hover { color: var(--fg, #f3f6ff); background: color-mix(in srgb, var(--fg) 8%, transparent); }
.login-row { display: flex; align-items: center; justify-content: space-between; gap: 10px; font-size: 11.5px; color: var(--fg-muted, #9ba9c9); }
.login-check { display: inline-flex; align-items: center; gap: 7px; cursor: pointer; user-select: none; }
.login-check input { accent-color: var(--accent, #7e91ff); width: 14px; height: 14px; margin: 0; }
.login-lang-tip { font-size: 10.5px; color: var(--fg-dim, #7283a6); white-space: nowrap; }
.login-err {
  display: flex; align-items: flex-start; gap: 8px; padding: 10px 11px;
  border: 1px solid color-mix(in srgb, var(--bad, #ff7b8a) 45%, transparent);
  background: color-mix(in srgb, var(--bad, #ff7b8a) 12%, transparent);
  color: var(--bad, #ff9aa5); border-radius: 10px; font-size: 12px; line-height: 1.45; word-break: break-word;
}
.login-err svg { flex: 0 0 auto; margin-top: 1px; }
.login-btn {
  height: 46px; width: 100%; margin-top: 2px; display: inline-flex; align-items: center; justify-content: center; gap: 8px;
  border: 0; border-radius: 11px; cursor: pointer; position: relative;
  background: linear-gradient(135deg, var(--accent, #7e91ff) 0%, color-mix(in srgb, var(--accent, #7e91ff) 58%, #4ce3d0) 100%);
  color: var(--accent-fg, #070b18); font-weight: 750; font-size: 13.5px; letter-spacing: .01em;
  box-shadow: 0 12px 28px color-mix(in srgb, var(--accent, #7e91ff) 30%, transparent), 0 1px 0 rgba(255,255,255,.25) inset;
  transition: transform .12s, filter .15s, box-shadow .15s;
}
.login-btn:hover { filter: brightness(1.07); transform: translateY(-1px); box-shadow: 0 16px 34px color-mix(in srgb, var(--accent, #7e91ff) 36%, transparent), 0 1px 0 rgba(255,255,255,.25) inset; }
.login-btn:active { transform: translateY(0); }
.login-btn:disabled { opacity: .7; cursor: default; transform: none; }
.login-btn-arrow { transition: transform .18s; }
.login-btn:hover .login-btn-arrow { transform: translateX(3px); }
.login-spin { width: 14px; height: 14px; border: 2px solid rgba(8,14,28,.28); border-top-color: currentColor; border-radius: 50%; animation: lspin .7s linear infinite; }
@keyframes lspin { to { transform: rotate(360deg); } }
.login-local-wrap { margin-top: 18px; display: flex; flex-direction: column; gap: 9px; }
.login-local-sep { display: flex; align-items: center; gap: 10px; color: var(--fg-dim, #7283a6); font-size: 10.5px; }
.login-local-sep::before, .login-local-sep::after { content: ''; flex: 1; height: 1px; background: color-mix(in srgb, var(--border, #9eb1dc) 60%, transparent); }
.login-local-btn {
  height: auto; min-height: 54px; padding: 9px 13px; justify-content: flex-start; gap: 10px; margin-top: 0;
  background: color-mix(in srgb, var(--accent, #7e91ff) 8%, var(--card, #101a2f)); color: var(--fg, #f3f6ff);
  border: 1px solid color-mix(in srgb, var(--accent, #7e91ff) 42%, transparent);
  box-shadow: none; font-weight: 600;
}
.login-local-btn:hover { background: color-mix(in srgb, var(--accent, #7e91ff) 14%, var(--card, #101a2f)); border-color: var(--accent, #7e91ff); box-shadow: 0 8px 22px color-mix(in srgb, var(--accent, #7e91ff) 16%, transparent); transform: none; }
.login-local-ic { width: 30px; height: 30px; border-radius: 8px; flex: none; display: inline-flex; align-items: center; justify-content: center; background: color-mix(in srgb, var(--accent, #7e91ff) 18%, transparent); color: var(--accent, #7e91ff); }
.login-local-txt { display: flex; flex-direction: column; align-items: flex-start; gap: 1px; text-align: left; min-width: 0; }
.login-local-txt b { font-size: 12.5px; font-weight: 650; line-height: 1.35; }
.login-local-txt small { font-size: 10.5px; color: var(--fg-muted, #9ba9c9); font-weight: 400; }
.login-local-btn .login-btn-arrow { margin-left: auto; color: var(--fg-muted, #9ba9c9); }
.login-local-note { margin: 0; font-size: 10.5px; line-height: 1.55; color: var(--fg-dim, #7283a6); }
.login-local-disabled { margin-top: 14px; text-align: center; }
.login-note { margin: 18px 0 0; padding-top: 14px; border-top: 1px solid color-mix(in srgb, var(--border, #9eb1dc) 45%, transparent); font-size: 10.5px; line-height: 1.65; color: var(--fg-dim, #7283a6); }
.login-foot { margin-top: 16px; text-align: center; font-size: 10.5px; color: var(--fg-dim, #7283a6); }

[data-theme="light"] #loginPage.login-page { background:
    radial-gradient(1100px 700px at 12% -10%, rgba(126,145,255,.22), transparent 60%),
    radial-gradient(900px 650px at 92% 108%, rgba(33,184,168,.12), transparent 58%),
    #f4f6fd; color: #0b1122; }
[data-theme="light"] .login-shell { background: rgba(255,255,255,.86); box-shadow: 0 36px 90px rgba(30,45,90,.16), 0 1px 0 #fff inset; border-color: rgba(60,80,140,.16); }
[data-theme="light"] .login-card { background: rgba(255,255,255,.92); }
[data-theme="light"] .login-inp { background: rgba(244,246,253,.9); color: #0b1122; }
[data-theme="light"] .login-inp:focus { background: #fff; }
[data-theme="light"] .login-btn { color: #fff; }
[data-theme="light"] .login-spin { border-color: rgba(255,255,255,.35); border-top-color: #fff; }
[data-theme="light"] .login-local-btn { color: #17203a; background: rgba(91,111,240,.07); }
[data-theme="light"] .login-local-btn:hover { background: rgba(91,111,240,.12); }
[data-theme="light"] .login-ghost { background: rgba(255,255,255,.75); color: #4a597a; }

@media (max-width: 920px) {
  #loginPage.login-page { justify-content: flex-start; padding: 68px 16px 26px; }
  .login-top { padding: 16px 18px; }
  .login-shell { grid-template-columns: 1fr; min-height: 0; max-width: 520px; }
  .login-showcase { padding: 30px 28px 26px; }
  .showcase-title { font-size: 28px; margin-bottom: 10px; }
  .showcase-desc { margin-bottom: 14px; font-size: 12px; }
  .showcase-chips { margin-bottom: 0; }
  .showcase-term, .showcase-points { display: none; }
  .login-card { padding: 28px 28px 24px; }
  .login-mobile-brand { display: flex; }
  .login-foot { margin-top: 14px; }
}
@media (max-width: 520px) {
  #loginPage.login-page { padding: 62px 12px 20px; }
  .login-top { padding: 12px 14px; }
  .login-showcase { padding: 22px 20px 18px; }
  .showcase-eyebrow { margin-bottom: 12px; font-size: 9px; }
  .showcase-title { font-size: 23px; }
  .showcase-desc { display: none; }
  .showcase-chips { gap: 5px; }
  .showcase-chips span { font-size: 9.5px; padding: 3px 7px; }
  .login-card { padding: 24px 20px 20px; }
  .login-heading h2 { font-size: 21px; }
  .login-lang-tip { display: none; }
  .login-top-ver { display: none; }
}
@media (prefers-reduced-motion: reduce) {
  .login-shell, .showcase-eyebrow .pulse, .term-caret span { animation: none; }
  .login-btn, .login-btn-arrow { transition: none; }
}
</style>
