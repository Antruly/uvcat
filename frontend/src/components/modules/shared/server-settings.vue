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
  restarting.value = true
  actionMsg.value = t('正在重启…', 'Restarting…')
  try {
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
  <div class="pane active" id="serverSettingsPane">
    <div style="padding:16px;max-width:920px">
      <div class="card">
        <div class="card-h">
          <svg class="ic"><use href="#i-key"/></svg>
          <span class="bk-ttl">{{ t('服务设置', 'Server Settings') }}</span>
          <span class="spacer"></span>
          <span class="muted">GET/POST /api/server/settings · POST /api/server/restart</span>
        </div>
        <div style="padding:14px 16px">
          <div v-if="!canManage" class="login-err" role="alert" style="margin-bottom:12px">
            {{ denyTitle || t('需要 security:manage 权限', 'Requires security:manage permission') }}
          </div>

          <div v-if="loading" class="muted">{{ t('正在读取服务设置…', 'Loading server settings…') }}</div>
          <div v-else-if="loadErr" class="login-err" role="alert">
            <span>{{ loadErr }}</span>
            <button class="btn ghost" type="button" style="margin-left:8px" @click="loadSettings(false)">{{ t('重试', 'Retry') }}</button>
          </div>

          <template v-else>
            <div class="card" style="margin-bottom:14px">
              <div class="card-h">
                <span class="bk-ttl">{{ t('当前监听信息', 'Current Listening') }}</span>
                <span class="spacer"></span>
                <span class="badge" style="background:rgba(74,222,128,.18);color:#4ade80">{{ t('正在运行', 'Running') }}</span>
              </div>
              <div style="padding:12px 14px;display:grid;grid-template-columns:140px 1fr;gap:8px 12px;font-size:13px">
                <span class="muted">{{ t('当前监听', 'Listening on') }}</span>
                <span class="mono">{{ currentBind }}:{{ currentPort }}</span>
                <span class="muted">{{ t('已保存配置', 'Saved config') }}</span>
                <span class="mono">
                  {{ form.bind }}:{{ form.port }}
                  <span v-if="restartRequired" class="badge" style="margin-left:8px;background:rgba(255,184,107,.18);color:#ffb86b">
                    {{ t('已保存，重启后生效', 'Saved — restart required') }}
                  </span>
                </span>
                <span class="muted">{{ t('数据目录', 'Data directory') }}</span>
                <span class="mono" style="word-break:break-all">{{ dataDir || '—' }}</span>
                <span class="muted">{{ t('配置文件', 'Settings file') }}</span>
                <span class="mono" style="word-break:break-all">{{ settingsPath || '—' }}</span>
                <span class="muted">{{ t('可执行文件', 'Binary path') }}</span>
                <span class="mono" style="word-break:break-all">{{ binaryPath || '—' }}</span>
              </div>
            </div>

            <div v-if="wildcardBind || currentWildcard" class="login-err" role="alert" style="margin-bottom:14px">
              {{ t('警告：监听 0.0.0.0 / :: 会向所有网络接口开放访问。请设置强密码账号，并使用访问白名单限制来源；本地 local 直接登录仍仅在回环请求可用。',
                'Warning: listening on 0.0.0.0 / :: exposes uvcat to all network interfaces. Use strong account passwords and whitelist allowed sources; local direct sign-in remains loopback-only.') }}
            </div>

            <div class="card" style="margin-bottom:14px">
              <div class="card-h">
                <span class="bk-ttl">{{ t('监听地址与端口', 'Bind Address & Port') }}</span>
              </div>
              <div style="padding:14px;display:grid;grid-template-columns:140px 1fr;gap:12px;align-items:center">
                <label class="muted" for="serverBind">{{ t('监听地址', 'Bind address') }}</label>
                <input id="serverBind" v-model="form.bind" class="login-inp" type="text" spellcheck="false"
                       :disabled="!canManage || restarting" :placeholder="t('默认 127.0.0.1；可填 0.0.0.0 / IPv6', 'Default 127.0.0.1; 0.0.0.0 / IPv6 allowed')">
                <label class="muted" for="serverPort">{{ t('端口', 'Port') }}</label>
                <input id="serverPort" v-model="form.port" class="login-inp" type="number" min="1" max="65535"
                       :disabled="!canManage || restarting" placeholder="8730">
              </div>
              <div style="padding:0 14px 12px" class="muted">
                {{ t('修改监听地址或端口后需要点击「重启服务」才会生效；访问控制规则保存后立即生效。', 'Listen address/port changes require restarting; access rules take effect immediately after saving.') }}
              </div>
            </div>

            <div class="card" style="margin-bottom:14px">
              <div class="card-h">
                <span class="bk-ttl">{{ t('访问控制（白名单 / 黑名单）', 'Access Control (Allow / Deny Lists)') }}</span>
              </div>
              <div style="padding:14px">
                <div class="muted" style="font-size:12px;line-height:1.7;margin-bottom:12px">
                  <div>• {{ t('规则说明：黑名单优先于白名单；命中黑名单直接拒绝（ip_blacklisted）。', 'Rules: the blacklist takes priority; matches are rejected with ip_blacklisted.') }}</div>
                  <div>• {{ t('白名单启用且非空时，仅放行列表内的地址（否则 ip_not_allowed）；两项都关闭时不限制。', 'When the whitelist is enabled and non-empty, only listed addresses are allowed (otherwise ip_not_allowed). With both disabled, no restriction.') }}</div>
                  <div>• {{ t('本机 127.0.0.1 / ::1 同样受规则约束；请谨慎保存，避免把自己锁在外面。', 'Loopback 127.0.0.1 / ::1 is also subject to the rules. Be careful not to lock yourself out.') }}</div>
                  <div>• {{ t('每行一个 IP 或 CIDR（例如 127.0.0.1、192.168.1.0/24、::1、::1/128），最多 256 条。', 'One IP or CIDR per line (e.g. 127.0.0.1, 192.168.1.0/24, ::1, ::1/128), up to 256 entries.') }}</div>
                </div>
                <div style="display:grid;grid-template-columns:1fr 1fr;gap:14px">
                  <div>
                    <label class="login-check" style="display:flex;gap:8px;align-items:center;margin-bottom:8px">
                      <input id="accessWhitelistEnabled" v-model="form.whitelist_enabled" type="checkbox" :disabled="!canManage || restarting">
                      <span>{{ t('启用白名单', 'Enable whitelist') }}</span>
                    </label>
                    <textarea id="accessWhitelist" v-model="form.whitelistText" rows="6" class="login-inp mono"
                              style="width:100%;resize:vertical" :disabled="!canManage || restarting"
                              :placeholder="t('每行一个 IP 或 CIDR', 'One IP or CIDR per line')"></textarea>
                  </div>
                  <div>
                    <label class="login-check" style="display:flex;gap:8px;align-items:center;margin-bottom:8px">
                      <input id="accessBlacklistEnabled" v-model="form.blacklist_enabled" type="checkbox" :disabled="!canManage || restarting">
                      <span>{{ t('启用黑名单', 'Enable blacklist') }}</span>
                    </label>
                    <textarea id="accessBlacklist" v-model="form.blacklistText" rows="6" class="login-inp mono"
                              style="width:100%;resize:vertical" :disabled="!canManage || restarting"
                              :placeholder="t('每行一个 IP 或 CIDR', 'One IP or CIDR per line')"></textarea>
                  </div>
                </div>
              </div>
            </div>

            <div v-if="actionErr" class="login-err" role="alert" style="margin-bottom:12px">
              <span>{{ actionErr }}</span>
            </div>
            <div v-if="actionMsg" class="muted" style="margin-bottom:12px;color:#4ade80">{{ actionMsg }}</div>

            <div style="display:flex;gap:10px;align-items:center;flex-wrap:wrap">
              <button id="serverSaveSettings" class="btn run" type="button"
                      :disabled="!canManage || saving || restarting" :title="denyTitle || 'POST /api/server/settings'"
                      @click="saveSettings">
                {{ saving ? t('保存中…', 'Saving…') : t('保存设置', 'Save settings') }}
              </button>
              <button id="serverRestart" class="btn" type="button"
                      :disabled="!canManage || saving || restarting" :title="denyTitle || 'POST /api/server/restart'"
                      @click="restartService">
                {{ restarting ? t('正在重启…', 'Restarting…') : t('重启服务', 'Restart service') }}
              </button>
              <span v-if="restarting" class="muted">{{ t('正在重启…等待新地址 /api/health 就绪', 'Restarting… waiting for /api/health at the new address') }}</span>
            </div>
          </template>
        </div>
      </div>
    </div>
  </div>
</template>
