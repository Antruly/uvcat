/**
 * SQL Server 设计表方言辅助：索引方法归一化 / CREATE INDEX 方法前缀 /
 * 应用后重建判断 / 扩展属性注释 SQL。
 * 与后端 src/db/alter.cpp 的 SQL Server 分支保持语义一致。
 */

/** 把 sys.indexes.type_desc 映射成目录下拉选项写法 */
export function sqlserverCanonicalIndexMethod(method, options) {
  const raw = String(method == null ? '' : method).trim()
  if (!raw) return ''
  const list = Array.isArray(options) ? options : []
  const up = raw.toUpperCase()
  let canon = up
  if (up === 'CLUSTERED COLUMNSTORE' || up === 'NONCLUSTERED COLUMNSTORE') canon = 'COLUMNSTORE'
  const hit = list.find(x => String(x).toUpperCase() === canon)
  return hit ? String(hit) : canon
}

/** CREATE INDEX 的方法前缀（默认 NONCLUSTERED） */
export function sqlserverIndexMethodSQL(method) {
  const m = String(method == null ? '' : method).trim().toUpperCase()
  if (!m) return 'NONCLUSTERED '
  if (m === 'COLUMNSTORE' || m === 'CLUSTERED COLUMNSTORE') return 'CLUSTERED COLUMNSTORE '
  if (m === 'NONCLUSTERED COLUMNSTORE') return 'NONCLUSTERED COLUMNSTORE '
  return m + ' '
}

/** 后端 add_indexes 默认创建 NONCLUSTERED 行存索引；其它方法需要应用后重建 */
export function sqlserverNeedsIndexMethodRebuild(method) {
  const m = String(method == null ? '' : method).trim().toUpperCase()
  if (!m) return false
  return m === 'CLUSTERED' || m === 'COLUMNSTORE' || m === 'CLUSTERED COLUMNSTORE' || m === 'NONCLUSTERED COLUMNSTORE'
}

function nlit(v) {
  return "N'" + String(v == null ? '' : v).replace(/'/g, "''") + "'"
}

/**
 * SQL Server 列注释 SQL（MS_Description 扩展属性）。
 * existedOld 表示初始元数据里该列是否已有非空注释。
 */
export function sqlserverCommentSQL(schema, table, col, comment, existedOld) {
  const text = String(comment == null ? '' : comment)
  const levels = "@level0type = N'SCHEMA', @level0name = " + nlit(schema || 'dbo') +
    ", @level1type = N'TABLE', @level1name = " + nlit(table) +
    ", @level2type = N'COLUMN', @level2name = " + nlit(col)
  if (!text) {
    if (!existedOld) return ''
    return "EXEC sp_dropextendedproperty @name = N'MS_Description', " + levels + ';'
  }
  if (existedOld) {
    return "EXEC sp_updateextendedproperty @name = N'MS_Description', @value = " + nlit(text) + ', ' + levels + ';'
  }
  return "EXEC sp_addextendedproperty @name = N'MS_Description', @value = " + nlit(text) + ', ' + levels + ';'
}
