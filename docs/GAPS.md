# 缺口清单

每条判据都是**能在当前代码里复现的命令**（`grep` / `ls` / `curl`），不沿用旧结论。
命令在仓库根目录执行。

工作量口径：**小** = 接线/加路由，≤1 天；**中** = 需要新写服务层，1–3 天；
**大** = 需要新子系统或碰上游库，>3 天。

**功能覆盖现状（2026-12-20，v0.2.0）**：Vue3 真实前端已实现并覆盖 29 个功能模块与系统模块；仓库有 116 个 `scripts/verify_*.py`。本文历史条目的「已无缺口」只针对后端功能；当前开放缺陷、测试门禁与后续优化统一记录在 GitHub issues #142–#164（milestones `v0.3.0` 质量与体验收口、`v0.4.0` 安全与性能加固、`v0.5.0` 智能化与交互体验）。
`E01`（新建库/过程/函数/表空间）由 `scripts/verify_create.py`（30 项）补齐；
`A07`（SSH 隧道）由 `scripts/verify_ssh.py`（36 项）补齐。

---

## 一、功能现状（确实没有 / 只做了一半）

### 1. SSH 隧道 —— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `src/db/ssh_tunnel.cpp` 复用系统 `ssh -N -L`；本次补齐 `scripts/verify_ssh.py` 并入 `run-all-tests.sh`；显式 `ssh_key` 时加 `IdentitiesOnly=yes` |
| 判据 | `ls scripts/verify_ssh.py` 存在；`grep -n verify_ssh scripts/run-all-tests.sh` 有命中 |
| 验收 | `scripts/verify_ssh.py` 36 项（MySQL/PG 隧道查询、并发端口、断开清理、extra_args 白名单、坏 key/用户/端口、杀 ssh 降级重连、无残留进程；无免密 sshd 时套件级 SKIP） |

### 2. 连接配置保存 —— 已实现，见「二、已实现但文档曾写未实现」

`/api/connections` / `update` / `delete` / `open` 已接线，落盘到
`<data-dir>/connections.json`（0600），验收脚本 `scripts/verify_connections.py`。

### 3. 定时备份 / 任务调度 —— ✅ 已实现，见「二」

`/api/schedule/*` 全套 + `src/schedule.cpp`，验收 `scripts/verify_schedule.py`（34 项）。
任务历史仍未做：只有每个任务最后一次 `last_run/last_status/last_error`，没有运行记录表 ——
`grep -rn 'run_history\|/api/tasks\|task_history' src include` → 0 命中。

### 4. 查询历史 —— 已实现，见「二、已实现但文档曾写未实现」

`QueryHistory`（`src/db/query_history.cpp`）→ `GET /api/history`、
`POST /api/history/clear`、`POST /api/history/replay`（`src/server.cpp:3001` 的
`register_history_routes()`）；落盘 `<data-dir>/history.jsonl`（0600，追加写），
验收脚本 `scripts/verify_history.py`。

### 5. 对象搜索（跨库按名）—— 已实现，见「二、已实现但文档曾写未实现」

`POST /api/search` 已接线到 `MetadataProvider::search_objects`，验收脚本
`scripts/verify_search.py`。

### 6. 导入 CSV / SQL —— 已实现，见「二、已实现但文档曾写未实现」

`POST /api/import/csv` / `POST /api/import/sql` 已接线，验收脚本
`scripts/verify_import.py`（MySQL 与 PostgreSQL 各一遍）。

### 7. 插入行（路由层）—— 已实现，见「二、已实现但文档曾写未实现」

`POST /api/edit/insert_row` 已接线到 `RowEditor::insert_row`，验收脚本见下表。

### 8. 会话级事务控制 —— 已实现，见「二、已实现但文档曾写未实现」

`POST /api/tx/begin` / `/api/tx/commit` / `/api/tx/rollback` / `/api/tx/autocommit`、
`GET /api/tx/status` 已接线到 `DbSession::begin/commit/rollback/set_autocommit/tx_state`，
MySQL / PostgreSQL / SQLite / SQL Server / Oracle 五个 SQL 后端可用；MongoDB /
Redis 如实返回 `ok:false` + `code:"unsupported"`。验收脚本 `scripts/verify_tx.py`。

### 9. 连接/查询超时 —— 已实现，见「二、已实现但文档曾写未实现」

`--connect-timeout <s>`（默认 10，0 = 不限）与 `--query-timeout <s>`
（默认 0 = 不限）；`/api/query` 与 `/api/query/page` 接受可选 `timeout_ms`
（毫秒）覆盖全局默认。实现在 `include/uvcat/db/timeout.h` +
`src/db/timeout.cpp`：建连用看守线程套期限，查询到点用**独立连接**执行
与 `/api/cancel` 相同的取消语句（`DbSession::cancel_running_query()`）。
MySQL / PostgreSQL 可用；SQLite / ODBC / Redis / MongoDB 显式请求超时时
如实返回 `code:"unsupported"`。验收脚本 `scripts/verify_timeouts.py`。

### 10. 表空间 / 分区浏览 —— 已实现，见「二、已实现但文档曾写未实现」

`GET /api/meta/tablespaces`、`GET /api/meta/partitions` 已接线到
`MetadataProvider::list_tablespaces` / `list_partitions`；能力位
`DbCapability::Tablespaces` / `Partitions`；验收脚本
`scripts/verify_tablespaces.py`（70 项）。

### 11. 结果分页 —— 已实现，见「二、已实现但文档曾写未实现」

`POST /api/query/page` 已接线，验收脚本 `scripts/verify_paging.py`。

### 12. 已实现但无验收用例的路由 —— 已补验收，见「二、已实现但文档曾写未实现」

这 8 条路由此前没有任何套件覆盖；现已由 `scripts/verify_admin.py`（63 项）
逐条验收，并从缺口清单移出。原判据（`grep -rn 'meta/users' scripts/` 无命中）
现已命中。验收要点：

| 路由 | 验收用例 |
|---|---|
| `/api/health` | `ok:true` 且带 `service` 字段 |
| `/api/meta/users` | MySQL 上 7 个用户；项含 `user`/`host`；响应不含任何口令字段或口令值 |
| `/api/meta/user_details` | 用 `users` 的第一个用户查详情，`name`/`host`/`attributes`/`created` 齐全 |
| `/api/meta/server_privileges` | `privileges` 为数组（允许为空，类型必须对），项含 `grantee`/`privilege`/`object` |
| `/api/user/alter` | 建 `uv_test_user`（随机口令）→ 改口令 → 旧口令失效、**新口令真能建立会话并查询** → 删用户 → 再连必须失败；另验 `attributes` 分支 |
| `/api/meta/events` | 建 EVENT → 列表可见（含 status/ddl）→ DROP → 列表消失 |
| `/api/transfer` | 两个 MySQL 库之间搬表；`dry_run=true` 目标表不存在，`dry_run=false` 目标行数与内容一致 |
| `/api/cancel` | 异步 `SLEEP(30)` → 取消 → 原请求返回「Query execution was interrupted」→ 后续 `SELECT 1` 成功（MySQL / PG 各一遍；其余后端按能力位 SKIP） |

### 13. 备份扩展名对外统一 `.uvbak` —— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | 产物默认后缀 `.uvbak`；路由 `/api/backup/uvb/{read,data,verify,write}`，旧 `/api/backup/nb3/*` 保留为别名（响应带 `"format":"uvb"`）；读取按内容判断，两种扩展名都接受 |
| 验收 | `scripts/verify_uvb.py`（含 `PASS 兼容读取 .nb3`）、`scripts/verify_uvb_multi.py` |

### 14. `verify_backup.py` 的探测用例指向不存在的路由 —— ✅ 已修

| 项 | 内容 |
|---|---|
| 结果 | 该用例改为调 `/api/backup/uvb/read`（读不存在的文件回 `ok:false`），套件不再 404 中断 |

### 15. 三个小口子：ping / 收藏夹 / 连接字符集 —— ✅ 已完成

| 项 | 内容 |
|---|---|
| `/api/ping` | `GET /api/ping?connection_id=` 在工作线程调 `DbSession::ping()`；活回 `{ok:true,alive:true,elapsed_ms}`，已断回 `{ok:false,alive:false,code:"disconnected"}`（HTTP 200，不抛 500）。验收 `scripts/verify_ping.py`（含容器里 KILL 后 alive:false） |
| 收藏夹 | `GET/POST/DELETE /api/favorites` → `FavoriteStore`，落盘 `<data-dir>/favorites.json`（0600，与 schedules.json 同目录）；一条收藏只有连接参数 + tags，**不存口令**。验收 `scripts/verify_favorites.py`（增两条 → 删一条 → 重启仍在） |
| 连接字符集 | `/api/connect` 读 `charset`（缺省仍 `utf8mb4`），MySQL 连接 `SET NAMES <charset>`；非法值回 400 + `code:"charset_invalid"` + `allowed`（取服务器 `information_schema.CHARACTER_SETS`，与 `/api/meta/charsets` 同源）。验收 `scripts/verify_charset.py` |

### 16. 改表（ALTER 设计器）—— ✅ 已完成

