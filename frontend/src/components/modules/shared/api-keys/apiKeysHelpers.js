/** 通用「API Keys」模块的常量与纯函数（格式化、权限范围、剪贴板等） */
import { toast } from '../../../../store'

export const PERMS = [
  ['data:real', '读取真实数据'],
  ['data:edit', '编辑数据'],
  ['ddl:create', '新建对象'],
  ['ddl:alter', '修改对象'],
  ['ddl:drop', '删除对象'],
  ['ddl:maintenance', '表维护'],
  ['mask:manage', '管理脱敏'],
  ['approval:request', '提交审批']
]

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

export function isExpired(k) {
  const exp = Number(k && k.expires_at_ms)
  return isFinite(exp) && exp > 0 && exp <= Date.now()
}

export function keyStatus(k) {
  if (isExpired(k)) return ['已过期', 'r']
  if (!k.enabled) return ['停用', 'n']
  return ['启用', 'g']
}

export function parseCsv(s) {
  const out = []
  String(s == null ? '' : s).split(/[,，]/).forEach(x => {
    x = x.trim()
    if (x && out.indexOf(x) < 0) out.push(x)
  })
  return out
}

export function uniqAppend(a, b) {
  (b || []).forEach(x => {
    x = String(x == null ? '' : x).trim()
    if (x && a.indexOf(x) < 0) a.push(x)
  })
  return a
}

/** 与参考页 copyText 一致：优先 clipboard，不可用时退回 execCommand */
export function copyText(text) {
  const val = txt(text)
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
      toast(ok ? '已复制到剪贴板' : ('已复制：' + val.slice(0, 40)))
    } catch (e) {
      toast('已复制：' + val.slice(0, 40))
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
