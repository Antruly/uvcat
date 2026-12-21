#pragma once
/**
 * 结构同步 / 数据同步 —— 对标 参考实现「工具」菜单。
 *
 * 两个服务都只依赖 MetadataProvider / DbSession，因此对 MySQL / MariaDB /
 * PostgreSQL / SQLite 通用（Redis / MongoDB 不适用）。
 *
 * 安全模型：
 *   - **只生成变更脚本，不自动执行**（dry-run 默认）
 *   - 执行必须显式传 confirm=true
 *   - 所有 DDL 都走参数化或严格的标识符转义
 */
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "uvcat/db/metadata.h"
#include "uvcat/db/session.h"

namespace uvcat {

// ==================== 结构同步 ====================

enum class StructDiffKind {
  TableMissing,     ///< 目标库没有这张表
  TableExtra,       ///< 目标库多出的表
  ColumnMissing,    ///< 目标表缺这一列
  ColumnExtra,      ///< 目标表多这一列
  ColumnTypeDiff,   ///< 列类型不同
  ColumnNullDiff,   ///< 可空性不同
  ColumnDefaultDiff,///< 默认值不同
  IndexMissing,     ///< 目标缺索引
  IndexExtra,       ///< 目标多索引
  ForeignKeyMissing,
  ForeignKeyExtra,
  ViewMissing,
  ViewExtra,
  ViewChanged,       ///< 视图定义不同 → CREATE OR REPLACE VIEW
  RoutineMissing,    ///< 目标缺过程/函数
  RoutineChanged,    ///< 过程/函数定义不同
  RoutineExtra,      ///< 目标多出过程/函数
  ConstraintMissing, ///< 缺约束（主键/唯一/检查）
  ConstraintExtra,
};

inline const char* to_string(StructDiffKind k) {
  switch (k) {
    case StructDiffKind::TableMissing:      return "table_missing";
    case StructDiffKind::TableExtra:        return "table_extra";
    case StructDiffKind::ColumnMissing:     return "column_missing";
    case StructDiffKind::ColumnExtra:       return "column_extra";
    case StructDiffKind::ColumnTypeDiff:    return "column_type_diff";
    case StructDiffKind::ColumnNullDiff:    return "column_null_diff";
    case StructDiffKind::ColumnDefaultDiff: return "column_default_diff";
    case StructDiffKind::IndexMissing:      return "index_missing";
    case StructDiffKind::IndexExtra:        return "index_extra";
    case StructDiffKind::ForeignKeyMissing: return "fk_missing";
    case StructDiffKind::ForeignKeyExtra:   return "fk_extra";
    case StructDiffKind::ViewMissing:       return "view_missing";
    case StructDiffKind::ViewExtra:         return "view_extra";
    case StructDiffKind::ViewChanged:       return "view_changed";
    case StructDiffKind::RoutineMissing:    return "routine_missing";
    case StructDiffKind::RoutineChanged:    return "routine_changed";
    case StructDiffKind::RoutineExtra:      return "routine_extra";
    case StructDiffKind::ConstraintMissing: return "constraint_missing";
    case StructDiffKind::ConstraintExtra:   return "constraint_extra";
  }
  return "unknown";
}

struct StructDiff {
  StructDiffKind kind;
  std::string table;
  std::string column;      ///< 列/索引/外键名
  std::string source_value;///< 源值（如类型）
  std::string target_value;///< 目标值
  std::string note;        ///< 补充说明
};

struct StructSyncOptions {
  bool include_tables = true;
  bool include_views = true;
  bool include_indexes = true;
  bool include_foreign_keys = true;
  bool include_drops = false;   ///< 是否生成 DROP 删除多余的表/列/索引
  bool include_routines = true; ///< 同步存储过程 / 函数
};

struct StructSyncReport {
  std::vector<StructDiff> diffs;
  std::string ddl_script;       ///< 生成的变更脚本
  uint64_t changes = 0;
  std::vector<std::string> warnings;
};

class StructSyncService {
 public:
  /// 比较两个库的结构。
  ///   src: 源库（要同步到的目标）
  ///   dst: 目标库（将被修改）
  StructSyncService(DbSession& src_session, MetadataProvider& src_meta,
                    DbSession& dst_session, MetadataProvider& dst_meta)
      : src_sess_(src_session), src_meta_(src_meta),
        dst_sess_(dst_session), dst_meta_(dst_meta) {}

  bool diff(const std::string& src_schema, const std::string& dst_schema,
            const StructSyncOptions& opt, StructSyncReport* report,
            std::string* err);

  /// 执行生成的脚本（需显式调用）
  bool apply(const std::string& ddl_script,
             std::vector<std::string>* failures, std::string* err);

