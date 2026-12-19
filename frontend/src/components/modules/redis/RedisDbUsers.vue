<script setup>
import { ref, reactive, computed, watch, onMounted, onBeforeUnmount } from 'vue'
import { S, ensureOpen, toast } from '../../../store'
import {
  enc, apiCall, apiErrText, isRedisConn, normalizeRedisUsers,
  parseAclRule, buildRedisSqlPreview,
  REDIS_SWITCH_LABELS, REDIS_CATEGORIES, REDIS_COMMANDS, DEFAULT_CREATE_FORM
} from './redisUsersApi'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

const WRITE_GAP_TITLE = '后端未提供该接口'
const SWITCHES = [
  { field: 'on', label: REDIS_SWITCH_LABELS[0] },
  { field: 'nopass', label: REDIS_SWITCH_LABELS[1] },
  { field: 'resetpass', label: REDIS_SWITCH_LABELS[2] },
  { field: 'all', label: REDIS_SWITCH_LABELS[3] }
]

function errText(e) {
  return (e && e.message != null && e.message !== '') ? String(e.message) : (typeof e === 'string' ? e : '操作失败')
}

/* ---------- 连接 ---------- */
const conns = computed(() => {
  const list = (S.connections || []).filter(isRedisConn)
  if (isRedisConn(props.conn) && !list.some(c => c.id === props.conn.id)) return [props.conn, ...list]
  return list
})
function findConn(id) {
  if (!id) return null
  return conns.value.find(c => c.id === id) ||
    (isRedisConn(props.conn) && props.conn.id === id ? props.conn : null) ||
    (S.connections || []).find(c => c.id === id && isRedisConn(c)) || null
}
const initialConnId = () => {
  if (isRedisConn(props.conn) && props.conn.id) return props.conn.id
  if (conns.value.some(c => c.id === S.curConnId)) return S.curConnId
  return (conns.value[0] && conns.value[0].id) || ''
}
const selectedConnId = ref(initialConnId())
const curConn = computed(() => findConn(selectedConnId.value) || (isRedisConn(props.conn) ? props.conn : null) || conns.value[0] || null)

/* ---------- 状态 ---------- */
let alive = true
let loadSeq = 0

const users = ref([])
const loading = ref(false)
const listError = ref('')
const detailError = ref('')
const selectedName = ref('')

const createForm = reactive(Object.assign({}, DEFAULT_CREATE_FORM))
const draft = reactive(parseAclRule('', ''))

/* ---------- 派生 ---------- */
const sqlPreview = computed(() => buildRedisSqlPreview({
  createForm,
  draft,
  selectedName: selectedName.value
}))

function syncDraft() {
  const u = users.value.find(x => x.name === selectedName.value)
  const next = parseAclRule(u ? (u.rule || u.attributes) : '', u ? u.name : '')
  Object.assign(draft, next)
}

/* ---------- 加载真实接口 ---------- */
async function loadData(opts = {}) {
  const c = curConn.value
  if (!c) {
    users.value = []
    selectedName.value = ''
    listError.value = '未选择 Redis 连接'
    detailError.value = '未选择 Redis 连接'
    syncDraft()
    return
  }
  const seq = ++loadSeq
  loading.value = true
  listError.value = ''
  detailError.value = ''
  try {
    const cid = await ensureOpen(c)
    if (!alive || seq !== loadSeq) return
    const [uR, dR] = await Promise.all([
      apiCall('/api/meta/users?' + enc({ connection_id: cid })),
      apiCall('/api/meta/user_details?' + enc({ connection_id: cid }))
    ])
    if (!alive || seq !== loadSeq) return

    const detailList = (dR && dR.ok !== false && Array.isArray(dR.users)) ? dR.users : []
    if (dR && dR.ok === false) {
      detailError.value = apiErrText(dR, '/api/meta/user_details', '读取 Redis ACL 用户详情失败')
    }

    if (!uR || uR.ok === false) {
      users.value = []
      listError.value = apiErrText(uR, '/api/meta/users', '读取 Redis ACL 用户失败')
      selectedName.value = ''
      syncDraft()
      return
    }
    users.value = normalizeRedisUsers(Array.isArray(uR.users) ? uR.users : [], detailList)
    if (opts.selectName && users.value.some(u => u.name === opts.selectName)) {
      selectedName.value = opts.selectName
    } else if (!users.value.some(u => u.name === selectedName.value)) {
      selectedName.value = users.value.length ? users.value[0].name : ''
    }
    syncDraft()
  } catch (e) {
    if (!alive || seq !== loadSeq) return
    users.value = []
    selectedName.value = ''
    const msg = '打开 Redis 连接失败：' + errText(e)
    listError.value = msg
    detailError.value = msg
    syncDraft()
  } finally {
    if (alive && seq === loadSeq) loading.value = false
  }
}

