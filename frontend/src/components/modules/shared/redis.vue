<script>
import { watch } from 'vue'
import { S, openConnTab, openModuleTab } from '../../../store'
import { setRedisPending } from './redis/redisPending'
import { parseTreeDbValue, normalizeDbValue } from './redis/redisApi'

function parseTreeKeySel(sel) {
  const s = String(sel || '')
  const i1 = s.indexOf('|')
  if (i1 < 0) return null
  const i2 = s.indexOf('|', i1 + 1)
  if (i2 < 0) return null
  const connId = s.slice(0, i1)
  const type = s.slice(i1 + 1, i2)
  if (type !== 'key') return null
  return { connId: connId, name: s.slice(i2 + 1) }
}

/* 对象树点击 Redis 键：切到该连接并打开「Redis 工作台」，定位到该键 */
let redisTreeWatchInstalled = false
if (!redisTreeWatchInstalled) {
  redisTreeWatchInstalled = true
  watch(function () { return S.treeSel }, function (sel) {
    const info = parseTreeKeySel(sel)
    if (!info) return
    const conn = (S.connections || []).find(function (c) { return c && c.id === info.connId })
    if (!conn) return
    const kind = String(conn.db || conn.kind || '').toLowerCase()
    if (kind !== 'redis') return
    let treeDb = ''
    try {
      if (S.treeCurDb && S.treeCurDb.connId === conn.id) treeDb = S.treeCurDb.name
    } catch (e) {}
    let db = parseTreeDbValue(treeDb)
    if (!db) db = normalizeDbValue(conn.dbname)
    setRedisPending(info.name, db, conn.id)
    try { openConnTab(conn) } catch (e) {}
    try { openModuleTab('redis') } catch (e) {}
  })
}
</script>

<script setup>
import { ref, reactive, computed, watch, onMounted, onBeforeUnmount } from 'vue'
import { S, ensureOpen, toast, askConfirm } from '../../../store'
import {
  REDIS_TYPES, CREATE_TYPES, DB_OPTIONS,
  txt, fmtErr, rawErr, normalizeDbValue, parseTreeDbValue, dbLabel, patternOf,
  ttlNumberStrict, ttlNumberOrMinus1, linesOf, cmdOf,
  parseKeyData, buildCreateDraft, createWriteOps, saveWriteOps,
  fetchKeys, fetchKey, writeKey, openDerivedRedis, disconnectSession, copyText
} from './redis/redisApi'
import { redisPendingState, takeRedisPending } from './redis/redisPending'

const props = defineProps({ tab: Object, conn: { type: Object, default: null } })

const isRedis = computed(function () {
  const c = props.conn
  if (!c || !c.id) return false
  const k = String(c.db || c.kind || '').toLowerCase()
  return k === 'redis'
})

const baseDb = computed(function () {
  return normalizeDbValue(props.conn && props.conn.dbname)
})

const st = reactive({
  db: '0',
  ty: '',
  q: '',
  keys: [],
  keysLoading: false,
  keysError: '',
  keysDone: true,
  cursor: '0',
  keysLoadingMore: false,
  keysMoreError: '',
  showAll: false,
  key: '',
  data: null,
  dataLoading: false,
  creating: false,
  busy: false,
  busyAction: '',
  actionError: '',
  renameTo: ''
})

const create = reactive({
  name: '',
  ty: 'string',
  ttl: '-1',
  raw: '',
  error: ''
})

const searchText = ref('')

let alive = false
let seqKeys = 0
let seqKey = 0
let connGen = 0
let searchTimer = null
const derived = new Map()

function resetCreate() {
  create.name = ''
  create.ty = 'string'
  create.ttl = '-1'
  create.raw = ''
  create.error = ''
}

function cleanupDerived() {
  derived.forEach(function (slot) {
    if (slot && slot.cid) {
      const cid = slot.cid
      slot.cid = ''
      disconnectSession(cid).catch(function () {})
    }
  })
  derived.clear()
}

/* ---------- 对象树同步（参考页 syncRedisTree 等价：仅更新已加载的键分组） ---------- */
function currentTreeGroup() {
  const connId = props.conn && props.conn.id
  if (!connId) return null
  const conn = (S.connections || []).find(function (c) { return c && c.id === connId })
  if (!conn || !Array.isArray(conn.children)) return null
  const dbNode = conn.children.find(function (n) {
    return n && n.type === 'db' && parseTreeDbValue(n.name) === st.db
  })
  if (!dbNode) return null
  let grp = (dbNode.children || []).find(function (n) {
    return n && n.type === 'group' && /^键/.test(String(n.name || ''))
  })
  if (!grp && dbNode._loaded) {
    grp = { type: 'group', name: '键', count: 0, open: false, children: [] }
    if (!Array.isArray(dbNode.children)) dbNode.children = []
    dbNode.children.push(grp)
  }
  if (grp && !Array.isArray(grp.children)) grp.children = []
  return grp
}
function syncTreeReplace(keys) {
  const grp = currentTreeGroup()
  if (!grp) return
  grp.children = keys.map(function (k) { return { type: 'key', name: k.key } })
  grp.count = grp.children.length
}
function syncTreeAdd(key) {
  const grp = currentTreeGroup()
  if (!grp || !key) return
  if (!grp.children.some(function (n) { return n && n.name === key })) {
    grp.children.push({ type: 'key', name: key })
    grp.count = grp.children.length
  }
}
function syncTreeRemove(key) {
  const grp = currentTreeGroup()
  if (!grp || !key) return
  grp.children = grp.children.filter(function (n) { return !n || n.name !== key })
  grp.count = grp.children.length
}
function syncTreeRename(oldKey, newKey) {
  const grp = currentTreeGroup()
  if (!grp || !newKey) return
  const hit = grp.children.find(function (n) { return n && n.name === oldKey })
  if (hit) hit.name = newKey
  else if (!grp.children.some(function (n) { return n && n.name === newKey })) {
    grp.children.push({ type: 'key', name: newKey })
    grp.count = grp.children.length
  }
  if (S.treeSel === (props.conn && props.conn.id) + '|key|' + oldKey) {
    S.treeSel = (props.conn && props.conn.id) + '|key|' + newKey
  }
}