 private:
  DbSession& src_sess_;
  MetadataProvider& src_meta_;
  DbSession& dst_sess_;
  MetadataProvider& dst_meta_;
};

// ==================== 数据同步 ====================

struct DataSyncBatch;

enum class RowDiffKind { MissingInTarget, ExtraInTarget, ValueDiff };

struct RowDiff {
  RowDiffKind kind;
  std::string table;
  std::string key;                  ///< 主键值
  std::vector<std::string> values;  ///< 源行值
  std::vector<std::string> old_values; ///< 目标行值（ValueDiff 时）
};

/// 冲突处理策略（同一个主键在源和目标都存在但值不同）
enum class ConflictMode {
  Update,        ///< 生成 UPDATE（默认）
  DeleteInsert,  ///< 先 DELETE 再 INSERT（适合有触发器/复杂列的情况）
};

struct DataSyncOptions {
  /// 比较的表（空 = 所有表）
  std::vector<std::string> tables;
  /// 单表最多比较多少行（防止内存爆）
  size_t max_rows = 100000;
  /// 是否生成 DELETE（目标多出的行）
  bool include_deletes = false;
  /// 同主键值不同时的处理方式
  ConflictMode conflict = ConflictMode::Update;
  /// 可选源/目标过滤条件（原始 WHERE 片段，不含 WHERE 关键字）；同时作用于
  /// 源表与目标表的 SELECT，只比较/同步满足条件的行。
  std::string where;
  /// 可选列映射：源列名 -> 目标列名（同主键/同数据，仅列名不同时使用）。
  /// 未列出的列按同名映射；主键列也需在映射中给出目标列名（若不同名）。
  std::map<std::string, std::string> column_map;
  /// 可选表映射：源表名 -> 目标表名（目标不存在同名表时）。
  std::map<std::string, std::string> table_map;
  /// 开启自动列映射：column_map 为空时按精确/大小写不敏感/去下划线规范名
  /// 自动匹配源列与目标表列；目标表不存在时按同名映射。
  bool auto_column_map = false;
  /// 流式比对/同步（单列主键、conflict=Update 时按主键 keyset 分批读取，
  /// 每批只查目标对应主键行并生成该批批次；避免整表读入内存）。
  bool streaming = false;
  size_t stream_chunk_rows = 2000;
  /// 流式模式下每批生成后回调（返回 false 中止，如取消/应用失败）。
  /// 为空时批次不保留（仅统计），避免大表占内存。
  std::function<bool(const std::vector<DataSyncBatch>&)> on_batches;
  std::function<bool()> is_cancelled;
  std::function<void(const std::string&, uint64_t, uint64_t, uint64_t,
                     uint64_t)> on_progress;
  /// 执行时每多少个事务提交一次（0 = 单个事务包全部）
  size_t commit_batch = 500;
};

/// 结构化批量写入（单一参数化 SQL + 多行绑定值，apply_batches 用
/// execute_batch 只 prepare 一次批量执行，避免逐行拼接 SQL / 逐条 prepare）。
struct DataSyncBatch {
  std::string sql;
  std::vector<std::vector<DbSession::BatchValue>> rows;
  size_t cols = 0;
  bool insert = false;
  /// 参数顺序对应的目标列类型（用于 Oracle DATE/TIMESTAMP 绑定归一化）。
  std::vector<std::string> col_types;
};

/// 单表数据差异统计（供前端「先比对差异」展示）。
struct DataSyncTableStat {
  std::string table;
  uint64_t compared = 0;
  uint64_t inserts = 0;
  uint64_t updates = 0;
  uint64_t deletes = 0;
};

struct DataSyncReport {
  bool cancelled = false;
  bool script_truncated = false;
  std::vector<RowDiff> diffs;
  std::string sql_script;
  uint64_t rows_compared = 0;
  uint64_t inserts = 0;
  uint64_t updates = 0;
  uint64_t deletes = 0;
  std::vector<DataSyncTableStat> table_stats;
  std::vector<std::string> warnings;
  /// conflict=Update 时收集的结构化批量操作（Insert/Update/Delete 按表分组）；
  /// DeleteInsert 仍走脚本（保持先删后插顺序）。
  std::vector<DataSyncBatch> batches;
};

class DataSyncService {
 public:
  DataSyncService(DbSession& src_session, MetadataProvider& src_meta,
                  DbSession& dst_session, MetadataProvider& dst_meta)
      : src_sess_(src_session), src_meta_(src_meta),
        dst_sess_(dst_session), dst_meta_(dst_meta) {}

  /// 按主键比较两库同表数据，生成 INSERT/UPDATE 语句
  bool diff(const std::string& src_schema, const std::string& dst_schema,
            const DataSyncOptions& opt, DataSyncReport* report,
            std::string* err);

  /// 执行生成的 SQL（需显式调用）
  bool apply(const std::string& sql_script,
             std::vector<std::string>* failures, std::string* err,
             size_t commit_batch = 500);

  /// 执行 `diff()` 收集的结构化批量操作：每条 SQL 用 execute_batch 一次
  /// prepare、逐行绑定，按 commit_batch 分事务提交（0 = 每个批次一条事务）。
  bool apply_batches(const std::vector<DataSyncBatch>& batches,
                     std::vector<std::string>* failures, std::string* err,
                     size_t commit_batch = 500);

 private:
  DbSession& src_sess_;
  MetadataProvider& src_meta_;
  DbSession& dst_sess_;
  MetadataProvider& dst_meta_;
};

}  // namespace uvcat
