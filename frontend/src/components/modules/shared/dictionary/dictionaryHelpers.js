/** 通用「数据字典」模块的常量、数据整形与下载/复制工具（与参考页真实化脚本一致） */
import { txt } from './dictionaryApi'

export const SQL_KINDS = ['mysql', 'mariadb', 'postgres', 'postgresql', 'sqlserver', 'mssql', 'oracle', 'sqlite']

export function isSqlConn(c) {
  return !!c && SQL_KINDS.indexOf(String(c.db || '').toLowerCase()) >= 0
}

export function matchText(s, q) {
  return String(s == null ? '' : s).toLowerCase().indexOf(q) >= 0
}

export function objMatches(ob, q) {
  if (!q) return true
  if (matchText(ob.name, q) || matchText(ob.type, q) || matchText(ob.engine, q) || matchText(ob.comment, q)) return true
  for (let i = 0; i < ob.columns.length; i++) {
    const c = ob.columns[i] || {}
    if (matchText(c.name, q) || matchText(c.comment, q) ||
      matchText(c.column_type || c.data_type || c.type || '', q)) return true
  }
  return false
}

export function fieldMatches(f, q) {
  if (!q) return true
  return matchText(f.obj, q) || matchText(f.name, q) || matchText(f.comment, q) || matchText(f.type, q)
}

export function buildData(doc) {
  const objects = []
  const tables = Array.isArray(doc.tables) ? doc.tables : []
  tables.forEach(t => {
    t = t || {}
    objects.push({
      name: txt(t.name),
      type: txt(t.type) || 'BASE TABLE',
      engine: txt(t.engine),
      collation: txt(t.collation),
      columns: Array.isArray(t.columns) ? t.columns : [],
      comment: txt(t.comment),
      columnsError: txt(t.columns_error)
    })
  })
  const views = Array.isArray(doc.views) ? doc.views : []
  views.forEach(v => {
    v = v || {}
    objects.push({
      name: txt(v.name),
      type: 'VIEW',
      engine: '',
      collation: '',
      columns: Array.isArray(v.columns) ? v.columns : [],
      comment: txt(v.comment),
      columnsError: txt(v.columns_error)
    })
  })
  const fields = []
  objects.forEach(ob => {
    ob.columns.forEach(c => {
      c = c || {}
      fields.push({
        obj: ob.name,
        objType: ob.type,
        name: txt(c.name),
        type: txt(c.column_type || c.data_type || c.type || ''),
        nullable: (c.nullable == null ? '' : String(c.nullable)),
        key: txt(c.key),
        def: (c.default == null ? '' : String(c.default)),
        extra: txt(c.extra),
        comment: txt(c.comment)
      })
    })
  })
  return { objects, fields }
}

function pad2(n) {
  return (n < 10 ? '0' : '') + n
}

export function stamp(d) {
  d = d || new Date()
  return d.getFullYear() + pad2(d.getMonth() + 1) + pad2(d.getDate()) + '_' +
    pad2(d.getHours()) + pad2(d.getMinutes()) + pad2(d.getSeconds())
}

export function downloadTextFile(filename, content, mime) {
  const blob = new Blob([content], { type: mime || 'text/plain;charset=utf-8' })
  const url = URL.createObjectURL(blob)
  const a = document.createElement('a')
  a.href = url
  a.download = filename
  a.style.display = 'none'
  document.body.appendChild(a)
  a.click()
  if (a.parentNode) a.parentNode.removeChild(a)
  URL.revokeObjectURL(url)
}

export async function copyToClipboard(text) {
  try {
    if (navigator.clipboard && navigator.clipboard.writeText) {
      await navigator.clipboard.writeText(text)
      return true
    }
  } catch (e) {}
  try {
    const ta = document.createElement('textarea')
    ta.value = text
    ta.setAttribute('readonly', 'readonly')
    ta.style.position = 'fixed'
    ta.style.left = '-9999px'
    ta.style.top = '0'
    document.body.appendChild(ta)
    ta.select()
    const ok = document.execCommand('copy')
    if (ta.parentNode) ta.parentNode.removeChild(ta)
    return ok !== false
  } catch (e) {
    return false
  }
}
