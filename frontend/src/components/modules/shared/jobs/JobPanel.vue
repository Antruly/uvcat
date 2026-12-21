<script setup>
import { ref, reactive, computed, onMounted, onBeforeUnmount } from 'vue'
import { fmtSize } from '../../../../api'
import { toast } from '../../../../store'
import { t, translateJobMessage } from '../../../../i18n'
import {
  fetchJobs, pauseJob, resumeJob, stopJob, downloadJob, deleteJob, errText
} from './jobApi'

const props = defineProps({
  kind: { type: String, required: true },
  title: { type: String, default: '' }
})
const emit = defineEmits(['finished'])

const jobs = ref([])
const total = ref(0)
const loaded = ref(false)
const loading = ref(false)
const error = ref('')
const filterState = ref('')
const filterConn = ref('')
const limit = ref(30)
const expanded = reactive({})
const actionBusy = reactive({})
const del = reactive({ open: false, job: null, busy: false, error: '' })

let alive = true
let timer = null
let pollSeq = 0
let inFlight = false
let visibilityBound = false
const seenStates = {}
const activeSeen = new Set()
const panelMountedAt = Date.now()
let listInitialized = false

const kindLabel = computed(() => {
  if (props.title) return t(props.title)
  if (props.kind === 'restore') return t('还原任务', 'Restore jobs')
  if (props.kind === 'import') return t('导入任务', 'Import jobs')
  if (props.kind === 'export') return t('导出任务', 'Export jobs')
  return t('任务', 'Jobs')
})

const activeJobs = computed(() =>
  (jobs.value || []).filter(j => j && (j.state === 'running' || j.state === 'paused')))
const historyJobs = computed(() => {
  const list = (jobs.value || []).filter(j => j && j.state !== 'running' && j.state !== 'paused')
  return list
})
const displayJobs = computed(() => activeJobs.value.concat(historyJobs.value))
const hasActive = computed(() => activeJobs.value.length > 0)
const canMore = computed(() => jobs.value.length < total.value)

