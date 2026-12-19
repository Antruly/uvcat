/** 通用「API Keys」模块的常量与纯函数（权限范围、状态、审计记录格式化、CSV、剪贴板等） */
import { toast } from '../../../../store'

/**
 * 权限分组：键名与 src/db/security_store.cpp::valid_permission 保持一致。
 * 后端 API Key 不允许授予 security:manage（src/server.cpp POST /api/api-keys），
 * 因此可选权限为其余 8 项；分组标题沿用参考页的「数据与查询 / DDL 与对象 / 安全与治理」。
 */
export const PERM_GROUPS = [
  {
    g: '数据与查询',
    items: [
      ['data:real', '读取真实数据'],
      ['data:edit', '编辑数据（插/改/删）']
    ]
  },
  {
    g: 'DDL 与对象',
    items: [
      ['ddl:create', '新建库 / 表 / 视图 / 例程'],
      ['ddl:alter', '改表 / 视图 / 例程 / 触发器 / 事件'],
      ['ddl:drop', '删除表 / 库 / 对象'],
      ['ddl:maintenance', '表维护 ANALYZE / CHECK / OPTIMIZE / VACUUM']
    ]
  },
  {
    g: '安全与治理',
    items: [
      ['mask:manage', '数据脱敏 / 模板 / 隐私模式'],
      ['approval:request', '提交审批']
    ]
  }
]

export const PERMS = PERM_GROUPS.reduce((out, gr) => {
  gr.items.forEach(it => { out.push(it[0]) })
  return out
}, [])

export const ALL_PERM_KEYS = PERMS.slice()

export const PRESET_READONLY = ['data:real']
export const PRESET_READWRITE = ['data:real', 'data:edit']

/** 新建表单的权限预设；自定义由后端默认 / 创建后到详情里配置（默认 data:real） */
export const CREATE_PRESET_PERMS = {
  ro: PRESET_READONLY,
  rw: PRESET_READWRITE,
  custom: ['data:real']
}

export function txt(v) {
  return v == null ? '' : String(v)
}

export function pad2(n) {
  n = Number(n) || 0
  return (n < 10 ? '0' : '') + n
}

export function localDateStr(d) {
  const dt = d instanceof Date ? d : new Date(d)
  if (isNaN(dt.getTime())) return ''
  return dt.getFullYear() + '-' + pad2(dt.getMonth() + 1) + '-' + pad2(dt.getDate())
}

export function fmtDate(ms) {
  const n = Number(ms)
  if (!isFinite(n) || n <= 0) return '—'
  const d = new Date(n)
  if (isNaN(d.getTime())) return '—'
  return localDateStr(d)
}

