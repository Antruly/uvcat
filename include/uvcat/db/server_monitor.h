#pragma once
/**
 * 服务器监控增强 —— 对标 Navicat Server Monitor。
 *
 *   - `list_locks()`：锁 / 等待信息
 *       MySQL: performance_schema.data_locks + data_lock_waits + threads
 *       PG:    pg_locks + pg_class + pg_stat_activity + pg_blocking_pids()
 *       SQL Server: sys.dm_tran_locks + dm_exec_sessions/requests
 *       Oracle: v$lock + v$session + dba_objects/v$sql
 *       SQLite/Redis/MongoDB: unsupported
 *   - `collect_monitor()`：关键运行指标快照（key/value）
 *       MySQL: SHOW GLOBAL STATUS 精选计数（uptime/connections/threads/questions/
 *              slow_queries / com_* / bytes_* / innodb_buffer_pool_*）+ qps；
 *       PG:    pg_stat_activity 计数 + pg_stat_database 汇总 + uptime；
 *       SQL Server: uptime/会话数/活动请求/阻塞请求；
 *       Oracle: uptime/会话数 + v$sysstat 关键项；
 *       其它后端 unsupported。
 *   - `MonitorHistory`：按连接 id 保存最近 N 次采样（内存环形，服务重启清空）。
 */
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "uvcat/db/session.h"
#include "uvcat/types.h"

namespace uvcat {

struct LockRow {
  std::string pid;
  std::string user;
  std::string database;
  std::string relation;
  std::string lock_type;
  std::string mode;
  std::string status;
  bool granted = false;
  std::string blocking_pid;
  std::string query;
  uint64_t duration_ms = 0;
};

struct LockList {
  bool ok = false;
  std::string code;   ///< unsupported / failed
  std::string error;
  std::string backend;
  std::vector<LockRow> locks;
  bool truncated = false;
};

LockList list_locks(DbKind kind, DbSession& sess, size_t limit);
bool backend_has_locks(DbKind kind);

struct MonitorMetric {
  std::string name;
  std::string value;
};

struct MonitorSnapshot {
  bool ok = false;
  std::string code;
  std::string error;
  std::string backend;
  long long ts_ms = 0;
  std::vector<MonitorMetric> metrics;
};

MonitorSnapshot collect_monitor(DbKind kind, DbSession& sess);
bool backend_has_monitor(DbKind kind);

class MonitorHistory {
 public:
  void add(const std::string& connection_id, const MonitorSnapshot& snap,
           size_t max_samples = 120);
  std::vector<MonitorSnapshot> list(const std::string& connection_id,
                                    size_t limit = 60) const;
  void erase(const std::string& connection_id);
  void clear();

 private:
  mutable std::mutex mu_;
  std::map<std::string, std::deque<MonitorSnapshot>> by_conn_;
};

}  // namespace uvcat