function stateLabel(s, status) {
  const v = s || (status === 'ok' ? 'done' : (status === 'stopped' ? 'cancelled' : status)) || ''
  if (v === 'running') return t('运行中', 'Running')
  if (v === 'paused') return t('已暂停', 'Paused')
  if (v === 'done') return t('已完成', 'Completed')
  if (v === 'failed') return t('失败', 'Failed')
  if (v === 'cancelled') return t('已停止', 'Stopped')
  return v || t('未知', 'Unknown')
}
function stateClass(j) {
  const s = j && j.state
  if (s === 'running') return 'y'
  if (s === 'paused') return 'n'
  if (s === 'done') return 'g'
  if (s === 'failed') return 'r'
  return 'n'
}
function subtypeLabel(j) {
  if (!j) return ''
  const sub = String(j.subtype || '')
  if (j.kind === 'restore') {
    if (sub === 'uvb') return t('UVBAK 归档', 'UVBAK archive')
    if (sub === 'dir') return t('目录备份', 'Directory backup')
    if (sub === 'sql') return t('SQL 脚本', 'SQL script')
    return t('还原', 'Restore')
  }
  if (j.kind === 'import') return (sub || 'sql').toUpperCase() + ' ' + t('导入', 'import')
  if (j.kind === 'export') {
    if (sub === 'result') return t('结果导出', 'Result export')
    if (sub === 'table_sql') return t('表 SQL 导出', 'Table SQL export')
    if (sub === 'sql_dump') return t('库 SQL 导出', 'Database SQL export')
    return t('导出', 'export')
  }
  return sub || t('任务', 'Job')
}
function progressOf(j) {
  const p = (j && j.progress) || {}
  return {
    percent: p.percent !== undefined ? p.percent : (j && j.percent !== undefined ? j.percent : -1),
    phase: p.phase || (j && j.phase) || '',
    message: p.message || (j && j.progress_message) || '',
    processed_bytes: Number(p.processed_bytes || (j && j.processed_bytes) || 0),
    total_bytes: Number(p.total_bytes || (j && j.total_bytes) || 0),
    tables_done: Number(p.tables_done || (j && j.tables_done) || 0),
    tables_total: Number(p.tables_total || (j && j.tables_total) || 0),
    rows_done: Number(p.rows_done || (j && j.rows_done) || 0),
    rows_total: Number(p.rows_total || (j && j.rows_total) || 0),
    current_table: p.current_table || ''
  }
}
function percentOf(j) {
  const p = Number(progressOf(j).percent)
  if (!isFinite(p) || p < 0) return -1
  return Math.max(0, Math.min(100, Math.round(p)))
}
function progressText(j) {
  const p = progressOf(j)
  const pct = percentOf(j)
  const bits = []
  if (j.state === 'paused') bits.push(t('已暂停', 'Paused'))
  else if (j.state === 'done') bits.push(t('已完成', 'Completed'))
  else if (j.state === 'failed') bits.push(t('失败', 'Failed'))
  else if (j.state === 'cancelled') bits.push(t('已停止', 'Stopped'))
  else if (j.state === 'running') bits.push(t('运行中', 'Running'))
  if (pct >= 0) bits.push(pct + '%')
  else if (j.state === 'running') bits.push(t('进行中', 'In progress'))
  if (p.processed_bytes > 0) {
    bits.push(p.total_bytes > 0
      ? fmtSize(p.processed_bytes) + ' / ' + fmtSize(p.total_bytes)
      : t('已处理 ', 'Processed ') + fmtSize(p.processed_bytes))
  }
  if (p.tables_total > 0) bits.push(t('表 ', 'Tables ') + p.tables_done + '/' + p.tables_total)
  if (p.rows_total > 0) bits.push(t('行 ', 'Rows ') + p.rows_done + '/' + p.rows_total)
  else if (p.rows_done > 0) bits.push(t('行 ', 'Rows ') + p.rows_done)
  if (p.current_table) bits.push(p.current_table)
  if (p.message) bits.push(translateJobMessage(p.message))
  return bits.join(' · ')
}
function fmtTime(ms) {
  if (!ms) return '—'
  try {
    const d = new Date(Number(ms))
    const p = n => (n < 10 ? '0' : '') + n
    return p(d.getHours()) + ':' + p(d.getMinutes()) + ':' + p(d.getSeconds())
  } catch (e) { return '—' }
}
function elapsedText(j) {
  const ms = Number(j.elapsed_ms || 0)
  if (!ms) return ''
  return ms < 1000 ? ms + 'ms' : (ms / 1000).toFixed(1) + 's'
}
function safeJson(v) {
  try { return JSON.stringify(v) } catch (e) { return String(v) }
}
function summarizeResultItem(o) {
  if (o == null) return ''
  if (typeof o !== 'object') return String(o)
  if (Array.isArray(o)) return o.map(summarizeResultItem).join(', ')
  const kind = o.kind || o.type || ''
  const name = o.object || o.name || o.table || o.file || ''
  const status = o.status || (o.ok === false ? 'failed' : (o.ok === true ? 'ok' : ''))
  const rows = Number(o.rows || 0)
  let bits = [kind, name].filter(Boolean).join(' ')
  if (!bits) return safeJson(o)
  if (status) bits += ': ' + status
  if (rows > 0) bits += ' (+' + rows + ' rows)'
  if (o.error) bits += ' (' + translateJobMessage(o.error) + ')'
  return bits
}
function summarizeResultValue(v) {
  if (v == null) return ''
  if (Array.isArray(v)) return v.length ? v.map(summarizeResultItem).join(', ') : '0'
  if (typeof v === 'object') return summarizeResultItem(v)
  return String(v)
}
function resultSummary(j) {
  const r = j && j.result
  if (!r || typeof r !== 'object') return ''
  const bits = []
  const scalar = v => (v != null && typeof v === 'object') ? summarizeResultValue(v) : String(v)
  if (r.rows !== undefined) bits.push('rows=' + scalar(r.rows))
  if (r.tables !== undefined) bits.push('tables=' + scalar(r.tables))
  if (r.tables_done !== undefined && r.tables_total !== undefined)
    bits.push('tables=' + scalar(r.tables_done) + '/' + scalar(r.tables_total))
  if (r.objects !== undefined) {
    if (Array.isArray(r.objects)) bits.push('objects: ' + summarizeResultValue(r.objects))
    else bits.push('objects=' + scalar(r.objects))
  }
  if (r.items !== undefined) {
    if (Array.isArray(r.items)) bits.push('items=' + r.items.length + (r.items.length ? ' (' + summarizeResultValue(r.items) + ')' : ''))
    else bits.push('items=' + scalar(r.items))
  }
  if (r.executed !== undefined) bits.push('executed=' + scalar(r.executed))
  if (r.failed !== undefined) bits.push('failed=' + scalar(r.failed))
  if (r.bytes !== undefined) bits.push('bytes=' + (typeof r.bytes === 'object' ? scalar(r.bytes) : fmtSize(r.bytes)))
  if (r.statements !== undefined) bits.push('statements=' + scalar(r.statements))
  if (Array.isArray(r.errors)) bits.push('errors=' + r.errors.length)
  if (Array.isArray(r.conflicts) && r.conflicts.length)
    bits.push('conflicts=' + r.conflicts.map(summarizeResultItem).join(', '))
  return bits.join(' · ')
}
function errorList(j) {
  const out = []
  if (!j) return out
  if (j.error) out.push(translateJobMessage(j.error))
  const r = j.result
  if (r && typeof r === 'object') {
    if (Array.isArray(r.errors)) {
      r.errors.forEach(x => {
        const s = (x && typeof x === 'object') ? translateJobMessage(x.reason || x.error || safeJson(x)) : translateJobMessage(String(x))
        if (s && !out.includes(s)) out.push(s)
      })
    }
    if (r.first_error) { const s = translateJobMessage(String(r.first_error)); if (!out.includes(s)) out.push(s) }
    if (r.error) { const s = translateJobMessage(String(r.error)); if (!out.includes(s)) out.push(s) }
    if (Array.isArray(r.conflicts) && r.conflicts.length)
      out.push('conflicts: ' + r.conflicts.map(summarizeResultItem).join(', '))
  }
  return out.slice(0, 12)
}
function resultFile(j) {
  const r = (j && j.result) || {}
  return r.filename || r.file || (j && j.file_name) || ''
}
function resultBytes(j) {
  const r = (j && j.result) || {}
  const n = Number(r.bytes != null ? r.bytes : (j && j.file_size) || 0)
  return n
}
function toggleLogs(j) {
  expanded[j.id] = !expanded[j.id]
}
function isExpanded(j) { return !!expanded[j.id] }
function isTerminal(j) {
  const st = j && j.state
  return st === 'done' || st === 'failed' || st === 'cancelled'
}
function hasResultFile(j) {
  return !!(j && j.kind === 'export' && (j.downloadable || resultFile(j)))
}
function openDelete(j) {
  if (!j || !j.id) return
  if (!isTerminal(j)) {
    toast(t('运行中或已暂停的任务不能删除，请先停止任务。', 'Running or paused jobs cannot be deleted. Stop the job first.'), 'i-x')
    return
  }
  del.job = j
  del.busy = false
  del.error = ''
  del.open = true
}
function closeDelete() {
  if (del.busy) return
  del.open = false
  del.job = null
  del.error = ''
}
async function confirmDelete() {
  if (del.busy || !del.job) return
  const j = del.job
  const key = j.id + ':delete'
  if (actionBusy[key]) return
  actionBusy[key] = true
  del.busy = true
  del.error = ''
  try {
    const r = await deleteJob(j.id, true)
    if (!r || r.ok === false) throw new Error((r && (r.error || r.code)) || t('删除失败', 'Delete failed'))
    jobs.value = (jobs.value || []).filter(x => !x || x.id !== j.id)
    if (total.value > 0) total.value -= 1
    toast(t('已删除任务', 'Job deleted'))
    del.open = false
    del.job = null
    refreshNow()
  } catch (e) {
    const msg = t('删除失败：', 'Delete failed: ') + errText(e)
    del.error = msg
    toast(msg, 'i-x')
  } finally {
    del.busy = false
    delete actionBusy[key]
  }
}

