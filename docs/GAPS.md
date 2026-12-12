# 缺口清单（只列核实后确实没有的）

判据统一为「源码里没有这个路由/函数」或「路由存在但无任何调用方」。
逐条给了可直接执行的判据命令；命令在仓库根目录执行。

工作量口径：**小** = 接线/加路由，≤1 天；**中** = 需要新写服务层，1–3 天；
**大** = 需要新子系统或碰上游库，>3 天。

---

## 一、确实没有的功能 / 还没做完的功能

### 1. SSH 隧道 —— 🚧 已实现，缺验收脚本

| 项 | 内容 |
|---|---|
| 影响 | 生产库只开放堡垒机时，此前完全无法使用 |
| 现状 | `ConnectionSpec` 增 `ssh_host/ssh_port/ssh_user/ssh_key/ssh_extra_args`（`include/uvcat/types.h`）；`/api/connect` 解析 `"ssh": {...}`；`src/db/ssh_tunnel.cpp` 复用系统 `ssh -N -L`（`BatchMode=yes`，不引入 libssh2）。隧道断开后下一次查询回 `ssh_tunnel_down`，进程退出统一回收 ssh 子进程 |
| 判据 | `grep -rn 'ssh_tunnel' src include` → 命中；`grep -n 'verify_ssh' scripts/run-all-tests.sh` → 零命中 |
| 还缺 | `scripts/verify_ssh.py`（本机 sshd 跳板 + 断开无残留 + 认证失败 + `-oProxyCommand` 被拒 + 杀 ssh 后报错），并加进 `run-all-tests.sh` |
| 工作量 | 小（只差用例） |

### 2. 连接配置保存 —— 已实现，见「二、已实现但文档曾写未实现」

`/api/connections` / `update` / `delete` / `open` 已接线，落盘到
`<data-dir>/connections.json`（0600），验收脚本 `scripts/verify_connections.py`。

### 3. 定时备份 / 任务调度 —— 已实现，见「二、已实现但文档曾写未实现」

### 4. 查询历史 —— 已实现，见「二、已实现但文档曾写未实现」

`QueryHistory`（`src/db/query_history.cpp`）→ `GET /api/history`、
`POST /api/history/clear`、`POST /api/history/replay`（`src/server.cpp` 的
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
`scripts/verify_tablespaces.py`（69 项）。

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

### 13. 备份扩展名对外改 `.uvb` —— 📋 计划中

| 项 | 内容 |
|---|---|
| 影响 | 当前产出物默认后缀是 `.nb3`；对外应叫 `.uvb`（协议同构） |
| 现状 | 路由 `/api/backup/nb3/{read,data,verify,write}`，默认文件名 `<schema>.nb3`（`src/server.cpp` 的 `register_backup_routes()`） |
| 需要改 | 新路由 `/api/backup/uvb/*`（旧路径保留别名）、默认后缀 `.uvb`、读写都接受两种扩展名、文档改口 |
| 工作量 | 小 |

### 14. `verify_backup.py` 的 `probe_nb3` 用例指向不存在的路由

| 项 | 内容 |
|---|---|
| 影响 | 该套件在打印汇总前 404 中断，`run-all-tests.sh` 因此拿不到它的 PASS/FAIL（不计入总数） |
| 判据 | `grep -n 'backup/probe_nb3' scripts/verify_backup.py` 命中；`grep -n 'backup/probe_nb3' src/server.cpp` 零命中 |
| 需要改 | 加 `/api/backup/probe_nb3` 路由（`BackupService::probe_nb3` 已在 `src/db/backup.cpp`），或把用例改调 nb3 读取路由 |
| 工作量 | 小 |

---

## 二、已实现但文档曾写未实现

这一节给后续任务避坑用。以下条目在旧版 `COVERAGE.md` / `ROADMAP.md` /
`API-ALIGNMENT.md` 里被标成 `📋`（计划中）、`⬜`（未开始）或 `❌`，**实际都已实现且有验收**。

