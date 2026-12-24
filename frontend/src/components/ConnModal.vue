<script setup>
import { reactive, ref, computed, onMounted, onBeforeUnmount, nextTick, watch } from 'vue'
import { DB_TYPES, dbType, S, toast, testConnection, saveConnection, loadConnections, deleteConnection, openConnTab, switchConnection, curWs, ensureCtx, connById } from '../store'
import { api, isExpiredPasswordError } from '../api'
import { t } from '../i18n'
import DbIcon from './DbIcon.vue'
import ChangePasswordModal from './ChangePasswordModal.vue'

const props = defineProps({ conn: { type: Object, default: null } })
const emit = defineEmits(['close'])
// 编辑已保存口令的连接时显示掩码；不重新输入即沿用后端保存的口令测试/保存
const PASS_MASK = '••••••••'

const form = reactive({
  type: props.conn ? props.conn.db : 'mysql',
  name: props.conn ? props.conn.name : '',
  db: props.conn ? (props.conn.dbname || '') : '',
  host: props.conn ? (props.conn.host || '') : '',
  port: props.conn ? (props.conn.port || '') : '',
  user: props.conn ? (props.conn.user || '') : '',
  pass: '',
  remember: props.conn ? !!props.conn.has_password : true,
  ssh: false,
  charset: 'utf8mb4',
  sslMode: '',
  sslCa: '',
  sslCert: '',
  sslKey: '',
  env: '开发',
  sshHost: '',
  sshPort: 22,
  sshUser: '',
  initItems: [{ enabled: true, sql: '' }]
})
const testState = reactive({ state: '', text: '' })
const pwdModal = reactive({ open: false })
const saving = ref(false)
const nameEl = ref(null)
const nameAuto = ref(!props.conn)
const USER_DEFAULTS = { mysql: 'root', mariadb: 'root', postgres: 'postgres', oracle: 'system', sqlserver: 'sa', redis: 'default', mongo: 'admin', sqlite: '' }

function sqliteBaseName(pathText) {
  const raw = String(pathText || '').trim()
  if (!raw) return 'local.db'
  let cut = -1
  const sep = String.fromCharCode(92)
  for (let i = raw.length - 1; i >= 0; i--) {
    if (raw[i] === '/' || raw[i] === sep) { cut = i; break }
  }
  let base = cut >= 0 ? raw.slice(cut + 1) : raw
  const dot = base.lastIndexOf('.')
  if (dot > 0) base = base.slice(0, dot)
  return base || 'local.db'
}
function autoNameBase() {
  const key = form.type || 'mysql'
  const t = typeInfo(key)
  if (key === 'sqlite') return sqliteBaseName(form.db)
  const host = String(form.host || '').trim() || '127.0.0.1'
  const port = parseInt(form.port, 10) || t.port || 0
  return port ? host + '_' + port : host
}
function uniqueAutoName(base) {
  const oldName = props.conn ? props.conn.name : ''
  const used = new Set((S.connections || []).map(c => c.name).filter(n => n && n !== oldName))
  if (!used.has(base)) return base
  for (let i = 2; i < 1000; i++) {
    const n = base + '_' + i
    if (!used.has(n)) return n
  }
  return base + '_' + Date.now()
}
function refreshAutoName() {
  if (props.conn || !nameAuto.value) return
  form.name = uniqueAutoName(autoNameBase())
}
function onNameInput() {
  nameAuto.value = false
}
function onNameBlur() {
  if (!props.conn && !form.name.trim()) {
    nameAuto.value = true
    refreshAutoName()
  }
}

function typeInfo(key) { return DB_TYPES.find(t => t.key === key) || DB_TYPES[0] }

function placeholders() {
  const key = form.type
  return {
    db: key === 'redis' ? 'db 编号，如 0' : key === 'mongo' ? 'admin' : key === 'sqlite' ? '文件路径，如 ~/data/local.db' : '数据库名，可留空',
    user: key === 'redis' ? 'default（可留空）' : '用户名'
  }
}

