<script setup>
import { reactive, ref, computed, onMounted } from 'vue'
import { api } from '../../../api'
import { t } from '../../../i18n'
import { toast } from '../../../store'
import { can, why } from '../../../perm'

const canManage = computed(() => can('server.settings'))
const denyTitle = computed(() => (canManage.value ? '' : why('server.settings')))

const loading = ref(true)
const saving = ref(false)
const restarting = ref(false)
const loadErr = ref('')
const actionErr = ref('')
const actionMsg = ref('')
const dataDir = ref('')
const binaryPath = ref('')
const settingsPath = ref('')
const currentBind = ref('')
const currentPort = ref(0)
const restartRequired = ref(false)

const form = reactive({
  bind: '127.0.0.1',
  port: '8730',
  whitelist_enabled: false,
  blacklist_enabled: false,
  whitelistText: '127.0.0.1',
  blacklistText: ''
})

const wildcardBind = computed(() => {
  const b = String(form.bind || '').trim()
  return b === '0.0.0.0' || b === '::' || b === '0:0:0:0:0:0:0:0'
})
const currentWildcard = computed(() => {
  const b = String(currentBind.value || '').trim()
  return b === '0.0.0.0' || b === '::' || b === '0:0:0:0:0:0:0:0'
})

function linesToArray(text) {
  return String(text || '').split(/\r?\n/).map(s => s.trim()).filter(Boolean)
}
function arrayToLines(arr) {
  return (Array.isArray(arr) ? arr : []).join('\n')
}

function applySettings(j) {
  if (!j || typeof j !== 'object') return
  const acc = j.access && typeof j.access === 'object' ? j.access : {}
  form.bind = typeof j.bind === 'string' ? j.bind : form.bind
  form.port = String(j.port != null ? j.port : form.port)
  form.whitelist_enabled = !!acc.whitelist_enabled
  form.blacklist_enabled = !!acc.blacklist_enabled
  form.whitelistText = arrayToLines(acc.whitelist)
  form.blacklistText = arrayToLines(acc.blacklist)
  if (typeof j.current_bind === 'string') currentBind.value = j.current_bind
  if (j.current_port != null) currentPort.value = Number(j.current_port) || 0
  restartRequired.value = !!j.restart_required
  if (typeof j.data_dir === 'string') dataDir.value = j.data_dir
  if (typeof j.binary_path === 'string') binaryPath.value = j.binary_path
  if (typeof j.settings_path === 'string') settingsPath.value = j.settings_path
}

async function loadSettings(silent) {
  if (!silent) loading.value = true
  loadErr.value = ''
  try {
    const j = await api('/api/server/settings')
    if (!j || j.ok !== true) {
      loadErr.value = (j && j.error) || t('读取服务设置失败', 'Failed to load server settings')
      return
    }
    applySettings(j)
  } catch (e) {
    loadErr.value = (e && e.message) || t('读取服务设置失败', 'Failed to load server settings')
  } finally {
    loading.value = false
  }
}

function payload(extra) {
  const p = {
    bind: String(form.bind || '').trim(),
    port: Number(String(form.port || '').trim()),
    access: {
      whitelist_enabled: !!form.whitelist_enabled,
      blacklist_enabled: !!form.blacklist_enabled,
      whitelist: linesToArray(form.whitelistText),
      blacklist: linesToArray(form.blacklistText)
    }
  }
  if (extra) Object.assign(p, extra)
  return p
}

async function saveSettings() {
  if (saving.value || restarting.value) return
  actionErr.value = ''
  actionMsg.value = ''
  const portNum = Number(String(form.port || '').trim())
  if (!isFinite(portNum) || portNum < 1 || portNum > 65535 || Math.floor(portNum) !== portNum) {
    actionErr.value = t('端口必须是 1–65535 的整数', 'Port must be an integer between 1 and 65535')
    return
  }
  saving.value = true
  try {
    let j = await api('/api/server/settings', { method: 'POST', body: payload() })
    if (j && j.ok !== true && j.code === 'would_lock_out' && typeof window !== 'undefined') {
      const ok = window.confirm(String(j.error || '') + '\n\n' +
        t('确认继续保存？保存后你当前的连接可能立即被拒绝。', 'Continue saving? Your current connection may be blocked immediately.'))
      if (!ok) return
      j = await api('/api/server/settings', { method: 'POST', body: payload({ confirm_lockout: true }) })
    }
    if (!j || j.ok !== true) {
      actionErr.value = (j && j.error) || t('保存失败', 'Save failed')
      return
    }
    applySettings(j)
    actionMsg.value = restartRequired.value
      ? t('已保存，重启后生效（访问控制规则已立即生效）', 'Saved — restart required to apply (access rules take effect immediately)')
      : t('已保存（访问控制规则已立即生效）', 'Saved (access rules take effect immediately)')
    toast(t('服务设置已保存', 'Server settings saved'))
  } catch (e) {
    actionErr.value = (e && e.message) || t('保存失败', 'Save failed')
  } finally {
    saving.value = false
  }
}

