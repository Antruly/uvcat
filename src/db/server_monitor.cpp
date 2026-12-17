/**
 * 服务器监控增强实现 —— 见 include/uvcat/db/server_monitor.h。
 */
#include "uvcat/db/server_monitor.h"

#include <chrono>
#include <cstdio>
#include <sstream>

#include <nlohmann/json.hpp>

namespace uvcat {

namespace {

std::string cellv(const ResultSet& rs, size_t r, size_t c) {
  if (r >= rs.rows.size() || c >= rs.rows[r].size()) return {};
  return rs.rows[r][c] == "\\N" ? std::string() : rs.rows[r][c];
}

long long now_ms() {
  return static_cast<long long>(
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::system_clock::now().time_since_epoch())
          .count());
}

LockList unsupported_locks(DbKind kind, const std::string& msg) {
  LockList r;
  r.code = "unsupported";
  r.error = msg;
  r.backend = to_string(kind);
  return r;
}

LockList failed_locks(const std::string& backend, const std::string& msg) {
  LockList r;
  r.code = "failed";
  r.error = msg;
  r.backend = backend;
  return r;
}

MonitorSnapshot unsupported_monitor(DbKind kind, const std::string& msg) {
  MonitorSnapshot r;
  r.code = "unsupported";
  r.error = msg;
  r.backend = to_string(kind);
  r.ts_ms = now_ms();
  return r;
}

MonitorSnapshot failed_monitor(const std::string& backend, const std::string& msg) {
  MonitorSnapshot r;
  r.code = "failed";
  r.error = msg;
  r.backend = backend;
  r.ts_ms = now_ms();
  return r;
}

}  // namespace

