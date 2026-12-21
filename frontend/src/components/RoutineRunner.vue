<script setup>
import { computed, ref, watch } from 'vue'
import { api } from '../api'
import { connById, ensureOpen, toast } from '../store'
import { can as permCan, why as permWhy } from '../perm'

const props = defineProps({
  connId: { type: String, default: '' },
  schema: { type: String, default: '' },
  name: { type: String, default: '' },
  type: { type: String, default: '' },
  btnId: { type: String, default: 'routineRunBtn' }
})

const paramsText = ref('')
const rtype = ref(normalizeType(props.type))
const busy = ref(false)
const error = ref('')
const result = ref(null)
const sqlOnError = ref('')

const conn = computed(() => connById(props.connId))
const canRun = computed(() => permCan('routine:execute'))
const runTitle = computed(() => canRun.value
  ? '执行存储过程/函数并查看结果'
  : permWhy('routine:execute'))
const shownRows = computed(() => {
  const rows = result.value && Array.isArray(result.value.rows) ? result.value.rows : []
  return rows.slice(0, 500)
})
const rowTotal = computed(() => {
  const rows = result.value && Array.isArray(result.value.rows) ? result.value.rows : []
  return rows.length
})

function normalizeType(t) {
  const s = String(t || '').trim().toUpperCase()
  return (s === 'PROCEDURE' || s === 'FUNCTION') ? s : ''
}

watch(() => props.type, v => { rtype.value = normalizeType(v) })
watch(() => [props.connId, props.schema, props.name], () => {
  result.value = null
  error.value = ''
  sqlOnError.value = ''
})

function parseParams(text) {
  const s = String(text || '').trim()
  if (!s) return []
  if (s.startsWith('[')) {
    try {
      const a = JSON.parse(s)
      if (Array.isArray(a)) {
        return a.map(v => {
          if (v === null || v === undefined) return ''
          if (typeof v === 'string') return v
          if (typeof v === 'object') return JSON.stringify(v)
          return String(v)
        })
      }
    } catch (e) {}
  }
  const out = []
  let cur = ''
  let quote = ''
  let wasQuoted = false
  for (let i = 0; i < s.length; ++i) {
    const c = s[i]
    if (quote) {
      if (c === quote) { quote = ''; wasQuoted = true }
      else cur += c
    } else if (c === '"' || c === "'") {
      quote = c
      wasQuoted = true
    } else if (c === ',') {
      out.push(wasQuoted ? cur : cur.trim())
      cur = ''
      wasQuoted = false
    } else {
      cur += c
    }
  }
  out.push(wasQuoted ? cur : cur.trim())
  return out
}

function cellText(v) {
  if (v === null || v === undefined) return 'NULL'
  if (typeof v === 'object') return JSON.stringify(v)
  return String(v)
}

async function run() {
  if (busy.value) return
  if (!canRun.value) { toast(permWhy('routine:execute'), 'i-x'); return }
  const c = conn.value
  if (!c) { error.value = '连接不存在'; return }
  if (!props.schema || !props.name) { error.value = '缺少 schema 或例程名称'; return }
  busy.value = true
  error.value = ''
  result.value = null
  sqlOnError.value = ''
  try {
    const cid = await ensureOpen(c)
    const body = {
      connection_id: cid,
      schema: props.schema,
      name: props.name,
      params: parseParams(paramsText.value)
    }
    if (rtype.value) body.type = rtype.value
    const j = await api('/api/routine/execute', { method: 'POST', body })
    if (j && j.sql) sqlOnError.value = j.sql
    if (!j || j.ok === false) {
      error.value = (j && j.error) || '执行失败'
      if (j && j.sql) result.value = j
      return
    }
    result.value = j
    toast('执行成功：' + (j.name || props.name) + (j.rows && j.rows.length ? '，返回 ' + j.rows.length + ' 行' : ''), 'i-check')
  } catch (e) {
    error.value = (e && e.message) ? e.message : String(e)
  } finally {
    busy.value = false
  }
}

defineExpose({ run, parseParams })
</script>

