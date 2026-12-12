# uvcat 路线图（只列未做的）

本文件**只记录还没完成的工作**。已完成项见 `docs/COVERAGE.md`（每条都带路由/函数与用例）。
没有任何「计划中」条目：每一条都写明当前缺什么、为什么排在别的东西后面、以及完成后怎么验。

排序原则：后一条依赖前一条的能力，按依赖顺序排列。

图例：❌ 无实现 · 🚧 有实现但缺路由/缺用例

---

## 第 0 层：修掉验收缺口（不做完，后面所有「已验收」都不可信）

### 0.1 `verify_backup.py` 请求了不存在的路由

- 现状：`scripts/verify_backup.py:73` POST `/api/backup/probe_nb3` → 404，套件中断。
- 实现依据：`BackupService::probe_nb3`（`src/db/backup.cpp:416`）在，但 `server.cpp` 无此路由。
- 二选一：加 `/api/backup/probe_nb3` 路由，或把该用例改成调用 nb3 读取路由。
- 验收命令：
  ```sh
  python3 scripts/verify_backup.py | tail -3   # 必须打印 PASS n  FAIL 0
  ```

### 0.2 `verify_oracle.py` 被错误消息里的非 UTF-8 字节打断

- 现状：`scripts/verify_oracle.py:339` 在视图已删除后查询，Oracle 错误消息含 `0xed` 字节；
  `json_escape`（`server.cpp:47`）只转义 `<0x20`，把这些字节原样写进 JSON，客户端解码失败。
- 实现依据：`json_escape` 的 `default` 分支按字节直出，未校验 UTF-8 合法性。
- 验收命令：
  ```sh
  python3 scripts/verify_oracle.py | tail -3  # 必须打印 PASS n  FAIL 0，不得抛 UnicodeDecodeError
  ```
- 注意：这一条要改 `src/`，与本次「只改文档」的约束不同，单独立项。

### 0.3 汇总脚本把中断当通过

- 现状：`scripts/run-all-tests.sh:57-59` 只从输出里 grep `PASS/FAIL`；套件崩溃时两者都取不到，
  记为 0/0，`汇总` 仍打印「全部通过」。
- 判据：本次实测 20 个套件只有 18 个打印了汇总，退出码却是 0。
- 验收命令：
  ```sh
  ./scripts/run-all-tests.sh; echo $?      # 任一中断必须非 0
  grep -c '^PASS ' <(./scripts/run-all-tests.sh)   # 必须等于 20
  ```

---

## 第 1 层：已有函数、只缺路由（工作量小）

### 1.1 插入行路由（已完成）

- `POST /api/edit/insert_row` 已接线到 `RowEditor::insert_row`（`register_edit_routes()`）。
  参数 `connection_id` / `schema` / `table` / `values`（列名→值对象，值可为 `null`），
  可选 `preview`；返回 `ok` / `affected_rows` / `insert_id`（取不到时为 `null`）。
- 验收：`verify_edit.py` D2（MySQL）、`verify_pg.py` P18、`verify_oracle.py` `edit_insert*`、
  `verify_sqlite.py` S13、`verify_mariadb.py` D16、`verify_mssql.py`。
- 验收命令：
  ```sh
  curl -s -X POST localhost:8730/api/edit/insert_row -H 'Content-Type: application/json' \
    -d '{"connection_id":"c1","schema":"uvcat_test","table":"users","values":{"name":"x"}}'
  # 期望 {"ok":true,"affected_rows":1,"insert_id":"...","sql":"..."}
  ```

### 1.2 自有格式还原路由（已完成）

- 现状：`POST /api/backup/restore` 已接线到 `BackupService::restore`（`src/db/backup.cpp:246`）。
  参数 `connection_id` / `dir` / `target_schema`（可选）/ `overwrite` / `dry_run`；
  逐对象返回 `{object,kind,status,error?}`，冲突返回 HTTP 409，`dry_run` 不落库。
- 验收：`python3 scripts/verify_restore.py`（41 项）。

### 1.3 取消查询补齐后端 + 用例 —— 用例已补

