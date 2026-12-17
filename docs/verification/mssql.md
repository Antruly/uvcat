# SQL Server 后端验收（ODBC / FreeTDS）

验证 uvcat 的 SQL Server 后端：连接、元数据、查询、数据编辑、导出、对象
创建与操作、`.bak` 原生备份与还原。

## 环境

- 服务：`build/uvcat`，监听 `127.0.0.1:8730`
- 数据库：本机容器 `uvcat-mssql`，镜像 `mcr.microsoft.com/mssql/server:2022-latest`，
  `127.0.0.1:1433`，`sa` / `<test-password>`
- ODBC 驱动：`FreeTDS`（`odbcinst.ini` 中指向
  `/home/zwy/.local/opt/odbc-client/lib/odbc/libtdsodbc.so`）
- 服务与脚本需要以下环境变量，`scripts/run-all-tests.sh` 已导出：

```sh
export ODBCSYSINI=/home/zwy/.local/opt/odbc-client/etc
export ODBCINI=/home/zwy/.local/opt/odbc-client/etc/odbc.ini
export MARIADB_PLUGIN_DIR=$PWD/third_party/mysql-client/lib/libmariadb3/plugin
```

容器状态：

```
$ docker ps --filter name=uvcat-mssql --format '{{.Names}}\t{{.Image}}\t{{.Status}}'
uvcat-mssql	mcr.microsoft.com/mssql/server:2022-latest	Up 2 hours
```

## 命令

```sh
# 在仓库根目录执行
python3 scripts/verify_mssql.py
```

单独跑这一个套件会自行准备测试库 `uvcat_sqlsrv`（删除并重建 `users` /
`nopk` 表，以及测试结束后清掉 `uvcat_sqlsrv_restored`）。

> 容器不在时该套件为 SKIP，不代表通过：脚本会先探测 `uvcat-mssql` 是否在跑、
> `sa` 能否登录，任一项不满足就打印 `SKIP <原因>`（含探测命令与原始报错）并
> 以退出码 0 结束，不计入 PASS。`run-all-tests.sh` 的汇总行会把这类套件单独
> 列在「跳过」里。

## 逐项输出

```
$ python3 scripts/verify_mssql.py
======================================================================
SQL Server 后端验收
======================================================================
  backend_available=ok
  connect=ok  c58
  ping=ok
  query_select=ok  2 行
  query_chinese=ok  张三
  query_insert=ok  affected=1
  query_insert_effect=ok  3
  query_update=ok  affected=1
  query_delete=ok  affected=1
  query_batch_dml=ok
  query_batch_dml_effect=ok  2
  query_batch_cleanup=ok  affected=2
  query_batch_select=ok  [['1']]
  meta_schemas=ok  11 个 schema
  meta_tables=ok  ['nopk', 'users']
  meta_table_type=ok
  meta_columns=ok  5 列
  meta_columns_pk=ok
  meta_columns_type=ok  nvarchar(64)
  meta_columns_nullable=ok
  meta_columns_decimal=ok  decimal(12,2)
  meta_indexes=ok  ['PK__users__3213E83FD43B055F', 'idx_age']
  create_view=ok  CREATE VIEW [dbo].[v_users] AS SELECT id, name FROM users
  meta_views=ok  ['v_users']
  ddl=ok  CREATE TABLE [dbo].[users] (   [id] int NOT NULL,   [name] n
  edit_locator=ok  ['id']
  edit_locator_nokey=ok  []
  edit_update=ok  UPDATE [dbo].[users] SET [age] = ? WHERE [id] = ?
  edit_update_effect=ok  29
  edit_null=ok
  edit_null_effect=ok  \N
  edit_nokey_refuse=ok  该表没有主键或唯一索引；直接更新可能影响多行。确认要执行请传 force=tru
  edit_nokey_delete_refuse=ok  该表没有主键或唯一索引；删除可能影响多行。确认要执行请传 force=true。
  edit_force=ok  affected=2
  edit_force_effect=ok  2
  edit_delete=ok
  edit_delete_effect=ok  0
  export_csv=ok  2 行
  export_csv_header=ok
  export_json=ok  2 条
  create_table=ok
  create_table_usable=ok  affected=2
  object_rename=ok
  object_rename_effect=ok  2
  object_truncate=ok  DELETE FROM [dbo].[obj_t2]
  object_truncate_effect=ok  0
  object_drop_view=ok
  object_drop_view_effect=ok
  object_drop_table=ok
  bak_backup=ok
  bak_file=ok  -rw-r----- 1 mssql mssql 577536 Dec 11 02:42 /var/opt/mssql/backup/uvcat_sqlsrv.bak
  bak_restore=ok
  bak_restore_rows=ok  2
  bak_restore_data=ok  李四
  disconnect_c58=ok
  disconnect_c59=ok
  disconnect_c60=ok

======================================================================
PASS 57  FAIL 0
======================================================================
```

