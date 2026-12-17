# 数据比对 / 同步 / 结构同步性能基准

> 目标：在数据比对、数据同步、结构同步三条核心路径上，算法与执行层不输给
> Navicat Premium 18，并用可复现的本地基准脚本持续验证准确性与耗时门槛。

## 优化要点

| 路径 | 优化前 | 优化后 |
|---|---|---|
| 数据差异比较 | `std::map` 目标行索引；逐行重新拼列名 | `std::unordered_map`/`unordered_set`（O(1) 平均查找），预生成每表列引用与 SQL 前缀 |
| 数据同步写入 | `apply(sql_script)` 解析文本脚本并逐条 `query()`（每条重新 prepare） | `DataSyncReport.batches` + `apply_batches()`：同一 SQL 用 `DbSession::execute_batch` 只 prepare 一次；INSERT 聚合为多行 INSERT（按后端占位符上限：SQLite 900 / SQL Server 2000 / 其它 60000，单批最多 5000 行），每批事务提交 |
| 列映射同步 | INSERT 用目标列名，UPDATE/DELETE 的 WHERE 仍用源列名 | INSERT/UPDATE/DELETE 全部按目标列名生成；映射目标列不存在时跳过并 warning |
| 结构同步（同后端 SQLite） | 复制 `sqlite_master` DDL 时遗漏显式索引 → 二次 diff 仍报差异 | 结构 diff 同步源库显式索引 DDL，一次同步后表/索引一致、二次 diff 为 0 |
| 结构/数据表索引 | `std::map` 表名索引 | 结构 diff 保持确定性顺序（表数量通常较小）；数据 diff 热路径改哈希 |

## 基准脚本

`scripts/verify_sync_perf.py`（已加入 `scripts/run-all-tests.sh`）在真实 SQLite / MySQL
上生成数据并走完整 HTTP API 路径（`/api/sync/data`、`/api/sync/structure`），同时断言：

- 准确计数（inserts / updates / deletes / rows_compared）；
- 目标表 `COUNT(*)`、`SUM(amount)` 与源表一致，关键行内容抽样一致；
- 幂等二次同步必须 0/0/0；
- 耗时上限（宽松门槛，防止算法/实现退化到 O(n²) 或逐行 prepare）。

## 实测（2026-12-16，本机 Linux / 容器 MySQL 8 / 本地 SQLite）

| 场景 | 数据量 | 耗时 | 准确性 |
|---|---:|---:|---|
| SQLite 全量比较（apply=false） | 20,000 行 | **0.19 s** | inserts=20000 |
| SQLite 全量同步（apply=true，多行 INSERT 批） | 20,000 行 | **0.22 s** | COUNT/SUM 一致 |
| SQLite 幂等再次同步 | 20,000 行 | **0.11 s** | 0/0/0 |
| SQLite 增量同步（1000 更新 / 500 新增 / 500 删除，include_deletes） | 20,000 行 | **0.13 s** | COUNT/SUM + 抽样一致 |
| SQLite 结构同步（30 张表 + 30 索引） | 30 表 | **0.004 s** | 30 表 + 30 索引，二次 diff=0 |
| MySQL 跨库全量比较/同步（apply=true） | 10,000 行 | **~0.8–1.4 s*** | COUNT/SUM 一致 |
| MySQL 幂等再次同步 | 10,000 行 | **0.05 s** | 0/0/0 |

\* MySQL 耗时为端到端 HTTP + diff + 写入（含 docker 网络往返）；脚本门槛 < 3 s。

## 如何复现

```bash
./scripts/run-all-tests.sh          # 包含 verify_sync_perf.py
# 或单独跑（服务已启动在 8730）：
python3 scripts/verify_sync_perf.py
# 指定其他实例端口（脚本读取 UVCAT_API）：
UVCAT_API=http://127.0.0.1:8731 python3 scripts/verify_sync_perf.py
```

基准依赖本机 MySQL（root 凭据从 `scripts/verify_create.py` 夹具复用）与
SQLite 文件；不依赖外部网络。

## 智能同步自适应策略（2026-12-17）

`POST /api/sync/smart`（`src/db/smart_sync.cpp`）在一次调用中自动完成结构同步、数据同步
与完成后的二次差异比对（`verify_ok` / `verify_mismatches` / `verify_structure_changes`）。
默认 `apply=false` 只出计划；`apply=true` 自动传输。

### 自适应控制

