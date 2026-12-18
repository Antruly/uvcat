/** MySQL / MariaDB 数据库功能模块入口（MySQL 并行开发会话只修改此文件与 components/modules/mysql/） */
import MySqlDbUsers from '../components/modules/mysql/MySqlDbUsers.vue'

const registry = {
  'db-users': MySqlDbUsers
}

export function getMySqlModule(key) {
  return registry[key] || null
}
