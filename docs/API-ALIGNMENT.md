# API 功能对齐清单（参考实现 ↔ uvcat）

验收方式：每个 API 用真实数据库执行；状态列只写**能在源码里指到的路由/函数**，
并用「验证」列给出对应的验收脚本项（`—` 表示没有用例）。没有实现的一律 ❌。

测试环境：

- 服务：`build/uvcat`，监听 `127.0.0.1:8730`
- MySQL 8.4.13（容器 `devdb-mysql`，`127.0.0.1:3306`），库 `uvcat_test`，用户 `dev` / `<db-password>`
- 表 `users`（主键/唯一键/普通键/联合索引/BLOB/TEXT/DECIMAL/ENUM/时间戳）、`orders`（外键级联），视图 `v_active_users`
- MariaDB 11（`3307`）、PostgreSQL 17（`5432`）、SQLite（文件）、Redis 7、MongoDB 7
- SQL Server 2022（`1433`，FreeTDS）、Oracle 19c（`1521`，`OracleODBC23`），两者共用 `OdbcSession`

图例：✅ 已实现且有用例通过 · 🚧 已实现但缺路由/缺用例/仅部分后端 · ❌ 无实现

---

## A. 连接与会话

| # | 功能 | 参考实现行为 | uvcat | 验证 |
|---|---|---|---|---|
| A1 | 建立连接 | 主机/端口/用户/密码/库/字符集 | ✅ `POST /api/connect`（`server.cpp:769`）→ `SessionRegistry::create` → `make_session`（`src/db/mysql_backend.cpp:270`） | verify_api A1；verify_mssql/verify_oracle `connect` |
| A2 | 连接保活 ping | 定时 `mysql_ping` | ✅ `GET /api/ping?connection_id=`（`server.cpp:681`，工作线程跑 `DbSession::ping()`）；活 → `{ok:true,alive:true,elapsed_ms}`，已断 → `{ok:false,alive:false,code:"disconnected"}`（HTTP 200，不抛 500） | verify_ping（活着 / 容器里 KILL 后 alive:false / 未知连接 400） |
| A3 | 断线重连 | 可选自动重连 | ✅ `POST /api/reconnect`（`SessionRegistry::reconnect` 重建任意后端会话，SSH 隧道失效时重建）；`ConnectionSpec.auto_reconnect`（`/api/connect` 与 `/api/connections` 持久化）；`/api/query` 在 auto_reconnect=true 时查询前 ping 失败自动重连；MySQL 保留 `drain_pending()` 自动重连 | ✅ verify_reconnect 19 项（MySQL / PG / SQLite / Redis） |
| A4 | 断开连接 | 关闭并释放 | ✅ `POST /api/disconnect`（`server.cpp:900`）→ `SessionRegistry::drop` | verify_mssql / verify_oracle `disconnect` |
| A5 | 连接参数：字符集 | `SET NAMES utf8mb4` | ✅ `/api/connect` 读 `charset`（缺省仍 `utf8mb4`）→ `SET NAMES <charset>`（`mysql_backend.cpp`）；非法值回 400 + `code:"charset_invalid"` + `allowed`（取自服务器 `information_schema.CHARACTER_SETS`，与 `/api/meta/charsets` 同源） | verify_charset（默认 utf8mb4 / latin1 / 非法值被拒） |
| A6 | 连接参数：autocommit | 默认开启，可关 | ✅ `POST /api/tx/autocommit`（`server.cpp:3676` 的 `register_tx_routes()`）→ `DbSession::set_autocommit`；`GET /api/tx/status` 回 `in_transaction` / `autocommit` / `since_ms`。MySQL/PG/SQLite/ODBC 可用，Mongo/Redis 返回 `unsupported` | verify_tx（MySQL/PG/SQLite 隔离性用例） |
| A7 | 连接参数：超时 | 连接/读/写超时 | ✅ `--connect-timeout <s>`（默认 10，0 = 不限，`include/uvcat/config.h:34`）/ `--query-timeout <s>`（默认 0，`config.h:39`），`src/config.cpp:100-105` 解析；`/api/query`、`/api/query/page` 接受 `timeout_ms` 覆盖（`server.cpp:2434` 的 `effective_timeout`）。`include/uvcat/db/timeout.h` + `src/db/timeout.cpp`：建连看守线程，超时 `code:"connect_timeout"`、认证失败 `code:"auth_failed"`；查询到点用独立连接取消，`code:"query_timeout"`，连接仍可用。SQLite/ODBC/Redis/Mongo 显式超时回 `unsupported` | verify_timeouts 53 项（MySQL / PG 各一遍） |
| A8 | SSL 连接 | 支持 | ✅ `ssl_mode/ssl_ca/ssl_cert/ssl_key`（`server.cpp:790-793`）→ DSN（`src/types.cpp:52-58`） | verify_ssl S1–S9（`TLS_AES_256_GCM_SHA384`） |
| A9 | SSH 隧道 | 支持 | ✅ `src/db/ssh_tunnel.cpp` + `include/uvcat/db/ssh_tunnel.h`；`/api/connect` 解析 `"ssh": {...}`（`server.cpp` 的 json_get_object），`SessionRegistry::create` 建隧道后改连 `127.0.0.1:<本地端口>`；`ssh_tunnel_down` / `ping` disconnected 均有处理；参数与 `-o` 选项白名单校验 | ✅ verify_ssh 36 项（MySQL/PG 经本机 sshd，无 sshd 时 SKIP） |
| A10 | HTTP / SOCKS5 代理隧道 | `/api/connect` 的 `proxy` 对象（http/socks5 + host/port/user/password）→ `ProxyTunnel`（`include/uvcat/db/proxy_tunnel.h` + `src/db/proxy_tunnel.cpp`）：本地随机端口监听、预握手校验代理/认证、HTTP CONNECT（Basic 认证）与 SOCKS5（无认证/用户名口令）、双向转发；`/api/connect` 回 `proxy.local_port`；失败 `proxy_failed` / `proxy_invalid`；disconnect 关闭监听 | ✅ verify_proxy 18 项（MySQL/PG 经 HTTP/SOCKS5 真代理） |
| A10 | 多连接并行 | 多标签 | ✅ `SessionRegistry`（`server.cpp:180-374`） | verify_sync `S0 建立两个连接`；verify_transfer_matrix |
| A11 | 连接配置保存 / 导入导出 | 保存连接、分组、颜色；可导出给别人 | ✅ `GET/POST /api/connections`、`/update`、`/delete`、`/open`；`GET/POST /api/connections/export`（默认**不含口令**，`include_passwords=true` 才带，写盘 0600）、`POST /api/connections/import`（`mode=merge\|skip\|replace`，`data` 对象/字符串或 `path`，整批原子） | verify_connections 39 项；verify_connections_io 55 项 |

协议版本、`SELECT 1` 连通、库列表等由各后端套件覆盖，不在本表重复。

---

## B. 元数据浏览（对象树）

所有项都经 `GET /api/meta/<what>` 路由 → `make_metadata_provider(kind, sess)` → 对应后端的 `MetadataProvider`。

