# Vue3 前端全局终检报告（FINAL AUDIT）

- 日期：2026-12-19
- 分支：`feat/vue3-final-audit`（基于 `master` `84604e9`）
- 范围：`web/reference.html` ↔ `frontend/src/` 覆盖矩阵、真实服务 `http://127.0.0.1:8730/` 只读冒烟探针、`docs/WEB-VUE3-PLAN.md` 迁移清单对齐。
- 证据文件：
  - 探针脚本：`.cc/probe_vue3_final_smoke.py`（`.cc/` 不入库）
  - 探针日志：`.cc/logs/probe_vue3_final_smoke.out`
  - 前端源码：`frontend/src/store.js`、`frontend/src/components/modules/**`、`frontend/src/engineModules/*.js`
- 边界说明：本轮未修改 `frontend/`、`src/`、`docs/PARALLEL-CC-PLAN.md`，未重启 8730，未 push；仅改 `docs/WEB-VUE3-PLAN.md` 并新增本文件。

## 1. 覆盖矩阵结论（程序化对比）

对比命令：`/usr/bin/python3 .cc/probe_vue3_final_smoke.py` 第 `[1]` 节（从 `web/reference.html` 逐步重放 `MODS` 初始定义 + `NEW_MODS` + 各 `push`/`splice`，再与 `frontend/src/store.js` 及 `engineModules/*.js` 解析结果逐键比对）。

| 对比项 | 参考页 | Vue3 实现 | 结论 |
|---|---|---|---|
| `MODS` | 29 个 key（顺序、`[key,标题,图标,颜色]` 完整条目） | 29 个 key，逐项完全一致 | 0 差异 |
| `MOD_TITLE.redis/mongo` | Redis 工作台 / MongoDB 工作台 | 同参考 | 一致 |
| `SYS_MODS` | 10 项：user-roles、api-keys、mcp-skills、security、schedule、snippets、models、bi、terminal、help-about | 同参考 | 0 差异 |
| `DB_CAPS`（能力表） | 8 引擎 119 项：mysql=18、mariadb=18、postgres=17、oracle=17、sqlserver=17、sqlite=14、redis=9、mongo=9 | 逐引擎集合与顺序完全一致 | 0 差异 |
| 对象树右键能力表 `DB_CAPS` 对象 | 8 引擎 boost 字段 | `frontend/src/components/ObjectTree.vue` 完全一致 | 0 差异 |
| MODS 组件解析 | — | 25 个 `shared/<key>.vue` + 4 个引擎分发模块（`db-users`/`tablespace`/`events`/`triggers`），29/29 有落点 | 0 缺失 |
| 能力表 引擎×模块 可分发 | — | 119/119 均可解析到实际存在的 `.vue`（`engineModules/<engine>.js` → 引擎组件，或 `shared/<key>.vue`） | 0 缺失 |

补充说明（非差异）：

- 已注册但不在能力表中的引擎组件（与参考页一致，不展示卡片，属保留件）：`pg:events`（`PgEvents.vue`，保留 PG unsupported 页）、`sqlite:db-users`（`SqliteDbUsers.vue`，参考 `DB_CAPS.sqlite` 不含该卡片）。
- 不在 `MODS` 卡片中但可通过对象树连接行/右键打开的共享模块：`shared/redis.vue`、`shared/mongo.vue`（参考页同样通过连接菜单/对象树打开，而非功能卡片）。

## 2. 真实只读冒烟探针

执行：`/usr/bin/python3 .cc/probe_vue3_final_smoke.py`

- 环境：无头 Chrome + CDP，访问真实 `http://127.0.0.1:8730/`；页面实际加载 `web/assets/index-C9r52Pi7.js`（8730 服务 `web/`）；桌面 1440×950，移动检查 375×812；全新浏览器 profile（空白 localStorage）。
- 最终结果：**`PASS 175 FAIL 0`**（日志：`.cc/logs/probe_vue3_final_smoke.out`）。
- 覆盖动作：
  - 7 个连接（local-mysql / local-postgres / local-oracle / local-sqlserver / local-sqlite / local-redis / local-mongo）经顶栏连接胶囊逐个激活连接标签；
  - 读取该连接功能面板中能力表对应的全部模块卡片，校验卡片集合/标题与能力表一致，再逐个点击打开并等待真实内容稳定；
  - 共 **111 次模块打开**：引擎能力卡片 101 次（18+17+17+17+14+9+9）+ 系统功能卡片 10 次；
  - 每个连接校验与能力相符的 `db-users` / `tablespace` / `triggers` / `events` 入口存在性；
  - 通过对象树右键「设计表…」打开设计表标签（6 个 SQL/Mongo 连接），Redis 按能力不适用改验 Redis 工作台；Mongo 额外验证 MongoDB 工作台；
  - 每模块打开后立即切 375×812 检查 `documentElement.scrollWidth <= 376`；
  - 收集 CDP `Runtime.exceptionThrown` 与 `window error` / `unhandledrejection`；
  - **只读**：只点击连接胶囊、连接标签、功能卡片、数据库/系统页签、对象树行、右键「设计表…」；不建表、不写数据、不改设置、不点删除/提交/执行类按钮。

