/** Redis 数据库功能模块入口（Redis 并行开发会话只修改此文件与 components/modules/redis/） */
import RedisDbUsers from '../components/modules/redis/RedisDbUsers.vue'

const registry = {
  'db-users': RedisDbUsers
}

export function getRedisModule(key) {
  return registry[key] || null
}
