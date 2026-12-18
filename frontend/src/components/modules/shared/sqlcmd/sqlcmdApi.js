/**
 * 通用「SQL 命令窗口」的真实后端封装与纯函数（按 src/server.cpp 契约，无 mock）。
 *
 * 后端接口：
 *   POST /api/connections/open  { name, password? } -> { ok, connection_id }
 *   POST /api/disconnect        { connection_id } -> { ok }
 *   POST /api/query             { connection_id, sql }
 *       单条：{ ok, truncated, elapsed_ms, affected_rows, columns:[{name,type,type_name}], rows:[[...]] }
 *       多条：{ ok, atomic, total, elapsed_ms, truncated, results:[{affected_rows,elapsed_ms,truncated,columns,rows}],
 *               failed_index?, executed?, rolled_back?, error?, columns?, rows? }
 *       失败：{ ok:false, error, code? }（HTTP 403 的拦截同样是 JSON）
 *   POST /api/cancel            { connection_id } -> { ok, session_id, sql, error? }
 *   GET  /api/meta/schemas      ?connection_id=
 *   GET  /api/meta/tables       ?connection_id=&schema=
 *   GET  /api/meta/columns      ?connection_id=&schema=&table=
 */
import { rawFetch, enc } from '../../../../api'

export const SQL_ENG = {
  mysql: { name: 'MySQL', prompt: function (db) { return 'mysql [' + db + ']>' } },
  mariadb: { name: 'MariaDB', prompt: function (db) { return 'MariaDB [' + db + ']>' } },
  postgres: { name: 'PostgreSQL', prompt: function (db) { return db + '=#' } },
  oracle: { name: 'Oracle', prompt: function () { return 'SQL>' } },
  sqlserver: { name: 'SQL Server', prompt: function () { return '1>' } },
  sqlite: { name: 'SQLite', prompt: function () { return 'sqlite>' } }
}

export function normalizeEngine(conn) {
  let e = String((conn && conn.db) || '').toLowerCase()
  if (e === 'postgresql') e = 'postgres'
  if (e === 'mssql') e = 'sqlserver'
  return e || 'mysql'
}

export function engineOf(conn) {
  const e = normalizeEngine(conn)
  return SQL_ENG[e] ? e : 'mysql'
}

export function isSqlConn(conn) {
  return !!conn && !!SQL_ENG[normalizeEngine(conn)]
}

export function connInfo(conn) {
  return {
    name: conn ? (conn.name || conn.id || '未选择连接') : '未选择连接',
    host: (conn && conn.host) || '',
    port: (conn && conn.port) || 0,
    user: (conn && conn.user) || '',
    db: (conn && conn.dbname) || ''
  }
}

export function sqlClientLine(eng, inf, db) {
  if (eng === 'postgres') return 'psql -h ' + inf.host + ' -p ' + inf.port + ' -U ' + inf.user + ' -d ' + db
  if (eng === 'oracle') return 'sqlplus ' + inf.user + '/******@' + inf.host + ':' + inf.port + '/' + db
  if (eng === 'sqlserver') return 'sqlcmd -S ' + inf.host + ',' + inf.port + ' -U ' + inf.user + ' -P ****** -d ' + db
  if (eng === 'sqlite') return 'sqlite3 ' + (inf.db || db)
  if (eng === 'mariadb') return 'mariadb -h ' + inf.host + ' -P ' + inf.port + ' -u ' + inf.user + ' -p****** ' + db
  return 'mysql -h ' + inf.host + ' -P ' + inf.port + ' -u ' + inf.user + ' -p****** ' + db
}

export function sqlDefaultDb(conn, eng, pendDb, treeCurDb) {
  if (pendDb) return pendDb
  try {
    if (treeCurDb && conn && treeCurDb.connId === conn.id && treeCurDb.name) return treeCurDb.name
  } catch (e) {}
  if (eng === 'sqlite') return 'main'
  if (eng === 'postgres') return 'public'
  if (eng === 'sqlserver') return 'dbo'
  return (conn && conn.dbname) || ''
}

