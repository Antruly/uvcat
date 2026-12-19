<script setup>
import { ref, reactive, computed, watch, onMounted, onBeforeUnmount } from 'vue'
import { S, ensureOpen, toast } from '../../../store'
import {
  errText, apiErr, isOracleConn, oracleConnections, findOracleConn, upperName, copyText,
  querySql, fetchTablespaces, createTablespace, normalizeTablespace, isOracleSystemTablespace,
  fetchOracleTablespaceMeta, oracleTablespaceCreateSql, oracleTablespaceRowSql,
  oracleTablespaceExtendSql, oracleTablespaceDefaultSql, oracleTablespaceDropSql
} from './oracleApi'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

const SIZES = ['16', '32', '64', '128', '256', '512']
const EXT_SIZES = ['64', '128', '256', '512', '1024']

/* ---------- 连接 ---------- */
const conns = computed(() => oracleConnections(S.connections || [], props.conn))
const initialConnId = () => {
  if (isOracleConn(props.conn) && props.conn.id) return props.conn.id
  const cur = (S.connections || []).find(c => c.id === S.curConnId)
  if (isOracleConn(cur)) return cur.id
  return (conns.value[0] && conns.value[0].id) || ''
}
const selectedConnId = ref(initialConnId())
const curConn = computed(() => findOracleConn(conns.value, props.conn, selectedConnId.value))
const connName = computed(() => (curConn.value && curConn.value.name) || '未选择连接')
const unsupported = computed(() => !!curConn.value && !isOracleConn(curConn.value))

/* ---------- 状态 ---------- */
let alive = true
let loadSeq = 0

const rows = ref([])
const source = ref('')
const currentCid = ref('')
const loading = ref(false)
const loadError = ref('')
const metaWarn = ref('')
const actionError = ref('')
const actionMsg = ref('')
const notice = ref('')

const formOpen = ref(false)
const creating = ref(false)
const formError = ref('')
const form = reactive({ name: '', path: '', size: '64', auto: true })
const previewIndex = ref(-1)

const extModal = reactive({ open: false, rowName: '', path: '', size: '256', error: '', busy: false })
const modal = reactive({ open: false, kind: '', target: '', sql: '', error: '', busy: false })

function defaultPath(name) {
  const nm = String(name || '').trim() || 'ts_new'
  return '/opt/oracle/oradata/ORCL/' + nm + '.dbf'
}
function extDefaultPath(name) {
  const nm = String(name || '').trim().toLowerCase() || 'ts_new'
  return '/opt/oracle/oradata/ORCL/' + nm + '02.dbf'
}
const formDefaultPath = computed(() => defaultPath(form.name))
const formPath = computed(() => String(form.path || '').trim() || formDefaultPath.value)

const previewSql = computed(() => {
  if (formOpen.value) {
    const nm = String(form.name || '').trim() || 'ts_new'
    return oracleTablespaceCreateSql(nm, formPath.value, form.size, form.auto)
  }
  if (previewIndex.value >= 0 && rows.value[previewIndex.value]) {
    return oracleTablespaceRowSql(rows.value[previewIndex.value].name)
  }
  return ''
})
const previewTitle = computed(() => {
  if (formOpen.value) return '新建表空间 · 生成的 SQL（Oracle）'
  if (previewIndex.value >= 0 && rows.value[previewIndex.value]) {
    return '表空间 · ' + rows.value[previewIndex.value].name
  }
  return ''
})

const extPath = computed(() => String(extModal.path || '').trim() || extDefaultPath(extModal.rowName))
const extSql = computed(() => extModal.open && extModal.rowName
  ? oracleTablespaceExtendSql(extModal.rowName, extPath.value, extModal.size)
  : '')
const dropSqlPreview = computed(() => (modal.kind === 'drop' && modal.target)
  ? oracleTablespaceDropSql(modal.target)
  : oracleTablespaceDefaultSql(modal.target))

