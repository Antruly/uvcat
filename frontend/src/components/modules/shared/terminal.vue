<script>
/* 每个「工作台 + 连接」独立保留终端会话（切换标签/连接或重新挂载仍延续） */
const TERM_SESSIONS = new Map()
</script>

<script setup>
import { ref, shallowRef, reactive, computed, watch, nextTick, onMounted, onBeforeUnmount } from 'vue'
import { S, toast } from '../../../store'
import {
  QUICK_COMMANDS, execCommand, errText, rawErr, copyText, engineHint
} from './terminal/terminalApi'
import { permState, loadTerminalPerm } from './terminal/terminalPerm'
import {
  readProcMode, writeProcMode, pidFor, workspacePid, termStorageKey,
  loadTermSession, scheduleTermSave, flushTermSave, clearTermSaved,
  promptFor, isCdOnly, isClearCmd, isHelpCmd, isHistoryCmd,
  isReconnectCmd, isDisconnectCmd, TERMINAL_HELP_LINES
} from './terminal/terminalSession'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

let alive = true

const conn = computed(() => props.conn || null)
const connId = computed(() => (conn.value && conn.value.id) || '__sys__')
const wsId = computed(() => (S.ws && S.ws.active) || 'ws')
const userId = computed(() => permState.user || 'local')
const sessionKey = computed(() => userId.value + '|' + wsId.value + '|' + connId.value)
const connSummary = computed(() => (conn.value ? conn.value.name : '未选择连接') + ' · ' + engineHint(conn.value))

const inpEl = ref(null)
const bodyEl = ref(null)
const inputVal = ref('')

const currentSt = shallowRef(null)
const st = computed(() => currentSt.value)

let boundKey = ''

function makeState(saved) {
  return reactive({
    cwd: saved && saved.cwd ? saved.cwd : '',
    home: saved && saved.home ? saved.home : '',
    log: saved && Array.isArray(saved.log) ? saved.log.slice() : [],
    history: saved && Array.isArray(saved.history) ? saved.history.slice() : [],
    hi: -1,
    last: (saved && saved.last) || null,
    connected: saved ? saved.connected !== false : true,
    busy: false,
    gen: 0,
    logRev: 0,
    storageKey: ''
  })
}

function bindSession() {
  const k = sessionKey.value
  boundKey = k
  const sk = termStorageKey(userId.value, wsId.value, connId.value)
  let s = TERM_SESSIONS.get(k)
  if (!s) {
    s = makeState(loadTermSession(sk))
    s.storageKey = sk
    TERM_SESSIONS.set(k, s)
  } else if (!s.storageKey) {
    s.storageKey = sk
  }
  currentSt.value = s
  try { if (props.tab) props.tab._term = s } catch (e) {}
}

bindSession()

watch(sessionKey, function () {
  if (boundKey === sessionKey.value) return
  const prev = currentSt.value
  if (prev) flushTermSave(prev)
  inputVal.value = ''
  bindSession()
  nextTick(function () {
    if (st.value && st.value.connected && !st.value.busy) focusInput()
    scrollBottom()
  })
})

const promptText = computed(function () {
  const s = st.value
  return promptFor(permState.user || 'local', s ? s.cwd : '', s ? s.home : '')
})

const placeholder = computed(function () {
  const s = st.value
  if (!s) return '输入命令，回车执行；help 查看可用命令'
  if (s.busy) return '执行中…'
  if (!s.connected) return '会话已断开，点击「重新连接」或输入 \\c'
  return '输入命令，回车执行；help 查看可用命令'
})