export function sqlSwitchStmt(eng, nd) {
  if (!nd) return null
  if (eng === 'postgres') return 'SET search_path TO "' + nd + '"'
  if (eng === 'sqlserver') return 'USE [' + nd + ']'
  if (eng === 'mysql' || eng === 'mariadb') return 'USE `' + nd + '`'
  return null
}

export function sqlQuick(eng) {
  if (eng === 'sqlite') return ['\\dt', 'DESC users;', 'SELECT 1;', 'SELECT sqlite_version();', 'status', 'help', 'clear']
  if (eng === 'postgres') return ['\\dt', '\\l', '\\d users', 'SELECT 1;', 'SELECT version();', 'status', 'help', 'clear']
  if (eng === 'oracle') return ['\\dt', '\\l', 'SELECT 1 FROM dual;', 'SELECT * FROM v$version;', 'status', 'help', 'clear']
  if (eng === 'sqlserver') return ['\\dt', '\\l', 'SELECT 1;', 'SELECT @@VERSION;', 'status', 'help', 'clear']
  return ['\\dt', 'DESC users;', 'SELECT 1;', 'SELECT VERSION();', '\\l', 'status', 'help', 'clear']
}

/* ---------- 通用工具 ---------- */
export function txt(v) {
  return v == null ? '' : String(v)
}

export function fmtErr(e) {
  if (e && e.message) return e.message
  if (typeof e === 'string') return e
  return String(e || '操作失败')
}

/** 与参考页 __uvApiCall 一致：解析 JSON 并保留 HTTP 状态供错误原文展示 */
export async function apiCall(path, opts = {}) {
  const r = await rawFetch(path, opts)
  const text = await r.text()
  let j
  try {
    j = text ? JSON.parse(text) : {}
  } catch (e) {
    j = { ok: false, error: '服务端返回非 JSON（HTTP ' + r.status + '）' }
  }
  if (!r.ok && j && j.ok === undefined) j.ok = false
  if (j && typeof j === 'object') j.__status = r.status
  return j
}

export function formatErrorText(j, fallback) {
  if (j && j.error != null && j.error !== '') return String(j.error)
  if (j && j.__status) return (fallback || '请求失败') + '（HTTP ' + j.__status + '）'
  return fallback || '请求失败'
}

export function nameList(list) {
  const out = []
  ;(list || []).forEach(function (x) {
    const n = (x && typeof x === 'object') ? txt(x.name) : txt(x)
    if (n) out.push(n)
  })
  return out
}

/* ---------- 参考页同款文本结果表格 ---------- */
export function gridText(cols, rows, footer) {
  const maxW = 48
  const safeCols = (cols || []).map(function (c) { return String(c == null ? '' : c) })
  const safeRows = (rows || []).map(function (r) { return Array.isArray(r) ? r : [] })
  const w = safeCols.map(function (c, i) {
    let m = Math.min(maxW, String(c).length)
    safeRows.forEach(function (r) {
      const v = r[i] == null ? 'NULL' : String(r[i])
      m = Math.max(m, Math.min(maxW, v.length))
    })
    return Math.max(m, 1)
  })
  function line(l, m, r) {
    return l + w.map(function (x) { return new Array(x + 3).join(m) }).join('+') + r
  }
  function pad(s, n) {
    s = String(s)
    if (s.length > n) return n > 1 ? s.slice(0, n - 1) + '…' : s.slice(0, n)
    return s + new Array(n - s.length + 1).join(' ')
  }
  const out = [line('+', '-', '+')]
  out.push('| ' + safeCols.map(function (c, i) { return pad(c, w[i]) }).join(' | ') + ' |')
  out.push(line('+', '-', '+'))
  safeRows.forEach(function (r) {
    out.push('| ' + safeCols.map(function (_, i) {
      const v = r[i]
      return pad(v == null || v === '\\N' ? 'NULL' : v, w[i])
    }).join(' | ') + ' |')
  })
  out.push(line('+', '-', '+'))
  if (footer) out.push(footer)
  return out.join('\n')
}

