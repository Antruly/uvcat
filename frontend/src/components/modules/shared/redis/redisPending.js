/**
 * 对象树点击 Redis 键 → Redis 工作台定位键的临时信号。
 * redis.vue 的普通 <script> 注册 S.treeSel 监听并写入，setup 中消费。
 */
import { reactive } from 'vue'

export const redisPendingState = reactive({
  token: 0,
  key: '',
  db: '',
  connId: ''
})

export function setRedisPending(key, db, connId) {
  redisPendingState.key = String(key || '')
  redisPendingState.db = db == null ? '' : String(db)
  redisPendingState.connId = String(connId || '')
  redisPendingState.token++
}

export function takeRedisPending(connId) {
  if (!redisPendingState.key) return null
  if (connId && redisPendingState.connId && redisPendingState.connId !== String(connId)) return null
  const out = { key: redisPendingState.key, db: redisPendingState.db }
  redisPendingState.key = ''
  redisPendingState.db = ''
  redisPendingState.connId = ''
  return out
}

export function clearRedisPending() {
  redisPendingState.key = ''
  redisPendingState.db = ''
  redisPendingState.connId = ''
}