function syncType(key) {
  form.type = key
  const t = typeInfo(key)
  form.port = t.port || ''
  if (!['mysql', 'mariadb'].includes(key)) {
    form.sslMode = ''; form.sslCa = ''; form.sslCert = ''; form.sslKey = ''
  }
  if (key === 'sqlite') {
    form.host = ''; form.pass = ''; form.remember = false; form.user = ''
  } else {
    form.user = USER_DEFAULTS[key] || ''
    if (!form.host.trim()) form.host = '127.0.0.1'
  }
  if (key !== 'sqlite' && !USER_DEFAULTS[key]) form.user = ''
  refreshAutoName()
  testState.state = ''; testState.text = ''
}

watch(() => [form.type, form.host, form.port, form.db], () => {
  if (!props.conn && nameAuto.value) refreshAutoName()
})

function isSqlite() { return form.type === 'sqlite' }
function isSslCapable() { return form.type === 'mysql' || form.type === 'mariadb' }
function isSqlInitCapable() { return !['redis', 'mongo'].includes(form.type) }
function parseInitItems(text) {
  const lines = String(text || '').split(/\r?\n/).map(s => s.trim()).filter(Boolean)
  return lines.length ? lines.map(sql => ({ enabled: true, sql })) : [{ enabled: true, sql: '' }]
}
function addInitItem() { form.initItems.push({ enabled: true, sql: '' }) }
function removeInitItem(i) {
  form.initItems.splice(i, 1)
  if (!form.initItems.length) form.initItems.push({ enabled: true, sql: '' })
}
function initSqlValue() {
  return form.initItems
    .filter(it => it.enabled && String(it.sql || '').trim())
    .map(it => String(it.sql).trim())
    .join('\n')
}

onMounted(async () => {
  if (props.conn) {
    nameAuto.value = false
    form.type = props.conn.db
    form.name = props.conn.name
    form.db = props.conn.dbname || ''
    form.host = props.conn.host || ''
    form.port = props.conn.port || typeInfo(props.conn.db).port || ''
    form.user = props.conn.user || ''
    form.pass = props.conn.has_password ? PASS_MASK : ''
    form.remember = !!props.conn.has_password
    form.charset = props.conn.charset || 'utf8mb4'
    form.sslMode = props.conn.ssl_mode || ''
    form.sslCa = props.conn.ssl_ca || ''
    form.sslCert = props.conn.ssl_cert || ''
    form.sslKey = props.conn.ssl_key || ''
    form.initItems = parseInitItems(props.conn.init_sql || '')
  } else {
    const t = props.conn ? props.conn.db : (form.type || 'mysql')
    syncType(t)
  }
  await nextTick()
  if (nameEl.value) nameEl.value.focus()
  document.addEventListener('keydown', onKey)
})
onBeforeUnmount(() => document.removeEventListener('keydown', onKey))
function onKey(e) {
  if (e.key !== 'Escape') return
  if (pwdModal.open) return
  close()
}
function close() { emit('close') }

function payload() {
  const port = isSqlite() ? 0 : (parseInt(form.port, 10) || typeInfo(form.type).port || 0)
  const remember = !!form.remember && !isSqlite()
  const hasSavedPass = !!props.conn && !!props.conn.has_password
  const untouched = hasSavedPass && (form.pass === PASS_MASK || form.pass === '')
  const actualPass = isSqlite() || untouched ? '' : form.pass
  return {
    name: form.name.trim(),
    kind: form.type,
    group: props.conn ? (props.conn.group || '') : '',
    color: props.conn ? (props.conn.color || '') : '',
    host: isSqlite() ? '' : (form.host.trim() || '127.0.0.1'),
    port,
    user: isSqlite() ? '' : form.user.trim(),
    database: form.db.trim(),
    password: actualPass,
    // 未改密码时不覆盖已保存口令（update 在 save_password=false 时保留旧口令）
    save_password: isSqlite() ? false : (untouched ? false : (remember && !!actualPass)),
    saved_connection: (hasSavedPass && untouched) ? props.conn.name : '',
    charset: (isSslCapable() && form.charset && form.charset !== '跟随服务器') ? form.charset : '',
    ssl_mode: isSslCapable() ? String(form.sslMode || '').trim() : '',
    ssl_ca: isSslCapable() ? String(form.sslCa || '').trim() : '',
    ssl_cert: isSslCapable() ? String(form.sslCert || '').trim() : '',
    ssl_key: isSslCapable() ? String(form.sslKey || '').trim() : '',
    init_sql: isSqlInitCapable() ? initSqlValue() : ''
  }
}