function resetState() {
  ++connGen
  ++seqKeys
  ++seqKey
  if (searchTimer) { clearTimeout(searchTimer); searchTimer = null }
  cleanupDerived()
  st.db = baseDb.value
  st.ty = ''
  st.q = ''
  searchText.value = ''
  st.keys = []
  st.keysLoading = false
  st.keysError = ''
  st.keysDone = true
  st.cursor = '0'
  st.keysLoadingMore = false
  st.keysMoreError = ''
  st.showAll = false
  st.key = ''
  st.data = null
  st.dataLoading = false
  st.creating = false
  st.busy = false
  st.busyAction = ''
  st.actionError = ''
  st.renameTo = ''
  resetCreate()
}

/* ---------- 连接 / db 会话 ---------- */
async function getCid(db) {
  const want = normalizeDbValue(db)
  if (!props.conn) throw new Error('未选择 Redis 连接')
  if (want === baseDb.value) {
    const cid = await ensureOpen(props.conn)
    if (!cid) throw new Error('打开连接失败')
    return cid
  }
  const gen = connGen
  let slot = derived.get(want)
  if (!slot) {
    slot = { cid: '', opening: null }
    derived.set(want, slot)
  }
  if (slot.cid) return slot.cid
  if (slot.opening) return slot.opening
  const conn = props.conn
  slot.opening = (async function () {
    const j = await openDerivedRedis(conn, want)
    if (!alive || gen !== connGen || derived.get(want) !== slot) {
      if (j && j.ok && j.connection_id) disconnectSession(j.connection_id).catch(function () {})
      throw new Error('会话已切换')
    }
    if (!j || !j.ok || !j.connection_id) {
      throw new Error(rawErr(j, '切换 Redis 库失败'))
    }
    slot.cid = j.connection_id
    slot.opening = null
    return j.connection_id
  })()
  try {
    return await slot.opening
  } catch (e) {
    slot.opening = null
    throw e
  }
}

async function writeSeq(cid, ops) {
  const out = []
  for (let i = 0; i < ops.length; i++) {
    const j = await writeKey(cid, ops[i])
    if (!j || !j.ok) throw new Error(rawErr(j, '写入失败'))
    out.push(j)
  }
  return out
}

/* ---------- 键列表 ---------- */
function normalizeKeys(rows) {
  return (Array.isArray(rows) ? rows : []).map(function (k) {
    const ttlRaw = k && k.ttl
    const ttl = (typeof ttlRaw === 'number') ? Math.trunc(ttlRaw)
      : (Number.isFinite(parseInt(ttlRaw, 10)) ? parseInt(ttlRaw, 10) : -1)
    return {
      key: txt(k && k.key),
      type: txt(k && k.type),
      ttl: ttl
    }
  }).filter(function (k) { return k.key !== '' })
}

async function loadKeys(selectKey) {
  if (!isRedis.value) return
  const my = ++seqKeys
  const db = st.db
  st.keysLoading = true
  st.keysDone = true
  st.keysError = ''
  st.keysMoreError = ''
  st.keysLoadingMore = false
  try {
    const cid = await getCid(db)
    if (!alive || my !== seqKeys || st.db !== db) return
    const j = await fetchKeys(cid, {
      pattern: patternOf(st.q),
      type: st.ty,
      count: 200,
      cursor: '0'
    })
    if (!alive || my !== seqKeys || st.db !== db) return
    if (!j || !j.ok) throw new Error(rawErr(j, '读取键列表失败'))
    st.keys = normalizeKeys(j.keys)
    st.cursor = txt(j.cursor) || '0'
    st.keysDone = j.done !== false
    st.keysLoading = false
    if (!st.q && !st.ty && st.keysDone) syncTreeReplace(st.keys)
    if (selectKey !== undefined) {
      st.key = txt(selectKey)
      st.data = null
      st.dataLoading = false
      st.creating = false
      st.actionError = ''
      st.renameTo = ''
      if (selectKey) await openKey(selectKey)
    } else {
      const exists = st.keys.some(function (k) { return k.key === st.key })
      if (st.key && !exists) {
        st.key = ''
        st.data = null
        st.dataLoading = false
        st.actionError = ''
      }
      if (!st.creating && !st.key && st.keys.length) {
        await openKey(st.keys[0].key)
      }
    }
  } catch (e) {
    if (!alive || my !== seqKeys) return
    st.keysLoading = false
    st.keysError = fmtErr(e)
  }
}

async function loadMoreKeys() {
  if (!isRedis.value || st.keysLoading || st.keysLoadingMore || st.keysDone) return
  const my = seqKeys
  const db = st.db
  const pat = patternOf(st.q)
  const ty = st.ty
  const cursor = st.cursor || '0'
  st.keysLoadingMore = true
  st.keysMoreError = ''
  try {
    const cid = await getCid(db)
    if (!alive || my !== seqKeys || st.db !== db) return
    const j = await fetchKeys(cid, { pattern: pat, type: ty, count: 200, cursor: cursor })
    if (!alive || my !== seqKeys || st.db !== db || patternOf(st.q) !== pat || st.ty !== ty) return
    if (!j || !j.ok) throw new Error(rawErr(j, 'SCAN 下一批失败'))
    const seen = new Set(st.keys.map(function (k) { return k.key }))
    const add = normalizeKeys(j.keys).filter(function (k) {
      if (seen.has(k.key)) return false
      seen.add(k.key)
      return true
    })
    st.keys = st.keys.concat(add)
    st.cursor = txt(j.cursor) || '0'
    st.keysDone = j.done !== false
    if (!st.q && !st.ty && st.keysDone) syncTreeReplace(st.keys)
  } catch (e) {
    if (!alive || my !== seqKeys) return
    st.keysMoreError = fmtErr(e)
    toast('SCAN 下一批失败：' + st.keysMoreError, 'i-x')
  } finally {
    if (alive && my === seqKeys && st.db === db && patternOf(st.q) === pat && st.ty === ty) {
      st.keysLoadingMore = false
    }
  }
}

function reloadKeys() {
  if (!isRedis.value) return
  if (st.key && !st.creating) loadKeys(st.key)
  else loadKeys()
}

function onSearchInput(e) {
  searchText.value = e.target.value
  st.q = searchText.value
  st.keysMoreError = ''
  st.keysLoadingMore = false
  if (searchTimer) clearTimeout(searchTimer)
  searchTimer = setTimeout(function () {
    searchTimer = null
    if (!alive) return
    loadKeys()
  }, 350)
}