/* ---------- 加载 ---------- */
async function load(opts = {}) {
  const seq = ++loadSeq
  const c = curConn.value
  if (!opts.keepMsg) {
    actionError.value = ''
    actionMsg.value = ''
    notice.value = ''
  }
  loadError.value = ''
  metaWarn.value = ''
  if (!c) {
    rows.value = []
    source.value = ''
    currentCid.value = ''
    loadError.value = '没有可用的数据库连接'
    loading.value = false
    return
  }
  if (!isOracleConn(c)) {
    rows.value = []
    source.value = ''
    currentCid.value = ''
    loading.value = false
    return
  }
  loading.value = true
  try {
    const cid = await ensureOpen(c)
    if (!alive || seq !== loadSeq) return
    currentCid.value = cid
    const [j, meta] = await Promise.all([
      fetchTablespaces(cid),
      fetchOracleTablespaceMeta(cid)
    ])
    if (!alive || seq !== loadSeq) return
    if (!j || j.ok === false) {
      rows.value = []
      source.value = ''
      loadError.value = apiErr(j, '读取表空间列表失败')
      return
    }
    const map = (meta && meta.map) || {}
    rows.value = (Array.isArray(j.tablespaces) ? j.tablespaces : [])
      .map(r => normalizeTablespace(r, map[upperName(r && r.name)]))
    source.value = String(j.source || '')
    metaWarn.value = meta && meta.error ? ('表空间文件 / 状态读取失败：' + meta.error) : ''
    if (previewIndex.value >= rows.value.length) previewIndex.value = -1
  } catch (e) {
    if (!alive || seq !== loadSeq) return
    rows.value = []
    source.value = ''
    metaWarn.value = ''
    loadError.value = errText(e)
  } finally {
    if (alive && seq === loadSeq) loading.value = false
  }
}

function refresh() {
  if (loading.value || creating.value || extModal.busy || modal.busy) return
  formError.value = ''
  actionError.value = ''
  actionMsg.value = ''
  notice.value = ''
  load({ keepMsg: true })
}

function onConnChange(ev) {
  const id = ev && ev.target ? ev.target.value : ''
  if (!id || id === selectedConnId.value) return
  selectedConnId.value = id
}

watch(selectedConnId, (id, old) => {
  if (!id || id === old) return
  formOpen.value = false
  formError.value = ''
  previewIndex.value = -1
  extModal.open = false
  modal.open = false
  rows.value = []
  source.value = ''
  metaWarn.value = ''
  actionError.value = ''
  actionMsg.value = ''
  notice.value = ''
  load()
})

watch(() => props.conn && props.conn.id, id => {
  if (id && isOracleConn(props.conn) && id !== selectedConnId.value) selectedConnId.value = id
})

/* ---------- 新建表空间 ---------- */
function toggleNew() {
  if (creating.value) return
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
  if (rows.value.some(r => upperName(r.name) === upperName(name))) {
    formError.value = '表空间已存在：' + name
    toast('表空间已存在：' + name, 'i-x')
    return
  }
  const path = formPath.value
  const c = curConn.value
  if (!c) { formError.value = '未选择 Oracle 连接'; return }
  creating.value = true
  try {
    const cid = currentCid.value || await ensureOpen(c)
    currentCid.value = cid
    const j = await createTablespace(cid, name, path)
    if (!alive) return
    if (!j || j.ok !== true) throw new Error(apiErr(j, '创建表空间失败'))
    actionMsg.value = '已创建表空间：' + name + (j.sql ? '（' + j.sql + '）' : '')
    formOpen.value = false
    form.name = ''
    form.path = ''
    toast('已创建表空间：' + name)
    await load({ keepMsg: true })
    const idx = rows.value.findIndex(r => upperName(r.name) === upperName(name))
    previewIndex.value = idx >= 0 ? idx : -1
  } catch (e) {
    if (!alive) return
    formError.value = errText(e)
    toast('创建表空间失败：' + formError.value, 'i-x')
  } finally {
    if (alive) creating.value = false
  }
}

/* ---------- 行操作 ---------- */
function viewSql(i) {
  formOpen.value = false
  formError.value = ''
  notice.value = ''
  previewIndex.value = i
}

