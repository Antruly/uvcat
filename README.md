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
| 纯 C++**（C++11 标准，静态链接 libstdc++/libgcc）**，零 Python/Node 运行时依赖 | 不依赖 JVM |

## 特性

状态口径：✅ 有用例跑过并通过；🚧 已实现但缺用例（或仅部分后端）；📋 计划中。

| 能力 | 状态 |
|---|---|
| 连接管理（8 类后端，含运行时加载的 ODBC / OCI） | ✅ |
| SQL 执行、参数化查询、影响行数、耗时 | ✅ |
| 结果分页（5 后端原生写法，Oracle 11g 用 `ROWNUM`；69 项用例） | ✅ |
| 元数据：库/表/列/索引/外键/触发器/视图/例程/事件/DDL/字符集/序列/权限 | ✅ |
| 用户 / 事件 / 服务器权限 / 改密删用户 / 传输 / 取消（`verify_admin.py`） | ✅ |
| 数据编辑：改单元格 / 删行 / 插入行（主键定位、无主键拒绝） | ✅ |
| 备份：自有格式、SQL 导出、`mysqldump`/`pg_dump`/`mongodump`、SQL Server `.bak` | ✅ |
| 还原：自有格式（dry-run、冲突检测）、官方工具还原 | ✅ |
| 备份格式 `.uvb`：写、读、SHA1 校验（与 `.nb3` 同构，可被同类工具直接读取） | ✅ |
| 导入：CSV / SQL（分批提交、坏行跳过并报行号） | ✅ |
| 导出：CSV / JSON / SQL INSERT | ✅ |
| 结构同步 / 数据同步 / 跨库传输（16 种后端组合） | ✅ |
| 会话级事务：begin / commit / rollback / autocommit 开关（5 个 SQL 后端） | ✅ |
| 定时备份调度（`/api/schedule/*`，持久化到 `schedules.json`） | ✅ |
| 对象搜索（跨库按名找表/列） | ✅ |
| 查询历史（环形缓冲 + 落盘 `history.jsonl`） | ✅ |
| 连接配置保存（`connections.json`，0600，永不回明文口令） | ✅ |
| 连接/查询超时（`--connect-timeout` / `--query-timeout`，`timeout_ms` 覆盖） | ✅ |
| 表空间 / 分区浏览（MySQL / PG / Oracle / SQL Server，其余按能力位返回 `unsupported`） | ✅ |
| SSH 隧道（复用系统 `ssh` 子进程，免密钥登录） | 🚧 已实现，缺验收脚本 |
| Snowflake | ❌ 不做（云端，`make_session` 返回 nullptr） |

完整清单与每条的实现位置、验收脚本见 [`docs/GAPS.md`](docs/GAPS.md) 与 [`docs/COVERAGE.md`](docs/COVERAGE.md)。

## 快速开始

依赖：CMake ≥ 3.20、**支持 C++11 的编译器**（GCC 4.8+ / Clang 3.4+ / MSVC 2015+）、libuvcpp（DB + Web 模块）、zlib；各数据库的客户端库按需装。

### 为什么是 C++11

这是要装到老设备上用的数据库工具，标准压到 **C++11**（`CMAKE_CXX_STANDARD 11` + `CMAKE_CXX_EXTENSIONS OFF`，
得到严格的 `-std=c++11`），并静态链接 `libstdc++` / `libgcc`，目标机不需要新版 C++ 运行时。

写新代码时**不要**用：`std::filesystem`（用 `include/uvcat/fs_compat.h`）、`std::make_unique`（用 `uvcat::make_unique`）、
`std::string_view` / `optional` / `variant`、结构化绑定、`if constexpr`、`inline` 变量、lambda 捕获初始化器；
`std::string::data()` 在 C++11 里返回 `const char*`，写路径要 `&s[0]`。

**glibc 才是老系统的真门槛**：本机（较新的发行版）编出来的产物依赖 `GLIBC_2.38`，装不到 CentOS 7 那代机器上。
要出老系统包必须用老基线镜像构建，别把本机产物直接发出去：

```bash
python3 tests/tools/check_glibc_symbols.py build/uvcat   # 打印产物依赖的最高 GLIBC_x.y
```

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
  -d '{"kind":"mysql","host":"127.0.0.1","port":3306,"user":"dev","password":"devpass","database":"test"}'

curl -s -X POST http://127.0.0.1:8730/api/query \
  -H 'Content-Type: application/json' \
  -d '{"connection_id":"c1","sql":"SELECT * FROM users WHERE id = ?","params":["1"]}'
```

## 数据目录

运行数据（`connections.json`、`history.jsonl`、`schedules.json`、备份产物）默认放在
`~/.local/share/uvcat`（无 `HOME` 时退回 `./data`），用 `--data-dir` 可改。

改名前的旧版本会把数据放在同一位置下的旧目录：启动时若该目录存在且含上述文件，
会打印一行迁移提示（含完整路径），但**不会自动搬迁**。要沿用旧数据，按提示把旧目录
传给 `--data-dir`。

## 备份格式

备份产物是 **`.uvb`** 文件：tar + gzip + JSON 归档，带 SHA1 校验，可被同类桌面工具直接读取。
`.uvb` 与 `.nb3` 同构（类似 war 与 zip），`.nb3` 只是兼容的协议名；
读取只按内容判断，两种扩展名都接受，还原既支持本工具产出的文件，也支持现成的 `.nb3`。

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
- 元数据：`/api/meta/{schemas,tables,columns,indexes,foreign_keys,triggers,views,routines,events,ddl,users,privileges,grant,charsets,sequences,server_privileges,user_details,tablespaces,partitions}`
- 编辑：`/api/edit/{locator,update_cell,delete_row,insert_row}`
- 事务：`/api/tx/{begin,commit,rollback,autocommit,status}`
- 导入导出：`/api/export`、`/api/import/{csv,sql}`
- 备份还原：`/api/backup/{schema,dump_sql,native}`、`/api/backup/restore`、`/api/backup/uvb/*`（`/nb3/*` 为兼容别名）
- 同步：`/api/sync/{structure,data}`、`/api/transfer`
- 对象与用户：`/api/create/:kind`、`/api/object/op`、`/api/user/alter`
- 运维：`/api/schedule/*`、`/api/search`、`/api/health`、`/api/history*`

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
python3 tests/tools/check_routes_docs.py   # README 的 API 清单与源码路由一致
```

每个套件打印 `PASS n FAIL m`，末尾汇总；`FAIL` 非零即失败。缺容器的套件按能力位跳过并打印原因，
**跳过不是通过**。

## 参与

见 [`CONTRIBUTING.md`](CONTRIBUTING.md)。提交前请确保 `./scripts/run-ci-tests.sh` 全绿，
新增路径要配验收用例并加进套件列表。

## 许可证

MIT，见 [`LICENSE`](LICENSE)。
