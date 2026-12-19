<script setup>
/* 筛选条件树节点（条件 / 条件组，可嵌套括号组）—— 与参考前端 renderTablePane 的 condRow / groupHTML 对齐 */
import { FILTER_OPS, filterOpLabel, normalizeFilterOp } from '../table'

const props = defineProps({
  node: { type: Object, required: true },
  path: { type: String, default: '' },
  showConn: { type: Boolean, default: false },
  cols: { type: Array, default: () => [] },
  eng: { type: String, default: 'mysql' },
  onDelete: { type: Function, default: null }
})

function newCond() {
  return { kind: 'cond', enabled: true, conn: 'AND', field: props.cols[0] ? props.cols[0].name : '', op: '=', value: '' }
}
function addCond() { props.node.items.push(newCond()) }
function addGrp() { props.node.items.push({ kind: 'group', enabled: true, conn: 'AND', items: [newCond()] }) }
function del() { if (props.onDelete) props.onDelete() }
function toggleEn(e) { props.node.enabled = !!e.target.checked }
function onConn(e) { props.node.conn = e.target.value }
function onField(e) { props.node.field = e.target.value }
function onOp(e) { props.node.op = e.target.value }
function valPlaceholder() {
  const op = normalizeFilterOp(props.node.op)
  if (['IS NULL', 'IS NOT NULL', '是空', '不是空'].includes(op)) return '（此操作符无需值）'
  if (op === 'BETWEEN' || op === '不介于') return '起始值, 结束值'
  if (op === 'IN' || op === 'NOT IN') return '值1, 值2, …'
  return '值'
}
function childDel(i) { props.node.items.splice(i, 1) }
</script>

<template>
  <!-- 条件行 -->
  <div v-if="node.kind === 'cond'" class="cond" :class="{ off: node.enabled === false }" :data-path="path">
    <input type="checkbox" class="c-en" :checked="node.enabled !== false" title="勾选生效 / 取消忽略" aria-label="启用此条件" @change="toggleEn" />
    <select class="c-conn" data-k="conn" :style="showConn ? '' : 'visibility:hidden'" :value="String(node.conn || 'AND').toUpperCase()" @change="onConn">
      <option value="AND">AND</option>
      <option value="OR">OR</option>
    </select>
    <select class="c-field" data-k="field" aria-label="字段" :value="node.field" @change="onField">
      <option v-for="x in cols" :key="x.name" :value="x.name">{{ x.name }}</option>
    </select>
    <select class="c-op" data-k="op" aria-label="操作符" :value="normalizeFilterOp(node.op)" @change="onOp">
      <option v-for="o in FILTER_OPS" :key="o" :value="o">{{ filterOpLabel(o) }}</option>
    </select>
    <input class="c-val" data-k="val" :value="node.value == null ? '' : node.value" :placeholder="valPlaceholder()" aria-label="值"
           @input="node.value = $event.target.value" />
    <button class="icon-btn c-del" title="删除条件" @click="del"><svg class="ic"><use href="#i-x"/></svg></button>
  </div>

  <!-- 条件组 -->
  <div v-else class="grp" :class="{ off: node.enabled === false }" :data-path="path">
    <div class="grp-head">
      <input type="checkbox" class="c-en" :checked="node.enabled !== false" title="整组启用/忽略" @change="toggleEn" />
      <select class="c-conn" data-k="conn" :style="showConn ? '' : 'visibility:hidden'" :value="String(node.conn || 'AND').toUpperCase()" @change="onConn">
        <option value="AND">AND</option>
        <option value="OR">OR</option>
      </select>
      <span class="grp-tag"><svg class="ic"><use href="#i-filt"/></svg>条件组 <span class="dim">( … )</span></span>
      <span class="spacer"></span>
      <button class="btn ghost grp-add-cond" title="组内加条件" @click="addCond">+ 条件</button>
      <button class="btn ghost grp-add-grp" title="组内加子组" @click="addGrp">+ 子组</button>
      <button class="icon-btn c-del" title="删除整组" @click="del"><svg class="ic"><use href="#i-x"/></svg></button>
    </div>
    <div class="grp-body">
      <FilterNode v-for="(it, i) in node.items" :key="i" :node="it" :path="path + '.' + i" :show-conn="i > 0"
                  :cols="cols" :eng="eng" :on-delete="() => childDel(i)" />
    </div>
    <div class="grp-tail">)</div>
  </div>
</template>
