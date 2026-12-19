<script setup>
import { reactive, computed, onMounted } from 'vue'
import { toast } from '../../store'
import { P, can, why } from '../../perm'
import {
  fetchApiKeys, createApiKey, rotateApiKey, deleteApiKey, errText, netErr
} from '../modules/shared/api-keys/apiKeysApi'
import { fmtMs } from '../modules/shared/api-keys/apiKeysHelpers'

const SCOPES = [
  { value: 'read', label: '只读（data:real）', perms: ['data:real'] },
  { value: 'write', label: '读写（data:real + data:edit）', perms: ['data:real', 'data:edit'] },
  { value: 'ddl', label: '读写 + DDL（data:real + data:edit + ddl:create/alter/drop）', perms: ['data:real', 'data:edit', 'ddl:create', 'ddl:alter', 'ddl:drop'] },
  { value: 'maint', label: '维护（data:real + ddl:maintenance）', perms: ['data:real', 'ddl:maintenance'] }
]
const EXPS = [
  { value: '30', label: '30 天' },
  { value: '90', label: '90 天' },
  { value: '0', label: '永不过期' }
]

const st = reactive({
  keys: [],
  count: 0,
  storage: '',
  loading: false,
  loaded: false,
  err: '',
  actionErr: '',
  createErr: '',
  busyOp: '',
  creating: false,
  showNew: false,
  form: { name: '', scope: 'read', expiry: '90' },
  oneTime: { title: '', key: '', name: '' }
})

const canManage = computed(() => can('api-keys.manage'))
const denyTitle = computed(() => canManage.value ? '' : why('api-keys.manage'))
const activeCount = computed(() => st.keys.filter(k => keyStatus(k)[0] === '启用').length)

function isExpired(k) {
  const exp = Number(k && k.expires_at_ms)
  return isFinite(exp) && exp > 0 && exp <= Date.now()
}
function keyStatus(k) {
  if (isExpired(k)) return ['已过期', 'r']
  if (k && k.enabled === false) return ['停用', 'n']
  return ['启用', 'g']
}
function expText(k) {
  const exp = Number(k && k.expires_at_ms)
  if (!isFinite(exp) || exp <= 0) return '永不过期'
  return fmtMs(exp)
}
function permText(k) {
  const arr = Array.isArray(k && k.permissions) ? k.permissions : []
  return arr.length ? arr.join(', ') : '—'
}

async function copyVal(text, okMsg) {
  const val = String(text == null ? '' : text)
  if (!val) { toast('没有可复制的内容', 'i-x'); return }
  try {
    if (navigator.clipboard && navigator.clipboard.writeText) {
      await navigator.clipboard.writeText(val)
      toast(okMsg || '已复制到剪贴板')
      return
    }
  } catch (e) {}
  try {
    const ta = document.createElement('textarea')
    ta.value = val
    ta.style.position = 'fixed'
    ta.style.opacity = '0'
    document.body.appendChild(ta)
    ta.select()
    const ok = document.execCommand('copy')
    ta.remove()
    toast(ok ? (okMsg || '已复制到剪贴板') : '复制失败，请手动选择文本复制', ok ? undefined : 'i-x')
  } catch (e) {
    toast('复制失败：' + (e && e.message ? e.message : e), 'i-x')
  }
}

async function loadKeys() {
  if (st.loading) return
  st.loading = true
  st.err = ''
  try {
    const j = await fetchApiKeys()
    if (!j || j.ok === false) {
      st.err = errText(j, '读取访问 Key 失败')
      st.keys = []
      st.count = 0
    } else {
      st.keys = Array.isArray(j.keys) ? j.keys : []
      st.count = j.count != null ? Number(j.count) : st.keys.length
      st.storage = j.storage ? String(j.storage) : ''
    }
  } catch (e) {
    st.err = netErr(e)
  } finally {
    st.loading = false
    st.loaded = true
  }
}

function toggleNew() {
  if (!canManage.value) return
  st.showNew = !st.showNew
  st.createErr = ''
}

