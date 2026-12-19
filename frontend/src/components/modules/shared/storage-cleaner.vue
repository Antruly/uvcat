<script setup>
import { ref, reactive, computed, onMounted, onBeforeUnmount, watch } from 'vue'
import { api, enc, fmtSize } from '../../../api'
import { t } from '../../../i18n'
import { toast } from '../../../store'
import { can, why } from '../../../perm'

const CATS = [
  { key: 'backup', zh: '备份', en: 'Backup', color: '#ffb86b' },
  { key: 'upload', zh: '上传', en: 'Upload', color: '#6ee7a8' },
  { key: 'export', zh: '导出', en: 'Export', color: '#c18bff' },
  { key: 'job', zh: '任务', en: 'Jobs', color: '#7dd3fc' },
  { key: 'log', zh: '日志', en: 'Logs', color: '#ffd166' },
  { key: 'cache', zh: '缓存', en: 'Cache', color: '#ff7b8a' },
  { key: 'data', zh: '数据', en: 'Data', color: '#94a3b8' }
]

const canManage = computed(() => can('system.storage'))
const denyTitle = computed(() => (canManage.value ? '' : why('system.storage')))

const loading = ref(false)
const refreshing = ref(false)
const loadErr = ref('')
const summary = ref(null)
const files = ref([])
const total = ref(0)
const totalFiles = ref(0)
const totalBytes = ref(0)
const filteredBytes = ref(0)
const truncated = ref(false)
const page = ref(0)
const pageSize = ref(50)
const resultInfo = ref(null)

const filters = reactive({
  q: '',
  category: '',
  sort: 'path',
  older: '',
  minSize: '',
  maxSize: ''
})
const selected = reactive({ map: {} })
const cleanupDays = ref(30)

const modal = reactive({
  open: false,
  kind: '',
  busy: false,
  loadingPreview: false,
  title: '',
  warning: '',
  payload: null,
  preview: null,
  error: ''
})

let debounceTimer = null
let loadSeq = 0
let alive = true

function catLabel(key) {
  const c = CATS.find(x => x.key === key)
  return c ? t(c.zh, c.en) : key
}
function catColor(key) {
  const c = CATS.find(x => x.key === key)
  return c ? c.color : '#94a3b8'
}
function catStats(key) {
  const c = summary.value && summary.value.categories && summary.value.categories[key]
  return { files: Number((c && c.files) || 0), bytes: Number((c && c.bytes) || 0) }
}
function fmtTime(sec) {
  if (!sec) return '—'
  const d = new Date(Number(sec) * 1000)
  if (isNaN(d.getTime())) return '—'
  const p2 = n => (n < 10 ? '0' : '') + n
  return d.getFullYear() + '-' + p2(d.getMonth() + 1) + '-' + p2(d.getDate()) + ' ' +
    p2(d.getHours()) + ':' + p2(d.getMinutes()) + ':' + p2(d.getSeconds())
}
function diskPct() {
  const s = summary.value
  if (!s) return 0
  const totalB = Number(s.disk_total || 0)
  const usedB = Number(s.disk_used || 0)
  if (totalB <= 0) return 0
  return Math.max(0, Math.min(100, Math.round((usedB / totalB) * 100)))
}

const totalPages = computed(() => Math.max(1, Math.ceil(Number(total.value || 0) / pageSize.value)))
const pageStart = computed(() => (total.value ? page.value * pageSize.value + 1 : 0))
const pageEnd = computed(() => Math.min(Number(total.value || 0), (page.value + 1) * pageSize.value))

const selectablePage = computed(() => files.value.filter(f => !f.locked))
const allPageSelected = computed(() =>
  selectablePage.value.length > 0 && selectablePage.value.every(f => !!selected.map[f.path]))
const selectedPaths = computed(() => Object.keys(selected.map))
const selectedCount = computed(() => selectedPaths.value.length)
const selectedBytes = computed(() => selectedPaths.value.reduce((sum, p) => sum + Number(selected.map[p] || 0), 0))

function clearSelection() {
  Object.keys(selected.map).forEach(k => { delete selected.map[k] })
}
function toggleRow(row) {
  if (!row || row.locked || modal.busy) return
  if (selected.map[row.path]) delete selected.map[row.path]
  else selected.map[row.path] = Number(row.size || 0)
}
function selectPage() {
  if (allPageSelected.value) {
    selectablePage.value.forEach(f => { delete selected.map[f.path] })
    return
  }
  selectablePage.value.forEach(f => { selected.map[f.path] = Number(f.size || 0) })
}
function invertPage() {
  selectablePage.value.forEach(f => {
    if (selected.map[f.path]) delete selected.map[f.path]
    else selected.map[f.path] = Number(f.size || 0)
  })
}

async function loadSummary() {
  try {
    const j = await api('/api/storage/summary')
    if (!alive) return
    if (j && j.ok === true) {
      summary.value = j
    } else if (j && j.error) {
      loadErr.value = String(j.error)
    }
  } catch (e) {
    if (alive && e && e.message) loadErr.value = e.message
  }
}

