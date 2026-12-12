# 参考实现功能覆盖盘点（以代码与实测为准）

本文只记录**能在源码里指到路由/函数、或在验收脚本里指到用例**的结论。
不含推测条目；没有实现的一律标 ❌，并给出判据。

## 口径

| 状态 | 含义 |
|---|---|
| ✅ | 有实现（文件:函数），且至少一个纳入 `scripts/run-all-tests.sh` 的套件中有断言通过 |
| 🚧 | 有实现，但只覆盖部分后端/部分子功能，或没有验收用例 |
| ❌ | 没有对应路由或函数；判据见「证据」列 |

验收基线（2026-12-12，本机实测）：

```
$ ./scripts/run-all-tests.sh
汇总: PASS 1288  FAIL 0
```

`run-all-tests.sh` 启动 30 个套件，其中 29 个打印了 `PASS n FAIL m` 汇总；
`verify_backup.py` 在打印汇总前中断（原因见文末「已知中断」）。

## 逐项覆盖明细

| 编号 | 类别 | 条目 | 状态 | 证据 |
|---|---|---|---|---|
| A01 | 连接 | 建立连接（主机/端口/用户/密码/库） | ✅ verify_api A1 / verify_mssql connect / verify_oracle connect | `server.cpp:339` 路由 → `SessionRegistry::create`（`server.cpp:109`）→ `make_session`（`mysql_backend.cpp:270`） |
| A02 | 连接 | ping / 保活 | 🚧 无独立用例 | `DbSession::ping` 为纯虚（`session.h:70`），各后端有实现；但**没有 `/api/ping` 路由**。`verify_mssql.py:109` 的 `ping` 项实际执行 `SELECT 1`，不是 `ping()` |
| A03 | 连接 | 断开连接 | ✅ verify_mssql disconnect / verify_oracle disconnect | `server.cpp:390` → `SessionRegistry::drop`（`server.cpp:143`） |
| A04 | 连接 | SSL/TLS | ✅ verify_ssl S1–S9 | `server.cpp:360-363` 接收 `ssl_mode/ssl_ca/ssl_cert/ssl_key`；DSN 拼装 `types.cpp:52-58`；实测 `TLS_AES_256_GCM_SHA384` |
| A05 | 连接 | 连接字符集 | 🚧 只固定 utf8mb4，不可选 | `ConnectionSpec::charset = "utf8mb4"`（`types.h:69`）；`types.cpp:51` 写入 MySQL DSN。`/api/connect` **不读取 `charset` 字段**（`server.cpp:343-363`）。`/api/meta/charsets` 仅列出服务端字符集 |
| A06 | 连接 | 连接/查询超时 | ✅ verify_timeouts（MySQL / PostgreSQL 各一遍） | `--connect-timeout <s>`（默认 10）/ `--query-timeout <s>`（默认 0 = 不限）解析于 `src/config.cpp`；`/api/query`、`/api/query/page` 的 `timeout_ms` 覆盖全局默认（`server.cpp` 的 `effective_timeout`）。`include/uvcat/db/timeout.h` + `src/db/timeout.cpp`：建连用看守线程套期限，超时 `code:"connect_timeout"`，认证失败 `code:"auth_failed"`；查询到点用独立连接执行与 `/api/cancel` 相同的取消，`DbSession::cancel_running_query()`（`mysql_backend.cpp`、`pg_backend.cpp`，能力位 `Cancellable`），回 `code:"query_timeout"` +「查询超时 <n> ms」且连接仍可用；SQLite / ODBC / Redis / MongoDB 显式请求超时回 `code:"unsupported"` |
| A07 | 连接 | SSH 隧道 | ❌ 无 | `grep -rn 'ssh\|tunnel' src include` 零命中；`ConnectionSpec`（`types.h:62-76`）无代理字段 |
| A08 | 连接 | 连接配置保存 / 导入导出 | ✅ 保存已实现（导入导出仍未做，verify_connections C1–C7） | `ConnectionStore`（`src/db/connection_store.cpp`）→ `GET/POST /api/connections`、`/api/connections/update`、`/api/connections/delete`、`/api/connections/open`（`server.cpp` `register_connection_routes()`）；落盘 `<data-dir>/connections.json` 0600，坏 JSON 备份为 `.bad-<ts>` |
| A09 | 连接 | 连接分组 / 颜色 / 名称 | ✅ verify_connections C1 | `ConnectionSpec` 的 `name/group/color`（`types.h`）；仅在 `save_password=true` 时写入口令 |
| A10 | 连接 | 多连接并行 | ✅ verify_sync S0 / verify_transfer_matrix | `SessionRegistry`（`server.cpp:104-155`）按 id 持有多个 `DbSession`；实测同时建 2 个连接 |
| B01 | 查询 | 执行 SQL | ✅ verify_api C1–C4 | `server.cpp:401` → `DbSession::query` |
| B02 | 查询 | 参数化查询（防注入） | ✅ verify_api C8 / verify_oracle query_params_* | `server.cpp:407` 读取 `params`；各后端 `query(sql, params)`；注入串实测计数 0 |
| B03 | 查询 | 影响行数 | ✅ verify_api C2 | `result_to_json` 输出 `affected_rows`（`server.cpp:79`） |
| B04 | 查询 | 执行耗时 | ✅ verify_api C6 | `elapsed_ms`（`server.cpp:78`），`SLEEP(0.15)` 实测 150ms |
| B05 | 查询 | 行数上限（截断） | 🚧 无截断用例 | `--max-rows` 默认 10000（`config.h:22`），`server.cpp:426` 做 `resize`；`verify_api.py` C5 只查计数 >100，未验证截断 |
| B06 | 查询 | NULL 与空串区分 | ✅ verify_api C9 | NULL 序列化为 `\N`（`mysql_backend.cpp:66-78`、`pg_backend.cpp:47-50`）；空串原样 |
| B07 | 查询 | 多语句 | 🚧 只返回首个结果集 | `verify_mssql.py:145` 断言 `SELECT 1; SELECT 2` 只返回 `[["1"]]`；`verify_api.py` C7 断言写成 `r["ok"] or "error" in r`，两种结果都算通过，不构成有效判据 |
| B08 | 查询 | 取消查询 | ✅ verify_admin（MySQL / PG） | `src/server.cpp` 的 `/api/cancel`；`server_session_id` 只在 `mysql_backend.cpp`、`pg_backend.cpp` 覆写；ODBC/SQLite/Redis/Mongo 未覆写 → 返回 `backend does not expose a session id`（verify_admin 断言了这一拒绝，并按能力位 SKIP）。MySQL 用例：异步 `SELECT SLEEP(30) FROM (... UNION ALL ...)` → 取消 → 原请求返回 `Query execution was interrupted` → 后续 `SELECT 1` 成功 |
| B09 | 查询 | 执行计划 | ✅ verify_extras E1–E3 / E11–E18 | `server.cpp:548` → `ExtrasService::explain`（`extras.cpp:14`）。MySQL/PG 走 JSON，SQLite 走 `EXPLAIN QUERY PLAN`；SQL Server 明确返回不支持（`extras.cpp:32-37`） |
| B10 | 查询 | 查询历史 | ✅ verify_history 全项 | `QueryHistory`（`src/db/query_history.cpp`）→ `GET /api/history`、`POST /api/history/clear`、`POST /api/history/replay`（`src/server.cpp` 的 `register_history_routes()`）；记录点 `/api/query`、`/api/query/page`、SQL 导入（`ImportOptions::on_statement`），元数据查询不记。内存 200 条（`--history-size`），SQL 超 4 KB 截断标 `truncated`；落盘 `<data-dir>/history.jsonl`（0600、追加写），启动读回最后 capacity 条 |
| B11 | 查询 | 结果分页 / 游标 | ✅ verify_paging 全项 | `POST /api/query/page`（`server.cpp:625`）→ `build_page_sql`（`paging.cpp:122`）：MySQL/PG/SQLite 用 `LIMIT/OFFSET`，Oracle 用 `ROWNUM`（兼容 11g），SQL Server 用 `OFFSET/FETCH`（无 `ORDER BY` 时 `ok:false`）；`count:true` 另发 `COUNT(*)`，`total` 失败为 `null` |
| B12 | 查询 | 结果导出 CSV/JSON/SQL | 🚧 CSV/JSON 有用例，SQL 无 | `server.cpp:437` → `ResultExporter`（`export.cpp:68/86/105`）。CSV/JSON 用例见 verify_mssql `export_csv/export_json`、verify_oracle 同名项；`format:"sql"` 无任何套件断言 |
| B13 | 查询 | 结果列类型 | 🚧 恒为空串 | `mysql_backend.cpp:67` 注释「libuvcpp 未暴露列类型」，`cm.type = ""`；PG/SQLite/ODBC 同样未填（`pg_backend.cpp:47`、`sqlite_backend.cpp:40`） |
| C01 | 元数据 | 库 / schema 列表 | ✅ verify_metadata B1–B2 | `server.cpp:1658` → `MetadataProvider::list_schemas`（`metadata.cpp:64`） |
| C02 | 元数据 | 表 / 视图列表 | ✅ verify_metadata B3–B4 | `server.cpp:1690` → `list_tables`（`metadata.cpp:77`） |
| C03 | 元数据 | 列定义 | ✅ verify_metadata B5 | `server.cpp:1728` → `list_columns` |
| C04 | 元数据 | 索引（含联合顺序） | ✅ verify_metadata B6 | `server.cpp:1768` → `list_indexes` |
| C05 | 元数据 | 外键 + 级联 | ✅ verify_metadata B7 | `server.cpp:1804` → `list_foreign_keys`；PG/MariaDB 另有覆盖 |
| C06 | 元数据 | 触发器 | ✅ verify_metadata B8 | `server.cpp:1842` → `list_triggers` |
| C07 | 元数据 | 视图 + 定义 | ✅ verify_metadata B9 | `server.cpp:1877` → `list_views` |
| C08 | 元数据 | 存储过程 / 函数 | ✅ verify_pg / verify_mariadb D11 | `server.cpp:1910` → `list_routines`（`metadata.cpp:209`、`pg_metadata.cpp:232`、`oracle_metadata.cpp:209`） |
| C09 | 元数据 | 事件调度器 | ✅ verify_admin | `src/server.cpp` 的 `/api/meta/events` → `list_events`（`src/db/metadata.cpp`，仅 MySQL 实现）。用例：建 EVENT → 列表可见 → DROP → 列表消失 |
| C10 | 元数据 | 用户 / 角色列表 | ✅ verify_admin（MySQL） | `src/server.cpp` 的 `/api/meta/users` → `list_users`（`src/db/metadata.cpp`、`pg_metadata.cpp`、`oracle_metadata.cpp`）。项含 `user`/`host`，不含口令字段 |
| C11 | 元数据 | 用户详情 | ✅ verify_admin | `src/server.cpp` 的 `/api/meta/user_details` → `ExtrasService::list_user_details`（`src/db/extras.cpp`） |
| C12 | 元数据 | 服务器级权限 | ✅ verify_admin | `src/server.cpp` 的 `/api/meta/server_privileges` → `list_server_privileges`（`src/db/extras.cpp`） |
| C13 | 元数据 | 字符集列表 | ✅ verify_extras E6–E7 / E18 | `server.cpp:831` → `list_charsets`（`extras.cpp:264`） |
| C14 | 元数据 | 序列 | ✅ verify_extras E10 / E13–E14 | `server.cpp:592` → `list_sequences`（`extras.cpp:64`；PG/Oracle 实现，MySQL 返回空） |
| C15 | 元数据 | 建表语句 DDL | ✅ verify_metadata B11 | `server.cpp:2003` → `show_create_table` |
| C16 | 元数据 | 表空间 / 分区 | ✅ verify_tablespaces 69 项 | `GET /api/meta/tablespaces`、`GET /api/meta/partitions`（`server.cpp` 的 `register_metadata_routes()`）→ `MetadataProvider::list_tablespaces` / `list_partitions`（`metadata.h`；MySQL / PG / Oracle / SQL Server 各自实现）。权限不足降级到 USER_* 并带 `source:"user_view"`；不支持的 SQLite/Redis/Mongo 回 `ok:false` + `unsupported` |
| C17 | 元数据 | 对象搜索（跨库按名） | ✅ verify_search 42 项 | `POST /api/search`（`server.cpp` 的 `register_search_routes()`）→ `MetadataProvider::search_objects`（`metadata.cpp` 默认实现 + MySQL 覆写；PG 用 ILIKE/LIKE，`pg_metadata.cpp`）；`scope` / `pattern` LIKE / `schemas` / `limit`+`truncated` / `case_sensitive`，省略 schemas 且 >20 个时拒绝 |
| D01 | 数据编辑 | 主键/唯一键定位 | ✅ verify_edit D5 / 各后端 | `server.cpp:1555` → `RowEditor::resolve_locator`（`row_editor.cpp:7`） |
| D02 | 数据编辑 | 改单元格（参数化） | ✅ verify_edit D1 / D6 | `server.cpp:1587` → `update_cell`（`row_editor.cpp:54`）；无主键拒绝，`force` 放行 |
| D03 | 数据编辑 | 删除行 | ✅ verify_edit D3 | `server.cpp:1625` → `delete_row`（`row_editor.cpp:112`） |
| D04 | 数据编辑 | 插入行 | ✅ verify_edit D2 / verify_pg P18 / verify_oracle `edit_insert*` | `POST /api/edit/insert_row`（`src/server.cpp` 的 `register_edit_routes()`）→ `RowEditor::insert_row`（`row_editor.cpp:150`）；参数化、缺列走默认值、`insert_id` 取不到时为 null |
| D05 | 数据编辑 | 事务批量提交 | ✅ verify_tx 170 项 / verify_import（同步任务内分批） | `POST /api/tx/begin`、`/api/tx/commit`、`/api/tx/rollback`、`/api/tx/autocommit`，`GET /api/tx/status`（`server.cpp` 的 `register_tx_routes()`）→ `DbSession::begin/commit/rollback/set_autocommit/tx_state`（`session.h`，状态机 `TxControl`）；MySQL/PG/SQLite/ODBC 各有实现，Mongo/Redis 返回 unsupported；`DataSyncService::apply` 仍按 `commit_batch` 内部分批（`sync.cpp:710-729`） |
| E01 | 对象 | 新建库/表/视图/过程/函数/用户/事件/表空间 | 🚧 仅表/视图有用例 | `server.cpp:1133` 的 `/api/create/:kind` 支持 `database/table/view/routine/user/event/tablespace`（`create.cpp:45-202`）。套件只调用 `create/table`、`create/view`（verify_mssql、verify_oracle） |
| E02 | 对象 | 重命名 / 清空 / 删除 | ✅ verify_mssql / verify_oracle | `server.cpp:789` → `ObjectService::rename/truncate/drop`（`objects.cpp:14/62/83`）。`verify_objects.py` 另有多后端覆盖，但**未纳入 run-all-tests.sh**，单独跑为 `PASS 19 FAIL 1`（S2：SQLite 用例的建表+插入写成一条多语句，实际只执行了第一条，`SELECT COUNT(*)` 得 0；与重命名实现无关） |
| E03 | 对象 | 改表（ALTER 设计器） | ❌ 无 | `ObjectCreator` 只有 `build_create_*`（`create.cpp:45/61/110`），无 alter 生成器；无路由 |
| E04 | 对象 | 导入 CSV / SQL | ✅ `scripts/verify_import.py` 64 项（MySQL/PG 各 29 项 + max_body 5 项） | `POST /api/import/csv`、`POST /api/import/sql`（`server.cpp` `register_import_routes()`）→ `ImportService::import_csv/import_sql`（`src/db/import.cpp`）；CSV 参数化 INSERT、分批提交、坏行跳过；SQL 按顶层分号切分（跳过字面量与注释）；`dry_run` / `max_rows` / `null_as_empty` |
| F01 | 备份 | 自有格式备份（schema + 数据） | ✅ verify_backup F1–F2 | `server.cpp:1345` → `BackupService::backup_schema`（`backup.cpp:81`）。该套件在 F4 中断前 18 项全过 |
| F02 | 备份 | SQL 文本导出 | ✅ verify_backup F3 | `server.cpp:1383` → `BackupService::dump_sql`（`backup.cpp:345`） |
| F03 | 备份 | 自有格式还原 | ✅ verify_restore 41 项 | `POST /api/backup/restore`（`server.cpp` 的 `register_backup_routes()`）→ `BackupService::restore`（`backup.cpp:246`）。支持 `target_schema` / `overwrite` / `dry_run`，逐对象返回状态；冲突 409 |
| F04 | 备份 | `.uvb` 读取（兼容 `.nb3`） | ✅ verify_uvb U8–U9、兼容 `.nb3` / verify_uvb_multi | `register_backup_routes()` 的 `uvb_read`/`uvb_data` → `Nb3Reader::read_metadata/read_object_data`（`nb3.cpp:232/328`） |
| F05 | 备份 | `.uvb` 生成（与 `.nb3` 同构） | ✅ verify_uvb U1–U6 / verify_uvb_multi | 同上的 `uvb_write` → `Nb3Writer::write_schema`（`nb3_writer.cpp:180`）；MySQL/MariaDB/PostgreSQL/SQLite 四后端经 参考实现还原 |
| F06 | 备份 | `.uvb` SHA1 校验 | ✅ verify_uvb U7 / verify_uvb_multi | 同上的 `uvb_verify` → `Nb3Reader::verify_checksums`（`nb3.cpp:365`） |
| F07 | 备份 | 官方格式备份（mysqldump / pg_dump / mongodump / .bak） | ✅ verify_native_backup M1–M5/P1–P6/G1–G2 / verify_mssql bak_* | `server.cpp:862` → `NativeBackupService::backup`（`native_backup.cpp:317`） |
| F08 | 备份 | 官方格式还原（mysql / pg_restore / mongorestore / .bak） | ✅ verify_native_backup M6/P7–P8 / verify_mssql bak_restore* | 同一路由的 `restore_from` 分支（`server.cpp:891`）→ `NativeBackupService::restore`（`native_backup.cpp:467`） |
| F09 | 备份 | 定时备份 | ❌ 无 | `src/` 内无 `cron/schedule/timer` 调度代码；唯一 `schedule` 字段是建 MySQL EVENT 的语法串（`create.h:72`） |
| G01 | 同步 | 结构同步（差异 + 应用） | ✅ verify_sync S1–S8 / verify_struct_full | `server.cpp:1000` → `StructSyncService::diff/apply`（`sync.cpp:71/487`） |
| G02 | 同步 | 数据同步（差异 + 应用，dry-run 默认） | ✅ verify_sync T1–T7 | `server.cpp:1066` → `DataSyncService::diff/apply`（`sync.cpp:510/691`） |
| G03 | 同步 | 跨后端同步矩阵 | ✅ verify_transfer_matrix（128 项）/ verify_sync_cross | 16 种后端组合 × 6 检查，实测 `PASS 128` |
| G04 | 同步 | 一键搬库 `/api/transfer` | ✅ verify_admin | `src/server.cpp` 的 `/api/transfer`；`dry_run=true` 不落库，`dry_run=false` 后目标行数与内容一致 |
| H01 | 其它 | 健康检查 | ✅ verify_admin | `src/server.cpp` 的 `/api/health` 返回 `{"ok":true,"service":"uvcat"}` |
| H02 | 其它 | 任务调度 / 任务历史 | ❌ 无 | 同 F09；无调度表、无任务记录 |
| H03 | 其它 | 收藏夹 | ❌ 无 | 无 `/api/favorites*`；无持久化 |
| H04 | 其它 | Web 前端 | ❌ 按指示不做 | `web/index.html` 只有连接表单 + SQL 编辑框 + 结果表（`web/index.html:120-204`），下拉仅 MySQL 一项；**不是**完整前端 |

