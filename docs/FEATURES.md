# uvcat 功能规格（对标 参考实现）

来源：对 参考实现 Premium 18.0.3 的功能观察（不是复制代码）。
本文件记录「要做到什么」，实现全部原创。

---

## P0 — 已完成

| 功能 | 状态 | 说明 |
|---|---|---|
| 连接配置（主机/端口/用户/密码/库） | ✅ | `POST /api/connect` |
| 断开连接 | ✅ | `POST /api/disconnect` |
| SQL 编辑框 | ✅ | 等宽字体，Ctrl+Enter 执行 |
| 执行查询 / 返回结果表格 | ✅ | 列名 + 行，NULL 单独渲染 |
| 影响行数提示 | ✅ | DML 无结果集时显示 |
| 执行耗时 | ✅ | 毫秒 |
| 错误显示 | ✅ | 后端错误原样呈现 |
| 行数上限保护 | ✅ | 默认 10000，超出截断 |

---

## P1 — 已实现（原「下一步」）

P1 各节下面的 SQL 与交互描述是设计依据；实现状态以 `docs/COVERAGE.md` 为准。

- 对象树：`GET /api/meta/{schemas,tables,columns,indexes,foreign_keys,triggers,views,routines,events,users}` 全部有实现，
  其中 `events`、`users` 及用户详情 / 服务器级权限由 `scripts/verify_admin.py` 验收。
- 单元格编辑：`/api/edit/locator`、`update_cell`、`delete_row`、`insert_row` 已实现并验收；
  插入行支持 `values`（列名→值，值可为 `null`）与 `preview`，缺列走数据库默认值。
- 结构编辑器（`ALTER TABLE` 生成）：`POST /api/alter/table`（执行）与 `/api/alter/table/preview`（只回 SQL 数组）
  已实现并验收（`scripts/verify_alter.py`，五后端）。支持加列 / 删列 / 改类型 / 改 nullable·default /
  加删索引；方言分别生成（MySQL `MODIFY COLUMN`、PG `ALTER COLUMN ... TYPE`、SQL Server `ALTER COLUMN`、
  Oracle `MODIFY`），SQLite 的改类型走 `rebuild:true` 临时表重建；不支持的动作回 `UNSUPPORTED` 并写明后端。

### 1. 对象树（左侧栏）

参考实现的树结构：

```
连接
└── 数据库
    ├── 表
    │   ├── 字段
    │   ├── 索引
    │   ├── 外键
    │   └── 触发器
    ├── 视图
    ├── 函数
    ├── 事件
    └── 用户
```

MySQL 对应的元数据查询：

```sql
-- 库
SHOW DATABASES;
-- 表
SELECT TABLE_NAME, TABLE_TYPE, ENGINE, TABLE_ROWS, DATA_LENGTH
  FROM information_schema.TABLES
 WHERE TABLE_SCHEMA = ?;
-- 列
SELECT COLUMN_NAME, COLUMN_TYPE, IS_NULLABLE, COLUMN_KEY,
       COLUMN_DEFAULT, EXTRA, COLUMN_COMMENT
  FROM information_schema.COLUMNS
 WHERE TABLE_SCHEMA = ? AND TABLE_NAME = ?
 ORDER BY ORDINAL_POSITION;
-- 索引
SELECT INDEX_NAME, NON_UNIQUE, COLUMN_NAME, SEQ_IN_INDEX
  FROM information_schema.STATISTICS
 WHERE TABLE_SCHEMA = ? AND TABLE_NAME = ?
 ORDER BY INDEX_NAME, SEQ_IN_INDEX;
-- 外键
SELECT CONSTRAINT_NAME, COLUMN_NAME, REFERENCED_TABLE_SCHEMA,
       REFERENCED_TABLE_NAME, REFERENCED_COLUMN_NAME
  FROM information_schema.KEY_COLUMN_USAGE
 WHERE TABLE_SCHEMA = ? AND TABLE_NAME = ? AND REFERENCED_TABLE_NAME IS NOT NULL;
-- 触发器
SELECT TRIGGER_NAME, EVENT_MANIPULATION, EVENT_OBJECT_TABLE,
       ACTION_TIMING, ACTION_STATEMENT
  FROM information_schema.TRIGGERS
 WHERE TRIGGER_SCHEMA = ?;
```