function extendRow(i) {
  const r = rows.value[i]
  if (!r) return
  formOpen.value = false
  formError.value = ''
  previewIndex.value = i
  actionError.value = ''
  notice.value = ''
  extModal.rowName = r.name
  extModal.path = extDefaultPath(r.name)
  extModal.size = '256'
  extModal.error = ''
  extModal.busy = false
  extModal.open = true
}

function closeExtend() {
  if (extModal.busy) return
  extModal.open = false
  extModal.error = ''
}

async function confirmExtend() {
  if (extModal.busy) return
  const c = curConn.value
  if (!c) { extModal.error = '未选择 Oracle 连接'; return }
  const path = extPath.value
  if (!path) { extModal.error = '数据文件路径不能为空'; return }
  const sqlText = extSql.value
  extModal.busy = true
  extModal.error = ''
  actionError.value = ''
  notice.value = ''
  try {
    const cid = currentCid.value || await ensureOpen(c)
    currentCid.value = cid
    const j = await querySql(cid, sqlText)
    if (!alive) return
    if (!j || j.ok === false) {
      extModal.error = apiErr(j, '扩展表空间失败')
      actionError.value = extModal.error
      toast('扩展表空间失败：' + extModal.error, 'i-x')
      return
    }
    const target = extModal.rowName
    actionMsg.value = '已执行：' + sqlText
    extModal.open = false
    extModal.busy = false
    toast('已扩展表空间：' + target)
    await load({ keepMsg: true })
  } catch (e) {
    if (!alive) return
    extModal.error = errText(e)
    actionError.value = extModal.error
    toast('扩展表空间失败：' + extModal.error, 'i-x')
  } finally {
    if (alive) extModal.busy = false
  }
}

function openDefault(i) {
  const r = rows.value[i]
  if (!r) return
  modal.open = true
  modal.kind = 'default'
  modal.target = r.name
  modal.sql = oracleTablespaceDefaultSql(r.name)
  modal.error = ''
  modal.busy = false
}

function openDrop(i) {
  const r = rows.value[i]
  if (!r) return
  if (isOracleSystemTablespace(r)) {
    actionError.value = '系统表空间不可删除：' + r.name
    toast('系统表空间不可删除：' + r.name, 'i-x')
    return
  }
  modal.open = true
  modal.kind = 'drop'
  modal.target = r.name
  modal.sql = oracleTablespaceDropSql(r.name)
  modal.error = ''
  modal.busy = false
}

function closeModal() {
  if (modal.busy) return
  modal.open = false
  modal.error = ''
}

async function confirmModal() {
  if (modal.busy) return
  const c = curConn.value
  if (!c) { modal.error = '未选择 Oracle 连接'; return }
  const kind = modal.kind
  const target = modal.target
  const sqlText = modal.sql
  modal.busy = true
  modal.error = ''
  actionError.value = ''
  notice.value = ''
  try {
    const cid = currentCid.value || await ensureOpen(c)
    currentCid.value = cid
    const j = await querySql(cid, sqlText)
    if (!alive) return
    if (!j || j.ok === false) {
      modal.error = apiErr(j, kind === 'drop' ? '删除表空间失败' : '设为默认表空间失败')
      actionError.value = modal.error
      toast('操作失败：' + modal.error, 'i-x')
      return
    }
    modal.open = false
    modal.busy = false
    actionMsg.value = '已执行：' + sqlText
    toast(kind === 'drop' ? '已删除表空间：' + target : '已设为默认表空间：' + target,
      kind === 'drop' ? 'i-tr' : 'i-check')
    if (kind === 'drop') previewIndex.value = -1
    await load({ keepMsg: true })
  } catch (e) {
    if (!alive) return
    modal.error = errText(e)
    actionError.value = modal.error
    modal.busy = false
    toast('操作失败：' + modal.error, 'i-x')
  }
}

async function copySql(text) {
  if (!text) return
  const ok = await copyText(text)
  if (ok) toast('已复制 SQL')
  else toast('复制失败', 'i-x')
}

function onKeydown(e) {
  if (e.key !== 'Escape') return
  if (extModal.open) { e.stopPropagation(); closeExtend() }
  else if (modal.open) { e.stopPropagation(); closeModal() }
}

