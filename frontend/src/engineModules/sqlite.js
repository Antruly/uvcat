/** SQLite 功能模块入口（SQLite 并行开发会话只修改此文件与 components/modules/sqlite/） */
import SqliteTriggers from '../components/modules/sqlite/SqliteTriggers.vue'

const registry = {
  triggers: SqliteTriggers
}

export function getSqliteModule(key) {
  return registry[key] || null
}
