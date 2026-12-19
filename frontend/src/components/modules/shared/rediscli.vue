<script>
/* 每个 Redis 连接保留独立命令窗口会话（切换标签后仍延续；重置会话时原地重置状态） */
const REDIS_SESSIONS = new Map()
const REDIS_RUNTIMES = new Map()
</script>

<script setup>
import { ref, shallowRef, reactive, computed, watch, nextTick, onMounted } from 'vue'
import { S, toast, askConfirm } from '../../../store'
import { fmtElapsed } from '../../../format'
import {
  REDIS_QUICK, fmtErr, formatErrorText,
  openRedisSession, disconnectRedisSession, queryRedis, cancelRedisQuery,
  formatRedisResponse, describeRedisDanger, keysFromRedisResponse,
  completeRedisInput, copyToClipboard
} from './rediscli/rediscliApi'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

const conn = computed(() => props.conn || null)
const host = computed(() => (conn.value && conn.value.host) || '127.0.0.1')
const port = computed(() => (conn.value && conn.value.port) || 6379)
const connName = computed(() => (conn.value && (conn.value.name || conn.value.id)) || 'uvcat-redis')
const isRedis = computed(() => {
  const c = conn.value
  if (!c || !c.id) return false
  const k = String(c.db || c.kind || '').toLowerCase()
  return k === 'redis'
})
const initDb = computed(() => {
  try {
    const c = conn.value
    if (c && S && S.treeCurDb && S.treeCurDb.connId === c.id && S.treeCurDb.name) {
      const nm = String(S.treeCurDb.name)
      const m = /^db(\d+)$/i.exec(nm)
      if (m) return parseInt(m[1], 10) || 0
      if (/^\d+$/.test(nm)) return parseInt(nm, 10) || 0
    }
    return parseInt((conn.value && conn.value.dbname) || '0', 10) || 0
  } catch (e) { return 0 }
})
const sessionKey = computed(() => (conn.value && conn.value.id) ? conn.value.id : '__noredis__')

function makeState(db) {
  return {
    dbn: db,
    hist: [],
    hi: -1,
    log: [],
    connected: true,
    cid: null,
    busy: false,
    logRev: 0,
    lastMeta: null,
    knownKeys: []
  }
}

function runtimeOf(k) {
  let r = REDIS_RUNTIMES.get(k)
  if (!r) {
    r = { opening: null, openGen: 0, queryGen: 0, canceling: false }
    REDIS_RUNTIMES.set(k, r)
  }
  return r
}

let REDIS_HOST = host.value
let REDIS_PORT = port.value
let CONN_NAME = connName.value
let INIT_DB = initDb.value
const currentSt = shallowRef(null)
const st = computed(() => currentSt.value)
let rt = runtimeOf('__noredis__')
let boundKey = ''

function initLogs(s) {
  logLine({ t: '$ redis-cli -h ' + REDIS_HOST + ' -p ' + REDIS_PORT + ' -n ' + s.dbn })
  logLine({ t: 'Redis 命令窗口已绑定当前连接 · ' + CONN_NAME + ' · ' + REDIS_HOST + ':' + REDIS_PORT + ' · 命令通过 POST /api/query 真实执行' })
  logLine({ t: '' })
}

function bindSession() {
  const k = sessionKey.value
  boundKey = k
  rt = runtimeOf(k)
  REDIS_HOST = host.value
  REDIS_PORT = port.value
  CONN_NAME = connName.value
  INIT_DB = initDb.value
  if (!isRedis.value) {
    currentSt.value = reactive(makeState(0))
    return
  }
  let s = REDIS_SESSIONS.get(k)
  if (!s) {
    s = reactive(makeState(INIT_DB))
    REDIS_SESSIONS.set(k, s)
    currentSt.value = s
    initLogs(s)
  } else {
    currentSt.value = s
  }
  try { if (props.tab) props.tab._rediscli = s } catch (e) {}
}

bindSession()
watch(() => [sessionKey.value, isRedis.value], function () {
  if (boundKey === sessionKey.value) return
  resetCompletion()
  inputVal.value = ''
  bindSession()
  nextTick(function () {
    if (isRedis.value && st.value.connected && !st.value.cid) ensureCid().catch(function () {})
    focusInput()
    scrollBottom()
  })
})



