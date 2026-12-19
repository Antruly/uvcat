/** SQLite 功能模块入口（SQLite 并行开发会话只修改此文件与 components/modules/sqlite/） */
import SqliteDbUsers from '../components/modules/sqlite/SqliteDbUsers.vue'
import SqliteTriggers from '../components/modules/sqlite/SqliteTriggers.vue'

const registry = {
  'db-users': SqliteDbUsers,
  triggers: SqliteTriggers
}

/* SQLite 能力面板沿用参考页 DB_CAPS.sqlite（不含 db-users），不在此追加卡片；
   SqliteDbUsers 仅保留模块注册，供能力表放开时直接复用。 */

export function getSqliteModule(key) {
  return registry[key] || null
}
