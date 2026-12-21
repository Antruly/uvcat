<script setup>
import { ref, reactive, onMounted, onBeforeUnmount } from 'vue'
import {
  REPO, DOCS_URL, DOCS_DIR, RELEASES_URL, ISSUES_URL,
  fetchGitHubRepo, fetchLatestRelease, fetchLatestTags
} from './help-about/helpAboutApi'
import {
  readVersion, formatRepoStats, STATS_OFFLINE_TEXT,
  UPDATE_INITIAL_TEXT, UPDATE_LOADING_TEXT,
  buildReleaseStatus, buildTagStatus, buildUpdateErrorStatus
} from './help-about/helpAboutHelpers'

defineProps({ tab: Object, conn: { type: Object, default: null } })

let alive = true

const curVer = ref(readVersion())
const starsText = ref('GitHub 统计：加载中…')
const update = reactive({ cls: '', html: UPDATE_INITIAL_TEXT, loading: false })

async function checkUpdate() {
  if (update.loading) return
  const cur = readVersion()
  curVer.value = cur
  update.loading = true
  update.cls = ''
  update.html = UPDATE_LOADING_TEXT
  try {
    let relErr = null
    try {
      const rel = await fetchLatestRelease(7000)
      const r = buildReleaseStatus(rel, cur)
      if (!alive) return
      update.cls = r.cls
      update.html = r.html
      return
    } catch (e) {
      relErr = e
    }
    if (!alive) return
    let tagErr = null
    try {
      const tags = await fetchLatestTags(6000)
      const r = buildTagStatus(tags, cur)
      if (!alive) return
      update.cls = r.cls
      update.html = r.html
      return
    } catch (e) {
      tagErr = e
    }
    if (!alive) return
    const detail = (tagErr && tagErr.message) || (relErr && relErr.message) || ''
    const r = buildUpdateErrorStatus(cur, detail)
    update.cls = r.cls
    update.html = r.html
  } finally {
    update.loading = false
  }
}

onMounted(() => {
  curVer.value = readVersion()
  fetchGitHubRepo(6000).then(repo => {
    if (!alive) return
    starsText.value = repo ? formatRepoStats(repo) : STATS_OFFLINE_TEXT
  }).catch(() => {
    if (!alive) return
    starsText.value = STATS_OFFLINE_TEXT
  })
})

onBeforeUnmount(() => { alive = false })
</script>