const prompt = computed(() => REDIS_HOST + ':' + REDIS_PORT + '[' + (st.value.dbn || 0) + ']>')
const clientLine = computed(() => 'redis-cli -h ' + REDIS_HOST + ' -p ' + REDIS_PORT + ' -n ' + (st.value.dbn || 0))
const connSummary = computed(() => CONN_NAME + ' · ' + REDIS_HOST + ':' + REDIS_PORT + ' · db' + (st.value.dbn || 0))
const placeholder = computed(() => st.value.busy ? '执行中…' :
  (st.value.connected ? '输入 Redis 命令，回车执行；help 查看命令' : '连接已断开，点击「重新连接」或输入 reconnect'))

const inputVal = ref('')
const inpEl = ref(null)
const bodyEl = ref(null)
const completionHint = ref('')
const completion = reactive({
  active: false, before: '', after: '', token: '', candidates: [], kind: '', idx: 0
})

function logLine(l) {
  st.value.log.push(l)
  if (st.value.log.length > 600) st.value.log.splice(0, st.value.log.length - 600)
  st.value.logRev++
}
function out(s) {
  logLine({ t: String(s == null ? '' : s) })
}
function outLines(lines) {
  ;(lines || []).forEach(function (x) { out(x) })
}

function resetCompletion() {
  completion.active = false
  completion.before = ''
  completion.after = ''
  completion.token = ''
  completion.candidates = []
  completion.kind = ''
  completion.idx = 0
  completionHint.value = ''
}

function focusInput() {
  try { if (inpEl.value) inpEl.value.focus() } catch (e) {}
}

function scrollBottom() {
  nextTick(function () {
    const el = bodyEl.value
    if (el) el.scrollTop = el.scrollHeight
  })
}

watch(() => st.value.logRev, scrollBottom)

function passwordOf(c) {
  if (!c) return ''
  try {
    return c._password || localStorage.getItem('uvcat.pass.' + c.name) || ''
  } catch (e) {
    return c._password || ''
  }
}

function closeSession() {
  if (st.value.cid) {
    disconnectRedisSession(st.value.cid).catch(function () {})
    st.value.cid = null
  }
  rt.opening = null
}

function ensureCid() {
  if (st.value.cid) return Promise.resolve(st.value.cid)
  if (rt.opening) return rt.opening
  const gen = rt.openGen
  const c = conn.value || {}
  const p = (async function () {
    try {
      const j = await openRedisSession(c.name || c.id, passwordOf(c))
      if (!j || !j.ok || !j.connection_id) throw new Error((j && j.error) || '打开 Redis 连接失败')
      const cid = j.connection_id
      if (gen !== rt.openGen) {
        disconnectRedisSession(cid).catch(function () {})
        throw new Error('会话已重置')
      }
      st.value.cid = cid
      st.value.connected = true
      let pj
      try { pj = await queryRedis(cid, 'PING') }
      catch (e) { pj = { ok: false, error: fmtErr(e) } }
      if (gen !== rt.openGen) {
        disconnectRedisSession(cid).catch(function () {})
        st.value.cid = null
        throw new Error('会话已重置')
      }
      logLine({ t: '$ PING' })
      if (pj && pj.ok) {
        const v = (pj.rows && pj.rows[0] && pj.rows[0][0] != null) ? String(pj.rows[0][0]) : 'PONG'
        logLine({ t: v })
      } else {
        logLine({ t: '(error) ' + ((pj && pj.error) || 'PING 失败') })
      }
      logLine({ t: 'Connected · connection_id ' + cid + ' · ' + CONN_NAME + ' · ' +
        REDIS_HOST + ':' + REDIS_PORT + ' · db' + (st.value.dbn || 0) + '（真实 Redis 会话 · POST /api/query）' })
      return cid
    } catch (e) {
      st.value.connected = false
      const msg = fmtErr(e)
      if (msg !== '会话已重置') {
        logLine({ t: msg.indexOf('Could not connect to Redis') === 0 ? msg :
          ('Could not connect to Redis at ' + REDIS_HOST + ':' + REDIS_PORT + ': ' + msg) })
      }
      throw e
    } finally {
      rt.opening = null
    }
  })()
  rt.opening = p
  return p
}