async function loadFiles() {
  const seq = ++loadSeq
  loading.value = true
  loadErr.value = ''
  try {
    const p = {
      sort: filters.sort,
      limit: pageSize.value,
      offset: page.value * pageSize.value
    }
    if (filters.q) p.q = filters.q
    if (filters.category) p.category = filters.category
    if (filters.older !== '' && filters.older !== null) p.older_than_days = filters.older
    if (filters.minSize !== '') p.min_size = filters.minSize
    if (filters.maxSize !== '') p.max_size = filters.maxSize
    const j = await api('/api/storage/files?' + enc(p))
    if (!alive || seq !== loadSeq) return
    if (!j || j.ok !== true) {
      loadErr.value = (j && j.error) || t('读取文件列表失败', 'Failed to load file list')
      files.value = []
      total.value = 0
      return
    }
    files.value = Array.isArray(j.files) ? j.files : []
    total.value = Number(j.total || 0)
    totalFiles.value = Number(j.total_files || 0)
    totalBytes.value = Number(j.total_bytes || 0)
    filteredBytes.value = Number(j.filtered_bytes || 0)
    truncated.value = !!j.truncated
    if (summary.value && Array.isArray(j.errors) && j.errors.length) {
      // keep summary authoritative; errors shown via summary too
    }
    if (page.value > 0 && files.value.length === 0 && total.value > 0) {
      page.value = Math.max(0, totalPages.value - 1)
      loadFiles()
    }
  } catch (e) {
    if (alive && seq === loadSeq) {
      loadErr.value = (e && e.message) || t('读取文件列表失败', 'Failed to load file list')
    }
  } finally {
    if (alive && seq === loadSeq) loading.value = false
  }
}

async function refreshAll() {
  if (refreshing.value) return
  refreshing.value = true
  try {
    await Promise.all([loadSummary(), loadFiles()])
  } finally {
    refreshing.value = false
  }
}

function debounceReload(delay) {
  if (debounceTimer) clearTimeout(debounceTimer)
  debounceTimer = setTimeout(() => {
    debounceTimer = null
    if (alive) loadFiles()
  }, delay === undefined ? 220 : delay)
}

watch(
  () => [filters.q, filters.category, filters.sort, filters.older, filters.minSize, filters.maxSize],
  () => {
    if (!alive || !canManage.value) return
    page.value = 0
    debounceReload()
  }
)

function setCategory(key) {
  filters.category = filters.category === key ? '' : key
}
function goPage(delta) {
  const np = Math.max(0, Math.min(totalPages.value - 1, page.value + delta))
  if (np === page.value) return
  page.value = np
  loadFiles()
}

function resultErrorText(res) {
  if (!res) return t('删除失败', 'Delete failed')
  if (res.error) return String(res.error)
  if (Array.isArray(res.failed) && res.failed.length) {
    return String(res.failed[0].error || res.failed[0].code || 'failed')
  }
  return t('删除失败', 'Delete failed')
}

function openDeleteModal(paths) {
  if (!paths || !paths.length || modal.busy) return
  modal.open = true
  modal.kind = 'delete'
  modal.title = paths.length === 1
    ? t('确认删除所选文件？', 'Delete selected file?')
    : t('确认删除所选文件？', 'Delete selected files?')
  modal.warning = t('不可恢复警告：文件删除后无法恢复！', 'Irreversible warning: deleted files cannot be recovered!')
  modal.payload = { paths: paths.slice() }
  modal.preview = null
  modal.error = ''
  modal.loadingPreview = true
  modal.busy = false
  api('/api/storage/delete', { method: 'POST', body: { paths: paths.slice(), dry_run: true } })
    .then(res => {
      if (!alive) return
      if (res && res.dry_run) modal.preview = res
      else modal.error = resultErrorText(res)
    })
    .catch(e => { if (alive) modal.error = (e && e.message) || t('操作失败', 'Operation failed') })
    .finally(() => { if (alive) modal.loadingPreview = false })
}

function openCleanupModal(payload, title) {
  if (!payload || modal.busy) return
  modal.open = true
  modal.kind = 'cleanup'
  modal.title = title
  modal.warning = t('不可恢复警告：文件删除后无法恢复！', 'Irreversible warning: deleted files cannot be recovered!')
  modal.payload = Object.assign({}, payload)
  modal.preview = null
  modal.error = ''
  modal.loadingPreview = true
  modal.busy = false
  api('/api/storage/cleanup', { method: 'POST', body: Object.assign({}, payload, { dry_run: true }) })
    .then(res => {
      if (!alive) return
      if (res && res.dry_run) modal.preview = res
      else modal.error = resultErrorText(res)
    })
    .catch(e => { if (alive) modal.error = (e && e.message) || t('操作失败', 'Operation failed') })
    .finally(() => { if (alive) modal.loadingPreview = false })
}

function closeModal() {
  if (modal.busy) return
  modal.open = false
  modal.payload = null
  modal.preview = null
  modal.error = ''
}

async function confirmModal() {
  if (modal.busy || modal.loadingPreview || !modal.payload) return
  if (modal.kind === 'delete') {
    const paths = Array.isArray(modal.payload.paths) ? modal.payload.paths : []
    if (!paths.length) return
    modal.busy = true
    try {
      const res = await api('/api/storage/delete', {
        method: 'POST',
        body: { paths: paths.slice(), dry_run: false }
      })
      handleDeleteResult(res, true)
      modal.open = false
    } catch (e) {
      modal.error = (e && e.message) || t('操作失败', 'Operation failed')
      toast(modal.error, 'i-x')
    } finally {
      modal.busy = false
    }
  } else if (modal.kind === 'cleanup') {
    modal.busy = true
    try {
      const res = await api('/api/storage/cleanup', {
        method: 'POST',
        body: Object.assign({}, modal.payload, { dry_run: false })
      })
      handleDeleteResult(res, false)
      modal.open = false
    } catch (e) {
      modal.error = (e && e.message) || t('操作失败', 'Operation failed')
      toast(modal.error, 'i-x')
    } finally {
      modal.busy = false
    }
  }
}

