#pragma once
/**
 * 数据脱敏（Data Masking）—— 对标 Navicat 的 Data Masking → Mask Data in
 * Existing Tables。
 *
 * 对已有表的指定列按技术逐行改写，所有列名/值都走参数化 UPDATE，按主键
 * （或唯一索引）定位行：
 *   - substitution：string（保首尾字符、掩码字符、固定长度）、number（范围随机、
 *     可要求唯一）、datetime（范围随机）、enum（给定集合随机）
 *   - variance：数值按 ±percent% 抖动
 *   - hashing：md5 / sha1 / sha256（可加盐、可截断长度）
 *   - nulling：置 NULL 或空串
 *   - shuffling：列内非空值随机重排
 *   - lookup：映射替换（精确 / 子串 / 正则，可忽略大小写）
 *   - pseudonymize：确定性格式保持假名化（跨表一致，category 见下）
 *
 * 支持 dry_run（只回样本与计数，不写库）、事务（use_transaction）、
 * continue_on_error（跳过失败行并记录 errors）。MySQL/MariaDB、PostgreSQL、
 * SQLite、SQL Server、Oracle 通用；Redis / MongoDB 如实回 unsupported。
 * 表必须有主键或唯一索引才能安全脱敏（同 Navicat，避免一条 UPDATE 改多行）。
 */
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "uvcat/db/metadata.h"
#include "uvcat/db/session.h"
#include "uvcat/types.h"

namespace uvcat {

struct MaskLookupRule {
  std::string from;
  std::string to;
};

struct MaskColumnOptions {
  std::string name;       ///< 要脱敏的列名（必须存在于表里）
  std::string technique;  ///< substitution | variance | hashing | nulling | shuffling | lookup | pseudonymize
  std::string category;   ///< substitution: string|number|datetime|enum；pseudonymize: plate|vin|idcard|phone|name|org|address|engine|code|serial|ip|mac|email|secret|hex|text

