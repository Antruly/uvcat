<script setup>
import { computed, reactive, onMounted, onBeforeUnmount } from 'vue'
import { S, toggleConnTree, toggleDbNode, toggleGroup, selectTreeNode, openTableTab, openConnTab, openQueryTab, openModuleTab, connById, deleteConnection, loadConnections, toast, curWs, ctxOf, SYS_ID } from '../store'
import { api } from '../api'
import DbIcon from './DbIcon.vue'

const menu = reactive({ open: false, x: 0, y: 0, node: null, conn: null, dbName: '' })

const filterText = computed(() => (S.treeFilter || '').trim().toLowerCase())

function nodeMatches(node, f) {
  if (!f) return true
  if ((node.name || '').toLowerCase().includes(f)) return true
  if (node.children && node.children.some(c => nodeMatches(c, f))) return true
  return false
}

function curDbName(conn) {
  if (S.treeCurDb && S.treeCurDb.connId === conn.id) return S.treeCurDb.name
  const d = (conn.children || []).find(x => x.type === 'db')
  return d ? d.name : null
}

function iconFor(type) {
  const map = { db: ['i-db', 'ico-db'], table: ['i-tb', 'ico-tb'], view: ['i-vw', 'ico-vw'], fn: ['i-fn', 'ico-fn'], tr: ['i-tr', 'ico-tr'], ev: ['i-ev', 'ico-ev'], key: ['i-key', 'ico-ev'], tablespace: ['i-db', 'ico-db'] }
  return map[type] || ['i-tb', '']
}
function groupIconType(name) {
  if (/^视图/.test(name)) return 'view'
  if (/^例程|存储过程|函数/.test(name)) return 'fn'
  if (/^触发器/.test(name)) return 'tr'
  if (/^事件/.test(name)) return 'ev'
  if (/^表空间/.test(name)) return 'tablespace'
  if (/^键/.test(name)) return 'key'
  return 'table'
}

const rows = computed(() => {
  const out = []
  const f = filterText.value
  const pushRows = (conn, node, depth, dbName, opts = {}) => {
    const key = conn.id + '|' + node.type + '|' + node.name
    out.push({
      kind: 'node', node, conn, dbName, depth, key,
      isConn: node.type === 'connection',
      group: opts.group || false,
      type: opts.group ? 'group' : node.type
    })
    if (node.type === 'connection' && node._loading) { out.push({ kind: 'loading', depth: depth + 1 }); return }
    if (node.type === 'connection' && node._error) { out.push({ kind: 'error', text: node._error, depth: depth + 1 }); return }
    if (node.type === 'db' && node._loading) { out.push({ kind: 'loading', depth: depth + 1, conn, node }); return }
    if (node.type === 'db' && node._error) { out.push({ kind: 'error', text: node._error, depth: depth + 1, conn, node }); return }
    if (node.type === 'group') {
      if (node.open) {
        let kids = node.children || []
        if (conn.db === 'redis' && /^键/.test(node.name) && kids.length > 20 && !node._showAll) kids = kids.slice(0, 20)
        kids.forEach(k => pushRows(conn, k, depth + 1, dbName))
        if (conn.db === 'redis' && /^键/.test(node.name) && (node.children || []).length > 20 && !node._showAll) {
          out.push({ kind: 'more', node, conn, depth: depth + 1, remaining: (node.children || []).length - 20, total: (node.children || []).length })
        }
      }
      return
    }
    if (node.children && (node.open || opts.forceOpen)) {
      node.children.forEach(c => {
        if (c.type === 'group') {
          if (f) {
            const kids = (c.children || []).filter(k => nodeMatches(k, f))
            if (!kids.length) return
            out.push({ kind: 'node', node: c, conn, dbName, depth: depth + 1.2, key: conn.id + '|group|' + c.name, group: true, type: 'group' })
            kids.forEach(k => pushRows(conn, k, depth + 2.2, dbName))
          } else {
            out.push({ kind: 'node', node: c, conn, dbName, depth: depth + 1.2, key: conn.id + '|group|' + c.name, group: true, type: 'group' })
            if (c.open) (c.children || []).forEach(k => pushRows(conn, k, depth + 2.2, dbName))
          }
        } else {
          if (f && !nodeMatches(c, f)) return
          pushRows(conn, c, depth + 1, dbName)
        }
      })
    }
  }

  S.connections.forEach(conn => {
    if (f && !nodeMatches(conn, f) && !conn.open) {
      // still check current db subtree
    }
    if (f) {
      const dbName = curDbName(conn)
      const dbNode = (conn.children || []).find(x => x.type === 'db' && x.name === dbName)
      const connHit = (conn.name || '').toLowerCase().includes(f)
      const dbHit = dbNode && nodeMatches(dbNode, f)
      if (!connHit && !dbHit) return
      out.push({ kind: 'node', node: conn, conn, dbName: null, depth: 0, key: conn.id + '|connection|' + conn.name, isConn: true, type: 'connection' })
      if (dbNode && dbHit && conn._loaded) {
        pushRows(conn, dbNode, 1, dbNode.name, { forceOpen: true })
      }
      return
    }
    out.push({ kind: 'node', node: conn, conn, dbName: null, depth: 0, key: conn.id + '|connection|' + conn.name, isConn: true, type: 'connection' })
    if (conn._loading) out.push({ kind: 'loading', depth: 1 })
    else if (conn._error) out.push({ kind: 'error', text: conn._error, depth: 1 })
    else if (conn.open) {
      (conn.children || []).forEach(c => {
        if (c.type === 'db') pushRows(conn, c, 1, c.name)
      })
    }
  })
  return out
})


