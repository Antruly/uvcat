# Vue3 真实前端重构计划（100% 功能还原，参考效果 HTML 永久保留）

## 基准与原则

- **效果参考（只读，不得再作为生产前端改动）**：`design-system/uvcat/preview.html`（视觉/交互参考以提交 `6d017325b9a1b3bb542e9577a81a8dd2c6873cca` 为基准；可随时 `git show 6d01732:design-system/uvcat/preview.html > /tmp/ref.html`）。运行时参考地址 `/static/reference.html`。
- **真实前端**：`frontend/` 下的 **Vue 3 + Vite** 工程（`<script setup>` 单文件组件，API/状态/组件分层）；构建产物输出 `web/`，CMake 把 `web/` 复制到 `build/web/`，服务端 `http://127.0.0.1:8730/` 提供真实前端。`/static/*` 为静态资源路径。
- 不再把效果 HTML 复制到 `build/web/index.html` 充当生产前端；效果 HTML 只用于对照。
- 页面控件可以用 Vue3 等价实现，但 **布局、风格、交互、功能、显示内容、表格列、页签、按钮、弹窗、空态/错误态必须 100% 对齐参考效果**；真实数据替换原 mock 演示数据可以，但不得缺少功能、不得简化版块。
- 后端严格按前端交互实现：前端每个按钮/操作都必须落真实后端接口；缺接口/占位/mock/对当前支持引擎返回 unsupported 时必须补 C++ 实现并构建重启验证。

## 硬性规则

1. **一轮只做一个模块/功能区**，从下列清单按顺序取第一个未勾选 `- [ ]`。
2. **先读参考 HTML** 里该模块的完整 DOM/JS/文案/交互，列出全部功能点清单；再截图参考页与 Vue 页面（无头 Chrome，1440×900，必要时 375px），逐项对照布局/控件/样式/文案/交互；差异逐条整改，直到一致。截图保存 `.cc/fidelity/<模块>-reference.png`、`-vue.png`，对照结论写回计划。
3. 功能逐项实现到 Vue3（真实组件 + 真实后端），不得用空壳/静态占位/假数据/Toast 冒充完成；参考页保持只读。
4. 冲突先在「冲突记录」标记 `[!]` 并说明原因/证据/建议，继续下一个；全部完成后统一汇报。
5. 每轮必须真实验证：真实 API/curl/Python 返回 + 相关 `scripts/verify_*.py`/`ctest` 通过（FAIL 0）+ 浏览器无 JS 错误/无 longtask + 操作耗时证据；前端改动后 `npm --prefix frontend run build`，再把 `web/` 同步到 `build/web/` 并确认 `curl http://127.0.0.1:8730/` 提供的是 Vue 构建（index.html 引用 `/static/assets/index-*.js`）。
6. `git add` 明确文件，署名 `zhuweiye <61441059+Antruly@users.noreply.github.com>`，中文提交、不得出现工具名；推送 `https://gh-proxy.com/https://github.com/Antruly/uvcat.git master:master`；不改 VERSION 前两位/不打 tag/不发布 release。
7. 交互/风格/性能：对照参考页按钮布局、色彩、字体、表格样式、弹窗；列表分页/限量、搜索防抖、重活后台异步、单交互不阻塞；每轮记录 longtask 与耗时。

## 迁移清单（按优先级，一轮一项）

