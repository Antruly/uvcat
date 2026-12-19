<script setup>
import { computed, reactive, ref, watch, onBeforeUnmount } from 'vue'
import { enc } from '../../../api'
import { S, ensureOpen, toast } from '../../../store'
import {
  isMySqlConn, engineLabel, errText, apiErr, reqJson, mysqlConnections, findMySqlConn,
  normalizeTablespace, tablespaceTypeBadge, createTablespaceSql, inspectTablespaceSql,
  alterTablespaceAddFileSql, dropTablespaceSql, copyText
} from './mysqlObjects'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

let alive = true
let loadSeq = 0
let searchTimer = null

/* ---------- 连接 ---------- */
const conns = computed(() => mysqlConnections(S.connections || [], props.conn))
const initialConnId = () => {
  if (isMySqlConn(props.conn) && props.conn.id) return props.conn.id
  if (conns.value.some(c => c.id === S.curConnId)) return S.curConnId
  return (conns.value[0] && conns.value[0].id) || ''
}
const selectedConnId = ref(initialConnId())
const curConn = computed(() =>
  findMySqlConn(conns.value, S.connections || [], props.conn, selectedConnId.value) ||
  (isMySqlConn(props.conn) ? props.conn : null) ||
  conns.value[0] || null
)

/* ---------- 状态 ---------- */
const rows = ref([])
const fileMap = ref({})
const source = ref('')
const loading = ref(false)
const listError = ref('')
const actionError = ref('')
const notice = ref('')
const lastSql = ref([])
const busy = ref('')

const searchInput = ref('')
const searchQ = ref('')
const renderLimit = ref(50)

const SIZES = ['16', '32', '64', '128', '256', '512']

const ui = reactive({
  open: false,
  name: '',
  path: '',
  size: '64',
  auto: true,
  previewName: ''
})
const createError = ref('')
const delModal = reactive({ open: false, row: null, error: '' })
const extModal = reactive({ open: false, row: null, path: '', error: '' })

/* ---------- 派生 ---------- */
const allRows = computed(() =>
  rows.value.map(r => normalizeTablespace(r, fileMap.value[String((r && r.name) || '')]))
)
const filteredRows = computed(() => {
  const q = searchQ.value
  if (!q) return allRows.value
  return allRows.value.filter(r => {
    const hay = [
      r.name, r.type, r.typeText, r.file, r.autoText, r.statusText, r.statusRaw
    ].join(' ').toLowerCase()
    return hay.includes(q)
  })
})
const visibleRows = computed(() => filteredRows.value.slice(0, renderLimit.value))

function autoPath(name) {
  const n = String(name || '').trim() || 'ts_new'
  return n + '.ibd'
}
const formDefaultPath = computed(() => autoPath(ui.name))
const formEffectivePath = computed(() => String(ui.path || '').trim() || formDefaultPath.value)

const previewRow = computed(() => {
  if (!ui.previewName) return null
  return allRows.value.find(r => r.name === ui.previewName) || null
})
const previewSql = computed(() => {
  const eng = curConn.value && curConn.value.db
  if (ui.open) return createTablespaceSql(String(ui.name || '').trim() || 'ts_new', formEffectivePath.value, eng)
  if (previewRow.value) return inspectTablespaceSql(previewRow.value.name, eng)
  return ''
})
const previewTitle = computed(() => {
  if (ui.open) return '新建表空间 · 生成的 SQL（' + engineLabel(curConn.value) + '）'
  if (previewRow.value) return '表空间 · ' + previewRow.value.name
  return ''
})

const extDefaultPath = computed(() => {
  const r = extModal.row
  return r ? (r.name + '_02.ibd') : 'ts_new_02.ibd'
})
const extEffectivePath = computed(() => String(extModal.path || '').trim() || extDefaultPath.value)
const extSql = computed(() => extModal.row ? alterTablespaceAddFileSql(extModal.row.name, extEffectivePath.value) : '')
const delSql = computed(() => delModal.row ? dropTablespaceSql(delModal.row.name) : '')