| 旧文档写法 | 实际状态 | 实现位置 | 验收 |
|---|---|---|---|
| 「定时备份 / 任务调度」列为缺口（原「一、3」） | ✅ 已实现 | `/api/schedule/{list,add,remove,run_now,enable}`（`src/server.cpp` 路由 + `src/schedule.cpp` 调度器，uv 定时器 + 工作线程执行），任务持久化在 `<data-dir>/schedules.json`（0600、写 tmp 再 rename） | `verify_schedule.py`（定时真的落文件、重启后任务仍在、remove 后不再跑） |
| 「结果分页」列为缺口（原「一、11」） | ✅ 已实现 | `POST /api/query/page`（`src/server.cpp:625`）→ `build_page_sql` / `build_count_sql`（`src/db/paging.cpp:122/180`）；MySQL/PG/SQLite 用 `LIMIT/OFFSET`，Oracle 用 `ROWNUM`（兼容 11g），SQL Server 用 `OFFSET/FETCH`（无 `ORDER BY` 时返回 `ok:false`） | `verify_paging.py`（89 项：5 后端 × 4 页集合比较、count、截断、分号、参数绑定） |
| 「自有格式还原」列为缺口（原「一、7」） | ✅ 已实现 | `POST /api/backup/restore`（`src/server.cpp` 的 `register_backup_routes()`）→ `BackupService::restore`（`src/db/backup.cpp`）；支持 `target_schema` / `overwrite` / `dry_run`，逐对象返回 `{object,kind,status,error?}`，冲突返回 409 | `verify_restore.py` 41 项 |
| 「结果导出 CSV/JSON」列为「下一批优先级」第 1 条 | ✅ 已实现 | `POST /api/export`（`src/server.cpp:437`）→ `ResultExporter::to_csv/to_json/to_sql_inserts`（`src/db/export.cpp:68/86/105`） | `verify_mssql` `export_csv`/`export_json`；`verify_oracle` 同名项 |
| 「取消查询」列为「下一批优先级」第 3 条 | ✅ 已实现（MySQL/PG） | `POST /api/cancel`（`src/server.cpp`）；`server_session_id`（`mysql_backend.cpp`、`pg_backend.cpp`） | `scripts/verify_admin.py`：异步 `SLEEP(30)` → 取消 → 原请求返回「Query execution was interrupted」且后续查询可用；MariaDB 复用 MySQL 通路，其余后端按能力位 SKIP |
| 「结构同步」列为「下一批优先级」第 4 条 | ✅ 已实现 | `POST /api/sync/structure`（`src/server.cpp:1000`）→ `StructSyncService::diff/apply`（`src/db/sync.cpp:71/487`） | `verify_sync` S1–S8、`verify_struct_full` 21 项 |
| 「数据同步」列为「下一批优先级」第 5 条 | ✅ 已实现（含 dry-run） | `POST /api/sync/data`（`src/server.cpp:1066`）→ `DataSyncService::diff/apply`（`src/db/sync.cpp:510/691`） | `verify_sync` T1–T7、`verify_transfer_matrix` 128 项 |
| 「PostgreSQL / SQLite 后端」标 📋 | ✅ 已实现 | `src/db/pg_backend.cpp`、`pg_metadata.cpp`、`sqlite_backend.cpp`、`sqlite_metadata.cpp`；`make_session` 分支（`mysql_backend.cpp:270-288`） | `verify_pg` 23 项、`verify_sqlite` 15 项 |
| 「Redis / MongoDB 后端」标 📋 | ✅ 已实现 | `src/db/redis_backend.cpp`、`mongo_backend.cpp` | `verify_redis` 11 项、`verify_mongo` 9 项 |
| 「存储过程/函数列表」标 📋（`B10`） | ✅ 已实现 | `GET /api/meta/routines`（`src/server.cpp:1910`）→ `list_routines`（`metadata.cpp:209`、`pg_metadata.cpp:232`、`oracle_metadata.cpp:209`） | `verify_pg`、`verify_mariadb` D11 |
| 「事件调度器」标 📋（`B12`） | ✅ 已实现 | `GET /api/meta/events`（`src/server.cpp` 的 `register_metadata_routes()`）→ `list_events`（`src/db/metadata.cpp`，仅 MySQL） | `scripts/verify_admin.py`：建 EVENT → 列表可见 → DROP → 列表消失 |
| 「用户/权限」标 📋 | ✅ 已实现 | `GET /api/meta/users`、`/api/meta/user_details`、`/api/meta/privileges`、`/api/meta/server_privileges`、`/api/meta/grant`、`/api/user/alter`（`src/server.cpp` / `src/db/extras.cpp`） | `verify_extras` E4–E5、E8–E9（库级权限 / GRANT）；`verify_admin.py`（用户列表、用户详情、服务器级权限、改密 / 改属性 / 删用户） |
| 「单元格编辑 / 插入删除行 / 主键推断 / 无主键警告」标 📋 | ✅ 已实现 | `src/db/row_editor.cpp`；路由 `/api/edit/locator`、`update_cell`、`delete_row`、`insert_row`（`src/server.cpp` 的 `register_edit_routes()`） | `verify_edit` 22 项、`verify_pg` P18、`verify_oracle` `edit_insert*`、`verify_mariadb` D16、`verify_sqlite` S13、`verify_mssql` |
| 「参数化查询」标 ❌「明确拒绝」 | ✅ 已实现 | `/api/query` 的 `params`（`src/server.cpp:407`）；各后端 `query(sql, params)` | `verify_api` C8（含防注入断言） |
| 「执行计划 EXPLAIN」标 📋/❌ | ✅ 已实现 | `POST /api/explain`（`src/server.cpp:548`）→ `ExtrasService::explain`（`extras.cpp:14`） | `verify_extras` E1–E3、E11–E20 |
| 「SSL 连接」标 ❌/📋 | ✅ 已实现 | `ssl_mode/ssl_ca/ssl_cert/ssl_key`（`src/server.cpp:360-363`）→ DSN（`src/types.cpp:52-58`） | `verify_ssl` 9 项 |
| 「事务批量提交 5000 行」只写在 README | ✅ 已实现（同步任务内） | `DataSyncService::apply` 的 `commit_batch`（`src/db/sync.cpp`，默认 500，`/api/transfer`、`/api/sync/data`） | `verify_transfer_matrix` 的应用场景覆盖；`verify_admin.py` 覆盖 `/api/transfer` 的 `dry_run` / `apply` |
| 「会话级事务控制 / autocommit」列为缺口（原「一、8」） | ✅ 已实现 | `DbSession` 增加 `begin/commit/rollback/set_autocommit/tx_state`（`include/uvcat/db/session.h`，状态机 `TxControl`）；MySQL / PostgreSQL / SQLite / ODBC（SQL Server、Oracle）各自实现，MySQL/PG/SQLite 用 `START TRANSACTION`/`BEGIN`/`COMMIT`/`ROLLBACK`，ODBC 走 `SQLSetConnectAttr(AUTOCOMMIT_OFF)` + `SQLEndTran`；MongoDB / Redis 返回 `unsupported`。路由 `POST /api/tx/begin`、`/api/tx/commit`、`/api/tx/rollback`、`/api/tx/autocommit`，`GET /api/tx/status`（`src/server.cpp` 的 `register_tx_routes()`）。语义：重复 `begin`、无事务 `commit/rollback` → `ok:false` + `code:"misuse"`；`autocommit=false` 时普通语句自动开事务，`commit`/`rollback` 后下一条语句重新开；`set_autocommit(true)` 提交未完成事务（同 MySQL `SET autocommit=1`）；关闭连接时未提交事务自动回滚并记日志；手写 SQL `BEGIN`/`COMMIT`/`ROLLBACK` 后同步 `status` | `scripts/verify_tx.py` 170 项（MySQL / PostgreSQL / SQLite / SQL Server / Oracle 各 32 项：rollback 后数量不变、commit 后 +2、重复 begin / 无事务 commit 的 misuse、autocommit=false 跨连接隔离、断开连接自动回滚、手写事务状态同步，SQL Server 另验 DDL 事务回滚；独立实例验证进程退出自动回滚；Mongo/Redis 的 unsupported；参数校验） |
| 「连接/查询超时」列为缺口（原「一、9」） | ✅ 已实现 | `AppConfig` 增加 `connect_timeout_sec`（默认 10）/ `query_timeout_sec`（默认 0 = 不限），命令行 `--connect-timeout <s>` / `--query-timeout <s>`（`src/config.cpp`）；`/api/query` 与 `/api/query/page` 接受可选 `timeout_ms` 覆盖全局默认（0 = 不限）。实现在 `include/uvcat/db/timeout.h` + `src/db/timeout.cpp`：建连用看守线程套期限，超时回 `ok:false` + `code:"connect_timeout"`，与认证失败（`code:"auth_failed"`）区分；查询到点用一条独立连接执行与 `/api/cancel` 相同的取消语句（`DbSession::cancel_running_query()`，MySQL `KILL QUERY` / PG `pg_cancel_backend`），回 `ok:false` + `code:"query_timeout"` + 「查询超时 <n> ms」，连接仍然可用。SQLite / ODBC / Redis / MongoDB 显式请求超时时如实回 `code:"unsupported"`（「该后端不支持查询超时」），不执行查询、不动连接；`/api/cancel` 改为复用同一条后端路径 | `scripts/verify_timeouts.py` 53 项（MySQL / PostgreSQL 各跑一遍 SLEEP 5s + 500ms 超时、超时后 `SELECT 1` 成功、`timeout_ms=0` 不超时、黑洞地址 1s 连接超时、认证失败区分、SQLite unsupported、`--query-timeout 1` / `--connect-timeout 1` 全局默认、三种超时互不影响） |
| 「SQL Server / Oracle 走 ODBC」标「缺驱动无法实测」 | ✅ 已实测 | `src/db/odbc_backend.cpp`；`mssql_metadata.cpp`、`oracle_metadata.cpp` | `verify_mssql` 57 项、`verify_oracle` 44 项 |
| 「多语句（需上游修复）」标 🚧 | ✅ 可用，但只返回首个结果集 | `/api/query`（`src/server.cpp:401`） | `verify_mssql` `query_batch_select` |
| 「对象搜索（跨库按名）」列为缺口（原「一、5」） | ✅ 已实现 | `POST /api/search`（`src/server.cpp` 的 `register_search_routes()`）→ `MetadataProvider::search_objects`（`src/db/metadata.cpp` 默认实现 + MySQL 覆写；PG 用 `ILIKE`/`LIKE`，`src/db/pg_metadata.cpp`）。`scope`（tables/columns/both）、`pattern` LIKE 语义、`schemas` 限定、`limit` + `truncated`、`case_sensitive`，省略 `schemas` 且 schema 数 > 20 时拒绝 | `scripts/verify_search.py` 42 项（MySQL/PG/SQLite 的命中、大小写、LIKE 通配、limit 截断、schema 上限、参数校验） |
| 「连接配置保存 / 分组颜色 / 导入导出」列为缺口（原「一、2」） | ✅ 已实现（保存 + 分组 + 颜色；导入导出未做） | `ConnectionStore`（`src/db/connection_store.cpp`）→ `GET/POST /api/connections`、`/api/connections/update`、`/api/connections/delete`、`/api/connections/open`（`src/server.cpp` 的 `register_connection_routes()`）；`ConnectionSpec` 增加 `name/group/color/save_password`（`include/uvcat/types.h`）；口令仅在 `save_password=true` 时写入 `<data-dir>/connections.json`（0600，坏 JSON 备份为 `.bad-<ts>`） | `scripts/verify_connections.py` 34 项（列表无口令、文件 0600、重启持久化、同名覆盖换口令、删除断开在连会话、坏 JSON 容错） |
| 「查询历史」列为缺口（原「一、4」） | ✅ 已实现 | `QueryHistory`（`src/db/query_history.cpp`）→ `GET /api/history`（`limit` / `offset` / `ok_only`，倒序、最新为 index 0）、`POST /api/history/clear`、`POST /api/history/replay`（只返回 `connection_id` / `sql`，不执行）。内存环形缓冲默认 200 条，`--history-size` 可配（0 = 不记录）；SQL 超 4 KB 按 UTF-8 边界截断并标 `truncated:true`。落盘 `<data-dir>/history.jsonl`（0600、追加写、每行一条 JSON），启动时读回最后 capacity 条，坏行跳过。记录点：`/api/query`、`/api/query/page`、SQL 导入的每条语句（`source` 分别为 `query` / `page` / `import`）；内部元数据查询不记录 | `scripts/verify_history.py` 111 项（5 条 SQL 倒序与 `elapsed_ms`/`ok` 一致、错 SQL 的 `ok:false`+`error`、长 SQL 截断、page/import 记录且 meta 不记、分页与 `ok_only`、replay 不执行不新增、保存连接的 `connection_name`、文件 0600、重启后条数与内容一致、clear 清空文件、`--history-size 3` 只留最后 3 条、`--history-size 0` 关闭记录） |
| 「导入 CSV / SQL」列为缺口（原「一、6」） | ✅ 已实现 | `POST /api/import/csv`、`POST /api/import/sql`（`src/server.cpp` 的 `register_import_routes()`）→ `ImportService::import_csv/import_sql`（`src/db/import.cpp`）；CSV 支持引号包裹/字段内逗号与换行/`""` 转义/CRLF/BOM，空字段按 `null_as_empty` 决定 NULL 或空串；列数不匹配整行跳过并计入 `skipped`（错误最多回 5 条）；INSERT 全部参数化，按 `commit_batch` 分批提交，批内失败回滚后逐条重放；SQL 按顶层分号切分（跳过字符串字面量、引号标识符与 `--` / `#` / `/* */` 注释里的分号），`stop_on_error` 默认 true。`dry_run` 只解析不写；`max_rows` 超限直接 `ok:false`（不静默截断）；单请求体超 `AppConfig::max_body` 回 `ok:false` 并提示分片（可用环境变量 `UVCAT_MAX_BODY` 调小） | `scripts/verify_import.py` 64 项（MySQL/PG 各 29 项：1000 行特殊字符逐字节核对、3 条坏行 `rows=997 skipped=3` 与行号、SQL 字面量分号不切、dry-run、max_rows、null_as_empty、`text/plain` 提交、参数校验；另有 Redis 非 SQL 后端 1 项与小 `max_body` 独立实例 5 项） |
| 「表空间 / 分区浏览」列为缺口（原「一、10」） | ✅ 已实现 | `MetadataProvider::list_tablespaces` / `list_partitions`（`include/uvcat/db/metadata.h`），能力位 `DbCapability::Tablespaces` / `Partitions`；路由 `GET /api/meta/tablespaces`、`GET /api/meta/partitions`（`src/server.cpp` 的 `register_metadata_routes()`）。MySQL 用 `INNODB_TABLESPACES`（需 PROCESS）→ `TABLESPACES_EXTENSIONS`（降级，`source:"user_view"`）→ MariaDB 的 `INNODB_SYS_TABLESPACES` / `TABLESPACES`；分区用 `information_schema.PARTITIONS`。PostgreSQL 用 `pg_tablespace` + `pg_tablespace_size`（无 CREATE 权限时大小留 0），分区 PG 12+ 用 `pg_partition_tree`、更早用 `pg_inherits` 递归。Oracle 用 `DBA_TABLESPACES` + `DBA_TABLESPACE_USAGE_METRICS` / `DBA_TAB_PARTITIONS`，普通用户降级到 `USER_TABLESPACES` / `ALL_TAB_PARTITIONS` 并标 `source:"user_view"`。SQL Server 用 `sys.filegroups` + `sys.partitions`。权限不足且无可降级视图时回 `ok:false` + `code:"failed"` 并写清需要什么权限；不支持的后端（SQLite/Redis/Mongo）回 `ok:false` + `code:"unsupported"`，不拿空数组冒充成功 | `scripts/verify_tablespaces.py` 69 项（MySQL 2 分区与 `information_schema.PARTITIONS` 对齐；PG `pg_default`/`pg_global` 大小与 2 分区；Oracle system 的 DBA 路径与普通用户的 USER_* 降级；SQL Server 文件组与分区方案；SQLite/Redis/Mongo 的 unsupported） |
| 「`/api/transfer` 一键搬库无验收」 | ✅ 已验收 | `POST /api/transfer`（`src/server.cpp`）复用 `StructSyncService` + `DataSyncService`；支持 `dry_run`（`apply` 的反向别名），可只出脚本 | `scripts/verify_admin.py`：两个 MySQL 库之间搬表，`dry_run=true` 目标表不存在，`dry_run=false` 目标行数与内容一致 |
| 「后端抽象层（多库可扩展）」 | ✅ 已就绪，9 种连接类型 | `make_session`（`mysql_backend.cpp:270`）覆盖 MySQL/MariaDB/PG/SQLite/Redis/MongoDB/SQLServer/Oracle；Snowflake 返回 nullptr | `verify_*` 各后端套件 |

---

## 三、不是缺口、但容易被误报的

| 说法 | 事实 | 判据 |
|---|---|---|
| 「`.nb3` 解析待样本/逆向中」 | ✅ 读写均已实现并验收 | `src/db/nb3.cpp`、`nb3_writer.cpp`；`verify_nb3`、`verify_nb3_multi` |
| 「出问题是因为 libuvcpp 不支持参数化」 | 事实相反：参数化是 uvcat 在 `DbSession` 上自己实现的 | `include/uvcat/db/session.h:75-78` 的纯虚 `query(sql, params)` |
| 「`verify_objects.py` 没跑 = 对象操作没实现」 | 该脚本存在且能跑，只是**没被 `run-all-tests.sh` 收录** | `grep -n verify_objects scripts/run-all-tests.sh` 无输出；`verify_mssql`/`verify_oracle` 已覆盖 rename/truncate/drop |
| 「取消查询对 Oracle/SQL Server 可用」 | ❌ 不可用：`OdbcSession` 未覆写 `server_session_id()`，`/api/cancel` 返回 `backend does not expose a session id` | `grep -n server_session_id src/db/odbc_backend.cpp` 无输出 |