- [x] **Vue3 工程骨架与部署链路**：`frontend/` Vite Vue3 工程、提取参考 `styles.css` 与图标 sprite、基础顶栏/壳层/连接列表/对象树/模块菜单/查询页；构建到 `web/` 并部署 `build/web/`；参考页 `/static/reference.html` 保留；实测 31 个模块入口、7 个连接从 `/api/connections` 加载。
- [x] **核心壳层与连接管理（100% 还原）**（2026-12-18）：完成 `frontend/src/` 模块化 Vue3 实装（`store.js` 状态/工作台/停靠/真实 API，`components/` 下 TopBar、ConnModal、ObjectTree、ObjectsPanel、ModulesPanel、HistoryPanel、DetailsPanel、DbIcon），构建产物 `web/` 已同步到 `build/web/`（`index-qF3DPJSk.js` + `index-km5UW6yr.css`，`web/index.html` 与 `build/web/index.html` sha256 一致 `0f527eb2…`；`/` 返回 Vue 构建，`/static/reference.html` 200 保留基准 6d01732）。
  - 对照基准：参考页 `/static/reference.html` 与 Vue 页在 1440×900 截图 `.cc/fidelity/core-shell-reference.png` / `core-shell-vue.png`（交互后 `core-shell-vue-open.png`、移动端 `core-shell-vue-375.png`）；逐项核对顶栏（品牌/连接胶囊/搜索/工作台/服务端托管/新建查询/连接标签/对象/功能/历史/预览/?/主题/头像）、连接标签栏（连接+系统，含满溢压缩）、四面板默认停靠（对象左 264、功能顶、历史+预览右 300）、顶栏功能卡片 2×9=18 项（`side-mods grid-wrap two-row tight xtight`，卡片两行竖排、无重叠 `moduleOverlaps=0`、无溢出 `overflowRows=0`，`数据库 · 18` / `系统 · 10` 计数正确）、右侧历史真实 `/api/history` 50 条、预览面板真实列结构、状态栏（连接/事务/编码/时钟）。查询编辑器与表数据网格本轮仅提供真实可运行的基础面板（完整 Query 工作台与表数据编辑属于后续清单项）。
  - 真实后端：连接弹窗 8 类型选择 / SQLite 联动禁用主机用户 / 真实 `POST /api/connect` 测试连接（`✓ 连接成功 · SQLite`）/ `POST /api/connections` 保存 / `POST /api/connections/update` 编辑 / `POST /api/connections/delete` 删除（对象树右键，实测 count 7 还原）；连接胶囊 popover 7 个连接真实切换；对象树按 `/api/connections/open` → `/api/meta/schemas|tables|views|routines|triggers|events`、`/api/mongo/collections`、`/api/redis/keys` 懒加载（7 引擎逐一实测：MySQL 14 表 / PG 24 表 / Oracle / SQL Server 分组 / SQLite 1 表 / Mongo 2 集合 / Redis 1 键）；停靠菜单/拖拽导轨/面板改宽（`uvcat.layout` / `uvcat.sizes` 持久化）、工作台新建-切换-删除（`uvcat.ws`）、主题切换（`uvcat.theme`）、全局搜索（仅已打开连接，点击定位并打开真实表）、连接标签栏隐藏合并视图。`interactions` 实测切换连接 30ms、boot+对象树首屏 260ms、longtask 0、未捕获 JS 错误 0、API 请求 22–50 条/36–52 KB。
  - 验证命令与结果：`python3 .cc/probe_vue_shell_full.py` → `PASS 38 FAIL 0`（截图 + 断言原始输出）；`python3 tests/tools/check_routes_docs.py` → `OK 52 个路由族与 README 一致`；`python3 scripts/verify_connections.py` → `PASS 39 FAIL 0`；`python3 scripts/verify_connections_io.py` → `PASS 55 FAIL 0`；`python3 scripts/verify_perf.py` → `PASS 9 FAIL 0`。验证后已重启服务并删除遗留 `verify-conn`，`/api/connections` 恢复 7 个 `local-*`。