/* ---------- 进程模式与绑定用户说明（与参考页一致） ---------- */
const procMode = ref(readProcMode())
const procPid = computed(function () {
  procMode.value
  const ws = S.ws && Array.isArray(S.ws.list)
    ? (S.ws.list.find(function (x) { return x.id === wsId.value }) || S.ws.list[0])
    : null
  if (procMode.value === 'shared') return workspacePid(ws)
  const tabId = (props.tab && props.tab.id) || 'tab'
  return pidFor('term:' + wsId.value + ':' + connId.value + ':' + tabId)
})
const srvBadgeText = computed(function () {
  const user = permState.user || 'local'
  return '用户 ' + user + ' · ' + (procMode.value === 'dedicated' ? '独立进程' : '当前工作台进程') + ' PID ' + procPid.value
})
const srvBadgeTitle = computed(function () {
  const user = permState.user || 'local'
  return '该终端命令窗口绑定登录用户 ' + user + '，在服务端' +
    (procMode.value === 'dedicated' ? '独立进程（每窗口）' : '当前工作台进程（不单独开进程）') +
    '运行；命令经 POST /api/terminal/exec 在本机 shell 真实执行。'
})
function onProcModeChange(e) {
  const v = writeProcMode(e && e.target ? e.target.value : 'dedicated')
  procMode.value = v
  toast('命令窗口进程模式：' + (v === 'dedicated' ? '独立进程（每窗口）' : '不选独立进程（当前工作台进程 PID ' + procPid.value + ' 内）'))
}

/* ---------- 输出与滚动 ---------- */
function scrollBottom() {
  nextTick(function () {
    const el = bodyEl.value
    if (el) el.scrollTop = el.scrollHeight
  })
}
function focusInput() {
  if (!alive) return
  try {
    const el = inpEl.value
    if (el && !el.disabled) el.focus({ preventScroll: true })
  } catch (e) {}
}
function pushTo(s, entry) {
  if (!s) return
  s.log.push(entry)
  if (s.log.length > 400) s.log.splice(0, s.log.length - 400)
  s.logRev++
  scheduleTermSave(s)
  if (currentSt.value === s) scrollBottom()
}
function outTo(s, text) {
  pushTo(s, { kind: 'out', text: String(text == null ? '' : text) })
}
function errTo(s, text) {
  pushTo(s, { kind: 'error', text: String(text == null ? '' : text) })
}
function buildMeta(j) {
  const doc = j || {}
  const meta = {
    kind: 'meta',
    ok: doc.ok === true,
    status: doc.__status || 0
  }
  if (typeof doc.exit_code === 'number') meta.exitCode = doc.exit_code
  if (typeof doc.duration_ms === 'number') meta.durationMs = doc.duration_ms
  if (doc.code) meta.code = String(doc.code)
  if (doc.stdout_truncated || doc.stderr_truncated) meta.truncated = true
  const hasExec = typeof doc.exit_code === 'number' || typeof doc.duration_ms === 'number'
  if (!hasExec && !meta.code) meta.code = doc.__network ? 'network_error' : 'request_failed'
  return meta
}
function pushMeta(s, j) {
  const meta = buildMeta(j)
  s.last = meta
  pushTo(s, meta)
  return meta
}

function retryPerm() {
  loadTerminalPerm().then(function (ok) {
    if (alive && ok) nextTick(focusInput)
  })
}

/* ---------- 快捷 chips / 清屏 / 重置 / 复制 ---------- */
function onChip(c) {
  const s = st.value
  if (!s || s.busy) return
  if (isClearCmd(c)) { clearScreen(); return }
  inputVal.value = c
  nextTick(function () {
    focusInput()
    try {
      const el = inpEl.value
      if (el && el.setSelectionRange) el.setSelectionRange(c.length, c.length)
    } catch (e) {}
  })
}

function clearScreen() {
  const s = st.value
  if (!s) return
  s.log = []
  s.last = null
  s.hi = -1
  s.logRev++
  scheduleTermSave(s)
  scrollBottom()
  focusInput()
}

function resetSession() {
  const s = st.value
  if (!s) return
  s.gen++
  s.log = []
  s.history = []
  s.hi = -1
  s.cwd = ''
  s.home = ''
  s.last = null
  s.connected = true
  s.busy = false
  s.logRev++
  inputVal.value = ''
  clearTermSaved(s)
  nextTick(focusInput)
  toast('终端会话已重置（当前目录、历史与输出已清空）')
}