<template>
  <div class="rr-wrap" :data-routine="name">
    <div class="rr-controls">
      <label class="field rr-type">
        例程类型
        <select class="inp" :id="btnId + 'Type'" v-model="rtype" :disabled="busy">
          <option value="">自动判断（按元数据）</option>
          <option value="PROCEDURE">PROCEDURE</option>
          <option value="FUNCTION">FUNCTION</option>
        </select>
      </label>
      <label class="field rr-params">
        参数（可选）
        <input
          class="inp mono"
          :id="btnId + 'Params'"
          v-model="paramsText"
          :disabled="busy"
          spellcheck="false"
          autocomplete="off"
          placeholder="多个参数用逗号分隔；字符串无需加引号；也可输入 JSON 数组，如 [&quot;a&quot;, 2]"
          @keydown.enter.prevent="run"
        >
      </label>
      <button
        class="btn run rr-run-btn"
        type="button"
        :id="btnId"
        :disabled="busy || !canRun"
        :title="runTitle"
        :class="{ 'is-running': busy }"
        @click="run"
      >
        <svg class="ic"><use href="#i-play"/></svg>{{ busy ? '运行中…' : '运行' }}
      </button>
    </div>
    <div class="muted rr-hint">参数按位置绑定执行（占位符传参），不会把输入拼接进 SQL；运行的是数据库已保存的当前定义。</div>

    <div v-if="error" class="idx-error-box rr-error" :id="btnId + 'Error'">执行失败：{{ error }}</div>
    <div v-if="sqlOnError" class="rr-sql">
      <div class="muted rr-k">执行 SQL</div>
      <pre class="sql-preview mono" :id="btnId + 'Sql'">{{ sqlOnError }}</pre>
    </div>

    <template v-if="result && result.ok">
      <div class="rr-meta">
        <span class="badge g">执行成功</span>
        <span class="mono">{{ result.schema }}.{{ result.name }}</span>
        <span v-if="result.type" class="badge n">{{ result.type }}</span>
        <span class="muted">耗时 {{ result.elapsed_ms ?? 0 }} ms</span>
        <span v-if="result.affected_rows !== undefined && result.affected_rows !== null" class="muted">影响行数 {{ result.affected_rows }}</span>
      </div>
      <div v-if="result.sql" class="rr-sql">
        <div class="muted rr-k">执行 SQL</div>
        <pre class="sql-preview mono" :id="btnId + 'Sql'">{{ result.sql }}</pre>
      </div>
      <div v-if="result.columns && result.columns.length" class="rr-result">
        <div class="muted rr-k">运行结果（{{ rowTotal }} 行{{ rowTotal > shownRows.length ? '，仅显示前 ' + shownRows.length + ' 行' : '' }}）</div>
        <div class="rr-table-wrap">
          <table class="mini rr-result-table" :id="btnId + 'ResultTable'">
            <thead>
              <tr><th v-for="(c, ci) in result.columns" :key="ci">{{ c }}</th></tr>
            </thead>
            <tbody>
              <tr v-for="(row, ri) in shownRows" :key="ri">
                <td v-for="(cell, ci) in row" :key="ci" class="mono">{{ cellText(cell) }}</td>
              </tr>
            </tbody>
          </table>
        </div>
      </div>
      <div v-else class="rr-ok-line" :id="btnId + 'Done'">
        执行完成{{ result.affected_rows !== undefined && result.affected_rows !== null ? '，影响 ' + result.affected_rows + ' 行' : '' }}
      </div>
    </template>
  </div>
</template>

<style scoped>
.rr-wrap{display:flex;flex-direction:column;gap:10px;font-size:12px}
.rr-controls{display:flex;gap:10px;align-items:flex-end;flex-wrap:wrap}
.rr-type{width:170px;flex:0 0 auto}
.rr-params{flex:1 1 260px;min-width:180px}
.rr-run-btn{height:30px;padding:0 16px;flex:0 0 auto}
.rr-hint{font-size:11.5px;line-height:1.6;margin-top:-4px}
.rr-error{margin:0}
.rr-meta{display:flex;gap:8px;align-items:center;flex-wrap:wrap;color:var(--fg)}
.rr-k{font-size:11px;margin-bottom:4px}
.rr-sql .sql-preview{margin:0;max-height:180px;overflow:auto}
.rr-result{display:flex;flex-direction:column;gap:4px}
.rr-table-wrap{max-height:320px;overflow:auto;border:1px solid var(--border);border-radius:6px;background:var(--panel,var(--card))}
.rr-result-table{margin:0}
.rr-result-table th{position:sticky;top:0;background:var(--panel,var(--card));z-index:1}
.rr-result-table td,.rr-result-table th{white-space:nowrap}
.rr-ok-line{color:var(--fg-muted);font-size:12px}
</style>
