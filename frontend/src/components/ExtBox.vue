<script setup>
import { ref, computed, watch, onMounted, onBeforeUnmount, nextTick } from 'vue'
import { highlight, lineNums, copyText } from './grid/ext'
import { toast } from '../store'

const props = defineProps({
  open: { type: Boolean, default: false },
  height: { type: Number, default: null },
  meta: { type: String, default: '' },
  mode: { type: String, default: 'TEXT' },
  badge: { type: String, default: 'TEXT' },
  badgeClass: { type: String, default: '' },
  text: { type: String, default: '' },
  readOnly: { type: Boolean, default: false },
  isBinary: { type: Boolean, default: false },
  byteLen: { type: Number, default: 0 },
  hint: { type: String, default: '' },
  status: { type: String, default: '' },
  statusErr: { type: Boolean, default: false },
  error: { type: String, default: '' },
  showSave: { type: Boolean, default: false },
  saveDisabled: { type: Boolean, default: false },
  showSubmit: { type: Boolean, default: false },
  submitDisabled: { type: Boolean, default: false },
  docSwitch: { type: Boolean, default: false },
  docMode: { type: Boolean, default: false },
  layoutKey: { type: String, default: '' }
})
const emit = defineEmits(['close', 'save', 'submit', 'docmode', 'update:height', 'reset-height'])

const rootRef = ref(null)
const taRef = ref(null)
const hlRef = ref(null)
const gutRef = ref(null)
const localText = ref(props.text || '')
const dragging = ref(false)
const maxH = ref(null)
let paneRo = null
let observedPane = null

function pickPane() {
  const root = rootRef.value
  return (root && root.closest('.pane')) || document.querySelector('#panes .pane.active')
}
function measureLimits() {
  const root = rootRef.value
  if (!root || !props.open) { maxH.value = null; return null }
  const pane = pickPane()
  if (!pane) { maxH.value = null; return null }
  const paneRect = pane.getBoundingClientRect()
  if (!paneRect.height) { maxH.value = null; return null }
  const foot = pane.querySelector('.uv-ext-foot-bar')
  const footH = foot ? foot.getBoundingClientRect().height : 0
  const contentEls = Array.from(pane.querySelectorAll('#tbGrid, .grid-scroll, .uv-form-view'))
  const visible = contentEls.find(el => {
    const cs = getComputedStyle(el)
    return cs.display !== 'none' && el.getClientRects().length
  })
  const contentTop = visible ? Math.max(0, visible.getBoundingClientRect().top - paneRect.top) : 60
  const avail = paneRect.height - contentTop - footH - 120
  const lim = Math.max(120, Math.min(window.innerHeight - 90, avail))
  maxH.value = lim
  return lim
}
function setupObserver() {
  const pane = pickPane()
  if (pane && window.ResizeObserver) {
    if (observedPane !== pane) {
      if (paneRo) paneRo.disconnect()
      paneRo = new ResizeObserver(() => measureLimits())
      paneRo.observe(pane)
      observedPane = pane
    }
  }
}
watch(() => [props.open, props.layoutKey], () => {
  nextTick(() => { setupObserver(); measureLimits() })
})

watch(() => props.text, v => {
  const nv = v == null ? '' : String(v)
  if (nv !== localText.value) localText.value = nv
  nextTick(syncScroll)
})

const hlHtml = computed(() => highlight(localText.value, props.mode))
const gutterText = computed(() => lineNums(Math.max(1, localText.value.split('\n').length)))
const heightStyle = computed(() => {
  const out = {}
  if (props.open) {
    if (maxH.value) out.maxHeight = maxH.value + 'px'
    if (props.height) out.height = Math.min(props.height, maxH.value || props.height) + 'px'
  } else if (props.height) {
    out.height = props.height + 'px'
  }
  return out
})

function syncScroll() {
  const ta = taRef.value, hl = hlRef.value, gut = gutRef.value
  if (!ta || !hl) return
  hl.scrollTop = ta.scrollTop
  hl.scrollLeft = ta.scrollLeft
  if (gut) gut.scrollTop = ta.scrollTop
}

function onInput(e) {
  localText.value = e.target.value
}

function onKeydown(e) {
  if ((e.ctrlKey || e.metaKey) && String(e.key || '').toLowerCase() === 's') {
    e.preventDefault(); e.stopPropagation()
    if (props.showSave && !props.saveDisabled) emit('save', localText.value)
  }
  if (e.key === 'Escape') e.stopPropagation()
}

async function onCopy() {
  const ok = await copyText(localText.value)
  toast(ok ? '已复制扩展框内容' : '复制失败', ok ? 'i-check' : 'i-x')
}

