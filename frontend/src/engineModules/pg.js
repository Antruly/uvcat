/** PostgreSQL 数据库功能模块入口（PostgreSQL 并行开发会话只修改此文件与 components/modules/pg/） */
import PgDbUsers from '../components/modules/pg/PgDbUsers.vue'
import PgTablespace from '../components/modules/pg/PgTablespace.vue'
import PgEvents from '../components/modules/pg/PgEvents.vue'
import PgTriggers from '../components/modules/pg/PgTriggers.vue'

const registry = {
  'db-users': PgDbUsers,
  'tablespace': PgTablespace,
  'events': PgEvents,
  'triggers': PgTriggers
}

export function getPgModule(key) {
  return registry[key] || null
}
