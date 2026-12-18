# Web 前后端对接计划

目标：`design-system/uvcat/preview.html` 的功能模块全部接真实后端 `/api/*`，不再保留「模拟 / Toast 提示」作为操作结果。
执行方式：每个巡检周期完成 **一个** 未勾选项目，真实验证后在本文件勾选并提交。

**性能与不卡顿（硬性要求）**
- 所有列表/查询默认分页或限量（大表不得一次拉全量进浏览器或拼成超大 JSON）；重活（批量导入/导出/同步/备份/剖析/脱敏扫描）走后台工作线程/异步任务+进度轮询，不阻塞事件循环。
- 前端不得整页重刷或重复创建监听器/定时器；请求并行且可取消，长列表限制 DOM 行数或分页渲染，操作期间有明确 loading/禁用状态，页面操作响应不能卡住。
- 交互页面操作必须流畅：点击、切换模块/标签、筛选、输入搜索要立即反馈，不出现整页闪烁或长时间无响应；搜索/筛选输入做防抖，大列表分页或虚拟滚动，避免每次操作全量重建 DOM / 重复绑定监听器；同一数据请求去重并缓存，切换回已打开模块不重复拉全量；主线程避免同步大计算/大 JSON 解析（必要时分块或交给后端），单个交互任务尽量控制在 50ms 内。用浏览器实测点击到可见反馈的响应时间并附证据（或用 Performance 面板/打点记录无长任务）。
- 每项验收需记录实际耗时与规模证据（如接口返回 `elapsed_ms`、脚本耗时/行数/内存峰值、页面操作前后响应时间），并运行相关 `scripts/verify_*_perf.py` / `verify_perf.py`（涉及性能路径时）确认没有退化；发现卡顿或超大响应先修性能再勾选完成。

**硬性要求：全部后台功能也必须真实实现。** 不能只在前端拼页面或调用占位接口：
- 前端页面调用的每个操作都必须落到 C++ 后端真实逻辑并返回真实数据；后端路由若缺失、仅返回占位/模拟结果，或对应当前支持的后端引擎却返回「不支持」，必须在本轮直接到 `src/` / `include/uvcat/` 补齐实现，重新构建并重启服务。
- 每项必须至少有一条真实 API 请求结果作为验收证据（状态/行数/字节数/原始 JSON 摘录）；能用现成 `scripts/verify_*.py` 或 `scripts/run-all-tests.sh` 的套件要实际运行对应套件。
- 后端改动必须 `cmake --build build -j8` 通过并 `bash ~/.hermes/scripts/uvcat-restart.sh` 后验证；新增接口要跑 `python3 tests/tools/check_routes_docs.py`。
- 后端确实不支持的引擎/能力要如实返回并展示 `unsupported` 错误，不能伪造成功，也不能以「前端能点开」当作已完成。

## 通用约定

- 前端源文件：`design-system/uvcat/preview.html`，部署到 `build/web/index.html`。构建会覆盖 `build/web/index.html`，构建后必须重新复制。
- 后端源文件：`src/server.cpp` 等；修改后 `cmake --build build -j8` 并重启服务。
- 真实验证：用 `curl` / Python / 浏览器对本地 `http://127.0.0.1:8730` 发起真实请求，并记录原始返回或页面状态；不能只写「已通过」。
- 后端不支持的引擎：页面明确提示「该后端不支持」，不得伪装成功。
- 完成一个模块后同步更新此文件，提交时只包含相关代码与本文件。
- 全部项完成后做终检，暂停巡检任务并在汇报里给出最终状态。

## 已完成（基线）

- [x] 连接管理 / 对象树 / 打开表 / 查询执行 / 停止查询
- [x] 表数据编辑批量提交 / 设计表 DDL / 类型目录
- [x] SQL 导出（表右键 / 工具栏 / 功能模块）
- [x] Redis 工作台 / MongoDB 工作台
- [x] 备份与还原 / 导入向导 / 导出
- [x] 数据库用户 / 登录用户
- [x] 新建数据库（MySQL / PostgreSQL / SQL Server / Oracle / MongoDB 入口）