export function fmtMs(ms) {
  const n = Number(ms)
  if (!isFinite(n) || n <= 0) return '—'
  const d = new Date(n)
  if (isNaN(d.getTime())) return '—'
  return localDateStr(d) + ' ' +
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

/** 审计条目 ts 的本地日期（YYYY-MM-DD），用于「今日调用」统计 */
export function tsDateStr(ts) {
  if (ts === null || ts === undefined || ts === '') return ''
  if (typeof ts === 'number' || /^\d+$/.test(String(ts))) {
    const d = new Date(Number(ts))
    return isNaN(d.getTime()) ? '' : localDateStr(d)
  }
  const s = String(ts)
  const d = new Date(s)
  if (isNaN(d.getTime())) return ''
  return localDateStr(d)
}

export function isExpired(k) {
  const exp = Number(k && k.expires_at_ms)
  return isFinite(exp) && exp > 0 && exp <= Date.now()
}

/** 状态优先级与参考页一致：停用 > 已过期 > 启用 */
export function keyStatus(k) {
  if (k && k.enabled === false) return ['停用', 'n']
  if (isExpired(k)) return ['已过期', 'r']
  return ['启用', 'g']
}

export function normalizeKey(k) {
  k = k || {}
  return {
    name: txt(k.name),
    key_prefix: txt(k.key_prefix),
    enabled: k.enabled !== false,
    permissions: Array.isArray(k.permissions) ? k.permissions.filter(p => typeof p === 'string' && p) : [],
    allowed_connections: Array.isArray(k.allowed_connections)
      ? k.allowed_connections.filter(c => typeof c === 'string' && c)
      : [],
    allowed_schemas: Array.isArray(k.allowed_schemas)
      ? k.allowed_schemas.filter(s => typeof s === 'string' && s)
      : [],
    created_at_ms: Number(k.created_at_ms || 0) || 0,
    expires_at_ms: Number(k.expires_at_ms || 0) || 0,
    rate: k.rate != null ? txt(k.rate) : '',
    rate_limit: k.rate_limit != null ? txt(k.rate_limit) : ''
  }
}

export function parseCsv(s) {
  const out = []
  String(s == null ? '' : s).split(/[,，\n]/).forEach(x => {
    x = x.trim()
    if (x && out.indexOf(x) < 0) out.push(x)
  })
  return out
}

/** 允许连接输入框：空 / * / 全部已连接 表示不限制（后端空数组 = 全部连接） */
export function parseConns(s) {
  const raw = String(s == null ? '' : s).trim()
  if (!raw || raw === '*' || raw === '全部' || raw === '全部已连接') return []
  return parseCsv(raw).filter(x => x !== '*' && x !== '全部' && x !== '全部已连接')
}

/** Schema 输入框：空 / * 表示不限制（后端空数组 = 全部 Schema） */
export function parseSchemas(s) {
  const raw = String(s == null ? '' : s).trim()
  if (!raw || raw === '*') return []
  return parseCsv(raw).filter(x => x !== '*')
}

export function uniqAppend(a, b) {
  (b || []).forEach(x => {
    x = String(x == null ? '' : x).trim()
    if (x && a.indexOf(x) < 0) a.push(x)
  })
  return a
}

export function connsText(k) {
  const arr = Array.isArray(k && k.allowed_connections) ? k.allowed_connections : []
  return arr.length ? arr.join(', ') : '全部已连接'
}

export function schemasText(k) {
  const arr = Array.isArray(k && k.allowed_schemas) ? k.allowed_schemas : []
  return arr.length ? arr.join(', ') : '*'
}

export function rateOf(k) {
  return txt(k && (k.rate || k.rate_limit))
}

export function rateText(k) {
  const r = rateOf(k)
  return r || '—'
}

export function expiryText(k) {
  const exp = Number(k && k.expires_at_ms)
  if (!isFinite(exp) || exp <= 0) return '永不过期'
  return fmtDate(exp)
}

/** 审计记录来源：MCP 调用（mcp_* 动作或 detail 含 tool=/resources/read）否则 REST */
export function usageSource(e) {
  const act = txt(e && e.action)
  const detail = txt(e && e.detail)
  if (act.indexOf('mcp') === 0) return 'MCP'
  if (detail.indexOf('tool=') >= 0 || detail.indexOf('resources/read') >= 0) return 'MCP'
  return 'REST'
}

/** 动作列：把后端审计 action 展示为参考页风格的可读动作，原始 action 放 title */
export function usageAction(e) {
  const act = txt(e && e.action)
  const detail = txt(e && e.detail)
  const toolMatch = detail.match(/tool=([^\s]+)/)
  if (act === 'query') return 'POST /api/query'
  if (act === 'query_multi') return 'POST /api/query'
  if (act === 'query_page') return 'POST /api/query/page'
  if (act === 'mcp_query') return 'tools/call ' + (toolMatch ? toolMatch[1] : 'uvcat_query')
  if (act === 'approval_request') {
    if (toolMatch) return 'tools/call ' + toolMatch[1]
    return 'POST /api/approvals/request'
  }
  if (act === 'guard_blocked') return 'POST /api/query（拦截）'
  if (act === 'api_key_denied') return 'POST /api/query（拒绝）'
  if (act === 'terminal_exec') return 'POST /api/terminal/exec'
  return act || '—'
}

export function usageStatus(e) {
  const ok = !!(e && e.ok)
  if (ok) return { text: '成功', cls: 'g', title: '' }
  const code = txt(e && e.code)
  const err = txt(e && e.error)
  return {
    text: '失败' + (code ? ' · ' + code : ''),
    cls: 'r',
    title: err || code || '请求失败'
  }
}

export function usageSummary(e) {
  const sql = txt(e && e.sql)
  if (sql) return sql
  const detail = txt(e && e.detail)
  if (detail) return detail
  const err = txt(e && e.error)
  return err || '—'
}

export function usageElapsed(e) {
  if (!e || e.elapsed_ms === null || e.elapsed_ms === undefined || e.elapsed_ms === '') return '—'
  return txt(e.elapsed_ms) + ' ms'
}

/** 后端 /api/audit 记录不含来源 IP，缺失时显示 — */
export function usageIp(e) {
  const ip = txt(e && (e.ip || e.client_ip))
  return ip || '—'
}

function csvCell(v) {
  const s = txt(v)
  if (/[",\r\n]/.test(s)) return '"' + s.replace(/"/g, '""') + '"'
  return s
}

export function buildUsageCsv(rows) {
  const header = ['时间', '来源', '动作', '连接', '摘要', '状态', '耗时', 'IP']
  const lines = [header.map(csvCell).join(',')]
  ;(rows || []).forEach(e => {
    const st = usageStatus(e)
    lines.push([
      fmtTs(e && e.ts),
      usageSource(e),
      usageAction(e),
      txt(e && e.connection_id) || '—',
      usageSummary(e),
      st.text + (st.title ? '（' + st.title + '）' : ''),
      usageElapsed(e),
      usageIp(e)
    ].map(csvCell).join(','))
  })
  return lines.join('\r\n') + '\r\n'
}

/** 复制到剪贴板：失败不回显明文内容，仅提示成功/失败 */
export function copyText(text) {
  const val = txt(text)
  function fallback() {
    try {
      const ta = document.createElement('textarea')
      ta.value = val
      ta.style.position = 'fixed'
      ta.style.opacity = '0'
      ta.style.left = '-9999px'
      document.body.appendChild(ta)
      ta.select()
      const ok = document.execCommand('copy')
      ta.remove()
      toast(ok ? '已复制到剪贴板' : '复制失败', ok ? 'i-check' : 'i-x')
    } catch (e) {
      toast('复制失败', 'i-x')
    }
  }
  try {
    if (navigator.clipboard && navigator.clipboard.writeText) {
      navigator.clipboard.writeText(val).then(() => toast('已复制到剪贴板'), fallback)
      return
    }
  } catch (e) {}
  fallback()
}