| 项 | 内容 |
|---|---|
| 现状 | **已实现**。`POST /api/alter/table`（执行）与 `POST /api/alter/table/preview`（只回 SQL 数组）→ `TableAlterer::build/apply`（`src/db/alter.cpp` + `include/uvcat/db/alter.h`）。加列 / 删列 / 改类型 / 改 nullable·default / 加删索引；五方言分派（MySQL `MODIFY COLUMN`、PG `ALTER COLUMN ... TYPE ... USING`、SQL Server `ALTER COLUMN <type>`、Oracle `MODIFY (col ...)`、SQLite 不支持改类型，走 `rebuild:true` 的临时表重建）。不支持的动作回 `code:"UNSUPPORTED"` 且错误串含后端名（非 SQL 的 Redis/Mongo 也如此），不生成注定失败的 SQL |
| 判据 | `grep -rn 'build_alter\|/api/alter\|alter_table' src include` 有命中；`ls include/uvcat/db/alter.h` 存在；`git log --oneline -- src/db/alter.cpp` 有输出 |
| 验收 | `scripts/verify_alter.py`（133 项：五后端「加列 → 数据还在 → 改类型 → 类型变了 → 加索引 → 索引在 → 删列 → 列没了」，SQLite 重建与不支持动作的 UNSUPPORTED，Redis/Mongo 的 UNSUPPORTED），已并入 `run-all-tests.sh` / `run-ci-tests.sh` |
| 范围外 | 只做表结构，不做数据迁移；**表级外键的新建/删除没有路由**（`/api/meta/foreign_keys` 只读），如需要另开任务 |

### 17. 连接配置导入导出 —— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `ConnectionStore::export_json/import_json` → `GET/POST /api/connections/export`、`POST /api/connections/import`（`register_connection_routes()`）。导出**默认不含口令**（只带 `has_password`），`include_passwords=true` 才带；写盘一律 0600。导入 `mode` 为 merge / skip / replace，`data` 传对象或字符串、`path` 传文件；**整批原子**（缺 name / 未知 kind / 缺 `connections` 数组都整体 400，本地配置不动）；没带口令的连接导入后仍需补口令才能打开 |
| 判据 | `grep -rn 'connections/export\|connections/import' src include scripts` 有命中（路由 + `verify_connections_io.py`） |
| 验收 | `scripts/verify_connections_io.py` 55 项（默认/带口令导出、写盘权限、三种导入模式计数、原子失败、`path` 与 `data` 两种入口、导入口令能直接 open 并查询、重启持久化） |

### 18. 任务历史 —— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `TaskHistory`（`include/uvcat/db/task_history.h` + `src/db/task_history.cpp`）→ `GET /api/tasks/runs`、`POST /api/tasks/runs/clear`。每次运行（`source=timer` / `manual`）在 `ScheduleService::finish` 里记一条：`ts` / `duration_ms` / `task_id` / `task_name` / `kind` / `schema` / `status`（ok·error·skipped）/ `source` / `output` / `error`。落盘 `<data-dir>/task_runs.jsonl`（0600、追加写），启动只从尾部倒读最后 capacity 行，超过 8 MiB 自动压实；`id` = 行偏移 + 1，`before_id` 游标翻页；`--task-history-size`（默认 500，0 = 不记录） |
| 判据 | `grep -rn '/api/tasks' src include` 有命中；`ls src/db/task_history.cpp` 存在 |
| 验收 | `scripts/verify_tasks.py` 46 项（成功/失败/超时记录、过滤、游标翻页、落盘权限与重启持久化、clear、`--task-history-size 0` 独立实例），已并入 `run-all-tests.sh` |

### 19. 数据剖析 / 数据字典 / 数据脱敏 —— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | 剖析：`POST /api/profile/table` → `profile_table`（`src/db/profiler.cpp`）；数据字典：`POST /api/dictionary` → `build_dictionary`（`src/db/dictionary.cpp`），Markdown / HTML 导出表/视图/存储过程/触发器；数据脱敏：`POST /api/mask/table` → `mask_table`（`src/db/masking.cpp`），替换/方差/哈希/置空/乱序/映射，支持 dry_run 与事务 |
| 判据 | `ls src/db/profiler.cpp src/db/dictionary.cpp src/db/masking.cpp` 存在；`grep -rn '/api/dictionary\|/api/mask' src include` 有命中 |
| 验收 | `scripts/verify_profile.py` 52 项、`scripts/verify_dictionary.py` 79 项、`scripts/verify_masking.py` 97 项，均已并入 `run-all-tests.sh` |

### 20. SQL 代码片段库 —— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `GET/POST /api/snippets`、`POST /api/snippets/delete` → `SnippetStore`（`src/db/snippet_store.cpp`）+ `builtin_snippets()` 39 条内置模板；自定义落盘 `<data-dir>/snippets.json`（0600） |
| 判据 | `ls src/db/snippet_store.cpp` 存在；`grep -rn '/api/snippets' src include` 有命中 |
| 验收 | `scripts/verify_snippets.py` 66 项（CRUD、过滤、校验、重启持久化、坏 JSON 备份），已并入 `run-all-tests.sh` |

### 21. 数据生成 —— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `POST /api/generate/table` → `generate_rows`（`src/db/generator.cpp`）：sequence/number/decimal/string/uuid/姓名/email/phone/城市/国家/公司/日期时间/boolean/enum/ip/mac/credit_card/constant + 自动推断；`truncate` / `dry_run` / `seed` / 事务 / `continue_on_error` |
| 判据 | `ls src/db/generator.cpp src/db/generator.h` 存在；`grep -rn '/api/generate' src include` 有命中 |
| 验收 | `scripts/verify_generator.py` 93 项（生成器、自动推断、seed 复现、truncate、事务回滚、continue_on_error、五 SQL 后端），已并入 `run-all-tests.sh` |

### 22. 脱敏传输 —— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `POST /api/mask/transfer` → `mask_transfer`（`src/db/masking.cpp`）：读源表 → 脱敏变换 → `execute_batch` 写目标表；支持跨库/跨后端、`where`/`truncate`/`dry_run`/`seed`/事务/`continue_on_error`；源表无需主键 |
| 判据 | `grep -rn '/api/mask/transfer' src include` 有命中；`ls scripts/verify_mask_transfer.py` 存在 |
| 验收 | `scripts/verify_mask_transfer.py` 54 项（dry_run 样本与不改库、apply/truncate/where、hash 对照、事务回滚、continue_on_error、跨后端 MySQL→SQLite、非 SQL unsupported、参数校验），已并入 `run-all-tests.sh` |

### 23. MongoDB 聚合管道 —— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `POST /api/mongo/aggregate`：把 pipeline JSON 数组经 mongo 会话执行 aggregate，结果按文档返回；支持 `allow_disk_use` / `max_documents`，非 MongoDB 连接 400 unsupported |
| 判据 | `grep -rn '/api/mongo/aggregate' src include` 有命中；`ls scripts/verify_mongo_agg.py` 存在 |
| 验收 | `scripts/verify_mongo_agg.py` 26 项（$match/$group/$sort/$project/$limit/$unwind/$out、max_documents 截断、非法阶段、参数校验、非 Mongo 拒绝），已并入 `run-all-tests.sh` |

### 24. Redis Pub/Sub —— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `POST /api/redis/publish`、`POST /api/redis/subscribe`（`src/db/redis_pubsub.cpp`，有界时间窗口 + max_messages，频道或模式订阅）、`GET /api/redis/channels`（PUBSUB CHANNELS）；非 Redis 连接 400 unsupported |
| 判据 | `grep -rn '/api/redis/' src include` 有命中；`ls src/db/redis_pubsub.cpp` 存在 |
| 验收 | `scripts/verify_redis_pubsub.py` 35 项（并发订阅+发布、中文/引号消息、PSUBSCRIBE、超时窗口、max_messages 收满即停、channels 过滤、参数校验），已并入 `run-all-tests.sh` |

### 25. 查询构建器 —— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `POST /api/query/build` → `build_query_sql`（`src/db/query_builder.cpp`）：结构化表/列/聚合/JOIN/WHERE/HAVING/GROUP BY/ORDER BY/DISTINCT/分页 → 五方言 SELECT；`execute:true` 直接执行 |
| 判据 | `grep -rn '/api/query/build' src include` 有命中；`ls src/db/query_builder.cpp` 存在 |
| 验收 | `scripts/verify_query_builder.py` 45 项（MySQL/PG/SQLite/SQL Server/Oracle 方言、JOIN/聚合/条件转义、execute、校验、Redis unsupported），已并入 `run-all-tests.sh` |

### 26. JSON 导入 —— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `POST /api/import/json` → `ImportService::import_json/import_json_file`（`src/db/import.cpp`）：对象数组 / NDJSON / 连续对象流，`data` 或 `file` 流式，可选 `columns`，类型映射与 CSV 一致的 `dry_run`/`strict`/`max_rows`/`batch_rows`/`async`+`import_id`+`status`；MySQL/PG/SQLite 实测 |
| 判据 | `grep -rn '/api/import/json' src include` 有命中；`ls scripts/verify_import_json.py` 存在 |
| 验收 | `scripts/verify_import_json.py` 56 项（数组/NDJSON/inline 数组/自动列/未知键/坏 JSON/严格回滚/dry_run/max_rows/唯一冲突隔离/async 状态/小 chunk 文件/PG/SQLite/Redis-Mongo 拒绝/参数校验），已并入 `run-all-tests.sh` |

