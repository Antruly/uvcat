# `.uvbak` 备份格式

`.uvbak` 是我们产出的备份文件；归档结构与 `.nb3` 完全一致（可被同类工具读取）。
`.nb3` 只是兼容的协议名 —— 下面为方便对照仍称其为 `.nb3` 结构，
读写实现（`src/db/nb3.cpp`、`src/db/nb3_writer.cpp`）对两种扩展名一视同仁，
读取只按内容判断。

分析日期：2026-12-11
样本：`samples/test.nb3`（9216 字节，来自 参考实现 18.0.3，MySQL 8.4）
SHA256：`cdbb91cac04ff29c018decdae307e0c05b56a6fdb7d4a421c1734caa33431c40`

---

## 结论

`.uvbak` / `.nb3` **不是加密私有格式**，而是：

```
tar 归档
├── meta.json                       # 归档级元数据（未压缩 JSON）
├── <uuid>.meta.json.gz             # 每个对象的元数据（gzip JSON）
└── <uuid>.data.00000.sql.gz        # 每个表的数据（gzip SQL VALUES）
```

- 容器：**tar**（POSIX ustar，512 字节块）
- 压缩：**gzip**（每个成员独立压缩）
- 编码：UTF-8
- 校验：每个成员带 **SHA1**（对**压缩后**的文件字节计算，大写十六进制）
- 时间戳：tar 头里恒为 0（1970-01-01）

无加密时的 `Encryption` 字段为 `"None"`。有密码时该字段会变，且成员内容
应被加密（未验证，手上无密码样本）。

---

## 文件结构

### meta.json（归档根）

```json
{
  "MetaVersion": "30101",
  "DatabaseType": "MYSQL",
  "ServiceProvider": "",
  "Catalog": "",
  "Schema": "uvcat_test",
  "StartTime": "1796940618",      // Unix 时间戳
  "EndTime": "1796940618",
  "Encryption": "None",
  "Comment": "",
  "Objects": [
    {
      "UUID": "d548fa15-0353-4110-99a6-b5309d7787ec",
      "Type": "Table",             // Table | View | ...
      "Name": "orders",
      "Rows": "3",                 // 字符串形式的行数
      "Metadata": {
        "Filename": "d548fa15-....meta.json.gz",
        "Checksum": "E41C3ACF...ED"   // SHA1（压缩字节）
      }
    }
  ]
}
```

### 对象元数据 `<uuid>.meta.json.gz`

```json
{
  "MetaVersion": "30101",
  "Name": "users",
  "Type": "Table",
  "DDL": "CREATE TABLE `users` (...)",        // 完整建表语句
  "SubDDL": [],
  "AutoIncrement": "",
  "Fields": ["id","name","email",...],        // 列顺序（与数据行一一对应）
  "TriggerDDL": [],
  "IndexDDL": [],
  "Data": [
    {"Filename": "3fbcfa6a-....data.00000.sql.gz",
     "Checksum": "44E6EE42...F3"}
  ]
}
```

视图（`Type: "View"`）的 `Data` 为空数组。

### 数据文件 `<uuid>.data.00000.sql.gz`

内容**不是完整 SQL 语句**，而是每行一条 `VALUES` 元组：

```sql
(1, '张三', 'zhang@example.com', 46, 1500.50, '第一个用户', NULL, 1, '2026-12-10 21:45:08', '2026-12-10 22:03:08')
(2, '李四', 'li@example.com', 37, 220.00, NULL, NULL, 1, '2026-12-10 21:45:08', '2026-12-10 22:03:08')
```

要点：
- 每个元组对应 `Fields` 里的一列（按顺序）
- 字符串用单引号，内部单引号转义为 `''` 或 `\'`
- NULL 写作 `NULL`
- 文件名里的 `.00000.` 是**分片序号**——大表会被切成
  `.00000.`、`.00001.` ...（本样本只有一片）

---

## 校验和算法（已验证）

```
Checksum = SHA1(压缩后的文件字节)  大写十六进制
```

验证：
```
3fbcfa6a-...meta.json.gz
  SHA1(文件)   = 9019DC5120C41F3B8D2464E1CAC128B4CB1D6EB2
  meta.json 里记录 = 9019DC5120C41F3B8D2464E1CAC128B4CB1D6EB2   ✅ 一致
```

