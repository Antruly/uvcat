# API 功能对齐清单（参考实现 ↔ uvcat）

验收方式：每个 API 用真实数据库执行；状态列只写**能在源码里指到的路由/函数**，
并用「验证」列给出对应的验收脚本项（`—` 表示没有用例）。没有实现的一律 ❌。

测试环境：

- 服务：`build/uvcat`，监听 `127.0.0.1:8730`
- MySQL 8.4.13（容器 `devdb-mysql`，`127.0.0.1:3306`），库 `uvcat_test`，用户 `dev` / `devpass`
- 表 `users`（主键/唯一键/普通键/联合索引/BLOB/TEXT/DECIMAL/ENUM/时间戳）、`orders`（外键级联），视图 `v_active_users`
- MariaDB 11（`3307`）、PostgreSQL 17（`5432`）、SQLite（文件）、Redis 7、MongoDB 7
- SQL Server 2022（`1433`，FreeTDS）、Oracle 19c（`1521`，`OracleODBC23`），两者共用 `OdbcSession`

图例：✅ 已实现且有用例通过 · 🚧 已实现但缺路由/缺用例/仅部分后端 · ❌ 无实现

---

## A. 连接与会话

| # | 功能 | 参考实现行为 | uvcat | 验证 |
|---|---|---|---|---|
| A1 | 建立连接 | 主机/端口/用户/密码/库/字符集 | ✅ `POST /api/connect`（`server.cpp:339`）→ `SessionRegistry::create` → `make_session`（`mysql_backend.cpp:270`） | verify_api A1；verify_mssql/verify_oracle `connect` |
| A2 | 连接保活 ping | 定时 `mysql_ping` | 🚧 `DbSession::ping`（`session.h:70`）各后端均有实现，但**无 `/api/ping` 路由** | verify_mssql 的 `ping` 项实际发 `SELECT 1`（`verify_mssql.py:109`），不覆盖 `ping()` |
| A3 | 断线重连 | 可选自动重连 | 🚧 仅 MySQL 在 `drain_pending()` 里 `client_.reconnect()`（`mysql_backend.cpp:233-238`） | — |
| A4 | 断开连接 | 关闭并释放 | ✅ `POST /api/disconnect`（`server.cpp:390`）→ `SessionRegistry::drop` | verify_mssql / verify_oracle `disconnect` |
| A5 | 连接参数：字符集 | `SET NAMES utf8mb4` | 🚧 固定 `utf8mb4`：`ConnectionSpec::charset`（`types.h:69`）写进 DSN（`types.cpp:51`）；`/api/connect` 不读取 `charset` 字段（`server.cpp:343-363`） | — |
| A6 | 连接参数：autocommit | 默认开启，可关 | ✅ `POST /api/tx/autocommit`（`server.cpp` 的 `register_tx_routes()`）→ `DbSession::set_autocommit`；`GET /api/tx/status` 回 `in_transaction` / `autocommit` / `since_ms`。MySQL/PG/SQLite/ODBC 可用，Mongo/Redis 返回 `unsupported` | verify_tx（MySQL/PG/SQLite 隔离性用例） |
| A7 | 连接参数：超时 | 连接/读/写超时 | ❌ `AppConfig::query_timeout_sec`（`config.h:26`）无引用，`--timeout` 参数不存在 | — |
| A8 | SSL 连接 | 支持 | ✅ `ssl_mode/ssl_ca/ssl_cert/ssl_key`（`server.cpp:360-363`）→ DSN（`types.cpp:52-58`） | verify_ssl S1–S9（`TLS_AES_256_GCM_SHA384`） |
| A9 | SSH 隧道 | 支持 | ❌ `grep -rn 'ssh\|tunnel' src include` 零命中 | — |
| A10 | 多连接并行 | 多标签 | ✅ `SessionRegistry`（`server.cpp:104-155`） | verify_sync `S0 建立两个连接`；verify_transfer_matrix |

协议版本、`SELECT 1` 连通、库列表等由各后端套件覆盖，不在本表重复。

