<script setup>
import { ref, reactive, computed, watch, onMounted, onBeforeUnmount } from 'vue'
import { S, ensureOpen, toast } from '../../../store'
import {
  errText, apiErr, isPgConn, copyText,
  fetchEvents, alterEvent
} from './pgEngineApi'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

const connObj = computed(() => {
  if (props.conn && props.conn.id) return props.conn
  const cur = (S.connections || []).find(c => c.id === S.curConnId)
  if (cur) return cur
  return (S.connections || []).find(isPgConn) || null
})
const connName = computed(() => (connObj.value && connObj.value.name) || '未选择连接')
const unsupported = computed(() => !!connObj.value && !isPgConn(connObj.value))

const currentCid = ref('')
const loading = ref(false)
const loadError = ref('')
const errorCode = ref('')
const events = ref([])
const actionError = ref('')
const actionMsg = ref('')
const busyAction = ref('')
const previewEvent = ref(null)
const modal = reactive({ open: false, target: '', error: '', busy: false })

let reqSeq = 0

const schedBadge = computed(() => {
  if (loading.value) return '读取中'
  if (loadError.value) return '不支持'
  return '—'
})
const schedBadgeClass = computed(() => (loading.value || loadError.value) ? 'n' : 'g')

function statusText(r) {
  const s = String((r && r.status) || '').toUpperCase()
  if (s === 'ENABLED' || s === 'ENABLE') return 'ENABLE'
  if (s === 'DISABLED' || s === 'DISABLE') return 'DISABLE'
  return s || '—'
}
function isEnabled(r) {
  return statusText(r) === 'ENABLE'
}
function scheduleText(r) {
  if (!r) return '—'
  if (r.schedule) return String(r.schedule)
  const parts = []
  if (r.execute_at) parts.push('AT ' + r.execute_at)
  if (r.interval_value) parts.push('EVERY ' + r.interval_value + ' ' + (r.interval_field || ''))
  if (r.starts) parts.push("STARTS '" + r.starts + "'")
  if (r.ends) parts.push("ENDS '" + r.ends + "'")
  return parts.join(' ').trim() || '—'
}
function eventDef(r) {
  if (!r) return ''
  return r.ddl || r.body || ''
}
const previewSql = computed(() => (previewEvent.value ? eventDef(previewEvent.value) : ''))

async function load(opts = {}) {
  const seq = ++reqSeq
  const c = connObj.value
  if (!opts.keepMsg) {
    actionError.value = ''
    actionMsg.value = ''
  }
  loadError.value = ''
  errorCode.value = ''
  previewEvent.value = null
  if (!c) {
    events.value = []
    loadError.value = '没有可用的数据库连接'
    currentCid.value = ''
    loading.value = false
    return
  }
  if (!isPgConn(c)) {
    events.value = []
    currentCid.value = ''
    loading.value = false
    return
  }
  loading.value = true
  try {
    const cid = await ensureOpen(c)
    if (seq !== reqSeq) return
    currentCid.value = cid
    const j = await fetchEvents(cid, 'public')
    if (seq !== reqSeq) return
    if (!j || j.ok === false) {
      events.value = []
      errorCode.value = (j && j.code) || ''
      loadError.value = apiErr(j, '读取事件失败')
      return
    }
    events.value = Array.isArray(j.events) ? j.events : []
  } catch (e) {
    if (seq !== reqSeq) return
    events.value = []
    loadError.value = errText(e)
  } finally {
    if (seq === reqSeq) loading.value = false
  }
}

async function toggleScheduler() {
  if (busyAction.value) return
  actionError.value = ''
  actionMsg.value = ''
  busyAction.value = 'scheduler'
  try {
    const cid = await ensureOpen(connObj.value)
    currentCid.value = cid
    const j = await alterEvent(cid, {
      schema: 'public',
      name: 'event_scheduler',
      action: 'ENABLE'
    })
    if (!j || j.ok !== true) throw new Error(apiErr(j, '事件调度器操作失败'))
    actionMsg.value = j.sql && j.sql.length ? '已执行：' + j.sql.join('; ') : '事件调度器操作成功'
  } catch (e) {
    actionError.value = errText(e)
    toast('事件调度器操作失败：' + actionError.value, 'i-x')
  } finally {
    busyAction.value = ''
  }
}

