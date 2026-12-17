#pragma once
/**
 * 查询构建器（Query Builder）—— 对标 Navicat 的可视化 Query Builder。
 *
 * 前端/API 传结构化描述（表、列/聚合、JOIN、WHERE/HAVING 条件、GROUP BY、
 * ORDER BY、DISTINCT、LIMIT/OFFSET），这里按目标数据库方言生成 SELECT SQL：
 *   - 标识符一律走 MetadataProvider::quote_ident（MySQL 反引号 / PG+Oracle 双
 *     引号 / SQL Server 方括号 / SQLite 双引号）；
 *   - 字符串字面量走 quote_literal，数字/布尔按类型输出，不拼未转义内容；
 *   - 分页方言：MySQL/PG/SQLite 用 LIMIT/OFFSET（MySQL 要求 offset 配 limit），
 *     SQL Server 用 TOP 或 OFFSET/FETCH（后者要求 ORDER BY），Oracle 用
 *     ROWNUM 包装或 12c OFFSET/FETCH。
 *
 * 生成 SQL 与执行分离：`POST /api/query/build` 可只出 SQL，也可 `execute:true`
 * 直接执行并返回结果。
 */
#include <cstdint>
#include <string>
#include <vector>

#include "uvcat/db/metadata.h"
#include "uvcat/types.h"

namespace uvcat {

struct QueryBuildTable {
  std::string schema;
  std::string table;
  std::string alias;
};

struct QueryBuildColumn {
  std::string table;      ///< 表别名（可选）
  std::string column;     ///< 列名或 "*"；与 expression 二选一
  std::string function;   ///< COUNT / SUM / AVG / MIN / MAX（可选）
  bool distinct = false;  ///< 函数内 DISTINCT
  std::string alias;      ///< 列别名（可选）
};

struct QueryBuildJoinOn {
  std::string left;   ///< 列引用，如 u.id
  std::string op;     ///< = != <> < <= > >=
  std::string right;  ///< 列引用，如 o.user_id
};

struct QueryBuildJoin {
  std::string type = "INNER";  ///< INNER / LEFT / RIGHT / FULL / CROSS
  QueryBuildTable table;
  std::vector<QueryBuildJoinOn> on;
};

/// 字面量值：类型 + 文本（数字保留原始写法，字符串走 quote_literal）。
struct QueryBuildValue {
  enum Type { String, Number, Bool, Null } type = String;
  std::string text;
};

struct QueryBuildCondition {
  std::string column;      ///< 列引用（如 u.age）
  std::string compare_to;  ///< 可选：与另一列比较（如 o.dept_id）
  std::string op;          ///< = != <> < <= > >= LIKE "NOT LIKE" IN "NOT IN" IS NULL "IS NOT NULL" BETWEEN
  QueryBuildValue value;
  std::vector<QueryBuildValue> values;  ///< IN / BETWEEN
};

struct QueryBuildOrder {
  std::string column;
  std::string dir = "ASC";  ///< ASC / DESC
};

struct QueryBuildOptions {
  std::string schema;
  std::vector<QueryBuildTable> tables;  ///< 至少一个；第一个用作主表
  std::vector<QueryBuildColumn> columns;  ///< 空 = *
  std::vector<QueryBuildJoin> joins;
  std::vector<QueryBuildCondition> where;
  std::vector<std::string> group_by;
  std::vector<QueryBuildCondition> having;
  std::vector<QueryBuildOrder> order_by;
  bool distinct = false;
  uint64_t limit = 0;   ///< 0 = 不限
  uint64_t offset = 0;
  bool execute = false;  ///< route 层用：构建后是否直接执行
};

/// 生成 SQL。失败返回 false 并写 `*err`（中文原因）。
bool build_query_sql(DbKind kind, MetadataProvider& meta,
                     const QueryBuildOptions& opt, std::string* sql,
                     std::string* err);

}  // namespace uvcat
