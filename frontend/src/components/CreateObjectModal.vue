<script setup>
import { computed, reactive, ref, watch, onMounted, onBeforeUnmount, nextTick } from 'vue'
import { S, connById, ensureOpen, refreshConnTree, closeCreateModal, toast } from '../store'
import { api, enc } from '../api'
import { DESIGN_ENGINE_NAMES, designQIdent, designQTable, normDesignEngine } from '../design'

const form = reactive({
  name: '', schema: '', engine: 'InnoDB', charset: 'utf8mb4', comment: '',
  select: '', type: 'PROCEDURE', params: '', returns: '', body: '',
  schedule: 'EVERY 1 DAY', timing: 'BEFORE', event: 'INSERT', table: '', statement: '',
  collation: 'utf8mb4_unicode_ci', collection: 'init', extension: '', path: ''
})
const cols = ref([{ name: 'id', type: 'INT', notNull: true, autoInc: true, pk: true, def: '', comment: '' }])
const charsets = ref([])
const busy = ref(false)
const previewing = ref(false)
const error = ref('')
const previewSql = ref('')
const nameRef = ref(null)
const titleMap = {
  database: '新建数据库', table: '新建表', view: '新建视图', routine: '新建例程',
  event: '新建事件', trigger: '新建触发器', schema: '新建 Schema', sequence: '新建序列', extension: '安装扩展（插件）', collection: '新建集合', tablespace: '新建表空间'
}
const hintMap = {
  database: 'POST /api/create/database · 真实执行 CREATE DATABASE 并刷新对象树',
  table: 'POST /api/create/table · 列定义将按引擎方言生成 CREATE TABLE',
  view: 'POST /api/create/view · 真实创建视图',
  routine: 'POST /api/create/routine · MySQL/MariaDB 例程',
  event: 'POST /api/create/event · MySQL/MariaDB 事件',
  trigger: 'POST /api/alter/trigger（action=create） · 真实创建触发器',
  schema: 'POST /api/query · CREATE SCHEMA',
  sequence: 'POST /api/query · CREATE SEQUENCE',
  extension: 'POST /api/query · CREATE EXTENSION IF NOT EXISTS',
  collection: 'POST /api/mongo/collection（action=create） · 在当前数据库创建集合',
  tablespace: 'POST /api/create/tablespace · MySQL 表空间'
}

const conn = computed(() => connById(S.createModal.connId))
const eng = computed(() => normDesignEngine((conn.value && conn.value.db) || 'mysql'))
const engName = computed(() => DESIGN_ENGINE_NAMES[eng.value] || eng.value)
const mode = computed(() => S.createModal.mode || 'database')
const title = computed(() => titleMap[mode.value] || '新建对象')
const isMy = computed(() => eng.value === 'mysql' || eng.value === 'mariadb')
const schema = computed(() => form.schema || (conn.value && conn.value.dbname) || '')

function init() {
  const opts = S.createModal || {}
  Object.assign(form, {
    name: '', schema: opts.schema || (conn.value && conn.value.dbname) || '',
    engine: 'InnoDB', charset: 'utf8mb4', comment: '',
    select: '', type: 'PROCEDURE', params: '', returns: '', body: '',
    schedule: 'EVERY 1 DAY', timing: 'BEFORE', event: 'INSERT', table: '', statement: '',
    collation: 'utf8mb4_unicode_ci', collection: 'init', extension: '', path: ''
  })
  cols.value = [
    { name: 'id', type: isMy.value ? 'INT' : (eng.value === 'postgres' ? 'INTEGER' : 'INT'), notNull: true, autoInc: true, pk: true, def: '', comment: '' },
    { name: 'name', type: isMy.value ? 'VARCHAR(64)' : (eng.value === 'postgres' ? 'VARCHAR(64)' : 'VARCHAR(64)'), notNull: false, autoInc: false, pk: false, def: '', comment: '' }
  ]
  if (opts.presets && typeof opts.presets === 'object') Object.assign(form, opts.presets)
  error.value = ''; previewSql.value = ''; busy.value = false; previewing.value = false
  nextTick(() => { const el = nameRef.value; if (el) { el.focus(); } })
  loadCharsets()
}