function onPassFocus(e) {
  if (props.conn && props.conn.has_password && form.pass === PASS_MASK && e.target && e.target.select) {
    e.target.select()
  }
}

const pwdTarget = computed(() => {
  const port = isSqlite() ? 0 : (parseInt(form.port, 10) || typeInfo(form.type).port || 3306)
  const hasSavedPass = !!props.conn && !!props.conn.has_password
  const untouched = hasSavedPass && (form.pass === PASS_MASK || form.pass === '')
  return {
    kind: form.type,
    host: isSqlite() ? '' : (String(form.host || '').trim() || '127.0.0.1'),
    port,
    user: isSqlite() ? '' : String(form.user || '').trim(),
    oldPassword: isSqlite() || untouched ? '' : form.pass,
    database: String(form.db || '').trim(),
    connectionName: props.conn ? props.conn.name : '',
    savePassword: !isSqlite() && !!form.remember
  }
})
const showPwdFix = computed(() => testState.state === 'err' && isExpiredPasswordError(testState.text))

function openPwdModal() {
  pwdModal.open = true
}
function closePwdModal() {
  pwdModal.open = false
}
function onPwdDone(newPass) {
  pwdModal.open = false
  form.pass = newPass
  const saved = props.conn ? (connById(props.conn.name) || props.conn) : null
  if (saved) {
    saved._password = newPass
    saved.has_password = true
    saved._cid = ''
    saved._error = ''
  }
  if (props.conn && props.conn !== saved) {
    props.conn._password = newPass
    props.conn.has_password = true
    props.conn._cid = ''
    props.conn._error = ''
  }
  try { if (props.conn && props.conn.name) localStorage.setItem('uvcat.pass.' + props.conn.name, 'saved') } catch (e) {}
  testState.state = ''
  testState.text = ''
  nextTick(() => { testConn() })
}

async function testConn() {
  if (!form.name.trim()) { testState.state = 'err'; testState.text = '✗ 连接名不能为空'; return }
  if (!isSqlite() && !form.host.trim()) { testState.state = 'err'; testState.text = '✗ 请填写主机地址'; return }
  testState.state = ''; testState.text = '测试连接中…'
  try {
    const p = payload()
    const spec = {
      kind: p.kind, host: p.host, port: p.port, user: p.user, password: p.password,
      database: p.database, charset: p.charset || undefined,
      ssl_mode: p.ssl_mode || undefined, ssl_ca: p.ssl_ca || undefined,
      ssl_cert: p.ssl_cert || undefined, ssl_key: p.ssl_key || undefined,
      init_sql: p.init_sql || undefined
    }
    if (p.saved_connection) spec.saved_connection = p.saved_connection
    const j = await testConnection(spec)
    const t = typeInfo(form.type)
    if (j && j.ok) {
      const addr = isSqlite() ? (form.db.trim() || '~/data/local.db') : (p.host + ':' + (p.port || t.port))
      testState.state = 'ok'
      testState.text = '✓ 连接成功 · ' + t.label + ' (' + addr + ')'
    } else {
      let msg = (j && (j.error || j.message)) || '连接失败'
      if (isExpiredPasswordError(msg)) pwdModal.open = true
      if (isSslCapable() && /certificate|证书|tls|ssl verification/i.test(msg)) {
        msg += '（可在「SSL 模式」选择「强制 SSL，不校验证书（require）」或「禁用 SSL（disable）」后重试）'
      }
      testState.state = 'err'
      testState.text = '✗ ' + msg
    }
  } catch (e) {
    const msg = e.message || String(e)
    if (isExpiredPasswordError(msg)) pwdModal.open = true
    testState.state = 'err'
    testState.text = '✗ ' + msg
  }
}