function applyList(list) {
  const arr = Array.isArray(list) ? list : []
  jobs.value = arr
  if (!listInitialized) {
    // 首次加载只恢复历史记录，不为旧任务弹提示/触发完成事件
    listInitialized = true
    for (const j of arr) {
      if (!j || !j.id) continue
      const st = String(j.state || '')
      if (st === 'running' || st === 'paused') activeSeen.add(j.id)
      else if (st) seenStates[j.id] = st
    }
    return
  }
  for (const j of arr) {
    if (!j || !j.id) continue
    const st = String(j.state || '')
    if (st === 'running' || st === 'paused') { activeSeen.add(j.id); continue }
    if (st === 'done' || st === 'failed' || st === 'cancelled') {
      if (!seenStates[j.id]) {
        seenStates[j.id] = st
        const isFresh = activeSeen.has(j.id) || Number(j.started_at_ms || 0) >= panelMountedAt - 3000
        if (isFresh) {
          if (st === 'done') {
            const f = resultFile(j)
            toast(kindLabel.value + t('完成', ' completed') + (f ? t('：', ': ') + f : ''))
          } else if (st === 'failed') {
            toast(kindLabel.value + t('失败：', ' failed: ') + translateJobMessage(j.error || errorList(j)[0] || j.id), 'i-x')
          } else if (st === 'cancelled') {
            toast(kindLabel.value + t('已停止', ' stopped'))
          }
          emit('finished', j)
        }
      }
    }
  }
}

