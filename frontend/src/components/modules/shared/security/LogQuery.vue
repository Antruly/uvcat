<script setup>
import { reactive, computed, onMounted } from 'vue'
import { toast } from '../../../../store'
import { reqJson, rawErr, fmtErr } from './securityApi'
import { fmtTs } from './securityHelpers'

const L = reactive({
  filters: { category: '', q: '', connection_id: '', ok: '', limit: '200' },
  items: [], total: 0, hasMore: false, nextBeforeId: null,
  loading: false, loaded: false, err: '', storage: '', seq: 0,
  settings: { sql_enabled: false, error_enabled: true, exception_enabled: true, retention_days: 180 },
  settingsBusy: false, settingsMsg: '', settingsErr: '',
  detailId: null,
  latest: null, latestLoading: false, latestErr: '',
  pruneBusy: false, pruneMsg: ''
})

const CATEGORIES = [
  ['', '全部分类'],
  ['sql', '执行 SQL 日志'],
  ['error', '错误日志'],
  ['exception', '异常日志']
]

const categoryLabel = c => ({ sql: '执行 SQL', error: '错误日志', exception: '异常日志' }[c] || c || '—')
const categoryCls = c => ({ sql: 'n', error: 'r', exception: 'y' }[c] || 'n')
const okLabel = e => e.ok ? '成功' : '失败'
const okCls = e => e.ok ? 'g' : 'r'

const detailItem = computed(() => {
  if (L.detailId === null || L.detailId === undefined) return null
  return L.items.find(x => String(x.id) === String(L.detailId)) || null
})

function mark(name, info) {
  try { window[name] = Object.assign({ at: Date.now() }, info || {}) } catch (e) {}
}

function buildQuery() {
  const f = L.filters
  const parts = []
  if (f.category) parts.push('category=' + encodeURIComponent(f.category))
  if (f.q && f.q.trim()) parts.push('q=' + encodeURIComponent(f.q.trim()))
  if (f.connection_id && f.connection_id.trim()) parts.push('connection_id=' + encodeURIComponent(f.connection_id.trim()))
  if (f.ok !== '' && f.ok !== null && f.ok !== undefined) parts.push('ok=' + encodeURIComponent(f.ok))
  parts.push('limit=' + encodeURIComponent(f.limit || '200'))
  return parts.join('&')
}

async function loadLogs(reset = true) {
  if (reset) { L.items = []; L.hasMore = false; L.nextBeforeId = null; L.detailId = null }
  const seq = ++L.seq
  L.loading = true; L.err = ''
  let qs = buildQuery()
  if (!reset && L.nextBeforeId) qs += '&before_id=' + encodeURIComponent(L.nextBeforeId)
  let j
  try {
    j = await reqJson('/api/logs?' + qs, { method: 'GET' })
  } catch (e) {
    if (seq !== L.seq) return
    L.loading = false; L.loaded = true; L.err = fmtErr(e)
    mark('__uvLastLogs', { ok: false, count: 0, filters: Object.assign({}, L.filters), error: L.err })
    return
  }
  if (seq !== L.seq) return
  L.loading = false; L.loaded = true
  if (!j || j.ok !== true) {
    L.err = rawErr(j, '加载日志失败')
    mark('__uvLastLogs', { ok: false, count: 0, filters: Object.assign({}, L.filters), error: L.err })
    return
  }
  const arr = Array.isArray(j.logs) ? j.logs : (Array.isArray(j.entries) ? j.entries : [])
  L.items = reset ? arr : L.items.concat(arr)
  L.total = Number(j.total || L.items.length)
  L.hasMore = !!j.has_more
  L.nextBeforeId = j.next_before_id !== undefined && j.next_before_id !== null
    ? j.next_before_id : (L.items.length ? L.items[L.items.length - 1].id : null)
  if (j.storage) L.storage = String(j.storage)
  if (j.settings) Object.assign(L.settings, j.settings)
  mark('__uvLastLogs', {
    ok: true, count: L.items.length, total: L.total, has_more: L.hasMore,
    filters: Object.assign({}, L.filters), storage: L.storage
  })
}

