# 备份 / 同步 / 迁移 设计（对标 参考实现）

## 一、参考实现的对应功能

| 参考实现功能 | 说明 | uvcat 现状 |
|---|---|---|
| 备份（Backup） | 生成可恢复的备份集 | ✅ `POST /api/backup/schema` → `BackupService::backup_schema`（`src/db/backup.cpp:81`） |
| 还原（Restore） | 从备份集恢复 | ✅ `POST /api/backup/restore` → `BackupService::restore`（`src/db/backup.cpp:246`）；支持 `dry_run` / 冲突检测（409）；`verify_restore.py` 41 项 |
| 数据传输（Data Transfer） | 库→库搬运数据 | ✅ `POST /api/transfer`（结构与数据一起搬，支持 `dry_run`）；`verify_admin.py` 8 项 |
| 数据同步（Data Sync） | 比较两库数据差异并同步 | ✅ `POST /api/sync/data` → `DataSyncService`（`src/db/sync.cpp:510/691`） |
| 结构同步（Structure Sync） | 比较两库结构差异并生成 DDL | ✅ `POST /api/sync/structure` → `StructSyncService`（`src/db/sync.cpp:71/487`） |
| 定时任务（Schedule） | 定时备份/同步 | ✅ `/api/schedule/*` + `src/schedule.cpp`；`verify_schedule.py` |

---

## 二、备份格式：关于 `.nb3`

**结论：`.nb3` 是 参考实现 私有二进制格式，无公开文档。**

从 `libcc.so` 提取到的线索：
```
.nb3
Decompressing backup file...
Unsupported backup file version.
Cannot open the backup file, some functions will be disabled.
Cannot open the backup file, it's password protected.
Backup file version not supported
```

可推断：
- 是**二进制容器**（不是 SQL 文本）
- 内部**压缩**（"Decompressing"）
- 有**版本号**与**密码保护**

**不做的部分**：没有样本文件与格式文档时，我不会写一个「读自己写的、
但读不了真实 nb3」的解析器。那比不做更糟 —— 用户会以为能恢复，实际打不开。

**需要的输入**才能实现 `nb3` 读取：
1. 一个真实的 `.nb3` 样本（含简单表结构和少量数据）
2. 对应数据库的可导出内容（用于对照）
3. 最好有同版本的 `.nb3` 生成 + 恢复行为记录

有了这些，可以在 `docs/nb3-format.md` 里记录逆向结论，再实现解析。

---

## 三、uvcat 的备份格式（自研，开放）

设计目标：**纯文本可审计、跨库一致、可增量推导**。

```
backup-2026-12-11T05-30-00/
├── manifest.json          # 元信息：版本、时间、库名、表清单、校验和
├── schema/
│   ├── users.sql          # 建表语句（含索引、外键、注释）
│   └── orders.sql
└── data/
    ├── users.tsv.gz       # 行数据（TSV + gzip，按列顺序）
    └── orders.tsv.gz
```

`manifest.json`：
```json
{
  "format": "uvcat-backup",
  "version": 1,
  "created_at": "2026-12-11T05:30:00Z",
  "source": {"backend": "mysql", "schema": "uvcat_test"},
  "tables": [
    {"name": "users", "rows": 3, "schema_sha256": "...", "data_sha256": "..."}
  ]
}
```

理由：
- SQL 文本 + TSV 是**人类可读、可 diff、可部分恢复**的
- 不绑定某个数据库的私有格式，Postgres/SQLite 用同一套布局
- 校验和让「备份是否完整」可验证

### 与 nb3 的关系

| 格式 | 读 | 写 |
|---|---|---|
| uvcat 自有格式 | ✅ `BackupService::backup_schema` | ✅ 同左 |
| `.nb3` | ✅ `Nb3Reader::read_metadata`（`src/db/nb3.cpp:232`） | ✅ `Nb3Writer::write_schema`（`src/db/nb3_writer.cpp:180`） |
| SQL 转储 | ✅ `BackupService::dump_sql` | ✅ 同左 |
| CSV | ✅ `POST /api/export` | ✅ 同左 |

---

## 四、服务接口设计（后端无关）

```cpp
// 备份
class BackupService {
  // 生成备份到目录
  bool backup(const std::string& schema, const std::string& out_dir,
              const BackupOptions& opt, BackupReport* report, std::string* err);
  // 从备份恢复
  bool restore(const std::string& backup_dir, const std::string& schema,
               const RestoreOptions& opt, BackupReport* report, std::string* err);
};

// 结构同步：比较两个 schema，产出 DDL 变更脚本
class StructSyncService {
  bool diff(const std::string& src_schema, const std::string& dst_schema,
            std::vector<SchemaDiff>* out, std::string* err);
  bool generate_ddl(const std::vector<SchemaDiff>& diffs, std::string* ddl,
                    std::string* err);
};

// 数据同步：比较两库同表数据，产出变更
class DataSyncService {
  bool diff(const std::string& src, const std::string& dst,
            const std::string& table, const SyncOptions& opt,
            std::vector<RowDiff>* out, std::string* err);
  bool apply(const std::vector<RowDiff>& diffs, const std::string& dst,
             const std::string& table, SyncReport* report, std::string* err);
};
```

三者都只依赖 `DbSession` + `MetadataProvider`，因此**天然支持所有后端**。

---

## 五、依赖的外部工具

参考实现内置 mysqldump/pg_dump 同类能力。uvcat 的选择：

| 方案 | 优点 | 缺点 |
|---|---|---|
| 内置（自己写 SQL 导出） | 无外部依赖、可控 | 复杂类型（GEOMETRY 等）要自己处理 |
| 调用 `mysqldump` | 完整、成熟 | 需要系统安装、跨库不统一 |

**计划：内置为主，外部工具作为可选加速。**

- MySQL：内置（`SHOW CREATE TABLE` + `SELECT *` 分块）
- 需要调用 `mysqldump` 时作为 `--use-native-dump` 选项

---

## 六、实施顺序

1. `BackupService`：导出 schema.sql + data.tsv.gz（自有格式）
2. `RestoreService`：从自有格式恢复
3. `StructSyncService`：基于 `MetadataProvider` 对比表/列/索引/外键
4. `DataSyncService`：基于主键对比行数据
5. SQL 转储导入/导出
6. `.nb3` 读取（**需要样本**）

---

## 七、状态

| 项 | 状态 |
|---|---|
| 设计文档 | ✅ 本文 |
| 备份（自有格式） | ✅ `backup_schema`，`verify_backup` F1–F2 |
| 恢复 | 🚧 `BackupService::restore` 已实现，无路由 |
| 结构同步 | ✅ `verify_sync` S1–S8、`verify_struct_full` 21 项 |
| 数据同步 | ✅ `verify_sync` T1–T7、`verify_transfer_matrix` 128 项 |
| nb3 读取 | ✅ `verify_nb3` N8–N9 |
| nb3 写入 | ✅ `verify_nb3` N1–N6、`verify_nb3_multi`（见 `docs/NB3-VERIFICATION.md`） |