/* ---------- 加载 ---------- */
async function loadFileMap(cid) {
  try {
    const j = await reqJson('/api/query', {
      method: 'POST',
      body: {
        connection_id: cid,
        sql: 'SELECT TABLESPACE_NAME, FILE_NAME, STATUS FROM information_schema.FILES'
      }
    })
    if (!j || j.ok === false || !Array.isArray(j.rows)) return {}
    const cols = (Array.isArray(j.columns) ? j.columns : []).map(c => String((c && c.name) || '').toUpperCase())
    const ni = cols.indexOf('TABLESPACE_NAME')
    const fi = cols.indexOf('FILE_NAME')
    const si = cols.indexOf('STATUS')
    if (ni < 0) return {}
    const out = {}
    for (const row of j.rows) {
      const nm = String((row && row[ni]) || '')
      if (!nm || out[nm]) continue
      out[nm] = {
        file: fi >= 0 ? String(row[fi] || '') : '',
        status: si >= 0 ? String(row[si] || '') : ''
      }
    }
    return out
  } catch (e) {
    return {}
  }
}

async function loadData(opts = {}) {
  const c = curConn.value
  if (!c) {
    rows.value = []
    fileMap.value = {}
    source.value = ''
    listError.value = '未选择 MySQL / MariaDB 连接'
    return
  }
  const seq = ++loadSeq
  loading.value = true
  listError.value = ''
  try {
    const cid = await ensureOpen(c)
    if (!alive || seq !== loadSeq) return
    const j = await reqJson('/api/meta/tablespaces?' + enc({ connection_id: cid }))
    if (!alive || seq !== loadSeq) return
    if (!j || j.ok === false) {
      rows.value = []
      fileMap.value = {}
      source.value = ''
      listError.value = apiErr(j, '读取表空间列表失败')
      if (opts.previewName) ui.previewName = ''
      return
    }
    const files = await loadFileMap(cid)
    if (!alive || seq !== loadSeq) return
    rows.value = Array.isArray(j.tablespaces) ? j.tablespaces : []
    fileMap.value = files
    source.value = String(j.source || '')
    if (opts.previewName) ui.previewName = opts.previewName
  } catch (e) {
    if (!alive || seq !== loadSeq) return
    rows.value = []
    fileMap.value = {}
    source.value = ''
    listError.value = errText(e)
  } finally {
    if (alive && seq === loadSeq) loading.value = false
  }
}

function refresh() {
  if (loading.value || busy.value) return
  actionError.value = ''
  notice.value = ''
  loadData()
}

/* ---------- 连接 / 搜索 ---------- */
function onConnChange(e) {
  const id = e && e.target ? e.target.value : ''
  if (!id || id === selectedConnId.value) return
  selectedConnId.value = id
}
watch(selectedConnId, (id, old) => {
  if (!id || id === old) return
  resetState()
  loadData()
})
watch(() => props.conn && props.conn.id, id => {
  if (id && isMySqlConn(props.conn) && id !== selectedConnId.value) selectedConnId.value = id
})
watch(searchInput, v => {
  if (searchTimer) clearTimeout(searchTimer)
  searchTimer = setTimeout(() => {
    searchQ.value = String(v || '').trim().toLowerCase()
    searchTimer = null
  }, 180)
})
watch(searchQ, () => { renderLimit.value = 50 })

function clearSearch() {
  searchInput.value = ''
  if (searchTimer) { clearTimeout(searchTimer); searchTimer = null }
  searchQ.value = ''
}

function resetState() {
  rows.value = []
  fileMap.value = {}
  source.value = ''
  listError.value = ''
  actionError.value = ''
  notice.value = ''
  lastSql.value = []
  createError.value = ''
  ui.open = false
  ui.name = ''
  ui.path = ''
  ui.previewName = ''
  delModal.open = false
  delModal.row = null
  delModal.error = ''
  extModal.open = false
  extModal.row = null
  extModal.error = ''
  searchInput.value = ''
  searchQ.value = ''
  renderLimit.value = 50
}

