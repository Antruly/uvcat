/**
 * 服务器进程列表与结束进程 —— 见 include/uvcat/db/processes.h。
 *
 * 每个后端各写一段：先查视图，把列按名字取出来（不按序号，视图列序在
 * 版本间会变），统一填进 `ServerProcess`。查得到与查不到严格区分：
 * 视图不存在 / 权限不足都回 `ok:false` + 数据库原文，不拿空列表冒充成功。
 */
#include "uvcat/db/processes.h"

#include <cerrno>
#include <cstdlib>

namespace uvcat {

namespace {

std::string cell(const ResultSet& rs, size_t r, size_t c) {
  if (r >= rs.rows.size() || c >= rs.rows[r].size()) return {};
  return rs.rows[r][c] == "\\N" ? std::string() : rs.rows[r][c];
}

/// 按列名找下标；找不到返回 SIZE_MAX。
size_t col_index(const ResultSet& rs, const std::string& name) {
  for (size_t i = 0; i < rs.columns.size(); ++i) {
    if (rs.columns[i].name == name) return i;
  }
  return static_cast<size_t>(-1);
}

std::string lower(std::string s) {
  for (char& c : s) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return s;
}

/// 取一列，列名大小写不敏感（MySQL 视图返回大写，PG 返回小写）。
/// 返回空串表示列不存在或值为 NULL —— 调用方自己决定这两者是否要区分。
std::string by_name(const ResultSet& rs, size_t r, const char* name,
                    bool* present = nullptr) {
  size_t idx = col_index(rs, name);
  if (idx == static_cast<size_t>(-1)) {
    // 再按小写比一遍
    const std::string want = lower(name);
    for (size_t i = 0; i < rs.columns.size(); ++i) {
      if (lower(rs.columns[i].name) == want) { idx = i; break; }
    }
  }
  if (present) *present = idx != static_cast<size_t>(-1);
  if (idx == static_cast<size_t>(-1)) return {};
  return cell(rs, r, idx);
}

uint64_t to_u64(const std::string& s) {
  if (s.empty()) return 0;
  errno = 0;
  char* end = nullptr;
  const unsigned long long v = std::strtoull(s.c_str(), &end, 10);
  if (end == s.c_str()) return 0;
  return static_cast<uint64_t>(v);
}

/// SQL 文本截断到 200 个 UTF-8 字符（与慢查询同口径，不切断多字节）。
std::string truncate_utf8_chars(const std::string& s, size_t max_chars) {
  size_t chars = 0;
  size_t i = 0;
  while (i < s.size() && chars < max_chars) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    size_t len = 1;
    if ((c & 0x80) == 0) len = 1;
    else if ((c & 0xE0) == 0xC0) len = 2;
    else if ((c & 0xF0) == 0xE0) len = 3;
    else if ((c & 0xF8) == 0xF0) len = 4;
    if (i + len > s.size()) break;
    i += len;
    ++chars;
  }
  return s.substr(0, i);
}

ServerProcessList unsupported(DbKind kind, const std::string& msg) {
  ServerProcessList r;
  r.ok = false;
  r.code = "unsupported";
  r.error = msg;
  r.backend = to_string(kind);
  return r;
}

ServerProcessList failed(const std::string& backend, const std::string& msg) {
  ServerProcessList r;
  r.ok = false;
  r.code = "failed";
  r.error = msg;
  r.backend = backend;
  return r;
}

// ---------------------------------------------------------------- MySQL

ServerProcessList mysql_processes(DbSession& sess, size_t max_rows) {
  const std::string be = sess.backend();
  // PROCESSLIST 里 USER/HOST/DB 在 MySQL 8 是小写列名，MariaDB 也是。
  // 用 USER 而不是 CURRENT_USER 语义：这里要的是「登录名」。
  ResultSet rs = sess.query(
      "SELECT ID, USER, HOST, DB, COMMAND, TIME, STATE, INFO "
      "FROM information_schema.PROCESSLIST ORDER BY ID");
  if (!rs.ok) return failed(be, rs.error.empty() ? "查询 PROCESSLIST 失败" : rs.error);

  // 自己那一条：MySQL 8 的 CONNECTION_ID() 就是 PROCESSLIST.ID。
  ResultSet self = sess.query("SELECT CONNECTION_ID()");
  const std::string self_id =
      (self.ok && !self.rows.empty()) ? cell(self, 0, 0) : std::string();

  ServerProcessList out;
  out.ok = true;
  out.backend = be;
  // 按 ID 检索列下标（视图列名在不同版本上大小写不同）
  for (size_t r = 0; r < rs.rows.size(); ++r) {
    if (max_rows > 0 && out.processes.size() >= max_rows) {
      out.truncated = true;
      break;
    }
    ServerProcess p;
    p.id = by_name(rs, r, "ID");
    p.user = by_name(rs, r, "USER");
    p.host = by_name(rs, r, "HOST");
    p.database = by_name(rs, r, "DB");
    p.command = by_name(rs, r, "COMMAND");
    p.state = by_name(rs, r, "STATE");
    p.sql = truncate_utf8_chars(by_name(rs, r, "INFO"), 200);
    p.time_sec = to_u64(by_name(rs, r, "TIME"));
    p.is_self = !self_id.empty() && p.id == self_id;
    out.processes.push_back(std::move(p));
  }
  // 自己排在最前，方便调用方一眼看到
  for (size_t i = 1; i < out.processes.size(); ++i) {
    if (out.processes[i].is_self) {
      std::swap(out.processes[0], out.processes[i]);
      break;
    }
  }
  return out;
}

KillProcessResult mysql_kill(DbSession& sess, const std::string& id,
                             const std::string& self_id) {
  KillProcessResult out;
  if (!self_id.empty() && id == self_id) {
    out.code = "self";
    out.error = "不能结束 uvcat 自己正在使用的连接";
    return out;
  }
  // id 只接受纯数字：KILL 没有参数绑定，必须自己校验，不能拼任意文本。
  for (char c : id) {
    if (c < '0' || c > '9') {
      out.error = "会话 id 必须是纯数字";
      return out;
    }
  }
  if (id.empty()) { out.error = "缺少会话 id"; return out; }
  out.sql = "KILL " + id;
  ResultSet rs = sess.query(out.sql);
  out.ok = rs.ok;
  if (!rs.ok) {
    out.code = "failed";
    out.error = rs.error.empty() ? "KILL 失败" : rs.error;
  }
  return out;
}

// ---------------------------------------------------------------- PostgreSQL

ServerProcessList pg_processes(DbSession& sess, size_t max_rows) {
  const std::string be = sess.backend();
  // pg_stat_activity 的 query 对他人会话在 PG 14+ 需要 pg_read_all_stats；
  // 没有权限时 query 为 NULL，这是数据库行为，如实返回空串即可。
  ResultSet rs = sess.query(
      "SELECT pid::text AS pid, usename, "
      "       COALESCE(host(client_addr)::text, '') || "
      "       COALESCE(':' || client_port, '') AS host, "
      "       datname, state, "
      "       COALESCE(EXTRACT(EPOCH FROM (now() - query_start)), 0)::bigint "
      "         AS time_sec, "
      "       COALESCE(query, '') AS query, "
      "       COALESCE(backend_start::text, '') AS started_at "
      "FROM pg_stat_activity "
      "ORDER BY pid");
  if (!rs.ok) {
    return failed(be, rs.error.empty() ? "查询 pg_stat_activity 失败" : rs.error);
  }
  ResultSet self = sess.query("SELECT pg_backend_pid()::text");
  const std::string self_id =
      (self.ok && !self.rows.empty()) ? cell(self, 0, 0) : std::string();

  ServerProcessList out;
  out.ok = true;
  out.backend = be;
  for (size_t r = 0; r < rs.rows.size(); ++r) {
    if (max_rows > 0 && out.processes.size() >= max_rows) {
      out.truncated = true;
      break;
    }
    ServerProcess p;
    p.id = by_name(rs, r, "pid");
    p.user = by_name(rs, r, "usename");
    p.host = by_name(rs, r, "host");
    p.database = by_name(rs, r, "datname");
    p.state = by_name(rs, r, "state");
    // 用自己的 command：PG 没有单独的 command 列，用 state 的粗分类
    if (p.state == "active") p.command = "Query";
    else if (p.state == "idle") p.command = "Idle";
    else if (p.state == "idle in transaction") p.command = "Idle in transaction";
    else if (!p.state.empty()) p.command = p.state;
    p.sql = truncate_utf8_chars(by_name(rs, r, "query"), 200);
    p.time_sec = to_u64(by_name(rs, r, "time_sec"));
    p.started_at = by_name(rs, r, "started_at");
    p.is_self = !self_id.empty() && p.id == self_id;
    out.processes.push_back(std::move(p));
  }
  return out;
}

KillProcessResult pg_kill(DbSession& sess, const std::string& id,
                          const std::string& self_id) {
  KillProcessResult out;
  if (!self_id.empty() && id == self_id) {
    out.code = "self";
    out.error = "不能结束 uvcat 自己正在使用的连接";
    return out;
  }
  for (char c : id) {
    if (c < '0' || c > '9') {
      out.error = "会话 id 必须是纯数字";
      return out;
    }
  }
  if (id.empty()) { out.error = "缺少会话 id"; return out; }
  out.sql = "SELECT pg_terminate_backend(" + id + ")";
  ResultSet rs = sess.query(out.sql);
  out.ok = rs.ok;
  if (!rs.ok) {
    out.code = "failed";
    out.error = rs.error.empty() ? "pg_terminate_backend 失败" : rs.error;
    return out;
  }
  // pg_terminate_backend 对不存在的 pid 返回 false 而不是报错
  if (!rs.rows.empty() && !rs.rows[0].empty() &&
      (rs.rows[0][0] == "f" || rs.rows[0][0] == "false" ||
       rs.rows[0][0] == "0")) {
    out.ok = false;
    out.code = "failed";
    out.error = "会话不存在或已结束";
  }
  return out;
}

// ---------------------------------------------------------------- SQL Server

ServerProcessList mssql_processes(DbSession& sess, size_t max_rows) {
  const std::string be = sess.backend();
  ResultSet rs = sess.query(
      "SELECT s.session_id AS id, s.login_name AS usename, "
      "       COALESCE(s.host_name, '') AS host, "
      "       COALESCE(DB_NAME(s.database_id), '') AS dbname, "
      "       COALESCE(r.status, 'sleeping') AS command, "
      "       COALESCE(r.wait_type, '') AS state, "
      "       COALESCE(CAST(DATEDIFF(SECOND, s.last_request_start_time, "
      "            GETDATE()) AS BIGINT), 0) AS time_sec, "
      "       COALESCE(t.text, '') AS query, "
      "       COALESCE(CONVERT(varchar(30), s.login_time, 126), '') AS "
      "       started_at "
      "FROM sys.dm_exec_sessions s "
      "LEFT JOIN sys.dm_exec_requests r ON r.session_id = s.session_id "
      "LEFT JOIN sys.dm_exec_connections c ON c.session_id = s.session_id "
      "OUTER APPLY sys.dm_exec_sql_text(c.most_recent_sql_handle) t "
      "ORDER BY s.session_id");
  if (!rs.ok) {
    return failed(be, rs.error.empty() ? "查询 dm_exec_sessions 失败" : rs.error);
  }
  ResultSet self = sess.query("SELECT CAST(@@SPID AS varchar(20))");
  const std::string self_id =
      (self.ok && !self.rows.empty()) ? cell(self, 0, 0) : std::string();

  ServerProcessList out;
  out.ok = true;
  out.backend = be;
  for (size_t r = 0; r < rs.rows.size(); ++r) {
    if (max_rows > 0 && out.processes.size() >= max_rows) {
      out.truncated = true;
      break;
    }
    ServerProcess p;
    p.id = by_name(rs, r, "id");
    p.user = by_name(rs, r, "usename");
    p.host = by_name(rs, r, "host");
    p.database = by_name(rs, r, "dbname");
    p.command = by_name(rs, r, "command");
    p.state = by_name(rs, r, "state");
    p.sql = truncate_utf8_chars(by_name(rs, r, "query"), 200);
    p.time_sec = to_u64(by_name(rs, r, "time_sec"));
    p.started_at = by_name(rs, r, "started_at");
    p.is_self = !self_id.empty() && p.id == self_id;
    out.processes.push_back(std::move(p));
  }
  return out;
}

KillProcessResult mssql_kill(DbSession& sess, const std::string& id,
                             const std::string& self_id) {
  KillProcessResult out;
  if (!self_id.empty() && id == self_id) {
    out.code = "self";
    out.error = "不能结束 uvcat 自己正在使用的连接";
    return out;
  }
  for (char c : id) {
    if (c < '0' || c > '9') {
      out.error = "会话 id 必须是纯数字";
      return out;
    }
  }
  if (id.empty()) { out.error = "缺少会话 id"; return out; }
  out.sql = "KILL " + id;
  ResultSet rs = sess.query(out.sql);
  out.ok = rs.ok;
  if (!rs.ok) {
    out.code = "failed";
    out.error = rs.error.empty() ? "KILL 失败" : rs.error;
  }
  return out;
}

// ---------------------------------------------------------------- Oracle

ServerProcessList oracle_processes(DbSession& sess, size_t max_rows) {
  const std::string be = sess.backend();
  // v$session 的 SID/SERIAL# 才能唯一确定一个会话；进程列表把两者都带上，
  // id 用 SID，结束进程时再查 SERIAL#（ALTER SYSTEM KILL SESSION 需要它）。
  ResultSet rs = sess.query(
      "SELECT s.sid AS sid, s.serial# AS serial, "
      "       NVL(s.username, '') AS username, "
      "       NVL(s.machine, '') AS machine, "
      "       NVL(s.status, '') AS status, "
      "       NVL(s.event, '') AS event, "
      "       NVL(s.sql_id, '') AS sql_id, "
      "       NVL((SELECT ROUND((SYSDATE - s.logon_time) * 86400) "
      "            FROM dual), 0) AS time_sec, "
      "       NVL(TO_CHAR(s.logon_time, 'YYYY-MM-DD\"T\"HH24:MI:SS'), '') "
      "         AS started_at "
      "FROM v$session s "
      "WHERE s.type = 'USER' "
      "ORDER BY s.sid");
  if (!rs.ok) {
    return failed(be, rs.error.empty() ? "查询 v$session 失败（需要 V_$SESSION 授权）"
                                       : rs.error);
  }
  ResultSet self = sess.query(
      "SELECT CAST(SYS_CONTEXT('USERENV','SID') AS VARCHAR2(20)) FROM dual");
  const std::string self_id =
      (self.ok && !self.rows.empty()) ? cell(self, 0, 0) : std::string();

  ServerProcessList out;
  out.ok = true;
  out.backend = be;
  for (size_t r = 0; r < rs.rows.size(); ++r) {
    if (max_rows > 0 && out.processes.size() >= max_rows) {
      out.truncated = true;
      break;
    }
    ServerProcess p;
    p.id = by_name(rs, r, "sid");
    p.user = by_name(rs, r, "username");
    p.host = by_name(rs, r, "machine");
    p.command = by_name(rs, r, "status");
    p.state = by_name(rs, r, "event");
    p.sql = truncate_utf8_chars(by_name(rs, r, "sql_id"), 200);
    p.time_sec = to_u64(by_name(rs, r, "time_sec"));
    p.started_at = by_name(rs, r, "started_at");
    p.is_self = !self_id.empty() && p.id == self_id;
    out.processes.push_back(std::move(p));
  }
  return out;
}

KillProcessResult oracle_kill(DbSession& sess, const std::string& id,
                              const std::string& self_id) {
  KillProcessResult out;
  if (!self_id.empty() && id == self_id) {
    out.code = "self";
    out.error = "不能结束 uvcat 自己正在使用的连接";
    return out;
  }
  for (char c : id) {
    if (c < '0' || c > '9') {
      out.error = "会话 id 必须是纯数字";
      return out;
    }
  }
  if (id.empty()) { out.error = "缺少会话 id"; return out; }
  // SERIAL# 必须现查：id 只有 SID，不能拼进语句（ALTER SYSTEM 不支持绑定）。
  ResultSet sr = sess.query(
      "SELECT serial# FROM v$session WHERE sid = " + id);
  if (!sr.ok || sr.rows.empty() || sr.rows[0].empty()) {
    out.code = "failed";
    out.error = "会话不存在：" + id;
    return out;
  }
  const std::string serial = cell(sr, 0, 0);
  for (char c : serial) {
    if (c < '0' || c > '9') {
      out.error = "拿到的 SERIAL# 非法";
      return out;
    }
  }
  out.sql = "ALTER SYSTEM KILL SESSION '" + id + "," + serial + "' IMMEDIATE";
  ResultSet rs = sess.query(out.sql);
  out.ok = rs.ok;
  if (!rs.ok) {
    out.code = "failed";
    out.error = rs.error.empty() ? "KILL SESSION 失败（需要 ALTER SYSTEM 权限）"
                                 : rs.error;
  }
  return out;
}

}  // namespace

