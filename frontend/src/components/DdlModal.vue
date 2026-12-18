<script setup>
import { onMounted, onBeforeUnmount } from 'vue'
import { S, toast } from '../store'

async function copyDdl() {
  const txt = S.ddlModal.content || ''
  if (!txt) return
  try {
    if (navigator.clipboard && navigator.clipboard.writeText) await navigator.clipboard.writeText(txt)
    else {
      const ta = document.createElement('textarea'); ta.value = txt; ta.style.position = 'fixed'; ta.style.opacity = '0'
      document.body.appendChild(ta); ta.select(); document.execCommand('copy'); ta.remove()
    }
    toast('DDL 已复制', 'i-copy')
  } catch (e) { toast('复制失败：' + (e.message || String(e)), 'i-x') }
}
function close() { S.ddlModal.open = false }
function onKey(e) { if (e.key === 'Escape') close() }
onMounted(() => document.addEventListener('keydown', onKey))
onBeforeUnmount(() => document.removeEventListener('keydown', onKey))
</script>

<template>
  <div v-if="S.ddlModal.open" class="idx-modal" id="ddlModal" @click.self="close">
    <div class="idx-modal-card sql-exp-card" role="dialog" aria-modal="true" aria-label="查看对象定义 DDL" style="width:min(820px,100%)">
      <div class="idx-modal-hd">
        <svg class="ic"><use href="#i-copy"/></svg><span>对象定义 DDL · {{ S.ddlModal.title }}</span>
        <span class="muted" style="font-weight:400;font-size:11.5px">{{ S.ddlModal.subtitle }}</span>
        <button class="dm-close" type="button" id="ddlClose" aria-label="关闭" @click="close"><svg class="ic"><use href="#i-x"/></svg></button>
      </div>
      <div class="idx-modal-b">
        <div v-if="S.ddlModal.error" class="idx-error-box" id="ddlError">读取失败：{{ S.ddlModal.error }}</div>
        <div class="sql-exp-preview">
          <pre id="ddlPreview">{{ S.ddlModal.loading ? '正在读取对象定义…' : (S.ddlModal.error ? '' : S.ddlModal.content) }}</pre>
        </div>
      </div>
      <div class="idx-modal-ft">
        <span class="idx-modal-tip">来源：<span class="mono">{{ S.ddlModal.endpoint || '/api/meta/ddl' }}</span></span>
        <button class="btn ghost" type="button" @click="close">关闭</button>
        <button class="btn run" type="button" id="ddlCopy" :disabled="!S.ddlModal.content" @click="copyDdl"><svg class="ic"><use href="#i-copy"/></svg>复制 DDL</button>
      </div>
    </div>
  </div>
</template>
