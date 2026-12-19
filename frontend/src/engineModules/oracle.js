/** Oracle 数据库功能模块入口（Oracle 并行开发会话只修改此文件与 components/modules/oracle/） */
import OracleDbUsers from '../components/modules/oracle/OracleDbUsers.vue'
import OracleTablespace from '../components/modules/oracle/OracleTablespace.vue'
import OracleTriggers from '../components/modules/oracle/OracleTriggers.vue'

const registry = {
  'db-users': OracleDbUsers,
  tablespace: OracleTablespace,
  triggers: OracleTriggers
}

export function getOracleModule(key) {
  return registry[key] || null
}
