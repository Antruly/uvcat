/**
 * 表维护实现 —— 见 include/uvcat/db/maintenance.h。
 */
#include "uvcat/db/maintenance.h"

#include <algorithm>
#include <cctype>

namespace uvcat {

namespace {

std::string upper_s(std::string s) {
  for (char& c : s)
    c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  return s;
}

bool ieq(const std::string& a, const std::string& b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i)
    if (std::tolower(static_cast<unsigned char>(a[i])) !=
        std::tolower(static_cast<unsigned char>(b[i])))
      return false;
  return true;
}

MaintenanceResult fail(const std::string& code, const std::string& msg) {
  MaintenanceResult r;
  r.code = code;
  r.error = msg;
  r.unsupported = (code == "unsupported");
  return r;
}

}  // namespace

MaintenanceResult run_maintenance(DbKind kind, DbSession& sess,
                                  MetadataProvider& meta,
                                  const std::string& schema,
                                  const std::string& table,
                                  const std::string& action) {
  MaintenanceResult r;
  r.action = action;
  r.schema = schema;
  r.table = table;
  const std::string act = upper_s(action);
  if (schema.empty() || table.empty() || act.empty())
    return fail("bad_request", "缺少 schema / table / action");
  if (kind != DbKind::MySQL && kind != DbKind::MariaDB &&
      kind != DbKind::PostgreSQL && kind != DbKind::SQLite &&
      kind != DbKind::SQLServer && kind != DbKind::Oracle)
    return fail("unsupported", "该后端不支持表维护");
  bool known = act == "ANALYZE" || act == "CHECK" || act == "OPTIMIZE" ||
               act == "REPAIR" || act == "VACUUM" || act == "REINDEX";
  if (!known) return fail("bad_request", "未知维护动作: " + action);

  std::vector<TableInfo> tables;
  std::string err;
  if (!meta.list_tables(schema, &tables, &err))
    return fail("failed", "读取表列表失败: " + err);
  std::string actual_schema = schema;
  std::string actual_table;
  for (const auto& t : tables) {
    if (ieq(t.name, table)) { actual_table = t.name; break; }
  }
  if (actual_table.empty())
    return fail("not_found", "表不存在: " + schema + "." + table);
  r.table = actual_table;
  const std::string tbl = meta.quote_ident(actual_schema) + "." +
                          meta.quote_ident(actual_table);
  std::string sql;
  if (kind == DbKind::MySQL || kind == DbKind::MariaDB) {
    if (act == "ANALYZE") sql = "ANALYZE TABLE " + tbl;
    else if (act == "CHECK") sql = "CHECK TABLE " + tbl;
    else if (act == "OPTIMIZE") sql = "OPTIMIZE TABLE " + tbl;
    else if (act == "REPAIR") sql = "REPAIR TABLE " + tbl;
    else return fail("unsupported", "MySQL 不支持维护动作: " + action);
  } else if (kind == DbKind::PostgreSQL) {
    if (act == "ANALYZE") sql = "ANALYZE " + tbl;
    else if (act == "VACUUM") sql = "VACUUM (ANALYZE) " + tbl;
    else if (act == "OPTIMIZE") sql = "VACUUM (ANALYZE) " + tbl;
    else if (act == "REINDEX") sql = "REINDEX TABLE " + tbl;
    else return fail("unsupported", "PostgreSQL 不支持维护动作: " + action);
  } else if (kind == DbKind::SQLite) {
    if (act == "ANALYZE") sql = "ANALYZE " + meta.quote_ident(actual_table);
    else if (act == "CHECK") sql = "PRAGMA integrity_check";
    else if (act == "OPTIMIZE") sql = "PRAGMA optimize";
    else if (act == "VACUUM") sql = "VACUUM";
    else if (act == "REINDEX") sql = "REINDEX " + meta.quote_ident(actual_table);
    else return fail("unsupported", "SQLite 不支持维护动作: " + action);
  } else if (kind == DbKind::SQLServer) {
    if (act == "ANALYZE") sql = "UPDATE STATISTICS " + tbl;
    else if (act == "CHECK")
      sql = "DBCC CHECKTABLE (" +
            meta.quote_literal(actual_schema + "." + actual_table) +
            ") WITH NO_INFOMSGS";
    else if (act == "OPTIMIZE" || act == "REINDEX")
      sql = "ALTER INDEX ALL ON " + tbl + " REBUILD";
    else return fail("unsupported", "SQL Server 不支持维护动作: " + action);
  } else {  // Oracle
    if (act == "ANALYZE") sql = "ANALYZE TABLE " + tbl + " COMPUTE STATISTICS";
    else if (act == "CHECK")
      sql = "ANALYZE TABLE " + tbl + " VALIDATE STRUCTURE";
    else return fail("unsupported", "Oracle 不支持维护动作: " + action);
  }
  r.sql = sql;
  ResultSet rs = sess.query(sql);
  if (!rs.ok) return fail("failed", rs.error.empty() ? "维护语句执行失败" : rs.error);
  for (const auto& c : rs.columns) r.columns.push_back(c.name);
  r.rows = rs.rows;
  r.ok = true;
  return r;
}

}  // namespace uvcat
