#pragma once
/**
 * SQL 美化（Beautify SQL）—— 对标 Navicat 查询编辑器的 Beautify SQL。
 *
 * 不连数据库：纯文本 → 纯文本。但**不能是简单的「关键词大写 + 换行」**，
 * 否则会把字符串字面量、注释、引号标识符里的内容也改掉。所以先用与
 * `sql_split.cpp` 同一套词法把输入切成 token（字符串 / 注释 / 标识符 /
 * 关键词 / 符号 / 空白），再按 token 流排版：
 *
 *   - 关键词大写（`CLAUSE` 表里的词）；
 *   - 子句起始词换行并缩进 0（SELECT / FROM / WHERE / GROUP BY / ORDER BY /
 *     HAVING / LIMIT / INSERT / UPDATE / DELETE / UNION …）；
 *   - `AND` / `OR` 在 WHERE 里各占一行、缩进一级；
 *   - 逗号后换行 + 缩进（在 SELECT 列表与 GROUP BY / ORDER BY 里）；
 *   - 括号内的内容缩进一级；
 *   - 字符串 / 注释 / 反引号与双引号标识符**原样保留**（不改内容、不改大小写）。
 *
 * 支持方言差异：MySQL 的反引号与 `#` 注释、PG 的 `$tag$` 美元引用、
 * SQL Server 的 `[方括号]` 标识符。方言由调用方传，认不出按 Generic。
 */
#include <string>

#include "uvcat/db/sql_split.h"

namespace uvcat {

struct FormatSqlOptions {
  SqlDialect dialect = SqlDialect::Generic;
  /// 每级缩进的空格数（默认 2；0 表示不缩进，只换行）
  int indent = 2;
  /// 关键词大写（默认 true）；false 时保持原样
  bool uppercase_keywords = true;
  /// 逗号后换行（默认 true）；false 时留在同一行
  bool break_after_comma = true;
  /// 在 `AND` / `OR` 前换行（默认 true）
  bool break_boolean_operators = true;
};

/// 把 `sql` 排版成多行文本。失败（例如引号未闭合）时返回 false，
/// `err` 给出行号与原因；成功时 `out` 是结果，末尾**不带**多余空行。
bool format_sql(const std::string& sql, const FormatSqlOptions& opt,
                std::string* out, std::string* err);

}  // namespace uvcat