function refresh() {
  if (loading.value) return
  loadData({ selectName: selectedName.value })
}

watch(selectedName, () => { syncDraft() })
watch(users, () => {
  if (!users.value.some(u => u.name === selectedName.value)) {
    selectedName.value = users.value.length ? users.value[0].name : ''
  }
  syncDraft()
})
watch(selectedConnId, (id, old) => {
  if (!id || id === old) return
  users.value = []
  selectedName.value = ''
  listError.value = ''
  detailError.value = ''
  syncDraft()
  loadData()
})
watch(() => props.conn && props.conn.id, id => {
  if (id && id !== selectedConnId.value && isRedisConn(props.conn)) {
    selectedConnId.value = id
  }
})

function onConnChange(e) {
  const id = e && e.target ? e.target.value : ''
  if (!id || id === selectedConnId.value) return
  selectedConnId.value = id
}

function selectUser(name) {
  selectedName.value = name
}

async function copySql() {
  const text = sqlPreview.value
  try {
    if (navigator.clipboard && navigator.clipboard.writeText) {
      await navigator.clipboard.writeText(text)
      toast('已复制到剪贴板')
      return
    }
  } catch (e) {}
  try {
    const ta = document.createElement('textarea')
    ta.value = text
    ta.style.position = 'fixed'
    ta.style.left = '-9999px'
    document.body.appendChild(ta)
    ta.select()
    const ok = document.execCommand('copy')
    ta.remove()
    if (ok) toast('已复制到剪贴板')
    else toast('复制失败', 'i-x')
  } catch (e) { toast('复制失败', 'i-x') }
}

onMounted(() => { loadData() })
onBeforeUnmount(() => { alive = false })
</script>

