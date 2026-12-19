/** MongoDB 数据库功能模块入口（MongoDB 并行开发会话只修改此文件与 components/modules/mongo/） */
import MongoDbUsers from '../components/modules/mongo/MongoDbUsers.vue'

const registry = {
  'db-users': MongoDbUsers
}

export function getMongoModule(key) {
  return registry[key] || null
}