/* ---------- 新建表空间 ---------- */
function toggleNew() {
  if (busy.value) return
  if (ui.open) {
    ui.open = false
    createError.value = ''
    return
  }
  ui.open = true
  ui.name = ''
  ui.path = autoPath('')
  ui.size = '64'
  ui.auto = true
  ui.previewName = ''
  createError.value = ''
  actionError.value = ''
  notice.value = ''
}

function onNameInput(e) {
  const prevAuto = autoPath(ui.name)
  const next = e && e.target ? e.target.value : ''
  const wasAuto = !ui.path || ui.path === prevAuto
  ui.name = next
  if (wasAuto) ui.path = autoPath(next)
}

async function createTablespace() {
  if (busy.value) return
  createError.value = ''
  actionError.value = ''
  notice.value = ''
  const c = curConn.value
  if (!c) { createError.value = '未选择 MySQL / MariaDB 连接'; return }
  const name = String(ui.name || '').trim()
  if (!name) { createError.value = '请输入表空间名'; return }
  if (allRows.value.some(r => r.name === name)) {
    createError.value = '表空间已存在：' + name
    return
  }
  const path = formEffectivePath.value
  if (!path) { createError.value = '数据文件路径不能为空'; return }
  busy.value = 'create'
  try {
    const cid = await ensureOpen(c)
    const j = await reqJson('/api/create/tablespace', {
      method: 'POST',
      body: { connection_id: cid, name, path }
    })
    if (!alive) return
    if (j && j.sql) lastSql.value = [j.sql]
    if (!j || j.ok === false) {
      createError.value = apiErr(j, '创建表空间失败')
      return
    }
    ui.open = false
    createError.value = ''
    toast('表空间已创建：' + name)
    const createdName = name
    await loadData({ previewName: createdName })
  } catch (e) {
    if (!alive) return
    createError.value = errText(e)
  } finally {
    if (alive) busy.value = ''
  }
}

/* ---------- 行操作 ---------- */
function showRowSql(name) {
  if (busy.value) return
  ui.open = false
  createError.value = ''
  actionError.value = ''
  notice.value = ''
  ui.previewName = name
}

function openExtend(row) {
  if (busy.value) return
  ui.open = false
  actionError.value = ''
  notice.value = ''
  extModal.row = row
  extModal.path = row.name + '_02.ibd'
  extModal.error = ''
  extModal.open = true
  ui.previewName = row.name
}
function closeExtend() {
  if (busy.value === 'extend') return
  extModal.open = false
  extModal.error = ''
}
async function confirmExtend() {
  if (busy.value) return
  const row = extModal.row
  const c = curConn.value
  if (!row) return
  if (!c) { extModal.error = '未选择 MySQL / MariaDB 连接'; return }
  const path = extEffectivePath.value
  if (!path) { extModal.error = '数据文件路径不能为空'; return }
  extModal.error = ''
  const sql = extSql.value
  busy.value = 'extend'
  try {
    const cid = await ensureOpen(c)
    const j = await reqJson('/api/query', { method: 'POST', body: { connection_id: cid, sql } })
    if (!alive) return
    if (!j || j.ok === false) {
      extModal.error = apiErr(j, '扩展表空间失败')
      return
    }
    lastSql.value = [sql]
    extModal.open = false
    toast('已执行扩展表空间：' + row.name)
    await loadData({ previewName: row.name })
  } catch (e) {
    if (!alive) return
    extModal.error = errText(e)
  } finally {
    if (alive) busy.value = ''
  }
}

function setDefault(row) {
  if (busy.value || !row) return
  actionError.value = ''
  notice.value = 'MySQL / MariaDB 不支持「设为默认表空间」：没有 ALTER DATABASE / ALTER USER ... DEFAULT TABLESPACE 语法（该动作仅适用于 Oracle 等引擎），因此未对 ' +
    row.name + ' 发送任何 SQL。'
}

