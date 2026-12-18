<script setup>
import { ref, computed, watch, onMounted, onBeforeUnmount } from 'vue'
import { toast } from '../store'
import { listSnippets, saveSnippet, deleteSnippet, copyText, SNIP_CATS, catToKind, kindToCat } from '../query'

const props = defineProps({
  mode: { type: String, default: 'library' },
  snippet: { type: Object, default: null },
  initialSql: { type: String, default: '' }
})
const emit = defineEmits(['close', 'fill', 'run', 'edit', 'new', 'saved'])

/* ----- library mode ----- */
const list = ref([])
const loading = ref(false)
const loadError = ref('')
const q = ref('')
const catFilter = ref('全部')
const delTarget = ref(null)
const deleting = ref(false)

const filtered = computed(() => {
  const kw = q.value.trim().toLowerCase()
  return list.value.filter(s => {
    if (catFilter.value !== '全部' && kindToCat(s.kind) !== catFilter.value) return false
    if (!kw) return true
    return (String(s.name || '') + '\n' + String(s.remarks || '') + '\n' + String(s.label || '') + '\n' + String(s.code || '')).toLowerCase().includes(kw)
  })
})

async function load() {
  loading.value = true; loadError.value = ''
  try { list.value = await listSnippets() }
  catch (e) { loadError.value = e.message || String(e) }
  finally { loading.value = false }
}

async function copySnip(s) {
  await copyText(s.code || '')
}

async function doDelete() {
  const t = delTarget.value
  if (!t || deleting.value) return
  deleting.value = true
  try {
    const j = await deleteSnippet(t.id)
    if (!j || j.ok === false) { toast('删除失败：' + ((j && j.error) || '未知错误'), 'i-x'); return }
    delTarget.value = null
    toast('已删除片段：' + t.name)
    await load()
  } catch (e) { toast('删除失败：' + (e.message || e), 'i-x') }
  finally { deleting.value = false }
}

/* ----- edit mode ----- */
const editName = ref('')
const editCat = ref('通用')
const editSql = ref('')
const editError = ref('')
const saving = ref(false)

function resetEdit() {
  const sn = props.snippet
  editName.value = sn ? sn.name : ''
  editCat.value = sn ? kindToCat(sn.kind) : '通用'
  editSql.value = sn ? (sn.code || '') : (props.initialSql || '')
  editError.value = ''
}

async function save() {
  if (saving.value) return
  const name = editName.value.trim()
  const code = editSql.value
  if (!name) { editError.value = '请填写片段名称'; toast('请填写片段名称', 'i-x'); return }
  if (!code.trim()) { editError.value = 'SQL 内容不能为空'; toast('SQL 内容不能为空', 'i-x'); return }
  saving.value = true; editError.value = ''
  try {
    const body = {
      name, kind: catToKind(editCat.value), code,
      label: (props.snippet && props.snippet.label) || 'General',
      remarks: (props.snippet && props.snippet.remarks) || ''
    }
    if (props.snippet && props.snippet.id) body.id = props.snippet.id
    const j = await saveSnippet(body)
    if (!j || j.ok === false) {
      editError.value = (j && (j.error || j.code)) || '保存失败'
      toast('保存失败：' + editError.value, 'i-x')
      return
    }
    toast((props.snippet ? '已更新片段：' : '已保存片段：') + (j.snippet ? j.snippet.name : name))
    emit('saved', j.snippet)
  } catch (e) {
    editError.value = e.message || String(e)
    toast('保存失败：' + editError.value, 'i-x')
  } finally { saving.value = false }
}

/* ----- lifecycle ----- */
function onKey(e) {
  if (e.key === 'Escape') {
    e.stopPropagation()
    if (delTarget.value) { delTarget.value = null; return }
    emit('close')
  }
}
function loadByMode() {
  if (props.mode === 'library') load()
  else resetEdit()
}
watch(() => [props.mode, props.snippet, props.initialSql], loadByMode)
onMounted(() => {
  document.addEventListener('keydown', onKey, true)
  loadByMode()
})
onBeforeUnmount(() => document.removeEventListener('keydown', onKey, true))
</script>