注意：**不是**解压后内容的 SHA1。

---

## 其它格式代际

参考实现备份格式文件对话框里还出现：

```
Backup File v3 (*.nb3)   # 兼容格式；我们产出的文件后缀是 `.uvbak`
Backup Compressed File (*.psc)
Backup File v2 (*.psb)
Backup File v1 (*.pmb)
```

`.nb3` 是 v3，`.uvbak` 与之同构。`.psc`/`.psb`/`.pmb` 是旧代际，**未分析**（无样本）。

---

## 实现要点（uvcat）

读取 `.uvbak`（或兼容的 `.nb3`）只需要：
1. 用 tar 读器遍历成员（不需要外部 tar 命令）
2. 对 `*.gz` 成员做 gzip 解压
3. 解析 `meta.json` → 对象清单
4. 对每个对象读 `<uuid>.meta.json.gz` → DDL + Fields
5. 对每个 `<uuid>.data.*.sql.gz` → 解析 VALUES 元组 → 生成 INSERT
6. 可选：用 SHA1 校验每个成员

写入 `.uvbak`：按相同结构打包 tar + gzip + SHA1 即可，产物与 `.nb3` 同构，
可被按 `.nb3` 解析的同类工具读取。**已验证** 参考实现 能还原我们生成的文件，
见 `docs/UVB-VERIFICATION.md`。

路由：`POST /api/backup/uvb/{write,read,data,verify}`；旧
`/api/backup/nb3/*` 保留为别名，转发到同一处理函数（响应带 `"format":"uvb"`）。

离线校验：命令行 `uvcat-verify <file> [--json] [--deep]`（源码 `src/tools/verify_main.cpp`）。
它复用 `include/uvcat/uvb_archive.h` 的 tar / gzip / SHA1 解析层，与服务端
`/api/backup/uvb/verify` 走同一套逻辑，不连服务、不联网。格式按内容判断，
扩展名只用于在 JSON 里标注 `"compat":"nb3"`。退出码：0 全过、1 有不一致、2 用法/打不开。
验收见 `scripts/verify_backup.py` 的 F5/F6 段。

---

## 安全说明

样本用 `tar -tvf` 与 `gzip` 即可完整读取，**不需要任何破解**。
`Encryption` 为 `"None"` 时说明用户未设密码。若用户设了密码，
`Encryption` 字段会不同，且需要逆向其加密方式（未做）。

---

## 补充逆向结论（2026-12-11，第二轮样本验证）

### 对象类型枚举（已确认）

`meta.json` 的 `Objects[].Type` 只出现这些值：

| Type | 说明 | 数据 |
|---|---|---|
| `Table` | 表 | 有 `<uuid>.data.NNNNN.sql.gz` |
| `View` | 视图 | 无数据 |
| `Procedure` | 存储过程 | 无数据，DDL 是 `CREATE PROCEDURE` |
| `Function` | 函数 | 无数据，DDL 是 `CREATE FUNCTION` |
| `Event` | 事件 | 无数据，DDL 是 `CREATE EVENT` |

### 触发器不在顶层

触发器**不是独立对象**，而是嵌在所属表对象的：

```json
{
  "Name": "t1",
  "Type": "Table",
  "TriggerDDL": [
    "CREATE DEFINER = `root`@`localhost` TRIGGER `trg_bi` BEFORE INSERT ON `t1` ...;",
    "CREATE DEFINER = `root`@`localhost` TRIGGER `trg_bu` BEFORE UPDATE ON `t1` ...;"
  ]
}
```

注意：`TriggerDDL` 里的语句**带结尾分号**，且 `CREATE` 后面 `=` 两边有空格
（`CREATE DEFINER = ...`），与其它 DDL 的写法（`CREATE DEFINER=...`）不同。

### 数据记录分隔符（关键）

数据文件里每条记录形如 `(...)`，记录之间用 **`0x1e`（RS，记录分隔符）+ `0x0a`（LF）** 分隔，
**最后一条记录后面不加分隔符**。

```
(1, 'a')\x1e\n(2, 'b')\x1e\n(3, 'c')
                              ↑ 末尾没有 \n
```

3 行数据 → 只有 2 个 `0x1e`。多写一个会导致 参考实现解析出空记录并报
`1064 ... near '' at line 1`。

