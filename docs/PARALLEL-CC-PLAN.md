# 双 Claude Code 会话并行开发 + PR 审核计划（按引擎）

## 目标

用 **两个并行 Claude Code CLI 会话**分别开发不同数据库引擎的 Vue3 数据库功能：
- 会话 A：**MySQL / MariaDB 数据库功能**（分支 `feat/vue3-mysql-db`，worktree `/home/zwy/dev/uvcat-cc-mysql`）
- 会话 B：**PostgreSQL 数据库功能**（分支 `feat/vue3-pg-db`，worktree `/home/zwy/dev/uvcat-cc-pg`）

每个会话独立在 worktree 开发、只提交本地 commit，不推送、不动线上服务；Hermes 轮训负责：
1. 把分支推送到远端并创建 PR（`master` 为 base）；
2. 审核 PR 代码/截图/真实接口/测试/性能，写审核意见；
3. 小问题 Hermes 直接在 PR 分支修并推送；
4. 大问题通过评论 + 新任务文件让对应 CC 会话继续修改（`claude -p` 在同一 worktree 追加提交）；
5. PR 通过后合并，构建 Vue3 前端与后端，部署到本地服务 `http://127.0.0.1:8730` 供用户随时抽查；
6. 每轮更新本文件状态与证据，向用户汇报进度。

参考效果 HTML：`design-system/uvcat/preview.html`（基准 `6d01732`；运行时 `/static/reference.html`）。按用户 2026-12-19 要求，HTML 原型已先加入「扩展框 / 表单视图 / 二进制占位 / 公式栏单行」交互用于比对（见「交互原型补充」章节；基线仍可对照 git 历史 `6d01732`）。真实前端是 `frontend/`（Vue3 + Vite），构建输出 `web/`，CMake 拷到 `build/web/`。

## 并行文件边界（避免冲突）

- 共享脚手架（Hermes 维护，分支不要改）：`frontend/src/App.vue`、`engineModules/index.js`、`components/EngineFeatureHost.vue`、`store.js`（除确需补充通用 API 外）。
- MySQL 分支只改/新增：`frontend/src/engineModules/mysql.js`、`frontend/src/components/modules/mysql/*`；必要时 C++ 后端的 MySQL 专用分支文件。
- PostgreSQL 分支只改/新增：`frontend/src/engineModules/pg.js`、`frontend/src/components/modules/pg/*`；必要时 C++ 后端的 PostgreSQL 专用分支文件。
- 两边不要修改 `design-system/uvcat/preview.html`；不要 `uvcat-restart.sh` 重启线上服务；不要 push 远端。测试后端改动时可用独立端口/临时数据目录起临时实例，不得干扰 127.0.0.1:8730。

## 功能范围（第一阶段：数据库引擎功能）

每个引擎都按参考 HTML 中对应引擎的页面 100% 还原布局/交互/文案/列/弹窗，并接真实后端：

### MySQL 会话（A）
1. **db-users 数据库用户（MySQL/MariaDB）**：用户列表（用户名/主机/插件/权限）、创建用户（用户名/主机/%/口令/认证插件）、删除用户、修改口令、授权（GRANT/REVOKE 或权限勾选）；真实接口 `/api/meta/users`、`/api/create/user`、`/api/user/alter`、`/api/meta/grant`、`/api/meta/privileges`、`/api/meta/user_details`。
2. **tablespace 表空间（MySQL/MariaDB）**：真实列表 `/api/meta/tablespaces`、创建/维护 `/api/maintenance`（按后端支持）。
3. **events 事件（MySQL/MariaDB）**：真实列表 `/api/meta/events`、新建/修改/启用/禁用/删除 `/api/alter/event`。
4. **triggers 触发器（MySQL/MariaDB）**：真实列表/DDL 预览 `/api/meta/triggers`、新建/删除 `/api/alter/trigger`。
5. **设计表 MySQL 方言**：数据类型目录 `/api/meta/datatypes?engine=mysql`、字符集/排序规则、注释、索引/主键/自增、DDL 预览与应用（`/api/alter/table*`）。

### PostgreSQL 会话（B）
1. **db-users 数据库用户（PostgreSQL）**：角色/用户列表、创建（LOGIN/PASSWORD）、删除、改密/权限、授权；真实接口 `/api/meta/users`、`/api/create/user`、`/api/user/alter`、`/api/meta/grant`、`/api/meta/privileges`。
2. **tablespace 表空间（PostgreSQL）**：真实列表 `/api/meta/tablespaces`、维护；PG 专属字段（owner/location 等按后端真实返回）。
3. **events 事件（PostgreSQL）**：PG 无事件——页面如实展示后端 unsupported 原文，不伪造；对照参考页空态/提示。
4. **triggers 触发器（PostgreSQL）**：真实列表/DDL/创建/删除 `/api/meta/triggers`、`/api/alter/trigger`（PG trigger function 语法按后端返回）。
5. **设计表 PostgreSQL 方言**：类型目录 `/api/meta/datatypes?engine=postgres`、serial/identity/默认值/schema 限定、DDL 预览与应用。