### 27. 二进制单元格（BLOB 下载/写入）—— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `POST /api/cell/blob`（base64/raw/hex 取单格原始字节）+ `POST /api/edit/blob`（base64 写入/置空、preview、方言二进制字面量）→ `binary_cell.cpp`；MySQL/PG/SQLite/SQL Server/Oracle 实测，Redis/Mongo unsupported |
| 判据 | `grep -rn '/api/cell/blob\|/api/edit/blob' src include` 有命中；`ls scripts/verify_binary_cell.py` 存在 |
| 验收 | `scripts/verify_binary_cell.py` 61 项（五后端读写、NULL/越界/max_bytes/列名下标定位、preview、校验），已并入 `run-all-tests.sh` |

### 28. 外键 / 约束设计器 —— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `/api/alter/table`（及 preview）plan 支持 `add_foreign_keys` / `drop_foreign_keys` / `add_constraints`（`primary_key` / `unique` / `check`）/ `drop_constraints`，见 `src/db/alter.cpp` 与 `parse_alter_plan`；MySQL/PG/SQL Server/Oracle 实测，SQLite 明确 UNSUPPORTED |
| 判据 | `grep -n 'add_foreign_keys\|add_constraints' src/db/alter.cpp src/server.cpp` 有命中；`ls scripts/verify_constraints.py` 存在 |
| 验收 | `scripts/verify_constraints.py` 60 项（FK 添加/删除与引用生效、UNIQUE 重复预检与生效、CHECK、复合主键、12 类校验、PG/SQLite/SQL Server/Oracle），已并入 `run-all-tests.sh` |

### 29. 对象定义编辑（视图 / 例程 / 触发器 / 事件）—— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `POST /api/alter/{view,routine,trigger,event}` → `ObjectAlterer`（`src/db/alter_object.cpp`），支持 preview；MG/PG/SQLite/SQL Server/Oracle 实测，非支持后端 UNSUPPORTED |
| 判据 | `grep -rn '/api/alter/view\|/api/alter/routine\|/api/alter/trigger\|/api/alter/event' src include` 有命中；`ls scripts/verify_object_edit.py` 存在 |
| 验收 | `scripts/verify_object_edit.py` 46 项（视图/例程/触发器/事件编辑、预览、校验与方言），已并入 `run-all-tests.sh` |

### 30. SQL 自动补全（Code Completion）—— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `POST /api/complete` → `complete_sql()`；按上下文返回表/视图/列/例程/关键字/函数建议，支持 `alias.`/`table.`/`schema.` 点号、前缀大小写不敏感、cursor 与 limit；MySQL/PG/SQLite 实测，Redis/Mongo UNSUPPORTED |
| 判据 | `grep -rn '/api/complete' src include` 有命中；`ls scripts/verify_complete.py` 存在 |
| 验收 | `scripts/verify_complete.py` 38 项（MySQL/PG/SQLite 上下文补全、点号/别名/作用域/例程/大小写/limit/参数校验），已并入 `run-all-tests.sh` |

### 31. Redis 结构化 Key 管理 —— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `GET /api/redis/keys` / `GET /api/redis/key` / `POST /api/redis/key/write` → `src/db/redis_keys.cpp`；支持 SCAN 分页、TYPE/TTL、五种数据类型 + stream 读取与写入/过期/重命名/删除 |
| 判据 | `grep -rn '/api/redis/keys\|/api/redis/key/write' src include` 有命中；`ls scripts/verify_redis_keys.py` 存在 |
| 验收 | `scripts/verify_redis_keys.py` 50 项（SCAN/string/hash/list/set/zset/stream/rename/del/校验/非 Redis），已并入 `run-all-tests.sh` |

### 32. MongoDB 文档 CRUD / 集合与索引管理 —— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | 8 个 `/api/mongo/*` 路由 → `src/db/mongo_data.cpp`；`/api/query` 后端 `raw` 动词 + canonical Extended JSON 解码；写入/索引约束错误回 ok:false failed；非 Mongo 连接 400 unsupported |
| 判据 | `grep -rn '/api/mongo/find\|/api/mongo/index\|/api/mongo/collections' src include` 有命中；`ls scripts/verify_mongo_crud.py` 存在 |
| 验收 | `scripts/verify_mongo_crud.py` 45 项（文档 CRUD、集合与索引管理、唯一约束、校验/非 Mongo），已并入 `run-all-tests.sh` |

### 33. XML / TXT 导入导出 —— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `/api/export` 支持 txt/tsv/xml 与 delimiter；`/api/import/txt` 与 `/api/import/xml` 落地，XML 用内置 `MiniXmlParser`（实体/CDATA/属性行/NULL 标记），导入复用 CsvSink 批量参数化；MySQL/PG 实测 |
| 判据 | `grep -rn '/api/import/txt\|/api/import/xml' src include` 有命中；`ls scripts/verify_xml_txt.py` 存在 |
| 验收 | `scripts/verify_xml_txt.py` 38 项（TXT/XML 导出与导入、NULL/转义/columns/strict/dry_run/max_rows/file），已并入 `run-all-tests.sh` |

### 34. 断线重连（手动 / 自动）—— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `POST /api/reconnect` → `SessionRegistry::reconnect`（任意后端 + SSH 隧道重建）；`auto_reconnect` 连接选项持久化并在 `/api/query` 查询前 ping 失败自动重连；MySQL 保留 drain_pending 自动重连 |
| 判据 | `grep -rn '/api/reconnect\|auto_reconnect' src include` 有命中；`ls scripts/verify_reconnect.py` 存在 |
| 验收 | `scripts/verify_reconnect.py` 19 项（MySQL kill 手动/自动、PG、Redis、SQLite、保存连接持久化、校验），已并入 `run-all-tests.sh` |

### 35. 定时任务类型扩展 —— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | ScheduleTask 新增 query/export/import/sync_data/sync_structure/transfer，持久化字段与 `/api/schedule/add` 校验/列表回显齐全；执行层复用 ResultExporter/ImportService/StructSyncService/DataSyncService |
| 判据 | `grep -rn 'sync_data\|export 任务\|query 任务' src/schedule.cpp src/server.cpp` 有命中；`ls scripts/verify_schedule_ext.py` 存在 |
| 验收 | `scripts/verify_schedule_ext.py` 23 项（query/export/import/SQLite 结构+数据同步+transfer/校验），已并入 `run-all-tests.sh` |

### 36. 脱敏 / 数据生成 Profile 持久化 —— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `ProfileStore` 落盘 `<data-dir>/profiles.json`（0600） + `/api/profiles` CRUD；`/api/mask/table`、`/api/generate/table` 支持 `profile` 引用并允许请求字段覆盖 |
| 判据 | `grep -rn '/api/profiles\|profile_not_found' src include` 有命中；`ls scripts/verify_profiles.py` 存在 |
| 验收 | `scripts/verify_profiles.py` 23 项（CRUD/覆盖/0630 权限/校验/脱敏与生成复用），已并入 `run-all-tests.sh` |

### 37. 表 / 列注释修改 —— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `/api/alter/table` plan 的 `table_comment` / `column_comments` 落地，五 SQL 方言生成对应 SQL（MySQL/PG/SQL Server/Oracle 实测，SQLite UNSUPPORTED）；MySQL 改列注释保留原 NOT NULL/DEFAULT/自增等属性 |
| 判据 | `grep -rn 'table_comment\|column_comments' src/db/alter.cpp src/server.cpp` 有命中；`ls scripts/verify_comments.py` 存在 |
| 验收 | `scripts/verify_comments.py` 23 项（五后端设置/更新/清空注释与校验），已并入 `run-all-tests.sh` |

### 38. 锁视图与服务器监控历史 —— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `/api/admin/locks` + `/api/admin/monitor` + `/api/admin/monitor/history` → `src/db/server_monitor.cpp`；五 SQL 后端锁/事务视图，指标快照与每连接内存历史 |
| 判据 | `grep -rn 'list_locks\|collect_monitor\|MonitorHistory' src include` 有命中；`ls scripts/verify_monitor.py` 存在 |
| 验收 | `scripts/verify_monitor.py` 25 项（MySQL 真实锁、PG/SS/Oracle 指标与锁、SQLite/Redis unsupported、校验），已并入 `run-all-tests.sh` |

### 39. BI 图表 / 仪表板 —— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `BiStore` + `/api/bi/charts|dashboards` CRUD + `/api/bi/query`（sql/结构化图表查询） |
| 判据 | `grep -rn '/api/bi/' src include` 有命中；`ls scripts/verify_bi.py` 存在 |
| 验收 | `scripts/verify_bi.py` 23 项（CRUD/0600/分组聚合/limit/校验），已并入 `run-all-tests.sh` |

### 40. Model 数据模型工作区 —— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `ModelStore` + `/api/models` CRUD、`/reverse`（DB→模型）、`/forward`（模型→CREATE TABLE/INDEX/FK，preview/apply）→ `src/db/model_service.cpp` |
| 判据 | `grep -rn '/api/models/' src include` 有命中；`ls scripts/verify_model.py` 存在 |
| 验收 | `scripts/verify_model.py` 21 项（逆向表/列/主键/索引/外键、保存/取回、forward preview/apply、校验），已并入 `run-all-tests.sh` |