### 数据类型输出规则

| 类型 | 输出形式 | 例 |
|---|---|---|
| 整数/小数 | 不加引号 | `46`, `1500.50` |
| 字符串/日期/文本 | 单引号 + 反斜杠转义 | `'张三'`, `'it\'s'`, `'a\tb'` |
| NULL | 字面量 `NULL` | `NULL` |
| **二进制/BLOB/几何/BIT** | **`X'hex'`** | `X'DEADBEEF'`, `X'0000000001...'` |

二进制列若直接输出原始字节，会被 SQL 解析器截断或误解 →
`1054 Unknown column '?' in 'field list'`。

### 字符集

不需要额外字段：`CREATE TABLE` 里已包含 `CHARACTER SET` / `COLLATE`
和每列的字符集。latin1 / utf8mb3 / utf8mb4 / binary 都原样保留。

### DEFINER 与权限

所有对象的 DDL 都带 `DEFINER=root@localhost`。用非 root 用户还原会报：

```
1227 - Access denied; you need SUPER or SET_ANY_DEFINER privilege
```

这是**权限问题，不是格式问题**。用 root 还原即可。

### 写入验证记录

| 验证项 | 结果 |
|---|---|
| 4 表 + 视图 + 5000 行数据 | ✅ 参考实现还原成功 |
| Procedure / Function / Event | ✅ 还原成功 |
| 触发器（嵌入表） | ✅ 还原成功 |
| 全类型（BLOB/JSON/几何/BIT） | ✅ 还原成功 |
| 多字符集（latin1/utf8mb3/utf8mb4/binary） | ✅ 还原成功 |
| 12 种语言 + emoji | ✅ 还原成功 |
| SHA1 校验 | ✅ 与 参考实现 一致 |


---

## 多后端实测结果（2026-12-11，参考实现 18.0.3 实际还原验证）

| 后端 | DatabaseType | 对象类型 | 参考实现还原 |
|---|---|---|---|
| MySQL | `MYSQL` | Table/View/Procedure/Function/Event | ✅ |
| MariaDB | `MYSQL` | 同上 | ✅（复用 MySQL） |
| PostgreSQL | `PGSQL` | **Sequence**/Table/View/Function | ✅ |
| SQLite | `SQLITE` | Table/**Index**/View | ✅ |

### PostgreSQL 必需细节（否则还原失败）

1. **`Catalog` 字段必须写数据库名**（不是空串），否则 参考实现找不到目标库。
2. **序列是独立对象**（`Type: "Sequence"`），且**必须在 Table 之前**生成：
   表的 `id INTEGER DEFAULT nextval('users_id_seq')` 依赖它。
3. 序列的 `SubDDL` 放 `OWNED BY` 和 `setval`：
   ```json
   ["ALTER SEQUENCE \"users_id_seq\"\nOWNED BY \"users\".\"id\"",
    "SELECT setval('\"users_id_seq\"', 3, true)"]
   ```
4. **Function/Procedure 的对象名带参数签名**：`"fn_double(x integer)"`，
   不是 `"fn_double"`。

### SQLite 必需细节

1. **数值不能加引号**：`(1, '张三', 28)` 而非 `('1', '张三', '28')`。
   **这是 `FOREIGN KEY constraint failed` 的根因**——SQLite 把 `'1'` 当文本，
   无法匹配 INTEGER 外键。注意 SQLite 的 `PRAGMA table_info` 返回**大写**
   `INTEGER`/`REAL`，列类型判断必须大小写不敏感。
2. **`sqlite_sequence` 不能作为对象**：它是内部表，显式 CREATE/DROP 会报
   `object name reserved for internal use` / `may not be dropped`。
   正确做法是在每张 AUTOINCREMENT 表的 DDL 尾部追加：
   ```sql
   ;UPDATE "main"."sqlite_sequence" SET seq = 3 WHERE name = 'users'
   ```
3. **索引是独立对象**（`Type: "Index"`），且必须在表创建之后。
4. `Catalog` 是空串（SQLite 无 catalog 概念），`Schema` 是 `main`。

### 还原顺序（参考实现观察）

```
Sequence → Table（建表）→ View → Function → 数据 → Index
```
