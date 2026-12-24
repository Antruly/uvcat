# uvcat 路线图

本文件记录**还没完成的工作**；已完成项见 `docs/COVERAGE.md`（每条都带路由/函数与用例）。
每条都写明当前缺什么、以及完成后怎么验。

> 现状更新（2026-12-14）：第 0 层、第 1 层的大部分、第 2 层（2.4 连接配置持久化、2.5 导入）、
> 第 3 层（3.1 SSH API、3.2 定时备份、3.3 超时）都已实现；这里保留原条目并就地标注 ✅，
> 只剩下方「附：当前确实没有的功能」里的 3 项。
>
> 2026-12-17 增补：3.4 智能同步 ✅ 已实现并验收（`verify_smart_sync.py` 22 项）；
> 2026-12-24 现状：v0.3.7 已发布（新增 MySQL 过期密码修改引导）；Vue3 前端、智能搜索、持久化任务、资源清理中心、数据同步/传输拆分、存储过程运行与权限、备份上传还原、SSL 连接选项已上线；后续优化项见 GitHub milestones `v0.4.0` / `v0.5.0`（issues #142–#164）。
> 第 4 层「集群管理 / 主备管理」📋 仅列入商业授权版开发计划（社区版不提供），见 `docs/CLUSTER.md`。

图例：✅ 已完成 · ❌ 无实现 · 🚧 有实现但缺路由/缺用例

---

## 第 0 层：验收缺口（已修完）

### 0.1 ✅ `verify_backup.py` 的探测用例已改调兼容读取路由

- 现状：用例改为 POST `/api/backup/uvb/read`（读不存在的文件回 `ok:false`），不再 404。
- 验收命令：
  ```sh
  python3 scripts/verify_backup.py | tail -3   # 必须打印 PASS n  FAIL 0
  ```

### 0.2 ✅ `verify_oracle.py` 的非 UTF-8 字节已不会再打断

- 现状：`sanitize_error`（`src/server.cpp:95-124`）逐字节校验 UTF-8，非法序列替换为
  U+FFFD，`result_to_json`（`server.cpp:148`）与历史记录都先过它。
- 实测：`python3 scripts/verify_oracle.py` → `PASS 55 FAIL 0`，不再抛 `UnicodeDecodeError`。
- 验收命令：
  ```sh
  python3 scripts/verify_oracle.py | tail -3  # 已打印 PASS 55  FAIL 0
  ```

### 0.3 ✅ 汇总脚本已不再把中断当通过

- 现状：`scripts/run-all-tests.sh` 新增 `abnormal_suites`（自 `1e65d3b` 起）：套件退出码 0
  但 `PASS 0` 且非套件级 SKIP 时，单列「异常套件」并让脚本非 0 退出。
- 实测（2026-12-14）：37 个套件全部打印汇总，无异常套件，`汇总: PASS 1685 FAIL 0 SKIP 2`。
- 验收命令：
  ```sh
  ./scripts/run-all-tests.sh; echo $?      # 0
  grep -c '^##########' <(./scripts/run-all-tests.sh)   # 37
  ```

---

## 第 1 层：已有函数、只缺路由（工作量小）

### 1.1 ✅ 插入行路由

- `POST /api/edit/insert_row` 已接线到 `RowEditor::insert_row`（`register_edit_routes()`，`server.cpp:3962`）。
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

### 1.2 ✅ 自有格式还原路由

- 现状：`POST /api/backup/restore` 已接线到 `BackupService::restore`（`src/db/backup.cpp:478`）。
  参数 `connection_id` / `dir` / `target_schema`（可选）/ `overwrite` / `dry_run`；
  逐对象返回 `{object,kind,status,error?}`，冲突返回 HTTP 409，`dry_run` 不落库。
- 验收：`python3 scripts/verify_restore.py`（41 项）。

### 1.3 ✅ 取消查询补齐后端 + 用例

- `/api/cancel` 只在 MySQL/PG 可用；ODBC/SQLite/Redis/Mongo 的 `server_session_id()`
  未覆写，返回 0 → `backend does not expose a session id`（如实拒绝，未做假成功）。
- 已补真实用例：`scripts/verify_admin.py` 在 MySQL / PG 上异步起 `SLEEP(30)` → 取消 →
  断言原请求返回被取消的错误、且连接仍可用；其余后端按能力位 SKIP。
- ✅ 2026-12-17 补齐：ODBC（SQL Server/Oracle）已实现 `server_session_id`/取消/超时（SQL Server KILL+自动重连；Oracle ALTER SYSTEM CANCEL SQL，无权限如实 unsupported），见 `scripts/verify_odbc_cancel.py`。

