<script setup>
import { computed, ref, watch, onMounted, onBeforeUnmount } from 'vue'
import { S, connById, ensureOpen, refreshConnTree, toast } from '../store'
import { api, enc } from '../api'

const content = ref('')
const routineType = ref('PROCEDURE')
const loading = ref(false)
const error = ref('')
const previewSql = ref('')
const previewErr = ref('')
const busy = ref(false)
let loadedKey = ''

const state = computed(() => S.objDesign || {})
const conn = computed(() => connById(state.value.connId))
const type = computed(() => state.value.type || 'view')
const typeName = computed(() => ({ view: '视图', fn: '例程', tr: '触发器', ev: '事件', routine: '例程' }[type.value] || '对象'))
const path = computed(() => ({ view: '/api/alter/view', fn: '/api/alter/routine', routine: '/api/alter/routine', tr: '/api/alter/trigger', ev: '/api/alter/event' }[type.value] || '/api/alter/view'))
const isView = computed(() => type.value === 'view' || type.value === 'routine')
const sqlHint = computed(() => isView.value ? '仅编辑 SELECT 定义（不含 CREATE VIEW ... AS）' : '完整 CREATE / ALTER 语句（由后端按方言处理 OR REPLACE 等）')

async function loadDef() {
  const st = state.value
  if (!st.open || !conn.value) return
  const key = [st.connId, st.schema, st.type, st.name].join('|')
  if (loadedKey === key) return
  loadedKey = key
  loading.value = true; error.value = ''; previewSql.value = ''; previewErr.value = ''
  try {
    const cid = await ensureOpen(conn.value)
    const map = { view: 'views', fn: 'routines', routine: 'routines', tr: 'triggers', ev: 'events' }
    const ep = map[type.value] || 'views'
    const j = await api('/api/meta/' + ep + '?' + enc({ connection_id: cid, schema: st.schema }))
    if (!j || j.ok === false) throw new Error((j && j.error) || '读取对象定义失败')
    const list = j[ep] || []
    const hit = list.find(x => (typeof x === 'string' ? x : x.name) === st.name)
    if (!hit || typeof hit === 'string') throw new Error('未找到对象定义：' + st.name)
    if (type.value === 'view') {
      content.value = hit.definition || (hit.ddl || '').replace(/^CREATE\s+(?:OR\s+REPLACE\s+)?VIEW[\s\S]*?\s+AS\s+/i, '')
    } else {
      content.value = hit.ddl || ''
      if (type.value === 'fn' || type.value === 'routine') routineType.value = String(hit.type || 'PROCEDURE').toUpperCase()
    }
    if (!content.value) throw new Error('后端未返回该对象的定义内容')
  } catch (e) {
    error.value = e.message || String(e)
  } finally { loading.value = false }
}

function bodyFor(preview) {
  const st = state.value
  if (!content.value.trim()) throw new Error('定义内容不能为空')
  const common = { connection_id: '', schema: st.schema, name: st.name, preview: !!preview }
  if (type.value === 'view') return Object.assign(common, { select: content.value.trim(), select_sql: content.value.trim() })
  if (type.value === 'fn' || type.value === 'routine') return Object.assign(common, { type: routineType.value, definition: content.value.trim() })
  if (type.value === 'tr') return Object.assign(common, { definition: content.value.trim() })
  if (type.value === 'ev') return Object.assign(common, { definition: content.value.trim() })
  return common
}