### 41. HTTP CONNECT / SOCKS5 代理隧道 —— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `ConnectionSpec` proxy_* 字段 + `ProxyTunnel` 本地转发（HTTP CONNECT Basic / SOCKS5 无认证与用户名口令）+ `/api/connect` 集成与持久化 |
| 判据 | `grep -rn 'ProxyTunnel\|proxy_type' src include` 有命中；`ls scripts/verify_proxy.py` 存在 |
| 验收 | `scripts/verify_proxy.py` 18 项（HTTP/SOCKS5 经真代理查询 MySQL/PG、认证失败/不可达、校验、disconnect 清理），已并入 `run-all-tests.sh` |

### 42. 表维护（Maintenance）+ Redis/Mongo 监控指标 —— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `POST /api/maintenance` → `run_maintenance`（MySQL/PG/SQLite/SQL Server/Oracle 方言动作映射）；`collect_monitor` 新增 Redis INFO / MongoDB serverStatus 指标 |
| 判据 | `grep -rn '/api/maintenance\|run_maintenance' src include` 有命中；`ls scripts/verify_maintenance.py` 存在 |
| 验收 | `scripts/verify_maintenance.py` 29 项 + `scripts/verify_monitor.py` 28 项，均已并入 `run-all-tests.sh` |

### 43. 例程调用与 Debugger 能力探测 —— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `/api/routine/execute` → `call_routine`（参数化调用 MySQL/PG/SQL Server/Oracle 过程/函数）；`/api/debug/capabilities` 探测 Oracle DBMS_DEBUG 与 PG pldbgapi，如实报告 supported/available |
| 判据 | `grep -rn '/api/routine/execute\|/api/debug/capabilities' src include` 有命中；`ls scripts/verify_routine.py` 存在 |
| 验收 | `scripts/verify_routine.py` 23 项（MySQL/PG 函数/过程调用、能力探测、校验、SQLite/Redis/Mongo unsupported），已并入 `run-all-tests.sh` |

### 44. 数据同步 / 传输 WHERE 过滤 —— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `DataSyncOptions.where` + `/api/sync/data`、`/api/transfer` 的 `where` 参数（源/目标 SELECT 统一过滤；拒绝分号） |
| 判据 | `grep -rn 'opt.where' src/db/sync.cpp src/server.cpp` 有命中；`ls scripts/verify_sync_where.py` 存在 |
| 验收 | `scripts/verify_sync_where.py` 10 项（新增/更新/include_deletes/transfer/注入拒绝），已并入 `run-all-tests.sh` |

### 45. 批量行编辑（事务 / preview）—— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `POST /api/edit/batch` → `run_batch_edit`（混合 update/insert/delete、preview、事务回滚、use_transaction=false）；RowEditor preview 支持 |
| 判据 | `grep -rn '/api/edit/batch\|run_batch_edit' src include` 有命中；`ls scripts/verify_batch_edit.py` 存在 |
| 验收 | `scripts/verify_batch_edit.py` 12 项（preview/事务/回滚/无事务/values 对象/PG/校验），已并入 `run-all-tests.sh` |

### 46. 数据同步 / 传输列映射（column_map）—— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `DataSyncOptions.column_map` + `/api/sync/data`、`/api/transfer` `column_map`；目标列读取/写入按映射解析并校验存在性 |
| 判据 | `grep -rn 'column_map' src/db/sync.cpp src/server.cpp` 有命中；`ls scripts/verify_sync_column_map.py` 存在 |
| 验收 | `scripts/verify_sync_column_map.py` 8 项（映射插入/更新/transfer/目标列缺失告警/参数校验），已并入 `run-all-tests.sh` |

### 47. 数据字典 JSON / CSV 格式 —— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `/api/dictionary` format=json / csv（+ md 别名），`render_json`/`render_csv` 复用 DocModel；output_file 0600 |
| 判据 | `grep -rn 'render_json\|render_csv' src/db/dictionary.cpp` 有命中；`ls scripts/verify_dictionary_formats.py` 存在 |
| 验收 | `scripts/verify_dictionary_formats.py` 15 项，已并入 `run-all-tests.sh` |

### 48. MongoDB count / distinct —— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `POST /api/mongo/count`、`POST /api/mongo/distinct` → `mongo_count`/`mongo_distinct`（raw 命令 + Extended JSON 解码） |
| 判据 | `grep -rn '/api/mongo/count\|/api/mongo/distinct' src include` 有命中；`ls scripts/verify_mongo_extra.py` 存在 |
| 验收 | `scripts/verify_mongo_extra.py` 11 项，已并入 `run-all-tests.sh` |

### 49. Redis 写入扩展（INCR/DECR/XADD/XDEL）—— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `/api/redis/key/write` 新增 incr/decr/xadd/xdel；route 支持 fields 对象与 id 字段 |
| 判据 | `grep -rn 'xadd\|xdel\|incr' src/db/redis_keys.cpp src/server.cpp` 有命中；`ls scripts/verify_redis_writes.py` 存在 |
| 验收 | `scripts/verify_redis_writes.py` 12 项，已并入 `run-all-tests.sh` |

### 50. DBF（dBase III）导出 / 导入 —— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `dbf_encode`/`dbf_decode` + `/api/export format=dbf` + `/api/import/dbf` → `ImportService::import_dbf`；支持 C/N/D/L 字段与 MySQL 往返 |
| 判据 | `grep -rn 'dbf_encode\|import_dbf' src include` 有命中；`ls scripts/verify_dbf.py` 存在 |
| 验收 | `scripts/verify_dbf.py` 13 项（导出头部/字段/回调/文件尾、data_base64/file/dry_run 导入、畸形与权限校验），已并入 `run-all-tests.sh` |

### 51. 数据库 / Schema 级对象删除 —— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `/api/object/op kind=database op=drop`（MySQL DROP DATABASE / PG DROP SCHEMA / SQL Server DROP DATABASE）；rename 明确拒绝 |
| 判据 | `grep -rn 'ObjectKind::Database' src include` 有命中；`ls scripts/verify_database_ops.py` 存在 |
| 验收 | `scripts/verify_database_ops.py` 14 项，已并入 `run-all-tests.sh` |

### 52. 同步/比较性能优化与基准 —— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | 哈希索引 + 预编译参数化批次 + `apply_batches`（execute_batch 多行 INSERT 聚合）；修复 column_map 更新 WHERE 列名；SQLite 结构同步补索引；基准 `verify_sync_perf` |
| 判据 | `grep -rn 'apply_batches\|DataSyncBatch' src include` 有命中；`ls scripts/verify_sync_perf.py docs/PERFORMANCE.md` 存在 |
| 验收 | `scripts/verify_sync_perf.py` 10 项（SQLite 20k 行 compare/sync/idempotent/incremental、30 表结构同步、MySQL 10k 行同步，阈值 + 校验和一致性），已并入 `run-all-tests.sh` |

---

## 二、已实现但文档曾写未实现

这一节给后续任务避坑用。以下条目在旧版 `COVERAGE.md` / `ROADMAP.md` /
`API-ALIGNMENT.md` 里被标成 `📋`（计划中）、`⬜`（未开始）或 `❌`，**实际都已实现且有验收**。

