import { getMySqlModule } from './mysql'
import { getPgModule } from './pg'
import { getSqlServerModule } from './sqlserver'
import { getOracleModule } from './oracle'
import { getSqliteModule } from './sqlite'
import { getRedisModule } from './redis'
import { getMongoModule } from './mongo'

/** 按数据库引擎分发模块组件；各引擎分支只维护自己的文件，避免并行冲突 */
export function getEngineModule(db, key) {
  const k = String(db || '').toLowerCase()
  if (k === 'mysql' || k === 'mariadb') return getMySqlModule(key)
  if (k === 'postgres' || k === 'postgresql') return getPgModule(key)
  if (k === 'sqlserver' || k === 'mssql') return getSqlServerModule(key)
  if (k === 'oracle') return getOracleModule(key)
  if (k === 'sqlite') return getSqliteModule(key)
  if (k === 'redis') return getRedisModule(key)
  if (k === 'mongo' || k === 'mongodb') return getMongoModule(key)
  return null
}
