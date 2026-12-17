# Oracle 19c 后端验收（统一 ODBC 通路）

Oracle 19c 走与 SQL Server 同一条 ODBC 通路：`make_session()` →
`OdbcSession`（`src/db/odbc_backend.cpp`）→ libuvcpp 的 ODBC 封装 →
unixODBC → `OracleODBC23` 驱动。仓库里**没有**第二套直连 ODBC 的 Oracle
客户端（`src/db/oracle_odbc_backend.cpp` 不存在，也没有任何文件引用它）。

## 环境

- 服务：`build/uvcat`，监听 `127.0.0.1:8730`
- 数据库：本机容器 `uvcat-oracle19c`（`registry.cn-hangzhou.aliyuncs.com/zhuyijun/oracle:19c`），
  `127.0.0.1:1521`，SID `ORCLCDB` / PDB `ORCLPDB`，`system` / `<test-password>`
- ODBC 驱动：`OracleODBC23`（`odbcinst.ini` 指向
  `/home/zwy/.local/opt/oracle-client/lib/libsqora.so`）
- 客户端字符集：数据库为 `AL32UTF8`；服务进程未设 `NLS_LANG` 时，
  `OdbcSession::open()` 补一个 `AMERICAN_AMERICA.AL32UTF8` 默认值（不覆盖
  调用方已有设置），保证中文经 Oracle 客户端往返不乱码。
- 服务与脚本需要以下环境变量，`scripts/run-all-tests.sh` 已导出：

```sh
export LD_LIBRARY_PATH="...:/home/zwy/.local/opt/oracle-client/lib"
export ODBCSYSINI=/home/zwy/.local/opt/odbc-client/etc-onlydrv
export TNS_ADMIN=/home/zwy/.local/opt/oracle-client/etc-net
```

`TNS_ADMIN` 下的 `sqlnet.ora` 只有一行 `DISABLE_OOB=ON`。经 Docker 端口映射
（docker-proxy）访问 19c 时 TCP urgent（OOB）会被丢弃，不关 OOB 连接会卡在
登录阶段并报 `ORA-12637`，服务端侧是 `TNS-12535` + `ORA-609`。

### 依赖库的前置条件

本机安装的 `libuvcpp 1.15.1` 需要包含两条已经在上游修好、但当时尚未并入
master 的改动：

- `fix(db/odbc): 连接不再强制只读，改为 ?readonly=1 显式申请`（否则 Oracle 驱动
  把会话置成只读事务，任何 DML 都报 `ORA-01456`）；
- `fix(db/odbc): 执行返回 SQL_NO_DATA 不算失败`（否则 SQL Server（FreeTDS）的
  `CREATE TABLE` / `DROP TABLE` 在 API 上返回 `ok:false`，虽然对象其实已建好/删掉）。

验收时使用的是把这两条改动合入后重新构建、安装到
`/home/zwy/.local/opt/libuvcpp/1.15.1` 的库；`libuvcpp` 源码仓库本身未做任何修改
（工作区干净，分支保持原样）。`uvcat` 侧只使用公开的 ODBC 接口。

容器状态：

```
$ docker inspect -f '{{.State.Running}}' uvcat-oracle19c
true
```

## 命令

```sh
# 在仓库根目录执行
python3 scripts/verify_oracle.py
```

脚本每次重建测试用户 `UVTEST`（先删旧用户，再建用户、建表、写入两条中文数据），
结束时再次 `DROP USER UVTEST CASCADE`，容器本身不动。`sqlplus` 准备数据时显式带
`NLS_LANG=AMERICAN_AMERICA.AL32UTF8`：容器内没有 `LANG` / `NLS_LANG`，不声明时
sqlplus 会把经 stdin 送进去的 UTF-8 中文按默认字符集解释，库里落的是 U+FFFD
替换字符。

