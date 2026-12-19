/**
 * SQLite 设计表方言辅助：索引方法归一化、重建判断、预览 SQL 去 schema 前缀。
 */

/** SQLite 索引只有 BTREE */
export function sqliteCanonicalIndexMethod(method, options) {
  const list = Array.isArray(options) ? options : []
  const raw = String(method == null ? '' : method).trim().toUpperCase()
  if (!raw || raw === 'BTREE' || raw === 'B-TREE') {
    const hit = list.find(x => String(x).toUpperCase() === 'BTREE')
    return hit ? String(hit) : 'BTREE'
  }
  return raw
}

/** SQLite 修改/删除列必须走重建表（后端 /api/alter/table 的 rebuild=true） */
export function sqliteNeedsRebuild(plan) {
  if (!plan) return false
  return !!((plan.modify_columns && plan.modify_columns.length) ||
    (plan.drop_columns && plan.drop_columns.length))
}

/** 去掉预览 SQL 里的 schema 限定（后端口径 "main"."t" -> "t"） */
export function sqliteStripSchema(sql, schema) {
  let s = String(sql == null ? '' : sql)
  const names = new Set()
  if (schema) names.add(String(schema))
  names.add('main')
  names.forEach(nm => {
    const q = '"' + String(nm).replace(/"/g, '""') + '".'
    s = s.split(q).join('')
  })
  return s
}
