<script setup>
import { ref, reactive, computed, watch, onMounted, onBeforeUnmount } from 'vue'
import { S, ensureOpen, toast } from '../../../store'
import {
  errText, apiErr, formatBytes, isPgConn, copyText, runSql,
  fetchTablespaces, fetchTablespaceMeta, createTablespace,
  pgTablespaceCreateSql, pgTablespaceRowSql,
  pgTablespaceDefaultSql, pgTablespaceDropSql
} from './pgEngineApi'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

const SIZES = ['16', '32', '64', '128', '256', '512']

const connObj = computed(() => {
  if (props.conn && props.conn.id) return props.conn
  const cur = (S.connections || []).find(c => c.id === S.curConnId)
  if (cur) return cur
  return (S.connections || []).find(isPgConn) || null
})
const connName = computed(() => (connObj.value && connObj.value.name) || '未选择连接')
const dbName = computed(() => {
  const c = connObj.value || {}
  return c.dbname || c.database || 'postgres'
})
const unsupported = computed(() => !!connObj.value && !isPgConn(connObj.value))

const rows = ref([])
const source = ref('')
const currentCid = ref('')
const loading = ref(false)
const loadError = ref('')
const actionError = ref('')
const actionMsg = ref('')
const notice = ref('')
const metaWarning = ref('')

const formOpen = ref(false)
const creating = ref(false)
const formError = ref('')
const form = reactive({ name: '', path: '', size: '64', auto: true })
const previewIndex = ref(-1)

const defaultPath = computed(() => '/ssd/pg/' + (String(form.name || '').trim() || 'ts_new'))
const formPath = computed(() => String(form.path || '').trim() || defaultPath.value)

const modal = reactive({ open: false, kind: '', target: '', sql: '', error: '', busy: false })

let reqSeq = 0

function normalizeRow(r, extra) {
  const name = String((r && r.name) || '')
  const size = Number((r && r.size_bytes) || 0)
  const hasUsed = r && r.used_bytes !== undefined && r.used_bytes !== null && r.used_bytes !== ''
  const used = hasUsed ? Number(r.used_bytes) : null
  const pct = hasUsed && size > 0 ? Math.max(0, Math.min(100, Math.round((used / size) * 100))) : null
  const type = (r && r.type) ? String(r.type) : (name === 'pg_global' ? '系统' : '用户')
  const auto = r && typeof r.autoextend === 'boolean' ? (r.autoextend ? '是' : '否') : '—'
  const ex = extra || {}
  const loc = (r && (r.location || r.path || r.file)) || ex.location || ''
  const owner = (r && (r.owner || r.owner_name || r.user)) || ex.owner || ''
  return {
    name,
    type,
    owner: String(owner || ''),
    location: String(loc || ''),
    file: loc ? String(loc) : '—',
    sizeBytes: size,
    sizeText: formatBytes(size),
    usedText: hasUsed ? formatBytes(used) : '—',
    pct,
    auto,
    status: (r && r.status) || '在线',
    raw: r || {}
  }
}

function isBuiltin(r) {
  const n = String((r && r.name) || '')
  return n === 'pg_default' || n === 'pg_global' || n.startsWith('pg_')
}

const previewSql = computed(() => {
  if (formOpen.value) return pgTablespaceCreateSql(form.name, formPath.value, dbName.value)
  if (previewIndex.value >= 0 && rows.value[previewIndex.value]) {
    return pgTablespaceRowSql(rows.value[previewIndex.value].name)
  }
  return ''
})
const sqlTitle = computed(() => {
  if (formOpen.value) return '新建表空间 · 生成的 SQL（PostgreSQL）'
  if (previewIndex.value >= 0 && rows.value[previewIndex.value]) {
    return '表空间 · ' + rows.value[previewIndex.value].name
  }
  return ''
})