<template>
  <div class="pane active du-pane" :data-tab="tab && tab.id">
    <div class="pane-body">
      <div class="card" style="margin-bottom:12px">
        <div class="card-h du-head">
          <svg class="ic"><use href="#i-key"/></svg>
          数据库用户与权限
          <span class="muted mono du-api">/api/meta/users · privileges · grant · /api/user/alter</span>
          <span class="spacer"></span>
          <label class="field du-conn-field" style="flex-direction:row;align-items:center;gap:6px;margin:0">连接
            <select id="duConn" class="inp du-conn-select" :value="selectedConnId" :disabled="loading" @change="onConnChange">
              <option v-for="c in conns" :key="c.id" :value="c.id">{{ c.name }} · {{ c.db }}</option>
            </select>
          </label>
        </div>
      </div>

      <div class="du-grid">
        <div class="card">
          <div class="card-h">
            <svg class="ic"><use href="#i-key"/></svg>
            <span>Redis ACL 用户</span>
            <span class="muted mono">/api/meta/users</span>
            <span class="spacer"></span>
            <button class="btn ghost" type="button" :disabled="loading" title="刷新 Redis ACL 用户" @click="refresh">
              <svg class="ic" :class="{ 'du-rot': loading }"><use href="#i-refresh"/></svg>刷新
            </button>
          </div>
          <div class="card-b">
            <div v-if="loading && !users.length && !listError" class="du-empty">
              <span class="spin"></span><span>正在加载 Redis ACL 用户…</span>
            </div>
            <template v-else>
              <div v-if="listError" class="du-error">{{ listError }}</div>
              <div v-else-if="!users.length" class="du-empty">
                <svg class="ic"><use href="#i-key"/></svg>
                <b>暂无 Redis ACL 用户</b>
                <span>后端 /api/meta/users 返回空列表。</span>
              </div>
              <div class="du-list-wrap">
                <table class="mini">
                  <thead>
                    <tr><th>用户名</th><th>规则摘要</th><th></th></tr>
                  </thead>
                  <tbody>
                    <tr v-for="u in users" :key="u.name" :style="u.name === selectedName ? { background: 'var(--accent-soft)' } : null">
                      <td><span class="mono">{{ u.name }}</span></td>
                      <td><span class="mono dim du-ell" style="font-size:11px" :title="u.rule">{{ u.rule || '—' }}</span></td>
                      <td><button class="btn ghost du-sel" type="button" @click="selectUser(u.name)">详情</button></td>
                    </tr>
                  </tbody>
                </table>
              </div>
            </template>

            <div class="du-sec">
              <div class="du-sec-t">新建</div>
              <div class="du-form">
                <label class="field">用户名
                  <input id="rdName" class="inp" v-model="createForm.name" placeholder="svc_reader">
                </label>
                <label class="field">口令
                  <input class="inp" type="password" v-model="createForm.password" placeholder="••••••">
                </label>
                <label class="field">Keys 模式
                  <input class="inp" v-model="createForm.keys">
                </label>
                <label class="field">命令类别
                  <input class="inp" v-model="createForm.commands">
                </label>
                <button id="duCreate" class="btn run" type="button" disabled :title="WRITE_GAP_TITLE">
                  <svg class="ic"><use href="#i-plus"/></svg>创建用户
                </button>
              </div>
              <div class="du-note">后端未提供该接口：Redis ACL 用户创建 / 写入接口尚未实现，写操作已禁用。</div>
            </div>
          </div>
        </div>

        <div class="card">
          <div class="card-h">
            <svg class="ic"><use href="#i-edit"/></svg>
            <span>ACL 详情 · <span class="mono">{{ selectedName || '—' }}</span></span>
            <span class="muted mono">/api/meta/user_details</span>
          </div>
          <div class="card-b">
            <div v-if="loading && !users.length && !detailError" class="du-empty">
              <span class="spin"></span><span>正在读取 Redis ACL 详情…</span>
            </div>
            <template v-else>
              <div v-if="detailError" class="du-error">{{ detailError }}</div>

              <div class="du-sec">
                <div class="du-sec-t">开关与口令</div>
                <div class="du-checks">
                  <label v-for="s in SWITCHES" :key="s.field" :title="s.label">
                    <input type="checkbox" v-model="draft[s.field]" :disabled="!selectedName">
                    <span>{{ s.label }}</span>
                  </label>
                </div>
              </div>

              <div class="du-sec">
                <div class="du-sec-t">Keys 与新口令</div>
                <div class="du-form">
                  <label class="field">Keys 允许模式
                    <input class="inp" v-model="draft.keys" :disabled="!selectedName">
                  </label>
                  <label class="field">新口令
                    <input class="inp" type="password" v-model="draft.newPassword" placeholder="不修改留空" :disabled="!selectedName">
                  </label>
                </div>
              </div>

              <div class="du-sec">
                <div class="du-sec-t">命令类别（+ 允许 / - 禁止）</div>
                <div class="du-checks">
                  <label v-for="c in REDIS_CATEGORIES" :key="c" :title="c">
                    <input type="checkbox" v-model="draft.categories[c]" :disabled="!selectedName">
                    <span>{{ c }}</span>
                  </label>
                </div>
              </div>

              <div class="du-sec">
                <div class="du-sec-t">单命令（+ 允许 / - 禁止）</div>
                <div class="du-checks">
                  <label v-for="c in REDIS_COMMANDS" :key="c" :title="c">
                    <input type="checkbox" v-model="draft.commands[c]" :disabled="!selectedName">
                    <span>{{ c }}</span>
                  </label>
                </div>
              </div>

              <div class="preview-actions du-actions">
                <button id="duApply" class="btn run" type="button" disabled :title="WRITE_GAP_TITLE">
                  <svg class="ic"><use href="#i-check"/></svg>应用 ACL
                </button>
                <button class="btn ghost" type="button" disabled :title="WRITE_GAP_TITLE + '（断开该用户连接）'">断开该用户连接</button>
                <button class="btn ghost" type="button" disabled :title="WRITE_GAP_TITLE + '（删除用户）'">删除用户</button>
              </div>
              <div class="du-note">后端未提供该接口：应用 ACL / 断开该用户连接 / 删除用户等写操作已禁用。</div>
            </template>
          </div>
        </div>
      </div>

      <div class="card" style="margin-top:12px">
        <div class="card-h">
          <svg class="ic"><use href="#i-copy"/></svg>将执行的 SQL 预览
          <span class="spacer"></span>
          <button class="btn ghost" type="button" @click="copySql">
            <svg class="ic"><use href="#i-copy"/></svg>复制
          </button>
        </div>
        <div class="card-b">
          <pre class="mono du-sql" id="rdSql">{{ sqlPreview }}</pre>
        </div>
      </div>
    </div>
  </div>