bool backend_has_process_list(DbKind kind) {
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

ServerProcessList list_processes(DbKind kind, DbSession& sess,
                                 size_t max_rows) {
  switch (kind) {
    case DbKind::MySQL:
    case DbKind::MariaDB:
      return mysql_processes(sess, max_rows);
    case DbKind::PostgreSQL:
      return pg_processes(sess, max_rows);
    case DbKind::SQLServer:
      return mssql_processes(sess, max_rows);
    case DbKind::Oracle:
      return oracle_processes(sess, max_rows);
    case DbKind::Redis:
    case DbKind::MongoDB:
    case DbKind::SQLite:
      return unsupported(kind, "该后端没有服务器进程列表（不是 SQL 服务器）");
    default:
      return unsupported(kind, "该后端暂不支持进程列表");
  }
}

KillProcessResult kill_process(DbKind kind, DbSession& sess,
                               const std::string& id,
                               const std::string& self_session_id) {
  switch (kind) {
    case DbKind::MySQL:
    case DbKind::MariaDB:
      return mysql_kill(sess, id, self_session_id);
    case DbKind::PostgreSQL:
      return pg_kill(sess, id, self_session_id);
    case DbKind::SQLServer:
      return mssql_kill(sess, id, self_session_id);
    case DbKind::Oracle:
      return oracle_kill(sess, id, self_session_id);
    default: {
      KillProcessResult out;
      out.code = "unsupported";
      out.error = "该后端不支持结束服务器会话";
      return out;
    }
  }
}

}  // namespace uvcat