async function createKey() {
  if (st.creating || !canManage.value) return
  st.createErr = ''
  st.actionErr = ''
  const name = String(st.form.name || '').trim()
  if (!name) {
    st.createErr = '请输入 Key 名称'
    toast(st.createErr, 'i-x')
    return
  }
  const scope = SCOPES.find(x => x.value === st.form.scope) || SCOPES[0]
  const body = { name, permissions: scope.perms.slice() }
  if (st.form.expiry !== '0') {
    const days = parseInt(st.form.expiry, 10) || 90
    body.expires_at_ms = Date.now() + days * 86400000
  }
  st.creating = true
  try {
    const j = await createApiKey(body)
    if (!j || j.ok === false) {
      st.createErr = errText(j, '新建访问 Key 失败')
      toast(st.createErr, 'i-x')
      return
    }
    if (j.key) {
      st.oneTime = {
        title: (j.created === false ? '已轮换' : '已创建') + '「' + name + '」的访问 Key（只显示这一次）',
        key: String(j.key),
        name
      }
      toast('已创建访问 Key：' + name)
    } else {
      toast('已更新访问 Key「' + name + '」的元数据（未重新生成密钥）')
    }
    st.showNew = false
    st.form.name = ''
    await loadKeys()
  } catch (e) {
    st.createErr = netErr(e)
    toast(st.createErr, 'i-x')
  } finally {
    st.creating = false
  }
}

async function rotateKey(k) {
  if (st.busyOp || !canManage.value) return
  st.busyOp = 'rot:' + k.name
  st.actionErr = ''
  try {
    const j = await rotateApiKey(k.name)
    if (!j || j.ok === false) {
      st.actionErr = errText(j, '重新生成访问 Key 失败')
      toast(st.actionErr, 'i-x')
      return
    }
    if (j.key) {
      st.oneTime = {
        title: '已重新生成「' + k.name + '」的访问 Key（只显示这一次，旧 Key 立即失效）',
        key: String(j.key),
        name: k.name
      }
      toast('已重新生成访问 Key：' + k.name)
    } else {
      st.actionErr = '后端返回 ok 但未返回一次性明文 key'
      toast(st.actionErr, 'i-x')
    }
    await loadKeys()
  } catch (e) {
    st.actionErr = netErr(e)
    toast(st.actionErr, 'i-x')
  } finally {
    st.busyOp = ''
  }
}

async function revokeKey(k) {
  if (st.busyOp || !canManage.value) return
  st.busyOp = 'del:' + k.name
  st.actionErr = ''
  try {
    const j = await deleteApiKey(k.name)
    if (!j || j.ok === false) {
      st.actionErr = errText(j, '撤销访问 Key 失败')
      toast(st.actionErr, 'i-x')
      return
    }
    if (j.removed === false) {
      st.actionErr = '后端未删除：未找到访问 Key「' + k.name + '」'
      toast(st.actionErr, 'i-x')
    } else {
      if (st.oneTime.name === k.name) st.oneTime = { title: '', key: '', name: '' }
      toast('已撤销访问 Key：' + k.name, 'i-x')
    }
    await loadKeys()
  } catch (e) {
    st.actionErr = netErr(e)
    toast(st.actionErr, 'i-x')
  } finally {
    st.busyOp = ''
  }
}

function dismissOneTime() {
  st.oneTime = { title: '', key: '', name: '' }
}

onMounted(loadKeys)
</script>