### 1.4 结果导出 SQL 格式用例

- 现状：`/api/export` 的 `format:"sql"` 分支（`server.cpp:1420` → `ResultExporter::to_sql_inserts`，
  `export.cpp:105`）已实现，但**没有任何断言**；未传 `schema`/`table` 时生成 ``INSERT INTO ``.`` `` 无效 SQL。
- 验收命令：
  ```sh
  grep -rn '"format": *"sql"' scripts/    # 必须从 0 命中变成有命中
  ```

### 1.5 列类型透出

- 现状：`mysql_backend.cpp:70` 写死 `cm.type = ""`，注释「libuvcpp 未暴露列类型」；
  PG/SQLite/ODBC 同样未填（`pg_backend.cpp:49`、`sqlite_backend.cpp:42`、`odbc_backend.cpp:51`）。
- 缺：在 `DbSession::query` 的返回里带上驱动列类型（需上游 `uvcpp_db_table` 暴露）。
- 已有 WIP：分支 `task/task-63-column-types-1213230539`（commit `d79e25b`）加了
  `include/uvcat/db/column_types.h` + `verify_query_types.py`，本地门禁未过、未合入。
- 验收命令：
  ```sh
  curl -s -X POST localhost:8730/api/query -H 'Content-Type: application/json' \
    -d '{"connection_id":"c1","sql":"SELECT id FROM users"}' | grep -o '"type":"[^"]*"'
  # 期望非空，如 "type":"BIGINT"
  ```

### 1.6 ✅ 用户 / 事件 / 权限类路由补用例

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

### 2.1 ✅ 查询历史

- `GET /api/history`、`POST /api/history/clear`、`POST /api/history/replay`；
  内存环形缓冲（`--history-size`，默认 200），落盘 `<data-dir>/history.jsonl`。
- 检索：`q`（SQL 子串）、`database`、`table`、`min_ms`、`ok`、
  `limit`（默认 50，上限 500）、`before_id`（游标翻页）。
- 每条记录带 `id`（jsonl 行偏移 + 1，老行加载时补）、`connection_kind`、
  `database`、`error_code`、`tables[]`；SQL 超 2 KB 截断。读取只从文件尾部
  倒读最后 capacity 条，不把整个大文件读进内存。
- `POST /api/history/replay {id}` 用**当前**连接真正重跑，连接已不存在时回
  `code:"connection_gone"`（不会换成别的连接）。
- 验收脚本：`scripts/verify_history.py`（旧接口）、
  `scripts/verify_history_search.py`（过滤 / 游标翻页 / 回放 / 300 MB 探针）。
- 验收命令：
  ```sh
  curl -s 'localhost:8730/api/history?limit=5' | jq '.total'
  # 执行过 SQL 后 > 0
  ```

### 2.2 ✅ 对象搜索（跨库按名）

- `POST /api/search`，复用 `MetadataProvider`：MySQL 走 information_schema
  单查询（`case_sensitive` 用 `BINARY ... LIKE`），PostgreSQL 用
  `ILIKE` / `LIKE`，其余后端用 `list_tables` + `list_columns` 的默认实现。
- 验收脚本：`scripts/verify_search.py`。
- 验收命令：
  ```sh
  curl -s -X POST localhost:8730/api/search -H 'Content-Type: application/json' \
    -d '{"connection_id":"c1","pattern":"users","scope":"tables"}' | jq '.results | length'
  ```

### 2.3 ✅ 改表（ALTER 生成）

- 已实现：`POST /api/alter/table`（执行）+ `POST /api/alter/table/preview`（只回 SQL 数组）
  → `TableAlterer::build/apply`（`src/db/alter.cpp` + `include/uvcat/db/alter.h`）。
  加列 / 删列 / 改类型 / 改 nullable·default / 加删索引，五方言分派；SQLite 的改类型等
  走 `rebuild:true` 的临时表重建。不支持的动作回 `code:"UNSUPPORTED"` 且错误串含后端名。
- 验收：`scripts/verify_alter.py` 133 项（五后端全链路 + Redis/Mongo 的 UNSUPPORTED），
  已并入 `run-all-tests.sh` / `run-ci-tests.sh`。
- 验收命令：
  ```sh
  curl -s -X POST localhost:8730/api/alter/table/preview -H 'Content-Type: application/json' \
    -d '{"connection_id":"c1","schema":"s","table":"t",
         "plan":{"add_columns":[{"name":"age","type":"INT"}]}}'
  # 返回非空 sql 数组且 preview 不执行
  ```