- `/api/cancel` 只在 MySQL/PG 可用；ODBC/SQLite/Redis/Mongo 的 `server_session_id()`
  未覆写，返回 0 → `backend does not expose a session id`（如实拒绝，未做假成功）。
- 已补真实用例：`scripts/verify_admin.py` 在 MySQL / PG 上异步起 `SLEEP(30)` → 取消 →
  断言原请求返回被取消的错误、且连接仍可用；其余后端按能力位 SKIP。
- 仍缺：ODBC 的 `SQLCancelHandle`/会话 id 方案（本单不涉及）。

### 1.4 结果导出 SQL 格式用例

- 现状：`/api/export` 的 `format:"sql"` 分支（`server.cpp:475-479`）无任何断言。
- 验收命令：
  ```sh
  grep -rn '"format": *"sql"' scripts/    # 必须有命中
  ```

### 1.5 列类型透出

- 现状：`mysql_backend.cpp:67` 写死 `cm.type = ""`，注释「libuvcpp 未暴露列类型」；
  PG/SQLite/ODBC 同样未填（`pg_backend.cpp:47`、`sqlite_backend.cpp:40`）。
- 缺：在 `DbSession::query` 的返回里带上驱动列类型（需上游 `uvcpp_db_table` 暴露）。
- 验收命令：
  ```sh
  curl -s -X POST localhost:8730/api/query -H 'Content-Type: application/json' \
    -d '{"connection_id":"c1","sql":"SELECT id FROM users"}' | grep -o '"type":"[^"]*"'
  # 期望非空，如 "type":"BIGINT"
  ```

### 1.6 用户 / 事件 / 权限类路由补用例 —— 已完成

- 原无用例的 6 条：`/api/meta/users`、`/api/meta/user_details`、`/api/meta/server_privileges`、
  `/api/user/alter`、`/api/meta/events`、`/api/transfer`。
- 已由 `scripts/verify_admin.py`（63 项）覆盖，并纳入 `run-all-tests.sh`。
- 实现依据：`list_users`（`metadata.cpp`）、`list_user_details`（`extras.cpp`）、
  `list_server_privileges`（`extras.cpp`）、`alter_password/alter_user/drop_user`（`extras.cpp`）、
  `list_events`（`metadata.cpp`）、`/api/transfer`（`server.cpp`）。
- 注意：`/api/meta/users` 对低权限 MySQL 用户会报 `SELECT command denied ... mysql.user`，
  用例如实使用 root 连接。
- 验收命令：
  ```sh
  grep -rn 'meta/users\|user_details\|server_privileges\|user/alter\|meta/events\|/api/transfer' scripts/verify_*.py
  # 每条都必须有命中
  ```

---

## 第 2 层：需要新写实现（工作量中）

### 2.1 查询历史 —— 已实现

- `GET /api/history`、`POST /api/history/clear`、`POST /api/history/replay`；
  内存环形缓冲（`--history-size`，默认 200），落盘 `<data-dir>/history.jsonl`。
- 验收脚本：`scripts/verify_history.py`。
- 验收命令：
  ```sh
  curl -s 'localhost:8730/api/history?limit=5' | jq '.total'
  # 执行过 SQL 后 > 0
  ```

### 2.2 对象搜索（跨库按名）—— 已实现

- `POST /api/search`，复用 `MetadataProvider`：MySQL 走 information_schema
  单查询（`case_sensitive` 用 `BINARY ... LIKE`），PostgreSQL 用
  `ILIKE` / `LIKE`，其余后端用 `list_tables` + `list_columns` 的默认实现。
- 验收脚本：`scripts/verify_search.py`。
- 验收命令：
  ```sh
  curl -s -X POST localhost:8730/api/search -H 'Content-Type: application/json' \
    -d '{"connection_id":"c1","pattern":"users","scope":"tables"}' | jq '.results | length'
  ```

### 2.3 改表（ALTER 生成）

- 缺：`ObjectCreator` 只有 `build_create_database/table/view`（`create.cpp:45/61/110`），无 alter 生成。
- 依赖：结构同步（`StructSyncService::diff`，`sync.cpp:71`）已经能产出 `ALTER TABLE` 脚本，
  可先把「单表 diff → 脚本」暴露成路由。