| # | 功能 | 参考实现的查询 | uvcat 路由 → 实现 | 状态 / 验证 |
|---|---|---|---|---|
| B1 | 数据库列表 | `information_schema.SCHEMATA` | `GET /api/meta/schemas`（`server.cpp:4297`）→ `list_schemas`（`metadata.cpp:185`） | ✅ verify_metadata B1 |
| B2 | 库的字符集/排序规则 | `SCHEMATA.DEFAULT_CHARACTER_SET_NAME` | 同上 | ✅ verify_metadata B2 |
| B3 | 表列表 | `information_schema.TABLES` | `GET /api/meta/tables`（`server.cpp:4329`）→ `list_tables`（`metadata.cpp:198`） | ✅ verify_metadata B3 |
| B4 | 表类型/引擎/行数/注释 | `TABLES.TABLE_TYPE/ENGINE/TABLE_ROWS/TABLE_COMMENT` | 同上 | ✅ verify_metadata B4 |
| B5 | 列信息 | `information_schema.COLUMNS` | `GET /api/meta/columns`（`server.cpp:4367`）→ `list_columns` | ✅ verify_metadata B5 |
| B6 | 索引 | `SHOW INDEX` / `STATISTICS` | `GET /api/meta/indexes`（`server.cpp:4407`）→ `list_indexes` | ✅ verify_metadata B6 |
| B7 | 外键 | `KEY_COLUMN_USAGE` + `REFERENTIAL_CONSTRAINTS` | `GET /api/meta/foreign_keys`（`server.cpp:4443`）→ `list_foreign_keys` | ✅ verify_metadata B7 |
| B8 | 触发器 | `information_schema.TRIGGERS` | `GET /api/meta/triggers`（`server.cpp:4560`）→ `list_triggers` | ✅ verify_metadata B8 |
| B9 | 视图 | `information_schema.VIEWS` | `GET /api/meta/views`（`server.cpp:4595`）→ `list_views` | ✅ verify_metadata B9 |
| B10 | 存储过程/函数 | `ROUTINES` + `PARAMETERS` | `GET /api/meta/routines`（`server.cpp:4628`）→ `list_routines`（`metadata.cpp:399`、`pg_metadata.cpp:315`、`oracle_metadata.cpp:280`） | ✅ verify_pg P*；verify_mariadb D11 |
| B11 | 建表语句 | `SHOW CREATE TABLE` | `GET /api/meta/ddl`（`server.cpp:4837`）→ `show_create_table` | ✅ verify_metadata B11 |
| B12 | 事件调度 | `information_schema.EVENTS` | `GET /api/meta/events` → `list_events`（`src/db/metadata.cpp`，仅 MySQL） | ✅ verify_admin（建 → 见 → 删 → 消失） |
| B13 | 用户/角色 | `mysql.user` / `pg_roles` / `all_users` | `GET /api/meta/users` → `list_users` | ✅ verify_admin（项含 `user`/`host`，无口令字段） |
| B14 | 用户详情 | 用户属性/创建时间 | `GET /api/meta/user_details` → `ExtrasService::list_user_details`（`src/db/extras.cpp`） | ✅ verify_admin（字段齐全） |
| B15 | 服务器级权限 | `USER_PRIVILEGES` | `GET /api/meta/server_privileges` → `list_server_privileges`（`src/db/extras.cpp`） | ✅ verify_admin（数组类型 + 字段） |
| B16 | 字符集列表 | `SHOW CHARACTER SET` | `GET /api/meta/charsets`（`server.cpp:1750`）→ `list_charsets`（`extras.cpp:264`） | ✅ verify_extras E6–E7 |
| B17 | 序列 | `information_schema.sequences` / `all_sequences` | `GET /api/meta/sequences`（`server.cpp:1511`）→ `list_sequences`（`extras.cpp:64`） | ✅ verify_extras E10/E13–E14 |
| B18 | 表空间/分区 | MySQL `INNODB_TABLESPACES` / `information_schema.PARTITIONS`；PG `pg_tablespace` / `pg_partition_tree`；Oracle `DBA_TABLESPACES` / `DBA_TAB_PARTITIONS`（降级 `USER_*`）；SQL Server `sys.filegroups` / `sys.partitions` | `GET /api/meta/tablespaces`、`GET /api/meta/partitions` → `MetadataProvider::list_tablespaces` / `list_partitions`（`src/db/*_metadata.cpp`） | ✅ verify_tablespaces 70 项 |
| B19 | 对象搜索（跨库按名） | 全局搜索 | ✅ `POST /api/search`（`server.cpp:4131` 的 `register_search_routes()`）→ `MetadataProvider::search_objects`；MySQL / PG 覆写，其余后端默认实现 | ✅ verify_search |
| B20 | 外键关系图（ER 图数据） | 表 + 外键画图 | ✅ `GET /api/meta/relations?connection_id=&schema=` → `MetadataProvider::relations`（`src/db/*_metadata.cpp`）：MySQL `KEY_COLUMN_USAGE` + `REFERENTIAL_CONSTRAINTS`、PG `pg_constraint`、SQLite `PRAGMA foreign_key_list`、SQL Server `sys.foreign_keys`、Oracle `all_constraints`。节点含 `table/columns/rows`（真实 `COUNT(*)`），边含 `from/to/column/ref_column/on_delete`（另带 `on_update/name`）；只画基表、只连同 schema 内的两端；Mongo/Redis → `code:"unsupported"` | ✅ verify_relations 90 项 |

---

## C. 查询执行