### 2.4 ✅ 连接配置持久化（含名称/分组/颜色）

- `ConnectionStore`（`src/db/connection_store.cpp`）+ `ConnectionSpec` 的 `name/group/color/save_password`
  （`include/uvcat/types.h`）；路由 `GET/POST /api/connections`、`/update`、`/delete`、`/open`
  （`src/server.cpp:2640` 的 `register_connection_routes()`）。
- 口令默认不落盘，仅 `save_password=true` 时写入 `<data-dir>/connections.json`（0600）。
- 验收：`scripts/verify_connections.py` 39 项。
- 验收命令：
  ```sh
  ls build/data/connections.json   # 保存后存在
  grep -c 'password' build/data/connections.json   # 默认 0
  ```

### 2.5 ✅ 导入 CSV / SQL

- `POST /api/import/csv`、`POST /api/import/sql`（`src/server.cpp:3800` 的 `register_import_routes()`）
  → `ImportService`（`src/db/import.cpp`）；CSV 参数化 INSERT + 分批提交，SQL 按顶层分号切分。
- 验收：`scripts/verify_import.py` 64 项。
- 验收命令：
  ```sh
  curl -s -X POST localhost:8730/api/import/csv -H 'Content-Type: application/json' \
    -d '{"connection_id":"c1","schema":"s","table":"t","data":"a,b\n1,2\n"}'
  ```

---

## 第 3 层：需要新子系统（工作量大）

### 3.1 ✅ SSH 隧道 —— 已验收

- 现状：`grep -rn 'ssh_tunnel\|SshTunnel\|has_ssh' src include` → 49 行命中；
  `src/db/ssh_tunnel.cpp` + `include/uvcat/db/ssh_tunnel.h` 都在，`/api/connect` 解析
  `"ssh": {...}`（`src/server.cpp:821`），`SessionRegistry::create`（`server.cpp:203`）建隧道后改连
  `127.0.0.1:<本地端口>`。`ConnectionSpec` 有 `ssh_host/ssh_port/ssh_user/ssh_key/ssh_extra_args`。
- 验收：`scripts/verify_ssh.py` 36 项（已并入 `run-all-tests.sh`；无免密 sshd 时套件级 SKIP）。
- 验收命令：
  ```sh
  curl -s -X POST localhost:8730/api/connect -H 'Content-Type: application/json' \
    -d '{"kind":"mysql","host":"127.0.0.1","ssh":{"host":"...","user":"...","key":"..."}}' | jq .ok
  ```

### 3.2 ✅ 定时备份 / 任务调度 + 任务历史

- 调度：`/api/schedule/*`（`server.cpp:3232` 的 `register_schedule_routes()`）+ `src/schedule.cpp`
  （`start_timer` 520 / `tick` 638 / `execute` 703），验收 `scripts/verify_schedule.py` 34 项。
- 任务历史：`TaskHistory`（`src/db/task_history.cpp`）→ `GET /api/tasks/runs`、
  `POST /api/tasks/runs/clear`，落盘 `<data-dir>/task_runs.jsonl`（0600），
  `--task-history-size` 默认 500；验收 `scripts/verify_tasks.py` 46 项。
  （`schedules.json` 里仍保留每个任务最后一次 `last_run/last_status/last_error`。）
- 验收命令：
  ```sh
  curl -s -X POST localhost:8730/api/schedule/add -H 'Content-Type: application/json' \
    -d '{"name":"nightly","kind":"schema","connection":{...},"interval_sec":60,"out_dir":"/tmp/b"}'
  curl -s localhost:8730/api/schedule/list | jq '.tasks | length'
  ```

### 3.3 ✅ 连接超时 / 查询超时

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

### 3.4 ✅ 智能同步（结构 + 数据自动同步 + 自适应限速）

- 实现：`include/uvcat/db/smart_sync.h` + `src/db/smart_sync.cpp`，路由
  `POST /api/sync/smart`（`server.cpp` 的 `register_sync_routes` 邻近同步路由），
  一次调用自动完成：结构 diff/apply → 数据 diff/apply（含 `where` / `column_map` /
  `include_deletes` / `include_drops` / `tables` 过滤）→ 完成后二次结构与数据差异比对
  （`verify_ok` / `verify_mismatches` / `verify_structure_changes`）。默认 `apply=false`
  为预览（dry-run），`apply=true` 自动传输；`verify_after=false` 可跳过二次比对。
