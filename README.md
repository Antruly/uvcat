<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/logo/uvcat-logo-dark.svg">
    <img src="docs/logo/uvcat-logo.svg" width="320" alt="uvcat">
  </picture>
</p>

# uvcat

一个用 C++ 写的**本地多数据库管理服务**：HTTP JSON API + 可选的静态页面，对标 同类桌面工具的日常操作能力
（连接、浏览、编辑、导入导出、备份还原、同步、计划任务），但**不做云同步、不做 AI、不做遥测、不主动联网**。

构建在 [libuvcpp](https://github.com/Antruly/libuvcpp) 之上：Web 层与数据库客户端都来自它，
uvcat 负责的是「数据库管理」这层语义 —— 连接注册表、元数据抽象、行编辑、备份格式、同步引擎、调度器。

- 许可证：**MIT**
- 状态：**0.1.x（开发中）**，API 还会变
- 后端：MySQL / MariaDB、PostgreSQL、SQLite、Redis、MongoDB、SQL Server（ODBC）、Oracle（ODBC / OCI）

---

## 它是什么，不是什么

| 是 | 不是 |
|---|---|
| 本地服务，默认只监听 `127.0.0.1` | 不是带账号体系的 Web 应用 |
| 一套统一的 JSON API，前端可任意替换 | 不绑定某个 UI 框架（自带页面只是参考实现） |
| 同步/导入导出/备份的**引擎** | 不做云同步、不做团队协作、不做审计合规 |
| 纯 C++（C++20），零 Python/Node 运行时依赖 | 不依赖 JVM |

## 特性

| 能力 | 状态 |
|---|---|
| 连接管理（8 类后端，含运行时加载的 ODBC / OCI） | ✅ |
| SQL 执行、参数化查询、影响行数、耗时 | ✅ |
| 结果分页（5 后端原生写法，Oracle 11g 用 `ROWNUM`） | ✅ |
| 元数据：库/表/列/索引/外键/触发器/视图/例程/事件/DDL/字符集/序列/权限 | ✅ |
| 数据编辑：改单元格 / 删行 / 插入行（主键定位、无主键拒绝） | ✅ |
| 备份：自有格式、SQL 导出、`mysqldump`/`pg_dump`/`mongodump`、SQL Server `.bak` | ✅ |
| 还原：自有格式（dry-run、冲突检测）、官方工具还原 | ✅ |
| **备份格式 `.uvb`**：写、读、SHA1 校验（协议兼容 `.nb3`，可被同类工具直接读取） | ✅ |
| 导入：CSV / SQL（分批提交、坏行跳过并报行号） | ✅ |
| 导出：CSV / JSON / SQL INSERT | ✅ |
| 结构同步 / 数据同步 / 跨库传输（16 种后端组合） | ✅ |
| 会话级事务：begin / commit / rollback / autocommit 开关 | ✅ |
| 定时备份调度（`/api/schedule/*`，持久化到 `schedules.json`） | ✅ |
| 对象搜索（跨库按名找表/列） | ✅ |
| 查询历史（环形缓冲 + 落盘） | 🚧 |
| 连接配置保存（`connections.json`，0600，永不回明文口令） | ✅ |
| SSH 隧道 | 📋 |
| 连接/查询超时 | 📋 |
| 表空间 / 分区浏览 | 📋 |

完整清单与每条的实现位置、验收脚本见 [`docs/GAPS.md`](docs/GAPS.md) 与 [`docs/COVERAGE.md`](docs/COVERAGE.md)。

## 快速开始

依赖：CMake ≥ 3.20、C++20 编译器、libuvcpp（DB + Web 模块）、zlib；各数据库的客户端库按需装。

```bash
# 1) 先装 libuvcpp（或用官方 release），记下前缀
git clone https://github.com/Antruly/libuvcpp.git
cmake -S libuvcpp -B libuvcpp/build \
      -DUVCPP_ENABLE_DB=ON -DUVCPP_BUILD_WEB=ON -DUVCPP_BUILD_WEBAPP=ON \
      -DUVCPP_ENABLE_DB_MYSQL=ON -DUVCPP_ENABLE_DB_PGSQL=ON -DUVCPP_ENABLE_DB_SQLITE=ON \
      -DCMAKE_INSTALL_PREFIX=$HOME/.local/opt/libuvcpp
cmake --build libuvcpp/build -j && cmake --install libuvcpp/build

# 2) 编 uvcat
cmake -S . -B build -DUVCPP_ROOT=$HOME/.local/opt/libuvcpp
cmake --build build -j

# 3) 跑
./build/uvcat --port 8730 --web-root web
```

打开 <http://127.0.0.1:8730/>，或者直接用 API：

```bash
curl -s -X POST http://127.0.0.1:8730/api/connect \
  -H 'Content-Type: application/json' \
  -d '{"kind":"mysql","host":"127.0.0.1","port":3306,"user":"dev","password":"devpass","database":"test"}'

curl -s -X POST http://127.0.0.1:8730/api/query \
  -H 'Content-Type: application/json' \
  -d '{"connection_id":"c1","sql":"SELECT * FROM users WHERE id = ?","params":["1"]}'
```

## 备份格式

备份产物是 **`.uvb`** 文件（协议与 `.nb3` 兼容：同一种归档结构，可被同类工具直接读取），
带 SHA1 校验；还原既支持本工具产出的 `.uvb`，也支持现成的 `.nb3`。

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

- 连接：`/api/connect`、`/api/disconnect`、`/api/backends`、`/api/connections*`
- 查询：`/api/query`、`/api/query/page`、`/api/cancel`、`/api/explain`
- 元数据：`/api/meta/{schemas,tables,columns,indexes,foreign_keys,triggers,views,routines,events,ddl,users,privileges,grant,charsets,sequences,server_privileges,user_details}`
- 编辑：`/api/edit/{locator,update_cell,delete_row,insert_row}`
- 事务：`/api/tx/{begin,commit,rollback,autocommit,status}`
- 导入导出：`/api/export`、`/api/import/{csv,sql}`
- 备份还原：`/api/backup/{schema,dump_sql,native}`、`/api/backup/restore`、`/api/backup/uvb/*`
- 同步：`/api/sync/{structure,data}`、`/api/transfer`
- 对象与用户：`/api/create/:kind`、`/api/object/op`、`/api/user/alter`
- 运维：`/api/schedule/*`、`/api/search`、`/api/health`

逐条参数与返回见 [`docs/`](docs/)。

## 安全

- 默认只监听 `127.0.0.1`；`--allow-remote` 会把整台数据库暴露给能访问该端口的人。
- **没有身份认证**：这是本地工具，别把它放到公网。
- 连接口令只在内存或 `<data-dir>/connections.json`（0600）里；响应体永不返回明文口令。
- 所有写操作走参数化，不做字符串拼接。
- Oracle 客户端库由用户自行安装，本仓库与发布产物都不含任何 Oracle 二进制。

## 测试

```bash
./scripts/run-all-tests.sh      # 全量套件（需要本机起好 MySQL/PG/Redis/Mongo/SQL Server/Oracle）
./scripts/run-ci-tests.sh       # CI 子集（只需 MySQL/PG/SQLite/Redis/Mongo）
```

每个套件打印 `PASS n FAIL m`，末尾汇总；`FAIL` 非零即失败。缺容器的套件按能力位跳过并打印原因，
**跳过不是通过**。

## 参与

见 [`CONTRIBUTING.md`](CONTRIBUTING.md)。提交前请确保 `./scripts/run-ci-tests.sh` 全绿，
新增路径要配验收用例并加进套件列表。

## 许可证

MIT，见 [`LICENSE`](LICENSE)。