- 验收命令：
  ```sh
  curl -s -X POST localhost:8730/api/alter/plan -H 'Content-Type: application/json' \
    -d '{"connection_id":"c1","schema":"s","table":"t","changes":[...]}'
  # 返回非空 sql 且 preview 不执行
  ```

### 2.4 连接配置持久化（含名称/分组/颜色）

- 缺：`ConnectionSpec`（`types.h:62-76`）无 name/group/color；`src/` 内无配置写盘代码。
- 注意：密码不得明文落盘；README「安全」一节当前承诺「密码只在内存中」。
- 验收命令：
  ```sh
  ls data/connections.json   # 保存后存在
  grep -c 'password' data/connections.json   # 必须为 0（不存明文）
  ```

### 2.5 导入 CSV / SQL

- 缺：无 `/api/import*`；`AppConfig::max_body` 注释提到「导入 SQL 时可能较大」（`config.h:20`），但无实现。
- 依赖：需要有分批提交（D05 的 `commit_batch` 已在 `sync.cpp` 内，可复用）。
- 验收命令：
  ```sh
  curl -s -X POST localhost:8730/api/import/csv -F 'file=@/tmp/t.csv' -F 'connection_id=c1' -F 'schema=s' -F 'table=t'
  ```

---

## 第 3 层：需要新子系统（工作量大）

### 3.1 SSH 隧道

- 缺：`grep -rn 'ssh\|tunnel' src include` 零命中；`ConnectionSpec` 无跳板字段。
- 依赖：连接配置持久化（2.4）——隧道参数要和工作区一起保存。
- 验收命令：
  ```sh
  curl -s -X POST localhost:8730/api/connect -H 'Content-Type: application/json' \
    -d '{"kind":"mysql","host":"127.0.0.1","ssh":{"host":"...","user":"...","key":"..."}}' | jq .ok
  ```

### 3.2 定时备份 / 任务调度

- 缺：无调度器（`src/` 内无 `cron/timer/schedule` 逻辑）、无任务历史表。
- 依赖：3.3 的备份任务可复用 `BackupService` 与 `NativeBackupService`；需要 2.4 保存任务定义。
- 验收命令：
  ```sh
  curl -s -X POST localhost:8730/api/schedule -H 'Content-Type: application/json' \
    -d '{"connection_id":"c1","schema":"s","cron":"0 3 * * *","format":"schema"}'
  curl -s localhost:8730/api/schedule | jq '.tasks | length'
  ```

### 3.3 连接超时 / 查询超时 —— 已实现

- 实现：`--connect-timeout <s>`（默认 10，0 = 不限）/ `--query-timeout <s>`
  （默认 0 = 不限）；`/api/query`、`/api/query/page` 接受 `timeout_ms` 覆盖。
  `include/uvcat/db/timeout.h` + `src/db/timeout.cpp`：建连用看守线程套期限，
  查询到点用独立连接执行与 `/api/cancel` 相同的取消语句。MySQL / PostgreSQL
  可用；SQLite / ODBC / Redis / MongoDB 显式请求超时时回 `code:"unsupported"`。
- 验收：`scripts/verify_timeouts.py`（53 项）。
  ```sh
  curl -s -X POST localhost:8730/api/query -H 'Content-Type: application/json' \
    -d '{"connection_id":"c1","sql":"SELECT SLEEP(60)","timeout_ms":1000}'
  # 期望 1s 左右返回 ok:false + code:"query_timeout"（「查询超时 1000 ms」）
  ```

---

## 明确不做

| 项 | 原因 |
|---|---|
| Web 前端 | 用户指示不做；`web/index.html` 只是连接 + 查询的最小调试页 |
| 云同步连接配置 / 在线激活 / 账号登录 | 纯本地工具，无任何联网 |
| AI 助手 | 同上 |
| 遥测 / 崩溃上报 / 自动更新检查 | 同上 |
| Snowflake 后端 | 云端服务，`make_session`（`mysql_backend.cpp:270`）对 `Snowflake` 返回 nullptr |