async function load(opts = {}) {
  const seq = ++reqSeq
  const c = connObj.value
  if (!opts.keepMsg) {
    actionError.value = ''
    actionMsg.value = ''
    notice.value = ''
  }
  loadError.value = ''
  metaWarning.value = ''
  if (!c) {
    rows.value = []
    loadError.value = '没有可用的数据库连接'
    currentCid.value = ''
    loading.value = false
    return
  }
  if (!isPgConn(c)) {
    rows.value = []
    currentCid.value = ''
    loading.value = false
    return
  }
  loading.value = true
  try {
    const cid = await ensureOpen(c)
    if (seq !== reqSeq) return
    currentCid.value = cid
    const [j, meta] = await Promise.all([
      fetchTablespaces(cid),
      fetchTablespaceMeta(cid)
    ])
    if (seq !== reqSeq) return
    if (!j || j.ok === false) throw new Error(apiErr(j, '读取表空间失败'))
    const infoMap = (meta && meta.map) || {}
    rows.value = (Array.isArray(j.tablespaces) ? j.tablespaces : [])
      .map(r => normalizeRow(r, infoMap[String((r && r.name) || '')]))
    source.value = j.source || ''
    metaWarning.value = meta && meta.error ? ('表空间属主 / 位置读取失败：' + meta.error) : ''
    if (previewIndex.value >= rows.value.length) previewIndex.value = -1
  } catch (e) {
    if (seq !== reqSeq) return
    rows.value = []
    source.value = ''
    metaWarning.value = ''
    loadError.value = errText(e)
  } finally {
    if (seq === reqSeq) loading.value = false
  }
}

function refresh() {
  formError.value = ''
  load()
}

function toggleNew() {
  if (formOpen.value) {
    formOpen.value = false
    formError.value = ''
    return
  }
  formOpen.value = true
  previewIndex.value = -1
  form.name = ''
  form.path = ''
  form.size = '64'
  form.auto = true
  formError.value = ''
  actionError.value = ''
  actionMsg.value = ''
  notice.value = ''
}

function cancelForm() {
  if (creating.value) return
  formOpen.value = false
  formError.value = ''
}

function viewSql(i) {
  formOpen.value = false
  formError.value = ''
  notice.value = ''
  previewIndex.value = i
}

function extendRow(i) {
  formOpen.value = false
  formError.value = ''
  previewIndex.value = i
  notice.value = 'PostgreSQL 表空间不支持 ALTER TABLESPACE … ADD DATAFILE；数据文件扩展需在操作系统 / 存储层完成。下方为表空间检查与参数调整 SQL 预览。'
}

async function copySql(text) {
  if (!text) return
  const ok = await copyText(text)
  if (ok) toast('已复制 SQL')
  else toast('复制失败', 'i-x')
}

function openDefault(i) {
  const r = rows.value[i]
  if (!r) return
  modal.open = true
  modal.kind = 'default'
  modal.target = r.name
  modal.sql = pgTablespaceDefaultSql(dbName.value, r.name)
  modal.error = ''
  modal.busy = false
}

function openDrop(i) {
  const r = rows.value[i]
  if (!r) return
  if (isBuiltin(r)) {
    actionError.value = '系统表空间不可删除：' + r.name
    toast('系统表空间不可删除：' + r.name, 'i-x')
    return
  }
  modal.open = true
  modal.kind = 'drop'
  modal.target = r.name
  modal.sql = pgTablespaceDropSql(r.name)
  modal.error = ''
  modal.busy = false
}

function closeModal() {
  if (modal.busy) return
  modal.open = false
}

