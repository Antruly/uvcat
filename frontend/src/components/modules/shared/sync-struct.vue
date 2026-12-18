<script setup>
import { ref, reactive, computed, watch, onMounted, onBeforeUnmount } from 'vue'
import { S, ensureOpen, toast, askConfirm } from '../../../store'
import {
  TYPE_NAME, KIND_LABEL, KIND_DESC, FILTER_GROUPS,
  txt, engineOf, isSqlConn, sameEngine, connLabel, schemaNames,
  defaultSrcDb, defaultTgtDb, kindGroup, kindCls, kindRowCls,
  cellVal, pad2, fmtTime, fmtHms, fmtErr, rawErr,
  fetchSchemas, syncStructure, safeName, copyText, downloadText
} from './sync-struct/syncApi'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

let alive = true
let inited = false
let srcSeq = 0
let tgtSeq = 0
let cmpSeq = 0

const connPromises = new Map()
const schemaPromises = new Map()

/* ---------- 连接（仅 SQL 连接） ---------- */
const conns = computed(() => {
  const base = (S.connections || []).filter(c => c && c.id && isSqlConn(c))
  if (props.conn && props.conn.id && isSqlConn(props.conn) && !base.some(c => c.id === props.conn.id)) {
    return base.concat([props.conn])
  }
  return base
})

function findConn(id, list) {
  if (!id) return null
  const arr = list || conns.value
  for (let i = 0; i < arr.length; i++) {
    if (arr[i] && arr[i].id === id) return arr[i]
  }
  return null
}

/* ---------- 选择器状态 ---------- */
const src = ref('')
const srcDb = ref('')
const tgt = ref('')
const tgtDb = ref('')
const drops = ref(false)

/* ---------- 元数据缓存（按会话 id / 连接 id） ---------- */
const connCid = reactive({})
const schemas = reactive({})
const loadErr = reactive({})
const loading = reactive({})

/* ---------- 结果与执行状态 ---------- */
const busy = ref(false)
const applying = ref(false)
const result = ref(null)
const resultErr = ref('')
const stale = ref(false)
const lastApply = ref(null)
const meta = reactive({ elapsedMs: null, at: null, drops: false })
const topN = ref(200)
const errorText = ref('')
const filterGroup = ref('all')
const filterText = ref('')
const expanded = reactive({})

function setErr(msg) {
  errorText.value = msg ? String(msg) : ''
}

function clearExpanded() {
  for (const k of Object.keys(expanded)) delete expanded[k]
}

function resetMeta() {
  meta.elapsedMs = null
  meta.at = null
  meta.drops = false
}

function clearResult() {
  result.value = null
  resultErr.value = ''
  stale.value = false
  lastApply.value = null
  resetMeta()
  topN.value = 200
  filterGroup.value = 'all'
  filterText.value = ''
  clearExpanded()
  cmpSeq++
}

/* ---------- 连接与库信息 ---------- */
function connInfo(conn) {
  if (!conn) return { status: 'none', schemas: [], cid: '', error: '' }
  const cid = connCid[conn.id] || ''
  if (cid && schemas[cid]) return { status: 'ok', schemas: schemas[cid], cid, error: '' }
  if (cid && loadErr[cid]) return { status: 'error', schemas: [], cid, error: loadErr[cid] }
  if (loadErr['conn:' + conn.id]) return { status: 'error', schemas: [], cid, error: loadErr['conn:' + conn.id] }
  return { status: 'loading', schemas: [], cid, error: '' }
}

const srcConn = computed(() => findConn(src.value))
const srcInfo = computed(() => connInfo(srcConn.value))
const tgtCands = computed(() => srcConn.value ? conns.value.filter(c => sameEngine(c, srcConn.value)) : [])
const tgtConn = computed(() => findConn(tgt.value, tgtCands.value))
const tgtInfo = computed(() => connInfo(tgtConn.value))
const srcDbs = computed(() => srcInfo.value.status === 'ok' ? srcInfo.value.schemas : [])
const tgtDbs = computed(() => tgtInfo.value.status === 'ok' ? tgtInfo.value.schemas : [])

const sameDb = computed(() => !!(srcConn.value && tgtConn.value && srcConn.value.id === tgtConn.value.id &&
  srcDb.value && srcDb.value === tgtDb.value))

const ready = computed(() => !!(srcConn.value && tgtConn.value && srcDb.value && tgtDb.value && !sameDb.value &&
  sameEngine(srcConn.value, tgtConn.value) && srcInfo.value.status === 'ok' && tgtInfo.value.status === 'ok'))