function onResizeDown(ev) {
  const root = rootRef.value
  if (!root) return
  const pane = root.closest('.pane') || document.querySelector('#panes .pane.active')
  if (!pane) return
  ev.preventDefault(); ev.stopPropagation()
  const startY = ev.clientY
  const startH = root.getBoundingClientRect().height
  const lim = measureLimits() || 9999
  dragging.value = true
  const rz = ev.currentTarget
  try { rz.setPointerCapture(ev.pointerId) } catch (e) {}
  function onMove(e2) {
    if (e2.preventDefault) e2.preventDefault()
    const nh = startH + (startY - e2.clientY)
    const clamped = Math.max(120, Math.min(lim, nh))
    emit('update:height', Math.round(clamped))
  }
  function onUp() {
    dragging.value = false
    document.removeEventListener('pointermove', onMove, true)
    document.removeEventListener('pointerup', onUp, true)
    document.removeEventListener('pointercancel', onUp, true)
    try { rz.releasePointerCapture(ev.pointerId) } catch (e) {}
  }
  document.addEventListener('pointermove', onMove, true)
  document.addEventListener('pointerup', onUp, true)
  document.addEventListener('pointercancel', onUp, true)
}

function onResizeDbl(ev) {
  ev.preventDefault(); ev.stopPropagation()
  emit('reset-height')
}

onMounted(() => {
  window.addEventListener('resize', measureLimits)
  setupObserver()
  if (props.open) nextTick(measureLimits)
})
onBeforeUnmount(() => {
  dragging.value = false
  window.removeEventListener('resize', measureLimits)
  if (paneRo) { paneRo.disconnect(); paneRo = null }
  observedPane = null
})
</script>

<template>
  <div id="uvExtBox" class="uv-ext-box" :class="{ open: open }" :style="heightStyle" ref="rootRef">
    <div class="uv-ext-resizer" :class="{ dragging }" title="拖动调整扩展框高度（双击恢复默认）"
         @pointerdown="onResizeDown" @dblclick="onResizeDbl">
      <span class="uv-ext-grip"></span><span class="uv-ext-resize-label">拖动调整高度</span>
    </div>
    <div class="uv-ext-head">
      <span class="uv-ext-title"><svg class="ic"><use href="#i-edit"/></svg><span>扩展框</span></span>
      <span class="uv-ext-meta">{{ meta }}</span>
      <span class="uv-ext-badge" :class="badgeClass">{{ badge }}</span>
      <span class="spacer"></span>
      <div v-if="docSwitch" class="uv-view-switch uv-doc-switch" style="display:inline-flex;height:22px">
        <button type="button" :class="{ on: !docMode }" @click="emit('docmode', 'cell')">单元格</button>
        <button type="button" :class="{ on: docMode }" @click="emit('docmode', 'doc')">编辑文档</button>
      </div>
      <button type="button" class="btn ghost uv-ext-copy" title="复制扩展框内容" @click="onCopy">复制</button>
      <button v-if="showSave" type="button" class="btn run uv-ext-save" title="保存修改到单元格（与网格编辑一致，仍需提交）"
              :disabled="saveDisabled" @click="emit('save', localText)">保存修改</button>
      <button v-if="showSubmit" type="button" class="btn ghost uv-ext-submit" title="提交当前表的未提交修改"
              :disabled="submitDisabled" @click="emit('submit')">提交</button>
      <button type="button" class="btn ghost uv-ext-close" title="关闭扩展框" @click="emit('close')">×</button>
    </div>
    <div class="uv-ext-err" :class="{ show: !!error }">{{ error }}</div>
    <div class="uv-ext-body">
      <div class="uv-ext-gutter" aria-hidden="true" ref="gutRef">{{ gutterText }}</div>
      <div class="uv-ext-code">
        <pre class="uv-ext-hl" aria-hidden="true" ref="hlRef" v-html="hlHtml"></pre>
        <textarea class="uv-ext-ta" :class="{ 'uv-readonly': readOnly }" ref="taRef" spellcheck="false"
                  autocomplete="off" autocapitalize="off" wrap="off" aria-label="扩展框编辑器"
                  :readOnly="readOnly" :value="localText" @input="onInput" @scroll="syncScroll" @keydown="onKeydown"></textarea>
      </div>
    </div>
    <div class="uv-ext-foot">
      <span class="uv-ext-status" :class="{ err: statusErr }">{{ status }}</span>
      <span class="spacer"></span>
      <span class="uv-ext-foot-hint">{{ hint }}</span>
    </div>
  </div>
</template>