function openDelete(row) {
  if (busy.value) return
  ui.open = false
  actionError.value = ''
  notice.value = ''
  delModal.row = row
  delModal.error = ''
  delModal.open = true
  ui.previewName = row.name
}
function closeDelete() {
  if (busy.value === 'delete') return
  delModal.open = false
  delModal.error = ''
}
async function confirmDelete() {
  if (busy.value) return
  const row = delModal.row
  const c = curConn.value
  if (!row) return
  if (!c) { delModal.error = '未选择 MySQL / MariaDB 连接'; return }
  delModal.error = ''
  const sql = dropTablespaceSql(row.name)
  busy.value = 'delete'
  try {
    const cid = await ensureOpen(c)
    const j = await reqJson('/api/query', { method: 'POST', body: { connection_id: cid, sql } })
    if (!alive) return
    if (!j || j.ok === false) {
      delModal.error = apiErr(j, '删除表空间失败')
      return
    }
    lastSql.value = [sql]
    delModal.open = false
    if (ui.previewName === row.name) ui.previewName = ''
    toast('表空间已删除：' + row.name)
    await loadData()
  } catch (e) {
    if (!alive) return
    delModal.error = errText(e)
  } finally {
    if (alive) busy.value = ''
  }
}

async function copySql(text) {
  if (!text) return
  const ok = await copyText(text)
  toast(ok ? '已复制到剪贴板' : '复制失败', ok ? '' : 'i-x')
}

onBeforeUnmount(() => {
  alive = false
  if (searchTimer) { clearTimeout(searchTimer); searchTimer = null }
})

loadData()
</script>