async function reconnect() {
  closeSession()
  rt.openGen++
  st.value.connected = true
  logLine({ t: '' })
  logLine({ t: '$ ' + clientLine.value })
  try {
    await ensureCid()
    return true
  } catch (e) {
    return false
  }
}

function mergeKnownKeys(add, del) {
  let list = Array.isArray(st.value.knownKeys) ? st.value.knownKeys.slice() : []
  if (del && del.length) {
    const dels = {}
    del.forEach(function (k) { dels[String(k)] = true })
    list = list.filter(function (k) { return !dels[String(k)] })
  }
  ;(add || []).forEach(function (k) {
    if (k && list.indexOf(k) < 0) list.push(k)
  })
  if (list.length > 500) list = list.slice(list.length - 500)
  st.value.knownKeys = list
}

async function exec(raw, token) {
  const cmd = raw.trim()
  logLine({ p: true, pr: prompt.value, t: cmd })
  if (!cmd) return
  if (/^(quit|exit)$/i.test(cmd)) {
    st.value.connected = false
    closeSession()
    out('连接已断开（独立后端会话已释放，输入 reconnect 重新连接）')
    return
  }
  if (/^help$/i.test(cmd)) {
    out('Redis 命令窗口（' + CONN_NAME + ' · ' + REDIS_HOST + ':' + REDIS_PORT + ' · db' + (st.value.dbn || 0) + '）可用命令：')
    out('  任意 Redis 命令均通过 POST /api/query 交由 Redis 后端执行：PING / DBSIZE / INFO [section] / SELECT <n>')
    out('  KEYS <pattern> / SCAN 0 MATCH <pattern> COUNT 20 / TYPE / TTL / EXPIRE / DEL')
    out('  GET / SET / HGETALL / HGET / LRANGE / SMEMBERS / ZRANGE / FLUSHDB …')
    out('  reconnect / clear / quit（每个连接独立会话与历史；SELECT 作用于本窗口独立会话）')
    return
  }
  if (/^reconnect$/i.test(cmd)) {
    closeSession()
    rt.openGen++
    st.value.connected = true
    logLine({ t: '' })
    logLine({ t: '$ ' + clientLine.value })
    try {
      await ensureCid()
      if (token === rt.queryGen) out('已重新连接 ' + REDIS_HOST + ':' + REDIS_PORT + ' · db' + (st.value.dbn || 0))
    } catch (e) {}
    return
  }
  if (!st.value.connected) {
    out('Could not connect to Redis at ' + REDIS_HOST + ':' + REDIS_PORT + ': connection closed（输入 reconnect 重新连接）')
    return
  }

  /* 危险命令二次确认（不绕过任何后端检查；确认后仍走 POST /api/query） */
  const danger = describeRedisDanger(cmd, st.value.dbn)
  if (danger) {
    const ok = await askConfirm({
      title: danger.title,
      target: CONN_NAME + ' · db' + st.value.dbn,
      msg: danger.msg,
      detail: danger.detail,
      action: danger.action,
      okText: danger.okText,
      danger: danger.danger
    })
    if (token !== rt.queryGen) return
    if (!ok) {
      out('已取消执行：' + cmd + '（未发送到后端）')
      return
    }
  }

  const cid = await ensureCid()
  if (token !== rt.queryGen) return
  let j
  try {
    j = await queryRedis(cid, cmd)
  } catch (e) {
    if (token !== rt.queryGen) return
    out('(error) ' + fmtErr(e))
    return
  }
  if (token !== rt.queryGen) return
  const res = formatRedisResponse(j, cmd)
  outLines(res.lines)
  st.value.lastMeta = Object.assign({ at: Date.now() }, res.meta)
  if (res.meta.ok) {
    if (/^select\s+/i.test(cmd)) {
      const n = parseInt(cmd.replace(/^select\s+/i, '').trim(), 10)
      if (!isNaN(n)) st.value.dbn = n
    }
    const kd = keysFromRedisResponse(cmd, res.values)
    if (kd.reset) {
      st.value.knownKeys = []
    } else {
      mergeKnownKeys(kd.add, kd.del)
    }
  }
}

