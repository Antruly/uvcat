<script setup>
import { computed } from 'vue'
import { DB_ICONS, dbType } from '../dbicons'

const props = defineProps({
  kind: { type: String, default: 'mysql' },
  cls: { type: String, default: '' }
})
const key = computed(() => dbType(props.kind).key)
const label = computed(() => dbType(props.kind).label)
const svg = computed(() => DB_ICONS[key.value] || DB_ICONS.mysql)
</script>

<template>
  <span class="db-ico" :class="['k-' + key, cls]" :title="label" v-html="svg"></span>
</template>