function rowPad(row) {
  const d = row.depth
  if (row.kind === 'loading' || row.kind === 'error') return ((d + 1) * 13 + 14) + 'px'
  if (row.kind === 'more') return (d * 13 + 30) + 'px'
  return (row.depth * 13 + 6) + 'px'
}

function isSel(row) { return S.treeSel && S.treeSel === row.key }
function isConnOpen(conn) {
  const w = curWs()
  return !!(w && (w.connTabs || []).some(x => x.connId === conn.id))
}

async function clickRow(row, ev) {
  if (row.kind === 'more') { row.node._showAll = true; return }
  const { conn, node, dbName } = row
  if (row.group) {
    if (filterText.value) { row.node.open = !row.node.open; return }
    toggleGroup(row.node)
    return
  }
  if (node.type === 'connection') {
    if (ev && ev.target.closest('.row-act')) { S.connModal.open = true; S.connModal.conn = conn; return }
    openConnTab(conn)
    if (!conn.open) await toggleConnTree(conn)
    toast('当前连接：' + conn.name)
    if (conn.db === 'redis') openModuleTab('redis')
    else if (conn.db === 'mongo') openModuleTab('mongo')
    return
  }
  if (node.type === 'db') {
    selectTreeNode(conn, node, node.name)
    await toggleDbNode(conn, node)
    return
  }
  if (node.type === 'group') { toggleGroup(node); return }
  // leaves
  selectTreeNode(conn, node, dbName)
  if (node.type === 'table' || node.type === 'view') {
    if (window.matchMedia && window.matchMedia('(max-width: 820px)').matches) {
      S.mobOpen = null
      openTableTab(conn, dbName, node.name, node.type)
    }
  }
}
function dblclickRow(row) {
  if (row.kind !== 'node' || row.group) return
  const { conn, node, dbName } = row
  if (node.type === 'table' || node.type === 'view') {
    if (conn.db === 'redis') return
    openTableTab(conn, dbName, node.name, node.type)
  }
}

function showMenu(row, e) {
  e.preventDefault()
  menu.open = true; menu.x = e.clientX; menu.y = e.clientY
  menu.node = row.node; menu.conn = row.conn; menu.dbName = row.dbName
  const h = menu.node && menu.node.type === 'connection' ? menu.node : (row.dbName ? null : menu.node)
  // clamp
  menu.x = Math.min(menu.x, window.innerWidth - 210)
  menu.y = Math.min(menu.y, window.innerHeight - 240)
}
function closeMenu() { menu.open = false }