</template>

<style scoped>
.du-head { flex-wrap: wrap; row-gap: 6px; }
.du-api { overflow: hidden; text-overflow: ellipsis; white-space: nowrap; max-width: 100%; }
.du-conn-field { flex-direction: row; align-items: center; gap: 6px; margin: 0; white-space: nowrap; }
.du-conn-select { width: 210px; height: 28px; }
.du-grid, .card, .card-b { min-width: 0; }
.du-empty { display: flex; flex-direction: column; align-items: center; justify-content: center; gap: 6px; padding: 26px 12px; color: var(--fg-muted); text-align: center; font-size: 12px; }
.du-empty .ic { width: 26px; height: 26px; color: var(--fg-dim); }
.du-empty b { color: var(--fg); font-size: 12.5px; }
.du-error { margin-bottom: 8px; padding: 7px 9px; border-radius: var(--r-sm); background: color-mix(in srgb, var(--danger) 12%, transparent); border: 1px solid color-mix(in srgb, var(--danger) 35%, transparent); color: var(--danger); font-size: 12px; white-space: pre-wrap; word-break: break-word; }
.du-note { font-size: 11.5px; color: var(--fg-dim); line-height: 1.45; margin-top: 8px; }
.du-list-wrap { overflow-x: auto; max-width: 100%; }
.du-list-wrap .mini { min-width: 360px; }
.du-actions { padding: 12px 0 0; border: 0; }
.du-sql { margin: 0; white-space: pre-wrap; word-break: break-word; overflow-wrap: anywhere; font-size: 12px; color: var(--fg); line-height: 1.55; background: var(--bg); border: 1px solid var(--border-soft); border-radius: 8px; padding: 8px; max-height: 420px; overflow: auto; max-width: 100%; }
.btn:disabled { opacity: .45; cursor: not-allowed; }
.du-rot { animation: du-spin .8s linear infinite; }
@keyframes du-spin { to { transform: rotate(360deg); } }
@media (max-width: 760px) {
  .du-head { align-items: flex-start; }
  .du-conn-field { width: 100%; }
  .du-conn-select { flex: 1; width: auto; min-width: 0; }
  .du-actions .btn { flex: 1 1 auto; justify-content: center; }
}
</style>