async function toggleEvent(r) {
  if (!r || busyAction.value) return
  actionError.value = ''
  actionMsg.value = ''
  const enable = !isEnabled(r)
  busyAction.value = 'toggle:' + r.name
  try {
    const cid = await ensureOpen(connObj.value)
    currentCid.value = cid
    const j = await alterEvent(cid, {
      schema: 'public',
      name: r.name,
      action: enable ? 'ENABLE' : 'DISABLE'
    })
    if (!j || j.ok !== true) throw new Error(apiErr(j, '修改事件状态失败'))
    actionMsg.value = j.sql && j.sql.length ? '已执行：' + j.sql.join('; ') : '事件状态已更新'
    toast((enable ? '已启用事件：' : '已禁用事件：') + r.name)
    await load({ keepMsg: true })
  } catch (e) {
    actionError.value = errText(e)
    toast('修改事件状态失败：' + actionError.value, 'i-x')
  } finally {
    busyAction.value = ''
  }
}

function viewDef(r) {
  previewEvent.value = r
}

async function copySql(text) {
  if (!text) return
  const ok = await copyText(text)
  if (ok) toast('已复制 SQL')
  else toast('复制失败', 'i-x')
}

function openDelete(r) {
  if (!r) return
  modal.open = true
  modal.target = r.name
  modal.error = ''
  modal.busy = false
}

function closeModal() {
  if (modal.busy) return
  modal.open = false
}

async function confirmDelete() {
  if (modal.busy) return
  modal.busy = true
  modal.error = ''
  try {
    const cid = await ensureOpen(connObj.value)
    currentCid.value = cid
    const j = await alterEvent(cid, { schema: 'public', name: modal.target, action: 'DROP' })
    if (!j || j.ok !== true) throw new Error(apiErr(j, '删除事件失败'))
    modal.open = false
    modal.busy = false
    actionMsg.value = j.sql && j.sql.length ? '已执行：' + j.sql.join('; ') : '事件已删除：' + modal.target
    toast('已删除事件：' + modal.target, 'i-tr')
    await load({ keepMsg: true })
  } catch (e) {
    modal.error = errText(e)
    actionError.value = modal.error
    modal.busy = false
    toast('删除事件失败：' + modal.error, 'i-x')
  }
}

function onKeydown(e) {
  if (e.key === 'Escape' && modal.open) {
    e.stopPropagation()
    closeModal()
  }
}

watch(() => connObj.value && connObj.value.id, (id, old) => {
  if (id !== old) load()
})

onMounted(() => {
  document.addEventListener('keydown', onKeydown, true)
  load()
})
onBeforeUnmount(() => {
  document.removeEventListener('keydown', onKeydown, true)
  reqSeq++
})
</script>

