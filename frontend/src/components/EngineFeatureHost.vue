<script setup>
import { computed } from 'vue'
import { activeConn, connById, MOD_TITLE } from '../store'
import { getEngineModule } from '../engineModules'
import { getSharedModule } from '../sharedModules'

const props = defineProps({ tab: Object })
const conn = computed(() => (props.tab && props.tab.connId && connById(props.tab.connId)) || activeConn())
const comp = computed(() => {
  const key = props.tab && props.tab.mod
  return getEngineModule(conn.value && conn.value.db, key) || getSharedModule(key)
})
const title = computed(() => (props.tab && (props.tab.title || MOD_TITLE[props.tab.mod])) || '')
</script>

<template>
  <component v-if="comp" :is="comp" :key="(tab && tab.id) + ':' + ((tab && tab.__ctxRev) || 0)" :tab="tab" :conn="conn" />
  <div v-else class="pane active" :data-tab="tab && tab.id">
    <div style="padding:16px">
      <div class="card">
        <div class="card-h">
          <svg class="ic"><use href="#i-proc"/></svg>
          <span class="bk-ttl">{{ title }}</span>
          <span class="muted">Vue3 模块迁移中 · 功能以参考页为准</span>
          <span class="spacer"></span>
          <a class="btn ghost" href="/static/reference.html" target="_blank" rel="noopener">参考页对照</a>
        </div>
      </div>
    </div>
  </div>
</template>