function schedule(delay) {
  if (timer) { clearTimeout(timer); timer = null }
  if (!alive) return
  const d = delay != null ? delay : (hasActive.value ? 1500 : 5000)
  timer = setTimeout(() => { if (alive) load(false) }, d)
}

async function load(force) {
  if (inFlight && !force) return
  inFlight = true
  loading.value = true
  const my = ++pollSeq
  try {
    const j = await fetchJobs({
      kind: props.kind,
      state: filterState.value,
      connection_id: filterConn.value.trim(),
      limit: limit.value,
      offset: 0
    })
    if (!alive || my !== pollSeq) return
    if (!j || j.ok === false) throw new Error((j && j.error) || t('读取任务失败', 'Failed to load jobs'))
    error.value = ''
    total.value = Number(j.total || 0)
    applyList(j.jobs)
    loaded.value = true
  } catch (e) {
    if (!alive || my !== pollSeq) return
    error.value = t('读取任务失败：', 'Failed to load jobs: ') + errText(e)
  } finally {
    if (my === pollSeq) {
      inFlight = false
      loading.value = false
    }
    schedule()
  }
}

function refreshNow() {
  load(true)
}
function loadMore() {
  limit.value += 30
  load(true)
}
function resetFilters() {
  filterState.value = ''
  filterConn.value = ''
  limit.value = 30
  load(true)
}
function onVisibility() {
  if (typeof document !== 'undefined' && !document.hidden) refreshNow()
  else schedule()
}

