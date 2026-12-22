<script>
/* 每个连接保留独立命令窗口会话（切换标签/关闭再打开仍延续；重置会话时原地重置状态） */
const SQL_SESSIONS = new Map()
const SQL_RUNTIMES = new Map()
</script>

<script setup>
import { ref, shallowRef, reactive, computed, watch, nextTick, onMounted } from 'vue'
import { S, toast, moveTabToConn } from '../../../store'
import { fmtElapsed } from '../../../format'
import {
  SQL_ENG, engineOf, isSqlConn, connInfo, sqlClientLine, sqlDefaultDb, sqlSwitchStmt,
  sqlQuick, gridText, fmtErr, formatErrorText, nameList,
  openSqlSession, disconnectSqlSession, querySql, cancelSqlQuery,
  fetchMetaSchemas, fetchMetaTables, fetchMetaColumns,
  resolveSqlDb, formatSqlResponse, copyToClipboard, completeSqlInput
} from './sqlcmd/sqlcmdApi'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

const conn = computed(() => props.conn || null)
const hasSql = computed(() => !!(conn.value && conn.value.id && isSqlConn(conn.value)))
const engC = computed(() => engineOf(conn.value))
const E = computed(() => SQL_ENG[engC.value] || SQL_ENG.mysql)
const inf = computed(() => connInfo(conn.value))
const sessionKey = computed(() => (conn.value && conn.value.id) ? conn.value.id : '__noconn__')
const connList = computed(() => (S.connections || []).filter(function (c) { return c && c.id && isSqlConn(c) }))
const scDbChoices = computed(() => {
  const arr = (st.value && Array.isArray(st.value.schemas) ? st.value.schemas.slice() : [])
  const cur = String((st.value && st.value.db) || '')
  if (cur && arr.indexOf(cur) < 0) arr.unshift(cur)
  return arr
})
async function onConnPick(e) {
  const id = String((e && e.target && e.target.value) || '')
  if (!id || !props.tab || !conn.value || id === conn.value.id) return
  moveTabToConn(props.tab, id)
}
async function loadSchemaOptions() {
  try {
    if (!hasSql.value || !st.value) return
    const cid = await ensureCid()
    const j = await fetchMetaSchemas(cid)
    const names = (j && j.ok) ? nameList(j.schemas || j.items || []) : []
    if (names.length) st.value.schemas = names
  } catch (e) {}
}
async function onDbPick(e) {
  const nd = String((e && e.target && e.target.value) || '')
  if (!nd) {
    st.value.db = ''
    st.value._dbResolved = true
    st.value.tables = []
    return
  }
  try {
    const cid = await ensureCid()
    await useDb(cid, nd)
  } catch (err) {
    out('切换数据库失败：' + fmtErr(err))
  }
}

function makeState(db) {
  return {
    db: db || '',
    hist: [],
    hi: -1,
    log: [],
    connected: true,
    cid: null,
    busy: false,
    _dbResolved: false,
    logRev: 0,
    lastMeta: null,
    tables: [],
    schemas: []
  }
}

function runtimeOf(k) {
  let r = SQL_RUNTIMES.get(k)
  if (!r) {
    r = { opening: null, openGen: 0, queryGen: 0, canceling: false, cancelRequested: false }
    SQL_RUNTIMES.set(k, r)
  }
  return r
}

/* 与参考页一致：消费对象树右键「打开 SQL 命令窗口（db）」传入的目标库 */
let pendDb = null
let forceResetDb = false
try {
  if (typeof window !== 'undefined') {
    if (window.__uvSqlCmdResetDb) { forceResetDb = true; window.__uvSqlCmdResetDb = false }
    if (window.__uvSqlCmdPendingDb) {
      pendDb = window.__uvSqlCmdPendingDb
      window.__uvSqlCmdPendingDb = null
    }
  }
} catch (e) {}

const currentSt = shallowRef(null)
const st = computed(() => currentSt.value)
let rt = runtimeOf('__noconn__')
let boundKey = ''

function initLogs(s) {
  const iv = inf.value
  logLine({ t: '$ ' + sqlClientLine(engC.value, iv, s.db) })
  logLine({ t: '命令窗口已绑定当前连接 · ' + iv.name + '（' + E.value.name + '）· SQL 通过 POST /api/query 在独立后端会话真实执行；输入 help 查看命令，\\q 断开。' })
  logLine({ t: '' })
}