async function copyOutput() {
  const s = st.value
  if (!s) return
  const lines = []
  s.log.forEach(function (e) {
    if (!e) return
    if (e.kind === 'cmd') {
      lines.push((e.prompt ? e.prompt + ' ' : '') + (e.text || ''))
    } else if (e.kind === 'meta') {
      const bits = [e.ok ? '成功' : '失败']
      if (e.exitCode !== undefined) bits.push('exit ' + e.exitCode)
      if (e.durationMs !== undefined) bits.push(e.durationMs + ' ms')
      if (e.code) bits.push(e.code)
      lines.push('[' + bits.join(' · ') + ']')
    } else if (typeof e.text === 'string') {
      lines.push(e.text)
    }
  })
  const text = lines.join('\n').trim()
  if (!text) { toast('暂无输出可复制', 'i-x'); return }
  const ok = await copyText(text)
  if (ok) toast('已复制到剪贴板')
  else toast('复制失败', 'i-x')
}

/* ---------- 命令执行（全部经真实 POST /api/terminal/exec） ---------- */
async function runCommand(raw) {
  const s = st.value
  if (!s) return
  const cmd = String(raw == null ? '' : raw).trim()
  if (!cmd || s.busy) return
  inputVal.value = ''
  s.hi = -1
  if (isClearCmd(cmd)) { clearScreen(); return }
  s.history.push(cmd)
  if (s.history.length > 200) s.history.shift()
  const p = promptFor(permState.user || 'local', s.cwd, s.home)
  pushTo(s, { kind: 'cmd', prompt: p, text: cmd })

  if (isHelpCmd(cmd)) {
    TERMINAL_HELP_LINES.forEach(function (line) { outTo(s, line) })
    scheduleTermSave(s)
    focusInput()
    return
  }
  if (isHistoryCmd(cmd)) {
    if (!s.history.length) outTo(s, '（历史为空）')
    else {
      s.history.forEach(function (h, i) {
        outTo(s, String(i + 1).padStart(4, ' ') + '  ' + h)
      })
    }
    scheduleTermSave(s)
    focusInput()
    return
  }
  if (isReconnectCmd(cmd)) {
    await reconnect(s)
    return
  }
  if (isDisconnectCmd(cmd)) {
    s.connected = false
    outTo(s, '已断开终端会话（输入 \\c 或点击「重新连接」重新连接）')
    scheduleTermSave(s)
    focusInput()
    return
  }
  if (!s.connected) {
    errTo(s, '终端会话已断开：输入 \\c 或点击「重新连接」')
    scheduleTermSave(s)
    focusInput()
    return
  }

  const gen = s.gen
  s.busy = true
  s.logRev++
  scheduleTermSave(s)
  if (currentSt.value === s) scrollBottom()

  const cdOnly = isCdOnly(cmd)
  const sendCmd = cdOnly ? cmd + ' && pwd' : cmd
  try {
    const j = await execCommand(sendCmd, s.cwd || undefined)
    if (gen !== s.gen) return
    const respCwd = (j && typeof j.cwd === 'string' && j.cwd) ? j.cwd : ''
    if (respCwd) {
      if (!s.home) s.home = respCwd
      if (!cdOnly) s.cwd = respCwd
    }
    if (cdOnly && j.ok === true && j.exit_code === 0) {
      const lines = String(j.stdout || '').trim().split('\n').filter(Boolean)
      const next = lines.length ? lines[lines.length - 1].trim() : ''
      const targetCwd = next || respCwd || s.cwd
      if (targetCwd) s.cwd = targetCwd
      const rest = cmd.trim().slice(2).trim()
      if (!rest || rest === '~' || rest === '$HOME' || rest === '"$HOME"' || rest === "'$HOME'") {
        if (targetCwd) s.home = targetCwd
      }
      if (typeof j.stderr === 'string' && j.stderr !== '') pushTo(s, { kind: 'stderr', text: j.stderr })
      if (j.ok === false && j.error) pushTo(s, { kind: 'error', text: String(j.error) })
      pushMeta(s, j)
    } else {
      if (j && typeof j.stdout === 'string' && j.stdout !== '') pushTo(s, { kind: 'stdout', text: j.stdout })
      if (j && typeof j.stderr === 'string' && j.stderr !== '') pushTo(s, { kind: 'stderr', text: j.stderr })
      if (j && j.ok === false && j.error) pushTo(s, { kind: 'error', text: String(j.error) })
      pushMeta(s, j)
    }
    if (j && (j.__network || j.__status === 401 || j.__status === 403)) s.connected = false
  } catch (e) {
    if (gen !== s.gen) return
    const msg = errText(e)
    errTo(s, msg)
    const meta = { kind: 'meta', ok: false, code: 'request_failed', status: 0 }
    s.last = meta
    pushTo(s, meta)
  } finally {
    if (gen === s.gen) {
      s.busy = false
      s.logRev++
      scheduleTermSave(s)
      if (currentSt.value === s) {
        focusInput()
        scrollBottom()
      }
    }
  }
}