| 场景 | 依据 | 动作 |
|---|---|---|
| 源/目标在本机（`source_local`/`target_local`，host 为回环或 SQLite 自动识别） | `/proc/stat` CPU、`/proc/meminfo` MemAvailable、`/proc/diskstats` IO 利用率、`/proc/loadavg` | 超过 `max_cpu_percent` / `min_free_mem_mb` / `max_io_util_percent` 时暂停（`pause_ms` 粒度，累计不超过 `max_pause_ms_total`），并降低批大小（×3/4）与并发度（-1） |
| 远端库（或未启用本机采样） | 每批实测单行延迟 vs EWMA 基线 | 超过 `latency_slow_factor` 连续两次确认（或超过绝对阈值 `slow_threshold_ms_per_row` 立即）→ 降批大小/并发并暂停（仅绝对阈值触发暂停）；延迟低于 `latency_fast_factor` 连续两次 → 逐步恢复批大小/并发 |
| 任何场景 | `min/max/initial_batch_size`、`min/max/initial_concurrency` | 批大小与并发始终限制在配置范围内；`adaptive=false` 固定批大小、单并发、不节流 |

实现要点：CPU 利用率按 ≥50ms 窗口统计、IO 利用率按 ≥100ms 窗口统计（窗口未满沿用上次值），
避免短批次里自身写入造成虚假 100% IO 触发自激限速；暂停预算跨整个同步累计；
MySQL/PG 通过 `open_target_extra` 工厂建立额外目标连接做并发批量写入，SQLite 自动串行；
`execute_batch` 多行 INSERT 聚合与占位符上限沿用 `apply_batches` 的规则。

### 验收与基准

`scripts/verify_smart_sync.py`（22 项）覆盖 dry-run / apply / 幂等 / 增量 / 索引、
本机 CPU 与内存阈值暂停、远端延迟阈值降速、`adaptive=false`、结构/数据开关、
`tables`/`where` 过滤、`include_drops`、Redis `unsupported`、MySQL 三表并发写入与
增量/删除二次比对。

## 综合性能基准（`scripts/verify_perf.py`）

与 `verify_sync_perf.py`（同步算法 + MySQL 跨库基准）互补，覆盖查询/分页/并发/导入导出/智能同步：

| 场景 | 数据量 | 实测耗时 | 门槛 |
|---|---:|---:|---:|
| 点查询（100 次顺序） | 30k 行表 | 平均 0.3 ms/次 | < 2 s 总 |
| 分页 `limit=200&count=true` | 30,000 行 | ~1.4 ms | < 1.5 s |
| 元数据 `list_tables` | 41 张表 | ~0.7 ms | < 1.5 s |
| 并发查询 4 线程 × 25 | 30k 行表 | ~18 ms（~5400 qps） | < 4 s |
| CSV 导入 | 20,000 行 | ~0.11 s（~18 万行/s） | < 5 s |
| CSV 导出落盘 | 30,000 行 | ~0.05 s（~59 万行/s） | < 5 s |
| 智能同步（结构+数据+二次比对） | 30,000 行 | ~0.7–1.0 s | < 6 s |
| 智能同步幂等再次执行 | 30,000 行 | ~0.37 s | < 3 s |

复现：

```bash
python3 scripts/verify_perf.py
python3 scripts/verify_smart_sync.py
./scripts/run-all-tests.sh
```

## 真实环境模拟验收实测（MySQL 业务库，2026-12-17）

`scripts/verify_realistic_env.py`（41 项）在真实 Docker MySQL 上构造 6 张业务表共
11,301 行（customers 1000 / products 300 / orders 3000 / order_items 6000 /
order_logs 1000 / app_session 1，含唯一键、二级索引、JSON 列、中文 PII 与跨表日志文本）：

| 场景 | 结果 |
|---|---|
| 智能同步 dry-run | 识别 6 表结构变更、11,301 行待写入，目标库未动；~0.15–0.31 s |
| 全量智能同步（并发=3，默认本机自适应） | 结构+数据写入 11,301 行，二次比对 0 差异；~3.1–7.2 s（随宿主负载/IO 自适应暂停而变化） |
| 幂等再次同步 | 0 写入、二次比对 0 差异；~0.2 s |
| 增量同步（1000 更新 / 50 新增 / 100 删除） | 1,150 行，二次比对 0 差异；~0.3–0.4 s |
| 本机 CPU 高负载（真实占用进程，CPU~50%，阈值 5%） | 触发暂停（reason=cpu），批大小 200→50，暂停累计 200ms 不超过预算，写入 1000 行且比对 0 差异 |
| 远端慢目标库（BEFORE INSERT 触发器 2ms/行） | 单行延迟 ~3.2ms > 阈值 0.5ms，批大小 100→42，暂停 3 次，写入 200 行且比对 0 差异 |
| 同步期间源库并发业务写入 | 独立业务连接持续 UPDATE 成功，同步 800 行并二次比对 0 差异 |
| 真实库点查询 / CSV 导出 | 20 次点查询 13–35 ms；3,050 行订单 CSV 落盘 15–20 ms |
| 整库脱敏（5,251 行扫描） | dry-run 识别 4 张含敏感列的表；apply 更新 5,200 行 ~1.7–4.2 s；PII 格式保持、时间/非敏感列不变、JSON 与跨表文本同原值同假名 |