function bindSession() {
  const k = sessionKey.value
  boundKey = k
  rt = runtimeOf(k)
  if (!hasSql.value) {
    currentSt.value = reactive(makeState(''))
    return
  }
  const c = conn.value
  let s = SQL_SESSIONS.get(k)
  if (!s) {
    s = reactive(makeState(sqlDefaultDb(c, engC.value, pendDb, S.treeCurDb)))
    SQL_SESSIONS.set(k, s)
    currentSt.value = s
    initLogs(s)
  } else {
    currentSt.value = s
    if (pendDb && pendDb !== s.db) {
      s.db = pendDb
      s._dbResolved = false
      s.connected = true
      if (s.cid) { disconnectSqlSession(s.cid).catch(function () {}); s.cid = null }
      rt.opening = null
      rt.openGen++
    } else if (forceResetDb && s.db) {
      s.db = ''
      s._dbResolved = false
      s.connected = true
      s.tables = []
      if (s.cid) { disconnectSqlSession(s.cid).catch(function () {}); s.cid = null }
      rt.opening = null
      rt.openGen++
    }
  }
  try { if (props.tab) props.tab._sqlcmd = s } catch (e) {}
}

bindSession()
watch(() => [sessionKey.value, hasSql.value], function () {
  if (boundKey === sessionKey.value) return
  resetCompletion()
  inputVal.value = ''
  bindSession()
  nextTick(function () {
    if (hasSql.value && st.value.connected && !st.value.cid) ensureCid().then(loadSchemaOptions).catch(function () {})
    focusInput()
    scrollBottom()
  })
})

const prompt = computed(() => E.value.prompt(st.value.db))
const clientLine = computed(() => sqlClientLine(engC.value, inf.value, st.value.db))
const connSummary = computed(() => inf.value.name + ' · ' + (inf.value.host || '-') + (inf.value.port ? ':' + inf.value.port : '') +
  ' · ' + (inf.value.user || '-') + ' · ' + (st.value.db || '-'))
const quickCmds = computed(() => sqlQuick(engC.value))
const placeholder = computed(() => st.value.busy ? '执行中…' :
  (st.value.connected ? '输入 SQL，回车执行；help 查看命令' : '连接已断开，点击「重新连接」或输入 \\c'))

