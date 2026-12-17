/**
 * 服务器变量与状态实现 —— 见 include/uvcat/db/server_vars.h。
 *
 * 每个后端一段：先查视图，把 (name, value[, scope]) 统一取出；`q` 过滤在
 * C++ 侧做（不同后端的 LIKE 语义不一致，这里只做大小写不敏感子串匹配，
 * 行为跨后端一致）。查不到与查不了严格区分。
 */
#include "uvcat/db/server_vars.h"

#include <cctype>
#include <cerrno>
#include <cstdlib>

namespace uvcat {

namespace {

std::string cell(const ResultSet& rs, size_t r, size_t c) {
  if (r >= rs.rows.size() || c >= rs.rows[r].size()) return {};
  return rs.rows[r][c] == "\\N" ? std::string() : rs.rows[r][c];
}

std::string lower_ascii(std::string s) {
  for (char& c : s) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return s;
}

bool contains_ci(const std::string& hay, const std::string& needle_lower) {
  if (needle_lower.empty()) return true;
  return lower_ascii(hay).find(needle_lower) != std::string::npos;
}

ServerVariableList unsupported(DbKind kind, const std::string& msg) {
  ServerVariableList r;
  r.code = "unsupported";
  r.error = msg;
  r.backend = to_string(kind);
  return r;
}

ServerVariableList failed(const std::string& backend, const std::string& msg) {
  ServerVariableList r;
  r.code = "failed";
  r.error = msg;
  r.backend = backend;
  return r;
}

/// 统一的收尾：过滤 + 截断 + 计数。
void finish_list(ServerVariableList* r, const std::string& q,
                 size_t max_items) {
  const std::string needle = lower_ascii(q);
  std::vector<ServerVariable> kept;
  kept.reserve(r->items.size());
  for (auto& it : r->items) {
    if (!contains_ci(it.name, needle)) continue;
    kept.push_back(std::move(it));
  }
  r->total = kept.size();
  if (max_items > 0 && kept.size() > max_items) {
    kept.resize(max_items);
    r->truncated = true;
  }
  r->items = std::move(kept);
}

// ---------------------------------------------------------------- MySQL

ServerVariableList mysql_vars(DbSession& sess, ServerVarKind want,
                              const std::string& q, size_t max_items) {
  const std::string be = sess.backend();
  const char* sql = (want == ServerVarKind::Variables)
                        ? "SHOW GLOBAL VARIABLES"
                        : "SHOW GLOBAL STATUS";
  ResultSet rs = sess.query(sql);
  if (!rs.ok) {
    return failed(be, rs.error.empty() ? "查询失败" : rs.error);
  }
  ServerVariableList out;
  out.ok = true;
  out.backend = be;
  out.items.reserve(rs.rows.size());
  for (size_t r = 0; r < rs.rows.size(); ++r) {
    ServerVariable v;
    v.name = cell(rs, r, 0);
    v.value = cell(rs, r, 1);
    // MySQL 的 SHOW 不告诉范围；从名字猜不可靠，留空。调用方要知道能不能改
    // 可以查 information_schema.SYSTEM_VARIABLES，但那要多一次查询，
    // 这里保持一条 SELECT 的简单语义。
    out.items.push_back(std::move(v));
  }
  finish_list(&out, q, max_items);
  return out;
}

SetVariableResult mysql_set(DbSession& sess, const std::string& name,
                            const std::string& value) {
  SetVariableResult out;
  if (!valid_variable_name(name)) {
    out.code = "invalid";
    out.error = "变量名不合法（只允许字母开头，含字母/数字/下划线/点）";
    return out;
  }
  if (!valid_variable_value(value)) {
    out.code = "invalid";
    out.error = "变量值含不允许的字符";
    return out;
  }
  out.sql = "SET GLOBAL " + name + " = " + value;
  ResultSet rs = sess.query(out.sql);
  out.ok = rs.ok;
  if (!rs.ok) {
    out.code = "failed";
    out.error = rs.error.empty() ? "SET GLOBAL 失败（可能需要 SUPER 权限）"
                                 : rs.error;
  }
  return out;
}

// ---------------------------------------------------------------- PostgreSQL

ServerVariableList pg_vars(DbSession& sess, ServerVarKind want,
                           const std::string& q, size_t max_items) {
  const std::string be = sess.backend();
  ServerVariableList out;
  out.backend = be;
  if (want == ServerVarKind::Variables) {
    // context 说明改动范围：internal（只读）/ postmaster（要重启）/
    // sighup / superuser / user。
    ResultSet rs = sess.query(
        "SELECT name, setting, context FROM pg_settings ORDER BY name");
    if (!rs.ok) return failed(be, rs.error.empty() ? "查询 pg_settings 失败" : rs.error);
    for (size_t r = 0; r < rs.rows.size(); ++r) {
      ServerVariable v;
      v.name = cell(rs, r, 0);
      v.value = cell(rs, r, 1);
      v.scope = cell(rs, r, 2);
      out.items.push_back(std::move(v));
    }
  } else {
    // Status：pg_stat_database 按库汇总 + 几个全局计数。展平成
    // `库名.计数` 两列，与 Navicat 的 Status 页一致。
    ResultSet rs = sess.query(
        "SELECT datname, numbackends, xact_commit, xact_rollback, "
        "       blks_read, blks_hit, tup_returned, tup_fetched, "
        "       tup_inserted, tup_updated, tup_deleted "
        "FROM pg_stat_database WHERE datname IS NOT NULL ORDER BY datname");
    if (!rs.ok) return failed(be, rs.error.empty() ? "查询 pg_stat_database 失败" : rs.error);
    static const char* kCols[] = {"numbackends", "xact_commit", "xact_rollback",
                                  "blks_read", "blks_hit", "tup_returned",
                                  "tup_fetched", "tup_inserted", "tup_updated",
                                  "tup_deleted"};
    for (size_t r = 0; r < rs.rows.size(); ++r) {
      const std::string db = cell(rs, r, 0);
      for (size_t c = 0; c < sizeof(kCols) / sizeof(kCols[0]); ++c) {
        ServerVariable v;
        v.name = db + "." + kCols[c];
        v.value = cell(rs, r, c + 1);
        out.items.push_back(std::move(v));
      }
    }
    // 全局的 bgwriter 计数
    ResultSet bw = sess.query(
        "SELECT checkpoints_timed, checkpoints_req, buffers_clean, "
        "       maxwritten_clean, buffers_alloc "
        "FROM pg_stat_bgwriter");
    if (bw.ok && !bw.rows.empty()) {
      static const char* kBg[] = {"checkpoints_timed", "checkpoints_req",
                                  "buffers_clean", "maxwritten_clean",
                                  "buffers_alloc"};
      for (size_t c = 0; c < sizeof(kBg) / sizeof(kBg[0]); ++c) {
        ServerVariable v;
        v.name = std::string("bgwriter.") + kBg[c];
        v.value = cell(bw, 0, c);
        out.items.push_back(std::move(v));
      }
    }
  }
  out.ok = true;
  finish_list(&out, q, max_items);
  return out;
}

SetVariableResult pg_set(DbSession& sess, const std::string& name,
                         const std::string& value) {
  SetVariableResult out;
  if (!valid_variable_name(name)) {
    out.code = "invalid";
    out.error = "变量名不合法（只允许字母开头，含字母/数字/下划线/点）";
    return out;
  }
  if (!valid_variable_value(value)) {
    out.code = "invalid";
    out.error = "变量值含不允许的字符";
    return out;
  }
  // 先查 context：postmaster 的要重启才生效，internal 的不能改。
  ResultSet ctx = sess.query(
      "SELECT context FROM pg_settings WHERE name = '" + name + "'");
  if (!ctx.ok) {
    out.code = "failed";
    out.error = ctx.error.empty() ? "查询 pg_settings 失败" : ctx.error;
    return out;
  }
  if (ctx.rows.empty()) {
    out.code = "invalid";
    out.error = "变量不存在：" + name;
    return out;
  }
  const std::string context = cell(ctx, 0, 0);
  if (context == "internal") {
    out.code = "readonly";
    out.error = "该变量是 internal，只能在编译期设定，不能改";
    return out;
  }
  // ALTER SYSTEM 的值必须写成字符串字面量；值已过白名单校验（无引号）。
  out.sql = "ALTER SYSTEM SET " + name + " = '" + value + "'";
  ResultSet rs = sess.query(out.sql);
  out.ok = rs.ok;
  if (!rs.ok) {
    out.code = "failed";
    out.error = rs.error.empty() ? "ALTER SYSTEM 失败（需要超级用户）" : rs.error;
    return out;
  }
  if (context == "postmaster") {
    out.note = "已写入 postgresql.auto.conf；该变量需要重启 PostgreSQL 才生效";
  } else {
    out.note = "已写入 postgresql.auto.conf；执行 SELECT pg_reload_conf() 后生效";
  }
  return out;
}

// ---------------------------------------------------------------- SQL Server

ServerVariableList mssql_vars(DbSession& sess, ServerVarKind want,
                              const std::string& q, size_t max_items) {
  const std::string be = sess.backend();
  ServerVariableList out;
  out.backend = be;
  if (want == ServerVarKind::Variables) {
    ResultSet rs = sess.query(
        "SELECT name, CAST(value_in_use AS varchar(64)) AS value, "
        "       CAST(is_dynamic AS varchar(8)) AS is_dynamic, "
        "       CAST(is_advanced AS varchar(8)) AS is_advanced "
        "FROM sys.configurations ORDER BY name");
    if (!rs.ok) return failed(be, rs.error.empty() ? "查询 sys.configurations 失败" : rs.error);
    for (size_t r = 0; r < rs.rows.size(); ++r) {
      ServerVariable v;
      v.name = cell(rs, r, 0);
      v.value = cell(rs, r, 1);
      v.scope = (cell(rs, r, 2) == "1") ? "dynamic" : "restart";
      out.items.push_back(std::move(v));
    }
  } else {
    ResultSet rs = sess.query(
        "SELECT RTRIM(object_name) AS object_name, RTRIM(counter_name) AS "
        "       counter_name, RTRIM(instance_name) AS instance_name, "
        "       CAST(cntr_value AS varchar(64)) AS value "
        "FROM sys.dm_os_performance_counters "
        "WHERE counter_name IN ('User Connections', 'Batch Requests/sec', "
        "      'SQL Compilations/sec', 'SQL Re-Compilations/sec', "
        "      'Page life expectancy', 'Buffer cache hit ratio', "
        "      'Transactions/sec', 'Lock Waits/sec', 'Latch Waits/sec') "
        "ORDER BY counter_name");
    if (!rs.ok) return failed(be, rs.error.empty() ? "查询性能计数器失败" : rs.error);
    for (size_t r = 0; r < rs.rows.size(); ++r) {
      ServerVariable v;
      const std::string obj = cell(rs, r, 0);
      const std::string cnt = cell(rs, r, 1);
      const std::string inst = cell(rs, r, 2);
      v.name = inst.empty() ? cnt : (cnt + "." + inst);
      (void)obj;
      v.value = cell(rs, r, 3);
      out.items.push_back(std::move(v));
    }
  }
  out.ok = true;
  finish_list(&out, q, max_items);
  return out;
}

SetVariableResult mssql_set(DbSession& sess, const std::string& name,
                            const std::string& value) {
  SetVariableResult out;
  if (!valid_variable_name(name)) {
    out.code = "invalid";
    out.error = "变量名不合法（只允许字母开头，含字母/数字/下划线/点）";
    return out;
  }
  if (!valid_variable_value(value)) {
    out.code = "invalid";
    out.error = "变量值含不允许的字符";
    return out;
  }
  // sp_configure 的名字里可以有空格（如 'max server memory (MB)'），
  // 但 valid_variable_name 不允许空格 —— 这里用 sys.configurations 的
  // 实际名字做一次校验：从视图里查出来的名字才允许用。
  ResultSet chk = sess.query(
      "SELECT CAST(is_dynamic AS varchar(8)) FROM sys.configurations "
      "WHERE name = '" + name + "'");
  if (!chk.ok) {
    out.code = "failed";
    out.error = chk.error.empty() ? "查询 sys.configurations 失败" : chk.error;
    return out;
  }
  if (chk.rows.empty()) {
    out.code = "invalid";
    out.error = "变量不存在：" + name;
    return out;
  }
  out.sql = "EXEC sp_configure '" + name + "', " + value + "; RECONFIGURE";
  ResultSet rs = sess.query(out.sql);
  out.ok = rs.ok;
  if (!rs.ok) {
    out.code = "failed";
    out.error = rs.error.empty() ? "sp_configure 失败（需要 sysadmin）" : rs.error;
    return out;
  }
  if (cell(chk, 0, 0) != "1") {
    out.note = "该配置项需要重启 SQL Server 才生效";
  }
  return out;
}

// ---------------------------------------------------------------- Oracle

ServerVariableList oracle_vars(DbSession& sess, ServerVarKind want,
                               const std::string& q, size_t max_items) {
  const std::string be = sess.backend();
  ServerVariableList out;
  out.backend = be;
  if (want == ServerVarKind::Variables) {
    ResultSet rs = sess.query(
        "SELECT name, NVL(value, '') AS value, "
        "       NVL(issys_modifiable, '') AS scope "
        "FROM v$parameter ORDER BY name");
    if (!rs.ok) return failed(be, rs.error.empty() ? "查询 v$parameter 失败" : rs.error);
    for (size_t r = 0; r < rs.rows.size(); ++r) {
      ServerVariable v;
      v.name = cell(rs, r, 0);
      v.value = cell(rs, r, 1);
      v.scope = cell(rs, r, 2);  // IMMEDIATE / DEFERRED / FALSE
      out.items.push_back(std::move(v));
    }
  } else {
    ResultSet rs = sess.query(
        "SELECT name, value FROM v$sysstat ORDER BY name");
    if (!rs.ok) return failed(be, rs.error.empty() ? "查询 v$sysstat 失败" : rs.error);
    for (size_t r = 0; r < rs.rows.size(); ++r) {
      ServerVariable v;
      v.name = cell(rs, r, 0);
      v.value = cell(rs, r, 1);
      out.items.push_back(std::move(v));
    }
  }
  out.ok = true;
  finish_list(&out, q, max_items);
  return out;
}

SetVariableResult oracle_set(DbSession& sess, const std::string& name,
                             const std::string& value) {
  SetVariableResult out;
  if (!valid_variable_name(name)) {
    out.code = "invalid";
    out.error = "变量名不合法（只允许字母开头，含字母/数字/下划线/点）";
    return out;
  }
  if (!valid_variable_value(value)) {
    out.code = "invalid";
    out.error = "变量值含不允许的字符";
    return out;
  }
  // Oracle 的参数值一律按字面量写：NLS_DATE_FORMAT = 'YYYY-MM-DD'。
  // 不加引号会报 ORA-00922（missing or invalid option）—— 实测确认过，
  // 即使值本身全是字母数字也一样要引号。
  // 值已过白名单（不含单引号），直接包一层即可，不存在转义问题。
  //
  // 只做会话级：ALTER SYSTEM 需要 SYSDBA 或 ALTER SYSTEM 授权，不替用户
  // 做这个决定；会话级改动随连接关闭失效，安全。
  out.sql = "ALTER SESSION SET " + name + " = '" + value + "'";
  ResultSet rs = sess.query(out.sql);
  out.ok = rs.ok;
  if (!rs.ok) {
    out.code = "failed";
    out.error = rs.error.empty() ? "ALTER SESSION 失败" : rs.error;
  } else {
    out.note = "只对当前会话生效；ALTER SYSTEM 需要额外授权，未执行";
  }
  return out;
}

}  // namespace

bool valid_variable_name(const std::string& name) {
  if (name.empty() || name.size() > 128) return false;
  const unsigned char c0 = static_cast<unsigned char>(name[0]);
  if (!std::isalpha(c0) && c0 != '_') return false;
  for (unsigned char c : name) {
    if (!std::isalnum(c) && c != '_' && c != '.') return false;
  }
  return true;
}

bool valid_variable_value(const std::string& value) {
  if (value.size() > 256) return false;
  for (unsigned char c : value) {
    if (std::isalnum(c)) continue;
    switch (c) {
      case ' ': case '.': case '_': case '-': case ',': case '/':
      case ':': case '%': case '+': case '=':
        continue;
      default:
        // 引号、分号、括号、反斜杠、星号、注释符都在这里被拒
        return false;
    }
  }
  return true;
}

bool backend_has_server_vars(DbKind kind) {
  switch (kind) {
    case DbKind::MySQL:
    case DbKind::MariaDB:
    case DbKind::PostgreSQL:
    case DbKind::SQLServer:
    case DbKind::Oracle:
      return true;
    default:
      return false;
  }
}

ServerVariableList list_server_vars(DbKind kind, DbSession& sess,
                                    ServerVarKind want, const std::string& q,
                                    size_t max_items) {
  switch (kind) {
    case DbKind::MySQL:
    case DbKind::MariaDB:
      return mysql_vars(sess, want, q, max_items);
    case DbKind::PostgreSQL:
      return pg_vars(sess, want, q, max_items);
    case DbKind::SQLServer:
      return mssql_vars(sess, want, q, max_items);
    case DbKind::Oracle:
      return oracle_vars(sess, want, q, max_items);
    default:
      return unsupported(kind, "该后端没有服务器变量/状态视图");
  }
}

SetVariableResult set_server_variable(DbKind kind, DbSession& sess,
                                      const std::string& name,
                                      const std::string& value) {
  switch (kind) {
    case DbKind::MySQL:
    case DbKind::MariaDB:
      return mysql_set(sess, name, value);
    case DbKind::PostgreSQL:
      return pg_set(sess, name, value);
    case DbKind::SQLServer:
      return mssql_set(sess, name, value);
    case DbKind::Oracle:
      return oracle_set(sess, name, value);
    default: {
      SetVariableResult out;
      out.code = "unsupported";
      out.error = "该后端不支持修改服务器变量";
      return out;
    }
  }
}

}  // namespace uvcat
