/** 通用「数据字典」模块的常量、数据整形与下载工具（与参考页真实化脚本一致） */
import { txt } from './dictionaryApi'

export const SQL_KINDS = ['mysql', 'mariadb', 'postgres', 'sqlserver', 'oracle', 'sqlite']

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
      columns: Array.isArray(t.columns) ? t.columns : [],
      comment: txt(t.comment)
    })
  })
  const views = Array.isArray(doc.views) ? doc.views : []
  views.forEach(v => {
    v = v || {}
    objects.push({
      name: txt(v.name),
      type: 'VIEW',
      engine: '',
      columns: Array.isArray(v.columns) ? v.columns : [],
      comment: txt(v.comment)
    })
  })
  const fields = []
  objects.forEach(ob => {
    ob.columns.forEach(c => {
      c = c || {}
      fields.push({
        obj: ob.name,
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
