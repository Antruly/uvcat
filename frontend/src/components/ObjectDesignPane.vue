<script setup>
import { computed, ref, watch, onMounted } from 'vue'
import { connById, ensureOpen, refreshConnTree, toast } from '../store'
import { api, enc } from '../api'
import RoutineRunner from './RoutineRunner.vue'

const props = defineProps({ tab: Object })
const emit = defineEmits(['close'])
const state = props.tab
const content = ref('')
const routineType = ref('PROCEDURE')
const loading = ref(true)
const error = ref('')
const applyError = ref('')
const previewSql = ref('')
const previewErr = ref('')
const busy = ref(false)
const appliedMsg = ref('')
let loadedKey = ''

const conn = computed(() => connById(state.connId))
const objType = computed(() => state.objType || state.kind || 'view')
const typeName = computed(() => ({ view: '视图', fn: '存储过程', routine: '存储过程', tr: '触发器', ev: '事件' }[objType.value] || '对象'))
const endpoint = computed(() => ({ view: '/api/alter/view', fn: '/api/alter/routine', routine: '/api/alter/routine', tr: '/api/alter/trigger', ev: '/api/alter/event' }[objType.value] || '/api/alter/view'))
const sqlHint = computed(() => objType.value === 'view' ? '仅编辑 SELECT 定义（不含 CREATE VIEW ... AS）' : '完整 CREATE / ALTER 语句（由后端按方言处理 OR REPLACE 等）')
const editorLabel = computed(() => objType.value === 'ev' ? '事件定义（完整 CREATE / ALTER EVENT）' : (objType.value === 'tr' ? '触发器定义（完整 CREATE / ALTER TRIGGER）' : (objType.value === 'view' ? 'SELECT 定义' : '存储过程定义（完整 CREATE / ALTER 语句）')))

async function loadDef(force) {
  const st = state
  if (!conn.value) { error.value = '连接不存在'; loading.value = false; return }
  const key = [st.connId, st.schema || '', objType.value, st.name].join('|')
  if (!force && loadedKey === key) return
  loadedKey = key
  loading.value = true; error.value = ''; applyError.value = ''; previewSql.value = ''; previewErr.value = ''; appliedMsg.value = ''
  try {
    const cid = await ensureOpen(conn.value)
    const map = { view: 'views', fn: 'routines', routine: 'routines', tr: 'triggers', ev: 'events' }
    const ep = map[objType.value] || 'views'
    const j = await api('/api/meta/' + ep + '?' + enc({ connection_id: cid, schema: st.schema || '' }))
    if (!j || j.ok === false) throw new Error((j && j.error) || '读取对象定义失败')
    const list = j[ep] || []
    const hit = list.find(x => (typeof x === 'string' ? x : x.name) === st.name)
    if (!hit || typeof hit === 'string') throw new Error('未找到对象定义：' + st.name)
    if (objType.value === 'view') {
      content.value = hit.definition || (hit.ddl || '').replace(/^CREATE\s+(?:OR\s+REPLACE\s+)?VIEW[\s\S]*?\s+AS\s+/i, '')
    } else {
      content.value = hit.ddl || ''
      if (objType.value === 'fn' || objType.value === 'routine') routineType.value = String(hit.type || 'PROCEDURE').toUpperCase()
    }
    if (!content.value) throw new Error('后端未返回该对象的定义内容')
  } catch (e) {
    error.value = e.message || String(e)
    content.value = ''
  } finally { loading.value = false }
}

function bodyFor(preview) {
  const st = state
  if (!content.value.trim()) throw new Error('定义内容不能为空')
  const common = { connection_id: '', schema: st.schema || '', name: st.name, preview: !!preview }
  if (objType.value === 'view') return Object.assign(common, { select: content.value.trim(), select_sql: content.value.trim() })
  if (objType.value === 'fn' || objType.value === 'routine') return Object.assign(common, { type: routineType.value, definition: content.value.trim() })
  return Object.assign(common, { definition: content.value.trim() })
}

async function doPreview() {
  if (busy.value) return
  previewErr.value = ''; previewSql.value = ''; appliedMsg.value = ''
  try {
    const cid = await ensureOpen(conn.value)
    const j = await api(endpoint.value, { method: 'POST', body: Object.assign(bodyFor(true), { connection_id: cid }) })
    if (!j || j.ok === false) throw new Error(((j && j.code) ? '[' + j.code + '] ' : '') + ((j && j.error) || '预览失败'))
    previewSql.value = (j.sql || []).join('\n')
  } catch (e) { previewErr.value = e.message || String(e) }
}