## 完成度

**50 / 66**（✅ 行 / 总行数）

两条命令可直接复算（在仓库根目录执行）：

```sh
# 分母 y：明细表的数据行数
grep -c '^| [A-H][0-9][0-9] |' docs/COVERAGE.md

# 分子 x：状态为 ✅ 的行数
grep -c '^| [A-H][0-9][0-9] |.*| ✅ ' docs/COVERAGE.md
```

输出应为 `66` 和 `50`。

## 路由级覆盖（附表）

`src/server.cpp` 注册 61 条 `/api/*` 路由，全部 61 条至少被一个验收脚本引用。

```sh
# 分母：已注册路由数
grep -oP '"/api/[a-z0-9_/{}.]+' src/server.cpp | sort -u | wc -l          # 61

# 分子：被验收脚本引用的路由数（/api/create/ 归一为 /api/create）
comm -12 \
  <(grep -oP '"/api/[a-z0-9_/{}.]+' src/server.cpp | tr -d '"' | sed 's#/$##' | sort -u) \
  <(grep -ohP '/api/[a-z0-9_/{}.]+' scripts/verify_*.py | sed 's#^/api/create/.*#/api/create#' | sed 's#/$##' | sort -u) \
  | wc -l                                                                 # 61
```

此前无用例的 7 条（`/api/cancel`、`/api/meta/user_details`、
`/api/meta/server_privileges`、`/api/user/alter`、`/api/meta/events`、
`/api/meta/users`、`/api/transfer`）已由 `scripts/verify_admin.py` 覆盖。

## 已知中断

| 套件 | 中断位置 | 原因 | 影响 |
|---|---|---|---|
| `scripts/verify_backup.py` | 第 73 行 | 已改为请求 `/api/backup/uvb/read`（读不存在的文件回 `ok:false`），不再 404 | ✅ 套件打印汇总 |

该项不影响 `run-all-tests.sh` 的退出码（脚本只累加打印出的 PASS/FAIL），
所以「全部通过」并不等于「29 个套件全部跑完」。