function loadMoreLogs() {
  if (L.loading || !L.hasMore) return
  loadLogs(false)
}

async function loadSettings() {
  try {
    const j = await reqJson('/api/logs/settings', { method: 'GET' })
    if (j && j.ok) {
      if (j.settings) Object.assign(L.settings, j.settings)
      if (j.storage) L.storage = String(j.storage)
      mark('__uvLogSettings', { ok: true, settings: Object.assign({}, L.settings) })
    }
  } catch (e) { /* 列表接口也会回传设置 */ }
}

async function saveSettings() {
  if (L.settingsBusy) return
  L.settingsBusy = true; L.settingsErr = ''; L.settingsMsg = ''
  const days = Number(L.settings.retention_days)
  if (!Number.isInteger(days) || days < 1 || days > 3650) {
    L.settingsBusy = false
    L.settingsErr = '存储时间需为 1–3650 的整数天数'
    return
  }
  try {
    const j = await reqJson('/api/logs/settings', {
      method: 'POST',
      body: {
        sql_enabled: !!L.settings.sql_enabled,
        error_enabled: !!L.settings.error_enabled,
        exception_enabled: !!L.settings.exception_enabled,
        retention_days: days
      }
    })
    if (!j || j.ok !== true) throw new Error(rawErr(j, '保存日志设置失败'))
    if (j.settings) Object.assign(L.settings, j.settings)
    if (j.storage) L.storage = String(j.storage)
    L.settingsMsg = '设置已保存：' + (L.settings.sql_enabled ? 'SQL 日志开启' : 'SQL 日志关闭') +
      ' · ' + (L.settings.error_enabled ? '错误日志开启' : '错误日志关闭') +
      ' · ' + (L.settings.exception_enabled ? '异常日志开启' : '异常日志关闭') +
      ' · 存储 ' + L.settings.retention_days + ' 天'
    mark('__uvLogSettings', { ok: true, settings: Object.assign({}, L.settings) })
    toast('日志设置已保存', 'i-check')
    await loadLogs(true)
  } catch (e) {
    L.settingsErr = fmtErr(e)
    toast('保存日志设置失败：' + L.settingsErr, 'i-x')
  } finally { L.settingsBusy = false }
}

async function pruneNow() {
  if (L.pruneBusy) return
  L.pruneBusy = true; L.pruneMsg = ''
  try {
    const j = await reqJson('/api/logs/prune', { method: 'POST', body: {} })
    if (!j || j.ok !== true) throw new Error(rawErr(j, '清理过期日志失败'))
    L.pruneMsg = '已清理过期日志 ' + Number(j.removed || 0) + ' 条，当前保留 ' + Number(j.size || 0) + ' 条'
    toast(L.pruneMsg, 'i-check')
    await loadLogs(true)
  } catch (e) {
    L.pruneMsg = fmtErr(e)
    toast('清理失败：' + L.pruneMsg, 'i-x')
  } finally { L.pruneBusy = false }
}

async function loadLatestSqlError() {
  L.latestLoading = true; L.latestErr = ''
  try {
    const j = await reqJson('/api/logs?category=error&sql_only=1&limit=1', { method: 'GET' })
    if (!j || j.ok !== true) throw new Error(rawErr(j, '查询最近一次 SQL 失败日志失败'))
    const arr = Array.isArray(j.logs) ? j.logs : []
    L.latest = arr.length ? arr[0] : null
    if (!L.latest) L.latestErr = '暂无 SQL 执行失败日志'
    mark('__uvLastSqlError', { ok: true, found: !!L.latest, id: L.latest ? L.latest.id : null })
  } catch (e) {
    L.latestErr = fmtErr(e)
    L.latest = null
    mark('__uvLastSqlError', { ok: false, error: L.latestErr })
  } finally { L.latestLoading = false }
}

function resetFilters() {
  L.filters.category = ''; L.filters.q = ''; L.filters.connection_id = ''; L.filters.ok = ''; L.filters.limit = '200'
  loadLogs(true)
}