async function confirmModal() {
  if (modal.busy) return
  const cid = currentCid.value
  if (!cid) { modal.error = '连接尚未打开'; return }
  modal.busy = true
  modal.error = ''
  const kind = modal.kind
  const target = modal.target
  const sqlText = modal.sql
  try {
    await runSql(cid, sqlText)
    modal.open = false
    modal.busy = false
    await load({ keepMsg: true })
    actionMsg.value = '已执行：' + sqlText
    toast(kind === 'drop' ? '已删除表空间：' + target : '已设为默认表空间：' + target, kind === 'drop' ? 'i-tr' : 'i-check')
  } catch (e) {
    modal.error = errText(e)
    actionError.value = modal.error
    modal.busy = false
    toast('操作失败：' + modal.error, 'i-x')
  }
}

async function doCreate() {
  if (creating.value) return
  formError.value = ''
  actionError.value = ''
  actionMsg.value = ''
  notice.value = ''
  const name = String(form.name || '').trim()
  if (!name) {
    formError.value = '请输入表空间名'
    toast('请输入表空间名', 'i-x')
    return
  }
  if (rows.value.some(r => r.name === name)) {
    formError.value = '表空间已存在：' + name
    toast('表空间已存在：' + name, 'i-x')
    return
  }
  const path = String(form.path || '').trim() || formPath.value
  creating.value = true
  try {
    const cid = await ensureOpen(connObj.value)
    currentCid.value = cid
    const j = await createTablespace(cid, name, path)
    if (!j || j.ok !== true) throw new Error(apiErr(j, '创建表空间失败'))
    actionMsg.value = '已创建表空间：' + name + (j.sql ? '（' + j.sql + '）' : '')
    formOpen.value = false
    form.name = ''
    form.path = ''
    toast('已创建表空间：' + name)
    await load({ keepMsg: true })
    const idx = rows.value.findIndex(r => r.name === name)
    previewIndex.value = idx >= 0 ? idx : -1
  } catch (e) {
    formError.value = errText(e)
    toast('创建表空间失败：' + formError.value, 'i-x')
  } finally {
    creating.value = false
  }
}

function onKeydown(e) {
  if (e.key === 'Escape' && modal.open) {
    e.stopPropagation()
    closeModal()
  }
}

