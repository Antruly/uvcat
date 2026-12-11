#pragma once
/**
 * 结果分页 —— 把用户 SQL 包一层，按后端方言生成「取第 N 页」的语句。
 *
 * 只有在**最外层**改写：用户 SQL 原样放进子查询/内联视图，除包裹以外
 * 不出现任何位置。分页边界值按各后端支持的方式绑定（SQL Server 的
 * OFFSET/FETCH 行数不能用绑定参数，所以按校验过的整数内联）。
 *
 * Oracle 的 ROWNUM 写法会多带一列 uv_rn（取数需要），执行后由
 * strip_oracle_page_helper() 去掉，调用方拿到的列与用户 SQL 完全一致。
 */
#include <cstdint>
#include <string>
#include <vector>

#include "uvcat/types.h"

namespace uvcat {

struct PagingSql {
  std::string sql;
  /// 完整绑定参数（用户参数在前，分页边界追加在后）
  std::vector<std::string> params;
};

/// 去掉 SQL 末尾的空白与分号（包裹子查询前必须做，否则语法错）。
std::string strip_trailing_semicolon(const std::string& sql);

/// 最外层是否含 ORDER BY（忽略字符串、标识符引号与注释）。
bool has_top_level_order_by(const std::string& sql);

/// 最外层是否含 OFFSET（用于 SQL Server 的 COUNT 包裹）。
bool has_top_level_offset(const std::string& sql);

/// 最外层的最后一个词是否属于给定集合（用于识别 OPTION / FOR XML 收尾子句）。
bool ends_with_top_level_clause(const std::string& sql,
                                const std::vector<std::string>& keywords);

/// 生成分页语句。
/// @param offset      跳过的行数
/// @param fetch_limit 实际要取的行数（通常是 limit+1，多取一行判断 has_more）
/// @param err         失败原因（目前只有 SQL Server 缺 ORDER BY）
bool build_page_sql(DbKind kind, const std::string& user_sql,
                    const std::vector<std::string>& user_params,
                    uint64_t offset, uint64_t fetch_limit,
                    PagingSql* out, std::string* err);

/// 生成 `SELECT COUNT(*) FROM (<sql>) uv_count`。
/// 失败（如 SQL Server 子查询里的 ORDER BY）由调用方决定是否忽略。
bool build_count_sql(DbKind kind, const std::string& user_sql,
                     const std::vector<std::string>& user_params,
                     PagingSql* out, std::string* err);

/// Oracle 包裹多出的最后一列（uv_rn），从结果集里删掉。
void strip_oracle_page_helper(ResultSet* rs);

}  // namespace uvcat