const hint = computed(() => {
  const warn = 'var(--warn)'
  const muted = 'var(--fg-muted)'
  if (!conns.value.length) return { text: '尚无已保存的 SQL 连接 · Redis / MongoDB 不支持结构对比', color: warn }
  if (!srcConn.value) return { text: '请选择源连接', color: warn }
  if (srcInfo.value.status === 'error') return { text: '源连接库列表加载失败', color: warn }
  if (srcInfo.value.status === 'loading' || tgtInfo.value.status === 'loading') {
    return { text: '正在加载库列表…', color: muted }
  }
  if (!tgtConn.value) return { text: '请选择目标连接', color: warn }
  if (tgtInfo.value.status === 'error') return { text: '目标连接库列表加载失败', color: warn }
  if (!srcDb.value || !tgtDb.value) return { text: '请选择源库与目标库', color: warn }
  if (sameDb.value) return { text: '源库与目标库相同，请更换目标库', color: warn }
  if (!sameEngine(srcConn.value, tgtConn.value)) return { text: '源与目标引擎不同，无法对比', color: warn }
  const eng = engineOf(srcConn.value)
  return {
    text: '源 ' + txt(srcConn.value.name) + '.' + txt(srcDb.value) + ' → 目标 ' +
      txt(tgtConn.value.name) + '.' + txt(tgtDb.value) + ' · 同为 ' + (TYPE_NAME[eng] || eng) + ' 引擎',
    color: muted
  }
})

function pickDefaultTarget(sourceConn) {
  const cands = conns.value.filter(c => sameEngine(c, sourceConn))
  for (let i = 0; i < cands.length; i++) {
    if (cands[i].id !== sourceConn.id) return cands[i]
  }
  return findConn(sourceConn.id, cands) || sourceConn
}

/* ---------- 元数据加载 ---------- */
function loadSchemas(conn) {
  if (!conn) return Promise.reject(new Error('缺少连接'))
  const cidCached = connCid[conn.id] || ''
  if (cidCached && schemas[cidCached]) {
    return Promise.resolve({ cid: cidCached, schemas: schemas[cidCached] })
  }
  if (connPromises.has(conn.id)) return connPromises.get(conn.id)

  const connPr = (async () => {
    let cid = ''
    try {
      cid = txt(await ensureOpen(conn))
    } catch (e) {
      const msg = fmtErr(e)
      loadErr['conn:' + conn.id] = msg
      throw new Error(msg)
    }
    if (!cid) {
      const msg = '无法获取连接会话标识'
      loadErr['conn:' + conn.id] = msg
      throw new Error(msg)
    }
    connCid[conn.id] = cid
    delete loadErr['conn:' + conn.id]
    if (schemas[cid]) return { cid: cid, schemas: schemas[cid] }
    if (schemaPromises.has(cid)) return schemaPromises.get(cid)

    loading[cid] = true
    delete loadErr[cid]
    const pr = (async () => {
      try {
        const list = await fetchSchemas(cid)
        schemas[cid] = list
        delete loadErr[cid]
        return { cid: cid, schemas: list }
      } catch (e) {
        const msg = fmtErr(e)
        loadErr[cid] = msg
        throw new Error(msg)
      } finally {
        delete loading[cid]
        schemaPromises.delete(cid)
      }
    })()
    schemaPromises.set(cid, pr)
    return pr
  })()

  connPromises.set(conn.id, connPr)
  const cleanup = () => { connPromises.delete(conn.id) }
  connPr.then(cleanup, cleanup)
  return connPr
}

function invalidateSchemas(conn) {
  if (!conn) return
  const cid = connCid[conn.id]
  if (cid) {
    delete schemas[cid]
    delete loadErr[cid]
  }
  delete loadErr['conn:' + conn.id]
}

async function loadTarget(conn, preserveDb) {
  const mySeq = ++tgtSeq
  if (!preserveDb) tgtDb.value = ''
  try {
    const res = await loadSchemas(conn)
    if (!alive || mySeq !== tgtSeq) return
    const names = res.schemas || []
    if (!preserveDb || !tgtDb.value || names.indexOf(tgtDb.value) < 0) {
      tgtDb.value = defaultTgtDb(conn, res.schemas, srcDb.value)
    }
  } catch (err) {
    if (!alive || mySeq !== tgtSeq) return
    setErr(fmtErr(err))
  }
}

async function loadSource(conn, resetTarget) {
  const mySeq = ++srcSeq
  if (resetTarget) {
    ++tgtSeq
    tgt.value = ''
    tgtDb.value = ''
  }
  try {
    const res = await loadSchemas(conn)
    if (!alive || mySeq !== srcSeq) return
    const names = res.schemas || []
    if (!srcDb.value || names.indexOf(srcDb.value) < 0) {
      srcDb.value = defaultSrcDb(conn, res.schemas, S.treeCurDb)
    }
    if (resetTarget) {
      const tc = pickDefaultTarget(conn)
      tgt.value = tc.id
      tgtDb.value = ''
      await loadTarget(tc, false)
    }
  } catch (err) {
    if (!alive || mySeq !== srcSeq) return
    setErr(fmtErr(err))
  }
}

function initDefaults() {
  if (inited) return
  const list = conns.value
  if (!list.length) return
  inited = true
  let c = null
  if (props.conn && props.conn.id) c = findConn(props.conn.id, list)
  if (!c && S.curConnId) c = findConn(S.curConnId, list)
  if (!c) c = list[0]
  src.value = c.id
  srcDb.value = ''
  tgt.value = ''
  tgtDb.value = ''
  loadSource(c, true)
}

/* ---------- 选择事件 ---------- */
function onSrcChange(val) {
  if (busy.value || applying.value) return
  const conn = findConn(val)
  src.value = conn ? conn.id : ''
  srcDb.value = ''
  tgt.value = ''
  tgtDb.value = ''
  ++tgtSeq
  clearResult()
  setErr('')
  if (conn) loadSource(conn, true)
}