| 旧文档写法 | 实际状态 | 实现位置 | 验收 |
|---|---|---|---|
| 「定时备份 / 任务调度」列为缺口（原「一、3」） | ✅ 已实现 | `/api/schedule/{list,add,remove,run_now,enable}`（`src/server.cpp:3232` 的 `register_schedule_routes()` + `src/schedule.cpp` 调度器：`start_timer` 520 / `tick` 638 / `execute` 703，uv 定时器 + 工作线程执行），任务持久化在 `<data-dir>/schedules.json`（0600、写 tmp 再 rename） | `verify_schedule.py` 34 项（定时真的落文件、重启后任务仍在、remove 后不再跑） |
| 「结果分页」列为缺口（原「一、11」） | ✅ 已实现 | `POST /api/query/page`（`src/server.cpp:987`）→ `build_page_sql` / `build_count_sql`（`src/db/paging.cpp:122/180`）；MySQL/PG/SQLite 用 `LIMIT/OFFSET`，Oracle 用 `ROWNUM`（兼容 11g），SQL Server 用 `OFFSET/FETCH`（无 `ORDER BY` 时返回 `ok:false`） | `verify_paging.py`（89 项：5 后端 × 4 页集合比较、count、截断、分号、参数绑定） |
| 「自有格式还原」列为缺口（原「一、7」） | ✅ 已实现 | `POST /api/backup/restore`（`src/server.cpp:3364` 的 `register_backup_routes()`）→ `BackupService::restore`（`src/db/backup.cpp`）；支持 `target_schema` / `overwrite` / `dry_run`，逐对象返回 `{object,kind,status,error?}`，冲突返回 409 | `verify_restore.py` 41 项 |
| 「结果导出 CSV/JSON」列为「下一批优先级」第 1 条 | ✅ 已实现 | `POST /api/export`（`src/server.cpp:1381`）→ `ResultExporter::to_csv/to_json/to_sql_inserts`（`src/db/export.cpp:68/86/105`） | `verify_mssql` `export_csv`/`export_json`；`verify_oracle` 同名项 |
| 「取消查询」列为「下一批优先级」第 3 条 | ✅ 已实现（MySQL/PG） | `POST /api/cancel`（`src/server.cpp:1441`）；`server_session_id`（`mysql_backend.cpp`、`pg_backend.cpp`） | `scripts/verify_admin.py`：异步 `SLEEP(30)` → 取消 → 原请求返回「Query execution was interrupted」且后续查询可用；MariaDB 复用 MySQL 通路，其余后端按能力位 SKIP |
| 「结构同步」列为「下一批优先级」第 4 条 | ✅ 已实现 | `POST /api/sync/structure`（`src/server.cpp:1923`）→ `StructSyncService::diff/apply`（`src/db/sync.cpp:71/487`） | `verify_sync` S1–S8、`verify_struct_full` 21 项 |
| 「数据同步」列为「下一批优先级」第 5 条 | ✅ 已实现（含 dry-run） | `POST /api/sync/data`（`src/server.cpp:1989`）→ `DataSyncService::diff/apply`（`src/db/sync.cpp:510/691`） | `verify_sync` T1–T7、`verify_transfer_matrix` 128 项 |
| 「PostgreSQL / SQLite 后端」标 📋 | ✅ 已实现 | `src/db/pg_backend.cpp`、`pg_metadata.cpp`、`sqlite_backend.cpp`、`sqlite_metadata.cpp`；`make_session` 分支（`mysql_backend.cpp:270-288`） | `verify_pg` 32 项、`verify_sqlite` 20 项 |
| 「Redis / MongoDB 后端」标 📋 | ✅ 已实现 | `src/db/redis_backend.cpp`、`mongo_backend.cpp` | `verify_redis` 11 项、`verify_mongo` 9 项 |
| 「存储过程/函数列表」标 📋（`B10`） | ✅ 已实现 | `GET /api/meta/routines`（`src/server.cpp:4628`）→ `list_routines`（`metadata.cpp:399`、`pg_metadata.cpp:315`、`oracle_metadata.cpp:280`） | `verify_pg`、`verify_mariadb` D11 |
| 「事件调度器」标 📋（`B12`） | ✅ 已实现 | `GET /api/meta/events`（`src/server.cpp:4295` 的 `register_metadata_routes()`）→ `list_events`（`src/db/metadata.cpp`，仅 MySQL） | `scripts/verify_admin.py`：建 EVENT → 列表可见 → DROP → 列表消失 |
| 「用户/权限」标 📋 | ✅ 已实现 | `GET /api/meta/users`、`/api/meta/user_details`、`/api/meta/privileges`、`/api/meta/server_privileges`、`/api/meta/grant`、`/api/user/alter`（`src/server.cpp:1669` / `src/db/extras.cpp`） | `verify_extras` E4–E5、E8–E9（库级权限 / GRANT）；`verify_admin.py`（用户列表、用户详情、服务器级权限、改密 / 改属性 / 删用户） |
| 「单元格编辑 / 插入删除行 / 主键推断 / 无主键警告」标 📋 | ✅ 已实现 | `src/db/row_editor.cpp`；路由 `/api/edit/locator`、`update_cell`、`delete_row`、`insert_row`（`src/server.cpp:3962` 的 `register_edit_routes()`） | `verify_edit` 22 项、`verify_pg` P18、`verify_oracle` `edit_insert*`、`verify_mariadb` D16、`verify_sqlite` S13、`verify_mssql` |
| 「参数化查询」标 ❌「明确拒绝」 | ✅ 已实现 | `/api/query` 的 `params`（`src/server.cpp:935`）；各后端 `query(sql, params)` | `verify_api` C8（含防注入断言） |
| 「执行计划 EXPLAIN」标 📋/❌ | ✅ 已实现 | `POST /api/explain`（`src/server.cpp:1467`）→ `ExtrasService::explain`（`extras.cpp:14`） | `verify_extras` E1–E3、E11–E20 |
| 「SSL 连接」标 ❌/📋 | ✅ 已实现 | `ssl_mode/ssl_ca/ssl_cert/ssl_key`（`src/server.cpp:790-793`）→ DSN（`src/types.cpp:52-58`） | `verify_ssl` 9 项 |
| 「事务批量提交 5000 行」只写在 README | ✅ 已实现（同步任务内） | `DataSyncService::apply` 的 `commit_batch`（`src/db/sync.cpp`，默认 500，`/api/transfer`、`/api/sync/data`） | `verify_transfer_matrix` 的应用场景覆盖；`verify_admin.py` 覆盖 `/api/transfer` 的 `dry_run` / `apply` |
| 「会话级事务控制 / autocommit」列为缺口（原「一、8」） | ✅ 已实现 | `DbSession` 增加 `begin/commit/rollback/set_autocommit/tx_state`（`include/uvcat/db/session.h`，状态机 `TxControl`）；MySQL / PostgreSQL / SQLite / ODBC（SQL Server、Oracle）各自实现，MySQL/PG/SQLite 用 `START TRANSACTION`/`BEGIN`/`COMMIT`/`ROLLBACK`，ODBC 走 `SQLSetConnectAttr(AUTOCOMMIT_OFF)` + `SQLEndTran`；MongoDB / Redis 返回 `unsupported`。路由 `POST /api/tx/begin`、`/api/tx/commit`、`/api/tx/rollback`、`/api/tx/autocommit`，`GET /api/tx/status`（`src/server.cpp:3676` 的 `register_tx_routes()`）。语义：重复 `begin`、无事务 `commit/rollback` → `ok:false` + `code:"misuse"`；`autocommit=false` 时普通语句自动开事务，`commit`/`rollback` 后下一条语句重新开；`set_autocommit(true)` 提交未完成事务（同 MySQL `SET autocommit=1`）；关闭连接时未提交事务自动回滚并记日志；手写 SQL `BEGIN`/`COMMIT`/`ROLLBACK` 后同步 `status` | `scripts/verify_tx.py` 170 项（MySQL / PostgreSQL / SQLite / SQL Server / Oracle 各 32 项：rollback 后数量不变、commit 后 +2、重复 begin / 无事务 commit 的 misuse、autocommit=false 跨连接隔离、断开连接自动回滚、手写事务状态同步，SQL Server 另验 DDL 事务回滚；独立实例验证进程退出自动回滚；Mongo/Redis 的 unsupported；参数校验） |
| 「连接/查询超时」列为缺口（原「一、9」） | ✅ 已实现 | `AppConfig` 增加 `connect_timeout_sec`（默认 10）/ `query_timeout_sec`（默认 0 = 不限），命令行 `--connect-timeout <s>` / `--query-timeout <s>`（`src/config.cpp`）；`/api/query` 与 `/api/query/page` 接受可选 `timeout_ms` 覆盖全局默认（0 = 不限）。实现在 `include/uvcat/db/timeout.h` + `src/db/timeout.cpp`：建连用看守线程套期限，超时回 `ok:false` + `code:"connect_timeout"`，与认证失败（`code:"auth_failed"`）区分；查询到点用一条独立连接执行与 `/api/cancel` 相同的取消语句（`DbSession::cancel_running_query()`，MySQL `KILL QUERY` / PG `pg_cancel_backend`），回 `ok:false` + `code:"query_timeout"` + 「查询超时 <n> ms」，连接仍然可用。SQLite / ODBC / Redis / MongoDB 显式请求超时时如实回 `code:"unsupported"`（「该后端不支持查询超时」），不执行查询、不动连接；`/api/cancel` 改为复用同一条后端路径 | `scripts/verify_timeouts.py` 53 项（MySQL / PostgreSQL 各跑一遍 SLEEP 5s + 500ms 超时、超时后 `SELECT 1` 成功、`timeout_ms=0` 不超时、黑洞地址 1s 连接超时、认证失败区分、SQLite unsupported、`--query-timeout 1` / `--connect-timeout 1` 全局默认、三种超时互不影响） |
| 「SQL Server / Oracle 走 ODBC」标「缺驱动无法实测」 | ✅ 已实测 | `src/db/odbc_backend.cpp`；`mssql_metadata.cpp`、`oracle_metadata.cpp` | `verify_mssql` 62 项、`verify_oracle` 55 项 |
| 「多语句（需上游修复）」标 🚧 | ✅ 已实现 | `/api/query` 多条语句回 `results[]`（`src/server.cpp` 的 `/api/query` 分支），方言切分 `src/db/sql_split.cpp`、执行 `DbSession::query_multi`（`src/db/session_multi.cpp`）；单条语句仍回旧形状 | `scripts/verify_multi.py`（四后端 + 边界切分）与 `tests/unit/sql_split_test.cpp` |
| 「对象搜索（跨库按名）」列为缺口（原「一、5」） | ✅ 已实现 | `POST /api/search`（`src/server.cpp:4131` 的 `register_search_routes()`）→ `MetadataProvider::search_objects`（`src/db/metadata.cpp` 默认实现 + MySQL 覆写；PG 用 `ILIKE`/`LIKE`，`src/db/pg_metadata.cpp`）。`scope`（tables/columns/both）、`pattern` LIKE 语义、`schemas` 限定、`limit` + `truncated`、`case_sensitive`，省略 `schemas` 且 schema 数 > 20 时拒绝 | `scripts/verify_search.py` 42 项（MySQL/PG/SQLite 的命中、大小写、LIKE 通配、limit 截断、schema 上限、参数校验） |
| 「连接配置保存 / 分组颜色 / 导入导出」列为缺口（原「一、2」） | ✅ 已实现（保存 + 分组 + 颜色；导入导出未做） | `ConnectionStore`（`src/db/connection_store.cpp`）→ `GET/POST /api/connections`、`/api/connections/update`、`/api/connections/delete`、`/api/connections/open`（`src/server.cpp:2640` 的 `register_connection_routes()`）；`ConnectionSpec` 增加 `name/group/color/save_password`（`include/uvcat/types.h`）；口令仅在 `save_password=true` 时写入 `<data-dir>/connections.json`（0600，坏 JSON 备份为 `.bad-<ts>`） | `scripts/verify_connections.py` 39 项（列表无口令、文件 0600、重启持久化、同名覆盖换口令、删除断开在连会话、坏 JSON 容错） |
| 「查询历史」列为缺口（原「一、4」） | ✅ 已实现（含检索 / 翻页 / 回放，`task-75`） | `QueryHistory`（`src/db/query_history.cpp`）→ `GET /api/history`（过滤 `q` / `database` / `table` / `min_ms` / `ok`，`limit` 默认 50 上限 500，`before_id` 游标翻页；兼容旧 `limit` / `offset` / `ok_only`）、`POST /api/history/clear`、`POST /api/history/replay`（用**当前**连接重跑，连接已不存在回 `code:"connection_gone"`，不换别的连接）。每条记录带 `id`（jsonl 行偏移 + 1）、`connection_kind`、`database`、`error_code`、`rows`、`tables[]`；SQL 超 2 KB 截断并标 `truncated:true`。内存环形缓冲默认 200 条，`--history-size` 可配（0 = 不记录）。落盘 `<data-dir>/history.jsonl`（0600、追加写、每行一条 JSON），启动时**从文件尾部倒读**最后 capacity 条（`pread` + 几何扩窗，不整文件读入），坏行跳过。记录点：`/api/query`、`/api/query/page`、SQL 导入、replay（`source` 分别为 `query` / `page` / `import` / `replay`）；内部元数据查询不记录 | `scripts/verify_history.py` 114 项（旧接口回归）+ `scripts/verify_history_search.py` 75 项（q/min_ms/ok/database/table 过滤、before_id 两页不重不漏、replay 成功与 `connection_gone`、2 KB 截断、300 MB 探针峰值 RSS < 200 MB）+ `uvcat-history-test` 单测 58 项 |
| 「导入 CSV / SQL」列为缺口（原「一、6」） | ✅ 已实现 | `POST /api/import/csv`、`POST /api/import/sql`、`GET /api/import/status`、`POST /api/import/cancel`（`register_import_routes()`）→ `ImportService::import_csv/import_csv_file/import_sql/import_sql_file`（`src/db/import.cpp`）；CSV 支持引号包裹/字段内逗号与换行/`""` 转义/CRLF/BOM，空字段按 `null_as_empty` 决定 NULL 或空串；列数不匹配整行跳过并计入 `skipped`（错误最多保留 100 条）。**输入按 `chunk_bytes`（默认 1 MiB）分块读**、跨块的不完整行留在尾缓冲；**解析与执行解耦**：按 `batch_rows`（默认 1000，再按后端占位符上限分组）组多行 INSERT，发完立即释放，不保留整份 INSERT 文本；`file` 参数让服务端按块读盘，`async:true` 立即回 `import_id` 并由 `GET /api/import/status` 轮询；`POST /api/import/cancel` 在块/批边界生效。SQL 用增量切分器 `SqlStreamSplitter` 按顶层分号切分（跳过字符串字面量、引号标识符与 `--` / `#` / `/* */` 注释里的分号），`stop_on_error` 默认 true。`dry_run` 只解析不写；`max_rows` 超限直接 `ok:false`（不静默截断；文件导入写库前先只读计数）；`strict:true` 第一条坏行即失败并回滚整次导入；单请求体超 `AppConfig::max_body` 回 `ok:false` 并提示用 `file` 或分片（`UVCAT_MAX_BODY` 可调小） | `scripts/verify_import.py` 64 项（MySQL/PG 各 29 项 + Redis 1 项 + 小 `max_body` 5 项）；`scripts/verify_import_stream.py` 19 项（300 MB / 500 万行：行数与抽查逐字节、status 的 `rows_written` 递增、**导入进程 VmHWM 37 MB < 300 MB**、中途 cancel 后 `state=cancelled` 且写入 < 总行数） |
| 「表空间 / 分区浏览」列为缺口（原「一、10」） | ✅ 已实现 | `MetadataProvider::list_tablespaces` / `list_partitions`（`include/uvcat/db/metadata.h`），能力位 `DbCapability::Tablespaces` / `Partitions`；路由 `GET /api/meta/tablespaces`、`GET /api/meta/partitions`（`src/server.cpp:4295` 的 `register_metadata_routes()`）。MySQL 用 `INNODB_TABLESPACES`（需 PROCESS）→ `TABLESPACES_EXTENSIONS`（降级，`source:"user_view"`）→ MariaDB 的 `INNODB_SYS_TABLESPACES` / `TABLESPACES`；分区用 `information_schema.PARTITIONS`。PostgreSQL 用 `pg_tablespace` + `pg_tablespace_size`（无 CREATE 权限时大小留 0），分区 PG 12+ 用 `pg_partition_tree`、更早用 `pg_inherits` 递归。Oracle 用 `DBA_TABLESPACES` + `DBA_TABLESPACE_USAGE_METRICS` / `DBA_TAB_PARTITIONS`，普通用户降级到 `USER_TABLESPACES` / `ALL_TAB_PARTITIONS` 并标 `source:"user_view"`。SQL Server 用 `sys.filegroups` + `sys.partitions`。权限不足且无可降级视图时回 `ok:false` + `code:"failed"` 并写清需要什么权限；不支持的后端（SQLite/Redis/Mongo）回 `ok:false` + `code:"unsupported"`，不拿空数组冒充成功 | `scripts/verify_tablespaces.py` 70 项（MySQL 2 分区与 `information_schema.PARTITIONS` 对齐；PG `pg_default`/`pg_global` 大小与 2 分区；Oracle system 的 DBA 路径与普通用户的 USER_* 降级；SQL Server 文件组与分区方案；SQLite/Redis/Mongo 的 unsupported） |
| 「`/api/transfer` 一键搬库无验收」 | ✅ 已验收 | `POST /api/transfer`（`src/server.cpp:1836`）复用 `StructSyncService` + `DataSyncService`；支持 `dry_run`（`apply` 的反向别名），可只出脚本 | `scripts/verify_admin.py`：两个 MySQL 库之间搬表，`dry_run=true` 目标表不存在，`dry_run=false` 目标行数与内容一致 |
| 「后端抽象层（多库可扩展）」 | ✅ 已就绪，9 种连接类型 | `make_session`（`src/db/mysql_backend.cpp:270`）覆盖 MySQL/MariaDB/PG/SQLite/Redis/MongoDB/SQLServer/Oracle；Snowflake 返回 nullptr | `verify_*` 各后端套件 |