async function applyDef() {
  if (busy.value) return
  applyError.value = ''; previewErr.value = ''; appliedMsg.value = ''
  busy.value = true
  try {
    const cid = await ensureOpen(conn.value)
    const j = await api(endpoint.value, { method: 'POST', body: Object.assign(bodyFor(false), { connection_id: cid }) })
    if (!j || j.ok === false) throw new Error(((j && j.code) ? '[' + j.code + '] ' : '') + ((j && j.error) || '应用失败'))
    const msg = '已保存' + typeName.value + '定义：' + state.name + '（执行 ' + ((j.sql || []).length) + ' 条 SQL）'
    appliedMsg.value = msg
    toast(msg, 'i-check')
    if (conn.value) await refreshConnTree(conn.value, state.schema || '')
    await loadDef(true)
    appliedMsg.value = msg
  } catch (e) {
    applyError.value = e.message || String(e)
    toast('保存失败：' + applyError.value, 'i-x')
  } finally { busy.value = false }
}

onMounted(() => loadDef())
watch(() => [state.connId, state.schema, state.name, state.objType], () => { loadedKey = ''; loadDef() })
</script>

<template>
  <div class="pane active" role="tabpanel" id="objDesignPane" :data-tab="state.id" :data-name="state.name">
    <div class="pane-body">
      <div class="card">
        <div class="card-h idx-head">
          <svg class="ic" style="color:var(--warn)"><use href="#i-edit"/></svg>设计{{ typeName }}
          <span class="muted dsg-sum">{{ state.name }} · {{ conn ? conn.name : '' }} · {{ state.schema }}</span>
          <span class="spacer"></span>
          <button class="btn ghost" type="button" id="objDefReload" title="重新读取对象定义" @click="loadDef(true)"><svg class="ic"><use href="#i-refresh"/></svg>重新读取</button>
          <span class="idx-engine">{{ typeName }}</span>
        </div>
        <div class="card-b">
          <div v-if="loading" class="muted" style="font-size:12px">正在读取对象定义…</div>
          <template v-else-if="!error">
            <div v-if="objType === 'fn' || objType === 'routine'" class="create-grid" style="margin-bottom:10px">
              <label class="field">例程类型
                <select class="inp" v-model="routineType"><option value="PROCEDURE">PROCEDURE</option><option value="FUNCTION">FUNCTION</option></select>
              </label>
            </div>
            <label class="field">{{ editorLabel }}
              <textarea class="sql-editor" id="objDefContent" v-model="content" rows="20" spellcheck="false" style="margin-top:6px;min-height:320px"></textarea>
            </label>
            <div class="muted" style="font-size:11.5px;margin-top:6px">{{ sqlHint }} · 保存接口 <span class="mono">{{ endpoint }}</span></div>
          </template>
          <div v-else class="idx-error-box" id="objDefLoadError">读取失败：{{ error }}</div>
        </div>
      </div>

      <div v-if="!loading && !error && (objType === 'fn' || objType === 'routine')" class="card" id="objDefRunCard">
        <div class="card-h">
          <svg class="ic" style="color:var(--accent)"><use href="#i-play"/></svg>运行{{ typeName }}
          <span class="muted">直接调用数据库中的已保存定义并查看返回结果（需 routine:execute 权限；修改定义后请先「应用更改」再运行）</span>
        </div>
        <div class="card-b">
          <RoutineRunner
            :conn-id="state.connId"
            :schema="state.schema"
            :name="state.name"
            :type="routineType"
            btn-id="objDefRunBtn"
          />
        </div>
      </div>

      <div class="card">
        <div class="card-h">
          <svg class="ic"><use href="#i-flask"/></svg>{{ typeName }} SQL 预览
          <span class="muted">保存前先看后台按真实方言生成的 SQL</span>
          <span class="spacer"></span>
          <span v-if="busy" class="muted"><span class="spin" style="display:inline-block;vertical-align:-2px"></span> 处理中…</span>
        </div>
        <div class="card-b">
          <div v-if="previewErr" class="idx-error-box" id="objDefPreviewError">预览失败：{{ previewErr }}</div>
          <pre v-if="previewSql" class="sql-preview" id="objDefPreview">{{ previewSql }}</pre>
          <div v-else class="muted" style="font-size:12px">点击「预览 SQL」查看将执行的语句（POST {{ endpoint }} preview=true）</div>
        </div>
        <div v-if="applyError" class="idx-error-box" id="objDefError" style="margin:0 12px 10px">应用失败：{{ applyError }}</div>
        <div v-if="appliedMsg" class="idx-ok-box" id="objDefApplied">{{ appliedMsg }}</div>
        <div class="preview-actions">
          <span class="muted" style="margin-right:auto;font-size:11.5px">由后台按真实方言生成并执行 {{ endpoint }}</span>
          <button class="btn ghost" type="button" id="objDefCancel" @click="emit('close')">关闭</button>
          <button class="btn ghost" type="button" id="objDefPreviewBtn" :disabled="loading || !!error || busy" @click="doPreview"><svg class="ic"><use href="#i-eye"/></svg>预览 SQL</button>
          <button class="btn run" type="button" id="objDefApplyBtn" :disabled="loading || !!error || busy" :class="{ 'is-running': busy }" @click="applyDef">
            <svg class="ic"><use href="#i-check"/></svg>{{ busy ? '应用中…' : '应用更改' }}
          </button>
        </div>
      </div>
    </div>
  </div>
</template>