async function act(j, action) {
  if (!j || !j.id) return
  const key = j.id + ':' + action
  if (actionBusy[key]) return
  if (action === 'stop') {
    if (typeof window !== 'undefined' && !window.confirm(t('确认停止任务 ', 'Stop job ') + (j.file_name || j.connection || j.id) + t('？', '?'))) return
  }
  actionBusy[key] = true
  try {
    const fn = action === 'pause' ? pauseJob : (action === 'resume' ? resumeJob : stopJob)
    const r = await fn(j.id)
    if (!r || r.ok === false) throw new Error((r && (r.error || r.code)) || t('任务操作失败', 'Job operation failed'))
    if (r.job) {
      const list = jobs.value.slice()
      const idx = list.findIndex(x => x && x.id === r.job.id)
      if (idx >= 0) list[idx] = r.job
      jobs.value = list
    }
    if (action === 'pause') toast(t('已暂停任务', 'Job paused'))
    else if (action === 'resume') toast(t('已继续任务', 'Job resumed'))
    else toast(t('已停止任务', 'Job stopped'))
    refreshNow()
  } catch (e) {
    toast(t('操作失败：', 'Operation failed: ') + errText(e), 'i-x')
  } finally {
    delete actionBusy[key]
  }
}

async function download(j) {
  if (!j || !j.id || !j.downloadable) return
  const key = j.id + ':download'
  if (actionBusy[key]) return
  actionBusy[key] = true
  try {
    const r = await downloadJob(j.id)
    if (!r.ok) {
      let msg = t('下载失败', 'Download failed')
      try {
        const t = await r.text()
        const d = JSON.parse(t)
        if (d && d.error) msg = translateJobMessage(d.error)
      } catch (e) {}
      throw new Error(msg)
    }
    const blob = await r.blob()
    let name = resultFile(j) || j.file_name || (j.id + '.bin')
    const cd = r.headers.get('content-disposition') || ''
    const m = /filename\*?=(?:UTF-8'')?"?([^";]+)"?/i.exec(cd)
    if (m) { try { name = decodeURIComponent(m[1]) } catch (e) { name = m[1] } }
    const url = URL.createObjectURL(blob)
    const a = document.createElement('a')
    a.href = url
    a.download = name
    document.body.appendChild(a)
    a.click()
    setTimeout(() => { URL.revokeObjectURL(url); a.remove() }, 1000)
  } catch (e) {
    toast(t('下载失败：', 'Download failed: ') + errText(e), 'i-x')
  } finally {
    delete actionBusy[key]
  }
}

onMounted(() => {
  alive = true
  load(true)
  if (typeof document !== 'undefined') {
    visibilityBound = true
    document.addEventListener('visibilitychange', onVisibility)
  }
})
onBeforeUnmount(() => {
  alive = false
  if (timer) { clearTimeout(timer); timer = null }
  pollSeq++
  if (visibilityBound && typeof document !== 'undefined') {
    document.removeEventListener('visibilitychange', onVisibility)
    visibilityBound = false
  }
})
defineExpose({ refreshNow, loadMore })
</script>

