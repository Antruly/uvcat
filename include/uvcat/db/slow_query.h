#pragma once
/**
 * 慢查询 Top-N。
 *
 * 数据来源是数据库自己的语句统计（不是 uvcat 的查询历史）：
 *   - MySQL / MariaDB：`performance_schema.events_statements_summary_by_digest`
 *   - PostgreSQL：`pg_stat_statements`（扩展未安装时明确回 unsupported）
 *   - 其余后端没有可接入的统计视图，一律 `unsupported`。
 *
 * 「拿不到」和「一条都没有」必须分开：查询失败、扩展缺失都返回非 Ok 状态，
 * 由路由回 `ok:false`；只有真的查到了才回（可能为空的）列表。
 */
#include <cstdint>
#include <string>
#include <vector>

#include "uvcat/db/session.h"
#include "uvcat/types.h"

namespace uvcat {

/// 一条聚合后的慢查询。`digest` 是数据库给的语句指纹（MySQL 是哈希，
/// PG 是 queryid），不是 SQL 原文；原文在 `query_sample`。
struct SlowStatement {
  std::string digest;
  double      total_ms = 0;   ///< 该 digest 的累计执行时间（毫秒）
  uint64_t    calls = 0;      ///< 执行次数
  double      mean_ms = 0;    ///< 平均每次执行时间（毫秒）
  std::string query_sample;   ///< 语句样本，最多 200 个 UTF-8 字符
};

enum class SlowQueryStatus {
  Ok,
  Unsupported,  ///< 该后端没有慢查询统计，或 PG 没装扩展
  Failed,       ///< 有统计视图但查询失败（权限 / performance_schema 未开启等）
};

struct SlowQueryResult {
  SlowQueryStatus status = SlowQueryStatus::Failed;
  std::string     error;    ///< status != Ok 时的可读原因
  std::string     backend;  ///< 实际查询的后端名（mysql / postgres ...）
  std::vector<SlowStatement> statements;  ///< 按 total_ms 从大到小
};

/// 把 `s` 截断到最多 `max_chars` 个 UTF-8 字符（不会切断多字节序列）。
std::string truncate_utf8_chars(const std::string& s, size_t max_chars);

/// 毫秒数的 JSON 字面量：固定 3 位小数，负数按 0，避免科学计数法。
std::string format_ms(double ms);

/// 查询该会话所在服务器的慢查询 Top-N。
///
/// `limit` 由调用方校验（正整数、有上限）；这里不再裁剪。
SlowQueryResult list_slow_queries(DbKind kind, DbSession& sess, size_t limit);

}  // namespace uvcat