- [x] **查询工作台（SQL 编辑器与结果）**（2026-12-18）：对照参考页 6d01732 完整还原并接入真实后端。新增 `frontend/src/components/QueryPane.vue`、`SnippetModal.vue`、`ExplainModal.vue` 与 `query.js` / `gridfit.js` / `format.js`，并在 `store.js` 接入真实查询执行、停止与事务。
  - 截图对照：`.cc/fidelity/query-reference.png`（基准实跑 SELECT 6 行）vs `query-vue.png`（Vue 真实 information_schema 12 行）；查找替换 `query-find-reference.png` / `query-find-vue.png`；另存 `query-vue-error.png`、`query-vue-running.png`、`query-explain-vue.png`、`query-snippets-vue.png`、`query-vue-375.png`、`query-perf-1000.png`。逐项核对：工具栏 7 按钮文案一致（运行 Ctrl+Enter / ■ 停止 / 解释 / 格式化 / 查找替换 / 片段库 / 保存为片段）；编辑器行号 gutter、语法高亮 pre+透明 textarea 叠加与滚动同步、状态栏 Ln/Col、选中文本变「运行已选择 N 字符」；查找替换两行面板（1/3 计数、↑↓、区分大小写、替换/全部替换、当前匹配橙色其余黄色 mark）；结果栏（执行成功/行数/用时/最后执行/未截断/选中片段/N 条语句/导出）；结果网格（# 行号、列名+类型子标签、数值右对齐、NULL 斜体、status 胶囊、行选中、列宽拖动与双击复位）。
  - 真实后端：`POST /api/query` 单条/多语句 `results[]`/错误原文；`POST /api/cancel` 停止（SELECT SLEEP(3) 实时耗时 300ms→600ms，停止后显示已停止且连接仍可查询）；`POST /api/explain` 执行计划弹窗（真实 MySQL query_block JSON 486 字符）；`POST /api/export` 真实 CSV 下载（22 字节、Content-Disposition）；`GET/POST /api/snippets`、`/api/snippets/delete` 片段库（39 内置 + 保存/搜索/填入/执行/删除，执行 `SELECT 42 AS answer` 在新标签返回 42）；`/api/tx/autocommit|begin|commit|rollback` 状态栏事务（自动→手动+开始事务→提交→开始事务→回滚→自动提交）；查询历史面板 `/api/history` 自动刷新。
  - 验证与性能：`python3 .cc/probe_query_full.py` → `PASS 40 FAIL 0`（点击→结果可见 61ms / 66ms、longtask 0、JS 错误 0）；`python3 .cc/probe_query_perf.py` → `PASS 6 FAIL 0`（API 1000 行 3–7ms / 29,322 字节；点击→1000 行结果可见 46–71ms，DOM 限量渲染 500 行 2000 单元格，操作期间 longtask 0）；`python3 tests/tools/check_routes_docs.py` → `OK 52 个路由族与 README 一致`；`python3 scripts/verify_perf.py` → `PASS 9 FAIL 0`；`python3 scripts/verify_history.py` → `PASS 114 FAIL 0`。前端 `npm --prefix frontend run build` 产出 `index-CEiu_7F3.js` + `index-BKVOp_KS.css`，`web/` 已同步 `build/web/`（`/` 引用 Vue 构建、`/static/reference.html` 200）；验收后已 `uvcat-restart.sh` 恢复默认服务与 7 个 `local-*` 连接。
  - 说明：参考基准查询页无结果行右键菜单/排序/筛选/分页与 SQL 收藏夹界面（仅 RBAC 权限键 `query.favorites`），按 100% 对齐不新增；历史面板已接真实 `/api/history`。
