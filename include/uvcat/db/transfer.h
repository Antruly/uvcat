#pragma once
/**
 * 跨数据库数据传输模板（Transfer Template）
 *
 * 流程：
 *   1. POST /api/transfer/template：根据源/目标连接与库生成传输模板——
 *      表映射（源表→目标表）、字段自动映射（精确/大小写不敏感/去下划线规范名）、
 *      目标缺失表的跨方言建表 DDL 预览、可选脱敏规则；不写目标库。
 *   2. 用户确认/修改模板后 POST /api/transfer/apply：按模板建表 + 流式批量搬运数据。
 *
 * 适用于大数据量（百万级）跨库/跨后端传输：按单列主键 keyset 分批读取（复合主键/
 * 无主键回退 OFFSET 分页），按目标方言批量 INSERT（Oracle 单行批量绑定），
 * 每表完成后可选 COUNT 校验。支持 MySQL/MariaDB/PostgreSQL/SQLite/SQL Server/Oracle。
 */
#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "uvcat/db/metadata.h"
#include "uvcat/db/session.h"
#include "uvcat/types.h"

namespace uvcat {

struct TransferColumnSpec {
  std::string source_column;
  std::string target_column;
  std::string source_type;
  std::string target_type;
  bool auto_mapped = true;
  std::string mask_category;  ///< 非空时搬运时按该类别伪匿名化
};

struct TransferTableSpec {
  std::string source_table;
  std::string target_table;
  bool target_exists = false;
  bool create_table = true;
  std::vector<TransferColumnSpec> columns;
  std::vector<std::string> primary_key;  ///< 目标列名
  std::vector<std::string> warnings;
  std::vector<std::string> unmapped_source;
  std::vector<std::string> unmapped_target;
  std::string create_ddl;  ///< 目标缺失表时的建表/索引 DDL 预览
  uint64_t rows_estimate = 0;  ///< 源表行数估算（进度用）
};

struct TransferTemplate {
  std::string source_schema;
  std::string target_schema;
  std::string source_backend;
  std::string target_backend;
  bool include_structure = true;
  bool include_data = true;
  bool auto_map = true;
  bool create_tables = true;
  bool truncate = false;
  bool mask_enabled = false;
  std::string mask_salt;
  /// 冲突策略：insert（默认，冲突报错）/ skip / upsert / replace
  std::string conflict = "insert";
  bool verify_content = false;       ///< 搬运后抽样内容级比对
  size_t verify_sample_rows = 20;
  std::string where;
  uint64_t max_rows = 0;
  size_t batch_rows = 1000;
  std::vector<TransferTableSpec> tables;
  std::vector<std::string> warnings;
};

struct TransferPlanOptions {
  std::string source_schema;
  std::string target_schema;
  std::vector<std::string> tables;          ///< 空 = 源库全部基表
  std::map<std::string, std::string> table_map;  ///< 源表 -> 目标表
  /// 每表显式列映射：key 为源表名，value 为 {源列 -> 目标列}
  std::map<std::string, std::map<std::string, std::string>> column_maps;
  /// 全局列映射（对所有表生效，表级 column_maps 优先）
  std::map<std::string, std::string> global_column_map;
  bool auto_map = true;
  bool include_structure = true;
  bool include_data = true;
  bool create_tables = true;
  bool truncate = false;
  bool mask_enabled = false;
  bool mask_auto_rules = false;
  std::string mask_salt;
  std::string conflict = "insert";
  bool verify_content = false;
  size_t verify_sample_rows = 20;
  /// 显式脱敏类别：key 源表名，value {源列 -> category}
  std::map<std::string, std::map<std::string, std::string>> mask_categories;
  std::string where;
  uint64_t max_rows = 0;
  size_t batch_rows = 1000;
};

struct TransferTableResult {
  std::string source_table;
  std::string target_table;
  bool ok = false;
  bool created_table = false;
  bool truncated = false;
  bool verified = false;
  bool verify_skipped = false;
  std::string code;
  std::string error;
  uint64_t rows_read = 0;
  uint64_t rows_written = 0;
  uint64_t rows_inserted = 0;
  uint64_t rows_updated = 0;
  uint64_t rows_skipped = 0;
  uint64_t source_count = 0;
  uint64_t target_count = 0;
  bool content_verified = false;
  bool content_verify_skipped = false;
  uint64_t content_rows_checked = 0;
  uint64_t content_mismatches = 0;
  std::string content_detail;
  size_t columns_covered = 0;
  double elapsed_ms = 0;
  std::vector<std::string> errors;
  std::vector<std::string> warnings;
};

/// 单表断点续传检查点。
struct TransferTableCheckpoint {
  bool done = false;
  bool created_table = false;
  bool truncated = false;
  uint64_t rows_read = 0;
  uint64_t rows_written = 0;
  bool has_last_pk = false;
  std::string last_pk;
  uint64_t offset = 0;
};

/// 后台传输进度 / 取消 / 断点控制（可选；为 nullptr 时行为与原同步调用一致）。
struct TransferRunControl {
  /// 返回 true 时在当前批次边界停止（保留 checkpoint 供续传）。
  std::function<bool()> is_cancelled;
  /// 进度回调：当前表、表序号、已完成表数、累计读写行数、总行数估算、是否表完成。
  std::function<void(const std::string&, size_t, size_t, uint64_t, uint64_t,
                     uint64_t, bool)> on_progress;
  std::map<std::string, TransferTableCheckpoint> checkpoint_in;
  std::map<std::string, TransferTableCheckpoint> checkpoint_out;
};

struct TransferApplyReport {
  bool ok = false;
  bool cancelled = false;
  std::string code;
  std::string error;
  std::string source_schema, target_schema;
  std::string source_backend, target_backend;
  uint64_t tables_total = 0;
  uint64_t tables_ok = 0;
  uint64_t rows_read = 0;
  uint64_t rows_written = 0;
  uint64_t rows_inserted = 0;
  uint64_t rows_updated = 0;
  uint64_t rows_skipped = 0;
  double elapsed_ms = 0;
  std::vector<TransferTableResult> tables;
  std::vector<std::string> failures;
  std::vector<std::string> warnings;
};

/// 生成传输模板（只读元数据，不修改目标库）。
/// TransferTemplate JSON 序列化/反序列化（与 /api/transfer/template 响应同构）。
std::string transfer_template_serialize(const TransferTemplate& t);
bool transfer_template_deserialize(const std::string& json, TransferTemplate* t,
                                   std::string* err);

TransferTemplate build_transfer_template(DbKind src_kind, MetadataProvider& src_meta,
                                         DbKind dst_kind, MetadataProvider& dst_meta,
                                         const TransferPlanOptions& opt,
                                         std::string* err);

/// 生成某张目标缺失表的建表 + 索引 DDL（供模板预览/测试使用）。
std::string build_transfer_table_ddl(DbKind src_kind, MetadataProvider& src_meta,
                                     DbKind dst_kind, MetadataProvider& dst_meta,
                                     const TransferTemplate& tmpl,
                                     const TransferTableSpec& table,
                                     std::set<std::string>* used_index_names,
                                     std::vector<std::string>* warnings);

/// 按模板执行传输（建表 + 流式数据搬运 + 可选 COUNT 校验）。
TransferApplyReport apply_transfer(DbKind src_kind, DbSession& src_sess,
                                   MetadataProvider& src_meta, DbKind dst_kind,
                                   DbSession& dst_sess, MetadataProvider& dst_meta,
                                   const TransferTemplate& tmpl,
                                   bool include_structure, bool include_data,
                                   bool continue_on_error, bool verify,
                                   std::string* ddl_out = nullptr,
                                   TransferRunControl* ctrl = nullptr);

}  // namespace uvcat