watch(() => connObj.value && connObj.value.id, (id, old) => {
  if (id !== old) {
    formOpen.value = false
    previewIndex.value = -1
    formError.value = ''
    load()
  }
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
  <div class="pane active ts-pane" role="tabpanel">
    <div class="pane-body">
      <div v-if="unsupported" class="card">
        <div class="card-h">
          <svg class="ic"><use href="#i-db"/></svg>
          <span class="bk-ttl">表空间</span>
          <span class="muted mono">PostgreSQL 表空间与数据文件</span>
        </div>
        <div class="card-b">
          <div class="du-empty">
            <svg class="ic"><use href="#i-db"/></svg>
            <b>当前连接不是 PostgreSQL</b>
            <span>本模块仅实现 PostgreSQL 表空间页面，请在顶部切换到 PostgreSQL 连接。</span>
          </div>
        </div>
      </div>

      <template v-else>
        <div class="card">
          <div class="card-h ts-head">
            <svg class="ic"><use href="#i-db"/></svg>
            <span class="bk-ttl">表空间与数据文件</span>
            <span class="muted mono ts-meta">{{ connName }} · PostgreSQL · /api/meta/tablespaces</span>
            <span class="spacer"></span>
            <span class="badge g">在线 {{ rows.length }}</span>
            <button class="btn run" type="button" @click="toggleNew">
              <svg class="ic"><use href="#i-plus-tab"/></svg>新建表空间
            </button>
          </div>

          <div v-if="formOpen" class="card-b ts-form-panel">
            <div class="du-sec-t ts-form-title">新建表空间（PostgreSQL，属于 {{ connName }}）</div>
            <div class="bk-form ts-form-grid">
              <label class="field">表空间名
                <input class="inp" type="text" v-model="form.name" placeholder="例如 ts_report"
                       :disabled="creating" @keyup.enter="doCreate">
              </label>
              <label class="field ts-span2">数据文件路径
                <input class="inp mono" type="text" :value="formPath" :disabled="creating"
                       @input="form.path = $event.target.value">
              </label>
              <label class="field">初始大小
                <select class="inp" v-model="form.size" :disabled="creating">
                  <option v-for="s in SIZES" :key="s" :value="s">{{ s }} MB</option>
                </select>
              </label>
            </div>
            <label class="ur-check">
              <input type="checkbox" v-model="form.auto" :disabled="creating">自动扩展（AUTOEXTEND / FILEGROWTH）
            </label>
            <div class="bk-actions">
              <button class="btn run" type="button" :disabled="creating" @click="doCreate">
                <svg class="ic"><use href="#i-check"/></svg>{{ creating ? '创建中…' : '执行创建' }}
              </button>
              <button class="btn ghost" type="button" :disabled="!previewSql" @click="copySql(previewSql)">
                <svg class="ic"><use href="#i-copy"/></svg>复制 SQL
              </button>
              <button class="btn ghost" type="button" :disabled="creating" @click="cancelForm">取消</button>
            </div>
            <div v-if="formError" class="du-error">{{ formError }}</div>
            <div class="du-note ts-form-note">创建请求发送到 POST /api/create/tablespace；后端不支持时会在上方原样显示返回错误。</div>
          </div>

          <div class="card-b ts-table-wrap">
            <table class="mini ts-table">
              <thead>
                <tr>
                  <th>名称</th>
                  <th>类型</th>
                  <th>文件 / 路径</th>
                  <th>大小</th>
                  <th>已用</th>
                  <th style="width:120px">使用率</th>
                  <th>自动扩展</th>
                  <th>状态</th>
                  <th style="text-align:right">操作</th>
                </tr>
              </thead>
              <tbody>
                <tr v-if="loading && !rows.length">
                  <td colspan="9">
                    <div class="du-empty"><span class="spin"></span><span>读取表空间中…</span></div>
                  </td>
                </tr>
                <tr v-else-if="loadError">
                  <td colspan="9"><div class="du-error">{{ loadError }}</div></td>
                </tr>
                <tr v-else-if="!rows.length">
                  <td colspan="9">
                    <div class="du-empty">
                      <svg class="ic"><use href="#i-db"/></svg>
                      <b>暂无表空间</b>
                      <span>后端 /api/meta/tablespaces 返回空列表。</span>
                    </div>
                  </td>
                </tr>
                <template v-else>
                  <tr v-for="(r, idx) in rows" :key="r.name">
                    <td>
                      <b class="mono">{{ r.name }}</b>
                      <div v-if="r.owner" class="du-cell-sub du-wrap ts-owner">owner {{ r.owner }}</div>
                    </td>
                    <td>
                      <span class="badge" :class="r.type === '系统' ? 'y' : r.type === '临时' ? 'n' : 'g'">{{ r.type }}</span>
                    </td>
                    <td class="mono ts-path" :title="r.file">{{ r.file }}</td>
                    <td class="mono">{{ r.sizeText }}</td>
                    <td class="mono">{{ r.usedText }}</td>
                    <td>
                      <div class="ts-usage">
                        <div class="bar" style="flex:1"><i :style="{ width: (r.pct == null ? 0 : r.pct) + '%' }"></i></div>
                        <span class="dim mono ts-pct">{{ r.pct == null ? '—' : r.pct + '%' }}</span>
                      </div>
                    </td>
                    <td>{{ r.auto }}</td>
                    <td><span class="badge g">{{ r.status }}</span></td>
                    <td class="ts-actions">
                      <button class="btn ghost" type="button" @click="viewSql(idx)">查看 SQL</button>
                      <button class="btn ghost" type="button" @click="extendRow(idx)">扩展…</button>
                      <button class="btn ghost" type="button" @click="openDefault(idx)">设为默认</button>
                      <button class="btn ghost" type="button"
                              :disabled="isBuiltin(r)"
                              :title="isBuiltin(r) ? '系统表空间不可删除' : ''"
                              @click="openDrop(idx)">删除</button>
                    </td>
                  </tr>
                </template>
              </tbody>
            </table>
            <div class="du-note ts-foot-note">
              引擎：PostgreSQL · 新建 / 扩展数据文件会自动生成对应方言的 SQL 并在下方预览；「删除」会先弹二次确认。
            </div>
            <div v-if="source" class="du-note ts-source">数据来源：{{ source }}</div>
            <div v-if="metaWarning" class="du-warn">{{ metaWarning }}</div>
            <div v-if="notice" class="du-warn">{{ notice }}</div>
            <div v-if="actionMsg" class="du-ok">{{ actionMsg }}</div>
            <div v-if="actionError" class="du-error">{{ actionError }}</div>
          </div>
        </div>

        <div v-if="previewSql" class="card ts-sql-card">
          <div class="card-h">
            <svg class="ic"><use href="#i-copy"/></svg>
            <span class="bk-ttl">SQL 预览</span>
            <span class="muted mono">{{ sqlTitle }}</span>
            <span class="spacer"></span>
            <button class="btn ghost" type="button" @click="copySql(previewSql)">
              <svg class="ic"><use href="#i-copy"/></svg>复制 SQL
            </button>
          </div>
          <div class="card-b">
            <pre class="bk-cmd mono" id="tsSql">{{ previewSql }}</pre>
          </div>
        </div>
      </template>
    </div>

    <div v-if="modal.open" class="modal-backdrop" @click.self="closeModal">
      <div class="modal" style="width:min(520px,96vw)" role="dialog" aria-modal="true"
           :aria-label="modal.kind === 'drop' ? '确认删除表空间' : '确认设为默认表空间'">
        <div class="modal-h">
          <svg class="ic" :style="modal.kind === 'drop' ? 'color:var(--danger)' : ''"><use :href="modal.kind === 'drop' ? '#i-tr' : '#i-db'"/></svg>
          {{ modal.kind === 'drop' ? '确认删除表空间？' : '确认设为默认表空间？' }}
          <span class="spacer"></span>
          <button class="icon-btn" type="button" title="关闭" :disabled="modal.busy" @click="closeModal">
            <svg class="ic"><use href="#i-x"/></svg>
          </button>
        </div>
        <div class="modal-b">
          <div v-if="modal.kind === 'drop'">
            将删除表空间 <b class="mono">{{ modal.target }}</b>（DROP TABLESPACE）。删除后无法恢复。
          </div>
          <div v-else>
            将把数据库 <b class="mono">{{ dbName }}</b> 的默认表空间设置为 <b class="mono">{{ modal.target }}</b>。
          </div>
          <pre class="bk-cmd mono ts-modal-sql">{{ modal.sql }}</pre>
          <div class="du-note">该操作通过真实 SQL 执行；后端返回的错误会在此原样显示。</div>
          <div v-if="modal.error" class="du-error">{{ modal.error }}</div>
        </div>
        <div class="modal-f">
          <span class="spacer"></span>
          <button class="btn ghost" type="button" :disabled="modal.busy" @click="closeModal">取消</button>
          <button class="btn" :class="modal.kind === 'drop' ? 'danger' : 'run'" type="button"
                  :disabled="modal.busy" @click="confirmModal">
            <svg class="ic"><use :href="modal.kind === 'drop' ? '#i-tr' : '#i-check'"/></svg>
            {{ modal.busy ? '执行中…' : (modal.kind === 'drop' ? '确认删除' : '确认执行') }}
          </button>
        </div>
      </div>
    </div>
  </div>
</template>

<style scoped>
.ts-head { flex-wrap: wrap; row-gap: 6px; }
.ts-meta { overflow: hidden; text-overflow: ellipsis; white-space: nowrap; max-width: 100%; }
.ts-form-panel { border-bottom: 1px solid var(--border-soft); background: color-mix(in srgb, var(--accent) 4%, transparent); }
.ts-form-title { margin-bottom: 8px; }
.ts-form-grid { grid-template-columns: repeat(4, minmax(0, 1fr)); align-items: end; }
.ts-form-grid .ts-span2 { grid-column: span 2; }
.ts-form-note { margin-top: 8px; margin-bottom: 0; }
.ts-table-wrap { overflow-x: auto; }
.ts-table { min-width: 760px; }
.ts-table td, .ts-table th { white-space: nowrap; padding-left: 5px; padding-right: 5px; }
.ts-table .ts-path { max-width: 150px; overflow: hidden; text-overflow: ellipsis; }
.du-cell-sub { font-size: 11px; color: var(--fg-dim); line-height: 1.35; margin-top: 2px; max-width: 240px; }
.ts-owner { font-size: 10.5px; }
.ts-usage { display: flex; align-items: center; gap: 6px; }
.ts-pct { font-size: 10.5px; }
.ts-actions { text-align: right; white-space: nowrap; }
.ts-actions .btn { padding: 0 5px; height: 24px; font-size: 11px; }
.ts-actions .btn:disabled { opacity: .4; cursor: not-allowed; }
.ts-foot-note { font-size: 12px; margin-top: 8px; margin-bottom: 0; }
.ts-source { font-size: 11px; margin-top: 4px; margin-bottom: 0; }
.ts-sql-card .bk-cmd { margin: 0; }
.ts-modal-sql { margin: 0; }
.du-sec-t { font: 600 11px var(--font-mono); letter-spacing: .02em; color: var(--fg-dim); margin-bottom: 7px; }
.du-empty { display: flex; flex-direction: column; align-items: center; justify-content: center; gap: 6px; padding: 26px 12px; color: var(--fg-muted); text-align: center; font-size: 12px; }
.du-empty .ic { width: 26px; height: 26px; color: var(--fg-dim); }
.du-empty b { color: var(--fg); font-size: 12.5px; }
.du-note { font-size: 11.5px; color: var(--fg-dim); line-height: 1.45; margin-bottom: 8px; }
.du-error { margin-top: 8px; padding: 7px 9px; border-radius: var(--r-sm); background: color-mix(in srgb, var(--danger) 12%, transparent); border: 1px solid color-mix(in srgb, var(--danger) 35%, transparent); color: var(--danger); font-size: 12px; white-space: pre-wrap; word-break: break-word; }
.du-ok { margin-top: 8px; padding: 7px 9px; border-radius: var(--r-sm); background: var(--accent-soft); border: 1px solid color-mix(in srgb, var(--accent) 35%, transparent); color: var(--accent); font-size: 12px; white-space: pre-wrap; word-break: break-word; line-height: 1.5; }
.du-warn { margin-top: 8px; padding: 7px 9px; border-radius: var(--r-sm); background: color-mix(in srgb, var(--warn) 12%, transparent); border: 1px solid color-mix(in srgb, var(--warn) 35%, transparent); color: var(--warn); font-size: 12px; white-space: pre-wrap; word-break: break-word; }
.btn.danger { background: var(--danger); color: #fff; border-color: transparent; font-weight: 600; }
.btn.danger:hover { filter: brightness(1.06); }
.btn.danger:disabled { opacity: .45; cursor: not-allowed; }

@media (max-width: 900px) {
  .ts-form-grid { grid-template-columns: repeat(2, minmax(0, 1fr)); }
  .ts-form-grid .ts-span2 { grid-column: 1 / -1; }
}
@media (max-width: 640px) {
  .ts-head { align-items: flex-start; }
  .ts-form-grid { grid-template-columns: 1fr; }
  .ts-form-grid .ts-span2 { grid-column: auto; }
  .ts-head .btn.run { width: 100%; justify-content: center; }
  .ts-actions .btn { height: 28px; }
  .ts-table { min-width: 760px; }
}
</style>