> 容器不在时该套件为 SKIP，不代表通过：脚本会先探测 `uvcat-oracle19c` 是否在跑、
> `system` 能否登录，任一项不满足就打印 `SKIP <原因>`（含探测命令与原始报错）并
> 以退出码 0 结束，不计入 PASS。`run-all-tests.sh` 的汇总行会把这类套件单独
> 列在「跳过」里。

## 逐项输出

```
$ python3 scripts/verify_oracle.py
======================================================================
Oracle 19c 后端验收
======================================================================
  backend_available=ok
  connect=ok  c62
  query_dual=ok  [['1']]
  query_select=ok  2 行
  query_chinese=ok  张三
  query_insert=ok  affected=1
  query_insert_effect=ok  3
  query_update=ok  affected=1
  query_delete=ok  affected=1
  query_params_insert=ok
  query_params_chinese=ok  [['赵六']]
  query_params_delete=ok  affected=1
  query_update_nopk=ok  affected=2
  meta_schemas=ok  2 个 schema
  meta_tables=ok  ['UV_T_NOPK', 'UV_T_USERS']
  meta_table_type=ok  BASE TABLE
  meta_columns=ok  5 列
  meta_columns_pk=ok
  meta_columns_type=ok  VARCHAR2
  meta_columns_nullable=ok
  meta_indexes=ok  ['SYS_C007638', 'UV_IDX_AGE']
  create_view=ok
  meta_views=ok  ['UV_V_USERS']
  meta_ddl=ok     CREATE TABLE "UVTEST"."UV_T_USERS"     (	"ID" NUMBER(10,0
  edit_locator=ok  ['ID']
  edit_locator_nokey=ok  []
  edit_update=ok  UPDATE "UVTEST"."UV_T_USERS" SET "AGE" = :1 WHERE "ID" = :2
  edit_update_effect=ok  29
  edit_null=ok
  edit_null_effect=ok  \N
  edit_nokey_refuse=ok  该表没有主键或唯一索引；直接更新可能影响多行。确认要执行请传 force=tru
  edit_delete=ok
  edit_delete_effect=ok  0
  export_csv=ok  2 行
  export_csv_header=ok
  export_json=ok  2 条
  create_table=ok
  create_table_usable=ok
  object_truncate=ok  TRUNCATE TABLE "UVTEST"."UV_T_OBJ"
  object_truncate_effect=ok  0
  object_drop_view=ok
  object_drop_view_effect=ok
  object_drop_table=ok
  disconnect=ok

======================================================================
PASS 44  FAIL 0
======================================================================
```

退出码 `0`。

## 原失败项（3 项）

在切回统一通路前，脚本实测 `PASS 41 / FAIL 3`，失败项是：

| 原失败项 | 原输出 | 现在 | 原因 |
| --- | --- | --- | --- |
| `query_chinese` | `FAIL query_chinese ������` | `query_chinese=ok 张三` | 数据准备阶段没有声明客户端字符集。容器内 `LANG` / `NLS_LANG` 都为空，sqlplus 把 `INSERT ... '张三'` 的 UTF-8 字节按默认字符集解释，存进库的是 U+FFFD。断言本身没错；修的是脚本准备数据时补 `NLS_LANG=AMERICAN_AMERICA.AL32UTF8`。 |
| `export_csv` | `FAIL export_csv 2 行`（行数够，但 `"张三" in body` 不成立） | `export_csv=ok 2 行` | 同上：导出的确实是 2 行，但那一行内容是替换字符，断言 `"张三" in body` 失败。 |
| `export_json` | `FAIL export_json 2 条`（条数够，但 `data[0]["NAME"] == "张三"` 不成立） | `export_json=ok 2 条` | 同上。NULL 语义（`EMAIL` 为 `null`）原本就正确。 |

这三项与后端实现无关，都是「准备数据的客户端字符集」这一处环境问题；脚本的
断言没有被放宽（列数仍为 5、类型仍精确匹配 `VARCHAR2`、`affected_rows` 仍要求
等于 1/2、CSV 表头与 JSON 字段名未改）。