<template>
  <div class="pane active ev-pane" role="tabpanel">
    <div class="pane-body">
      <div v-if="unsupported" class="card">
        <div class="card-h">
          <svg class="ic"><use href="#i-ev"/></svg>
          <span class="bk-ttl">事件</span>
          <span class="muted mono">PostgreSQL 无事件调度器</span>
        </div>
        <div class="card-b">
          <div class="du-empty">
            <svg class="ic"><use href="#i-ev"/></svg>
            <b>当前连接不是 PostgreSQL</b>
            <span>本模块仅实现 PostgreSQL 事件页面，请在顶部切换到 PostgreSQL 连接。</span>
          </div>
        </div>
      </div>

      <template v-else>
        <div class="card ev-sched-card">
          <div class="card-h">
            <svg class="ic"><use href="#i-ev"/></svg>
            <span class="bk-ttl">事件调度器</span>
            <span class="muted mono">event_scheduler · /api/meta/events</span>
            <span class="spacer"></span>
            <span class="badge" :class="schedBadgeClass">{{ schedBadge }}</span>
            <button class="btn ghost ev-sched-btn" type="button" :disabled="busyAction === 'scheduler'" @click="toggleScheduler">
              {{ busyAction === 'scheduler' ? '请求中…' : '开启调度器' }}
            </button>
          </div>
          <div v-if="actionError || actionMsg" class="card-b ev-sched-msg">
            <div v-if="actionError" class="du-error">{{ actionError }}</div>
            <div v-if="actionMsg" class="du-ok">{{ actionMsg }}</div>
          </div>
        </div>

        <div class="card">
          <div class="card-h">
            <svg class="ic"><use href="#i-ev"/></svg>
            <span class="bk-ttl">事件列表</span>
            <span class="spacer"></span>
            <span class="badge g">{{ events.length }} 个</span>
          </div>
          <div class="card-b ev-table-wrap">
            <table class="mini ev-table">
              <thead>
                <tr>
                  <th>事件名</th>
                  <th>调度计划</th>
                  <th>状态</th>
                  <th>上次执行</th>
                  <th>下次执行</th>
                  <th style="text-align:right">操作</th>
                </tr>
              </thead>
              <tbody>
                <tr v-if="loading">
                  <td colspan="6">
                    <div class="du-empty"><span class="spin"></span><span>读取事件中…</span></div>
                  </td>
                </tr>
                <tr v-else-if="loadError">
                  <td colspan="6">
                    <div class="du-empty ev-empty">
                      <svg class="ic"><use href="#i-ev"/></svg>
                      <b>PostgreSQL 不支持事件（EVENT）</b>
                      <span>后端 /api/meta/events 返回 unsupported：</span>
                      <div class="du-error ev-error">{{ loadError }}</div>
                      <span v-if="errorCode" class="mono ev-code">code: {{ errorCode }}</span>
                    </div>
                  </td>
                </tr>
                <tr v-else-if="!events.length">
                  <td colspan="6">
                    <div class="du-empty">
                      <svg class="ic"><use href="#i-ev"/></svg>
                      <b>暂无事件</b>
                      <span>后端 /api/meta/events 返回空列表。</span>
                    </div>
                  </td>
                </tr>
                <template v-else>
                  <tr v-for="r in events" :key="r.name">
                    <td><b class="mono">{{ r.name }}</b></td>
                    <td class="mono ev-sched" :title="scheduleText(r)">{{ scheduleText(r) }}</td>
                    <td>
                      <span class="badge" :class="isEnabled(r) ? 'g' : 'n'">{{ statusText(r) }}</span>
                    </td>
                    <td class="mono dim">{{ r.last_executed || '—' }}</td>
                    <td class="mono dim">{{ r.next || '—' }}</td>
                    <td class="ev-actions">
                      <button class="btn ghost" type="button" :disabled="!!busyAction" @click="toggleEvent(r)">
                        {{ isEnabled(r) ? '禁用' : '启用' }}
                      </button>
                      <button class="btn ghost" type="button" @click="viewDef(r)">查看定义</button>
                      <button class="btn ghost" type="button" @click="openDelete(r)">删除</button>
                    </td>
                  </tr>
                </template>
              </tbody>
            </table>
            <div class="du-note ev-foot-note">
              仅 MySQL / MariaDB 支持事件（EVENT）；事件按定义自动调度执行，修改后由调度器即时生效。
            </div>
            <div v-if="actionError && events.length" class="du-error">{{ actionError }}</div>
            <div v-if="actionMsg && events.length" class="du-ok">{{ actionMsg }}</div>
          </div>
        </div>

        <div v-if="previewEvent" class="card ev-sql-card">
          <div class="card-h">
            <svg class="ic"><use href="#i-copy"/></svg>
            <span class="bk-ttl">事件定义</span>
            <span class="muted mono">事件 · {{ previewEvent.name }}</span>
            <span class="spacer"></span>
            <button class="btn ghost" type="button" :disabled="!previewSql" @click="copySql(previewSql)">
              <svg class="ic"><use href="#i-copy"/></svg>复制
            </button>
          </div>
          <div class="card-b">
            <pre class="bk-cmd mono">{{ previewSql || '—' }}</pre>
          </div>
        </div>
      </template>
    </div>

    <div v-if="modal.open" class="modal-backdrop" @click.self="closeModal">
      <div class="modal" style="width:min(460px,96vw)" role="dialog" aria-modal="true" aria-label="确认删除事件">
        <div class="modal-h">
          <svg class="ic" style="color:var(--danger)"><use href="#i-tr"/></svg>确认删除事件？
          <span class="spacer"></span>
          <button class="icon-btn" type="button" title="关闭" :disabled="modal.busy" @click="closeModal">
            <svg class="ic"><use href="#i-x"/></svg>
          </button>
        </div>
        <div class="modal-b">
          <div>将删除事件 <b class="mono">{{ modal.target }}</b>（DROP EVENT）。删除后无法恢复。</div>
          <div class="du-note">该操作调用 POST /api/alter/event；后端返回的错误会在此原样显示。</div>
          <div v-if="modal.error" class="du-error">{{ modal.error }}</div>
        </div>
        <div class="modal-f">
          <span class="spacer"></span>
          <button class="btn ghost" type="button" :disabled="modal.busy" @click="closeModal">取消</button>
          <button class="btn danger" type="button" :disabled="modal.busy" @click="confirmDelete">
            <svg class="ic"><use href="#i-tr"/></svg>{{ modal.busy ? '删除中…' : '确认删除' }}
          </button>
        </div>
      </div>
    </div>
  </div>