### 2.1 连接级结果

| 连接 | 引擎 | 能力表卡片数 | 卡片集合/标题一致 | 引擎专属模块（有则验） | 375px 最宽 scrollWidth | 设计表入口 |
|---|---|---:|---|---|---:|---|
| local-mysql | mysql | 18 | ✅ | db-users / tablespace / events / triggers 均存在并打开通过 | 375 | ✅ 右键设计表 → `设计 · test_1`（schema `bidui`） |
| local-postgres | postgres | 17 | ✅ | db-users / tablespace / triggers 通过；events 不在能力表（无卡片） | 375 | ✅ `设计 · alter_shape_pg`（schema `public`） |
| local-oracle | oracle | 17 | ✅ | db-users / tablespace / triggers 通过；events 不在能力表 | 375 | ✅ `设计 · c_vehicle`（schema `UVDETX`） |
| local-sqlserver | sqlserver | 17 | ✅ | db-users / tablespace / triggers 通过；events 不在能力表 | 375 | ✅ `设计 · MSreplication_options`（schema `dbo`） |
| local-sqlite | sqlite | 14 | ✅ | triggers 通过；db-users / tablespace / events 不在能力表（参考一致） | 375 | ✅ `设计 · users`（schema `main`） |
| local-redis | redis | 9 | ✅ | db-users 通过（ACL 用户页）；其余不在能力表 | 375 | ➖ 无表设计（能力不适用）；对象树连接行打开 `mod-redis` Redis 工作台（len=233，真实库列表） |
| local-mongo | mongo | 9 | ✅ | db-users 通过（Mongo 用户页）；其余不在能力表 | 375 | ✅ `设计 · users`（schema `uvcat`）；连接行打开 `mod-mongo`（len=747，集合 users 3 行 / cmdprobe） |
| 系统功能（SYS_MODS） | — | 10 | ✅ | user-roles / api-keys / mcp-skills / security / schedule / snippets / models / bi / terminal / help-about | 375 | — |

- 所有 111 次模块打开均满足：活动标签为期望模块、面板非空（min len=213）、无「加载中…」残留、无 `Vue3 模块迁移中` 占位页、无 `TypeError/ReferenceError/...` 错误文本，且无新增 JS 异常。
- 375px：7 个连接全部能力卡片 + 10 个系统模块 + 6 个设计表页的 `documentElement.scrollWidth` 均为 **375**（阈值 ≤376）；无横向溢出。
- JS 异常：`Runtime.exceptionThrown` **0**，`window error` / `unhandledrejection` **0**，`console.error` **0**。
- 不支持/后端缺口态：能力表内模块未出现后端 unsupported 失败页；`monitor` 页脚按原文展示「自己的连接一律拒绝（code=self）；Redis / SQLite / Mongo 返回 unsupported。」。能力表外的 `pg:events` 与 `sqlite:db-users` 保留 unsupported/空态组件，按参考页不展示卡片。

### 2.2 每模块打开耗时

总体（111 次）：**min 313ms / avg 477ms / p95 678ms / max 1477ms**。

| 连接/分组 | 模块次数 | min (ms) | avg (ms) | max (ms) |
|---|---:|---:|---:|---:|
| local-mysql | 18 | 429 | 494 | 1164 |
| local-postgres | 17 | 427 | 446 | 556 |
| local-oracle | 17 | 313 | 580 | 1477 |
| local-sqlserver | 17 | 428 | 433 | 437 |
| local-sqlite | 14 | 430 | 476 | 797 |
| local-redis | 9 | 431 | 460 | 670 |
| local-mongo | 9 | 428 | 458 | 669 |
| 系统功能（sys） | 10 | 430 | 432 | 436 |

最慢 8 项：`local-oracle/sync-struct 1477ms`、`local-mysql/help-about 1164ms`、`local-sqlite/help-about 797ms`、`local-oracle/dictionary 793ms`、`local-oracle/profile 684ms`、`local-mysql/export 678ms`、`local-oracle/triggers 676ms`、`local-redis/export 670ms`。完整逐模块耗时见 `.cc/logs/probe_vue3_final_smoke.out`。