| # | 功能 | 参考实现行为 | uvcat | 验证 |
|---|---|---|---|---|
| C1 | 执行 SELECT | 返回结果集 | ✅ `POST /api/query`（`server.cpp:929`） | verify_api C1 |
| C2 | 执行 DML | 返回影响行数 | ✅ 同上，`affected_rows`（`server.cpp:157`） | verify_api C2 |
| C3 | 执行 DDL | 成功/失败提示 | ✅ 同上 | verify_api C3 |
| C4 | 多语句 | 选中语句一起执行，各自结果集 | ✅ `/api/query` 回 `results[]`（每条一个 `{columns,rows,affected_rows,truncated}`），兼容字段 `columns`/`rows`=`results[0]`；方言切分 `src/db/sql_split.cpp`、执行 `DbSession::query_multi`。失败回 `failed_index`/`executed`，`atomic:true` 整体事务 | verify_multi（MySQL/PG/SQLite/Oracle；含引号/注释/PL 块边界）|
| C5 | 结果上限 | 可配置 | ✅ `--max-rows`（`include/uvcat/config.h:28`），`/api/query`（`server.cpp:979`）与 `/api/export`（`server.cpp:1431`）都在截断时回 `truncated`（导出是文件流，用 `X-Uvcat-Truncated` 头），与 `/api/query/page` 对齐 | verify_paging 截断用例；verify_export_sql_trunc 造 10100 行断言 `truncated:true` 且 `rows==max_rows`、不足时 `false` |
| C6 | 执行耗时 | 显示 | ✅ `elapsed_ms`（`server.cpp:156`） | verify_api C6 |
| C7 | 取消查询 | `KILL QUERY <id>` | ✅ `/api/cancel`；`server_session_id()` 只有 MySQL/PG 覆写（`mysql_backend.cpp`、`pg_backend.cpp`），其余后端返回 0 | ✅ verify_admin（MySQL / PG：原请求返回被取消错误、连接仍可用；其余后端按能力位 SKIP） |
| C8 | 参数化查询 | 内部使用 | ✅ `params`（`server.cpp:935`）→ `query(sql, params)` | verify_api C8；verify_oracle `query_params_*` |
| C9 | 结果 NULL 区分 | 显示为 NULL | ✅ 序列化为 `\N`（`mysql_backend.cpp:73`） | verify_api C9 |
| C10 | 结果二进制 | BLOB 显示/下载 | ✅ `POST /api/cell/blob`（json=base64 / raw=application/octet-stream / hex，按 SQL+row+column 取单元格原始字节，NULL/max_bytes 处理）+ `POST /api/edit/blob`（base64 写入 / is_null 清空 / preview，按定位键参数化 WHERE，五 SQL 后端方言字面量）；Redis/Mongo unsupported | ✅ verify_binary_cell 61 项（MySQL/PG/SQLite/SQL Server/Oracle） |
| C11 | 执行计划 | `EXPLAIN` 可视化 | ✅ `POST /api/explain`（`server.cpp:1467`）→ `ExtrasService::explain`（`extras.cpp:14`）；SQL Server 明确不支持（`extras.cpp:32-37`） | verify_extras E1–E3/E11–E20 |
| C12 | 查询历史 | 本地保存 / 检索 / 回放 | ✅ `GET /api/history`（`q` / `database` / `table` / `min_ms` / `ok` / `limit` / `before_id`，旧 `offset` / `ok_only` 兼容）、`POST /api/history/clear`、`POST /api/history/replay {id}`（重跑，连接不在回 `connection_gone`）；内存 200 条（`--history-size`），落盘 `<data-dir>/history.jsonl`（0600，追加写，读取只扫尾部） | verify_history（114 项）+ verify_history_search（75 项，含 300 MB 探针） |
| C13 | 结果分页 | 分页浏览 | ✅ `POST /api/query/page`（`server.cpp:987`）→ `build_page_sql` / `build_count_sql`（`paging.cpp:137/204`）；`limit` / `offset` / `count`，SQL Server 无 `ORDER BY` 时拒绝 | verify_paging（MySQL / PG / Oracle / SQL Server / SQLite） |
| C14 | 结果导出 | CSV / JSON / SQL / XLSX | 🚧 CSV/JSON/XLSX 有断言，SQL 分支无 | `POST /api/export`（`server.cpp:1381`）→ `ResultExporter`（`export.cpp`）；`POST /api/export/xlsx`（`server.cpp:1153`）→ `XlsxWriter`（`src/xlsx_writer.cpp`）。CSV/JSON 见 verify_mssql `export_csv/export_json`、verify_oracle 同名；XLSX 见 verify_export（39 项）。`format:"sql"` 实测可用，但 `grep -rn '"format": *"sql"' scripts/` → 0 命中 |
| C15 | 结果列类型 | 类型着色 | ✅ `columns[].type` 是通用档（见下表），`columns[].type_name` 是驱动上报的原生名（MySQL `varchar`、PG `numeric`…），驱动没报时整字段不输出。四家 SQL 后端共用 `src/db/column_meta.h` 的 `fill_columns` 从结果值回填；空结果 / 整列 NULL 回退 `unknown`，不再出现 `""` | verify_query_types（MySQL / PG / SQLite 真跑；Oracle / SQL Server 能连上就一并验） |
| C16 | 慢查询 Top-N | 按总耗时排序的语句统计 | ✅ `GET /api/admin/slow_queries?connection_id=&limit=10`（`server.cpp:3162` 的 `register_admin_routes()`）→ `list_slow_queries`（`src/db/slow_query.cpp`）：MySQL/MariaDB `performance_schema.events_statements_summary_by_digest`，PG `pg_stat_statements`（未装扩展 → `code:"unsupported"` + 开启方法）；SQLite/ODBC/Redis/Mongo → `unsupported`。返回 `statements[{digest,total_ms,calls,mean_ms,query_sample}]`，样本截断到 200 字符 | ✅ verify_slow 60 项 |
| C17 | SQL 自动补全 | `POST /api/complete`（schema/sql/cursor/limit）→ `complete_sql()`（`include/uvcat/db/sql_complete.h` + `src/db/sql_complete.cpp`）：表/视图（FROM/JOIN）、列（WHERE/ON/SET/JOIN ON 等）、别名/表名/ schema 点号、CALL 例程、关键字/函数补全；大小写不敏感前缀、排序/limit 截断 | ✅ verify_complete 38 项（MySQL/PG/SQLite；Redis UNSUPPORTED） |

### C15 附：`columns[].type` 通用档

`type` 取自 `uvcpp_db_type` 的归一化名字（`src/db/column_meta.h` 的
`generic_type_name()`），跨后端稳定；`type_name` 是驱动报的原生名，原样透传。
两者都按列取**第一个非 NULL 值**归纳 —— SQLite 是动态类型、驱动只把类型挂在
每一格上，所以零行 / 整列 NULL 时 `type` 回退 `unknown`，`type_name` 缺席。

| 通用档 | 含义 | 各家大致对应 |
|---|---|---|
| `integer` | 整数 | MySQL `int`/`bigint`、PG `int2/int4/int8`、SQLite `INTEGER`、ODBC `SQL_INTEGER` |
| `decimal` | 定点数（原始文本，不丢精度） | MySQL `DECIMAL`、PG `numeric`、Oracle `NUMBER`、ODBC `SQL_DECIMAL` |
| `double` | 浮点 | `float`/`double`/`real`、SQLite `REAL` |
| `bool` | 布尔 | PG `bool`、ODBC `SQL_BIT`（MySQL 的 `TINYINT(1)` 驱动按整数报） |
| `text` | 字符串 | `char`/`varchar`/`text`/`clob` |
| `blob` | 二进制 | `blob`/`bytea`/`varbinary`/`raw` |
| `date` / `time` / `datetime` | 日期 / 时间 / 无时区时间戳 | `DATE`/`TIME`/`DATETIME`/`TIMESTAMP` |
| `timestamp_tz` | 带时区时间戳 | PG `timestamptz`、ODBC `datetimeoffset` |
| `json` | JSON | MySQL `JSON`、PG `json`/`jsonb`、SQLite 声明 `JSON` |
| `array` | 数组 | PG 一维整型数组 |
| `unknown` | 零行或整列 NULL，没有可依据的值 | — |

> 注：PG 的 `pg_type_name()` 只按 OID 报名字（`numeric`，不带 typmod），所以
> PG 的 `DECIMAL(18,2)` 列 `type_name` 是 `numeric` 而非 `numeric(18,2)`。
> Oracle / SQL Server 走 ODBC；当前安装的 libuvcpp（1.15.2 快照）的 ODBC
> 驱动没有把 `SQL_DESC_TYPE_NAME` 挂到值上，`native_type_name()` 恒空。
> Oracle 的定点数只有 `NUMBER` 一个存储类型，因此 uvcat 在
> `type == decimal` 时补上 `type_name = "NUMBER"`（`fill_oracle_type_names()`）；
> 浮点和其它类型不猜。SQL Server 的 `type_name` 仍按上游是否上报决定。

---

## D. 数据编辑

| # | 功能 | 参考实现行为 | uvcat | 验证 |
|---|---|---|---|---|
| D1 | 单元格编辑 | 双击改，失焦提交 | ✅ `POST /api/edit/update_cell`（`server.cpp:3996`）→ `RowEditor::update_cell`（`row_editor.cpp:55`），参数化 | verify_edit D1；verify_pg P17 |
| D2 | 插入行 | 表格底部加行 | ✅ `POST /api/edit/insert_row`（`server.cpp:3962` 的 `register_edit_routes()`）→ `RowEditor::insert_row`（`row_editor.cpp:151`），参数化；`values` 为列名→值对象，支持 `preview`、`insert_id` | verify_edit D2；verify_pg P18；verify_oracle `edit_insert*` |
| D3 | 删除行 | 选中删除 | ✅ `POST /api/edit/delete_row`（`server.cpp:4034`）→ `delete_row`（`row_editor.cpp:113`） | verify_edit D3 |
| D4 | 批量提交（事务） | 事务包裹 | ✅ `POST /api/tx/begin` / `/api/tx/commit` / `/api/tx/rollback`（`server.cpp:3676` 的 `register_tx_routes()`）→ `DbSession::begin/commit/rollback`；`DataSyncService::apply` 仍内部分批（`sync.cpp:804-835`） | verify_tx |
| D5 | 主键推断 | 用于定位行 | ✅ `GET /api/edit/locator`（`server.cpp:3964`）→ `resolve_locator`（`row_editor.cpp:8`） | verify_edit D5 |
| D6 | 无主键警告 | 提示可能多行 | ✅ 无键时拒绝，`force:true` 放行（`row_editor.cpp:38-55`） | verify_edit D6；verify_mssql `edit_nokey_refuse` |