<template>
  <div class="pane active" :data-tab="tab && tab.id">
    <div class="pane-body">
      <div class="card">
        <div class="card-h tm-head">
          <svg class="ic"><use href="#i-db"/></svg>表空间
          <span class="muted mono">/api/meta/tablespaces · /api/create/tablespace</span>
          <span class="spacer"></span>
          <label class="field tm-conn-field">连接
            <select class="inp tm-conn-select" :value="selectedConnId" :disabled="loading || !!busy" @change="onConnChange">
              <option v-for="x in conns" :key="x.id" :value="x.id">{{ x.name }} · {{ x.db }}</option>
              <option v-if="curConn && !conns.some(x => x.id === curConn.id)" :value="curConn.id">{{ curConn.name }} · {{ curConn.db }}</option>
            </select>
          </label>
        </div>
      </div>

      <div class="card">
        <div class="card-h tm-title">
          <svg class="ic"><use href="#i-db"/></svg>
          <span class="bk-ttl">表空间与数据文件</span>
          <span class="muted">{{ curConn ? curConn.name : '未选择连接' }} · {{ engineLabel(curConn) }} · /api/meta/tablespaces</span>
          <span class="spacer"></span>
          <span class="badge g">在线 {{ allRows.length }}</span>
          <button class="btn run" :disabled="loading || !!busy || !curConn" @click="toggleNew">
            <svg class="ic"><use href="#i-plus-tab"/></svg>新建表空间
          </button>
        </div>

        <div v-if="ui.open" class="card-b tm-form-wrap">
          <div class="du-sec-t">新建表空间（{{ engineLabel(curConn) }}，属于 {{ curConn ? curConn.name : '—' }}）</div>
          <div class="bk-form tm-form-grid">
            <label class="field">表空间名
              <input class="inp" :value="ui.name" placeholder="例如 ts_report" :disabled="!!busy" @input="onNameInput">
            </label>
            <label class="field tm-span2">数据文件路径
              <input class="inp mono" v-model="ui.path" :placeholder="formDefaultPath" :disabled="!!busy">
            </label>
            <label class="field">初始大小
              <select class="inp" v-model="ui.size" :disabled="!!busy">
                <option v-for="s in SIZES" :key="s" :value="s">{{ s }} MB</option>
              </select>
            </label>
          </div>
          <label class="ur-check">
            <input type="checkbox" v-model="ui.auto" :disabled="!!busy">自动扩展（AUTOEXTEND / FILEGROWTH）
          </label>
          <div class="bk-actions">
            <button class="btn run" :disabled="!!busy || !curConn" @click="createTablespace">
              <svg class="ic"><use href="#i-check"/></svg>{{ busy === 'create' ? '创建中…' : '执行创建' }}
            </button>
            <button class="btn ghost" :disabled="!!busy" @click="copySql(previewSql)">
              <svg class="ic"><use href="#i-copy"/></svg>复制 SQL
            </button>
            <button class="btn ghost" :disabled="!!busy" @click="toggleNew">取消</button>
          </div>
          <div class="tm-note">
            后端 <span class="mono">/api/create/tablespace</span> 当前仅接受 <span class="mono">name</span> 与 <span class="mono">path</span>；
            初始大小与自动扩展控件按参考页保留，但不随请求发送。MySQL 8.4 要求数据文件路径为相对数据目录的 <span class="mono">.ibd</span> 文件名。
          </div>
          <div v-if="createError" class="tm-err">{{ createError }}</div>
        </div>

        <div class="card-b" style="overflow-x:auto">
          <div v-if="actionError" class="tm-err">{{ actionError }}</div>
          <div v-if="notice" class="tm-note tm-warn">{{ notice }}</div>

          <div v-if="allRows.length" class="tm-tools">
            <input class="inp tm-search" v-model="searchInput" placeholder="搜索表空间名 / 类型" aria-label="搜索表空间">
            <span class="muted tm-count">{{ filteredRows.length }} / {{ allRows.length }}</span>
            <button v-if="searchInput" class="btn ghost tm-act" @click="clearSearch">清除搜索</button>
            <span class="spacer"></span>
            <button class="btn ghost" :disabled="loading || !!busy" @click="refresh">
              <svg class="ic"><use href="#i-refresh"/></svg>刷新
            </button>
          </div>

          <div v-if="loading && !allRows.length" class="empty tm-empty">
            <span class="spin"></span><span>正在加载表空间…</span>
          </div>
          <div v-else-if="listError" class="tm-err">{{ listError }}</div>
          <template v-else>
            <div v-if="allRows.length && !filteredRows.length" class="empty tm-empty">
              <svg class="ic"><use href="#i-db"/></svg>
              <b>没有匹配的表空间</b>
              <span>试试其他表空间名称或类型关键词。</span>
              <button class="btn ghost" @click="clearSearch">清除搜索</button>
            </div>
            <div v-else-if="!allRows.length" class="empty tm-empty">
              <svg class="ic"><use href="#i-db"/></svg>
              <b>暂无表空间</b>
              <span>当前连接没有可列出的表空间，或账号缺少 PROCESS 权限。</span>
            </div>
            <template v-else>
              <table class="mini tm-tbl">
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
                  <tr v-for="r in visibleRows" :key="r.name">
                    <td><b class="mono">{{ r.name }}</b></td>
                    <td>
                      <span v-if="r.typeText" class="badge" :class="tablespaceTypeBadge(r.type)" :title="r.type">{{ r.typeText }}</span>
                      <span v-else class="dim">—</span>
                    </td>
                    <td class="mono tm-file" :title="r.file || '后端未返回数据文件路径'">{{ r.fileText }}</td>
                    <td class="mono">{{ r.sizeText }}</td>
                    <td class="mono">{{ r.usedText }}</td>
                    <td>
                      <div class="tm-bar-cell">
                        <div class="bar" style="flex:1"><i :style="{ width: (r.pct == null ? 0 : r.pct) + '%' }"></i></div>
                        <span class="dim mono tm-pct">{{ r.pct == null ? '—' : r.pct + '%' }}</span>
                      </div>
                    </td>
                    <td>{{ r.autoText }}</td>
                    <td>
                      <span class="badge" :class="r.statusBadge" :title="r.statusRaw || '列表接口返回的表空间'">{{ r.statusText }}</span>
                    </td>
                    <td style="text-align:right;white-space:nowrap">
                      <button class="btn ghost tm-act" :disabled="!!busy" @click="showRowSql(r.name)">查看 SQL</button>
                      <button class="btn ghost tm-act" :disabled="!!busy" @click="openExtend(r)">扩展…</button>
                      <button class="btn ghost tm-act" :disabled="!!busy" title="MySQL / MariaDB 不支持设为默认表空间" @click="setDefault(r)">设为默认</button>
                      <button class="btn ghost tm-act" :disabled="!!busy" @click="openDelete(r)">删除</button>
                    </td>
                  </tr>
                </tbody>
              </table>

              <div class="tm-footer">
                <span class="muted">
                  共 {{ filteredRows.length }} 个<template v-if="filteredRows.length !== allRows.length">（全部 {{ allRows.length }} 个）</template>
                  <template v-if="filteredRows.length > renderLimit"> · 已显示前 {{ renderLimit }} 个</template>
                  <template v-if="source"> · 来源 {{ source }}</template>
                </span>
                <button v-if="filteredRows.length > renderLimit" class="btn ghost tm-act" @click="renderLimit += 50">
                  显示更多（剩余 {{ filteredRows.length - renderLimit }}）
                </button>
              </div>
            </template>
          </template>

          <div class="muted tm-foot-note">
            引擎：{{ engineLabel(curConn) }} · 新建 / 扩展数据文件会自动生成对应方言的 SQL 并在下方预览；「删除」会先弹二次确认。
          </div>

          <div v-if="lastSql.length" class="tm-last">
            <div class="du-sec-t">最近执行 SQL</div>
            <pre class="bk-cmd mono">{{ lastSql.join('\n') }}</pre>
          </div>
        </div>
      </div>

      <div v-if="previewSql" class="card">
        <div class="card-h">
          <svg class="ic"><use href="#i-copy"/></svg>
          <span class="bk-ttl">SQL 预览</span>
          <span class="muted">{{ previewTitle }}</span>
          <span class="spacer"></span>
          <button class="btn ghost" @click="copySql(previewSql)">
            <svg class="ic"><use href="#i-copy"/></svg>复制 SQL
          </button>
        </div>
        <div class="card-b">
          <pre class="bk-cmd mono tm-sql">{{ previewSql }}</pre>
        </div>
      </div>
    </div>

    <!-- 扩展数据文件弹窗 -->
    <div v-if="extModal.open" class="modal-backdrop" style="z-index:88" @click.self="closeExtend">
      <div class="modal" style="width:500px" role="dialog" aria-modal="true" aria-label="扩展数据文件">
        <div class="modal-h">
          <svg class="ic"><use href="#i-plus"/></svg>扩展数据文件
          <span class="spacer"></span>
          <button class="icon-btn" title="关闭" :disabled="busy === 'extend'" @click="closeExtend">
            <svg class="ic"><use href="#i-x"/></svg>
          </button>
        </div>
        <div class="modal-b">
          <div class="mono" style="font-weight:600">{{ extModal.row && extModal.row.name }}</div>
          <label class="field">新增数据文件路径
            <input class="inp mono" v-model="extModal.path" :placeholder="extDefaultPath" :disabled="busy === 'extend'">
          </label>
          <div class="muted" style="font-size:11.5px">
            将调用真实后端 <span class="mono">POST /api/query</span> 执行 ALTER TABLESPACE；若当前引擎 / 表空间类型不支持，后端原始错误会显示在此。
          </div>
          <pre class="bk-cmd mono">{{ extSql }}</pre>
          <div v-if="extModal.error" class="tm-err">{{ extModal.error }}</div>
        </div>
        <div class="modal-f">
          <button class="btn ghost" :disabled="busy === 'extend'" @click="closeExtend">取消</button>
          <span class="spacer"></span>
          <button class="btn run" :disabled="busy === 'extend'" @click="confirmExtend">
            <svg class="ic"><use href="#i-check"/></svg>{{ busy === 'extend' ? '执行中…' : '执行扩展' }}
          </button>
        </div>
      </div>
    </div>

    <!-- 删除确认弹窗 -->
    <div v-if="delModal.open" class="modal-backdrop" style="z-index:90" @click.self="closeDelete">
      <div class="modal" style="width:460px" role="alertdialog" aria-modal="true" aria-label="删除表空间确认">
        <div class="modal-h">
          <span>删除表空间？</span>
          <span class="spacer"></span>
          <button class="icon-btn" title="关闭" :disabled="busy === 'delete'" @click="closeDelete">
            <svg class="ic"><use href="#i-x"/></svg>
          </button>
        </div>
        <div class="modal-b">
          <div class="mono" style="font-weight:600">{{ delModal.row && delModal.row.name }}</div>
          <div class="muted" style="font-size:12px">
            将调用真实后端 <span class="mono">POST /api/query</span> 执行 DROP TABLESPACE，此操作不可撤销。
          </div>
          <pre class="bk-cmd mono">{{ delSql }}</pre>
          <div v-if="delModal.error" class="tm-err">{{ delModal.error }}</div>
        </div>
        <div class="modal-f">
          <button class="btn ghost" :disabled="busy === 'delete'" @click="closeDelete">取消</button>
          <span class="spacer"></span>
          <button class="btn danger" :disabled="busy === 'delete'" @click="confirmDelete">
            <svg class="ic"><use href="#i-tr"/></svg>{{ busy === 'delete' ? '删除中…' : '确认删除' }}
          </button>
        </div>
      </div>
    </div>
  </div>