function onSrcDbChange(val) {
  if (busy.value || applying.value) return
  srcDb.value = val || ''
  clearResult()
  setErr('')
}

function onTgtChange(val) {
  if (busy.value || applying.value) return
  const sc = srcConn.value
  const conn = findConn(val, tgtCands.value)
  if (!conn || !sc || !sameEngine(conn, sc)) return
  tgt.value = conn.id
  tgtDb.value = ''
  clearResult()
  setErr('')
  loadTarget(conn, false)
}

function onTgtDbChange(val) {
  if (busy.value || applying.value) return
  tgtDb.value = val || ''
  clearResult()
  setErr('')
}

function onDropsChange(ev) {
  if (busy.value || applying.value) return
  drops.value = !!(ev && ev.target && ev.target.checked)
  if (result.value) stale.value = true
}

async function onSwap() {
  if (busy.value || applying.value) return
  const oldSrc = src.value, oldSrcDb = srcDb.value, oldTgt = tgt.value, oldTgtDb = tgtDb.value
  src.value = oldTgt
  srcDb.value = oldTgtDb
  tgt.value = oldSrc
  tgtDb.value = oldSrcDb
  clearResult()
  setErr('')
  const newSrc = findConn(src.value)
  const newTgt = findConn(tgt.value)
  const mySrc = ++srcSeq
  const myTgt = ++tgtSeq
  if (newSrc) {
    loadSchemas(newSrc).then(res => {
      if (!alive || mySrc !== srcSeq) return
      const list = res.schemas || []
      const names = schemaNames(list)
      if (names.length && names.indexOf(srcDb.value) < 0) {
        srcDb.value = defaultSrcDb(newSrc, list, S.treeCurDb)
      }
    }, err => {
      if (!alive || mySrc !== srcSeq) return
      setErr(fmtErr(err))
    })
  }
  if (newTgt) {
    loadSchemas(newTgt).then(res => {
      if (!alive || myTgt !== tgtSeq) return
      const list = res.schemas || []
      const names = schemaNames(list)
      if (names.length && names.indexOf(tgtDb.value) < 0) {
        tgtDb.value = defaultTgtDb(newTgt, list, srcDb.value)
      }
    }, err => {
      if (!alive || myTgt !== tgtSeq) return
      setErr(fmtErr(err))
    })
  }
}

function onClear() {
  if (busy.value || applying.value) return
  clearResult()
  setErr('')
}

async function onRefresh() {
  if (busy.value || applying.value) return
  setErr('')
  if (ready.value) {
    runCompare()
    return
  }
  const sc = srcConn.value
  if (!sc) {
    if (conns.value.length) {
      inited = false
      initDefaults()
    }
    return
  }
  const tc = tgtConn.value
  invalidateSchemas(sc)
  if (tc) invalidateSchemas(tc)
  const mySrc = ++srcSeq
  const myTgt = ++tgtSeq
  try {
    const res = await loadSchemas(sc)
    if (!alive || mySrc !== srcSeq) return
    const names = res.schemas || []
    if (names.length && (!srcDb.value || names.indexOf(srcDb.value) < 0)) {
      srcDb.value = defaultSrcDb(sc, res.schemas, S.treeCurDb)
    }
    if (tc) {
      const tres = await loadSchemas(tc)
      if (!alive || myTgt !== tgtSeq) return
      const tnames = tres.schemas || []
      if (tnames.length && (!tgtDb.value || tnames.indexOf(tgtDb.value) < 0)) {
        tgtDb.value = defaultTgtDb(tc, tres.schemas, srcDb.value)
      }
      if (ready.value) runCompare()
    } else {
      const nextTgt = pickDefaultTarget(sc)
      tgt.value = nextTgt.id
      tgtDb.value = ''
      await loadTarget(nextTgt, false)
    }
  } catch (e) {
    if (alive) setErr(fmtErr(e))
  }
}

/* ---------- 对比 ---------- */
async function runCompare() {
  if (busy.value || applying.value) return
  setErr('')
  const sc = srcConn.value
  const tc = tgtConn.value
  if (!sc || !tc || !srcDb.value || !tgtDb.value || !sameEngine(sc, tc) ||
      (sc.id === tc.id && srcDb.value === tgtDb.value)) {
    setErr('请选择有效的源/目标连接与库（源库与目标库不能相同）')
    return
  }
  const seq = ++cmpSeq
  const t0 = Date.now()
  const sDb = srcDb.value
  const tDb = tgtDb.value
  const incDrops = !!drops.value
  busy.value = true
  resultErr.value = ''
  try {
    const ids = await Promise.all([ensureOpen(sc), ensureOpen(tc)])
    if (!alive || seq !== cmpSeq) return
    const body = {
      src_connection_id: txt(ids[0]),
      dst_connection_id: txt(ids[1]),
      src_schema: sDb,
      dst_schema: tDb,
      include_drops: incDrops,
      apply: false
    }
    const j = await syncStructure(body)
    if (!alive || seq !== cmpSeq) return
    const elapsed = Date.now() - t0
    if (j && j.ok === true) {
      result.value = j
      resultErr.value = ''
      stale.value = false
      topN.value = 200
      filterGroup.value = 'all'
      filterText.value = ''
      clearExpanded()
      meta.elapsedMs = elapsed
      meta.at = new Date()
      meta.drops = incDrops
      busy.value = false
      toast('比对完成：' + (Number(j.changes) || 0) + ' 处差异', 'i-check')
    } else {
      const msg = rawErr(j, '比对失败')
      result.value = null
      resultErr.value = msg
      busy.value = false
      setErr(msg)
      toast('比对失败：' + msg, 'i-x')
    }
  } catch (err) {
    if (!alive || seq !== cmpSeq) return
    const msg = fmtErr(err)
    result.value = null
    resultErr.value = msg
    busy.value = false
    setErr(msg)
    toast('比对失败：' + msg, 'i-x')
  }
}