---

## E. 表结构操作

| # | 功能 | uvcat | 状态 / 验证 |
|---|---|---|---|
| E1 | 创建表/视图/库/过程/函数/用户/事件/表空间 | `POST /api/create/:kind`（`server.cpp`）→ `ObjectCreator`（`src/db/create.cpp`） | ✅ 表/视图（verify_mssql `create_table/create_view`、verify_oracle 同名）；用户/事件（verify_admin）；database/routine/function/tablespace（verify_create 30 项：预览方言与真实执行、information_schema 校验、非 MySQL 拒绝） |
| E2 | 删除表/视图 | `POST /api/object/op` op=drop（`server.cpp:1708`）→ `ObjectService::drop`（`objects.cpp:83`） | ✅ verify_mssql `object_drop_*`；verify_oracle `object_drop_*` |
| E3 | 清空表（TRUNCATE） | 同一路由 op=truncate → `truncate`（`objects.cpp:62`）；SQLite/SQL Server 降级为 `DELETE` | ✅ verify_mssql `object_truncate`；verify_oracle 同名 |
| E4 | 重命名 | 同一路由 op=rename → `rename`（`objects.cpp:14`） | ✅ verify_mssql `object_rename`（`verify_objects.py` 有多后端用例但未纳入 run-all-tests.sh） |
| E5 | 改表 ALTER（设计器） | `POST /api/alter/table`（执行）/ `/api/alter/table/preview`（只回 SQL 数组）→ `TableAlterer::build/apply`（`src/db/alter.cpp`）；加列 / 删列 / 改类型 / 改 nullable·default / 加删索引，五方言分派，不支持的动作回 `UNSUPPORTED` | ✅ verify_alter 133 项（MySQL / PostgreSQL / SQL Server / Oracle / SQLite + Redis/Mongo UNSUPPORTED） |
| E6 | 字段/索引/外键设计器 | 字段/索引/外键/主键/唯一/CHECK 约束都走 `/api/alter/table`（执行）/ `/api/alter/table/preview`：`plan.add_foreign_keys` / `drop_foreign_keys` / `add_constraints`（`primary_key` / `unique` / `check`）/ `drop_constraints`；重复值预检、已有主键检查、非法 ON 动作与未知列校验；SQLite 明确 UNSUPPORTED | ✅ verify_constraints 60 项（MySQL / PG / SQL Server / Oracle） |
| E7 | 导入 CSV / SQL | ✅ `POST /api/import/csv`、`/api/import/sql`、`GET /api/import/status`、`POST /api/import/cancel`（`register_import_routes()`）→ `ImportService`（`src/db/import.cpp`）；按块读、按批写、坏行跳过、`strict` 回滚、可取消 | ✅ verify_import 64 项；verify_import_stream 19 项（300 MB / 500 万行，VmHWM < 300 MB） |
| E8 | 视图/例程/触发器/事件设计器 | `POST /api/alter/view`、`/api/alter/routine`、`/api/alter/trigger`、`/api/alter/event`（均支持 `preview`）→ `ObjectAlterer`（`include/uvcat/db/alter_object.h` + `src/db/alter_object.cpp`）：视图改 SELECT、例程改定义（MySQL DROP+CREATE / PG/Oracle OR REPLACE / SQL Server OR ALTER）、触发器改定义或局部字段（MySQL/SQLite 事务内 DROP+CREATE）、事件启停与 schedule/body/comment 修改；对象存在性与实际名字按元数据解析，非支持后端回 UNSUPPORTED | ✅ verify_object_edit 46 项（MySQL/PG/SQLite/SQL Server/Oracle） |
| E9 | 表/列注释设计器 | `POST /api/alter/table` / preview 的 plan 新增 `table_comment` 与 `column_comments:[{name,comment}]` → `TableAlterer::build`；MySQL COMMENT/MODIFY COLUMN、PG/Oracle COMMENT ON、SQL Server extended properties；SQLite UNSUPPORTED | ✅ verify_comments 23 项（MySQL/PG/SQL Server/Oracle） |

---

## F. 备份与同步