async function reconnect(s) {
  if (!s) return false
  if (s.busy) { toast('上一条命令仍在执行，请稍候', 'i-x'); return false }
  const gen = s.gen
  s.busy = true
  s.logRev++
  scheduleTermSave(s)
  if (currentSt.value === s) scrollBottom()
  try {
    let j = await execCommand('pwd', s.cwd || undefined)
    if (gen !== s.gen) return false
    if (j && j.__status === 400 && j.code === 'invalid_cwd' && s.cwd) {
      if (j.error) errTo(s, String(j.error))
      s.cwd = ''
      j = await execCommand('pwd')
      if (gen !== s.gen) return false
    }
    if (j && j.ok === true && j.exit_code === 0) {
      s.connected = true
      const cwd = (typeof j.cwd === 'string' && j.cwd) ? j.cwd : String(j.stdout || '').trim()
      if (cwd) {
        s.cwd = cwd
        if (!s.home) s.home = cwd
      }
      if (typeof j.stderr === 'string' && j.stderr !== '') pushTo(s, { kind: 'stderr', text: j.stderr })
      pushMeta(s, j)
      outTo(s, '已重新连接 · cwd ' + (s.cwd || '-') + ' · POST /api/terminal/exec 真实响应 exit_code=0')
      toast('已重新连接终端会话')
      return true
    }
    s.connected = false
    if (j && typeof j.stdout === 'string' && j.stdout !== '') pushTo(s, { kind: 'stdout', text: j.stdout })
    if (j && typeof j.stderr === 'string' && j.stderr !== '') pushTo(s, { kind: 'stderr', text: j.stderr })
    if (j && j.ok === false && j.error) errTo(s, String(j.error))
    pushMeta(s, j || { ok: false, __network: true, error: '重新连接失败' })
    toast('重新连接失败：' + rawErr(j, '请求失败'), 'i-x')
    return false
  } catch (e) {
    if (gen !== s.gen) return false
    s.connected = false
    const msg = errText(e)
    errTo(s, msg)
    const meta = { kind: 'meta', ok: false, code: 'request_failed', status: 0 }
    s.last = meta
    pushTo(s, meta)
    toast('重新连接失败：' + msg, 'i-x')
    return false
  } finally {
    if (gen === s.gen) {
      s.busy = false
      s.logRev++
      scheduleTermSave(s)
      if (currentSt.value === s) {
        focusInput()
        scrollBottom()
      }
    }
  }
}

function onReconnectClick() {
  const s = st.value
  if (!s) return
  if (s.busy) { toast('上一条命令仍在执行，请稍候', 'i-x'); return }
  pushTo(s, { kind: 'cmd', prompt: promptText.value, text: 'reconnect' })
  reconnect(s)
}