/* ---------- 执行同步 ---------- */
async function applyChanges() {
  if (busy.value || applying.value) return
  const j = result.value
  if (!j || !(Number(j.changes) > 0) || stale.value) return
  const sc = srcConn.value
  const tc = tgtConn.value
  if (!sc || !tc) return
  const changeCount = Number(j.changes) || 0
  const scriptText = j.script != null ? String(j.script) : ''
  const msgText = '将在目标库执行上面的 ' + changeCount +
    ' 项 DDL 变更（含 DROP 时还会删除多余对象），可能导致数据/结构变化，请确认。'
  let yes = false
  try {
    yes = await askConfirm({
      action: '执行结构同步',
      title: '确认执行结构同步？',
      target: txt(sc.name) + '.' + srcDb.value + ' → ' + txt(tc.name) + '.' + tgtDb.value,
      msg: msgText,
      message: msgText,
      detail: scriptText.slice(0, 600),
      okText: '确认执行',
      danger: true
    })
  } catch (e) {
    toast(fmtErr(e), 'i-x')
    return
  }
  if (!yes || !alive) return
  await doApply(sc, tc, changeCount)
}

async function doApply(sc, tc, changeCount) {
  applying.value = true
  setErr('')
  const sDb = srcDb.value
  const tDb = tgtDb.value
  const incDrops = !!drops.value
  const targetName = txt(tc.name || tc.id)
  const targetLabel = targetName + '.' + tDb
  try {
    const ids = await Promise.all([ensureOpen(sc), ensureOpen(tc)])
    if (!alive) return
    const j = await syncStructure({
      src_connection_id: txt(ids[0]),
      dst_connection_id: txt(ids[1]),
      src_schema: sDb,
      dst_schema: tDb,
      include_drops: incDrops,
      apply: true
    })
    if (!alive) return
    const failures = (j && Array.isArray(j.failures)) ? j.failures : []
    const okTrue = !!(j && j.ok === true)
    const partial = !!(j && j.applied && failures.length)
    if (!okTrue && !partial) {
      const msg = rawErr(j, '执行同步失败')
      applying.value = false
      setErr(msg)
      toast('执行同步失败：' + msg, 'i-x')
      return
    }
    if (okTrue && failures.length === 0) {
      lastApply.value = {
        ok: true, changes: changeCount, failures: [],
        at: new Date(), target: targetLabel
      }
      toast('已同步 ' + changeCount + ' 项结构变更到 ' + tDb, 'i-check')
    } else {
      lastApply.value = {
        ok: false, changes: changeCount, failures: failures.slice(),
        at: new Date(), target: targetLabel
      }
      toast('部分语句执行失败', 'i-x')
    }
    applying.value = false
    runCompare()
  } catch (err) {
    if (!alive) return
    const msg = fmtErr(err)
    applying.value = false
    setErr(msg)
    toast('执行同步失败：' + msg, 'i-x')
  }
}

/* ---------- 结果派生 ---------- */
const diffs = computed(() => {
  const j = result.value
  return (j && Array.isArray(j.diffs)) ? j.diffs : []
})
const rawChanges = computed(() => {
  const j = result.value
  if (!j) return 0
  const n = Number(j.changes)
  return (j.changes != null && isFinite(n)) ? n : diffs.value.length
})
const totalDiffs = computed(() => rawChanges.value > 0 ? rawChanges.value : diffs.value.length)
const hasDiff = computed(() => rawChanges.value > 0 || diffs.value.length > 0)
const tableCount = computed(() => {
  const seen = {}
  let count = 0
  diffs.value.forEach(d => {
    const key = txt(d && d.table) || '—'
    if (!Object.prototype.hasOwnProperty.call(seen, key)) {
      seen[key] = true
      count++
    }
  })
  return count
})
const scriptRaw = computed(() => {
  const j = result.value
  return (j && j.script != null) ? String(j.script) : ''
})
const warnings = computed(() => {
  const j = result.value
  return (j && Array.isArray(j.warnings)) ? j.warnings : []
})
const canApply = computed(() => rawChanges.value > 0 && !stale.value)

const groupCounts = computed(() => {
  const c = { all: diffs.value.length }
  diffs.value.forEach(d => {
    const g = kindGroup(d && d.kind)
    c[g] = (c[g] || 0) + 1
  })
  return c
})