## 全量回归

`scripts/run-all-tests.sh` 的套件列表已加入 `scripts/verify_mssql.py`。

```sh
$ ./scripts/run-all-tests.sh
...
########## scripts/verify_mssql.py ##########
  disconnect_c17=ok
  disconnect_c18=ok

======================================================================
PASS 62  FAIL 0  SKIP 0
======================================================================

########## scripts/verify_sync.py ##########
...
==============================================
 汇总: PASS 1685  FAIL 0  SKIP 2
 全部通过
==============================================
```

退出码 `0`。全量数字是 2026-12-14 实测（37 个套件）；本套件自身现为
`PASS 62 FAIL 0`。旧的 `PASS 460`（加本套件时 `57` 项）已过时。

## 覆盖项与判据

| 项 | 判据 |
| --- | --- |
| `connect` / `ping` / `disconnect` | 连接成功且 `SELECT 1` 返回 `1`；断开返回 `ok:true` |
| `query_select` / `query_chinese` | 2 行；中文 `张三` 原样返回 |
| `query_insert` / `query_update` / `query_delete` | 单条 DML `affected_rows == 1`，并以 `SELECT` 复核 |
| `query_batch_dml` | 两条 INSERT 分号批处理成功，影响 2 行 |
| `query_batch_select` | `SELECT 1 AS a; SELECT 2 AS b` 只返回第一个结果集（契约） |
| `meta_schemas` / `meta_tables` / `meta_columns` / `meta_indexes` / `meta_views` / `ddl` | 含 `dbo`；含 `users`；5 列且类型/主键/可空性/精度正确；`idx_age`；新建视图可见；DDL 为 `CREATE TABLE [dbo].[users]` 形式 |
| `edit_locator` / `edit_locator_nokey` | 主键 `["id"]`；无主键表返回空键且不可编辑 |
| `edit_update` / `edit_null` | 单元格更新/置 NULL，`affected == 1` 并复核值 |
| `edit_nokey_refuse` / `edit_nokey_delete_refuse` | 无主键且未 `force` 时拒绝，错误含「主键」 |
| `edit_force` | `force:true` 且无定位条件时执行全表更新，`affected == 2` |
| `edit_delete` | 主键定位删除一行，复核计数为 0 |
| `export_csv` / `export_json` | CSV 表头与中文；JSON 为对象数组且 NULL 导出为 `null` |
| `create_table` / `create_view` | 建表可插入 2 行；建视图可在 `meta_views` 中看到 |
| `object_rename` / `object_truncate` / `object_drop_*` | `sp_rename` 生效（2 行保留）；清空后 0 行；drop 后对象不可查 |
| `bak_backup` / `bak_file` | `BACKUP DATABASE` 成功，容器内 `.bak` 文件存在 |
| `bak_restore` / `bak_restore_rows` / `bak_restore_data` | 从 `.bak` 还原到新库，行数与中文数据一致 |

## 本轮代码改动

- `src/db/create.cpp`、`include/uvcat/db/create.h`：新增 `Dialect::SQLServer`。
  标识符用 `[ ]`、字符串用 `N''`；建表去掉 `ENGINE/CHARSET/COMMENT`，自增用
  `IDENTITY(1,1)`，建视图不支持 `OR REPLACE`；仅 MySQL 后端支持例程/事件/表空间。
- `src/server.cpp`：`/api/create/:kind` 对 SQL Server 选择新方言。
- `src/db/row_editor.cpp`：`LIMIT 1` 只用于 MySQL/MariaDB/SQLite（SQL Server、PG、
  Oracle 没有该子句）；`force` 且无定位条件时生成无 `WHERE` 的全表语句。
- `src/db/odbc_backend.cpp`：SQL Server 的 `EXEC/EXECUTE` 走 `execute()` 而非
  `query()`，避免 `sp_rename` 等无结果集语句在 FreeTDS 下报「Invalid cursor state」。

## 脚本修正说明

`scripts/verify_mssql.py` 仅有一处期望值修正：`export_json` 原先断言第一行
`email` 为 `"z@e.com"`，但同一脚本前面的 `edit_null` 用例已把该行的 `email`
置为 NULL，导出 JSON 中应为 `null`。原断言与测试自身的执行顺序矛盾，故改为
断言第一行 `email is None`、第二行 `email == "l@e.com"`。其余判据未放宽
（列数仍为 5，类型仍精确匹配 `nvarchar(64)` / `decimal(12,2)`）。