export function columnsOf(j) {
  return (j && j.columns ? j.columns : []).map(function (c) {
    return typeof c === 'string' ? c : (c && (c.name || c.label)) || ''
  })
}

export function renderResultSet(rs, opts) {
  opts = opts || {}
  const cols = columnsOf(rs)
  const rows = Array.isArray(rs && rs.rows) ? rs.rows : []
  const ms = (rs && typeof rs.elapsed_ms === 'number') ? rs.elapsed_ms : 0
  const msText = ms + ' ms'
  const meta = {
    ms: ms,
    rows: rows.length,
    affected: (rs && rs.affected_rows != null) ? rs.affected_rows : 0,
    cols: cols.length,
    truncated: !!(rs && rs.truncated)
  }
  if (cols.length && rows.length) {
    const shown = rows.slice(0, 100)
    let note = shown.length + ' row' + (shown.length === 1 ? '' : 's') + ' in set (' +
      (ms / 1000).toFixed(3) + ' sec · /api/query ' + msText + ')'
    if (rows.length > shown.length) {
      note += ' · 仅显示前 ' + shown.length + ' 行（共 ' + rows.length + ' 行）'
    }
    if (rs && rs.truncated) note += ' · 结果已截断（后端 max_rows）'
    return { text: gridText(cols, shown, note), meta: meta }
  }
  if (cols.length) {
    return {
      text: 'Empty set (' + (ms / 1000).toFixed(3) + ' sec · /api/query ' + msText + ')',
      meta: meta
    }
  }
  return {
    text: 'Query OK, ' + meta.affected + ' rows affected (' + (ms / 1000).toFixed(3) +
      ' sec · /api/query ' + msText + ')',
    meta: meta
  }
}

/**
 * 把 /api/query 的返回转成终端输出行与汇总元数据。
 * - 多语句（results[]）逐条输出并标注序号，失败时保留成功结果再显示原始错误；
 * - 单条与参考页格式保持一致。
 */
export function formatSqlResponse(j) {
  if (!j) {
    return {
      lines: ['请求失败'],
      meta: { ok: false, ms: 0, rows: 0, affected: 0, statements: 0, truncated: false }
    }
  }
  if (j.ok === false) {
    const lines = []
    const results = Array.isArray(j.results) ? j.results : []
    let ms = typeof j.elapsed_ms === 'number' ? j.elapsed_ms : 0
    let rows = 0
    let affected = 0
    let truncated = !!j.truncated
    results.forEach(function (rs, idx) {
      if (results.length > 1 || (j.total && j.total > 1)) {
        lines.push('-- 结果 ' + (idx + 1) + '/' + (j.total || results.length))
      }
      const r = renderResultSet(rs)
      lines.push(r.text)
      rows += r.meta.rows
      affected += r.meta.affected
      if (!ms && r.meta.ms) ms = r.meta.ms
      truncated = truncated || r.meta.truncated
    })
    lines.push(formatErrorText(j, '请求失败'))
    if (typeof j.failed_index === 'number') {
      lines.push('（第 ' + (j.failed_index + 1) + ' / ' + (j.total || (j.failed_index + 2)) +
        ' 条语句失败；此前成功 ' + (j.executed != null ? j.executed : results.length) + ' 条）')
    }
    return {
      lines: lines,
      meta: {
        ok: false,
        ms: ms,
        rows: rows,
        affected: affected,
        statements: j.total || results.length,
        truncated: truncated,
        failedStatement: typeof j.failed_index === 'number' ? j.failed_index + 1 : 0
      }
    }
  }
  const multi = Array.isArray(j.results)
  const list = multi ? j.results : [j]
  const lines = []
  let rows = 0
  let affected = 0
  let truncated = !!j.truncated
  list.forEach(function (rs, idx) {
    if (multi && list.length > 1) {
      lines.push('-- 结果 ' + (idx + 1) + '/' + (j.total || list.length))
    }
    const r = renderResultSet(rs)
    lines.push(r.text)
    rows += r.meta.rows
    affected += r.meta.affected
    truncated = truncated || r.meta.truncated
  })
  return {
    lines: lines,
    meta: {
      ok: true,
      ms: typeof j.elapsed_ms === 'number' ? j.elapsed_ms : 0,
      rows: rows,
      affected: affected,
      statements: multi ? (j.total || list.length) : 1,
      truncated: truncated
    }
  }
}