function onTypeChange(val) {
  if (st.ty === (val || '')) return
  st.ty = val || ''
  st.keysMoreError = ''
  st.keysLoadingMore = false
  loadKeys()
}

function onDbChange(val) {
  const db = normalizeDbValue(val)
  if (db === st.db) return
  ++seqKeys
  ++seqKey
  st.db = db
  st.keys = []
  st.keysDone = true
  st.cursor = '0'
  st.keysLoadingMore = false
  st.keysError = ''
  st.keysMoreError = ''
  st.key = ''
  st.data = null
  st.dataLoading = false
  st.creating = false
  st.showAll = false
  st.actionError = ''
  st.renameTo = ''
  resetCreate()
  loadKeys()
}

/* ---------- 单个键读取 / 编辑 ---------- */
async function openKey(k) {
  const key = txt(k)
  if (!key) return
  const my = ++seqKey
  const db = st.db
  st.key = key
  st.creating = false
  st.data = null
  st.dataLoading = true
  st.actionError = ''
  st.renameTo = ''
  try {
    const cid = await getCid(db)
    if (!alive || my !== seqKey || st.db !== db || st.key !== key) return
    const j = await fetchKey(cid, key, 1000)
    if (!alive || my !== seqKey || st.db !== db || st.key !== key) return
    if (!j || !j.ok) throw new Error(rawErr(j, '读取键失败'))
    const d = parseKeyData(j, key)
    st.data = d
    st.renameTo = key
    st.dataLoading = false
  } catch (e) {
    if (!alive || my !== seqKey || st.key !== key) return
    st.dataLoading = false
    st.data = {
      k: key,
      ty: '',
      ttl: -1,
      exists: false,
      total: 0,
      truncated: false,
      v: [],
      error: fmtErr(e)
    }
  }
}

function openCreate() {
  if (st.busy) return
  resetCreate()
  st.creating = true
  st.actionError = ''
}

function cancelCreate() {
  if (st.busy) return
  st.creating = false
  create.error = ''
  if (!st.key && st.keys.length && !st.dataLoading) {
    openKey(st.keys[0].key)
  } else if (st.key && !st.data && !st.dataLoading) {
    openKey(st.key)
  }
}

function onCreateTypeChange(val) {
  create.ty = val || 'string'
  create.error = ''
  if (create.ty === 'hash') create.raw = 'name=uvcat\ntheme=dark'
  else if (create.ty === 'zset') create.raw = 'user:1:99\nuser:2:42'
  else if (create.ty === 'list' || create.ty === 'set') create.raw = 'item1\nitem2'
  else create.raw = ''
}

async function submitCreate() {
  if (st.busy) return
  const k = String(create.name || '').trim()
  if (!k) {
    create.error = '请输入键名'
    toast('请输入键名', 'i-x')
    return
  }
  const ty = create.ty || 'string'
  const ttlNum = ttlNumberOrMinus1(create.ttl)
  if (String(create.ttl || '').trim() !== '' && !Number.isFinite(ttlNumberStrict(create.ttl))) {
    create.error = 'TTL 必须为整数（秒，-1 无过期）'
    return
  }
  if (ttlNum < -1) {
    create.error = 'TTL 不能小于 -1'
    return
  }
  const lines = linesOf(create.raw)
  if (ty !== 'string' && !lines.length) {
    create.error = '请至少输入一行初始值'
    return
  }
  if (ty === 'hash') {
    for (let i = 0; i < lines.length; i++) {
      const idx = lines[i].indexOf('=')
      if (idx <= 0) {
        create.error = 'hash 每行格式为 field=value（字段名不能为空）'
        return
      }
    }
  }
  if (ty === 'zset') {
    for (let i = 0; i < lines.length; i++) {
      const idx = lines[i].lastIndexOf(':')
      if (idx <= 0) {
        create.error = 'zset 每行格式为 member:score（成员名不能为空）'
        return
      }
    }
  }
  if (st.keys.some(function (x) { return x.key === k })) {
    create.error = '键已存在：' + k
    toast('键已存在：' + k, 'i-x')
    return
  }
  st.busy = true
  st.busyAction = 'create'
  create.error = ''
  const db = st.db
  try {
    const cid = await getCid(db)
    if (!alive || st.db !== db) return
    // 真实重名校验：SCAN 可能只拿到首批键，再直接查询该键是否存在
    const ex = await fetchKey(cid, k, 1)
    if (!alive || st.db !== db) return
    if (!ex || !ex.ok) throw new Error(rawErr(ex, '检查键是否存在失败'))
    if (ex.exists === true) {
      create.error = '键已存在：' + k
      toast('键已存在：' + k, 'i-x')
      return
    }
    const draft = buildCreateDraft(k, ty, ttlNum, create.raw)
    const ops = createWriteOps(draft, ttlNum)
    if (!ops.length) throw new Error('没有需要写入的内容')
    await writeSeq(cid, ops)
    if (!alive) return
    toast('已创建键 ' + k + '（' + ty + '）')
    st.creating = false
    st.showAll = true
    syncTreeAdd(k)
    await loadKeys(k)
  } catch (e) {
    if (!alive) return
    create.error = fmtErr(e)
    toast('创建失败：' + create.error, 'i-x')
  } finally {
    if (alive) {
      st.busy = false
      st.busyAction = ''
    }
  }
}

function addRow() {
  const d = st.data
  if (!d || (d.ty !== 'hash' && d.ty !== 'zset')) return
  d.v.push(['', d.ty === 'zset' ? '0' : ''])
}
function removeRow(i) {
  const d = st.data
  if (!d || (d.ty !== 'hash' && d.ty !== 'zset')) return
  d.v.splice(i, 1)
}
function addItem() {
  const d = st.data
  if (!d || (d.ty !== 'list' && d.ty !== 'set')) return
  d.v.push('')
}
function removeItem(i) {
  const d = st.data
  if (!d || (d.ty !== 'list' && d.ty !== 'set')) return
  d.v.splice(i, 1)
}

