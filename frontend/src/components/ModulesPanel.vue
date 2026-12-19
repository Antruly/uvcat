<script setup>
import { computed, ref, watch, onMounted, onBeforeUnmount, nextTick } from 'vue'
import { S, MODS, SYS_MODS, DB_CAPS, activeConn, curWs, ctxOf, SYS_ID, activateCtx, openModuleTab, openDockMenuFor, startDrag, endDrag, activeTab } from '../store'
import { TYPE_NAME } from '../dbicons'
import { can as permCan } from '../perm'

const isBar = computed(() => S.layout.modules === 'top' || S.layout.modules === 'bottom')
const listEl = ref(null)
const tight = ref(false)
const xtight = ref(false)
function measure() {
  if (!isBar.value || !listEl.value) { tight.value = false; xtight.value = false; return }
  const n = Math.max(1, list.value.length)
  const cols = Math.ceil(n / 2)
  const per = listEl.value.clientWidth / cols
  tight.value = per < 124
  xtight.value = per < 98
}
let ro = null
onMounted(() => {
  nextTick(measure)
  if (typeof ResizeObserver !== 'undefined') {
    ro = new ResizeObserver(() => measure())
    if (listEl.value) ro.observe(listEl.value)
  }
  window.addEventListener('resize', measure)
})
onBeforeUnmount(() => {
  if (ro) ro.disconnect()
  window.removeEventListener('resize', measure)
})
const w = computed(() => curWs())
const hasConn = computed(() => !!(w.value && (w.value.connTabs || []).some(c => c.connId !== SYS_ID)))
const activeSys = computed(() => !!(w.value && w.value.activeConn === SYS_ID))
const engine = computed(() => (activeConn() ? activeConn().db : 'mysql'))
const engName = computed(() => TYPE_NAME[engine.value] || engine.value)
const effMode = computed(() => (!hasConn.value || activeSys.value) ? 'sys' : S.moduleMode)

const dbList = computed(() => {
  const caps = DB_CAPS[engine.value] || DB_CAPS.mysql
  return MODS.filter(m => caps.includes(m[0]))
})
const sysList = computed(() => SYS_MODS.map(k => MODS.find(m => m[0] === k)).filter(Boolean).filter(m => m[0] !== 'storage-cleaner' || permCan('system.storage')))
const list = computed(() => effMode.value === 'sys' ? sysList.value : dbList.value)
watch([list, isBar, () => S.layout.modules], () => nextTick(measure))

const gridStyle = computed(() => {
  if (!isBar.value) return null
  const n = Math.max(1, list.value.length)
  const cols = Math.ceil(n / 2)
  return { gridTemplateColumns: 'repeat(' + cols + ', minmax(0, 1fr))', width: '100%', maxWidth: (cols * 152) + 'px' }
})

const activeModId = computed(() => {
  const t = activeTab()
  return t && t.type === 'module' ? t.id : ''
})

function pick(m) {
  S.moduleMode = effMode.value === 'sys' && !activeSys.value ? 'sys' : (sysList.value.includes(m) ? 'sys' : 'db')
  openModuleTab(m[0])
}
function switchDb() {
  if (!hasConn.value) return
  if (activeSys.value) {
    const ctx = (w.value.connTabs || []).find(c => c.connId !== SYS_ID)
    if (ctx) activateCtx(ctx)
  }
  S.moduleMode = 'db'
}
function switchSys() { S.moduleMode = 'sys' }
</script>

<template>
  <section class="panel" id="pnlModules" data-panel="modules" aria-label="功能菜单" :class="{ hidden: S.layout.modules === 'hidden', 'mob-active': S.mobOpen === 'modules' }">
    <div class="panel-head" draggable="true" data-drag="modules" @dragstart="startDrag('modules', $event)" @dragend="endDrag">
      <span class="grip" title="拖拽停靠">⋮⋮</span>
      <span class="side-title">功能</span>
      <span class="spacer"></span>
      <div v-if="isBar" id="modSwitch">
        <button class="ms-tab" :class="{ on: effMode === 'db' }" :disabled="!hasConn"
                :title="hasConn ? '数据库功能 · ' + engName + '（' + dbList.length + ' 项）' : '先选择一个数据库连接'"
                @click="switchDb">
          <svg class="ic"><use href="#i-db"/></svg><span>数据库 · {{ hasConn ? dbList.length : 0 }}</span>
        </button>
        <button class="ms-tab" :class="{ on: effMode === 'sys' }" :title="'系统功能（' + sysList.length + ' 项）'" @click="switchSys">
          <svg class="ic"><use href="#i-key"/></svg><span>系统 · {{ sysList.length }}</span>
        </button>
      </div>
      <button class="icon-btn dock-menu-btn" data-menu="modules" title="停靠位置" @click.stop="openDockMenuFor('modules', $event)"><svg class="ic" style="width:14px;height:14px"><use href="#i-chev"/></svg></button>
      <button class="mob-panel-close" title="关闭" @click="S.mobOpen = null">×</button>
    </div>
    <div class="panel-body">
      <div v-if="!isBar" id="modSwitch">
        <button class="ms-tab" :class="{ on: effMode === 'db' }" :disabled="!hasConn"
                :title="hasConn ? '数据库功能 · ' + engName + '（' + dbList.length + ' 项）' : '先选择一个数据库连接'"
                @click="switchDb">
          <svg class="ic"><use href="#i-db"/></svg><span>数据库 · {{ hasConn ? dbList.length : 0 }}</span>
        </button>
        <button class="ms-tab" :class="{ on: effMode === 'sys' }" :title="'系统功能（' + sysList.length + ' 项）'" @click="switchSys">
          <svg class="ic"><use href="#i-key"/></svg><span>系统 · {{ sysList.length }}</span>
        </button>
      </div>
      <div class="side-mods" id="modList" ref="listEl" :class="{ 'grid-wrap': isBar, 'two-row': isBar, tight: isBar && tight, xtight: isBar && xtight }" :style="gridStyle">
        <button v-for="m in list" :key="m[0]" class="mod-btn" :class="{ active: activeModId === 'mod-' + m[0] }" :data-mod="m[0]" :style="{ '--mc': m[3] || '#94a3b8' }" @click="pick(m)">
          <svg class="ic"><use :href="'#' + m[2]"/></svg><span>{{ m[1] }}</span>
        </button>
      </div>
    </div>
  </section>
</template>