---

## B. 元数据浏览（对象树）

所有项都经 `GET /api/meta/<what>` 路由 → `make_metadata_provider(kind, sess)` → 对应后端的 `MetadataProvider`。

| # | 功能 | 参考实现的查询 | uvcat 路由 → 实现 | 状态 / 验证 |
|---|---|---|---|---|
| B1 | 数据库列表 | `information_schema.SCHEMATA` | `GET /api/meta/schemas`（`server.cpp:1658`）→ `list_schemas`（`metadata.cpp:64`） | ✅ verify_metadata B1 |
| B2 | 库的字符集/排序规则 | `SCHEMATA.DEFAULT_CHARACTER_SET_NAME` | 同上 | ✅ verify_metadata B2 |
| B3 | 表列表 | `information_schema.TABLES` | `GET /api/meta/tables`（`server.cpp:1690`）→ `list_tables`（`metadata.cpp:77`） | ✅ verify_metadata B3 |
| B4 | 表类型/引擎/行数/注释 | `TABLES.TABLE_TYPE/ENGINE/TABLE_ROWS/TABLE_COMMENT` | 同上 | ✅ verify_metadata B4 |
| B5 | 列信息 | `information_schema.COLUMNS` | `GET /api/meta/columns`（`server.cpp:1728`）→ `list_columns` | ✅ verify_metadata B5 |
| B6 | 索引 | `SHOW INDEX` / `STATISTICS` | `GET /api/meta/indexes`（`server.cpp:1768`）→ `list_indexes` | ✅ verify_metadata B6 |
| B7 | 外键 | `KEY_COLUMN_USAGE` + `REFERENTIAL_CONSTRAINTS` | `GET /api/meta/foreign_keys`（`server.cpp:1804`）→ `list_foreign_keys` | ✅ verify_metadata B7 |
| B8 | 触发器 | `information_schema.TRIGGERS` | `GET /api/meta/triggers`（`server.cpp:1842`）→ `list_triggers` | ✅ verify_metadata B8 |
| B9 | 视图 | `information_schema.VIEWS` | `GET /api/meta/views`（`server.cpp:1877`）→ `list_views` | ✅ verify_metadata B9 |
| B10 | 存储过程/函数 | `ROUTINES` + `PARAMETERS` | `GET /api/meta/routines`（`server.cpp:1910`）→ `list_routines`（`metadata.cpp:209`、`pg_metadata.cpp:232`、`oracle_metadata.cpp:209`） | ✅ verify_pg P*；verify_mariadb D11 |
| B11 | 建表语句 | `SHOW CREATE TABLE` | `GET /api/meta/ddl`（`server.cpp:2003`）→ `show_create_table` | ✅ verify_metadata B11 |
| B12 | 事件调度 | `information_schema.EVENTS` | `GET /api/meta/events` → `list_events`（`src/db/metadata.cpp`，仅 MySQL） | ✅ verify_admin（建 → 见 → 删 → 消失） |
| B13 | 用户/角色 | `mysql.user` / `pg_roles` / `all_users` | `GET /api/meta/users` → `list_users` | ✅ verify_admin（项含 `user`/`host`，无口令字段） |
| B14 | 用户详情 | 用户属性/创建时间 | `GET /api/meta/user_details` → `ExtrasService::list_user_details`（`src/db/extras.cpp`） | ✅ verify_admin（字段齐全） |
| B15 | 服务器级权限 | `USER_PRIVILEGES` | `GET /api/meta/server_privileges` → `list_server_privileges`（`src/db/extras.cpp`） | ✅ verify_admin（数组类型 + 字段） |
| B16 | 字符集列表 | `SHOW CHARACTER SET` | `GET /api/meta/charsets`（`server.cpp:831`）→ `list_charsets`（`extras.cpp:264`） | ✅ verify_extras E6–E7 |
| B17 | 序列 | `information_schema.sequences` / `all_sequences` | `GET /api/meta/sequences`（`server.cpp:592`）→ `list_sequences`（`extras.cpp:64`） | ✅ verify_extras E10/E13–E14 |
| B18 | 表空间/分区 | MySQL `INNODB_TABLESPACES` / `information_schema.PARTITIONS`；PG `pg_tablespace` / `pg_partition_tree`；Oracle `DBA_TABLESPACES` / `DBA_TAB_PARTITIONS`（降级 `USER_*`）；SQL Server `sys.filegroups` / `sys.partitions` | `GET /api/meta/tablespaces`、`GET /api/meta/partitions` → `MetadataProvider::list_tablespaces` / `list_partitions`（`src/db/*_metadata.cpp`） | ✅ verify_tablespaces 69 项 |
| B19 | 对象搜索（跨库按名） | 全局搜索 | ✅ `POST /api/search`（`server.cpp` 的 `register_search_routes()`）→ `MetadataProvider::search_objects`；MySQL / PG 覆写，其余后端默认实现 | ✅ verify_search |

