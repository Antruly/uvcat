#pragma once
/**
 * 表维护（Maintenance）—— 对标 Navicat 表右键 Maintenance。
 *
 * 统一动作：
 *   analyze  统计信息更新（MySQL ANALYZE TABLE / PG ANALYZE /
 *            SQL Server UPDATE STATISTICS / Oracle ANALYZE COMPUTE STATISTICS /
 *            SQLite ANALYZE）
 *   check    完整性检查（MySQL CHECK TABLE / SQLite PRAGMA integrity_check /
 *            SQL Server DBCC CHECKTABLE / Oracle ANALYZE VALIDATE STRUCTURE；
 *            PG 无对应动作 → UNSUPPORTED）
 *   optimize 优化（MySQL OPTIMIZE TABLE / PG VACUUM (ANALYZE) /
 *            SQL Server ALTER INDEX ALL REBUILD / SQLite PRAGMA optimize；
 *            Oracle 无对应单表动作 → UNSUPPORTED）
 *   repair   修复（仅 MySQL REPAIR TABLE；其余 UNSUPPORTED）
 *   vacuum   PG VACUUM / SQLite VACUUM
 *   reindex  PG/SQLite REINDEX TABLE / SQL Server ALTER INDEX ALL REBUILD
 *
 * 表名先按元数据校验并解析实际大小写；SQL 只拼 quote_ident 后的标识符。
 * 执行结果按通用 columns/rows 返回；Redis/MongoDB → unsupported。
 */
#include <string>
#include <vector>

#include "uvcat/db/metadata.h"
#include "uvcat/db/session.h"
#include "uvcat/types.h"

namespace uvcat {

struct MaintenanceResult {
  bool ok = false;
  bool unsupported = false;
  std::string code;   ///< bad_request / unsupported / not_found / failed
  std::string error;
  std::string action;
  std::string schema;
  std::string table;
  std::string sql;
  std::vector<std::string> columns;
  std::vector<std::vector<std::string>> rows;
};

MaintenanceResult run_maintenance(DbKind kind, DbSession& sess,
                                  MetadataProvider& meta,
                                  const std::string& schema,
                                  const std::string& table,
                                  const std::string& action);

}  // namespace uvcat
