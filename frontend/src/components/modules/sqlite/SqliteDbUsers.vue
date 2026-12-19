<script setup>
import { ref, computed, watch, onMounted, onBeforeUnmount } from 'vue'
import { S, ensureOpen } from '../../../store'
import {
  errText, apiErr, isSqliteConn, sqliteConnections, findSqliteConn, fetchUsers
} from './sqliteApi'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

let alive = true
let loadSeq = 0

/* ---------- 连接 ---------- */
const conns = computed(() => sqliteConnections(S.connections || [], props.conn))
const initialConnId = () => {
  if (isSqliteConn(props.conn) && props.conn.id) return props.conn.id
  const cur = (S.connections || []).find(c => c.id === S.curConnId)
  if (isSqliteConn(cur)) return cur.id
  return (conns.value[0] && conns.value[0].id) || ''
}
const selectedConnId = ref(initialConnId())
const curConn = computed(() => findSqliteConn(conns.value, props.conn, selectedConnId.value))
const hasSqliteConn = computed(() => conns.value.length > 0)
const unsupported = computed(() => !!props.conn && !!props.conn.id && !isSqliteConn(props.conn))

/* ---------- 用户列表 ---------- */
const loading = ref(true)
const loaded = ref(false)
const loadError = ref('')
const users = ref([])
const currentCid = ref('')

function normalizeUser(u) {
  if (typeof u === 'string') return { user: u, host: '', plugin: '', privileges: '' }
  const o = u || {}
  return {
    user: String(o.user || o.name || o.username || o.login || ''),
    host: String(o.host || o.address || ''),
    plugin: String(o.plugin || ''),
    privileges: String(o.privileges || '')
  }
}

async function loadUsers() {
  const conn = curConn.value
  if (!conn) {
    loading.value = false
    loaded.value = true
    loadError.value = ''
    users.value = []
    return
  }
  const seq = ++loadSeq
  loading.value = true
  loaded.value = false
  loadError.value = ''
  users.value = []
  try {
    const cid = currentCid.value || await ensureOpen(conn)
    if (!alive || seq !== loadSeq) return
    currentCid.value = cid
    const j = await fetchUsers(cid)
    if (!alive || seq !== loadSeq) return
    loading.value = false
    loaded.value = true
    if (j && j.ok === true) {
      const arr = Array.isArray(j.users) ? j.users
        : (Array.isArray(j.items) ? j.items : [])
      users.value = arr.map(normalizeUser)
      loadError.value = ''
    } else {
      users.value = []
      loadError.value = apiErr(j, '读取用户列表失败')
    }
  } catch (e) {
    if (!alive || seq !== loadSeq) return
    loading.value = false
    loaded.value = true
    users.value = []
    loadError.value = errText(e)
  }
}

function onConnChange(id) {
  if (!id || id === selectedConnId.value) return
  selectedConnId.value = id
  currentCid.value = ''
  loadSeq++
  loading.value = true
  loaded.value = false
  loadError.value = ''
  users.value = []
  loadUsers()
}

watch(() => props.conn && props.conn.id, id => {
  if (!id || id === selectedConnId.value) return
  if (isSqliteConn(props.conn)) onConnChange(id)
})

onMounted(() => {
  if (curConn.value && !unsupported.value) loadUsers()
  else {
    loading.value = false
    loaded.value = true
  }
})

onBeforeUnmount(() => {
  alive = false
  loadSeq++
})
</script>