<template>
  <!-- library -->
  <div v-if="mode === 'library'" class="modal-backdrop sn-back" @click.self="$emit('close')">
    <div class="modal sn-modal" role="dialog" aria-modal="true" aria-label="代码片段库">
      <div class="modal-h">
        <svg class="ic"><use href="#i-copy"/></svg>代码片段库
        <span class="muted" style="font-weight:400">GET / POST /api/snippets</span>
        <span class="spacer"></span>
        <button class="icon-btn" title="关闭" @click="$emit('close')"><svg class="ic"><use href="#i-x"/></svg></button>
      </div>
      <div class="modal-b">
        <div class="sn-filters">
          <select class="inp" v-model="catFilter" style="width:150px" id="snpKind">
            <option>全部</option>
            <option v-for="c in SNIP_CATS" :key="c">{{ c }}</option>
          </select>
          <input class="inp" v-model="q" id="snpQ" placeholder="搜索名称 / 内容 / 说明" style="flex:1;min-width:180px">
          <button class="btn ghost" id="snpNew" @click="$emit('new')"><svg class="ic"><use href="#i-plus"/></svg>新建片段</button>
        </div>
        <div class="sn-list">
          <div v-if="loading" class="empty" style="min-height:120px"><span class="spin"></span><span>加载片段…</span></div>
          <div v-else-if="loadError" class="empty" style="min-height:120px;color:var(--danger)">
            <b>读取失败</b><span>{{ loadError }}</span>
            <button class="btn ghost" @click="load">重试</button>
          </div>
          <div v-else-if="!filtered.length" class="empty" style="min-height:120px">
            <svg class="ic"><use href="#i-copy"/></svg><b>没有匹配的片段</b><span>换一个关键词或分类试试</span>
          </div>
          <div v-for="s in filtered" :key="s.id" class="sn-item">
            <div class="sn-item-h">
              <b>{{ s.name }}</b>
              <span class="badge n">{{ kindToCat(s.kind) }}</span>
              <span v-if="s.label" class="badge n">{{ s.label }}</span>
              <span v-if="s.builtin" class="badge">内置</span>
              <span class="spacer"></span>
              <button class="btn ghost sn-btn" :data-act="'fill'" @click="$emit('fill', s)">填入</button>
              <button class="btn ghost sn-btn" :data-act="'run'" @click="$emit('run', s)">执行</button>
              <button class="btn ghost sn-btn" :data-act="'copy'" @click="copySnip(s)">复制</button>
              <button v-if="!s.builtin" class="btn ghost sn-btn" :data-act="'edit'" @click="$emit('edit', s)">编辑</button>
              <button v-if="!s.builtin" class="btn ghost sn-btn" :data-act="'del'" @click="delTarget = s">删除</button>
            </div>
            <div v-if="s.remarks" class="sn-item-meta muted">{{ s.remarks }}</div>
            <pre class="sn-code">{{ s.code }}</pre>
          </div>
        </div>
      </div>
      <div class="modal-f">
        <span class="muted" style="font-size:11.5px">共 {{ list.length }} 个片段 · 真实后端 /api/snippets</span>
        <span class="spacer"></span>
        <button class="btn ghost" @click="$emit('close')">关闭</button>
      </div>
    </div>
  </div>

  <!-- edit / save -->
  <div v-else class="modal-backdrop sn-back" @click.self="$emit('close')">
    <div class="modal" style="width:min(560px,96vw)" role="dialog" aria-modal="true" aria-label="保存代码片段">
      <div class="modal-h">
        <svg class="ic"><use href="#i-copy"/></svg>{{ snippet ? '编辑代码片段' : '保存为代码片段' }}
        <span class="spacer"></span>
        <button class="icon-btn" title="关闭" @click="$emit('close')"><svg class="ic"><use href="#i-x"/></svg></button>
      </div>
      <div class="modal-b">
        <label class="field">片段名称
          <input class="inp" id="snEdName" v-model="editName" placeholder="例如：活跃用户查询">
        </label>
        <label class="field">分类 / 数据库
          <select class="inp" id="snEdCat" v-model="editCat">
            <option v-for="c in SNIP_CATS" :key="c">{{ c }}</option>
          </select>
        </label>
        <label class="field">SQL 内容
          <textarea class="inp mono" id="snEdSql" v-model="editSql" rows="8" spellcheck="false"
                    style="height:auto;padding:8px;white-space:pre;font:12.5px/1.55 var(--font-mono)"></textarea>
        </label>
        <div class="muted" style="font-size:11.5px">保存到服务端片段库（POST /api/snippets），在「片段库」里可一键填入或执行。</div>
        <div v-if="editError" class="q-err-msg" style="color:var(--danger)">{{ editError }}</div>
      </div>
      <div class="modal-f">
        <button class="btn ghost" @click="$emit('close')">取消</button>
        <span class="spacer"></span>
        <button class="btn run" id="snEdSave" :disabled="saving" @click="save">
          <svg class="ic"><use href="#i-check"/></svg>{{ saving ? '保存中…' : '保存片段' }}
        </button>
      </div>
    </div>
  </div>

  <!-- delete confirm -->
  <div v-if="delTarget" class="modal-backdrop" style="z-index:90" @click.self="delTarget = null">
    <div class="modal" style="width:420px" role="alertdialog" aria-modal="true">
      <div class="modal-h"><span>删除代码片段？</span><span class="spacer"></span>
        <button class="icon-btn" @click="delTarget = null"><svg class="ic"><use href="#i-x"/></svg></button></div>
      <div class="modal-b">
        <div class="mono" style="font-weight:600">{{ delTarget.name }}</div>
        <div class="muted" style="font-size:12px">将从服务端片段库移除该自定义片段（内置片段不可删除）。</div>
      </div>
      <div class="modal-f">
        <button class="btn ghost" @click="delTarget = null">取消</button>
        <span class="spacer"></span>
        <button class="btn" style="background:var(--danger);color:#fff;border-color:transparent" :disabled="deleting" @click="doDelete">
          <svg class="ic"><use href="#i-tr"/></svg>确认删除
        </button>
      </div>
    </div>
  </div>
</template>