async function save() {
  if (saving.value) return
  const t = typeInfo(form.type)
  const name = form.name.trim()
  if (!name) { testState.state = 'err'; testState.text = '✗ 连接名不能为空'; return }
  const p = payload()
  const wasEdit = !!props.conn
  const oldName = props.conn ? props.conn.name : ''
  const oldCid = (props.conn && props.conn._cid) || ''
  const oldConn = props.conn || null
  const connParamsChanged = !!wasEdit && !!oldConn && (
    String(oldConn.host || '') !== String(p.host || '') ||
    String(oldConn.port || '') !== String(p.port || '') ||
    String(oldConn.user || '') !== String(p.user || '') ||
    String(oldConn.dbname || '') !== String(p.database || '') ||
    String(oldConn.ssl_mode || '') !== String(p.ssl_mode || '') ||
    String(oldConn.ssl_ca || '') !== String(p.ssl_ca || '') ||
    String(oldConn.ssl_cert || '') !== String(p.ssl_cert || '') ||
    String(oldConn.ssl_key || '') !== String(p.ssl_key || '') ||
    String(oldConn.charset || '') !== String(p.charset || '') ||
    String(oldConn.init_sql || '') !== String(p.init_sql || '')
  )
  saving.value = true
  try {
    let j
    if (wasEdit && oldName !== name) {
      j = await saveConnection(p, null)
      if (j && j.ok) {
        const d = await deleteConnection(oldName)
        if (d && d.ok === false) console.warn('删除旧连接失败', d.error)
      }
    } else {
      const path = wasEdit ? '/api/connections/update' : '/api/connections'
      const body = p
      j = await saveConnection(body, wasEdit ? oldName : null)
    }
    if (!j || j.ok === false) {
      testState.state = 'err'
      testState.text = '✗ ' + ((j && j.error) || '保存失败')
      saving.value = false
      return
    }
    // password is used immediately for this session; backend stores it when save_password
    const saved = connById(name)
    if (saved) {
      if (connParamsChanged) {
        // 连接参数（含 SSL 模式/证书）变更后旧后端会话仍使用旧参数：
        // 主动断开并清掉缓存 session id，下一次使用按新配置重新建连。
        if (oldCid) {
          try { await api('/api/disconnect', { method: 'POST', body: { connection_id: oldCid } }) } catch (e) {}
        }
        saved._cid = ''
        saved._opening = null
      }
      if (p.password) saved._password = p.password
      saved.init_sql = p.init_sql || ''
      if (p.save_password) { try { localStorage.setItem('uvcat.pass.' + name, 'saved') } catch (e) {} } else if (!p.saved_connection) { try { localStorage.removeItem('uvcat.pass.' + name) } catch (e) {} }
      saved.has_password = !!j.has_password
    }
    try { localStorage.removeItem('uvcat.pass.' + oldName) } catch (e) {}
    const shouldSwitch = !wasEdit || S.curConnId === oldName || S.curConnId === name
    emit('close')
    if (saved) {
      if (shouldSwitch) {
        const w = curWs()
        if (w && (w.connTabs || []).some(c => c.connId === saved.id)) switchConnection(saved)
        else openConnTab(saved)
      }
    }
    toast((wasEdit ? '连接已更新：' : '连接已创建：') + name + '（' + t.label + '）' + (p.save_password ? ' · 密码已记住' : ''))
  } catch (e) {
    testState.state = 'err'
    testState.text = '✗ ' + (e.message || String(e))
  } finally { saving.value = false }
}
</script>