async function menuAction(k) {
  const node = menu.node, conn = menu.conn, dbName = menu.dbName
  closeMenu()
  if (!node || !conn) return
  if (node.type === 'connection') {
    if (k === 'edit') { S.connModal.open = true; S.connModal.conn = conn; return }
    if (k === 'new') { S.connModal.open = true; S.connModal.conn = null; return }
    if (k === 'close-tab') { const w = curWs(); if (w) { w.connTabs = w.connTabs.filter(c => c.connId !== conn.id); if (w.activeConn === conn.id) w.activeConn = w.connTabs[0] ? w.connTabs[0].connId : null; } toast('已关闭连接标签：' + conn.name); return }
    if (k === 'dup') {
      const body = { name: conn.name + '-copy', kind: conn.db, host: conn.host, port: Number(conn.port) || 0, user: conn.user, database: conn.dbname, password: '', save_password: false }
      const j = await api('/api/connections', { method: 'POST', body })
      if (j && j.ok) { await loadConnections(); toast('已复制连接：' + body.name) } else toast('复制失败：' + ((j && j.error) || ''), 'i-x')
      return
    }
    if (k === 'del') {
      if (!window.confirm('确认删除连接 ' + conn.name + '？')) return
      const j = await deleteConnection(conn.name)
      if (j && j.ok) toast('已删除连接：' + conn.name, 'i-x')
      else toast('删除失败：' + ((j && j.error) || ''), 'i-x')
      return
    }
  }
  if (node.type === 'table' || node.type === 'view') {
    if (k === 'open') { openTableTab(conn, dbName, node.name, node.type); return }
    if (k === 'query') {
      const q = conn.db === 'mysql' || conn.db === 'mariadb' ? '`' : '"'
      const sql = 'SELECT * FROM ' + (dbName ? q + dbName + q + '.' : '') + q + node.name + q + ' LIMIT 100;'
      openQueryTab(conn, sql); return
    }
    if (k === 'copy') { try { await navigator.clipboard.writeText(node.name); toast('已复制对象名：' + node.name) } catch (e) { toast('复制失败', 'i-x') } return }
  }
  if (k === 'copy') { try { await navigator.clipboard.writeText(node.name); toast('已复制：' + node.name) } catch (e) {} return }
  if (k === 'query') {
    const q = conn.db === 'mysql' || conn.db === 'mariadb' ? '`' : '"'
    openQueryTab(conn, 'SELECT * FROM ' + (dbName ? q + dbName + q + '.' : '') + q + node.name + q + ' LIMIT 100;')
    return
  }
  if (k === 'refresh') { toast('已刷新对象列表') }
}

function onDocClick(e) { if (menu.open && !e.target.closest('.dock-menu')) closeMenu() }
function onKey(e) { if (e.key === 'Escape') closeMenu() }
onMounted(() => { document.addEventListener('click', onDocClick); document.addEventListener('keydown', onKey) })
onBeforeUnmount(() => { document.removeEventListener('click', onDocClick); document.removeEventListener('keydown', onKey) })
</script>

