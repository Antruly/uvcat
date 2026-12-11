# 缺口清单（只列核实后确实没有的）

判据统一为「源码里没有这个路由/函数」或「路由存在但无任何调用方」。
逐条给了可直接执行的判据命令；命令在仓库根目录执行。

工作量口径：**小** = 接线/加路由，≤1 天；**中** = 需要新写服务层，1–3 天；
**大** = 需要新子系统或碰上游库，>3 天。

---

## 一、确实没有的功能

### 1. SSH 隧道

| 项 | 内容 |
|---|---|
| 影响 | 只能直连数据库端口的用户（生产库只开放堡垒机时）完全无法使用 |
| 判据 | `grep -rn 'ssh\|tunnel' src include` → 零命中；`ConnectionSpec`（`include/uvcat/types.h:62-76`）无代理/跳板字段；`/api/connect`（`src/server.cpp:339-388`）不解析任何隧道参数 |
| 需要改 | `include/uvcat/types.h`（加隧道字段）、`src/server.cpp`（`/api/connect` 解析）、新 `src/db/ssh_tunnel.cpp`（libssh2 转发）、`CMakeLists.txt` |
| 工作量 | 大 |

### 2. 连接配置保存 —— 已实现，见「二、已实现但文档曾写未实现」

`/api/connections` / `update` / `delete` / `open` 已接线，落盘到
`<data-dir>/connections.json`（0600），验收脚本 `scripts/verify_connections.py`。

### 3. 定时备份 / 任务调度 —— 已实现，见「二、已实现但文档曾写未实现」

### 4. 查询历史

| 项 | 内容 |
|---|---|
| 影响 | 关掉页面就丢 SQL；无法回看/复用上次的语句 |
| 判据 | `grep -rn 'history' src include` → 零命中；无 `/api/query/history` 路由 |
| 需要改 | `src/server.cpp`（在 `/api/query` 成功后记录）、新增 `src/query_history.cpp`、落盘位置依赖连接配置（缺口 2） |
| 工作量 | 小（记录）+ 依赖缺口 2 |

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

### 9. 连接/查询超时

| 项 | 内容 |
|---|---|
| 影响 | 一条慢 SQL（`SELECT SLEEP(600)`）会一直占着工作线程，只能靠 `/api/cancel` 手工取消 |
| 判据 | `AppConfig::query_timeout_sec`（`include/uvcat/config.h:26`）全仓库无引用；`src/config.cpp:11-21` 的命令行参数里没有超时项；`/api/query` 不读取 `timeout` 字段（`src/server.cpp:405-407`） |
| 需要改 | `src/config.cpp`、`src/server.cpp`、驱动层中断（依赖 `/api/cancel` 的后端支持） |
| 工作量 | 中 |

### 10. 对象搜索之外的表空间/分区浏览

| 项 | 内容 |
|---|---|
| 影响 | 看不了表空间占用与分区结构 |
| 判据 | 无 `/api/meta/tablespaces`、`/api/meta/partitions` 路由；`ObjectCreator::create_tablespace`（`src/db/create.cpp:192`）只负责建，不能列 |
| 需要改 | `include/uvcat/db/metadata.h`（新接口）、MySQL/PG 实现、`src/server.cpp` 路由 |
| 工作量 | 中 |

### 11. 结果分页 —— 已实现，见「二、已实现但文档曾写未实现」

`POST /api/query/page` 已接线，验收脚本 `scripts/verify_paging.py`。

### 12. 已实现但无验收用例的路由

这些**功能已实现**，但没有验收；归入缺口是因为「无用例 = 不能宣称可用」：