</template>

<style scoped>
.tm-head { flex-wrap: wrap; row-gap: 6px; }
.tm-conn-field { flex-direction: row; align-items: center; gap: 6px; margin: 0; }
.tm-conn-select { width: 210px; height: 28px; }
.tm-title { flex-wrap: wrap; row-gap: 6px; }
.tm-form-wrap {
  border-bottom: 1px solid var(--border-soft);
  background: color-mix(in srgb, var(--accent) 4%, transparent);
}
.tm-form-grid { grid-template-columns: repeat(4, minmax(0, 1fr)); }
.tm-span2 { grid-column: span 2; }
.tm-form-grid .inp { width: 100%; height: 28px; box-sizing: border-box; min-width: 0; }
.tm-note {
  margin-top: 8px;
  font-size: 11.5px;
  line-height: 1.5;
  color: var(--fg-muted);
  padding: 7px 9px;
  border-radius: var(--r-sm);
  background: var(--muted);
  border: 1px solid var(--border-soft);
}
.tm-warn { color: var(--warn); }
.tm-err {
  margin-top: 8px;
  font-size: 11.5px;
  line-height: 1.5;
  color: var(--danger);
  white-space: pre-wrap;
  word-break: break-word;
}
.tm-tools { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; margin-bottom: 8px; }
.tm-search { width: 190px; height: 28px; font-size: 11.5px; }
.tm-count { font-size: 11.5px; }
.tm-empty { min-height: 140px; padding: 16px 8px; }
.tm-tbl th, .tm-tbl td { white-space: nowrap; }
.tm-file { font-size: 11px; }
.tm-bar-cell { display: flex; align-items: center; gap: 6px; }
.tm-pct { font-size: 10.5px; white-space: nowrap; }
.tm-act { height: 24px; font-size: 11.5px; padding: 0 6px; }
.tm-footer {
  display: flex;
  align-items: center;
  justify-content: space-between;
  gap: 8px;
  flex-wrap: wrap;
  margin-top: 8px;
  font-size: 11.5px;
}
.tm-foot-note { font-size: 12px; margin-top: 8px; }
.tm-last { margin-top: 10px; }
.tm-sql { margin: 0; }
.btn:disabled { opacity: .5; cursor: not-allowed; }
@media (max-width: 900px) {
  .tm-form-grid { grid-template-columns: repeat(2, minmax(0, 1fr)); }
  .tm-span2 { grid-column: 1 / -1; }
}
@media (max-width: 700px) {
  .tm-conn-field { width: 100%; }
  .tm-conn-select { width: 100% !important; flex: 1; min-width: 0; }
  .tm-search { width: 100%; flex: 1; min-width: 120px; }
  .tm-form-grid { grid-template-columns: 1fr; }
  .tm-span2 { grid-column: auto; }
}
</style>
