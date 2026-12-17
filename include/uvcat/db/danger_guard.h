#pragma once
#include <string>

namespace uvcat {

struct GuardConfig {
  bool enabled = false;
  bool block_drop_database = true;
  bool block_delete_without_where = true;
  bool block_update_without_where = true;
  bool block_truncate = true;
  bool block_system_settings = true;
};

struct GuardVerdict {
  bool blocked = false;
  std::string rule;    ///< drop_database / delete_without_where / update_without_where / truncate / system_settings
  std::string reason;
  std::string risk;    ///< critical / high / medium / low
};

/// 危险 SQL 检测（is_enabled=true 时按 config 拦截；false 仅分析风险）
GuardVerdict analyze_dangerous_sql(const std::string& sql, const GuardConfig& cfg,
                                   bool enforce);
/// 非 SQL 路由的操作检查（object/op drop database、set_variable 等）
GuardVerdict analyze_dangerous_op(const std::string& op, const std::string& kind,
                                  const GuardConfig& cfg, bool enforce);

}  // namespace uvcat