<template>
  <div class="card" id="myKeysCard">
    <div class="card-h">
      <svg class="ic"><use href="#i-key"/></svg>
      <span class="my-ttl">我的访问 Key</span>
      <span class="muted">{{ st.keys.length }} 个 · {{ activeCount }} 个启用</span>
      <span class="spacer"></span>
      <button class="btn ghost" id="myKeysRefresh" type="button" :disabled="st.loading" title="重新读取 GET /api/api-keys" @click="loadKeys">
        <svg class="ic"><use href="#i-refresh"/></svg>刷新
      </button>
      <button class="btn run" id="myAddKey" type="button" :disabled="!canManage || st.loading" :title="denyTitle || '新建访问 Key（POST /api/api-keys）'" @click="toggleNew">
        <svg class="ic"><use href="#i-plus-tab"/></svg>新建访问 Key
      </button>
    </div>
    <div class="card-b" style="overflow-x:auto">
      <div v-if="st.oneTime.key" class="my-token" id="myOneTime">
        <div>
          <b>{{ st.oneTime.title }}</b>
          <span class="muted">请立即复制保存；后端仅返回一次明文，关闭后无法再次查看</span>
        </div>
        <div class="my-token-row">
          <code class="mono" id="myTokenVal">{{ st.oneTime.key }}</code>
          <button class="btn ghost" id="myTokenCopy" type="button" @click="copyVal(st.oneTime.key, '已复制一次性访问 Key 明文，请妥善保存')">
            <svg class="ic"><use href="#i-copy"/></svg>复制
          </button>
          <button class="btn ghost" id="myTokenOk" type="button" @click="dismissOneTime">
            <svg class="ic"><use href="#i-check"/></svg>我已保存
          </button>
        </div>
      </div>

      <div v-if="st.showNew" class="my-new" id="myNewForm">
        <label class="field">名称
          <input class="inp" id="myNewName" v-model="st.form.name" placeholder="例如 laptop-cli" autocomplete="off" @keyup.enter="createKey">
        </label>
        <label class="field">权限范围
          <select class="inp" id="myNewScope" v-model="st.form.scope">
            <option v-for="s in SCOPES" :key="s.value" :value="s.value">{{ s.label }}</option>
          </select>
        </label>
        <label class="field">有效期
          <select class="inp" id="myNewExp" v-model="st.form.expiry">
            <option v-for="e in EXPS" :key="e.value" :value="e.value">{{ e.label }}</option>
          </select>
        </label>
        <div class="bk-actions" style="margin-top:0;padding-top:0">
          <button class="btn run" id="myNewGo" type="button" :disabled="st.creating || !canManage" :title="denyTitle" @click="createKey">
            <span v-if="st.creating" class="spin"></span>
            <svg v-else class="ic"><use href="#i-check"/></svg>创建
          </button>
          <button class="btn ghost" id="myNewCancel" type="button" @click="st.showNew = false; st.createErr = ''">取消</button>
        </div>
      </div>

      <div v-if="st.createErr" class="bk-note warn" id="myCreateErr">
        <b>错误</b><span>{{ st.createErr }}</span>
      </div>
      <div v-if="st.err" class="bk-note warn" id="myKeysErr">
        <b>后端返回</b><span>{{ st.err }}</span>
      </div>
      <div v-if="st.actionErr" class="bk-note warn" id="myKeyActionErr">
        <b>后端返回</b><span>{{ st.actionErr }}</span>
      </div>

      <div v-if="st.loading && !st.loaded" class="muted" style="font-size:12px;padding:6px 0">读取 /api/api-keys 中…</div>

      <table class="mini my-keys" id="myKeysTable">
        <thead>
          <tr>
            <th>名称</th>
            <th>权限范围</th>
            <th>Key</th>
            <th>创建时间</th>
            <th>最近使用</th>
            <th>过期</th>
            <th>状态</th>
            <th style="text-align:right">操作</th>
          </tr>
        </thead>
        <tbody>
          <tr v-for="k in st.keys" :key="k.name">
            <td><b>{{ k.name }}</b></td>
            <td class="mono" style="font-size:11px">{{ permText(k) }}</td>
            <td class="mono dim" :title="'后端仅返回 key_prefix（前缀）与哈希，不返回完整明文/后缀'">{{ k.key_prefix ? (k.key_prefix + '…') : '—' }}</td>
            <td class="mono dim">{{ fmtMs(k.created_at_ms) }}</td>
            <td class="mono dim" title="后端 /api/api-keys 未返回最近使用时间">—</td>
            <td class="mono dim">{{ expText(k) }}</td>
            <td><span class="badge" :class="keyStatus(k)[1]">{{ keyStatus(k)[0] }}</span></td>
            <td style="text-align:right;white-space:nowrap">
              <button class="btn ghost" type="button" :disabled="!canManage || !!st.busyOp" :title="denyTitle || '复制 Key 前缀（后端不返回完整明文）'" @click="copyVal(k.key_prefix ? (k.key_prefix + '…') : '', '已复制 Key 前缀（后端不返回完整明文/后缀）')">复制</button>
              <button class="btn ghost" type="button" :disabled="!canManage || !!st.busyOp" :title="denyTitle || 'POST /api/api-keys/rotate 重新生成一次性明文'" @click="rotateKey(k)">{{ st.busyOp === 'rot:' + k.name ? '生成中…' : '重新生成' }}</button>
              <button class="btn ghost" type="button" :disabled="!canManage || !!st.busyOp" :title="denyTitle || 'POST /api/api-keys/delete 撤销并删除该 Key'" @click="revokeKey(k)">{{ st.busyOp === 'del:' + k.name ? '撤销中…' : '撤销' }}</button>
            </td>
          </tr>
          <tr v-if="!st.keys.length">
            <td colspan="8" class="muted" style="text-align:center;padding:14px">{{ st.loading ? '读取中…' : '暂无访问 Key' }}</td>
          </tr>
        </tbody>
      </table>

      <div class="muted my-note">
        真实接口：<code>GET /api/api-keys</code> · <code>POST /api/api-keys</code> ·
        <code>POST /api/api-keys/rotate</code> · <code>POST /api/api-keys/delete</code>。
        后端缺口：列表不区分所属用户（无 owner 字段，返回全部 Key）；仅返回 <code>key_prefix</code> 前缀与哈希，无完整明文/后缀与最近使用时间；权限范围是粗粒度权限数组；一次性明文只在创建/轮换响应中返回。
        <span v-if="st.storage"> 存储：<span class="mono">{{ st.storage }}</span>。</span>
      </div>
    </div>
  </div>
</template>