- [x] **表/集合数据网格与编辑**（2026-12-18）：对照参考页 6d01732 完整还原表 / 集合数据工作区并接真实后端。新增 `frontend/src/components/TablePane.vue`、`FilterNode.vue` 与 `table.js`，`store.js` 的 `openTableTab` / `loadTableTab` 走 `/api/query/page`（按引擎分页 + count）、`/api/meta/columns`（类型/PK/注释/可空/默认/AUTO_INCREMENT）与 `/api/mongo/find`（集合 3 行）。
  - 截图对照：`.cc/fidelity/table-reference.png`（基准 users 表）vs `table-vue.png`（真实 `devdb.uvcat_grid_ui` 120 行）；筛选面板 `table-filter-reference.png` vs `table-filter-vue.png`；SQL 模式 `table-sql-vue.png`；Blob 查看 `table-blob-vue.png`；Mongo 集合 `table-mongo-vue.png`；移动端 `table-vue-375.png`。逐项核对：工具栏 11 个按钮（编辑已锁定/新增行/删除/提交更改/回滚/显示设置/刷新/导出/筛选(N)/SQL/停止 + 执行状态 + 分页）；列头 PK 徽标 + 字段类型 + 字段注释 + 升序/降序/未排序角标（点击排序）；筛选构建器（字段/操作符/值、AND/OR、可嵌套括号条件组、勾选生效/取消忽略灰显、实时 SQL 预览与复制、行数 LIMIT 应用、清空、执行筛选带进度/停止/最后执行时间）；SQL 模式（语法高亮、可编辑、选中片段显示「运行已选择」并只执行选中）；单元格解锁编辑 / Enter 提交 / 回滚 / 退出「编辑已锁定」灰显兜底；新增行（占位符含自增列）、删除行、提交更改（待提交徽标与计数）；行/列选择与 Ctrl+C/Ctrl+V、单元格矩形连选 TSV、列全选/粘贴填充；行右键（复制行/数据/标题/INSERT/UPDATE/新建查询/分隔符切换/删除行）与列右键（复制列/全选/升序降序/清除排序）；分页 50 行/页；显示设置 6 项（列注释/字段类型/主键标记/排序角标/行号列/紧凑行高，`localStorage.uvcat.displayPrefs` 持久化）；Blob 单元格双击弹窗（文本+十六进制预览、下载原始文件，真实 `/api/cell/blob`）；导出 CSV（`/api/export`）。
  - 真实后端与缺陷整改：`/api/query/page`（`has_more/total/columns`）、`/api/edit/batch`（`update_cell`/`insert_row`/`delete_row`，`use_transaction:true`）、`/api/cell/blob`、`/api/meta/columns`。本轮修掉 5 个真机缺陷：① 打开表首屏卡「加载中…」——`loadTableTab` 收到的是 raw tab 对象，写属性不触发 Vue 响应，改为传 `ctx.tabs[...]` 的响应式代理；② SQL 模式返回子集列后回到表模式列错乱——首次元数据缓存 `_metaCols`，结果列变化时按列名合并类型/PK/注释；③ 刷新应回到表数据（对齐参考 `tbRef → applyFilter`），不再重播 SQL 模式结果；④ Blob 查看读到字面量 `[BLOB]`——新增 `TB.blobSQL` 直接 SELECT 原始列；⑤ PostgreSQL 被当成 MySQL（生成反引号）——`normKind` 未识别后端返回的 `kind:"postgres"`，已补齐。其余：`表头` 提交/回滚按钮改用 `v-show` 与参考 DOM 一致（隐藏但存在），`show` 切换显示设置/撤销确认等交互与参考一致。
  - 验证与性能：`.cc/probe_table_full.py` → `PASS 40 FAIL 0`（真实 MySQL：打开表 51ms、筛选执行 4–6ms、SQL 模式 10ms/5ms、分页第 2 页首行 id=51 / 第 3 页 20 行首行 id=101、排序升序 [3.00,6.00,17.00] 降序 [989.00,986.00,972.00]、编辑→回滚→提交落库回读 `[['user001-edit']]`、新增行回读 `[['121','user121','active','0.00','added-by-ui']]`、删除后后端 COUNT=120、单元格 2×2 连选复制 `"user001\tactive\nuser002\tactive"`、粘贴 `['pastedA','pastedB']` 可回滚、显示设置关闭注释后 `.ccmt` 4→0→4 并落 `localStorage`、BLOB 弹窗十六进制 `48 65 6c 6c 6f 20 75 76 63 61 74 |Hello uvcat|`、全流程 longtask 0 / JS 错误 0、375px `scrollWidth===375`）；`.cc/probe_table_engines_ui.py` → `PASS 11 FAIL 0`（PostgreSQL `public.orders` 2 行 / SQLite `main.users` 3 行 / Oracle `UVDETX.c_vehicle` 50 行共 95,751 / SQL Server `dbo.uvcpp_db_types` 1 行 / MongoDB 集合 `users` 3 行，全无 JS 错误）。回归与门禁：`scripts/verify_paging.py` PASS 89 / `verify_batch_edit.py` PASS 12 / `verify_edit.py` PASS 22 / `verify_binary_cell.py` PASS 61 / `verify_perf.py` PASS 9 / `tests/tools/check_routes_docs.py` OK 52 路由族；`.cc/probe_query_full.py` 回归 PASS 40。前端构建 `index-BU59I8jr.js` 已同步 `build/web/`，`web/index.html` 与 `build/web/index.html` sha256 一致（`6800f413…`），`/` 提供 Vue 构建，`/static/reference.html` 200 保留基准。验证后已删除验收临时表并按 `local-*` 7 个连接恢复服务。
