/** PostgreSQL 数据库功能模块入口（PostgreSQL 并行开发会话只修改此文件与 components/modules/pg/） */
import PgDbUsers from '../components/modules/pg/PgDbUsers.vue'

const registry = {
  'db-users': PgDbUsers
}

export function getPgModule(key) {
  return registry[key] || null
}