/* ---------- 输入与历史 ---------- */
function onInput(e) {
  inputVal.value = e && e.target ? e.target.value : ''
}
function historyPrev() {
  const s = st.value
  if (!s || !s.history.length) return
  if (s.hi === -1) s.hi = s.history.length - 1
  else if (s.hi > 0) s.hi -= 1
  inputVal.value = s.history[s.hi] || ''
}
function historyNext() {
  const s = st.value
  if (!s || s.hi === -1) return
  if (s.hi < s.history.length - 1) {
    s.hi += 1
    inputVal.value = s.history[s.hi] || ''
  } else {
    s.hi = -1
    inputVal.value = ''
  }
}
function onKeydown(e) {
  if (e.key === 'Enter') {
    e.preventDefault()
    runCommand(inputVal.value)
  } else if (e.key === 'ArrowUp') {
    e.preventDefault()
    historyPrev()
  } else if (e.key === 'ArrowDown') {
    e.preventDefault()
    historyNext()
  } else if (e.ctrlKey && !e.metaKey && !e.altKey && (e.key === 'l' || e.key === 'L')) {
    e.preventDefault()
    clearScreen()
  }
}

loadTerminalPerm().then(function (ok) {
  if (alive && ok) nextTick(focusInput)
})

onMounted(function () {
  nextTick(function () {
    focusInput()
    scrollBottom()
  })
})

onBeforeUnmount(function () {
  alive = false
  const s = currentSt.value
  if (s) flushTermSave(s)
})
</script>

