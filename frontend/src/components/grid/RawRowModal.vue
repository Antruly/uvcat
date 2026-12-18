<script setup>
import { onMounted, onBeforeUnmount } from 'vue'
import { copyText } from './ext'
import { toast } from '../../store'

const props = defineProps({
  title: { type: String, default: '原始行数据' },
  sub: { type: String, default: '完整原始内容（单行公式栏仅截断显示）' },
  text: { type: String, default: '' }
})
const emit = defineEmits(['close'])

function close() { emit('close') }
function onKey(e) { if (e.key === 'Escape') close() }
async function onCopy() {
  const ok = await copyText(props.text)
  toast(ok ? '已复制原始行数据' : '复制失败', ok ? 'i-check' : 'i-x')
}
onMounted(() => document.addEventListener('keydown', onKey))
onBeforeUnmount(() => document.removeEventListener('keydown', onKey))
</script>

<template>
  <Teleport to="body">
    <div class="uv-raw-modal" id="uvRawModal" @click.self="close">
      <div class="uv-raw-card" role="dialog" aria-modal="true">
        <div class="uv-raw-hd">
          <svg class="ic"><use href="#i-edit"/></svg>
          <span>{{ title }}</span>
          <span class="uv-raw-sub">{{ sub }}</span>
          <span class="spacer"></span>
          <button type="button" class="btn ghost uv-raw-close" title="关闭" @click="close">×</button>
        </div>
        <pre class="uv-raw-bd">{{ text }}</pre>
        <div class="uv-raw-ft">
          双击公式栏可再次打开 · 可直接选中复制下方完整内容
          <span class="spacer"></span>
          <button type="button" class="btn ghost uv-raw-copy" @click="onCopy">
            <svg class="ic"><use href="#i-copy"/></svg>复制全部
          </button>
        </div>
      </div>
    </div>
  </Teleport>
</template>
