/**
 * terminal.execute 权限门控：
 * 优先使用页面提供的 window.UVPerm（若存在）；否则读取 GET /api/auth/me，
 * 按后端同一规则构建最小 UVPerm 视图，并完全通过 UVPerm.can('terminal.execute') 判定。
 *   - auth_enabled=false：本地管理员（后端 auth_for 返回 local/admin）→ 允许
 *   - auth_enabled=true：role=admin 或 permissions 包含 terminal.execute → 允许
 */
import { reactive } from 'vue'
import { fetchMe, rawErr } from './terminalApi'

export const permState = reactive({
  loading: true,
  ready: false,
  allowed: false,
  user: '',
  role: '',
  authEnabled: false,
  error: '',
  why: ''
})

function canWith(p, perm) {
  try {
    if (p && typeof p.can === 'function') return !!p.can(perm)
  } catch (e) {}
  return false
}

function canTerminalExecute() {
  try {
    if (typeof window === 'undefined' || !window.UVPerm ||
        typeof window.UVPerm.can !== 'function') return false
    return !!window.UVPerm.can('terminal.execute')
  } catch (e) {
    return false
  }
}

function whyWith(p, perm) {
  try {
    if (p && typeof p.why === 'function') {
      const w = p.why(perm)
      if (w) return String(w)
    }
  } catch (e) {}
  return '无权限：需要 终端命令窗口（' + perm + '）'
}

function installShim(me) {
  if (typeof window === 'undefined') return null
  const existing = window.UVPerm
  if (existing && typeof existing.can === 'function' && !existing.__uvTerminalShim) {
    return existing
  }
  const shim = existing && existing.__uvTerminalShim ? existing : {}
  shim.ready = true
  shim.__uvTerminalShim = true
  shim.authEnabled = !!me.auth_enabled
  shim.authenticated = !!me.authenticated
  shim.user = me.username || ''
  shim.role = me.role || ''
  shim.permissions = Array.isArray(me.permissions) ? me.permissions.slice() : []
  shim.can = function (perm) {
    if (!shim.authenticated) return false
    if (shim.role === 'admin') return true
    return shim.permissions.indexOf(perm) >= 0
  }
  shim.why = function (perm) {
    return '无权限：需要 终端命令窗口（' + perm + '）'
  }
  shim.refresh = function () { return loadTerminalPerm() }
  window.UVPerm = shim
  return shim
}

let seq = 0

export async function loadTerminalPerm() {
  const my = ++seq
  permState.loading = true
  permState.error = ''
  try {
    const j = await fetchMe()
    if (!j.ok || j.__status >= 400) {
      throw new Error(rawErr(j, '读取当前用户权限失败'))
    }
    if (my !== seq) return permState.allowed
    const P = installShim(j)
    const allowed = canTerminalExecute() && canWith(P, 'terminal.execute')
    permState.user = j.username || ''
    permState.role = j.role || ''
    permState.authEnabled = !!j.auth_enabled
    permState.allowed = allowed
    permState.ready = true
    permState.loading = false
    permState.why = allowed ? '' : whyWith(P, 'terminal.execute')
    return allowed
  } catch (e) {
    if (my !== seq) return false
    permState.loading = false
    permState.ready = false
    permState.allowed = false
    permState.error = (e && e.message) ? e.message : String(e || '读取权限失败')
    return false
  }
}