/* ---------- 后端请求 ---------- */
export function openSqlSession(name, password) {
  return apiCall('/api/connections/open', {
    method: 'POST',
    body: { name: name, password: password || '' }
  })
}

export function disconnectSqlSession(connectionId) {
  return apiCall('/api/disconnect', { method: 'POST', body: { connection_id: connectionId } })
}

export function querySql(connectionId, sql) {
  return apiCall('/api/query', { method: 'POST', body: { connection_id: connectionId, sql: sql } })
}

export function cancelSqlQuery(connectionId) {
  return apiCall('/api/cancel', { method: 'POST', body: { connection_id: connectionId } })
}

export function fetchMetaSchemas(connectionId) {
  return apiCall('/api/meta/schemas?' + enc({ connection_id: connectionId }))
}

export function fetchMetaTables(connectionId, schema) {
  return apiCall('/api/meta/tables?' + enc({ connection_id: connectionId, schema: schema || '' }))
}

export function fetchMetaColumns(connectionId, schema, table) {
  return apiCall('/api/meta/columns?' + enc({ connection_id: connectionId, schema: schema || '', table: table || '' }))
}

/** 与参考页 sqlResolveDb 一致：非 MySQL/SQLite 后端解析默认 schema/database */
export async function resolveSqlDb(eng, connectionId, currentDb) {
  if (eng === 'sqlite' || eng === 'mysql' || eng === 'mariadb') return currentDb
  try {
    const j = await fetchMetaSchemas(connectionId)
    if (!j || !j.ok) return currentDb
    const names = nameList(j.schemas || j.items || [])
    if (!names.length) return currentDb
    if (currentDb && names.indexOf(currentDb) >= 0) return currentDb
    const pick = names.indexOf('public') >= 0 ? 'public' : (names.indexOf('dbo') >= 0 ? 'dbo' : '')
    if (eng === 'oracle') {
      let found = ''
      for (let i = 0; i < names.length && i < 10; i++) {
        try {
          const tj = await fetchMetaTables(connectionId, names[i])
          if (tj && tj.ok && (tj.tables || tj.items || []).length) { found = names[i]; break }
        } catch (e) {}
      }
      if (found) return found
      if (pick) return pick
      if (!currentDb) return names[0]
      return currentDb
    }
    return pick || names[0]
  } catch (e) {
    return currentDb
  }
}

/* ---------- 粘贴/复制辅助（clipboard 不可用时回退 execCommand） ---------- */
export async function copyToClipboard(text) {
  const s = String(text == null ? '' : text)
  try {
    if (navigator.clipboard && navigator.clipboard.writeText) {
      await navigator.clipboard.writeText(s)
      return true
    }
  } catch (e) {}
  try {
    const ta = document.createElement('textarea')
    ta.value = s
    ta.style.position = 'fixed'
    ta.style.left = '-9999px'
    ta.style.opacity = '0'
    document.body.appendChild(ta)
    ta.select()
    const ok = document.execCommand('copy')
    ta.remove()
    return !!ok
  } catch (e) {
    return false
  }
}