const filteredDiffs = computed(() => {
  const g = filterGroup.value
  const q = String(filterText.value || '').trim().toLowerCase()
  const out = [];
  diffs.value.forEach((d0, idx) => {
    const d = d0 || {}
    if (g !== 'all' && kindGroup(d.kind) !== g) return
    if (q) {
      const label = KIND_LABEL[txt(d.kind)] || txt(d.kind)
      const hay = [d.table, d.column, d.object, d.name, d.kind, label, cellVal(d.source), cellVal(d.target)]
        .join(' ').toLowerCase()
      if (hay.indexOf(q) < 0) return
    }
    out.push({ d: d, idx: idx })
  })
  return out
})

const moreLimit = computed(() => {
  const top = Math.max(200, Number(topN.value) || 200)
  return Math.min(top, filteredDiffs.value.length, 2000)
})
const shownDiffs = computed(() => filteredDiffs.value.slice(0, moreLimit.value))
const filterActive = computed(() => filterGroup.value !== 'all' || !!String(filterText.value || '').trim())

function showMore() {
  topN.value = Math.min(2000, Math.max(200, Number(topN.value) || 200) + 200)
}

function kindLabel(kind) {
  const k = txt(kind)
  return KIND_LABEL[k] || k || '差异'
}

function objName(d) {
  if (!d) return ''
  return txt(d.column) || txt(d.object) || txt(d.name)
}

function detailDesc(d) {
  if (!d) return ''
  if (d.note) return txt(d.note)
  return KIND_DESC[txt(d.kind)] || ''
}

function toggleExpand(idx) {
  if (expanded[idx]) delete expanded[idx]
  else expanded[idx] = true
}

/* ---------- 脚本复制 / 下载 ---------- */
async function copyCurrentScript() {
  const text = scriptRaw.value
  if (!text) {
    toast('没有可复制的脚本', 'i-x')
    return
  }
  const ok = await copyText(text)
  if (ok) toast('已复制脚本', 'i-check')
  else toast('复制失败，请手动选择脚本', 'i-x')
}

function downloadCurrentScript() {
  const text = scriptRaw.value
  const d = new Date()
  const stamp = '' + d.getFullYear() + pad2(d.getMonth() + 1) + pad2(d.getDate()) + '_' +
    pad2(d.getHours()) + pad2(d.getMinutes()) + pad2(d.getSeconds())
  const filename = safeName(srcDb.value) + '_to_' + safeName(tgtDb.value) + '_structure_' + stamp + '.sql'
  const out = downloadText(filename, text, 'text/sql;charset=utf-8')
  window.__uvLastStructExport = { filename: filename, bytes: out.bytes, text: text }
  toast('已下载 ' + filename, 'i-down')
}

/* ---------- 生命周期与联动 ---------- */
watch(() => conns.value.map(c => c.id).join('|'), () => {
  if (!alive) return
  if (!conns.value.length) {
    if (inited) {
      inited = false
      src.value = ''
      srcDb.value = ''
      tgt.value = ''
      tgtDb.value = ''
      clearResult()
      setErr('')
    }
    return
  }
  if (!inited) {
    initDefaults()
    return
  }
  if (!srcConn.value) {
    inited = false
    initDefaults()
    return
  }
  if (!tgtConn.value) {
    const tc = pickDefaultTarget(srcConn.value)
    tgt.value = tc.id
    tgtDb.value = ''
    loadTarget(tc, false)
  }
})

watch([filterGroup, filterText], () => {
  topN.value = 200
  clearExpanded()
})

onMounted(() => {
  alive = true
  if (conns.value.length) initDefaults()
})

onBeforeUnmount(() => {
  alive = false
  ++cmpSeq
  ++srcSeq
  ++tgtSeq
})
</script>

