<script setup>
import { ref, reactive, computed, watch, onMounted, onBeforeUnmount } from 'vue'
import { S, ensureOpen, toast } from '../../../store'
import {
  errText, apiErr, isOracleConn, oracleConnections, findOracleConn, copyText, runSql,
  fetchTablespaces, createTablespace, normalizeTablespace, isOracleSystemTablespace,
  oracleTablespaceCreateSql, oracleTablespaceRowSql, oracleTablespaceDefaultSql,
  oracleTablespaceDropSql
} from './oracleApi'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

const SIZES = ['16', '32', '64', '128', '256', '512']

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
const actionError = ref('')
const actionMsg = ref('')
const notice = ref('')

const formOpen = ref(false)
const creating = ref(false)
const formError = ref('')
const form = reactive({ name: '', path: '', size: '64', auto: true })
const previewIndex = ref(-1)

const detailOpen = ref(false)
const detailName = ref('')

const modal = reactive({ open: false, kind: '', target: '', sql: '', error: '', busy: false })

function defaultPath(name) {
  const nm = String(name || '').trim().toLowerCase() || 'ts_new'
  return '/opt/oracle/oradata/ORCL/' + nm + '.dbf'
}
const formDefaultPath = computed(() => defaultPath(form.name))
const formPath = computed(() => String(form.path || '').trim() || formDefaultPath.value)

const detailRow = computed(() => rows.value.find(r => r.name === detailName.value) || null)