| # | 功能 | uvcat | 状态 / 验证 |
|---|---|---|---|
| F1 | 自有格式备份 | `POST /api/backup/schema`（`server.cpp:3366`）→ `BackupService::backup_schema`（`backup.cpp:314`） | ✅ verify_backup F1–F2 |
| F2 | SQL 文本导出 | `POST /api/backup/dump_sql`（`server.cpp:3473`）→ `dump_sql`（`backup.cpp:777`） | ✅ verify_backup F3 |
| F3 | 自有格式还原 | ✅ `POST /api/backup/restore`（`server.cpp:3404`，`register_backup_routes()` 见 `server.cpp:3364`）→ `BackupService::restore`（`backup.cpp:478`），支持 `target_schema`/`overwrite`/`dry_run`，冲突 409 | ✅ verify_restore 41 项 |
| F4 | `.uvbak` 读取（兼容 `.nb3`） | `POST /api/backup/uvb/read`、`/data`（旧 `/nb3/*` 为别名）→ `Nb3Reader`（`nb3.cpp:30/129`） | ✅ verify_uvb U8–U9 |
| F5 | `.uvbak` 生成（与 `.nb3` 同构） | `POST /api/backup/uvb/write`（旧 `/nb3/write` 为别名）→ `Nb3Writer::write_schema`（`nb3_writer.cpp:183`） | ✅ verify_uvb U1–U6；verify_uvb_multi（MySQL/MariaDB/PG/SQLite） |
| F6 | `.uvbak` SHA1 校验 | `POST /api/backup/uvb/verify`（旧 `/nb3/verify` 为别名）→ `verify_checksums`（`nb3.cpp:169`） | ✅ verify_uvb U7 |
| F7 | 官方格式备份 | `POST /api/backup/native`（`server.cpp:1781`）→ `NativeBackupService::backup`（`native_backup.cpp:315`） | ✅ verify_native_backup M1–M5/P1–P6/G1–G2；verify_mssql `bak_backup` |
| F8 | 官方格式还原 | 同一路由 `restore_from` 分支（`server.cpp:1789`）→ `NativeBackupService::restore`（`native_backup.cpp:465`） | ✅ verify_native_backup M6/P7–P8；verify_mssql `bak_restore*` |
| F9 | 结构同步 | `POST /api/sync/structure`（`server.cpp:1923`）→ `StructSyncService::diff/apply`（`sync.cpp:160/590`） | ✅ verify_sync S1–S8；verify_struct_full |
| F10 | 数据同步 | `POST /api/sync/data`（`server.cpp:1989`）→ `DataSyncService::diff/apply`（`sync.cpp:613/804`），dry-run 默认 | ✅ verify_sync T1–T7 |
| F11 | 跨后端同步矩阵 | 同上，16 种后端组合 | ✅ verify_transfer_matrix（128 项）；verify_sync_cross |
| F12 | 一键搬库 `/api/transfer` | 同时跑结构 + 数据同步，支持 `dry_run` | ✅ verify_admin（dry_run 不落库 / apply 行数一致） |
| F13 | 定时备份 | ✅ `GET /api/schedule/list`、`POST /api/schedule/{add,remove,enable,run_now}`（`server.cpp:3232` 的 `register_schedule_routes()`）→ `ScheduleService`（`src/schedule.cpp`：`start_timer` 520 / `tick` 638 / `execute` 703）；持久化 `<data-dir>/schedules.json`（0600） | ✅ verify_schedule 34 项 |
| F14 | 任务运行历史 | ✅ `GET /api/tasks/runs`（`task_id` / `status` / `source` 过滤，`limit` 上限 1000，`before_id` 游标翻页，回 `next_before_id` / `has_more`）、`POST /api/tasks/runs/clear`（`register_schedule_routes()`）→ `TaskHistory`（`src/db/task_history.cpp`）。每次运行（`source=timer\|manual`）记 `ts` / `duration_ms` / `task_id` / `task_name` / `kind` / `schema` / `status`(ok·error·skipped) / `output` / `error`；落盘 `<data-dir>/task_runs.jsonl`（0600、追加写），启动只从尾部倒读最后 capacity 行，超 8 MiB 自动压实；`id` = 行偏移 + 1，`--task-history-size` 默认 500（0 = 不记录） | ✅ verify_tasks 46 项 |
| F15 | 服务器进程列表 / 结束会话 | ✅ `GET /api/admin/processes`（`limit` 默认 200、上限 2000）、`POST /api/admin/kill_process`（`register_admin_routes()`）→ `list_processes` / `kill_process`（`src/db/processes.cpp`）。MySQL/MariaDB `information_schema.PROCESSLIST` + `KILL`；PostgreSQL `pg_stat_activity` + `pg_terminate_backend`；SQL Server `sys.dm_exec_sessions` + `dm_exec_requests` + `KILL`；Oracle `v$session` + `ALTER SYSTEM KILL SESSION ... IMMEDIATE`（SERIAL# 现查）；SQLite/Redis/Mongo `unsupported`。拒绝结束自己（`code:"self"`），id 只接受纯数字 | ✅ verify_processes 61 项 |
| F16 | 服务器变量 / 状态 | ✅ `GET /api/admin/variables`、`GET /api/admin/status`（默认全量，`q` 过滤，显式 `limit` 上限 2000）、`POST /api/admin/set_variable` → `list_server_vars` / `set_server_variable`（`src/db/server_vars.cpp`）。MySQL `SHOW GLOBAL VARIABLES/STATUS`；PG `pg_settings`（`context`）+ `pg_stat_database`/`pg_stat_bgwriter`；SQL Server `sys.configurations` + `dm_os_performance_counters`；Oracle `v$parameter`（`issys_modifiable`）+ `v$sysstat`。改变量 MySQL `SET GLOBAL`、PG `ALTER SYSTEM`、SQL Server `sp_configure`+`RECONFIGURE`、Oracle 仅 `ALTER SESSION` | ✅ verify_server_vars 55 项 |
| F17 | 数据剖析（Data Profiling） | ✅ `POST /api/profile/table`（`register_admin_routes()`）→ `profile_table`（`src/db/profiler.cpp`）。逐列返回 non_null / nulls / empty（文本列）/ distinct / unique（只出现一次的非空值）/ min / max / top（高频值 Top-N）；`columns` 子集、`where` 过滤、`sample_limit` 采样（LIMIT/TOP/ROWNUM 方言化）、`top_n`（0..1000，默认 200）。五 SQL 后端 + Redis/Mongo unsupported | ✅ verify_profile 52 项 |
| F18 | 数据字典导出 | ✅ `POST /api/dictionary`（`register_admin_routes()`）→ `build_dictionary`（`src/db/dictionary.cpp`）。导出 schema 结构为 Markdown（默认）或自包含 HTML：表（列/索引/外键）、视图（列 + 定义）、存储过程/函数、触发器；`tables` 子集、`include_*` 开关、`output_file` 写盘（0600）。五 SQL 后端 + Redis/Mongo unsupported | ✅ verify_dictionary 79 项 |
| F19 | 数据脱敏（Data Masking） | ✅ `POST /api/mask/table`（`register_admin_routes()`）→ `mask_table`（`src/db/masking.cpp`）。按主键/唯一索引定位行，逐列参数化 UPDATE：substitution（string/number/datetime/enum）、variance（±percent%）、hashing（md5/sha1/sha256+salt+length）、nulling、shuffling、lookup（精确/子串/正则）；`dry_run` 样本、`where`、`max_rows`、`use_transaction`、`continue_on_error`。五 SQL 后端 + Redis/Mongo unsupported | ✅ verify_masking 97 项 |
| F20 | SQL 代码片段库 | ✅ `GET /api/snippets`（q/kind/label/builtin 过滤、id 取单条）、`POST /api/snippets`（新建 / 带 id 局部更新）、`POST /api/snippets/delete` → `SnippetStore`（`src/db/snippet_store.cpp`）+ 39 条内置模板。自定义落盘 `snippets.json`（0600，坏 JSON 备份） | ✅ verify_snippets 66 项 |
| F21 | 数据生成（Data Generation） | ✅ `POST /api/generate/table`（`register_admin_routes()`）→ `generate_rows`（`src/db/generator.cpp`）。sequence/number/decimal/string/uuid/name/email/phone/city/country/company/date/time/datetime/boolean/enum/ip/mac/credit_card/constant 生成器 + 自动推断；null_percent/unique/case_convert；rows/truncate/dry_run/seed/batch_size/use_transaction/continue_on_error。五 SQL 后端 + Redis/Mongo unsupported | ✅ verify_generator 93 项 |
| F22 | 脱敏传输 | ✅ `POST /api/mask/transfer`（`register_admin_routes()`）→ `mask_transfer`（`src/db/masking.cpp`）。源表全列读出，按 `columns` 复用脱敏变换，execute_batch 批写目标表；支持同库/跨库/跨后端、where、truncate、dry_run、seed、max_rows、use_transaction、continue_on_error；源表无需主键 | ✅ verify_mask_transfer 54 项 |
| F23 | MongoDB 聚合管道 | ✅ `POST /api/mongo/aggregate`（`register_admin_routes()`）。pipeline JSON 数组交给 mongo 会话执行 aggregate；结果与 /api/query 一致；支持 allow_disk_use、max_documents（默认 10000，1..100000，超出 truncated）；非法管道回 ok:false；非 MongoDB 连接 400 unsupported | ✅ verify_mongo_agg 26 项（容器不在时 SKIP） |
| F24 | Redis Pub/Sub | ✅ `POST /api/redis/publish`、`POST /api/redis/subscribe`（有界时间窗口收集消息，支持频道与模式订阅）、`GET /api/redis/channels`（PUBSUB CHANNELS）→ `redis_subscribe`（`src/db/redis_pubsub.cpp`）。非 Redis 连接 400 unsupported | ✅ verify_redis_pubsub 35 项 |
| F25 | 查询构建器（Query Builder） | ✅ `POST /api/query/build`（`register_admin_routes()`）→ `build_query_sql`（`src/db/query_builder.cpp`）。结构化表/列/聚合/JOIN/WHERE/HAVING/GROUP BY/ORDER BY/DISTINCT/LIMIT/OFFSET → 五方言 SELECT；`execute:true` 直接执行；非 SQL 后端 unsupported | ✅ verify_query_builder 45 项 |
| F26 | JSON 导入 | ✅ `POST /api/import/json`（`register_import_routes()`）→ `ImportService::import_json/import_json_file`（`src/db/import.cpp`）。对象数组 / NDJSON / 连续对象流，`data` 或 `file`（chunk_bytes 分块），可选 `columns`；null/数字/布尔/对象/数组映射；dry_run/strict/max_rows/batch_rows/async+import_id+status；MySQL/PG/SQLite 实测，Redis/Mongo unsupported | ✅ verify_import_json 56 项 |
| F27 | 二进制单元格（BLOB） | ✅ `POST /api/cell/blob` + `POST /api/edit/blob` → `update_blob_cell`/`base64_*`（`include/uvcat/db/binary_cell.h` + `src/db/binary_cell.cpp`） | ✅ verify_binary_cell 61 项 |
| F28 | Redis Key 浏览 / 编辑 | ✅ `GET /api/redis/keys`（SCAN 分页 + TYPE/TTL + type 过滤）、`GET /api/redis/key`（string/hash/list/set/zset/stream 结构化读取，limit/truncated）、`POST /api/redis/key/write`（set/append/hset/hdel/lpush/rpush/lpop/rpop/lset/sadd/srem/zadd/zrem/expire/persist/rename/del）→ `src/db/redis_keys.cpp` | ✅ verify_redis_keys 50 项（Redis 7） |
| F29 | MongoDB 文档 CRUD / 集合与索引 | ✅ `POST /api/mongo/{find,insert,update,delete}`、`GET /api/mongo/collections`、`POST /api/mongo/collection`、`GET /api/mongo/indexes`、`POST /api/mongo/index` → `src/db/mongo_data.cpp`（会话内部 `raw` 命令 + canonical Extended JSON 解码）；唯一索引/写入错误按 failed 返回 | ✅ verify_mongo_crud 45 项（MongoDB 7） |
| F30 | XML / TXT 导入导出 | ✅ `POST /api/export` 新增 `format=txt/tsv`（tab 分隔）与 `format=xml`（`ResultExporter::to_xml`），`delimiter` 自定义单字符分隔符；`POST /api/import/txt`（delimiter 默认 tab，复用 CSV 流式解析）、`POST /api/import/xml`（`MiniXmlParser` + `run_xml_import`，支持 value 属性/元素名/属性行、null="true"、实体/CDATA、columns、file、dry_run/strict/max_rows） | ✅ verify_xml_txt 38 项（MySQL/PG） |
| F31 | 定时任务类型扩展 | ✅ `/api/schedule/add` 支持 `query` / `export` / `import` / `sync_data` / `sync_structure` / `transfer`（原 `schema`/`dump_sql`/`native` 保留）；`target` 连接、`target_schema`、`sql`、`table`、`file`、`format`、`include_deletes`/`include_drops`/`has_header` 持久化与列表回显 | ✅ verify_schedule_ext 23 项 |
| F32 | 脱敏 / 生成 Profile | ✅ `GET/POST /api/profiles`、`POST /api/profiles/delete` → `ProfileStore`（`src/db/profile_store.cpp`，`profiles.json` 0600）；`/api/mask/table` 与 `/api/generate/table` 支持 `profile` 引用并合并请求覆盖字段 | ✅ verify_profiles 23 项 |
| F33 | 锁视图与服务器监控历史 | ✅ `GET /api/admin/locks`（五 SQL 后端锁/事务视图，MySQL 无权限退化为 INNODB_TRX）；`GET /api/admin/monitor` → `collect_monitor` 指标快照；`GET /api/admin/monitor/history` → `MonitorHistory` 环形历史 | ✅ verify_monitor 25 项 |
| F34 | BI 图表 / 仪表板 | ✅ `GET/POST /api/bi/charts|dashboards`、`POST /api/bi/{charts,dashboards}/delete`（`BiStore`，`bi.json` 0600）；`POST /api/bi/query`（chart_name/inline chart，sql 或结构化 group_by/metrics/where/order_by，经 Query Builder 生成并执行） | ✅ verify_bi 23 项 |
| F35 | Model 数据模型工作区 | ✅ `GET/POST /api/models`、`POST /api/models/delete`、`POST /api/models/reverse`、`POST /api/models/forward` → `ModelStore` + `model_from_database` / `model_to_ddl`（逆向表/列/主键/索引/外键；正向 CREATE TABLE/INDEX/FK，preview 或 apply） | ✅ verify_model 21 项 |
| F36 | 表维护（Maintenance） | ✅ `POST /api/maintenance {connection_id,schema,table,action}` → `run_maintenance`（`src/db/maintenance.cpp`）：MySQL ANALYZE/CHECK/OPTIMIZE/REPAIR、PG ANALYZE/VACUUM/REINDEX、SQLite ANALYZE/PRAGMA integrity_check+optimize/VACUUM/REINDEX、SQL Server UPDATE STATISTICS/DBCC CHECKTABLE/REBUILD、Oracle ANALYZE；未知表 404、未知动作 400 | ✅ verify_maintenance 29 项（MySQL/PG/SQLite 实测 + SQL Server/Oracle 可选） |
| F37 | 例程调用与调试能力探测 | ✅ `POST /api/routine/execute`（参数化 CALL/SELECT 函数/过程，MySQL/PG/SQL Server/Oracle 方言）→ `call_routine`；`GET /api/debug/capabilities` 探测 Oracle DBMS_DEBUG / PG pldbgapi 并如实报告 supported/available | ✅ verify_routine 23 项 |
| F38 | 数据同步/传输 WHERE 过滤 | ✅ `/api/sync/data` 与 `/api/transfer` 支持 `where`：源/目标 SELECT 统一过滤，仅比较同步满足条件行；含分号 400 | ✅ verify_sync_where 10 项 |
| F39 | 批量行编辑 | `POST /api/edit/batch`（actions 混合 update_cell/insert_row/delete_row；preview / 默认事务 / use_transaction=false）→ `run_batch_edit`（`src/db/batch_edit.cpp`）+ `RowEditor` preview 支持 | ✅ verify_batch_edit 12 项（MySQL/PG） |
| F40 | 数据同步 / 传输列映射 | ✅ `DataSyncOptions.column_map` + `/api/sync/data`、`/api/transfer` 的 `column_map`（源列→目标列，映射目标 SELECT/INSERT/UPDATE；目标列不存在跳过告警；非法 400） | ✅ verify_sync_column_map 8 项 |
| F41 | 数据字典 JSON / CSV 格式 | ✅ `POST /api/dictionary` 支持 `format=json`（结构化文档）与 `format=csv`（扁平对象/列/索引/外键/视图行），兼容 md；`render_json`/`render_csv`（`src/db/dictionary.cpp`） | ✅ verify_dictionary_formats 15 项 |
| F42 | MongoDB count / distinct | ✅ `POST /api/mongo/count`、`POST /api/mongo/distinct` → `mongo_count`/`mongo_distinct`（`src/db/mongo_data.cpp`） | ✅ verify_mongo_extra 11 项 |
| F43 | Redis 写入扩展 | ✅ `/api/redis/key/write` 新增 op `incr`/`decr`/`xadd`（fields 对象 + 可选 id，返回条目 id）/`xdel`（id）→ `redis_write_key`（`src/db/redis_keys.cpp`） | ✅ verify_redis_writes 12 项 |
| F44 | DBF（dBase III）导入导出 | ✅ `POST /api/export format=dbf` → `dbf_encode`；`POST /api/import/dbf` → `ImportService::import_dbf`（字段映射/NULL 处理/批量写入） | ✅ verify_dbf 13 项 |
| F45 | 数据库 / Schema 删除 | ✅ `/api/object/op` `kind=database` `op=drop` → MySQL DROP DATABASE / PG DROP SCHEMA [CASCADE] / SQL Server DROP DATABASE；SQLite/Oracle 不支持 | ✅ verify_database_ops 14 项 |
| F46 | 同步/结构比较性能优化 | ✅ `DataSyncService` 哈希索引 + 预编译参数化批次 + `apply_batches`（execute_batch 聚合多行 INSERT），结构同步 SQLite 索引重建；基准脚本 verify_sync_perf | ✅ verify_sync_perf 10 项 |
| F47 | 整库脱敏（Database Masking） | ✅ `POST /api/mask/database {connection_id,schema?,tables?,dry_run?,salt?,max_rows?,sample_limit?,use_transaction?,continue_on_error?,auto_rules?}` → `mask_database`（`src/db/pseudonymize.cpp`）：自动按列名/注释/类型识别敏感列（姓名/账号/证件/手机/邮箱/地址/号牌/VIN/发动机号/流水号/密码/verify/IP/MAC/日志与 JSON 内嵌字段），跨表一致格式保持假名化（同 salt 同原值同假名，时间列默认不脱敏）；`/api/mask/table` 与 `/api/mask/transfer` 同步支持 `pseudonymize` 技术（plate/vin/idcard/phone/name/org/address/engine/code/serial/ip/mac/email/secret/hex/text/json）。SQLite/MySQL 实测；Redis/Mongo unsupported | ✅ verify_mask_database 63 项 |
| F48 | 脱敏模板 / 隐私模式 / 本地角色权限（完整 RBAC） | ✅ `POST /api/mask/templates/scan`（按连接+库一键扫描列名/注释/类型+全局关键词，按 number/string/date 分类，返回每个表的模板条目与 record_columns 主键标识；`save:true` 落盘本地 `<data-dir>/mask_templates.json` 0600）、`GET/POST /api/mask/templates`、`/delete`、`/activate`；`GET/POST /api/privacy` 隐私模式开关与当前模板；`/api/query`、`/api/query/page`、`/api/query/build` 在隐私模式下实时替换敏感列，时间列未命中规则保持原值；`/api/export`、`/api/export/xlsx`、`/api/backup/dump_sql`、`/api/backup/uvb/write`、`/api/backup/schema` 支持 `masked`/`mask_template` 脱敏导出/备份（native 备份脱敏明确拒绝）；`GET/POST /api/security/{status,roles,roles/delete,users,users/delete,config,password}` 与 `/api/auth/{login,logout}` 提供本地账号/自定义角色/权限/密码登录（salted SHA-256）+ 登出轮换 token；权限 data:real/data:edit/ddl:create/ddl:alter/ddl:drop/ddl:maintenance/mask:manage/security:manage；无 data:real 的用户强制脱敏只读，无 data:edit 禁 DML/编辑，DDL 按 create/alter/drop/maintenance 细分校验（SQL 与路由都校验），Bearer token / X-Uvcat-Token | ✅ verify_mask_template 126 项 |
| F49 | MCP AI 接口 / API Key / 审批 / 审计 / Skills / 危险拦截 | ✅ `POST /mcp` JSON-RPC 2.0（`initialize`、`notifications/*`、`ping`、`tools/list`、`tools/call`、`resources/list`、`resources/read`）：工具 `uvcat_list_connections/list_schemas/list_tables/describe_table/query/request_approval/get_approval/list_skills/read_skill`，按 API Key 权限与连接/Schema 范围执行、脱敏 Key 自动脱敏、危险 SQL 拦截、写操作走审批；`/api/api-keys*`（独立 API Key：权限校验、allowed_connections/allowed_schemas、expires_at_ms、rotate/delete、secret 仅创建/轮换返回，api_keys.json 0600）；`/api/approvals/{request,approve,reject,execute}` 申请-审核-执行状态机；`GET /api/audit` 过滤分页 + `POST /api/audit/replay` 历史回放 + `clear`（audit.jsonl 0600）；`/api/skills*` 官方技能（uvcat-db-query/uvcat-schema-explore）列表/下载 SKILL.md/安装/启用/自定义上传/删除并写入 `<data-dir>/skills/<name>/SKILL.md`；`/api/security/config` 危险拦截配置 guard_enabled + block_drop_database/block_delete_without_where/block_update_without_where/block_truncate/block_system_settings，覆盖 SQL、object/op、set_variable、MCP | ✅ verify_ai_governance 98 项 |
| F50 | 智能同步（结构 + 数据自动同步 + 自适应限速） | ✅ `POST /api/sync/smart {src_connection_id,dst_connection_id,src_schema,dst_schema,tables?,structure?,data?,include_deletes?,include_drops?,apply?,dry_run?,verify_after?,continue_on_error?,where?,column_map?,max_rows_per_table?,commit_batch?,adaptive?,source_local?,target_local?,max_cpu_percent?,min_free_mem_mb?,max_io_util_percent?,min_batch_size?,max_batch_size?,initial_batch_size?,min_concurrency?,max_concurrency?,initial_concurrency?,latency_slow_factor?,latency_fast_factor?,slow_threshold_ms_per_row?,pause_ms?,max_pause_ms_total?}` → `run_smart_sync`（`src/db/smart_sync.cpp`）：结构 diff/apply → 数据 diff/apply（`where`/`column_map`/`tables` 透传）→ 完成后二次结构+数据比对（`verify_ok`/`verify_mismatches`/`verify_structure_changes`）；自适应控制本机 `/proc` CPU/内存/IO/load 与远端单行延迟（EWMA 基线、降批/降并发/暂停/恢复），MySQL/PG 通过 `open_target_extra` 工厂并发写入，SQLite 自动串行；默认 `apply=false` 预览 | ✅ verify_smart_sync 22 项 |
| F51 | 综合性能基准 | ✅ `scripts/verify_perf.py`：SQLite 点查询/分页/元数据列表/4 线程并发查询/CSV 导入 2 万行/CSV 导出 3 万行落盘/智能同步 3 万行（含二次比对）/智能同步幂等；带防退化耗时门槛与吞吐汇总输出；与 verify_sync_perf（同步算法 + MySQL 跨库基准）互补 | ✅ verify_perf 9 项 |
| F52 | 真实环境模拟验收 | ✅ `scripts/verify_realistic_env.py`（41 项）：真实 Docker MySQL 6 表 11,301 行业务库（唯一键/索引/JSON/中文 PII/跨表日志）上验证智能同步全流程与二次比对、本机 CPU 悬停/慢目标 2ms 触发器延迟自适应暂停降批、同步期间并发业务写入、真实库查询/导出性能、整库脱敏格式保持与 JSON/跨表一致性、全局隐私模式、RBAC（real/masked）、MCP 真实/脱敏 Key、审批/审计回放/危险 SQL 拦截 | ✅ verify_realistic_env 41 项 |
| F53 | 跨数据库传输模板与自动字段映射 | ✅ `POST /api/transfer/template {src_connection_id,dst_connection_id,src_schema,dst_schema,tables?,table_map?,column_maps?,column_map?,auto_map?,structure?,data?,create_tables?,truncate?,mask?{enabled,auto_rules,salt,categories?},where?,max_rows?,batch_rows?}` → `build_transfer_template`（`include/uvcat/db/transfer.h` + `src/db/transfer.cpp`）：表映射（源表→目标表）、字段自动映射（精确/大小写不敏感/去下划线规范名；支持显式覆盖）、目标方言 DDL 预览（类型由 `type_map.cpp` 翻译：MySQL/PG/SQLite/SQL Server/Oracle，自动去重索引名、跳过与主键重复的索引）、可选自动脱敏类别标注；`POST /api/transfer/apply` 接受确认/修改后的 `template` 执行建表 + 主键 keyset 流式分批搬运（复合/无主键回退分页）+ Oracle 日期/时间绑定适配 + COUNT 校验；`/api/sync/data`、`/api/sync/smart` 支持 `table_map`/`auto_column_map` | ✅ verify_transfer_template 28 项 |
| F54 | 跨数据库互传全矩阵 | ✅ `scripts/verify_transfer_cross_matrix.py`：MySQL / MariaDB / PostgreSQL / SQLite / SQL Server / Oracle 六引擎，全部 30 个有向组合（src≠dst），每个组合验证传输模板与表/字段映射、20 行流式搬运（中文/NULL/日期/小数/JSON）与 COUNT 校验、`/api/sync/data` 跨引擎增量修复（1 更新 + 1 新增）、脱敏传输（name/phone/email 假名化格式保持） | ✅ verify_transfer_cross_matrix 120 项（30/30 组合） |
| F55 | 大库跨引擎传输（580 万行 MySQL detection） | ✅ `scripts/verify_detection_transfer.py`：读取本机 `detection`（164 表约 580 万行），`/api/transfer/template` + `/api/transfer/apply` 流式传输到 PG/SQL Server/Oracle（独立目标 schema/用户，可 `--tables`/`--limit`/`--mask`/`--structure-only`）；结果见 `docs/PERFORMANCE.md` | ✅ 实测（见 docs/PERFORMANCE.md） |
| F56 | 传输后台任务 / 进度 / 取消 / 断点续传 | ✅ `POST /api/transfer/apply` 支持 `async:true`（别名 `background`）与可选 `job_id`，立即返回 `{ok, accepted, job_id, state:"running"}`；`GET /api/transfer/status?id=` 返回 state/current_table/table_index/tables_total/tables_done/rows_read/rows_written/rows_total_estimate/percent/elapsed_ms/error/failures/resumable/result；`POST /api/transfer/cancel {id}` 在批次边界停止并保存 checkpoint；`POST /api/transfer/resume {id, src_connection_id?, dst_connection_id?}` 从 checkpoint 续传（同 id）；`GET /api/transfer/jobs` 列出任务。模板/状态/检查点/结果落盘 `<data-dir>/transfer_jobs/<id>.{meta,state,result}.json`（0600），支持服务重启后查询与续传；传输核心按 chunk 保存单表 checkpoint（keyset/OFSSET 分页均支持） | ✅ verify_transfer_job 13 项 |
| F57 | 传输模板持久化与定时任务 | ✅ `GET /api/transfer/templates`（列表/`?name=` 详情）、`POST /api/transfer/templates {name,description?,template}`、`POST /api/transfer/templates/delete {name}`；`/api/transfer/template` 支持 `save_as`（+`description`）；`/api/transfer/apply` 支持 `template_name` 复用已保存模板（同步/异步/断点续传均可用）；落盘 `<data-dir>/transfer_templates.json`（0600，坏文件备份）；`schedule` 新增 `kind="transfer_template"` + `template_name`（按已保存模板执行，支持 run_now/定时） | ✅ verify_transfer_template_store 19 项 |
| F58 | 传输冲突策略与内容级校验 | ✅ `/api/transfer/template`、`/api/transfer/apply` 支持 `conflict`（`insert` 默认 / `skip` / `upsert` / `replace`，按源主键映射到目标列；`skip` 跳过已存在、`upsert` 更新已存在、`replace` 先删后插；统计 `rows_inserted/rows_updated/rows_skipped`）与 `verify_content` + `verify_sample_rows`（搬运后按主键抽取样本，应用脱敏/日期/数值/JSON 规范化后逐列比对，返回 `content_verified/content_rows_checked/content_mismatches/content_detail`，不一致时 `verify_content_failed`） | ✅ verify_transfer_conflict 9 项 |
| F59 | 大表流式同步 | ✅ `DataSyncOptions.streaming`（`/api/sync/data` 默认 `streaming:true`、`stream_chunk_rows` 默认 2000）：单列主键 + conflict=Update 时按主键 keyset 分批读取源表、每批仅按主键 IN 查询目标对应行，逐块生成/应用批次（不再整表读入内存）；脚本输出 4MB 截断并返回 `script_truncated`；复合/无主键表回退整表路径；`DataSyncOptions.on_batches / is_cancelled / on_progress` 钩子；`/api/sync/smart` 与二次比对自动使用流式并通过 on_batches 逐批走自适应控制器 | ✅ verify_sync_stream 8 项 |
| F60 | ODBC 取消查询 / 查询超时 | ✅ `OdbcSession` 实现 `server_session_id`/`supports_cancel`/`cancel_running_query`/`cancel_query`：SQL Server 连接时取 `@@SPID`，取消执行 `KILL <spid>`（当前会话被杀后下次使用自动重连，连接对象保持可用）；Oracle 取 `SID` + `v$session.serial#`，有 `ALTER SYSTEM` 权限时执行 `ALTER SYSTEM CANCEL SQL '<sid>, <serial>'`，无权限时显式 `timeout_ms` 如实返回 `code:"unsupported"`（全局默认退化为普通查询）；`/api/cancel` 与 `/api/query` `timeout_ms` 均生效；能力位增加 `Cancellable` | ✅ verify_odbc_cancel 10 项 |
| F61 | 定时任务多时间模式 | ✅ `/api/schedule/add` 支持结构化调度：`mode=interval`（`interval_value` + `interval_unit` second/minute/hour/day + `max_runs` 0 循环/N 次/1 仅一次，秒级最小 1 秒）、`mode=weekly`（`weekdays` 1..7 + `time` HH:MM:SS + `max_runs`）、`mode=date`（`date` YYYY-MM-DD + `time`，一次性、过去时间拒绝）；旧请求仅 `interval_sec` 仍兼容且保持 >=60；`/api/schedule/list` 返回 `mode/interval_value/interval_unit/weekdays/time/date/max_runs/runs_done/remaining_runs/completed/next_run`（UTC ISO8601）；`runs_done` 定时触发成功/失败都消耗，manual `run_now` 不消耗；`next_due` 持久化到 `schedules.json`；纯时间计算在 `src/schedule_time.{h,cpp}`；备份页「定时备份…」/「定时导出 SQL…」按 `schedule` 权限门控并一次性预填 kind/connection/schema（uvb→schema、native→native、流式 SQL→dump_sql） | ✅ `uvcat-schedule-test` 49 项 + `verify_schedule_modes.py` 36 项 + `probe_backup_schedule_prefill.py` 32 项 |