<template>
  <div class="pane active" role="tabpanel" :data-tab="tab && tab.id">
    <div class="pane-body">
      <div class="pane-body" style="max-width:1080px;margin:0 auto;padding:14px">
        <div class="ha-hero">
          <div class="ha-logo">
            <svg class="ic" viewBox="0 0 24 24" aria-hidden="true" style="fill:currentColor;stroke:none"><use href="#i-github"/></svg>
          </div>
          <div style="flex:1;min-width:200px">
            <h2>帮助与关于</h2>
            <p>uvcat · 多引擎数据库工作台（MySQL / MariaDB / PostgreSQL / Oracle / SQL Server / SQLite / Redis / MongoDB）。本页面提供使用说明、GitHub 资源入口、Star 引导与版本更新检查。</p>
          </div>
          <div class="ha-ver">
            <span id="haCurVer" class="ha-ver-tag">当前版本：{{ curVer }}</span>
            <a class="btn ghost" :href="REPO" target="_blank" rel="noopener" style="text-decoration:none">
              <svg class="ic" viewBox="0 0 24 24" aria-hidden="true" style="fill:currentColor;stroke:none"><use href="#i-github"/></svg>GitHub 仓库
            </a>
          </div>
        </div>

        <div class="ha-grid" style="margin-top:12px">
          <div class="ha-card">
            <div class="ha-card-h">
              <svg class="ic" aria-hidden="true"><use href="#i-plan"/></svg>快速上手 / 帮助说明
            </div>
            <div class="ha-card-b">
              <div class="ha-steps">
                <div class="ha-step">
                  <span class="n">1</span>
                  <div><b>连接与对象树</b><span>展开数据库连接 → 库 → 表 / 视图 / 集合。单击仅预览，双击打开数据页；右键有打开、编辑、设计、导出、备份、重命名、复制表等操作。移动端在底栏「对象」点表/集合即打开。</span></div>
                </div>
                <div class="ha-step">
                  <span class="n">2</span>
                  <div><b>新建查询与快捷键</b><span>Ctrl+Enter 运行（选中一段则只执行选中）；Ctrl+F 查找，Ctrl+H 替换；Tab 缩进；Esc 停止执行；执行中实时显示耗时、可停止、显示最后执行时间。</span></div>
                </div>
                <div class="ha-step">
                  <span class="n">3</span>
                  <div><b>表 / 集合编辑</b><span>先点「编辑已锁定」解锁（移动端点「解锁并编辑」或长按单元格）；双击单元格编辑，Shift/Ctrl 可多选单元格，Ctrl+C / Ctrl+V 复制粘贴；新增或删除行后点「提交更改」，也可回滚。</span></div>
                </div>
                <div class="ha-step">
                  <span class="n">4</span>
                  <div><b>筛选构建器与 SQL 模式</b><span>勾选生效条件自动生成 SQL；修改条件后切到「SQL」会自动同步；排序、列多选、右键复制为方言化的 INSERT / UPDATE / MongoDB 集合命令。</span></div>
                </div>
                <div class="ha-step">
                  <span class="n">5</span>
                  <div><b>代码片段</b><span>查询窗口「保存为片段」写入浏览器本地；移动端底栏「片段」或查询工具栏「片段库」可搜索、一键填入或直接执行。</span></div>
                </div>
                <div class="ha-step">
                  <span class="n">6</span>
                  <div><b>移动端</b><span>底部导航：对象 / 功能 / 片段 / 标签 / 菜单。顶部标签可滑动；点「标签」可切换、关闭或新建标签；长按数据单元格弹出编辑 / 复制菜单。</span></div>
                </div>
              </div>
            </div>
          </div>

          <div class="ha-card">
            <div class="ha-card-h">
              <svg class="ic" viewBox="0 0 24 24" aria-hidden="true" style="fill:currentColor;stroke:none"><use href="#i-github"/></svg>GitHub 与文档
            </div>
            <div class="ha-card-b">
              <div class="ha-links">
                <a class="ha-link" :href="REPO" target="_blank" rel="noopener">
                  <svg class="ic" viewBox="0 0 24 24" aria-hidden="true" style="fill:currentColor;stroke:none"><use href="#i-github"/></svg>
                  <span><b>GitHub 仓库</b><br><span style="font-size:11.5px">代码、Issue、Release、Star</span></span>
                  <span class="ha-sub">Antruly/uvcat</span>
                </a>
                <a class="ha-link" :href="DOCS_URL" target="_blank" rel="noopener">
                  <svg class="ic" aria-hidden="true"><use href="#i-copy"/></svg>
                  <span><b>说明文档（README）</b><br><span style="font-size:11.5px">安装、构建、功能与配置说明</span></span>
                  <span class="ha-sub">README.md</span>
                </a>
                <a class="ha-link" :href="DOCS_DIR" target="_blank" rel="noopener">
                  <svg class="ic" aria-hidden="true"><use href="#i-tb"/></svg>
                  <span><b>docs 文档目录</b><br><span style="font-size:11.5px">功能清单、备份同步、UVBAK 格式等</span></span>
                  <span class="ha-sub">/docs</span>
                </a>
                <a class="ha-link" :href="ISSUES_URL" target="_blank" rel="noopener">
                  <svg class="ic" aria-hidden="true"><use href="#i-edit"/></svg>
                  <span><b>问题反馈 / Issues</b><br><span style="font-size:11.5px">Bug、建议、功能请求</span></span>
                  <span class="ha-sub">New Issue</span>
                </a>
              </div>
            </div>
          </div>

          <div class="ha-card" style="grid-column:1/-1">
            <div class="ha-card-h">
              <svg class="ic" viewBox="0 0 24 24" aria-hidden="true"><path d="m12 3.6 2.6 5.3 5.9.9-4.3 4.1 1 5.8-5.2-2.7-5.2 2.7 1-5.8L3.5 9.8l5.9-.9L12 3.6Z"/></svg>给 uvcat 点个 Star
            </div>
            <div class="ha-card-b">
              <div class="ha-star">
                <div class="star-ico">
                  <svg class="ic" viewBox="0 0 24 24" aria-hidden="true"><path d="m12 3.6 2.6 5.3 5.9.9-4.3 4.1 1 5.8-5.2-2.7-5.2 2.7 1-5.8L3.5 9.8l5.9-.9L12 3.6Z"/></svg>
                </div>
                <div class="ha-star-tx">
                  <b>如果 uvcat 对你有帮助，欢迎在 GitHub 点一个 Star ★</b><br>Star 可帮助项目被更多人看到；打开仓库后点击右上角 Star 即可，也可直接点右侧按钮前往。
                  <div id="haStarsWrap" style="margin-top:4px;font-size:11.5px;font-family:var(--font-mono);color:var(--fg-dim)">{{ starsText }}</div>
                </div>
                <div class="ha-actions">
                  <a class="btn run" :href="REPO" target="_blank" rel="noopener" style="text-decoration:none">
                    <svg class="ic" viewBox="0 0 24 24" aria-hidden="true"><path d="m12 3.6 2.6 5.3 5.9.9-4.3 4.1 1 5.8-5.2-2.7-5.2 2.7 1-5.8L3.5 9.8l5.9-.9L12 3.6Z"/></svg>去 GitHub 点 Star
                  </a>
                  <a class="btn ghost" :href="REPO + '/stargazers'" target="_blank" rel="noopener" style="text-decoration:none">查看 Stargazers</a>
                </div>
              </div>
            </div>
          </div>

          <div class="ha-card" style="grid-column:1/-1">
            <div class="ha-card-h">
              <svg class="ic" aria-hidden="true"><use href="#i-refresh"/></svg>版本与检查更新（GitHub）
            </div>
            <div class="ha-card-b">
              <div class="ha-update">
                <div class="ha-kv">
                  <dt>当前版本</dt><dd id="haVerTxt">{{ curVer }}</dd>
                  <dt>仓库</dt><dd><a :href="REPO" target="_blank" rel="noopener" style="color:var(--accent)">Antruly/uvcat</a></dd>
                  <dt>协议</dt><dd>MIT License · C++11 / libuvcpp</dd>
                </div>
                <div class="ha-update-row">
                  <button id="haCheckUpdate" class="btn run" type="button" :disabled="update.loading" @click="checkUpdate">
                    <svg class="ic" aria-hidden="true"><use href="#i-refresh"/></svg>检查更新
                  </button>
                  <a class="btn ghost" :href="RELEASES_URL" target="_blank" rel="noopener" style="text-decoration:none">
                    <svg class="ic" aria-hidden="true"><use href="#i-plus-tab"/></svg>GitHub Releases
                  </a>
                </div>
                <div id="haUpdateStatus" class="ha-status" :class="update.cls" v-html="update.html"></div>
              </div>
            </div>
          </div>
        </div>

        <div class="muted" style="font-size:11.5px;margin-top:10px;line-height:1.7">帮助入口：桌面端顶栏「?」按钮 / 系统功能「帮助与关于」卡片；移动端底部「菜单」→「帮助与关于」。版本与更新均读取 GitHub：<span style="font-family:var(--font-mono)">github.com/Antruly/uvcat</span></div>
      </div>
    </div>
  </div>
</template>
