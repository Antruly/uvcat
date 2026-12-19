/**
 * 查询构建器的条件树节点（条件 / 条件组，可嵌套括号组）。
 * 渲染函数组件：复用全局 .cond / .grp / .c-en / .grp-head 等样式，避免模板递归组件。
 */
import { defineComponent, h } from 'vue'
import { WHERE_OPS, placeholderForOp } from './queryBuilderHelpers'

const QbCondNode = defineComponent({
  name: 'QbCondNode',
  props: {
    node: { type: Object, required: true },
    cols: { type: Array, default: () => [] },
    showConn: { type: Boolean, default: false },
    path: { type: String, default: '' },
    onDelete: { type: Function, default: null }
  },
  setup(props) {
    function connSelect(node, showConn) {
      const conn = String(node.conn || 'AND').toUpperCase() === 'OR' ? 'OR' : 'AND'
      return h('select', {
        class: ['c-conn', { 'c-or': conn === 'OR' }],
        'data-k': 'conn',
        style: showConn ? '' : 'visibility:hidden',
        value: conn,
        'aria-label': 'AND / OR',
        onChange: e => { node.conn = e.target.value }
      }, [
        h('option', { value: 'AND', selected: String(node.conn || 'AND').toUpperCase() === 'AND' }, 'AND'),
        h('option', { value: 'OR', selected: String(node.conn || 'AND').toUpperCase() === 'OR' }, 'OR')
      ])
    }

    function enableBox(node, title, aria) {
      return h('input', {
        type: 'checkbox',
        class: 'c-en',
        checked: node.enabled !== false,
        title: title,
        'aria-label': aria,
        onChange: e => { node.enabled = !!e.target.checked }
      })
    }

    function delBtn(title) {
      return h('button', {
        type: 'button',
        class: 'icon-btn c-del',
        title: title,
        onClick: e => {
          if (e && e.stopPropagation) e.stopPropagation()
          if (props.onDelete) props.onDelete()
        }
      }, [
        h('svg', { class: 'ic' }, [h('use', { href: '#i-x' })])
      ])
    }

    function renderCond() {
      const node = props.node
      const off = node.enabled === false
      const op = String(node.op || '=').toUpperCase()
      const noVal = op === 'IS NULL' || op === 'IS NOT NULL'
      const colOpts = [h('option', { value: '', selected: !node.field }, '（选择列）')]
        .concat(props.cols.map(c => h('option', {
          value: c.name,
          selected: c.name === node.field
        }, c.name)))
      return h('div', {
        class: ['cond', { off: off }],
        'data-path': props.path
      }, [
        enableBox(node, '勾选生效 / 取消忽略', '启用此条件'),
        connSelect(node, props.showConn),
        h('select', {
          class: 'c-field',
          'data-k': 'field',
          'aria-label': '字段',
          value: node.field || '',
          onChange: e => { node.field = e.target.value }
        }, colOpts),
        h('select', {
          class: 'c-op',
          'data-k': 'op',
          'aria-label': '操作符',
          value: op,
          onChange: e => { node.op = e.target.value }
        }, WHERE_OPS.map(o => h('option', {
          value: o,
          selected: o === op
        }, o))),
        h('input', {
          class: 'c-val',
          'data-k': 'val',
          value: node.value == null ? '' : node.value,
          placeholder: placeholderForOp(op),
          disabled: noVal,
          'aria-label': '值',
          onInput: e => { node.value = e.target.value }
        }),
        delBtn('删除条件')
      ])
    }

    function renderGroup() {
      const node = props.node
      const off = node.enabled === false
      const items = Array.isArray(node.items) ? node.items : []
      const head = h('div', { class: 'grp-head' }, [
        enableBox(node, '整组启用/忽略', '启用此条件组'),
        connSelect(node, props.showConn),
        h('span', { class: 'grp-tag' }, [
          h('svg', { class: 'ic' }, [h('use', { href: '#i-filt' })]),
          '条件组 ',
          h('span', { class: 'dim' }, '( … )')
        ]),
        h('span', { class: 'spacer' }),
        h('button', {
          type: 'button',
          class: 'btn ghost grp-add-cond',
          title: '组内加条件',
          onClick: e => {
            e && e.stopPropagation && e.stopPropagation()
            if (!Array.isArray(node.items)) node.items = []
            node.items.push({ kind: 'cond', enabled: true, conn: 'AND', field: '', op: '=', value: '' })
          }
        }, '+ 条件'),
        h('button', {
          type: 'button',
          class: 'btn ghost grp-add-grp',
          title: '组内加子组',
          onClick: e => {
            e && e.stopPropagation && e.stopPropagation()
            if (!Array.isArray(node.items)) node.items = []
            node.items.push({
              kind: 'group',
              enabled: true,
              conn: 'AND',
              items: [{ kind: 'cond', enabled: true, conn: 'AND', field: '', op: '=', value: '' }]
            })
          }
        }, '+ 子组'),
        delBtn('删除整组')
      ])
      const body = h('div', { class: 'grp-body' }, items.map((it, i) => h(QbCondNode, {
        key: i,
        node: it,
        cols: props.cols,
        showConn: i > 0,
        path: props.path ? props.path + '.' + i : String(i),
        onDelete: () => { node.items.splice(i, 1) }
      })))
      return h('div', {
        class: ['grp', { off: off }],
        'data-path': props.path
      }, [head, body, h('div', { class: 'grp-tail' }, ')')])
    }

    return () => (props.node && props.node.kind === 'group') ? renderGroup() : renderCond()
  }
})

export default QbCondNode
