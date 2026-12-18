<script setup>
import { reactive, computed, ref, nextTick, onMounted, onBeforeUnmount } from 'vue'
import { activeConn, openQueryTab, toast } from '../../../store'
import {
  KIND_OPTIONS, DEFAULT_NEW_SQL, PAGE_STEP,
  txt, fmtErr, rawErr, kindLabel, parsePlaceholders, isBuiltinSnip,
  previewCode, placeholdersOf, fetchSnippets, saveSnippet, deleteSnippet,
  mirrorSnippets, refreshSnippetMirror, copyText, currentQuerySQL
} from './snippets/snippetsApi'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

let alive = true
let seq = 0
let qTimer = null
let modalSeq = 0

const st = reactive({
  kind: '',
  src: '',
  qInput: '',
  snippets: [],
  shown: PAGE_STEP,
  stat: '',
  err: '',
  loading: false,
  deletingId: ''
})

const modal = reactive({
  open: false,
  isEdit: false,
  id: '',
  name: '',
  kind: 'all',
  label: '',
  remarks: '',
  ph: '',
  code: '',
  error: '',
  saving: false
})

const nameRef = ref(null)
const visibleSnippets = computed(() => st.snippets.slice(0, st.shown))

function cancelDebounce() {
  if (qTimer != null) {
    clearTimeout(qTimer)
    qTimer = null
  }
}

function countsText(list, elapsed) {
  let builtin = 0
  let custom = 0
  list.forEach(s => { if (isBuiltinSnip(s)) builtin++; else custom++ })
  return '共 ' + list.length + ' 条（内置 ' + builtin + ' · 自定义 ' + custom + '）· 耗时 ' + elapsed + 'ms'
}

async function load() {
  const my = ++seq
  st.err = ''
  st.stat = '加载中…'
  st.loading = true
  const t0 = Date.now()
  try {
    const j = await fetchSnippets({ q: st.qInput, kind: st.kind, builtin: st.src })
    if (!alive || my !== seq) return
    const res = j || {}
    if (res.ok !== true) {
      st.snippets = []
      st.shown = PAGE_STEP
      st.stat = '加载失败'
      st.err = rawErr(res, '加载代码片段失败')
      return
    }
    const list = Array.isArray(res.snippets) ? res.snippets : []
    st.snippets = list
    st.shown = PAGE_STEP
    const elapsed = Date.now() - t0
    st.stat = countsText(list, elapsed)
    mirrorSnippets(list)
  } catch (e) {
    if (!alive || my !== seq) return
    st.snippets = []
    st.shown = PAGE_STEP
    st.stat = '加载失败'
    st.err = fmtErr(e)
  } finally {
    if (alive && my === seq) st.loading = false
  }
}

function onKindChange() {
  cancelDebounce()
  load()
}

function onSrcChange() {
  cancelDebounce()
  load()
}

function onQInput() {
  cancelDebounce()
  qTimer = setTimeout(() => {
    qTimer = null
    load()
  }, 220)
}

function openEditor(sn) {
  cancelDebounce()
  const isEdit = !!sn
  modalSeq++
  modal.open = true
  modal.isEdit = isEdit
  modal.id = isEdit ? txt(sn.id) : ''
  modal.name = isEdit ? txt(sn.name) : ('片段 ' + (st.snippets.length + 1))
  modal.kind = isEdit ? txt(sn.kind || 'all') : 'all'
  modal.label = isEdit ? txt(sn.label) : ''
  modal.remarks = isEdit ? txt(sn.remarks) : ''
  const phs = isEdit ? sn.placeholders : []
  modal.ph = Array.isArray(phs) ? phs.map(txt).filter(Boolean).join(', ') : txt(phs)
  modal.code = isEdit ? txt(sn.code) : (currentQuerySQL() || DEFAULT_NEW_SQL)
  modal.error = ''
  modal.saving = false
  nextTick(() => {
    try {
      if (nameRef.value) {
        nameRef.value.focus()
        nameRef.value.select()
      }
    } catch (e) {}
  })
}