const previewSql = computed(() => {
  if (formOpen.value) {
    return oracleTablespaceCreateSql(String(form.name || '').trim() || 'TS_NEW', formPath.value, form.size, form.auto)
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
    const j = await fetchTablespaces(cid)
    if (!alive || seq !== loadSeq) return
    if (!j || j.ok === false) throw new Error(apiErr(j, '读取表空间失败'))
    rows.value = (Array.isArray(j.tablespaces) ? j.tablespaces : []).map(normalizeTablespace)
    source.value = String(j.source || '')
    if (previewIndex.value >= rows.value.length) previewIndex.value = -1
  } catch (e) {
    if (!alive || seq !== loadSeq) return
    rows.value = []
    source.value = ''
    loadError.value = errText(e)
  } finally {
    if (alive && seq === loadSeq) loading.value = false
  }
}

function refresh() {
  if (loading.value || creating.value) return
  formError.value = ''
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
  detailOpen.value = false
  detailName.value = ''
  modal.open = false
  rows.value = []
  source.value = ''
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
  detailOpen.value = false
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
  if (rows.value.some(r => r.name.toUpperCase() === name.toUpperCase())) {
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
    const idx = rows.value.findIndex(r => r.name.toUpperCase() === name.toUpperCase())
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
  detailOpen.value = false
}

function openDetail(i) {
  const r = rows.value[i]
  if (!r) return
  detailName.value = r.name
  detailOpen.value = true
}

function closeDetail() {
  detailOpen.value = false
}

function extendRow(i) {
  const r = rows.value[i]
  if (!r) return
  formOpen.value = false
  formError.value = ''
  previewIndex.value = i
  detailOpen.value = false
  actionError.value = ''
  notice.value = 'Oracle 表空间扩展需由 DBA 执行 ALTER TABLESPACE … ADD DATAFILE；本页仅生成并预览真实方言 SQL（不会伪造成功），可复制后在 SQL 命令窗口执行。'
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
}

async function confirmModal() {
  if (modal.busy) return
  const c = curConn.value
  if (!c) { modal.error = '未选择 Oracle 连接'; return }
  modal.busy = true
  modal.error = ''
  const kind = modal.kind
  const target = modal.target
  const sqlText = modal.sql
  try {
    const cid = currentCid.value || await ensureOpen(c)
    currentCid.value = cid
    await runSql(cid, sqlText)
    if (!alive) return
    modal.open = false
    modal.busy = false
    actionMsg.value = '已执行：' + sqlText
    await load({ keepMsg: true })
    toast(kind === 'drop' ? '已删除表空间：' + target : '已设为默认表空间：' + target, kind === 'drop' ? 'i-tr' : 'i-check')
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
  if (modal.open) { e.stopPropagation(); closeModal() }
  else if (detailOpen.value) { e.stopPropagation(); closeDetail() }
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
            <span class="muted mono ts-meta">{{ connName }} · Oracle · /api/meta/tablespaces</span>
            <span class="spacer"></span>
            <label class="field ts-conn-field">连接
              <select class="inp ts-conn-select" :value="selectedConnId" :disabled="loading || creating" @change="onConnChange">
                <option v-for="c in conns" :key="c.id" :value="c.id">{{ c.name }} · Oracle</option>
                <option v-if="curConn && !conns.some(c => c.id === curConn.id)" :value="curConn.id">{{ curConn.name }} · Oracle</option>
              </select>
            </label>
            <span class="badge" :class="rows.length ? 'g' : 'n'">共 {{ rows.length }} 个</span>
            <button class="btn ghost" type="button" :disabled="loading || creating" @click="refresh">
              <svg class="ic"><use href="#i-refresh"/></svg>刷新
            </button>
            <button class="btn run" type="button" :disabled="creating" @click="toggleNew">
              <svg class="ic"><use href="#i-plus-tab"/></svg>新建表空间
            </button>
          </div>

          <div v-if="formOpen" class="card-b ts-form-panel">
            <div class="du-sec-t ts-form-title">新建表空间（Oracle，属于 {{ connName }}）</div>
            <div class="bk-form ts-form-grid">
              <label class="field">表空间名
                <input class="inp mono" type="text" v-model="form.name" placeholder="例如 TS_REPORT"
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
              <input type="checkbox" v-model="form.auto" :disabled="creating">自动扩展（AUTOEXTEND ON NEXT 16M MAXSIZE UNLIMITED）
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
            <div v-if="formError" class="du-error ts-form-error">{{ formError }}</div>
            <div class="du-note ts-form-note">
              创建请求发送到 <span class="mono">POST /api/create/tablespace {connection_id, name, path}</span>；后端返回的错误会在上方原样显示。
            </div>
            <div class="du-warn ts-gap-note">
              后端缺口：<span class="mono">POST /api/create/tablespace</span> 当前仅实现 MySQL 方言；Oracle 提交会返回后端错误原文「表空间语法是 MySQL 专有形式」，页面不会假成功。下方 SQL 预览按 Oracle 方言生成，后端补齐后可直接复用。
            </div>
          </div>

          <div class="card-b ts-table-wrap">
            <table class="mini ts-table">
              <thead>
                <tr>
                  <th>名称</th>
                  <th>类型</th>
                  <th>大小</th>
                  <th>已用</th>
                  <th style="width:140px">使用率</th>
                  <th>自动扩展</th>
                  <th style="text-align:right">操作</th>
                </tr>
              </thead>
              <tbody>
                <tr v-if="loading && !rows.length">
                  <td colspan="7">
                    <div class="du-empty"><span class="spin"></span><span>读取表空间中…</span></div>
                  </td>
                </tr>
                <tr v-else-if="loadError">
                  <td colspan="7"><div class="du-error">{{ loadError }}</div></td>
                </tr>
                <tr v-else-if="!rows.length">
                  <td colspan="7">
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
                    <td><span class="badge" :class="r.typeBadge">{{ r.typeLabel }}</span></td>
                    <td class="mono">{{ r.sizeText }}</td>
                    <td class="mono">{{ r.usedText }}</td>
                    <td>
                      <div class="ts-usage">
                        <div class="bar" style="flex:1"><i :style="{ width: (r.pct == null ? 0 : r.pct) + '%' }"></i></div>
                        <span class="dim mono ts-pct">{{ r.pct == null ? '—' : r.pct + '%' }}</span>
                      </div>
                    </td>
                    <td>{{ r.autoText }}</td>
                    <td class="ts-actions">
                      <button class="btn ghost" type="button" @click="openDetail(idx)">详情</button>
                      <button class="btn ghost" type="button" @click="viewSql(idx)">查看 SQL</button>
                      <button class="btn ghost" type="button" @click="extendRow(idx)">扩展…</button>
                      <button class="btn ghost" type="button" @click="openDefault(idx)">设为默认</button>
                      <button class="btn ghost" type="button"
                              :disabled="isOracleSystemTablespace(r)"
                              :title="isOracleSystemTablespace(r) ? '系统表空间不可删除' : ''"
                              @click="openDrop(idx)">删除</button>
                    </td>
                  </tr>
                </template>
              </tbody>
            </table>
            <div class="du-note ts-foot-note">
              引擎：Oracle · 列表来自真实接口 <span class="mono">GET /api/meta/tablespaces</span>；新建按 Oracle 方言生成 SQL 并真实提交；「设为默认 / 删除」会先弹二次确认并执行真实 SQL。
            </div>
            <div v-if="source" class="du-note ts-source">数据来源：<span class="mono">{{ source }}</span></div>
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
            <pre class="bk-cmd mono ts-sql-pre">{{ previewSql }}</pre>
          </div>
        </div>
      </template>
    </div>

    <!-- 表空间详情抽屉 -->
    <div v-if="detailOpen && detailRow" class="oracle-drawer-mask" @click.self="closeDetail">
      <aside class="oracle-drawer" role="dialog" aria-modal="true" aria-label="表空间详情">
        <div class="oracle-drawer-h">
          <svg class="ic"><use href="#i-db"/></svg>
          <span>表空间详情 · <span class="mono">{{ detailRow.name }}</span></span>
          <span class="spacer"></span>
          <button class="icon-btn" type="button" title="关闭" @click="closeDetail">
            <svg class="ic"><use href="#i-x"/></svg>
          </button>
        </div>
        <div class="oracle-drawer-b">
          <div class="ts-detail-top">
            <span class="badge" :class="detailRow.typeBadge">{{ detailRow.typeLabel }}</span>
            <span class="badge" :class="detailRow.autoextend ? 'g' : 'n'">AUTOEXTEND {{ detailRow.autoText }}</span>
            <span class="muted mono">/api/meta/tablespaces</span>
          </div>
          <dl class="oracle-kv">
            <dt>名称</dt><dd class="mono">{{ detailRow.name }}</dd>
            <dt>类型</dt><dd class="mono">{{ detailRow.typeLabel }}</dd>
            <dt>大小</dt><dd class="mono">{{ detailRow.sizeText }}</dd>
            <dt>已用</dt><dd class="mono">{{ detailRow.usedText }}</dd>
            <dt>使用率</dt>
            <dd>
              <div class="ts-usage">
                <div class="bar" style="flex:1"><i :style="{ width: (detailRow.pct == null ? 0 : detailRow.pct) + '%' }"></i></div>
                <span class="dim mono ts-pct">{{ detailRow.pct == null ? '—' : detailRow.pct + '%' }}</span>
              </div>
            </dd>
            <dt>自动扩展</dt><dd>{{ detailRow.autoText }}</dd>
            <dt>数据来源</dt><dd class="mono">{{ source || '—' }}</dd>
          </dl>
          <div class="du-sec">
            <div class="du-sec-t">表空间数据文件 / 扩展 SQL（Oracle 方言）</div>
            <pre class="mono oracle-sql-pre">{{ oracleTablespaceRowSql(detailRow.name) }}</pre>
            <div class="du-note">扩展数据文件需具备 DBA 权限并执行真实 ALTER TABLESPACE；本页仅预览 SQL，可在 SQL 命令窗口执行。</div>
          </div>
        </div>
        <div class="oracle-drawer-f">
          <button class="btn ghost" type="button" @click="copySql(oracleTablespaceRowSql(detailRow.name))">
            <svg class="ic"><use href="#i-copy"/></svg>复制 SQL
          </button>
          <button class="btn ghost" type="button" @click="viewSql(rows.findIndex(r => r.name === detailRow.name))">查看 SQL</button>
          <span class="spacer"></span>
          <button class="btn ghost" type="button" @click="closeDetail">关闭</button>
        </div>
      </aside>
    </div>

    <!-- 二次确认弹窗 -->
    <div v-if="modal.open" class="modal-backdrop" style="z-index:90" @click.self="closeModal">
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
            将删除表空间 <b class="mono">{{ modal.target }}</b>（DROP TABLESPACE … INCLUDING CONTENTS AND DATAFILES）。删除后无法恢复。
          </div>
          <div v-else>
            将把数据库默认表空间设置为 <b class="mono">{{ modal.target }}</b>。
          </div>
          <pre class="bk-cmd mono ts-modal-sql">{{ modal.sql }}</pre>
          <div class="du-note">该操作通过真实 SQL 执行（POST /api/query）；后端返回的错误会在此原样显示。</div>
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
.ts-form-note { margin-top: 8px; margin-bottom: 0; }
.ts-gap-note { margin-top: 8px; margin-bottom: 0; }
.ts-form-error { margin-top: 8px; }
.ts-table-wrap { overflow-x: auto; max-width: 100%; -webkit-overflow-scrolling: touch; }
.ts-table { min-width: 780px; width: 100%; }
.ts-table td, .ts-table th { white-space: nowrap; padding-left: 5px; padding-right: 5px; }
.ts-usage { display: flex; align-items: center; gap: 6px; }
.ts-pct { font-size: 10.5px; }
.ts-actions { text-align: right; white-space: nowrap; }
.ts-actions .btn { padding: 0 5px; height: 24px; font-size: 11px; margin-left: 4px; }
.ts-actions .btn:disabled { opacity: .4; cursor: not-allowed; }
.ts-foot-note { font-size: 12px; margin-top: 8px; margin-bottom: 0; }
.ts-source { font-size: 11px; margin-top: 4px; margin-bottom: 0; }
.ts-sql-card { margin-top: 12px; }
.ts-sql-card .ts-sql-pre { margin: 0; white-space: pre-wrap; word-break: break-word; font-size: 11.5px; line-height: 1.55; background: var(--bg); border: 1px solid var(--border-soft); border-radius: 8px; padding: 8px; max-height: 360px; overflow: auto; }
.ts-modal-sql { margin: 0; white-space: pre-wrap; word-break: break-word; font-size: 11.5px; background: var(--bg); border: 1px solid var(--border-soft); border-radius: 8px; padding: 8px; }
.ts-detail-top { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; }
.oracle-drawer-mask { position: fixed; inset: 0; background: rgba(3, 6, 16, .55); backdrop-filter: blur(2px); z-index: 80; display: flex; justify-content: flex-end; }
.oracle-drawer { width: min(460px, 100vw); height: 100%; max-width: 100%; background: var(--card); border-left: 1px solid var(--border); box-shadow: var(--shadow); display: flex; flex-direction: column; min-width: 0; }
.oracle-drawer-h { display: flex; align-items: center; gap: 8px; padding: 12px 14px; border-bottom: 1px solid var(--border-soft); font-weight: 600; font-size: 13px; min-width: 0; }
.oracle-drawer-h > span:first-of-type { overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
.oracle-drawer-b { flex: 1; overflow: auto; padding: 14px; display: flex; flex-direction: column; gap: 12px; min-width: 0; }
.oracle-drawer-f { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; padding: 10px 14px; border-top: 1px solid var(--border-soft); }
.oracle-kv { display: grid; grid-template-columns: 92px minmax(0, 1fr); gap: 7px 10px; margin: 0; font-size: 12px; }
.oracle-kv dt { color: var(--fg-dim); }
.oracle-kv dd { margin: 0; min-width: 0; word-break: break-word; }
.oracle-sql-pre { margin: 0; white-space: pre-wrap; word-break: break-word; font-size: 11.5px; line-height: 1.55; background: var(--bg); border: 1px solid var(--border-soft); border-radius: 8px; padding: 8px; max-height: 320px; overflow: auto; }
.du-sec { margin-top: 2px; padding-top: 10px; border-top: 1px solid var(--border-soft); }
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
.btn:disabled { opacity: .5; cursor: not-allowed; }

@media (max-width: 900px) {
  .ts-form-grid { grid-template-columns: repeat(2, minmax(0, 1fr)); }
  .ts-form-grid .ts-span2 { grid-column: 1 / -1; }
}
@media (max-width: 640px) {
  .ts-head { align-items: flex-start; }
  .ts-conn-field { width: 100%; }
  .ts-conn-select { flex: 1; width: auto; min-width: 0; }
  .ts-head .btn.run { width: 100%; justify-content: center; }
  .ts-form-grid { grid-template-columns: 1fr; }
  .ts-form-grid .ts-span2 { grid-column: auto; }
  .ts-actions .btn { height: 28px; }
  .ts-table { min-width: 780px; }
  .oracle-drawer { width: 100vw; border-left: 0; }
}
</style>