async function handleDeleteResult(res, fromDelete) {
  resultInfo.value = res || null
  const deleted = res && Array.isArray(res.deleted) ? res.deleted : []
  const failed = res && Array.isArray(res.failed) ? res.failed : []
  deleted.forEach(d => { if (d && d.path) delete selected.map[d.path] })
  if (res && res.ok) {
    const msg = t('已删除', 'Deleted') + ' ' + deleted.length + ' · ' +
      t('释放', 'Freed') + ' ' + fmtSize(res.freed_bytes || 0)
    toast(msg, 'i-check')
  } else if (deleted.length > 0) {
    const f0 = failed[0]
    toast(
      t('已删除', 'Deleted') + ' ' + deleted.length + ' · ' +
      t('失败', 'Failed') + ' ' + failed.length +
      (f0 ? ' · ' + (f0.error || f0.code || '') : ''),
      'i-x'
    )
  } else {
    const msg = resultErrorText(res)
    toast(t('删除失败', 'Delete failed') + ' · ' + msg, 'i-x')
    if (!fromDelete) actionErrorToast(msg)
  }
  await refreshAll()
}

function actionErrorToast(msg) {
  if (msg) toast(msg, 'i-x')
}

function onRowDelete(row) {
  if (!row || row.locked) return
  openDeleteModal([row.path])
}
function onBatchDelete() {
  if (!selectedPaths.value.length) {
    toast(t('请先勾选要删除的文件', 'Select files to delete first'), 'i-x')
    return
  }
  openDeleteModal(selectedPaths.value)
}
function onCleanupCategory() {
  if (!filters.category) {
    toast(t('请先选择类别', 'Select a category first'), 'i-x')
    return
  }
  openCleanupModal(
    { category: filters.category },
    t('确认清理当前类别？', 'Clean up the selected category?') + ' · ' + catLabel(filters.category)
  )
}
function onCleanupDays() {
  const raw = String(cleanupDays.value === '' || cleanupDays.value === null ? '' : cleanupDays.value).trim()
  if (!/^\d+$/.test(raw)) {
    toast(t('天前文件数量必须是非负整数', 'Days must be a non-negative integer'), 'i-x')
    return
  }
  const payload = { older_than_days: Number(raw) }
  if (filters.category) payload.category = filters.category
  openCleanupModal(
    payload,
    t('确认清理过期文件？', 'Clean up old files?') + ' · ' + t('保留天数', 'Age filter') + ': ' + raw
  )
}

function onKeydown(e) {
  if (e && e.key === 'Escape' && modal.open && !modal.busy) closeModal()
}
onMounted(() => {
  window.addEventListener('keydown', onKeydown)
  if (canManage.value) refreshAll()
})
onBeforeUnmount(() => {
  alive = false
  if (debounceTimer) clearTimeout(debounceTimer)
  window.removeEventListener('keydown', onKeydown)
})

const olderOptions = computed(() => [
  { value: '', label: t('全部时间', 'Any time') },
  { value: '7', label: '≥ 7 ' + t('天', 'days') },
  { value: '30', label: '≥ 30 ' + t('天', 'days') },
  { value: '90', label: '≥ 90 ' + t('天', 'days') }
])
</script>

