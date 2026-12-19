# `.uvbak` 支持验证报告

`.uvbak` 是我们产出的备份文件，归档结构与 `.nb3` 完全一致；下表与样本目录中的
`.nb3` 是兼容格式的对照组（由 参考实现 自己生成）。

日期：2026-12-11
参考实现版本：18.0.3 (Simplified Chinese)
验证方式：**参考实现实际执行还原**（非仅格式检查）

---

## 结论

| 后端 | 生成 | 参考实现还原 | 备注 |
|---|---|---|---|
| MySQL 8.4 | ✅ | ✅ | 表/视图/存储过程/函数/触发器/事件 + 全类型 + 多字符集 |
| MariaDB 11.8 | ✅ | ✅ | 复用 MySQL 后端（同协议） |
| PostgreSQL 17 | ✅ | ✅ | 表/视图/函数/**序列** |
| SQLite 3.53 | ✅ | ✅ | 表/**索引**/视图 + AUTOINCREMENT |
| SQL Server | ⚠️ | 未测 | 代码支持（`MSSQL`），缺 参考实现 实测 |
| Oracle | ⚠️ | 未测 | 代码支持（`ORACLE`），缺 参考实现 实测 |
| Redis / MongoDB | ❌ | — | 无 DDL 概念，不支持 |

---

## 修掉的缺陷（按发现顺序）

### MySQL（早期）
1. **记录分隔符**：`0x1e`(RS) + `0x0a`(LF)，且**末行不加**。
   多写一个会导致 `1064 ... near '' at line 1`。
2. **二进制列**：必须输出 `X'hex'`，原始字节会破坏 SQL 解析
   （`1054 Unknown column '?'`）。
3. **数值列不加引号**。
4. **校验和** = SHA1(压缩后字节) 大写十六进制。

### PostgreSQL
5. **`Catalog` 字段**：必须写数据库名，空串会让 参考实现找不到目标。
6. **Sequence 独立对象**：`Type: "Sequence"`；缺少时
   `nextval('users_id_seq')` 报 `relation does not exist`。
7. **Sequence 必须在 Table 之前**：对象的数组顺序即创建顺序。
8. **Function 名带签名**：`"fn_double(x integer)"` 而非 `"fn_double"`。
9. **视图定义比较**：`INFORMATION_SCHEMA.VIEWS` 返回带库名的定义，
   跨库比较（源测试库 `nb3_pg` vs 目标）时要剥离 schema 限定符（库名是测试数据名，与产物后缀无关）。

### SQLite
10. **数值不加引号**（最严重）：`(1, '张三', 28)` 而非 `('1', '张三', '28')`。
    这是 `FOREIGN KEY constraint failed` 的根因。
    注意 `PRAGMA table_info` 返回**大写** `INTEGER`/`REAL`，
    类型判断必须大小写不敏感。
11. **`sqlite_sequence` 不能作为对象**：内部表，显式 CREATE/DROP 报
    `object name reserved for internal use` / `may not be dropped`。
    正确做法：每张 AUTOINCREMENT 表的 DDL 尾部追加
    `;UPDATE "main"."sqlite_sequence" SET seq = N WHERE name = 't'`。
12. **Index 独立对象**：`Type: "Index"`，且必须在表创建之后。
13. **`sqlite_sequence.seq` 数值**：`PRAGMA` 对内部表返回空列类型，
    需特殊处理。

### 跨后端（通用）
14. **转义必须用目标库的 `quote_literal`**：
    PG/SQLite 用 `''`，MySQL 用 `\'`。
    PG/SQLite 的实现曾漏 `else` 导致三重转义。
15. **SQLite 的 CREATE INDEX 不能带 schema 前缀**：
    `ON "t"` 而非 `ON "main"."t"`。
16. **跨后端结构同步必须按目标方言重建 DDL**：
    MySQL 的 DDL（反引号 + `ENGINE=`）给 PG 执行必然失败。
17. **类型等价映射**：`int`/`integer`、`varchar`/`character varying`、
    `decimal`/`numeric`。

---

## 验证样本

`samples/nb3-test/`：

| 文件 | 说明 |
|---|---|
| `verified/*.nb3` | 我们生成（当时仍用 `.nb3` 后缀）、参考实现还原成功的文件；现在产物默认 `.uvbak` |
| `real_pg.nb3` / `real_pg2.nb3` | 参考实现自己生成的 PG `.nb3`（兼容格式对照） |
| `real_sqlite.nb3` | 参考实现自己生成的 SQLite `.nb3`（兼容格式对照） |
| `../test.nb3` | 参考实现自己生成的 MySQL `.nb3`（兼容格式对照） |

**方法**：先让 参考实现 备份一份，解包逐字段对照，再生成我们的版本让 参考实现还原。
纯静态分析看不出记录分隔符、二进制编码、对象顺序这些细节。