<template>
  <div class="tree" id="tree" role="tree" aria-label="数据库对象">
    <template v-for="(row, idx) in rows" :key="row.key || (row.kind + idx)">
      <div v-if="row.kind === 'loading'" class="tree-row muted" :style="{ paddingLeft: rowPad(row) }">加载中…</div>
      <div v-else-if="row.kind === 'error'" class="tree-row" :style="{ paddingLeft: rowPad(row), color: 'var(--bad)' }">{{ row.text }}</div>
      <div v-else-if="row.kind === 'more'" class="tree-row tree-more" :style="{ paddingLeft: rowPad(row) }" @click="clickRow(row)">
        <span class="chev"></span><span class="label" style="color:var(--accent)">显示更多…（还有 {{ row.remaining }} 个，共 {{ row.total }} 个键）</span>
      </div>
      <div v-else class="tree-row" :class="{ conn: row.isConn, 'is-open': row.isConn && isConnOpen(row.conn), sel: isSel(row) }"
           :data-name="row.node.name" :data-type="row.type" :data-db="row.dbName || ''" :data-conn="row.conn.id"
           :style="{ paddingLeft: rowPad(row) }" :title="row.group ? '' : (row.node.type === 'table' || row.node.type === 'view' ? '单击选中并预览；双击打开；右键更多操作' : '')"
           @click="clickRow(row, $event)" @dblclick="dblclickRow(row)" @contextmenu="showMenu(row, $event)">
        <span class="chev" :class="{ open: row.group ? (row._forceOpen || row.node.open) : row.node.open }">
          <svg v-if="row.group || (row.node.children && row.node.children.length) || row.isConn" class="ic" style="width:12px;height:12px"><use href="#i-chev"/></svg>
        </span>
        <DbIcon v-if="row.isConn" :kind="row.conn.db" />
        <svg v-else class="ic" :class="iconFor(row.group ? groupIconType(row.node.name) : row.node.type)[1]">
          <use :href="'#' + iconFor(row.group ? groupIconType(row.node.name) : row.node.type)[0]"/>
        </svg>
        <span class="label" :style="row.group ? { color: 'var(--fg-muted)' } : null">{{ row.node.name }}</span>
        <span v-if="row.group" class="cnt">{{ (row._forceKids || row.node.children || []).length }}</span>
        <span v-else-if="row.node.count" class="cnt">{{ row.node.count }}</span>
        <button v-if="row.isConn" class="row-act" data-act="edit" title="编辑连接" aria-label="编辑连接" @click.stop="S.connModal.open = true; S.connModal.conn = row.conn">
          <svg class="ic"><use href="#i-edit"/></svg>
        </button>
      </div>
    </template>
    <div v-if="!rows.length" class="muted" style="padding:18px 10px;font-size:12px;text-align:center">没有匹配的对象</div>

    <div v-if="menu.open" class="dock-menu" role="menu" :style="{ left: menu.x + 'px', top: menu.y + 'px' }" @click.stop>
      <template v-if="menu.node && menu.node.type === 'connection'">
        <div class="menu-title">{{ menu.node.name }}</div>
        <button @click="menuAction('edit')"><svg class="ic"><use href="#i-edit"/></svg>编辑连接…</button>
        <button @click="menuAction('dup')"><svg class="ic"><use href="#i-copy"/></svg>复制连接</button>
        <button @click="menuAction('new')"><svg class="ic"><use href="#i-plus"/></svg>新建连接…</button>
        <button v-if="isConnOpen(menu.node)" @click="menuAction('close-tab')"><svg class="ic"><use href="#i-x"/></svg>关闭连接标签</button>
        <hr>
        <button style="color:var(--danger)" @click="menuAction('del')"><svg class="ic"><use href="#i-x"/></svg>删除连接</button>
      </template>
      <template v-else-if="menu.node && (menu.node.type === 'table' || menu.node.type === 'view')">
        <div class="menu-title">{{ menu.dbName ? menu.dbName + '.' : '' }}{{ menu.node.name }}</div>
        <button @click="menuAction('open')"><svg class="ic"><use href="#i-tb"/></svg>打开{{ menu.node.type === 'view' ? '视图' : (menu.conn.db === 'mongo' ? '集合' : '表') }}</button>
        <button @click="menuAction('query')"><svg class="ic"><use href="#i-play"/></svg>在查询页打开</button>
        <button @click="menuAction('copy')"><svg class="ic"><use href="#i-copy"/></svg>复制表名</button>
      </template>
      <template v-else>
        <div class="menu-title">{{ menu.node ? menu.node.name : '' }}</div>
        <button @click="menuAction('copy')"><svg class="ic"><use href="#i-copy"/></svg>复制名称</button>
      </template>
    </div>
  </div>
</template>