| 路由 | 实现 | 判据 |
|---|---|---|
| `/api/meta/users` | `list_users`（`src/db/metadata.cpp:274`、`pg_metadata.cpp:260`、`oracle_metadata.cpp:226`） | `grep -rn 'meta/users' scripts/` 无命中 |
| `/api/meta/user_details` | `ExtrasService::list_user_details`（`src/db/extras.cpp:389`） | 同上 |
| `/api/meta/server_privileges` | `list_server_privileges`（`src/db/extras.cpp:442`） | 同上 |
| `/api/user/alter` | `alter_password` / `alter_user` / `drop_user`（`src/db/extras.cpp:308/337/364`） | 同上 |
| `/api/meta/events` | `list_events`（`src/db/metadata.cpp:247`） | 同上 |
| `/api/transfer` | `server.cpp:917`（结构 + 数据一次搬完） | 同上 |
| `/api/cancel` | `server.cpp:495` | 同上 |
| `/api/health` | `server.cpp:301` | 同上 |

工作量：小（每条一个用例）。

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
| 「取消查询」列为「下一批优先级」第 3 条 | ✅ 已实现（MySQL/PG） | `POST /api/cancel`（`src/server.cpp:495`）；`server_session_id`（`mysql_backend.cpp:213`、`pg_backend.cpp:125`） | 无套件（见上一节） |
| 「结构同步」列为「下一批优先级」第 4 条 | ✅ 已实现 | `POST /api/sync/structure`（`src/server.cpp:1000`）→ `StructSyncService::diff/apply`（`src/db/sync.cpp:71/487`） | `verify_sync` S1–S8、`verify_struct_full` 21 项 |
| 「数据同步」列为「下一批优先级」第 5 条 | ✅ 已实现（含 dry-run） | `POST /api/sync/data`（`src/server.cpp:1066`）→ `DataSyncService::diff/apply`（`src/db/sync.cpp:510/691`） | `verify_sync` T1–T7、`verify_transfer_matrix` 128 项 |
| 「PostgreSQL / SQLite 后端」标 📋 | ✅ 已实现 | `src/db/pg_backend.cpp`、`pg_metadata.cpp`、`sqlite_backend.cpp`、`sqlite_metadata.cpp`；`make_session` 分支（`mysql_backend.cpp:270-288`） | `verify_pg` 23 项、`verify_sqlite` 15 项 |
| 「Redis / MongoDB 后端」标 📋 | ✅ 已实现 | `src/db/redis_backend.cpp`、`mongo_backend.cpp` | `verify_redis` 11 项、`verify_mongo` 9 项 |
| 「存储过程/函数列表」标 📋（`B10`） | ✅ 已实现 | `GET /api/meta/routines`（`src/server.cpp:1910`）→ `list_routines`（`metadata.cpp:209`、`pg_metadata.cpp:232`、`oracle_metadata.cpp:209`） | `verify_pg`、`verify_mariadb` D11 |
| 「事件调度器」标 📋（`B12`） | ✅ 已实现 | `GET /api/meta/events`（`src/server.cpp:1941`）→ `list_events`（`metadata.cpp:247`） | 无套件 |
| 「用户/权限」标 📋 | ✅ 已实现 | `GET /api/meta/users`、`/api/meta/privileges`、`/api/meta/grant`、`/api/user/alter`（`src/server.cpp:1972/625/657/750`） | `verify_extras` E4–E5、E8–E9 |
| 「单元格编辑 / 插入删除行 / 主键推断 / 无主键警告」标 📋 | ✅ 已实现 | `src/db/row_editor.cpp`；路由 `/api/edit/locator`、`update_cell`、`delete_row`、`insert_row`（`src/server.cpp` 的 `register_edit_routes()`） | `verify_edit` 22 项、`verify_pg` P18、`verify_oracle` `edit_insert*`、`verify_mariadb` D16、`verify_sqlite` S13、`verify_mssql` |
| 「参数化查询」标 ❌「明确拒绝」 | ✅ 已实现 | `/api/query` 的 `params`（`src/server.cpp:407`）；各后端 `query(sql, params)` | `verify_api` C8（含防注入断言） |
| 「执行计划 EXPLAIN」标 📋/❌ | ✅ 已实现 | `POST /api/explain`（`src/server.cpp:548`）→ `ExtrasService::explain`（`extras.cpp:14`） | `verify_extras` E1–E3、E11–E20 |
| 「SSL 连接」标 ❌/📋 | ✅ 已实现 | `ssl_mode/ssl_ca/ssl_cert/ssl_key`（`src/server.cpp:360-363`）→ DSN（`src/types.cpp:52-58`） | `verify_ssl` 9 项 |
| 「事务批量提交 5000 行」只写在 README | ✅ 已实现（同步任务内） | `DataSyncService::apply` 的 `commit_batch`（`src/db/sync.cpp:710-729`，默认 500，`src/server.cpp:928` `/api/transfer`、`1078` `/api/sync/data`） | 无专项用例，`verify_transfer_matrix` 的应用场景覆盖 |
| 「会话级事务控制 / autocommit」列为缺口（原「一、8」） | ✅ 已实现 | `DbSession` 增加 `begin/commit/rollback/set_autocommit/tx_state`（`include/uvcat/db/session.h`，状态机 `TxControl`）；MySQL / PostgreSQL / SQLite / ODBC（SQL Server、Oracle）各自实现，MySQL/PG/SQLite 用 `START TRANSACTION`/`BEGIN`/`COMMIT`/`ROLLBACK`，ODBC 走 `SQLSetConnectAttr(AUTOCOMMIT_OFF)` + `SQLEndTran`；MongoDB / Redis 返回 `unsupported`。路由 `POST /api/tx/begin`、`/api/tx/commit`、`/api/tx/rollback`、`/api/tx/autocommit`，`GET /api/tx/status`（`src/server.cpp` 的 `register_tx_routes()`）。语义：重复 `begin`、无事务 `commit/rollback` → `ok:false` + `code:"misuse"`；`autocommit=false` 时普通语句自动开事务，`commit`/`rollback` 后下一条语句重新开；`set_autocommit(true)` 提交未完成事务（同 MySQL `SET autocommit=1`）；关闭连接时未提交事务自动回滚并记日志；手写 SQL `BEGIN`/`COMMIT`/`ROLLBACK` 后同步 `status` | `scripts/verify_tx.py` 170 项（MySQL / PostgreSQL / SQLite / SQL Server / Oracle 各 32 项：rollback 后数量不变、commit 后 +2、重复 begin / 无事务 commit 的 misuse、autocommit=false 跨连接隔离、断开连接自动回滚、手写事务状态同步，SQL Server 另验 DDL 事务回滚；独立实例验证进程退出自动回滚；Mongo/Redis 的 unsupported；参数校验） |
| 「SQL Server / Oracle 走 ODBC」标「缺驱动无法实测」 | ✅ 已实测 | `src/db/odbc_backend.cpp`；`mssql_metadata.cpp`、`oracle_metadata.cpp` | `verify_mssql` 57 项、`verify_oracle` 44 项 |
| 「多语句（需上游修复）」标 🚧 | ✅ 可用，但只返回首个结果集 | `/api/query`（`src/server.cpp:401`） | `verify_mssql` `query_batch_select` |
| 「对象搜索（跨库按名）」列为缺口（原「一、5」） | ✅ 已实现 | `POST /api/search`（`src/server.cpp` 的 `register_search_routes()`）→ `MetadataProvider::search_objects`（`src/db/metadata.cpp` 默认实现 + MySQL 覆写；PG 用 `ILIKE`/`LIKE`，`src/db/pg_metadata.cpp`）。`scope`（tables/columns/both）、`pattern` LIKE 语义、`schemas` 限定、`limit` + `truncated`、`case_sensitive`，省略 `schemas` 且 schema 数 > 20 时拒绝 | `scripts/verify_search.py` 42 项（MySQL/PG/SQLite 的命中、大小写、LIKE 通配、limit 截断、schema 上限、参数校验） |
| 「连接配置保存 / 分组颜色 / 导入导出」列为缺口（原「一、2」） | ✅ 已实现（保存 + 分组 + 颜色；导入导出未做） | `ConnectionStore`（`src/db/connection_store.cpp`）→ `GET/POST /api/connections`、`/api/connections/update`、`/api/connections/delete`、`/api/connections/open`（`src/server.cpp` 的 `register_connection_routes()`）；`ConnectionSpec` 增加 `name/group/color/save_password`（`include/uvcat/types.h`）；口令仅在 `save_password=true` 时写入 `<data-dir>/connections.json`（0600，坏 JSON 备份为 `.bad-<ts>`） | `scripts/verify_connections.py` 34 项（列表无口令、文件 0600、重启持久化、同名覆盖换口令、删除断开在连会话、坏 JSON 容错） |
| 「导入 CSV / SQL」列为缺口（原「一、6」） | ✅ 已实现 | `POST /api/import/csv`、`POST /api/import/sql`（`src/server.cpp` 的 `register_import_routes()`）→ `ImportService::import_csv/import_sql`（`src/db/import.cpp`）；CSV 支持引号包裹/字段内逗号与换行/`""` 转义/CRLF/BOM，空字段按 `null_as_empty` 决定 NULL 或空串；列数不匹配整行跳过并计入 `skipped`（错误最多回 5 条）；INSERT 全部参数化，按 `commit_batch` 分批提交，批内失败回滚后逐条重放；SQL 按顶层分号切分（跳过字符串字面量、引号标识符与 `--` / `#` / `/* */` 注释里的分号），`stop_on_error` 默认 true。`dry_run` 只解析不写；`max_rows` 超限直接 `ok:false`（不静默截断）；单请求体超 `AppConfig::max_body` 回 `ok:false` 并提示分片（可用环境变量 `UVCAT_MAX_BODY` 调小） | `scripts/verify_import.py` 64 项（MySQL/PG 各 29 项：1000 行特殊字符逐字节核对、3 条坏行 `rows=997 skipped=3` 与行号、SQL 字面量分号不切、dry-run、max_rows、null_as_empty、`text/plain` 提交、参数校验；另有 Redis 非 SQL 后端 1 项与小 `max_body` 独立实例 5 项） |
| 「后端抽象层（多库可扩展）」 | ✅ 已就绪，9 种连接类型 | `make_session`（`mysql_backend.cpp:270`）覆盖 MySQL/MariaDB/PG/SQLite/Redis/MongoDB/SQLServer/Oracle；Snowflake 返回 nullptr | `verify_*` 各后端套件 |

---

## 三、不是缺口、但容易被误报的

| 说法 | 事实 | 判据 |
|---|---|---|
| 「参考实现 `.nb3` 解析待样本/逆向中」 | ✅ 读写均已实现并验收 | `src/db/nb3.cpp`、`nb3_writer.cpp`；`verify_nb3`、`verify_nb3_multi` |
| 「出问题是因为 libuvcpp 不支持参数化」 | 事实相反：参数化是 uvcat 在 `DbSession` 上自己实现的 | `include/uvcat/db/session.h:75-78` 的纯虚 `query(sql, params)` |
| 「`verify_objects.py` 没跑 = 对象操作没实现」 | 该脚本存在且能跑，只是**没被 `run-all-tests.sh` 收录** | `grep -n verify_objects scripts/run-all-tests.sh` 无输出；`verify_mssql`/`verify_oracle` 已覆盖 rename/truncate/drop |
| 「取消查询对 Oracle/SQL Server 可用」 | ❌ 不可用：`OdbcSession` 未覆写 `server_session_id()`，`/api/cancel` 返回 `backend does not expose a session id` | `grep -n server_session_id src/db/odbc_backend.cpp` 无输出 |