## 3. 每个模块覆盖情况表

说明：能力表引擎列取自 `DB_CAPS`；`mariadb` 能力与 `mysql` 相同，但本轮 7 连接中没有单独的 MariaDB 连接（`local-mysql` 为 MySQL 引擎），因此"探针打开"次数为实际测试连接中打开并通过的次数（全 PASS）。"耗时范围"为该模块在不同连接上打开耗时的最小–最大 ms。

| 模块 key | 标题 | 组件（shared / engineModules） | 能力表引擎 | 探针打开 | 耗时范围 (ms) | 备注 |
|---|---|---|---|---|---:|---|
| `sync-struct` | 结构对比 | `frontend/src/components/modules/shared/sync-struct.vue` | mysql, mariadb, postgres, oracle, sqlserver, sqlite | 5/5 PASS | 427–1477 | |
| `sync-data` | 数据同步传输 | `frontend/src/components/modules/shared/sync-data.vue` | mysql, mariadb, postgres, oracle, sqlserver, sqlite, redis, mongo | 7/7 PASS | 428–554 | |
| `backup` | 备份与还原 | `frontend/src/components/modules/shared/backup.vue` | mysql, mariadb, postgres, oracle, sqlserver, sqlite, redis, mongo | 7/7 PASS | 431–435 | |
| `import` | 导入向导 | `frontend/src/components/modules/shared/import.vue` | mysql, mariadb, postgres, oracle, sqlserver, sqlite, redis, mongo | 7/7 PASS | 428–441 | |
| `export` | 导出 | `frontend/src/components/modules/shared/export.vue` | mysql, mariadb, postgres, oracle, sqlserver, sqlite, redis, mongo | 7/7 PASS | 428–678 | |
| `schedule` | 任务调度 | `frontend/src/components/modules/shared/schedule.vue` | 系统功能卡片 | 1/1 PASS | 435 | 通过系统页签打开 |
| `monitor` | 服务器监控 | `frontend/src/components/modules/shared/monitor.vue` | mysql, mariadb, postgres, oracle, sqlserver, redis, mongo | 6/6 PASS | 429–434 | SQLite 能力表不含 monitor；页内含 unsupported 原文提示 |
| `api-keys` | API Keys | `frontend/src/components/modules/shared/api-keys.vue` | 系统功能卡片 | 1/1 PASS | 430 | |
| `mcp-skills` | MCP / Skills | `frontend/src/components/modules/shared/mcp-skills.vue` | 系统功能卡片 | 1/1 PASS | 430 | |
| `security` | 安全与审计 | `frontend/src/components/modules/shared/security.vue` | 系统功能卡片 | 1/1 PASS | 436 | |
| `bi` | BI 图表 | `frontend/src/components/modules/shared/bi.vue` | 系统功能卡片 | 1/1 PASS | 433 | |
| `dictionary` | 数据字典 | `frontend/src/components/modules/shared/dictionary.vue` | mysql, mariadb, postgres, oracle, sqlserver, sqlite | 5/5 PASS | 431–793 | |
| `query-builder` | 查询构建器 | `frontend/src/components/modules/shared/query-builder.vue` | mysql, mariadb, postgres, oracle, sqlserver, sqlite | 5/5 PASS | 433–553 | |
| `masking` | 数据脱敏 | `frontend/src/components/modules/shared/masking.vue` | mysql, mariadb, postgres, oracle, sqlserver, sqlite | 5/5 PASS | 433–564 | |
| `generate` | 数据生成 | `frontend/src/components/modules/shared/generate.vue` | mysql, mariadb, postgres, oracle, sqlserver, sqlite | 5/5 PASS | 431–553 | |
| `profile` | 数据剖析 | `frontend/src/components/modules/shared/profile.vue` | mysql, mariadb, postgres, oracle, sqlserver, sqlite | 5/5 PASS | 430–684 | |
| `snippets` | 代码片段 | `frontend/src/components/modules/shared/snippets.vue` | 系统功能卡片 | 1/1 PASS | 431 | |
| `models` | 数据模型 | `frontend/src/components/modules/shared/models.vue` | 系统功能卡片 | 1/1 PASS | 435 | |
| `db-users` | 数据库用户 | 引擎分发：`engineModules/{mysql,pg,oracle,sqlserver,sqlite,redis,mongo}.js` → `components/modules/<engine>/*DbUsers.vue` | mysql, mariadb, postgres, oracle, sqlserver, redis, mongo | 6/6 PASS | 432–443 | SQLite 组件已注册但参考能力表不展示；Redis/Mongo 为 ACL/用户页 |
| `user-roles` | 用户角色 | `frontend/src/components/modules/shared/user-roles.vue` | 系统功能卡片 | 1/1 PASS | 430 | |
| `tablespace` | 表空间 | 引擎分发：`engineModules/{mysql,pg,oracle,sqlserver}.js` → `components/modules/<engine>/*Tablespace.vue` | mysql, mariadb, postgres, oracle, sqlserver | 4/4 PASS | 431–433 | 仅 MySQL/PG/Oracle/SQL Server 能力表 |
| `events` | 事件 | 引擎分发：`engineModules/{mysql,pg}.js` → `MySqlEvents.vue` / `PgEvents.vue` | mysql, mariadb | 1/1 PASS | 431 | PG 保留 unsupported 页但参考能力表不展示 |
| `triggers` | 触发器 | 引擎分发：`engineModules/{mysql,pg,oracle,sqlserver,sqlite}.js` → `components/modules/<engine>/*Triggers.vue` | mysql, mariadb, postgres, oracle, sqlserver, sqlite | 5/5 PASS | 430–676 | 6 引擎（不含 Redis/Mongo） |
| `terminal` | 终端命令窗口 | `frontend/src/components/modules/shared/terminal.vue` | 系统功能卡片 | 1/1 PASS | 430 | 真实虚拟控制台（后端 `/api/terminal/exec`） |
| `sqlcmd` | SQL 命令窗口 | `frontend/src/components/modules/shared/sqlcmd.vue` | mysql, mariadb, postgres, oracle, sqlserver, sqlite | 5/5 PASS | 313–435 | |
| `rediscli` | Redis 命令窗口 | `frontend/src/components/modules/shared/rediscli.vue` | redis | 1/1 PASS | 434 | |
| `mongosh` | MongoDB 命令窗口 | `frontend/src/components/modules/shared/mongosh.vue` | mongo | 1/1 PASS | 433 | |
| `help-about` | 帮助与关于 | `frontend/src/components/modules/shared/help-about.vue` | mysql, mariadb, postgres, oracle, sqlserver, sqlite, redis, mongo | 8/8 PASS | 433–1164 | 数据库能力卡片 7 次 + 系统页签 1 次 |
| `sqldump` | 导出 SQL 文件 | `frontend/src/components/modules/shared/sqldump.vue` | mysql, mariadb, postgres, oracle, sqlserver, sqlite, redis, mongo | 7/7 PASS | 430–550 | 预览限长已由 PR #130 修复，见下方性能观察 |
| `redis`（非 MODS 卡片） | Redis 工作台 | `frontend/src/components/modules/shared/redis.vue` | 对象树/连接行打开（参考一致） | 1/1 PASS | — | 探针 `mod-redis` 内容 len=233，库 db0–db15 |
| `mongo`（非 MODS 卡片） | MongoDB 工作台 | `frontend/src/components/modules/shared/mongo.vue` | 对象树/连接行打开（参考一致） | 1/1 PASS | — | 探针 `mod-mongo` 内容 len=747，集合 users / cmdprobe |