function targetBaseUrl(bind, port) {
  const proto = (typeof window !== 'undefined' && window.location && window.location.protocol) || 'http:'
  const b = String(bind || '').trim()
  const curHost = (typeof window !== 'undefined' && window.location && window.location.hostname) || '127.0.0.1'
  let host = b
  if (b === '0.0.0.0' || b === '::' || b === '0:0:0:0:0:0:0:0') {
    host = curHost
    if (host.indexOf(':') >= 0 && host[0] !== '[') host = '[' + host + ']'
  } else if (b === '::1') {
    host = '[::1]'
  } else if (b.indexOf(':') >= 0 && b[0] !== '[') {
    host = '[' + b + ']'
  } else if (b === '127.0.0.1') {
    host = '127.0.0.1'
  }
  return proto + '//' + host + ':' + Number(port)
}

function sleep(ms) {
  return new Promise(resolve => setTimeout(resolve, ms))
}

async function probeHealth(base) {
  const sameOrigin = typeof window !== 'undefined' && window.location &&
    base === (window.location.protocol + '//' + window.location.host)
  const ctl = typeof AbortController !== 'undefined' ? new AbortController() : null
  const timer = ctl ? setTimeout(() => { try { ctl.abort() } catch (e) {} }, 1500) : null
  try {
    if (sameOrigin) {
      const r = await fetch(base + '/api/health?_=' + Date.now(), {
        cache: 'no-store',
        signal: ctl ? ctl.signal : undefined
      })
      if (!r.ok) return false
      const j = await r.json()
      return !!(j && j.ok === true)
    }
    await fetch(base + '/api/health?_=' + Date.now(), {
      mode: 'no-cors',
      cache: 'no-store',
      signal: ctl ? ctl.signal : undefined
    })
    return true
  } catch (e) {
    return false
  } finally {
    if (timer) clearTimeout(timer)
  }
}

async function restartService() {
  if (restarting.value || saving.value) return
  actionErr.value = ''
  actionMsg.value = ''
  const portNum = Number(String(form.port || '').trim())
  if (!isFinite(portNum) || portNum < 1 || portNum > 65535 || Math.floor(portNum) !== portNum) {
    actionErr.value = t('端口必须是 1–65535 的整数', 'Port must be an integer between 1 and 65535')
    return
  }
  restarting.value = true
  actionMsg.value = t('正在保存设置…', 'Saving settings…')
  try {
    let sj = await api('/api/server/settings', { method: 'POST', body: payload() })
    if (sj && sj.ok !== true && sj.code === 'would_lock_out' && typeof window !== 'undefined') {
      const ok = window.confirm(String(sj.error || '') + '\n\n' +
        t('确认继续保存？保存后你当前的连接可能立即被拒绝。', 'Continue saving? Your current connection may be blocked immediately.'))
      if (!ok) { restarting.value = false; actionMsg.value = ''; return }
      sj = await api('/api/server/settings', { method: 'POST', body: payload({ confirm_lockout: true }) })
    }
    if (!sj || sj.ok !== true) {
      actionErr.value = (sj && sj.error) || t('保存失败', 'Save failed')
      actionMsg.value = ''
      restarting.value = false
      return
    }
    applySettings(sj)
    actionMsg.value = t('正在重启…', 'Restarting…')
    const j = await api('/api/server/restart', { method: 'POST', body: {} })
    if (!j || j.ok !== true) {
      actionErr.value = (j && j.error) || t('重启服务失败', 'Failed to restart service')
      actionMsg.value = ''
      return
    }
    const base = targetBaseUrl(j.bind || form.bind, j.port != null ? j.port : form.port)
    // 给旧进程停止/连接释放留出时间，再轮询新地址
    await sleep(900)
    let ready = false
    for (let i = 0; i < 40; i++) {
      if (await probeHealth(base)) { ready = true; break }
      await sleep(700)
    }
    if (ready) {
      actionMsg.value = t('重启成功，正在跳转到新地址…', 'Restarted — redirecting to the new address…')
      window.location.href = base + '/'
      return
    }
    actionErr.value = t('新地址暂未就绪，重启可能失败。请检查重启日志与当前监听信息。',
      'The new address did not become ready. Check restart.log and the current listening info.')
    await loadSettings(true)
    restarting.value = false
  } catch (e) {
    actionErr.value = (e && e.message) || t('重启服务失败', 'Failed to restart service')
    actionMsg.value = ''
    restarting.value = false
  }
}