<template>
  <div class="pane active du-pane sqlite-du-pane" role="tabpanel" id="sqliteDuPane">
    <div class="pane-body">
      <!-- 顶部：标题 + 连接选择（对照参考页 db-users 顶栏） -->
      <div class="card">
        <div class="card-h du-head">
          <svg class="ic"><use href="#i-key"/></svg>
          <span>数据库用户与权限</span>
          <span class="muted mono du-api">/api/meta/users · privileges · grant · /api/user/alter</span>
          <span class="spacer"></span>
          <label class="field du-conn-field">连接
            <select class="inp du-conn-sel" id="sqliteDuConn" :value="selectedConnId"
                    :disabled="!conns.length" @change="onConnChange($event.target.value)">
              <option v-for="c in conns" :key="c.id" :value="c.id">{{ c.name }} · {{ c.db || c.kind || '' }}</option>
            </select>
          </label>
        </div>
      </div>

      <!-- 非 SQLite 连接 -->
      <div v-if="unsupported" class="card">
        <div class="card-h">
          <svg class="ic"><use href="#i-key"/></svg>
          <span>SQLite 用户与权限</span>
          <span class="muted mono">SQLite 用户 / 权限</span>
        </div>
        <div class="card-b">
          <div class="empty du-sqlite-empty">
            <svg class="ic"><use href="#i-db"/></svg>
            <b>当前连接不是 SQLite</b>
            <span>本模块仅实现 SQLite 用户与权限说明页，请在顶部切换到 SQLite 连接。</span>
          </div>
        </div>
      </div>

      <!-- 无 SQLite 连接 -->
      <div v-else-if="!hasSqliteConn" class="card">
        <div class="card-h">
          <svg class="ic"><use href="#i-key"/></svg>
          <span>SQLite 用户与权限</span>
          <span class="muted mono">SQLite 用户 / 权限</span>
        </div>
        <div class="card-b">
          <div class="empty du-sqlite-empty">
            <svg class="ic"><use href="#i-db"/></svg>
            <b>没有可用的 SQLite 连接</b>
            <span>请先在连接管理中创建并打开 SQLite 连接。</span>
          </div>
        </div>
      </div>

      <!-- SQLite 用户与权限（真实 /api/meta/users） -->
      <div v-else class="card" id="sqliteDuCard">
        <div class="card-h">
          <svg class="ic"><use href="#i-key"/></svg>
          <span>SQLite 用户与权限</span>
        </div>
        <div class="card-b">
          <div v-if="loading || !loaded" class="empty du-sqlite-empty" id="sqliteDuLoading">
            <span class="spin"></span><span>读取用户中…</span>
          </div>
          <div v-else-if="loadError" class="du-error" id="sqliteDuErr">{{ loadError }}</div>
          <template v-else-if="!users.length">
            <div class="empty du-sqlite-empty" id="sqliteDuEmpty">
              <svg class="ic"><use href="#i-db"/></svg>
              <b>SQLite 没有用户 / 角色 / 权限体系</b>
              <span>文件型数据库：访问控制由操作系统文件权限决定（/api/meta/users 对该后端返回 unsupported）。</span>
            </div>
            <div class="du-tbl-note" id="sqliteDuNote">建议：用文件系统权限 / 只读挂载控制访问；或改用带账号体系的数据库。</div>
          </template>
          <template v-else>
            <div class="du-tbl-note" id="sqliteDuListNote">GET /api/meta/users 真实返回 {{ users.length }} 个用户（只读展示，不提供创建 / 授权表单）。</div>
            <div class="du-table-wrap" id="sqliteDuList">
              <table class="mini du-users-table">
                <thead>
                  <tr>
                    <th>用户</th>
                    <th>主机</th>
                    <th>认证插件</th>
                    <th>权限</th>
                  </tr>
                </thead>
                <tbody>
                  <tr v-for="(u, i) in users" :key="u.user + '-' + i">
                    <td class="mono"><strong>{{ u.user || '—' }}</strong></td>
                    <td class="mono">{{ u.host || '—' }}</td>
                    <td class="mono">{{ u.plugin || '—' }}</td>
                    <td class="mono du-wrap">{{ u.privileges || '—' }}</td>
                  </tr>
                </tbody>
              </table>
            </div>
          </template>
        </div>
      </div>
    </div>
  </div>
</template>

<style scoped>
.sqlite-du-pane { min-width: 0; }
.du-head { flex-wrap: wrap; row-gap: 6px; }
.du-api { overflow: hidden; text-overflow: ellipsis; white-space: nowrap; max-width: 100%; }
.du-conn-field { flex-direction: row; align-items: center; gap: 6px; margin: 0; white-space: nowrap; }
.du-conn-field select { width: 210px; height: 28px; max-width: 100%; }
.du-sqlite-empty { padding: 26px 12px; text-align: center; }
.du-error { margin-top: 8px; padding: 7px 9px; border-radius: var(--r-sm); background: color-mix(in srgb, var(--danger) 12%, transparent); border: 1px solid color-mix(in srgb, var(--danger) 35%, transparent); color: var(--danger); font-size: 12px; white-space: pre-wrap; word-break: break-word; }
.du-table-wrap { overflow-x: auto; max-width: 100%; -webkit-overflow-scrolling: touch; }
.du-users-table { width: 100%; min-width: 560px; }
.du-wrap { white-space: normal !important; word-break: break-word; }

@media (max-width: 640px) {
  .du-head { align-items: flex-start; }
  .du-conn-field { width: 100%; }
  .du-conn-field select { flex: 1; width: auto; min-width: 0; }
}
</style>