function clearScreen() {
  st.value.log = []
  st.value.logRev++
  st.value.lastMeta = null
  resetCompletion()
  nextTick(focusInput)
}

async function copyOutput() {
  const text = st.value.log.map(function (l) {
    return l.p ? (l.pr + ' ' + l.t) : l.t
  }).join('\n')
  const ok = await copyToClipboard(text)
  if (ok) toast('已复制到剪贴板')
  else toast('复制失败', 'i-x')
}

function resetSession() {
  closeSession()
  rt.openGen++
  rt.queryGen++
  rt.canceling = false
  st.value.connected = true
  st.value.busy = false
  st.value.dbn = INIT_DB
  st.value.log = []
  st.value.hist = []
  st.value.hi = -1
  st.value.lastMeta = null
  st.value.knownKeys = []
  st.value.logRev++
  inputVal.value = ''
  resetCompletion()
  logLine({ t: '$ redis-cli -h ' + REDIS_HOST + ' -p ' + REDIS_PORT + ' -n ' + st.value.dbn })
  logLine({ t: '已重置 ' + CONN_NAME + ' 的 Redis 命令窗口会话（旧后端会话已断开）' })
  logLine({ t: '' })
  toast('已重置 Redis 命令窗口会话')
  if (st.value.connected) ensureCid().catch(function () {})
  nextTick(focusInput)
}

function onReconnectClick() {
  if (st.value.busy) {
    toast('上一条命令仍在执行，请稍候', 'i-x')
    return
  }
  if (st.value.cid && st.value.connected) {
    logLine({ t: '' })
    logLine({ t: 'Connection is already open（run quit then reconnect）' })
    focusInput()
    return
  }
  reconnect().then(function () { focusInput() })
}

async function cancelCurrent() {
  if (!st.value.busy) return
  if (rt.canceling) return
  if (!st.value.cid) {
    toast('正在建立会话，请稍候', 'i-x')
    return
  }
  rt.canceling = true
  try {
    const j = await cancelRedisQuery(st.value.cid)
    if (j && j.ok) out('已请求取消当前命令（session ' + j.session_id + ' · ' + (j.sql || '') + '）')
    else out('取消失败：' + formatErrorText(j, '取消失败'))
  } catch (e) {
    out('取消失败：' + fmtErr(e))
  } finally {
    rt.canceling = false
  }
}

function submit() {
  if (st.value.busy) {
    toast('上一条命令仍在执行，请稍候', 'i-x')
    return
  }
  const v = inputVal.value
  if (v.trim().toLowerCase() === 'clear') {
    clearScreen()
    inputVal.value = ''
    return
  }
  if (!v.trim()) {
    inputVal.value = ''
    return
  }
  st.value.hist.push(v.trim())
  st.value.hi = st.value.hist.length
  inputVal.value = ''
  resetCompletion()
  st.value.busy = true
  const token = ++rt.queryGen
  Promise.resolve()
    .then(function () { return exec(v, token) })
    .catch(function (e) {
      if (token !== rt.queryGen) return
      out('(error) ' + fmtErr(e))
    })
    .then(function () {
      if (token !== rt.queryGen) return
      st.value.busy = false
      nextTick(focusInput)
    })
}

function historyUp() {
  if (!st.value.hist.length) return
  st.value.hi = Math.max(0, (st.value.hi == null ? st.value.hist.length : st.value.hi) - 1)
  inputVal.value = st.value.hist[st.value.hi] || ''
  resetCompletion()
}

function historyDown() {
  if (!st.value.hist.length) return
  st.value.hi = Math.min(st.value.hist.length, (st.value.hi == null ? st.value.hist.length : st.value.hi) + 1)
  inputVal.value = st.value.hist[st.value.hi] || ''
  resetCompletion()
}