async function saveKey() {
  if (!st.data || st.data.error || !st.data.exists || st.busy) return
  const d = st.data
  if (d.ty === 'stream') {
    st.actionError = 'Stream 条目只读，不支持保存'
    return
  }
  if (d.truncated) {
    st.actionError = '数据已截断（仅加载 ' + (Array.isArray(d.v) ? d.v.length : 0) + ' / 共 ' + d.total + ' 条），为避免覆盖未加载数据已禁止整体保存'
    return
  }
  const ttlRaw = (typeof d.ttl === 'string') ? d.ttl.trim() : (d.ttl == null ? '' : String(d.ttl))
  let ttlNum = -1
  if (ttlRaw !== '') {
    ttlNum = ttlNumberStrict(ttlRaw)
    if (Number.isNaN(ttlNum) || ttlNum < -1) {
      st.actionError = 'TTL 必须为整数（秒，-1 无过期）'
      toast('TTL 必须为整数（秒，-1 无过期）', 'i-x')
      return
    }
  }
  const ops = saveWriteOps(d, ttlNum)
  if (!ops.length) {
    st.actionError = '没有需要保存的内容'
    return
  }
  const db = st.db
  const k = d.k
  const ty = d.ty
  const verb = saveVerb.value
  const rebuild = ty === 'hash' || ty === 'list' || ty === 'set' || ty === 'zset'
  const yes = await askConfirm({
    action: '覆盖保存键 ' + k + '（' + verb + '）',
    title: '确认覆盖保存键？',
    target: dbLabel(db) + ' · ' + k,
    msg: rebuild
      ? '保存会先 DEL 再按当前编辑内容重建该 ' + ty + ' 键（' + verb + '），原有字段/元素将被覆盖，不可恢复。'
      : 'SET 会用当前编辑值覆盖该键原有内容（TTL ' + (ttlNum >= 0 ? ttlNum + 's' : '-1') + '），不可恢复。',
    okText: '确认保存',
    danger: true
  })
  if (!yes || !alive || st.busy) return
  st.busy = true
  st.busyAction = 'save'
  st.actionError = ''
  try {
    const cid = await getCid(db)
    await writeSeq(cid, ops)
    if (!alive || st.db !== db) return
    toast('已保存键 ' + k + '（' + ty + (ttlNum >= 0 ? ' · TTL ' + ttlNum + 's' : '') + '）')
    await loadKeys(k)
  } catch (e) {
    if (!alive) return
    st.actionError = fmtErr(e)
    toast('保存失败：' + st.actionError, 'i-x')
  } finally {
    if (alive) {
      st.busy = false
      st.busyAction = ''
    }
  }
}

async function setTtl() {
  if (!st.data || st.data.error || !st.data.exists || st.busy) return
  const n = ttlNumberStrict(st.data.ttl)
  if (Number.isNaN(n) || n < 1) {
    st.actionError = 'TTL 必须为正整数（秒）'
    return
  }
  st.busy = true
  st.busyAction = 'ttl'
  st.actionError = ''
  const db = st.db
  const k = st.data.k
  try {
    const cid = await getCid(db)
    const res = await writeSeq(cid, [{ op: 'expire', key: k, ttl: n }])
    if (!alive) return
    if (res[0] && res[0].result === 0) throw new Error('键不存在或已过期，EXPIRE 未生效')
    toast('已设置 TTL：EXPIRE ' + k + ' ' + n)
    await loadKeys(k)
  } catch (e) {
    if (!alive) return
    st.actionError = fmtErr(e)
    toast('设置 TTL 失败：' + st.actionError, 'i-x')
  } finally {
    if (alive) {
      st.busy = false
      st.busyAction = ''
    }
  }
}

async function persistKey() {
  if (!st.data || st.data.error || !st.data.exists || st.busy) return
  st.busy = true
  st.busyAction = 'persist'
  st.actionError = ''
  const db = st.db
  const k = st.data.k
  try {
    const cid = await getCid(db)
    const res = await writeSeq(cid, [{ op: 'persist', key: k }])
    if (!alive) return
    const changed = res[0] && res[0].result === 1
    toast(changed ? '已清除过期：PERSIST ' + k : '键未设置过期（PERSIST ' + k + ' = 0）', changed ? 'i-check' : 'i-info')
    await loadKeys(k)
  } catch (e) {
    if (!alive) return
    st.actionError = fmtErr(e)
    toast('清除过期失败：' + st.actionError, 'i-x')
  } finally {
    if (alive) {
      st.busy = false
      st.busyAction = ''
    }
  }
}

async function renameKey() {
  if (!st.data || st.data.error || !st.data.exists || st.busy) return
  const old = st.data.k
  const nv = String(st.renameTo || '').trim()
  if (!nv || nv === old) return
  if (st.keys.some(function (k) { return k.key === nv })) {
    st.actionError = '键已存在：' + nv
    toast('键已存在：' + nv, 'i-x')
    return
  }
  st.busy = true
  st.busyAction = 'rename'
  st.actionError = ''
  const db = st.db
  try {
    const cid = await getCid(db)
    const res = await writeSeq(cid, [{ op: 'rename', key: old, new_key: nv, nx: true }])
    if (!alive) return
    if (res[0] && res[0].result === 0) throw new Error('键已存在：' + nv)
    toast('已重命名 ' + old + ' → ' + nv)
    st.key = nv
    syncTreeRename(old, nv)
    await loadKeys(nv)
  } catch (e) {
    if (!alive) return
    st.actionError = fmtErr(e)
    toast('重命名失败：' + st.actionError, 'i-x')
  } finally {
    if (alive) {
      st.busy = false
      st.busyAction = ''
    }
  }
}

async function deleteKey() {
  if (!st.data || st.data.error || !st.data.exists || st.busy) return
  const d = st.data
  const db = st.db
  const yes = await askConfirm({
    action: '删除键 DEL ' + d.k,
    title: '确认删除键？',
    target: dbLabel(db) + ' · ' + d.k,
    msg: 'DEL 会立即删除该键及其值（内存占用释放），不可恢复。',
    okText: '确认删除',
    danger: true
  })
  if (!yes || !alive) return
  st.busy = true
  st.busyAction = 'delete'
  st.actionError = ''
  try {
    const cid = await getCid(db)
    await writeSeq(cid, [{ op: 'del', key: d.k }])
    if (!alive) return
    toast('已删除键 ' + d.k, 'i-x')
    syncTreeRemove(d.k)
    st.key = ''
    st.data = null
    st.dataLoading = false
    st.renameTo = ''
    await loadKeys()
  } catch (e) {
    if (!alive) return
    st.actionError = fmtErr(e)
    toast('删除失败：' + st.actionError, 'i-x')
  } finally {
    if (alive) {
      st.busy = false
      st.busyAction = ''
    }
  }
}