## 待对接模块（每轮完成一项）

- [x] **query-builder 查询构建器**（2026-12-18）：接 `POST /api/query/build`（生成 SQL + execute 执行）。真机验证：页面选 `local-sqlite`/`main`/`users`/列 id,name → 生成 `SELECT "t"."id", "t"."name" FROM "main"."users" "t" LIMIT 100`，执行返回 3 行（1 张伟 / 2 李娜 / 3 王强）；`limit=2000000` 时后端 400 原文「limit 必须在 0..1000000 之间」直接显示在错误区。连接/库/表/字段均来自 `/api/meta/schemas|tables|columns`，Redis/MongoDB 不在下拉内。
- [x] **后端能力核查（前置）**（2026-12-18）：逐项核查剩余模块后端接口在 `src/server.cpp` / `include/uvcat/` 的真实实现并做活体探针（127.0.0.1:8730，local-* 连接）。166 条显式 `app_` 路由 + 动态注册路由族（52 族与 README 一致，`tests/tools/check_routes_docs.py` OK 52）；`grep` 未发现占位/mock/伪数据实现。实测：`POST /api/profile/table` 200 ok 2.2ms（真实列统计）；`POST /api/dictionary` 200 ok 1.0ms（bytes 1581，含列/表）；`GET /api/snippets` count=39；`/api/bi/charts|dashboards` 200；`/api/admin/monitor` MySQL 13.5ms（uptime/connections/threads 等真实指标）、history/processes/variables/locks/slow_queries（123.9ms）均 200 真实数据；`/api/schedule/list` count=13；`/api/tasks/runs` total=500；`/api/transfer/jobs` 200；`/api/mask/templates`、`/api/privacy`、`/api/generate/table`（dry_run 样本 2 行）200；`/api/models` 200；`/api/audit`（entries 5）、`/api/approvals`、`/api/api-keys`、`/api/skills`（count=2）200；`/api/meta/tablespaces` MySQL catalog 21.8ms / PG 44.1ms；`/api/meta/events|triggers` 200；`/api/maintenance` analyze 200；`/api/sync/structure`（changes=0）、`/api/sync/smart` dry_run、`/api/transfer` dry_run 均真实返回；`/api/alter/event|trigger` 对不存在对象 `not_found`、SQLite 事件 `UNSUPPORTED`（如实报错）。Redis/Mongo 不支持项如实回 `unsupported`。真实验收套件全部 `FAIL 0`：verify_profile 52、verify_dictionary 79、verify_snippets 66、verify_dictionary_formats 15、verify_bi 23、verify_generator 93、verify_model 21、verify_maintenance 29、verify_tablespaces 70、verify_schedule 34、verify_schedule_ext 23、verify_tasks 46、verify_monitor 28、verify_processes 61、verify_slow 67、verify_server_vars 55、verify_masking 97、verify_mask_template 126、verify_object_edit 46、verify_admin 63（SKIP 1 环境性）、verify_ai_governance 98、verify_sync 17、verify_smart_sync 22、verify_transfer_job 13、verify_routine 23、verify_database_ops 14、verify_sync_perf 10（合计 PASS 1291）。性能实测：10k 行 MySQL 同步 1.307s、幂等二次 0.078s、增量 1000 改/500 插/500 删 0.328s、30 表结构同步 0.005s。顺带修复 6 个验收脚本因 `verify_create.ROOT_MYSQL` 改用凭据函数后仍 `ast.literal_eval` 解析导致的脚本崩溃（verify_monitor / verify_smart_sync / verify_database_ops / verify_routine / verify_realistic_env / verify_sync_perf），以及 verify_server_vars V3 依赖 dev 无 SUPER 的环境耦合（改为临时受限账号验证失败路径）。备注：后端无 shell/终端执行端点（terminal 模块留待后项按计划明确显示「不支持」）；SQL/Redis/Mongo 命令窗口对应 `/api/query`、`/api/redis/*`、`/api/mongo/*` 后端能力均在。
- [x] **profile 数据剖析**（2026-12-18）：接 `POST /api/profile/table`。真机验证：页面打开 2–4ms 可见、元数据 26–27ms 加载完；选 `local-sqlite/main/users` 剖析返回 3 行 / 5 列（non_null / nulls / empty / distinct / unique / min / max / Top 全部真实），列子集 `status` + `where id > 1` 返回 2 行、Top `active×1 · pending×1`；`local-mysql devdb.dup1` 返回 1 行 / 2 列（后端 1ms）；`local-postgres public.users` 返回 3 行 / 11 列（后端 5ms）；非法 `where nope_col = 1` 时把原始错误 `[failed] 统计总行数失败：SQLite 准备语句失败：no such column: nope_col` 红字显示在结果区且不显示假表格；`top_n=5000` 前端校验拒绝并 toast；Redis / MongoDB 不在下拉列表且页面写明不支持。性能修复：`devdb.lobprobe` 的 LONGBLOB 列剖析原来返回 33,554,981 字节 / 5068ms（整块二进制进了响应），改为二进制/大对象列不做 MIN/MAX 与 Top-N、所有 min/max/top 值截断到 256 字节后为 486 字节 / 1127ms；PG 5000/20000 行表剖析 14/34ms（sample_limit=1000 时 4/5ms）。浏览器实测（1440×900 无头 Chrome，`http://127.0.0.1:8730/`）：点击模块卡片到面板可见 2ms、列加载完成 27ms、点击「开始剖析」到结果表格可见 17ms（SQLite）/ 11ms（MySQL / PG），请求中按钮置灰显示「剖析中…」，`PerformanceObserver` longtask 0 条、无 JS 报错。验收：`python3 scripts/verify_profile.py` → `PASS 52 FAIL 0`；`python3 scripts/verify_perf.py` → `PASS 9 FAIL 0`（point 0.39ms / page_30k 1.6ms / smart_sync_30k 2215.8ms）；`python3 tests/tools/check_routes_docs.py` → `OK 52`；`cmake --build build -j8` 通过、`uvcat-restart.sh` 后 `health ok`；部署 `design-system/uvcat/preview.html` 与 `build/web/index.html` sha256 一致（`17863d18…c8c6615`）。
- [x] **dictionary 数据字典**（2026-12-18）：接真实 `POST /api/dictionary`（后端既有实现，`format=json/csv`，未改后端；计划里的 `GET` 以实际后端契约为准）。前端 `MODULE_RENDER["dictionary"]`（`preview.html` 末尾追加独立 IIFE）仅列 SQL 连接，连接/Schema 来自 `/api/meta/schemas`，切换连接/库或复选项自动加载，`format=json` 解析 `content` 真实列出对象（表/视图、引擎、列数、注释）与字段（列名/类型/可空/键/默认值/额外/注释），搜索 220ms 防抖、对象点击过滤、DOM 字段行默认 300 +「显示更多」追加 300、真实 `format=csv` 下载并挂 `window.__uvLastDictExport`。真机验证（1440×900 无头 Chrome，`http://127.0.0.1:8730/`）：点击模块卡片到面板可见 3ms；`local-sqlite/main` 加载 104ms，摘要 `表 1 · 列 5 · 耗时 0ms · 文档 1581 字节`，字段真实为 id/name/email/status/remark，搜索 `email` 后字段行 1；`local-mysql/devdb` 加载 101ms，摘要 `表 14 · 列 34 · 索引 8 · 耗时 23ms · 文档 12563 字节`，临时 330 列测试表场景（已删除）加载 65ms、`表 15 · 列 364 · 文档 88919 字节`、首页 DOM 300 行 +「显示更多（剩余 64 行）」点击后 364 行、搜索过滤 330 字段仍限 300 行+剩余 30、无长任务 `longtasks: []`、无 JS 错误；导出 CSV：`main_dictionary_20261218_115051.csv` 329 字节、`devdb_dictionary_20261218_115113.csv` 17386 字节 / 389 行，表头 `object_type,object_name,...`。验收：`python3 scripts/verify_dictionary.py` → `PASS 79 FAIL 0`；`python3 scripts/verify_dictionary_formats.py` → `PASS 15 FAIL 0`；`python3 tests/tools/check_routes_docs.py` → `OK 52`；部署 `design-system/uvcat/preview.html` 与 `build/web/index.html` sha256 一致（`28675ceb…31289`）。
- [x] **snippets 代码片段**（2026-12-18）：接真实 `GET/POST /api/snippets` 与 `POST /api/snippets/delete`（后端既有实现，未改后端）。前端末尾追加独立 IIFE 覆盖 `MODULE_RENDER["snippets"]`：真实列表（kind/来源/搜索防抖 220ms、服务端筛选、摘要计数与耗时）、新建/编辑弹窗（字段校验、保存中禁用、后端 `duplicate` 等原始错误显示在弹窗）、删除走全局敏感确认后真实调 `/api/snippets/delete`（内置片段不显示删除/编辑）、插入到查询 / 复制（使用完整代码，超长预览截断 1200 字符并注明）、DOM 默认 100 条 +「显示更多」；同时拦截 `#btnSaveSnip`（window capture）打开真实新建弹窗，并把列表镜像到 `localStorage["uvcat.snippets"]`，移动端「片段」Sheet/入口改为先刷新镜像再展示真实数据，Sheet 内新建/编辑/删除同样走真实接口。真机验证（1440×900 无头 Chrome，`http://127.0.0.1:8730/`）：打开模块到面板可见 5–12ms、首屏 39 条 1–10ms；搜索 `transaction` 245–246ms 得 1 条（`p-all-tx`），连续 3 次输入只发 1 次请求；新建「编辑验收片段」→ 共 40 条（内置 39 · 自定义 1），重名保存被后端拒绝并在弹窗显示「同一数据库类型下已存在同名片段: 编辑验收片段（HTTP 400）」；编辑后 `GET /api/snippets?builtin=false` 返回 remarks「网页已编辑」；删除经二次确认后列表回到 39 条且后端 count=0；插入到查询后活动 tab 为 `查询 N` 且 `#sqlInput` 为 `SELECT * FROM users LIMIT 3;`；`#btnSaveSnip` 打开新建弹窗并预填当前查询 `SELECT 42 AS answer;`（旧 `#snEditModal` 未出现）；移动端 375×812：底部导航「片段」打开 52ms、39 条全部为后端数据（首项 `Transaction block`，无 mock「分页查询」）、Sheet 内新建/删除后条目与后端 count 同步（40→39，count 1→0）、`scrollWidth===375`；`PerformanceObserver` longtask 0 条、无 JS 错误。性能规模：临时造 80 条自定义 + 1 条 2712 字节大片段共 120 条：打开到列表 8ms（后端耗时 3ms）、DOM 只渲染 100 条 +「显示更多（剩余 20 条）」、点击追加到 120 条 3ms、大片段预览 1230 字符带截断说明、筛选 80 条 251ms（220ms 防抖）。验收：`python3 scripts/verify_snippets.py` → `PASS 66 FAIL 0`；`python3 scripts/verify_perf.py` → `PASS 9 FAIL 0`（point 0.37ms / page_30k 2.4ms / smart_sync_30k 538.1ms）；`python3 tests/tools/check_routes_docs.py` → `OK 52`；部署 `design-system/uvcat/preview.html` 与 `build/web/index.html` sha256 一致（`e00b97b1…3b3a1`）。
- [x] **bi BI 图表**（2026-12-18）：接真实 `GET/POST /api/bi/charts`、`/api/bi/dashboards`（含 `/delete`）、`POST /api/bi/query`，后端既有实现未改（活体探针：`/api/bi/query` 结构化 + SQL 返回 `ok:true` 与真实 rows/sql，Redis 连接返回 `unsupported` 原文；错误如 `Table … doesn't exist` 原样显示）。前端末尾追加独立 IIFE 覆盖 `MODULE_RENDER["bi"]`：三个子页签「图表 / 新建图表 / 仪表板」，仅列 SQL 连接（Redis/Mongo 不进下拉）；图表页列出已保存图表（名称/类型/标题/更新时间/规格摘要）并可运行（POST `/api/bi/query` 用 `chart_name`）、编辑回填、二次确认后删除；新建页支持结构化（连接→库→表→字段多选分组 + 指标 function/column/alias 增删 + where 条件增删 + 排序 + limit 1..5000）与 SQL 两种模式，实时生成/执行并显示图表（bar/line/pie SVG）+ 结果表（默认 200 行，可「显示更多」每次 +200）+ 生成 SQL（可复制）+ 后端 `elapsed_ms`/前端耗时，失败原文红字展示不做假结果；仪表板页列出仪表板、新建弹窗（名称/标题/多选图表，POST `/api/bi/dashboards`）、「加载图表」按 widget 最多 8 个/并发 3 依次执行 `chart_name` 查询并渲染（每卡表格 ≤50 行），删除走二次确认。真机浏览器验收（1440×900 无头 Chrome，`http://127.0.0.1:8730/`，localStorage 清空全新会话）：打开模块到可见 18ms、初始空列表 3ms（`共 0 个图表 · 耗时 12ms`）；选 `local-sqlite/main/users`，勾选分组 `status`、默认指标 `COUNT(*) AS n`，点「查询并预览」到结果表可见 51ms（总 55ms，按钮期间禁用「查询中…」），返回 2 行 `active/2 · pending/1`，生成 SQL `SELECT "status", COUNT(*) AS "n" FROM "main"."users" "users" GROUP BY "status" LIMIT 100`，柱状图 SVG 正常；保存图表 152ms 出现卡片并 toast「已保存图表：自动化BI图表」（后端列表 `共 1 个图表`，卡片摘要「库 main · 表 users · 分组 status · 指标 COUNT(*) AS n」）；已保存图表点「运行」51ms 返回 2 行（标题「2 行 · 后端 0ms · 前端 3ms」）；SQL 模式输入 `SELECT name, id FROM users ORDER BY id` 53ms 返回 3 行（张伟/1、李娜/2、王强/3）；pie 图表 52ms 渲染饼图 SVG + 图例（active × 2 / pending × 1）；错误路径：SQL 查不存在表 53ms 显示原文 `SQLite 准备语句失败：no such table: no_such_table_xyz` 且不出假表格，`limit=99999` 被前端校验「limit 必须是 1..5000 的整数」拒绝；「编辑」回填名称/标题/bar/模式/schema=main/table=users/指标 COUNT(*,n)/分组 status 全对（203ms 内完成含元数据加载）；新建仪表板弹窗 3ms 打开，创建后列表出现「自动化BI仪表板 · 1 个图表」，加载图表 52ms 返回 2 行，删除经二次确认后后端列表归 0；图表删除同样经确认后归 0（全部 16 次真实 `/api/bi*` 请求记录在案，无 mock/伪成功）；全程 `PerformanceObserver` longtask 0 条、无 JS 报错/未处理 rejection；375×812 移动端 `scrollWidth===375`。规模/性能：列表最多 200 张卡片、结果表 200 行分段追加、图表 bar/line ≤40 点、pie ≤12 片合并「其他」、仪表板 widget ≤8 并发 3，后端 query 默认 limit 500 且上限 5000。验收：`python3 scripts/verify_bi.py` → `PASS 23 FAIL 0`；`python3 scripts/verify_perf.py` → `PASS 9 FAIL 0`；`python3 tests/tools/check_routes_docs.py` → `OK 52 个路由族与 README 一致`；部署 `design-system/uvcat/preview.html` 与 `build/web/index.html` sha256 一致（`aa13b22f…79dd59`）。
- [ ] **monitor 服务器监控**：接 `GET /api/admin/monitor`、`/api/admin/monitor/history`、`/api/admin/processes`、`/api/admin/variables`、`/api/admin/locks`、`/api/admin/slow_queries`、`POST /api/admin/kill_process`。真实状态、进程列表、刷新与结束会话。
- [ ] **schedule 任务调度**：接 `GET /api/schedule/list`、`POST /api/schedule/add|remove|enable|run_now`、`GET /api/tasks/runs`。真实列表、新建、启停、立即执行、删除，展示运行历史。
- [ ] **sync-struct 结构对比同步**：接 `POST /api/sync/structure`（或 `/api/sync/smart`）。选择源/目标连接与库，真实比对并展示差异/执行结果。
- [ ] **sync-data 数据同步传输**：接 `/api/transfer`、`/api/transfer/jobs`、`/api/transfer/status`、`/api/transfer/cancel`、`/api/transfer/resume` 或 `/api/sync/data`。至少能启动同步/传输任务并真实轮询状态。
- [ ] **masking 数据脱敏**：接 `GET/POST /api/mask/templates`、`/api/mask/templates/scan|activate|delete`、`POST /api/mask/table`、`GET/POST /api/privacy`。真实列出模板、扫描生成、启用、对表预览脱敏。
- [ ] **generate 数据生成**：接 `POST /api/generate/table`。选择连接/库/表/行数真实生成数据并返回写入行数。
- [ ] **models 数据模型**：接 `GET/POST /api/models`、`/api/models/reverse`、`/api/models/forward`、`/api/models/delete`。真实列出模型、反向生成、执行 DDL、删除。
- [ ] **security 安全与审计**：接 `/api/audit`、`/api/audit/replay`、`/api/audit/clear`、`/api/approvals`、`/api/approvals/request|approve|reject|execute`、`/api/privacy`、`/api/skills`。至少审计日志、审批、隐私模式三块真实读写。
- [ ] **api-keys API Keys**：接 `GET/POST /api/api-keys`、`/api/api-keys/rotate`、`/api/api-keys/delete`。真实列表/新建（显示一次性明文）/轮换/删除。
- [ ] **mcp-skills MCP / Skills**：接 `GET/POST /api/skills`、`/api/skills/install|upload|enable|delete|download`。真实列出/启用/删除/下载，安装/上传按后端能力展示错误。
- [ ] **tablespace 表空间**：接 `GET /api/meta/tablespaces`、`POST /api/maintenance`。真实列表并执行维护操作。
- [ ] **events 事件**：接 `GET /api/meta/events`、`POST /api/alter/event`。真实列出/新建/修改/删除事件（不支持的引擎明确提示）。
- [ ] **triggers 触发器**：接 `GET /api/meta/triggers`、`POST /api/alter/trigger`。真实列出/查看/创建/删除触发器。
- [ ] **sqlcmd / rediscli / mongosh 命令窗口**：逐一核对当前实现是否真实调用后端（`/api/query`、Redis / Mongo 接口）；若是模拟输入则改为真实执行并显示原始结果/错误。
- [ ] **terminal 终端命令窗口**：核对是否真实调用后端执行接口；若后端没有执行端点则改为明确的「不支持」提示，不放模拟输出。
- [ ] **终检与收尾**：全部模块设置真实后端后，逐模块抽测一遍并记录结果；更新此文件为全部 `[x]`；确认部署文件与 `master` 一致；暂停巡检任务。

## 测试证据（硬性）

- 每一项勾选 `[x]` 之前必须有**已通过的测试证据**：给出实际执行的命令、原始返回/统计（如 `PASS n FAIL 0`、真实 JSON 字段、行数、字节数、页面状态）；没有跑通或失败项未清零就不得勾选、不得汇报完成。
- 后端改动除真实 API 调用外，要运行对应的 `scripts/verify_*.py`（例如 `verify_profile.py`、`verify_monitor.py`、`verify_sync.py`、`verify_transfer*.py`、`verify_masking.py`、`verify_schedule.py`、`verify_bi.py`、`verify_model.py`、`verify_ai_governance.py` 等）或相关 `ctest` 用例，并确认 `FAIL 0`。
- 前端改动要附真实页面/接口验证结果（如浏览器或 curl 输出），不能只凭代码阅读或「应该可以」。

## 每轮检查

- `curl -s http://127.0.0.1:8730/api/health` 返回 ok。
- `sha256sum design-system/uvcat/preview.html build/web/index.html` 一致（前端改动后）。
- 修改后端时 `cmake --build build -j8` 成功、`uvcat-restart.sh` 后进程存活。
- `python3 tests/tools/check_routes_docs.py` 仍通过。