---

## C. 查询执行

| # | 功能 | 参考实现行为 | uvcat | 验证 |
|---|---|---|---|---|
| C1 | 执行 SELECT | 返回结果集 | ✅ `POST /api/query`（`server.cpp:401`） | verify_api C1 |
| C2 | 执行 DML | 返回影响行数 | ✅ 同上，`affected_rows`（`server.cpp:79`） | verify_api C2 |
| C3 | 执行 DDL | 成功/失败提示 | ✅ 同上 | verify_api C3 |
| C4 | 多语句 | 选中语句单独执行 | 🚧 只返回首个结果集，见 `verify_mssql.py:145` 的断言 `rows == [["1"]]` | verify_mssql `query_batch_select` |
| C5 | 结果上限 | 可配置 | 🚧 `--max-rows`（`config.h:22`），`server.cpp:426` 截断；无截断用例 | verify_api C5 只查计数 |
| C6 | 执行耗时 | 显示 | ✅ `elapsed_ms`（`server.cpp:78`） | verify_api C6 |
| C7 | 取消查询 | `KILL QUERY <id>` | ✅ `/api/cancel`；`server_session_id()` 只有 MySQL/PG 覆写（`mysql_backend.cpp`、`pg_backend.cpp`），其余后端返回 0 | ✅ verify_admin（MySQL / PG：原请求返回被取消错误、连接仍可用；其余后端按能力位 SKIP） |
| C8 | 参数化查询 | 内部使用 | ✅ `params`（`server.cpp:407`）→ `query(sql, params)` | verify_api C8；verify_oracle `query_params_*` |
| C9 | 结果 NULL 区分 | 显示为 NULL | ✅ 序列化为 `\N`（`mysql_backend.cpp:73`） | verify_api C9 |
| C10 | 结果二进制 | BLOB 显示/下载 | 🚧 BLOB 按文本返回，无下载路由 | verify_api C10（仅函数结果） |
| C11 | 执行计划 | `EXPLAIN` 可视化 | ✅ `POST /api/explain`（`server.cpp:548`）→ `ExtrasService::explain`（`extras.cpp:14`）；SQL Server 明确不支持（`extras.cpp:32-37`） | verify_extras E1–E3/E11–E20 |
| C12 | 查询历史 | 本地保存 | ✅ `GET /api/history`、`POST /api/history/clear`、`POST /api/history/replay`（`server.cpp` 的 `register_history_routes()`）；内存 200 条（`--history-size`），落盘 `<data-dir>/history.jsonl`（0600，追加写） | verify_history（111 项，含重启恢复与 SQL 截断） |
| C13 | 结果分页 | 分页浏览 | ✅ `POST /api/query/page`（`server.cpp:625`）→ `build_page_sql` / `build_count_sql`（`paging.cpp:122/180`）；`limit` / `offset` / `count`，SQL Server 无 `ORDER BY` 时拒绝 | verify_paging（MySQL / PG / Oracle / SQL Server / SQLite） |
| C14 | 结果导出 | CSV / JSON / SQL | 🚧 `POST /api/export`（`server.cpp:437`）→ `ResultExporter`（`export.cpp:68/86/105`）；CSV/JSON 有断言，SQL 分支无 | verify_mssql `export_csv/export_json`；verify_oracle 同名 |
| C15 | 结果列类型 | 类型着色 | 🚧 `ColumnMeta::type` 恒为空串（`mysql_backend.cpp:67` 注释「libuvcpp 未暴露列类型」） | — |

