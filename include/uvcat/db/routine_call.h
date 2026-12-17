#pragma once
/**
 * 存储过程 / 函数调用 —— 对标 Navicat 的 Run Procedure / Function 与
 * Debugger 入口的执行能力（真正的单步调试依赖数据库侧调试扩展，本接口
 * 只负责参数化调用并返回结果集；`/api/debug/capabilities` 另行报告
 * Oracle DBMS_DEBUG / PG pldbgapi 是否可用）。
 *
 * 调用 SQL（参数全部走 DbSession::query 的绑定参数，不拼字面量）：
 *   MySQL:    PROCEDURE CALL schema.name(?,...)，FUNCTION SELECT schema.name(?,...)
 *   PG:       PROCEDURE CALL schema.name($1,...)，FUNCTION SELECT schema.name($1,...)
 *   SQL Server: PROCEDURE EXEC schema.name ?, ?，FUNCTION SELECT schema.name(?,...)
 *   Oracle:   PROCEDURE BEGIN schema.name(:1,...); END;，
 *             FUNCTION SELECT schema.name(:1,...) FROM DUAL
 *   SQLite/Redis/MongoDB: unsupported
 *
 * 存在性校验：先按元数据 list_routines 查找并解析实际大小写；SQL Server
 * 元数据尚未列出例程时跳过存在性校验（直接按调用执行）。
 */
#include <cstdint>
#include <string>
#include <vector>

#include "uvcat/db/metadata.h"
#include "uvcat/db/session.h"
#include "uvcat/types.h"

namespace uvcat {

struct RoutineCallResult {
  bool ok = false;
  bool unsupported = false;
  std::string code;   ///< bad_request / unsupported / not_found / failed
  std::string error;
  std::string schema;
  std::string name;
  std::string type;   ///< PROCEDURE / FUNCTION
  std::string sql;
  std::vector<std::string> columns;
  std::vector<std::vector<std::string>> rows;
  uint64_t affected_rows = 0;
  uint64_t elapsed_ms = 0;
};

RoutineCallResult call_routine(DbKind kind, DbSession& sess,
                               MetadataProvider& meta,
                               const std::string& schema,
                               const std::string& name,
                               const std::string& type,
                               const std::vector<std::string>& params);

/// 调试支持探测结果。
struct DebugCapability {
  bool supported = false;
  bool available = false;
  std::string backend;
  std::string reason;
  std::string detail;
};

DebugCapability debug_capabilities(DbKind kind, DbSession& sess);

}  // namespace uvcat