真实环境验收同时发现并修复的 3 个问题：
1. `MaskRuntime` 的 SQL 表名词法遇到混合写法 `` `schema`.table `` 时把 schema 当表名，
   导致该写法查询未被隐私模式脱敏（`src/db/mask_runtime.cpp`）；
2. 整库脱敏自动规则漏识别常见列名 `name` / `plate` / `address` / `note` / `message` /
   `remark` 与 JSON 类型列（`src/db/pseudonymize.cpp`）；
3. 智能同步多 worker 并发暂停时预算读取存在竞争，累计暂停可能超过 `max_pause_ms_total`
   （`src/db/smart_sync.cpp` 改为锁内预扣预算）。

## 580 万行真实 MySQL 库跨引擎传输实测（`detection`，2026-12-17）

`scripts/verify_detection_transfer.py` 读取本机 MySQL `detection` 库（162 张基表 + 2 张视图，
2,960 列，**5,834,914 行**，约 1.4 GB 数据），全程只读源库；目标为独立 schema/用户：

| 场景 | 结果 |
|---|---|
| 全库 162 表结构与数据 → PostgreSQL（`uvcat_pg` 独立 schema） | **5,834,914 / 5,834,914 行**，162/162 表 COUNT 校验通过，耗时 **417.7 s**（~13,970 行/s），结构+索引 DDL 一次创建完成 |
| 单表 `c_inspection_photo`（1,258,142 行 × 14 列）→ PostgreSQL | 54.6 s（**23,059 行/s**），COUNT 校验通过 |
| 全库 162 表仅结构 → SQL Server（`uvcat_sqlsrv` 独立 schema） | 4.4 s，162/162 成功（类型映射：`longtext/mediumtext→nvarchar(max)`、`datetime→datetime2` 等） |
| 全库 162 表仅结构 → Oracle（独立 schema 用户） | 6.6 s，162/162 成功（类型映射：`bigint→NUMBER(19)`、`longtext→CLOB`、`datetime→TIMESTAMP`；索引名去重/跳过与主键重复列索引避免 ORA-01408） |
| `c_vehicle`（95,751 行 × 40 列）→ SQL Server | 116.7 s（~820 行/s，ODBC 批量绑定；COUNT 校验通过） |
| `c_vehicle`（95,751 行 × 40 列）→ Oracle | 19.3 s（~4,957 行/s；COUNT 校验通过） |
| `c_vehicle_login_info`（95,751 行 × 53 列，PII 列自动脱敏）→ PostgreSQL | 237.8 s，COUNT 校验通过；实库抽查：姓名/证件号/手机号/地址/JSON 内嵌序号全部假名化且格式保持，时间列不变，源库未被修改 |

说明：跨库传输走流式分批（单列主键 keyset 分页、多行 INSERT 聚合 / Oracle 单行批量绑定），
内存不随表行数增长；SQL Server 的 ODBC 参数绑定吞吐较低，完整 580 万行到 SQL Server 需较长时间，
建议按库/表分批或 `--tables` 选择关键表，结构可一次全量同步。脱敏传输因逐行正则/JSON 解析，
吞吐低于纯搬运；可按表分批并启用 `--tables`。

## 大批量传输吞吐优化（SQL Server / Oracle，2026-12-17）

`c_vehicle`（95,751 行 × 40 列）实测对比：

| 目标 | 优化前 | 优化后 | 说明 |
|---|---:|---:|---|
| SQL Server（ODBC） | 116.7 s（~820 行/s） | **65.8 s（~1,456 行/s，约 1.77×）** | `insert_chunk` 对 SQL Server 改走字面量多行 `INSERT`（单语句最多 1000 行 / 512 KiB；数值/日期直接字面量、Unicode 用 `N'...'`、值含 NUL 时回退参数化 ODBC 批量），避开 ODBC 参数绑定与 2100 参数上限 |
| Oracle（ODBC） | 19.3 s（~4,957 行/s） | **20.3 s（~4,724 行/s）** | 保持单行参数化 `execute_batch` 500 行/批；实验性的 `INSERT ALL` 字面量批量反而显著变慢（263–430 s），已回退 |

> 说明：SQL Server/Oracle 的 ODBC 批量绑定吞吐仍低于 PG（~1.4 万行/s）。若需要 580 万行级全量到 SQL Server/Oracle，后续可评估原生批量通道（SQL Server Bulk Copy / Oracle 批接口）或按表并行搬运。