<template>
  <div class="card jp-card">
    <div class="card-h jp-head">
      <svg class="ic"><use href="#i-hist"/></svg>
      <span class="jp-title">{{ kindLabel }}</span>
      <span class="muted">{{ activeJobs.length ? (activeJobs.length + t(' 个进行中', ' active')) : t('无进行中任务', 'No active jobs') }}</span>
      <span class="spacer"></span>
      <select class="inp jp-filter" v-model="filterState" @change="load(true)" :title="t('按状态筛选', 'Filter by state')">
        <option value="">{{ t('全部状态', 'All states') }}</option>
        <option value="running">{{ t('运行中', 'Running') }}</option>
        <option value="paused">{{ t('已暂停', 'Paused') }}</option>
        <option value="done">{{ t('已完成', 'Completed') }}</option>
        <option value="failed">{{ t('失败', 'Failed') }}</option>
        <option value="cancelled">{{ t('已停止', 'Stopped') }}</option>
      </select>
      <input class="inp jp-filter jp-conn" v-model="filterConn" @keyup.enter="load(true)" :placeholder="t('连接 / 库筛选', 'Filter connection / schema')">
      <button class="btn ghost" :disabled="loading" @click="load(true)">{{ loading ? t('刷新中…', 'Refreshing…') : t('刷新', 'Refresh') }}</button>
      <button v-if="filterState || filterConn" class="btn ghost" @click="resetFilters">{{ t('清除筛选', 'Clear filters') }}</button>
    </div>
    <div class="card-b jp-body">
      <div v-if="error" class="jp-error">{{ error }}</div>
      <div v-if="!loaded && !error" class="muted">{{ t('加载中…', 'Loading…') }}</div>
      <div v-else-if="!displayJobs.length" class="muted">
        {{ props.kind === 'restore' ? t('当前没有还原任务；提交还原后任务会显示在这里，刷新页面也不会丢失。', 'No restore jobs yet. Submitted jobs appear here and survive a page refresh.') :
           (props.kind === 'import' ? t('当前没有导入记录；开始导入后任务会显示在这里，刷新页面也不会丢失。', 'No import records yet. Jobs appear here and survive a page refresh.') :
            t('当前没有导出记录；执行导出后任务会显示在这里，刷新页面也不会丢失。', 'No export records yet. Jobs appear here and survive a page refresh.')) }}
      </div>
      <div v-for="j in displayJobs" :key="j.id" class="jp-job" :class="{ active: j.state === 'running' || j.state === 'paused' }" :data-job-id="j.id" :data-job-state="j.state">
        <div class="jp-job-head">
          <span class="badge" :class="j.kind === 'restore' ? 'y' : 'n'">{{ subtypeLabel(j) }}</span>
          <b>{{ j.connection || j.schema || j.file_name || j.id }}</b>
          <span v-if="j.schema && j.schema !== j.connection" class="muted">{{ j.schema }}</span>
          <span v-if="j.file_name" class="muted mono jp-file">{{ j.file_name }}</span>
          <span class="badge" :class="stateClass(j)">{{ stateLabel(j.state, j.status) }}</span>
          <span class="spacer"></span>
          <span class="muted mono jp-time">{{ t('开始', 'Started') }} {{ fmtTime(j.started_at_ms || j.created_at_ms) }}<template v-if="elapsedText(j)"> · {{ elapsedText(j) }}</template></span>
          <template v-if="j.state === 'running' || j.state === 'paused'">
            <button
              v-if="j.state === 'running'"
              class="btn ghost"
              :disabled="!j.pausable || !!actionBusy[j.id + ':pause']"
              :title="j.pausable ? t('暂停任务', 'Pause job') : t('该任务不支持暂停', 'This job cannot be paused')"
              @click="act(j, 'pause')"
            >{{ t('暂停', 'Pause') }}</button>
            <button
              v-if="j.state === 'paused'"
              class="btn ghost"
              :disabled="!!actionBusy[j.id + ':resume']"
              @click="act(j, 'resume')"
            >{{ t('继续', 'Resume') }}</button>
            <button class="btn ghost" :disabled="!!actionBusy[j.id + ':stop']" @click="act(j, 'stop')">{{ t('停止', 'Stop') }}</button>
          </template>
          <button
            v-if="j.downloadable && j.state === 'done'"
            class="btn ghost"
            :disabled="!!actionBusy[j.id + ':download']"
            @click="download(j)"
          >{{ t('下载', 'Download') }}</button>
          <button
            v-if="isTerminal(j)"
            class="btn ghost jp-del-btn"
            :disabled="!!actionBusy[j.id + ':delete']"
            :title="t('删除任务记录（导出结果会同时删除服务器结果文件）', 'Delete job record (exported result file is also deleted)')"
            @click="openDelete(j)"
          >
            <svg class="ic"><use href="#i-tr"/></svg>{{ t('删除', 'Delete') }}
          </button>
          <button class="btn ghost" @click="toggleLogs(j)">{{ isExpanded(j) ? t('收起', 'Hide') : t('详情', 'Details') }}</button>
        </div>
        <div class="jp-progress" :class="{ indet: percentOf(j) < 0 && j.state === 'running' }">
          <div class="jp-progress-bar" :style="percentOf(j) >= 0 ? { width: percentOf(j) + '%' } : {}"></div>
        </div>
        <div class="jp-meta muted">
          <span data-no-i18n>{{ progressText(j) }}</span>
          <span v-if="j.state === 'done' && resultSummary(j)" data-no-i18n> · {{ resultSummary(j) }}</span>
          <span v-if="j.operator" class="jp-op"> · {{ t('操作人', 'Operator') }} {{ j.operator }}</span>
        </div>
        <div v-if="j.state === 'done' && resultFile(j)" class="jp-result-files">
          <span class="mono jp-file">{{ resultFile(j) }}<template v-if="resultBytes(j)"> · {{ fmtSize(resultBytes(j)) }}</template></span>
          <button v-if="j.downloadable" class="btn ghost" :disabled="!!actionBusy[j.id + ':download']" @click="download(j)">{{ t('下载', 'Download') }}</button>
        </div>
        <div v-if="j.error" class="jp-error-text" data-no-i18n>{{ translateJobMessage(j.error) }}</div>
        <div v-if="isExpanded(j)" class="jp-detail">
          <div class="jp-detail-row"><span class="muted">{{ t('任务 ID', 'Job ID') }}</span><span class="mono">{{ j.id }}</span></div>
          <div class="jp-detail-row"><span class="muted">{{ t('文件', 'File') }}</span><span class="mono">{{ j.file_name || '—' }}<template v-if="j.file_size"> · {{ fmtSize(j.file_size) }}</template></span></div>
          <div class="jp-detail-row"><span class="muted">{{ t('时间', 'Time') }}</span><span class="mono">{{ t('开始', 'Started') }} {{ fmtTime(j.started_at_ms || j.created_at_ms) }} · {{ t('结束', 'End') }} {{ fmtTime(j.finished_at_ms) }}</span></div>
          <div v-if="errorList(j).length" class="jp-detail-errors">
            <div v-for="(line, idx) in errorList(j)" :key="idx" data-no-i18n>{{ line }}</div>
          </div>
          <pre v-if="Array.isArray(j.logs) && j.logs.length" class="jp-logs mono">{{ j.logs.join('\n') }}</pre>
          <pre v-if="j.result" class="jp-logs mono">{{ JSON.stringify(j.result, null, 2) }}</pre>
        </div>
      </div>
      <div v-if="canMore" class="jp-more">
        <button class="btn ghost" :disabled="loading" @click="loadMore">{{ t('加载更多', 'Load more') }} ({{ jobs.length }} / {{ total }})</button>
      </div>
    </div>
  </div>
  <Teleport to="body">
    <div v-if="del.open" class="modal-backdrop" id="jpDeleteModal" style="z-index:280" @click.self="closeDelete">
      <div class="modal" style="width:480px" role="dialog" aria-modal="true">
        <div class="modal-h">
          <span class="cf-ico danger"><svg class="ic"><use href="#i-tr"/></svg></span>
          <span>{{ t('删除任务记录', 'Delete job record') }}</span>
          <span class="spacer"></span>
          <button class="icon-btn" :title="t('关闭', 'Close')" :disabled="del.busy" @click="closeDelete">
            <svg class="ic"><use href="#i-x"/></svg>
          </button>
        </div>
        <div class="modal-b" style="gap:10px">
          <div>
            {{ t('确认删除该任务记录？', 'Delete this job record?') }}
            <b class="mono jp-del-name">{{ (del.job && (del.job.file_name || del.job.connection || del.job.id)) || '' }}</b>
          </div>
          <div v-if="del.job && hasResultFile(del.job)" class="muted jp-del-file" style="font-size:12px">
            <span class="mono">{{ resultFile(del.job) || del.job.file_name || del.job.id }}</span>
          </div>
          <div class="muted" style="font-size:12px;line-height:1.6">
            {{ del.job && del.job.kind === 'export'
              ? t('导出结果文件会一并删除；上传的源文件或服务器备份文件不会随任务删除，请在「已上传文件」或「最近备份」中单独删除。',
                  'The exported result file will also be deleted; uploaded source files and server backups are not removed with the job — delete them separately under Uploaded files or Recent backups.')
              : t('仅删除任务记录，不会删除服务器上的文件。', 'Only the job record is removed; files on the server are kept.') }}
          </div>
          <div v-if="del.error" id="jpDelMsg" class="jp-error">{{ del.error }}</div>
        </div>
        <div class="modal-f">
          <span class="spacer"></span>
          <button class="btn ghost" id="jpDelCancel" :disabled="del.busy" @click="closeDelete">{{ t('取消', 'Cancel') }}</button>
          <button class="btn run" id="jpDelGo" :disabled="del.busy" @click="confirmDelete">
            <svg class="ic"><use href="#i-tr"/></svg>{{ del.busy ? t('删除中…', 'Deleting…') : t('确认删除', 'Confirm delete') }}
          </button>
        </div>
      </div>
    </div>
  </Teleport>