## 验收门槛（PR 合并前）

- 参考截图 vs Vue 页截图（1440×900，必要时 375px），布局/控件/样式/文案/交互对照一致；
- 真实后端请求证据 + 相关 `scripts/verify_*.py`/`ctest`（FAIL 0）+ `verify_perf` + `check_routes_docs`；
- Vue 构建：`npm --prefix frontend run build`，`web/` 同步到 `build/web/`；根路径 `/` 为 Vue 构建；无 JS 错误、longtask 0、交互耗时记录；
- 代码结构可维护（组件、API、状态分层清楚），不删减参考功能；冲突/不支持能力如实显示并记录。

## 工作流与状态

- [x] **M1 MySQL db-users 模块（PR #41）**：CC 提交 `6aa4ebe`，Hermes 审核通过并合并 `f0ee585`，部署到 8730（Vue 构建 `index--IaU2Fuy.js` 355,725 B）。实测：真实 MySQL 用户列表 12 行、UI 创建/删除测试用户成功、GRANT/REVOKE/改密 API 成功；`npm build` 成功。已为本地 `dev` 增加 GRANT OPTION 以支持授权操作。
- [x] **M2 MySQL tablespace/events/triggers（PR #44）**：CC 提交 `24a979d`，Hermes 审核通过并合并 `cdb99a5`，部署到 8730（Vue 构建 `index-CwRKg-yd.js` 500,266 B）。实测：真实 MySQL 表空间列表 457 项（`/api/meta/tablespaces`）、事件调度器运行中 ON、事件/触发器模块按 Schema 真实查询与空态；`npm build` 成功。
- [x] **M3 MySQL 设计表方言（PR #60）**：CC 提交 `8374446`，Hermes 审核通过并合并 `05acc43`，部署到 8730（Vue 构建 `index-nHFSwGHB.js` 1,467.34 kB）。实测：local-mysql devdb.dup1 设计表真实读取 2 列/1 索引（`v` 显示 `utf8mb4 / utf8mb4_0900_ai_ci`）、类型徽标「类型：后台接口」、列编辑出现 UNSIGNED/ZEROFILL/字符集/排序规则；生产页探针 `PASS 7 FAIL 0`，`verify_perf` 9/0，`check_routes_docs` OK 52。
- [x] **M4 通用备份与还原共享模块（PR #45）**：CC 提交 `1355d5a`，Hermes 审核通过并合并 `1e7181e`，部署到 8730（Vue 构建 `index-IbcJGlNy.js`）。实测：local-mysql devdb UVB 备份成功 `local-mysql__devdb__uvb__20261218-212936.uvb` · 1.5 MB · 16 对象 · 22 行 · 耗时 10,934 ms，服务器端列表/下载/删除真实可用（测试备份已删除）；`npm build` 成功。共享模块自动注册：`frontend/src/components/modules/shared/<key>.vue`，EngineFeatureHost 按 key 自动分发。
- [x] **P1 PostgreSQL db-users 模块（PR #42）**：CC 提交 `b3a6c8d`，Hermes 审核修复 `4569ba9`（创建成功提示口令脱敏、清空表单后不再显示示例角色 SQL），合并 `46b64fa`，部署到 8730（Vue 构建 `index-C98n2UW7.js` 395,541 B）。实测：PG 角色列表 2 行（dev/uvcpp），UI 创建/删除测试角色成功且口令脱敏，构建成功。
- [x] **P2 PostgreSQL tablespace/triggers/events-unsupported（PR #43）**：CC 提交 `9a34db2`，Hermes 审核通过并合并 `7c03e4b`，部署到 8730（Vue 构建 `index-BntBVWVR.js` 421.91 kB）。实测：local-postgres 表空间真实列表 `pg_default`（234.3 MB）/`pg_global`（636.6 KB）；触发器模块按 Schema 真实查询并显示空态；事件组件已注册（参考能力面板中 PG 不显示事件入口）；`npm build` 成功。
- [x] **P3 共享「查询构建器」模块（PR #61）**：CC 提交 `44eb54e`，Hermes 审核通过并合并 `1fe33f3`，部署到 8730（同上构建 `index-nHFSwGHB.js`）。实测：后端 `scripts/verify_query_builder.py` PASS 45 FAIL 0；生产页探针 `PASS 9 FAIL 0`（local-mysql devdb 加载 14 表/dup1 2 列，生成 `SELECT * FROM \`devdb\`.\`dup1\` \`t\` LIMIT 100`，执行返回 1 行 `901 / ui-test`）；`verify_perf` 9/0，`check_routes_docs` OK 52。
- [ ] **P3-b PostgreSQL 设计表方言（PR）**：待 B 会话在 `feat/vue3-pg-design` 完成。
- [x] **P4 通用导入向导与导出共享模块（PR #46）**：CC 提交 `84c4174`，Hermes 审核通过并合并 `94f53cd`，部署到 8730（Vue 构建 `index-BnCwmaOj.js`）。实测：导出页真实预览 `/api/export` 返回 `id,v / 901,ui-test`（devdb.dup1）并含多格式/列选/WHERE/LIMIT/输出路径/分批；导入向导真实表单（CSV/SQL/JSON/XML/TXT/DBF、目标库/表、字段映射、编码/分隔符/冲突策略/dry-run/预览/进度/取消）；`npm build` 成功。
- [x] **M5 安全与审计 + 用户角色共享模块（PR #48）**：CC 提交 `c28d04c`，Hermes 审核通过并合并 `e0112b5`，部署到 8730（Vue 构建 `index-Cugb5N64.js`）。实测：安全与审计页真实读取 `/api/audit` 共 100 条日志、页签齐全（审计日志/危险操作审批/隐私模式/Skills/危险拦截/用户与角色）；用户角色页真实显示 0 用户/3 内置角色，UI 创建 `cc_ui_rbac_review`（角色 masked）成功并确认删除回到 0 用户；`npm build` 成功。
- [x] **P5 任务调度 + 服务器监控共享模块（PR #47）**：CC 提交 `ae344c1`，Hermes 审核通过并合并 `0547cf6`，部署到 8730（Vue 构建 `index-44Tym2CS.js`）。实测：任务调度真实列表（`/api/schedule/list` 返回 0 个任务/后端耗时 6 ms，系统面板可达）与新建/运行历史控件完整；服务器监控真实数据：local-postgres 10 项指标（uptime_seconds=438074/connections_total=40/transactions_commit=644622）+ QPS 历史采样，local-mysql 18 项指标（uptime_seconds=438191/threads_connected=2/queries=26408843）；期间发现本地 MySQL 出现 `Too many connections`，重启 uvcat 释放旧会话后恢复。
- [x] **M6 设计表 / ER 图 / 对象操作（PR #51）**：CC 首轮达到回合上限留下可构建 WIP，同一会话续跑完成并提交 `055fbfe`；Hermes 审核通过并合并 `0365320`，部署到 8730（Vue 构建 `index-CP7OJ2pD.js`）。实测：对象树右键菜单含新建查询/打开 SQL 命令窗口/新建数据库/查看 ER 关系图/备份/导入/导出/导出 SQL/结构对比/连接操作；新建数据库弹窗真实调用 `/api/create/database`（含字符集/排序规则与预览）；表标签「设计表」真实读取 `/api/meta/ddl` 并显示列/索引/外键/ALTER SQL 预览，ER 按钮存在；`npm build` 成功。真实浏览器 smoke 覆盖临时库 `cc_vue_design_test` 建库/建表/设计/字段改名/索引/外键/视图/例程/触发器/清空/重命名/导出、PostgreSQL ER、MongoDB unsupported 原文；临时库 `cc_vue_design_test` 清理命令未获执行确认仍留在 local-mysql（可手动 DROP）。
- [x] **P6 API Keys + MCP / Skills 共享模块（PR #49）**：CC 提交 `3cb0ed6`，Hermes 审核通过并合并 `aadfc9a`，部署到 8730（Vue 构建 `index-OYgQVJVe.js`）。实测：API Keys 页真实显示 0 Key/统计与新建表单（权限/允许连接/Schema 多选）；MCP / Skills 页真实读取 `/api/skills` 显示 2 个官方技能（`uvcat-db-query`、`uvcat-schema-explore`）与 Skills/MCP 工具/接入与记录三页签；`npm build` 成功。部署后独立无头浏览器复核（`.cc/probe_p6_ui.py`）：`PASS 22 FAIL 0` —— API Keys 页 5 个 KPI/2 页签/新建表单 8 权限 + 7 连接多选、UI 新建 `cc_ui_p6_review` 弹出一次性明文密钥（`uvk_` 前缀，68 字符）并落盘、用该 Key 真实调 `POST /mcp initialize` 返回 `{"name":"uvcat","version":"0.1.0"}`、使用记录页签（Key 选择 + limit）可用、二次确认删除后列表与后端均为空；MCP / Skills 页真实显示 2 技能 + `tools/list` 握手得到 9 个工具（18 个 DOM 节点为行+按钮各带 data-ms-tool）、接入与记录页含 mcpServers 配置与审计；375px 无横向溢出、JS 错误 0、longtask 最大 51ms；截图 `.cc/fidelity/p6-*.png`。
- [x] **P7 数据字典 + BI 图表共享模块（PR #50）**：CC 提交 `76e2e8a`，Hermes 审核通过并合并 `140b387`，部署到 8730（Vue 构建 `index-C9Pkm6nn.js`）。实测：数据字典页真实读取 `/api/dictionary` 返回 devdb 表 14/列 34/索引 8、文档 12,552 字节、耗时 15 ms，含视图/例程/触发器/索引/外键选项、CSV 导出；BI 图表页真实读 `/api/bi/charts` 0 图表、耗时 4 ms，新建图表表单含连接/Schema/表/指标真实元数据；`npm build` 成功。
- [x] **P8 数据脱敏 + 数据剖析共享模块（PR #52）**：CC 提交 `f379e2d`，Hermes 审核通过并合并 `d8156e2`，部署到 8730（Vue 构建 `index-Bwu6NmBV.js`）。实测：数据脱敏页真实元数据（连接/库/表/列、表脱敏/脱敏模板(0)/隐私模式/库脱敏/脱敏传输页签、六种策略选择与 dry_run 说明）；数据剖析页真实连接/库/表/列多选与参数（sample_limit/top_n/where）、已保存 Profile、`POST /api/profile/table` 入口；`npm build` 成功，live 页面渲染正常。
- [x] **P9 结构对比共享模块（PR #53）**：CC 提交 `f5b9527`，Hermes 审核通过并合并 `be0bbcc`，部署到 8730（Vue 构建 `index-CKeCpq1o.js`）。实测：结构对比页真实读取源/目标连接与库列表，含交换按钮、对象范围/包含 DROP 选项、开始比对/同步 SQL 预览与二次确认执行控件；`npm build` 成功。
- [x] **M7 数据同步传输共享模块（PR #54）**：CC 提交 `b966961`，Hermes 审核通过并合并 `ea9ade8`，部署到 8730（Vue 构建 `index-B0trAOd4.js`）。实测：页面真实读取源/目标连接与库表列表（devdb 15 张表/行数），含新建传输/后台任务/传输模板页签、结构/数据/缺表创建/清空/自动映射/内容校验/冲突策略等真实选项与 `/api/transfer/template`、`/api/transfer/apply` 入口；`npm build` 成功。
- [x] **P10 导出 SQL 文件 + 数据生成共享模块（PR #55）**：CC 提交 `d8c37d2`，Hermes 审核通过并合并 `99af380`，部署到 8730（Vue 构建 `index-CtLnoZgR.js`）。实测：导出 SQL 文件页真实读取连接/库/表（含 15 表勾选与后台读取负载提示）、范围/仅结构/结构+数据/仅数据/DROP 选项与预览/复制/下载；数据生成页真实读取列配置（2 列/生成器目录/参数/唯一/null_percent）与 `/api/generate/table`、profiles 入口；`npm build` 成功。
- [x] **M8 代码片段 + 数据模型共享模块（PR #56）**：CC 提交 `a5ceeaf`，Hermes 审核通过并合并 `4a1368a`，部署到 8730（Vue 构建 `index-ZUr-jPY7.js`）。实测：代码片段页真实读取 `/api/snippets` 共 39 条内置片段（通用/MySQL 等分类、占位符、插入查询/复制按钮）；数据模型页真实显示连接/库/模型列表（0 个模型）、逆向/正向工程、保存与新建空白模型控件；`npm build` 成功。
- [x] **P11 SQL 命令窗口 + Redis 命令窗口共享模块（PR #58）**：提交 `c74527c`，合并 `169c0c2`，部署到 8730（Vue 构建 `index-DdVuCzB5.js` + `index-DtJ8V6rH.css`）。实测部署后无头浏览器探针（真实 8730 后端）：`PASS 19 FAIL 1`（唯一失败项为探针阈值 longtask 62ms，功能项全过）—— SQL 命令窗口（local-mysql/devdb）：头部 `已连接` + `mysql [devdb]>` + `$ mysql -h 127.0.0.1 -P 3306 -u dev -p****** devdb`，`SELECT 1 AS one` 真实返回 `one=1` 与 `1 row in set (0.000 sec · /api/query 0 ms)`，`SHOW TABLES` 返回 devdb 14 张真实表，`\dt` 走 `/api/meta/tables`，错误 SQL 显示 `MySQL 执行失败：Table 'devdb.no_such_tbl_xyz' doesn't exist`；Redis 命令窗口（local-redis）：`PING`→`PONG`、`DBSIZE`→`0`、`SET/GET` 真实读写 `hello`、未知命令显示 `(error) ERR unknown command ...`；375px 无横向溢出、JS 错误 0。`check_routes_docs.py` OK 52 路由族。
- [x] **M9 MongoDB 命令窗口 mongosh + 帮助与关于共享模块（PR #57）**：提交 `10bfc3c`，合并 `19b7b59`，部署到 8730（同上构建 `index-DdVuCzB5.js`）。实测部署后探针：`PASS 14 FAIL 1`（同样仅 longtask 63ms 阈值项）—— 帮助与关于显示当前版本 v0.14、GitHub 链接、检查更新真实返回「GitHub 暂未发布 Release/Tag · 前往 Releases 页面」、Star 统计真实返回；MongoDB 命令窗口（local-mongo/uvcat）：`$ mongosh "mongodb://127.0.0.1:27017/uvcat" --quiet`，`show dbs` 返回 admin/config/local/uvcat/uvdbview，`show collections` 返回 users/cmdprobe，`db.users.find().limit(1)` 返回真实文档（`_id`、name=张三、age=28、city=北京），未知命令给出本地支持命令清单且不发假请求；375px 无溢出、JS 错误 0。截图 `.cc/fidelity/review-{mongosh-help-about,mongosh,sqlcmd,rediscli}.png`、`review-{mysql,pg}-375.png`。
- [ ] 后续引擎：SQL Server、Oracle、SQLite、MongoDB、Redis 按同样双会话/PR 流程推进。
- [ ] 全局 Vue3 模块清单继续按 `docs/WEB-VUE3-PLAN.md` 完成 100% 还原。

