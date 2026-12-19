<script setup>
import { reactive, ref, nextTick, onMounted, onBeforeUnmount } from 'vue'
import {
  QUICK_COMMANDS, execCommand, errText
} from './terminal/terminalApi'
import { permState, loadTerminalPerm } from './terminal/terminalPerm'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })
void props

let alive = true

const prompt = 'uvcat:~$'
const inpEl = ref(null)
const bodyEl = ref(null)

const term = reactive({
  input: '',
  busy: false,
  log: [],
  history: [],
  hi: -1,
  cwd: '',
  last: null
})

function scrollBottom() {
  nextTick(() => {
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

function pushEntry(entry) {
  term.log.push(entry)
  if (term.log.length > 400) term.log.splice(0, term.log.length - 400)
  scrollBottom()
}

async function runCommand(raw) {
  const cmd = String(raw == null ? '' : raw).trim()
  if (!cmd || term.busy) return
  term.input = ''
  term.hi = -1
  term.history.push(cmd)
  if (term.history.length > 200) term.history.shift()
  pushEntry({ kind: 'cmd', prompt, text: cmd })
  term.busy = true
  try {
    const j = await execCommand(cmd)
    if (!alive) return
    if (typeof j.stdout === 'string' && j.stdout !== '') {
      pushEntry({ kind: 'stdout', text: j.stdout })
    }
    if (typeof j.stderr === 'string' && j.stderr !== '') {
      pushEntry({ kind: 'stderr', text: j.stderr })
    }
    if (j.ok === false && j.error) {
      pushEntry({ kind: 'error', text: String(j.error) })
    }
    if (typeof j.cwd === 'string' && j.cwd) term.cwd = j.cwd
    const status = j.__status || 0
    const hasExecFields = typeof j.exit_code === 'number' || typeof j.duration_ms === 'number'
    const meta = {
      kind: 'meta',
      ok: j.ok === true,
      exitCode: typeof j.exit_code === 'number' ? j.exit_code : undefined,
      durationMs: typeof j.duration_ms === 'number' ? j.duration_ms : undefined,
      code: j.code ? String(j.code) : '',
      status
    }
    if (!hasExecFields && !meta.code) meta.code = j.__network ? 'network_error' : 'request_failed'
    term.last = meta
    pushEntry(meta)
  } catch (e) {
    if (!alive) return
    const msg = errText(e)
    pushEntry({ kind: 'error', text: msg })
    term.last = { kind: 'meta', ok: false, code: 'request_failed', error: msg }
    pushEntry(term.last)
  } finally {
    if (alive) {
      term.busy = false
      focusInput()
      scrollBottom()
    }
  }
}

function onInput(e) {
  term.input = e.target.value
}

function historyPrev() {
  if (!term.history.length) return
  if (term.hi === -1) term.hi = term.history.length - 1
  else if (term.hi > 0) term.hi -= 1
  term.input = term.history[term.hi] || ''
}

function historyNext() {
  if (term.hi === -1) return
  if (term.hi < term.history.length - 1) {
    term.hi += 1
    term.input = term.history[term.hi] || ''
  } else {
    term.hi = -1
    term.input = ''
  }
}

function onKeydown(e) {
  if (e.key === 'Enter') {
    e.preventDefault()
    runCommand(term.input)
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

function onChip(c) {
  if (term.busy) return
  runCommand(c)
}

function clearScreen() {
  term.log = []
  term.last = null
  term.hi = -1
  scrollBottom()
  focusInput()
}

function resetAll() {
  term.input = ''
  term.log = []
  term.history = []
  term.hi = -1
  term.cwd = ''
  term.last = null
  focusInput()
}

function retryPerm() {
  loadTerminalPerm().then(ok => {
    if (alive && ok) nextTick(focusInput)
  })
}

onMounted(() => {
  loadTerminalPerm().then(ok => {
    if (alive && ok) nextTick(focusInput)
  })
})

onBeforeUnmount(() => { alive = false })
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
              <svg class="ic" viewBox="0 0 24 24" aria-hidden="true"><rect x="5" y="11" width="14" height="9" rx="2"/><path d="M8 11V8a4 4 0 0 1 8 0v3"/></svg>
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
              <svg class="ic" viewBox="0 0 24 24" aria-hidden="true"><rect x="5" y="11" width="14" height="9" rx="2"/><path d="M8 11V8a4 4 0 0 1 8 0v3"/></svg>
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
              <span class="badge" :class="term.busy ? 'y' : 'g'">{{ term.busy ? '执行中…' : '就绪' }}</span>
              <span class="badge g" title="后端真实执行端点">/api/terminal/exec</span>
              <span class="badge" title="权限键 terminal.execute">terminal.execute</span>
              <span class="spacer"></span>
              <span v-if="permState.user" class="muted tm-user">{{ permState.user }}{{ permState.role ? '（' + permState.role + '）' : '' }}</span>
              <button type="button" class="btn ghost tm-btn" :disabled="term.busy" title="清屏（Ctrl+L）" @click="clearScreen">
                <svg class="ic" aria-hidden="true"><use href="#i-tr" /></svg>清屏
              </button>
              <button type="button" class="btn ghost tm-btn" :disabled="term.busy" title="清空输出与历史" @click="resetAll">
                <svg class="ic" aria-hidden="true"><use href="#i-refresh" /></svg>重置
              </button>
            </div>
            <div class="sc-connbar tm-bar">
              <span class="mono tm-cmdline">$ POST /api/terminal/exec · cwd {{ term.cwd || '（首次执行后显示）' }}</span>
              <span class="spacer"></span>
              <span v-if="term.last" class="sc-meta tm-lastmeta">
                <span class="sc-tag" :class="{ bad: !term.last.ok }">{{ term.last.ok ? '成功' : '失败' }}</span>
                <span v-if="term.last.exitCode !== undefined" class="sc-tag">exit {{ term.last.exitCode }}</span>
                <span v-if="term.last.durationMs !== undefined" class="sc-tag">{{ term.last.durationMs }} ms</span>
                <span v-if="term.last.code" class="sc-tag bad">{{ term.last.code }}</span>
              </span>
            </div>
            <div ref="bodyEl" class="sc-body tm-body" @click="focusInput">
              <div v-if="!term.log.length" class="tm-empty">
                <svg class="ic" aria-hidden="true"><use href="#i-proc" /></svg>
                <b>终端已就绪</b>
                <span>输入命令后通过 <span class="mono">POST /api/terminal/exec</span> 在本机 shell 真实执行；stdout / stderr 与退出码原样显示，不提供任何模拟输出。</span>
              </div>
              <template v-for="(e, i) in term.log" :key="i">
                <div v-if="e.kind === 'cmd'" class="sc-line tm-cmdline-entry">
                  <span class="sc-ps1">{{ e.prompt }}</span> <span class="sc-cmd">{{ e.text }}</span>
                </div>
                <div v-else-if="e.kind === 'stdout'" class="sc-line sc-out tm-stdout">{{ e.text }}</div>
                <div v-else-if="e.kind === 'stderr'" class="sc-line tm-stderr">{{ e.text }}</div>
                <div v-else-if="e.kind === 'error'" class="sc-line tm-error">{{ e.text }}</div>
                <div v-else-if="e.kind === 'meta'" class="sc-line tm-meta">
                  <span class="badge" :class="e.ok ? 'g' : 'r'">{{ e.ok ? '成功' : '失败' }}</span>
                  <span v-if="e.exitCode !== undefined" class="sc-tag">exit {{ e.exitCode }}</span>
                  <span v-if="e.durationMs !== undefined" class="sc-tag">{{ e.durationMs }} ms</span>
                  <span v-if="e.code" class="sc-tag bad">{{ e.code }}</span>
                  <span v-if="e.status && e.exitCode === undefined" class="sc-tag bad">HTTP {{ e.status }}</span>
                </div>
              </template>
              <div v-if="term.busy" class="sc-line tm-pending">
                <span class="spin"></span>执行中…
              </div>
            </div>
            <div class="sc-inputrow tm-inputrow">
              <span class="sc-ps1 tm-ps1">{{ prompt }}</span>
              <input id="tmInp" ref="inpEl" class="sc-inp" autocomplete="off" spellcheck="false"
                     :value="term.input" :disabled="term.busy"
                     :placeholder="term.busy ? '执行中…' : '输入命令，回车执行；↑↓ 浏览历史；Ctrl+L 清屏'"
                     aria-label="终端命令输入" @input="onInput" @keydown="onKeydown">
              <button type="button" class="btn ghost tm-run" :disabled="term.busy || !term.input.trim()" @click="runCommand(term.input)">
                <svg class="ic" aria-hidden="true"><use href="#i-play" /></svg>执行
              </button>
            </div>
            <div class="sc-quick tm-quick">
              <button v-for="c in QUICK_COMMANDS" :key="c" type="button" class="sc-chip" :disabled="term.busy" @click="onChip(c)">{{ c }}</button>
            </div>
          </div>
          <div class="muted tm-note" style="font-size:11.5px;margin-top:8px">
            终端命令窗口属于系统功能（<span class="mono">terminal.execute</span> 权限）：命令通过 <span class="mono">POST /api/terminal/exec</span> 在本机 <span class="mono">/bin/bash -lc</span> 真实执行，stdout / stderr / 退出码 / 耗时均为后端原始返回；执行记录写入审计日志（命令超长会截断，不记录任何连接口令）；超时后终止进程组。前端不缓存也不伪造任何输出。
          </div>
        </template>
      </div>
    </div>
  </div>
</template>

<style>
.tm-card .btn:disabled{opacity:.4;cursor:not-allowed}
.tm-state .spin{width:18px;height:18px}
.tm-raw-error{font:11.5px/1.6 var(--font-mono);color:var(--danger);word-break:break-word;max-width:100%;text-align:center}
.tm-user{max-width:160px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
.tm-btn{white-space:nowrap}
.tm-bar{flex-wrap:wrap;row-gap:4px}
.tm-bar .tm-cmdline{max-width:100%;overflow:hidden;text-overflow:ellipsis}
.tm-lastmeta{display:inline-flex;flex-wrap:wrap;gap:5px;align-items:center}
.tm-body{height:390px}
.tm-empty{height:100%;min-height:180px;display:flex;flex-direction:column;align-items:center;justify-content:center;gap:8px;color:#94a3b8;text-align:center;padding:12px}
.tm-empty .ic{width:36px;height:36px;color:#475569}
.tm-empty b{font-size:13px;color:#e2e8f0}
.tm-empty span{font-size:11.5px;line-height:1.6;max-width:520px}
.tm-cmdline-entry{margin:2px 0}
.tm-stdout{margin:0;white-space:pre-wrap;word-break:break-word;overflow-wrap:anywhere;color:#e2e8f0}
.tm-stderr{margin:0;white-space:pre-wrap;word-break:break-word;overflow-wrap:anywhere;color:#fca5a5}
.tm-error{margin:0;white-space:pre-wrap;word-break:break-word;overflow-wrap:anywhere;color:#fca5a5;font-weight:500}
.tm-meta{display:flex;flex-wrap:wrap;gap:5px;align-items:center;margin:4px 0 10px}
.tm-pending{display:flex;align-items:center;gap:6px;color:#7dd3fc;font-size:12px;margin-top:4px}
.tm-pending .spin{width:12px;height:12px;border-color:#334155;border-top-color:#38bdf8}
.tm-inputrow{flex-wrap:nowrap}
.tm-ps1{max-width:45vw;overflow:hidden;text-overflow:ellipsis}
.tm-run{flex:none;padding:0 8px;height:24px;font-size:11.5px}
.tm-quick{max-width:100%}
.sc-chip:disabled{opacity:.45;cursor:not-allowed}
.tm-note{line-height:1.7;word-break:break-word}
@media (max-width:820px){
  .tm-body{height:min(390px,48vh)}
  .tm-user{display:none}
  .tm-run{display:none}
  .tm-ps1{max-width:38vw}
  .tm-card .card-h{padding:8px 10px}
  .tm-bar .tm-cmdline{white-space:normal;word-break:break-all}
  .tm-meta{margin-bottom:8px}
}
@media (max-width:420px){
  .tm-card .card-h .badge{font-size:10px;padding:1px 6px}
}
</style>
