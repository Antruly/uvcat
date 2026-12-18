#pragma once
/**
 * 数据剖析（Data Profiling）—— 对标 Navicat 的 Data Profiling。
 *
 * 对一张表（或过滤后的子集）逐列做「列质量 + 分布 + 统计」：
 *   - 质量：NULL / 非 NULL / 空串（文本列）/ 去重值数 / 仅出现一次的值数
 *   - 统计：MIN / MAX
 *   - 分布：出现次数最多的前 N 个值（top-N）
 *
 * 只用标准 SQL 聚合（COUNT / COUNT(DISTINCT) / MIN / MAX / GROUP BY），
 * 因此 MySQL / MariaDB、PostgreSQL、SQLite、SQL Server、Oracle 通用；
 * 方言差异只在「取前 N 行」的写法（LIMIT / TOP / ROWNUM）和标识符引用。
 * Redis / MongoDB 没有关系表概念，如实回 unsupported。
 *
 * 失败语义：某列的类型不支持 MIN/MAX（BLOB、JSON 等）时，只让该列退化为
 * 「只有计数」并在列上给出 error，不让整次剖析失败 —— 表里有一列 BLOB 就
 * 整张表剖析不了没有道理。
 */
#include <cstdint>
#include <string>
#include <vector>

#include "uvcat/db/metadata.h"
#include "uvcat/db/session.h"
#include "uvcat/types.h"

namespace uvcat {

/// 分布里的一个值及其出现次数
struct ProfileValueCount {
  std::string value;
  uint64_t    count = 0;
};

/// 一列的剖析结果
struct ColumnProfile {
  std::string name;
  std::string data_type;     ///< 后端报的原始类型名
  bool        is_text = false;  ///< 是否文本列（空串计数只对文本列做）
  uint64_t    non_null = 0;  ///< COUNT(col)
  uint64_t    nulls = 0;     ///< rows - non_null
  uint64_t    empty = 0;     ///< 空串个数（非文本列恒为 0）
  uint64_t    distinct = 0;  ///< COUNT(DISTINCT col)
  uint64_t    unique = 0;    ///< 只出现一次的值个数
  bool        has_min = false;
  bool        has_max = false;
  std::string min_value;
  std::string max_value;
  std::vector<ProfileValueCount> top;  ///< 按出现次数降序；空 = 没取 top
  std::string error;         ///< 该列部分统计失败时的原因（空 = 正常）
};

struct ProfileOptions {
  /// 只剖析这些列；空 = 表里全部列（按 ordinal 排序）。名字不存在 → 整个
  /// 请求失败（不静默忽略）。
  std::vector<std::string> columns;
  /// 可选的过滤条件（WHERE 片段，原始 SQL —— 与 /api/query 一样由调用方
  /// 负责合法性；这里只把它拼进子查询）。
  std::string where;
  /// 只扫描前 N 行（0 = 全部）；按「LIMIT/TOP/ROWNUM」在子查询里截断。
  uint64_t sample_limit = 0;
  /// 每列取前多少个高频值（0 = 不取 top-N）；上限由路由层校验。
  size_t top_n = 10;
};

struct ProfileResult {
  bool        ok = false;
  std::string code;          ///< "unsupported" / "failed"
  std::string error;
  std::string schema;
  std::string table;
  uint64_t    rows = 0;      ///< 范围内的总行数
  uint64_t    elapsed_ms = 0;
  std::vector<ColumnProfile> columns;
};

/// 该后端是否支持数据剖析（SQL 后端）。
bool backend_supports_profile(DbKind kind);

/// 剖析 `schema.table`。调用方须在**工作线程**里调用（会跑多条 SQL）。
ProfileResult profile_table(DbKind kind, DbSession& sess,
                            MetadataProvider& meta, const std::string& schema,
                            const std::string& table,
                            const ProfileOptions& opt);

/// 判断 `data_type` 是否文本类（用于是否统计空串）。
bool profile_is_text_type(const std::string& data_type);

/// 判断 `data_type` 是否二进制/大对象类（BLOB / BYTEA / RAW / IMAGE…）。
/// 这类列不做 MIN/MAX 与 Top-N：结果无意义，且会把整块二进制内容带进
/// 响应（实测一个 16 MB 的 LONGBLOB 列让剖析响应涨到 33 MB）。
bool profile_is_binary_type(const std::string& data_type);

}  // namespace uvcat
