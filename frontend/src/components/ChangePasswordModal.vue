<script setup>
import { ref, computed, onMounted, onBeforeUnmount, nextTick } from 'vue'
import { t } from '../i18n'
import { changeExpiredPassword } from '../api'

const props = defineProps({
  kind: { type: String, default: 'mysql' },
  host: { type: String, default: '127.0.0.1' },
  port: { type: [Number, String], default: 3306 },
  user: { type: String, default: '' },
  oldPassword: { type: String, default: '' },
  database: { type: String, default: '' },
  connectionName: { type: String, default: '' },
  savePassword: { type: Boolean, default: false }
})
const emit = defineEmits(['close', 'done'])

const step = ref(1)
const newPass = ref('')
const confirmPass = ref('')
const error = ref('')
const busy = ref(false)
const newRef = ref(null)
const confirmRef = ref(null)

const displayKind = computed(() => {
  const k = String(props.kind || 'mysql').toLowerCase()
  return (k === 'mariadb') ? 'MariaDB' : 'MySQL'
})
const displayHost = computed(() => String(props.host || '').trim() || '127.0.0.1')
const displayPort = computed(() => {
  const n = parseInt(props.port, 10)
  return n > 0 ? n : 3306
})
const userAtHost = computed(() => {
  const u = String(props.user || '').trim() || '?'
  return u + '@' + displayHost.value + ':' + displayPort.value
})
const userAndHost = computed(() => {
  const u = String(props.user || '').trim() || '?'
  return u + '@' + displayHost.value
})

function close() {
  if (busy.value) return
  emit('close')
}
function onKey(e) {
  if (e.key === 'Escape') {
    if (typeof e.stopPropagation === 'function') e.stopPropagation()
    if (busy.value) return
    close()
  }
}

function validate() {
  if (!newPass.value) {
    error.value = t('请输入新密码', 'Please enter a new password')
    return false
  }
  if (newPass.value !== confirmPass.value) {
    error.value = t('两次输入的新密码不一致', 'The two passwords do not match')
    return false
  }
  return true
}

function nextStep() {
  error.value = ''
  if (!validate()) return
  step.value = 2
}
function backStep() {
  error.value = ''
  step.value = 1
  nextTick(() => { if (newRef.value) newRef.value.focus() })
}

async function submit() {
  if (busy.value) return
  error.value = ''
  if (!validate()) { step.value = 1; return }
  busy.value = true
  try {
    const body = {
      kind: String(props.kind || 'mysql').toLowerCase() === 'mariadb' ? 'mariadb' : 'mysql',
      host: displayHost.value,
      port: displayPort.value,
      user: String(props.user || '').trim(),
      old_password: props.oldPassword || '',
      new_password: newPass.value,
      database: props.database || '',
      connection_name: props.connectionName || ''
    }
    if (props.savePassword) body.save_password = true
    const j = await changeExpiredPassword(body)
    if (!j || j.ok !== true) {
      error.value = (j && j.error) || t('修改密码失败，请检查旧密码与新密码后重试', 'Failed to change password. Check the current and new passwords and try again.')
      busy.value = false
      return
    }
    busy.value = false
    emit('done', newPass.value)
  } catch (e) {
    error.value = (e && e.message) || String(e)
    busy.value = false
  }
}

onMounted(async () => {
  document.addEventListener('keydown', onKey, true)
  await nextTick()
  if (newRef.value) newRef.value.focus()
})
onBeforeUnmount(() => document.removeEventListener('keydown', onKey, true))
</script>

<template>
  <div class="modal-backdrop" id="changePwdModal" style="z-index:340" role="presentation">
    <div class="modal" style="width:450px" role="dialog" aria-modal="true" aria-labelledby="cpTitle">
      <div class="modal-h">
        <span class="cf-ico warn"><svg class="ic"><use href="#i-key"/></svg></span>
        <span id="cpTitle">{{ t('修改过期密码', 'Change expired password') }}</span>
        <span class="spacer"></span>
        <button type="button" class="icon-btn" id="cpClose" :title="t('关闭（Esc）', 'Close (Esc)')" :disabled="busy" @click="close"><svg class="ic"><use href="#i-x"/></svg></button>
      </div>
      <div class="modal-b">
        <div class="cf-msg">
          {{ t('数据库账户', 'Database account') }} <span class="mono">{{ userAtHost }}</span>
          {{ t('（' + displayKind + '）的密码已过期，需要先修改密码才能继续。', '(' + displayKind + ') has an expired password. Change it before continuing.') }}
        </div>

        <template v-if="step === 1">
          <label class="field">{{ t('新密码', 'New password') }}
            <input id="cpNew" ref="newRef" v-model="newPass" type="password" autocomplete="new-password" :disabled="busy" @keyup.enter="nextStep">
          </label>
          <label class="field">{{ t('确认新密码', 'Confirm new password') }}
            <input id="cpConfirm" ref="confirmRef" v-model="confirmPass" type="password" autocomplete="new-password" :disabled="busy" @keyup.enter="nextStep">
          </label>
          <div v-if="error" class="cf-msg" id="cpError" style="color:var(--danger)">{{ error }}</div>
        </template>

        <template v-else>
          <div class="cf-msg" id="cpConfirmText">
            {{ t('确认修改用户', 'Change the password for user') }}
            <span class="mono">{{ userAndHost }}</span>
            {{ t('的密码？修改后立即生效。', '? The change takes effect immediately.') }}
          </div>
          <div v-if="error" class="cf-msg" id="cpError" style="color:var(--danger)">{{ error }}</div>
        </template>
      </div>
      <div class="modal-f">
        <template v-if="step === 1">
          <button type="button" class="btn ghost" id="cpCancel" :disabled="busy" @click="close">{{ t('取消', 'Cancel') }}</button>
          <span class="spacer"></span>
          <button type="button" class="btn run" id="cpNext" :disabled="busy" @click="nextStep">{{ t('下一步', 'Next') }}</button>
        </template>
        <template v-else>
          <button type="button" class="btn ghost" id="cpBack" :disabled="busy" @click="backStep">{{ t('返回修改', 'Back') }}</button>
          <span class="spacer"></span>
          <button type="button" class="btn ghost" id="cpCancel2" :disabled="busy" @click="close">{{ t('取消', 'Cancel') }}</button>
          <button type="button" class="btn run" id="cpSubmit" :disabled="busy" @click="submit">
            <span v-if="busy" class="spin"></span><svg v-else class="ic"><use href="#i-check"/></svg>{{ t('确认修改', 'Confirm change') }}
          </button>
        </template>
      </div>
    </div>
  </div>
</template>