function logPlainText(e) {
  const lines = []
  lines.push('#' + e.id + ' [' + (e.ts || '') + '] [' + categoryLabel(e.category) + '] [' + okLabel(e) + ']')
  if (e.connection_id || e.schema) lines.push('连接: ' + (e.connection_id || '-') + (e.schema ? ' · ' + e.schema : ''))
  if (e.action) lines.push('动作: ' + e.action + (e.elapsed_ms !== undefined && e.elapsed_ms !== null ? ' · ' + e.elapsed_ms + ' ms' : ''))
  if (e.actor) lines.push('来源用户: ' + e.actor)
  if (e.source) lines.push('来源: ' + e.source)
  if (e.code) lines.push('错误码: ' + e.code)
  if (e.sql) lines.push('SQL:\n' + e.sql)
  if (e.error) lines.push('错误:\n' + e.error)
  if (e.detail) lines.push('详情:\n' + e.detail)
  return lines.join('\n')
}

async function copyText(txt, label) {
  if (!txt) { toast('没有可复制的内容', 'i-x'); return }
  const fallback = () => {
    const ta = document.createElement('textarea')
    ta.value = txt; ta.setAttribute('readonly', '')
    ta.style.position = 'fixed'; ta.style.left = '-9999px'; ta.style.top = '0'
    document.body.appendChild(ta)
    ta.focus(); ta.select()
    let ok = false
    try { ok = document.execCommand('copy') } catch (e) { ok = false }
    ta.remove()
    return ok
  }
  try {
    if (navigator.clipboard && navigator.clipboard.writeText) {
      try { await navigator.clipboard.writeText(txt) }
      catch (e1) {
        if (!fallback()) throw e1
      }
    } else if (!fallback()) {
      throw new Error('浏览器不支持剪贴板写入')
    }
    toast((label || '已复制') + '（' + txt.length + ' 字符）', 'i-check')
  } catch (e) { toast('复制失败：' + (e.message || String(e)), 'i-x') }
}

function copyLogsAll() {
  if (!L.items.length) { toast('暂无可复制的日志', 'i-x'); return }
  copyText(L.items.map(logPlainText).join('\n\n'), '已复制 ' + L.items.length + ' 条日志')
}
function copySingle(e) { copyText(logPlainText(e), '已复制日志 #' + e.id) }
function copySql(e) { copyText(e && e.sql ? e.sql : '', '已复制原始 SQL') }
function copyError(e) { copyText(e && e.error ? e.error : '', '已复制报错') }

