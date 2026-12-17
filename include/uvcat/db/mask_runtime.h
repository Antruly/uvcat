#pragma once
/**
 * 脱敏模板运行时：扫描生成模板（含数据类别 number/string/date）、模板规范化，
 * 以及隐私模式查询 / 脱敏导出 / 脱敏备份共用的实时脱敏引擎。
 */
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "uvcat/db/metadata.h"
#include "uvcat/db/session.h"
#include "uvcat/types.h"

namespace uvcat {

/// 数据类别：number / string / date / binary / other
std::string mask_data_class(const ColumnInfo& col);

/// 规范化/校验模板 spec（rules/tables/global_keywords...）
bool normalize_mask_template(const nlohmann::json& in, nlohmann::json* out,
                             std::string* err);

/// 一键扫描 schema：按列名/注释/类型 + 全局关键词自动匹配敏感列，
/// 生成模板（每个表都有对应表模板条目与 record_columns）。
nlohmann::json scan_mask_template(DbKind kind, DbSession& sess,
                                  MetadataProvider& meta,
                                  const std::string& schema,
                                  const nlohmann::json& global_keywords,
                                  const std::vector<std::string>& tables,
                                  const std::string& connection_id,
                                  const std::string& connection_name,
                                  std::string* err);

class MaskRuntime {
 public:
  MaskRuntime();
  ~MaskRuntime();
  bool load(const nlohmann::json& spec, std::string* err);
  bool active() const { return !rules_.empty(); }
  size_t rule_count() const { return rules_.size(); }
  const std::string& salt() const { return salt_; }

  /// 原地脱敏 ResultSet 行（按列名 + SQL 里引用的表 + schema 匹配规则）
  void mask_result(ResultSet* rs, const std::string& sql,
                   const std::string& schema) const;

  /// 按 schema/table/column 脱敏单个值（备份/导出用；未命中规则原样返回）
  std::string mask_cell(const std::string& schema, const std::string& table,
                        const std::string& column,
                        const std::string& value) const;

  /// 按结果列名 + 表提示脱敏单个值（流式导出用）
  std::string mask_value_for(const std::string& schema,
                             const std::vector<std::string>& tables_hint,
                             const std::string& column,
                             const std::string& value) const;

  /// 根据结果列与 SQL/schema 解析每列应使用的 category（空 = 不脱敏）
  std::vector<std::string> categories_for_columns(
      const std::vector<ColumnMeta>& cols, const std::string& sql,
      const std::string& schema) const;

  /// 从 SQL 里提取 FROM/JOIN/UPDATE/INTO 引用的表名（小写，去引号/库前缀）
  static std::vector<std::string> extract_tables(const std::string& sql);

 private:
  struct Rule {
    std::string schema, table, column, category, technique, data_class;
    bool enabled = true;
  };
  std::string find_category(const std::string& schema,
                            const std::vector<std::string>& tables,
                            const std::string& column) const;
  std::string apply_rule(const Rule& r, const std::string& value) const;
  std::vector<Rule> rules_;
  std::string salt_;
};

}  // namespace uvcat