  // substitution: string
  int preserve_first_chars = 0;
  int preserve_last_chars = 0;
  std::string mask_char = "*";
  int mask_length = 0;  ///< >0 固定掩码段长度
  // substitution: number
  double min = 0;
  double max = 100;
  int decimals = 0;
  bool unique = false;
  // substitution: datetime
  std::string start = "2000-01-01";
  std::string end = "2030-12-31";
  bool with_time = false;
  // substitution: enum
  std::vector<std::string> values;
  // variance
  double percent = 10;
  // hashing
  std::string algorithm = "sha256";
  std::string salt;
  int length = 0;  ///< >0 截断十六进制串
  // nulling
  std::string null_value = "null";  ///< null | empty
  // lookup
  std::vector<MaskLookupRule> mapping;
  bool exact = true;
  bool case_sensitive = true;
  bool regex = false;
};

struct MaskOptions {
  std::string schema;
  std::string table;
  std::string where;  ///< 可选过滤（原始 WHERE 片段）
  std::vector<MaskColumnOptions> columns;
  bool dry_run = false;
  bool use_transaction = true;
  bool continue_on_error = false;
  uint64_t max_rows = 100000;  ///< 行数上限，超过直接失败
  size_t sample_limit = 10;    ///< dry_run 回传的样本行数上限
};

struct MaskCell {
  bool is_null = false;
  std::string value;
};

struct MaskSampleRow {
  std::vector<std::string> key_columns;
  std::vector<MaskCell> key_values;
  std::vector<std::string> columns;
  std::vector<MaskCell> before;
  std::vector<MaskCell> after;
};

struct MaskResult {
  bool ok = false;
  std::string code;   ///< unsupported / bad_request / no_primary_key / max_rows / failed / update_failed
  std::string error;
  std::string schema;
  std::string table;
  bool dry_run = false;
  uint64_t rows_scanned = 0;
  uint64_t rows_updated = 0;
  std::vector<std::string> column_names;
  std::vector<std::string> errors;  ///< continue_on_error 时的逐行错误（最多 100 条）
  std::vector<MaskSampleRow> sample;
  uint64_t elapsed_ms = 0;
};

MaskResult mask_table(DbKind kind, DbSession& sess, MetadataProvider& meta,
                      const MaskOptions& opt);

// ---------------------------------------------------------------------------
// 脱敏传输（Transfer masked data to another database）
// ---------------------------------------------------------------------------

struct MaskTransferOptions {
  std::string source_schema;
  std::string source_table;
  std::string target_schema;
  std::string target_table;
  std::string where;  ///< 源表过滤（原始 WHERE 片段）
  /// 要脱敏的列（其余列原样搬运）；可为空 = 只做原样搬运。
  std::vector<MaskColumnOptions> columns;
  bool truncate = false;           ///< 写目标前先清空目标表
  bool dry_run = false;
  bool use_transaction = true;
  bool continue_on_error = false;
  uint64_t max_rows = 100000;
  size_t batch_size = 200;
  size_t sample_limit = 10;
  uint64_t seed = 0;               ///< 0 = 随机种子；非 0 可复现
};

struct MaskTransferSampleRow {
  std::vector<std::string> columns;
  std::vector<MaskCell> before;
  std::vector<MaskCell> after;
};

struct MaskTransferResult {
  bool ok = false;
  std::string code;   ///< bad_request / max_rows / failed / insert_failed / tx_failed
  std::string error;
  std::string source_schema, source_table, target_schema, target_table;
  bool dry_run = false;
  uint64_t rows_read = 0;
  uint64_t rows_written = 0;
  size_t columns = 0;
  std::vector<std::string> column_names;
  std::vector<MaskTransferSampleRow> sample;
  std::vector<std::string> errors;
  uint64_t elapsed_ms = 0;
};

/// 从源表读出全部行 → 对指定列做脱敏 → 批量写入目标表（可同库可跨库/跨后端）。
/// 源表不要求有主键（读后写，不按行回写）。目标表必须包含源表的全部列名。
MaskTransferResult mask_transfer(DbKind src_kind, DbSession& src_sess,
                                 MetadataProvider& src_meta, DbKind dst_kind,
                                 DbSession& dst_sess, MetadataProvider& dst_meta,
                                 const MaskTransferOptions& opt);

// ---------------------------------------------------------------------------
// 整库脱敏（自动识别敏感列 + 跨表一致假名化）
// ---------------------------------------------------------------------------

struct MaskDatabaseOptions {
  std::string schema;
  std::vector<std::string> tables;   ///< 空 = 该 schema 全部基表；非空 = 只处理指定表
  bool auto_rules = true;            ///< 按列名/类型自动推断脱敏规则（默认 true）
  bool dry_run = false;
  bool use_transaction = true;
  bool continue_on_error = false;
  uint64_t max_rows = 100000;
  size_t sample_limit = 10;
  std::string salt;                  ///< 假名化盐值；空 = 固定内置盐
};

struct MaskDatabaseTableResult {
  std::string table;
  bool ok = false;
  std::string code;
  std::string error;
  uint64_t rows_scanned = 0;
  uint64_t rows_updated = 0;
  std::vector<MaskColumnOptions> columns;
  std::vector<std::string> errors;
  std::vector<MaskSampleRow> sample;
  uint64_t elapsed_ms = 0;
};

struct MaskDatabaseResult {
  bool ok = false;
  std::string code;                  ///< unsupported / bad_request / failed
  std::string error;
  std::string schema;
  bool dry_run = false;
  size_t tables_total = 0;
  size_t tables_masked = 0;
  size_t tables_skipped = 0;
  uint64_t rows_scanned = 0;
  uint64_t rows_updated = 0;
  uint64_t elapsed_ms = 0;
  std::vector<MaskDatabaseTableResult> tables;
};

/// 整库脱敏：遍历 schema 下基表，自动推断敏感列并复用 mask_table 原地脱敏。
/// 同一 schema 内使用相同 salt 的 pseudonymize 对同一原值产生一致假名。
MaskDatabaseResult mask_database(DbKind kind, DbSession& sess,
                                 MetadataProvider& meta,
                                 const MaskDatabaseOptions& opt);

}  // namespace uvcat
