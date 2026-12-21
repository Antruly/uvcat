<script setup>
import { computed, watch } from 'vue'
import { S, activeTab, activeConn, connById, loadPreviewColumns, openDockMenuFor, startDrag, endDrag } from '../store'
import DbIcon from './DbIcon.vue'
import { TYPE_NAME } from '../dbicons'

const obj = computed(() => {
  const t = activeTab()
  if (t && t.type === 'table') {
    return { type: (t.kind === 'view' ? 'view' : (t.engine === 'mongo' ? 'collection' : 'table')), name: t.name, connId: t.connId, db: t.db || '', database: t.database || '' }
  }
  return S.previewObj
})
const conn = computed(() => {
  if (!obj.value) return null
  return (obj.value.connId && connById(obj.value.connId)) || activeConn()
})
const colKey = computed(() => conn.value && obj.value ? conn.value.id + '|' + (obj.value.database || '') + '|' + (obj.value.db || '') + '|' + obj.value.name : '')
const cols = computed(() => S.previewCols[colKey.value] || null)
const labelMap = { connection: '连接', db: '数据库', table: '表', collection: '集合', view: '视图', fn: '存储过程', tr: '触发器', ev: '事件', key: '键' }
const kind = computed(() => obj.value ? (labelMap[obj.value.type] || obj.value.type) : '')
const icon = computed(() => {
  const t = obj.value ? obj.value.type : ''
  return { connection: 'i-db', db: 'i-db', table: 'i-tb', collection: 'i-tb', view: 'i-vw', fn: 'i-fn', tr: 'i-tr', ev: 'i-ev', key: 'i-key' }[t] || 'i-tb'
})
const dbNode = computed(() => {
  if (!obj.value || !conn.value || obj.value.type !== 'db') return null
  return (conn.value.children || []).find(x => x.type === 'db' && x.name === obj.value.name) || null
})
const dbCounts = computed(() => {
  const out = {}
  if (dbNode.value) (dbNode.value.children || []).forEach(g => { if (g.type === 'group') out[g.name] = (g.children || []).length })
  return out
})
const pkCols = computed(() => (cols.value || []).filter(c => c.pk || String(c.key || '').toUpperCase() === 'PRI' || String(c.column_key || '').toUpperCase() === 'PRI').map(c => c.name))

function nodeCommentFor(conn, o) {
  if (!conn || !o) return ''
  const wantName = String(o.name || '')
  if (!wantName) return ''
  const wantDb = String(o.db || '')
  const wantDatabase = String(o.database || '')
  let best = ''
  const dbs = []
  ;(conn.children || []).forEach(x => {
    if (x && x.type === 'db') dbs.push(x)
    else if (x && x.type === 'group') (x.children || []).forEach(c => { if (c && c.type === 'db') dbs.push(c) })
  })
  dbs.forEach(d => {
    if (wantDatabase && d.database && String(d.database) !== wantDatabase) return
    if (wantDb && d.name !== wantDb && d.name !== 'dbo') return
    ;(d.children || []).forEach(g => {
      if (g && g.type === 'group') {
        ;(g.children || []).forEach(k => {
          if (k && k.name === wantName && (k.type === 'table' || k.type === 'view')) {
            const cmt = k.comment || k.remarks || k.description || ''
            if (cmt) best = String(cmt)
          }
        })
      }
    })
  })
  return best
}
const tableComment = computed(() => {
  const o = obj.value
  const c = conn.value
  if (!o || !c) return ''
  if (o.type === 'db') return (dbNode.value && (dbNode.value.comment || dbNode.value.remarks || dbNode.value.description)) || ''
  if (o.type !== 'table' && o.type !== 'view' && o.type !== 'collection') return ''
  return String(o.comment || o.remarks || o.description || nodeCommentFor(c, o) || '')
})

function needCols() {
  const o = obj.value
  if (!o || !conn.value) return
  if (o.type === 'table' || o.type === 'view') {
    if (!S.previewCols[colKey.value]) loadPreviewColumns(conn.value, o.db || '', o.name, o.database || '')
  }
}
watch(obj, needCols, { immediate: true })
function refresh() {
  const o = obj.value
  if (o && conn.value && (o.type === 'table' || o.type === 'view')) {
    delete S.previewCols[colKey.value]
    loadPreviewColumns(conn.value, o.db || '', o.name, o.database || '')
  }
}
</script>

