<script setup>
import { S, clearHistory, openQueryTab, activeTab, activeConn, toast, openDockMenuFor, startDrag, endDrag } from '../store'

function fmtTime(ts) {
  try {
    const d = new Date(ts)
    if (isNaN(d.getTime())) return ''
    const now = new Date()
    const sameDay = d.toDateString() === now.toDateString()
    const pad = n => String(n).padStart(2, '0')
    return sameDay ? (pad(d.getHours()) + ':' + pad(d.getMinutes()) + ':' + pad(d.getSeconds()))
      : (d.getMonth() + 1) + '-' + d.getDate() + ' ' + pad(d.getHours()) + ':' + pad(d.getMinutes())
  } catch (e) { return '' }
}
function pick(h) {
  const t = activeTab()
  if (t && t.type === 'query') { t.sql = h.sql; t.result = null; t.error = ''; t.ran = false }
  else openQueryTab(activeConn(), h.sql)
  toast('已填入编辑器 · Ctrl+Enter 运行')
}
</script>

<template>
  <section class="panel history" id="historyPanel" data-panel="history" aria-label="查询历史" :class="{ hidden: S.layout.history === 'hidden', 'mob-active': S.mobOpen === 'history' }">
    <div class="panel-head" draggable="true" data-drag="history" @dragstart="startDrag('history', $event)" @dragend="endDrag">
      <span class="grip" title="拖拽停靠">⋮⋮</span>
      <span class="side-title">查询历史</span>
      <span class="spacer"></span>
      <button class="icon-btn dock-menu-btn" data-menu="history" title="停靠位置" @click.stop="openDockMenuFor('history', $event)"><svg class="ic" style="width:14px;height:14px"><use href="#i-chev"/></svg></button>
      <button class="icon-btn" title="清空历史" id="btnHistClear" @click="clearHistory"><svg class="ic" style="width:13px;height:13px"><use href="#i-x"/></svg></button>
      <button class="mob-panel-close" title="关闭" @click="S.mobOpen = null">×</button>
    </div>
    <div class="panel-body">
      <div class="hist-list" id="histList">
        <div v-if="!S.history.length" class="hist-empty">还没有查询记录</div>
        <div v-for="(h, i) in S.history" :key="h.id || i" class="hist-item" @click="pick(h)">
          <div class="sql">{{ h.sql }}</div>
          <div class="meta">
            <span :class="{ ok: h.ok }">{{ h.ok ? '✓' : '✗' }}</span>
            <span>{{ h.rows != null ? h.rows : 0 }} 行</span>
            <span>{{ h.elapsed_ms != null ? h.elapsed_ms : 0 }} ms</span>
            <span>{{ fmtTime(h.ts) }}</span>
          </div>
        </div>
      </div>
    </div>
  </section>
</template>
