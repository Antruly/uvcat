/**
 * 通用功能模块（跨引擎共享）自动注册：
 *   frontend/src/components/modules/shared/<模块 key>.vue -> getSharedModule(key)
 * 文件名必须等于 store.js MODS 中的模块 key（如 backup.vue、import.vue、export.vue）。
 * 这样不同并行开发分支各自新增自己的文件，无需修改公共注册表，避免合并冲突。
 */
const modules = import.meta.glob('./components/modules/shared/*.vue', { eager: true })

const registry = {}
for (const [path, mod] of Object.entries(modules)) {
  const name = path.split('/').pop().replace(/\.vue$/, '')
  if (mod && mod.default) registry[name] = mod.default
}

export function getSharedModule(key) {
  return registry[String(key || '')] || null
}
