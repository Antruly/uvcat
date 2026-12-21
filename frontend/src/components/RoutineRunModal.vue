<script setup>
import { computed } from 'vue'
import RoutineRunner from './RoutineRunner.vue'
import { connById } from '../store'

const props = defineProps({
  open: { type: Boolean, default: false },
  connId: { type: String, default: '' },
  schema: { type: String, default: '' },
  name: { type: String, default: '' },
  type: { type: String, default: '' }
})
const emit = defineEmits(['close'])
const conn = computed(() => connById(props.connId))
function close() { emit('close') }
</script>

<template>
  <Teleport to="body">
    <div v-if="open" class="modal-backdrop" id="routineRunModal" style="z-index:280" @click.self="close">
      <div class="modal" style="width:760px;max-width:94vw" role="dialog" aria-modal="true" aria-label="运行存储过程/函数">
        <div class="modal-h">
          <span class="cf-ico"><svg class="ic"><use href="#i-play"/></svg></span>
          <span>运行{{ type === 'FUNCTION' ? '函数' : '存储过程' }} · {{ name }}</span>
          <span class="spacer"></span>
          <button class="icon-btn" id="routineRunClose" title="关闭" @click="close">
            <svg class="ic"><use href="#i-x"/></svg>
          </button>
        </div>
        <div class="modal-b" style="max-height:74vh;overflow:auto">
          <div class="cf-target" style="margin-bottom:10px">
            {{ conn ? conn.name : connId }} · {{ schema }}.{{ name }}
          </div>
          <RoutineRunner
            :conn-id="connId"
            :schema="schema"
            :name="name"
            :type="type"
            btn-id="routineRunGo"
          />
        </div>
        <div class="modal-f">
          <span class="muted" style="font-size:11.5px">POST /api/routine/execute · 需要 routine:execute 权限</span>
          <span class="spacer"></span>
          <button class="btn ghost" id="routineRunDone" @click="close">关闭</button>
        </div>
      </div>
    </div>
  </Teleport>
</template>
