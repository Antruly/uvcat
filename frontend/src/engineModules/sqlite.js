/** SQLite 功能模块入口（SQLite 并行开发会话只修改此文件与 components/modules/sqlite/） */
import { DB_CAPS } from '../store'
import SqliteDbUsers from '../components/modules/sqlite/SqliteDbUsers.vue'
import SqliteTriggers from '../components/modules/sqlite/SqliteTriggers.vue'

const registry = {
  'db-users': SqliteDbUsers,
  triggers: SqliteTriggers
}

/* 公共 store.js 不在 SQLite 分支可改范围；这里只补齐 SQLite 能力面板的 db-users 入口，
   使「数据库用户」可点击并进入 SqliteDbUsers，而不是落到占位页。 */
const sqliteCaps = DB_CAPS && DB_CAPS.sqlite
if (Array.isArray(sqliteCaps) && !sqliteCaps.includes('db-users')) {
  const at = sqliteCaps.indexOf('triggers')
  if (at >= 0) sqliteCaps.splice(at, 0, 'db-users')
  else sqliteCaps.push('db-users')
}

export function getSqliteModule(key) {
  return registry[key] || null
}