---

## 三、不是缺口、但容易被误报的

| 说法 | 事实 | 判据 |
|---|---|---|
| 「`.nb3` 解析待样本/逆向中」 | ✅ 读写均已实现并验收（对外格式名 `.uvbak`，与 `.nb3` 同构） | `src/db/nb3.cpp`、`nb3_writer.cpp`、`uvb_archive.cpp`；`verify_uvb`、`verify_uvb_multi` |
| 「备份校验只能靠服务端 `/api/backup/uvb/verify`」 | ❌ 已有离线命令行 `uvcat-verify`（`--json` / `--deep`，退出码 0/1/2，不连服务） | `src/tools/verify_main.cpp`；`verify_backup.py` F5/F6 |
| 「出问题是因为 libuvcpp 不支持参数化」 | 事实相反：参数化是 uvcat 在 `DbSession` 上自己实现的 | `include/uvcat/db/session.h:75-78` 的纯虚 `query(sql, params)` |
| 「`verify_objects.py` 没跑 = 对象操作没实现」 | 该脚本存在且能跑，只是**没被 `run-all-tests.sh` 收录** | `grep -n verify_objects scripts/run-all-tests.sh` 无输出；`verify_mssql`/`verify_oracle` 已覆盖 rename/truncate/drop |
| 「取消查询对 Oracle/SQL Server 可用」 | ✅ 已实现：`OdbcSession` 提供 `server_session_id()`（SQL Server `@@SPID` / Oracle SID+SERIAL#）、`supports_cancel()`、`cancel_running_query()`（SQL Server `KILL` + 自动重连，Oracle `ALTER SYSTEM CANCEL SQL`）；Oracle 无 `ALTER SYSTEM` 权限时如实 `unsupported` | `scripts/verify_odbc_cancel.py` 10 项 |