- 自适应控制：`adaptive=true`（默认）时——
  - 源/目标在本机（host 为 `127.0.0.1`/`localhost`/`::1` 或 SQLite）读取系统指标：
    `/proc/stat` CPU、`/proc/meminfo` MemAvailable、`/proc/diskstats` IO 利用率、
    `/proc/loadavg`；超过阈值（`max_cpu_percent` / `min_free_mem_mb` /
    `max_io_util_percent`）暂停（`pause_ms`，累计不超过 `max_pause_ms_total`）并
    降批大小/并发度。CPU/IO 按最小采样窗口统计，避免短批次里自身写入造成的虚假 100% IO。
  - 源/目标在远端（或未开启本机采样）按实测单行延迟与 EWMA 基线比较：
    超过 `latency_slow_factor` 连续两次确认（或超过绝对阈值 `slow_threshold_ms_per_row`）
    则降低批大小/并发并暂停；延迟回落（`latency_fast_factor` 连续两次）逐步恢复。
  - 批大小在 `[min_batch_size, max_batch_size]` 间自适应（初始 `initial_batch_size`），
    并发度在 `[min_concurrency, max_concurrency]` 间自适应（`initial_concurrency` 起，
    需要 `open_target_extra` 工厂为 MySQL/PG 等打开额外目标连接，SQLite 自动串行）。
  - `adaptive=false` 固定批大小、单并发、不节流。
- 验收：`scripts/verify_smart_sync.py` 22 项（SQLite dry-run/apply/幂等/增量/索引、
  本机 CPU/内存阈值暂停、远端延迟阈值降速、adaptive=false、structure/data 开关、
  tables/where 过滤、include_drops、不支持后端、MySQL 多并发并发写入与增量二次比对）。
- 性能基准：`scripts/verify_perf.py` 的 P7/P8（SQLite 30k 行智能同步 0.7s 级、幂等 0.4s 级），
  详见 `docs/PERFORMANCE.md`。

---

## 第 4 层（📋 商业授权版规划，社区版不提供）：集群管理 / 主备管理

> **不实现、不进入社区版本。** 按产品决策仅在商业授权版本提供，详细设计见
> [`docs/CLUSTER.md`](CLUSTER.md)。以下是开发计划摘要：

- **支持的数据库（可选）**：首批 MySQL / MariaDB binlog/GTID 复制，后续按优先级扩展；
- **主备管理**：纳管多台主、多台备；节点标签、服务 ID（如 MySQL `server_id`）、
  角色、权重；复制健康监控（IO/SQL 线程、延迟、位点、错误）；一键设置主/备与模式
  （单主单备、一主多备、多主多备），切换前校验追平延迟，支持 `preview/apply` 与审计；
- **多主 + 代理**：多主场景需指定代理服务 **uvdbproxy**（独立项目，数据面实现在代理侧，
  uvcat 只做配置、编排、监控）：
  - **镜像模式**：多台主同时执行相同写操作（热备负载均衡）；查询可随机选主，但按客户端
    ID 保持会话粘性（一次会话默认固定在同一主机，不来回切换）；支持节点权重配置；
  - **分布式切片模式**：代理按算法路由（如 `hash(id) % N`）写入对应主节点，查询并发多主
    合并结果返回；每个主节点必须配置至少一个 binlog 同步备用节点（uvcat 配置时校验）；
- **拓扑与健康**：类似网络拓扑图展示主/备节点、复制链路、代理与路由/权重/分片关系、
  健康颜色（healthy/degraded/lagging/offline）与历史事件；
- **商业授权门控**：社区版无 `/api/cluster/*` 路由与相关代码路径；商业版接口草案、
  分阶段实施计划（C1–C5）与验收方式见 `docs/CLUSTER.md`。

---

## 明确不做

| 项 | 原因 |
|---|---|
| 云同步连接配置 / 在线激活 / 账号登录 | 纯本地工具，无任何联网 |
| AI 助手 | 同上 |
| 遥测 / 崩溃上报 / 自动更新检查 | 同上 |
| Snowflake 后端 | 云端服务，`make_session`（`mysql_backend.cpp:270`）对 `Snowflake` 返回 nullptr |

## 附：当前确实没有的功能（与 `docs/GAPS.md` 同步）

| 条目 | 判据 | 性质 |
|---|---|---|
| Web 前端 | 已于 v0.1.0 完成 Vue3 真实前端（29 个功能模块 + 12 个系统模块，`web/` 为 Vite 构建产物）；参考 HTML 保留为只读原型 | ✅ 已完成 |