async function loadCharsets() {
  charsets.value = []
  if (!isMy.value || !conn.value) return
  try {
    const cid = await ensureOpen(conn.value)
    const j = await api('/api/meta/charsets?' + enc({ connection_id: cid }))
    if (j && j.ok !== false && Array.isArray(j.charsets)) charsets.value = j.charsets
  } catch (e) { /* 保留内置默认字符集 */ }
}
const FALLBACK_CHARSETS = [
  { charset: 'utf8mb4', default_collation: 'utf8mb4_unicode_ci', description: 'UTF-8 Unicode' },
  { charset: 'utf8', default_collation: 'utf8_general_ci', description: 'UTF-8' },
  { charset: 'gbk', default_collation: 'gbk_chinese_ci', description: 'GBK' },
  { charset: 'latin1', default_collation: 'latin1_swedish_ci', description: 'Latin1' }
]
const charsetOptions = computed(() => {
  if (!charsets.value.length) return FALLBACK_CHARSETS
  const prefer = ['utf8mb4', 'utf8mb3', 'utf8', 'gbk', 'latin1', 'binary']
  const sorted = charsets.value.slice().sort((a, b) => {
    const ia = prefer.indexOf(a.charset), ib = prefer.indexOf(b.charset)
    return (ia < 0 ? 999 : ia) - (ib < 0 ? 999 : ib)
  })
  return sorted
})
function onCharsetChange() {
  const hit = charsetOptions.value.find(x => x.charset === form.charset)
  if (hit && hit.default_collation) form.collation = hit.default_collation
}
function validateName(label) {
  const n = String(form.name || '').trim()
  if (!n) { error.value = '请输入' + (label || '名称'); return false }
  if (/[;`'"\s]/.test(n)) { error.value = '名称不能包含空格、引号、反引号或分号'; return false }
  return true
}
function validateTable() {
  if (!validateName('表名')) return false
  const seen = new Set()
  for (const c of cols.value) {
    const n = String(c.name || '').trim()
    if (!n) { error.value = '列名不能为空'; return false }
    if (!/^[A-Za-z_][A-Za-z0-9_]*$/.test(n)) { error.value = '列名需以字母或下划线开头：' + n; return false }
    if (seen.has(n.toLowerCase())) { error.value = '列名重复：' + n; return false }
    seen.add(n.toLowerCase())
    if (!String(c.type || '').trim()) { error.value = '列 ' + n + ' 缺少类型'; return false }
  }
  if (!cols.value.length) { error.value = '至少需要一列'; return false }
  return true
}
function buildTableBody(cid, preview) {
  const pk = cols.value.filter(c => c.pk).map(c => String(c.name || '').trim()).filter(Boolean)
  const columns = cols.value.map(c => {
    let s = String(c.name || '').trim() + ' ' + String(c.type || '').trim()
    if (c.notNull) s += ' NOT NULL'
    if (c.autoInc) s += ' AUTO_INCREMENT'
    if (form.comment && isMy.value) { /* 表注释由 build_create_table 的 comment 参数处理 */ }
    return s
  })
  const body = {
    connection_id: cid, database: S.createModal.database || '', schema: schema.value, name: String(form.name || '').trim(),
    engine: form.engine || 'InnoDB', charset: form.charset || 'utf8mb4',
    comment: form.comment || '', columns, primary_key: pk, preview: !!preview
  }
  return body
}
async function requestCreate(preview) {
  if (!conn.value) throw new Error('连接不存在')
  const cid = await ensureOpen(conn.value)
  const m = mode.value
  if (m === 'database') {
    if (eng.value === 'sqlite') throw new Error('SQLite 的数据库是本地文件，无法通过 CREATE DATABASE 新建')
    if (eng.value === 'mongo') {
      return api('/api/mongo/collection', { method: 'POST', body: { connection_id: cid, database: form.name.trim(), collection: (form.collection || 'init').trim() || 'init', action: 'create' } })
    }
    if (eng.value === 'redis') throw new Error('Redis 通过 SELECT <n> 切换 0–15 号库，不支持新建数据库')
    if (!validateName('数据库名')) throw new Error(error.value)
    const body = { connection_id: cid, name: form.name.trim(), preview: !!preview }
    if (isMy.value) { body.charset = form.charset || 'utf8mb4'; body.collation = form.collation || 'utf8mb4_unicode_ci' }
    return api('/api/create/database', { method: 'POST', body })
  }
  if (m === 'table') {
    if (!validateTable()) throw new Error(error.value)
    return api('/api/create/table', { method: 'POST', body: buildTableBody(cid, preview) })
  }
  if (m === 'view') {
    if (!validateName('视图名')) throw new Error(error.value)
    if (!String(form.select || '').trim()) throw new Error('请输入 SELECT 定义')
    return api('/api/create/view', { method: 'POST', body: { connection_id: cid, database: S.createModal.database || '', schema: schema.value, name: form.name.trim(), select: String(form.select).trim(), preview: !!preview } })
  }
  if (m === 'routine') {
    if (!validateName('例程名')) throw new Error(error.value)
    if (!String(form.body || '').trim()) throw new Error('请输入例程主体（例如 BEGIN SELECT 1; END）')
    const body = { connection_id: cid, database: S.createModal.database || '', schema: schema.value, name: form.name.trim(), type: String(form.type || 'PROCEDURE').toUpperCase(), params: form.params || '', body: String(form.body).trim() }
    if (body.type === 'FUNCTION') body.returns = form.returns || ''
    return api('/api/create/routine', { method: 'POST', body })
  }
  if (m === 'event') {
    if (!validateName('事件名')) throw new Error(error.value)
    if (!String(form.schedule || '').trim()) throw new Error('请输入调度（例如 EVERY 1 DAY）')
    if (!String(form.body || '').trim()) throw new Error('请输入事件 DO 语句')
    if (preview) {
      return api('/api/alter/event', { method: 'POST', body: { connection_id: cid, database: S.createModal.database || '', schema: schema.value, name: form.name.trim(), action: 'create', schedule: form.schedule.trim(), body: form.body.trim(), preview: true } })
    }
    return api('/api/create/event', { method: 'POST', body: { connection_id: cid, database: S.createModal.database || '', schema: schema.value, name: form.name.trim(), schedule: form.schedule.trim(), body: form.body.trim() } })
  }
  if (m === 'trigger') {
    if (!validateName('触发器名')) throw new Error(error.value)
    if (!String(form.table || '').trim()) throw new Error('请输入表名')
    if (!String(form.statement || '').trim()) throw new Error('请输入触发器语句')
    return api('/api/alter/trigger', { method: 'POST', body: { connection_id: cid, database: S.createModal.database || '', schema: schema.value, name: form.name.trim(), action: 'create', timing: form.timing || 'BEFORE', event: form.event || 'INSERT', table: form.table.trim(), statement: form.statement.trim(), preview: !!preview } })
  }
  if (m === 'schema') {
    if (!validateName('Schema 名')) throw new Error(error.value)
    return api('/api/query', { method: 'POST', body: { connection_id: cid, sql: 'CREATE SCHEMA ' + designQIdent(eng.value, form.name.trim()) } })
  }
  if (m === 'sequence') {
    if (!validateName('序列名')) throw new Error(error.value)
    return api('/api/query', { method: 'POST', body: { connection_id: cid, sql: 'CREATE SEQUENCE ' + designQTable(eng.value, schema.value, form.name.trim()) + ' START WITH 1 INCREMENT BY 1' } })
  }
  if (m === 'extension') {
    const nm = String(form.extension || form.name || '').trim()
    if (!/^[A-Za-z_][A-Za-z0-9_]*$/.test(nm)) throw new Error('扩展名只能包含字母/数字/下划线')
    return api('/api/query', { method: 'POST', body: { connection_id: cid, sql: 'CREATE EXTENSION IF NOT EXISTS ' + designQIdent(eng.value, nm) } })
  }
  if (m === 'collection') {
    if (!validateName('集合名')) throw new Error(error.value)
    return api('/api/mongo/collection', { method: 'POST', body: { connection_id: cid, collection: form.name.trim(), action: 'create' } })
  }
  if (m === 'tablespace') {
    if (!validateName('表空间名')) throw new Error(error.value)
    if (!String(form.path || '').trim()) throw new Error('请输入数据文件路径')
    return api('/api/create/tablespace', { method: 'POST', body: { connection_id: cid, name: form.name.trim(), path: String(form.path).trim() } })
  }
  throw new Error('未知对象类型：' + m)
}

function extractError(j) {
  if (!j) return '服务端无响应'
  if (j.ok === false) return (j.code ? '[' + j.code + '] ' : '') + (j.error || j.message || '操作失败')
  return ''
}

async function doPreview() {
  if (previewing.value) return
  error.value = ''; previewSql.value = ''
  previewing.value = true
  try {
    const j = await requestCreate(true)
    if (j && j.ok === false) throw new Error(extractError(j))
    previewSql.value = j.sql ? (Array.isArray(j.sql) ? j.sql.join('\n') : String(j.sql)) : ''
    if (!previewSql.value) previewSql.value = '// 该接口不返回 SQL 预览'
  } catch (e) { error.value = e.message || String(e) }
  finally { previewing.value = false }
}

async function submit() {
  if (busy.value) return
  error.value = ''; previewSql.value = ''
  busy.value = true
  try {
    const j = await requestCreate(false)
    if (!j || j.ok === false) throw new Error(extractError(j))
    const c0 = conn.value
    const dbName = mode.value === 'database' ? form.name.trim() : schema.value
    toast('已创建' + title.value.replace(/^新建/, '') + '：' + (form.name.trim() || form.collection) + (j.sql ? '（' + j.sql.slice(0, 160) + (j.sql.length > 160 ? '…' : '') + '）' : ''), 'i-check')
    closeCreateModal()
    if (c0) await refreshConnTree(c0, dbName, { forceOpen: true, expandObject: mode.value === 'table' ? form.name.trim() : '' })
  } catch (e) {
    error.value = e.message || String(e)
    toast('创建失败：' + error.value, 'i-x')
  } finally { busy.value = false }
}
function close() { if (!busy.value) closeCreateModal() }
function onKey(e) { if (e.key === 'Escape' && !busy.value) close() }
function addCol() { cols.value.push({ name: '', type: isMy.value ? 'VARCHAR(64)' : 'VARCHAR(64)', notNull: false, autoInc: false, pk: false, def: '', comment: '' }) }
function delCol(i) { cols.value.splice(i, 1) }
onMounted(() => { document.addEventListener('keydown', onKey); init() })
onBeforeUnmount(() => document.removeEventListener('keydown', onKey))
watch(() => [S.createModal.open, S.createModal.mode, S.createModal.schema], () => { if (S.createModal.open) init() })
</script>

<template>
  <div class="idx-modal" id="createObjModal" @click.self="close">
    <div class="idx-modal-card" role="dialog" aria-modal="true" :aria-label="title" style="width:min(680px,100%)">
      <div class="idx-modal-hd">
        <svg class="ic"><use href="#i-plus"/></svg>
        <span>{{ title }}</span>
        <span class="muted" style="font-weight:400;font-size:11.5px">{{ conn ? conn.name : '' }} · {{ engName }}<template v-if="mode !== 'database' && mode !== 'collection'"> · {{ schema }}</template></span>
        <button class="dm-close" type="button" id="createClose" aria-label="关闭" @click="close"><svg class="ic"><use href="#i-x"/></svg></button>
      </div>
      <div class="idx-modal-b">
        <div class="cf-target" style="margin-bottom:10px">{{ hintMap[mode] }}</div>

        <template v-if="mode === 'database'">
          <div class="create-grid">
            <label class="field">数据库名
              <input class="inp mono" id="createName" ref="nameRef" v-model="form.name" placeholder="例如 app_db" autocomplete="off" spellcheck="false">
            </label>
            <label v-if="isMy" class="field">字符集
              <select class="inp" id="createCharset" v-model="form.charset" @change="onCharsetChange">
                <option v-for="c in charsetOptions" :key="c.charset" :value="c.charset">{{ c.charset }}{{ c.description ? ' · ' + c.description : '' }}</option>
              </select>
            </label>
            <label v-if="isMy" class="field">排序规则
              <input class="inp mono" id="createCollation" v-model="form.collation" list="createCollationList" placeholder="utf8mb4_unicode_ci">
              <datalist id="createCollationList">
                <option v-for="c in charsetOptions" :key="'coll' + c.charset" :value="c.default_collation"></option>
              </datalist>
            </label>
            <label v-if="eng === 'mongo'" class="field">初始集合
              <input class="inp mono" v-model="form.collection" placeholder="init">
            </label>
          </div>
          <div class="muted" style="font-size:11.5px;margin-top:8px">
            <template v-if="eng === 'sqlite'">SQLite 的数据库就是本地文件，请在连接弹窗中新建或打开另一个 .db 文件。</template>
            <template v-else-if="eng === 'mongo'">MongoDB 在首次创建集合时落库（POST /api/mongo/collection，使用当前连接会话的数据库）。</template>
            <template v-else-if="eng === 'postgres'">PostgreSQL 将在当前连接实例上执行 CREATE DATABASE；名称建议小写字母/数字/下划线。</template>
            <template v-else>将调用 POST /api/create/database 在目标实例上真实创建数据库，并刷新对象树。</template>
          </div>
        </template>

        <template v-else-if="mode === 'table'">
          <div class="create-grid">
            <label class="field">表名
              <input class="inp mono" id="createName" ref="nameRef" v-model="form.name" placeholder="例如 new_table" autocomplete="off" spellcheck="false">
            </label>
            <label v-if="isMy" class="field">存储引擎
              <select class="inp" v-model="form.engine"><option>InnoDB</option><option>MyISAM</option><option>MEMORY</option></select>
            </label>
            <label v-if="isMy" class="field">字符集
              <select class="inp" v-model="form.charset">
                <option v-for="c in charsetOptions.slice(0, 20)" :key="c.charset" :value="c.charset">{{ c.charset }}</option>
              </select>
            </label>
            <label v-if="isMy" class="field">表注释
              <input class="inp" v-model="form.comment" placeholder="可选">
            </label>
          </div>
          <div class="create-sec-h"><span>字段定义</span><span class="spacer"></span><button class="btn ghost" type="button" @click="addCol"><svg class="ic"><use href="#i-plus"/></svg>添加字段</button></div>
          <div class="create-cols">
            <div v-for="(c, i) in cols" :key="i" class="create-col-row">
              <input class="inp mono" v-model="c.name" placeholder="字段名" autocomplete="off" spellcheck="false">
              <input class="inp mono" v-model="c.type" placeholder="类型，如 VARCHAR(64)" autocomplete="off" spellcheck="false">
              <label class="sw"><input type="checkbox" v-model="c.notNull"><span>非空</span></label>
              <label class="sw"><input type="checkbox" v-model="c.autoInc"><span>自增</span></label>
              <label class="sw"><input type="checkbox" v-model="c.pk"><span>主键</span></label>
              <button class="icon-btn" type="button" title="删除字段" @click="delCol(i)"><svg class="ic"><use href="#i-x"/></svg></button>
            </div>
          </div>
        </template>

        <template v-else-if="mode === 'view'">
          <label class="field">视图名
            <input class="inp mono" id="createName" ref="nameRef" v-model="form.name" placeholder="例如 v_active_users" autocomplete="off" spellcheck="false">
          </label>
          <label class="field" style="margin-top:10px">SELECT 定义
            <textarea class="sql-editor" id="createViewSelect" v-model="form.select" rows="7" placeholder="SELECT * FROM ..." spellcheck="false"></textarea>
          </label>
        </template>

        <template v-else-if="mode === 'routine'">
          <div class="create-grid">
            <label class="field">例程名
              <input class="inp mono" id="createName" ref="nameRef" v-model="form.name" placeholder="例如 sp_demo" autocomplete="off" spellcheck="false">
            </label>
            <label class="field">类型
              <select class="inp" v-model="form.type"><option value="PROCEDURE">PROCEDURE</option><option value="FUNCTION">FUNCTION</option></select>
            </label>
            <label class="field">参数
              <input class="inp mono" v-model="form.params" placeholder="IN a INT">
            </label>
            <label v-if="form.type === 'FUNCTION'" class="field">返回类型
              <input class="inp mono" v-model="form.returns" placeholder="INT">
            </label>
          </div>
          <label class="field" style="margin-top:10px">例程主体
            <textarea class="sql-editor" id="createRoutineBody" v-model="form.body" rows="6" placeholder="BEGIN&#10;  SELECT 1;&#10;END" spellcheck="false"></textarea>
          </label>
        </template>

        <template v-else-if="mode === 'event'">
          <div class="create-grid">
            <label class="field">事件名
              <input class="inp mono" id="createName" ref="nameRef" v-model="form.name" placeholder="例如 ev_cleanup" autocomplete="off" spellcheck="false">
            </label>
            <label class="field">调度 ON SCHEDULE
              <input class="inp mono" v-model="form.schedule" placeholder="EVERY 1 DAY">
            </label>
          </div>
          <label class="field" style="margin-top:10px">主体 DO
            <textarea class="sql-editor" v-model="form.body" rows="4" placeholder="SELECT 1" spellcheck="false"></textarea>
          </label>
        </template>

        <template v-else-if="mode === 'trigger'">
          <div class="create-grid">
            <label class="field">触发器名
              <input class="inp mono" id="createName" ref="nameRef" v-model="form.name" placeholder="例如 trg_demo" autocomplete="off" spellcheck="false">
            </label>
            <label class="field">表名
              <input class="inp mono" v-model="form.table" placeholder="例如 users">
            </label>
            <label class="field">时机
              <select class="inp" v-model="form.timing"><option>BEFORE</option><option>AFTER</option><option>INSTEAD OF</option></select>
            </label>
            <label class="field">事件
              <select class="inp" v-model="form.event"><option>INSERT</option><option>UPDATE</option><option>DELETE</option></select>
            </label>
          </div>
          <label class="field" style="margin-top:10px">FOR EACH ROW 语句
            <textarea class="sql-editor" v-model="form.statement" rows="4" placeholder="SET NEW.id = NEW.id;" spellcheck="false"></textarea>
          </label>
        </template>

        <template v-else-if="mode === 'schema' || mode === 'sequence'">
          <label class="field">{{ mode === 'schema' ? 'Schema 名称' : '序列名称' }}
            <input class="inp mono" id="createName" ref="nameRef" v-model="form.name" placeholder="例如 new_schema" autocomplete="off" spellcheck="false">
          </label>
        </template>

        <template v-else-if="mode === 'extension'">
          <label class="field">扩展名
            <input class="inp mono" id="createName" ref="nameRef" v-model="form.extension" placeholder="例如 pg_stat_statements" autocomplete="off" spellcheck="false">
          </label>
        </template>

        <template v-else-if="mode === 'collection'">
          <label class="field">集合名
            <input class="inp mono" id="createName" ref="nameRef" v-model="form.name" placeholder="例如 users" autocomplete="off" spellcheck="false">
          </label>
        </template>

        <template v-else-if="mode === 'tablespace'">
          <div class="create-grid">
            <label class="field">表空间名
              <input class="inp mono" id="createName" ref="nameRef" v-model="form.name" placeholder="例如 ts_new" autocomplete="off" spellcheck="false">
            </label>
            <label class="field">数据文件路径
              <input class="inp mono" v-model="form.path" placeholder="/data/ts_new.ibd" autocomplete="off" spellcheck="false">
            </label>
          </div>
        </template>

        <div v-if="error" class="idx-error-box" id="createError">创建失败：{{ error }}</div>
        <div v-if="previewSql" class="create-preview">
          <div class="sql-exp-label" style="margin-bottom:4px">SQL 预览（后台返回）</div>
          <pre class="sql-preview" id="createPreview">{{ previewSql }}</pre>
        </div>
      </div>
      <div class="idx-modal-ft">
        <span class="idx-modal-tip">{{ mode === 'database' && eng === 'sqlite' ? '' : '真实调用后端接口，失败时显示后端错误原文' }}</span>
        <button class="btn ghost" type="button" id="createCancel" @click="close">取消</button>
        <button v-if="mode === 'database' || mode === 'table' || mode === 'view' || mode === 'event' || mode === 'trigger'" class="btn ghost" type="button" id="createPreviewBtn" :disabled="previewing || busy || (mode === 'database' && eng === 'sqlite')" @click="doPreview">
          <svg class="ic"><use href="#i-eye"/></svg>{{ previewing ? '预览中…' : '预览 SQL' }}
        </button>
        <button class="btn run" type="button" id="createOk" :disabled="busy || previewing || (mode === 'database' && eng === 'sqlite')" :class="{ 'is-running': busy }" @click="submit">
          <svg class="ic"><use href="#i-check"/></svg>{{ busy ? '创建中…' : '创建' }}
        </button>
      </div>
    </div>
  </div>
</template>