> 注：任务单里提到过一条 `[FAIL] C1 行数正确  0 行`。本分支上的
> `scripts/verify_oracle.py` 没有以 `C1` 命名的项；用基线脚本实际复跑得到的
> 失败项就是上表这 3 条（`PASS 41 / FAIL 3`），脚本项名与任务单描述不一致，
> 这里以实际输出为准。

## 与全量套件一起跑

`scripts/run-all-tests.sh` 已把 Oracle 纳入套件列表，并在启动服务前导出
`TNS_ADMIN` / `ORACLE_LIB`；若已有 `uvcat` 进程的环境里没有 `TNS_ADMIN`，
脚本会重启一次服务，避免 Oracle 连接用不上 `DISABLE_OOB`。

```
$ ./scripts/run-all-tests.sh
...
########## scripts/verify_mssql.py ##########
...
PASS 62  FAIL 0  SKIP 0

########## scripts/verify_oracle.py ##########
...
PASS 55  FAIL 0  SKIP 0
...
==============================================
 汇总: PASS 1685  FAIL 0  SKIP 2
 全部通过
==============================================
```

退出码 `0`。全量数字是 2026-12-14 实测（37 个套件）；本套件现为
`PASS 55 FAIL 0`（加进来时是 44 项）。旧的 `PASS 504` 已过时。

## 本轮代码改动

- `src/db/odbc_backend.cpp`：Oracle 分支的连接串改为
  `odbc://?Driver=OracleODBC23;DBQ=//host:port/service;Uid=...;Pwd=...`。
  Oracle 驱动只认 `DBQ`；libuvcpp 会把 URL 的 host/database 拼成
  `Server=tcp:host,port` / `Database=...`，Oracle 驱动报 `ORA-12162`。把整条
  连接串放进 `?` 之后的原文，libuvcpp 原样透传。`Uid` 总是给出（即使为空），
  否则 libuvcpp 会把"没有账号"解释成 Windows 集成认证并补
  `Trusted_Connection=yes`。SQL Server（FreeTDS）分支的 URL 保持原样。
  另外，Oracle 连接时若进程未设 `NLS_LANG`，补
  `AMERICAN_AMERICA.AL32UTF8`（不覆盖已有值）。
- `src/db/oracle_metadata.cpp`：`ALL_TABLES` 没有 `TABLE_TYPE` 列，原查询里的
  `CASE t.table_type ...` 会让 Oracle 报 `ORA-00904: "T"."TABLE_TYPE": invalid
  identifier`；改为常量 `'BASE TABLE'`，视图仍由后面的 `UNION ALL`（`ALL_VIEWS`）
  提供，`meta_views` 结果不变。
- `include/uvcat/db/create.h`、`src/db/create.cpp`、`src/server.cpp`：新增
  `ObjectCreator::Dialect::Oracle` 并在 `/api/create/:kind` 里按后端选择；标识符用
  双引号，`CREATE DATABASE` 不带字符集子句，自增用
  `GENERATED BY DEFAULT AS IDENTITY`，视图不支持 `OR REPLACE`。
- `scripts/verify_oracle.py`：`sqlplus()` 增加
  `-e NLS_LANG=AMERICAN_AMERICA.AL32UTF8`（见上节）。
- `scripts/run-all-tests.sh`：导出 `ORACLE_LIB` / `TNS_ADMIN`，进程缺
  `TNS_ADMIN` 时重启，套件列表加入 `scripts/verify_oracle.py`。

## 统一通路上做不到的事

没有。连接、查询、参数化、DML、元数据（schema / 表 / 列 / 索引 / 视图 / DDL）、
行编辑、CSV/JSON 导出、建表/建视图、truncate/drop、断开，全部经统一
`DbSession` + `OdbcSession` 完成，未使用任何 Oracle 驱动专有接口。唯一依赖的是
驱动本身对 `DBQ` 连接描述符的支持，以及客户端侧 `DISABLE_OOB=ON`。

## 结论

Oracle 走统一 ODBC 通路，前提是 DBQ + DISABLE_OOB。
