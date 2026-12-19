/** 通用「MCP / Skills」模块的常量与纯函数（格式化、JSON-RPC 配置、结果处理、剪贴板） */
import { toast } from '../../../../store'

export const TYPE_NAME = {
  mysql: 'MySQL', mariadb: 'MariaDB', postgres: 'PostgreSQL', oracle: 'Oracle',
  sqlserver: 'SQL Server', sqlite: 'SQLite', redis: 'Redis', mongo: 'MongoDB'
}
export const ALL_ENGINES = ['mysql', 'mariadb', 'postgres', 'oracle', 'sqlserver', 'sqlite', 'redis', 'mongo']

export function txt(v) {
  return v == null ? '' : String(v)
}

export function pad2(n) {
  n = Number(n) || 0
  return (n < 10 ? '0' : '') + n
}

export function fmtMs(ms) {
  const n = Number(ms)
  if (!isFinite(n) || n <= 0) return '—'
  const d = new Date(n)
  if (isNaN(d.getTime())) return '—'
  return d.getFullYear() + '-' + pad2(d.getMonth() + 1) + '-' + pad2(d.getDate()) + ' ' +
    pad2(d.getHours()) + ':' + pad2(d.getMinutes()) + ':' + pad2(d.getSeconds())
}

export function fmtTs(ts) {
  if (ts === null || ts === undefined || ts === '') return '—'
  if (typeof ts === 'number' || /^\d+$/.test(String(ts))) return fmtMs(ts)
  const s = String(ts)
  const d = new Date(s)
  if (!isNaN(d.getTime())) return fmtMs(d.getTime())
  const d2 = new Date(s.replace(' ', 'T'))
  if (!isNaN(d2.getTime())) return fmtMs(d2.getTime())
  return s
}

export function fmtClock(ts) {
  if (ts === null || ts === undefined || ts === '') return '—'
  let d
  if (typeof ts === 'number' || /^\d+$/.test(String(ts))) d = new Date(Number(ts))
  else {
    const str = String(ts)
    d = new Date(str)
    if (isNaN(d.getTime())) d = new Date(str.replace(' ', 'T'))
  }
  if (isNaN(d.getTime())) return String(ts)
  return pad2(d.getHours()) + ':' + pad2(d.getMinutes()) + ':' + pad2(d.getSeconds())
}

export function cellText(v) {
  if (v === null || v === undefined) return 'NULL'
  if (typeof v === 'object') return JSON.stringify(v)
  return String(v)
}

export function byteSize(text) {
  const s = txt(text)
  try { return new Blob([s]).size } catch (e) { return s.length }
}

export function emptyUploadFields() {
  return { name: '', title: '', desc: '', content: '' }
}

export function buildCfg(key, origin) {
  const o = (typeof origin === 'string' && origin) ? origin : ((typeof location !== 'undefined' && location.origin) ? location.origin : '')
  const k = txt(key).trim()
  const bearer = k ? (k.slice(0, 10) + '…') : 'uvc_your_api_key'
  const obj = {
    mcpServers: {
      uvcat: {
        type: 'http',
        url: o + '/mcp',
        headers: { Authorization: 'Bearer ' + bearer }
      }
    }
  }
  return JSON.stringify(obj, null, 2)
}

/** 按工具 inputSchema 生成真实调用示例参数（供概览「复制调用」使用） */
export function toolExample(tool, conns) {
  const props = (tool && tool.inputSchema && tool.inputSchema.properties && typeof tool.inputSchema.properties === 'object')
    ? tool.inputSchema.properties : {}
  const keys = Object.keys(props)
  const c0 = (Array.isArray(conns) && conns[0]) ? conns[0] : null
  const cid = (c0 && c0.connection_id !== undefined && c0.connection_id !== null) ? String(c0.connection_id) : 'c1'
  const obj = {}
  keys.forEach(k => {
    const p = props[k] || {}
    if (k === 'connection_id') obj[k] = cid
    else if (k === 'sql') obj[k] = 'SELECT 1'
    else if (k === 'table') obj[k] = 'users'
    else if (k === 'schema') obj[k] = 'main'
    else if (k === 'reason') obj[k] = 'example'
    else if (k === 'name') obj[k] = 'uvcat-db-query'
    else if (k === 'uri') obj[k] = 'skill://uvcat-db-query'
    else if (k === 'id') obj[k] = 1
    else if (k === 'include_content') obj[k] = false
    else if (p.type === 'boolean') obj[k] = false
    else if (p.type === 'integer' || p.type === 'number') obj[k] = 0
    else if (p.type === 'array') obj[k] = []
    else if (p.type === 'object') obj[k] = {}
    else obj[k] = ''
  })
  return obj
}

export function buildInitCmd(origin) {
  const o = (typeof origin === 'string' && origin) ? origin : ''
  return 'curl -s -X POST ' + o + '/mcp \\\n' +
    '  -H "Authorization: Bearer uvc_…" -H "Content-Type: application/json" \\\n' +
    '  -d \'{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-03-26","capabilities":{},"clientInfo":{"name":"uvcat-cli","version":"0.1"}}}\''
}

export function buildCliCommands(skillName, connName) {
  const sk = txt(skillName) || 'schema-diff'
  const cn = txt(connName) || 'local-mysql'
  return 'uvcat skills install ' + sk + ' --connection ' + cn + '\n' +
    'uvcat skills list --connection ' + cn + ' --json\n' +
    'uvcat skills export ' + sk + ' -o out/skills/'
}

export function effectiveStructured(o) {
  if (!o) return null
  if (o.structured && typeof o.structured === 'object') return o.structured
  if (o.text) {
    try {
      const pv = JSON.parse(o.text)
      if (pv && typeof pv === 'object' && (Array.isArray(pv.rows) || Array.isArray(pv.columns))) return pv
    } catch (e) {}
  }
  return null
}

export function modalText(text) {
  const raw = txt(text)
  const truncated = raw.length > 20000
  let shown = truncated ? raw.slice(0, 20000) : raw
  if (!shown) shown = '（空）'
  if (truncated) shown += '\n…（已截断，全文共 ' + raw.length + ' 字符）'
  return shown
}

/** 与参考页 copyText 一致：优先 clipboard，不可用时退回 execCommand */
export function copyText(text, okMsg) {
  const val = txt(text)
  const done = okMsg || '已复制到剪贴板'
  function fallback() {
    try {
      const ta = document.createElement('textarea')
      ta.value = val
      ta.style.position = 'fixed'
      ta.style.opacity = '0'
      document.body.appendChild(ta)
      ta.select()
      const ok = document.execCommand('copy')
      ta.remove()
      toast(ok ? done : ('已复制：' + val.slice(0, 40)))
    } catch (e) {
      toast('已复制：' + val.slice(0, 40))
    }
  }
  try {
    if (navigator.clipboard && navigator.clipboard.writeText) {
      navigator.clipboard.writeText(val).then(() => toast(done), fallback)
      return
    }
  } catch (e) {}
  fallback()
}