---

## D. 数据编辑

| # | 功能 | 参考实现行为 | uvcat | 验证 |
|---|---|---|---|---|
| D1 | 单元格编辑 | 双击改，失焦提交 | ✅ `POST /api/edit/update_cell`（`server.cpp:1587`）→ `RowEditor::update_cell`（`row_editor.cpp:54`），参数化 | verify_edit D1；verify_pg P17 |
| D2 | 插入行 | 表格底部加行 | ✅ `POST /api/edit/insert_row`（`src/server.cpp` 的 `register_edit_routes()`）→ `RowEditor::insert_row`（`row_editor.cpp:150`），参数化；`values` 为列名→值对象，支持 `preview`、`insert_id` | verify_edit D2；verify_pg P18；verify_oracle `edit_insert*` |
| D3 | 删除行 | 选中删除 | ✅ `POST /api/edit/delete_row`（`server.cpp:1625`）→ `delete_row`（`row_editor.cpp:112`） | verify_edit D3 |
| D4 | 批量提交（事务） | 事务包裹 | ✅ `POST /api/tx/begin` / `/api/tx/commit` / `/api/tx/rollback`（`server.cpp` 的 `register_tx_routes()`）→ `DbSession::begin/commit/rollback`；`DataSyncService::apply` 仍内部分批（`sync.cpp:710-729`） | verify_tx |
| D5 | 主键推断 | 用于定位行 | ✅ `GET /api/edit/locator`（`server.cpp:1555`）→ `resolve_locator`（`row_editor.cpp:7`） | verify_edit D5 |
| D6 | 无主键警告 | 提示可能多行 | ✅ 无键时拒绝，`force:true` 放行（`row_editor.cpp:37-54`） | verify_edit D6；verify_mssql `edit_nokey_refuse` |

---

## E. 表结构操作

| # | 功能 | uvcat | 状态 / 验证 |
|---|---|---|---|
| E1 | 创建表/视图/库/过程/函数/用户/事件/表空间 | `POST /api/create/:kind` → `ObjectCreator`（`src/db/create.cpp`） | 🚧 表/视图有断言（verify_mssql `create_table/create_view`、verify_oracle 同名）；`user` / `event` 由 verify_admin 覆盖，`database` / `routine` / `tablespace` 仍无用例 |
| E2 | 删除表/视图 | `POST /api/object/op` op=drop（`server.cpp:789`）→ `ObjectService::drop`（`objects.cpp:83`） | ✅ verify_mssql `object_drop_*`；verify_oracle `object_drop_*` |
| E3 | 清空表（TRUNCATE） | 同一路由 op=truncate → `truncate`（`objects.cpp:62`）；SQLite/SQL Server 降级为 `DELETE` | ✅ verify_mssql `object_truncate`；verify_oracle 同名 |
| E4 | 重命名 | 同一路由 op=rename → `rename`（`objects.cpp:14`） | ✅ verify_mssql `object_rename`（`verify_objects.py` 有多后端用例但未纳入 run-all-tests.sh） |
| E5 | 改表 ALTER（设计器） | ❌ `ObjectCreator` 无 alter 生成器 | — |
| E6 | 字段/索引/外键设计器 | ❌ 无对应路由 | — |
| E7 | 导入 CSV / SQL | ❌ 无 `/api/import*` | — |

---

## F. 备份与同步