<template>
  <div class="pane active" role="tabpanel" :data-tab="tab && tab.id">
    <div class="pane-body">
      <div id="tmWrap">
        <div v-if="permState.loading" class="card tm-card">
          <div class="card-h">
            <svg class="ic" aria-hidden="true"><use href="#i-proc" /></svg>
            <span class="bk-ttl">终端命令窗口</span>
            <span class="badge y">加载中</span>
            <span class="badge g">/api/terminal/exec</span>
            <span class="badge" title="权限键 terminal.execute">terminal.execute</span>
            <span class="spacer"></span>
          </div>
          <div class="card-b">
            <div class="empty tm-state" style="padding:28px 12px">
              <span class="spin"></span>
              <b>正在检查权限…</b>
              <span>GET /api/auth/me · 校验 UVPerm.can('terminal.execute')</span>
            </div>
          </div>
        </div>

        <div v-else-if="permState.error" class="card tm-card">
          <div class="card-h">
            <svg class="ic" aria-hidden="true"><use href="#i-proc" /></svg>
            <span class="bk-ttl">终端命令窗口</span>
            <span class="badge r">请求失败</span>
            <span class="badge g">/api/terminal/exec</span>
            <span class="badge" title="权限键 terminal.execute">terminal.execute</span>
            <span class="spacer"></span>
          </div>
          <div class="card-b">
            <div class="empty tm-state" style="padding:28px 12px">
              <svg class="ic" aria-hidden="true"><use href="#i-lock" /></svg>
              <b>读取当前用户权限失败</b>
              <span class="mono tm-raw-error">{{ permState.error }}</span>
              <button type="button" class="btn" @click="retryPerm">
                <svg class="ic" aria-hidden="true"><use href="#i-refresh" /></svg>重试
              </button>
            </div>
          </div>
        </div>

        <div v-else-if="!permState.allowed" class="card tm-card">
          <div class="card-h">
            <svg class="ic" aria-hidden="true"><use href="#i-proc" /></svg>
            <span class="bk-ttl">终端命令窗口</span>
            <span class="spacer"></span>
            <span class="badge r">无权限</span>
          </div>
          <div class="card-b">
            <div class="empty tm-state" style="padding:28px 12px">
              <svg class="ic" aria-hidden="true"><use href="#i-lock" /></svg>
              <b>无权限：需要 终端命令窗口（terminal.execute）</b>
              <span>终端命令窗口默认仅 DBA 角色可用；请联系管理员在「用户角色 → 角色与权限」中为你的角色勾选「终端命令窗口」。</span>
            </div>
          </div>
        </div>

        <template v-else>
          <div class="card tm-card">
            <div class="card-h">
              <svg class="ic" aria-hidden="true"><use href="#i-proc" /></svg>
              <span class="bk-ttl">终端命令窗口</span>
              <span class="srv-badge tm-srv-badge" :title="srvBadgeTitle"><span class="srv-dot"></span>{{ srvBadgeText }}</span>
              <span class="badge y" title="服务端真实 shell · POST /api/terminal/exec；可直接运行真实 shell 命令">真实虚拟控制台</span>
              <span id="tmStatus" class="badge" :class="st && st.connected ? 'g' : 'r'"
                    :title="st && st.connected ? '终端会话已连接 · 命令经 POST /api/terminal/exec 执行' : '终端会话已断开 · 点击「重新连接」或输入 \\c 重新连接'">{{ st && st.connected ? '已连接' : '已断开' }}</span>
              <span id="tmConn" class="muted tm-conn-summary" :title="connSummary">{{ connSummary }}</span>
              <span class="spacer"></span>
              <span class="badge g" title="权限键 terminal.execute；仅管理员 / DBA 默认授权，可在用户角色中授予">terminal.execute · DBA 授权</span>
              <select class="srv-mode inp" :value="procMode" aria-label="命令窗口进程模式"
                      title="命令窗口进程模式：独立进程 = 每个窗口单独 worker；不选 = 直接运行在当前工作台进程内"
                      @change="onProcModeChange">
                <option value="dedicated">独立进程（每窗口）</option>
                <option value="shared">不选独立进程（当前工作台进程内）</option>
              </select>
              <button type="button" id="tmReconn" class="btn ghost tm-btn" :disabled="st.busy"
                      title="重新连接（经 POST /api/terminal/exec 真实校验）" @click="onReconnectClick">
                <svg class="ic" aria-hidden="true"><use href="#i-refresh" /></svg>重新连接
              </button>
              <button type="button" id="tmCopy" class="btn ghost tm-btn" title="复制输出" @click="copyOutput">
                <svg class="ic" aria-hidden="true"><use href="#i-copy" /></svg>复制输出
              </button>
              <button type="button" id="tmClear" class="btn ghost tm-btn" title="清屏（Ctrl+L）" @click="clearScreen">
                <svg class="ic" aria-hidden="true"><use href="#i-tr" /></svg>清屏
              </button>
              <button type="button" id="tmReset" class="btn ghost tm-btn" title="重置会话（清空当前目录、历史与输出）" @click="resetSession">
                <svg class="ic" aria-hidden="true"><use href="#i-refresh" /></svg>重置会话
              </button>
            </div>
            <div class="sc-connbar tm-bar">
              <span class="mono tm-cmdline">$ POST /api/terminal/exec · cwd {{ st.cwd || '（首次执行后显示）' }}</span>
              <span class="spacer"></span>
              <span v-if="st.last" class="sc-meta tm-lastmeta">
                <span class="sc-tag" :class="{ bad: !st.last.ok }">{{ st.last.ok ? '成功' : '失败' }}</span>
                <span v-if="st.last.exitCode !== undefined" class="sc-tag">exit {{ st.last.exitCode }}</span>
                <span v-if="st.last.durationMs !== undefined" class="sc-tag">{{ st.last.durationMs }} ms</span>
                <span v-if="st.last.code" class="sc-tag bad">{{ st.last.code }}</span>
              </span>
            </div>
            <div id="tmBody" ref="bodyEl" class="tm-body" @click="focusInput">
              <div v-if="!st.log.length" class="tm-empty">
                <svg class="ic" aria-hidden="true"><use href="#i-proc" /></svg>
                <b>终端已就绪</b>
                <span>输入命令后通过 <span class="mono">POST /api/terminal/exec</span> 在本机 shell 真实执行；stdout / stderr 与退出码原样显示，不提供任何模拟输出。</span>
              </div>
              <template v-for="(e, i) in st.log" :key="i">
                <div v-if="e.kind === 'cmd'" class="tm-line tm-cmdline-entry">
                  <span class="tm-ps1">{{ e.prompt }}</span> <span class="tm-cmd">{{ e.text }}</span>
                </div>
                <div v-else-if="e.kind === 'stdout'" class="tm-line tm-stdout">{{ e.text }}</div>
                <div v-else-if="e.kind === 'stderr'" class="tm-line tm-stderr">{{ e.text }}</div>
                <div v-else-if="e.kind === 'error'" class="tm-line tm-error">{{ e.text }}</div>
                <div v-else-if="e.kind === 'out'" class="tm-line tm-out">{{ e.text }}</div>
                <div v-else-if="e.kind === 'meta'" class="tm-line tm-meta">
                  <span class="badge" :class="e.ok ? 'g' : 'r'">{{ e.ok ? '成功' : '失败' }}</span>
                  <span v-if="e.exitCode !== undefined" class="sc-tag">exit {{ e.exitCode }}</span>
                  <span v-if="e.durationMs !== undefined" class="sc-tag">{{ e.durationMs }} ms</span>
                  <span v-if="e.code" class="sc-tag bad">{{ e.code }}</span>
                  <span v-if="e.status && e.exitCode === undefined" class="sc-tag bad">HTTP {{ e.status }}</span>
                  <span v-if="e.truncated" class="sc-tag bad">输出已截断</span>
                </div>
              </template>
              <div v-if="st.busy" class="tm-line tm-pending">
                <span class="spin"></span>执行中…
              </div>
            </div>
            <div class="tm-inputrow">
              <span id="tmPs1" class="tm-ps1">{{ promptText }}</span>
              <input id="tmInp" ref="inpEl" class="tm-inp" autocomplete="off" spellcheck="false"
                     :value="inputVal" :disabled="st.busy"
                     :placeholder="placeholder"
                     aria-label="终端命令输入" @input="onInput" @keydown="onKeydown">
              <button type="button" class="btn ghost tm-run" :disabled="st.busy || !inputVal.trim()" @click="runCommand(inputVal)">
                <svg class="ic" aria-hidden="true"><use href="#i-play" /></svg>执行
              </button>
            </div>
            <div class="tm-quick">
              <button v-for="c in QUICK_COMMANDS" :key="c" type="button" class="tm-chip" :data-cmd="c" :disabled="st.busy" @click="onChip(c)">{{ c }}</button>
            </div>
          </div>
          <div class="srv-note tm-srv-note">
            <svg class="ic" aria-hidden="true"><use href="#i-db" /></svg>
            <span>绑定登录用户 <b>{{ permState.user || 'local' }}</b> ·
              <template v-if="procMode === 'dedicated'">运行在服务端独立进程（PID {{ procPid }}）</template>
              <template v-else>未选独立进程，运行在当前工作台进程（PID {{ procPid }}）内</template>
              · 命令经 <span class="mono">POST /api/terminal/exec</span> 在服务端真实执行；当前目录、命令历史与输出按「用户 / 工作台 / 连接」独立保留。</span>
          </div>
          <div class="muted tm-note" style="font-size:11.5px;margin-top:8px">
            终端命令窗口属于系统功能（<span class="mono">terminal.execute</span> 权限）：命令通过 <span class="mono">POST /api/terminal/exec</span> 在本机 shell（Linux 为 <span class="mono">/bin/bash -lc</span>，Windows 为 PowerShell）真实执行，stdout / stderr / 退出码 / 耗时均为后端原始返回；失败命令原样展示退出码与 stderr 原文；执行记录写入审计日志（命令超长会截断，不记录任何连接口令）；超时后终止进程组。输入 <span class="mono">\q</span> 断开后可输入 <span class="mono">\c</span> 或点击「重新连接」恢复；<span class="mono">cd</span> 通过后端真实验证并保留在当前会话；前端不伪造任何输出。与数据库功能里的「SQL 命令窗口」（模拟 SQL REPL）不同。
          </div>
        </template>
      </div>
    </div>
  </div>
