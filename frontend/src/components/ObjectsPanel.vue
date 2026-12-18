<script setup>
import { S, loadConnections, toggleConnTree, openDockMenuFor, startDrag, endDrag, toast } from '../store'
import ObjectTree from './ObjectTree.vue'

function refresh() {
  S.connections.forEach(c => { c._loaded = false; c.children = []; c.open = false; c._error = ''; c._cid = '' })
  toast('已刷新对象列表')
}
function addConn() { S.connModal.open = true; S.connModal.conn = null }
</script>

<template>
  <section class="panel" id="pnlObjects" data-panel="objects" aria-label="对象" :class="{ hidden: S.layout.objects === 'hidden', 'mob-active': S.mobOpen === 'objects' }">
    <div class="panel-head" draggable="true" data-drag="objects" @dragstart="startDrag('objects', $event)" @dragend="endDrag">
      <span class="grip" title="拖拽停靠">⋮⋮</span>
      <span class="side-title">对象</span>
      <span class="spacer"></span>
      <button class="icon-btn" title="刷新" id="btnRefresh" @click="refresh"><svg class="ic" style="width:14px;height:14px"><use href="#i-refresh"/></svg></button>
      <button class="icon-btn" title="新建连接" id="btnConnAdd" @click="addConn"><svg class="ic" style="width:14px;height:14px"><use href="#i-plus"/></svg></button>
      <button class="icon-btn dock-menu-btn" data-menu="objects" title="停靠位置" @click.stop="openDockMenuFor('objects', $event)"><svg class="ic" style="width:14px;height:14px"><use href="#i-chev"/></svg></button>
      <button class="mob-panel-close" title="关闭" @click="S.mobOpen = null">×</button>
    </div>
    <div class="panel-body">
      <div class="filter">
        <svg class="ic" style="width:13px;height:13px"><use href="#i-search"/></svg>
        <input id="treeFilter" v-model="S.treeFilter" placeholder="过滤表 / 视图 / 例程">
      </div>
      <ObjectTree />
    </div>
  </section>
</template>