/* ---------- Tab 补全 ---------- */
export const SQL_COMMANDS = [
  'SELECT', 'FROM', 'WHERE', 'ORDER BY', 'GROUP BY', 'HAVING', 'LIMIT', 'OFFSET',
  'INSERT INTO', 'VALUES', 'UPDATE', 'SET', 'DELETE FROM', 'JOIN', 'LEFT JOIN',
  'INNER JOIN', 'ON', 'AS', 'AND', 'OR', 'NOT', 'NULL', 'IS', 'DISTINCT', 'UNION',
  'CREATE TABLE', 'ALTER TABLE', 'DROP TABLE', 'DESC', 'DESCRIBE', 'USE',
  'SHOW TABLES', 'SHOW DATABASES', 'SHOW FULL TABLES', 'STATUS', 'HELP', 'CLEAR',
  'QUIT', 'EXIT', 'RECONNECT'
]

const SQL_BACKSLASH = ['\\dt', '\\l', '\\d', '\\q', '\\c', '\\?']
const SQL_NO_SPACE = ['\\dt', '\\l', '\\q', '\\c', '\\?']

function uniqueSorted(list) {
  const seen = {}
  const out = []
  ;(list || []).forEach(function (x) {
    if (!x) return
    const k = String(x).toLowerCase()
    if (seen[k]) return
    seen[k] = true
    out.push(String(x))
  })
  return out
}

/**
 * 返回 { before, token, candidates, kind }：
 *   before  = 光标前需要被替换掉的 token 之前的部分
 *   token   = 当前正在补全的词
 *   after   = 光标后的剩余文本（通常为空）
 */
export function completeSqlInput(input, ctx, cursor) {
  ctx = ctx || {}
  const val = String(input == null ? '' : input)
  let pos = (typeof cursor === 'number') ? Math.max(0, Math.min(cursor, val.length)) : val.length
  const pre = val.slice(0, pos)
  const after = val.slice(pos)
  const m = pre.match(/(\S*)$/)
  const token = m ? m[1] : ''
  const before = pre.slice(0, pre.length - token.length)
  const lowTok = token.toLowerCase()

  if (token.charAt(0) === '\\') {
    const candidates = SQL_BACKSLASH.filter(function (c) { return c.toLowerCase().indexOf(lowTok) === 0 })
    return { before: before, token: token, after: after, candidates: candidates, kind: 'cmd', noSpace: SQL_NO_SPACE }
  }

  const trimmedBefore = before.replace(/\s+$/, '')
  const words = trimmedBefore ? trimmedBefore.split(/\s+/) : []
  const prev = words.length ? words[words.length - 1].toLowerCase() : ''
  const prev2 = words.length > 1 ? words[words.length - 2].toLowerCase() : ''

  if (prev === 'use') {
    const names = uniqueSorted(ctx.schemas || [])
    return {
      before: before, token: token, after: after,
      candidates: names.filter(function (c) { return c.toLowerCase().indexOf(lowTok) === 0 }),
      kind: 'schema'
    }
  }
  if (prev === 'desc' || prev === 'describe' || prev === 'from' || prev === 'join' ||
      prev === 'into' || prev === 'update' || prev === 'table' || prev === 'truncate' ||
      (prev === 'join' && prev2) || prev === '\\d') {
    const names = uniqueSorted(ctx.tables || [])
    return {
      before: before, token: token, after: after,
      candidates: names.filter(function (c) { return c.toLowerCase().indexOf(lowTok) === 0 }),
      kind: 'table'
    }
  }
  if (!token) {
    return { before: before, token: token, after: after, candidates: [], kind: 'cmd', noSpace: SQL_NO_SPACE }
  }
  const candidates = SQL_COMMANDS.filter(function (c) { return c.toLowerCase().indexOf(lowTok) === 0 })
  return { before: before, token: token, after: after, candidates: candidates, kind: 'cmd', noSpace: SQL_NO_SPACE }
}