<template>
  <div class="sc-pane" id="storageCleaner" :data-perm-ok="canManage ? '1' : '0'">
    <div class="sc-wrap">
      <div class="sc-head">
        <div class="sc-head-ic"><svg class="ic"><use href="#i-storage"/></svg></div>
        <div class="sc-head-txt">
          <h2>{{ t('资源清理', 'Storage cleaner') }}</h2>
          <p>{{ t('数据目录全部文件（备份 / 上传 / 导出 / 任务记录 / 日志 / 缓存 / 配置数据），支持查询、筛选、删除与按类别或保留天数清理。', 'Browse, filter, delete and clean up all files in the data directory (backups, uploads, exports, job records, logs, cache and config data).') }}</p>
        </div>
        <span class="sc-api">/api/storage/files · /api/storage/delete · /api/storage/cleanup</span>
      </div>

      <div v-if="!canManage" class="sc-card sc-denied" id="scDenied">
        <div class="sc-card-h">
          <svg class="ic"><use href="#i-key"/></svg>
          <span class="sc-card-title">{{ t('无权限访问资源清理', 'No permission to access Storage cleaner') }}</span>
        </div>
        <div class="sc-denied-body">
          <p>{{ t('当前身份缺少 资源清理（system.storage）权限，请在「用户角色」中为角色或用户授予该权限。', 'This identity lacks the Storage cleaner (system.storage) permission. Grant it to the role or user in User Roles.') }}</p>
          <p class="muted mono">{{ denyTitle }}</p>
        </div>
      </div>

      <template v-else>
        <div v-if="summary" class="sc-summary" id="scSummary">
          <div class="sc-card sc-info">
            <div class="sc-info-row">
              <span class="sc-k">{{ t('数据目录', 'Data directory') }}</span>
              <span class="sc-v mono sc-break" id="scDataDir">{{ summary.data_dir || '—' }}</span>
            </div>
            <div class="sc-info-row">
              <span class="sc-k">{{ t('磁盘容量', 'Disk capacity') }}</span>
              <span class="sc-v">
                {{ fmtSize(summary.disk_total || 0) }} ·
                {{ t('已用', 'Used') }} {{ fmtSize(summary.disk_used || 0) }} ·
                {{ t('可用', 'Free') }} {{ fmtSize(summary.disk_free || 0) }}
                <span class="sc-diskbar" :title="diskPct() + '%'"><i :style="{ width: diskPct() + '%' }"></i></span>
              </span>
            </div>
            <div class="sc-info-row">
              <span class="sc-k">{{ t('文件总数', 'Total files') }}</span>
              <span class="sc-v">
                <strong id="scTotalFiles">{{ summary.total_files || 0 }}</strong> ·
                {{ t('总占用', 'Total size') }} <strong id="scTotalBytes">{{ fmtSize(summary.total_bytes || 0) }}</strong>
                <span v-if="summary.truncated" class="sc-chip warn">{{ t('扫描已截断', 'Scan truncated') }}</span>
                <span v-if="summary.locked_files" class="sc-chip">{{ t('占用中', 'In use') }} {{ summary.locked_files }}</span>
              </span>
            </div>
          </div>

          <div class="sc-cats" id="scCategories">
            <button class="sc-cat-chip" :class="{ on: !filters.category }" data-cat="" type="button" @click="setCategory('')">
              <span class="sc-cat-name">{{ t('全部类别', 'All categories') }}</span>
              <span class="sc-cat-meta">{{ summary.total_files || 0 }} · {{ fmtSize(summary.total_bytes || 0) }}</span>
            </button>
            <button v-for="c in CATS" :key="c.key" class="sc-cat-chip" :class="{ on: filters.category === c.key }"
                    :data-cat="c.key" type="button" :style="{ '--cc': c.color }" @click="setCategory(c.key)">
              <span class="sc-cat-name">{{ t(c.zh, c.en) }}</span>
              <span class="sc-cat-meta">{{ catStats(c.key).files }} · {{ fmtSize(catStats(c.key).bytes) }}</span>
            </button>
          </div>
        </div>

        <div class="sc-card sc-toolbar-card">
          <div class="sc-toolbar">
            <input id="scSearch" v-model="filters.q" class="sc-inp sc-search" type="search" spellcheck="false"
                   :placeholder="t('搜索文件名 / 相对路径', 'Search file name / relative path')">
            <select id="scCategory" v-model="filters.category" class="sc-inp sc-sel">
              <option value="">{{ t('全部类别', 'All categories') }}</option>
              <option v-for="c in CATS" :key="c.key" :value="c.key">{{ t(c.zh, c.en) }}</option>
            </select>
            <select id="scSort" v-model="filters.sort" class="sc-inp sc-sel">
              <option value="path">{{ t('按路径', 'By path') }}</option>
              <option value="size_desc">{{ t('按大小（大→小）', 'By size (largest first)') }}</option>
              <option value="size_asc">{{ t('按大小（小→大）', 'By size (smallest first)') }}</option>
              <option value="mtime_desc">{{ t('按时间（新→旧）', 'By modified time (newest first)') }}</option>
              <option value="mtime_asc">{{ t('按时间（旧→新）', 'By modified time (oldest first)') }}</option>
            </select>
            <select id="scAge" v-model="filters.older" class="sc-inp sc-sel">
              <option v-for="o in olderOptions" :key="o.value" :value="o.value">{{ o.label }}</option>
            </select>
            <input id="scMinSize" v-model="filters.minSize" class="sc-inp sc-num" type="number" min="0" :placeholder="t('最小大小 (B)', 'Min size (B)')">
            <input id="scMaxSize" v-model="filters.maxSize" class="sc-inp sc-num" type="number" min="0" :placeholder="t('最大大小 (B)', 'Max size (B)')">
            <button id="scRefresh" class="btn" type="button" :disabled="refreshing || loading" @click="refreshAll">
              <span v-if="refreshing" class="sc-spin"></span>{{ refreshing ? t('刷新中…', 'Refreshing…') : t('刷新列表', 'Refresh') }}
            </button>
          </div>
          <div class="sc-actions">
            <button id="scSelectAll" class="btn ghost" type="button" :disabled="!selectablePage.length || modal.busy" @click="selectPage">
              {{ allPageSelected ? t('取消全选', 'Unselect page') : t('全选当前页', 'Select page') }}
            </button>
            <button id="scInvert" class="btn ghost" type="button" :disabled="!selectablePage.length || modal.busy" @click="invertPage">
              {{ t('反选当前页', 'Invert page') }}
            </button>
            <button id="scClearSel" class="btn ghost" type="button" :disabled="!selectedCount || modal.busy" @click="clearSelection">
              {{ t('清空选择', 'Clear selection') }}
            </button>
            <span class="sc-selstat" id="scSelectedStat">
              {{ t('已选', 'Selected') }} <strong>{{ selectedCount }}</strong> · {{ fmtSize(selectedBytes) }}
            </span>
            <span class="sc-spacer"></span>
            <button id="scDeleteSelected" class="btn danger" type="button" :disabled="!selectedCount || modal.busy" @click="onBatchDelete">
              <svg class="ic"><use href="#i-x"/></svg>{{ t('删除所选', 'Delete selected') }}
            </button>
            <span class="sc-vsep"></span>
            <button id="scCleanupCategory" class="btn ghost" type="button" :disabled="!filters.category || modal.busy" @click="onCleanupCategory">
              {{ t('清理当前类别', 'Clean up category') }}{{ filters.category ? ' · ' + catLabel(filters.category) : '' }}
            </button>
            <input id="scCleanupDays" v-model="cleanupDays" class="sc-inp sc-days" type="number" min="0" :title="t('保留天数', 'Age filter')">
            <button id="scCleanupDaysBtn" class="btn ghost" type="button" :disabled="modal.busy" @click="onCleanupDays">
              {{ t('清理', 'Clean up') }} {{ cleanupDays }} {{ t('天前文件', 'days-old files') }}
            </button>
          </div>
        </div>

        <div v-if="loadErr" class="sc-alert danger" role="alert">
          <svg class="ic"><use href="#i-x"/></svg><span>{{ loadErr }}</span>
        </div>

        <div v-if="resultInfo" class="sc-card sc-result" id="scResult" role="status">
          <div class="sc-result-h">
            <span class="sc-card-title">{{ t('删除结果', 'Deletion result') }}</span>
            <span class="sc-chip" :class="resultInfo.ok ? 'ok' : 'warn'">
              {{ t('已删除', 'Deleted') }} {{ resultInfo.count || 0 }} ·
              {{ t('释放', 'Freed') }} {{ fmtSize(resultInfo.freed_bytes || 0) }}
            </span>
            <span v-if="resultInfo.failed && resultInfo.failed.length" class="sc-chip warn">
              {{ t('失败', 'Failed') }} {{ resultInfo.failed.length }}
            </span>
            <span class="sc-spacer"></span>
            <button class="btn ghost sc-mini" type="button" @click="resultInfo = null">
              <svg class="ic"><use href="#i-x"/></svg>
            </button>
          </div>
          <ul v-if="resultInfo.failed && resultInfo.failed.length" class="sc-failed-list">
            <li v-for="(f, i) in resultInfo.failed.slice(0, 20)" :key="i">
              <code>{{ f.path }}</code> — <span>{{ f.error || f.code }}</span>
              <span v-if="f.code" class="sc-chip warn">{{ f.code }}</span>
            </li>
          </ul>
        </div>

        <div class="sc-card sc-table-card">
          <div class="sc-table-head">
            <span class="sc-card-title">{{ t('文件列表', 'Files') }}</span>
            <span class="sc-muted" id="scFileCount">
              {{ loading ? t('正在加载…', 'Loading…') : (pageStart + '–' + pageEnd + ' / ' + total) }}
              <template v-if="filteredBytes"> · {{ fmtSize(filteredBytes) }}</template>
            </span>
            <span v-if="truncated" class="sc-chip warn">{{ t('扫描已截断', 'Scan truncated') }}</span>
            <span class="sc-spacer"></span>
            <span class="sc-muted">{{ t('刷新页面后数据来自服务端真实文件', 'Data comes from real server-side files after reload') }}</span>
          </div>
          <div class="sc-table-wrap">
            <table class="sc-table" id="scFiles">
              <thead>
                <tr>
                  <th class="sc-col-chk"></th>
                  <th>{{ t('相对路径', 'Relative path') }}</th>
                  <th>{{ t('类别', 'Category') }}</th>
                  <th class="sc-col-size">{{ t('大小', 'Size') }}</th>
                  <th class="sc-col-time">{{ t('修改时间', 'Modified') }}</th>
                  <th class="sc-col-status">{{ t('状态', 'Status') }}</th>
                  <th class="sc-col-act">{{ t('操作', 'Actions') }}</th>
                </tr>
              </thead>
              <tbody>
                <tr v-for="row in files" :key="row.path" class="sc-row" :class="{ locked: row.locked }" :data-path="row.path">
                  <td class="sc-col-chk">
                    <input class="sc-check" type="checkbox" :checked="!!selected.map[row.path]"
                           :disabled="row.locked || modal.busy" :title="row.locked ? row.lock_reason : ''"
                           :aria-label="row.path" @change="toggleRow(row)">
                  </td>
                  <td class="sc-path-cell">
                    <div class="sc-fname" :title="row.path">
                      <svg v-if="row.is_symlink" class="ic sc-sym"><use href="#i-copy"/></svg>{{ row.name }}
                    </div>
                    <div class="sc-fpath mono" :title="row.path">{{ row.path }}</div>
                  </td>
                  <td><span class="sc-cat-badge" :style="{ '--cc': catColor(row.category) }">{{ catLabel(row.category) }}</span></td>
                  <td class="sc-col-size mono">{{ fmtSize(row.size) }}</td>
                  <td class="sc-col-time mono">{{ fmtTime(row.mtime) }}</td>
                  <td class="sc-col-status">
                    <span v-if="row.locked" class="sc-lock" :title="row.lock_reason">
                      <svg class="ic"><use href="#i-key"/></svg>{{ t('占用中', 'In use') }}
                      <span class="sc-lock-reason">{{ row.lock_reason }}</span>
                    </span>
                    <span v-else class="sc-free">{{ row.is_symlink ? t('符号链接', 'Symlink') : t('可删除', 'Removable') }}</span>
                  </td>
                  <td class="sc-col-act">
                    <button class="btn ghost danger sc-row-del" type="button"
                            :data-path="row.path" :disabled="row.locked || modal.busy"
                            :title="row.locked ? row.lock_reason : t('删除', 'Delete')"
                            @click="onRowDelete(row)">
                      <svg class="ic"><use href="#i-x"/></svg>{{ t('删除', 'Delete') }}
                    </button>
                  </td>
                </tr>
              </tbody>
            </table>
            <div v-if="!loading && !files.length" class="sc-empty">
              <svg class="ic"><use href="#i-storage"/></svg>
              <div class="sc-empty-title">{{ t('没有匹配的文件', 'No matching files') }}</div>
              <div class="sc-muted">{{ t('调整搜索关键词、类别或保留天数后重试。', 'Try changing the search keyword, category or age filter.') }}</div>
            </div>
            <div v-if="loading && !files.length" class="sc-empty">{{ t('正在加载…', 'Loading…') }}</div>
          </div>
          <div class="sc-pager">
            <button class="btn ghost" type="button" :disabled="page <= 0 || loading" @click="goPage(-1)">{{ t('上一页', 'Previous') }}</button>
            <span class="sc-muted">{{ page + 1 }} / {{ totalPages }}</span>
            <button class="btn ghost" type="button" :disabled="page >= totalPages - 1 || loading" @click="goPage(1)">{{ t('下一页', 'Next') }}</button>
          </div>
        </div>
      </template>
    </div>

    <div v-if="modal.open" class="sc-modal-mask" id="scModal" role="dialog" aria-modal="true">
      <div class="sc-modal">
        <div class="sc-modal-h">
          <svg class="ic"><use href="#i-x"/></svg>
          <span>{{ modal.title }}</span>
        </div>
        <div class="sc-modal-body">
          <div class="sc-warn-box">{{ modal.warning }}</div>
          <div v-if="modal.loadingPreview" class="sc-modal-loading">
            <span class="sc-spin"></span>{{ t('正在计算将删除的文件…', 'Calculating files to delete…') }}
          </div>
          <template v-else-if="modal.preview">
            <div class="sc-modal-stats">
              <div>
                <span class="sc-k">{{ t('将删除', 'Will delete') }}</span>
                <strong id="scModalCount">{{ modal.preview.count || 0 }}</strong>
              </div>
              <div>
                <span class="sc-k">{{ t('释放空间', 'Space to free') }}</span>
                <strong id="scModalBytes">{{ fmtSize(modal.preview.freed_bytes || 0) }}</strong>
              </div>
              <div v-if="modal.preview.failed && modal.preview.failed.length">
                <span class="sc-k">{{ t('失败', 'Failed') }}</span>
                <strong class="sc-danger">{{ modal.preview.failed.length }}</strong>
              </div>
            </div>
            <div v-if="modal.preview.failed && modal.preview.failed.length" class="sc-modal-failed">
              <div class="sc-k">{{ t('以下文件/条目无法删除', 'The following entries cannot be deleted') }}</div>
              <ul>
                <li v-for="(f, i) in modal.preview.failed.slice(0, 10)" :key="i">
                  <code>{{ f.path }}</code> — <span>{{ f.error || f.code }}</span>
                </li>
              </ul>
            </div>
            <div v-if="modal.preview.deleted && modal.preview.deleted.length" class="sc-modal-list">
              <ul>
                <li v-for="(d, i) in modal.preview.deleted.slice(0, 10)" :key="i">
                  <code>{{ d.path }}</code> <span class="sc-muted">{{ fmtSize(d.size) }}</span>
                </li>
              </ul>
              <div v-if="modal.preview.deleted.length > 10" class="sc-muted">
                … +{{ modal.preview.deleted.length - 10 }}
              </div>
            </div>
          </template>
          <div v-if="modal.error" class="sc-alert danger" role="alert">
            <svg class="ic"><use href="#i-x"/></svg><span>{{ modal.error }}</span>
          </div>
        </div>
        <div class="sc-modal-foot">
          <button id="scCancel" class="btn" type="button" :disabled="modal.busy" @click="closeModal">{{ t('取消', 'Cancel') }}</button>
          <button id="scConfirm" class="btn danger" type="button"
                  :disabled="modal.busy || modal.loadingPreview || !modal.preview || (modal.preview.count === 0 && !(modal.preview.failed && modal.preview.failed.length))"
                  @click="confirmModal">
            <span v-if="modal.busy" class="sc-spin"></span>{{ modal.busy ? t('正在删除…', 'Deleting…') : t('确认删除', 'Confirm delete') }}
          </button>
        </div>
      </div>
    </div>
  </div>