function closeEditor() {
  if (!modal.open) return
  modal.open = false
  modal.error = ''
  modal.saving = false
  modalSeq++
}

async function saveEditor() {
  if (modal.saving) return
  const n = txt(modal.name).trim()
  if (!n) {
    modal.error = '请填写片段名称'
    try { if (nameRef.value) nameRef.value.focus() } catch (e) {}
    return
  }
  const payload = {
    name: n,
    kind: modal.kind,
    label: txt(modal.label).trim(),
    remarks: txt(modal.remarks).trim(),
    code: modal.code,
    placeholders: parsePlaceholders(modal.ph)
  }
  if (modal.isEdit) payload.id = modal.id
  modal.error = ''
  modal.saving = true
  const token = modalSeq
  try {
    const j = await saveSnippet(payload)
    if (!alive || token !== modalSeq) return
    const res = j || {}
    if (res.ok !== true) {
      modal.error = rawErr(res, '保存片段失败')
      modal.saving = false
      return
    }
    const savedName = (res.snippet && res.snippet.name) ? res.snippet.name : n
    modal.open = false
    modal.saving = false
    modalSeq++
    toast('已保存片段：' + savedName)
    load()
    refreshSnippetMirror()
  } catch (e) {
    if (!alive || token !== modalSeq) return
    modal.error = fmtErr(e)
    modal.saving = false
  }
}

async function doDelete(s) {
  if (st.deletingId) return
  st.err = ''
  st.deletingId = txt(s.id)
  try {
    const j = await deleteSnippet(s.id)
    if (!alive) return
    const res = j || {}
    if (res.ok !== true) {
      st.deletingId = ''
      st.err = rawErr(res, '删除片段失败')
      return
    }
    toast('已删除片段：' + txt(s.name))
    st.deletingId = ''
    await load()
    refreshSnippetMirror()
  } catch (e) {
    if (!alive) return
    st.deletingId = ''
    st.err = fmtErr(e)
  }
}

function doInsert(s) {
  const conn = props.conn || activeConn()
  if (!conn) {
    toast('请先打开一个数据库连接', 'i-x')
    return
  }
  const nt = openQueryTab(conn, txt(s.code))
  if (nt) toast('已插入片段到新查询：' + txt(s.name))
}

async function doCopy(s) {
  const ok = await copyText(txt(s.code))
  if (ok) toast('已复制片段 SQL')
  else toast('复制失败，请手动选择 SQL', 'i-x')
}

function onAction(act, s) {
  if (!s) return
  if (act === 'insert') doInsert(s)
  else if (act === 'copy') doCopy(s)
  else if (act === 'edit') openEditor(s)
  else if (act === 'del') doDelete(s)
}

function onKeydown(e) {
  if (modal.open && e.key === 'Escape') {
    e.preventDefault()
    closeEditor()
  }
}

onMounted(() => {
  document.addEventListener('keydown', onKeydown)
  load()
})

onBeforeUnmount(() => {
  alive = false
  seq++
  modalSeq++
  cancelDebounce()
  document.removeEventListener('keydown', onKeydown)
})
</script>