</template>

<style scoped>
.ev-sched-card .card-h { flex-wrap: wrap; row-gap: 6px; }
.ev-sched-btn { margin-left: 8px; }
.ev-sched-msg { padding-top: 10px; padding-bottom: 10px; }
.ev-sched-msg .du-error, .ev-sched-msg .du-ok { margin-top: 0; }
.ev-table-wrap { overflow-x: auto; }
.ev-table { min-width: 760px; }
.ev-table td, .ev-table th { white-space: nowrap; }
.ev-sched { font-size: 11px; max-width: 320px; overflow: hidden; text-overflow: ellipsis; }
.ev-actions { text-align: right; white-space: nowrap; }
.ev-actions .btn { padding: 0 6px; height: 24px; font-size: 11.5px; }
.ev-empty { padding: 20px 12px; }
.ev-error { margin-top: 4px; max-width: 560px; text-align: left; }
.ev-code { font-size: 11px; color: var(--fg-dim); }
.ev-foot-note { font-size: 12px; margin-top: 8px; margin-bottom: 0; }
.ev-sql-card .bk-cmd { margin: 0; }
.du-empty { display: flex; flex-direction: column; align-items: center; justify-content: center; gap: 6px; padding: 26px 12px; color: var(--fg-muted); text-align: center; font-size: 12px; }
.du-empty .ic { width: 26px; height: 26px; color: var(--fg-dim); }
.du-empty b { color: var(--fg); font-size: 12.5px; }
.du-note { font-size: 11.5px; color: var(--fg-dim); line-height: 1.45; margin-bottom: 8px; }
.du-error { margin-top: 8px; padding: 7px 9px; border-radius: var(--r-sm); background: color-mix(in srgb, var(--danger) 12%, transparent); border: 1px solid color-mix(in srgb, var(--danger) 35%, transparent); color: var(--danger); font-size: 12px; white-space: pre-wrap; word-break: break-word; }
.du-ok { margin-top: 8px; padding: 7px 9px; border-radius: var(--r-sm); background: var(--accent-soft); border: 1px solid color-mix(in srgb, var(--accent) 35%, transparent); color: var(--accent); font-size: 12px; white-space: pre-wrap; word-break: break-word; line-height: 1.5; }
.btn.danger { background: var(--danger); color: #fff; border-color: transparent; font-weight: 600; }
.btn.danger:hover { filter: brightness(1.06); }
.btn.danger:disabled { opacity: .45; cursor: not-allowed; }

@media (max-width: 760px) {
  .ev-sched-card .card-h { align-items: flex-start; }
  .ev-sched-btn { width: 100%; margin-left: 0; justify-content: center; }
  .ev-table { min-width: 680px; }
  .ev-actions .btn { height: 28px; }
}
</style>