function applyCompletion() {
  const c = completion.candidates[completion.idx]
  if (!c) return
  const appendSpace = completion.kind === 'cmd'
  const text = completion.before + c + (appendSpace ? ' ' : '') + completion.after
  inputVal.value = text
  const caret = completion.before.length + c.length + (appendSpace ? 1 : 0)
  const shown = completion.candidates.slice(0, 10).join(' · ') +
    (completion.candidates.length > 10 ? ' …' : '') + ' (' + (completion.idx + 1) + '/' + completion.candidates.length + ')'
  completionHint.value = 'Tab 补全：' + shown
  nextTick(function () {
    try {
      if (inpEl.value) inpEl.value.setSelectionRange(caret, caret)
    } catch (e) {}
  })
}

function doComplete() {
  if (!completion.active) {
    const el = inpEl.value
    const cursor = el && typeof el.selectionStart === 'number' ? el.selectionStart : inputVal.value.length
    const r = completeRedisInput(inputVal.value, { keys: st.value.knownKeys }, cursor)
    if (!r.candidates.length) {
      completionHint.value = ''
      return
    }
    completion.active = true
    completion.before = r.before
    completion.after = r.after
    completion.token = r.token
    completion.candidates = r.candidates
    completion.kind = r.kind
    completion.idx = 0
  } else {
    completion.idx = (completion.idx + 1) % completion.candidates.length
  }
  applyCompletion()
}

function onInput(e) {
  inputVal.value = e.target.value
  resetCompletion()
}

function onKeydown(e) {
  if (e.key === 'Enter') {
    e.preventDefault()
    submit()
  } else if (e.key === 'ArrowUp') {
    e.preventDefault()
    historyUp()
  } else if (e.key === 'ArrowDown') {
    e.preventDefault()
    historyDown()
  } else if (e.key === 'Tab') {
    e.preventDefault()
    doComplete()
  } else if (e.key === 'Escape') {
    if (st.value.busy) {
      e.preventDefault()
      e.stopPropagation()
      cancelCurrent()
    } else {
      resetCompletion()
    }
  } else if (e.ctrlKey && !e.metaKey && !e.altKey && (e.key === 'l' || e.key === 'L')) {
    e.preventDefault()
    clearScreen()
  }
}

function onChip(c) {
  if (c === 'clear') {
    clearScreen()
    return
  }
  inputVal.value = c
  resetCompletion()
  nextTick(function () {
    focusInput()
    try { if (inpEl.value) inpEl.value.setSelectionRange(c.length, c.length) } catch (e) {}
  })
}

onMounted(function () {
  if (isRedis.value && st.value.connected && !st.value.cid) ensureCid().catch(function () {})
  setTimeout(focusInput, 30)
  nextTick(focusInput)
  scrollBottom()
})
</script>

