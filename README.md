<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/logo/uvcat-logo-dark.svg">
    <img src="docs/logo/uvcat-logo.svg" width="320" alt="uvcat">
  </picture>
</p>

# uvcat

一个用 C++ 写的**本地多数据库管理服务**：HTTP JSON API + 可选的静态页面，覆盖同类桌面工具的日常操作
（连接、浏览、编辑、导入导出、备份还原、同步、计划任务），但**不做云同步、不做 AI、不做遥测、不主动联网**。

构建在 [libuvcpp](https://github.com/Antruly/libuvcpp) 之上：Web 层与数据库客户端都来自它，
uvcat 负责的是「数据库管理」这层语义 —— 连接注册表、元数据抽象、行编辑、备份格式、同步引擎、调度器。

- 许可证：**MIT**
- 状态：**0.1.x（开发中）**，API 还会变
- 后端：MySQL / MariaDB、PostgreSQL、SQLite、Redis、MongoDB、SQL Server（ODBC）、Oracle（ODBC / OCI）
- 仓库：<https://github.com/Antruly/uvcat>

---

## 与同类产品的差异

| 项 | uvcat | 多数同类桌面工具 |
|---|---|---|
| 形态 | 本地服务 + 浏览器 | 桌面客户端 |
| 接口 | 开放 JSON API，前端可替换 | 私有界面 |
| 授权 | MIT | 多为闭源 / 商业授权 |
| 云同步、遥测 | 不做 | 常见 |

## 它是什么，不是什么

| 是 | 不是 |
|---|---|
| 本地服务，默认只监听 `127.0.0.1` | 不是带账号体系的 Web 应用 |
| 一套统一的 JSON API，前端可任意替换 | 不绑定某个 UI 框架（自带页面只是参考实现） |
| 同步/导入导出/备份的**引擎** | 不做云同步、不做团队协作、不做审计合规 |
| 纯 C++（C++20），零 Python/Node 运行时依赖 | 不依赖 JVM |

## 特性

状态口径：✅ 有用例跑过并通过；🚧 已实现但缺用例（或仅部分后端）；📋 计划中。

| 能力 | 状态 |
|---|---|
| 连接管理（8 类后端，含运行时加载的 ODBC / OCI） | ✅ |
| SQL 执行、参数化查询、影响行数、耗时 | ✅ |
| 结果分页（5 后端原生写法，Oracle 11g 用 `ROWNUM`；69 项用例） | ✅ |
| 元数据：库/表/列/索引/外键/触发器/视图/例程/事件/DDL/字符集/序列/权限 | ✅ |
| 外键关系图（`/api/meta/relations`，ER 图数据：节点 + 边 + 真实行数） | ✅ |
| 用户 / 事件 / 服务器权限 / 改密删用户 / 传输 / 取消（`verify_admin.py`） | ✅ |
| 数据编辑：改单元格 / 删行 / 插入行（主键定位、无主键拒绝） | ；批量 `/api/edit/batch` 事务/preview | ✅ |
| 备份：自有格式、SQL 导出、`mysqldump`/`pg_dump`/`mongodump`、SQL Server `.bak` | ✅ |
| 还原 / 导入 / 导出统一持久任务（`/api/jobs/start`、`/api/jobs/upload` 立即返回 `job_id`；`/api/jobs` 列表按类型/状态/连接过滤并倒序，`/api/job?id=` 详情、`/api/job/{pause,resume,stop}`、`/api/job/delete` 删除终态任务记录（可同时删除 data-dir 内该任务的导出结果文件/临时上传文件；上传库源文件与服务器备份不随任务删除；运行中/暂停 409 `job_running`）、`/api/job/download?id=` 鉴权下载；覆盖 restore(uvb/dir/sql)、import(sql/csv/json/xml/txt/dbf)、export(result/table_sql/sql_dump)；实际进度 / 协作式暂停继续停止 / 不可暂停任务返回 `not_pausable`；记录落盘 `data-dir/jobs/` 最多保留 200 条，进程重启后未完成任务标记为 failed 并说明中断；同目标并发任务 409 `job_conflict`；API Key 按 allowed_connections/allowed_schemas、普通用户按记录归属过滤） | ✅ |
| 备份后台任务（`/api/backup/job/start` 立即返回 `job_id`，`/api/backup/jobs` / `GET /api/backup/job?id=` 查看持久化状态与实时进度；`/api/backup/job/{pause,resume,stop}` 支持真实暂停/继续/停止，原生工具按进程组 SIGSTOP/SIGCONT/SIGTERM→SIGKILL；`/api/backup/job/delete` 删除终态任务记录并删除其 zip/备份产物（运行中/暂停 409 `job_running`，产物被运行中还原引用 409 `backup_in_use`，路径仅限 data-dir 内）；`/api/backup/compress` 流式压缩 ZIP 带进度、可暂停/停止；任务落盘 `data-dir/backup_jobs/` 最多保留 50 条；`/api/backup/delete` 删除服务器备份文件（被运行中还原引用 409 `backup_in_use`）） | ✅ |
| 表级 SQL 导出（`/api/table/export_sql`：结构 / 结构+数据 / 仅数据，按 MySQL/PostgreSQL/Oracle/SQL Server/SQLite 方言生成，可选 DROP；预览每表 12 行、跳过二进制/LOB 列并截断大文本、总预算 512 KiB，下载为完整列与完整值） | ✅ |
| 还原：自有格式（dry-run、冲突检测）、官方工具还原 | ✅ |
| 备份格式 `.uvbak`：写、读、SHA1 校验（与 `.nb3` 同构，可被同类工具直接读取） | ✅ |
| 离线校验命令行 `uvcat-verify`（`--json` / `--deep`，不连服务） | ✅ |
| 导入：CSV / SQL / JSON（按块流式读，5 000 000 行 / 307 MB 峰值内存 37 MB；坏行跳过并报行号；`/api/import/status` 看进度、可取消；JSON 支持数组/NDJSON/文件流） | ✅ |
| 导出：CSV / JSON / SQL INSERT / XLSX / XML / TXT（自定义分隔符） | ✅ |
| DBF（dBase III）导入导出（`/api/export` format=dbf、`/api/import/dbf` data_base64/file/dry_run） | ✅ |
| 结构同步 / 数据同步 / 跨库传输（16 种后端组合） | ✅ |
| 会话级事务：begin / commit / rollback / autocommit 开关（5 个 SQL 后端） | ✅ |
| 定时任务调度（`/api/schedule/*`，持久化到 `schedules.json`；备份/查询/导出/导入/数据同步/结构同步/搬库；支持间隔/每周固定时间/指定日期时间、次数上限与执行次数统计） | ✅ |
| 任务运行历史（`/api/tasks/runs`，`task_runs.jsonl` 0600，`--task-history-size` 默认 500，游标翻页） | ✅ |
| 对象搜索（跨库按名找表/列） | ✅ |
| 查询历史（环形缓冲 + 落盘 `history.jsonl`，支持检索 / 游标翻页 / 一键回放） | ✅ |
| 连接配置保存 / 导入导出（`connections.json` 0600，永不回明文口令；导出默认不带口令，导入 merge/skip/replace） | ✅ |
| 收藏夹（`/api/favorites`，`favorites.json`，0600，只存连接参数不存口令） | ✅ |
| 连接/查询超时（`--connect-timeout` / `--query-timeout`，`timeout_ms` 覆盖） | ✅ |
| 表空间 / 分区浏览（MySQL / PG / Oracle / SQL Server，其余按能力位返回 `unsupported`） | ✅ |
| 慢查询 Top-N（`/api/admin/slow_queries`、`/api/admin/{processes,kill_process}`：MySQL `performance_schema` / PG `pg_stat_statements`，其余 `unsupported`） | ✅ |
| 服务器进程列表 / 结束会话（`/api/admin/processes`、`/api/admin/kill_process`：MySQL `PROCESSLIST`、PG `pg_stat_activity`、SQL Server `dm_exec_sessions`、Oracle `v$session`） | ✅ |
| 服务器变量 / 状态（`/api/admin/variables`、`/api/admin/status`、`/api/admin/set_variable`，四 SQL 后端） | ✅ |
| SQL 美化（`/api/format/sql`，方言感知；字符串与注释原文不改） | ✅ |
| 数据剖析（`/api/profile/table`：逐列 NULL/空串/去重/唯一/最值/Top-N 分布，五 SQL 后端） | ✅ |
| 数据字典导出（`/api/dictionary`：Markdown / HTML，表/列/索引/外键/视图/存储过程/触发器） | ✅ |
| 数据字典 JSON / CSV 格式（`/api/dictionary` format=json/csv，output_file 0600） | ✅ |
| MongoDB count / distinct（`/api/mongo/count`、`/api/mongo/distinct`） | ✅ |
| 数据脱敏（`/api/mask/table`：替换/方差/哈希/置空/乱序/查找映射，dry_run 预览，事务/继续-on-error） | ✅ |
| 脱敏传输（`/api/mask/transfer`：读源表脱敏后批量写目标表，支持跨库/跨后端、truncate/dry_run/continue_on_error） | ✅ |
| 整库脱敏（`/api/mask/database`：自动识别敏感列、跨表一致格式保持假名化、JSON/日志内嵌字段脱敏，时间列默认不动） | ✅ |
| 脱敏模板 / 隐私模式 / 本地 RBAC（`/api/mask/templates*` 扫描/修改/保存/激活，`/api/privacy` 开关，`/api/security/*` 用户/自定义角色/权限/密码登录，`/api/auth/*` 登录登出；强制脱敏只读角色、真实数据权限、DDL 细分权限 data/edit+ddl:create|alter|drop|maintenance；导出/备份支持脱敏） | ✅ |
| MCP AI 接口 / API Key / 审批 / 审计回放 / Skills / 危险命令拦截（`/mcp` JSON-RPC：tools/list、query、request_approval、resources/read 技能；`/api/api-keys*` 独立 API Key 权限/连接/Schema 范围/过期/轮换；`/api/approvals*` 申请-审核-执行；`/api/audit*` 审计查询与回放；`/api/logs*` 日志查询/错误日志/异常日志与保留期设置；`/api/skills*` 官方技能下载安装启用；DROP DATABASE/无 WHERE DELETE·UPDATE/TRUNCATE/系统设置可配置拦截） | ✅ |
| SQL 代码片段库（`/api/snippets`：39 条内置模板 + 自定义片段，`snippets.json` 0600，可按类型/标签/关键字过滤） | ✅ |
| 数据生成（`/api/generate/table`：25+ 生成器、自动按列/类型推断、dry_run/seed/事务/批量写入） | ✅ |
| Profile 持久化（`/api/profiles` 保存脱敏/生成配置，`profile` 字段复用，`profiles.json` 0600） | ✅ |
| 服务器监控增强（`/api/admin/locks` 锁/事务视图、`/api/admin/monitor` 指标快照、`/api/admin/monitor/history` 采样历史） | ✅ |
| 终端命令窗口（`POST /api/terminal/exec`：本机 shell 真实执行，分别返回 stdout/stderr/退出码/耗时；认证开启时仅管理员或具 `terminal.execute` 权限可用，命令截断写入审计，超时终止进程组） | ✅ |
| 资源清理中心（系统模块「资源清理」；`GET /api/storage/summary` 数据目录/磁盘/文件分类总览，`GET /api/storage/files` 递归列出 `data_dir` 全部文件并支持关键词/类别/大小/保留天数/排序/分页，`POST /api/storage/delete` 单/批量删除，`POST /api/storage/cleanup` 按类别/保留天数/路径清理与 `dry_run` 预览；独立权限 `system:storage`，默认仅 admin/local，可在用户角色中按角色或用户授予/撤销；不跟随符号链接、realpath 限制在 data_dir 内、删除仅删链接本身；运行中/暂停任务占用的文件返回 409 软锁；删除同步 `/api/jobs`、`/api/backup/list`、`/api/uploads`、`/api/logs`、`/api/audit`） | ✅ |
| 表维护（`/api/maintenance`：ANALYZE / CHECK / OPTIMIZE / REPAIR / VACUUM / REINDEX，按方言映射） | ✅ |
| 存储过程 / 函数调用与 Debugger 能力探测（`/api/routine/execute` 参数化 CALL/SELECT，`/api/debug/capabilities` 探测 DBMS_DEBUG / pldbgapi） | ✅ |
| 数据同步 / 传输 WHERE 过滤（`/api/sync/data` 与 `/api/transfer` 的 `where` 选项） | ✅ |
| 数据同步 / 传输列映射（`/api/sync/data` 与 `/api/transfer` 的 `column_map` 源列→目标列映射） | ✅ |
| 智能同步（`/api/sync/smart`：结构+数据自动同步、完成后二次差异比对；本机 CPU/内存/IO 与远端单行延迟自适应降速/暂停/并发，批大小自适应） | ✅ |
| 综合性能基准（`verify_perf.py`：查询/分页/并发/导入导出/智能同步；与 `verify_sync_perf.py` 互补） | ✅ |
| 真实环境模拟验收（`verify_realistic_env.py`：MySQL 6 表 11,301 行业务库、CPU 高负载/慢目标触发器/并发业务负载、整库脱敏跨表一致、隐私/RBAC/MCP/审批/审计/危险拦截） | ✅ |
| 跨数据库传输模板（`/api/transfer/template` 预览表映射/字段自动映射/跨方言 DDL/脱敏规则，`/api/transfer/apply` 按模板建表+流式搬运+COUNT 校验；支持 MySQL/MariaDB/PG/SQLite/SQL Server/Oracle） | ✅ |
| 跨数据库互传全矩阵（`verify_transfer_cross_matrix.py`：6 引擎 × 有向 30 组全部通过：传输/同步/脱敏传输） | ✅ |
| 传输后台任务（`async:true` + `job_id`、`GET /api/transfer/status` 进度、`POST /api/transfer/cancel` 取消、`POST /api/transfer/resume` 断点续传；checkpoint 落盘 `data-dir/transfer_jobs/`，支持服务重启后继续） | ✅ |
| 传输模板库与定时任务（`/api/transfer/templates*` CRUD 落盘 `transfer_templates.json` 0600；`/api/transfer/template` `save_as`；`/api/transfer/apply` `template_name`；`schedule kind=transfer_template`） | ✅ |
| 传输冲突策略与内容校验（`conflict=insert|skip|upsert|replace`，统计 `rows_inserted/rows_updated/rows_skipped`；`verify_content=true` 抽样逐列比对 `content_verified/content_rows_checked/content_mismatches`） | ✅ |
| 大表流式同步（`/api/sync/data` 默认 `streaming:true` 单列主键 keyset 分块比对/应用、脚本 4MB 截断；智能同步与二次比对自动流式；`DataSyncOptions` 提供进度/取消/批次回调） | ✅ |
| ODBC 取消查询/查询超时（SQL Server `@@SPID` + `KILL` 自动重连；Oracle `ALTER SYSTEM CANCEL SQL`，普通用户如实 `unsupported`） | ✅ |
| 大库跨引擎传输（`verify_detection_transfer.py`：本机 580 万行 MySQL `detection` 库→PG/SQL Server/Oracle，流式分批、可选脱敏） | ✅ |
| 集群管理 / 主备管理（uvdbproxy 代理：镜像/分布式切片、多主多备、拓扑监控） | 📋 商业授权版规划，社区版不提供（见 `docs/CLUSTER.md`） |
| 数据库 / Schema 级对象删除（`/api/object/op kind=database op=drop`，MySQL/PG/SQL Server） | ✅ |
| 同步性能优化与基准（哈希索引 + prepared 批量写入 + 多行 INSERT 聚合；见 `verify_sync_perf` 与 `docs/PERFORMANCE.md`） | ✅ |
| BI 图表 / 仪表板（`/api/bi/charts`、`/api/bi/dashboards` CRUD 与 `/api/bi/query` 结构化/ SQL 图表查询） | ✅ |
| 数据模型工作区（`/api/models` 保存/列表、`reverse` DB→模型、`forward` 模型→DDL 预览/执行） | ✅ |
| JSON 导入（`/api/import/json`：对象数组/NDJSON/流式文件，dry_run/strict/async/进度） | ✅ |
| 二进制单元格（`/api/cell/blob` 下载 base64/raw/hex、`/api/edit/blob` base64 写入/置空，五 SQL 后端） | ✅ |
| 外键 / 约束设计器（`/api/alter/table` 增删外键、主键、UNIQUE、CHECK；重复值预检与约束生效校验） | ✅ |
| 表 / 列注释修改（`/api/alter/table` plan 的 `table_comment` / `column_comments`，五 SQL 方言，SQLite UNSUPPORTED） | ✅ |
| 对象定义编辑（`/api/alter/{view,routine,trigger,event}`：视图/例程/触发器改定义，事件启停与调度修改，支持 preview） | ✅ |
| SQL 自动补全（`/api/complete`：表/视图/列/别名点号/schema 点号/例程/关键字补全，前缀过滤与 limit 截断） | ✅ |
| Redis 结构化 Key 管理（`/api/redis/keys` SCAN/TYPE/TTL、`/api/redis/key` 按类型读取、`/api/redis/key/write` 写入/INCR/DECR/XADD/XDEL/过期/重命名/删除） | ✅ |
| MongoDB 文档 CRUD 与集合/索引管理（`/api/mongo/{find,insert,update,delete,collection,index}`、`collections`/`indexes`） | ✅ |
| MongoDB 聚合管道（`/api/mongo/aggregate`：pipeline/$match/$group/$sort/$project/$limit/$unwind/$out） | ✅ |
| Redis Pub/Sub（`/api/redis/{publish,subscribe,channels}`、`/api/query/build`：发布、有界窗口订阅频道/模式、活跃频道列表） | ✅ |
| 查询构建器（`/api/query/build`：表/列/聚合/JOIN/WHERE/HAVING/GROUP BY/ORDER BY，五方言 SELECT，可 execute） | ✅ |
| SSH 隧道（复用系统 `ssh` 子进程，免密钥登录；`verify_ssh` 36 项，含断开检测与参数白名单） | ✅ |
| HTTP CONNECT / SOCKS5 代理隧道（`proxy` 连接参数，Basic / 用户名口令认证，本地端口转发，`verify_proxy` 18 项） | ✅ |
| 断线重连（`POST /api/reconnect` 通用重建会话；`auto_reconnect` 查询前探活自动重连，已持久化到连接配置） | ✅ |
| Snowflake | ❌ 不做（云端，`make_session` 返回 nullptr） |

完整清单与每条的实现位置、验收脚本见 [`docs/GAPS.md`](docs/GAPS.md) 与 [`docs/COVERAGE.md`](docs/COVERAGE.md)。

## 下载与安装（v0.2.1）

发布产物位于 `dist/`（本地构建，`sha256sums.txt` / `sha256sums-windows.txt` 提供校验值）：

| 平台 | 产物 | 说明 |
| --- | --- | --- |
| Linux x86_64 | `uvcat-0.2.1-linux-x86_64.tar.gz` | 便携包：`bin/uvcat-run` 启动，自带 `lib/` 与 MySQL 客户端插件 |
| Debian / Ubuntu | `uvcat_0.2.1_amd64.deb` | 安装到 `/opt/uvcat`，提供 `/usr/bin/uvcat` 与 systemd 单元 `/etc/systemd/system/uvcat.service`（默认不启用） |
| RHEL / Fedora | `uvcat-0.2.1-1.x86_64.rpm` | 布局同上 |
| Windows x64 | `uvcat-0.2.1-windows-x64-setup.exe` | Inno Setup 安装向导，默认安装到 `%LOCALAPPDATA%\uvcat`，普通用户无需管理员权限；自带完整运行时 DLL 与 MySQL（libmariadb.dll）/ PostgreSQL（libpq.dll 及其依赖）客户端库 |
| Windows x64 | `uvcat-0.2.1-windows-x64.zip` | 绿色版，解压后运行 `uvcat-run.bat`；自带完整运行时 DLL 与 MySQL / PostgreSQL 客户端库 |
| Windows x64（Win7 SP1+） | `uvcat-0.2.1-windows-x64-win7-setup.exe` | Windows 7 SP1 x64 安装向导（GCC 8.1 / Win7 floor，Inno Setup 6.2.2），自带 `libuvcpp.dll`、`libuv.dll`、`libwinpthread-1.dll` 以及 MySQL / PostgreSQL 客户端库 |
| Windows x64（Win7 SP1+） | `uvcat-0.2.1-windows-x64-win7.zip` | 绿色版，解压后运行 `uvcat-run.bat`，适用于 Windows 7 SP1 x64 及以上 |

Linux 快速安装：

```bash
# 便携包
tar -xzf uvcat-0.2.1-linux-x86_64.tar.gz -C /opt/uvcat
/opt/uvcat/bin/uvcat-run --port 8730 --bind 127.0.0.1

# Debian / Ubuntu
sudo apt install ./uvcat_0.2.1_amd64.deb
# RHEL / Fedora
sudo dnf install ./uvcat-0.2.1-1.x86_64.rpm

# systemd（安装后手动启用）
sudo systemctl daemon-reload && sudo systemctl enable --now uvcat
```

Windows 运行安装包后按向导完成安装，默认监听 `127.0.0.1:8730`，打开 <http://127.0.0.1:8730/> 即可使用本机 local 登录。安装向导「服务选项」中提供「安装为 Windows 服务（开机自动启动，需要管理员权限）」勾选项：勾选后安装程序会通过 UAC 提权把 `uvcat.exe` 注册为自动启动的 Windows 服务（异常退出 5 秒后自动恢复，数据目录 `%ProgramData%\uvcat`，服务日志 `%ProgramData%\uvcat\service.log`），安装完成即可访问上述地址；不勾选则保持现有的控制台 / 绿色启动方式。Windows 7 SP1 及以上老机器请下载 `windows-x64-win7` 变体（基于 MinGW-w64 GCC 8.1 与 libuvcpp 1.16.0 Win7 构建，不依赖 UCRT）；该变体内置 SQLite 与 Redis，MySQL/MariaDB 与 PostgreSQL 客户端库随包分发（`libmariadb.dll`、`libpq.dll` 及依赖 DLL），ODBC、MongoDB、Oracle 后端编译在内但客户端库运行时从系统安装目录加载（未安装时错误信息会给出环境变量与官网下载地址），不含 Brotli、HTTP/2、HTTP/3/QUIC、C API、ORM、WSDL/SOAP、yyjson、内存池。普通 Windows x64 包基于 libuvcpp 1.16.0 mingw-x64（Windows 10 及以上自带 UCRT，包含上述全部模块）。两个变体均已随包附带完整非系统运行时 DLL。
Windows 版暂不支持终端命令、SSH/代理隧道、外部工具官方格式备份与设置页重启自切换（服务模式下该接口返回明确的 unsupported），详见 [`packaging/README.md`](packaging/README.md) 与包内 `WINDOWS-NOTES.txt`。
Linux / Windows 的可复现打包脚本、服务配置、卸载方式与已知限制见 [`packaging/README.md`](packaging/README.md)。

## 快速开始

依赖：CMake ≥ 3.20、C++20 编译器、libuvcpp（DB + Web 模块）、zlib；各数据库的客户端库按需装。

```bash
# 1) 先装 libuvcpp（或用官方 release），记下前缀
git clone https://github.com/Antruly/libuvcpp.git
cmake -S libuvcpp -B libuvcpp/build \
      -DUVCPP_ENABLE_DB=ON -DUVCPP_BUILD_WEB=ON -DUVCPP_BUILD_WEBAPP=ON \
      -DUVCPP_ENABLE_DB_MYSQL=ON -DUVCPP_ENABLE_DB_PGSQL=ON \
      -DUVCPP_ENABLE_DB_SQLITE=ON \
      -DCMAKE_INSTALL_PREFIX=$HOME/.local/opt/libuvcpp
cmake --build libuvcpp/build -j && cmake --install libuvcpp/build

# 2) 编 uvcat
cmake -S . -B build -DUVCPP_ROOT=$HOME/.local/opt/libuvcpp
cmake --build build -j

# 3) 跑（运行数据默认放 ~/.local/share/uvcat，可用 --data-dir 改）
./build/uvcat --port 8730 --web-root web
```

打开 <http://127.0.0.1:8730/>，或者直接用 API：

```bash
curl -s -X POST http://127.0.0.1:8730/api/connect \
  -H 'Content-Type: application/json' \
  -d '{"kind":"mysql","host":"127.0.0.1","port":3306,"user":"dev","password":"<db-password>","database":"test"}'

curl -s -X POST http://127.0.0.1:8730/api/query \
  -H 'Content-Type: application/json' \
  -d '{"connection_id":"c1","sql":"SELECT * FROM users WHERE id = ?","params":["1"]}'
```

## 数据目录

运行数据（`connections.json`、`favorites.json`、`history.jsonl`、`schedules.json`、备份产物）默认放在
`~/.local/share/uvcat`（无 `HOME` 时退回 `./data`），用 `--data-dir` 可改。

改名前的旧版本会把数据放在同一位置下的旧目录：启动时若该目录存在且含上述文件，
会打印一行迁移提示（含完整路径），但**不会自动搬迁**。要沿用旧数据，按提示把旧目录
传给 `--data-dir`。

## 备份格式

备份产物是 **`.uvbak`** 文件：tar + gzip + JSON 归档，带 SHA1 校验，可被同类桌面工具直接读取。
`.uvbak` 与 `.nb3` 同构（类似 war 与 zip），`.nb3` 只是兼容的协议名；
读取只按内容判断，两种扩展名都接受，还原既支持本工具产出的文件，也支持现成的 `.nb3`。

### 离线校验 `uvcat-verify`

`uvcat-verify` 是不连服务、不联网的命令行工具，适合在归档服务器或 CI 里验备份：

```bash
./build/uvcat-verify backup.uvbak                # 一行结论，退出码 0/1/2
./build/uvcat-verify backup.nb3 --json         # 机器可读结果
./build/uvcat-verify backup.uvbak --json --deep  # 再逐对象、逐数据分片校验 SHA1
```

- 默认校验 tar 结构（含头部校验和与结束块）、每个 `.gz` 成员的 gzip 完整性、
  以及 manifest 记录的元数据 SHA1；
- `--deep` 额外校验每一段数据的 SHA1，并解开确认内容是 `VALUES` 元组；
- 格式按内容判断：`.nb3` 只用于在 JSON 里标注 `"compat":"nb3"`，`format` 恒为 `uvb`；
- 退出码 `0` 全过、`1` 有不一致（错误串写明第几个对象、第几段数据）、
  `2` 用法错误或文件打不开。

## 后端

| 后端 | 接入方式 | 客户端库 |
|---|---|---|
| MySQL / MariaDB | 原生 | `libmariadb` / `libmysqlclient` |
| PostgreSQL | 原生 | `libpq` |
| SQLite | 原生（可内嵌） | `libsqlite3` |
| Redis | RESP 协议 | 无 |
| MongoDB | 原生 | `libmongoc` |
| SQL Server | ODBC（驱动 `FreeTDS` 或微软驱动） | 驱动管理器 + 驱动 |
| Oracle | ODBC 或 **OCI**（运行时 `dlopen`） | Instant Client（用户自备） |

**Oracle 的说明**：uvcat 与 libuvcpp **不打包、不附带、不下载**任何 Oracle 二进制。
OCI 后端在运行时 `dlopen` 本机的 `libclntsh`，没装时该后端返回 `NO_DRIVER`，其它后端照常工作。

## API

所有接口都是 JSON，成功 `{"ok":true,...}`，失败 `{"ok":false,"error":"..."}`。分十一组：

- 连接：`/api/connect`、`/api/disconnect`、`/api/ping`、`/api/backends`、`/api/connections*`（含 `/export`、`/import`）、`/api/favorites`
- 查询：`/api/query`、`/api/query/page`、`/api/cancel`、`/api/explain`
- 元数据：`/api/meta/{schemas,tables,columns,indexes,foreign_keys,relations,triggers,views,routines,events,ddl,users,privileges,grant,charsets,sequences,server_privileges,user_details,tablespaces,partitions}`
- 编辑：`/api/edit/{locator,update_cell,delete_row,insert_row}`、`/api/alter/table`（含 `/preview`）
- 事务：`/api/tx/{begin,commit,rollback,autocommit,status}`
- 导入导出：`/api/export`（CSV / JSON / SQL）、`/api/export/xlsx`、`/api/import/{csv,sql,json}`、`/api/import/{status,cancel}`
- 备份还原：`/api/backup/{schema,dump_sql,native}`、`/api/backup/restore`、`/api/backup/uvb/*`（`/nb3/*` 为兼容别名）
- 已上传文件（还原前先上传）：`POST /api/uploads/upload?filename=<文件名>`（流式收到 `<data-dir>/uploads/<id>__<安全文件名>`，仅接受 `.sql`，只保存不创建还原任务；默认单文件上限 4 GiB，可用环境变量 `UVCAT_UPLOAD_MAX_BYTES` 调整；返回 `{ok:true,upload:{id,name,file_name,size,created_at,kind,format,owner,in_use}}`）、`GET /api/uploads`（按上传时间倒序列出当前主体可见的已上传文件，支持 `kind=sql` 过滤；管理员可见全部，普通用户/API Key 仅见自己上传的文件）、`POST /api/uploads/delete`（body `{id}`；被运行中/暂停的还原任务引用时返回 409 `upload_in_use`，删除文件不影响历史还原任务记录）。从已上传文件启动还原：`POST /api/jobs/start` 传 `kind:"restore", subtype:"sql", connection_id, target_schema, upload_id, dry_run?, overwrite?`，服务端校验文件存在/权限/连接与 Schema 后直接读取服务器端文件执行持久化任务（支持进度/暂停/继续/停止/落盘记录）
- 任务记录删除：`POST /api/job/delete`（body `{id?, job_id?, delete_file?}`，也接受 query `id`；仅终态 done/failed/cancelled 可删，运行中/暂停返回 409 `job_running`；权限/归属与 `GET /api/job` 相同，不可见返回 404；`delete_file` 默认 true：导出任务同时删除 `data-dir/exports` 或 `data-dir/backups` 内的结果文件，旧 `/api/jobs/upload` 位于 data-dir 内的临时文件会清理；上传库 `upload_id` 源文件与服务器备份不随任务删除；删除后 `/api/jobs`、`/api/job?id=`、`/api/job/download?id=` 均不再返回该记录/文件）、`POST /api/backup/job/delete`（body `{id?, job_id?, delete_file?}`，旧备份/压缩任务专用；仅终态可删，运行中/暂停 409 `job_running`；默认同时删除该任务生成的 zip/备份产物，产物被运行中还原任务引用返回 409 `backup_in_use`，路径仅限 data-dir 内；`POST /api/backup/delete` 删除服务器备份文件同样在运行中还原引用时返回 409 `backup_in_use`）
- 备份任务：`POST /api/backup/job/start`（`kind`: `uvb` / `native` / `both` / `sql` / `compress`，入参含 `connection_id`、`schema`、`scope`、`tables`、`max_rows_per_table`、`output_path`/`native_output`、`format`、`extra_opts`、`dump_tool`、`masked`/`mask_template`；立即返回 `{ok:true,job_id,job}`）、`GET /api/backup/jobs`、`GET /api/backup/job?id=<id>`、`POST /api/backup/job/{pause,resume,stop}`（body `{id}` 或 `{job_id}`，已结束任务返回 `already_finished`）、`POST /api/backup/compress`（body `{rel}` 或 `{path}`，仅允许备份/导出目录内文件；返回 `{ok:true,job_id,job}`）。进度统一放在任务的 `progress` 对象：`percent`(0–100 或 -1)、`phase`、`processed_bytes`、`total_bytes`、`tables_done`、`tables_total`、`rows_done`、`rows_total`、`message`
- 同步/传输：`/api/sync/{structure,data,smart}`、`/api/transfer`、`/api/transfer/{template,apply,templates,status,cancel,resume,jobs}`
- 对象与用户：`/api/create/:kind`、`/api/object/op`、`/api/user/alter`
- 运维：`/api/schedule/*`、`/api/tasks/runs*`、`/api/search`、`/api/quick_search`、`/api/health`、`/api/history*`、`/api/admin/slow_queries`、`/api/profile/table`、`/api/dictionary`、`/api/mask/table`、`/api/mask/transfer`、`/api/mask/database`、`/api/mask/templates*`、`/api/privacy`、`/api/security/*`、`/api/auth/*`、`/api/server/*`（服务监听设置、访问白名单/黑名单与重启）、`/api/storage/*`（资源清理：`summary` / `files` / `delete` / `cleanup`，需独立权限 `system:storage`）、`/api/api-keys*`、`/api/approvals*`、`/api/audit*`、`/api/logs*`、`/api/skills*`、`/mcp`、`/api/snippets*`、`/api/generate/table`、`/api/mongo/aggregate`、`/api/redis/{publish,subscribe,channels}`

### 资源清理中心（`/api/storage/*`）

- 权限：独立可配置权限 `system:storage`（粗粒度 key，加入 RBAC `valid_permission`）。默认仅内置 `admin` 角色与本地 `local` 超级管理员拥有；其他内置角色与自定义角色默认不含，持有 `security:manage` 也不会自动获得。旧版 `security.json`（version < 2）中缺少该权限的 admin 角色在加载时自动补齐并写回 version=2。可在「用户角色」界面按角色授予/撤销，或按用户自定义权限授予/撤销；未登录返回 401，无权限返回 403。API Key 按权限体系判断，默认权限不含 `system:storage` 因而被拒绝（显式授予后按该权限放行）。
- `GET /api/storage/summary`：返回 `data_dir` 绝对路径、磁盘总量/已用/可用（`disk_total` / `disk_used` / `disk_free` / `disk_available` 及 `disk` 对象）、扫描文件总数/总字节、`locked_files` / `locked_bytes`、`categories`（`backup` / `upload` / `export` / `job` / `log` / `cache` / `data` 各类 files/bytes）、`truncated`（扫描上限 50,000 文件）与 `errors`（权限失败等跳过的目录）。
- `GET /api/storage/files`：查询参数 `q`（相对路径/文件名关键词，不区分大小写）、`category`、`min_size`、`max_size`、`older_than_days`、`sort=path|size_desc|size_asc|mtime_desc|mtime_asc`、`limit`（默认 200，最大 2000）、`offset`。返回 `files[]`（`path`、`name`、`size`、`mtime`、`mtime_ms`、`category`、`locked`、`lock_reason`、`protected:false`、`is_symlink`、`type`）、`total`（过滤后总数）、`total_files`/`total_bytes`（全部扫描结果）、`filtered_bytes`、`categories`、`truncated`、`errors`。递归扫描包含隐藏文件、备份、上传、导出、任务记录、日志、缓存与配置数据；不跟随符号链接目录，符号链接本身作为条目列出。
- `POST /api/storage/delete`：body `{paths:[相对路径...]}`（也支持单个 `path`，可选 `dry_run`）。拒绝绝对路径、`..`/`.`/空路径段、控制字符、空路径、目录与越出 `data_dir` 的 realpath；符号链接只删除链接本身（指向数据目录外的符号链接按越界拒绝，绝不删除目标文件）。被运行中/暂停的统一任务（`jobs/`）、旧备份/压缩任务（`backup_jobs/`）、传输任务（`transfer_jobs/`）引用的文件或上传文件元数据 `in_use` 标记的文件返回 `locked` 失败项（409 当全部锁定）；响应 `{ok, deleted:[{path,size,...}], failed:[{path,code,error}], freed_bytes, count, dry_run}`，部分失败返回 HTTP 207 且 `ok:false`。删除后同步清理内存索引与相关接口列表（`/api/backup/list`、`/api/uploads`、`/api/jobs`、`/api/backup/jobs`、`/api/logs`、`/api/audit`、`/api/history`、`/api/tasks/runs`）；日志/审计/历史文件可删除，后续写入会重建。
- `POST /api/storage/cleanup`：body `{category?, older_than_days?|keep_days?, paths?, q?, min_size?, max_size?, dry_run?}`；按类别与/或保留天数（`mtime < now - days*86400`）或显式路径清理；`dry_run:true` 只返回将删除列表（`deleted`）、释放字节与不可删除项（`failed`），不落盘。实际清理写审计日志 `storage_delete` / `storage_cleanup`（删除 `audit.jsonl` 本身时跳过写回）。

### 定时任务调度（`/api/schedule/*`）

`GET /api/schedule/list` 返回任务列表，除原有 `id/name/kind/connection/schema/out_dir/interval_sec/enabled/last_run/last_status/last_error`
外，还返回结构化调度字段：

| 字段 | 说明 |
|---|---|
| `mode` | `interval`（间隔）/ `weekly`（每周固定时间）/ `date`（指定日历日期时间） |
| `interval_value` / `interval_unit` | 间隔数值与单位（`second` / `minute` / `hour` / `day`，也接受 `s/m/h/d` 等别名）；秒级最小 1 秒，不再受旧 `interval_sec >= 60` 限制 |
| `weekdays` | 每周模式选中的星期数组，`1`=周一 … `7`=周日 |
| `time` | `HH:MM:SS`，按**服务器本地时区**解释 |
| `date` | `YYYY-MM-DD`，按**服务器本地时区**解释 |
| `max_runs` | 次数上限，`0` = 无限循环；指定日期模式固定为 `1` |
| `runs_done` | 已执行的定时触发次数（成功/失败都计一次；`/api/schedule/run_now` 手动执行**不消耗**计划次数） |
| `remaining_runs` | 剩余次数（`max_runs=0` 时为 `null`） |
| `completed` | 是否已达到次数上限 / 一次性任务已执行 |
| `next_run` | 下一次定时触发的 UTC ISO8601（`Z`）时间；已完成、停用或无下一次时为 `null` |

`POST /api/schedule/add` 入参支持：
- 旧请求：只给 `interval_sec`（仍要求 `>= 60`，按秒周期循环），兼容既有任务与脚本；
- 新结构化请求：`mode=interval` 配 `interval_value` + `interval_unit` + `max_runs`（`0` 循环 / `N` 执行 N 次 / `1` 仅一次）；
  `mode=weekly` 配 `weekdays`（非空，`1..7`）+ `time` + `max_runs`；`mode=date` 配 `date` + `time`
  （过去时间返回 400，默认且最多执行一次）。
- 校验：模式必填项、非法单位/星期/时间、过去日期、次数小于 0 均返回 400；`next_due` 持久化到
  `schedules.json`，重启后继续生效；到点执行复用现有 `execute()`（schema/native/dump_sql 等）。

逐条参数与返回见 [`docs/`](docs/)。

## 安全

- 默认只监听 `127.0.0.1`；`--allow-remote` 会把整台数据库暴露给能访问该端口的人。
- **没有身份认证**：这是本地工具，别把它放到公网。
- 细粒度 RBAC 权限：`data:real` / `data:edit` / `ddl:create|alter|drop|maintenance` / `mask:manage` / `security:manage` / `approval:request` / `terminal.execute` / `system:storage`（资源清理，默认仅 `admin` 与 `local`）。`system:storage` 是独立权限，不从 `security:manage` 推导，可在「用户角色」界面配置。
- 连接口令只在内存或 `<data-dir>/connections.json`（0600）里；响应体永不返回明文口令。
- 所有写操作走参数化，不做字符串拼接。
- Oracle 客户端库由用户自行安装，本仓库与发布产物都不含任何 Oracle 二进制。

## 测试

```bash
./scripts/run-all-tests.sh      # 全量：自动纳入 scripts/verify_*.py 全部套件
./scripts/run-ci-tests.sh       # CI 子集（MySQL/PG/SQLite/Redis + 核心功能 + 前端 E2E）
./build/uvcat-verify file.uvbak   # 单独验一个备份，无需服务
python3 tests/tools/check_routes_docs.py   # README 的 API 清单与源码路由一致
```

测试统一由 `scripts/lib/uvcat_test_env.py` 夹具启动随机端口临时实例 + 临时
data-dir（旧脚本经认证注入代理使用 `UVCAT_API`），不依赖手工启动 8730。
每个套件打印 `PASS n FAIL m`，末尾汇总实际套件数与 `PASS/FAIL/SKIP`；`FAIL`
非零即失败。缺容器/依赖的套件按能力位或显式 SKIP 跳过并计数，**跳过不是通过**。
完整用法（单个脚本、临时实例、凭据夹具、`UVCAT_TEST_KEEP`、前端 E2E）见
[`docs/TESTING.md`](docs/TESTING.md)。

## 参与

见 [`CONTRIBUTING.md`](CONTRIBUTING.md)。提交前请确保 `./scripts/run-ci-tests.sh` 全绿，
新增路径要配验收用例并加进套件列表。

## 许可证

MIT，见 [`LICENSE`](LICENSE)。