<template>
  <div class="modal-backdrop" id="connModal">
    <div class="modal" role="dialog" aria-modal="true" aria-labelledby="cmTitle">
      <div class="modal-h">
        <span id="cmTitle">{{ conn ? '编辑连接' : '新建连接' }}</span>
        <span class="spacer"></span>
        <button class="icon-btn" id="cmClose" title="关闭（Esc）" @click="close"><svg class="ic"><use href="#i-x"/></svg></button>
      </div>
      <div class="modal-b">
        <div class="cm-types" id="cmTypes" role="radiogroup" aria-label="数据库类型">
          <button v-for="t in DB_TYPES" :key="t.key" type="button" class="cm-type" :class="{ on: form.type === t.key }" :data-type="t.key" @click="syncType(t.key)">
            <DbIcon :kind="t.key" cls="lg" /><span>{{ t.label }}</span>
          </button>
        </div>
        <div class="cm-grid">
          <label class="field">连接名<input id="cmName" ref="nameEl" v-model="form.name" placeholder="默认 主机_端口，如 127.0.0.1_3306" autocomplete="off" @input="onNameInput" @blur="onNameBlur"></label>
          <label class="field">{{ isSqlite() ? '数据库文件' : '数据库 / 库名' }}<input id="cmDb" v-model="form.db" :placeholder="placeholders().db" autocomplete="off"></label>
          <label class="field">主机<input id="cmHost" v-model="form.host" placeholder="127.0.0.1" autocomplete="off" :disabled="isSqlite()"></label>
          <label class="field">端口<input id="cmPort" v-model="form.port" type="number" :placeholder="typeInfo(form.type).port || '（无需端口）'" autocomplete="off" :disabled="isSqlite()"></label>
          <label class="field">用户名<input id="cmUser" v-model="form.user" :placeholder="isSqlite() ? '' : (form.type === 'redis' ? 'default（可留空）' : 'root')" autocomplete="off" :disabled="isSqlite()"></label>
          <label class="field">密码<input id="cmPass" v-model="form.pass" type="password" :placeholder="conn && conn.has_password ? '已保存 · 留空保持不变' : '••••••'" autocomplete="off" :disabled="isSqlite()" @focus="onPassFocus"></label>
          <label v-if="isSslCapable()" class="field">SSL 模式
            <select id="cmSslMode" v-model="form.sslMode">
              <option value="">自动（优先直连，服务器要求时启用 SSL）</option>
              <option value="disable">禁用 SSL（disable）</option>
              <option value="prefer">优先 SSL，不校验证书（prefer）</option>
              <option value="require">强制 SSL，不校验证书（require）</option>
              <option value="verify-ca">强制 SSL 并校验 CA 证书（verify-ca）</option>
              <option value="verify-identity">强制 SSL 并校验证书与主机名（verify-identity）</option>
            </select>
          </label>
          <label class="cm-check" :style="{ opacity: isSqlite() ? '.5' : '1' }">
            <input type="checkbox" id="cmRemember" v-model="form.remember" :disabled="isSqlite()"> 记住密码<span class="dim">（保存到本机配置，下次免输）</span>
          </label>
        </div>
        <div v-if="isSslCapable()" class="muted" id="cmSslHint" style="font-size:11.5px;margin-top:6px;line-height:1.6">
          SSL：默认「自动」会先尝试直连，只有服务器明确要求 SSL 时才自动启用强制 SSL（不校验证书）；也可手动选择 <b>强制 SSL，不校验证书（require）</b> 忽略证书校验，或 <b>禁用 SSL（disable）</b>。
        </div>
        <div v-if="isSqlite()" class="muted" style="font-size:11.5px;margin-top:6px">SQLite：填写 .db 文件路径（如 <span class="mono">~/data/local.db</span>）；父目录不存在会自动创建，填写目录路径会自动在目录内使用 <span class="mono">local.db</span>。</div>
        <details class="cm-adv">
          <summary>高级选项（SSH 隧道 / SSL 证书 / 字符集 / 会话初始化）</summary>
          <div class="cm-grid" style="margin-top:10px">
            <label class="field" style="flex-direction:row;align-items:center;gap:8px;color:var(--fg)"><input type="checkbox" id="cmSsh" v-model="form.ssh" style="height:auto;width:14px;accent-color:var(--accent)"> 通过 SSH 隧道连接</label>
            <label class="field">字符集
              <select id="cmCharset" v-model="form.charset">
                <option>utf8mb4</option><option>utf8</option><option>gbk</option><option>跟随服务器</option>
              </select>
            </label>
            <label class="field">环境
              <select id="cmEnv" v-model="form.env">
                <option>开发</option><option>测试</option><option>预发</option><option>生产（只读建议）</option>
              </select>
            </label>
            <label class="field">SSH 主机<input id="cmSshHost" v-model="form.sshHost" placeholder="10.0.0.5" :disabled="!form.ssh" autocomplete="off"></label>
            <label class="field">SSH 端口<input id="cmSshPort" v-model="form.sshPort" type="number" value="22" :disabled="!form.ssh" autocomplete="off"></label>
            <label class="field">SSH 用户<input id="cmSshUser" v-model="form.sshUser" placeholder="tunnel" :disabled="!form.ssh" autocomplete="off"></label>
            <template v-if="isSslCapable()">
              <label class="field">SSL CA 证书<input id="cmSslCa" v-model="form.sslCa" placeholder="/path/on/server/ca.pem（服务器路径，可选）" autocomplete="off"></label>
              <label class="field">SSL 客户端证书<input id="cmSslCert" v-model="form.sslCert" placeholder="/path/on/server/client-cert.pem（可选）" autocomplete="off"></label>
              <label class="field">SSL 客户端私钥<input id="cmSslKey" v-model="form.sslKey" placeholder="/path/on/server/client-key.pem（可选）" autocomplete="off"></label>
            </template>
            <div v-if="isSqlInitCapable()" class="cm-init-wrap">
              <div class="cm-init-head">
                <span>会话初始化 SQL（每次新建会话 / 重连后执行，可多选）</span>
                <button type="button" class="btn ghost cm-init-add" id="cmInitAdd" @click="addInitItem">+ 添加</button>
              </div>
              <div v-for="(it, idx) in form.initItems" :key="idx" class="cm-init-row">
                <input type="checkbox" class="cm-init-check" :id="'cmInitOn' + idx" v-model="it.enabled" title="勾选启用；可同时勾选多条">
                <input class="cm-init-input" :id="'cmInitSql' + idx" v-model="it.sql" placeholder="例如：SET sql_mode='STRICT_TRANS_TABLES,NO_ZERO_DATE'" autocomplete="off" spellcheck="false">
                <button type="button" class="icon-btn cm-init-del" :id="'cmInitDel' + idx" title="删除这一条" @click="removeInitItem(idx)">×</button>
              </div>
              <div class="muted cm-init-hint">可添加多条，用左侧复选框多选启用；按从上到下顺序执行。任一语句失败会阻止连接并提示原因；例如 <span class="mono">SET sql_mode='STRICT_TRANS_TABLES,NO_ZERO_DATE'</span>。</div>
            </div>
          </div>
        </details>
        <div class="cm-test" id="cmTest" :class="testState.state">
          <span>{{ testState.text }}</span>
          <button v-if="showPwdFix" type="button" class="btn ghost" id="cmFixPwdBtn" style="margin-left:8px;height:22px;padding:0 7px" @click="openPwdModal"><svg class="ic"><use href="#i-key"/></svg>{{ t('修改密码', 'Change password') }}</button>
        </div>
      </div>
      <div class="modal-f">
        <button class="btn ghost" id="cmTestBtn" @click="testConn"><svg class="ic"><use href="#i-flask"/></svg>测试连接</button>
        <span class="spacer"></span>
        <button class="btn ghost" id="cmCancel" @click="close">取消</button>
        <button class="btn run" id="cmSave" :disabled="saving" @click="save"><svg class="ic"><use href="#i-check"/></svg>保存</button>
      </div>
    </div>
    <ChangePasswordModal
      v-if="pwdModal.open"
      :kind="pwdTarget.kind"
      :host="pwdTarget.host"
      :port="pwdTarget.port"
      :user="pwdTarget.user"
      :old-password="pwdTarget.oldPassword"
      :database="pwdTarget.database"
      :connection-name="pwdTarget.connectionName"
      :save-password="pwdTarget.savePassword"
      @close="closePwdModal"
      @done="onPwdDone"
    />
  </div>
</template>