onMounted(() => { loadSettings(false) })
</script>

<template>
  <div class="pane active ss-pane" id="serverSettingsPane">
    <div class="ss-wrap">
      <div class="ss-head">
        <div class="ss-head-ic"><svg class="ic"><use href="#i-key"/></svg></div>
        <div class="ss-head-txt">
          <h2>{{ t('服务设置', 'Server Settings') }}</h2>
          <p>{{ t('配置监听地址与端口、访问控制白/黑名单，并可从页面重启服务。', 'Configure listen address & port, access allow/deny lists, and restart the service from here.') }}</p>
        </div>
        <span class="ss-badge" :class="restarting ? 'warn' : 'ok'"><i></i>{{ restarting ? t('重启中', 'Restarting') : t('服务运行中', 'Running') }}</span>
      </div>

      <div v-if="!canManage" class="ss-alert danger" role="alert">
        {{ denyTitle || t('需要 security:manage 权限', 'Requires security:manage permission') }}
      </div>

      <div v-if="loading" class="ss-card ss-loading">{{ t('正在读取服务设置…', 'Loading server settings…') }}</div>
      <div v-else-if="loadErr" class="ss-alert danger" role="alert">
        <span>{{ loadErr }}</span>
        <button class="btn ghost ss-inline-btn" type="button" @click="loadSettings(false)">{{ t('重试', 'Retry') }}</button>
      </div>

      <template v-else>
        <div class="ss-card">
          <div class="ss-card-h">
            <span class="ss-card-title">{{ t('当前监听信息', 'Current Listening') }}</span>
            <span class="ss-api">GET /api/server/settings</span>
          </div>
          <div class="ss-info-grid">
            <span class="ss-k">{{ t('当前监听', 'Listening on') }}</span>
            <span class="ss-v mono">{{ currentBind }}:{{ currentPort }}</span>
            <span class="ss-k">{{ t('已保存配置', 'Saved config') }}</span>
            <span class="ss-v mono">
              {{ form.bind }}:{{ form.port }}
              <span v-if="restartRequired" class="ss-chip warn">{{ t('重启后生效', 'Restart required') }}</span>
            </span>
            <span class="ss-k">{{ t('数据目录', 'Data directory') }}</span>
            <span class="ss-v mono ss-break">{{ dataDir || '—' }}</span>
            <span class="ss-k">{{ t('配置文件', 'Settings file') }}</span>
            <span class="ss-v mono ss-break">{{ settingsPath || '—' }}</span>
            <span class="ss-k">{{ t('可执行文件', 'Binary path') }}</span>
            <span class="ss-v mono ss-break">{{ binaryPath || '—' }}</span>
          </div>
        </div>

        <div v-if="wildcardBind || currentWildcard" class="ss-alert warn" role="alert">
          <svg class="ic"><use href="#i-x"/></svg>
          <span>{{ t('警告：监听 0.0.0.0 / :: 会向所有网络接口开放访问。请设置强密码账号，并使用访问白名单限制来源；本地 local 直接登录仍仅在回环请求可用。', 'Warning: listening on 0.0.0.0 / :: exposes uvcat to all network interfaces. Use strong account passwords and whitelist allowed sources; local direct sign-in remains loopback-only.') }}</span>
        </div>

        <div class="ss-card">
          <div class="ss-card-h">
            <span class="ss-card-title">{{ t('监听地址与端口', 'Bind Address & Port') }}</span>
            <span class="ss-api">POST /api/server/settings · POST /api/server/restart</span>
          </div>
          <div class="ss-form">
            <label class="ss-field" for="serverBind">
              <span>{{ t('监听地址', 'Bind address') }}</span>
              <input id="serverBind" v-model="form.bind" class="inp ss-inp mono" type="text" spellcheck="false"
                     :disabled="!canManage || restarting" :placeholder="t('默认 127.0.0.1；可填 0.0.0.0 / IPv6', 'Default 127.0.0.1; 0.0.0.0 / IPv6 allowed')">
            </label>
            <label class="ss-field ss-port" for="serverPort">
              <span>{{ t('端口', 'Port') }}</span>
              <input id="serverPort" v-model="form.port" class="inp ss-inp mono" type="number" min="1" max="65535"
                     :disabled="!canManage || restarting" placeholder="8730">
            </label>
          </div>
          <p class="ss-hint">{{ t('修改监听地址或端口后点击「重启服务」会自动保存并重启（Windows 服务模式会重启 uvcat 服务）；访问控制规则保存后立即生效。重启成功后页面会自动跳转到新地址。', 'Clicking Restart service saves changes and restarts (in Windows service mode it restarts the uvcat service). Access rules take effect immediately after saving. The page redirects to the new address after a successful restart.') }}</p>
          <div class="ss-actions">
            <button id="serverSaveSettings" class="btn run" type="button"
                    :disabled="!canManage || saving || restarting" :title="denyTitle || 'POST /api/server/settings'"
                    @click="saveSettings">
              <span v-if="saving" class="ss-spin"></span>{{ saving ? t('保存中…', 'Saving…') : t('保存设置', 'Save settings') }}
            </button>
            <button id="serverRestart" class="btn" type="button"
                    :disabled="!canManage || saving || restarting" :title="denyTitle || 'POST /api/server/restart'"
                    @click="restartService">
              <span v-if="restarting" class="ss-spin"></span>{{ restarting ? t('正在重启…', 'Restarting…') : t('重启服务', 'Restart service') }}
            </button>
            <span v-if="restarting" class="ss-hint ss-inline">{{ t('正在等待新地址 /api/health 就绪…', 'Waiting for /api/health at the new address…') }}</span>
          </div>
        </div>

        <div class="ss-card">
          <div class="ss-card-h">
            <span class="ss-card-title">{{ t('访问控制（白名单 / 黑名单）', 'Access Control (Allow / Deny Lists)') }}</span>
            <span class="ss-chip" :class="form.whitelist_enabled || form.blacklist_enabled ? 'ok' : ''">{{ form.whitelist_enabled || form.blacklist_enabled ? t('已启用', 'Enabled') : t('未启用', 'Disabled') }}</span>
          </div>
          <ul class="ss-rules">
            <li>{{ t('黑名单优先于白名单；命中黑名单直接拒绝（ip_blacklisted）。', 'The blacklist has priority; matches are rejected with ip_blacklisted.') }}</li>
            <li>{{ t('白名单启用且非空时，仅放行列表内的地址（否则 ip_not_allowed）；两项都关闭时不限制。', 'When the whitelist is enabled and non-empty, only listed addresses are allowed (otherwise ip_not_allowed). With both disabled, no restriction.') }}</li>
            <li>{{ t('本机 127.0.0.1 / ::1 同样受规则约束；请谨慎保存，避免把自己锁在外面。', 'Loopback 127.0.0.1 / ::1 is also subject to the rules. Be careful not to lock yourself out.') }}</li>
            <li>{{ t('每行一个 IP 或 CIDR（例如 127.0.0.1、192.168.1.0/24、::1、::1/128），最多 256 条。', 'One IP or CIDR per line (e.g. 127.0.0.1, 192.168.1.0/24, ::1, ::1/128), up to 256 entries.') }}</li>
          </ul>
          <div class="ss-lists">
            <div class="ss-list">
              <label class="ss-check" for="accessWhitelistEnabled">
                <input id="accessWhitelistEnabled" v-model="form.whitelist_enabled" type="checkbox" :disabled="!canManage || restarting">
                <span>{{ t('启用白名单', 'Enable whitelist') }}</span>
              </label>
              <textarea id="accessWhitelist" v-model="form.whitelistText" rows="7" class="inp mono ss-ta"
                        :disabled="!canManage || restarting" :placeholder="t('每行一个 IP 或 CIDR', 'One IP or CIDR per line')"></textarea>
            </div>
            <div class="ss-list">
              <label class="ss-check" for="accessBlacklistEnabled">
                <input id="accessBlacklistEnabled" v-model="form.blacklist_enabled" type="checkbox" :disabled="!canManage || restarting">
                <span>{{ t('启用黑名单', 'Enable blacklist') }}</span>
              </label>
              <textarea id="accessBlacklist" v-model="form.blacklistText" rows="7" class="inp mono ss-ta"
                        :disabled="!canManage || restarting" :placeholder="t('每行一个 IP 或 CIDR', 'One IP or CIDR per line')"></textarea>
            </div>
          </div>
        </div>

        <div v-if="actionErr" class="ss-alert danger" role="alert">
          <svg class="ic"><use href="#i-x"/></svg><span>{{ actionErr }}</span>
        </div>
        <div v-if="actionMsg" class="ss-alert ok" role="status">
          <svg class="ic"><use href="#i-check"/></svg><span>{{ actionMsg }}</span>
        </div>
      </template>
    </div>
  </div>