<template>
  <div class="pane active" role="tabpanel" :data-tab="tab && tab.id">
    <div class="pane-body">
      <div class="card">
        <div class="card-h">
          <svg class="ic" aria-hidden="true"><use href="#i-copy"/></svg>代码片段库
          <span class="muted">GET/POST /api/snippets</span>
          <span class="spacer"></span>
          <button type="button" class="btn ghost" id="snRealNew" @click="openEditor(null)">
            <svg class="ic" aria-hidden="true"><use href="#i-plus"/></svg>新建片段
          </button>
          <button type="button" class="btn ghost" id="snRealRefresh" @click="load">
            <svg class="ic" aria-hidden="true"><use href="#i-refresh"/></svg>刷新
          </button>
        </div>
        <div class="card-b">
          <div class="muted" style="font-size:12px;margin-bottom:8px">真实 GET/POST /api/snippets · POST /api/snippets/delete</div>
          <div class="sn-filters">
            <select class="inp" id="snRealKind" v-model="st.kind" style="width:150px" @change="onKindChange">
              <option value="">全部</option>
              <option v-for="o in KIND_OPTIONS" :key="o[0]" :value="o[0]">{{ o[1] }}</option>
            </select>
            <select class="inp" id="snRealSrc" v-model="st.src" style="width:130px" @change="onSrcChange">
              <option value="">全部</option>
              <option value="true">内置</option>
              <option value="false">自定义</option>
            </select>
            <input class="inp" id="snRealQ" v-model="st.qInput" placeholder="搜索名称 / 标签 / 内容" style="flex:1;min-width:180px" @input="onQInput">
          </div>
          <div id="snRealStat" class="muted" style="font-size:12px;margin-bottom:8px">{{ st.stat }}</div>
          <div id="snRealErr" class="mono sn-err" :style="{ display: st.err ? 'block' : 'none' }">{{ st.err }}</div>
          <div id="snRealList">
            <div v-if="!st.snippets.length" class="empty" style="min-height:120px">没有匹配的片段</div>
            <template v-else>
              <div v-for="s in visibleSnippets" :key="s.id" class="card sn-item">
                <div class="card-h sn-item-h">
                  <span class="badge n">{{ kindLabel(s.kind) }}</span>
                  <span v-if="s.label" class="badge y">{{ txt(s.label) }}</span>
                  <b>{{ txt(s.name) }}</b>
                  <span class="muted mono">{{ txt(s.id) }}</span>
                  <span v-if="isBuiltinSnip(s)" class="badge g">内置</span>
                  <span v-else class="badge b">自定义</span>
                </div>
                <div class="card-b">
                  <div v-if="s.remarks" class="muted sn-remarks">{{ txt(s.remarks) }}</div>
                  <pre class="mono sn-pre">{{ previewCode(s.code).text }}</pre>
                  <div v-if="placeholdersOf(s).length" class="muted sn-ph">占位符：{{ placeholdersOf(s).join(', ') }}</div>
                  <div class="preview-actions sn-actions">
                    <button type="button" class="btn ghost" data-sn-act="insert" :disabled="st.deletingId === txt(s.id)" @click="onAction('insert', s)">
                      <svg class="ic" aria-hidden="true"><use href="#i-play"/></svg>插入到查询
                    </button>
                    <button type="button" class="btn ghost" data-sn-act="copy" @click="onAction('copy', s)">
                      <svg class="ic" aria-hidden="true"><use href="#i-copy"/></svg>复制
                    </button>
                    <template v-if="!isBuiltinSnip(s)">
                      <button type="button" class="btn ghost" data-sn-act="edit" @click="onAction('edit', s)">
                        <svg class="ic" aria-hidden="true"><use href="#i-edit"/></svg>编辑
                      </button>
                      <button type="button" class="btn ghost" data-sn-act="del" :disabled="st.deletingId === txt(s.id)" @click="onAction('del', s)">
                        <svg class="ic" aria-hidden="true"><use href="#i-tr"/></svg>删除
                      </button>
                    </template>
                  </div>
                </div>
              </div>
              <button v-if="st.snippets.length > st.shown" type="button" class="btn ghost sn-more" id="snRealMore" @click="st.shown += PAGE_STEP">
                显示更多（剩余 {{ st.snippets.length - st.shown }} 条）
              </button>
            </template>
          </div>
        </div>
      </div>
    </div>

    <Teleport to="body">
      <div v-if="modal.open" class="modal-backdrop sn-modal-back" style="z-index:420" @click.self="closeEditor">
        <div class="modal sn-editor-modal" role="dialog" aria-modal="true" :aria-label="modal.isEdit ? '编辑代码片段' : '新建代码片段'">
          <div class="modal-h">
            <span class="sn-modal-title">
              <svg class="ic" aria-hidden="true"><use href="#i-copy"/></svg>{{ modal.isEdit ? '编辑代码片段' : '新建代码片段' }}
            </span>
            <span class="spacer"></span>
            <button type="button" class="icon-btn" id="snRealEdX" title="关闭" @click="closeEditor">
              <svg class="ic"><use href="#i-x"/></svg>
            </button>
          </div>
          <div class="modal-b">
            <label class="field">片段名称
              <input ref="nameRef" class="inp" id="snRealEdName" v-model="modal.name" maxlength="120" required placeholder="例如：活跃用户查询">
            </label>
            <label class="field">kind / 数据库
              <select class="inp" id="snRealEdKind" v-model="modal.kind">
                <option v-for="o in KIND_OPTIONS" :key="o[0]" :value="o[0]">{{ o[1] }}</option>
              </select>
            </label>
            <label class="field">label
              <input class="inp" id="snRealEdLabel" v-model="modal.label" placeholder="例如：DBA / table">
            </label>
            <label class="field">remarks
              <input class="inp" id="snRealEdRemarks" v-model="modal.remarks" placeholder="备注">
            </label>
            <label class="field">placeholders（逗号分隔）
              <input class="inp" id="snRealEdPh" v-model="modal.ph" placeholder="table, limit">
            </label>
            <label class="field">SQL 内容
              <textarea class="inp mono sn-code-input" id="snRealEdCode" v-model="modal.code" rows="9" spellcheck="false"></textarea>
            </label>
            <div id="snRealEdErr" class="mono sn-modal-err" :style="{ display: modal.error ? 'block' : 'none' }">{{ modal.error }}</div>
          </div>
          <div class="modal-f">
            <button type="button" class="btn ghost" id="snRealEdCancel" @click="closeEditor">取消</button>
            <span class="spacer"></span>
            <button type="button" class="btn run" id="snRealEdSave" :disabled="modal.saving" @click="saveEditor">
              <template v-if="modal.saving"><span>保存中…</span></template>
              <template v-else><svg class="ic" aria-hidden="true"><use href="#i-check"/></svg><span>保存片段</span></template>
            </button>
          </div>
        </div>
      </div>
    </Teleport>
  </div>