bool backend_has_locks(DbKind kind) {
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

LockList list_locks(DbKind kind, DbSession& sess, size_t limit) {
  const std::string be = sess.backend();
  if (!backend_has_locks(kind))
    return unsupported_locks(kind, "该后端不支持锁 / 等待视图");
  if (limit == 0) limit = 200;
  if (limit > 2000) limit = 2000;
  const std::string lim = std::to_string(limit);
  LockList out;
  out.backend = be;
  std::string sql;
  int col_pid = 0, col_user = -1, col_db = -1, col_rel = -1, col_type = -1,
      col_mode = -1, col_status = -1, col_granted = -1, col_blocking = -1,
      col_query = -1, col_dur = -1;
  if (kind == DbKind::MySQL || kind == DbKind::MariaDB) {
    sql =
        "SELECT CAST(COALESCE(t.PROCESSLIST_ID, 0) AS CHAR) AS pid, "
        "COALESCE(t.PROCESSLIST_USER,'') AS usr, "
        "COALESCE(t.PROCESSLIST_DB,'') AS dbname, "
        "COALESCE(l.OBJECT_NAME,'') AS relation_name, "
        "COALESCE(l.LOCK_TYPE,'') AS lock_type, "
        "COALESCE(l.LOCK_MODE,'') AS lock_mode, "
        "COALESCE(l.LOCK_STATUS,'') AS lock_status, "
        "CASE WHEN l.LOCK_STATUS='GRANTED' THEN 1 ELSE 0 END AS granted, "
        "COALESCE(CAST(w.BLOCKING_ENGINE_TRANSACTION_ID AS CHAR),'') AS blocking_pid, "
        "COALESCE(t.PROCESSLIST_INFO,'') AS query_text "
        "FROM performance_schema.data_locks l "
        "LEFT JOIN performance_schema.data_lock_waits w "
        "  ON w.REQUESTING_ENGINE_LOCK_ID = l.ENGINE_LOCK_ID "
        "LEFT JOIN performance_schema.threads t ON t.THREAD_ID = l.THREAD_ID "
        "ORDER BY l.ENGINE_LOCK_ID LIMIT " + lim;
    col_pid = 0; col_user = 1; col_db = 2; col_rel = 3; col_type = 4;
    col_mode = 5; col_status = 6; col_granted = 7; col_blocking = 8;
    col_query = 9;
  } else if (kind == DbKind::PostgreSQL) {
    sql =
        "SELECT COALESCE(l.pid::text,'') AS pid, "
        "COALESCE(a.usename,'') AS usr, "
        "COALESCE(a.datname,'') AS dbname, "
        "COALESCE(c.relname,'') AS relation_name, "
        "COALESCE(l.locktype,'') AS lock_type, "
        "COALESCE(l.mode,'') AS lock_mode, "
        "CASE WHEN l.granted THEN 'granted' ELSE 'waiting' END AS lock_status, "
        "CASE WHEN l.granted THEN 1 ELSE 0 END AS granted, "
        "COALESCE(pg_blocking_pids(l.pid)::text,'') AS blocking_pids, "
        "COALESCE(a.query,'') AS query_text, "
        "COALESCE(CAST(EXTRACT(EPOCH FROM (now()-a.query_start))*1000 AS BIGINT),0) AS duration_ms "
        "FROM pg_locks l "
        "LEFT JOIN pg_class c ON c.oid = l.relation "
        "LEFT JOIN pg_stat_activity a ON a.pid = l.pid "
        "WHERE l.pid IS NOT NULL "
        "ORDER BY l.granted ASC, l.pid LIMIT " + lim;
    col_pid = 0; col_user = 1; col_db = 2; col_rel = 3; col_type = 4;
    col_mode = 5; col_status = 6; col_granted = 7; col_blocking = 8;
    col_query = 9; col_dur = 10;
  } else if (kind == DbKind::SQLServer) {
    sql =
        "SELECT TOP (" + lim + ") CAST(l.request_session_id AS VARCHAR(20)), "
        "COALESCE(s.login_name,''), "
        "COALESCE(DB_NAME(l.resource_database_id),''), "
        "COALESCE(l.resource_type,'') + CASE WHEN l.resource_description IS NULL "
        "  THEN '' ELSE ':' + l.resource_description END, "
        "COALESCE(l.resource_type,''), COALESCE(l.request_mode,''), "
        "COALESCE(l.request_status,''), "
        "CASE WHEN l.request_status='GRANTED' THEN 1 ELSE 0 END, "
        "CAST(COALESCE(r.blocking_session_id,0) AS VARCHAR(20)), "
        "COALESCE(st.text,''), "
        "COALESCE(r.wait_time,0) "
        "FROM sys.dm_tran_locks l "
        "JOIN sys.dm_exec_sessions s ON s.session_id = l.request_session_id "
        "LEFT JOIN sys.dm_exec_requests r ON r.session_id = l.request_session_id "
        "OUTER APPLY sys.dm_exec_sql_text(r.sql_handle) st "
        "ORDER BY l.request_session_id";
    col_pid = 0; col_user = 1; col_db = 2; col_rel = 3; col_type = 4;
    col_mode = 5; col_status = 6; col_granted = 7; col_blocking = 8;
    col_query = 9; col_dur = 10;
  } else {  // Oracle
    sql =
        "SELECT TO_CHAR(l.sid), COALESCE(s.username,''), COALESCE(s.program,''), "
        "COALESCE(o.object_name,''), COALESCE(l.type,''), TO_CHAR(l.lmode), "
        "TO_CHAR(l.request), CASE WHEN l.block=0 THEN 'granted' ELSE 'waiting' END, "
        "CASE WHEN l.block=0 THEN 1 ELSE 0 END, "
        "CASE WHEN l.block=0 THEN '' ELSE TO_CHAR(l.block) END, "
        "COALESCE(q.sql_text,''), TO_CHAR(l.ctime * 1000) "
        "FROM v$lock l JOIN v$session s ON s.sid = l.sid "
        "LEFT JOIN dba_objects o ON o.object_id = l.id1 AND l.type='TM' "
        "LEFT JOIN v$sql q ON q.sql_id = s.sql_id AND q.child_number=0 "
        "WHERE ROWNUM <= " + lim;
    col_pid = 0; col_user = 1; col_db = 2; col_rel = 3; col_type = 4;
    col_mode = 5; col_status = 6; col_granted = 7; col_blocking = 8;
    col_query = 9; col_dur = 10;
  }
  ResultSet rs = sess.query(sql);
  if (!rs.ok && (kind == DbKind::MySQL || kind == DbKind::MariaDB)) {
    // 无 PROCESS / performance_schema 权限的账号（如 dev）看不到 data_locks；
    // 退化到 information_schema.INNODB_TRX：至少列出活动事务及其中 SQL。
    std::string fb =
        "SELECT CAST(trx.trx_mysql_thread_id AS CHAR), "
        "COALESCE(t.USER,''), COALESCE(t.DB,''), "
        "CONCAT('trx:', trx.trx_id), 'TRANSACTION', trx.trx_state, "
        "CASE WHEN trx.trx_state='LOCK WAIT' THEN 'waiting' ELSE 'granted' END, "
        "CASE WHEN trx.trx_state='LOCK WAIT' THEN 0 ELSE 1 END, '', "
        "COALESCE(trx.trx_query,''), "
        "COALESCE(TIMESTAMPDIFF(SECOND, trx.trx_started, NOW())*1000, 0) "
        "FROM information_schema.INNODB_TRX trx "
        "LEFT JOIN information_schema.PROCESSLIST t "
        "  ON t.ID = trx.trx_mysql_thread_id "
        "ORDER BY trx.trx_started LIMIT " + lim;
    ResultSet fb_rs = sess.query(fb);
    if (!fb_rs.ok)
      return failed_locks(be, fb_rs.error.empty() ? rs.error : fb_rs.error);
    rs = fb_rs;
  } else if (!rs.ok) {
    return failed_locks(be, rs.error.empty() ? "查询锁失败" : rs.error);
  }
  out.ok = true;
  for (size_t i = 0; i < rs.rows.size(); ++i) {
    LockRow row;
    row.pid = cellv(rs, i, col_pid);
    if (col_user >= 0) row.user = cellv(rs, i, col_user);
    if (col_db >= 0) row.database = cellv(rs, i, col_db);
    if (col_rel >= 0) row.relation = cellv(rs, i, col_rel);
    if (col_type >= 0) row.lock_type = cellv(rs, i, col_type);
    if (col_mode >= 0) row.mode = cellv(rs, i, col_mode);
    if (col_status >= 0) row.status = cellv(rs, i, col_status);
    if (col_granted >= 0) row.granted = cellv(rs, i, col_granted) == "1";
    if (col_blocking >= 0) row.blocking_pid = cellv(rs, i, col_blocking);
    if (col_query >= 0) row.query = cellv(rs, i, col_query);
    if (col_dur >= 0) {
      try { row.duration_ms = std::stoull(cellv(rs, i, col_dur)); } catch (...) {}
    }
    if (row.query.size() > 500) row.query = row.query.substr(0, 500);
    out.locks.push_back(std::move(row));
  }
  if (out.locks.size() > limit) {
    out.locks.resize(limit);
    out.truncated = true;
  }
  return out;
}

bool backend_has_monitor(DbKind kind) {
  return backend_has_locks(kind) || kind == DbKind::Redis ||
         kind == DbKind::MongoDB;
}

MonitorSnapshot collect_monitor(DbKind kind, DbSession& sess) {
  const std::string be = sess.backend();
  if (!backend_has_monitor(kind))
    return unsupported_monitor(kind, "该后端不支持服务器监控指标");
  MonitorSnapshot out;
  out.backend = be;
  out.ts_ms = now_ms();
  auto add = [&out](const std::string& n, const std::string& v) {
    out.metrics.push_back(MonitorMetric{n, v});
  };
  if (kind == DbKind::MySQL || kind == DbKind::MariaDB) {
    ResultSet rs = sess.query("SHOW GLOBAL STATUS");
    if (!rs.ok) return failed_monitor(be, rs.error.empty() ? "读取状态失败" : rs.error);
    std::map<std::string, std::string> m;
    for (size_t i = 0; i < rs.rows.size(); ++i)
      m[cellv(rs, i, 0)] = cellv(rs, i, 1);
    auto get = [&m](const char* k) {
      auto it = m.find(k);
      return it == m.end() ? std::string("0") : it->second;
    };
    add("uptime_seconds", get("Uptime"));
    add("connections", get("Connections"));
    add("threads_connected", get("Threads_connected"));
    add("threads_running", get("Threads_running"));
    add("questions", get("Questions"));
    add("queries", get("Queries"));
    add("slow_queries", get("Slow_queries"));
    add("com_select", get("Com_select"));
    add("com_insert", get("Com_insert"));
    add("com_update", get("Com_update"));
    add("com_delete", get("Com_delete"));
    add("bytes_received", get("Bytes_received"));
    add("bytes_sent", get("Bytes_sent"));
    add("aborted_connects", get("Aborted_connects"));
    add("table_locks_waited", get("Table_locks_waited"));
    add("innodb_buffer_pool_reads", get("Innodb_buffer_pool_reads"));
    add("innodb_buffer_pool_read_requests",
        get("Innodb_buffer_pool_read_requests"));
    double qps = 0.0;
    try {
      const double up = std::stod(get("Uptime"));
      if (up > 0) qps = std::stod(get("Questions")) / up;
    } catch (...) {}
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.2f", qps);
    add("qps", buf);
  } else if (kind == DbKind::PostgreSQL) {
    ResultSet up = sess.query(
        "SELECT CAST(EXTRACT(EPOCH FROM (now() - pg_postmaster_start_time())) AS BIGINT)");
    if (!up.ok) return failed_monitor(be, up.error.empty() ? "读取 uptime 失败" : up.error);
    ResultSet act = sess.query(
        "SELECT COUNT(*), "
        "COUNT(*) FILTER (WHERE state='active'), "
        "COUNT(*) FILTER (WHERE wait_event_type='Lock') "
        "FROM pg_stat_activity");
    if (!act.ok) return failed_monitor(be, act.error.empty() ? "读取会话失败" : act.error);
    ResultSet db = sess.query(
        "SELECT COALESCE(SUM(xact_commit),0), COALESCE(SUM(xact_rollback),0), "
        "COALESCE(SUM(blks_hit),0), COALESCE(SUM(blks_read),0), "
        "COALESCE(SUM(tup_returned),0), COALESCE(SUM(tup_fetched),0) "
        "FROM pg_stat_database");
    if (!db.ok) return failed_monitor(be, db.error.empty() ? "读取数据库统计失败" : db.error);
    add("uptime_seconds", cellv(up, 0, 0));
    add("connections_total", cellv(act, 0, 0));
    add("connections_active", cellv(act, 0, 1));
    add("locks_waiting", cellv(act, 0, 2));
    add("transactions_commit", cellv(db, 0, 0));
    add("transactions_rollback", cellv(db, 0, 1));
    add("blocks_hit", cellv(db, 0, 2));
    add("blocks_read", cellv(db, 0, 3));
    add("tuples_returned", cellv(db, 0, 4));
    add("tuples_fetched", cellv(db, 0, 5));
  } else if (kind == DbKind::SQLServer) {
    ResultSet up = sess.query(
        "SELECT CAST(DATEDIFF(second, sqlserver_start_time, GETDATE()) AS BIGINT) "
        "FROM sys.dm_os_sys_info");
    if (!up.ok) return failed_monitor(be, up.error.empty() ? "读取 uptime 失败" : up.error);
    ResultSet sessq = sess.query(
        "SELECT COUNT(*) FROM sys.dm_exec_sessions WHERE is_user_process=1");
    if (!sessq.ok) return failed_monitor(be, sessq.error.empty() ? "读取会话失败" : sessq.error);
    ResultSet req = sess.query(
        "SELECT COUNT(*), "
        "COALESCE(SUM(CASE WHEN status='running' THEN 1 ELSE 0 END),0), "
        "COALESCE(SUM(CASE WHEN blocking_session_id<>0 THEN 1 ELSE 0 END),0) "
        "FROM sys.dm_exec_requests WHERE session_id<>@@SPID");
    if (!req.ok) return failed_monitor(be, req.error.empty() ? "读取请求失败" : req.error);
    add("uptime_seconds", cellv(up, 0, 0));
    add("connections_total", cellv(sessq, 0, 0));
    add("requests_active", cellv(req, 0, 0));
    add("requests_running", cellv(req, 0, 1));
    add("requests_blocking", cellv(req, 0, 2));
  } else if (kind == DbKind::Redis) {
    ResultSet info = sess.query("INFO");
    if (!info.ok) return failed_monitor(be, info.error.empty() ? "读取 INFO 失败" : info.error);
    std::string text = cellv(info, 0, 0);
    std::map<std::string, std::string> m;
    std::istringstream iss(text);
    std::string ln;
    while (std::getline(iss, ln)) {
      if (!ln.empty() && ln.back() == '\r') ln.pop_back();
      if (ln.empty() || ln[0] == '#') continue;
      const size_t c = ln.find(':');
      if (c == std::string::npos) continue;
      m[ln.substr(0, c)] = ln.substr(c + 1);
    }
    auto get = [&m](const char* k) {
      auto it = m.find(k);
      return it == m.end() ? std::string("0") : it->second;
    };
    add("uptime_seconds", get("uptime_in_seconds"));
    add("connections_current", get("connected_clients"));
    add("memory_used_bytes", get("used_memory"));
    add("memory_used_human", get("used_memory_human"));
    add("commands_processed", get("total_commands_processed"));
    add("instantaneous_ops_per_sec", get("instantaneous_ops_per_sec"));
    add("keyspace_hits", get("keyspace_hits"));
    add("keyspace_misses", get("keyspace_misses"));
    double hit_ratio = 0.0;
    try {
      const double h = std::stod(get("keyspace_hits"));
      const double miss = std::stod(get("keyspace_misses"));
      if (h + miss > 0) hit_ratio = h / (h + miss);
    } catch (...) {}
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.4f", hit_ratio);
    add("cache_hit_ratio", buf);
    add("expired_keys", get("expired_keys"));
    add("evicted_keys", get("evicted_keys"));
    add("total_connections_received", get("total_connections_received"));
    add("role", get("role"));
  } else if (kind == DbKind::MongoDB) {
    ResultSet rs = sess.query("raw {\"serverStatus\":1}");
    if (!rs.ok) return failed_monitor(be, rs.error.empty() ? "读取 serverStatus 失败" : rs.error);
    nlohmann::json doc;
    try {
      doc = nlohmann::json::parse(cellv(rs, 0, 0));
    } catch (const std::exception& e) {
      return failed_monitor(be, std::string("serverStatus 响应解析失败: ") + e.what());
    }
    auto scalar = [](const nlohmann::json& j) -> std::string {
      if (j.is_string()) return j.get<std::string>();
      if (j.is_number()) return j.dump();
      if (j.is_boolean()) return j.get<bool>() ? "true" : "false";
      if (j.is_object()) {
        for (const char* k : {"$numberLong", "$numberInt", "$numberDouble"}) {
          auto it = j.find(k);
          if (it != j.end() && it->is_string()) return it->get<std::string>();
        }
      }
      return "0";
    };
    auto path = [&doc, &scalar](std::initializer_list<const char*> keys) {
      const nlohmann::json* cur = &doc;
      for (const char* k : keys) {
        if (!cur->is_object()) return std::string("0");
        auto it = cur->find(k);
        if (it == cur->end()) return std::string("0");
        cur = &*it;
      }
      return scalar(*cur);
    };
    add("uptime_seconds", path({"uptime"}));
    add("connections_current", path({"connections", "current"}));
    add("connections_available", path({"connections", "available"}));
    add("connections_total_created", path({"connections", "totalCreated"}));
    add("op_query", path({"opcounters", "query"}));
    add("op_insert", path({"opcounters", "insert"}));
    add("op_update", path({"opcounters", "update"}));
    add("op_delete", path({"opcounters", "delete"}));
    add("memory_resident_mb", path({"mem", "resident"}));
    add("network_bytes_in", path({"network", "bytesIn"}));
    add("network_bytes_out", path({"network", "bytesOut"}));
  } else {  // Oracle
    ResultSet up = sess.query(
        "SELECT CAST(ROUND((SYSDATE - startup_time) * 86400) AS NUMBER) FROM v$instance");
    if (!up.ok) return failed_monitor(be, up.error.empty() ? "读取 uptime 失败" : up.error);
    ResultSet sessq = sess.query(
        "SELECT COUNT(*), NVL(SUM(CASE WHEN status='ACTIVE' THEN 1 ELSE 0 END),0) "
        "FROM v$session WHERE type='USER'");
    if (!sessq.ok) return failed_monitor(be, sessq.error.empty() ? "读取会话失败" : sessq.error);
    ResultSet st = sess.query(
        "SELECT name, value FROM v$sysstat WHERE name IN "
        "('user commits','user rollbacks','db block gets','consistent gets',"
        "'physical reads','parse count (total)')");
    if (!st.ok) return failed_monitor(be, st.error.empty() ? "读取 sysstat 失败" : st.error);
    add("uptime_seconds", cellv(up, 0, 0));
    add("connections_total", cellv(sessq, 0, 0));
    add("connections_active", cellv(sessq, 0, 1));
    for (size_t i = 0; i < st.rows.size(); ++i) {
      std::string name = cellv(st, i, 0);
      std::string norm;
      for (char c : name) {
        if ((c >= 'A' && c <= 'Z')) norm.push_back(static_cast<char>(c - 'A' + 'a'));
        else if (c == ' ' || c == '(' || c == ')') norm.push_back('_');
        else norm.push_back(c);
      }
      add(norm, cellv(st, i, 1));
    }
  }
  out.ok = true;
  return out;
}

void MonitorHistory::add(const std::string& connection_id,
                         const MonitorSnapshot& snap, size_t max_samples) {
  if (!snap.ok) return;
  std::lock_guard<std::mutex> lk(mu_);
  auto& dq = by_conn_[connection_id];
  dq.push_back(snap);
  while (dq.size() > max_samples) dq.pop_front();
}

std::vector<MonitorSnapshot> MonitorHistory::list(const std::string& connection_id,
                                                  size_t limit) const {
  std::lock_guard<std::mutex> lk(mu_);
  std::vector<MonitorSnapshot> out;
  auto it = by_conn_.find(connection_id);
  if (it == by_conn_.end()) return out;
  const auto& dq = it->second;
  size_t start = 0;
  if (limit > 0 && dq.size() > limit) start = dq.size() - limit;
  for (size_t i = start; i < dq.size(); ++i) out.push_back(dq[i]);
  return out;
}

void MonitorHistory::erase(const std::string& connection_id) {
  std::lock_guard<std::mutex> lk(mu_);
  by_conn_.erase(connection_id);
}

void MonitorHistory::clear() {
  std::lock_guard<std::mutex> lk(mu_);
  by_conn_.clear();
}

}  // namespace uvcat