| # | 功能 | uvcat | 状态 / 验证 |
|---|---|---|---|
| F1 | 自有格式备份 | `POST /api/backup/schema`（`server.cpp:1345`）→ `BackupService::backup_schema`（`backup.cpp:81`） | ✅ verify_backup F1–F2 |
| F2 | SQL 文本导出 | `POST /api/backup/dump_sql`（`server.cpp:1383`）→ `dump_sql`（`backup.cpp:345`） | ✅ verify_backup F3 |
| F3 | 自有格式还原 | ❌ `BackupService::restore`（`backup.cpp:246`）已实现但**无路由** | — |
| F4 | `.uvb` 读取（兼容 `.nb3`） | `POST /api/backup/uvb/read`、`/data`（旧 `/nb3/*` 为别名）→ `Nb3Reader`（`nb3.cpp:232/328`） | ✅ verify_uvb U8–U9 |
| F5 | `.uvb` 生成（与 `.nb3` 同构） | `POST /api/backup/uvb/write`（旧 `/nb3/write` 为别名）→ `Nb3Writer::write_schema`（`nb3_writer.cpp:180`） | ✅ verify_uvb U1–U6；verify_uvb_multi（MySQL/MariaDB/PG/SQLite） |
| F6 | `.uvb` SHA1 校验 | `POST /api/backup/uvb/verify`（旧 `/nb3/verify` 为别名）→ `verify_checksums`（`nb3.cpp:365`） | ✅ verify_uvb U7 |
| F7 | 官方格式备份 | `POST /api/backup/native`（`server.cpp:862`）→ `NativeBackupService::backup`（`native_backup.cpp:317`） | ✅ verify_native_backup M1–M5/P1–P6/G1–G2；verify_mssql `bak_backup` |
| F8 | 官方格式还原 | 同一路由 `restore_from` 分支（`server.cpp:891`）→ `NativeBackupService::restore`（`native_backup.cpp:467`） | ✅ verify_native_backup M6/P7–P8；verify_mssql `bak_restore*` |
| F9 | 结构同步 | `POST /api/sync/structure`（`server.cpp:1000`）→ `StructSyncService::diff/apply`（`sync.cpp:71/487`） | ✅ verify_sync S1–S8；verify_struct_full |
| F10 | 数据同步 | `POST /api/sync/data`（`server.cpp:1066`）→ `DataSyncService::diff/apply`（`sync.cpp:510/691`），dry-run 默认 | ✅ verify_sync T1–T7 |
| F11 | 跨后端同步矩阵 | 同上，16 种后端组合 | ✅ verify_transfer_matrix（128 项）；verify_sync_cross |
| F12 | 一键搬库 `/api/transfer` | 同时跑结构 + 数据同步，支持 `dry_run` | ✅ verify_admin（dry_run 不落库 / apply 行数一致） |
| F13 | 定时备份 | ❌ 无调度器 | — |

---

## 用户与权限

| # | 功能 | uvcat | 状态 / 验证 |
|---|---|---|---|
| U1 | 授权 / 回收（GRANT/REVOKE） | `POST /api/meta/grant`（`server.cpp:657`）→ `ExtrasService::grant/revoke`（`extras.cpp:184/235`）；支持 MySQL/MariaDB、PostgreSQL、SQL Server | ✅ verify_extras E8–E9 |
| U2 | 权限查看 | `GET /api/meta/privileges`（`server.cpp:625`）→ `list_privileges`（`extras.cpp:105`） | ✅ verify_extras E4–E5/E15/E20 |
| U3 | 改密码 / 改属性 / 删用户 | `POST /api/user/alter` → `alter_password/alter_user/drop_user`（`src/db/extras.cpp`） | ✅ verify_admin（建用户 → 改密 → 新口令真能连 → 删 → 再连失败；另验 attributes） |

---

## 本轮验证范围

主链路（连接 → 执行 → 结果）由 `verify_api.py`（20 项）、各后端套件与
`verify_ssl.py`（9 项）覆盖；元数据由 `verify_metadata.py`（23 项）覆盖；
编辑由 `verify_edit.py`（12 项）覆盖。全量基线与中断说明见 `docs/COVERAGE.md`。