async function copyCommand(text) {
  if (!text) return
  const ok = await copyText(text)
  if (ok) toast('已复制命令', 'i-copy')
  else toast('复制失败（浏览器不允许写入剪贴板）', 'i-x')
}

/* ---------- 计算属性 ---------- */
const shownKeys = computed(function () {
  return st.showAll ? st.keys : st.keys.slice(0, 20)
})

const connSummary = computed(function () {
  const c = props.conn
  if (!c) return ''
  const host = txt(c.host) || '127.0.0.1'
  const port = c.port ? ':' + c.port : ''
  const name = txt(c.name) || txt(c.id)
  return name ? name + ' · ' + host + port : host + port
})

const headerName = computed(function () {
  if (st.creating) return '新建键'
  return st.key || '未选择键'
})

const displayTtl = computed(function () {
  if (!st.data || st.data.error || !st.data.exists) return -1
  return ttlNumberOrMinus1(st.data.ttl)
})

const headerMeta = computed(function () {
  if (st.creating) return dbLabel(st.db) + ' · SET / HSET / RPUSH / SADD / ZADD'
  if (st.data && !st.data.error && st.data.exists) {
    const n = displayTtl.value
    return 'type=' + st.data.ty + ' · TTL=' + (n >= 0 ? n + 's' : '-1')
  }
  return ''
})

const cmdPreview = computed(function () {
  if (!st.data || st.data.error || !st.data.exists) return ''
  return cmdOf(st.data)
})

const saveVerb = computed(function () {
  const ty = st.data ? st.data.ty : ''
  if (ty === 'string') return 'SET'
  if (ty === 'hash') return 'HSET'
  if (ty === 'list') return 'RPUSH'
  if (ty === 'set') return 'SADD'
  if (ty === 'zset') return 'ZADD'
  if (ty === 'stream') return 'XADD'
  return 'SET'
})

const saveDisabled = computed(function () {
  return st.busy || !st.data || st.data.ty === 'stream' || !!st.data.truncated
})

const createDraft = computed(function () {
  return buildCreateDraft(String(create.name || '').trim(), create.ty || 'string', create.ttl, create.raw)
})

const createPreview = computed(function () {
  return cmdOf(createDraft.value)
})

const createValueLabel = computed(function () {
  const ty = create.ty
  if (ty === 'hash') return '键值对（每行 field=value）'
  if (ty === 'zset') return '成员分数（每行 member:score）'
  if (ty === 'list') return '元素（每行一个）'
  if (ty === 'set') return '成员（每行一个）'
  return '值（string）'
})

/* ---------- 生命周期与联动 ---------- */
function initPage() {
  if (!isRedis.value) return
  const p = takeRedisPending(props.conn && props.conn.id)
  let db = baseDb.value
  try {
    if (S.treeCurDb && props.conn && S.treeCurDb.connId === props.conn.id && S.treeCurDb.name) {
      const parsed = parseTreeDbValue(S.treeCurDb.name)
      if (parsed !== '' && parsed !== null && parsed !== undefined) db = parsed
    }
  } catch (e) {}
  if (p && p.db) {
    const parsed = parseTreeDbValue(p.db)
    if (parsed !== '') db = parsed
  }
  st.db = normalizeDbValue(db)
  if (p && p.key) loadKeys(p.key)
  else loadKeys()
}

watch(function () { return redisPendingState.token }, function () {
  if (!alive || !isRedis.value) return
  const p = takeRedisPending(props.conn && props.conn.id)
  if (!p) return
  if (p.db) {
    const db = parseTreeDbValue(p.db)
    if (db !== '' && db !== st.db) {
      ++seqKeys
      ++seqKey
      st.db = db
      st.keys = []
      st.keysDone = true
      st.keysError = ''
      st.key = ''
      st.data = null
      st.dataLoading = false
      st.creating = false
      st.showAll = false
      st.actionError = ''
      st.renameTo = ''
      resetCreate()
    }
  }
  if (p.key) loadKeys(p.key)
  else loadKeys()
})

watch(function () {
  const c = props.conn
  return [c && c.id ? c.id : '', c && c.db ? c.db : '', c && c.dbname ? c.dbname : '']
}, function (n, o) {
  if (!alive) return
  if (o && n && n[0] === o[0] && n[1] === o[1] && n[2] === o[2]) return
  resetState()
  initPage()
})

onMounted(function () {
  alive = true
  resetState()
  initPage()
})

onBeforeUnmount(function () {
  alive = false
  ++connGen
  ++seqKeys
  ++seqKey
  if (searchTimer) { clearTimeout(searchTimer); searchTimer = null }
  cleanupDerived()
})
</script>