const inputVal = ref('')
const inpEl = ref(null)
const bodyEl = ref(null)
const completionHint = ref('')
const completion = reactive({
  active: false, before: '', after: '', token: '', candidates: [], kind: '', noSpace: [], idx: 0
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
  completion.noSpace = []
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

async function openSession() {
  const c = conn.value
  if (!c) throw new Error('未选择连接')
  const j = await openSqlSession(c.name || c.id, passwordOf(c))
  if (!j || !j.ok || !j.connection_id) throw new Error((j && j.error) || '打开连接失败')
  return j.connection_id
}

function ensureCid() {
  if (st.value.cid) return Promise.resolve(st.value.cid)
  if (rt.opening) return rt.opening
  const gen = rt.openGen
  const c = conn.value || {}
  const p = (async function () {
    try {
      const cid = await openSession()
      if (gen !== rt.openGen) {
        try { await disconnectSqlSession(cid) } catch (e) {}
        throw new Error('会话已重置')
      }
      st.value.cid = cid
      st.value.connected = true
      if (!st.value._dbResolved) {
        const db = await resolveSqlDb(engC.value, cid, st.value.db)
        if (gen !== rt.openGen) {
          try { await disconnectSqlSession(cid) } catch (e) {}
          st.value.cid = null
          throw new Error('会话已重置')
        }
        st.value.db = db || st.value.db
        st.value._dbResolved = true
        const stmt = sqlSwitchStmt(engC.value, st.value.db)
        if (stmt) {
          const dflt = engC.value === 'postgres' ? 'public' : (engC.value === 'sqlserver' ? 'dbo' : ((c && c.dbname) || st.value.db))
          if (st.value.db !== dflt) {
            try {
              const rj = await querySql(cid, stmt)
              if (!rj || rj.ok === false) out('切换初始库/schema 失败：' + ((rj && rj.error) || ''))
            } catch (e) {
              out('切换初始库/schema 失败：' + fmtErr(e))
            }
          }
        }
      }
      logLine({ t: 'Connected · connection_id ' + cid + ' · ' + inf.value.name + ' · ' +
        (inf.value.host || '-') + (inf.value.port ? ':' + inf.value.port : '') + ' · 当前库/schema ' +
        (st.value.db || '-') + '（独立后端会话 · POST /api/query）' })
      return cid
    } catch (e) {
      st.value.connected = false
      logLine({ t: '连接失败：' + fmtErr(e) })
      throw e
    } finally {
      rt.opening = null
    }
  })()
  rt.opening = p
  return p
}

async function reconnect() {
  if (st.value.cid) {
    disconnectSqlSession(st.value.cid).catch(function () {})
    st.value.cid = null
  }
  rt.opening = null
  rt.openGen++
  st.value._dbResolved = false
  st.value.connected = true
  logLine({ t: '' })
  logLine({ t: '$ ' + clientLine.value })
  try {
    await ensureCid()
    loadSchemaOptions()
    return true
  } catch (e) {
    return false
  }
}

async function useDb(cid, nd) {
  const j = await fetchMetaSchemas(cid)
  const names = (j && j.ok) ? nameList(j.schemas || j.items || []) : []
  if (names.length) st.value.schemas = names
  if (names.length && names.indexOf(nd) < 0) {
    out("ERROR: schema/database '" + nd + "' 不存在（可用：" + names.slice(0, 12).join(', ') +
      (names.length > 12 ? ' …' : '') + '）')
    return
  }
  if (engC.value === 'sqlite') {
    if (nd === 'main' || !nd) { st.value.db = nd || 'main'; out('Database changed（' + st.value.db + '）') }
    else out('ERROR: SQLite 仅支持 main')
    return
  }
  if (engC.value === 'oracle') {
    out('ERROR: Oracle 不支持 USE 切换 schema，请用 schema.table 限定名')
    return
  }
  const stmt = sqlSwitchStmt(engC.value, nd)
  if (!stmt) { out('该引擎不支持 USE 切换'); return }
  const rj = await querySql(cid, stmt)
  if (!rj || rj.ok === false) {
    out((rj && rj.error) || '切换库失败')
    return
  }
  st.value.db = nd
  st.value.tables = []
  out('Database changed（' + st.value.db + '）')
}

async function doMetaTables(cid, token) {
  const j = await fetchMetaTables(cid, st.value.db)
  if (token !== rt.queryGen) return
  if (!j || !j.ok) { out(formatErrorText(j, '读取表列表失败')); return }
  const names = nameList(j.tables || j.items || [])
  st.value.tables = names
  if (!names.length) { out('Empty set（' + st.value.db + ' 下没有表）'); return }
  const allN = names.length
  const shownN = names.slice(0, 200)
  out(gridText(['Tables_in_' + st.value.db], shownN.map(function (n) { return [n] }),
    allN + ' row' + (allN === 1 ? '' : 's') + ' in set' + (allN > 200 ? ' · 仅显示前 200 行' : '')))
}

async function doMetaSchemas(cid, token) {
  const j = await fetchMetaSchemas(cid)
  if (token !== rt.queryGen) return
  if (!j || !j.ok) { out(formatErrorText(j, '读取库列表失败')); return }
  const names = nameList(j.schemas || j.items || [])
  st.value.schemas = names
  if (!names.length) { out('Empty set'); return }
  const allN = names.length
  const shownN = names.slice(0, 200)
  out(gridText(['Database'], shownN.map(function (n) { return [n] }),
    allN + ' row' + (allN === 1 ? '' : 's') + ' in set' + (allN > 200 ? ' · 仅显示前 200 行' : '')))
}

async function doDescribe(cid, tbl, token) {
  const j = await fetchMetaColumns(cid, st.value.db, tbl)
  if (token !== rt.queryGen) return
  if (!j || !j.ok) { out(formatErrorText(j, '读取表结构失败')); return }
  const cols = j.columns || j.items || []
  if (!cols.length) { out('Empty set（未找到 ' + st.value.db + '.' + tbl + ' 的列信息）'); return }
  const rows = cols.slice(0, 200).map(function (c) {
    const nullable = (c.nullable === 'NO' || c.nullable === 'N' || c.not_null === true || c.not_null === 1) ? 'NO' : 'YES'
    return [
      c.name,
      c.column_type || c.data_type || c.type || '',
      nullable,
      c.key || (c.primary_key ? 'PRI' : ''),
      c.default == null ? '' : c.default,
      c.extra || ''
    ]
  })
  out(gridText(['Field', 'Type', 'Null', 'Key', 'Default', 'Extra'], rows,
    cols.length + ' row' + (cols.length === 1 ? '' : 's') + ' in set' + (cols.length > 200 ? ' · 仅显示前 200 行' : '')))
}

async function doQuery(cid, cmd, token) {
  const j = await querySql(cid, cmd)
  if (token !== rt.queryGen) return
  const res = formatSqlResponse(j)
  outLines(res.lines)
  st.value.lastMeta = Object.assign({ at: Date.now() }, res.meta)
}

async function exec(raw, token) {
  const cmd = raw.trim()
  logLine({ p: true, pr: prompt.value, t: cmd })
  if (!cmd) return
  const clean = cmd.replace(/;\s*$/, '').trim()
  const up = clean.toUpperCase()

  if (!st.value.connected) {
    if (/^(\\c|connect|reconnect)$/i.test(cmd)) return reconnect()
    out('连接已断开：输入 \\c 或点击「重新连接」')
    return
  }
  if (/^(quit|exit)$/i.test(cmd) || cmd === '\\q') {
    st.value.connected = false
    if (st.value.cid) {
      disconnectSqlSession(st.value.cid).catch(function () {})
      st.value.cid = null
    }
    st.value._dbResolved = false
    out('Bye（命令窗口会话已断开）')
    return
  }
  if (cmd === '\\c' || /^reconnect$/i.test(cmd)) return reconnect()
  if (/^(help|\?)$/i.test(cmd) || cmd === '\\?') {
    out('SQL 命令窗口（' + inf.value.name + ' · ' + E.value.name + ' · 当前 ' + (st.value.db || '-') + '）可用命令：')
    out('  \\dt / \\l / \\d <table> / DESC <table>   元数据（/api/meta/tables|schemas|columns，按当前连接真实查询）')
    out('  USE <db>                             切换库/schema（真实执行；Oracle 请用 schema.table）')
    out('  任意 SQL（SELECT / INSERT / UPDATE / DDL）通过 POST /api/query 在独立后端会话真实执行')
    out('  status                               显示当前命令窗口的连接信息')
    out('  \\c / reconnect                       重新建立后端会话')
    out('  \\q / quit                            断开命令窗口会话')
    out('  clear / help')
    return
  }
  if (up === 'STATUS') {
    out('uvcat connection_id: ' + (st.value.cid || '(尚未建立)'))
    out('Connection: ' + inf.value.name + ' · ' + E.value.name + ' · ' + (inf.value.host || '-') + (inf.value.port ? ':' + inf.value.port : ''))
    out('Current user: ' + (inf.value.user || '-'))
    out('Current database/schema: ' + (st.value.db || '-'))
    out('Client: ' + clientLine.value)
    return
  }

  const cid = await ensureCid()
  if (token !== rt.queryGen) return

  if (up === '\\DT' || up === 'SHOW TABLES' || up === 'SHOW FULL TABLES') {
    await doMetaTables(cid, token)
    return
  }
  if (up === '\\L' || up === 'SHOW DATABASES') {
    await doMetaSchemas(cid, token)
    return
  }
  if (/^USE\s+/i.test(clean)) {
    const nd = clean.replace(/^USE\s+/i, '').replace(/[`"\[\]]/g, '').trim()
    await useDb(cid, nd)
    return
  }
  const dm = cmd.match(/^\\d\s+([\s\S]+)$/) || clean.match(/^(?:DESC|DESCRIBE)\s+([\s\S]+)$/i)
  if (dm) {
    const tbl = dm[1].replace(/[`"\[\];]/g, '').trim()
    await doDescribe(cid, tbl, token)
    return
  }
  await doQuery(cid, cmd, token)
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
  if (st.value.cid) {
    disconnectSqlSession(st.value.cid).catch(function () {})
    st.value.cid = null
  }
  rt.opening = null
  rt.openGen++
  rt.queryGen++
  rt.canceling = false
  rt.cancelRequested = false
  st.value._dbResolved = false
  st.value.connected = true
  st.value.busy = false
  st.value.tables = []
  st.value.schemas = []
  st.value.lastMeta = null
  st.value.log = []
  st.value.hist = []
  st.value.hi = -1
  st.value.logRev++
  inputVal.value = ''
  resetCompletion()
  logLine({ t: '$ ' + clientLine.value })
  logLine({ t: '已重置 ' + inf.value.name + ' 的 SQL 命令窗口会话（旧后端会话已断开）' })
  logLine({ t: '' })
  toast('已重置 ' + inf.value.name + ' 的 SQL 连接窗口会话')
  if (st.value.connected) ensureCid().catch(function () {})
  nextTick(focusInput)
}

function onReconnectClick() {
  if (st.value.busy) {
    toast('上一条 SQL 仍在执行，请稍候', 'i-x')
    return
  }
  if (st.value.cid && st.value.connected) {
    logLine({ t: '' })
    logLine({ t: 'Connection is already open. Run \\q to quit, then reconnect.' })
    focusInput()
    return
  }
  reconnect().then(function (ok) {
    if (ok) toast('已重新连接：' + inf.value.name + (st.value.db ? '/' + st.value.db : ''))
    else toast('重新连接失败：' + inf.value.name, 'i-x')
  })
}

async function cancelCurrent() {
  if (!st.value.busy) return
  if (rt.canceling) return
  if (!st.value.cid) {
    toast('正在建立会话，请稍候', 'i-x')
    return
  }
  rt.canceling = true
  rt.cancelRequested = true
  try {
    const j = await cancelSqlQuery(st.value.cid)
    if (j && j.ok) {
      out('已请求取消当前查询（session ' + j.session_id + ' · ' + (j.sql || '') + '）')
    } else {
      out('取消查询失败：' + formatErrorText(j, '取消失败'))
    }
  } catch (e) {
    out('取消查询失败：' + fmtErr(e))
  } finally {
    rt.canceling = false
  }
}

function submit() {
  if (st.value.busy) {
    toast('上一条 SQL 仍在执行，请稍候', 'i-x')
    return
  }
  const v = inputVal.value
  if (v.trim().toLowerCase() === 'clear' && st.value.connected) {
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
      out('ERROR: ' + fmtErr(e))
    })
    .then(function () {
      if (token !== rt.queryGen) return
      st.value.busy = false
      rt.cancelRequested = false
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
  const appendSpace = completion.kind === 'cmd' && completion.noSpace.indexOf(c) < 0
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
    const r = completeSqlInput(inputVal.value, { tables: st.value.tables, schemas: st.value.schemas }, cursor)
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
    completion.noSpace = r.noSpace || []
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
  if (hasSql.value && st.value.connected && !st.value.cid) ensureCid().then(loadSchemaOptions).catch(function () {})
  setTimeout(focusInput, 30)
  nextTick(focusInput)
  scrollBottom()
})
</script>

<template>
  <div class="pane active" role="tabpanel" :data-tab="tab && tab.id">
    <div class="pane-body">
      <div v-if="!hasSql" id="scWrap">
        <div class="card">
          <div class="card-h">
            <svg class="ic" aria-hidden="true"><use href="#i-play" /></svg>SQL 命令窗口
            <span class="spacer"></span><span class="badge r">未选择连接</span>
          </div>
          <div class="card-b">
            <div class="empty" style="padding:28px 12px">
              <svg class="ic" aria-hidden="true"><use href="#i-db" /></svg>
              <b>请在对象树中选择一个已连接的 SQL 数据库连接</b>
              <span>SQL 命令窗口需要真实数据库连接才能执行语句。</span>
            </div>
          </div>
        </div>
      </div>

      <template v-else>
        <div id="scWrap">
          <div class="card sc-card">
            <div class="card-h">
              <svg class="ic" aria-hidden="true"><use href="#i-play" /></svg>
              <span class="bk-ttl">SQL 命令窗口</span>
              <span class="badge" :class="st.connected ? 'g' : 'r'" id="scStatus" :title="st.connected ? '直接使用当前连接执行 SQL' : ''">{{ st.connected ? '已连接' : '已断开' }}</span>
              <span class="muted" id="scConn" :title="clientLine">{{ connSummary }}</span>
              <span class="spacer"></span>
              <span class="badge g">query.execute</span>
              <button type="button" class="btn ghost" id="scReconn" :disabled="st.busy" @click="onReconnectClick">
                <svg class="ic" aria-hidden="true"><use href="#i-refresh" /></svg>重新连接
              </button>
              <button type="button" class="btn ghost" id="scCancel" :disabled="!st.busy" title="取消当前查询（Esc）" @click="cancelCurrent">
                <svg class="ic" aria-hidden="true"><use href="#i-x" /></svg>取消
              </button>
              <button type="button" class="btn ghost" id="scCopy" @click="copyOutput">
                <svg class="ic" aria-hidden="true"><use href="#i-copy" /></svg>复制输出
              </button>
              <button type="button" class="btn ghost" id="scClear" @click="clearScreen">
                <svg class="ic" aria-hidden="true"><use href="#i-tr" /></svg>清屏
              </button>
              <button type="button" class="btn ghost" id="scReset" @click="resetSession">
                <svg class="ic" aria-hidden="true"><use href="#i-refresh" /></svg>重置会话
              </button>
            </div>
            <div class="sc-connbar">
              <label class="sc-pick" title="切换连接">
                <span class="sc-pick-label">连接</span>
                <span class="sc-pickwrap">
                  <select id="scConnSelect" class="sc-select sc-select-conn" :value="conn ? conn.id : ''" aria-label="切换连接" @change="onConnPick">
                    <option v-for="c in connList" :key="c.id" :value="c.id">{{ c.name }}</option>
                  </select>
                </span>
              </label>
              <label class="sc-pick" title="选择数据库/schema">
                <span class="sc-pick-label">数据库</span>
                <span class="sc-pickwrap">
                  <select id="scDbSelect" class="sc-select sc-select-db" :class="{ empty: !(st && st.db) }" :value="(st && st.db) || ''" aria-label="选择数据库" @change="onDbPick">
                    <option value="">（未选择）</option>
                    <option v-for="d in scDbChoices" :key="d" :value="d">{{ d }}</option>
                  </select>
                </span>
              </label>
              <span class="sc-cmdline-wrap" :title="clientLine"><span class="mono sc-cmdline" id="scCmdLine">$ {{ clientLine }}</span></span>
              <span class="spacer"></span>
              <span v-if="st.lastMeta" class="sc-meta" id="scMeta">
                <span class="sc-tag">耗时 {{ fmtElapsed(st.lastMeta.ms) }}</span>
                <span class="sc-tag">{{ st.lastMeta.rows }} 行</span>
                <span v-if="st.lastMeta.affected && st.lastMeta.affected !== st.lastMeta.rows" class="sc-tag">{{ st.lastMeta.affected }} 受影响</span>
                <span v-if="st.lastMeta.statements > 1" class="sc-tag">{{ st.lastMeta.statements }} 条语句</span>
                <span class="sc-tag" :class="{ bad: !st.lastMeta.ok }">{{ st.lastMeta.ok ? '成功' : '失败' }}</span>
              </span>
            </div>
            <div class="sc-body" id="scBody" ref="bodyEl" @click="focusInput">
              <div v-for="(l, i) in st.log" :key="i" class="sc-line" :class="{ 'sc-out': !l.p }">
                <template v-if="l.p"><span class="sc-ps1">{{ l.pr }}</span> <span class="sc-cmd">{{ l.t }}</span></template>
                <template v-else>{{ l.t }}</template>
              </div>
            </div>
            <div class="sc-inputrow">
              <span class="sc-ps1" id="scPs1">{{ prompt }}</span>
              <input class="sc-inp" id="scInp" ref="inpEl" autocomplete="off" spellcheck="false"
                     :value="inputVal" :disabled="st.busy" :placeholder="placeholder"
                     @input="onInput" @keydown="onKeydown">
            </div>
            <div v-if="completionHint" class="sc-hint" id="scCompleteHint">{{ completionHint }}</div>
            <div class="sc-quick">
              <button v-for="c in quickCmds" :key="c" type="button" class="sc-chip" :data-cmd="c" @click="onChip(c)">{{ c }}</button>
            </div>
          </div>
          <div class="muted" style="font-size:11.5px;margin-top:8px">SQL 命令窗口属于数据库功能（query.execute 权限）：<b>直接绑定当前数据库连接（独立后端会话）</b>，SQL 通过 <span class="mono">POST /api/query</span> 真实执行并显示原始结果/错误；元命令（\dt / \l / \d / USE）走 <span class="mono">/api/meta/*</span> 元数据接口。每个连接各自保留会话、当前库与命令历史。</div>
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
  .sc-body{height:min(390px,48vh)}
  .sc-connbar{flex-wrap:wrap;row-gap:4px}
  .sc-connbar .mono{max-width:100%}
  .sc-inputrow .sc-ps1{max-width:42vw;overflow:hidden;text-overflow:ellipsis}
}
#scWrap .sc-connbar{display:flex;align-items:center;gap:8px 10px;flex-wrap:wrap;padding:8px 14px;background:var(--bg-soft,#0b1220);border-top:1px solid var(--border-soft);border-bottom:1px solid var(--border-soft);font-size:11.5px;color:var(--fg-muted)}
#scWrap .sc-pick{display:inline-flex;align-items:center;height:30px;border:1px solid var(--border);border-color:color-mix(in srgb,var(--fg) 34%,transparent);border-radius:8px;background:var(--bg);overflow:hidden;flex:none;max-width:100%;transition:border-color .15s,box-shadow .15s;cursor:pointer}
#scWrap .sc-pick:hover{border-color:color-mix(in srgb,var(--accent) 60%,var(--border))}
#scWrap .sc-pick:focus-within{border-color:var(--accent);box-shadow:0 0 0 2px color-mix(in srgb,var(--accent) 24%,transparent)}
#scWrap .sc-pick-label{display:inline-flex;align-items:center;justify-content:center;min-width:44px;height:100%;padding:0 9px;background:color-mix(in srgb,var(--card) 80%,var(--bg));border-right:1px solid color-mix(in srgb,var(--fg) 16%,transparent);color:var(--fg-muted);font-size:11px;font-weight:650;letter-spacing:.02em;white-space:nowrap;user-select:none}
#scWrap .sc-pickwrap{position:relative;display:inline-flex;align-items:center;height:100%}
#scWrap .sc-pickwrap::after{content:'';position:absolute;right:10px;top:50%;width:6px;height:6px;border-right:1.8px solid var(--fg-muted);border-bottom:1.8px solid var(--fg-muted);transform:translateY(-68%) rotate(45deg);pointer-events:none}
#scWrap .sc-select{appearance:none;-webkit-appearance:none;height:100%;border:0;outline:none;background:transparent;color:var(--fg);-webkit-text-fill-color:var(--fg);font:600 12px/1 var(--font-mono);padding:0 28px 0 11px;max-width:210px;cursor:pointer;color-scheme:dark}
[data-theme="light"] #scWrap .sc-select,[data-theme="eye"] #scWrap .sc-select,[data-theme="contrast"] #scWrap .sc-select{color-scheme:light}
#scWrap .sc-select option{background:var(--card);color:var(--fg);font-weight:500}
#scWrap .sc-select-db{min-width:132px}
#scWrap .sc-select-db.empty{color:var(--fg-muted);-webkit-text-fill-color:var(--fg-muted);font-weight:500}
#scWrap .sc-cmdline-wrap{flex:1 1 160px;min-width:0;display:flex;align-items:center}
#scWrap .sc-cmdline{color:var(--fg-muted);font:11.5px var(--font-mono);white-space:nowrap;overflow:hidden;text-overflow:ellipsis;max-width:100%}
#scWrap .sc-connbar .spacer{flex:1 1 0}
#scWrap .sc-meta{display:inline-flex;align-items:center;gap:5px;flex-wrap:wrap;margin-left:auto}
</style>
