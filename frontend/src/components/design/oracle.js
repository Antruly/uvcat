/**
 * Oracle 设计表方言辅助：索引方法归一化、索引方法重建判断、默认主键命名。
 * 与后端 src/db/alter.cpp 的 Oracle 分支保持语义一致。
 */

/** 把 Oracle 元数据 / 目录里的索引类型映射成下拉选项写法（NORMAL -> BTREE，BITMAP -> BITMAP） */
export function oracleCanonicalIndexMethod(method, options) {
  const raw = String(method == null ? '' : method).trim()
  const list = Array.isArray(options) ? options : []
  const up = raw.toUpperCase()
  let canon = up
  if (!up) canon = 'BTREE'
  else if (up.includes('BITMAP')) canon = 'BITMAP'
  else if (up.includes('NORMAL')) canon = 'BTREE'
  const hit = list.find(x => String(x).toUpperCase() === canon)
  return hit ? String(hit) : canon
}

/** BITMAP 索引需要应用后通过真实查询重建（后端 add_indexes 只创建普通索引） */
export function oracleNeedsIndexMethodRebuild(method) {
  const m = String(method == null ? '' : method).trim().toUpperCase()
  return m === 'BITMAP'
}

/** Oracle 主键约束/索引默认命名：<TABLE>_PK（与 ALL_CONSTRAINTS / ALL_INDEXES 读回一致） */
export function oraclePrimaryName(table) {
  return String(table == null ? '' : table).toUpperCase() + '_PK'
}
