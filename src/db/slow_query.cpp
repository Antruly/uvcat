#include "uvcat/db/slow_query.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <sstream>

namespace uvcat {

namespace {

/// 结果集单元格；NULL 在 ResultSet 里统一是 `\N`。
std::string cell(const ResultSet& rs, size_t r, size_t c) {
  if (r >= rs.rows.size() || c >= rs.rows[r].size()) return {};
  return rs.rows[r][c] == "\\N" ? std::string() : rs.rows[r][c];
}

/// 文本转 double；解析失败返回 0（统计视图里的数值列不该有非数字）。
double to_double(const std::string& s) {
  if (s.empty()) return 0.0;
  errno = 0;
  char* end = nullptr;
  const double v = std::strtod(s.c_str(), &end);
  if (end == s.c_str()) return 0.0;
  return v;
}

uint64_t to_u64(const std::string& s) {
  if (s.empty()) return 0;
  errno = 0;
  char* end = nullptr;
  const unsigned long long v = std::strtoull(s.c_str(), &end, 10);
  if (end == s.c_str()) return 0;
  return static_cast<uint64_t>(v);
}

/// SQL 标识符加双引号（内部的双引号翻倍）。
std::string quote_ident(const std::string& ident) {
  std::string out = "\"";
  for (char c : ident) {
    if (c == '"') out += '"';
    out += c;
  }
  out += '"';
  return out;
}

SlowQueryResult unsupported(DbKind kind, const std::string& msg) {
  SlowQueryResult r;
  r.status = SlowQueryStatus::Unsupported;
  r.error = msg;
  r.backend = to_string(kind);
  return r;
}

SlowQueryResult failed(const std::string& backend, const std::string& msg) {
  SlowQueryResult r;
  r.status = SlowQueryStatus::Failed;
  r.error = msg;
  r.backend = backend;
  return r;
}

// ---------------------------------------------------------------- MySQL

SlowQueryResult mysql_slow_queries(DbSession& sess, size_t limit) {
  const std::string be = sess.backend();
  // QUERY_SAMPLE_TEXT 是 MySQL 8.0.14+ 的列，MariaDB 没有。先按目录判断，
  // 避免在 MariaDB 上直接 SELECT 报「未知列」。
  std::string sample_expr = "DIGEST_TEXT";
  {
    ResultSet rs = sess.query(
        "SELECT COUNT(*) FROM information_schema.COLUMNS "
        " WHERE TABLE_SCHEMA = 'performance_schema' "
        "   AND TABLE_NAME = 'events_statements_summary_by_digest' "
        "   AND COLUMN_NAME = 'QUERY_SAMPLE_TEXT'");
    if (rs.ok && !rs.rows.empty() && !rs.rows[0].empty() &&
        to_u64(cell(rs, 0, 0)) > 0) {
      sample_expr = "QUERY_SAMPLE_TEXT";
    }
  }

  std::ostringstream sql;
  sql << "SELECT DIGEST, COUNT_STAR, SUM_TIMER_WAIT, AVG_TIMER_WAIT, "
         "IFNULL(" << sample_expr << ", DIGEST_TEXT) "
         "FROM performance_schema.events_statements_summary_by_digest "
         "WHERE DIGEST IS NOT NULL AND COUNT_STAR > 0 "
         "ORDER BY SUM_TIMER_WAIT DESC LIMIT " << limit;

  ResultSet rs = sess.query(sql.str());
  if (!rs.ok) {
    // performance_schema 被关掉、或当前用户没有该表的 SELECT 权限。
    // 不拿空列表冒充「没有慢查询」。
    return failed(be, "读取 performance_schema 失败: " + rs.error);
  }

  SlowQueryResult out;
  out.status = SlowQueryStatus::Ok;
  out.backend = be;
  for (size_t i = 0; i < rs.rows.size(); ++i) {
    SlowStatement st;
    st.digest = cell(rs, i, 0);
    st.calls = to_u64(cell(rs, i, 1));
    // performance_schema 的时间单位是皮秒。
    st.total_ms = to_double(cell(rs, i, 2)) / 1e9;
    st.mean_ms = to_double(cell(rs, i, 3)) / 1e9;
    st.query_sample = truncate_utf8_chars(cell(rs, i, 4), 200);
    if (st.digest.empty() && st.query_sample.empty()) continue;
    out.statements.push_back(std::move(st));
  }
  return out;
}

// ------------------------------------------------------------ PostgreSQL

SlowQueryResult pg_slow_queries(DbSession& sess, size_t limit) {
  const std::string be = sess.backend();
  const std::string kHint =
      "PostgreSQL 未启用 pg_stat_statements：在 postgresql.conf 里设置 "
      "shared_preload_libraries = 'pg_stat_statements' 并重启，然后执行 "
      "CREATE EXTENSION pg_stat_statements;（需要超级用户）";

  // 扩展是否安装（仅 preload 而不 CREATE EXTENSION 时视图不存在）。
  std::string ext_schema;
  {
    ResultSet rs = sess.query(
        "SELECT n.nspname FROM pg_extension e "
        " JOIN pg_namespace n ON n.oid = e.extnamespace "
        " WHERE e.extname = 'pg_stat_statements'");
    if (!rs.ok) {
      return failed(be, "检查 pg_stat_statements 扩展失败: " + rs.error);
    }
    if (rs.rows.empty()) return unsupported(DbKind::PostgreSQL, kHint);
    ext_schema = cell(rs, 0, 0);
  }

  // PG 13 起列名是 total_exec_time / mean_exec_time，12 及以前是
  // total_time / mean_time。按版本选，避免查询直接报错。
  int version = 0;
  {
    ResultSet v = sess.query("SELECT current_setting('server_version_num')");
    if (v.ok && !v.rows.empty()) version = static_cast<int>(to_u64(cell(v, 0, 0)));
  }
  const bool modern = version >= 130000;
  // PG 13 起列名是 total_exec_time / mean_exec_time，12 及以前是
  // total_time / mean_time。版本号拿不到时先按新列名查，失败再退回旧列名
  // （例如被权限挡住 current_setting 的场景），避免查询直接报错。
  if (version == 0) {
    ResultSet probe = sess.query(
        "SELECT COUNT(*) FROM information_schema.columns "
        " WHERE table_schema = 'pg_catalog' AND table_name = 'pg_stat_statements' "
        "   AND column_name = 'total_exec_time'");
    version = (probe.ok && !probe.rows.empty() &&
               to_u64(cell(probe, 0, 0)) > 0)
                  ? 130000
                  : 120000;
  }
  const std::string total_col = modern ? "total_exec_time" : "total_time";
  const std::string mean_col = modern ? "mean_exec_time" : "mean_time";

  const std::string table = ext_schema.empty()
                                ? std::string("pg_stat_statements")
                                : quote_ident(ext_schema) + ".pg_stat_statements";

  // queryid 是 pg_stat_statements 1.7（PG 11）引入的；更老的版本没有这一列，
  // 用 md5(query) 作为稳定指纹。
  auto run = [&](bool with_queryid) {
    std::ostringstream sql;
    sql << "SELECT " << (with_queryid ? "COALESCE(queryid, 0)::text"
                                      : "md5(query)")
        << ", calls, " << total_col << ", " << mean_col << ", query "
           "FROM " << table << " "
           "WHERE calls > 0 "
           "ORDER BY " << total_col << " DESC LIMIT " << limit;
    return sess.query(sql.str());
  };
  ResultSet rs = run(true);
  if (!rs.ok && rs.error.find("queryid") != std::string::npos) {
    rs = run(false);
  }
  if (!rs.ok) {
    if (rs.error.find("pg_stat_statements") != std::string::npos ||
        rs.error.find("does not exist") != std::string::npos) {
      return unsupported(DbKind::PostgreSQL, kHint);
    }
    return failed(be, "读取 pg_stat_statements 失败: " + rs.error);
  }

  SlowQueryResult out;
  out.status = SlowQueryStatus::Ok;
  out.backend = be;
  for (size_t i = 0; i < rs.rows.size(); ++i) {
    SlowStatement st;
    st.digest = cell(rs, i, 0);
    st.calls = to_u64(cell(rs, i, 1));
    // PG 的 *_exec_time 单位就是毫秒。
    st.total_ms = to_double(cell(rs, i, 2));
    st.mean_ms = to_double(cell(rs, i, 3));
    st.query_sample = truncate_utf8_chars(cell(rs, i, 4), 200);
    out.statements.push_back(std::move(st));
  }
  return out;
}

}  // namespace

std::string truncate_utf8_chars(const std::string& s, size_t max_chars) {
  size_t chars = 0;
  size_t i = 0;
  while (i < s.size() && chars < max_chars) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    size_t len = 1;
    if ((c & 0xE0) == 0xC0) len = 2;
    else if ((c & 0xF0) == 0xE0) len = 3;
    else if ((c & 0xF8) == 0xF0) len = 4;
    // 尾部不完整的序列整体丢弃，不产生非法 UTF-8。
    if (i + len > s.size()) return s.substr(0, i);
    i += len;
    ++chars;
  }
  return s.substr(0, i);
}

std::string format_ms(double ms) {
  if (!(ms > 0)) return "0";
  char buf[64];
  std::snprintf(buf, sizeof buf, "%.3f", ms);
  return buf;
}

SlowQueryResult list_slow_queries(DbKind kind, DbSession& sess, size_t limit) {
  switch (kind) {
    case DbKind::MySQL:
    case DbKind::MariaDB:
      return mysql_slow_queries(sess, limit);
    case DbKind::PostgreSQL:
      return pg_slow_queries(sess, limit);
    default:
      return unsupported(
          kind, "该后端没有可用的慢查询统计（仅 MySQL / MariaDB 的 "
                "performance_schema 与 PostgreSQL 的 pg_stat_statements 支持）");
  }
}

}  // namespace uvcat