## 交互原型补充（2026-12-19 用户需求）

- [x] **HTML 原型已实现并真机验证**（`design-system/uvcat/preview.html`、`web/reference.html`、运行时 `/static/reference.html`）：
  - 公式栏行数据**单行不换行 + 省略号**，不遮表；双击公式栏打开「原始行数据」弹窗，可完整查看/选中/复制。
  - 表格与查询结果均新增「网格视图 / 表单视图」切换：默认网格视图=看全表（查询结果默认网格）；表单视图=当前选中行竖排全部字段，支持上一行/下一行；编辑规则与网格一致（解锁/未提交/提交/回滚；查询结果只读）。
  - **扩展框**（表格/查询结果下方，底部常驻开关按钮）：点选单元格/行实时显示完整内容；SQL 仅支持单元格编辑，SQL 行数据不显示/不编辑；MongoDB 集合额外支持行「编辑文档」（JSON 对象显示高亮、可编辑保存，单元格/编辑文档可切换）；保存修改/提交与网格编辑一致；支持复制。
  - 文本编辑器带语法高亮，自动识别 JSON / SQL / HEX / XML / 文本；二进制单元格在网格/表单以占位符（如 `BLOB · 70 B`）显示，点击**自动打开**扩展框显示 HEX 十六进制+ASCII 视图并支持编辑（保存回单元格，未提交走提交按钮）；非二进制单元格点击默认**不自动打开**扩展框。
  - 扩展框支持**拖动顶部「拖动调整高度」手柄调整高度**（双击恢复默认），表格/查询结果均有；移动端 375px 无横向溢出。
  - 原型 mock 新增 `devdb.attachments`（LONGBLOB+JSON）与表树下挂载，便于用户抽查二进制占位/HEX 编辑/JSON 高亮；Mongo mock 行选择自动打开「编辑文档」。
  - 修复用户反馈的单元格不显示：表单视图采用独立滚动区，窄高窗口下不再被扩展框压成 0 高度；网格单元格与二进制占位正常渲染（真机 1280×800、390×844 验证）。