### 53. 整库脱敏（自动规则 + 跨表一致假名化）—— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `POST /api/mask/database` → `mask_database`（`include/uvcat/db/pseudonymize.h` + `src/db/pseudonymize.cpp`）：自动识别敏感列（列名/中文注释/类型；时间列默认跳过），逐表复用 `mask_table` 原地脱敏；新增 `pseudonymize` 技术（plate/vin/idcard/phone/name/org/address/engine/code/serial/ip/mac/email/secret/hex/text/json），输出格式保持且跨表一致（同 salt 同原值同假名）；JSON 递归按字段语义脱敏、自由文本覆盖 IP/邮箱/手机/身份证/号牌/百分号编码号牌/流水号/密码参数；支持 `dry_run`、`tables` 过滤、`salt`、`max_rows`/`sample_limit`/`use_transaction`/`continue_on_error` |
| 判据 | `grep -rn '/api/mask/database' src include` 有命中；`ls src/db/pseudonymize.cpp scripts/verify_mask_database.py` 存在 |
| 验收 | `scripts/verify_mask_database.py` 63 项（自动推断、dry_run 不改库、格式保持、时间列不变、跨表一致与 join、JSON 嵌套/日志/URL 内嵌脱敏、salt 可复现、tables 过滤、SQLite、Redis/Mongo unsupported、参数校验、pseudonymize 技术校验与 NULL 透传），已并入 `run-all-tests.sh` |


### 54. 脱敏模板 / 隐私模式 / 本地角色权限 —— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `POST /api/mask/templates/scan` 一键扫描（列名/中文注释/数据类型 number/string/date + 全局关键词）生成模板（每个表对应表模板条目、列清单、record_columns 主键记录标识），用户可修改后 `POST /api/mask/templates` 保存到本地 `<data-dir>/mask_templates.json`（0600）；`GET /api/mask/templates`、`/delete`、`/activate`；`GET/POST /api/privacy` 控制隐私模式与活动模板；隐私模式下 `/api/query`、`/api/query/page`、`/api/query/build` 实时替换敏感列值；`/api/export`、`/api/export/xlsx`、`/api/backup/dump_sql`、`/api/backup/uvb/write`、`/api/backup/schema` 支持 `masked`/`mask_template` 脱敏输出；本地 RBAC：`GET/POST /api/security/{status,roles,roles/delete,users,users/delete,config,password}` + `/api/auth/{login,logout}`，自定义角色 CRUD、角色权限动态生效、用户级 permissions 覆盖、密码 salted SHA-256 登录、登出 token 轮换、Bearer/X-Uvcat-Token 认证；权限 data:real/data:edit/ddl:create/ddl:alter/ddl:drop/ddl:maintenance/mask:manage/security:manage；无 data:real 强制脱敏只读，无 data:edit 禁 DML/编辑，DDL 在 SQL 与路由都按 create/alter/drop/maintenance 细分校验；auth_enabled 默认 false 保持兼容 |
| 判据 | `grep -rn '/api/mask/templates\|/api/privacy\|/api/security/' src include` 有命中；`ls src/db/mask_template_store.cpp src/db/security_store.cpp src/db/mask_runtime.cpp scripts/verify_mask_template.py` 存在 |
| 验收 | `scripts/verify_mask_template.py` 126 项（扫描/分类/关键词/每表模板/record_columns、修改禁用规则、本地文件 0600、隐私模式查询/分页/query-build、数字与日期类型脱敏、跨表一致、CSV/JSON/XLSX 脱敏导出、dump_sql/uvb/backup_schema 脱敏备份、native 拒绝、用户/角色 CRUD、认证 401、masked 只读与禁止编辑/原始备份、real 真实数据、mask:manage 授权、全局隐私开关、参数校验），已并入 `run-all-tests.sh` |


### 55. MCP AI 接口 / API Key / 审批 / 审计回放 / Skills / 危险命令拦截 —— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `/mcp` JSON-RPC 2.0（initialize / notifications / ping / tools/list / tools/call / resources/list / resources/read），工具：uvcat_list_connections、uvcat_list_schemas、uvcat_list_tables、uvcat_describe_table、uvcat_query、uvcat_request_approval、uvcat_get_approval、uvcat_list_skills、uvcat_read_skill；`/api/api-keys*` 独立 API Key 管理（permissions / allowed_connections / allowed_schemas / expires_at_ms / rotate / delete，secret 仅创建/轮换返回并 salted SHA-256 落盘）；`/api/approvals/{request,approve,reject,execute}` 申请-审核-执行；`GET /api/audit`（actor/action/connection/code/ok/before_id/limit 过滤分页）、`POST /api/audit/replay`、`/api/audit/clear`；`/api/skills*` 官方技能目录/下载 SKILL.md/安装/启用/自定义上传/删除；`/api/security/config` 危险命令拦截配置（guard_enabled + drop_database/delete_without_where/update_without_where/truncate/system_settings），覆盖 `/api/query`、`/api/object/op`、`/api/admin/set_variable`、MCP 查询 |
| 判据 | `grep -rn '/mcp\|/api/api-keys\|/api/approvals\|/api/audit\|/api/skills' src include` 有命中；`ls src/db/danger_guard.cpp src/db/audit_store.cpp src/db/approval_store.cpp src/db/api_key_store.cpp src/db/skill_store.cpp scripts/verify_ai_governance.py` 存在 |
| 验收 | `scripts/verify_ai_governance.py` 98 项（API Key CRUD/轮换/过期/范围/脱敏、MCP 握手/工具/资源/错误、Skills 下载安装启用自定义、危险拦截及单项/总开关、审批申请/通过/驳回/执行/状态机、审计过滤/落盘 0600/回放、认证开启兼容），已并入 `run-all-tests.sh` |

### 56. 智能同步（结构 + 数据自动同步 + 自适应限速/暂停/并发 + 二次差异比对）—— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `POST /api/sync/smart` → `run_smart_sync`（`include/uvcat/db/smart_sync.h` + `src/db/smart_sync.cpp`）：结构 diff/apply → 数据 diff/apply → 完成后二次结构+数据比对；自适应控制本机 `/proc` CPU/内存/IO/load 阈值暂停与降批/降并发（暂停累计受 `max_pause_ms_total` 限制，CPU/IO 按最小采样窗口平滑），远端按单行延迟 EWMA 基线降速/恢复；MySQL/PG 并发目标写入（`open_target_extra`），SQLite 自动串行；`apply` 默认 false（预览），`verify_after` 可配；响应 `adaptive` / `tables` / `verify_*` |
| 判据 | `grep -rn '/api/sync/smart' src include` 有命中；`ls src/db/smart_sync.cpp scripts/verify_smart_sync.py` 存在 |
| 验收 | `scripts/verify_smart_sync.py` 22 项（SQLite 全流程/幂等/增量/索引、本机 CPU/内存阈值暂停、远端延迟降速、adaptive=false、structure/data 开关、tables/where 过滤、include_drops、参数校验、Redis unsupported、MySQL 多并发写入/增量/删除二次比对），已并入 `run-all-tests.sh` |


### 57. 综合性能基准（查询/分页/并发/导入导出/智能同步）—— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `scripts/verify_perf.py`：点查询延迟、30k 行分页、元数据列表、4 线程并发查询、CSV 导入 2 万行、CSV 导出 3 万行落盘、智能同步 3 万行（结构+数据+二次比对）、智能同步幂等；带宽松防退化门槛与汇总输出；结果记入 `docs/PERFORMANCE.md`；与 `verify_sync_perf.py`（同步算法 + MySQL 跨库基准）互补 |
| 判据 | `ls scripts/verify_perf.py` 存在；`grep -n verify_perf scripts/run-all-tests.sh` 有命中 |
| 验收 | `scripts/verify_perf.py` 9 项，已并入 `run-all-tests.sh` |


### 58. 集群管理 / 主备管理（uvdbproxy 代理、多主多备、拓扑监控）—— 📋 商业授权版规划，社区版不提供

| 项 | 内容 |
|---|---|
| 决策 | **当前不实现**，仅写入开发计划；计划仅在商业授权版本提供，社区版无对应路由/功能 |
| 计划 | 见 `docs/CLUSTER.md`：主备管理（标签/服务 ID/角色/权重、复制健康监控、一键设置主备与切换）、多主 + `uvdbproxy`（镜像模式：多主同写/热备负载均衡/按客户端会话粘性/权重；分布式切片模式：hash%N 路由、查询多主合并、每个主节点必须配备用 binlog 同步节点）、拓扑图健康监控、商业 License 门控与社区隔离 |
| 判据 | `grep -rn '/api/cluster' src include` → 当前无命中（社区版按计划不实现）；规划文档 `docs/CLUSTER.md` 与 `docs/ROADMAP.md` 第 4 层存在 |


### 59. 真实环境模拟验收（MySQL 业务库 + 负载/慢库/并发 + 脱敏 + 治理）—— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `scripts/verify_realistic_env.py`（41 项）在真实 Docker MySQL 上构造 6 表 11,301 行生产风格业务库（唯一键/索引/JSON/中文 PII/跨表日志），验收智能同步 dry-run/全量/幂等/增量/二次比对、本机 CPU 高负载暂停降批、目标库 2ms/行触发器延迟降速、同步期间并发业务写入、真实库点查询与 CSV 导出、整库脱敏（格式保持/时间列不变/JSON 与跨表文本一致假名）、全局隐私模式、RBAC real/masked 差异与只读拒绝、MCP 真实/脱敏 Key、审批执行、危险 SQL 拦截、审计与回放。过程中修复 `MaskRuntime` 混合反引号 `` `schema`.table `` 表名解析、整库脱敏常见列名/JSON 类型自动识别、智能同步并发暂停预算竞争 3 个问题 |
| 判据 | `ls scripts/verify_realistic_env.py` 存在；`grep -n verify_realistic_env scripts/run-all-tests.sh` 有命中 |
| 验收 | `scripts/verify_realistic_env.py` 41 项，已并入 `run-all-tests.sh` |