</template>

<style>
.tm-card .card-h{flex-wrap:wrap;gap:6px}
.tm-card .btn:disabled{opacity:.4;cursor:not-allowed}
.tm-state .spin{width:18px;height:18px}
.tm-raw-error{font:11.5px/1.6 var(--font-mono);color:var(--danger);word-break:break-word;max-width:100%;text-align:center}
.tm-conn-summary{max-width:min(420px,42vw);overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
.tm-srv-badge{max-width:100%;overflow:hidden;text-overflow:ellipsis}
.tm-btn{white-space:nowrap}
.tm-bar{flex-wrap:wrap;row-gap:4px}
.tm-bar .tm-cmdline{max-width:100%;overflow:hidden;text-overflow:ellipsis}
.tm-lastmeta{display:inline-flex;flex-wrap:wrap;gap:5px;align-items:center}
.tm-body{background:#0d1117;color:#d6e2ea;font:12.5px/1.65 var(--font-mono);padding:12px 14px;height:390px;overflow:auto;border-top:1px solid var(--border-soft);white-space:pre-wrap;word-break:break-word}
.tm-empty{height:100%;min-height:180px;display:flex;flex-direction:column;align-items:center;justify-content:center;gap:8px;color:#94a3b8;text-align:center;padding:12px}
.tm-empty .ic{width:36px;height:36px;color:#475569}
.tm-empty b{font-size:13px;color:#e2e8f0}
.tm-empty span{font-size:11.5px;line-height:1.6;max-width:520px}
.tm-line{margin:0}
.tm-out{color:#c9d1d9}
.tm-ps1{color:#7ee787;font-weight:600}
.tm-cmd{color:#e6edf3}
.tm-cmdline-entry{margin:2px 0}
.tm-stdout{margin:0;white-space:pre-wrap;word-break:break-word;overflow-wrap:anywhere;color:#e2e8f0}
.tm-stderr{margin:0;white-space:pre-wrap;word-break:break-word;overflow-wrap:anywhere;color:#fca5a5}
.tm-error{margin:0;white-space:pre-wrap;word-break:break-word;overflow-wrap:anywhere;color:#fca5a5;font-weight:500}
.tm-meta{display:flex;flex-wrap:wrap;gap:5px;align-items:center;margin:4px 0 10px}
.tm-pending{display:flex;align-items:center;gap:6px;color:#7dd3fc;font-size:12px;margin-top:4px}
.tm-pending .spin{width:12px;height:12px;border-color:#334155;border-top-color:#38bdf8}
.tm-inputrow{display:flex;align-items:center;gap:8px;background:#0d1117;border-top:1px solid #21262d;padding:8px 14px}
.tm-inputrow .tm-ps1{font:600 12.5px/1.5 var(--font-mono);white-space:nowrap;max-width:45vw;overflow:hidden;text-overflow:ellipsis}
.tm-inp{flex:1;min-width:0;background:transparent;border:0;outline:0;color:#e6edf3;font:12.5px var(--font-mono)}
.tm-inp::placeholder{color:#6e7681}
.tm-run{flex:none;padding:0 8px;height:24px;font-size:11.5px}
.tm-quick{display:flex;flex-wrap:wrap;gap:6px;padding:8px 14px 10px;background:#0d1117;border-top:1px solid #161b22;max-width:100%}
.tm-chip{font:11px var(--font-mono);color:#9fb3c8;background:#161b22;border:1px solid #30363d;border-radius:6px;padding:3px 8px;cursor:pointer}
.tm-chip:hover{color:#e6edf3;border-color:#58a6ff}
.tm-chip:disabled{opacity:.45;cursor:not-allowed}
.tm-srv-note{margin-top:8px}
.tm-note{line-height:1.7;word-break:break-word}
@media (max-width:820px){
  .tm-card .card-h{padding:8px 10px}
  .tm-card .btn{padding:0 7px;font-size:11px}
  .tm-body{height:min(390px,48vh)}
  .tm-run{display:none}
  .tm-conn-summary{max-width:100%;white-space:normal;word-break:break-word}
  .tm-inputrow .tm-ps1{max-width:38vw}
  .tm-bar .tm-cmdline{white-space:normal;word-break:break-all}
  .tm-meta{margin-bottom:8px}
  .tm-srv-badge{white-space:normal}
}
@media (max-width:420px){
  .tm-card .card-h{gap:4px}
  .tm-card .card-h .badge{font-size:10px;padding:1px 6px}
  .tm-quick{gap:4px;padding:6px 10px 8px}
  .tm-chip{font-size:10.5px;padding:2px 6px}
}
</style>