<template>
  <div class="pane active" role="tabpanel" :data-tab="tab && tab.id">
    <div class="pane-body">
      <div class="card">
        <div class="card-h">
          <svg class="ic" aria-hidden="true"><use href="#i-copy"/></svg>结构对比
          <span class="muted">POST /api/sync/structure</span>
          <span class="spacer"></span>
          <span class="muted">仅 SQL 引擎 · 源 → 目标（目标将被修改）</span>
        </div>
        <div class="card-b">
          <div style="display:flex;gap:10px;flex-wrap:wrap;align-items:flex-end">
            <label class="field">源连接
              <select id="ssSrc" style="min-width:190px;max-width:100%" :value="src"
                      :disabled="busy || applying || !conns.length" @change="onSrcChange($event.target.value)">
                <template v-if="!conns.length"><option value="">尚无已保存的 SQL 连接</option></template>
                <template v-else>
                  <option v-if="!srcConn" value="">选择源连接…</option>
                  <option v-for="c in conns" :key="c.id" :value="c.id">{{ connLabel(c) }}</option>
                </template>
              </select>
            </label>
            <label class="field">源库
              <select id="ssSrcDb" style="min-width:140px;max-width:100%" :value="srcDb"
                      :disabled="busy || applying || !srcConn || srcInfo.status !== 'ok' || !srcDbs.length"
                      @change="onSrcDbChange($event.target.value)">
                <template v-if="!srcConn"><option value="">先选源连接</option></template>
                <template v-else-if="srcInfo.status === 'loading'"><option value="">加载中…</option></template>
                <template v-else-if="srcInfo.status === 'error'"><option value="">加载失败</option></template>
                <template v-else-if="!srcDbs.length"><option value="">无可用库</option></template>
                <template v-else><option v-for="n in srcDbs" :key="n" :value="n">{{ n }}</option></template>
              </select>
            </label>
            <button type="button" class="btn ghost" id="ssSwap"
                    :disabled="busy || applying || !srcConn || !tgtConn" @click="onSwap">⇄ 交换</button>
            <label class="field">目标连接
              <select id="ssTgt" style="min-width:190px;max-width:100%" :value="tgt"
                      :disabled="busy || applying || !srcConn || !tgtCands.length" @change="onTgtChange($event.target.value)">
                <template v-if="!srcConn"><option value="">先选源连接</option></template>
                <template v-else-if="!tgtCands.length"><option value="">无同类型连接</option></template>
                <template v-else>
                  <option v-for="c in tgtCands" :key="c.id" :value="c.id">{{ connLabel(c) }}</option>
                </template>
              </select>
            </label>
            <label class="field">目标库
              <select id="ssTgtDb" style="min-width:140px;max-width:100%" :value="tgtDb"
                      :disabled="busy || applying || !srcConn || !tgtConn || tgtInfo.status !== 'ok' || !tgtDbs.length"
                      @change="onTgtDbChange($event.target.value)">
                <template v-if="!srcConn || !tgtConn"><option value="">先选目标连接</option></template>
                <template v-else-if="tgtInfo.status === 'loading'"><option value="">加载中…</option></template>
                <template v-else-if="tgtInfo.status === 'error'"><option value="">加载失败</option></template>
                <template v-else-if="!tgtDbs.length"><option value="">无可用库</option></template>
                <template v-else><option v-for="n in tgtDbs" :key="n" :value="n">{{ n }}</option></template>
              </select>
            </label>
            <button type="button" class="btn run" id="ssRun" :disabled="!ready || busy || applying" @click="runCompare">
              <template v-if="busy"><span class="spin"></span><span>比对中…</span></template>
              <template v-else><svg class="ic" aria-hidden="true"><use href="#i-play"/></svg><span>开始比对</span></template>
            </button>
          </div>
          <div class="ss-ctrl-row">
            <label class="sw"><input type="checkbox" id="ssDrops" :checked="drops"
                                     :disabled="busy || applying" @change="onDropsChange"> 包含 DROP（删除目标库多出的表 / 列 / 索引 / 视图）</label>
            <span id="ssHint" :style="{ fontSize: '12px', color: hint.color }">{{ hint.text }}</span>
            <span class="spacer"></span>
            <button type="button" class="btn ghost" id="ssRefresh" :disabled="busy || applying"
                    title="重新读取库列表并重新比对" @click="onRefresh">
              <svg class="ic" aria-hidden="true"><use href="#i-refresh"/></svg><span>刷新</span>
            </button>
            <button type="button" class="btn ghost" id="ssClear" :disabled="busy || applying"
                    title="清空比对结果与错误信息" @click="onClear">
              <svg class="ic" aria-hidden="true"><use href="#i-x"/></svg><span>清空</span>
            </button>
            <span class="muted" style="font-size:11px">Redis / MongoDB 不支持结构对比</span>
          </div>
        </div>
      </div>

      <div id="ssErr" class="ss-err mono" v-show="errorText">{{ errorText }}</div>

      <div id="ssResult" class="ss-result">
        <div v-if="!conns.length" class="empty" style="padding:18px">尚无已保存的 SQL 连接（Redis / MongoDB 不支持结构对比）</div>

        <template v-else-if="!result">
          <div v-if="resultErr" class="card">
            <div class="card-b">
              <div class="mono" style="color:var(--danger);white-space:pre-wrap;font-size:12px">{{ resultErr }}</div>
            </div>
          </div>
          <div v-else class="muted" style="font-size:12px;padding:2px 0">选择源与目标库后点击「开始比对」</div>
        </template>

        <template v-else>
          <div v-if="lastApply" class="card"
               :style="{ borderColor: lastApply.ok
                 ? 'color-mix(in srgb, var(--str) 40%, var(--border))'
                 : 'color-mix(in srgb, var(--danger) 45%, var(--border))' }">
            <div v-if="lastApply.ok" class="card-b" style="padding:9px 12px;color:var(--str);font-size:12px">
              上次同步：已执行 {{ lastApply.changes || 0 }} 项变更 → {{ lastApply.target || '' }} ·
              剩余差异 {{ totalDiffs }} 处（同步后自动重比对） · 时间
              <span :title="fmtTime(lastApply.at)">{{ fmtHms(lastApply.at) }}</span>
            </div>
            <div v-else class="card-b" style="padding:9px 12px;color:var(--danger);font-size:12px;white-space:pre-wrap">
              <div>上次同步：执行失败（{{ lastApply.changes || 0 }} 项变更）→ {{ lastApply.target || '' }} ·
                时间 <span :title="fmtTime(lastApply.at)">{{ fmtHms(lastApply.at) }}</span></div>
              <div v-for="(f, fi) in (lastApply.failures || [])" :key="fi" class="mono"
                   style="margin-top:4px;white-space:pre-wrap">{{ txt(f) }}</div>
            </div>
          </div>

          <div class="ss-kpis">
            <div class="kpi"><div class="v">{{ totalDiffs }}</div><div class="l">差异总数</div></div>
            <div class="kpi"><div class="v">{{ tableCount }}</div><div class="l">涉及表数</div></div>
            <div class="kpi"><div class="v">{{ meta.elapsedMs != null ? meta.elapsedMs + 'ms' : '—' }}</div><div class="l">比对耗时</div></div>
            <div class="kpi"><div class="v">{{ scriptRaw.length }}</div><div class="l">脚本字节{{ meta.drops ? ' · 含 DROP' : '' }}</div></div>
          </div>
          <div v-if="meta.at" class="muted" style="font-size:11px;margin-top:-6px">
            最近比对：{{ fmtTime(meta.at) }}<template v-if="srcConn && tgtConn"> · {{ txt(srcConn.name) + '.' + srcDb }} → {{ txt(tgtConn.name) + '.' + tgtDb }}</template>
          </div>

          <div v-if="!hasDiff" class="empty" style="padding:18px">
            {{ (lastApply && lastApply.ok)
              ? '结构已同步一致（源与目标表/列/索引/视图/例程均一致）'
              : '结构一致，无差异（源与目标表/列/索引/视图/例程均一致）' }}
          </div>
          <div v-else-if="!diffs.length" class="empty" style="padding:18px">
            后端返回 {{ totalDiffs }} 处差异，但未提供 diffs 明细
          </div>
          <div v-else class="card">
            <div class="card-h" style="flex-wrap:wrap">
              <svg class="ic" aria-hidden="true"><use href="#i-tb"/></svg>差异明细
              <span class="muted">共 {{ totalDiffs }} 处 · 显示 {{ shownDiffs.length }} 处</span>
              <span class="spacer"></span>
              <span v-if="filterActive" class="muted">筛选命中 {{ filteredDiffs.length }} / {{ diffs.length }} 处</span>
            </div>
            <div class="card-b" style="padding:0">
              <div class="ss-filters">
                <button v-for="g in FILTER_GROUPS" :key="g.key" type="button"
                        class="btn ghost ss-filter-btn" :class="{ on: filterGroup === g.key }"
                        :title="'仅筛选下方显示的差异类别（不改变后端比对结果与同步脚本）'"
                        @click="filterGroup = g.key">
                  {{ g.label }}<span class="cnt">{{ g.key === 'all' ? diffs.length : (groupCounts[g.key] || 0) }}</span>
                </button>
                <span class="spacer"></span>
                <span class="muted" style="font-size:11px" title="仅筛选下方显示，不改变后端比对结果与同步脚本">显示筛选</span>
                <input id="ssFilterText" class="inp" v-model="filterText" placeholder="表 / 对象 / 类型"
                       style="min-width:150px;max-width:220px">
              </div>
              <div class="ss-tblwrap">
                <table class="mini ss-diff-table">
                  <thead><tr><th>类别</th><th>表</th><th>对象</th><th>源侧</th><th>目标侧</th></tr></thead>
                  <tbody>
                    <template v-for="item in shownDiffs" :key="item.idx">
                      <tr class="ss-diff-row" :class="kindRowCls(item.d.kind)" style="cursor:pointer"
                          title="点击展开字段对比详情" @click="toggleExpand(item.idx)">
                        <td>
                          <span class="ss-chev" :class="{ open: !!expanded[item.idx] }">▸</span>
                          <span :title="txt(item.d.kind)"><span class="badge" :class="kindCls(item.d.kind, kindLabel(item.d.kind))">{{ kindLabel(item.d.kind) }}</span></span>
                        </td>
                        <td class="mono">{{ txt(item.d.table) || '—' }}</td>
                        <td class="mono">{{ objName(item.d) || '—' }}</td>
                        <td class="mono ss-val">{{ cellVal(item.d.source) }}</td>
                        <td class="mono dim ss-val">{{ cellVal(item.d.target) }}</td>
                      </tr>
                      <tr v-if="expanded[item.idx]" class="ss-detail-row">
                        <td colspan="5">
                          <div class="ss-detail-grid">
                            <div>
                              <div class="ss-detail-k">类别</div>
                              <div class="mono">{{ kindLabel(item.d.kind) }}
                                <span class="dim">({{ txt(item.d.kind) || 'unknown' }})</span></div>
                            </div>
                            <div>
                              <div class="ss-detail-k">说明</div>
                              <div>{{ detailDesc(item.d) }}</div>
                            </div>
                            <div>
                              <div class="ss-detail-k">源侧值</div>
                              <pre class="ss-detail-v">{{ cellVal(item.d.source) }}</pre>
                            </div>
                            <div>
                              <div class="ss-detail-k">目标侧值</div>
                              <pre class="ss-detail-v">{{ cellVal(item.d.target) }}</pre>
                            </div>
                          </div>
                        </td>
                      </tr>
                    </template>
                  </tbody>
                </table>
              </div>
              <div v-if="!filteredDiffs.length" class="muted" style="font-size:12px;padding:12px">当前筛选条件下没有匹配的差异</div>
              <div v-if="filteredDiffs.length > moreLimit" class="muted" style="font-size:12px;padding:6px 10px 10px">
                仅显示前 {{ moreLimit }} 处差异（共 {{ filteredDiffs.length }} 处）
                <button v-if="moreLimit < 2000" type="button" class="btn ghost" id="ssMore"
                        style="margin-left:6px" @click="showMore">显示更多（+200）</button>
                <template v-else> · 差异过多，仅展示前 2000 处</template>
              </div>
            </div>
          </div>

          <div v-if="warnings.length" class="card"
               style="border-color:color-mix(in srgb, var(--warn) 35%, var(--border))">
            <div class="card-b" style="padding:9px 12px;color:var(--warn);font-size:12px;white-space:pre-wrap">
              <div v-for="(w, wi) in warnings" :key="wi">⚠ {{ txt(w) }}</div>
            </div>
          </div>

          <div class="card">
            <div class="card-h" style="flex-wrap:wrap">
              <svg class="ic" aria-hidden="true"><use href="#i-tb"/></svg>DDL 脚本
              <span class="muted">后端原始返回</span>
              <span class="spacer"></span>
              <button type="button" class="btn ghost" id="ssCopy" @click="copyCurrentScript">
                <svg class="ic" aria-hidden="true"><use href="#i-copy"/></svg><span>复制脚本</span>
              </button>
              <button type="button" class="btn ghost" id="ssDownload" @click="downloadCurrentScript">
                <svg class="ic" aria-hidden="true"><use href="#i-down"/></svg><span>下载 .sql</span>
              </button>
            </div>
            <div class="card-b" style="padding:0">
              <pre id="ssScript" class="ss-script">{{ scriptRaw || '-- 无变更' }}</pre>
            </div>
          </div>

          <div class="card">
            <div class="card-b" style="display:flex;gap:8px;align-items:center;flex-wrap:wrap">
              <button type="button" class="btn run" id="ssApply"
                      :disabled="!canApply || busy || applying" @click="applyChanges">
                <template v-if="applying"><span class="spin"></span><span>执行中…</span></template>
                <template v-else><svg class="ic" aria-hidden="true"><use href="#i-check"/></svg><span>执行同步 DDL</span></template>
              </button>
              <span v-if="stale" style="color:var(--warn);font-size:12px">选项已变更，请重新比对</span>
              <span v-if="busy" class="muted" style="font-size:12px">正在比对…</span>
            </div>
          </div>
        </template>
      </div>
    </div>
  </div>