<template>
  <div class="pane active rd-wrap" role="tabpanel" :data-tab="tab && tab.id">
    <div class="pane-body">
      <div v-if="!isRedis" id="rdWrap">
        <div class="card">
          <div class="card-h">
            <svg class="ic" aria-hidden="true"><use href="#i-db" /></svg>Redis 工作台
            <span class="spacer"></span><span class="badge r">未选择 Redis 连接</span>
          </div>
          <div class="card-b">
            <div class="empty" style="padding:28px 12px">
              <svg class="ic" aria-hidden="true"><use href="#i-db" /></svg>
              <b>当前连接不是 Redis</b>
              <span>请在对象树中点击一个 Redis 连接后再打开「Redis 工作台」。</span>
            </div>
          </div>
        </div>
      </div>

      <template v-else>
        <div id="rdWrap">
        <div class="card rd-top">
          <div class="card-b rd-toolbar">
            <svg class="ic" aria-hidden="true"><use href="#i-db" /></svg>
            <b class="rd-title">Redis 工作台</b>
            <span class="muted rd-conn-sum" :title="connSummary">{{ connSummary }}</span>
            <label class="field rd-db-field">库
              <select class="inp rd-db-sel" id="rdDb" :value="st.db" :disabled="st.busy" @change="onDbChange($event.target.value)">
                <option v-for="d in DB_OPTIONS" :key="d" :value="d">db{{ d }}</option>
              </select>
            </label>
            <input class="inp rd-q" id="rdQ" placeholder="match 模式，例如 session:*"
                   :value="searchText" spellcheck="false" autocomplete="off"
                   @input="onSearchInput">
            <select class="inp rd-ty" id="rdTy" :value="st.ty" @change="onTypeChange($event.target.value)">
              <option value="">全部类型</option>
              <option v-for="t in REDIS_TYPES" :key="t" :value="t">{{ t }}</option>
            </select>
            <span class="spacer"></span>
            <span class="muted rd-scan-info">SCAN 首批 20 个 · {{ st.keysDone ? ('匹配 ' + st.keys.length + ' 个') : ('已加载 ' + st.keys.length + ' 个（可继续 SCAN）') }}</span>
            <button class="btn ghost" id="rdReload" type="button" :disabled="st.keysLoading || st.busy" @click="reloadKeys">
              <svg class="ic" aria-hidden="true"><use href="#i-refresh" /></svg>刷新
            </button>
            <button class="btn run" id="rdAddKey" type="button" :disabled="st.busy" @click="openCreate">
              <svg class="ic" aria-hidden="true"><use href="#i-plus-tab" /></svg>新建键
            </button>
          </div>
        </div>

        <div class="split3">
          <div class="card rd-list-card">
            <div class="card-h">
              <svg class="ic" aria-hidden="true"><use href="#i-db" /></svg>键列表
              <span class="muted">db{{ st.db }} · {{ shownKeys.length }} / {{ st.keys.length }}</span>
            </div>
            <div class="card-b">
              <div id="rdList">
                <div v-if="st.keysLoading && !st.keys.length" class="muted rd-msg">正在读取键列表…</div>
                <div v-else-if="st.keysError" class="rd-err">读取键列表失败：{{ st.keysError }}</div>
                <div v-else-if="!st.keys.length" class="muted rd-msg">没有匹配的键</div>
                <template v-else>
                  <button v-for="k in shownKeys" :key="k.key" type="button" class="mod-btn rd-key-btn"
                          :class="{ active: !st.creating && k.key === st.key }" :data-k="k.key"
                          :title="k.key" @click="openKey(k.key)">
                    <span class="mono rd-key-name">{{ k.key }}</span>
                    <span class="badge y rd-key-type">{{ k.type }}</span>
                    <span class="muted mono rd-key-ttl">{{ k.ttl >= 0 ? 'TTL ' + k.ttl + 's' : '无过期' }}</span>
                  </button>
                </template>
              </div>
              <div v-if="!st.keysError" class="rd-list-more">
                <button v-if="st.keys.length > 20" class="btn ghost" id="rdMore"
                        type="button" @click="st.showAll = !st.showAll">
                  {{ st.showAll ? '收起（只显示前 20 个）' : '显示更多（还有 ' + (st.keys.length - 20) + ' 个）' }}
                </button>
                <button v-if="!st.keysDone && !st.keysLoading" class="btn ghost" id="rdScanMore"
                        type="button" :disabled="st.keysLoadingMore || st.busy" @click="loadMoreKeys">
                  <svg class="ic" aria-hidden="true"><use href="#i-refresh" /></svg>{{ st.keysLoadingMore ? 'SCAN 中…' : 'SCAN 下一批' }}
                </button>
              </div>
              <div v-if="st.keysMoreError" class="rd-err">继续 SCAN 失败：{{ st.keysMoreError }}</div>
            </div>
          </div>

          <div class="card rd-edit-card">
            <div class="card-h">
              <svg class="ic" aria-hidden="true"><use href="#i-edit" /></svg>
              <span class="mono" id="rdKeyName">{{ headerName }}</span>
              <span class="spacer"></span>
              <span class="muted" id="rdMeta">{{ headerMeta }}</span>
            </div>
            <div class="card-b" id="rdEdit">
              <!-- 新建键 -->
              <template v-if="st.creating">
                <div class="du-sec-t">新建键（{{ dbLabel(st.db) }}）</div>
                <div class="bk-form rd-create-grid">
                  <label class="field">键名
                    <input class="inp mono" id="rdNewK" v-model="create.name" placeholder="例如 cache:order:1001"
                           spellcheck="false" autocomplete="off" @input="create.error = ''">
                  </label>
                  <label class="field">类型
                    <select class="inp" id="rdNewTy" :value="create.ty" @change="onCreateTypeChange($event.target.value)">
                      <option v-for="t in CREATE_TYPES" :key="t" :value="t">{{ t }}</option>
                    </select>
                  </label>
                  <label class="field">TTL（秒，-1 无过期）
                    <input class="inp mono" id="rdNewTtl" v-model="create.ttl" @input="create.error = ''">
                  </label>
                </div>
                <label class="field" style="margin-top:8px">
                  <span id="rdNewVLbl">{{ createValueLabel }}</span>
                  <textarea class="inp mono rd-textarea" id="rdNewV" rows="4" v-model="create.raw"
                            spellcheck="false" placeholder="直接输入字符串值"
                            @input="create.error = ''"></textarea>
                </label>
                <div class="du-sec-t" style="margin-top:10px">命令预览</div>
                <pre class="rd-cmd mono" id="rdNewCmd">{{ createPreview }}</pre>
                <div class="bk-actions">
                  <button class="btn run" id="rdCreateGo" type="button" :disabled="st.busy" @click="submitCreate">
                    <svg class="ic" aria-hidden="true"><use href="#i-check" /></svg>{{ st.busyAction === 'create' ? '创建中…' : '创建键' }}
                  </button>
                  <button class="btn ghost" id="rdCreateCancel" type="button" :disabled="st.busy" @click="cancelCreate">取消</button>
                </div>
                <div v-if="create.error" class="rd-err" id="rdCreateError">{{ create.error }}</div>
                <div class="muted rd-hint" style="font-size:11.5px;margin-top:6px">hash 每行 "field=value"；list / set 每行一个元素；zset 每行 "member:score"。</div>
              </template>

              <!-- 未选择键 -->
              <template v-else-if="!st.key">
                <div class="muted rd-msg">在左侧选择一个键查看 / 修改键值，或点击「新建键」。</div>
              </template>

              <!-- 读取中 -->
              <template v-else-if="st.dataLoading">
                <div class="muted rd-msg">正在读取键 {{ st.key }} …</div>
              </template>

              <!-- 读取失败 -->
              <template v-else-if="st.data && st.data.error">
                <div class="rd-err">读取键失败：{{ st.data.error }}</div>
              </template>

              <!-- 键不存在 -->
              <template v-else-if="st.data && !st.data.exists">
                <div class="muted rd-msg">键不存在或已过期：{{ st.data.k }}（请刷新键列表后重新选择）</div>
              </template>

              <!-- 键编辑器 -->
              <template v-else-if="st.data">
                <!-- string -->
                <template v-if="st.data.ty === 'string'">
                  <label class="field">值（SET）
                    <textarea class="inp mono rd-textarea" id="rdVal" rows="5" v-model="st.data.v"
                              spellcheck="false" @input="st.actionError = ''"></textarea>
                  </label>
                </template>

                <!-- hash / zset -->
                <template v-else-if="st.data.ty === 'hash' || st.data.ty === 'zset'">
                  <div class="du-sec-t">{{ st.data.ty === 'hash' ? 'field / value（HSET）' : 'member / score（ZADD）' }}</div>
                  <div id="rdRows">
                    <div v-for="(r, i) in st.data.v" :key="i" class="rd-row" :data-i="i">
                      <input class="inp k mono" v-model="r[0]" :placeholder="st.data.ty === 'hash' ? 'field' : 'member'"
                             spellcheck="false" @input="st.actionError = ''">
                      <input class="inp mono" v-model="r[1]" :placeholder="st.data.ty === 'hash' ? 'value' : 'score'"
                             spellcheck="false" @input="st.actionError = ''">
                      <button class="btn ghost" type="button" title="删除该行" @click="removeRow(i)">
                        <svg class="ic" aria-hidden="true"><use href="#i-x" /></svg>
                      </button>
                    </div>
                  </div>
                  <button class="btn ghost" id="rdRowAdd" type="button" style="margin-top:4px" @click="addRow">
                    <svg class="ic" aria-hidden="true"><use href="#i-plus" /></svg>{{ st.data.ty === 'hash' ? '添加字段' : '添加成员' }}
                  </button>
                  <div v-if="st.data.truncated" class="rd-warn">已截断：仅加载前 {{ st.data.v.length }} / 共 {{ st.data.total }} 条，为避免覆盖未加载数据已禁止整体保存。</div>
                </template>

                <!-- list / set -->
                <template v-else-if="st.data.ty === 'list' || st.data.ty === 'set'">
                  <div class="du-sec-t">{{ st.data.ty === 'list' ? '元素（RPUSH / LSET）' : '成员（SADD）' }}</div>
                  <div id="rdRows">
                    <div v-for="(item, i) in st.data.v" :key="i" class="rd-row" :data-i="i">
                      <span class="muted mono rd-idx">{{ i }}</span>
                      <input class="inp mono" v-model="st.data.v[i]" spellcheck="false" @input="st.actionError = ''">
                      <button class="btn ghost" type="button" title="删除该行" @click="removeItem(i)">
                        <svg class="ic" aria-hidden="true"><use href="#i-x" /></svg>
                      </button>
                    </div>
                  </div>
                  <button class="btn ghost" id="rdRowAdd" type="button" style="margin-top:4px" @click="addItem">
                    <svg class="ic" aria-hidden="true"><use href="#i-plus" /></svg>添加元素
                  </button>
                  <div v-if="st.data.truncated" class="rd-warn">已截断：仅加载前 {{ st.data.v.length }} / 共 {{ st.data.total }} 条，为避免覆盖未加载数据已禁止整体保存。</div>
                </template>

                <!-- stream -->
                <template v-else-if="st.data.ty === 'stream'">
                  <div class="du-sec-t">Stream 条目（只读样例）</div>
                  <table class="mini rd-stream-table">
                    <thead><tr><th>id</th><th>fields</th></tr></thead>
                    <tbody>
                      <tr v-for="(r, i) in st.data.v" :key="i">
                        <td class="mono">{{ r.id }}</td>
                        <td class="mono">{{ r.text }}</td>
                      </tr>
                    </tbody>
                  </table>
                  <div v-if="!st.data.v.length" class="muted rd-msg">（空 Stream）</div>
                  <div v-if="st.data.truncated" class="rd-warn">已截断：仅加载前 {{ st.data.v.length }} / 共 {{ st.data.total }} 条。</div>
                </template>

                <template v-else>
                  <div class="muted">未知类型 {{ st.data.ty }}</div>
                </template>

                <!-- TTL -->
                <div class="rd-row rd-ttl-row" style="margin-top:10px">
                  <label class="field rd-ttl-field">TTL（秒，-1 无过期）
                    <input class="inp mono" id="rdTtl" v-model="st.data.ttl"
                           spellcheck="false" @input="st.actionError = ''" @keydown.enter.prevent="setTtl">
                  </label>
                  <button class="btn ghost" id="rdExpire" type="button" :disabled="st.busy" @click="setTtl">
                    <svg class="ic" aria-hidden="true"><use href="#i-check" /></svg>{{ st.busyAction === 'ttl' ? '设置中…' : '设置 TTL' }}
                  </button>
                  <button class="btn ghost" id="rdPersist" type="button" :disabled="st.busy" @click="persistKey">{{ st.busyAction === 'persist' ? '处理中…' : '清除过期 PERSIST' }}</button>
                </div>

                <!-- 重命名 -->
                <label v-if="st.data.ty !== 'stream'" class="field" style="margin-top:8px">重命名（RENAME）
                  <div class="rd-rename">
                    <input class="inp mono rd-rename-input" id="rdNewName" v-model="st.renameTo"
                           spellcheck="false" autocomplete="off" @input="st.actionError = ''">
                    <button class="btn ghost" id="rdRename" type="button" :disabled="st.busy" @click="renameKey">{{ st.busyAction === 'rename' ? '重命名中…' : '重命名' }}</button>
                  </div>
                </label>

                <!-- 命令预览 -->
                <div class="du-sec-t" style="margin-top:10px">命令预览</div>
                <pre class="rd-cmd mono" id="rdCmd">{{ cmdPreview }}</pre>

                <div class="bk-actions">
                  <button class="btn run" id="rdSave" type="button" :disabled="saveDisabled"
                          :title="st.data.ty === 'stream' ? 'Stream 条目只读，不支持保存' : (st.data.truncated ? '数据已截断，已禁止整体保存' : '')"
                          @click="saveKey">
                    <svg class="ic" aria-hidden="true"><use href="#i-check" /></svg>{{ st.busyAction === 'save' ? '保存中…' : '保存（' + saveVerb + '）' }}
                  </button>
                  <button class="btn ghost" id="rdCopyCmd" type="button" :disabled="st.busy" @click="copyCommand(cmdPreview)">
                    <svg class="ic" aria-hidden="true"><use href="#i-copy" /></svg>复制命令
                  </button>
                  <button class="btn ghost" id="rdDel" type="button" :disabled="st.busy" @click="deleteKey">
                    <svg class="ic" aria-hidden="true"><use href="#i-tr" /></svg>{{ st.busyAction === 'delete' ? '删除中…' : '删除键 DEL' }}
                  </button>
                </div>
                <div v-if="st.data.ty === 'stream'" class="muted" style="font-size:11.5px;margin-top:6px">Stream 条目只读，不支持保存修改。</div>
                <div v-if="st.actionError" class="rd-err" id="rdActionError">{{ st.actionError }}</div>
              </template>
            </div>
          </div>
        </div>
        </div>
      </template>
    </div>
  </div>