onMounted(() => {
  document.addEventListener('keydown', onKeydown, true)
  load()
})
onBeforeUnmount(() => {
  alive = false
  loadSeq++
  document.removeEventListener('keydown', onKeydown, true)
})
</script>

<template>
  <div class="pane active oracle-ts-pane" :data-tab="tab && tab.id" role="tabpanel">
    <div class="pane-body">
      <div v-if="unsupported" class="card">
        <div class="card-h">
          <svg class="ic"><use href="#i-db"/></svg>
          <span class="bk-ttl">表空间</span>
          <span class="muted mono">Oracle 表空间与数据文件</span>
        </div>
        <div class="card-b">
          <div class="du-empty">
            <svg class="ic"><use href="#i-db"/></svg>
            <b>当前连接不是 Oracle</b>
            <span>本模块仅实现 Oracle 表空间页面，请在顶部切换到 Oracle 连接。</span>
          </div>
        </div>
      </div>

      <template v-else>
        <div class="card">
          <div class="card-h ts-head">
            <svg class="ic"><use href="#i-db"/></svg>
            <span class="bk-ttl">表空间与数据文件</span>
            <span class="muted ts-meta">{{ connName }} · Oracle · /api/meta/tablespaces</span>
            <span class="spacer"></span>
            <label class="field ts-conn-field">连接
              <select class="inp ts-conn-select" :value="selectedConnId"
                      :disabled="loading || creating || extModal.busy || modal.busy" @change="onConnChange">
                <option v-for="c in conns" :key="c.id" :value="c.id">{{ c.name }} · Oracle</option>
                <option v-if="curConn && !conns.some(c => c.id === curConn.id)" :value="curConn.id">{{ curConn.name }} · Oracle</option>
              </select>
            </label>
            <span class="badge g">在线 {{ rows.length }}</span>
            <button class="btn ghost" type="button" :disabled="loading || creating" title="刷新表空间列表" @click="refresh">
              <svg class="ic" :class="{ 'ts-rot': loading }"><use href="#i-refresh"/></svg>刷新
            </button>
            <button class="btn run" type="button" :disabled="creating || loading" @click="toggleNew">
              <svg class="ic"><use href="#i-plus-tab"/></svg>新建表空间
            </button>
          </div>

          <div v-if="formOpen" class="card-b ts-form-panel">
            <div class="du-sec-t ts-form-title">新建表空间（Oracle，属于 {{ connName }}）</div>
            <div class="bk-form ts-form-grid">
              <label class="field">表空间名
                <input class="inp mono" type="text" v-model="form.name" placeholder="例如 ts_report"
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
              <button class="btn run" type="button" :disabled="creating || !curConn" @click="doCreate">
                <svg class="ic"><use href="#i-check"/></svg>{{ creating ? '创建中…' : '执行创建' }}
              </button>
              <button class="btn ghost" type="button" :disabled="creating || !previewSql" @click="copySql(previewSql)">
                <svg class="ic"><use href="#i-copy"/></svg>复制 SQL
              </button>
              <button class="btn ghost" type="button" :disabled="creating" @click="cancelForm">取消</button>
            </div>
            <div v-if="formError" class="du-error ts-form-error">{{ formError }}</div>
            <div class="du-note ts-form-note">
              创建请求发送到 <span class="mono">POST /api/create/tablespace {connection_id, name, path}</span>；
              初始大小与自动扩展已体现在下方 Oracle 方言 SQL 预览中，后端错误会在上方原样显示（保留 HTTP 状态）。
            </div>
            <div class="du-warn ts-gap-note">
              后端缺口：<span class="mono">POST /api/create/tablespace</span> 当前仅实现 MySQL 方言；Oracle 提交会返回后端错误原文
              「表空间语法是 MySQL 专有形式」，页面不会假成功。下方 SQL 预览按 Oracle 方言生成，后端补齐后可直接复用。
            </div>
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
                  <th style="width:130px">使用率</th>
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
                    <td><b class="mono">{{ r.name }}</b></td>
                    <td><span class="badge" :class="r.typeBadge" :title="r.type || r.contents || ''">{{ r.typeLabel }}</span></td>
                    <td class="mono ts-path" :title="r.fileTitle || r.fileText">{{ r.fileText }}</td>
                    <td class="mono">{{ r.sizeText }}</td>
                    <td class="mono">{{ r.usedText }}</td>
                    <td>
                      <div class="ts-usage">
                        <div class="bar" style="flex:1"><i :style="{ width: (r.pct == null ? 0 : r.pct) + '%' }"></i></div>
                        <span class="dim mono ts-pct">{{ r.pct == null ? '—' : r.pct + '%' }}</span>
                      </div>
                    </td>
                    <td>{{ r.autoText }}</td>
                    <td><span class="badge" :class="r.statusBadge" :title="r.statusRaw || '状态未读取'">{{ r.status }}</span></td>
                    <td class="ts-actions">
                      <button class="btn ghost" type="button" @click="viewSql(idx)">查看 SQL</button>
                      <button class="btn ghost" type="button" @click="extendRow(idx)">扩展…</button>
                      <button class="btn ghost" type="button" @click="openDefault(idx)">设为默认</button>
                      <button class="btn ghost" type="button"
                              :disabled="isOracleSystemTablespace(r)"
                              :title="isOracleSystemTablespace(r) ? '系统表空间不可删除' : 'DROP TABLESPACE … INCLUDING CONTENTS AND DATAFILES（需要二次确认）'"
                              @click="openDrop(idx)">删除</button>
                    </td>
                  </tr>
                </template>
              </tbody>
            </table>
            <div class="du-note ts-foot-note">
              引擎：Oracle · 列表来自真实接口 <span class="mono">GET /api/meta/tablespaces</span>，文件 / 状态来自
              <span class="mono">DBA_DATA_FILES · DBA_TEMP_FILES · DBA_TABLESPACES</span>；新建 / 扩展 / 设为默认 / 删除均按 Oracle 方言生成 SQL
              并通过真实接口调用，「删除 / 设为默认 / 扩展」会先弹二次确认并原样展示后端错误。
            </div>
            <div v-if="source" class="du-note ts-source">数据来源：<span class="mono">{{ source }}</span></div>
            <div v-if="metaWarn" class="du-warn">{{ metaWarn }}</div>
            <div v-if="notice" class="du-warn">{{ notice }}</div>
            <div v-if="actionMsg" class="du-ok">{{ actionMsg }}</div>
            <div v-if="actionError" class="du-error">{{ actionError }}</div>
          </div>
        </div>

        <div v-if="previewSql" class="card ts-sql-card">
          <div class="card-h">
            <svg class="ic"><use href="#i-copy"/></svg>
            <span class="bk-ttl">SQL 预览</span>
            <span class="muted mono">{{ previewTitle }}</span>
            <span class="spacer"></span>
            <button class="btn ghost" type="button" @click="copySql(previewSql)">
              <svg class="ic"><use href="#i-copy"/></svg>复制 SQL
            </button>
          </div>
          <div class="card-b">
            <pre class="bk-cmd mono ts-sql-pre" id="tsSql">{{ previewSql }}</pre>
          </div>
        </div>
      </template>
    </div>

    <!-- 扩展数据文件弹窗 -->
    <div v-if="extModal.open" class="modal-backdrop" style="z-index:90" @click.self="closeExtend">
      <div class="modal" style="width:min(560px,96vw)" role="dialog" aria-modal="true" aria-label="扩展表空间">
        <div class="modal-h">
          <svg class="ic"><use href="#i-db"/></svg>扩展表空间 · <span class="mono">{{ extModal.rowName }}</span>
          <span class="spacer"></span>
          <button class="icon-btn" type="button" title="关闭" :disabled="extModal.busy" @click="closeExtend">
            <svg class="ic"><use href="#i-x"/></svg>
          </button>
        </div>
        <div class="modal-b">
          <div class="bk-form ts-ext-grid">
            <label class="field ts-span2">新增数据文件路径
              <input class="inp mono" type="text" :value="extPath" :disabled="extModal.busy"
                     @input="extModal.path = $event.target.value">
            </label>
            <label class="field">大小
              <select class="inp" v-model="extModal.size" :disabled="extModal.busy">
                <option v-for="s in EXT_SIZES" :key="s" :value="s">{{ s }} MB</option>
              </select>
            </label>
          </div>
          <pre class="bk-cmd mono ts-modal-sql">{{ extSql }}</pre>
          <div class="du-note">通过真实 <span class="mono">POST /api/query</span> 执行 <span class="mono">ALTER TABLESPACE … ADD DATAFILE</span>；后端返回的错误会在此原样显示。</div>
          <div v-if="extModal.error" class="du-error">{{ extModal.error }}</div>
        </div>
        <div class="modal-f">
          <button class="btn ghost" type="button" :disabled="extModal.busy" @click="closeExtend">取消</button>
          <span class="spacer"></span>
          <button class="btn run" type="button" :disabled="extModal.busy" @click="confirmExtend">
            <svg class="ic"><use href="#i-check"/></svg>{{ extModal.busy ? '执行中…' : '确认扩展' }}
          </button>
        </div>
      </div>
    </div>

    <!-- 二次确认弹窗（设为默认 / 删除） -->
    <div v-if="modal.open" class="modal-backdrop" style="z-index:92" @click.self="closeModal">
      <div class="modal" style="width:min(540px,96vw)" role="dialog" aria-modal="true"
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
            将删除表空间 <b class="mono">{{ modal.target }}</b>（<span class="mono">DROP TABLESPACE … INCLUDING CONTENTS AND DATAFILES</span>）。删除后无法恢复。
          </div>
          <div v-else>
            将把数据库默认表空间设置为 <b class="mono">{{ modal.target }}</b>。
          </div>
          <pre class="bk-cmd mono ts-modal-sql">{{ modal.sql || dropSqlPreview }}</pre>
          <div class="du-note">该操作通过真实 SQL 执行（<span class="mono">POST /api/query</span>）；后端返回的错误会在此原样显示。</div>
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
.oracle-ts-pane { min-width: 0; max-width: 100%; }
.oracle-ts-pane .card { min-width: 0; max-width: 100%; }
.ts-head { flex-wrap: wrap; row-gap: 6px; }
.ts-meta { overflow: hidden; text-overflow: ellipsis; white-space: nowrap; max-width: 100%; }
.ts-conn-field { flex-direction: row; align-items: center; gap: 6px; margin: 0; white-space: nowrap; }
.ts-conn-select { width: 180px; height: 28px; min-width: 0; }
.ts-form-panel { border-bottom: 1px solid var(--border-soft); background: color-mix(in srgb, var(--accent) 4%, transparent); }
.ts-form-title { margin-bottom: 8px; }
.ts-form-grid { grid-template-columns: repeat(4, minmax(0, 1fr)); align-items: end; }
.ts-form-grid .ts-span2 { grid-column: span 2; }
.ts-form-grid .inp { width: 100%; height: 28px; box-sizing: border-box; min-width: 0; }
.ts-ext-grid { grid-template-columns: repeat(3, minmax(0, 1fr)); align-items: end; }
.ts-ext-grid .ts-span2 { grid-column: span 2; }
.ts-ext-grid .inp { width: 100%; height: 28px; box-sizing: border-box; min-width: 0; }
.ts-form-note { margin-top: 8px; margin-bottom: 0; }
.ts-gap-note { margin-top: 8px; margin-bottom: 0; }
.ts-form-error { margin-top: 8px; }
.ts-table-wrap { overflow-x: auto; max-width: 100%; -webkit-overflow-scrolling: touch; }
.ts-table { min-width: 880px; width: 100%; }
.ts-table td, .ts-table th { white-space: nowrap; padding-left: 5px; padding-right: 5px; }
.ts-path { max-width: 190px; overflow: hidden; text-overflow: ellipsis; font-size: 11px; }
.ts-usage { display: flex; align-items: center; gap: 6px; }
.ts-pct { font-size: 10.5px; }
.ts-actions { text-align: right; white-space: nowrap; }
.ts-actions .btn { padding: 0 5px; height: 24px; font-size: 11px; margin-left: 4px; }
.ts-actions .btn:disabled { opacity: .4; cursor: not-allowed; }
.ts-foot-note { font-size: 12px; margin-top: 8px; margin-bottom: 0; }
.ts-source { font-size: 11px; margin-top: 4px; margin-bottom: 0; }
.ts-sql-card { margin-top: 12px; }
.ts-sql-card .ts-sql-pre { margin: 0; white-space: pre-wrap; word-break: break-word; font-size: 11.5px; line-height: 1.55; background: var(--bg); border: 1px solid var(--border-soft); border-radius: 8px; padding: 8px; max-height: 360px; overflow: auto; }
.ts-modal-sql { margin: 8px 0 0; white-space: pre-wrap; word-break: break-word; font-size: 11.5px; background: var(--bg); border: 1px solid var(--border-soft); border-radius: 8px; padding: 8px; }
.du-empty { display: flex; flex-direction: column; align-items: center; justify-content: center; gap: 6px; padding: 26px 12px; color: var(--fg-muted); text-align: center; font-size: 12px; }
.du-empty .ic { width: 26px; height: 26px; color: var(--fg-dim); }
.du-empty b { color: var(--fg); font-size: 12.5px; }
.du-note { font-size: 11.5px; color: var(--fg-dim); line-height: 1.45; margin-top: 8px; margin-bottom: 0; }
.du-sec-t { font: 600 11px var(--font-mono); letter-spacing: .02em; color: var(--fg-dim); margin-bottom: 7px; }
.du-error { margin-top: 8px; padding: 7px 9px; border-radius: var(--r-sm); background: color-mix(in srgb, var(--danger) 12%, transparent); border: 1px solid color-mix(in srgb, var(--danger) 35%, transparent); color: var(--danger); font-size: 12px; white-space: pre-wrap; word-break: break-word; }
.du-ok { margin-top: 8px; padding: 7px 9px; border-radius: var(--r-sm); background: var(--accent-soft); border: 1px solid color-mix(in srgb, var(--accent) 35%, transparent); color: var(--accent); font-size: 12px; white-space: pre-wrap; word-break: break-word; line-height: 1.5; }
.du-warn { margin-top: 8px; padding: 7px 9px; border-radius: var(--r-sm); background: color-mix(in srgb, var(--warn) 12%, transparent); border: 1px solid color-mix(in srgb, var(--warn) 35%, transparent); color: var(--warn); font-size: 12px; white-space: pre-wrap; word-break: break-word; }
.btn.danger { background: var(--danger); color: #fff; border-color: transparent; font-weight: 600; }
.btn.danger:hover { filter: brightness(1.06); }
.btn.danger:disabled { opacity: .45; cursor: not-allowed; }
.btn:disabled { opacity: .5; cursor: not-allowed; }
.ts-rot { animation: ts-spin .8s linear infinite; }
@keyframes ts-spin { to { transform: rotate(360deg); } }

@media (max-width: 900px) {
  .ts-form-grid { grid-template-columns: repeat(2, minmax(0, 1fr)); }
  .ts-form-grid .ts-span2 { grid-column: 1 / -1; }
  .ts-ext-grid { grid-template-columns: repeat(2, minmax(0, 1fr)); }
  .ts-ext-grid .ts-span2 { grid-column: 1 / -1; }
}
@media (max-width: 640px) {
  .ts-head { align-items: flex-start; }
  .ts-conn-field { width: 100%; }
  .ts-conn-select { flex: 1; width: auto; min-width: 0; }
  .ts-head .btn.run { width: 100%; justify-content: center; }
  .ts-form-grid { grid-template-columns: 1fr; }
  .ts-form-grid .ts-span2 { grid-column: auto; }
  .ts-ext-grid { grid-template-columns: 1fr; }
  .ts-ext-grid .ts-span2 { grid-column: auto; }
  .ts-actions .btn { height: 28px; }
  .ts-table { min-width: 880px; }
}
</style>
