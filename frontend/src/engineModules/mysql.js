/** MySQL / MariaDB 数据库功能模块入口（MySQL 并行开发会话只修改此文件与 components/modules/mysql/） */
import MySqlDbUsers from '../components/modules/mysql/MySqlDbUsers.vue'
import MySqlTablespace from '../components/modules/mysql/MySqlTablespace.vue'
import MySqlEvents from '../components/modules/mysql/MySqlEvents.vue'
import MySqlTriggers from '../components/modules/mysql/MySqlTriggers.vue'

const registry = {
  'db-users': MySqlDbUsers,
  tablespace: MySqlTablespace,
  events: MySqlEvents,
  triggers: MySqlTriggers
}

export function getMySqlModule(key) {
  return registry[key] || null
}
