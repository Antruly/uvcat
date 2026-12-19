/** SQL Server 数据库功能模块入口（SQL Server 并行开发会话只修改此文件与 components/modules/sqlserver/） */
import SqlServerDbUsers from '../components/modules/sqlserver/SqlServerDbUsers.vue'
import SqlServerTablespace from '../components/modules/sqlserver/SqlServerTablespace.vue'
import SqlServerTriggers from '../components/modules/sqlserver/SqlServerTriggers.vue'

const registry = {
  'db-users': SqlServerDbUsers,
  tablespace: SqlServerTablespace,
  triggers: SqlServerTriggers
}

export function getSqlServerModule(key) {
  return registry[key] || null
}