各引擎组件明细：

- `db-users`：`mysql/MySqlDbUsers.vue`、`pg/PgDbUsers.vue`、`oracle/OracleDbUsers.vue`、`sqlserver/SqlServerDbUsers.vue`、`sqlite/SqliteDbUsers.vue`、`redis/RedisDbUsers.vue`、`mongo/MongoDbUsers.vue`
- `tablespace`：`mysql/MySqlTablespace.vue`、`pg/PgTablespace.vue`、`oracle/OracleTablespace.vue`、`sqlserver/SqlServerTablespace.vue`
- `events`：`mysql/MySqlEvents.vue`、`pg/PgEvents.vue`（参考能力表仅 MySQL/MariaDB 展示）
- `triggers`：`mysql/MySqlTriggers.vue`、`pg/PgTriggers.vue`、`oracle/OracleTriggers.vue`、`sqlserver/SqlServerTriggers.vue`、`sqlite/SqliteTriggers.vue`

## 4. 剩余缺口与冲突清单

1. **部署产物一致性（主工作区已复核，无缺口）**：
   - 主工作区 `/home/zwy/dev/uvcat`：`web/index.html` 与 `build/web/index.html` 逐字节一致，sha256 `4b97f7f80d4103ec5c421583e9b1ea9cb7394722bec21929cd80c1b702d7ae35`，均引用 `assets/index-C9r52Pi7.js` + `index-DT4PFwK_.css`；
   - `curl http://127.0.0.1:8730/` 的 sha256 同值（8730 从 `build/` 起服务，读 `build/web/`），线上为最新构建。
   - 注：终检 worktree 自带的 `build/web/` 是旧副本（`index-CAI-z9it.js`），不属于部署目录，勿用 worktree 内副本判断线上版本。