<template>
  <section class="panel details" id="detailsPanel" data-panel="details" aria-label="预览" :class="{ hidden: S.layout.details === 'hidden', 'mob-active': S.mobOpen === 'details' }">
    <div class="panel-head" draggable="true" data-drag="details" @dragstart="startDrag('details', $event)" @dragend="endDrag">
      <span class="grip" title="拖拽停靠">⋮⋮</span>
      <span class="side-title">预览</span>
      <span class="spacer"></span>
      <button class="icon-btn" id="btnDetRefresh" title="刷新预览" @click="refresh"><svg class="ic" style="width:13px;height:13px"><use href="#i-refresh"/></svg></button>
      <button class="icon-btn dock-menu-btn" data-menu="details" title="停靠位置" @click.stop="openDockMenuFor('details', $event)"><svg class="ic" style="width:14px;height:14px"><use href="#i-chev"/></svg></button>
      <button class="mob-panel-close" title="关闭" @click="S.mobOpen = null">×</button>
    </div>
    <div class="panel-body">
      <div class="det-wrap" id="detWrap">
        <template v-if="!obj || !conn">
          <div class="det-empty">
            <svg class="ic" style="width:16px;height:16px;vertical-align:-3px"><use href="#i-plan"/></svg>
            <b>预览</b>在对象树里点击表、视图、存储过程、触发器、事件或数据库，或打开表 / 视图标签页后，这里实时显示它的详情：注释、行数、创建/更新时间、列结构、索引、定义 SQL 等。
          </div>
        </template>
        <template v-else>
          <div class="det-head">
            <span class="det-ico" :class="{ view: obj.type === 'view' }"><svg class="ic"><use :href="'#' + icon"/></svg></span>
            <div class="det-title">
              <div class="det-name">{{ obj.name }}</div>
              <div class="det-sub"><DbIcon :kind="conn.db" /><span>{{ conn.name }}<template v-if="obj.db && obj.db !== obj.name"> › {{ obj.db }}</template></span></div>
              <div class="det-tags">
                <span class="det-tag">{{ kind }}</span>
                <span v-if="obj.type === 'view' || obj.type === 'key'" class="det-tag">只读</span>
                <span v-else-if="obj.type === 'table' || obj.type === 'collection'" class="det-tag">可编辑</span>
                <span v-else-if="obj.type === 'db' || obj.type === 'connection'" class="det-tag">{{ TYPE_NAME[conn.db] || conn.db }}</span>
              </div>
            </div>
          </div>

          <div v-if="tableComment && (obj.type === 'table' || obj.type === 'view' || obj.type === 'collection')" class="det-table-comment" id="detTableComment">
            <div class="det-table-comment-h"><svg class="ic" style="width:12px;height:12px"><use href="#i-cat"/></svg>表注释</div>
            <div class="det-table-comment-b">{{ tableComment }}</div>
          </div>

          <template v-if="obj.type === 'connection'">
            <div class="det-sec"><svg class="ic" style="width:13px;height:13px"><use href="#i-cat"/></svg>基本信息</div>
            <dl class="det-kv">
              <dt>连接名</dt><dd class="mono">{{ obj.name }}</dd>
              <dt>引擎</dt><dd>{{ conn.label || TYPE_NAME[conn.db] }}</dd>
              <dt>主机</dt><dd class="mono">{{ conn.host || '—' }}</dd>
              <dt>端口</dt><dd class="mono">{{ conn.port || '—' }}</dd>
              <dt>用户名</dt><dd class="mono">{{ conn.user || '—' }}</dd>
              <dt>数据库</dt><dd class="mono">{{ conn.dbname || '—' }}</dd>
              <dt>状态</dt><dd><span class="badge g">已连接</span></dd>
              <dt>密码</dt><dd>{{ conn.has_password ? '已保存' : '未保存' }}</dd>
            </dl>
          </template>

          <template v-else-if="obj.type === 'db'">
            <div class="det-sec"><svg class="ic" style="width:13px;height:13px"><use href="#i-cat"/></svg>基本信息</div>
            <dl class="det-kv">
              <dt>数据库</dt><dd class="mono">{{ obj.name }}</dd>
              <dt>所属连接</dt><dd>{{ conn.name }}</dd>
              <dt>引擎</dt><dd>{{ conn.label || TYPE_NAME[conn.db] }}</dd>
              <dt>对象数</dt><dd><b>{{ dbCounts['表'] || dbCounts['集合'] || 0 }}</b> {{ dbCounts['集合'] != null ? '集合' : '表' }} · <b>{{ dbCounts['视图'] || 0 }}</b> 视图 · <b>{{ dbCounts['存储过程'] || 0 }}</b> 存储过程 · <b>{{ dbCounts['触发器'] || 0 }}</b> 触发器 · <b>{{ dbCounts['事件'] || 0 }}</b> 事件</dd>
              <dt>字符集</dt><dd>{{ conn.db === 'sqlite' || conn.db === 'redis' || conn.db === 'mongo' ? '—' : 'utf8mb4 / utf8mb4_0900_ai_ci' }}</dd>
            </dl>
            <template v-if="dbNode && dbNode.children && dbNode.children.length">
              <div class="det-sec"><svg class="ic" style="width:13px;height:13px"><use href="#i-tb"/></svg>对象</div>
              <div class="det-tags">
                <template v-for="g in dbNode.children" :key="g.name">
                  <span v-for="k in (g.children || []).slice(0, 40)" :key="g.name + ':' + k.name" class="det-tag mono">{{ k.name }}</span>
                </template>
              </div>
            </template>
          </template>

          <template v-else-if="obj.type === 'table' || obj.type === 'view' || obj.type === 'collection'">
            <div class="det-sec"><svg class="ic" style="width:13px;height:13px"><use href="#i-cat"/></svg>基本信息</div>
            <dl class="det-kv">
              <dt>对象类型</dt><dd>{{ obj.type === 'collection' ? '集合（MongoDB）' : obj.type === 'view' ? '视图' : '表（BASE TABLE）' }}</dd>
              <dt>所属连接</dt><dd>{{ conn.name }}</dd>
              <dt>数据库</dt><dd class="mono">{{ obj.db || '—' }}</dd>
              <dt>列数</dt><dd>{{ cols ? cols.length : '加载中…' }}</dd>
              <dt>主键</dt><dd class="mono">{{ pkCols.length ? pkCols.join(', ') : '—' }}</dd>
              <dt>引擎</dt><dd>{{ TYPE_NAME[conn.db] || conn.db }}</dd>
            </dl>
            <template v-if="cols && cols.length">
              <div class="det-sec"><svg class="ic" style="width:13px;height:13px"><use href="#i-tb"/></svg>列结构（{{ cols.length }}）</div>
              <table class="det-cols">
                <thead><tr><th>列名</th><th>类型</th><th>可空</th><th>注释</th></tr></thead>
                <tbody>
                  <tr v-for="c in cols" :key="c.name">
                    <td class="mono">{{ c.name }}<span v-if="c.pk || String(c.key || '').toUpperCase() === 'PRI'" class="pk">PK</span></td>
                    <td class="mono">{{ c.column_type || c.type || c.data_type || '' }}</td>
                    <td>{{ (c.nullable === 'NO' || c.nullable === 'N' || c.nullable === 'no') ? 'NOT NULL' : (c.nullable || 'YES') }}</td>
                    <td>{{ c.comment || '' }}</td>
                  </tr>
                </tbody>
              </table>
            </template>
            <div class="det-cmt" style="margin-top:10px;font-size:11px;line-height:1.5">数据来自当前连接的真实元数据；在对象树中点击其他表 / 视图可切换预览。</div>
          </template>

          <template v-else>
            <div class="det-sec"><svg class="ic" style="width:13px;height:13px"><use href="#i-cat"/></svg>基本信息</div>
            <dl class="det-kv">
              <dt>对象类型</dt><dd>{{ kind }}</dd>
              <dt>名称</dt><dd class="mono">{{ obj.name }}</dd>
              <dt>所属连接</dt><dd>{{ conn.name }}</dd>
              <dt>数据库</dt><dd class="mono">{{ obj.db || '—' }}</dd>
            </dl>
          </template>
        </template>
      </div>
    </div>
  </section>
</template>