async function doPreview() {
  if (busy.value) return
  previewErr.value = ''; previewSql.value = ''
  try {
    const cid = await ensureOpen(conn.value)
    const j = await api(path.value, { method: 'POST', body: Object.assign(bodyFor(true), { connection_id: cid }) })
    if (!j || j.ok === false) throw new Error(((j && j.code) ? '[' + j.code + '] ' : '') + ((j && j.error) || '预览失败'))
    previewSql.value = (j.sql || []).join('\n')
  } catch (e) { previewErr.value = e.message || String(e) }
}
async function applyDef() {
  if (busy.value) return
  error.value = ''; previewErr.value = ''
  busy.value = true
  try {
    const cid = await ensureOpen(conn.value)
    const j = await api(path.value, { method: 'POST', body: Object.assign(bodyFor(false), { connection_id: cid }) })
    if (!j || j.ok === false) throw new Error(((j && j.code) ? '[' + j.code + '] ' : '') + ((j && j.error) || '应用失败'))
    toast('已保存' + typeName.value + '定义：' + state.value.name + '（执行 ' + ((j.sql || []).length) + ' 条 SQL）', 'i-check')
    close()
    if (conn.value) await refreshConnTree(conn.value, state.value.schema)
  } catch (e) {
    error.value = e.message || String(e)
    toast('保存失败：' + error.value, 'i-x')
  } finally { busy.value = false }
}
function close() { S.objDesign.open = false; loadedKey = '' }
function onKey(e) { if (e.key === 'Escape' && !busy.value) close() }
onMounted(() => { document.addEventListener('keydown', onKey); loadDef() })
onBeforeUnmount(() => document.removeEventListener('keydown', onKey))
watch(() => [S.objDesign.open, S.objDesign.connId, S.objDesign.schema, S.objDesign.name, S.objDesign.type], loadDef)
</script>

<template>
  <div v-if="S.objDesign.open" class="idx-modal" id="objDefModal" @click.self="close">
    <div class="idx-modal-card" role="dialog" aria-modal="true" :aria-label="'设计' + typeName" style="width:min(760px,100%)">
      <div class="idx-modal-hd">
        <svg class="ic"><use href="#i-edit"/></svg>
        <span>设计{{ typeName }} · {{ state.name }}</span>
        <span class="muted" style="font-weight:400;font-size:11.5px">{{ conn ? conn.name : '' }} · {{ state.schema }} · {{ path }}</span>
        <button class="dm-close" type="button" id="objDefClose" aria-label="关闭" @click="close"><svg class="ic"><use href="#i-x"/></svg></button>
      </div>
      <div class="idx-modal-b">
        <div v-if="loading" class="muted" style="font-size:12px">正在读取对象定义…</div>
        <template v-else-if="!error">
          <div v-if="type === 'fn' || type === 'routine'" class="create-grid" style="margin-bottom:10px">
            <label class="field">例程类型
              <select class="inp" v-model="routineType"><option value="PROCEDURE">PROCEDURE</option><option value="FUNCTION">FUNCTION</option></select>
            </label>
          </div>
          <label class="field">{{ type === 'ev' ? '事件定义（完整 CREATE / ALTER EVENT）' : (type === 'tr' ? '触发器定义（完整 CREATE / ALTER TRIGGER）' : (type === 'view' ? 'SELECT 定义' : '例程定义（完整 CREATE / ALTER 语句）')) }}
            <textarea class="sql-editor" id="objDefContent" v-model="content" rows="14" spellcheck="false" style="margin-top:6px"></textarea>
          </label>
          <div class="muted" style="font-size:11.5px;margin-top:6px">{{ sqlHint }}</div>
          <div v-if="error" class="idx-error-box" id="objDefError">{{ error }}</div>
          <div v-if="previewErr" class="idx-error-box" id="objDefPreviewError">预览失败：{{ previewErr }}</div>
          <div v-if="previewSql" class="create-preview">
            <div class="sql-exp-label" style="margin-bottom:4px">SQL 预览（后台 / preview=true 返回）</div>
            <pre class="sql-preview" id="objDefPreview">{{ previewSql }}</pre>
          </div>
        </template>
        <div v-else class="idx-error-box" id="objDefLoadError">读取失败：{{ error }}</div>
      </div>
      <div class="idx-modal-ft">
        <span class="idx-modal-tip">由后台按真实方言生成并执行 {{ path }}</span>
        <button class="btn ghost" type="button" @click="close">取消</button>
        <button class="btn ghost" type="button" id="objDefPreviewBtn" :disabled="loading || !!error || busy" @click="doPreview"><svg class="ic"><use href="#i-eye"/></svg>预览 SQL</button>
        <button class="btn run" type="button" id="objDefApplyBtn" :disabled="loading || !!error || busy" :class="{ 'is-running': busy }" @click="applyDef">
          <svg class="ic"><use href="#i-check"/></svg>{{ busy ? '应用中…' : '应用更改' }}
        </button>
      </div>
    </div>
  </div>
</template>