---

## 用户与权限

| # | 功能 | uvcat | 状态 / 验证 |
|---|---|---|---|
| U1 | 授权 / 回收（GRANT/REVOKE） | `POST /api/meta/grant`（`server.cpp:1576`）→ `ExtrasService::grant/revoke`（`extras.cpp:184/235`）；支持 MySQL/MariaDB、PostgreSQL、SQL Server | ✅ verify_extras E8–E9 |
| U2 | 权限查看 | `GET /api/meta/privileges`（`server.cpp:1544`）→ `list_privileges`（`extras.cpp:105`） | ✅ verify_extras E4–E5/E15/E20 |
| U3 | 改密码 / 改属性 / 删用户 | `POST /api/user/alter` → `alter_password/alter_user/drop_user`（`src/db/extras.cpp`） | ✅ verify_admin（建用户 → 改密 → 新口令真能连 → 删 → 再连失败；另验 attributes） |

---

## 本轮验证范围

主链路（连接 → 执行 → 结果）由 `verify_api.py`（20 项）、各后端套件与
`verify_ssl.py`（9 项）覆盖；元数据由 `verify_metadata.py`（23 项）覆盖；
编辑由 `verify_edit.py`（22 项）覆盖。全量基线（2026-12-14：37 个套件、
`PASS 1685 FAIL 0 SKIP 2`）与中断说明见 `docs/COVERAGE.md`。
