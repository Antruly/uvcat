#pragma once
/**
 * 服务器进程列表与结束进程 —— 对标 Navicat 的 Server Monitor → Process List。
 *
 * 每个后端取「谁在连、在跑什么、跑了多久、卡在哪」的会话视图：
 *   - MySQL / MariaDB：`information_schema.PROCESSLIST`（普通用户只能看到自己的
 *     会话；有 `PROCESS` 权限才看得到全部，这是数据库的行为，如实反映）
 *   - PostgreSQL：`pg_stat_activity`（非超级用户看得到 query 文本，但
 *     `backend_start` 等字段对他人会话可能被隐去 —— PG 14+ 用
 *     `pg_read_all_stats` 角色才完整）
 *   - SQL Server：`sys.dm_exec_sessions` + `sys.dm_exec_requests`
 *   - Oracle：`v$session`（需要 `SELECT_CATALOG_ROLE` 或 `V_$SESSION` 授权）
 *   - SQLite / Redis / MongoDB：没有「服务器进程」概念，如实回 unsupported
 *
 * 结束进程的统一口径：
 *   - 只允许结束**除自己以外**的会话。结束自己的会话会让当前 HTTP 请求的
 *     连接消失，后续查询全部失败；这是最容易误操作的场景，直接拒绝。
 *   - MySQL 走 `KILL <id>`；PG 走 `pg_terminate_backend(pid)`；
 *     SQL Server 走 `KILL <spid>`；Oracle 走 `ALTER SYSTEM KILL SESSION`
 *     （需要额外权限，失败把数据库原文带回）。
 *   - 结果如实回：`ok:false` 时 `error` 一定有内容，不做「假装成功」。
 */
#include <cstdint>
#include <string>
#include <vector>

#include "uvcat/db/session.h"
#include "uvcat/types.h"

namespace uvcat {

/// 一条服务器会话
struct ServerProcess {
  std::string id;            ///< 后端内部的会话 id（MySQL=Id，PG=pid，…）
  std::string user;
  std::string host;          ///< 客户端地址（MySQL 的 host:port，PG 的 client_addr）
  std::string database;
  std::string command;       ///< Sleep / Query / idle / active …
  std::string state;         ///< 更细的状态（MySQL 的 State、PG 的 state）
  std::string sql;           ///< 正在执行 / 最后执行的语句（截断）
  uint64_t    time_sec = 0;  ///< 已持续秒数（MySQL 的 Time，PG 的 now-query_start）
  std::string started_at;    ///< 会话建立时间（ISO-8601 或后端原文；拿不到为空）
  bool        is_self = false;  ///< 是否就是 uvcat 自己正在用的这条连接
};

struct ServerProcessList {
  bool        ok = false;
  std::string code;          ///< "unsupported" / "failed"
  std::string error;
  std::string backend;
  std::vector<ServerProcess> processes;
  /// 只返回了前 N 条时置 true（视图本身没有分页时由这里截断）
  bool        truncated = false;
};

/// 结束一条会话。`id` 必须是 `list_processes` 里出现过的值。
struct KillProcessResult {
  bool        ok = false;
  std::string code;          ///< "unsupported" / "failed" / "self"
  std::string error;
  std::string sql;           ///< 实际发出的语句（便于审计 / 排查）
};

/// 列出服务器会话。`max_rows` 为 0 时不截断。
ServerProcessList list_processes(DbKind kind, DbSession& sess, size_t max_rows);

/// 结束会话。`self_session_id` 是当前连接自己在那张视图里的 id（拿不到为 0）。
KillProcessResult kill_process(DbKind kind, DbSession& sess,
                               const std::string& id,
                               const std::string& self_session_id);

/// 该后端是否有进程列表（路由用它决定 404 还是 unsupported）。
bool backend_has_process_list(DbKind kind);

}  // namespace uvcat
