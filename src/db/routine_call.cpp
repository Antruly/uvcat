/**
 * 存储过程 / 函数调用与调试能力探测实现 —— 见 include/uvcat/db/routine_call.h。
 */
#include "uvcat/db/routine_call.h"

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

RoutineCallResult fail(const std::string& code, const std::string& msg) {
  RoutineCallResult r;
  r.code = code;
  r.error = msg;
  r.unsupported = (code == "unsupported");
  return r;
}

}  // namespace

DebugCapability debug_capabilities(DbKind kind, DbSession& sess) {
  DebugCapability c;
  c.backend = sess.backend();
  if (kind == DbKind::Oracle) {
    c.supported = true;
    ResultSet rs = sess.query(
        "SELECT COUNT(*) FROM all_objects WHERE object_name='DBMS_DEBUG' "
        "AND object_type='PACKAGE'");
    if (rs.ok && !rs.rows.empty()) {
      long long n = 0;
      try { n = std::stoll(rs.rows[0][0]); } catch (...) { n = 0; }
      c.available = n > 0;
      c.detail = c.available
                     ? "DBMS_DEBUG 包可用；仍需当前用户 EXECUTE 权限与对象调试信息"
                     : "未找到 DBMS_DEBUG 包";
    } else {
      c.detail = "查询 all_objects 失败: " + rs.error;
    }
    if (!c.available)
      c.reason = "Oracle PL/SQL Debugger 需要 DBMS_DEBUG 包与调试权限";
    return c;
  }
  if (kind == DbKind::PostgreSQL) {
    c.supported = true;
    ResultSet inst = sess.query(
        "SELECT COUNT(*) FROM pg_extension WHERE extname='pldbgapi'");
    ResultSet avail = sess.query(
        "SELECT COUNT(*) FROM pg_available_extensions WHERE name='pldbgapi'");
    bool installed = false, available_ext = false;
    if (inst.ok && !inst.rows.empty()) {
      try { installed = std::stoll(inst.rows[0][0]) > 0; } catch (...) {}
    }
    if (avail.ok && !avail.rows.empty()) {
      try { available_ext = std::stoll(avail.rows[0][0]) > 0; } catch (...) {}
    }
    c.available = installed;
    c.detail = std::string("pldbgapi 扩展: installed=") +
               (installed ? "true" : "false") +
               ", available_in_server=" + (available_ext ? "true" : "false");
    if (!installed)
      c.reason = available_ext
                     ? "服务器有 pldbgapi 扩展包但尚未 CREATE EXTENSION pldbgapi"
                     : "服务器未提供 pldbgapi 扩展";
    return c;
  }
  c.supported = false;
  c.available = false;
  c.reason = "单步调试仅支持 Oracle PL/SQL 与 PostgreSQL PL/pgSQL（"
             "当前后端不支持）";
  return c;
}

RoutineCallResult call_routine(DbKind kind, DbSession& sess,
                               MetadataProvider& meta,
                               const std::string& schema,
                               const std::string& name,
                               const std::string& type,
                               const std::vector<std::string>& params) {
  if (schema.empty() || name.empty())
    return fail("bad_request", "缺少 schema / name");
  if (kind == DbKind::SQLite || kind == DbKind::Redis ||
      kind == DbKind::MongoDB || kind == DbKind::Snowflake)
    return fail("unsupported", "该后端不支持存储过程/函数调用");
  std::string rtype = upper_s(type);
  std::string actual = name;
  if (kind == DbKind::SQLServer) {
    if (rtype.empty()) rtype = "PROCEDURE";
  } else {
    std::vector<RoutineInfo> routines;
    std::string err;
    if (!meta.list_routines(schema, &routines, &err))
      return fail("failed", "读取例程列表失败: " + err);
    bool found = false;
    for (const auto& r : routines) {
      if (ieq(r.name, name) && (rtype.empty() || upper_s(r.type) == rtype)) {
        actual = r.name;
        if (rtype.empty()) rtype = upper_s(r.type);
        found = true;
        break;
      }
    }
    if (!found) return fail("not_found", "例程不存在: " + name);
  }
  if (rtype != "PROCEDURE" && rtype != "FUNCTION")
    return fail("bad_request", "type 只支持 PROCEDURE / FUNCTION");
  RoutineCallResult res;
  res.schema = schema;
  res.name = actual;
  res.type = rtype;
  const std::string qn = meta.quote_ident(schema) + "." + meta.quote_ident(actual);
  std::vector<std::string> ph;
  for (size_t i = 0; i < params.size(); ++i)
    ph.push_back(meta.placeholder(i + 1));
  std::string arglist;
  for (size_t i = 0; i < ph.size(); ++i) {
    if (i) arglist += ", ";
    arglist += ph[i];
  }
  std::string sql;
  if (kind == DbKind::Oracle) {
    if (rtype == "FUNCTION") sql = "SELECT " + qn + "(" + arglist + ") FROM DUAL";
    else sql = "BEGIN " + qn + "(" + arglist + "); END;";
  } else if (kind == DbKind::SQLServer) {
    if (rtype == "FUNCTION") sql = "SELECT " + qn + "(" + arglist + ")";
    else sql = "EXEC " + qn + " " + arglist;
  } else if (kind == DbKind::PostgreSQL) {
    if (rtype == "FUNCTION") sql = "SELECT " + qn + "(" + arglist + ")";
    else sql = "CALL " + qn + "(" + arglist + ")";
  } else {  // MySQL / MariaDB
    if (rtype == "FUNCTION") sql = "SELECT " + qn + "(" + arglist + ")";
    else sql = "CALL " + qn + "(" + arglist + ")";
  }
  res.sql = sql;
  ResultSet rs = params.empty() ? sess.query(sql) : sess.query(sql, params);
  if (!rs.ok) {
    res.code = "failed";
    res.error = rs.error.empty() ? "例程调用失败" : rs.error;
    res.elapsed_ms = rs.elapsed_ms;
    return res;
  }
  res.ok = true;
  res.affected_rows = (rs.affected_rows == static_cast<uint64_t>(-1)) ? 0 : rs.affected_rows;
  res.elapsed_ms = rs.elapsed_ms;
  for (const auto& c : rs.columns) res.columns.push_back(c.name);
  res.rows = rs.rows;
  return res;
}

}  // namespace uvcat
