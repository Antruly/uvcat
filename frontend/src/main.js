import { createApp } from 'vue'
import './styles.css'
import App from './App.vue'
import { toast } from './store'
import { startGating, refresh, setNotifier } from './perm'

/* 全局 Ctrl/Cmd+A：焦点在输入框/文本域/可编辑区域时只全选该控件内容，
   不触发页面的“全选表格行/全选页面文字”。 */
const NON_TEXT_INPUTS = new Set(['checkbox', 'radio', 'button', 'submit', 'reset', 'file', 'range', 'color', 'date', 'time', 'datetime-local', 'month', 'week', 'hidden', 'image'])
function onSelectAllKey(e) {
  if (!(e.ctrlKey || e.metaKey) || e.altKey) return
  if (String(e.key || '').toLowerCase() !== 'a') return
  const ae = document.activeElement
  if (!ae) return
  const tag = String(ae.tagName || '').toUpperCase()
  const isInput = tag === 'INPUT' && !NON_TEXT_INPUTS.has(String(ae.type || 'text').toLowerCase()) && !ae.disabled
  const isTextarea = tag === 'TEXTAREA' && !ae.disabled
  const isEditable = !!ae.isContentEditable
  if (!isInput && !isTextarea && !isEditable) return
  e.preventDefault()
  e.stopPropagation()
  if (isEditable) {
    try {
      const r = document.createRange()
      r.selectNodeContents(ae)
      const sel = window.getSelection()
      if (sel) { sel.removeAllRanges(); sel.addRange(r) }
    } catch (_) {}
    return
  }
  try {
    ae.focus()
    ae.select()
    if (typeof ae.setSelectionRange === 'function') ae.setSelectionRange(0, String(ae.value ?? '').length)
  } catch (_) {}
}
document.addEventListener('keydown', onSelectAllKey, true)

createApp(App).mount('#app')
setNotifier(toast)
startGating()
refresh()