</template>

<style>
.sn-filters{display:flex;gap:8px;flex-wrap:wrap;align-items:center;margin-bottom:8px}
.sn-err{color:#ff7b8a;font-size:12px;white-space:pre-wrap;margin-bottom:8px}
.sn-item{display:flex;flex-direction:column;margin-bottom:8px}
.sn-item-h{flex-wrap:wrap;gap:6px}
.sn-item .badge.b{background:color-mix(in srgb,var(--info) 14%,transparent);color:var(--info);border-color:color-mix(in srgb,var(--info) 35%,transparent)}
.sn-remarks{font-size:11px;margin-bottom:6px}
.sn-pre{margin:0 0 8px;white-space:pre-wrap;font-size:12px;max-height:180px;overflow:auto;font-family:var(--font-mono)}
.sn-ph{font-size:11px;margin-bottom:6px}
.sn-actions{padding:0;border:0;flex-wrap:wrap;justify-content:flex-start}
.sn-actions .btn{justify-content:center}
.sn-more{margin-top:4px}
.sn-editor-modal{width:560px;max-width:calc(100vw - 24px)}
.sn-modal-title{display:inline-flex;align-items:center;gap:8px}
.sn-code-input{height:auto;padding:8px;white-space:pre;font:12.5px/1.55 var(--font-mono);resize:vertical}
.sn-modal-err{color:#ff7b8a;font-size:12px;white-space:pre-wrap;margin-top:6px;font-family:var(--font-mono)}
@media (max-width:820px){
  .sn-filters select,.sn-filters input{width:100%!important;max-width:100%;flex:1 1 100%}
  .sn-item-h{padding:8px 10px}
  .sn-actions .btn{flex:1 1 auto;min-height:34px}
  .sn-more{width:100%}
}
</style>