<template>
  <div class="pane active" role="tabpanel" :data-tab="tab && tab.id">
    <div class="pane-body">
      <div v-if="!isRedis" id="rcWrap">
        <div class="card">
          <div class="card-h">
            <svg class="ic" aria-hidden="true"><use href="#i-db" /></svg>Redis 命令窗口
            <span class="spacer"></span><span class="badge r">未选择 Redis 连接</span>
          </div>
          <div class="card-b">
            <div class="empty" style="padding:28px 12px">
              <svg class="ic" aria-hidden="true"><use href="#i-db" /></svg>
              <b>当前连接不是 Redis</b>
              <span>请在对象树中点击一个 Redis 连接后再打开「Redis 命令窗口」。</span>
            </div>
          </div>
        </div>
      </div>

      <template v-else>
        <div id="rcWrap">
          <div class="card sc-card">
            <div class="card-h">
              <svg class="ic" aria-hidden="true"><use href="#i-db" /></svg>
              <span class="bk-ttl">Redis 命令窗口</span>
              <span class="badge" :class="st.connected ? 'g' : 'r'" id="rcStatus">{{ st.connected ? '已连接' : '已断开' }}</span>
              <span class="muted" id="rcConn">{{ connSummary }}</span>
              <span class="spacer"></span>
              <span class="badge g">query.execute</span>
              <button type="button" class="btn ghost" id="rcReconn" :disabled="st.busy" @click="onReconnectClick">
                <svg class="ic" aria-hidden="true"><use href="#i-refresh" /></svg>重新连接
              </button>
              <button type="button" class="btn ghost" id="rcCancel" :disabled="!st.busy" title="取消当前命令（Esc）" @click="cancelCurrent">
                <svg class="ic" aria-hidden="true"><use href="#i-x" /></svg>取消
              </button>
              <button type="button" class="btn ghost" id="rcCopy" @click="copyOutput">
                <svg class="ic" aria-hidden="true"><use href="#i-copy" /></svg>复制输出
              </button>
              <button type="button" class="btn ghost" id="rcClear" @click="clearScreen">
                <svg class="ic" aria-hidden="true"><use href="#i-tr" /></svg>清屏
              </button>
              <button type="button" class="btn ghost" id="rcReset" @click="resetSession">
                <svg class="ic" aria-hidden="true"><use href="#i-refresh" /></svg>重置会话
              </button>
            </div>
            <div class="sc-connbar">
              <span class="mono" id="rcCmdLine">$ {{ clientLine }}</span>
              <span class="spacer"></span>
              <span v-if="st.lastMeta" class="sc-meta" id="rcMeta">
                <span class="sc-tag">耗时 {{ fmtElapsed(st.lastMeta.ms) }}</span>
                <span class="sc-tag">{{ st.lastMeta.rows }} 行</span>
                <span class="sc-tag" :class="{ bad: !st.lastMeta.ok }">{{ st.lastMeta.ok ? '成功' : '失败' }}</span>
              </span>
              <span class="muted">redis-cli 连接窗口 · db{{ st.dbn || 0 }}</span>
            </div>
            <div class="sc-body" id="rcBody" ref="bodyEl" @click="focusInput">
              <div v-for="(l, i) in st.log" :key="i" class="sc-line" :class="{ 'sc-out': !l.p }">
                <template v-if="l.p"><span class="sc-ps1">{{ l.pr }}</span> <span class="sc-cmd">{{ l.t }}</span></template>
                <template v-else>{{ l.t }}</template>
              </div>
            </div>
            <div class="sc-inputrow">
              <span class="sc-ps1" id="rcPs1">{{ prompt }}</span>
              <input class="sc-inp" id="rcInp" ref="inpEl" autocomplete="off" spellcheck="false"
                     :value="inputVal" :disabled="st.busy" :placeholder="placeholder"
                     @input="onInput" @keydown="onKeydown">
            </div>
            <div v-if="completionHint" class="sc-hint" id="rcCompleteHint">{{ completionHint }}</div>
            <div class="sc-quick">
              <button v-for="c in REDIS_QUICK" :key="c" type="button" class="sc-chip" :data-cmd="c" @click="onChip(c)">{{ c }}</button>
            </div>
          </div>
          <div class="muted" style="font-size:11.5px;margin-top:8px">Redis 命令窗口属于数据库功能（query.execute 权限）：<b>直接绑定当前 Redis 连接（独立后端会话）</b>，所有命令通过 <span class="mono">POST /api/query</span> 交由 Redis 后端真实执行并显示原始结果/错误；<span class="mono">SELECT n</span> 切换的是本窗口独立会话的 db。</div>
        </div>
      </template>
    </div>
  </div>
</template>

<style>
.sc-meta{display:inline-flex;align-items:center;gap:5px;flex-wrap:wrap}
.sc-tag{display:inline-flex;align-items:center;font:500 10.5px var(--font-mono);color:#94a3b8;background:#1e293b;border:1px solid #334155;border-radius:99px;padding:1px 7px;white-space:nowrap}
.sc-tag.bad{color:#fca5a5;border-color:#7f1d1d;background:#3b1115}
.sc-hint{background:#0f172a;border-top:1px solid #172033;padding:4px 14px 0;font:11px var(--font-mono);color:#7dd3fc;white-space:pre-wrap;word-break:break-word}
.sc-card .btn:disabled{opacity:.4;cursor:not-allowed}
@media (max-width:820px){
  #rcWrap .sc-body{height:min(390px,48vh)}
  #rcWrap .sc-connbar{flex-wrap:wrap;row-gap:4px}
  #rcWrap .sc-connbar .mono{max-width:100%}
  #rcWrap .sc-inputrow .sc-ps1{max-width:42vw;overflow:hidden;text-overflow:ellipsis}
}
</style>