</template>

<style scoped>
.jp-head {
  gap: 6px;
  flex-wrap: wrap;
  height: auto;
  min-height: 46px;
  padding-top: 8px;
  padding-bottom: 8px;
}
.jp-title { font-weight: 600; }
.jp-filter { height: 28px; width: auto; min-width: 96px; font-size: 12px; }
.jp-conn { width: 130px; }
.jp-body { max-height: 520px; overflow: auto; }
.jp-job {
  border-top: 1px solid var(--border);
  padding: 10px 0;
}
.jp-job:first-child { border-top: none; }
.jp-job.active { background: color-mix(in srgb, var(--accent) 4%, transparent); }
.jp-job-head {
  display: flex;
  align-items: center;
  gap: 8px;
  flex-wrap: wrap;
}
.jp-file { font-size: 11px; word-break: break-all; }
.jp-time { font-size: 11px; }
.jp-progress {
  height: 8px;
  background: var(--border);
  border-radius: 999px;
  overflow: hidden;
  margin-top: 6px;
  position: relative;
}
.jp-progress-bar {
  height: 100%;
  background: var(--accent);
  border-radius: 999px;
  transition: width .25s ease;
}
.jp-progress.indet .jp-progress-bar {
  position: absolute;
  width: 35%;
  animation: jpIndet 1.2s linear infinite;
}
@keyframes jpIndet {
  0% { left: -35%; }
  100% { left: 100%; }
}
.jp-meta {
  font-size: 12px;
  margin-top: 4px;
  word-break: break-word;
  line-height: 1.5;
}
.jp-op { font-size: 11px; }
.jp-result-files {
  display: flex;
  gap: 8px;
  flex-wrap: wrap;
  align-items: center;
  margin-top: 6px;
}
.jp-error { color: var(--danger); font-size: 12px; }
.jp-error-text { color: var(--danger); font-size: 11.5px; margin-top: 4px; word-break: break-word; }
.jp-detail {
  margin-top: 8px;
  padding: 8px 10px;
  border: 1px solid var(--border-soft);
  border-radius: var(--r-md);
  background: var(--muted-2);
  font-size: 12px;
  line-height: 1.55;
}
.jp-detail-row { display: flex; gap: 8px; flex-wrap: wrap; }
.jp-detail-row .muted { min-width: 60px; }
.jp-detail-errors { color: var(--danger); margin-top: 6px; word-break: break-word; }
.jp-logs {
  margin: 8px 0 0;
  padding: 8px 9px;
  background: var(--bg);
  border-radius: var(--r-sm);
  max-height: 220px;
  overflow: auto;
  white-space: pre-wrap;
  word-break: break-word;
  font-size: 11.5px;
}
.jp-more { text-align: center; padding-top: 8px; }
.jp-del-btn .ic { width: 13px; height: 13px; margin-right: 3px; }
.jp-del-name { word-break: break-all; }
@media (max-width: 720px) {
  .jp-conn { width: 110px; }
}
</style>