2. **参考 vs Vue 全模块截图已归档（无缺口）**：
   - 归档目录 `.cc/fidelity/archive/`：**124 张 PNG**，覆盖 **31 个模块**（`MODS` 29 张卡片与 `SYS_MODS` 10 项的并集 29 + `redis` / `mongo` 两个对象树入口工作台）× 参考页 / Vue 页 × `1440×900` / `375×812` 两个视口；命名 `<module>-<ref|vue>-{1440,375}.png`。
   - 真实 8730 后端采集（无头 Chrome + CDP，参考页 `/static/reference.html` ↔ Vue 页 `/`）；探针 `.cc/probe_screenshot_archive.py`（本地脚本，不入库）结果 **`PASS 31 FAIL 0`**，全部 PNG > 10 KB 且非空白，**无跳过项**，31 个模块在参考页与 Vue 页均可打开。
   - 入口与 `.cc/probe_vue3_final_smoke.py` 口径一致：SQL/通用模块用 `local-mysql`，`rediscli` 用 `local-redis`，`mongosh` 用 `local-mongo`，SYS 模块用系统功能页签，`redis` / `mongo` 工作台经对象树连接行打开；清单与文件大小详见 `.cc/fidelity/archive/INDEX.md`。
3. **性能观察（非 FAIL，已解决）**：
   - 终检当时 `sqldump`（导出 SQL 文件）页面在 MySQL 连接打开后约 432ms 已呈现真实内容，但后台全库预览（`正在读取后台导出内容…`）超过 12s 仍未返回；Redis 连接上该模块默认选中 MySQL 连接，同样触发该预览。
   - 已由 PR #130（合并 `9dadbba`）修复：`/api/table/export_sql` 预览按列类型跳过二进制/LOB 列、文本列截断到 256 字符、总 content 预算 512 KiB，下载保持完整；`sqldump.vue` 与 `SqlExportModal.vue` 在预览 meta 显示跳过/截断提示。生产 8730 实测（2026-12-19 22:04，`local-mysql` / `devdb`，`preview:true`，`mode:both`）：耗时 0.039 s、响应 6,838 字节、17 张表 28 行、跳过 5 个二进制列（`eblob.b`、`lob_probe.payload`、`lobprobe.b`、`uvcpp_db_types.b_val`、`uvcpp_insert_stream_t.payload`）、未截断；`scripts/verify_export_sql_preview.py` PASS 43 FAIL 0。
4. **能力表外保留组件（与参考一致，非冲突）**：
   - `pg:events`（`PgEvents.vue`）、`sqlite:db-users`（`SqliteDbUsers.vue`）已注册分发但参考 `DB_CAPS` 不展示对应卡片；
   - `shared/redis.vue`、`shared/mongo.vue` 不在 `MODS` 卡片中，经对象树连接行/右键打开。
5. **本轮验证范围说明**：
   - 运行了 `scripts/verify_perf.py`（`PASS 9 FAIL 0`）与 `tests/tools/check_routes_docs.py`（`OK 53 个路由族与 README 一致`）；未重新跑全部 `scripts/verify_*.py`，后端各模块验证沿用 `docs/PARALLEL-CC-PLAN.md` 中各 PR 记录。

## 5. 全局终检结论

- **覆盖矩阵**：参考页与 Vue3 的 `MODS`（29）/`SYS_MODS`（10）/`DB_CAPS`（8 引擎 119 能力项）逐键 0 差异；所有能力项均有真实组件分发且文件存在；无缺失模块。
- **真实只读冒烟**：真实 8730 后端、真实 Vue 构建下 **`PASS 175 FAIL 0`**；7 个连接能力卡片 101 次 + 系统功能 10 次模块打开全部有真实内容、无「加载中」残留、非错误页/占位页；JS 异常 0；375px 全部无横向溢出；6 个连接设计表入口通过，Redis/Mongo 对象树工作台入口通过。
- **门禁**：`scripts/verify_perf.py` `PASS 9 FAIL 0`；`tests/tools/check_routes_docs.py` `OK 53 个路由族`。
- **待办缺口**：无。模块本体覆盖与运行态冒烟无 FAIL；参考 vs Vue 全模块截图已归档（124 张 PNG、31 模块、`.cc/fidelity/archive/`、`PASS 31 FAIL 0`，无跳过项）；原第 4 节列出的 `sqldump` 后台预览耗时观察项已由 PR #130 修复（生产实测 0.039 s / 6,838 B）。
