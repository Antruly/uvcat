#pragma once
/**
 * 服务器变量与状态 —— 对标 Navicat 的 Server Monitor → Variables / Status。
 *
 * Variables 是**可配置项**（连接上限、缓冲区大小…），Status 是**运行计数器**
 * （已执行语句数、缓存命中…）。两者都按 `name/value` 两列返回，`q` 做
 * 大小写不敏感的子串过滤（MySQL 有 600+ 个变量，一次全回没有用）。
 *
 * 数据来源：
 *   - MySQL / MariaDB：`SHOW GLOBAL VARIABLES` / `SHOW GLOBAL STATUS`
 *     （Status 用 `SHOW GLOBAL STATUS`，含 `Uptime`、`Questions` 等）
 *   - PostgreSQL：`pg_settings`（Variables；`context` 列说明能否改）；
 *     Status 用 `pg_stat_database` 汇总 + `pg_stat_bgwriter` 的关键计数
 *   - SQL Server：`sys.configurations`（Variables）；
 *     Status 用 `sys.dm_os_performance_counters` 里几项常用计数器
 *   - Oracle：`v$parameter`（Variables，`issys_modifiable` 判断改动范围）；
 *     Status 用 `v$sysstat`
 *   - SQLite / Redis / MongoDB：`unsupported`
 *
 * 写变量：
 *   - MySQL：`SET GLOBAL <name> = <value>`（值按类型加引号，且只接受
 *     字母数字、点、下划线、减号、空格）
 *   - PostgreSQL：`ALTER SYSTEM SET <name> = '<value>'`（需要超级用户；
 *     `context=postmaster` 的项要重启才生效，如实说明）
 *   - SQL Server：`sp_configure` + `RECONFIGURE`
 *   - Oracle：只做 `ALTER SESSION SET`（`ALTER SYSTEM` 权限要求更高，
 *     不替用户做管理员决定）
 */
#include <cstdint>
#include <string>
#include <vector>

#include "uvcat/db/session.h"
#include "uvcat/types.h"

namespace uvcat {

/// 一个变量 / 状态项
struct ServerVariable {
  std::string name;
  std::string value;
  /// 改动范围（拿得到时填）：session / global / restart / readonly / superuser
  std::string scope;
};

struct ServerVariableList {
  bool        ok = false;
  std::string code;         ///< "unsupported" / "failed"
  std::string error;
  std::string backend;
  std::vector<ServerVariable> items;
  size_t      total = 0;    ///< 过滤前的总条数
  bool        truncated = false;  ///< 过滤后超过 max_items 被截断
};

struct SetVariableResult {
  bool        ok = false;
  std::string code;         ///< "unsupported" / "failed" / "readonly" / "invalid"
  std::string error;
  std::string sql;          ///< 实际发出的语句（审计用）
  std::string note;         ///< 补充说明（如「需要重启才生效」）
};

/// `kind` 为 Variables / Status。
enum class ServerVarKind { Variables, Status };

/// 列出变量或状态。`q` 为空表示不按名字过滤；`max_items` 为 0 表示不截断。
ServerVariableList list_server_vars(DbKind kind, DbSession& sess,
                                    ServerVarKind want, const std::string& q,
                                    size_t max_items);

/// 改一个变量。`name` / `value` 由调用方做白名单校验后传入。
SetVariableResult set_server_variable(DbKind kind, DbSession& sess,
                                      const std::string& name,
                                      const std::string& value);

/// 该后端是否有变量/状态视图。
bool backend_has_server_vars(DbKind kind);

/// 变量名是否合法：字母开头，只含字母 / 数字 / 下划线 / 点。
bool valid_variable_name(const std::string& name);

/// 变量值是否可安全拼进 SQL：只允许字母数字、空格、点、下划线、减号、
/// 逗号、斜杠、冒号、百分号、加号（MySQL 的 `+08:00` 时区、内存大小等）。
/// 引号、分号、注释符一律拒绝。
bool valid_variable_value(const std::string& value);

}  // namespace uvcat