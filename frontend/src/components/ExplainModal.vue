<script setup>
import { ref, computed, onMounted, onBeforeUnmount } from 'vue'
import { fmtElapsed } from '../format'

const props = defineProps({
  loading: { type: Boolean, default: false },
  error: { type: String, default: '' },
  data: { type: Object, default: null }
})
const emit = defineEmits(['close'])

const pretty = computed(() => {
  const d = props.data
  if (!d) return ''
  if (typeof d.plan === 'string') {
    try {
      const obj = JSON.parse(d.plan)
      return JSON.stringify(obj, null, 2)
    } catch (e) { return d.plan }
  }
  if (d.plan) {
    try { return JSON.stringify(d.plan, null, 2) } catch (e) { return String(d.plan) }
  }
  return ''
})
const cols = computed(() => (props.data && props.data.columns) || [])
const rows = computed(() => (props.data && props.data.rows) || [])
const warnings = computed(() => (props.data && props.data.warnings) || [])
const engine = computed(() => (props.data && props.data.engine) || '')
const planFormat = computed(() => (props.data && props.data.format) || '')

function onKey(e) {
  if (e.key === 'Escape') { e.stopPropagation(); emit('close') }
}
onMounted(() => document.addEventListener('keydown', onKey, true))
onBeforeUnmount(() => document.removeEventListener('keydown', onKey, true))
</script>

<template>
  <div class="modal-backdrop" @click.self="$emit('close')">
    <div class="modal" style="width:min(760px,96vw)" role="dialog" aria-modal="true" aria-label="执行计划">
      <div class="modal-h">
        <svg class="ic"><use href="#i-plan"/></svg>执行计划
        <span v-if="engine" class="muted" style="font-weight:400">{{ engine }}<template v-if="planFormat"> · {{ planFormat }}</template></span>
        <span v-if="data && data._elapsed != null" class="pill" style="font:500 10.5px var(--font-mono)">{{ fmtElapsed(data._elapsed) }}</span>
        <span class="spacer"></span>
        <button class="icon-btn" title="关闭" @click="$emit('close')"><svg class="ic"><use href="#i-x"/></svg></button>
      </div>
      <div class="modal-b">
        <div v-if="loading" class="empty" style="min-height:120px">
          <span class="spin"></span><span>正在分析执行计划…</span>
        </div>
        <div v-else-if="error" class="empty" style="min-height:120px">
          <svg class="ic" style="color:var(--danger)"><use href="#i-x"/></svg>
          <b>无法获取执行计划</b>
          <span class="q-err-msg">{{ error }}</span>
        </div>
        <template v-else-if="data">
          <div v-if="data._sql" class="muted mono" style="font-size:11.5px;white-space:pre-wrap">{{ data._sql }}</div>
          <pre v-if="pretty" class="q-plan-pre">{{ pretty }}</pre>
          <div v-if="cols.length" class="grid-scroll" style="max-height:52vh;border:1px solid var(--border-soft);border-radius:var(--r-md)">
            <table class="grid">
              <thead><tr><th v-for="(c, i) in cols" :key="i">{{ c }}</th></tr></thead>
              <tbody>
                <tr v-for="(r, ri) in rows" :key="ri">
                  <td v-for="(v, ci) in r" :key="ci">{{ v }}</td>
                </tr>
              </tbody>
            </table>
          </div>
          <div v-if="warnings.length" class="q-warn-box">
            <div class="q-warn-h">提示（{{ warnings.length }}）</div>
            <div v-for="(w, i) in warnings" :key="i" class="q-warn-line">{{ w }}</div>
          </div>
        </template>
      </div>
      <div class="modal-f">
        <span class="muted" style="font-size:11.5px">来自真实后端 POST /api/explain</span>
        <span class="spacer"></span>
        <button class="btn ghost" @click="$emit('close')">关闭</button>
      </div>
    </div>
  </div>
</template>