### 60. 跨数据库传输模板（表映射 / 字段自动映射 / 跨方言 DDL / 脱敏传输）—— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `POST /api/transfer/template` 生成传输模板（表映射、字段自动映射、显式覆盖、目标方言 DDL 预览、可选脱敏类别）；`POST /api/transfer/apply` 按确认模板建表并流式搬运数据（keyset 分页、Oracle 单行批量绑定/日期格式、COUNT 校验、truncate/where/max_rows）；`type_map.cpp` 提供 MySQL/MariaDB/PostgreSQL/SQLite/SQL Server/Oracle 类型互译；`/api/sync/data`、`/api/sync/smart` 支持 `table_map` + `auto_column_map` |
| 判据 | `ls src/db/transfer.cpp src/db/type_map.cpp scripts/verify_transfer_template.py` 存在；`grep -rn '/api/transfer/template\|/api/transfer/apply' src include` 有命中 |
| 验收 | `scripts/verify_transfer_template.py` 28 项，已并入 `run-all-tests.sh` |


### 61. 六引擎跨数据库互传全矩阵 —— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `scripts/verify_transfer_cross_matrix.py`：MySQL / MariaDB / PostgreSQL / SQLite / SQL Server / Oracle 六个引擎全部 30 个有向组合，逐对验证模板映射、流式传输与校验、`/api/sync/data` 跨引擎增量修复、脱敏传输；修复 Oracle 元数据类型精度/长度、Oracle DATE/TIMESTAMP 绑定与单行批量写入、SQLite nullable 元数据、跨后端 LIMIT/TOP/FETCH、时间文本归一化比较、PG/SQL Server 主键索引重复等问题 |
| 判据 | `ls scripts/verify_transfer_cross_matrix.py` 存在；`grep -n verify_transfer_cross_matrix scripts/run-all-tests.sh` 有命中 |
| 验收 | `scripts/verify_transfer_cross_matrix.py` 120 项（30/30 组合），已并入 `run-all-tests.sh` |


### 62. 580 万行真实 MySQL 库跨引擎传输测试 —— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `scripts/verify_detection_transfer.py` 读取本机 MySQL `detection`（164 表约 580 万行，只读），经传输模板/流式搬运到 PG / SQL Server / Oracle 等独立目标 schema，可 `--tables`/`--limit`/`--mask`/`--structure-only`/`--dry-run`；实测结果见 `docs/PERFORMANCE.md` |
| 判据 | `ls scripts/verify_detection_transfer.py` 存在 |
| 验收 | 本机 `detection` 实测（记录于 `docs/PERFORMANCE.md`） |


### 63. 传输后台任务（异步 / 进度 / 取消 / 断点续传）—— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `/api/transfer/apply` 支持 `async:true` + `job_id`；新增 `GET /api/transfer/status`、`POST /api/transfer/cancel`、`POST /api/transfer/resume`、`GET /api/transfer/jobs`；传输核心增加 `TransferRunControl`（进度回调 / 取消回调 / checkpoint 输入输出），按 chunk（多行 INSERT 单语句或 Oracle 单次批量）保存单表 checkpoint 到 `<data-dir>/transfer_jobs/<id>.state.json`（0600）；模板/结果分别落盘 `.meta.json`/`.result.json`；支持取消后同 job_id 续传与服务重启后（重新提供连接）续传；keyset 单列主键与 OFFSET 分页均支持 |
| 判据 | `grep -rn '/api/transfer/status\|/api/transfer/cancel\|/api/transfer/resume' src include` 有命中；`ls scripts/verify_transfer_job.py` 存在 |
| 验收 | `scripts/verify_transfer_job.py` 13 项（12 万行 async 进度/完成校验、后台建模板 + job_id 冲突、取消保留部分行、续传补齐无重复、30000 行取消→重启服务→状态恢复→resume 完成），另手工验证重启后续传；已并入 `run-all-tests.sh` |


### 64. 传输模板持久化与定时任务接入 —— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `TransferTemplateStore` 持久化 `<data-dir>/transfer_templates.json`（0600，坏文件备份）；`GET/POST /api/transfer/templates`、`/api/transfer/templates/delete`、`/api/transfer/template` `save_as`、`/api/transfer/apply` `template_name`；`transfer_template_serialize/deserialize` 复用；`schedule` 支持 `kind=transfer_template` + `template_name`（任务 JSON 持久化/回显、`execute` 调 `apply_transfer`、`/api/schedule/add` 校验与默认值） |
| 判据 | `ls include/uvcat/db/transfer_template_store.h src/db/transfer_template_store.cpp scripts/verify_transfer_template_store.py` 存在；`grep -rn '/api/transfer/templates\|transfer_template' src include` 有命中 |
| 验收 | `scripts/verify_transfer_template_store.py` 19 项 + `verify_schedule` 34 项 / `verify_schedule_ext` 23 项回归通过，已并入 `run-all-tests.sh` |


### 65. 传输冲突策略与内容级抽样校验 —— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `TransferTemplate.conflict`（insert / skip / upsert / replace）按主键批量查目标已有行执行跳过/更新/先删后插，统计 `rows_inserted/rows_updated/rows_skipped`；`verify_content` 抽样源/目标同主键样本，经脱敏 + 日期/时间/数值/JSON 规范化逐列比对，返回 `content_verified/content_rows_checked/content_mismatches/content_detail`，失败 `verify_content_failed`；模板/响应/任务 JSON 全链路透传 |
| 判据 | `grep -n 'conflict' include/uvcat/db/transfer.h src/db/transfer.cpp | head` 有命中；`ls scripts/verify_transfer_conflict.py` 存在 |
| 验收 | `scripts/verify_transfer_conflict.py` 9 项（含 MySQL→PG 跨引擎 upsert + 内容校验），已并入 `run-all-tests.sh` |


### 66. 大批量传输吞吐优化（SQL Server / Oracle）—— ✅ 已完成（阶段性）

| 项 | 内容 |
|---|---|
| 结果 | SQL Server 目标插入改为字面量多行 INSERT（1000 行/512KiB 拆分、数值/日期字面量、Unicode N''）；Oracle 保持 500 行单行 execute_batch（INSERT ALL 字面量实测更慢已回退）；`c_vehicle` 95,751×40 → SQL Server 116.7s→65.8s（1.77×），Oracle ~20s；记录于 `docs/PERFORMANCE.md`；后续可评估原生 Bulk Copy/批接口或按表并行 |
| 判据 | `grep -n 'SQL Server：字面量' src/db/transfer.cpp` 有命中；`grep -n 'c_vehicle' docs/PERFORMANCE.md` 有命中 |
| 验收 | 跨引擎 30 方向矩阵（120 项）、verify_transfer_template（28）、verify_transfer_conflict（9）、verify_transfer_job（13）全部通过；实测记录见 `docs/PERFORMANCE.md` |


### 67. 大表流式同步（sync/data 与 smart 同步内存优化）—— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `DataSyncService::diff` 流式分支：单列主键按 keyset 分批读源表、按主键 IN 查目标对应行，逐块生成批次并通过 `on_batches` 应用（smart 同步接自适应控制器），删除按目标主键 keyset 分批校验；脚本 4MB 截断（`script_truncated`）；复合/无主键回退；`/api/sync/smart` 与二次比对自动流式；`/api/sync/data` 默认 `streaming:true` |
| 判据 | `grep -n 'opt.streaming' src/db/sync.cpp src/db/smart_sync.cpp src/server.cpp | head` 有命中；`ls scripts/verify_sync_stream.py` 存在 |
| 验收 | `scripts/verify_sync_stream.py` 8 项 + verify_sync/sync_perf/sync_cross/transfer_matrix/smart_sync/perf 回归全部通过，已并入 `run-all-tests.sh` |


### 68. ODBC 取消查询与查询超时（SQL Server / Oracle）—— ✅ 已完成

| 项 | 内容 |
|---|---|
| 结果 | `OdbcSession` 打开时探测服务器会话标识并缓存：SQL Server `SELECT @@SPID`，取消 `KILL <spid>`（下次使用前自动重连保证连接对象可用）；Oracle `SID` + `v$session.serial#`，具备 `ALTER SYSTEM` 权限时执行 `ALTER SYSTEM CANCEL SQL '<sid>, <serial>'`，无权限时 `supports_cancel=false`、显式 `timeout_ms` 返回 `unsupported`；能力位增加 `Cancellable`；`/api/cancel` 与 `/api/query` timeout_ms 均生效 |
| 判据 | `grep -n 'server_session_id\|cancel_running_query' src/db/odbc_backend.cpp` 有命中；`ls scripts/verify_odbc_cancel.py` 存在 |
| 验收 | `scripts/verify_odbc_cancel.py` 10 项（SQL Server/Oracle 超时 0.5s 级中断且连接续用、异步 `/api/cancel`、Oracle 普通用户 unsupported），已并入 `run-all-tests.sh` |