</template>

<style scoped>
.rd-wrap { min-width: 0; }
.rd-wrap .pane-body { min-width: 0; }
.rd-toolbar { display: flex; gap: 6px; align-items: center; flex-wrap: wrap; padding: 9px 12px; }
.rd-title { font-size: 12.5px; }
.rd-conn-sum { font-size: 11px; white-space: nowrap; overflow: hidden; text-overflow: ellipsis; max-width: 180px; }
.rd-db-field { flex-direction: row; align-items: center; gap: 6px; margin: 0; }
.rd-wrap #rdWrap { display: flex; flex-direction: column; gap: 10px; min-width: 0; }
.rd-db-sel { width: 120px; height: 28px; }
.rd-q { flex: 1 1 160px; min-width: 160px; height: 28px; }
.rd-ty { height: 28px; width: 110px; }
.rd-scan-info { font-size: 11.5px; }
.rd-wrap .split3 { min-width: 0; }
.rd-wrap .split3 > * { min-width: 0; }
.rd-wrap .card { min-width: 0; max-width: 100%; }
.rd-list-card .card-b, .rd-edit-card .card-b { min-width: 0; }
.rd-key-btn { width: 100%; margin-bottom: 3px; display: flex; gap: 6px; align-items: center; height: auto; min-height: 27px; padding: 3px 8px; }
.rd-key-name { flex: 1; min-width: 0; text-align: left; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
.rd-key-type { flex: none; }
.rd-key-ttl { font-size: 10px; white-space: nowrap; flex: none; }
.rd-msg { font-size: 12px; padding: 6px 2px; }
.rd-err { margin-top: 8px; padding: 8px 10px; border: 1px solid color-mix(in srgb, var(--danger) 40%, transparent); background: color-mix(in srgb, var(--danger) 10%, transparent); color: var(--danger); border-radius: var(--r-sm); font: 12px/1.55 var(--font-mono); white-space: pre-wrap; word-break: break-word; }
.rd-warn { margin-top: 8px; padding: 7px 9px; border: 1px solid color-mix(in srgb, var(--warn) 40%, transparent); background: color-mix(in srgb, var(--warn) 10%, transparent); color: var(--warn); border-radius: var(--r-sm); font-size: 11.5px; line-height: 1.55; white-space: pre-wrap; word-break: break-word; }
.rd-key-accent { color: var(--accent); }
.rd-textarea { width: 100%; box-sizing: border-box; height: auto !important; min-height: 120px; padding: 8px; resize: vertical; font: 12px/1.55 var(--font-mono); white-space: pre-wrap; }
.rd-wrap .rd-create-grid { grid-template-columns: 1fr 130px 120px; }
.rd-wrap .rd-create-grid .inp { width: 100%; height: 28px; box-sizing: border-box; min-width: 0; }
.rd-idx { width: 22px; font-size: 10.5px; flex: none; }
.rd-ttl-row { flex-wrap: wrap; }
.rd-ttl-field { flex: 0 0 120px; min-width: 0; }
.rd-ttl-field .inp { width: 100%; box-sizing: border-box; }
.rd-rename { display: flex; gap: 6px; align-items: center; }
.rd-rename-input { flex: 1; min-width: 0; }
.rd-stream-table { width: 100%; }
.rd-stream-table td { word-break: break-word; white-space: normal; vertical-align: top; }
.rd-stream-table td:first-child { width: 32%; word-break: break-all; }
.rd-hint { line-height: 1.55; }
.rd-list-more { display: flex; flex-wrap: wrap; gap: 6px; margin-top: 6px; }
.rd-list-more .btn { margin-top: 0; }

@media (max-width: 820px) {
  .rd-wrap .split3 { grid-template-columns: 1fr; }
  .rd-toolbar { padding: 9px 10px; gap: 6px; }
  .rd-toolbar > .spacer { display: none; }
  .rd-toolbar > .ic { order: 1; }
  .rd-title { order: 2; width: auto; flex: none; }
  .rd-conn-sum { display: none; }
  .rd-db-field { order: 3; flex: none; }
  .rd-db-sel { width: 74px; height: 32px; font-size: 13px; }
  .rd-ty { order: 4; flex: none; min-width: 0; width: 94px; height: 32px; font-size: 13px; }
  .rd-q { order: 5; flex: 1 1 100%; min-width: 0; width: 100%; height: 36px; font-size: 14px; }
  .rd-scan-info { order: 6; font-size: 11px; flex: 1 1 auto; }
  #rdReload { order: 7; }
  #rdAddKey { order: 8; }
  .rd-key-btn { min-height: 36px; height: auto; }
  .rd-list-card .card-b { max-height: 230px; overflow-y: auto; }
  .rd-ttl-field { flex: 1 1 100%; }
  .rd-rename { flex-wrap: wrap; }
  .rd-wrap .rd-create-grid { grid-template-columns: 1fr !important; }
  .rd-textarea { min-height: 130px; font-size: 13px; }
  .rd-wrap .btn { min-height: 34px; }
  .rd-stream-table td { padding: 5px 6px; }
}
</style>