</template>

<style>
.ss-result{display:flex;flex-direction:column;gap:12px}
.ss-kpis{display:grid;grid-template-columns:repeat(4,minmax(0,1fr));gap:8px}
.ss-script{max-height:280px;overflow:auto;font:12px/1.55 var(--font-mono);white-space:pre;background:var(--bg);border:1px solid var(--border);border-radius:var(--r-sm);padding:10px;margin:0}
.ss-tblwrap{overflow:auto;max-width:100%}
.ss-tblwrap table.mini td{vertical-align:top}
.ss-val{white-space:pre-wrap;word-break:break-word;max-width:320px}
.ss-err{color:var(--danger);white-space:pre-wrap;font-size:12px;margin:8px 0}
.ss-ctrl-row{display:flex;gap:12px;flex-wrap:wrap;align-items:center;margin-top:10px}
.ss-filters{display:flex;gap:6px;align-items:center;flex-wrap:wrap;padding:8px 10px;border-bottom:1px solid var(--border-soft)}
.ss-filter-btn{height:24px;padding:0 8px;font-size:11.5px;border:1px solid transparent}
.ss-filter-btn.on{background:var(--accent-soft);color:var(--fg);border-color:color-mix(in srgb,var(--accent) 55%,transparent)}
.ss-filter-btn .cnt{font:500 10px var(--font-mono);color:var(--fg-dim);margin-left:1px}
.ss-diff-row.ss-row-missing td:first-child{box-shadow:inset 3px 0 0 var(--warn)}
.ss-diff-row.ss-row-extra td:first-child{box-shadow:inset 3px 0 0 var(--danger)}
.ss-diff-row.ss-row-changed td:first-child{box-shadow:inset 3px 0 0 var(--accent)}
.ss-diff-row:hover td{background:var(--row-hover)}
.ss-chev{display:inline-block;margin-right:4px;color:var(--fg-dim);transition:transform .12s}
.ss-chev.open{transform:rotate(90deg)}
.ss-detail-row td{background:var(--muted-2);border-bottom:1px solid var(--border)}
.ss-detail-grid{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:8px 14px;font-size:12px}
.ss-detail-k{font-size:10.5px;color:var(--fg-dim);text-transform:uppercase;letter-spacing:.03em;margin-bottom:2px}
.ss-detail-v{margin:0;white-space:pre-wrap;word-break:break-word;font:11.5px/1.55 var(--font-mono);max-height:160px;overflow:auto}
@media(max-width:640px){
  .ss-kpis{grid-template-columns:repeat(2,minmax(0,1fr))}
  .ss-detail-grid{grid-template-columns:1fr}
}
</style>