function csvCell(v) {
  const s = v === undefined || v === null ? '' : String(v)
  return '"' + s.replace(/"/g, '""') + '"'
}
function downloadText(filename, text, mime) {
  try {
    const blob = new Blob([text], { type: mime || 'text/plain;charset=utf-8' })
    const url = URL.createObjectURL(blob)
    const a = document.createElement('a')
    a.href = url; a.download = filename; document.body.appendChild(a); a.click(); a.remove()
    setTimeout(() => URL.revokeObjectURL(url), 1500)
    toast('已导出：' + filename, 'i-check')
  } catch (e) { toast('导出失败：' + (e.message || String(e)), 'i-x') }
}
function exportLogs(format) {
  if (!L.items.length) { toast('暂无可导出的日志', 'i-x'); return }
  const stamp = new Date().toISOString().replace(/[-:T]/g, '').slice(0, 14)
  if (format === 'json') {
    downloadText('uvcat-logs-' + stamp + '.json', JSON.stringify(L.items, null, 2), 'application/json;charset=utf-8')
    return
  }
  const head = ['id', 'ts', 'category', 'category_label', 'ok', 'connection_id', 'schema', 'actor', 'action', 'elapsed_ms', 'code', 'source', 'sql', 'error', 'detail']
  const rows = [head.map(csvCell).join(',')]
  L.items.forEach(e => {
    rows.push([
      e.id, e.ts, e.category, categoryLabel(e.category), e.ok ? '1' : '0',
      e.connection_id, e.schema, e.actor, e.action, e.elapsed_ms, e.code, e.source,
      e.sql, e.error, e.detail
    ].map(csvCell).join(','))
  })
  downloadText('uvcat-logs-' + stamp + '.csv', '\ufeff' + rows.join('\r\n'), 'text/csv;charset=utf-8')
}

onMounted(() => {
  loadSettings()
  loadLogs(true)
})
</script>

<template>
  <div id="secLogsPane" data-sec-panel="logs">
    <div class="card">
      <div class="card-h">
        <svg class="ic"><use href="#i-hist"/></svg>
        日志查询 <span class="muted">GET /api/logs · GET/POST /api/logs/settings · POST /api/logs/prune</span>
        <span class="spacer"></span>
        <span class="muted" style="font-size:12px">当前保留 {{ L.total }} 条<template v-if="L.storage"> · <span class="mono" :title="L.storage" style="display:inline-block;max-width:min(320px,60vw);overflow:hidden;text-overflow:ellipsis;white-space:nowrap;vertical-align:bottom">{{ L.storage }}</span></template></span>
      </div>
      <div class="card-b">
        <div class="muted" style="font-size:12px;margin-bottom:10px">
          日志查询记录执行 SQL、错误与系统异常，可按分类/关键字检索并导出或复制；与「历史记录」不同，历史记录只保存 SQL 文本便于再次查看和复用，不记录报错与系统异常。
        </div>

        <div class="card" style="margin-bottom:10px">
          <div class="card-h" style="font-size:12.5px">
            <svg class="ic"><use href="#i-shield"/></svg>
            日志记录设置 <span class="muted">默认：SQL 日志关闭，错误/异常日志开启；默认存储 180 天</span>
            <span class="spacer"></span>
            <span v-if="L.settingsBusy" class="muted"><span class="spin" style="display:inline-block;vertical-align:-2px"></span> 保存中…</span>
          </div>
          <div class="card-b">
            <div style="display:flex;flex-direction:column;gap:8px">
              <label class="sw" style="align-items:flex-start">
                <input type="checkbox" id="logSqlEnabled" v-model="L.settings.sql_enabled">
                <span>记录执行 SQL 日志（默认关闭）<span class="muted" style="font-weight:400"> — 开启后成功与失败的每次 SQL 执行都会记录，日志量可能较大</span></span>
              </label>
              <label class="sw" style="align-items:flex-start">
                <input type="checkbox" id="logErrorEnabled" v-model="L.settings.error_enabled">
                <span>记录错误日志（默认开启）<span class="muted" style="font-weight:400"> — 执行失败的 SQL 与操作错误，包含原始执行 SQL 与报错原文</span></span>
              </label>
              <label class="sw" style="align-items:flex-start">
                <input type="checkbox" id="logExceptionEnabled" v-model="L.settings.exception_enabled">
                <span>记录异常日志（默认开启）<span class="muted" style="font-weight:400"> — 系统级内部异常、异步任务异常等</span></span>
              </label>
              <div style="display:flex;align-items:center;gap:8px;flex-wrap:wrap">
                <label class="sw"><span style="font-weight:600">日志存储时间</span></label>
                <input id="logRetentionDays" class="inp" type="number" min="1" max="3650" step="1" v-model.number="L.settings.retention_days" style="width:100px">
                <span class="muted">天（1–3650，默认 180；过期日志在启动/记录/查询时自动清理）</span>
              </div>
              <div style="display:flex;gap:8px;align-items:center;flex-wrap:wrap;margin-top:2px">
                <button type="button" class="btn run" id="logSettingsSave" :disabled="L.settingsBusy" @click="saveSettings">
                  <span v-if="L.settingsBusy" class="spin"></span><svg v-else class="ic"><use href="#i-check"/></svg>{{ L.settingsBusy ? '保存中…' : '保存设置' }}
                </button>
                <button type="button" class="btn ghost" id="logPruneNow" :disabled="L.pruneBusy" @click="pruneNow">
                  <span v-if="L.pruneBusy" class="spin"></span><svg v-else class="ic"><use href="#i-tr"/></svg>{{ L.pruneBusy ? '清理中…' : '清理过期日志' }}
                </button>
                <span v-if="L.settingsMsg" class="muted" style="font-size:12px;color:var(--ok)">{{ L.settingsMsg }}</span>
                <span v-if="L.pruneMsg" class="muted" style="font-size:12px">{{ L.pruneMsg }}</span>
              </div>
              <div v-if="L.settingsErr" class="idx-error-box" id="logSettingsErr">设置保存失败：{{ L.settingsErr }}</div>
            </div>
          </div>
        </div>

        <div class="card">
          <div class="card-h" style="font-size:12.5px">
            <svg class="ic"><use href="#i-search"/></svg>
            查询条件
            <span class="spacer"></span>
            <button type="button" class="btn ghost" id="logLatestSqlErrorBtn" :disabled="L.latestLoading" @click="loadLatestSqlError">
              <span v-if="L.latestLoading" class="spin"></span><svg v-else class="ic"><use href="#i-filt"/></svg>
              {{ L.latestLoading ? '查询中…' : '最近一次 SQL 失败' }}
            </button>
            <button type="button" class="btn ghost" id="logRefreshBtn" :disabled="L.loading" @click="loadLogs(true)">
              <span v-if="L.loading" class="spin"></span><svg v-else class="ic"><use href="#i-refresh"/></svg>
              {{ L.loading ? '加载中…' : '查询' }}
            </button>
          </div>
          <div class="card-b">
            <div style="display:flex;gap:8px;flex-wrap:wrap;align-items:flex-end">
              <label class="field" style="min-width:150px">日志分类
                <select id="logFilterCategory" class="inp" v-model="L.filters.category" @change="loadLogs(true)">
                  <option v-for="c in CATEGORIES" :key="c[0]" :value="c[0]">{{ c[1] }}</option>
                </select>
              </label>
              <label class="field" style="min-width:160px">关键字
                <input id="logFilterQ" class="inp" v-model="L.filters.q" placeholder="SQL / 报错 / 动作" autocomplete="off" @keydown.enter.prevent="loadLogs(true)">
              </label>
              <label class="field" style="min-width:130px">连接 ID
                <input id="logFilterConn" class="inp" v-model="L.filters.connection_id" placeholder="留空=全部" autocomplete="off" @keydown.enter.prevent="loadLogs(true)">
              </label>
              <label class="field" style="min-width:110px">结果
                <select id="logFilterOk" class="inp" v-model="L.filters.ok" @change="loadLogs(true)">
                  <option value="">全部</option>
                  <option value="false">失败</option>
                  <option value="true">成功</option>
                </select>
              </label>
              <label class="field" style="min-width:100px">条数
                <select id="logFilterLimit" class="inp" v-model="L.filters.limit" @change="loadLogs(true)">
                  <option value="100">100</option>
                  <option value="200">200</option>
                  <option value="500">500</option>
                  <option value="1000">1000</option>
                </select>
              </label>
              <button type="button" class="btn ghost" id="logResetBtn" @click="resetFilters">重置</button>
            </div>

            <div v-if="L.latest || L.latestErr" class="card" id="logLatestCard" style="margin-top:10px">
              <div class="card-h" style="font-size:12.5px">
                <svg class="ic"><use href="#i-alert"/></svg>
                最近一次 SQL 执行失败
                <span v-if="L.latest" class="muted mono" style="font-weight:400">#{{ L.latest.id }} · {{ fmtTs(L.latest.ts) }} · {{ L.latest.connection_id || '—' }}<template v-if="L.latest.schema"> · {{ L.latest.schema }}</template></span>
                <span class="spacer"></span>
                <template v-if="L.latest">
                  <button type="button" class="btn ghost" id="logLatestCopySql" @click="copySql(L.latest)">复制 SQL</button>
                  <button type="button" class="btn ghost" id="logLatestCopyError" @click="copyError(L.latest)">复制报错</button>
                  <button type="button" class="btn ghost" id="logLatestCopyAll" @click="copySingle(L.latest)">复制整条</button>
                </template>
              </div>
              <div class="card-b">
                <div v-if="L.latestErr" class="muted" style="font-size:12px">{{ L.latestErr }}</div>
                <template v-else>
                  <div v-if="L.latest.sql"><div class="muted" style="font-size:11.5px;margin-bottom:3px">原始执行 SQL</div><pre class="sec-pre" id="logLatestSql">{{ L.latest.sql }}</pre></div>
                  <div v-if="L.latest.error" style="margin-top:8px"><div class="muted" style="font-size:11.5px;margin-bottom:3px">报错原文<template v-if="L.latest.code">（{{ L.latest.code }}）</template></div><pre class="sec-pre" id="logLatestError" style="color:var(--danger)">{{ L.latest.error }}</pre></div>
                  <div v-if="L.latest.detail" style="margin-top:8px"><div class="muted" style="font-size:11.5px;margin-bottom:3px">详情</div><pre class="sec-pre" id="logLatestDetail">{{ L.latest.detail }}</pre></div>
                </template>
              </div>
            </div>

            <div id="logListWrap" style="margin-top:10px">
              <div class="card-h" style="font-size:12.5px;padding-left:0;padding-right:0">
                <svg class="ic"><use href="#i-list"/></svg>
                日志列表
                <span class="muted" style="font-weight:400">{{ L.loading ? '加载中…' : ('共 ' + L.total + ' 条匹配，已加载 ' + L.items.length + ' 条') }}</span>
                <span class="spacer"></span>
                <button type="button" class="btn ghost" id="logCopyAllBtn" :disabled="!L.items.length" @click="copyLogsAll"><svg class="ic"><use href="#i-copy"/></svg>复制日志</button>
                <button type="button" class="btn ghost" id="logExportCsvBtn" :disabled="!L.items.length" @click="exportLogs('csv')"><svg class="ic"><use href="#i-down"/></svg>导出 CSV</button>
                <button type="button" class="btn ghost" id="logExportJsonBtn" :disabled="!L.items.length" @click="exportLogs('json')"><svg class="ic"><use href="#i-down"/></svg>导出 JSON</button>
              </div>
              <div id="logErr" class="sec-err" :class="{ on: !!L.err }">{{ L.err }}</div>
              <div v-if="L.loading && !L.items.length" class="muted" style="padding:10px 4px">加载中…</div>
              <div v-else-if="!L.items.length && !L.err" class="muted" style="padding:10px 4px">暂无日志（默认仅记录错误/异常日志，执行 SQL 日志需在上方开启）</div>
              <template v-else>
                <div style="overflow:auto">
                  <table class="mini" id="logTable">
                    <thead>
                      <tr>
                        <th>时间</th><th>分类</th><th>结果</th><th>连接</th><th>schema</th>
                        <th>动作</th><th>耗时</th><th>SQL / 报错摘要</th><th></th>
                      </tr>
                    </thead>
                    <tbody>
                      <tr v-for="e in L.items" :key="e.id" :data-log-id="e.id" :data-log-cat="e.category">
                        <td class="mono dim" style="white-space:nowrap">{{ fmtTs(e.ts) }}</td>
                        <td><span class="badge" :class="categoryCls(e.category)">{{ categoryLabel(e.category) }}</span></td>
                        <td><span class="badge" :class="okCls(e)">{{ okLabel(e) }}</span></td>
                        <td class="mono">{{ e.connection_id || '—' }}</td>
                        <td class="mono dim">{{ e.schema || '—' }}</td>
                        <td class="mono">{{ e.action || '—' }}</td>
                        <td class="mono" style="white-space:nowrap">{{ e.elapsed_ms === undefined || e.elapsed_ms === null ? '—' : e.elapsed_ms + ' ms' }}</td>
                        <td>
                          <span class="mono sec-sql" :title="e.sql || e.error">{{ e.error || e.sql || e.detail || '—' }}</span>
                        </td>
                        <td style="text-align:right;white-space:nowrap">
                          <button type="button" class="btn ghost" :data-log-act="'detail'" :data-id="e.id" @click="L.detailId = String(L.detailId) === String(e.id) ? null : e.id">
                            {{ String(L.detailId) === String(e.id) ? '收起' : '详情' }}
                          </button>
                          <button type="button" class="btn ghost" :data-log-act="'copy'" :data-id="e.id" title="复制整条日志" @click="copySingle(e)">
                            <svg class="ic"><use href="#i-copy"/></svg>
                          </button>
                        </td>
                      </tr>
                    </tbody>
                  </table>
                </div>
                <div v-if="L.hasMore" style="margin-top:8px">
                  <button type="button" class="btn ghost" id="logMoreBtn" :disabled="L.loading" @click="loadMoreLogs">
                    <span v-if="L.loading" class="spin"></span>{{ L.loading ? '加载中…' : '加载更早' }}
                  </button>
                </div>
              </template>
            </div>

            <div v-if="detailItem" class="card" id="logDetailCard" style="margin-top:10px">
              <div class="card-h" style="font-size:12.5px">
                <svg class="ic"><use href="#i-eye"/></svg>
                日志详情 <span class="mono">#{{ detailItem.id }}</span>
                <span class="badge" :class="categoryCls(detailItem.category)">{{ categoryLabel(detailItem.category) }}</span>
                <span class="spacer"></span>
                <button type="button" class="btn ghost" id="logDetailCopySql" @click="copySql(detailItem)">复制 SQL</button>
                <button type="button" class="btn ghost" id="logDetailCopyError" @click="copyError(detailItem)">复制报错</button>
                <button type="button" class="btn ghost" id="logDetailCopyAll" @click="copySingle(detailItem)">复制整条</button>
                <button type="button" class="btn ghost" @click="L.detailId = null">收起</button>
              </div>
              <div class="card-b">
                <div class="log-meta" style="display:flex;flex-wrap:wrap;gap:8px 18px;font-size:12px;margin-bottom:8px">
                  <div><span class="muted">时间：</span><span class="mono">{{ fmtTs(detailItem.ts) }}</span></div>
                  <div><span class="muted">分类：</span>{{ categoryLabel(detailItem.category) }}</div>
                  <div><span class="muted">结果：</span><span class="badge" :class="okCls(detailItem)">{{ okLabel(detailItem) }}</span></div>
                  <div><span class="muted">连接：</span><span class="mono">{{ detailItem.connection_id || '—' }}</span></div>
                  <div><span class="muted">schema：</span><span class="mono">{{ detailItem.schema || '—' }}</span></div>
                  <div><span class="muted">动作：</span><span class="mono">{{ detailItem.action || '—' }}</span></div>
                  <div><span class="muted">耗时：</span><span class="mono">{{ detailItem.elapsed_ms === undefined || detailItem.elapsed_ms === null ? '—' : detailItem.elapsed_ms + ' ms' }}</span></div>
                  <div v-if="detailItem.code"><span class="muted">错误码：</span><span class="mono">{{ detailItem.code }}</span></div>
                  <div v-if="detailItem.actor"><span class="muted">用户：</span>{{ detailItem.actor }}</div>
                  <div v-if="detailItem.source"><span class="muted">来源：</span><span class="mono">{{ detailItem.source }}</span></div>
                </div>
                <div v-if="detailItem.sql">
                  <div class="muted" style="font-size:11.5px;margin-bottom:3px">原始执行 SQL</div>
                  <pre class="sec-pre" id="logDetailSql">{{ detailItem.sql }}</pre>
                </div>
                <div v-if="detailItem.error" style="margin-top:8px">
                  <div class="muted" style="font-size:11.5px;margin-bottom:3px">报错原文</div>
                  <pre class="sec-pre" id="logDetailError" style="color:var(--danger)">{{ detailItem.error }}</pre>
                </div>
                <div v-if="detailItem.detail" style="margin-top:8px">
                  <div class="muted" style="font-size:11.5px;margin-bottom:3px">详情</div>
                  <pre class="sec-pre" id="logDetailMeta">{{ detailItem.detail }}</pre>
                </div>
                <div v-if="!detailItem.sql && !detailItem.error && !detailItem.detail" class="muted" style="font-size:12px">该条日志没有 SQL / 报错 / 详情字段</div>
              </div>
            </div>
          </div>
        </div>
      </div>
    </div>
  </div>
</template>