</template>

<style scoped>
.sc-pane { height: 100%; overflow: auto; background: var(--bg); color: var(--fg); font-family: var(--font-sans); }
.sc-wrap { max-width: 1180px; margin: 0 auto; padding: 18px 18px 28px; display: flex; flex-direction: column; gap: 14px; }
.sc-head { display: flex; align-items: center; gap: 12px; padding: 2px 2px 4px; }
.sc-head-ic { width: 38px; height: 38px; border-radius: 11px; flex: none; display: inline-flex; align-items: center; justify-content: center; background: var(--accent-soft); color: var(--accent); border: 1px solid var(--border-soft); }
.sc-head-txt { min-width: 0; }
.sc-head-txt h2 { margin: 0 0 3px; font-size: 17px; font-weight: 700; color: var(--fg); letter-spacing: -.01em; }
.sc-head-txt p { margin: 0; font-size: 12px; color: var(--fg-muted); line-height: 1.5; }
.sc-api { margin-left: auto; flex: none; font: 500 10px var(--font-mono); color: var(--fg-dim); white-space: nowrap; }
.sc-card { background: var(--card); border: 1px solid var(--border); border-radius: var(--r-lg, 8px); box-shadow: 0 1px 0 rgba(255,255,255,.03) inset; overflow: hidden; }
.sc-card-h { display: flex; align-items: center; gap: 10px; padding: 11px 14px; border-bottom: 1px solid var(--border-soft); background: color-mix(in srgb, var(--muted) 55%, transparent); }
.sc-card-title { font-size: 13px; font-weight: 650; color: var(--fg); }
.sc-summary { display: flex; flex-direction: column; gap: 12px; }
.sc-info { padding: 12px 14px; display: flex; flex-direction: column; gap: 8px; }
.sc-info-row { display: grid; grid-template-columns: 96px minmax(0, 1fr); gap: 12px; align-items: baseline; font-size: 12.5px; }
.sc-k { color: var(--fg-muted); font-size: 11.5px; }
.sc-v { min-width: 0; }
.sc-break { word-break: break-all; }
.sc-diskbar { display: inline-block; width: 110px; height: 6px; margin-left: 8px; vertical-align: middle; background: var(--bg-soft); border: 1px solid var(--border-soft); border-radius: 99px; overflow: hidden; }
.sc-diskbar i { display: block; height: 100%; background: var(--accent); }
.sc-cats { display: flex; flex-wrap: wrap; gap: 8px; }
.sc-cat-chip { display: inline-flex; flex-direction: column; align-items: flex-start; gap: 2px; padding: 7px 11px; border-radius: var(--r-md, 6px); border: 1px solid var(--border); background: var(--card); color: var(--fg); cursor: pointer; min-width: 108px; transition: border-color .15s, background .15s; }
.sc-cat-chip:hover { border-color: var(--accent); }
.sc-cat-chip.on { border-color: var(--accent); background: var(--accent-soft); }
.sc-cat-name { font-size: 12px; font-weight: 650; }
.sc-cat-chip[data-cat]:not([data-cat=""]) .sc-cat-name::before { content: ''; display: inline-block; width: 7px; height: 7px; border-radius: 50%; margin-right: 5px; background: var(--cc); vertical-align: 1px; }
.sc-cat-meta { font-size: 10.5px; color: var(--fg-muted); font-family: var(--font-mono); }
.sc-toolbar-card { padding: 10px 12px; display: flex; flex-direction: column; gap: 9px; }
.sc-toolbar { display: flex; flex-wrap: wrap; gap: 8px; align-items: center; }
.sc-inp { height: 32px; padding: 0 9px; box-sizing: border-box; border: 1px solid var(--border); border-radius: var(--r-md, 6px); background: var(--bg); color: var(--fg); font-size: 12.5px; outline: none; }
.sc-inp:focus { border-color: var(--accent); box-shadow: 0 0 0 3px var(--accent-soft); }
.sc-search { flex: 1 1 210px; min-width: 170px; }
.sc-sel { min-width: 118px; }
.sc-num { width: 118px; }
.sc-days { width: 72px; }
.sc-actions { display: flex; flex-wrap: wrap; gap: 8px; align-items: center; }
.sc-actions .btn, .sc-toolbar .btn { height: 30px; padding: 0 11px; border-radius: var(--r-md, 6px); font-size: 12px; }
.sc-spacer { flex: 1 1 auto; }
.sc-vsep { width: 1px; height: 20px; background: var(--border); margin: 0 2px; }
.sc-selstat { font-size: 12px; color: var(--fg-muted); }
.sc-selstat strong { color: var(--fg); }
.sc-muted { color: var(--fg-muted); font-size: 11.5px; }
.sc-chip { display: inline-flex; align-items: center; padding: 1px 8px; border-radius: 999px; font-size: 10.5px; font-weight: 600; border: 1px solid var(--border-soft); color: var(--fg-muted); background: var(--bg-soft); }
.sc-chip.warn { color: var(--warn); background: color-mix(in srgb, var(--warn) 12%, transparent); border-color: color-mix(in srgb, var(--warn) 32%, transparent); }
.sc-chip.ok { color: var(--info); background: color-mix(in srgb, var(--info) 12%, transparent); border-color: color-mix(in srgb, var(--info) 32%, transparent); }
.sc-alert { display: flex; align-items: flex-start; gap: 8px; padding: 10px 12px; border-radius: var(--r-md, 6px); font-size: 12px; line-height: 1.55; border: 1px solid var(--border); background: var(--bg-soft); color: var(--fg-muted); }
.sc-alert.danger { border-color: color-mix(in srgb, var(--danger) 45%, transparent); background: color-mix(in srgb, var(--danger) 10%, transparent); color: var(--danger); }
.sc-table-card { display: flex; flex-direction: column; }
.sc-table-head { display: flex; align-items: center; gap: 10px; padding: 10px 14px; border-bottom: 1px solid var(--border-soft); background: color-mix(in srgb, var(--muted) 55%, transparent); flex-wrap: wrap; }
.sc-table-wrap { overflow: auto; max-height: 62vh; }
.sc-table { width: 100%; border-collapse: collapse; font-size: 12px; }
.sc-table th { position: sticky; top: 0; z-index: 1; text-align: left; font-weight: 600; color: var(--fg-muted); padding: 8px 10px; border-bottom: 1px solid var(--border); background: var(--card); white-space: nowrap; }
.sc-table td { padding: 7px 10px; border-bottom: 1px solid var(--border-soft); vertical-align: middle; }
.sc-row:hover td { background: color-mix(in srgb, var(--muted) 30%, transparent); }
.sc-row.locked td { opacity: .72; }
.sc-col-chk { width: 30px; }
.sc-col-size { text-align: right; white-space: nowrap; }
.sc-col-time { white-space: nowrap; color: var(--fg-muted); }
.sc-col-status { min-width: 150px; }
.sc-col-act { white-space: nowrap; text-align: right; }
.sc-check { accent-color: var(--accent); width: 14px; height: 14px; margin: 0; vertical-align: middle; }
.sc-path-cell { max-width: 420px; }
.sc-fname { font-weight: 600; color: var(--fg); overflow: hidden; text-overflow: ellipsis; white-space: nowrap; display: flex; align-items: center; gap: 4px; }
.sc-fpath { font-size: 10.5px; color: var(--fg-muted); overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
.sc-sym { width: 12px; height: 12px; flex: none; color: var(--info); }
.sc-cat-badge { display: inline-flex; align-items: center; gap: 5px; padding: 1px 7px; border-radius: 999px; font-size: 10.5px; font-weight: 600; border: 1px solid color-mix(in srgb, var(--cc) 35%, transparent); color: var(--cc); background: color-mix(in srgb, var(--cc) 12%, transparent); white-space: nowrap; }
.sc-cat-badge::before { content: ''; width: 6px; height: 6px; border-radius: 50%; background: var(--cc); }
.sc-lock { color: var(--warn); font-weight: 600; display: inline-flex; flex-wrap: wrap; align-items: center; gap: 4px; font-size: 11px; }
.sc-lock-reason { font-weight: 400; color: var(--fg-muted); max-width: 220px; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
.sc-free { color: var(--fg-muted); font-size: 11px; }
.sc-row-del { height: 26px; padding: 0 8px; font-size: 11.5px; }
.sc-empty { padding: 34px 16px; text-align: center; color: var(--fg-muted); display: flex; flex-direction: column; align-items: center; gap: 6px; font-size: 12.5px; }
.sc-empty .ic { width: 28px; height: 28px; opacity: .55; }
.sc-empty-title { font-weight: 600; color: var(--fg); }
.sc-pager { display: flex; align-items: center; justify-content: flex-end; gap: 10px; padding: 9px 14px; border-top: 1px solid var(--border-soft); }
.sc-pager .btn { height: 28px; padding: 0 10px; font-size: 12px; }
.sc-result { padding: 10px 12px; display: flex; flex-direction: column; gap: 8px; }
.sc-result-h { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; }
.sc-mini { height: 24px; padding: 0 6px; }
.sc-failed-list { margin: 0; padding: 0 0 0 18px; font-size: 11.5px; color: var(--fg-muted); line-height: 1.7; }
.sc-failed-list code { color: var(--fg); font-family: var(--font-mono); }
.sc-denied-body { padding: 12px 14px; font-size: 12.5px; line-height: 1.7; color: var(--fg-muted); }
.sc-denied-body p { margin: 0 0 4px; }
.sc-modal-mask { position: fixed; inset: 0; z-index: 1000; background: rgba(0,0,0,.5); display: flex; align-items: center; justify-content: center; padding: 18px; }
.sc-modal { width: min(560px, 100%); max-height: 88vh; display: flex; flex-direction: column; background: var(--card); color: var(--fg); border: 1px solid var(--border); border-radius: var(--r-lg, 10px); box-shadow: 0 18px 50px rgba(0,0,0,.35); overflow: hidden; }
.sc-modal-h { display: flex; align-items: center; gap: 8px; padding: 12px 14px; border-bottom: 1px solid var(--border-soft); font-weight: 650; font-size: 13.5px; }
.sc-modal-h .ic { color: var(--danger); }
.sc-modal-body { padding: 12px 14px; overflow: auto; display: flex; flex-direction: column; gap: 10px; }
.sc-warn-box { padding: 8px 10px; border-radius: var(--r-md, 6px); border: 1px solid color-mix(in srgb, var(--warn) 38%, transparent); background: color-mix(in srgb, var(--warn) 10%, transparent); color: var(--warn); font-size: 12px; font-weight: 600; }
.sc-modal-loading { display: flex; align-items: center; gap: 8px; color: var(--fg-muted); font-size: 12.5px; padding: 6px 0; }
.sc-modal-stats { display: flex; gap: 18px; flex-wrap: wrap; }
.sc-modal-stats > div { display: flex; flex-direction: column; gap: 2px; }
.sc-modal-stats strong { font-size: 16px; color: var(--fg); }
.sc-modal-stats .sc-danger { color: var(--danger); }
.sc-modal-failed ul, .sc-modal-list ul { margin: 5px 0 0; padding: 0 0 0 18px; font-size: 11.5px; color: var(--fg-muted); line-height: 1.65; max-height: 130px; overflow: auto; }
.sc-modal-failed code, .sc-modal-list code { color: var(--fg); font-family: var(--font-mono); word-break: break-all; }
.sc-modal-foot { display: flex; justify-content: flex-end; gap: 8px; padding: 10px 14px; border-top: 1px solid var(--border-soft); }
.sc-modal-foot .btn { height: 32px; padding: 0 13px; border-radius: var(--r-md, 6px); font-size: 12.5px; }
.sc-spin { width: 12px; height: 12px; border: 2px solid currentColor; border-right-color: transparent; border-radius: 50%; display: inline-block; animation: scSpin .7s linear infinite; margin-right: 3px; vertical-align: -1px; }
@keyframes scSpin { to { transform: rotate(360deg); } }
@media (max-width: 760px) {
  .sc-wrap { padding: 12px 10px 22px; }
  .sc-api { display: none; }
  .sc-info-row { grid-template-columns: 1fr; gap: 2px; }
  .sc-path-cell { max-width: 220px; }
}
</style>