- [ ] **设计表 / ER 图 / 对象操作**：对照参考页还原设计表（字段/类型/可空/默认/注释/索引/外键/预览 DDL/应用更改）、ER 图、右键菜单（打开/设计/重命名/清空/删除/导出 SQL/新建库/表/视图/例程）、SQL 导出弹窗；真实后端。
- [ ] **备份与还原**：对照参考页完整还原（UVB/原生/两者、整库/选定表/仅结构、工具路径与额外参数、服务端默认存储、最近备份列表、还原/下载/删除、上传还原）；真实后端；截图对照。
- [ ] **结构对比 sync-struct**：对照参考页全部控件/结果/执行同步/差异高亮；真实后端。
- [ ] **数据同步传输 sync-data**：对照参考页三页签、模板库、任务进度/取消/续传/轮询；真实后端。
- [ ] **导入向导 import**：对照参考页全部步骤、格式、映射、预览、进度、结果；真实后端。
- [ ] **导出 export**：对照参考页全部格式/列/筛选/预览/下载；真实后端。
- [ ] **任务调度 schedule**：对照参考页列表/新建/编辑/启停/删除/立即执行/运行历史；真实后端。
- [ ] **服务器监控 monitor**：对照参考页全部卡片/图表/进程/变量/状态/锁/慢查询/结束会话/修改变量；真实后端。
- [ ] **安全与审计 security**：对照参考页所有页签与弹窗、危险拦截规则、审计/审批/隐私/Skills；真实后端。
- [ ] **BI 图表 bi**：对照参考页图表/仪表板布局、配置表单、预览、刷新；真实后端。
- [ ] **数据字典 dictionary**：对照参考页筛选/分组/搜索/导出；真实后端。
- [ ] **查询构建器 query-builder**：对照参考页所有面板/控件/预览/执行；真实后端。
- [ ] **数据脱敏 masking**：对照参考页三页签全部表单/预览/确认；真实后端。
- [ ] **数据生成 generate**：对照参考页表单/字段配置/预览/执行/Profile 管理；真实后端。
- [ ] **数据剖析 profile**：对照参考页列选择/统计表/空态；真实后端。
- [ ] **代码片段 snippets**：对照参考页列表/分组/编辑/插入/复制/移动端；真实后端。
- [ ] **数据模型 models**：对照参考页模型列表/画布/逆向/正向/保存/删除；真实后端。
- [ ] **用户角色 user-roles**：对照参考页用户列表、新建、角色与权限矩阵、弹窗；真实 `/api/security/*` 全量实现。
- [ ] **数据库用户 db-users**：对照参考页各引擎分页/列表/权限/主机/角色/创建/删除等全部操作；真实后端。
- [ ] **Redis 工作台 redis**：对照参考页键树/类型/值查看编辑/TTL/新增/删除/命令；真实后端。
- [ ] **MongoDB 工作台 mongo**：对照参考页集合/文档/查询/编辑/新增/删除/索引；真实后端。
- [ ] **命令窗口 sqlcmd / rediscli / mongosh**：对照参考页完整还原标签、历史、补全、快捷键、结果表格/文本；真实执行原文与错误；截图对照。
- [ ] **终端命令窗口 terminal**：对照参考页布局与交互；后端若缺 shell/PTY 执行接口必须真实补齐，否则标冲突（不得留模拟输出）。
- [ ] **API Keys**：对照参考页完整列表/新建/轮换/启停/使用记录/权限配置；真实后端。
- [ ] **MCP / Skills**：对照参考页全部 Tab/列表/安装/上传/下载/启停/MCP 调试；真实后端。
- [ ] **表空间 tablespace**：对照参考页列表/维护/创建等全部操作；真实后端。
- [ ] **事件 events**：对照参考页列表/新建/编辑/启停/删除/DDL；真实后端。
- [ ] **触发器 triggers**：对照参考页列表/查看/新建/删除/DDL；真实后端。
- [ ] **导出 SQL 文件 sqldump**：对照参考页流程与选项；真实后端。
- [ ] **帮助与关于 help-about**：对照参考页全部区块/版本信息/链接；保持一致。
- [ ] **个人账号 / 用户抽屉 / 权限门控**：对照参考页头像菜单、个人账号、我的访问 Key、用户角色抽屉、无权限提示；真实后端。
- [ ] **全局终检**：所有清单 `[x]`/冲突列明；参考 vs Vue 全模块截图留档；真实后端测试套件、性能（verify_perf）、路由检查全过；Vue 构建产物与 `build/web/` 一致；汇报并暂停巡检。

## 冲突记录

（格式：模块 — 参考要求 — 当前后端能力/原因 — 证据 — 建议）