### 2. 表数据浏览（分页）

```sql
SELECT * FROM `db`.`table` LIMIT ? OFFSET ?;
SELECT COUNT(*) FROM `db`.`table`;
```

要点：
- 标识符（库名/表名）必须用反引号包裹并转义，不能直接拼字符串
- 分页大小可选 100 / 500 / 1000 / 自定义
- 显示总行数（大表用 `information_schema.TABLES.TABLE_ROWS` 估算，避免全表 COUNT）

uvcat 的对应路由：`POST /api/query/page`（`src/db/paging.cpp`），入参
`limit` / `offset` / `count`，把用户 SQL 包一层取页；Oracle 走 `ROWNUM`
（兼容 11g），SQL Server 走 `OFFSET/FETCH`（要求 `ORDER BY`）。
验收见 `scripts/verify_paging.py`。

### 3. 单元格编辑

参考实现的做法：双击单元格 → 就地编辑 → 失焦写回。

实现要点：
- 编辑前必须能从结果集反推出**唯一行**：优先主键；
  无主键时用所有列值做 `WHERE`（并提示「该表无主键，编辑可能影响多行」）
- 更新语句：
  ```sql
  UPDATE `db`.`t` SET `col` = ? WHERE `pk` = ? LIMIT 1;
  ```
- 必须走参数化查询（`query(sql, params)` 已实现，见 `include/uvcat/db/session.h:75-78`）

### 4. 结构编辑器

对应 参考实现的「设计表」：字段名/类型/长度/默认值/是否可空/注释/自增。
生成 `ALTER TABLE` 语句。

已实现于 `POST /api/alter/table`，预览用 `/api/alter/table/preview`（见本节开头的
实现状态）。支持加列、删列、改类型、改 nullable/default、加/删索引；表级外键的
新建/删除尚未提供路由。

---

## P2 — 进阶

| 功能 | 要点 |
|---|---|
| 导入 CSV/SQL | 大文件需流式解析，不能整包读入 —— **未做**，`task-73`（判峰值 RSS） |
| 导出 CSV/SQL | 结果集流式写出，避免一次性序列化 |
| EXPLAIN | 原始文本/JSON 有，**结构化 plan 树未做** —— `task-74` |
| 多标签查询页 | 前端状态管理 |
| 查询历史 | ✅ 记录 / 检索 / 翻页 / 回放（`task-75`）。`GET /api/history` 支持 `q` / `database` / `table` / `min_ms` / `ok` / `before_id` / `limit`；`POST /api/history/replay {id}` 用当前连接重跑，连接不在回 `connection_gone`；读取只扫 jsonl 尾部 |
| 收藏连接 | 密码用系统密钥环或至少加密存储 |

---

## P3 — 多数据库

| 后端 | libuvcpp 支持 | 备注 |
|---|---|---|
| MySQL | ✅ | 已完成（含 MariaDB） |
| PostgreSQL | ✅ | 元数据走 `information_schema` + `pg_catalog` |
| SQLite | ✅ | 无用户/密码，路径即库 |
| SQL Server | ✅ | 走 ODBC（FreeTDS 驱动），`src/db/odbc_backend.cpp` + `mssql_metadata.cpp` |
| Oracle | ✅ | 走 ODBC（OracleODBC 驱动），`oracle_metadata.cpp`；分发仍受 Oracle 许可限制 |
| Redis | ✅ | `src/db/redis_backend.cpp`（非 SQL 能力位） |
| MongoDB | ✅ | `src/db/mongo_backend.cpp` |

---

## 与 参考实现的差异（有意为之）

1. **Web 优先** —— 不装客户端，浏览器即用。
2. **无注册/无遥测** —— 开源项目不做授权。
3. **不追求全功能** —— 先做查询与浏览。原「」的三项现在都已落地：
   **ER 关系图**（`/api/meta/relations`，`d0fe3bc`）、**数据/结构同步**（`/api/sync` + 结构对比报告）、
   **任务调度**（`/api/schedule`，含持久化与 `run_now`）。
