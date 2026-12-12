#pragma once
/**
 * 连接 / 查询超时 —— 与具体驱动无关的两个小工具。
 *
 * 连接超时
 * --------
 * 底层驱动（经 libuvcpp）把建连超时写死成 10 秒，且 PostgreSQL 的
 * `connect_timeout` 也不接受调用方覆盖。这里用一条看守线程给 `open()` 套一个
 * 期限：到点就返回「连接超时」，仍在跑的建连会由看守线程自行关闭，不阻塞
 * 请求线程。返回的错误文本与认证失败（Access denied / password
 * authentication failed 等）区分得开。
 *
 * 查询超时
 * --------
 * 到点后用一条**独立连接**执行与 `/api/cancel` 相同的取消语句
 * （MySQL `KILL QUERY <id>`、PostgreSQL `pg_cancel_backend(<pid>)`）。查询
 * 本身仍在工作线程上同步执行，连接不会因为超时而报废 —— 取消只中断当前
 * 语句。
 *
 * 注意 MySQL 的一个语义：`SELECT SLEEP(n)` 被 `KILL QUERY` 打断时，客户端库
 * 可能把它当成正常返回（SLEEP 返回 1），不会报错。所以是否超时以**看门狗是否
 * 到点**为准，而不是以驱动返回的错误文本为准。
 *
 * 没有可取消会话标识的后端（SQLite / ODBC / Redis / MongoDB 当前都是 0）
 * 不支持协作取消：显式请求超时时如实返回「该后端不支持查询超时」，不执行
 * 查询、也不动连接。
 */
#include <memory>
#include <string>
#include <vector>

#include "uvcat/db/session.h"
#include "uvcat/types.h"

namespace uvcat {

/// 连接超时错误的统一前缀。与认证失败区分：超时是 `ok:false` +
/// `code:"connect_timeout"`，认证类是 `code:"auth_failed"`。
inline const char* const kConnectTimeoutText = "连接超时";

/// 建立连接的结果。
struct OpenSessionResult {
  std::unique_ptr<DbSession> session;  ///< 成功时非空
  bool ok = false;
  bool timed_out = false;  ///< true = 超过期限（session 为空）
  std::string error;
  /// 错误分类："" / "connect_timeout" / "auth_failed" / "open_failed"。
  /// 路由层据此给出明确文本，调用方无需自己猜错误串。
  std::string code;
};

/// 在 `timeout_ms` 毫秒内建立连接；`timeout_ms <= 0` 表示不限。
///
/// 调用方交出 session 的所有权：成功时从结果的 `session` 里取回，失败 /
/// 超时时由本函数收尾。Redis 例外 —— 它的 `connect_wait()` 已经接受超时
/// 参数，而且内部 loop 有「谁创建谁使用」的约束，不套看守线程。
OpenSessionResult open_session_with_timeout(std::unique_ptr<DbSession> session,
                                            const ConnectionSpec& spec,
                                            int timeout_ms);

/// 带超时执行一条查询的结果。
struct TimedQueryResult {
  ResultSet rs;
  /// 后端没有可取消的会话标识，且调用方要求严格超时 —— 查询**没有执行**。
  bool unsupported = false;
  /// 看门狗到点（查询可能因此被中断）；结果已被改写成 ok:false。
  bool timed_out = false;
  bool cancel_ok = false;
  std::string cancel_error;
};

/// 带超时执行查询。`timeout_ms <= 0` 表示不限（不建看门狗线程）。
///
/// 不支持协作取消的后端（`supports_cancel() == false`）：
///   - `explicit_timeout=true`（请求里显式给了 `timeout_ms`）→ **不执行查询**，
///     返回 `unsupported=true` 与「该后端不支持查询超时」。不假装成功，也不
///     动连接；
///   - `explicit_timeout=false`（只是全局 `--query-timeout` 的默认值）→ 退化为
///     普通查询（默认值不能把该后端上的所有查询都拒掉）。
TimedQueryResult run_query_with_timeout(DbSession& session,
                                        const std::string& sql,
                                        const std::vector<std::string>& params,
                                        int timeout_ms,
                                        bool explicit_timeout = false);

/// 错误文本是否像认证失败（用于把「认证失败」与「连接超时 / 网络不通」分开）。
bool looks_like_auth_failure(const std::string& error);

}  // namespace uvcat