</template>

<style scoped>
.ss-pane { height: 100%; overflow: auto; background: var(--bg); color: var(--fg); font-family: var(--font-sans); }
.ss-wrap { max-width: 980px; margin: 0 auto; padding: 18px 18px 28px; display: flex; flex-direction: column; gap: 14px; }
.ss-head { display: flex; align-items: center; gap: 12px; padding: 2px 2px 6px; }
.ss-head-ic { width: 38px; height: 38px; border-radius: 11px; flex: none; display: inline-flex; align-items: center; justify-content: center; background: var(--accent-soft); color: var(--accent); border: 1px solid var(--border-soft); }
.ss-head-txt { min-width: 0; }
.ss-head-txt h2 { margin: 0 0 3px; font-size: 17px; font-weight: 700; color: var(--fg); letter-spacing: -.01em; }
.ss-head-txt p { margin: 0; font-size: 12px; color: var(--fg-muted); line-height: 1.5; }
.ss-badge { margin-left: auto; flex: none; display: inline-flex; align-items: center; gap: 6px; padding: 4px 10px; border-radius: 999px; font-size: 11px; font-weight: 600; background: var(--accent-soft); color: var(--accent); border: 1px solid var(--border-soft); }
.ss-badge i { width: 6px; height: 6px; border-radius: 50%; background: currentColor; }
.ss-badge.warn { background: color-mix(in srgb, var(--warn) 15%, transparent); color: var(--warn); border-color: color-mix(in srgb, var(--warn) 35%, transparent); }
.ss-card { background: var(--card); border: 1px solid var(--border); border-radius: var(--r-lg, 8px); box-shadow: 0 1px 0 rgba(255,255,255,.03) inset; overflow: hidden; }
.ss-card-h { display: flex; align-items: center; gap: 10px; padding: 11px 14px; border-bottom: 1px solid var(--border-soft); background: color-mix(in srgb, var(--muted) 55%, transparent); }
.ss-card-title { font-size: 13px; font-weight: 650; color: var(--fg); }
.ss-api { margin-left: auto; font: 500 10px var(--font-mono); color: var(--fg-dim); white-space: nowrap; }
.ss-loading { padding: 26px; text-align: center; color: var(--fg-muted); font-size: 13px; }
.ss-info-grid { padding: 13px 14px; display: grid; grid-template-columns: 130px minmax(0, 1fr); gap: 9px 14px; font-size: 12.5px; align-items: baseline; }
.ss-k { color: var(--fg-muted); }
.ss-v { color: var(--fg); min-width: 0; }
.ss-break { word-break: break-all; }
.ss-chip { display: inline-flex; align-items: center; margin-left: 8px; padding: 1px 8px; border-radius: 999px; font-size: 10.5px; font-weight: 600; border: 1px solid var(--border-soft); color: var(--fg-muted); background: var(--bg-soft); }
.ss-chip.warn { color: var(--warn); background: color-mix(in srgb, var(--warn) 12%, transparent); border-color: color-mix(in srgb, var(--warn) 32%, transparent); }
.ss-chip.ok { color: var(--info); background: color-mix(in srgb, var(--info) 12%, transparent); border-color: color-mix(in srgb, var(--info) 32%, transparent); }
.ss-form { display: grid; grid-template-columns: minmax(0, 1fr) 180px; gap: 14px; padding: 14px 14px 8px; }
.ss-field { display: flex; flex-direction: column; gap: 6px; font-size: 11.5px; font-weight: 600; color: var(--fg-muted); }
.ss-inp { width: 100%; height: 34px; padding: 0 10px; box-sizing: border-box; border: 1px solid var(--border); border-radius: var(--r-md, 6px); background: var(--bg); color: var(--fg); font-size: 13px; outline: none; transition: border-color .15s, box-shadow .15s; }
.ss-inp:focus { border-color: var(--accent); box-shadow: 0 0 0 3px var(--accent-soft); }
.ss-inp:disabled { opacity: .62; cursor: not-allowed; }
.ss-hint { margin: 0; padding: 0 14px 12px; font-size: 11.5px; line-height: 1.65; color: var(--fg-muted); }
.ss-hint.ss-inline { padding: 0; }
.ss-actions { display: flex; align-items: center; gap: 10px; flex-wrap: wrap; padding: 4px 14px 14px; }
.ss-actions .btn { height: 32px; padding: 0 13px; border-radius: var(--r-md, 6px); font-size: 12.5px; }
.ss-inline-btn { margin-left: 8px; height: 28px; padding: 0 10px; }
.ss-spin { width: 12px; height: 12px; border: 2px solid currentColor; border-right-color: transparent; border-radius: 50%; display: inline-block; animation: ssSpin .7s linear infinite; margin-right: 2px; }
@keyframes ssSpin { to { transform: rotate(360deg); } }
.ss-rules { margin: 0; padding: 12px 14px 4px 32px; color: var(--fg-muted); font-size: 11.5px; line-height: 1.75; }
.ss-rules li { margin-bottom: 2px; }
.ss-rules li::marker { color: var(--accent); }
.ss-lists { display: grid; grid-template-columns: 1fr 1fr; gap: 14px; padding: 10px 14px 14px; }
.ss-list { display: flex; flex-direction: column; gap: 7px; min-width: 0; }
.ss-check { display: inline-flex; align-items: center; gap: 7px; font-size: 12px; font-weight: 600; color: var(--fg); cursor: pointer; user-select: none; }
.ss-check input { accent-color: var(--accent); width: 14px; height: 14px; margin: 0; }
.ss-ta { height: auto; padding: 8px 10px; line-height: 1.6; resize: vertical; font-size: 12px; }
.ss-alert { display: flex; align-items: flex-start; gap: 8px; padding: 10px 12px; border-radius: var(--r-md, 6px); font-size: 12px; line-height: 1.55; border: 1px solid var(--border); background: var(--bg-soft); color: var(--fg-muted); }
.ss-alert svg { flex: none; margin-top: 1px; }
.ss-alert.danger { border-color: color-mix(in srgb, var(--danger) 45%, transparent); background: color-mix(in srgb, var(--danger) 10%, transparent); color: var(--danger); }
.ss-alert.warn { border-color: color-mix(in srgb, var(--warn) 38%, transparent); background: color-mix(in srgb, var(--warn) 10%, transparent); color: var(--warn); }
.ss-alert.ok { border-color: color-mix(in srgb, var(--info) 38%, transparent); background: color-mix(in srgb, var(--info) 10%, transparent); color: var(--info); }
.mono { font-family: var(--font-mono); }
@media (max-width: 720px) {
  .ss-wrap { padding: 12px 10px 22px; }
  .ss-form { grid-template-columns: 1fr; }
  .ss-lists { grid-template-columns: 1fr; }
  .ss-info-grid { grid-template-columns: 1fr; gap: 4px; }
  .ss-k { margin-top: 7px; font-size: 11px; }
  .ss-badge { display: none; }
  .ss-api { display: none; }
}
</style>