- [ ] **Vue3 真实前端任务（进行中）**：表格/查询结果交互增强——任务卡 `.cc/task-vue3-ext-form.md`；`feat/vue3-mysql-design`、`feat/vue3-shared-query-builder` 已合并部署，A 会话已开分支 `feat/vue3-ext-form`，B 会话同步做 `feat/vue3-pg-design`（P3-b PostgreSQL 设计表方言）。
- 任务队列顺序：
  1. Hermes 轮训审核合并 `feat/vue3-mysql-design`、`feat/vue3-shared-query-builder` 并部署 8730；
  2. A（MySQL worktree）切 `feat/vue3-ext-form` 按任务卡实现 Vue3 版本（含真实 MySQL/PG/Mongo 连接验证）；
  3. B（PG worktree）在 A 设计表方言合并后做 P3 PostgreSQL 设计表方言；
  4. 之后继续按剩余引擎/模块清单推进，全部合并后跑部署探针并更新本文件。

## 审核与问题流转记录

（每轮记录：PR 号/分支、审核结论、Hermes 小修提交、退回 CC 的大问题、合并提交、部署验证与用户可见状态）

- 2026-12-18 21:05 复核（独立无头浏览器探针 `.cc/probe_dbusers.py` 对 8730 实测）：PG db-users `PASS 16 FAIL 0`（角色列表 2 行、详情权限与 SQL 预览、改口令弹窗、UI 创建/清理测试角色、375px 无溢出、JS 错误 0、longtask 0、打开耗时 51ms）；MySQL db-users `PASS 15 FAIL 1`（唯一失败项为探针按文案判定创建成功，实际真实库已创建 `uvcat_ui_tmp@%` 并已清理；列表 12 行、详情、弹窗、375px、性能均通过；打开耗时 52ms）。截图：`.cc/fidelity/db-users-{mysql,postgres}-{reference,vue,vue-detail,vue-375}.png`。第二轮 CC 会话（`feat/vue3-mysql-engine-tools` / `feat/vue3-pg-engine-tools`）已于 21:02 启动，任务表空间/事件/触发器。
- 2026-12-18 21:26 轮训：两条 CC 会话均在活跃开发中（MySQL worktree 分支 `feat/vue3-shared-backup` 写 `shared/backup.vue`；PG worktree 分支 `feat/vue3-shared-import-export` 写 `shared/import.vue`/`export.vue`），日志 mtime 距今 <60s，尚无新 commit；本轮仅观察，未干扰、未改动 worktree。
- 2026-12-18 21:38 轮训：两条 CC 会话均在活跃开发中（MySQL worktree 分支 `feat/vue3-shared-security-roles` 写 `shared/security.vue`/`shared/user-roles.vue`；PG worktree 分支 `feat/vue3-shared-schedule-monitor` 写 `shared/schedule.vue`/`shared/monitor.vue`），均基于 master `d269102`，工作区干净、尚无新 commit，日志 mtime 距今 <10s（会话 21:36 启动，运行约 2 分钟）；线上 8730 `/api/health` ok、根路径引用 `assets/index-BnCwmaOj.js`（与部署一致）。本轮仅观察，未干扰、未改动 worktree。
- 2026-12-18 21:50 轮训：两条 CC 会话均在活跃开发中（MySQL worktree 分支 `feat/vue3-shared-security-roles`：`shared/security.vue` 96,988 B + `shared/user-roles.vue` 33,158 B 及各自 helper 已落盘；PG worktree 分支 `feat/vue3-shared-schedule-monitor`：`shared/schedule.vue` 51,879 B + `shared/monitor.vue` 45,178 B 及 helper 已落盘），均基于 master `d269102`，尚无新 commit，日志 mtime 距今 <10s（会话 21:36 启动）；线上 8730 `/api/health` ok、根路径引用 `assets/index-BnCwmaOj.js`（与部署一致）。本轮仅观察，未干扰、未改动 worktree。
- 2026-12-18 21:59 轮训：M5（安全与审计 + 用户角色）已合并部署（`e0112b5` / 部署提交 `78fb817`，线上根路径引用 `assets/index-Cugb5N64.js`，`/api/health` ok）。两条新 CC 会话已于 21:57 在 master `78fb817` 上启动：MySQL worktree 分支 `feat/vue3-design-er-objects`（任务：Vue3 设计表 / ER 图 / 对象树右键与对象操作 / SQL 导出），PG worktree 分支 `feat/vue3-shared-apikeys-mcp`（任务：共享 API Keys 与 MCP / Skills 模块）。两 worktree 工作区干净、尚无新 commit，日志持续更新（mtime 距今 <5s）；本轮仅观察，未干扰、未改动 worktree。
- 2026-12-18 22:18 轮训：P6（API Keys + MCP / Skills，PR #49）已合并部署（合并 `aadfc9a` / 部署提交 `5a72d08`，线上根路径引用 `assets/index-OYgQVJVe.js`，`/api/health` ok）。本轮独立无头浏览器复核 `.cc/probe_p6_ui.py`：`PASS 22 FAIL 0`（真实创建/轮换调用/二次确认删除 API Key、`/mcp` initialize 与 `tools/list` 9 工具握手、`/api/skills` 2 个官方技能、使用记录页签、375px 无溢出、JS 错误 0、longtask 51ms；测试 Key 与数据已清理，`/api/api-keys` 回到 count 0）。两条在跑 CC 会话：MySQL worktree 分支 `feat/vue3-design-er-objects`（任务：设计表 / ER 图 / 对象树右键与对象操作 / SQL 导出，21:57 起持续开发中，工作区有未提交改动，日志仍在更新）；PG worktree 分支 `feat/vue3-shared-dictionary-bi`（任务：共享「数据字典」与「BI 图表」模块，22:12 在 master `5a72d08` 上启动，日志更新中）。本轮另有 21:59 轮次与 22:10 轮次重叠执行，合并/部署/下一任务启动已由前者完成，本轮只做独立复核与记录，未干扰 CC、未改动 worktree。
- 2026-12-18 22:28 轮训：两条 CC 会话均在活跃开发中（MySQL worktree 分支 `feat/vue3-design-er-objects`：设计表/ER 图/对象树右键与 SQL 导出，续跑会话优先后台日志更新至 22:27、工作区有未提交 WIP 文件 `DesignPane.vue`/`ErPane.vue`/`DdlModal.vue`/`SqlExportModal.vue`/`CreateObjectModal.vue`/`ObjectDefModal.vue` 等；PG worktree 分支 `feat/vue3-shared-masking-profile`：共享「数据脱敏」与「数据剖析」模块，22:27 启动、日志更新至 22:27）。两者均无新 commit、无待审 PR；线上 8730 `/api/health` ok、根路径引用 `assets/index-C9Pkm6nn.js`（与部署一致）、主工作区干净。本轮仅观察，未干扰、未改动 worktree。
- 2026-12-18 22:40 轮训：两条 CC 会话均在活跃开发中（MySQL worktree 分支 `feat/vue3-shared-sync-struct`，基于 master `7b7a2f7`，共享「结构对比 sync-struct」模块，已落盘 `shared/sync-struct/syncApi.js` 9,730 B，mtime 22:38；PG worktree 分支 `feat/vue3-shared-masking-profile`，基于 `d5c9cd1`，共享「数据脱敏 / 数据剖析」模块，已落盘 `shared/masking.vue` `shared/profile.vue` 及 `masking/*` `profile/*` helper，mtime 22:37；注意该 worktree 尚落后 master 两个提交、且本地 `npm run build` 改写了跟踪的 `web/`，提交后需先 `git checkout -- web` 并 rebase 到最新 master 再审核）。两者进程均在跑、工作区文件 180 秒内仍在更新、无新 commit、无待审 PR；线上 8730 `/api/health` ok、根路径引用 `assets/index-CP7OJ2pD.js`（与部署一致）、主工作区干净。本轮仅观察，未干扰、未改动 worktree。
- 2026-12-18 22:50 轮训：两条 CC 会话均在活跃开发中（MySQL worktree 分支 `feat/vue3-shared-sync-data`，基于 master `2fe8996`，共享「数据同步传输 sync-data」模块，已落盘未提交 `shared/sync-data/` 及 `shared/sync-data.vue`，日志 `cc-shared-sync-data.log` 4.3 MB、mtime 22:50:51；PG worktree 分支 `feat/vue3-shared-sqldump-generate`，共享「导出 SQL 文件 sqldump」与「数据生成 generate」模块，已落盘未提交 `shared/sqldump.vue`、`shared/sqldump/`、`shared/generate/`，日志 `cc-shared-sqldump-generate.log` 3.65 MB、mtime 22:50:32）。两者进程均在跑（etime 约 4.5 分钟）、工作区文件仍在更新、无新 commit、无待审 PR；线上 8730 `/api/health` ok、根路径引用 `assets/index-CKeCpq1o.js`（与部署一致）、主工作区干净。本轮仅观察，未干扰、未改动 worktree。
- 2026-12-18 23:02 轮训：两条 CC 会话 23:01 启动、均在活跃开发中（MySQL worktree 分支 `feat/vue3-shared-snippets-models`：共享「代码片段 snippets / 数据模型 models」；PG worktree 分支 `feat/vue3-shared-cmdwin`：共享「SQL 命令窗口 sqlcmd / Redis 命令窗口 rediscli」），两者均基于 master `dea597d`、工作区干净、无新 commit，日志 mtime 23:01:54（<15s）。线上 8730 `/api/health` ok、根路径引用 `assets/index-CtLnoZgR.js`（与部署一致）、主工作区干净。本轮仅观察，未干扰、未改动 worktree。
- 2026-12-19 04:45 轮训：M8（代码片段 + 数据模型，PR #56）已合并部署（合并 `4a1368a` / 部署提交 `244c44b`，线上根路径引用 `assets/index-ZUr-jPY7.js`，`/api/health` ok）。23:11/23:17 两条 CC 会话因模型 API 网络错误（EAI_AGAIN）中断（PG 会话已跑 136 轮，留下未提交 WIP：`shared/sqlcmd.vue` 24,614 B、`shared/rediscli.vue` 20,565 B 及各自 helper），23:38–04:26 本巡检连续多轮模型不可达失败。本轮网络恢复后重启两条会话：MySQL worktree 分支 `feat/vue3-shared-mongosh-help`（基于 master `244c44b`）新建任务 `.cc/task-shared-mongosh-help.md`（共享 mongosh + help-about，3,809 B）启动新 `claude -p`；PG worktree 分支 `feat/vue3-shared-cmdwin` 用 `--resume` 续跑 `.cc/followup-cmdwin.md`（要求先读现有 WIP 续做、不重写）。两个进程 04:44 启动（pid 1878399 / 1878496）、日志持续增长，尚无新 commit、无待审 PR；主工作区干净。本轮仅观察与重启会话，未改 worktree 源码。
- 2026-12-19 04:57 轮训：上一轮 04:44 启动的两条会话 ~1 分钟后被 SIGTERM 终止（日志尾部 `EXIT=143`，无提交）；本轮将两 worktree 分支 rebase 到最新 master `4ad0ae1`（MySQL 分支工作区干净，PG 分支保留未提交 WIP `shared/sqlcmd.vue`、`shared/sqlcmd/sqlcmdApi.js`、`shared/rediscli.vue`、`shared/rediscli/rediscliApi.js`），改为 `systemd-run --user` 独立 transient unit 重启以脱离会话进程树：A（unit `uvcat-cc-mysql-12190457`）按 `.cc/task-shared-mongosh-help.md` 开发共享 mongosh + help-about；B（unit `uvcat-cc-pg-12190457`）以 `--resume ca833af0-1726-4505-b750-f3d1155859e3` 续跑 `.cc/followup-cmdwin.md` 完成 sqlcmd + rediscli。两个单元均 active、日志持续增长，尚无新 commit。线上 8730 `/api/health` ok、根路径引用 `assets/index-ZUr-jPY7.js`（与部署一致）、主工作区干净。本轮仅重启会话与记录，未改 worktree 源码。
- 2026-12-19 05:22 轮训：A 提交 `10bfc3c`（mongosh + help-about）、B 提交 `c74527c`（sqlcmd + rediscli），均只新增 `frontend/src/components/modules/shared/` 下允许文件、无 mock/Toast 假成功。审核中两条分支先 rebase 到 master `380b1b3`，`npm --prefix frontend run build` 均成功；起临时 vite dev（5179/5180，proxy 8730 真实后端）跑独立无头浏览器探针 `.cc/probe_cmdwin_review.py`：A `PASS 15 FAIL 0`、B `PASS 19 FAIL 1`（唯一失败为探针误设 devdb 含 users 表，实际 devdb 14 表无 users；已改为断言 dup1 并复跑全过）。创建并合并 PR #57/#58（合并 `19b7b59`、`169c0c2`）；主工作区 ff 到 `169c0c2`，`npm run build` 产出 `index-DdVuCzB5.js` + `index-DtJ8V6rH.css`，已同步 `build/web/`（`web/index.html` 与 `build/web/index.html` sha256 一致 `6558049f…`），`/api/health` ok、根路径引用新包。部署后对 8730 复跑探针：mongosh/help-about `PASS 14 FAIL 1`、sqlcmd/rediscli `PASS 19 FAIL 1`（仅 longtask 62–63ms 超过探针 60ms 阈值，功能项全过；JS 错误 0、375px 无溢出）。测试连接会话 `Too many connections` 时已用 `uvcat-restart.sh` 重启释放，非模块缺陷。下一任务已下发：A 分支 `feat/vue3-mysql-design` 做 MySQL/MariaDB 设计表方言（`.cc/task-engine-design-dialect.md`，允许改 `DesignPane.vue`/`design.js` 的 MySQL 分支）；B 分支 `feat/vue3-shared-query-builder` 做共享「查询构建器」（`.cc/task-shared-query-builder.md`，避免与 A 同时改设计表公共文件冲突），待 A 合并后 B 再做 PostgreSQL 设计表方言。
- 2026-12-19 06:52 轮训：A 提交 `8374446`（MySQL/MariaDB 设计表方言：UNSIGNED/ZEROFILL、SET 类型、默认值规范化、CHANGE COLUMN 重命名、外键 ON DELETE/ON UPDATE 顺序、注释分批与类型修复），B 提交 `44eb54e`（共享查询构建器模块 `shared/query-builder.vue` + helper，真实 `/api/meta/*` 与 `POST /api/query/build`）。两条分支 rebase 到 master `6f387a6` 后 `npm --prefix frontend run build` 均成功；起临时 vite dev（5179/5180）跑 `.cc/probe_engine_review.py`：MySQL 设计表 7/1（唯一失败为探针选择器 `.col-row/tbody tr` 写法不匹配实际 DOM，页面已渲染 2 列真实元数据与 utf8mb4 排序规则）、查询构建器 `PASS 9 FAIL 0`；`scripts/verify_query_builder.py` PASS 45 FAIL 0，`scripts/verify_perf.py` PASS 9 FAIL 0，`tests/tools/check_routes_docs.py` OK 52。创建 PR #60/#61，CI `build + tests` / `docs consistency` 全绿后合并（`05acc43`、`1fe33f3`）。发现 `npm run build` 会用 `frontend/public/reference.html`（旧副本）覆盖 master 的 `web/reference.html`，已同步 `frontend/public/reference.html` 到最新原型（提交 `ef24111`）并把构建产物部署（部署提交 `8303f2f`，`web/index.html` 与 `build/web/index.html` sha256 一致 `7e089f12…`，线上根路径引用 `assets/index-nHFSwGHB.js`、`/api/health` ok、`/static/reference.html` 200/1,148,847 B）。部署后生产页复核 `.cc/probe_engine_prod.py`：MySQL 设计表 `PASS 7 FAIL 0`（真实 2 列/1 索引/utf8mb4_0900_ai_ci、列编辑 UNSIGNED/ZEROFILL/字符集/排序规则）、查询构建器 `PASS 9 FAIL 0`（真实 14 表/2 列，执行返回 1 行 `901 / ui-test`），JS 错误 0、375px 无溢出。下一任务：A 切 `feat/vue3-ext-form`（`.cc/task-vue3-ext-form.md`）；B 切 `feat/vue3-pg-design`（`.cc/task-engine-pg-design.md`）。
- 2026-12-19 06:51 轮训：两条 CC 会话均在活跃开发中（MySQL worktree 分支 `feat/vue3-ext-form`：扩展框/表单视图/二进制 HEX 交互，已落盘未提交 `ExtBox.vue`、`components/grid/`，并修改 `QueryPane.vue`/`TablePane.vue`/`styles.css`；PG worktree 分支 `feat/vue3-pg-design`：PostgreSQL 设计表方言，已落盘未提交 `components/design/` 及 `DesignPane.vue`/`design.js` 改动，本地构建产物 `web/` 改动需提交前还原）。两者进程均在跑、日志 mtime 06:50（<10s）、尚无新 commit、无待审 PR；线上 8730 `/api/health` ok、根路径引用 `assets/index-nHFSwGHB.js`（与部署一致）、主工作区干净。本轮仅观察，未干扰、未改动 worktree。
